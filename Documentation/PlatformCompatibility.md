# 平台相容性

驗證程度分四級：**實機**（在真實硬體上播放並量測）、**模擬器 / 測試**（建置成功且 gtest 全過，模擬器上另外跑過實際輸出）、**僅編譯**、**未驗證**。下表反映目前分支（2.1.0 + Linux PipeWire 與跨平台實測）的狀態。

| 平台 | Backend | 編譯 | 自動化測試 | 實機 | 備註 |
|---|---|---|---|---|---|
| Windows x64 | WASAPI（IAudioClient3、shared / exclusive、event-driven、MMCSS "Pro Audio"、預設裝置切換） | ✅ MSVC 19.5x，SSE2 與純量（`UNAUDIO_SIMD=OFF`）兩種 | ✅ 93 gtest + 32 Unity EditMode | ✅ shared 與 exclusive | 熱插拔只用模擬通知測過 |
| Linux x64 | PipeWire（`dlopen("libpipewire-0.3.so.0")` 動態載入，無執行期硬相依，RT callback + `pw_stream_get_time_n`）優先，自動退回 ALSA（`snd_pcm_delay` 即時延遲回報、xrun 恢復） | ✅ GCC 16（本機）/ GCC 13（CI），0 warning，`ldd` 無 `libpipewire` 相依，只匯出 36 個 `una_` 符號 | ✅ 93 gtest（Release、ASan/UBSan、TSan 全 93/93 過，0 sanitizer 問題）+ 32 Unity EditMode + Linux Standalone Player | ✅ Omarchy Linux 7.2 / PipeWire 1.6.9 + Logitech G535 USB：PipeWire 256f 延遲 15.96 ms（128f 13.31 ms）、ALSA 退回 31.98 ms；60 秒 0 xrun / 0 starved | 可用 `UNAUDIO_LINUX_BACKEND=pipewire\|alsa` 與 `UNAUDIO_ALSA_DEVICE` 覆寫 |
| macOS arm64 / x86_64 | CoreAudio AUHAL | ✅ Apple Clang（Mac mini M4），NEON 與 SSE2（Rosetta），0 warning | ✅ 兩種架構 93 gtest 全過；Unity EditMode 32/32 | ✅ M4 內建輸出：64-frame buffer，輸出延遲 7.40 ms，首音 p50 7.85 ms | universal dylib |
| iOS | CoreAudio RemoteIO + AVAudioSession | ✅ device（`arm64` 原生 + Unity 6000.3 IL2CPP）與 universal simulator（`arm64;x86_64`） | ✅ iPhone 11 實機 93/93 gtest；iOS 26.3 模擬器 93/93 gtest + 30 秒實測；iOS 18.3 模擬器 Unity IL2CPP App | ✅ iPhone 11（A13 Bionic，iOS 26.5）：RemoteIO 128f 輸出延遲 12.77 ms / 首音 p50 15.70 ms（64f 11.44 ms / 首音 14.29 ms），60 秒 +15.1 ppm / jitter 0.0006 ms / 0 starved；suspend/resume 與 Unity IL2CPP App（0 B GC）全過 | 靜態函式庫（`__Internal`）；不修改 AVAudioSession category；Unity 6 模擬器 `baselib.a` 為 x86_64，模擬器外掛需為 universal |
| tvOS / visionOS | 同 iOS | ⚠️ 未編譯 | ❌ | ❌ | C# 端已用 `__Internal` |
| Android arm64-v8a / armeabi-v7a / x86_64 | Oboe 1.9.3（AAudio MMAP LowLatency，舊裝置退回 OpenSL ES） | ✅ NDK r27，三個 ABI 0 warning，只匯出 36 個 `una_` 符號 | ✅ Pixel 7a 93/93 gtest；Waydroid（Android 13 / API 33）x86_64 與 arm64（ndk_translation）93/93 gtest + 30 秒實測 + Unity IL2CPP APK | ✅ Google Pixel 7a（Tensor G2，Android 17 / API 37）：AAudio MMAP Shared/LowLatency burst 96（2.0 ms），首音 p50 13.64 ms，60 秒 +0.2 ppm / 0 xrun；OpenSL ES 退回與 Unity IL2CPP APK 全過 | Waydroid 無 MMAP（burst 960 / 40 ms）；實機才走 MMAP LowLatency 路徑 |
| WebGL | — | — | — | — | 不支援（asmdef 已排除） |

