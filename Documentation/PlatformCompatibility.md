# 平台相容性

驗證程度分四級：**實機**（在真實硬體上播放並量測）、**模擬器 / 測試**（建置成功且 gtest 全過，模擬器上另外跑過實際輸出）、**僅編譯**、**未驗證**。下表反映目前分支（2.1.0 + Linux PipeWire 與跨平台實測）的狀態。 表中「自動化測試」欄的 93 個 gtest 與 32 個 EditMode 是 API v3 那一版（加入 AssetBundle AudioClip 讀取之前）在各平台與裝置上的紀錄，這個分支沒有在 Windows 與實機上重跑；這個分支現在的測試數與跑過的平台見下方「各平台的驗證程度（這個功能）」。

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

Unity 打包時不管 Load Type，都把 AudioClip 的音訊存成一個 **FSB5 bank**（FMOD 的容器），放在 bundle 的 `.resource` 節點；AudioClip 物件只記「哪個檔、offset、size」。三種 Load Type 存的音訊資料相同（整個 bank 只有 header 裡 offset 36–43 的 8 bytes 不同，是 FMOD 的雜湊欄位；`logs/linux/loadtype_banks.txt`），差別只在 Unity 執行期怎麼用它。UNAudio 讀 bundle 目錄與物件表後直接取那一段。下表是 Unity 6000.3.21f1 實際打出來的 bundle 內容，以及 UNAudio 怎麼解：

| Unity 匯入的 Compression Format | bundle 裡實際的資料 | 內建解碼器（所有平台的預設） | 平台解碼器（`UNAudioDecoder.Platform` 才用） |
|---|---|---|---|
| PCM | FSB5 PCM16 | 原地讀 | 無 |
| ADPCM | FSB5 IMA ADPCM（每聲道 36 bytes 一個 block，64 frames） | 內建，原地解 | 無 |
| Vorbis | FSB5 Vorbis：沒有 Ogg 外殼，三個 Vorbis header 都拿掉，setup header 只留 CRC-32 | 從內嵌的 FMOD setup 表（161 組）還原 header、重排成標準 Ogg，交給 stb_vorbis | Android：MediaCodec |
| MP3（只有 Android / iOS 等行動平台有；Standalone 匯入時 Unity 自己改成 PCM） | FSB5 MPEG：每個 frame 後補零到 4 bytes | 去掉補零，交給 dr_mp3 | iOS / macOS：AudioToolbox；Android：MediaCodec |

**和 Unity 自己解出來的比對**（`AudioClip.GetData`；Linux 與 Android 目標各兩個 bundle，`logs/linux/accuracy_vs_unity.txt`）：frame 數全部相同、互相關對齊的延遲全部是 0。PCM（18 個 clip）與 ADPCM（12 個）換成 16-bit 後逐 sample 相同，含 6 聲道。Vorbis（12 個）最大誤差 5.3e-5，訊雜比最低 75.2 dB；Unity 的 Decompress On Load 在記憶體裡是 16-bit，這個誤差不到 2 個 LSB。MP3（4 個，只有行動平台有）的 sample 值和 Unity 差很多（最大 3.3e-2）：48 kHz 單聲道的測試 clip 裡，Unity 解出來的 16–22 kHz 三個頻段比 UNAudio 低 23–33 dB，而 UNAudio 和 ffmpeg 各頻段的能量相同（`logs/linux/mp3_bands.txt`；22 kHz 以上兩邊都只剩雜訊底，立體聲沒有另外分析）。UNAudio 的 MP3 解碼器和 ffmpeg 的 sample 值差在 3.6e-7 以內，這是 repo 裡 5 個 MP3 測試檔的結果，不是 bundle 裡的 clip（`tests_release.log` 的 `max |ours - ffmpeg|`）。所以 44.1 / 48 kHz 的 MP3 聽起來高頻會比 Unity 多。

**Vorbis 的各種編碼設定**：238 個變體（Unity 實際存下來的 8 種取樣率 8000 / 11000 / 16000 / 22050 / 24000 / 32000 / 44100 / 48000，單聲道、立體聲與 5.1，quality 1–100）在 Linux 與 Android 目標各解一次，全部解得出來、frame 數等於 `AudioClip.length × 取樣率`、和原始訊號對齊的延遲 0（相關係數最低 0.667；`logs/linux/vorbis_variants.txt`）。Unity 會改取樣率：要求 11025 存成 11000，96000 與 192000 存成 48000。

