# 效能與延遲

## 延遲從哪裡來

玩家按下按鍵到聽到聲音，經過這幾段：

1. **輸入到遊戲邏輯**：輸入取樣與幀率，UNAudio 管不到。
2. **命令到 mixer**：命令在下一個 callback 生效，最多一個 period。用 `atDspFrame` 排程時這段變成固定、可預測的值。
3. **Mixer 到喇叭**：裝置 buffer + OS mixer + 硬體。`UNAudioClock.OutputLatency` 就是這一段的 backend 回報輸出延遲估計值（非物理聲學量測），時間 API 已經把它扣掉。

所以要降低延遲，主要是縮短 period 與裝置 buffer；要「準」，則是用排程與 audible time，而不是在 `Update` 裡立刻播放。

## 各平台怎麼拿到最低延遲

| 平台 | 預設 | 更低 |
|---|---|---|
| Windows | Shared 模式，IAudioClient3 的最小 engine period（裝置支援時常見 2.67–3 ms，不支援時 10 ms） | `exclusive = true`：繞過 Windows mixer，period 可到裝置最小值 |
| Android | AAudio LowLatency + Float + Usage::Game，buffer = 2 × burst | `exclusive = true` 要求 MMAP exclusive（裝置支援時） |
| macOS | AUHAL，裝置 buffer 設成支援範圍的最小值（下限 64） | `bufferFrames` 指定 |
| iOS | RemoteIO，preferred IO buffer 128 frames | `bufferFrames` 指定；不會改 AVAudioSession category |
| Linux | PipeWire 優先（動態載入），預設 period 256 frames；無 PipeWire 時自動退回 ALSA（period 256、3 個 period） | `exclusive = true`（PipeWire 僅請求 128-frame 共用 `node.latency`，不鎖死其他應用程式；ALSA 改為 2 個 period）或指定 `bufferFrames`（如 64 / 128） |

`bufferFrames = 0` 代表「裝置預設／最小安全 period」。

## 實測

> **量測口徑說明**：
> - 下表「**backend 自報呈現＋排程延遲**」是以 `Play()` 呼叫時間到該起始 dsp frame 經由 backend 時間戳換算的呈現時間（`HostNsOfFrame(startDspFrame) − tCall`）計得，反映**排程延遲＋OS／HAL 自報輸出延遲**，**並非**物理聲學 loopback。backend 未計入的硬體延遲（如無線收發、藍牙編碼、DAC 濾波）不會出現在此數字中。
> - **物理聲學 Loopback 延遲（三大平台 20/20 次外放實測）**：已在 **iPhone 11**（iOS 26.5 內建喇叭 → 內建麥克風）、**Android Pixel 7a**（內建喇叭 → 內建麥克風）與 **Linux**（桌上喇叭 ALCS1200A → Logitech `HD Webcam C510` `hw:3,0`）使用 10 ms 2 kHz Hann 包絡短音＋24-sample（0.5 ms @ 48 kHz）正交匹配濾波器完成 20/20 次起音偵測（註：iOS／Android 採 arm 後取首次越檻，無空打 false-positive 對照，分布集中於 1.5–2.6 ms 區間內；Linux Unity 由常駐 `listen` 在 16 秒內對 40 次播放恰好檢出 40 次 onset），並以兩種口徑呈現：
>   1. **扣除輸入端已回報緩衝後之物理聲學延遲**：
>      - **iOS（iPhone 11，僅測 `ModeMeasurement` session）**：為同時開啟本機 RemoteIO 麥克風錄音，測試程式設定 `AVAudioSessionCategoryPlayAndRecord | DefaultToSpeaker | AVAudioSessionModeMeasurement`，以獨立 RemoteIO Input callback 之 `mHostTime`（`mach_absolute_time`）減去 `AVAudioSession.inputLatency`（`0.60 ms`）、樣本在 buffer 內位置與濾波器半窗 `kWin/2`（0.25 ms），總扣除約 `3.76–5.21 ms`。**重要限制**：UNAudio 函式庫本身不修改 `AVAudioSession` category/mode；一般 playback session 下之物理聲學延遲**尚未量測**（同一支 iPhone 11 同 period 下，一般 session 的 backend 自報 live latency 比 `ModeMeasurement` 多 **7.65 ms**：128f 為 12.77 vs 5.12 ms、64f 為 11.44 vs 3.79 ms）。
>      - **Android（Pixel 7a）**：以 AAudio LowLatency Input `AAudioStream_getTimestamp(CLOCK_MONOTONIC)` 回推樣本進入輸入 HAL 的硬體時刻（扣除約 `6.4–7.2 ms` 輸入 HAL 緩衝）。
>      - **Linux**：直接擷取 `hw:3,0`（不經 PipeWire），扣除 ALSA capture ring 內樣本位置、`snd_pcm_delay()` 與濾波器半窗 `kWin/2`（0.25 ms），總扣除約 `0.71–0.98 ms`。（註：`device_probe loopback` 在 `pipewire-alsa` monitor 路徑上尚未完成多點延遲校準。）
>   2. **同路徑 UNAudio vs Unity `AudioSource` 精確差值（`Unity − UNAudio`）**：兩者在同一個 App／同一個麥克風／同一條連續擷取串流下各連續實測 20 次，**錄音端與空氣傳播的固定偏移在兩者差值（`Unity − UNAudio`）中抵銷**；表格中另列之比值 `(U+c)/(A+c)` 含共同正向殘餘偏移 `c`，僅作純播放倍數之保守下界，且三平台對照組的 Unity 預設／設定互異（詳見下表）。
> - 「**DLL 步進誤差 p99**」是對經過二階 DLL（穩態頻寬 0.4 Hz）平滑後的 `AudibleTime` 每 10 ms（或每幀）取樣之相鄰步進誤差，**不是**原始 callback 間隔抖動；對照組 Unity `AudioSource` 的 `dspTime`/`timeSamples` 則是 FMOD buffer 邊界跳動的原始階梯值（兩者非同一種量測口徑，比較意義在於音遊能否直接以該值驅動高幀率譜面而不額外外推）。
> - **可重現工具**：測試素材可由 `Native~/Tests/gen_bench_fixtures.sh` 重建，Linux PipeWire／ALSA 7 項回歸由 `Native~/Tests/test_linux_pipewire.sh` 執行，Unity 對照與物理聲學腳本位於 `Samples~/FieldBench/`（`UNAudioFieldBench.cs`、`UNAudioAcousticBench.cs`，已登記於 `package.json`）。