## 已知限制

- **取樣率**：Apple 平台一律用硬體取樣率；WASAPI exclusive 會優先嘗試指定的取樣率；Android 指定取樣率時會經過 Oboe 的重取樣器；Linux PipeWire 預設跟隨系統 graph 取樣率（通常 48 kHz）。
- **聲道**：mixer 輸出立體聲；裝置聲道較多時其餘聲道補零。來源超過 2 聲道時在解碼階段 downmix。
- **格式**：32-bit 立體聲 FLAC 在 Open 時拒絕（side 聲道需要 33 bit，dr_flac 解不了）。MP3 與 WAV 的中段損毀不會回報，Vorbis 只有損毀到 page 解不開時才回報；各格式能偵測到的損毀見 [API 參考](API.md)。
- **Linux Backend 選擇與環境變數**：預設先動態載入 `libpipewire-0.3.so.0` 連線 PipeWire；無 PipeWire daemon 或未安裝函式庫時自動退回 ALSA。設定 `UNAUDIO_LINUX_BACKEND=alsa` 或 `pipewire` 可強制指定；ALSA 可用 `UNAUDIO_ALSA_DEVICE` 指定裝置名稱（預設 `"default"`）。PipeWire 預設 period 為 256 frames（在常見 256-quantum 系統上免去 USB sink DLL 重新鎖定與高負載排程壓力）；設 `exclusive = true` 或明確傳入 `bufferFrames`（例如 128）可取得更低延遲。
- **iOS 啟動時無法啟用 audio session**（例如通話中）：backend 回報成功並在背景重試。
- **App 進入背景**：Unity 層在 `OnApplicationPause(true)` 時呼叫 `una_set_suspended(1)` 停止輸出，回到前景再恢復（`UNAudioEngine.SuspendWhenPaused`）。Linux（PipeWire / ALSA）、Android Pixel 7a 實機、Waydroid、iOS 26.3 模擬器與 iOS 實機（iPhone 11，resume 10.7 ms）均驗證過 suspend/resume：恢復後 clock 重新 anchor 一次，之後穩定無 starved。
- **Android 的輸出延遲**：AAudio 回報 timestamp 後，backend 才把實測延遲帶進 `UNAudioEngine.Device.LatencyFrames` 與 audible time，啟動後約 0.09–0.2 秒內完成（Pixel 7a 實測約 0.09–0.12 s 穩定）。OpenSL ES 沒有 timestamp，`LatencyFrames` 只是 buffer 大小（Pixel 7a 實測 8.00 ms），比實際延遲低，audible time 會偏早。timestamp 長時間對不上時（抖動很大的 HAL），backend 等 2 秒後改用未經確認的 anchor。
- **Android 模擬器（Waydroid / AVD）**：模擬器皆不給 FAST / MMAP 路徑。本機 Waydroid（Android 13）經 PipeWire 走 AAudio Shared/None（burst 960、延遲 40.00 ms、首音 p50 26.07 ms，穩定無成長）；Android Studio AVD 模擬器的輸出延遲會隨開機時間增長（實測 105 ms 長到 880 ms）。兩者的延遲與 CPU 數字都不代表實機，請以實機量測為準。
- **Android plugin 的 `.meta`**：Unity 6 只認 map 格式的 `platformData`（見 README 的安裝步驟）；list 格式會讓 `.so` 不被打進 APK。
- **iOS 模擬器架構（Unity 6）**：Unity 6000.3 預設的 iOS Simulator `baselib.a` 為 `x86_64`，在 Apple Silicon 上需提供 `arm64;x86_64` universal 的模擬器 `libUNAudio.a`，並在支援 Rosetta x86_64 的 iOS 18.x Simulator 執行（iOS 26.x Simulator 僅跑原生 arm64）。
- **Sanitizer 下的時序測試**：已修正 `test_formats.cpp` / `test_stream.cpp` 在 `ManualEngine` 下於 seek 命令尚未排進 mixer 前就開始 sleep 的競態問題，Linux ASan + UBSan 93/93 全過，TSan 在無外部重負載時亦達 93/93 全過、0 data race。
- **藍牙裝置**：系統回報的延遲不一定包含編碼延遲，audible time 會偏早；請提供遊戲內校準。
- **Unity 內建音訊**：UNAudio 與 Unity 的 AudioSource 各自開輸出串流，可以並存；exclusive 模式下 Unity 的聲音可能無法輸出（Windows）。