**為什麼預設不用平台解碼器**：這些格式在 Apple 與 Android 上都沒有可供應用程式取回 PCM 的硬體解碼，系統提供的也是軟體解碼器，而且比內建的慢。量到的數字：

| 環境 | 素材 | 內建 | 平台解碼器 | 對齊 |
|---|---|---|---|---|
| macOS 26.3，Apple M1 | 120 秒 44.1 kHz 立體聲 MP3 | dr_mp3 61.7 ms（1946× 即時） | AudioToolbox 154.8 ms（775×） | AudioToolbox 交出的 PCM 比內建解碼器少開頭的 529 frames（MP3 解碼器的延遲；529 是程式裡的常數，沒有另外的 log），UNAudio 補回 529 frames 靜音；補完之後的對齊由 `PlatformDecoder.KeepsTheBuiltInTimeline` 測試檢查。帶 LAME tag 的 MPEG-2 檔時間軸對不上，這種檔一律退回內建 |
| Waydroid（Android 13，x86_64 容器，Ryzen 9 5950X） | 120 秒 44.1 kHz 立體聲 Vorbis | stb_vorbis 103.2 ms（1163×） | MediaCodec 580.4 ms（207×） | frame 數相同，對齊由同一個測試檢查（MediaCodec 輸出 16-bit） |
| 同上 | 120 秒 MP3 | 72.5 ms（1656×） | 352.2 ms（341×） | MediaCodec 同樣少 529 frames，同樣補回 |
| 同上 | 0.25 秒 Vorbis 音效 | 0.23 ms | 12.4 ms（另加建立 codec 1.5 ms） | 同上 |

原始資料是 `logs/macos_m1/native_bench.txt` 與 `logs/waydroid/native_bench.txt` 裡 `decoder=AudioToolbox`／`MediaCodec`／`built-in` 的列。換算成倍數：AudioToolbox 慢 2.5 倍；MediaCodec 解長的 Vorbis 慢 5.6 倍、MP3 慢 4.9 倍，0.25 秒的音效慢 53 倍（每個 clip 都要付一次固定的啟動成本）。

MediaCodec 的數字是在 Waydroid 量的，**沒有在 Android 實機量過**；iOS 的 AudioToolbox 只在 macOS 上執行過，**沒有在 iPhone 上執行過**（在 Pixel 7a 與 iPhone 11 上跑的 gate player 用預設的 `Auto`，走內建解碼器）。另外，Decode 模式用平台解碼器、Stream 模式用內建解碼器時，同一個 clip 兩種模式的 sample 值會有解碼器取整等級的差異（時間對齊相同）。

**各平台的驗證程度（這個功能）**

全部在 commit `1462fd4` 上執行，log 在 `Native~/Measurements/logs`。兩支手機上的 gate player 也是由 `1462fd4` 建置，在 2026-11-30 執行。

