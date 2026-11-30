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

這一節每個數字的原始資料都在 `Native~/Measurements/logs`（每個檔案開頭記了量測時的 commit 與指令），怎麼重跑見 `Native~/Measurements/README.md`。

同一個 LZ4 bundle、同一批 AudioClip（一般 Unity 匯入設定），在 **Linux Standalone Player**（Unity 6000.3.21f1，Mono，Development build，Ryzen 9 5950X，檔案已在 page cache）裡用三種方式載入，各 9 次取中位數（`logs/linux/unity_player_bench.txt`，中位數在 `unity_player_bench_summary.txt`）。「主執行緒阻塞」是載入呼叫返回前佔住呼叫端的時間；UNAudio 的輸出裝置是 Null（48 kHz），所以解碼含 44.1 → 48 kHz 重取樣。

| 素材 | 方式 | 主執行緒阻塞 | 到可以播放 | 到全部載完 | 載入後佔用 |
|---|---|---|---|---|---|
| 120 秒 Vorbis 歌曲 | Unity `LoadAsset<AudioClip>`（Decompress On Load，44.1 kHz 16-bit） | 208.57 ms | 208.58 ms | 同左 | 21.17 MB |
|  | `UNAudioBundle`（Decode，48 kHz 16-bit） | 0.14 ms | 4.40 ms | 198.29 ms（背景） | 23.04 MB |
|  | `UNAudioAssetBundles`（Decode，同步讀） | 1.26 ms | 4.72 ms | 202.13 ms（背景） | 23.04 MB |
| 同一首歌 | Unity（Compressed In Memory） | 1.09 ms | 1.09 ms | 同左 | 3.61 MB |
|  | `UNAudioBundle`（Stream） | 0.13 ms | 3.54 ms | 3.54 ms | 3.64 MB |
|  | `UNAudioAssetBundles`（Stream） | 0.87 ms | 3.45 ms | 3.45 ms | 3.64 MB |
| 同一首歌 | Unity（Streaming，從磁碟邊讀邊播） | 1.27 ms | 1.27 ms | 同左 | 199.8 KB |
| 0.25 秒 Vorbis 音效 | Unity（Decompress On Load） | 0.93 ms | 0.93 ms | 同左 | 47.1 KB |
|  | `UNAudioBundle`（Decode） | 0.10 ms | 1.05 ms | 1.23 ms | 48.0 KB |
| 0.25 秒 ADPCM 音效 | Unity（Decompress On Load） | 0.31 ms | 0.31 ms | 同左 | 47.3 KB |
|  | `UNAudioBundle`（Decode） | 0.09 ms | 0.55 ms | 0.65 ms | 48.2 KB |
| 120 秒 PCM 歌曲（21 MB） | Unity（Decompress On Load） | 15.51 ms | 15.51 ms | 同左 | 21.17 MB |
|  | `UNAudioBundle`（Decode） | 0.14 ms | 14.90 ms | 94.34 ms（背景） | 23.04 MB |
|  | `UNAudioAssetBundles`（Decode，同步讀） | 10.79 ms | 11.16 ms | 89.27 ms（背景） | 23.04 MB |

怎麼讀這張表：Unity 的 Decompress On Load 把整首歌在主執行緒解完（209 ms）；UNAudio 的呼叫 0.14 ms 就返回，4.4 ms 後可以開始播，其餘在背景解。Compressed In Memory / Streaming 對 Unity 來說本來就很快，UNAudio 的價值在於之後的播放走它自己的低延遲輸出與時鐘。`UNAudioAssetBundles.LoadClip`（同步版）在呼叫裡用 `AsyncReadManager` 把壓縮資料讀完，21 MB 的 PCM 會佔住主執行緒 11 ms，大檔請用 `LoadClipAsync`。

