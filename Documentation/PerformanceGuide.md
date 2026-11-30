# 效能與延遲

## 延遲從哪裡來

玩家按下按鍵到聽到聲音，經過這幾段：

1. **輸入到遊戲邏輯**：輸入取樣與幀率，UNAudio 管不到。
2. **命令到 mixer**：命令在下一個 callback 生效，最多一個 period。用 `atDspFrame` 排程時這段變成固定、可預測的值。
3. **Mixer 到喇叭**：裝置 buffer + OS mixer + 硬體。`UNAudioClock.OutputLatency` 就是這一段的實測值，時間 API 已經把它扣掉。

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
> - 下表「**backend 自報呈現＋排程延遲**」是以 `Play()` 呼叫時間到該起始 dsp frame 經由 backend 時間戳換算的呈現時間（`HostNsOfFrame(startDspFrame) − tCall`）計得，反映**排程延遲＋OS／HAL 自報輸出延遲**，**並非**物理聲學／類比 loopback 量測。backend 未計入的硬體延遲（如無線收發、藍牙編碼、DAC 濾波）不會出現在此數字中。
> - **物理聲學／類比 loopback 延遲**：目前各平台均為**未量測**（Linux 本機已於 PipeWire 臨時 null sink 驗證 `una_device_probe loopback` 數位 monitor 路徑 20/20 次偵測，端到端數位 graph＋ALSA 擷取延遲 p50 **1.14 ms** / max 2.18 ms，證實 onset 偵測工具可用，但尚缺 3.5mm 類比回環線或可外放喇叭→麥克風環境來量測物理 DAC/ADC 延遲）。
> - 「**DLL 步進誤差 p99**」是對經過二階 DLL（穩態頻寬 0.4 Hz）平滑後的 `AudibleTime` 每 10 ms（或每幀）取樣之相鄰步進誤差，**不是**原始 callback 間隔抖動；對照組 Unity `AudioSource` 的 `dspTime`/`timeSamples` 則是 FMOD buffer 邊界跳動的原始階梯值（兩者非同一種量測口徑，比較意義在於音遊能否直接以該值驅動高幀率譜面而不額外外推）。
> - **可重現工具**：測試素材可由 `Native~/Tests/gen_bench_fixtures.sh` 重建，Linux PipeWire／ALSA 回歸由 `Native~/Tests/test_linux_pipewire.sh` 執行，Unity 對照腳本位於 `Samples~/FieldBench/UNAudioFieldBench.cs`。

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
| PipeWire 數位 Monitor Loopback（臨時 null sink，20 次） | 256f 播 / 128f 錄 | 0.00 ms（合成 sink） | 數位 loopback p50 **1.14 ms**（min 0.89 / max 2.18 ms） | — | 20/20 次偵測（物理類比／聲學 loopback 未量測） |

同機 Unity Standalone Player 對照（無負載）：UNAudio（PipeWire）自報呈現＋排程 p50 **18.77 ms**、DLL 平滑後 `AudibleTime` 步進誤差 p99 **0.0034 ms**、64 聲道主執行緒提交耗時 **0.035 ms**；Unity 內建 `AudioSource`（FMOD 1024×4 = 85.33 ms ring）`OnAudioFilterRead`＋剩餘 ring 下界 **≥75.08 ms**、原始 `timeSamples` 階梯步進誤差 p99 **16.69 ms**（`dspTime` 於 601 幀中停滯 132 幀）。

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

| 裝置與負載條件 | 時長與並發負載 | Callbacks | `device_xruns` (v3) | Starved / Dropped | 穩態漂移 / DLL 步進 p99 / Disc | 音訊 CPU | 記憶體（VmRSS） |
|---|---|---|---|---|---|---|---|
| **Android 實機 Pixel 7a**（Tensor G2、AAudio MMAP 96f = 2.0 ms、RT 排程、背景 2× busy CPU workers，loadavg 3.99–5.35） | 30.0 分鐘（1,800 s），1 串流 BGM + 16 常駐 + 7,199 次 SFX | **900,878** | **0** | **0 / 0** | **0.0 ppm** / 0.0582 ms / **0**（0 倒退） | avg **1.585%** / peak 24.01% | 43.3 → 46.7 MB（+3.4 MB 為 probe 自身 `ClockSample` 向量記錄） |
| **Linux 本機 G535 USB**（5950X、PipeWire 256f→中段圖切換、**非 RT `TS nice 0`**、背景 12× sha256 CPU workers，loadavg 峰值 **16.57**） | 30.0 分鐘（1,800 s），1 串流 BGM + 32 常駐 + 7,199 次 SFX | **533,975** | **4**（0.00075%） | **0 / 0** | **-50.4 ppm** / 0.0161 ms / **2**（0 倒退） | avg **0.543%** / peak 101.93% | **79,628 → 79,628 kB（+0 kB）** |

> 兩組 30 分鐘對照直接呈現了即時排程的差異：具備 RT 排程的 Android AAudio（Pixel 7a）在 2.0 ms 極短 burst 與 CPU 負載下連續 900,878 次 callback 達成 **0 xrun / 0 starved / 0.0 ppm**；未啟用 `rtkit`（`ulimit -r = 0`）的 Linux 桌面在背景 12 執行緒壓力推升至 loadavg 14–16 且 PipeWire graph quantum 縮短時，於普通 `TS nice 0` 排程下出現 4 次被 `una_stats.device_xruns` 實測捕捉的 xrun（0 starved、0 dropped、0 kB 記憶體洩漏）。因此 Linux 實戰部署建議啟用 `rtkit` 或授予 `rtprio` 額度。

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

## 從 AssetBundle 載入 AudioClip（native 讀取）

這個功能的量測（Unity 播放器內的對照、各階段時間、手機實機、不可信 bundle 的最壞情況、快速切換播放目標）全部寫在 [AssetBundle 裡的 AudioClip：權威報告](AssetBundleAudioClips.md) 的第 4、5 節，這裡不重抄數字。

## 建議

- **音效用 Decode + Int16**。解碼後播放幾乎零成本，記憶體是 `frames × 聲道 × 2 bytes`（3 秒立體聲 48 kHz 約 576 KB）。
- **音樂用 Stream**。每個串流 voice 約 16 × 1024 frames 的 ring（立體聲 float 約 128 KB）加一個解碼器，記憶體只放壓縮檔。四種格式的串流 seek 都是樣本精準的。
- **在載入畫面 `await clip.WhenLoaded`**，進場之後就沒有背景解碼在跑。READY 就能播；解碼還在進行時 seek 到後段，解碼工作會先解那裡（行為、界線與量測見 [AssetBundle 報告](AssetBundleAudioClips.md) 的 3.4 與 4.3）。
- **大量載入時設 priority**，讓馬上要用的先解。
- **不要每幀 Play 同一個音效幾十次**：voice 有上限（預設 128），滿了會回 `NoFreeVoice`。
- **監看 `UNAudioEngine.GetStats()`**：`StarvedFrames` 不為 0 代表解碼或串流跟不上；`DeviceXRuns` 增加代表音訊執行緒趕不上裝置 period（可增大 `bufferFrames` 或在 Linux 啟用 `rtkit`／`rtprio`）；`CpuLoadPeak` 接近 1 代表 period 太短；`LateCommands` 增加代表排程時間給得太近（用 `EarliestScheduleFrame`）。
- **Linux 即時排程建議**：PipeWire 的資料執行緒優先權由 PipeWire `module-rt`／`rtkit` 管理。實戰環境建議啟用 `rtkit` 或在 `/etc/security/limits.d/` 授予 `rtprio` 額度，避免高 CPU 負載下的排程搶佔。