**WASAPI**（Logitech G535 USB 無線耳機，`una_device_probe`，3 秒）：

| 模式 | Period | present − now（平均） | Callback |
|---|---|---|---|
| Shared（裝置只支援 10 ms engine period） | 480 frames | 約 45 ms | 301 次，穩定 |
| Exclusive（裝置最小 period 3 ms） | 144 frames | 約 3.0 ms | 1004 次，每次 144 frames |

這支耳機在 exclusive 3 ms 時偶爾跟不上自己宣告的最小 period，獨立的原生 WASAPI 測試程式也能重現，屬於驅動限制。實際專案可把 `bufferFrames` 設成 2 倍最小 period 換取穩定性。

**Linux PipeWire / ALSA**（Omarchy Linux 7.2、PipeWire 1.6.9、Logitech G535 USB 無線耳機，**非 RT `TS nice 0` 排程**，`una_device_probe field`，48 kHz）：

| 模式 | Period | Backend 自報延遲（live） | 自報呈現＋排程 p50（max） | 長時漂移 / DLL 步進誤差 p99 | Starved / Device Xruns |
|---|---|---|---|---|---|
| PipeWire 預設（256f，60 秒無負載，v2） | 256 frames（5.33 ms） | 15.96 ms | 18.09 ms（20.61 ms） | -8.5 ppm / 0.0018 ms | 0 / 未計數（v2 尚無 xrun 欄位） |
| PipeWire 低延遲（128f，15 秒無負載，v2） | 128 frames（2.67 ms） | 13.31 ms | 15.51 ms（15.74 ms） | -8.1 ppm / 0.0012 ms | 0 / 未計數（v2 尚無 xrun 欄位） |
| ALSA 退回（`pipewire-alsa` 256f，15 秒無負載，v2） | 256 frames（5.33 ms） | 31.98 ms | 34.09 ms（37.09 ms） | -9.7 ppm / 0.0018 ms | 0 / 未計數（v2 尚無 xrun 欄位） |