| 平台 | 編譯 | 測試 | log | 備註 |
|---|---|---|---|---|
| Linux x64 | ✅ GCC 16.2 | ✅ 129 個 gtest：Release、ASan + UBSan（另加 `float-cast-overflow`）、TSan 各 129/129，sanitizer 沒有報告；Unity 6000.3.21f1 EditMode 37/37；Linux Standalone Player 對照量測；Linux Player 跑 gate（Unity 快取 → VFS、與 `GetData` 比對） | `linux/tests_*.log`、`linux/editmode.txt`、`linux/unity_player_bench.txt`、`linux/gate_linux_player.txt` | bundle 由同一版 Unity 打包：LZ4、LZ4 + `AssetBundleStripUnityVersion`、LZMA、未壓縮、`DisableWriteTypeTree` |
| macOS arm64 | ✅ Apple Clang 21（Mac mini M1，macOS 26.3） | ✅ Release 129/129，含 AudioToolbox 對齊測試；clang 的 ASan + UBSan（含 `float-cast-overflow`）129/129，沒有報告 | `macos_m1/tests_release.log`、`macos_m1/tests_asan_ubsan.log` | 讀的是 Android 與 Linux 目標的 bundle |
| Android x86_64 | ✅ NDK（android-23） | ✅ Waydroid（Android 13）129/129，含 MediaCodec 對齊測試（native 測試程式，從 shell 執行） | `waydroid/tests_release.log` | 模擬環境，不是手機；Unity App 沒有在上面跑 |
| Android arm64-v8a / armeabi-v7a | ✅ 編譯（各 44 個 `una_*` 符號、0 個其他符號）；arm64-v8a 與 x86_64 另打進一個 Unity IL2CPP 的 APK | ✅ arm64-v8a：gate player 在 Pixel 7a（Android 17）上跑完，28/28 個 clip 經 native 載入、frame 數與 Unity 相同、Unity 沒有建立 AudioClip；4 個逐 sample 比對（PCM、ADPCM 相同，Vorbis 相對誤差 1.19e-4，MP3 5.57e-2，見上方 MP3 一段）；經 AAudio 載入 35 次，0 xrun、0 starved。❌ gtest 沒有在手機上跑；armeabi-v7a 未執行 | `android_build/symbols.txt`、`android_build/apk_jar_probe.txt`、`pixel7a/gate.txt` | 一支手機、一次執行。APK 裡沒有副檔名的 bundle 讀不了（預期，見下方 APK 一條），`.bundle` 讀得到 |
| iOS arm64 | ✅ 編譯（靜態函式庫，44 個 `una_*` 符號）；Unity 匯出的 Xcode 專案（IL2CPP）簽章後裝到手機 | ✅ gate player 在 iPhone 11（iOS 26.5）上跑完，28/28 個 clip 經 native 載入、frame 數與 Unity 相同、Unity 沒有建立 AudioClip；4 個逐 sample 比對的結果和 Pixel 7a 相同；經 CoreAudio 載入 35 次，0 xrun、0 starved。❌ gtest 沒有在手機上跑 | `macos_m1/ios_build.log`、`macos_m1/gate_ios_unsigned_build.txt`、`iphone11/gate.txt` | 一支手機、一次執行；記憶體只有 UNAudio 自己的計數。**未解的觀察**：9 次不帶 console 的全新安裝後啟動裡有 2 次，App 的行程在、過了 50 秒以上沒有寫出結果（其中一次看過容器：有 Metal 快取、沒有 Unity 的 bundle 快取，也就是停在畫面起來之後、下載 bundle 之前，這一段包含 UNAudio 引擎初始化）。停在哪一行沒有查到，系統對話框與引擎初始化卡住都不能排除。重新啟動後兩次都跑完；8 次帶 console 的啟動沒有發生。腳本遇到時會重啟一次把數字拿回來，但以 exit 3 結束、不算通過（結果檔頭記 `started_once_more=yes`） |
| Windows | ❌ 未編譯 | ❌ | 無 | `UnityBundle.cpp` 的 Windows 讀檔分支（`_fseeki64`）沒有編譯過 |

**限制**

