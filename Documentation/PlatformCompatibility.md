# 平台相容性

驗證程度分四級：**實機**（在真實硬體上播放並量測）、**模擬器 / 測試**（建置成功且 gtest 全過，模擬器上另外跑過實際輸出）、**僅編譯**、**未驗證**。下表反映目前分支（2.1.0 + Linux PipeWire 與跨平台實測）的狀態。 表中「自動化測試」欄的 93 個 gtest 與 32 個 EditMode 是 API v3 那一版（加入 AssetBundle AudioClip 讀取之前）在各平台與裝置上的紀錄，這個分支沒有在 Windows 與實機上重跑；這個分支現在的測試數與跑過的平台見 [AssetBundle 裡的 AudioClip：權威報告](AssetBundleAudioClips.md) 第 2 節。

| 平台 | Backend | 編譯 | 自動化測試 | 實機 | 備註 |
|---|---|---|---|---|---|
| Windows x64 | WASAPI（IAudioClient3、shared / exclusive、event-driven、MMCSS "Pro Audio"、預設裝置切換） | ✅ MSVC 19.5x，SSE2 與純量（`UNAUDIO_SIMD=OFF`）兩種 | ✅ 93 gtest + 32 Unity EditMode | ✅ shared 與 exclusive（backend 自報延遲；物理聲學 loopback 未量測） | 熱插拔只用模擬通知測過 |
| Linux x64 | PipeWire（`dlopen("libpipewire-0.3.so.0")` 動態載入，全程序共用 `PwRuntime`，RT callback + `pw_stream_get_time_n` + `ticks`/overrun xrun 計數 + 斷線自動重連／ALSA 退回）優先，自動退回 ALSA（`snd_pcm_delay` 即時延遲回報、xrun 恢復） | ✅ GCC 16（本機）/ GCC 13（CI），0 warning，`UNAUDIO_PIPEWIRE=ON` 預設強制要求 `libpipewire-0.3>=0.3.50`，`readelf -d` 無 `libpipewire` 相依，version script 強制只匯出 44 個 `una_*` 符號（其餘 0 個） | ✅ 93 gtest（Release、ASan/UBSan、TSan 全 93/93 過，0 sanitizer 問題）+ `test_linux_pipewire.sh`（6 項回歸：符號表、PipeWire probe、F3 非獨佔、強制 ALSA、`dlopen` 失敗退回、F2 斷線恢復，Release 與 TSan 全過）+ ASan 10× Open/Close 0 B 洩漏 + 32 Unity EditMode + Linux Standalone Player | ✅ Omarchy Linux 7.2 / PipeWire 1.6.9 + Logitech G535 USB（非 RT `TS nice 0`）：PipeWire 256f backend 自報延遲 15.96 ms（128f 13.31 ms）、ALSA 退回 31.98 ms；數位 PipeWire monitor loopback 20/20 實測 1.14 ms p50（物理類比／聲學 loopback 未量測）；30 分鐘 CPU 負載 soak 結果見 [效能與延遲](PerformanceGuide.md) | 可用 `UNAUDIO_LINUX_BACKEND=pipewire\|alsa` 與 `UNAUDIO_ALSA_DEVICE` 覆寫 |
| macOS arm64 / x86_64 | CoreAudio AUHAL | ✅ Apple Clang（Mac mini M4），NEON 與 SSE2（Rosetta），0 warning | ✅ 兩種架構 93 gtest 全過；Unity EditMode 32/32 | ✅ M4 內建輸出：64-frame buffer，backend 自報延遲 7.40 ms、自報呈現＋排程 p50 7.85 ms（物理聲學 loopback 未量測） | universal dylib |
| iOS | CoreAudio RemoteIO + AVAudioSession | ✅ device（`arm64` 原生 + Unity 6000.3 IL2CPP）與 universal simulator（`arm64;x86_64`） | ✅ iPhone 11 實機 93/93 gtest；iOS 26.3 模擬器 93/93 gtest + 30 秒實測；iOS 18.3 模擬器 Unity IL2CPP App | ✅ iPhone 11（A13 Bionic，iOS 26.5）：RemoteIO 128f backend 自報延遲 12.77 ms / 自報呈現＋排程 p50 15.70 ms（64f 11.44 ms / 14.29 ms；物理聲學 loopback 未量測），60 秒 +15.1 ppm / DLL 步進誤差 p99 0.0006 ms / 0 starved（v3 `device_xruns` 於 iOS 實機待複測）；suspend/resume 與 Unity IL2CPP App（AssetBundle 直取無 `byte[]` 複製）全過 | 靜態函式庫（`__Internal`）；不修改 AVAudioSession category；Unity 6 模擬器 `baselib.a` 為 x86_64，模擬器外掛需為 universal |
| tvOS / visionOS | 同 iOS | ⚠️ 未編譯 | ❌ | ❌ | C# 端已用 `__Internal` |
| Android arm64-v8a / armeabi-v7a / x86_64 | Oboe 1.9.3（AAudio MMAP LowLatency，舊裝置退回 OpenSL ES） | ✅ NDK r27，三個 ABI 0 warning，version script 強制只匯出 44 個 `una_*` 符號（其餘 0 個） | ✅ Pixel 7a 93/93 gtest；Waydroid（Android 13 / API 33）x86_64 與 arm64（ndk_translation）93/93 gtest + 30 秒實測 + Unity IL2CPP APK | ✅ Google Pixel 7a（Tensor G2，Android 17 / API 37）：AAudio MMAP Shared/LowLatency burst 96（2.0 ms），backend 自報呈現＋排程 p50 13.64 ms（物理聲學 loopback 未量測），60 秒 +0.2 ppm / Oboe logcat 0 xrun；OpenSL ES 退回、Unity IL2CPP APK 與 30 分鐘 CPU 負載 soak 見 [效能與延遲](PerformanceGuide.md) | Waydroid 無 MMAP（burst 960 / 40 ms）；實機才走 MMAP LowLatency 路徑 |
| WebGL | — | — | — | — | 不支援（asmdef 已排除） |