同機 Unity Standalone Player 對照（無負載）：UNAudio（PipeWire）自報呈現＋排程 p50 **18.77 ms**、DLL 平滑後 `AudibleTime` 步進誤差 p99 **0.0034 ms**、64 聲道主執行緒提交耗時 **0.035 ms**；Unity 內建 `AudioSource`（FMOD 1024×4 = 85.33 ms ring）`OnAudioFilterRead`＋剩餘 ring 下界 **≥75.08 ms**、原始 `timeSamples` 階梯步進誤差 p99 **16.69 ms**（`dspTime` 於 601 幀中停滯 132 幀）。

**物理聲學 Loopback 實測對照**（10 ms 2 kHz Hann 短音，20/20 次偵測，含輸入端緩衝扣除說明與同路徑 UNAudio vs Unity `AudioSource` 差值）：

| 平台與聲學路徑 | 測試對象與模式 | Backend 自報／FMOD ring 估計 | 原始往返 p50（未扣錄音） | 已扣錄音緩衝 p50 | **物理聲學 p50（min–max）** | 同路徑差值（Unity − UNAudio） |
|---|---|---|---|---|---|---|
| **Linux 桌機喇叭 → C510 `hw:3,0`**（ALCS1200A，ALSA 錄音 period 48f=1.0ms / buf 192f） | 原生 PipeWire 128f | 4.47 ms | 21.90 ms | −0.73 ms（ALSA ring + 濾波半窗） | **21.15 ms**（17.89–24.48） | — |
| Linux 桌機喇叭 → C510 `hw:3,0` | 原生 PipeWire 256f | 7.09 ms | 24.93 ms | −0.90 ms | **24.48 ms**（17.66–27.45） | — |
| Linux 桌機喇叭 → C510 `hw:3,0` | 原生 ALSA 退回（`pipewire-alsa` 256f） | 24.78 ms | 40.57 ms | −0.71 ms | **39.84 ms**（34.80–42.10） | 比 PipeWire 256f 慢 +15.36 ms |
| Linux Unity Player 同路徑 | **UNAudio（PipeWire 256f）** | 8.56 ms | 24.82 ms | −0.98 ms | **23.93 ms**（17.22–26.91） | 基準 |
| Linux Unity Player 同路徑 | Unity `AudioSource`（FMOD 1024×4） | 77.39 ms（ring 估計） | 90.79 ms | −0.96 ms | **89.52 ms**（81.92–96.78） | **+65.59 ms（UNAudio 快 3.74×）** |
| **Android Pixel 7a 內建喇叭 → 內建麥克風**（AAudio LowLatency Input 96f） | 原生 UNAudio（AAudio MMAP 96f） | 14.21 ms | 33.43 ms | −7.23 ms（AAudio Input `getTimestamp` HAL 扣除） | **26.23 ms**（24.94–26.50） | — |
| Pixel 7a Unity IL2CPP APK 同路徑 | **UNAudio（AAudio MMAP 96f）** | 14.05 ms | 31.54 ms | −6.41 ms（AAudio Input HAL 扣除） | **25.25 ms**（24.39–26.78） | 基準 |
| Pixel 7a Unity IL2CPP APK 同路徑 | Unity `AudioSource`（BestLatency 256×4） | 22.67 ms（ring 估計） | 109.91 ms | −6.81 ms（AAudio Input HAL 扣除） | **103.80 ms**（94.43–108.29） | **+78.54 ms（UNAudio 快 4.11×）** |
| **iOS iPhone 11 內建喇叭 → 內建麥克風**（RemoteIO Input `ModeMeasurement`，`in_lat 0.60 ms`） | 原生 UNAudio（RemoteIO 64f = 1.33 ms） | 6.51 ms | 12.49 ms | −3.78 ms（`mHostTime` + `inputLatency`） | **8.57 ms**（8.15–9.57） | 64f 比 128f 再快 2.34 ms |
| iPhone 11 內建喇叭 → 內建麥克風 | 原生 UNAudio（RemoteIO 128f = 2.67 ms） | 8.68 ms | 14.61 ms | −3.76 ms（`mHostTime` + `inputLatency`） | **10.91 ms**（9.65–11.84） | — |
| iPhone 11 Unity IL2CPP App 同路徑 | **UNAudio（RemoteIO 48 kHz 128f）** | 8.70 ms | 14.66 ms | −3.92 ms（`mHostTime` + `inputLatency`） | **10.75 ms**（9.40–11.99） | 基準 |
| iPhone 11 Unity IL2CPP App 同路徑 | Unity `AudioSource`（FMOD 預設 24 kHz 1024×4） | 164.68 ms（ring 估計） | 183.08 ms | −5.21 ms（`mHostTime` + `inputLatency`） | **177.88 ms**（143.17–183.16） | **+167.12 ms（UNAudio 快 16.55×）** |