**Managed 配置**：以 `GC.GetTotalMemory` 前後差量測（粒度是一個 4 KB 的配置區塊）。六種素材的中位數，`UNAudioBundle` 路徑是 0 bytes（單次最大 8192），`UNAudioAssetBundles` 路徑是 0 bytes（單次最大 20480）；0.25 秒的音效和 21 MB 的歌落在同一個範圍，所以這是字串與小物件，沒有和音檔大小成比例的 managed 配置。更細的逐次配置數字沒有量。

**各階段時間**（`una_bundle_probe decode`，7 次取最小值，不含重取樣；`logs/<環境>/native_bench.txt`）：

| 素材（120 秒，44.1 kHz 立體聲） | 環境 | 讀出 bank | 重排容器 | 開解碼器 | 解碼 | 即時倍率 |
|---|---|---|---|---|---|---|
| Vorbis 3.6 MB | Linux x64（Ryzen 9 5950X） | 2.40 ms | 1.68 ms | 0.36 ms | 115.1 ms | 1043× |
|  | macOS arm64（M1） | 0.44 ms | 2.27 ms | 0.35 ms | 101.9 ms | 1178× |
|  | Waydroid x86_64 | 2.80 ms | 3.13 ms | 0.38 ms | 103.2 ms | 1163× |
|  | Linux x64，LZMA bundle | 357.80 ms | 2.48 ms | 0.34 ms | 115.2 ms | 1042× |
|  | macOS arm64，LZMA bundle | 497.69 ms | 2.52 ms | 0.36 ms | 101.0 ms | 1189× |
| MP3 3.4 MB | Linux x64 | 2.81 ms | 0.20 ms | 0.04 ms | 80.0 ms | 1499× |
|  | macOS arm64（M1） | 0.51 ms | 0.11 ms | 0.16 ms | 61.7 ms | 1946× |
|  | Waydroid x86_64 | 3.09 ms | 0.74 ms | 0.05 ms | 72.5 ms | 1656× |
| ADPCM 6.0 MB | Linux x64 | 6.06 ms | 無 | 0.00 ms | 28.8 ms | 4170× |
| PCM 21.2 MB | Linux x64 | 12.38 ms | 無 | 0.00 ms | 5.7 ms | 21129× |

LZMA bundle 沒有隨機存取，讀這首歌要先解掉排在前面的所有資料（Linux 上 357.8 ms，LZ4 是 2.4 ms）。一個行程第一次遇到 Vorbis bank 時還要解開內嵌的 setup 表：只跑一次的那一列（`first_use=1`）重排容器比 7 次取最小值多 6.9 ms（macOS M1 7.1 ms，Waydroid 7.8 ms）。這張表（各階段時間）**沒有在手機上量**（`una_bundle_probe` 沒有在手機上跑）；手機上量的是整段流程，見下方「手機實機」。

**走完整引擎流程**（`una_bundle_probe engine`，Null 裝置 256 frames @ 48 kHz，7 次取中位數；「第一個 frame 進混音」是 READY 後立刻 Play，到收到 `VOICE_STARTED` 的時間，受 5.3 ms 的 callback 週期量化，實機還要加輸出裝置自己的延遲）：

| 素材 | 模式 | 環境 | 開 bundle | 到 READY | 第一個 frame 進混音 | 全部解完 | 記憶體（穩定／峰值） |
|---|---|---|---|---|---|---|---|
| 120 秒 Vorbis | Decode 16-bit | Linux x64 | 0.18 ms | 4.3 ms | 8.7 ms | 201.3 ms | 23.04 / 26.68 MB |
|  | Stream | Linux x64 | 0.16 ms | 5.7 ms | 8.6 ms | 不適用 | 3.64 / 7.22 MB |
|  | Decode 16-bit | Waydroid | 0.44 ms | 15.4 ms | 19.4 ms | 350.4 ms | 23.04 / 26.68 MB |
|  | Stream | Waydroid | 0.35 ms | 12.0 ms | 14.0 ms | 不適用 | 3.64 / 7.25 MB |
|  | Decode 16-bit | macOS M1 | 0.22 ms | 5.4 ms | 9.1 ms | 179.3 ms | 23.04 / 26.68 MB |
|  | Stream | macOS M1 | 0.88 ms | 14.4 ms | 19.9 ms | 不適用 | 3.64 / 7.22 MB |
| 0.25 秒 Vorbis 音效 | Decode 16-bit | Linux x64 | 0.15 ms | 1.3 ms | 3.3 ms | 1.5 ms | 48 / 62 KB |
| 120 秒 PCM | Decode 16-bit | Linux x64 | 0.18 ms | 11.6 ms | 14.0 ms | 91.6 ms | 23.04 / 44.21 MB |
| 120 秒 Vorbis，LZMA bundle | Stream | Linux x64 | 0.14 ms | 366.0 ms | 371.3 ms | 不適用 | 3.64 / 7.25 MB |

