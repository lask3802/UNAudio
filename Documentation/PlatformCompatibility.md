# 平台相容性

驗證程度分四級：**實機**（在真實硬體上播放並量測）、**模擬器 / 測試**（建置成功且 gtest 全過，模擬器上另外跑過實際輸出）、**僅編譯**、**未驗證**。下表反映目前分支（2.1.0 + Linux PipeWire 與跨平台實測）的狀態。

| 平台 | Backend | 編譯 | 自動化測試 | 實機 | 備註 |
|---|---|---|---|---|---|
| Windows x64 | WASAPI（IAudioClient3、shared / exclusive、event-driven、MMCSS "Pro Audio"、預設裝置切換） | ✅ MSVC 19.5x，SSE2 與純量（`UNAUDIO_SIMD=OFF`）兩種 | ✅ 93 gtest + 32 Unity EditMode | ✅ shared 與 exclusive（backend 自報延遲；物理聲學 loopback 未量測） | 熱插拔只用模擬通知測過 |
| Linux x64 | PipeWire（`dlopen("libpipewire-0.3.so.0")` 動態載入，全程序共用 `PwRuntime`，RT callback + `pw_stream_get_time_n` + `ticks`/overrun xrun 計數 + 斷線自動重連／ALSA 退回）優先，自動退回 ALSA（`snd_pcm_delay` 即時延遲回報、xrun 恢復） | ✅ GCC 16（本機）/ GCC 13（CI），0 warning，`UNAUDIO_PIPEWIRE=ON` 預設強制要求 `libpipewire-0.3>=0.3.50`，`readelf -d` 無 `libpipewire` 相依，version script 強制只匯出 36 個 `una_*` 符號（其餘 0 個） | ✅ 93 gtest（Release、ASan/UBSan、TSan 全 93/93 過，0 sanitizer 問題）+ `test_linux_pipewire.sh`（6 項回歸：符號表、PipeWire probe、F3 非獨佔、強制 ALSA、`dlopen` 失敗退回、F2 斷線恢復，Release 與 TSan 全過）+ ASan 10× Open/Close 0 B 洩漏 + 32 Unity EditMode + Linux Standalone Player | ✅ Omarchy Linux 7.2 / PipeWire 1.6.9 + Logitech G535 USB（非 RT `TS nice 0`）：PipeWire 256f backend 自報延遲 15.96 ms（128f 13.31 ms）、ALSA 退回 31.98 ms；數位 PipeWire monitor loopback 20/20 實測 1.14 ms p50（物理類比／聲學 loopback 未量測）；30 分鐘 CPU 負載 soak 結果見 [效能與延遲](PerformanceGuide.md) | 可用 `UNAUDIO_LINUX_BACKEND=pipewire\|alsa` 與 `UNAUDIO_ALSA_DEVICE` 覆寫 |
| macOS arm64 / x86_64 | CoreAudio AUHAL | ✅ Apple Clang（Mac mini M4），NEON 與 SSE2（Rosetta），0 warning | ✅ 兩種架構 93 gtest 全過；Unity EditMode 32/32 | ✅ M4 內建輸出：64-frame buffer，backend 自報延遲 7.40 ms、自報呈現＋排程 p50 7.85 ms（物理聲學 loopback 未量測） | universal dylib |
| iOS | CoreAudio RemoteIO + AVAudioSession | ✅ device（`arm64` 原生 + Unity 6000.3 IL2CPP）與 universal simulator（`arm64;x86_64`） | ✅ iPhone 11 實機 93/93 gtest；iOS 26.3 模擬器 93/93 gtest + 30 秒實測；iOS 18.3 模擬器 Unity IL2CPP App | ✅ iPhone 11（A13 Bionic，iOS 26.5）：RemoteIO 128f backend 自報延遲 12.77 ms / 自報呈現＋排程 p50 15.70 ms（64f 11.44 ms / 14.29 ms；物理聲學 loopback 未量測），60 秒 +15.1 ppm / DLL 步進誤差 p99 0.0006 ms / 0 starved（v3 `device_xruns` 於 iOS 實機待複測）；suspend/resume 與 Unity IL2CPP App（AssetBundle 直取無 `byte[]` 複製）全過 | 靜態函式庫（`__Internal`）；不修改 AVAudioSession category；Unity 6 模擬器 `baselib.a` 為 x86_64，模擬器外掛需為 universal |
| tvOS / visionOS | 同 iOS | ⚠️ 未編譯 | ❌ | ❌ | C# 端已用 `__Internal` |
| Android arm64-v8a / armeabi-v7a / x86_64 | Oboe 1.9.3（AAudio MMAP LowLatency，舊裝置退回 OpenSL ES） | ✅ NDK r27，三個 ABI 0 warning，version script 強制只匯出 36 個 `una_*` 符號（其餘 0 個） | ✅ Pixel 7a 93/93 gtest；Waydroid（Android 13 / API 33）x86_64 與 arm64（ndk_translation）93/93 gtest + 30 秒實測 + Unity IL2CPP APK | ✅ Google Pixel 7a（Tensor G2，Android 17 / API 37）：AAudio MMAP Shared/LowLatency burst 96（2.0 ms），backend 自報呈現＋排程 p50 13.64 ms（物理聲學 loopback 未量測），60 秒 +0.2 ppm / Oboe logcat 0 xrun；OpenSL ES 退回、Unity IL2CPP APK 與 30 分鐘 CPU 負載 soak 見 [效能與延遲](PerformanceGuide.md) | Waydroid 無 MMAP（burst 960 / 40 ms）；實機才走 MMAP LowLatency 路徑 |
| WebGL | — | — | — | — | 不支援（asmdef 已排除） |