> 物理聲學實測重點與未量測邊界：
> - **iPhone 11（iOS 26.5）僅測 `ModeMeasurement` session**：在 `PlayAndRecord | DefaultToSpeaker | ModeMeasurement` 下，UNAudio RemoteIO 64f 實測 **8.57 ms**、128f 實測 **10.91 ms**（Unity App 內 UNAudio **10.75 ms**），比 CoreAudio 自報值多 **+2.05–2.23 ms**；同一 `AVAudioSession` 下 Unity 預設 `AudioSource`（FMOD 24 kHz 1024×4）實測 **177.88 ms**，同路徑差值 **+167.12 ms**（實測比值 16.55×）。**一般 playback session 下的物理聲學延遲尚未量測**——同手機同 period 下，一般 session 的 backend 自報 live latency 比 `ModeMeasurement` 多 **7.65 ms**（128f：12.77 vs 5.12 ms；64f：11.44 vs 3.79 ms）。
> - **Pixel 7a Unity `AudioSource`（BestLatency 256×4）**：即使 Unity Audio 已設為 `BestLatency`（FMOD ring 估計 `22.67 ms`），實測物理聲學延遲達 **103.80 ms**，比 FMOD ring 估計值多出 **81.13 ms**（扣除同路徑上 UNAudio 本身未被回報的 `11.20 ms` 偏移後，Unity 播放端相對 FMOD ring 仍多出約 **~70–81 ms**，具體落在 AudioFlinger、HAL 或 FMOD 內部哪一段未分離量測）；同路徑下 UNAudio（AAudio MMAP 96f）實測 **25.25 ms**，差值 **+78.54 ms**（實測比值 4.11×）。
> - **未分離之固定偏移（需遊戲內校準）**：UNAudio 物理聲學值高於 backend 自報值的固定偏移為 iPhone 11（`ModeMeasurement`）**+2.05–2.23 ms**、Pixel 7a **+11.20–12.02 ms**、Linux **+15.06–17.39 ms**（含 ALSA `39.84 − 24.78 = 15.06 ms`）。這些偏移在「輸出端未回報延遲、空氣傳播與擷取硬體／ADC」之間的比例**未個別量測分離**，因此音樂遊戲仍須提供每台裝置的使用者偏移校準。
> - **三平台對照設定不同**：同路徑差值與比值各自對應其測試時的 Unity 設定——Linux 為 FMOD 48 kHz 1024×4（差 +65.59 ms、比值 3.74×）、Pixel 7a 為 `BestLatency` 48 kHz 256×4（差 +78.54 ms、比值 4.11×）、iPhone 11 為 `ModeMeasurement` 下 FMOD 預設 24 kHz 1024×4（差 +167.12 ms、比值 16.55×）。

**CoreAudio（macOS M4 與 iOS 實機 iPhone 11）**：

| 裝置與模式 | Period | Backend 自報延遲（live） | 自報呈現＋排程 p50（max） | 長時漂移 / DLL 步進誤差 p99 | Starved / CPU avg |
|---|---|---|---|---|---|
| macOS M4 內建輸出（AUHAL，15 秒） | 64 frames（1.33 ms） | 7.40 ms | 7.85 ms（8.72 ms） | +4.3 ppm / 0.0001 ms | 0 / 0.103%（xruns v2 未計數） |
| iPhone 11 實機（RemoteIO 預設 128f，60 秒） | 128 frames（2.67 ms） | 12.77 ms | 15.70 ms（16.66 ms） | +15.1 ppm / 0.0006 ms | 0 / 0.318%（v3 xruns 待複測） |
| iPhone 11 實機（RemoteIO 低延遲 64f，15 秒） | 64 frames（1.33 ms） | 11.44 ms | 14.29 ms（14.53 ms） | +16.0 ppm / 0.0007 ms | 0 / 0.560%（v3 xruns 待複測） |
| iOS 26.3 模擬器（RemoteIO 128f，30 秒） | 128 frames（2.67 ms） | 2.77 ms | 19.71 ms（22.27 ms） | +2.0 ppm / 0.0000 ms | 0 / 0.123% |