峰值的來源：Decode 模式是 PCM 加上還沒釋放的壓縮串流；Stream 模式是重排容器當下 bank 與新串流並存的那段時間；PCM 的 Decode 是 21 MB 的 bank 加 23 MB 的 PCM，解完才放掉 bank。macOS 上 Stream 模式到 READY（14.4 ms）比 Decode 模式（5.4 ms）慢，原因沒有查。

**手機實機（device gate player）**：同一個 bundle 打進 Unity 6000.3.21f1 的 IL2CPP Development build，在 iPhone 11（A13，iOS 26.5，CoreAudio 128 frames @ 48 kHz，回報延遲 12.8 ms）與 Pixel 7a（Tensor G2，Android 17，AAudio 96 frames @ 48 kHz，回報延遲 14.5 ms）上經真實輸出裝置執行，每個素材 5 次（`logs/iphone11/gate.txt`、`logs/pixel7a/gate.txt`，2026-11-30 各跑一次的結果；player 由 commit `1462fd4` 建置）。「呼叫佔用主執行緒」是 `LoadClip` 那一個呼叫的時間，其餘欄位從呼叫開始算：

| 素材 | 模式 | 裝置 | 呼叫佔用主執行緒 | 到 READY | 第一個 frame 進混音（中位數／5 次最大） | 全部解完 | clip 記憶體（穩定／看到的峰值） |
|---|---|---|---|---|---|---|---|
| 120 秒 Vorbis | Decode 16-bit | iPhone 11 | 0.03 ms | 11.9 ms | 12.7 / 14.6 ms | 822.3 ms | 23.04 / 26.68 MB |
|  |  | Pixel 7a | 0.03 ms | 27.5 ms | 28.2 / 37.4 ms | 387.5 ms | 23.04 / 26.68 MB |
|  | Stream | iPhone 11 | 0.06 ms | 13.6 ms | 16.0 / 20.3 ms | 不適用 | 3.64 / 3.64 MB |
|  |  | Pixel 7a | 0.08 ms | 24.7 ms | 30.4 / 31.2 ms | 不適用 | 3.64 / 3.64 MB |
| 120 秒 MP3 | Decode 16-bit | iPhone 11 | 0.02 ms | 6.2 ms | 6.5 / 7.9 ms | 561.2 ms | 23.04 / 26.40 MB |
|  |  | Pixel 7a | 0.03 ms | 18.5 ms | 20.2 / 32.5 ms | 296.0 ms | 23.04 / 26.40 MB |
|  | Stream | iPhone 11 | 0.03 ms | 5.5 ms | 8.4 / 11.0 ms | 不適用 | 3.36 / 3.36 MB |
|  |  | Pixel 7a | 0.05 ms | 14.0 ms | 15.5 / 33.2 ms | 不適用 | 3.36 / 3.36 MB |
| 120 秒 ADPCM | Stream | iPhone 11 | 0.02 ms | 14.2 ms | 15.9 / 18.5 ms | 不適用 | 5.95 / 5.95 MB |
|  |  | Pixel 7a | 0.07 ms | 22.4 ms | 24.9 / 34.2 ms | 不適用 | 5.95 / 5.95 MB |
| 120 秒 PCM | Decode 16-bit | iPhone 11 | 0.02 ms | 14.6 ms | 16.2 / 18.1 ms | 361.1 ms | 23.04 / 44.21 MB |
|  |  | Pixel 7a | 0.03 ms | 54.1 ms | 54.5 / 68.3 ms | 187.3 ms | 23.04 / 44.21 MB |
| 0.25 秒 Vorbis 音效 | Decode 16-bit | iPhone 11 | 0.03 ms | 3.3 ms | 5.3 / 5.4 ms | 5.3 ms | 48 / 48 KB |
|  |  | Pixel 7a | 0.06 ms | 2.5 ms | 3.6 / 14.6 ms | 3.6 ms | 48 / 48 KB |