## AssetBundle 裡的 AudioClip（native 讀取）

Unity 打包時不管 Load Type，都把 AudioClip 的音訊存成一個 **FSB5 bank**（FMOD 的容器），放在 bundle 的 `.resource` 節點；AudioClip 物件只記「哪個檔、offset、size」。三種 Load Type 存的資料逐位元組相同，差別只在 Unity 執行期怎麼用它。UNAudio 讀 bundle 目錄與物件表後直接取那一段。下表是 Unity 6000.3.21f1 實際打出來的 bundle 內容，以及 UNAudio 怎麼解：

| Unity 匯入的 Compression Format | bundle 裡實際的資料 | 內建解碼器（所有平台的預設） | 平台解碼器（`UNAudioDecoder.Platform` 才用） |
|---|---|---|---|
| PCM | FSB5 PCM16 | 原地讀 | 無 |
| ADPCM | FSB5 IMA ADPCM（每聲道 36 bytes 一個 block，64 frames） | 內建，原地解 | 無 |
| Vorbis | FSB5 Vorbis：沒有 Ogg 外殼，三個 Vorbis header 都拿掉，setup header 只留 CRC-32 | 從內嵌的 FMOD setup 表（161 組）還原 header、重排成標準 Ogg，交給 stb_vorbis | Android：MediaCodec |
| MP3（只有 Android / iOS 等行動平台有；Standalone 匯入時 Unity 自己改成 PCM） | FSB5 MPEG：每個 frame 後補零到 4 bytes | 去掉補零，交給 dr_mp3 | iOS / macOS：AudioToolbox；Android：MediaCodec |

**和 Unity 自己解出來的比對**（`AudioClip.GetData`，Decompress On Load 的 clip，Unity 在記憶體裡存成 16-bit）：PCM 與 ADPCM 逐 sample 相同（含 6 聲道）；Vorbis frame 數相同、延遲 0、最大誤差 5.3e-5（不到 2 個 16-bit LSB，來自 Unity 取整）；MP3 frame 數相同、延遲 0，但 Unity 的 MP3 解碼器不解 16 kHz 以上的頻段，UNAudio 解全頻（和 ffmpeg 一致到 2e-7），所以 44.1 / 48 kHz 的 MP3 聽起來高頻比 Unity 多。238 個 Vorbis 變體（8 種取樣率 × 單／立體聲 × quality 1–100，另含 5.1）的 setup CRC 全部在表內。

**為什麼預設不用平台解碼器**：這些格式在 Apple 與 Android 上都沒有可供應用程式取回 PCM 的硬體解碼，系統提供的也是軟體解碼器，而且比內建的慢。量到的數字：

| 環境 | 素材 | 內建 | 平台解碼器 | 對齊 |
|---|---|---|---|---|
| macOS 26.3，Apple M1 | 120 秒 44.1 kHz 立體聲 MP3 | dr_mp3 61.6 ms（1947× 即時） | AudioToolbox 154.9 ms（775×） | AudioToolbox 會扣掉 MP3 解碼器的 529 frames 延遲，輸出比 Unity 與內建解碼器早 529 frames；UNAudio 補回靜音後延遲 0。有 LAME tag 的 MPEG-2 檔對不齊（差 125 frames），這種檔一律退回內建 |
| Waydroid（Android 13，x86_64 容器，Ryzen 9 5950X） | 120 秒 44.1 kHz 立體聲 Vorbis | stb_vorbis 104.9 ms（1144×） | MediaCodec 688.9 ms（174×） | 延遲 0，frame 數相同（MediaCodec 輸出 16-bit） |
| 同上 | 120 秒 MP3 | 74.8 ms（1605×） | 412.6 ms（291×） | MediaCodec 也扣 529 frames，補回後延遲 0 |
| 同上 | 0.25 秒 Vorbis 音效 | 0.23 ms | 12.4 ms（另加建立 codec 1.7 ms） | 同上 |