iPhone 11 實機 Unity 6000.3 IL2CPP App 對照：UNAudio（48 kHz RemoteIO 128f）自報呈現＋排程 p50 **15.73 ms（max 17.12 ms）**、64 聲道主執行緒 **0.062 ms**（音訊 CPU 0.605% avg / 1.355% peak）、20 秒漂移 **+18.4 ppm**、DLL 步進誤差 p99 **0.0040 ms**、0 starved；Unity 內建 `AudioSource`（預設 24 kHz 1024×4 = 170.67 ms ring）下界 **≥138.12 ms**、64 聲道主執行緒 **0.528 ms**、原始 `timeSamples` 階梯誤差 p99 **26.24 ms**（`dspTime` 於 601 幀中停滯 366 幀）。

**Android 實機（Google Pixel 7a，Tensor G2，Android 17 / API 37）**：

| 模式 | Burst / Buffer | Backend 自報延遲（live） | 自報呈現＋排程 p50（max） | 長時漂移 / DLL 步進誤差 p99 | Starved / Xruns |
|---|---|---|---|---|---|
| AAudio MMAP Shared/LowLatency（60 秒，v2） | 96 / 192 frames（2.0 / 4.0 ms） | 14.12 ms | 13.64 ms（14.93 ms） | +0.2 ppm / 0.0160 ms | 0 / Oboe logcat 0（2,962,560 frames） |
| AAudio Exclusive 要求（裝置退回 MMAP Shared，15 秒） | 96 / 192 frames | 14.44 ms | 13.44 ms（14.12 ms） | -5.0 ppm / 0.0151 ms | 0 / 未計數 |
| OpenSL ES 退回（10 秒，無 timestamp） | 192 / 384 frames（4.0 / 8.0 ms） | 8.00 ms（僅 buffer） | 11.74 ms（估算） | +20.3 ppm / 0.0324 ms | 0 / 未計數 |

同機 Unity IL2CPP APK 對照（Unity Audio 設定 BestLatency 256×4 = 21.33 ms ring）：UNAudio（AAudio MMAP）自報呈現＋排程 p50 **13.69 ms（max 14.54 ms）**、64 聲道主執行緒 **0.095 ms**（音訊 CPU 3.31% avg / 8.85% peak）、20 秒漂移 **+0.4 ppm**、DLL 步進誤差 p99 **0.0263 ms**、0 starved；Unity 內建 `AudioSource` 下界 **≥21.81 ms（max ≥27.30 ms，未含 HAL 延遲）**、64 聲道主執行緒 **1.140 ms**、原始 `timeSamples` 階梯誤差 p99 **15.68 ms**。

**Waydroid（本機 Android 13 / API 33 模擬器）**：不支援 MMAP，走 AAudio Shared/None（burst 960、自報延遲 40.00 ms、自報呈現＋排程 p50 26.07 ms，30 秒 -8.2 ppm，0 starved）；Unity IL2CPP APK 同樣確認 AssetBundle 直取無 `byte[]` 複製、0 starved。

**30 分鐘 CPU 負載長時 Soak（API v3，實測 `una_stats.device_xruns`）**（`UNAUDIO_PROBE_SILENT=1` 靜音輸出但完整執行串流解碼、重取樣、多聲道混音、每 250 ms 疊播 SFX 與真實硬體時鐘）：