## AssetBundle 裡的 AudioClip（native 讀取）

這個功能讀得了哪些格式、和 Unity 解碼結果的比對、為什麼預設不用平台解碼器、各平台的驗證程度與限制，全部寫在 [AssetBundle 裡的 AudioClip：權威報告](AssetBundleAudioClips.md) 的第 2 節與第 6 節，這裡不重抄。

## 已知限制

- **取樣率**：Apple 平台一律用硬體取樣率；WASAPI exclusive 會優先嘗試指定的取樣率；Android 指定取樣率時會經過 Oboe 的重取樣器；Linux PipeWire 預設跟隨系統 graph 取樣率（通常 48 kHz）。
- **聲道**：mixer 輸出立體聲；裝置聲道較多時其餘聲道補零。來源超過 2 聲道時在解碼階段 downmix。
- **格式**：32-bit 立體聲 FLAC 在 Open 時拒絕（side 聲道需要 33 bit，dr_flac 解不了）。MP3 與 WAV 的中段損毀不會回報，Vorbis 只有損毀到 page 解不開時才回報；各格式能偵測到的損毀見 [API 參考](API.md)。
- **串流 voice starvation 時間軸偏移**：串流 voice 若發生 starvation（背景解碼或串流補資料跟不上），播放位置會在靜音期間停住，之後會持續與參考時間軸之間保有該段偏移。對時間敏感的音樂遊戲請監看 `UNAudioEngine.VoiceStarved` 事件與 `UNAudioStats.StarvedFrames`。
- **物理聲學／類比 loopback 延遲（未量測）**：目前各平台實機延遲均為 backend 自報呈現時間加上排程延遲（已於 Linux PipeWire 數位 monitor 驗證 `una_device_probe loopback` 20/20 次偵測、1.14 ms p50），但物理類比線或喇叭→麥克風聲學 loopback 延遲**尚未量測**（缺乏 3.5mm TRS 回環線／外放環境）。任何未被 OS 回報的硬體編解碼延遲（例如藍牙、USB 無線收發器、DAC 濾波）需以實機校準扣除。
- **Linux Backend 選擇、斷線恢復與即時排程**：
  - 建置時預設開啟 `-DUNAUDIO_PIPEWIRE=ON`（要求 `libpipewire-0.3-dev >= 0.3.50`，缺少時 CMake 以 `FATAL_ERROR` 失敗；純 ALSA 建置請傳 `-DUNAUDIO_PIPEWIRE=OFF`）。
  - 執行期透過 `dlopen("libpipewire-0.3.so.0")` 載入，無執行期硬相依；無 PipeWire daemon 或函式庫時自動退回 ALSA。設定 `UNAUDIO_LINUX_BACKEND=alsa` 或 `pipewire` 可強制指定；ALSA 可用 `UNAUDIO_ALSA_DEVICE` 指定裝置（預設 `"default"`）。
  - PipeWire 預設 period 為 256 frames；設 `exclusive = true` 在 PipeWire 上僅請求 128-frame 共用 graph quantum（`node.latency`），**不設定 `PW_STREAM_FLAG_EXCLUSIVE`**，因此不會鎖死 Discord、瀏覽器等其他應用程式的音訊輸出。
  - PipeWire 核心錯誤或串流斷線（daemon / session manager 重啟、client 被銷毀）時，`LinuxDevice` 會發出 `UNA_EVENT_DEVICE_LOST`（`UNAudioEngine.DeviceLost`），拆掉失效串流、快速重試 PipeWire 3 次，若仍失敗則自動退回 ALSA，恢復後發出 `OnDeviceChanged` 並續播。
  - PipeWire 的資料執行緒優先權交由 PipeWire `module-rt`／`rtkit` 管理（UNAudio 不在 callback 內強改 `SCHED_FIFO`）。本機實測環境未啟用 `rtkit` 且 `ulimit -r = 0`（音訊執行緒為非 RT `TS nice 0`）；建議 Linux 實戰部署環境啟用 `rtkit` 或授予使用者 `rtprio` 額度以提升重負載下的抗抖動能力。