MediaCodec 的數字是在 Waydroid 量的，**沒有在 Android 實機量過**（本輪 Pixel 7a 沒有接上）；iOS 的 AudioToolbox 只在 macOS 上執行過，iPhone 上**只有編譯**。另外，Decode 模式用平台解碼器、Stream 模式用內建解碼器時，同一個 clip 兩種模式的 sample 值會有解碼器取整等級的差異（時間對齊相同）。

**各平台的驗證程度（這個功能）**

| 平台 | 編譯 | 測試 | 備註 |
|---|---|---|---|
| Linux x64 | ✅ GCC 16 | ✅ 113 gtest（Release、ASan + UBSan、TSan）；Unity 6000.3.21f1 EditMode 36/36；Linux Standalone Player 對照量測 | bundle 由同一版 Unity 打包：LZ4、LZ4 + `AssetBundleStripUnityVersion`、LZMA、未壓縮、`DisableWriteTypeTree` |
| macOS arm64 | ✅ Apple Clang（Mac mini M1，macOS 26.3） | ✅ 113 gtest，含 AudioToolbox 對齊測試 | 讀的是 Android 與 Linux 目標的 bundle |
| Android x86_64 | ✅ NDK（android-23） | ✅ Waydroid（Android 13）113 gtest，含 MediaCodec 對齊測試 | 模擬環境 |
| Android arm64-v8a / armeabi-v7a | ✅ 僅編譯 | ❌ 未執行 | 實機未測 |
| iOS arm64 | ✅ 僅編譯（靜態函式庫，44 個 `una_*` 符號） | ❌ 未執行 | 實機未測；iOS 目標的 bundle 內容在 Linux 上驗證過（和 Android 目標相同的 codec） |
| Windows | ❌ 本輪未編譯 | ❌ | `UnityBundle.cpp` 的 Windows 讀檔分支（`_fseeki64`）沒有編譯過 |

**限制**

- **檔案內容不被信任**：bundle 與 bank 裡的每個大小與 offset 都先對照實際存在的壓縮資料再使用。損毀或惡意的檔案回 `UnsupportedFormat`／`IOError`，不會讀寫越界、卡住或一次配置大量記憶體（LZ4 區塊上限 64 MB 且不超過壓縮資料的 255 倍；LZMA 字典上限 256 MB，視窗與輸出緩衝區都隨實際解出的資料成長，一個 LZMA 區塊一次解完所有需要的範圍；物件表只讀 metadata 與 AudioClip／AssetBundle 物件，物件不得重疊、path id 不得重複、名稱上限 4096 bytes；type tree 的走訪有工作量預算）。這些是照兩輪獨立審查做出來的惡意檔案補的，每一項都有對應測試。
- **只測過 Unity 6000.3.21f1 打的 bundle**。讀取器只接受 serialized file 格式 22（Unity 2020 起使用的版本號），其他 Unity 版本打出來的 bundle 沒有驗證。
- **不支援**：加密的 bundle（Unity 中國版的加密旗標）、serialized file 格式不是 22 的 bundle、big-endian 目標、UnityWeb / UnityRaw 封裝、多聲道的 MP3 bank、tracker 格式（mod / xm…）、主機平台專用編碼（XMA、AT9、HEVAG 等）。遇到時載入回 `UnsupportedFormat`，不會當掉。
- **LZMA bundle**（`BuildAssetBundleOptions.None` 的預設）沒有隨機存取：讀一個 clip 要解掉排在它前面的全部資料。36 MB 的測試 bundle 中，取一首歌 LZ4 是 2.9 ms，LZMA 是 376.2 ms。
- **Stream 模式不從磁碟串流**：整份壓縮資料留在 native 記憶體（120 秒 Vorbis 約 3.6 MB），不像 Unity 的 Streaming Load Type 只留約 0.2 MB。
- **`UNAudioAssetBundles` 走 Unity 檔案系統的那條路**靠「bundle 內部檔名 = `CAB-` + bundle 名稱的 MD4」這個 `BuildPipeline.BuildAssetBundles` 的規則（實測 3 個 bundle 名稱都符合）；Scriptable Build Pipeline / Addressables 打的 bundle **沒有驗證**，不符合時 `CanReadNatively` 回 false。`UNAudioBundle.Open(path)` 不依賴這個規則。
- **Android StreamingAssets**（`jar:file://…apk!/assets/…`）的原地讀取只用自製的 zip 檔在 Linux 測過，**沒有在真的 APK 上跑過**。
- Vorbis 與 MP3 的 bank 在載入 worker 上重排成標準串流時，bank 與新串流會短暫並存（3.6 MB 的歌約 3 ms），`UNAudioStats.ClipMemoryBytes` 會反映這個峰值。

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