35 次載入（每支手機）`starved` 與 `xruns` 都是 0。記憶體是 UNAudio 自己的 `ClipMemoryBytes`，峰值是量測迴圈取樣看到的最大值，短於一個取樣間隔的峰值看不到（Stream 模式重排容器的那一段就沒有被看到）。Pixel 7a 另外有 `/proc` 的 RSS 差量：Decode 一首歌 19.5–25.8 MB，Stream 3.3–8.9 MB；iPhone 上沒有這個數字。

同一個 player 裡 Unity 自己載入同一批 clip（`AssetBundle.LoadAsset<AudioClip>`，各一次，給個量級；Development build 的 Unity 載入時間可能和正式版不同）：

| 素材 | Unity 的 Load Type | iPhone 11：`LoadAsset` 佔用主執行緒 | Pixel 7a | Unity 回報的記憶體 |
|---|---|---|---|---|
| 120 秒 Vorbis | Decompress On Load | 292.0 ms | 340.0 ms | 21.17 MB |
| 120 秒 Vorbis | Compressed In Memory | 1.8 ms | 5.0 ms | 3.61 MB |
| 120 秒 MP3 | Compressed In Memory | 1.1 ms | 2.4 ms | 3.36 MB |
| 120 秒 PCM | Decompress On Load | 15.7 ms | 23.6 ms | 21.17 MB |
| 0.25 秒 Vorbis 音效 | Decompress On Load | 0.9 ms | 1.0 ms | 44.9 KB |

怎麼讀：手機上的結論和桌機相同，呼叫本身不佔主執行緒（中位數 0.02–0.08 ms），一首 120 秒的歌 6.5–54.5 ms 後第一個 frame 進混音（各素材的中位數），Unity 的 Decompress On Load 則把主執行緒佔住 292–340 ms。但 **Decode 模式在背景把整首解完的時間，iPhone 11 上比 Unity 自己解還久**（Vorbis 822 ms 對 292 ms；Pixel 7a 是 387 ms 對 340 ms）。三個整首解碼都是這個型態（iPhone 11 對 Pixel 7a：822／387、561／296、361／187 ms），到 READY 與第一個 frame 卻是 iPhone 比較快，所以比較像背景 worker 的排程而不是解碼器本身：解碼 worker 在 Apple 平台設成 `QOS_CLASS_UTILITY`（`Native~/Source/Core/Platform.cpp`），這一級在 iPhone 上通常排到效率核心。這是從程式看到的設定，**沒有在手機上改設定驗證**。兩邊也不是同一件工作：UNAudio 的數字含重取樣到裝置的 48 kHz（23.04 MB 就是 120 秒 48 kHz 16-bit 立體聲），而且是一邊混音一邊在背景解；Unity 解成 44.1 kHz、解的時候主執行緒不能做別的事。播放不受影響（READY 之後就能播），但「全部解完才能做的事」（例如立刻 seek 到尾端）在 iPhone 上要等比較久。平台解碼器（AudioToolbox / MediaCodec）沒有在手機上量：gate player 用預設的 `Auto`，走的是內建解碼器。