| 裝置與負載條件 | 時長與並發負載 | Callbacks | `device_xruns` (v3) | Starved / Dropped | 穩態漂移 / DLL 步進 p99 / Disc | 音訊 CPU | 記憶體（VmRSS） / 自檢狀態 |
|---|---|---|---|---|---|---|---|
| **Android 實機 Pixel 7a**（Tensor G2、AAudio MMAP 96f = 2.0 ms、loadavg 3.99–5.40） | 30.0 分鐘（1,800 s），1 串流 BGM + 16 常駐 + 7,199 次 SFX | **900,878** | **0** | **0 / 0** | **0.0 ppm** / 0.0582 ms / **0**（0 倒退） | avg **1.585%** / peak 24.01% | **42.3 → 45.6 MiB**（43,284 → 46,708 kB，+3,424 kB 為 probe 自身 `ClockSample` 向量）｜**`FIELD BENCH OK`（0 failed）** |
| **Linux 本機共享桌面**（5950X、非 RT `TS nice 0`、12× sha256 workers，loadavg 峰值 **16.57**；600 秒後每分鐘 callback 頻率由 ~187.5/s 變為 ~344.5/s，結尾 `live_latency_frames=165`） | 30.0 分鐘（1,800 s），1 串流 BGM + 32 常駐 + 7,199 次 SFX | **533,975** | **4**（0.00075%） | **0 / 0** | **-50.4 ppm** / 0.0161 ms / **2**（0 倒退） | avg **0.543%** / peak 101.93% | **77.8 → 77.8 MiB**（79,628 → 79,628 kB，+0 kB）｜**`FIELD BENCH FAILED`（2 failed：xruns=4、disc=2）** |

> 兩組 30 分鐘對照結果：
> - **Android 實機 Pixel 7a** 在 2.0 ms（96f）burst 與系統負載（loadavg 3.99–5.40）下連續 900,878 次 callback 完整通過自檢（**`FIELD BENCH OK`：0 xrun / 0 starved / 0 steady discontinuities / 0.0 ppm**）。
> - **Linux 目前沒有通過自檢的 30 分鐘 soak 紀錄**：
>   - 共享桌面 30 分鐘紀錄（`linux_soak_30m.log`）未通過自檢（**`FIELD BENCH FAILED`，2 failed：`device_xruns=4`、`discontinuities=2`**，發生於 840–1080 秒；0 starved、0 dropped、VmRSS 79,628 kB 零成長），且 600 秒後輸出 callback 頻率由約 187.5/s（48 kHz/256）變為約 344.5/s（44.1 kHz/128）、結尾 `live_latency_frames=165`（3.44 ms）。
>   - 後續另一次固定 G535 的嘗試（`linux_soak_30m_g535.log`）因參數順序錯誤（`longRunSec=0`）於 2 秒即中止（`FIELD BENCH FAILED (1 failed)`）；該次開頭 `pw-top` 顯示同機 `FreeRDP`（`S16LE 2 44100`）正將 G535 graph 驅動於 `44.1 kHz / 128`，因此 `FreeRDP` 干擾加上無 `rtkit`（`TS nice 0`）為上述 30 分鐘中段 graph 變化的**推測原因**（非當次直接觀測）。若於 Linux 部署音遊，應啟用 `rtkit`／`rtprio` 並於無其他 44.1 kHz 音訊客戶端干擾的獨立 sink 上重跑完整 30 分鐘驗證。

**120 秒實戰音軌解碼速度**（48 kHz Int16 目標，`una_device_probe field`，含 44.1→48 kHz 重取樣）：

| 格式（120 秒立體聲） | 檔案大小 | Linux（5950X） | macOS（M4） | Pixel 7a（Tensor G2） | iPhone 11（A13 Bionic） |
|---|---|---|---|---|---|
| OGG Vorbis 48 kHz | 742 KB | 92.0 ms（**1304× RT**） | 92.3 ms（**1301× RT**） | 389.5 ms（**308× RT**） | 456.0 ms（**263× RT**，Ready 4.4 ms） |
| OGG Vorbis 44.1→48 kHz | 757 KB | 148.3 ms（**809× RT**） | 83.1 ms（**1444× RT**） | 389.8 ms（**308× RT**） | 668.4 ms（**180× RT**） |
| MP3 44.1→48 kHz | 2.75 MB | 149.5 ms（**803× RT**） | 79.1 ms（**1517× RT**） | 356.1 ms（**337× RT**） | 550.1 ms（**218× RT**，Ready 2.7 ms） |
| FLAC 48 kHz | 4.14 MB | 68.2 ms（**1761× RT**） | 63.2 ms（**1899× RT**） | 196.0 ms（**612× RT**） | 272.8 ms（**440× RT**） |
| WAV 48 kHz | 22.0 MB | 19.5 ms（**6143× RT**） | 12.4 ms（**9698× RT**） | 58.6 ms（**2048× RT**） | 99.9 ms（**1201× RT**） |