- **iOS 啟動時無法啟用 audio session**（例如通話中）：backend 回報成功並在背景重試。
- **App 進入背景**：Unity 層在 `OnApplicationPause(true)` 時呼叫 `una_set_suspended(1)` 停止輸出，回到前景再恢復（`UNAudioEngine.SuspendWhenPaused`）。Linux（PipeWire / ALSA）、Android Pixel 7a 實機、Waydroid、iOS 26.3 模擬器與 iOS 實機（iPhone 11，resume 10.7 ms）均驗證過 suspend/resume：恢復後 clock 重新 anchor 一次，之後穩定無 starved。
- **Android 的輸出延遲**：AAudio 回報 timestamp 後，backend 才把實測延遲帶進 `UNAudioEngine.Device.LatencyFrames` 與 audible time，啟動後約 0.09–0.2 秒內完成（Pixel 7a 實測約 0.09–0.12 s 穩定）。OpenSL ES 沒有 timestamp，`LatencyFrames` 只是 buffer 大小（Pixel 7a 實測 8.00 ms），比實際延遲低，audible time 會偏早。timestamp 長時間對不上時（抖動很大的 HAL），backend 等 2 秒後改用未經確認的 anchor。
- **Android 模擬器（Waydroid / AVD）**：模擬器皆不給 FAST / MMAP 路徑。本機 Waydroid（Android 13）經 PipeWire 走 AAudio Shared/None（burst 960、延遲 40.00 ms、首音 p50 26.07 ms，穩定無成長）；Android Studio AVD 模擬器的輸出延遲會隨開機時間增長（實測 105 ms 長到 880 ms）。兩者的延遲與 CPU 數字都不代表實機，請以實機量測為準。
- **Android plugin 的 `.meta`**：Unity 6 只認 map 格式的 `platformData`（見 README 的安裝步驟）；list 格式會讓 `.so` 不被打進 APK。
- **iOS 模擬器架構（Unity 6）**：Unity 6000.3 預設的 iOS Simulator `baselib.a` 為 `x86_64`，在 Apple Silicon 上需提供 `arm64;x86_64` universal 的模擬器 `libUNAudio.a`，並在支援 Rosetta x86_64 的 iOS 18.x Simulator 執行（iOS 26.x Simulator 僅跑原生 arm64）。
- **Sanitizer 下的時序測試**：已修正 `test_formats.cpp` / `test_stream.cpp` 在 `ManualEngine` 下於 seek 命令尚未排進 mixer 前就開始 sleep 的競態問題，Linux ASan + UBSan 93/93 全過，TSan 在無外部重負載時亦達 93/93 全過、0 data race。
- **藍牙裝置**：系統回報的延遲不一定包含編碼延遲，audible time 會偏早；請提供遊戲內校準。
- **Unity 內建音訊**：UNAudio 與 Unity 的 AudioSource 各自開輸出串流，可以並存；exclusive 模式下 Unity 的聲音可能無法輸出（Windows）。