**不可信的 bundle 最多花多少**：native 讀取把檔案當成不可信的輸入。每次 `Open`、每次讀一個 clip 各有一份解壓預算 `max(2 MB, 16 × 檔案大小)`（上限 4 GB；這一段的 MB 都是 2^20 bytes），超過就回 `UnsupportedFormat`，而且是在解壓那一段之前就拒絕。下表是刻意做到「剛好在預算內」的檔案在 Linux（Ryzen 9 5950X，Release）上實際花掉的時間，也就是同樣大小的檔案能被接受的最壞情況（`logs/linux/unpack_budget.txt`）：

| 檔案（LZMA，內容全是 0：最會膨脹的資料） | 檔案大小 | 預算 | 花掉的時間 | 行程記憶體峰值 |
|---|---|---|---|---|
| clip 物件排在 1.9 MB 的資料後面 | 0.6 KB | 2.0 MB | Open 3.8 ms | 6 MB |
| 一個 1.9 MB 的 clip | 0.6 KB | 2.0 MB | 讀 clip 5.8 ms | 8 MB |
| clip 物件排在 63 MB 的資料後面 | 4.0 MB | 64 MB | Open 94.7 ms | 6 MB |
| 一個 63 MB 的 clip | 4.0 MB | 64 MB | 讀 clip 130.1 ms | 70 MB |
| 248 MB 的資料後面一個 248 MB 的 clip | 32 MB | 512 MB | 讀 clip 904.4 ms | 263 MB |
| 一個 505 MB 的 clip | 32 MB | 512 MB | 讀 clip 1139.6 ms | 517 MB |

超過預算的對照檔全部被拒絕（同一個 log）。審查用的 480 KB 解成 3.4 GB 的檔在 0.1 ms 內被拒；開檔時被拒的檔裡最慢的是 lzma_many_files.bin，3.2 ms（它在被拒之前已經在預算內解了一部分）；讀 clip 時被拒的都在 0.1 ms 以內。這個上限是**每次呼叫**的：LZMA 區塊只能從頭解，所以一個 1 MB 的 LZMA 檔裡有 200 個 clip、每個都排在 14 MB 的資料後面時，每讀一個 clip 最多 26 ms，200 個全讀就是 3.6 秒。開檔本身只解一遍（同一個檔 19.0 ms；400 個 serialized file 擠在一個 LZMA 區塊的檔 20.5 ms）。這些都只在 Linux 桌機量過，手機上會更慢，沒有量。

## 建議

- **音效用 Decode + Int16**。解碼後播放幾乎零成本，記憶體是 `frames × 聲道 × 2 bytes`（3 秒立體聲 48 kHz 約 576 KB）。
- **音樂用 Stream**。每個串流 voice 約 16 × 1024 frames 的 ring（立體聲 float 約 128 KB）加一個解碼器，記憶體只放壓縮檔。四種格式的串流 seek 都是樣本精準的。
- **在載入畫面 `await clip.WhenLoaded`**。READY 就能播，但解碼還在進行時遇到 seek 到後段，未解碼的部分會播靜音。
- **大量載入時設 priority**，讓馬上要用的先解。
- **不要每幀 Play 同一個音效幾十次**：voice 有上限（預設 128），滿了會回 `NoFreeVoice`。
- **監看 `UNAudioEngine.GetStats()`**：`StarvedFrames` 不為 0 代表解碼或串流跟不上；`DeviceXRuns` 增加代表音訊執行緒趕不上裝置 period（可增大 `bufferFrames` 或在 Linux 啟用 `rtkit`／`rtprio`）；`CpuLoadPeak` 接近 1 代表 period 太短；`LateCommands` 增加代表排程時間給得太近（用 `EarliestScheduleFrame`）。
- **Linux 即時排程建議**：PipeWire 的資料執行緒優先權由 PipeWire `module-rt`／`rtkit` 管理。實戰環境建議啟用 `rtkit` 或在 `/etc/security/limits.d/` 授予 `rtprio` 額度，避免高 CPU 負載下的排程搶佔。