- **bundle 與 bank 被當成不可信的輸入，但這不是證明過的保證**。做了什麼：
  - 每個大小與 offset 都先對照實際存在的資料再使用；LZ4 區塊上限 64 MB 且不超過壓縮資料的 255 倍；LZMA 字典上限 256 MB，視窗與輸出緩衝區隨實際解出的資料成長；名稱上限 4096 bytes；一個 clip 的 bank 上限 512 MB；archive 的 node 不得重疊、物件不得重疊、path id 不得重複；type tree 的走訪有工作量預算（每個 serialized file 一份）。
  - 每次 `Open`、每次讀一個 clip 各有一份**解壓預算** `max(2 MB, 16 × 檔案大小)`，上限 4 GB，LZ4 與 LZMA 解出的每個 byte 都算（LZMA 為了走到目標而解掉的也算）；超過就在解壓那一段之前回 `UnsupportedFormat`。所以一次呼叫的時間與記憶體跟檔案大小成正比，不會是「小檔案換來幾 GB」；它**不保證**大檔案很快，也不限制你呼叫幾次。實測的最壞情況見 [效能與延遲](PerformanceGuide.md) 的「不可信的 bundle 最多花多少」。
  - 這條預算會擋掉一種合法內容：整個 bundle 壓縮率超過 16:1 且解開超過 2 MB 的（例如幾乎全是數位靜音的 PCM / ADPCM clip）。遇到時 `Open` 或載入回 `UnsupportedFormat`（和損毀檔是同一個錯誤碼，分不出來），請改用 `UNAudioAssetBundles`（由 Unity 解壓）或把該 clip 匯入成 Vorbis。這是從程式推出來的條件，沒有用 Unity 實際打一個靜音 PCM 的 bundle 驗證。
  - Vorbis 的 seek：stb_vorbis 原本只用 assert 檢查 seek 之後的狀態，Release build 沒有 assert，損毀的資料會讓它讀寫越界；這些檢查已改成執行期檢查（seek 失敗時 decoder 回到開頭）。
  - 驗證到什麼程度：審查做出來的惡意檔與 fuzz 找到的損毀檔都成了測試（`Native~/Tests/fixtures` 的 `hostile_*`、`damaged_*`、`lzma_*`，其餘在測試裡現做），在 ASan + UBSan 下通過；另外用變異 fuzzer 跑了 bundle 模式 36.1 萬個輸入、bank 模式 37.3 萬個、一般 Ogg 檔 121.0 萬個（32.5 萬個任意位元組變異、88.5 萬個只變異 Vorbis header），以及由產生器逐欄寫出的 Vorbis 串流 108.0 萬個（其中 45.7 萬個開得起來並解出音訊）；共 12 個行程各 480 秒，10 個是 ASan + UBSan，2 個是不帶 sanitizer、逐一量記憶體峰值的 Release 版。沒有 sanitizer 報告、沒有當機，沒有單一輸入超過 10 秒，也沒有哪個輸入讓行程比起始多用 64 MB（bundle 與 bank 模式的門檻是 256 MB）（`logs/linux/fuzz.txt`）。「產生器」是這一輪加的：只做變異的 fuzzer 對修正前的程式各跑 111.0 與 112.9 萬個 header 變異，一個已知問題都沒碰到，因為 setup header 是逐位元接續的，改一個位元後面就全變成雜訊；產生器在同樣的程式上跑兩次、各 60 秒，兩次都以當機或逾時結束（`logs/linux/fuzz_setup_mode_check.txt`）。兩個 fuzzer 都不是 coverage-guided，沒找到不代表沒有。