**Mixer 吞吐量**（48 kHz、256-frame buffer，`una_bench`，每個 buffer 的混音時間與佔預算的比例）：

| 情境 | Ryzen 9 5950X SSE2，64v | Apple M4 NEON，64v | iPhone 11 A13 NEON，64v | iPhone 11，256v | Pixel 7a Tensor G2 NEON，64v | Pixel 7a，256v |
|---|---|---|---|---|---|---|
| 立體聲 int16，1:1 fast path | 11.3 µs（0.21%） | 17.0 µs（0.32%） | 12.1 µs（0.23%） | 52.0 µs（0.98%） | 39.7 µs（0.74%） | 124.6 µs（2.34%） |
| 單聲道 int16，1:1 fast path | 9.1 µs（0.17%） | 10.3 µs（0.19%） | 10.9 µs（0.21%） | 40.6 µs（0.76%） | 22.8 µs（0.43%） | 55.6 µs（1.04%） |
| 變速 pitch 1.37（cubic 內插） | 35.3 µs（0.66%） | 32.0 µs（0.60%） | 45.4 µs（0.85%） | 171.0 µs（3.21%） | 70.6 µs（1.32%） | 218.9 µs（4.10%） |
| 44.1 kHz clip 即時重取樣 | 33.2 µs（0.62%） | 22.0 µs（0.41%） | 40.7 µs（0.76%） | 162.2 µs（3.04%） | 54.5 µs（1.02%） | 211.5 µs（3.97%） |

Decode 模式載入 60 秒、44.1 kHz 的 clip 並重取樣到 48 kHz：Ryzen 9 5950X SSE2 為 49.6 ms（1210× RT），M4 為 20.8 ms（2888× RT），Pixel 7a NEON 為 171–179 ms（336–350× RT），iPhone 11 A13 NEON 為 176–194 ms（309–341× RT）。

每個 voice 在 x64 fast path 約 0.7–0.9 ns / frame（立體聲）、Pixel 7a ARM64 約 2.4 ns / frame。fast path 的條件是「clip 取樣率 = 裝置取樣率、pitch = 1、位置沒有小數」，這就是預設在解碼時重取樣的原因。

Waydroid（Android 13）上的同一個 bench（64 voices）：x86_64 原生為 16.1 / 10.9 / 41.7 / 37.2 µs，arm64 經 `ndk_translation` 轉譯為 71.4 / 68.7 / 213.1 / 201.4 µs。模擬器數據只反映 host CPU 與轉譯成本，應以實機數據為準。

## 建議

- **音效用 Decode + Int16**。解碼後播放幾乎零成本，記憶體是 `frames × 聲道 × 2 bytes`（3 秒立體聲 48 kHz 約 576 KB）。
- **音樂用 Stream**。每個串流 voice 約 16 × 1024 frames 的 ring（立體聲 float 約 128 KB）加一個解碼器，記憶體只放壓縮檔。四種格式的串流 seek 都是樣本精準的。
- **在載入畫面 `await clip.WhenLoaded`**。READY 就能播，但解碼還在進行時遇到 seek 到後段，未解碼的部分會播靜音。
- **大量載入時設 priority**，讓馬上要用的先解。
- **不要每幀 Play 同一個音效幾十次**：voice 有上限（預設 128），滿了會回 `NoFreeVoice`。
- **監看 `UNAudioEngine.GetStats()`**：`StarvedFrames` 不為 0 代表解碼或串流跟不上；`DeviceXRuns` 增加代表音訊執行緒趕不上裝置 period（可增大 `bufferFrames` 或在 Linux 啟用 `rtkit`／`rtprio`）；`CpuLoadPeak` 接近 1 代表 period 太短；`LateCommands` 增加代表排程時間給得太近（用 `EarliestScheduleFrame`）。
- **Linux 即時排程建議**：PipeWire 的資料執行緒優先權由 PipeWire `module-rt`／`rtkit` 管理。實戰環境建議啟用 `rtkit` 或在 `/etc/security/limits.d/` 授予 `rtprio` 額度，避免高 CPU 負載下的排程搶佔。