- **一般的 Ogg Vorbis 檔（不是 bundle 裡的 bank，也就是 TextAsset、`LoadFile`、下載來的 `.ogg`）**：header 由 stb_vorbis 解析，內容完全來自檔案。這條路被審查與 fuzz 找出過四批問題，都已修掉（下面的 GiB、MiB 是 log 裡的峰值記憶體換算成 2^30、2^20 bytes）；修正前後的對照在 `logs/linux/ogg_headers.txt`（x86-64 與 32-bit x86）與 `logs/macos_m1/ogg_headers.txt`（arm64，Mac mini M1）。
  - **comment header**：長度與數量原本照檔案說的配置，配置失敗後會去釋放沒設定過的指標，149 與 163 bytes 的損毀檔讓 Release build 崩潰（exit 139 與 134）；vendor 長度寫成 2 GB 時會真的配置並填滿，花 4.4 秒、2.0 GiB。現在長度一律不得超過剩下的輸入。
  - **codebook 的 entry 數**：可以宣告上千萬個，7 KB 的檔要 1.0 秒、179 MiB 才被拒絕。現在每個 codebook 最多 65536 個 entry、每個串流合計 262144 個（量過的真實串流最大分別是 6561 與 19391）。每個 entry 在開檔時都要排序，所以這兩個上限是比下面的預算更緊的一道，用來壓低開檔時間；這是從程式推出來的，repo 裡沒有量它的 log，也沒有測試會在拿掉它之後失敗（為它留的那個 7 KB 檔，拿掉上限後會先被預算擋下）。
  - **setup header 的配置**：codebook 的 lookup 表與 residue 的分類表，大小是檔案裡幾個欄位的乘積，原本算出多少就配置多少。230 bytes 的檔在 arm64 上讓位元組數溢位成 256 KB，程式接著照表原本的大小（65536 × 16385 個 float，約 4 GB）往裡寫，寫過界而崩潰（exit 138，ASan 報的是寫到那塊 262144 bytes 之後；x86 因為同一個未定義的浮點轉整數剛好得到另一個值，才沒有走到那裡）；另一個 230 bytes 的檔要 3.0 GiB、2.4 秒才失敗；218 bytes 的檔要 4.0 GiB、16.1 秒（arm64 12.4 秒），而且最後開得起來。現在 setup header 之後留下來的配置（codebook、floor、residue、mapping 的表與解碼器自己的緩衝）都從一份 **8 MiB 的預算**扣；開檔過程中用完就釋放的暫存塊不扣預算，但每塊不得超過 8 MiB，`lookup1_values` 改成整數運算（各平台結果一致），mapping 的 submap 陣列補到格式允許的 16 格。量過的真實串流最多用 0.44 MiB（FMOD 內建的 161 組 setup、246 個由 Unity 編出的串流與 4 個 ffmpeg 編的檔，`logs/linux/vorbis_setup_sizes.txt`）。超過預算或 entry 上限的串流，即使格式上合法也會載入失敗。
  - **解碼階段**：residue 解碼用的一塊暫存原本每個封包都從堆疊拿，大小由 residue 的欄位決定，8 聲道時是 2 MB，而 Apple 平台上非主執行緒的預設堆疊是 512 KB（這是平台文件上的預設值，這裡沒有實測解碼執行緒的堆疊大小；測試是在一條給定 512 KB 堆疊的執行緒上解碼）；改成開檔時從預算配置一次。另外兩個是自己寫的串流產生器找到的：沒有任何 entry 被使用的 sparse codebook 被 floor 或 residue 拿來解碼時會讀位址 -4（約 1 KB 的檔一開檔就崩潰，x86-64、32-bit x86 與 arm64 都是 exit 139）；type 2 residue 在區塊結尾算剩餘長度時正負號寫反，會讀到 codebook 項目之外。
  - **驗證到什麼程度**：每一項都有 fixture 與測試（`Native~/Tests/fixtures` 的 `damaged_ogg_*` 與 `ogg_*`，其中 8 個由 `Native~/Tools/gen_ogg_setup_fixtures.py` 產生），這一輪的修正另外做了「拿掉之後測試會不會失敗」的檢查，共八種：不檢查 lookup 表、不計預算、兩者同時、submap 陣列改回 15 格、暫存放回堆疊、不給空 codebook 哨兵、residue 結尾的算式改回去、`lookup1_values` 改回浮點；每一種都有測試失敗（`logs/linux/vorbis_setup_mutations.txt`）。comment header 的修正、entry 上限、錯誤路徑的釋放與 `dr_flac.h` 的判斷沒有做這種檢查。arm64 上用 clang 的 ASan + UBSan 跑過整套測試與 Ogg header 的 fuzz（`logs/macos_m1/tests_asan_ubsan.log`、`fuzz_ogg_headers.txt`）。`start_decoder` 讀 setup header 的那一段（codebook 到 mode）逐欄對過它配置什麼、索引什麼，固定大小陣列與欄位寬度的對照表在 `Native~/ThirdParty/NOTICE.md`。
  - **沒有做的**：音訊封包的解碼（floor 曲線、residue、MDCT）沒有逐行審，只靠 fuzz；產生器寫出的音訊封包是雜訊或靜音，解到的多半不是編碼器會寫的內容；兩個 fuzzer 都不是 coverage-guided。Android arm64、armeabi-v7a 與 iOS 的實機沒有跑過這些檔（arm64 的結果來自 macOS，32-bit 的結果來自 x86）。上游有沒有對應的 CVE 修正沒有查證。這一輪每多查一層都還找得到東西，所以不可信來源的 `.ogg` 請仍然當成有風險。
- **讀過哪些 Unity 版本的 bundle**：Unity 6000.3.21f1（測試素材，Linux / Android / iOS 目標），以及一個上線專案 Unity 6000.0.47f1–6000.0.60f1 的 Android 與 iOS bundle（4,016 個含音訊的 bundle、6,866 個 clip，全部讀得出、解得完、長度相符；只在 Linux 上以 native 讀檔路徑跑，`logs/linux/bundle_sweep.txt`）。讀取器只接受 UnityFS 格式 6–8 與 serialized file 格式 22，其他版本一律回 `UnsupportedFormat`（同一批裡 7 個 Unity 2018.4 的 bundle 就是這樣被拒的）；哪些 Unity 版本寫哪個格式，這裡沒有查證。`UNAudioAssetBundles` 讀不了某個 bundle 時，`GetNativeReadError(bundle)` 會說原因，載入 AudioClip 的呼叫也會在 Unity 載入那個 clip 之前就丟出同樣的說明。
- **不支援**：加密的 bundle（Unity 中國版的加密旗標）、serialized file 格式不是 22 的 bundle、big-endian 目標、UnityWeb / UnityRaw 封裝、多聲道的 MP3 bank、tracker 格式（mod / xm…）、主機平台專用編碼（XMA、AT9、HEVAG 等）。遇到時載入回 `UnsupportedFormat`，不會當掉。
- **LZMA bundle**（`BuildAssetBundleOptions.None` 的預設）沒有隨機存取：讀一個 clip 要解掉排在它前面的全部資料。36 MB 的測試 bundle 中，取一首歌 LZ4 是 2.4 ms，LZMA 是 357.8 ms（`logs/linux/native_bench.txt`）。開檔只解一遍，但每讀一個 clip 都要從區塊開頭解起。
- **Stream 模式不從磁碟串流**：整份壓縮資料留在 native 記憶體（120 秒 Vorbis 約 3.6 MB），不像 Unity 的 Streaming Load Type 只留約 0.2 MB。
- **`UNAudioAssetBundles` 走 Unity 檔案系統的那條路**靠「bundle 內部檔名 = `CAB-` + bundle 名稱的 MD4」這個 `BuildPipeline.BuildAssetBundles` 的規則（Unity 6000.3.21f1 打的 4 個 Linux、2 個 Android、2 個 iOS 測試 bundle 都符合，`logs/linux/cab_names.txt`）；Scriptable Build Pipeline / Addressables 打的 bundle **沒有驗證**，不符合時 `CanReadNatively` 回 false。`UNAudioBundle.Open(path)` 不依賴這個規則。 從 Unity 快取出來的 bundle（`UnityWebRequestAssetBundle` 加 hash，第二次載入下載 0 bytes）也掛得上：Linux Standalone Player 上 28 個 clip 全部經這條路載入、Unity 沒有建立 AudioClip、4 個可比對的和 `GetData` 相符（`logs/linux/gate_linux_player.txt`）。Pixel 7a 與 iPhone 11 上同一個檢查的結果相同：第二次載入下載 0 bytes、28 個 clip 全部經這條路載入、Unity 沒有建立 AudioClip（`logs/pixel7a/gate.txt`、`logs/iphone11/gate.txt` 的 `cache` 與 `vfs` 列）。
- **Android StreamingAssets**（`jar:file://…apk!/assets/…`）：`UNAudioBundle.Open` 只能原地讀 APK 裡**沒有壓縮**的項目。Unity 的 Android 建置只對幾種副檔名不壓縮（`.bundle`、`.unity3d`、`.resource`、`.ress`、`.obb`、`.unityexp`），所以沒有副檔名的 bundle（`BuildAssetBundles` 預設就是）在 APK 裡會被 DEFLATE 壓縮，開啟回 `IOError`；把檔名加上 `.bundle`，或改用 `AssetBundle.LoadFromFile` 加 `UNAudioAssetBundles`。用 Unity 6000.3.21f1 打的 IL2CPP APK 驗證過兩種情況：`.bundle` 的項目讀得到（28 個與 9 個 clip），沒有副檔名的被拒（`logs/android_build/apk_jar_probe.txt`）。這是在 Linux 主機上用 native 工具讀那個 APK，**App 本身沒有在 Android 上跑過**。
- Vorbis 與 MP3 的 bank 在載入 worker 上重排成標準串流時，bank 與新串流會短暫並存（3.6 MB 的歌重排要 1.7–3.1 ms，三個環境的 `convert_ms`），`UNAudioStats.ClipMemoryBytes` 會反映這個峰值。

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
