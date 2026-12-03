# AssetBundle 裡的 AudioClip：native 讀取（權威報告）

> **這份文件是這個功能唯一的事實來源。** 跑過什麼、量到什麼、還缺什麼，只寫在這裡。README、CHANGELOG、[效能與延遲](PerformanceGuide.md)、[平台相容性](PlatformCompatibility.md)、`Native~/Measurements/README.md` 與工作報告只連到這裡，不重抄數字；如果別處的說法和這裡不同，以這裡為準。
>
> **怎麼讀出處**：每張表上方或每個數字旁邊標了裝置、commit、log、日期。log 都在 repo 的 `Native~/Measurements/logs` 底下，文中寫成 `logs/<環境>/<檔名>`；每個 log 檔頭記了它執行時的 commit、日期、機器與指令。「函式庫 commit」是被量測的程式；之後的 commit 只改腳本、log 與文件（附錄 A 有檢查方法）。日期是 UTC。
>
> 最後更新：2026-12-01（3.3：`Play` 還沒被 mixer 取走就 `Stop` 的 voice，範圍改從它的起點算，這是審查 `197783f..0de69ce` 找到的；測試 162 → 168）。前一次是 2026-11-30（3.3、3.4、4.1 到 4.3 改寫：voice 被送到還沒解到的位置時先解那裡；clip 釋放後沒有人會聽的解碼會停；已經在淡出的 voice 不能再被拉長）。範圍：AssetBundle 裡以一般匯入設定存放的 AudioClip 由 native 讀取與解碼，以及這個分支對不可信 Ogg 檔做的修正。輸出延遲、混音、長時間 soak 等其他量測不在這份文件，見 [效能與延遲](PerformanceGuide.md)。

## 1. 結論

AudioClip 照 Unity 原本的匯入設定打包，UNAudio 的 C++ 層自己從 bundle 取出壓縮資料、留在 native 記憶體解碼，Unity 不建立 AudioClip 物件。PCM、ADPCM、Vorbis、MP3 四種格式與三種 Load Type 都能讀。

- **正確性**：和 Unity 自己的 `AudioClip.GetData` 比對，frame 數全部相同；PCM 與 ADPCM 逐樣本相同，Vorbis 的差距不到 16-bit 的 2 個 LSB，MP3 的 sample 值和 Unity 的解碼器不同（UNAudio 和 ffmpeg 一致）。數字與出處在 6.2。
- **載入**：呼叫本身不佔主執行緒，幾毫秒到幾十毫秒後就能開始播，整首在背景解。桌機的數字在 5.1、5.2，手機的在 5.3。
- **實機**：檢查 App 在 Pixel 7a 上跑完六次、在 iPhone 11 上跑完十三次（5.3、7.1；最後各四次屬於 4.2、4.3 的改前改後對照）。**手機上只跑了這個 App**：單元測試、benchmark 工具、壞檔測試、平台解碼器、4.1 的切換壓力測試都沒有在手機上跑（第 2 節的表逐項列出）。
- **實機帶出的兩個發現**（第 7 節）：iPhone 11 上 Decode 模式在背景把整首歌解完特別慢，原因是 decode thread 的優先權太低、被排到效率核心，**已修正**（改後快 3.3 到 3.9 倍，比 Unity 自己的阻塞式解碼快）；iPhone 11 上全新安裝後的啟動有時不產生結果（21 次裡 3 次），**原因已查到**：當時的 gate player 是 Development build，iOS 為它跳出的區域網路權限對話框讓 Unity 停住，不是 UNAudio（7.2）；`FixtureBuilder.BuildGate` 之後預設建非 Development build。
- **編譯設定檢查過了**（第 9 節）：能在這裡建置的每個目標都是 `-O3`、有 `NDEBUG`、SIMD 路徑都開著；LTO 與 AVX2 量過，沒有好處，所以沒開。Windows 這一版沒有建置。
- **Decode 與 Stream 由呼叫端每次載入時選**，預設是 Decode，和 Unity 的 Load Type 無關（第 3 節）。也可以選 `Auto`，讓引擎依解碼後的大小二選一（3.5）。快速切換播放目標在桌機與 Mac 上沒有錯誤、沒有殘留，淡出中的舊聲音沒有缺資料（用的是不出聲的 Null 裝置，量不到真實輸出的 xrun；這支壓力測試沒有在手機上跑）；但 Decode 模式下「淡出舊的同時載入新的」會讓好幾首歌的整份 PCM 同時存在（第 4 節）。
- **Decode 模式剛載入就 seek（或從中段開始播）不再是一段靜音**（3.4、4.3）。以前 voice 要靜音到背景解碼從頭追到那裡：桌機與 M1 上 64–176 ms，iPhone 11 上 40–229 ms，Pixel 7a 上 70–352 ms。現在解碼工作先解 voice 所在的地方：桌機與 M1 上 0 或一個裝置週期（5.3 ms），iPhone 11 上 18 次都是 0，Pixel 7a 上 0–4 ms。整首解完的時間沒有變長。
- **clip 釋放之後，沒有人會聽到的部分不再解**（3.3、4.2）。交叉淡出時被釋放的舊 clip，以前會在背景解到完；現在只解到淡出讀得到的地方。省的是 CPU 與解碼工作的排隊（桌機與 M1 上連續切換 16 次、兩次切換相隔 30 ms 以內時，整個行程的 CPU 時間少了 50–70%；相隔 100 ms 時少了 26–31%），不是記憶體：整份 PCM 仍然在解碼開始時就配置。**跟著有一項行為改變**：已經在淡出的 voice，再呼叫 `Stop`／`StopAll` 只能讓它提早結束，不能把淡出拉長（3.3）。

## 2. 什麼在哪裡跑過

「沒有量」「沒有跑」在這份文件裡一律指這張表裡標 ❌ 的那一格，不是指整個平台。

| 環境 | 是不是實機 | 單元測試（gtest） | Unity 內的檢查 | 載入時間與記憶體 | 壞檔與 fuzz | 快速切換（第 4 節） | 函式庫 commit | 日期 | log |
|---|---|---|---|---|---|---|---|---|---|
| Linux x64 桌機（Ryzen 9 5950X） | 桌機 | ✅ Release、ASan + UBSan、TSan | ✅ EditMode；Linux Standalone Player（對照量測與 gate） | ✅ 5.1、5.2、5.4 | ✅ gtest 的壞檔 fixture（三種建置）、Ogg header、fuzz | ✅ Release、ASan + UBSan、TSan，改前改後各一遍 | `1462fd4`；編譯設定是在 `83aafc0` 之後量的；gtest、EditMode 是在 `c8a6050` 量的；切換與 seek（第 4 節）是在 `fb32d18` 量的 | 2026-11-27（編譯設定、切換與 seek：2026-11-30；gtest、EditMode：2026-12-01 台灣時間，log 檔頭是 2026-11-30T22:3xZ） | `logs/linux/*` |
| Mac mini M1（macOS 26.3，arm64） | 桌機 | ✅ Release、ASan + UBSan | ❌ | ✅ 5.2（含 AudioToolbox） | ✅ gtest 的壞檔 fixture（含 ASan + UBSan）、Ogg header 與 header fuzz | ✅ Release、ASan + UBSan、TSan，改前改後各一遍 | `1462fd4`；編譯設定是在 `83aafc0` 之後量的；gtest 是在 `c8a6050` 量的；iOS 函式庫、切換與 seek 是在 `fb32d18` 量的 | 2026-11-27（編譯設定、iOS 函式庫、切換與 seek：2026-11-30；gtest：2026-11-30T22:33Z） | `logs/macos_m1/*` |
| Waydroid（Android 13，x86_64 容器） | 模擬環境，不是手機 | ✅ Release | ❌ | ✅ 5.2（含 MediaCodec） | ✅ 只有 gtest 的壞檔 fixture；沒有 fuzz | ❌ | `1462fd4`；gtest 是 `c8a6050` | 2026-11-27（gtest：2026-11-30T22:38Z） | `logs/waydroid/*` |
| **Pixel 7a**（Android 17，arm64-v8a） | **實機** | ❌ | ✅ gate player（IL2CPP），六次；第二次同時取樣各 thread 的排程（9.1）；後四次是加了 4.2、4.3 那兩段的 player，函式庫依序是 `350af3f`、`197783f`（改前的對照）、`0021076`、`fb32d18`（表裡「改後」用的） | ✅ 5.3（第一次執行） | ❌ | ❌ 切換壓力測試沒有跑；✅ 送到還沒解到的位置、淡出中釋放，改前一次、改後三次執行（4.2、4.3） | `1462fd4`（前兩次）；`350af3f`、`197783f`、`0021076`、`fb32d18`（後四次，各自結果的 `build` 行） | 2026-11-30T11:51:58Z、15:28:35Z、2026-11-30T19:11:36Z、2026-11-30T19:14:13Z、2026-11-30T20:28:12Z、2026-11-30T20:56:58Z | `logs/pixel7a/gate.txt`、`gate_2.txt`、`thread_sched.txt`、`gate_seek_ahead_350af3f.txt`、`gate_seek_ahead_before.txt`、`gate_seek_ahead_0021076.txt`、`gate_seek_ahead.txt` |
| **iPhone 11**（iOS 26.5，arm64） | **實機** | ❌ | ✅ gate player（IL2CPP），十三次：五次是 `1462fd4` 的函式庫（其中一次是第二次啟動才有結果，7.2），四次是 `83aafc0` 的，最後四次是加了 4.2、4.3 那兩段的 player，函式庫依序是 `350af3f`、`197783f`（改前的對照）、`0021076`、`fb32d18`（表裡「改後」用的） | ✅ 5.3（第一次執行）、7.1（九次） | ❌ | ❌ 切換壓力測試沒有跑；✅ 送到還沒解到的位置、淡出中釋放，改前一次、改後三次執行（4.2、4.3） | `1462fd4`、`83aafc0`、`350af3f`、`197783f`、`0021076`、`fb32d18`（各自結果的 `build` 行） | 2026-11-30，11:51Z 到 20:58Z | `logs/iphone11/gate*.txt` |
| Android armeabi-v7a | — | ❌ 只編譯 | ❌ | ❌ | ❌ | ❌ | `1462fd4` | 2026-11-27 | `logs/android_build/symbols.txt` |
| Windows | — | ❌ 這一版沒有編譯 | ❌ | ❌ | ❌ | ❌ | — | — | 無 |

函式庫在 `1462fd4` 之後改過這幾次：`83aafc0` 把 Apple 平台 decode thread 的優先權調高（7.1，只在 Apple 平台會編譯的分支裡）；`fc16bb8` 加了 Auto 模式（3.5，每個平台都會編譯到，但用 Decode 或 Stream 載入的 clip 走的路和以前一樣）；`7634b16` 讓解碼工作先解 voice 被送去的位置（3.4）；`35b81d2` 讓釋放後沒有人會聽的解碼停掉（3.3），`ba57f1e`、`0021076`、`fb32d18` 是審查它之後的修正（3.3 的三條規則與界線），`c005b36`、`c8a6050` 是下一輪審查（`197783f..0de69ce`）之後的修正（剛 `Play` 就被叫停的 voice，範圍從哪裡算；3.3），`e0554eb` 只在解碼工作上加了兩個測試才會開的開關。這幾個改的是每個平台、每個 Decode clip 都會走的解碼迴圈與 mixer 的 `Stop`，所以 gtest 在三個桌面環境都用 `c8a6050` 重跑了（2.1）。**第 4 節的切換與 seek、兩支手機的 gate player 沒有用 `c8a6050` 重量，表裡是 `fb32d18` 的數字**：`fb32d18` 之後改的是「mixer 還沒開始播就被叫停」的 voice 的範圍怎麼算、mixer 開始播一個 voice 時兩行的先後、以及那兩個平常關著的開關；量測的情境裡的 voice 都是播了一段才被叫停的。這是從改動的內容推的，沒有量過。表裡標 `1462fd4` 的量測是改之前的函式庫量的，沒有重量的都照原樣標著；第 5 節的載入時間就是這樣。能說的是：不 seek 時整首解完的時間，改前改後在同一台機器上沒有看得出來的差別（兩支手機上 gate player 同一輪裡 120 秒 Vorbis 的 `loaded_ms` 中位數，`197783f` 與 `fb32d18`：iPhone 11 是 235.9 與 234.7 ms，Pixel 7a 是 382.1 與 373.8 ms；桌機上有 seek 時的對照在 4.3 的表「整首解完」兩欄）。這張表說的是**這一版**（API v4，加入這個功能之後）。Windows、iOS 模擬器等平台在上一版（API v3）有編譯與測試的紀錄，寫在 [平台相容性](PlatformCompatibility.md) 的總表；那些紀錄不包含這個功能。

gate player 是 `Native~/Measurements/scripts/unity/DeviceGate.cs` 建出來的檢查 App：把 bundle 經 `UnityWebRequestAssetBundle` 與 Unity 的快取載入、由 native 讀出 AudioClip、和 `AudioClip.GetData` 比對，再經裝置真實的輸出載入並播放七種素材各 5 次。`350af3f` 起多兩段：一 Ready 就播、再把 voice 送到還沒解到的位置（`device way=seek_ahead`，4.3），以及淡出中釋放 clip（`device way=release_in_fade`，4.2）。它的結果怎麼判讀見 `Native~/Measurements/scripts/unity/README.md`；結果檔沒有單一的通過／失敗行，腳本的 exit 0 只代表跑到結尾。

### 2.1 自動化測試的結果

> 出處：gtest 的六個 log（`logs/linux/tests_release.log`、`tests_asan_ubsan.log`、`tests_tsan.log`、`logs/macos_m1/tests_release.log`、`logs/macos_m1/tests_asan_ubsan.log`、`logs/waydroid/tests_release.log`）與 EditMode 的 `logs/linux/editmode.txt` 都是 commit `c8a6050`、2026-11-30T22:33Z 到 22:38Z（台灣時間 2026-12-01 早上）。

- **Native（`Native~/Tests`，168 個 gtest；`1462fd4` 那一版是 129 個，之後 `83aafc0` 加了 1 個讀回 thread 優先權的測試、`fc16bb8` 加了 6 個 Auto 模式的測試、`7634b16` 加了 9 個「voice 被送到還沒解到的位置」的測試、`35b81d2` 加了 9 個「釋放之後解碼停不停」的測試、`ba57f1e` 與 `0021076` 加了 8 個審查找到的情況的測試、`c005b36` 加了 2 個（下一輪審查的重現測試與它的對照組）、`e0554eb` 加了 4 個「第二個解碼器開不起來、讀失敗、seek 失敗」的測試）**
  - 實際跑過的：Linux x64 的 Release、ASan + UBSan、TSan 各 168/168，sanitizer 沒有報告，三種都是第一次跑就通過，沒有測試被 skip；macOS arm64（M1）的 Release 與 clang 的 ASan + UBSan 各 168/168；Waydroid x86_64（Android 13）168/168。
  - **這些測試在少了它們要驗的程式時會不會失敗**：`7634b16`、`35b81d2` 加的 18 個，連同它們用來數解碼輪數的閘門搬到 `197783f` 上，12 個失敗、6 個通過（`logs/linux/decode_tests_before.txt`）。通過的 6 個本來就該通過：兩個守的是不能變的行為（沒被叫停的 voice 仍然拿到整首），一個是不能 seek 的資料只循序解，其餘三個是給 sanitizer 跑的即時壓力測試與「bundle 裡的 clip seek 之後逐 sample 相同」。後來加的 8 個各對應審查之後的一項修正：把那些修正逐一拿掉（8 種），每一種都至少讓一個測試失敗（`logs/linux/decode_release_mutations.txt`）。這些測試靠一個只有測試會開的閘門讓解碼工作一輪一輪走，結果不靠時間。
  - **`c005b36` 之後加的 6 個**（`logs/linux/stop_before_start_mutations.txt`，`c8a6050`）：
    - 重現測試 `DecodeReleaseRace.AStopBeforeThePlayIsTakenCountsFromWhereTheVoiceStarts` 是這份測試裡唯一靠時機的：它要另一條 thread 的 callback 還在混音時把 `Play` 排進去。所以它自己檢查有沒有碰到那個時機，沒碰到就重試，五次都沒碰到會標成 skip 而不是通過（到目前為止每次執行都碰到了，沒有實際看過它 skip）。把修正拿掉，它在 Linux 的 Release、ASan + UBSan、TSan 三種建置各跑 10 次都是 10 次失敗；有修正時各 10 次通過、0 次 skip（當時桌機的 load average 在 43 到 99 之間）。M1 與 Waydroid 上它通過，但沒有在那兩個環境做過「拿掉修正會不會失敗」。它的對照組（起點再往前 2000 frames）修正前後都通過。
    - **沒有測試分得出來的三處**（各自拿掉，整套都通過）：mixer 開始播一個 voice 時先重設時間軸再公告狀態的順序；「排程在之後、還沒開始」的 voice 也照起點算；還沒開始的 voice 範圍的終點照預測時間軸算（給等了很久才追上的 voice 用）。三處都是從程式推出來的。
    - 第二個解碼器的四條錯誤路徑，各被對應的新測試走到一次，其他測試都走不到（在一份加了記號的副本上數的）。其中「循序解碼走到先解過的段落、接手用的 seek 失敗」那一條，拿掉它的處理會讓對應的測試失敗；另外三條沒有做這種檢查。
  - `Stress.ConcurrentControlWithRealtimeMixer` 在忙碌的機器上會隨機失敗，和這幾輪的修改無關：它斷言一次 callback 的混音時間不超過一個 buffer 的長度。`f979fbd` 那一輪的 TSan 第一次跑量到 1.002 倍（當時 load average 約 19；單獨重跑 5 次，2 次失敗、3 次通過）。`7634b16` 之後的這幾輪也遇過兩次：三種建置同時跑的時候在 Release 建置失敗過一次（load average 約 14，沒有存 log，單獨重跑 5 次都通過）；`fb32d18` 這一輪三種建置一個接一個跑，Release 與 ASan + UBSan 第一次就通過，TSan 第一次在這個測試量到 1.72 倍而失敗（`logs/linux/tests_tsan_first_run.log`，161/162，sanitizer 沒有報告），整套重跑第二次 162/162。緊接著單獨重跑這個測試 5 次，2 次通過、3 次失敗（1.5–3.4 倍）；那時桌機上有別的工作在跑（load average 最高 38）。`c8a6050` 這一輪三種建置第一次就通過（load average 55–76），不過在正式跑之前、同一個建置上整套跑過一次，這個測試失敗過一次（load average 約 43，沒有存 log）。這個斷言沒有處理。這一段的 load average 都是執行當時看的，不在 log 裡（附錄 C）。
  - gtest 在這一版**沒有**跑的：Windows（沒有編譯）、iOS（只編譯函式庫）、Android 實機與 arm 的 ABI（只編譯函式庫）。兩支手機上跑的是 gate player，不是 gtest。這一版新增的測試（AssetBundle 讀取、FSB5 解碼並對照 Unity 的 `AudioClip.GetData`、損毀與惡意的 bundle 與 Ogg 檔、平台解碼器對齊共 36 個，加上上面列的 1、6、9、9、8、2、4 個）在那些平台上從來沒跑過。
- **Unity（`Tests/Editor`，38 個 EditMode 測試）**
  - 其中 6 個是這一版新增的（最後一個是 `fc16bb8` 加的 Auto 模式測試），前 5 個（建一個含 Vorbis / ADPCM / PCM AudioClip 的 bundle，驗證兩條 native 讀取路徑、與 `AudioClip.GetData` 比對、確認 Unity 沒有建立 AudioClip、讀不了時的錯誤說明）。**這 6 個只在 Linux 的 Unity 6000.3.21f1 Editor 跑過**（38/38，`Native~/Measurements/logs/linux/editmode.txt`）；AudioClip 這條路另外只在 Linux Standalone Player 跑過（效能對照在 5.1；Unity 快取 → native 讀取的檢查見 `logs/linux/gate_linux_player.txt`），EditMode 測試沒有在 Windows、macOS、Android、iOS 上跑過。Android 與 iOS 另由一個檢查 App（`Native~/Measurements/scripts/unity/DeviceGate.cs`）在 Pixel 7a 上跑過一次、iPhone 11 上跑過三次：28 個 clip 全部經 native 載入、frame 數與 Unity 相同、4 個逐 sample 比對，每次執行經手機的輸出裝置載入 35 次沒有 xrun（`logs/pixel7a/gate.txt`、`logs/iphone11/gate.txt`、`gate_2_second_start.txt`、`gate_3.txt`；數字在 5.3）。
- **gate 腳本的自我測試**：48 個情境全過；53 個各拿掉一項檢查的腳本副本，每一個都至少讓一個情境失敗。Linux 與 macOS 各跑一次（`logs/linux/gate_selftest.txt`、`logs/macos_m1/gate_selftest.txt`，腳本 commit `fc4f50a`，2026-11-30）。這驗的是腳本怎麼處理工具的回應，用的是假的 adb、devicectl 等工具，不是手機。

每個 log 是什麼、由哪支腳本產生，見附錄 A；文件裡每個數字對到 log 的哪一部分，見附錄 B。

## 3. Decode 與 Stream：API 現在怎麼定

### 3.1 兩種模式

| | Decode（預設） | Stream |
|---|---|---|
| 做什麼 | 載入時把整個 clip 在背景解成 PCM，之後播放只是讀記憶體 | 只保留壓縮資料；每個 voice 自己邊播邊解 |
| 整首解碼 | 會，**在載入時開始**，不是在播放或 seek 時 | 不會 |
| 什麼時候可以播 | 解完前 8192 frames 就進入 Ready，其餘繼續在背景解，解完進入 Loaded | 把壓縮資料讀進記憶體（bundle 裡的 Vorbis、MP3 要先重排成標準串流）、讀完 header，就同時進入 Ready 與 Loaded |
| 記憶體 | 整首 PCM（120 秒 48 kHz 16-bit 立體聲約 23 MB，見 5.2） | 壓縮資料，加上每個 voice 一個 16 × 1024 frames 的緩衝 |
| 解碼在哪個執行緒 | decode worker：預設 1 條，硬體執行緒 6 條以上時 2 條，可用 `UNAudioConfig.decodeThreads` 指定（上限 8） | 一條 stream 執行緒服務所有 stream voice |
| 適合 | 音效、需要隨時跳到任意位置且已經載完的音樂 | 長音樂、試聽、會快速切換的目標 |

程式位置（commit `c8a6050`；第 3、4 節其他地方的行號也是這個 commit 的）：模式列舉在 `Runtime/Scripts/UNAudioTypes.cs:59` 與 `Native~/Include/unaudio.h:173`；載入時提交解碼工作在 `Native~/Source/Engine/Engine.cpp:407`；前 8192 frames 與之後每 48000 frames 一段在 `Native~/Source/Engine/Services.cpp:20-21`、`:421`；Ready 在 `:493-496`，Loaded 在 `:498-505`；Stream 的 Ready／Loaded 在 `:381-388`；worker 數在 `Engine.cpp:124-129`；stream 緩衝大小在 `Native~/Source/Engine/Stream.h:32-33`。

### 3.2 呼叫方式、參數與預設

模式是 `UNAudioLoadOptions.mode`，每一次載入各自決定：

```csharp
// Decode（預設）：不給 options 就是這個
UNAudioClip sfx   = await UNAudioAssetBundles.LoadClipAsync(bundle, "explosion");
// Stream：長音樂
UNAudioClip music = await UNAudioAssetBundles.LoadClipAsync(bundle, "bgm", UNAudioLoadOptions.Streaming);
// 只有檔案路徑時也一樣
using var file = UNAudioBundle.Open(path);
UNAudioClip preview = file.LoadClip("song", new UNAudioLoadOptions { mode = UNAudioLoadMode.Stream });
```

| `UNAudioLoadOptions` 欄位 | 預設 | 作用 |
|---|---|---|
| `mode` | `Decode` | `Decode`、`Stream` 或 `Auto`（由引擎依大小二選一，3.5）。不指定就是 Decode；不會依 Unity 的 Load Type 選 |
| `sampleFormat` | `Int16` | 整首解碼時存 PCM 的格式（`Float32` 記憶體加倍）；`Auto` 也用它來算解碼後的大小 |
| `borrow` | false | 不複製來源記憶體。只對「從記憶體載入」有作用；從 bundle 或檔案路徑載入時資料由 native 自己讀，這個欄位沒有作用（`Engine.cpp:372-377`） |
| `keepSourceRate` | false | false 時在解碼階段重取樣到裝置取樣率；true 時保留原取樣率，由 mixer 即時重取樣 |
| `priority` | 0 | 數字大的先解。載入後可用 `clip.Priority` 再改 |

- **預設值在哪裡決定**：`UNAudioLoadOptions.Default` 是全零的結構，也就是 Decode、Int16、複製來源、重取樣到裝置取樣率（`Runtime/Scripts/UNAudioClip.cs:15-36`）。`UNAudioAssetBundles.LoadClip` 在沒給 options 時用它（`Runtime/Scripts/UNAudioAssetBundles.cs:104-107`）；`UNAudioBundle.LoadClip` 的參數預設也是它（`Runtime/Scripts/UNAudioBundle.cs:133`、`:140`）。native 端只接受 Decode、Stream、Auto 三個值，其餘回 `InvalidArgument`。
- **狀態**：`Loading` → `Ready`（可以播）→ `Loaded`（整首解完，或 Stream 準備好）。`clip.WhenReady`、`clip.WhenLoaded` 是對應的 Task（`UNAudioClip.cs:278`、`:281`）。Ready 之前呼叫 `Play` 會得到 `NotReady`（`Engine.cpp:558`）。
- **Seek**：`voice.Seek(seconds)` 或 `voice.SeekFrame(frame)`（`Runtime/Scripts/UNAudioVoice.cs:182-191`）。
- **釋放**：`clip.Dispose()` 立刻返回；還在播的 voice 會把 clip 留到播完（`UNAudioClip.cs:346`、`Engine.cpp:411-444`）；背景解碼這時停不停見 3.3。

### 3.3 能不能依需求決定要不要完整解碼

**可以，每一次載入用 `mode` 選。** 同一份資料也可以各載一次（一個 Decode、一個 Stream）。

要知道的四件事：

1. **載入之後不能換模式。** 要換就再載一次。
2. **Decode 沒有「先不要解完」「只解到某處」的選項；但 clip 釋放之後，沒有人會聽到的部分不再解。** 一載入就開始解，clip 還沒 `Dispose()` 之前一定解到完。`Dispose()` 之後，解碼工作每一輪（一輪最多解兩小段，各 2048 frames）先看還有沒有人會聽（`Services.cpp:171-176`、`:428`）：
   - **沒有 voice 掛著這個 clip**：這一輪就丟掉。`Dispose()` 自己會先收回這個 clip 已經結束的 voice（`Engine.cpp:423`；它們的 handle 這時就失效，不是等下一次 `Update`；其他 clip 的 voice 不受影響）。以前要等 voice 被下一次 `Update` 收回，而且要到 48000 frames 的分段邊界才丟。
   - **有 voice 在播、而且沒有被叫停**（`Play()` 之後直接 `Dispose()`、讓它自己播完的寫法）：照舊解到完，這個 voice 拿得到整首。
   - **掛著它的 voice 全都已經被叫停**（`Stop()`、帶淡出的 `Stop(fade)`、排程在之後的 stop、`StopAll`）：只解到這些 voice 停下來之前還讀得到的範圍，然後丟掉。以前是解到完。範圍在第一次呼叫 `Stop` 的當下算好（`Engine.cpp:667-723`）：從 voice 當時的位置起，長度是「到排程停止點還有多久＋淡出＋mixer 看到命令之前最多還會算的量」乘上 voice 最快的播放速率（8 倍）；會繞過 loop 終點的就涵蓋整個 loop 區間。mixer 還沒開始播的 voice（`Play` 的命令還沒被取走，或排程在之後）從它的起點算，不照預測它「現在應該播到哪」算。4.2 量到的 `starved_frames` 都是 0。

     這個範圍守得住的前提是下面三條規則；守不住的情況只剩第三條寫的界線。**`35b81d2`（這個功能加進來的 commit）到 `0de69ce` 的版本有一個洞**：`Play` 之後、mixer 還沒取走那個命令就 `Stop` 並釋放 clip 時，範圍的起點會晚最多一個 callback 的長度乘上播放速率，如果這個 clip 之前剛好在新起點的正上方留著一段先解好的資料，解碼就停了，淡出的開頭是靜音。獨立審查用兩條 thread 的測試在 `0de69ce` 上重現了它（20 次裡 20 次，缺 1000 frames）；同一個測試放到 `35b81d2`、`ba57f1e`、`fb32d18` 上也都重現（各 10 次裡 10、6、10 次；`ba57f1e` 另外 4 次沒碰到時機）。`c005b36`、`c8a6050` 修正，那個測試現在在測試集裡（2.1）。

   解碼工作被丟掉時，壓縮資料一起放掉（`borrow` 借來的記憶體這時就可以放，`IsSourceReleased` 變成 true）。整份 PCM 不會：它在解碼開始時就一次配置（`Services.cpp:397-402`），clip 被 voice 留著的期間都佔著，和解到哪裡無關。所以這省的是 CPU 與解碼工作的排隊，不是記憶體（4.2）。

   範圍只算一次，之後解碼可能就停了，所以有三條跟著來的規則。前兩條是獨立審查找到問題之後補的（commit `ba57f1e`、`0021076`、`fb32d18`），各有測試：
   - **已經在淡出的 voice 不能再被拉長（行為改變；使用者已接受，D284）。** 對它再呼叫 `Stop`／`StopAll`：新的淡出比剩下的短，就改用新的；比剩下的長，就不理會（`Native~/Source/Engine/Engine.h:330`）。以前較長的淡出會從當下的音量重新開始。這條對所有 voice 都成立，Stream 與已經解完的 clip 也是：規則要是只在「clip 還在解」時才生效，同一段程式的行為就會隨時機而變。
   - **估不準的時候不估，整首照舊解完。** `Stop` 之前剛排了 `Seek` 或改了 loop、而 mixer 還沒套用（排在之後某個 frame 的 seek 也算）時，voice 接下來會讀哪裡還不在它的時間軸上（`Engine.cpp:704`、`:749-759`）。被叫停之後、clip 還沒釋放之前又 `Seek` 或改 loop，也是整首解完。
   - **剩下的一個界線**：被叫停、clip 也已經釋放之後，才又被 `Seek` 到範圍之外或改了 loop 區間。這時解碼可能已經停了，讀到沒解的部分就是靜音（計入 `starved_frames`）。真的需要這樣做，就等 voice 結束再 `Dispose()`。這一條是從程式推出來的，沒有測試。
3. **seek 會改變解碼的順序。** voice 被送到還沒解到的位置時，解碼工作先解那裡，再回頭把前面補完（3.4）。
4. **不指定模式就是 Decode**，一首 120 秒的歌是約 23 MB。要引擎依大小替你選，用 `Auto`（3.5）；預設值沒有改，理由在 3.5。

上一版列了三個可以補的方向，使用者決定都做（A250、D272）。三個都做了：

- **`Auto` 模式**：見 3.5。
- **seek 到還沒解到的位置時先解那裡**：見 3.4，量測在 4.3。
- **可取消的解碼**：就是上面第 2 點，量測在 4.2。沒有照字面做成「`Dispose()` 就停」：`Play(); Dispose();` 是現有程式常見的寫法，那樣做會讓它播到一半變成靜音。所以判斷的是「還有沒有人會聽到」，不是「clip 釋放了沒」。公開 API 沒有變（沒有新的函式、欄位或旗標）；行為改變是上面那一條。

### 3.4 整首解碼和 seek 的關係

**seek 不等整首解碼。目標還沒解到時，解碼工作先解目標那裡，voice 幾乎立刻有聲音；其餘的照常從頭解。** seek 本身只是把那個 voice 的讀取位置改掉（`Engine.cpp:732-744`、`Native~/Source/Engine/Mixer.cpp:276-293`）：

- **Decode、目標已經解到**：下一個 block 就從那裡讀，樣本精準，沒有額外成本。整首解完（Loaded）之後的任何 seek 都是這種。
- **Decode、目標還沒解到**：呼叫 `Seek` 的同時也告訴解碼工作目標在哪（`Engine.cpp:741`）。解碼工作在下一輪用第二個解碼器跳到目標所在的那一小段（2048 frames 一段），之後每一輪「目標那邊解一段、從頭循序那邊解一段」，兩邊一起往前（`Services.cpp:93-122`、`:427-491`）。目標那一段解出來之前，voice 輸出靜音、位置照常前進，這段靜音計入 `starved_frames` 並發一次 `VoiceStarved`（`Mixer.cpp:664-675`）。量到的是 0 到兩個裝置週期（Release 建置的桌機與 M1 是 0 或 5.3 ms，iPhone 11 是 0，Pixel 7a 是 0–4 ms，它的一個週期是 2 ms；4.3）；以前是一路靜音到循序解碼追上。
- **Stream**：stream 執行緒在壓縮資料裡 seek 再重新填滿緩衝，期間 voice 輸出靜音；Release 建置量到的是一個裝置週期（4.3）。這個沒有變。

會讓解碼工作「先解某處」的有三種：`Seek`／`SeekFrame`；用 `UNAudioPlayParams.startFrame` 從中段開始播（`Engine.cpp:643`）；以及 mixer 發現某個 voice 正讀到沒解的位置（`Mixer.cpp:664-670`，例如 loop 折返到還沒解的地方）。

細節與界線：

- **「解到哪裡」的數字意思沒有變。** `decoded_frames`（C# 的 `DecodedFrames`）仍然是「從頭連續解到哪」。先解的部分另外記在一張每 2048 frames 一個 bit 的表裡（`Native~/Source/Engine/Clip.h:72-79`），不算進這個數字；循序解碼走到先解過的區段時直接跳過去，不重解。所以 seek 之後這個數字會有一段時間停在目標之前，`Loaded` 的時間和不 seek 時差不多（4.3 的「整首解完」）。
- **一次只先解一個地方。** 目標換了（再 seek 一次，或另一個 voice 在別處等），第二個解碼器就換到新的地方，已經先解好的留著。兩個 voice 同時在兩個沒解的地方等時，它在兩處之間輪流，兩個 voice 都可能聽到斷續的短靜音，直到循序解碼補上；這是從程式推出來的，測試只驗了兩處最後都解得到、內容正確，沒有量靜音有多長。
- **太近的不另外解。** 目標離循序解碼的位置不到 4 小段（8192 frames，48 kHz 下約 0.17 秒）時交給循序解碼（`Services.cpp:100`）。
- **先解出來的 sample 和循序解出來的相同。** 這靠的是解碼器 seek 之後的輸出逐 bit 等於從頭解到同一處的輸出。兩個 benchmark bundle 的 17 個 clip（Vorbis、MP3、ADPCM、PCM）與獨立的 ogg、mp3、flac 檔各一個，每個以原本的取樣率與重取樣之後各開一次，共 40 種、每種 5 個位置，200 處全部逐 bit 相同（`logs/linux/seek_exact.txt`、`logs/macos_m1/seek_exact.txt`）。損毀的檔案沒有這個保證：先解的那一段可能和循序解到同一處的結果不同，而先解的會留下來。
- **不適用的兩種情況**，照以前的方式靜音到循序解碼追上：整首用平台解碼器解的 clip（`UNAudioDecoder.Platform`；它 seek 的落點和內建解碼器取整的方式不同，`Services.cpp:408-410`），以及第二個解碼器開不起來或 seek 失敗的資料（`Services.cpp:105-119`）。後者有測試（用注入的失敗）；前者只讀過程式，沒有測試，預設用的是內建解碼器。

所以現在在 Decode 模式剛載入就跳到後面（`Seek`，或 `startFrame` 從中段開始播）也能立刻有聲音，不必為了這個改用 Stream 或等 `WhenLoaded`。還會聽到明顯靜音的只剩上面「不適用」的兩種，以及解碼比播放還慢的極端情況。

### 3.5 Auto 模式：讓引擎依大小選 Decode 或 Stream

> 出處：程式 commit `fc16bb8`。量測：`Native~/Measurements/scripts/auto_mode.sh`，2026-11-30，`logs/linux/auto_mode.txt` 與 `logs/macos_m1/auto_mode.txt`（每格是 5 次的中位數；不出聲的 Null 裝置、48 kHz、16-bit PCM、門檻用預設值）。**沒有在手機上跑。**

```csharp
// 短的整首解開，長的壓縮音樂邊播邊解，由引擎決定
UNAudioClip clip = await UNAudioAssetBundles.LoadClipAsync(bundle, name, UNAudioLoadOptions.Auto);
await clip.WhenReady;
Debug.Log(clip.Info.Mode);   // Decode 或 Stream：引擎選了哪一個
```

- **規則**：下面兩件事都成立就用 Stream，否則用 Decode。
  1. 解碼後的 PCM（照你要的 `sampleFormat`、重取樣之後）**超過門檻**。門檻是 `UNAudioConfig.autoStreamBytes`，預設 4 MiB，也就是 48 kHz 立體聲 16-bit 約 22 秒。
  2. 解碼後的 PCM **至少是壓縮資料的兩倍大**。
- **為什麼是這兩條**：短的聲音整首解開最划算（播放只是讀記憶體，同一個 clip 疊幾個 voice 都不用多解一次）。第二條擋掉 PCM 這類「存起來和解開一樣大」的資料：把它做成 Stream 省不到記憶體，卻要付 Stream 的代價。
- **什麼時候決定**：背景執行緒讀完檔頭、知道長度之後。決定之後就不會再變。`clip.Info.Mode`（native：`una_clip_info.mode`）在 clip 進入 Ready 之後回報結果；Ready 之前回報的是 `Auto`。
- **選了 Stream 之後就完全是一個 Stream clip**：Ready 與 Loaded 同時到、記憶體只有壓縮資料、每個 voice 自己邊播邊解。gtest 確認它播出來的樣本和 Decode 的逐樣本相同（`AutoLoad.AClipItStreamsPlaysTheSamplesOfTheDecodedClip`）。

量到的結果（benchmark bundle 的 8 個 clip；Linux 與 M1 兩台選的都一樣）：

| 素材（44.1 kHz 立體聲） | 以 Stream 載入時佔的記憶體（壓縮資料） | 以 Decode 載入時佔的記憶體（48 kHz 16-bit PCM） | PCM 是壓縮資料的幾倍 | **Auto 選了** | Auto 載入後佔的記憶體 | 到 LOADED：Decode／Stream／Auto（Linux） | 同上（M1） |
|---|---|---|---|---|---|---|---|
| 120 秒 Vorbis（Compressed In Memory） | 3.64 MB | 23.04 MB | 6.3 | **Stream** | 3.64 MB | 214.8／7.3／7.3 ms | 179.9／14.9／15.2 ms |
| 120 秒 Vorbis（Decompress On Load） | 3.64 MB | 23.04 MB | 6.3 | **Stream** | 3.64 MB | 361.0／6.3／9.9 ms | 179.6／15.0／14.7 ms |
| 120 秒 Vorbis（Streaming） | 3.64 MB | 23.04 MB | 6.3 | **Stream** | 3.64 MB | 238.5／7.2／7.4 ms | 179.4／14.4／13.7 ms |
| 120 秒 ADPCM | 5.95 MB | 23.04 MB | 3.9 | **Stream** | 5.95 MB | 134.3／9.6／11.5 ms | 105.0／16.4／16.4 ms |
| 120 秒 PCM | 21.17 MB | 23.04 MB | 1.1 | **Decode** | 23.04 MB | 116.3／30.0／103.1 ms | 74.2／13.0／73.6 ms |
| 0.25 秒 Vorbis | 13.5 kB | 48.0 kB | 3.6 | **Decode** | 48.0 kB | 1.5／0.9／1.5 ms | 5.3／3.1／5.4 ms |
| 0.25 秒 ADPCM | 12.6 kB | 48.2 kB | 3.8 | **Decode** | 48.2 kB | 1.0／0.7／1.0 ms | 3.4／2.2／3.4 ms |
| 0.25 秒 PCM | 44.3 kB | 48.0 kB | 1.1 | **Decode** | 48.0 kB | 0.8／0.6／0.8 ms | 2.7／2.0／2.7 ms |

怎麼讀：

- **三首 120 秒的 Vorbis 與 ADPCM 被選成 Stream**：記憶體從 23.04 MB 變成 3.64 MB（ADPCM 5.95 MB），「到 LOADED」從一兩百毫秒變成十幾毫秒，因為不用整首解。
- **120 秒的 PCM 仍是 Decode**：它超過門檻，但解開只有存放大小的 1.1 倍，Stream 省不到東西。
- **三個 0.25 秒的音效都是 Decode**：遠低於門檻。
- **Linux 那一欄的 Decode 時間不穩**（同一份 Vorbis 資料量到 215、361、239 ms）：那台機器當時有別的工作在跑。這張表要看的是「選了哪一個」和記憶體，時間請看 M1 那一欄或 5.2。
- **所有情況 `starved` 都是 0。**

邊界上會遇到的兩件事：

- **低取樣率的 PCM 可能被選成 Stream。** 22.05 kHz 的 PCM 重取樣到 48 kHz 之後是原來的 2.2 倍大，過了第二條。這時 Stream 確實省一半以上的記憶體，代價是每次播放都要即時重取樣。
- **`sampleFormat = Float32` 會讓門檻等於減半**，因為同一段聲音解開是兩倍大。

**預設值沒有改，仍是 Decode。** 這是我的建議，不是量出來的結論；要改只需要改 `UNAudioLoadOptions.Default` 與 importer 的預設值兩處。不改的理由是，預設一改，現有專案裡每一個沒指定模式、又超過 22 秒的壓縮 clip 都會默默換成 Stream，行為有這些差別：

| | 現在的預設（Decode） | 如果預設改成 Auto，長的壓縮 clip 會變成（Stream） |
|---|---|---|
| 記憶體 | 整首 PCM（120 秒約 23 MB） | 壓縮資料（3.6 MB），加上每個 voice 一個緩衝 |
| 載入到可以播 | 幾毫秒到十幾毫秒，之後背景還要解一兩百毫秒 | 十幾毫秒，之後沒有背景工作 |
| 同一個 clip 同時播好幾個 voice | 不用多解 | 每個 voice 各自解一次 |
| 播放中的 CPU | 幾乎沒有 | stream 執行緒持續解碼 |
| seek | 已經解到的位置立刻有聲音；還沒解到的位置由解碼工作先解，量到 0 到兩個裝置週期的靜音（3.4、4.3） | 每次 seek 有一個裝置週期左右的靜音（4.3） |
| `borrow` 借來的記憶體什麼時候可以放 | 解完就可以 | 要到 clip 釋放 |
| 立即播放的第一個 frame | 讀記憶體 | 要等 stream 執行緒先填好緩衝（手機上的差距見 5.3） |

- **建議**：預設維持 Decode；新寫的載入程式、或是「不知道會拿到多長的聲音」的通用載入路徑，明確寫 `UNAudioLoadOptions.Auto`。確定是音樂就直接寫 `Streaming`，確定是音效就用預設。
- **門檻 4 MiB 是設計上的選擇**（讓音效與短句都解開、讓歌曲走 Stream），不是量出來的最佳值。可以用 `UNAudioConfig.autoStreamBytes` 改。
- **沒有驗證的**：Auto 沒有在手機與 Windows 上跑；選擇的規則是純算術、和平台無關，但選了之後的 Stream 在手機上的表現，要看 5.3 的 Stream 那幾列。平台解碼器（`UNAudioDecoder.Platform`）搭配 Auto 的路徑（先用內建解碼器讀檔頭、決定 Decode 之後再用平台解碼器重開一次）只讀過程式，沒有測試。

## 4. 快速切換播放目標

### 4.1 測了什麼

> 出處：`Native~/Measurements/scripts/switch_stress.cpp`（只用公開的 C API，Null 裝置：實時節拍的輸出執行緒、輸出丟棄，256 frames @ 48 kHz，decode worker 數用預設值）。Linux x64 桌機（Ryzen 9 5950X）`logs/linux/switch_stress.txt`，Mac mini M1（macOS 26.3）`logs/macos_m1/switch_stress.txt`；commit `fb32d18`；2026-11-30。**「改前」的對照**是同一支工具連上 `197783f` 的函式庫（3.3 第 2 點與 3.4 的改動之前的最後一個 commit），在同一台機器上緊接著跑的：`logs/linux/switch_stress_before.txt`、`logs/macos_m1/switch_stress_before.txt`（檔頭的 `library=` 行）。輸入是 4 個 120 秒、44.1 kHz 立體聲的 Ogg Vorbis（腳本用 ffmpeg 產生，SHA-256 在 log 檔頭）。這支工具**沒有在手機上跑**；手機上量的是 gate player 裡兩段比較小的檢查，4.2 與 4.3 各有一張手機的表。量測時這個工作沒有在兩台機器上跑別的建置；Linux 桌機是多人共用的，同時有別的工作在跑，load average 在 3.5–10.6 之間（含這支工具自己，改後那一次比改前那一次高）。同一對量測之前用 `350af3f` 的函式庫跑過兩輪、用 `0021076` 的跑過一輪，數字和這裡相近（例如 Linux Release「淡出」那一列的 CPU 時間，`0021076` 是 89／177／535／1766 ms，這裡是 91／179／539／1764 ms）；那幾輪的 log 在 git 歷史裡（commit `3531b63`、`a438808`），這裡不引用。
>
> 這個工具用 `una_clip_load_memory` 載入已經讀進記憶體的獨立 .ogg 檔，**不經過 bundle**。從 bundle 載入多一步讀取，Vorbis 與 MP3 還多一步重排（重排時 bank 與新串流短暫並存，見 6.5），所以這裡的時間與記憶體峰值不含那一段；切換與釋放的邏輯是同一份。

每一次「切換」是：載入下一個檔、等它 Ready、播放、等到 `VoiceStarted`。差別在怎麼處理上一個目標：

- **舊的停掉並釋放**：先 `Stop`（不淡出）、`Dispose`，再載新的。
- **舊的淡出 0.25 秒、clip 立刻釋放**：交叉淡出的寫法。
- **舊的停掉但不釋放**：忘了 `Dispose` 的寫法，最後才一起釋放。
- **連續載入 24 個、只播最後一個**：使用者快速捲過清單，中間的都沒播就丟掉。

每種情境在兩次切換之間等 0、5、30、100 ms 各跑一輪，Decode 與 Stream 各一遍，再用 Release、ASan + UBSan、TSan 三種建置各跑一遍。每個情境另外記下整個行程在那段時間用掉的 CPU 時間（`cpu_ms`：解碼工作之外也含輸出執行緒與工具自己的輪詢，所以只拿同一個情境的改前改後互相比）。4.3 的四種送法另外各跑一次。decode worker 只用了預設的數目（兩台機器都是 2 條），只有 1 條 worker 的設定沒有跑。

**判定**（不成立時該情境標 FAIL、程式以非 0 結束）：任何呼叫、clip、voice 回報錯誤；等待超過 30 秒；有命令被丟掉；全部停止並釋放後 15 秒內，引擎沒有回到「沒有 clip、沒有 clip 記憶體、沒有解碼工作、沒有 stream、沒有 voice」。時間只列出來，不判定。

**這個工具看得到什麼、看不到什麼**：看得到的是錯誤、卡住、釋放後的殘留，以及 voice 讀到還沒解出來的位置（`starved_frames`）。看不到的是真實輸出裝置的 xrun（Null 裝置不回報，`device_xruns` 在這裡永遠是 0）與排程命令遲到（工具沒有用排程時間下命令，`late_commands` 在這裡永遠是 0），所以這兩個數字不當成證據。

### 4.2 結果

兩台機器、三種建置合計 240 個情境（192 個切換、48 個 4.3 的送法），240 個通過；同一支工具連改前的函式庫再跑一遍，也是 240 個通過。sanitizer 都沒有報告。192 個切換情境的 `starved_frames` 全部是 0，改前改後都是。其中真正有可能不是 0 的是「淡出」的 48 個情境（Decode 模式下，其他三種情境的 voice 活不過 Ready 時已經解好的 8192 frames，約 171 ms，不可能缺資料）；改後這 48 個裡，Decode 的 24 個正是「clip 已經釋放、解碼只解到淡出讀得到的地方就停」的情況，包含解碼很慢的 TSan 建置。全部釋放後引擎回到空的時間最長 40.4 ms（TSan 建置；改前 76.9 ms，TSan 建置）。「連續載入」在間隔 0 ms 時，24 個裡有 17 到 23 個是還沒 Ready 就被釋放的，也都正常收掉。

Release 建置、改後的數字（時間從「載入新目標的呼叫」算起；第一個 frame 進混音的時間受 5.3 ms 的裝置週期量化；「最多」「最高」是工具每 0.2 ms 輪詢一次看到的最大值，更短的峰值看不到，所以是下限）：

| 平台 | 模式 | 情境 | 新目標第一個 frame 進混音（四種間隔的中位數範圍） | 單次最大 | 同時存活的 clip 最多 | 同時在解的工作最多 | clip 記憶體最高 |
|---|---|---|---|---|---|---|---|
| Linux x64 | Decode | 舊的停掉並釋放 | 2.4–6.5 ms | 12.6 ms | 2 | 2 | 47.6 MB |
| Linux x64 | Decode | 舊的淡出 0.25 秒、clip 立刻釋放 | 2.0–6.5 ms | 8.8 ms | 16 | 2 | 370.2 MB |
| Linux x64 | Decode | 舊的停掉但不釋放 | 5.1–7.0 ms | 10.3 ms | 8 | 8 | 196.4 MB |
| Linux x64 | Decode | 連續載入 24 個、只播最後一個 | 1.7–6.8 ms | 6.8 ms | 3 | 3 | 26.1 MB |
| Linux x64 | Stream | 舊的停掉並釋放 | 3.3–6.5 ms | 7.5 ms | 2 | 1 | 3.0 MB |
| Linux x64 | Stream | 舊的淡出 0.25 秒、clip 立刻釋放 | 5.1–7.0 ms | 7.5 ms | 16 | 1 | 24.3 MB |
| Linux x64 | Stream | 舊的停掉但不釋放 | 3.3–6.6 ms | 7.5 ms | 8 | 1 | 12.1 MB |
| Linux x64 | Stream | 連續載入 24 個、只播最後一個 | 2.9–14.7 ms | 14.7 ms | 3 | 3 | 4.5 MB |
| macOS arm64（M1） | Decode | 舊的停掉並釋放 | 4.8–6.5 ms | 8.6 ms | 2 | 2 | 47.6 MB |
| macOS arm64（M1） | Decode | 舊的淡出 0.25 秒、clip 立刻釋放 | 5.1–6.5 ms | 7.7 ms | 16 | 2 | 370.2 MB |
| macOS arm64（M1） | Decode | 舊的停掉但不釋放 | 5.0–6.6 ms | 9.5 ms | 8 | 8 | 196.4 MB |
| macOS arm64（M1） | Decode | 連續載入 24 個、只播最後一個 | 2.8–4.9 ms | 4.9 ms | 2 | 2 | 26.1 MB |
| macOS arm64（M1） | Stream | 舊的停掉並釋放 | 5.2–7.9 ms | 13.1 ms | 3 | 1 | 4.5 MB |
| macOS arm64（M1） | Stream | 舊的淡出 0.25 秒、clip 立刻釋放 | 6.3–7.8 ms | 13.3 ms | 16 | 1 | 24.3 MB |
| macOS arm64（M1） | Stream | 舊的停掉但不釋放 | 5.9–8.3 ms | 12.8 ms | 8 | 1 | 12.1 MB |
| macOS arm64（M1） | Stream | 連續載入 24 個、只播最後一個 | 7.6–13.1 ms | 13.1 ms | 6 | 6 | 9.1 MB |

Decode 模式改前與改後（同一輪、同一台機器；CPU 時間是整個行程的）：

| 平台 | 情境（Decode） | 版本 | CPU 時間：間隔 0 / 5 / 30 / 100 ms | 同時在解的工作最多 | 同時存活的 clip 最多 | clip 記憶體最高 | 新目標第一個 frame（中位數範圍／單次最大） |
|---|---|---|---|---|---|---|---|
| Linux x64 | 舊的停掉並釋放 | 改前 | 268 / 316 / 858 / 2694 ms | 3 | 3 | 73.7 MB | 1.9–6.5 ／ 6.8 ms |
| Linux x64 | 舊的停掉並釋放 | 改後 | 135 / 264 / 843 / 2618 ms | 2 | 2 | 47.6 MB | 2.4–6.5 ／ 12.6 ms |
| Linux x64 | 舊的淡出 0.25 秒、clip 立刻釋放 | 改前 | 307 / 448 / 1157 / 2552 ms | 16 | 16 | 392.9 MB | 6.5–10.2 ／ 16.3 ms |
| Linux x64 | 舊的淡出 0.25 秒、clip 立刻釋放 | 改後 | 91 / 179 / 539 / 1764 ms | 2 | 16 | 370.2 MB | 2.0–6.5 ／ 8.8 ms |
| Linux x64 | 舊的停掉但不釋放 | 改前 | 85 / 163 / 548 / 1249 ms | 8 | 8 | 196.4 MB | 5.0–7.1 ／ 7.5 ms |
| Linux x64 | 舊的停掉但不釋放 | 改後 | 95 / 164 / 556 / 1311 ms | 8 | 8 | 196.4 MB | 5.1–7.0 ／ 10.3 ms |
| Linux x64 | 連續載入 24 個、只播最後一個 | 改前 | 75 / 204 / 801 / 2462 ms | 5 | 5 | 53.7 MB | 1.8–5.3 ／ 5.3 ms |
| Linux x64 | 連續載入 24 個、只播最後一個 | 改後 | 79 / 184 / 780 / 2441 ms | 3 | 3 | 26.1 MB | 1.7–6.8 ／ 6.8 ms |
| macOS arm64（M1） | 舊的停掉並釋放 | 改前 | 280 / 343 / 839 / 2621 ms | 3 | 3 | 73.7 MB | 1.9–6.0 ／ 9.6 ms |
| macOS arm64（M1） | 舊的停掉並釋放 | 改後 | 141 / 260 / 852 / 2603 ms | 2 | 2 | 47.6 MB | 4.8–6.5 ／ 8.6 ms |
| macOS arm64（M1） | 舊的淡出 0.25 秒、clip 立刻釋放 | 改前 | 268 / 401 / 1137 / 2314 ms | 16 | 16 | 392.9 MB | 5.6–7.8 ／ 11.8 ms |
| macOS arm64（M1） | 舊的淡出 0.25 秒、clip 立刻釋放 | 改後 | 89 / 175 / 569 / 1717 ms | 2 | 16 | 370.2 MB | 5.1–6.5 ／ 7.7 ms |
| macOS arm64（M1） | 舊的停掉但不釋放 | 改前 | 87 / 177 / 566 / 1137 ms | 8 | 8 | 196.4 MB | 5.1–6.8 ／ 9.5 ms |
| macOS arm64（M1） | 舊的停掉但不釋放 | 改後 | 80 / 161 / 553 / 1140 ms | 8 | 8 | 196.4 MB | 5.0–6.6 ／ 9.5 ms |
| macOS arm64（M1） | 連續載入 24 個、只播最後一個 | 改前 | 79 / 188 / 774 / 2421 ms | 4 | 4 | 52.1 MB | 3.1–7.0 ／ 7.0 ms |
| macOS arm64（M1） | 連續載入 24 個、只播最後一個 | 改後 | 67 / 177 / 767 / 2411 ms | 2 | 2 | 26.1 MB | 2.8–4.9 ／ 4.9 ms |

手機上量的是其中一種情況：一 Ready 就播，馬上用 250 ms 的淡出停掉並釋放 clip，看解碼什麼時候結束、淡出有沒有缺資料（gate player 的 `device way=release_in_fade`；各一次執行、每種素材 3 次；`logs/pixel7a/gate_seek_ahead.txt`、`logs/iphone11/gate_seek_ahead.txt`，改前是同名加 `_before` 的檔，player 的程式相同、函式庫換成 `197783f` 的）：

| 裝置 | 素材 | 解碼在 `Stop` 後多久結束：改前（3 次） | 改後（3 次） | clip 釋放（從 `Stop` 算）：改前 | 改後 | 淡出中缺資料的 frame |
|---|---|---|---|---|---|---|
| iPhone 11 | 120 秒 Vorbis | 239.4–240.8 ms | 2.4–4.4 ms | 250.7–250.8 ms | 250.6–250.7 ms | 0 |
| iPhone 11 | 120 秒 MP3 | 168.8–170.1 ms | 2.6–3.0 ms | 250.8–250.9 ms | 250.6–250.7 ms | 0 |
| Pixel 7a | 120 秒 Vorbis | 253.2–259.7 ms | 4.6–24.2 ms | 255.9–259.7 ms | 252.3–252.6 ms | 0 |
| Pixel 7a | 120 秒 MP3 | 224.6–261.8 ms | 13.4–23.8 ms | 254.5–261.8 ms | 252.5–252.6 ms | 0 |

怎麼讀：

- **釋放之後不再解沒有人會聽的部分，省的是 CPU 與排隊。** 「淡出」那一列同時在解的工作從 16 個變成最多 2 個，整個行程的 CPU 時間在 Linux 上是 307 / 448 / 1157 / 2552 ms 變成 91 / 179 / 539 / 1764 ms，M1 上是 268 / 401 / 1137 / 2314 ms 變成 89 / 175 / 569 / 1717 ms（間隔 30 ms 以內少了 50–70%，間隔 100 ms 少了 26–31%）。兩次切換隔得越久，舊 clip 在被釋放之前已經解得越多，省的就越少：間隔 100 ms 時整首（約 150 ms）已經解了大半。「停掉並釋放」在間隔 0 ms 時是 Linux 268 → 135 ms、M1 280 → 141 ms。「停掉但不釋放」沒有變：沒有 `Dispose()` 就照舊解到完。
- **手機上**：改前，解碼在 `Stop` 之後一路跑到整首解完，或跑到 voice 淡出結束、clip 被收掉為止（iPhone 11：169–241 ms；Pixel 7a：225–262 ms，那支手機上整首要解三百毫秒上下，比淡出長）；改後在 `Stop` 之後 2.4–4.4 ms（iPhone 11）、4.6–24.2 ms（Pixel 7a）就結束。clip 仍然是淡出結束時才釋放（約 250 ms），淡出中沒有缺資料，24 次都是 0。
- **新目標多久有聲音**：各情境的中位數在 1.7–14.7 ms，單次最大 14.7 ms（裝置週期是 5.3 ms）。這是桌機與 M1；手機的單次載入時間見 5.3，手機上的連續切換沒有量。同優先權的解碼工作輪流各解一段（48000 frames），新 clip 最多等排在前面的每個工作各解一段，不必等它們整首解完（`Services.cpp:220-257`）。改前，還在解的舊 clip 越多這段等待越長：「淡出」的 Decode 那一列，改前的中位數是 Linux 6.5–10.2 ms（單次最大 16.3 ms）、M1 5.6–7.8 ms（11.8 ms）；改後被釋放的舊 clip 不再排隊，是 Linux 2.0–6.5 ms（8.8 ms）、M1 5.1–6.5 ms（7.7 ms）。要讓新目標插到前面，載入時給它較大的 `priority`。
- **Decode 模式照樣會疊記憶體。** 整份 PCM 在解碼開始時就配置，而淡出中的 voice 留著舊 clip，所以快速切換 16 次時有 16 首歌的整份 PCM 同時存在（表裡的 370.2 MB），和舊 clip 解到哪裡無關；忘了釋放也是同樣的結果。改前是 392.9 MB，差的是每首 1.5 MB 的壓縮資料：解碼一停就放掉了。這不是洩漏（釋放後都回到 0），但在手機上足以被系統砍掉。**會快速切換的目標請用 Stream**（同一情境是 24.3 MB），或先停掉舊的、不要淡出。
- **「舊的停掉並釋放」在 Decode 模式同時存在的 clip 從 3 個變成 2 個**（73.7 → 47.6 MB）：`Dispose()` 自己收回這個 clip 已經停掉的 voice，解碼工作在下一輪就丟掉，不必等下一次 `Update` 與分段邊界。

### 4.3 剛開始播就把 voice 送到還沒解到的位置

一 Ready 就播，這時只解了開頭零點幾秒到幾秒；接著用四種方式把 voice 送到後面（3.4 描述的行為）：`Seek` 到結尾前 2 秒；`Seek` 到中間；不 seek，直接用 `startFrame` 從中間開始播；每 25 ms `Seek` 一次、連續 6 個位置（50、20、80、35、65、90 %，拖動進度條的樣子）。「靜音」是 voice 讀到沒解的資料的總長度（引擎的 `starved_frames` 換算成時間）。

Decode 模式，桌機與 M1（「呼叫時已解到」是改前與改後兩次執行各自的值；「沒有」是量測結束時還沒解完，TSan 建置解一首要六秒上下）：

| 平台 | 建置 | 情境 | 呼叫時已解到 | 靜音：改前 | 靜音：改後 | 整首解完：改前 | 整首解完：改後 |
|---|---|---|---|---|---|---|---|
| Linux x64 | Release | seek 到結尾前 2 秒 | 2.0 ／ 2.6 秒 | 149.3 ms | 0.0 ms | 154.5 ms | 151.3 ms |
| Linux x64 | Release | seek 到中間（60 秒） | 3.3 ／ 3.4 秒 | 74.7 ms | 0.0 ms | 154.0 ms | 157.3 ms |
| Linux x64 | Release | 從中間開始播（`startFrame`） | 0.2 ／ 0.2 秒 | 80.0 ms | 0.0 ms | 156.1 ms | 164.2 ms |
| Linux x64 | Release | 連續 seek 到 6 個位置（每 25 ms 一次） | 2.8 ／ 2.3 秒 | 64.0 ms | 0.0 ms | 153.8 ms | 194.3 ms |
| Linux x64 | TSan | seek 到結尾前 2 秒 | 0.2 ／ 0.2 秒 | 2000.0 ms | 5.3 ms | 沒有 | 沒有 |
| Linux x64 | TSan | seek 到中間（60 秒） | 0.2 ／ 0.2 秒 | 3312.0 ms | 5.3 ms | 沒有 | 6287.1 ms |
| Linux x64 | TSan | 從中間開始播（`startFrame`） | 0.2 ／ 0.2 秒 | 3306.7 ms | 10.7 ms | 沒有 | 7601.2 ms |
| Linux x64 | TSan | 連續 seek 到 6 個位置（每 25 ms 一次） | 0.2 ／ 0.2 秒 | 5941.3 ms | 48.0 ms | 6266.5 ms | 7378.0 ms |
| macOS arm64（M1） | Release | seek 到結尾前 2 秒 | 0.8 ／ 4.7 秒 | 138.7 ms | 0.0 ms | 142.2 ms | 136.7 ms |
| macOS arm64（M1） | Release | seek 到中間（60 秒） | 0.5 ／ 0.4 秒 | 122.7 ms | 0.0 ms | 191.4 ms | 194.3 ms |
| macOS arm64（M1） | Release | 從中間開始播（`startFrame`） | 0.2 ／ 0.2 秒 | 122.7 ms | 5.3 ms | 193.2 ms | 192.8 ms |
| macOS arm64（M1） | Release | 連續 seek 到 6 個位置（每 25 ms 一次） | 0.6 ／ 0.4 秒 | 176.0 ms | 0.0 ms | 191.2 ms | 207.2 ms |
| macOS arm64（M1） | TSan | seek 到結尾前 2 秒 | 0.2 ／ 0.3 秒 | 2000.0 ms | 5.3 ms | 沒有 | 沒有 |
| macOS arm64（M1） | TSan | seek 到中間（60 秒） | 0.3 ／ 0.2 秒 | 3136.0 ms | 10.7 ms | 沒有 | 5983.4 ms |
| macOS arm64（M1） | TSan | 從中間開始播（`startFrame`） | 0.2 ／ 0.2 秒 | 3141.3 ms | 26.7 ms | 沒有 | 6001.9 ms |
| macOS arm64（M1） | TSan | 連續 seek 到 6 個位置（每 25 ms 一次） | 0.2 ／ 0.2 秒 | 5653.3 ms | 58.7 ms | 5979.1 ms | 6021.0 ms |

兩支手機（gate player 的 `device way=seek_ahead`：經真實的輸出裝置，iPhone 11 是 CoreAudio 128 frames、Pixel 7a 是 AAudio 96 frames，都是 48 kHz；只做兩種 `Seek`；各一次執行、每格 3 次；log 同 4.2 的手機表）：

| 裝置 | 素材 | seek 到 | 靜音：改前（3 次） | 靜音：改後（3 次） | 整首解完：改前 | 整首解完：改後 |
|---|---|---|---|---|---|---|
| iPhone 11 | 120 秒 Vorbis | 結尾前 2 秒 | 229 ms | 0 ms | 234–235 ms | 232–237 ms |
| iPhone 11 | 120 秒 Vorbis | 中間（60 秒） | 112–115 ms | 0 ms | 234–235 ms | 236–237 ms |
| iPhone 11 | 120 秒 MP3 | 結尾前 2 秒 | 160–163 ms | 0 ms | 164–168 ms | 164–165 ms |
| iPhone 11 | 120 秒 MP3 | 中間（60 秒） | 80 ms | 0 ms | 166–168 ms | 166–167 ms |
| iPhone 11 | 120 秒 PCM | 結尾前 2 秒 | 83–85 ms | 0 ms | 87–89 ms | 85–88 ms |
| iPhone 11 | 120 秒 PCM | 中間（60 秒） | 40 ms | 0 ms | 86–88 ms | 87–88 ms |
| Pixel 7a | 120 秒 Vorbis | 結尾前 2 秒 | 292–352 ms | 0–2 ms | 298–359 ms | 298–332 ms |
| Pixel 7a | 120 秒 Vorbis | 中間（60 秒） | 198–216 ms | 4 ms | 357–419 ms | 319–352 ms |
| Pixel 7a | 120 秒 MP3 | 結尾前 2 秒 | 264–308 ms | 0–2 ms | 269–314 ms | 295–414 ms |
| Pixel 7a | 120 秒 MP3 | 中間（60 秒） | 156–186 ms | 0–2 ms | 277–301 ms | 214–297 ms |
| Pixel 7a | 120 秒 PCM | 結尾前 2 秒 | 140 ms | 0 ms | 144 ms | 138–174 ms |
| Pixel 7a | 120 秒 PCM | 中間（60 秒） | 70–114 ms | 0 ms | 132–210 ms | 118–148 ms |

- **Release 建置**：改前的靜音就是循序解碼追到目標所需的時間，64.0–176.0 ms；改後 Linux 四種都是 0，M1 4 個裡 3 個是 0，其餘是 5.3 ms（一個裝置週期是 5.3 ms）。不是 0 的那幾次，是 mixer 在解碼工作把目標那一小段解出來之前先算了一兩個 block。
- **手機**：iPhone 11 改前 40–229 ms，改後 18 次都是 0。Pixel 7a 改前 70–352 ms，改後 18 次裡 9 次是 0、9 次是 2–4 ms（它的裝置週期是 2 ms）。兩支手機改後都沒有 xrun。這是每格 3 次、同一天的一次執行，不是分布。
- **之前的兩次執行**（同一天，`gate_seek_ahead_350af3f.txt` 與 `gate_seek_ahead_0021076.txt`，player 與函式庫是檔名上的 commit）：靜音在 iPhone 11 上兩次都是 0 ms，Pixel 7a 上兩次都是 0–4 ms；淡出中釋放時解碼在 `Stop` 之後 1.6–4.7 與 2.3–4.8 ms（iPhone 11）、6.4–23.9 與 5.3–20.4 ms（Pixel 7a）結束。和表裡的那一次沒有看得出來的差別：之後的修正管的是第二次 `Stop`、`Stop` 之前排著的 seek 這些情況，這兩段都沒有做。
- **解碼慢的時候**（拿 TSan 建置當例子）：改前 seek 到結尾前 2 秒，2000 ms 全部是靜音，voice 沒有發出任何聲音就結束了；改後靜音 5.3 ms，最後 2 秒有播出來。seek 到中間，改前靜音 3.1–3.3 秒，改後 5.3–10.7 ms。連續 seek 6 處，改後是 48.0–58.7 ms（每到一個新位置都要等解碼工作換過去），改前是 5.7–5.9 秒。
- **整首解完的時間**：前三種送法改前改後最多差 8.1 ms，有快有慢（Linux 154.0–156.1 → 151.3–164.2 ms，M1 142.2–193.2 → 136.7–194.3 ms）。連續 seek 6 處是 Linux 慢了 40.5 ms、M1 慢了 16.0 ms：每換一個位置第二個解碼器要重新 seek，循序解碼走到每一段先解過的區域也要接一次。手機上 iPhone 11 改前改後相同（幾毫秒內）；Pixel 7a 每次載入之間的差距本來就大（第 8 節），看不出差別。
- **Stream 沒有變**：`Seek` 之後的靜音在 Release 與 ASan 建置是 5.3 ms（一個裝置週期是 5.3 ms），TSan 建置是 5.3–16.0 ms，和目標位置無關；連續 seek 6 處每次都有，合計 32.0–42.7 ms；用 `startFrame` 從中間開始播是 0.0 ms。
- **沒有量的**：手機上的 `startFrame` 與連續 seek；兩個 voice 同時在不同的沒解位置（3.4）；平台解碼器（不適用，3.4）。

## 5. 載入時間與記憶體

### 5.1 Unity 播放器內的對照（Linux Standalone Player）

> 出處：Linux x64 桌機（Ryzen 9 5950X）；函式庫 commit `1462fd4`；`logs/linux/unity_player_bench.txt`、`logs/linux/unity_player_bench_summary.txt`；2026-11-27。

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
|  | `UNAudioAssetBundles`（Decode，同步讀） | 10.80 ms | 11.16 ms | 89.27 ms（背景） | 23.04 MB |

怎麼讀這張表：Unity 的 Decompress On Load 把整首歌在主執行緒解完（209 ms）；UNAudio 的呼叫 0.14 ms 就返回，4.4 ms 後可以開始播，其餘在背景解。Compressed In Memory / Streaming 對 Unity 來說本來就很快，UNAudio 的價值在於之後的播放走它自己的低延遲輸出與時鐘。`UNAudioAssetBundles.LoadClip`（同步版）在呼叫裡用 `AsyncReadManager` 把壓縮資料讀完，21 MB 的 PCM 會佔住主執行緒 11 ms，大檔請用 `LoadClipAsync`。

**Managed 配置**：以 `GC.GetTotalMemory` 前後差量測（粒度是一個 4 KB 的配置區塊）。六種素材的中位數，`UNAudioBundle` 路徑是 0 bytes（單次最大 8192），`UNAudioAssetBundles` 路徑是 0 bytes（單次最大 20480）；0.25 秒的音效和 21 MB 的歌落在同一個範圍，所以這是字串與小物件，沒有和音檔大小成比例的 managed 配置。更細的逐次配置數字沒有量。

### 5.2 各階段時間與完整引擎流程（native 工具）

> 出處：Linux x64 桌機、Mac mini M1（macOS 26.3）、Waydroid（Android 13 x86_64 容器，同一台桌機）；函式庫 commit `1462fd4`；`logs/linux/native_bench.txt`、`logs/macos_m1/native_bench.txt`、`logs/waydroid/native_bench.txt`；2026-11-27。這一小節沒有任何手機的數字。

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

LZMA bundle 沒有隨機存取，讀這首歌要先解掉排在前面的所有資料（Linux 上 357.8 ms，LZ4 是 2.4 ms）。一個行程第一次遇到 Vorbis bank 時還要解開內嵌的 setup 表：只跑一次的那一列（`first_use=1`）重排容器比 7 次取最小值多 6.9 ms（macOS M1 7.1 ms，Waydroid 7.8 ms）。這張表（各階段時間）**沒有在手機上量**（`una_bundle_probe` 沒有在手機上跑）；手機上量的是整段流程，見 5.3。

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

### 5.3 手機實機（device gate player）

> 出處：iPhone 11（機型代號 iPhone12,1，iOS 26.5）`logs/iphone11/gate.txt`，2026-11-30T11:51:34Z；Pixel 7a（Android 17）`logs/pixel7a/gate.txt`，2026-11-30T11:51:58Z。兩支手機上的 player 都由 commit `1462fd4` 建置（各自結果裡的 `build` 行）；執行用的腳本是 commit `3007b47`。**各一支手機；表裡是每支手機第一次執行的結果。** iPhone 11 同一天後來又跑了兩次（`logs/iphone11/gate_2_second_start.txt`、`gate_3.txt`，腳本 commit `fc4f50a`），整首解碼時間三次的對照在 7.1。**這張表是 decode thread 優先權調高之前（`1462fd4`）的數字**；調高之後 iPhone 11 的「到 READY」「第一個 frame」「全部解完」都變快，見 7.1。

同一個 bundle 打進 Unity 6000.3.21f1 的 IL2CPP Development build，在 iPhone 11（A13，iOS 26.5，CoreAudio 128 frames @ 48 kHz，回報延遲 12.8 ms）與 Pixel 7a（Tensor G2，Android 17，AAudio 96 frames @ 48 kHz，回報延遲 14.5 ms）上經真實輸出裝置執行，每個素材 5 次（`logs/iphone11/gate.txt`、`logs/pixel7a/gate.txt`，各是該手機 2026-11-30 第一次執行的結果；player 由 commit `1462fd4` 建置）。「呼叫佔用主執行緒」是 `LoadClip` 那一個呼叫的時間，其餘欄位從呼叫開始算：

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
|  |  | Pixel 7a | 0.08 ms | 22.4 ms | 24.9 / 34.2 ms | 不適用 | 5.95 / 5.95 MB |
| 120 秒 PCM | Decode 16-bit | iPhone 11 | 0.02 ms | 14.6 ms | 16.2 / 18.1 ms | 361.1 ms | 23.04 / 44.21 MB |
|  |  | Pixel 7a | 0.03 ms | 54.1 ms | 54.5 / 68.3 ms | 187.3 ms | 23.04 / 44.21 MB |
| 0.25 秒 Vorbis 音效 | Decode 16-bit | iPhone 11 | 0.03 ms | 3.3 ms | 5.3 / 5.4 ms | 5.3 ms | 48 / 48 KB |
|  |  | Pixel 7a | 0.06 ms | 2.5 ms | 3.6 / 14.6 ms | 3.6 ms | 48 / 48 KB |

35 次載入（每支手機）`starved` 與 `xruns` 都是 0。記憶體是 UNAudio 自己的 `ClipMemoryBytes`，單位是 10^6 bytes（23.04 MB 是 23,040,000 bytes）；表裡兩欄都是 5 次的中位數。「看到的峰值」是每一次裡量測迴圈取樣看到的最大值，短於一個取樣間隔的峰值看不到（Stream 模式重排容器的那一段就沒有被看到；Pixel 7a 的 0.25 秒音效 5 次裡有 1 次看到 61,521 bytes，其餘是 48,000）。Pixel 7a 另外有 `/proc` 的 RSS 差量（`rss_delta_kb`，1 kB = 1024 bytes）：Decode 一首歌 19,520–25,768 kB（20.0–26.4 MB），Stream 3,288–8,900 kB（3.4–9.1 MB）；iPhone 上沒有這個數字。

同一個 player 裡 Unity 自己載入同一批 clip（`AssetBundle.LoadAsset<AudioClip>`，各一次，給個量級；Development build 的 Unity 載入時間可能和正式版不同）：

| 素材 | Unity 的 Load Type | iPhone 11：`LoadAsset` 佔用主執行緒 | Pixel 7a | Unity 回報的記憶體 |
|---|---|---|---|---|
| 120 秒 Vorbis | Decompress On Load | 292.0 ms | 340.0 ms | 21.17 MB |
| 120 秒 Vorbis | Compressed In Memory | 1.8 ms | 5.0 ms | 3.61 MB |
| 120 秒 MP3 | Compressed In Memory | 1.1 ms | 2.4 ms | 3.36 MB |
| 120 秒 PCM | Decompress On Load | 15.7 ms | 23.6 ms | 21.17 MB |
| 0.25 秒 Vorbis 音效 | Decompress On Load | 0.9 ms | 1.0 ms | 44.9 KB |

怎麼讀：手機上的結論和桌機相同，呼叫本身不佔主執行緒（中位數 0.02–0.08 ms），一首 120 秒的歌 6.5–54.5 ms 後第一個 frame 進混音（各素材的中位數），Unity 的 Decompress On Load 則把主執行緒佔住 292–340 ms。但 **Decode 模式在背景把整首解完的時間，兩支手機上都比 Unity 自己解久**（Vorbis：iPhone 11 是 822 對 292 ms，Pixel 7a 是 387 對 340 ms），**而且 iPhone 11 比 Pixel 7a 慢約一倍**（三種整首解碼，iPhone 11 對 Pixel 7a：822／387、561／296、361／187 ms）。這幾個數字在 log 的哪幾行、兩邊為什麼不是同一件工作、可能的原因與影響，見 7.1。平台解碼器（AudioToolbox / MediaCodec）沒有在手機上量：gate player 用預設的 `Auto`，走的是內建解碼器。

### 5.4 不可信的 bundle 最多花多少

> 出處：Linux x64 桌機（Ryzen 9 5950X，Release）；函式庫 commit `1462fd4`；`logs/linux/unpack_budget.txt`；2026-11-27。手機上沒有量。

native 讀取把檔案當成不可信的輸入。每次 `Open`、每次讀一個 clip 各有一份解壓預算 `max(2 MB, 16 × 檔案大小)`（上限 4 GB；這一段的 MB 都是 2^20 bytes），超過就回 `UnsupportedFormat`，而且是在解壓那一段之前就拒絕。下表是刻意做到「剛好在預算內」的檔案在 Linux（Ryzen 9 5950X，Release）上實際花掉的時間，也就是同樣大小的檔案能被接受的最壞情況（`logs/linux/unpack_budget.txt`）：

| 檔案（LZMA，內容全是 0：最會膨脹的資料） | 檔案大小 | 預算 | 花掉的時間 | 行程記憶體峰值 |
|---|---|---|---|---|
| clip 物件排在 1.9 MB 的資料後面 | 0.6 KB | 2.0 MB | Open 3.8 ms | 6 MB |
| 一個 1.9 MB 的 clip | 0.6 KB | 2.0 MB | 讀 clip 5.8 ms | 8 MB |
| clip 物件排在 63 MB 的資料後面 | 4.0 MB | 64 MB | Open 94.7 ms | 6 MB |
| 一個 63 MB 的 clip | 4.0 MB | 64 MB | 讀 clip 130.1 ms | 70 MB |
| 248 MB 的資料後面一個 248 MB 的 clip | 32 MB | 512 MB | 讀 clip 904.4 ms | 263 MB |
| 一個 505 MB 的 clip | 32 MB | 512 MB | 讀 clip 1139.6 ms | 517 MB |

超過預算的對照檔全部被拒絕（同一個 log）。審查用的 480 KB 解成 3.4 GB 的檔在 0.1 ms 內被拒；開檔時被拒的檔裡最慢的是 lzma_many_files.bin，3.2 ms（它在被拒之前已經在預算內解了一部分）；讀 clip 時被拒的都在 0.1 ms 以內。這個上限是**每次呼叫**的：LZMA 區塊只能從頭解，所以一個 1 MB 的 LZMA 檔裡有 200 個 clip、每個都排在 14 MB 的資料後面時，每讀一個 clip 最多 26 ms，200 個全讀就是 3.6 秒。開檔本身只解一遍（同一個檔 19.0 ms；400 個 serialized file 擠在一個 LZMA 區塊的檔 20.5 ms）。這些都只在 Linux 桌機量過，手機上會更慢，沒有量。

## 6. 格式、正確性與平台

### 6.1 bundle 裡實際存的是什麼

> 這一節沒有另外標出處的數字：Linux x64 桌機，函式庫 commit `1462fd4`，2026-11-27，log 檔名寫在句子裡（路徑都在 `Native~/Measurements/logs` 底下）。手機與 Mac 的數字會寫明裝置。

Unity 打包時不管 Load Type，都把 AudioClip 的音訊存成一個 **FSB5 bank**（FMOD 的容器），放在 bundle 的 `.resource` 節點；AudioClip 物件只記「哪個檔、offset、size」。三種 Load Type 存的音訊資料相同（整個 bank 只有 header 裡 offset 36–43 的 8 bytes 不同，是 FMOD 的雜湊欄位；`logs/linux/loadtype_banks.txt`），差別只在 Unity 執行期怎麼用它。UNAudio 讀 bundle 目錄與物件表後直接取那一段。下表是 Unity 6000.3.21f1 實際打出來的 bundle 內容，以及 UNAudio 怎麼解：

| Unity 匯入的 Compression Format | bundle 裡實際的資料 | 內建解碼器（所有平台的預設） | 平台解碼器（`UNAudioDecoder.Platform` 才用） |
|---|---|---|---|
| PCM | FSB5 PCM16 | 原地讀 | 無 |
| ADPCM | FSB5 IMA ADPCM（每聲道 36 bytes 一個 block，64 frames） | 內建，原地解 | 無 |
| Vorbis | FSB5 Vorbis：沒有 Ogg 外殼，三個 Vorbis header 都拿掉，setup header 只留 CRC-32 | 從內嵌的 FMOD setup 表（161 組）還原 header、重排成標準 Ogg，交給 stb_vorbis | Android：MediaCodec |
| MP3（只有 Android / iOS 等行動平台有；Standalone 匯入時 Unity 自己改成 PCM） | FSB5 MPEG：每個 frame 後補零到 4 bytes | 去掉補零，交給 dr_mp3 | iOS / macOS：AudioToolbox；Android：MediaCodec |

### 6.2 和 Unity 自己解出來的比對

**比對範圍**（`AudioClip.GetData`；Linux 與 Android 目標各兩個 bundle，`logs/linux/accuracy_vs_unity.txt`）：frame 數全部相同、互相關對齊的延遲全部是 0。PCM（18 個 clip）與 ADPCM（12 個）換成 16-bit 後逐 sample 相同，含 6 聲道。Vorbis（12 個）最大誤差 5.3e-5，訊雜比最低 75.2 dB；Unity 的 Decompress On Load 在記憶體裡是 16-bit，這個誤差不到 2 個 LSB。MP3（4 個，只有行動平台有）的 sample 值和 Unity 差很多（最大 3.3e-2）：48 kHz 單聲道的測試 clip 裡，Unity 解出來的 16–22 kHz 三個頻段比 UNAudio 低 23–33 dB，而 UNAudio 和 ffmpeg 各頻段的能量相同（`logs/linux/mp3_bands.txt`；22 kHz 以上兩邊都只剩雜訊底，立體聲沒有另外分析）。UNAudio 的 MP3 解碼器和 ffmpeg 的 sample 值差在 3.6e-7 以內，這是 repo 裡 5 個 MP3 測試檔的結果，不是 bundle 裡的 clip（`tests_release.log` 的 `max |ours - ffmpeg|`）。所以 44.1 / 48 kHz 的 MP3 聽起來高頻會比 Unity 多。

**Vorbis 的各種編碼設定**：238 個變體（Unity 實際存下來的 8 種取樣率 8000 / 11000 / 16000 / 22050 / 24000 / 32000 / 44100 / 48000，單聲道、立體聲與 5.1，quality 1–100）在 Linux 與 Android 目標各解一次，全部解得出來、frame 數等於 `AudioClip.length × 取樣率`、和原始訊號對齊的延遲 0（相關係數最低 0.667；`logs/linux/vorbis_variants.txt`）。Unity 會改取樣率：要求 11025 存成 11000，96000 與 192000 存成 48000。

### 6.3 為什麼預設不用平台解碼器

**結論與數字**：這些格式在 Apple 與 Android 上都沒有可供應用程式取回 PCM 的硬體解碼，系統提供的也是軟體解碼器，而且比內建的慢。量到的數字：

| 環境 | 素材 | 內建 | 平台解碼器 | 對齊 |
|---|---|---|---|---|
| macOS 26.3，Apple M1 | 120 秒 44.1 kHz 立體聲 MP3 | dr_mp3 61.7 ms（1946× 即時） | AudioToolbox 154.8 ms（775×） | AudioToolbox 交出的 PCM 比內建解碼器少開頭的 529 frames（MP3 解碼器的延遲；529 是程式裡的常數，沒有另外的 log），UNAudio 補回 529 frames 靜音；補完之後的對齊由 `PlatformDecoder.KeepsTheBuiltInTimeline` 測試檢查。帶 LAME tag 的 MPEG-2 檔時間軸對不上，這種檔一律退回內建 |
| Waydroid（Android 13，x86_64 容器，Ryzen 9 5950X） | 120 秒 44.1 kHz 立體聲 Vorbis | stb_vorbis 103.2 ms（1163×） | MediaCodec 580.4 ms（207×） | frame 數相同，對齊由同一個測試檢查（MediaCodec 輸出 16-bit） |
| 同上 | 120 秒 MP3 | 72.5 ms（1656×） | 352.2 ms（341×） | MediaCodec 同樣少 529 frames，同樣補回 |
| 同上 | 0.25 秒 Vorbis 音效 | 0.23 ms | 12.4 ms（另加建立 codec 1.5 ms） | 同上 |

原始資料是 `logs/macos_m1/native_bench.txt` 與 `logs/waydroid/native_bench.txt` 裡 `decoder=AudioToolbox`／`MediaCodec`／`built-in` 的列。換算成倍數：AudioToolbox 慢 2.5 倍；MediaCodec 解長的 Vorbis 慢 5.6 倍、MP3 慢 4.9 倍，0.25 秒的音效慢 53 倍（每個 clip 都要付一次固定的啟動成本）。

MediaCodec 的數字是在 Waydroid 量的，**沒有在 Android 實機量過**；iOS 的 AudioToolbox 只在 macOS 上執行過，**沒有在 iPhone 上執行過**（在 Pixel 7a 與 iPhone 11 上跑的 gate player 用預設的 `Auto`，走內建解碼器）。另外，Decode 模式用平台解碼器、Stream 模式用內建解碼器時，同一個 clip 兩種模式的 sample 值會有解碼器取整等級的差異（時間對齊相同）。

### 6.4 各平台的驗證程度

除了表裡另外標 commit 的，都在 commit `1462fd4` 上執行，log 在 `Native~/Measurements/logs`。表裡兩支手機的 gate player 由 `1462fd4` 建置，在 2026-11-30 執行；之後幾輪的手機執行列在第 2 節的表。

| 平台 | 編譯 | 測試 | log | 備註 |
|---|---|---|---|---|
| Linux x64 | ✅ GCC 16.2 | ✅ 168 個 gtest：Release、ASan + UBSan（另加 `float-cast-overflow`）、TSan 各 168/168，sanitizer 沒有報告（commit `c8a6050`，2026-11-30T22:3xZ）；Unity 6000.3.21f1 EditMode 38/38；Linux Standalone Player 對照量測；Linux Player 跑 gate（Unity 快取 → VFS、與 `GetData` 比對） | `linux/tests_*.log`、`linux/editmode.txt`、`linux/unity_player_bench.txt`、`linux/gate_linux_player.txt` | bundle 由同一版 Unity 打包：LZ4、LZ4 + `AssetBundleStripUnityVersion`、LZMA、未壓縮、`DisableWriteTypeTree` |
| macOS arm64 | ✅ Apple Clang 21（Mac mini M1，macOS 26.3） | ✅ Release 168/168，含 AudioToolbox 對齊測試；clang 的 ASan + UBSan（含 `float-cast-overflow`）168/168，沒有報告（都是 commit `c8a6050`，2026-11-30T22:33Z） | `macos_m1/tests_release.log`、`macos_m1/tests_asan_ubsan.log` | 讀的是 Android 與 Linux 目標的 bundle |
| Android x86_64 | ✅ NDK（android-23） | ✅ Waydroid（Android 13）168/168（commit `c8a6050`，2026-11-30T22:38Z），含 MediaCodec 對齊測試（native 測試程式，從 shell 執行） | `waydroid/tests_release.log` | 模擬環境，不是手機；Unity App 沒有在上面跑 |
| Android arm64-v8a / armeabi-v7a | ✅ 編譯（各 44 個 `una_*` 符號、0 個其他符號）；arm64-v8a 與 x86_64 另打進一個 Unity IL2CPP 的 APK | ✅ arm64-v8a：gate player 在 Pixel 7a（Android 17）上跑完，28/28 個 clip 經 native 載入、frame 數與 Unity 相同、Unity 沒有建立 AudioClip；4 個逐 sample 比對（PCM、ADPCM 相同，Vorbis 相對誤差（RMS）1.19e-4，MP3 5.57e-2（就是桌機比對裡 `a44s_mp3_dol` 的訊雜比 25.1 dB，`logs/linux/accuracy_vs_unity.txt`），見 6.2 的 MP3 一段）；經 AAudio 載入 35 次，0 xrun、0 starved。❌ gtest 沒有在手機上跑；armeabi-v7a 未執行 | `android_build/symbols.txt`、`android_build/apk_jar_probe.txt`、`pixel7a/gate.txt` | 一支手機、一次執行。APK 裡沒有副檔名的 bundle 讀不了（預期，見下方 APK 一條），`.bundle` 讀得到 |
| iOS arm64 | ✅ 編譯（靜態函式庫，44 個 `una_*` 符號）；Unity 匯出的 Xcode 專案（IL2CPP）簽章後裝到手機 | ✅ gate player 在 iPhone 11（iOS 26.5）上跑完，28/28 個 clip 經 native 載入、frame 數與 Unity 相同、Unity 沒有建立 AudioClip；4 個逐 sample 比對的結果和 Pixel 7a 相同；經 CoreAudio 載入 35 次，0 xrun、0 starved。❌ gtest 沒有在手機上跑 | `macos_m1/ios_build.log`、`macos_m1/gate_ios_unsigned_build.txt`、`iphone11/gate.txt`、`iphone11/gate_2_second_start.txt`、`iphone11/gate_3.txt` | 一支手機、同一天三次執行（三個 log 裡不是時間或記憶體取樣的內容，也就是 `build`、`cache`、`vfs`、`file`、`device backend` 這些行，把其中的時間欄位 `request_ms`、`open_ms` 等拿掉之後逐行相同）；記憶體只有 UNAudio 自己的計數。全新安裝後的啟動有時不產生結果，原因是 Development build 的區域網路權限對話框，見 7.2 |
| Windows | ❌ 未編譯 | ❌ | 無 | `UnityBundle.cpp` 的 Windows 讀檔分支（`_fseeki64`）沒有編譯過 |

### 6.5 限制

- **bundle 與 bank 被當成不可信的輸入，但這不是證明過的保證**。做了什麼：
  - 每個大小與 offset 都先對照實際存在的資料再使用；LZ4 區塊上限 64 MB 且不超過壓縮資料的 255 倍；LZMA 字典上限 256 MB，視窗與輸出緩衝區隨實際解出的資料成長；名稱上限 4096 bytes；一個 clip 的 bank 上限 512 MB；archive 的 node 不得重疊、物件不得重疊、path id 不得重複；type tree 的走訪有工作量預算（每個 serialized file 一份）。
  - 每次 `Open`、每次讀一個 clip 各有一份**解壓預算** `max(2 MB, 16 × 檔案大小)`，上限 4 GB，LZ4 與 LZMA 解出的每個 byte 都算（LZMA 為了走到目標而解掉的也算）；超過就在解壓那一段之前回 `UnsupportedFormat`。所以一次呼叫的時間與記憶體跟檔案大小成正比，不會是「小檔案換來幾 GB」；它**不保證**大檔案很快，也不限制你呼叫幾次。實測的最壞情況見 5.4。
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
- **Android StreamingAssets**（`jar:file://…apk!/assets/…`）：`UNAudioBundle.Open` 只能原地讀 APK 裡**沒有壓縮**的項目。Unity 的 Android 建置只對幾種副檔名不壓縮（`.bundle`、`.unity3d`、`.resource`、`.ress`、`.obb`、`.unityexp`），所以沒有副檔名的 bundle（`BuildAssetBundles` 預設就是）在 APK 裡會被 DEFLATE 壓縮，開啟回 `IOError`；把檔名加上 `.bundle`，或改用 `AssetBundle.LoadFromFile` 加 `UNAudioAssetBundles`。用 Unity 6000.3.21f1 打的 IL2CPP APK 驗證過兩種情況：`.bundle` 的項目讀得到（28 個與 9 個 clip），沒有副檔名的被拒（`logs/android_build/apk_jar_probe.txt`）。這個 log 是在 Linux 主機上用 native 工具讀那個 APK；同一個 APK（SHA-256 相同）也在 Pixel 7a 上跑過，手機上的結果相同：沒有副檔名的回 `IOError`，`.bundle` 讀到 28 個 clip（`logs/pixel7a/gate.txt` 第 46–48 行）。
- Vorbis 與 MP3 的 bank 在載入 worker 上重排成標準串流時，bank 與新串流會短暫並存（3.6 MB 的歌重排要 1.7–3.1 ms，三個環境的 `convert_ms`），`UNAudioStats.ClipMemoryBytes` 會反映這個峰值。

## 7. 實機帶出的兩個發現（一個已修正，一個還沒解）

### 7.1 iPhone 11 上整首歌在背景解完特別慢：decode thread 的優先權，已修正

> 出處：iPhone 11（iPhone12,1，iOS 26.5）實機，2026-11-30，九次執行，每次都是全新安裝後跑；log 在 `logs/iphone11/`，每個檔的 `build` 行寫明 player 用的函式庫 commit 與 SHA-256。Pixel 7a 的對照是 `logs/pixel7a/gate.txt` 與 `gate_2.txt`。

- **原本看到的「822 對 292 ms」是哪裡來的**：`logs/iphone11/gate.txt`（2026-11-30T11:51:34Z，player 由 `1462fd4` 建置）。
  - **822 ms** 是 UNAudio 以 Decode 模式載入 120 秒 Vorbis 歌曲（`clip=song_vorbis_dol mode=Decode`）5 次的 `loaded_ms` 的中位數：第 51–55 行，五個值是 822.275、825.738、819.200、813.478、825.077。
  - **292 ms** 是同一個 App 裡 Unity 自己用 Decompress On Load 載入同一個 clip **一次**的時間：第 82 行（`way=unity_audioclip`，`block_ms=291.995`、`loaded_ms=292.006`：這個呼叫佔住主執行緒 292 ms，返回時已經解完）。
  - 同一項在 Pixel 7a 上是 387.5 ms（第二次執行 371.6 ms），所以 iPhone 11 慢了約一倍，而 iPhone 11 的處理器比較快，這不合理。
- **原因**：UNAudio 的 decode thread 在 Apple 平台被設成 `QOS_CLASS_UTILITY`。這一級在 iPhone 上會被排到效率核心。
- **修正**（commit `83aafc0`，`Native~/Source/Core/Platform.cpp` 的 `SetCurrentThreadRole`）：decode thread 改成 `QOS_CLASS_USER_INITIATED`，也就是「使用者正在等結果的工作」。它仍然低於 stream 執行緒（`QOS_CLASS_USER_INTERACTIVE`）與系統的 real-time 輸出執行緒（9.1）。
- **改前改後**（每一格是該次執行裡 5 次載入的中位數；兩個版本的 player 交錯著跑，最後三次在 80 秒內）：

| 執行（UTC） | 函式庫 commit、decode thread 的 QoS | log | UNAudio Decode：120 秒 Vorbis | 120 秒 MP3 | 120 秒 PCM | Unity Decompress On Load，120 秒 Vorbis（單次，主執行緒） |
|---|---|---|---|---|---|---|
| 11:51:34Z | `1462fd4`，utility | `logs/iphone11/gate.txt` | 822.3 ms | 561.2 ms | 361.1 ms | 292.0 ms |
| 14:45:27Z（第二次啟動才有結果，7.2） | `1462fd4`，utility | `logs/iphone11/gate_2_second_start.txt` | 828.8 ms | 569.6 ms | 367.1 ms | 292.1 ms |
| 14:46:33Z | `1462fd4`，utility | `logs/iphone11/gate_3.txt` | 825.9 ms | 565.2 ms | 370.3 ms | 292.8 ms |
| 15:26:45Z | `83aafc0`，**user-initiated** | `logs/iphone11/gate_decode_qos_1.txt` | 235.7 ms | 168.7 ms | 93.6 ms | 298.0 ms |
| 15:27:12Z | `83aafc0`，**user-initiated** | `logs/iphone11/gate_decode_qos_2.txt` | 242.7 ms | 174.8 ms | 96.1 ms | 300.7 ms |
| 15:27:39Z | `83aafc0`，**user-initiated** | `logs/iphone11/gate_decode_qos_3.txt` | 243.0 ms | 172.1 ms | 95.2 ms | 295.9 ms |
| 15:45:27Z | `1462fd4`，utility | `logs/iphone11/gate_4.txt` | 832.8 ms | 568.5 ms | 373.7 ms | 293.4 ms |
| 15:45:56Z | `83aafc0`，**user-initiated** | `logs/iphone11/gate_decode_qos_4.txt` | 242.3 ms | 186.6 ms | 96.2 ms | 304.7 ms |
| 15:46:41Z | `1462fd4`，utility | `logs/iphone11/gate_5.txt` | 830.2 ms | 565.0 ms | 376.1 ms | 292.5 ms |

  - **三種整首解碼都快了 3.3 到 3.9 倍**（Vorbis 822.3–832.8 → 235.7–243.0 ms，MP3 561.2–569.6 → 168.7–186.6 ms，PCM 361.1–376.1 → 93.6–96.2 ms）。PCM 那一欄幾乎只有重取樣、沒有解碼，它和 Vorbis、MP3 同比例變快，所以慢的原因是排程，不是解碼器或 NEON 有沒有開（編譯設定的檢查在 9.2）。
  - **現在 iPhone 11 上 UNAudio 在背景解完比 Unity 的阻塞式解碼快**（235.7–243.0 對 295.9–304.7 ms），也比 Pixel 7a 快。
- **其他欄位有沒有變差**（同樣九次執行；每次執行取 5 次載入的中位數，表裡是各次執行之間的範圍）：

| 素材、模式 | 到 READY：改前（5 次執行的範圍） | 改後（4 次） | 第一個 frame 進混音：改前 | 改後 | 單次最大：改前 | 改後 |
|---|---|---|---|---|---|---|
| 120 秒 Vorbis，Decode | 11.8–12.0 ms | 5.4–5.7 ms | 12.7–13.9 ms | 6.6–7.1 ms | 14.3–20.5 ms | 12.1–15.3 ms |
| 120 秒 Vorbis，Stream | 13.5–14.1 ms | 11.6–12.2 ms | 16.0–18.0 ms | 13.7–15.7 ms | 19.7–26.2 ms | 18.1–23.3 ms |
| 120 秒 MP3，Decode | 6.2–6.3 ms | 2.4–2.8 ms | 6.5–8.2 ms | 3.7–4.4 ms | 7.9–13.3 ms | 7.0–9.2 ms |
| 120 秒 MP3，Stream | 5.3–6.3 ms | 2.3–4.1 ms | 7.8–8.4 ms | 3.8–5.7 ms | 8.6–11.0 ms | 5.1–6.8 ms |
| 120 秒 ADPCM，Stream | 13.3–14.2 ms | 9.6–10.0 ms | 15.3–16.3 ms | 11.4–12.2 ms | 17.5–21.0 ms | 16.3–19.2 ms |
| 120 秒 PCM，Decode | 14.6–15.1 ms | 7.5–8.0 ms | 15.2–17.2 ms | 8.9–9.9 ms | 15.8–35.8 ms | 18.1–34.9 ms |
| 0.25 秒 Vorbis 音效，Decode | 3.3–3.6 ms | 1.5–1.6 ms | 4.4–5.5 ms | 2.9–3.5 ms | 4.9–6.3 ms | 4.2–4.7 ms |

  到 READY 與第一個 frame 也變快，因為 READY 之前那一小段也是 decode thread 解的。九次執行的 `starved` 與 `xruns` 全部是 0。
- **看得到的代價**：同一個 App 裡 Unity 自己那一次阻塞式解碼，用新函式庫的四次執行是 295.9–304.7 ms，用舊函式庫的五次是 292.0–293.4 ms，兩組不重疊，中位數慢 2.3%。交錯著跑也是這樣（293.4 → 304.7 → 292.5 ms），所以不是手機當時的狀態。依 player 的流程，Unity 那一次載入的時候 UNAudio 的載入都已經結束（引擎還開著、輸出執行緒在跑），為什麼會慢沒有查（處理器的溫度或頻率是可能的方向，沒有驗證）。**gate 量不到遊戲主執行緒每一幀的時間**，所以「decode thread 和主執行緒搶效能核心」的影響這裡沒有量。
- **沒有試 `QOS_CLASS_USER_INTERACTIVE`**：那一級是給主執行緒與畫面用的，decode thread 放上去會和它們、也和 stream 執行緒同級。user-initiated 已經拿到效能核心的速度，沒有理由再往上。
- **macOS 上沒有差別**：Mac mini M1 上兩個版本交錯跑三輪，三種素材都在 1% 以內（`logs/macos_m1/decode_qos_engine.txt`）。M1 在空閒時也讓 utility 的 thread 用效能核心。
- **Pixel 7a 不是同一個問題**：Android 上 decode thread 是 nice 5，取樣時都在中、大核上（9.1），沒有改。Pixel 7a 上 UNAudio 背景解完仍然比 Unity 的阻塞式解碼久（387.5 對 340.0 ms；第二次 371.6 對 329.1 ms）。兩邊不是同一件工作：UNAudio 的數字包含重取樣到裝置的 48 kHz，而且是一邊混音一邊在背景解；Unity 解成 44.1 kHz，解的時候主執行緒被佔住。Pixel 7a 每次載入之間的差距也比較大（第一次執行的五次載入是 315 到 484 ms），原因沒有查。
- **和上一版的數字對照**：上一版（API v3）用另一個工具量的裝置解碼速度也是 iPhone 11 比 Pixel 7a 慢，那組數字在 [效能與延遲](PerformanceGuide.md) 的「120 秒實戰音軌解碼速度」表，是優先權調高之前量的，這一輪沒有重量。

### 7.2 iPhone 11 上全新安裝後的啟動有時不產生結果（原因：Development build 的區域網路權限對話框）

- **看到什麼**：gate player 全新安裝後、不帶 console 啟動 21 次，其中 3 次 App 的行程在，但沒有寫出結果檔。前兩次（一次等了 50 秒，一次等了 6 分鐘）是寫腳本時遇到的，次數是當時數的，沒有 log。第三次是 2026-11-30T14:43Z 用現在的腳本跑的：等了 120 秒沒有結果，腳本重啟 App 後跑完，以 exit 3 結束，結果在 `logs/iphone11/gate_2_second_start.txt`（檔頭 `started_once_more=yes`）。三次重新啟動後都跑完。之後的 11 次（`gate_3.txt`、`gate_decode_qos_1` 到 `4`、`gate_4.txt`、`gate_5.txt`、四個 `gate_seek_ahead*.txt`，六個版本的函式庫都有）都是第一次啟動就跑完。帶 console 的 8 次啟動（其中 6 次是全新安裝後）沒有發生；次數少，不能據此說 console 有影響。
- **停在哪裡**（當時）：看過一次 App 的資料夾：有 Metal 快取、沒有 Unity 的 bundle 快取，也就是畫面起來之後、下載 bundle 之前。當時的三次沒有截圖，也沒有裝置 log；下面的原因是用同一個 player 在控制好的條件下重現得到的，不是當時看到的。帶 console 的 8 次為什麼沒有發生，沒有查。
- **原因**（2026-12-03 查到，`logs/iphone11/fresh_start_local_network.txt`）：當時的 gate player 是 Development build，Unity 的 player connection 一啟動就往 `225.0.0.222:54997` 送 UDP 廣播，iOS 因此跳出「要允許『UNAudioGate』尋找區域網路上的裝置嗎？」的系統對話框。App 已經在前景（UIKit 的 deactivation reasons 變成 0）之後這個對話框才出現，Unity 就停住，等到有人回答為止。不是 UNAudio 卡住：
  - 用出問題那一代的 player（`1462fd4`，函式庫的 SHA-256 與 `gate_2_second_start.txt` 的 `build` 行相同），每次啟動前先把畫面上的系統對話框按掉，全新安裝後啟動 3 次，3 次都沒有結果（各等 120 秒）。畫面上都是這個對話框；log 裡沒有任何一行 player 自己的輸出（跑完的啟動在啟動後 3–5 秒就開始寫，第一行在啟動引擎之前）；SIGABRT 後的 crash report 有 41–42 條 thread，主執行緒在 run loop 裡等事件，沒有名為 UNAudio 的 thread，任何 thread 都沒有 UNAudio 的 frame。player 在第一個 coroutine 步驟才啟動引擎，所以停住時引擎還沒啟動。
  - 同樣先按掉對話框、約 48 秒後改按「允許」：2 次都在按下後約 20 秒跑完（每 5 秒查一次結果，量到 21 秒），和正常啟動的時間相同。
  - 畫面上留著上一次啟動的同一個對話框（App 已經移除，對話框還在）時啟動：22 次都在第一次啟動就跑完（這 22 次沒有用 WebDriverAgent；log 裡啟動時就已經是 `systemModalAlert`）。之前另一輪的 44 次（加了進度檔的診斷 player）與 `gate_ios.sh` 的重新啟動能跑完，應該是同一個原因：連續的測試裡，上一次的對話框沒有人按掉（沒有逐次確認）。App 一開始就在對話框底下時 Unity 會照常跑，為什麼這樣不會停住只是觀察到，沒有查。
  - 非 Development build 沒有 player connection：同一個 gate player 臨時改成非 Development build（`dev=False`；函式庫是 `d61608b` 建的 iOS 靜態庫，`d61608b` 到 `9e60a8d` 之間只改了 Android 的 `OboeDevice.cpp` 與測試），每次啟動前確認畫面上沒有系統對話框，全新安裝後啟動 12 次：12 次都在第一次啟動就跑完（21–32 秒），結束時畫面上沒有對話框，log 裡沒有 player connection 的廣播，也沒有區域網路的檢查。UNAudio 本身不做任何網路存取（`Native~/Source` 與 `Runtime` 沒有 socket 或網路 API）。
- **腳本怎麼處理**：`gate_ios.sh` 遇到時會重啟 App 一次把數字拿回來，但以 **exit 3** 結束、不印 `ok:`，結果檔頭記 `started_once_more=yes`。行為沒有改：這樣的一次是第一次啟動被這個對話框擋住，數字來自第二次啟動，仍然不算乾淨的一次。這條路徑與正常的 exit 0 路徑都在這支手機上實際走過（上面第三次，以及一分鐘後的 `gate_3.txt`）。
- **之後的處理**：`FixtureBuilder.BuildGate` 預設改建非 Development build，要 Development build 得加 `-gateDevelopment true`；不論哪一種，都明確關掉 profiler 自動連線與 script debugging。`gate_ios.sh` 仍不會回答這個對話框，所以用 Development build 全新安裝時，第一次啟動仍可能被擋。
- **沒有做的**：只有 iPhone 11 一支；引擎已經在跑之後才跳出系統對話框（Unity 暫停再恢復）時聲音怎麼樣，沒有測。原始的裝置 log、截圖與 crash report 含裝置與網路名稱，不放進 repo。

## 8. 沒做到、沒量到的

- **手機上只有 gate player**：gtest、`una_bundle_probe` 的各階段時間、預算的最壞情況、壞檔的 fixture 與 fuzz、平台解碼器（MediaCodec、AudioToolbox）、4.1 的切換壓力測試，都沒有在手機上跑。第 4 節在手機上有的只是 gate player 裡的兩段：把 voice 送到還沒解到的位置、淡出中釋放 clip，改前一次、改後三次執行，每格 3 次（4.2、4.3 的表用最後一次）。arm64 的 sanitizer 結果來自 Mac mini M1，不是手機。
- **手機各只有一支**：Pixel 7a 跑了六次，iPhone 11 跑了十三次，都在同一天；沒有其他機型，也沒有隔天重跑。
- **這一版沒有在 Windows 上編譯或執行**（上一版的 Windows 紀錄不含這個功能）；Android armeabi-v7a 只編譯。
- **7.2 的原因已查到**（Development build 的區域網路權限對話框，不是 UNAudio；`FixtureBuilder.BuildGate` 之後預設建非 Development build；7.1 已修正）。優先權調高之後對遊戲主執行緒每一幀時間的影響沒有量；Pixel 7a 上每次載入之間差距大的原因沒有查。
- **3.3、3.4 的改動沒有驗證到的**：整首用平台解碼器解的 clip 不會先解（只讀過程式）；兩個 voice 同時在不同的沒解位置時靜音有多長；被叫停、clip 也釋放之後才又被 seek 或改 loop（3.3 的界線，沒有測試）；損毀的檔案先解與循序解的結果是否一致（第二個解碼器開不起來、讀失敗、seek 失敗這幾條路有測試，用的是測試開關，不是真的損毀檔）；mixer 逐 block 公告寫入位置（讓一次算很多 frame 的 `una_render` 也守得住 3.3 的範圍）是從程式推出來的，要兩條 thread 同時跑才驗得到，suite 裡沒有測試。`0021076` 曾經把這個位置拆成兩個計數器，結果 `VoicePlay` 和算範圍的地方讀到不同的位置，剛 `Play` 就 `Stop` 並釋放的 voice 範圍會偏後；審查用一個兩條 thread、靠時機的測試重現了它（`0021076` 上 5 次都失敗，`fb32d18` 上 6 次都通過），`fb32d18` 改回一個計數器，那個測試因為靠時機沒有放進 suite。下一輪審查找到的是同一類問題的另一半（計數器是同一個，但 `Play` 還沒被 mixer 取走時，預測的時間軸不是 voice 真正開始的地方）：`c005b36`、`c8a6050` 修正，這次的重現測試放進了 suite，它靠時機，沒碰到時機會標成 skip（2.1）。和這個修正有關、沒有測試分得出來的有三處，列在 2.1。另外，mixer 開始播一個 voice 的那一瞬間查它的狀態與時間軸（`una_voice_get_timing`），兩者可能對不上（狀態還是「還沒開始」、時間軸已經是真的，或反過來），審查指出、對使用者無害、沒有處理；3.3 的範圍在 loop 終點前後一個 frame 取兩種可能的聯集，這個容差也沒有測試能分辨。另外，測試用來讓解碼一輪一輪走的閘門與三個「讓第二個解碼器失敗」的開關（`DecodeService` 的五個 static atomic）留在正式的函式庫裡：平常是關的，解碼工作多讀幾次 atomic，audio thread 上沒有。
- **Windows 的編譯設定與 thread 優先權只讀了設定檔與程式**（9.1、9.2），這一版沒有在 Windows 上建置或量測。
- **gate 腳本的失敗路徑**裡，實機上走過的只有「第一次啟動沒有結果、重啟後以 exit 3 結束」（7.2）；手機鎖住、沒有 profile、Mac 沒人登入這些只用假工具驗過。
- **結果沒有機器可讀的總判定**：gate 的結果要逐行讀（`Native~/Measurements/scripts/unity/README.md` 列了哪些值代表失敗）。
- **Unity 版本、bundle 種類、不可信輸入的驗證範圍**的限制在 6.5。
- **原始碼與第三方檔案裡的註解**（`Native~/ThirdParty/stb_vorbis.c`、`Native~/ThirdParty/NOTICE.md`、gate 腳本的註解）還留著一些較早四捨五入的數字或次數（例如 `gate_ios.sh` 的註解寫 9 次裡 2 次），沒有改，因為改它們會動到被量測的檔案；附錄 C 逐一對照，以這份文件為準。另外有四處原始碼註解說平台解碼器的數字在「平台相容性」（`Native~/Include/unaudio.h`、`Native~/Source/Decode/SourceDecoder.h`、`Native~/Source/Platform/Android/MediaCodecDecoder.cpp`、`Runtime/Scripts/UNAudioTypes.cs`）：那一節現在只剩一個指到這份文件 6.3 的連結，註解沒有改。

## 9. 執行緒優先權與編譯設定

### 9.1 各平台各執行緒的優先權

UNAudio 有三種執行緒：把聲音送給裝置的輸出執行緒（audio callback）、替 Stream 模式的 voice 補資料的 stream 執行緒、把 Decode 模式的 clip 整首解開的 decode thread。原則是輸出最高、stream 次之、decode 最低但不能低到被丟去最慢的核心。設定在 `Native~/Source/Core/Platform.cpp` 的 `SetCurrentThreadRole`；它不檢查系統呼叫的回傳值，所以下表分開寫「程式要求什麼」和「怎麼確認真的生效」。

| 平台 | 輸出執行緒 | stream 執行緒 | decode thread | 怎麼確認的 |
|---|---|---|---|---|
| iOS | 系統的 CoreAudio IO thread，本來就是 real-time，不是 UNAudio 建立的，UNAudio 沒有也不需要去調它 | `QOS_CLASS_USER_INTERACTIVE` | `QOS_CLASS_USER_INITIATED`（`83aafc0` 之前是 `QOS_CLASS_UTILITY`） | decode thread 的效果在 iPhone 11 上量到（7.1）。輸出執行緒是讀程式與平台行為得到的，**沒有在手機上讀回它的排程**。QoS 的讀回測試在 macOS 上跑（同一段程式），沒有在 iOS 上跑 |
| macOS | 同上（CoreAudio AUHAL 的 IO thread） | 同上 | 同上 | gtest `Regression.ThreadRolesGiveThePriorityTheyName` 在新 thread 上設角色後用 `qos_class_self()` 讀回（`logs/macos_m1/tests_release.log`） |
| Android | AAudio 建立的 callback thread，系統給 SCHED_FIFO | nice -8 | nice 5 | Pixel 7a 上 gate 執行中用 `ps -T` 取樣（下表） |
| Linux | PipeWire 後端用 PipeWire 自己的 data thread（是不是 real-time 由 PipeWire 與系統決定，UNAudio 不去調）；ALSA 後端的 thread 要求 SCHED_FIFO，拿不到就退成 nice -16 | nice -8（沒有權限時系統會拒絕，留在 0） | nice 5 | 同一個 gtest 讀回 decode 是 5、stream 不高於 decode（`logs/linux/tests_release.log`）；輸出執行緒沒有讀回 |
| Windows | MMCSS「Pro Audio」，拿不到就 `THREAD_PRIORITY_TIME_CRITICAL` | `THREAD_PRIORITY_HIGHEST` | `THREAD_PRIORITY_BELOW_NORMAL` | 只讀了程式，這一版沒有在 Windows 上建置或執行 |

> 出處：Pixel 7a（Android 17），2026-11-30T15:28:35Z，gate player 執行期間每秒列幾次所有 thread，共 29 次；`logs/pixel7a/thread_sched.txt`（原始列表 `thread_sched_raw.txt`，該次 gate 的結果 `gate_2.txt`）。player 的函式庫是 `1462fd4`。cpu0–3 是小核（最高 1.80 GHz），cpu4–5 中核（2.35 GHz），cpu6–7 大核（2.85 GHz）。player 先後開兩個引擎，所以 UNAudio 的 thread 出現兩組。

| thread | 排程 | nice | 被取樣到幾次 | 取樣時最後跑在哪個處理器 |
|---|---|---|---|---|
| `FMOD Android AA` | 一般（SCHED_OTHER） | -19 | 28 | cpu4 ×28 |
| `UNAudio Decode` | 一般（SCHED_OTHER） | 5 | 5 | cpu4 ×3 cpu6 ×1 cpu7 ×1 |
| `UNAudio Decode` | 一般（SCHED_OTHER） | 5 | 5 | cpu4 ×3 cpu5 ×1 cpu7 ×1 |
| `UNAudio Decode` | 一般（SCHED_OTHER） | 5 | 15 | cpu4 ×2 cpu5 ×1 cpu6 ×10 cpu7 ×2 |
| `UNAudio Decode` | 一般（SCHED_OTHER） | 5 | 15 | cpu4 ×6 cpu5 ×7 cpu6 ×1 cpu7 ×1 |
| `UNAudio Oboe` | SCHED_FIFO，real-time 優先權 2 | 0 | 15 | cpu4 ×5 cpu5 ×3 cpu6 ×6 cpu7 ×1 |
| `UNAudio OboeTS` | 一般（SCHED_OTHER） | 0 | 15 | cpu4 ×6 cpu5 ×4 cpu6 ×3 cpu7 ×2 |
| `UNAudio Stream` | 一般（SCHED_OTHER） | -8 | 5 | cpu4 ×3 cpu6 ×1 cpu7 ×1 |
| `UNAudio Stream` | 一般（SCHED_OTHER） | -8 | 15 | cpu4 ×6 cpu5 ×5 cpu6 ×1 cpu7 ×3 |
| `UnityMain` | 一般（SCHED_OTHER） | 0 | 28 | cpu4 ×3 cpu5 ×1 cpu6 ×10 cpu7 ×14 |

怎麼讀：

- **Android 上三種優先權都生效了**：輸出執行緒（`UNAudio Oboe`）是 real-time，stream 是 nice -8，decode 是 nice 5。
- **decode thread 在取樣裡沒有出現在小核上**，都在 cpu4–7。每個 decode thread 只被取樣到 5 到 15 次，所以這只能說「沒看到」，不能說「不會」。這和 iPhone 不同：iPhone 的 utility 等級是整個被排到效率核心。因為沒有看到同樣的問題，Android 的 nice 5 沒有改。
- **沒有加入 audio workgroup（`os_workgroup`）**：那是給「自己建立、又有 real-time 期限」的 thread 用的。UNAudio 在 Apple 平台上唯一有期限的是系統的 IO thread，它本來就在裡面；stream 與 decode 是提前補資料，沒有每個週期的期限。沒有量到需要它的問題，所以沒有加。

### 9.2 編譯設定（從實際的編譯指令讀出來）

> 出處：`Native~/Measurements/scripts/build_flags.py`，commit `057e69b`，2026-11-30。Linux 與三個 Android ABI（Unity 6000.3.21f1 附的 NDK）：`logs/linux/build_flags.txt`；macOS 與 iOS（Xcode generator、Release、iphoneos，也就是 plugin 的建法）：`logs/macos_m1/build_flags.txt`。腳本讀每個目標的編譯指令（不是讀 `CMakeLists.txt`），用同一組旗標預處理一個探測檔看巨集，再看建出來的函式庫。

| 目標 | 最佳化等級（四個檔案都一樣） | `NDEBUG` | LTO | 指令集 | 自己的 kernel（重取樣、混音） | dr_mp3 | dr_flac | 函式庫裡的 assert 參照 | 向量指令數：重取樣／混音／Vorbis／MP3 |
|---|---|---|---|---|---|---|---|---|---|
| Linux x64（GCC） | `-O3` | 有 | 沒開 | SSE2（沒有 AVX） | SSE2 | SSE | SSE2 | 沒有 | 104／554／3012／1282 |
| macOS arm64 | `-O3` | 有 | 沒開 | NEON | NEON | NEON | NEON | 沒有 | 95／384／1236／1496 |
| iOS arm64（Xcode，靜態函式庫） | `-O3` | 有 | 沒開 | NEON | NEON | NEON | NEON | 沒有 | 48／308／1406／1460 |
| Android arm64-v8a（NDK clang） | `-O3` | 有 | 沒開 | NEON | NEON | NEON | NEON | 沒有 | 59／285／1063／1496 |
| Android armeabi-v7a | `-O3` | 有 | 沒開 | NEON | NEON | NEON | NEON | 沒有 | 11／111／114／444 |
| Android x86_64 | `-O3` | 有 | 沒開 | SSE2、SSE4.1（沒有 AVX） | SSE2 | SSE | SSE2、SSE4.1 | 沒有 | 114／513／763／1534 |

怎麼讀：

- **每個能在這裡建置的目標都是 `-O3`、有 `NDEBUG`、SIMD 路徑都開著**，函式庫裡沒有留下 assert。每個目標的編譯指令裡最後一個最佳化旗標都是 `-O3`（NDK 另外帶 `-g`，不影響最佳化）。
- **「向量指令數」只用來分辨「沒有」和「有」**，不是速度的指標；速度看 9.3。32 位元 ARM 的數字比較小，是因為那個目標只編譯、沒有執行過，沒有進一步查。
- **Vorbis 解碼器（stb_vorbis）本身沒有手寫的 SIMD**，原始碼裡沒有任何 SSE 或 NEON 的呼叫；表裡它的向量指令是編譯器自動向量化出來的。這不是「沒開」，是這個解碼器沒有這條路徑。MP3（dr_mp3）與 FLAC（dr_flac）有手寫的 SSE／NEON，都開著；自己寫的重取樣與混音 kernel 也是。
- **LTO 沒開、x64 沒有用 AVX**：這兩個是刻意量過之後不開的，見 9.3。
- **Windows**：`Native~/CMakeLists.txt` 對 MSVC 的 Release 設的是 `/O2 /Ob2`（MSVC 沒有 `/O3`），x64 一律有 SSE2。這是讀設定檔得到的；這一版沒有在 Windows 上建置，上表沒有它。

### 9.3 沒開的選項開了會怎樣，開著的選項有多少作用

> 出處：`Native~/Measurements/scripts/build_variants.sh`，commit `f762a5a`，2026-11-30；Linux x64 桌機 `logs/linux/build_variants.txt`，Mac mini M1 `logs/macos_m1/build_variants.txt`。每種建置各跑三輪、輪流跑，表裡是三輪的中位數，括號是和「出貨的設定」的差距。「引擎整段流程」含重取樣到 48 kHz、在 decode thread 上跑；「只算解碼器」是單一執行緒、不含重取樣。**沒有在手機上跑。** Linux 那台當時有別的工作在跑，三輪之間的差距有 5% 左右，M1 的數字穩定得多（三輪差不到 1%），兩台結論一致的才算數。

| 機器 | 建置 | 引擎整段流程到 LOADED：120 秒 Vorbis | 120 秒 PCM（幾乎只有重取樣） | 120 秒 MP3 | 只算解碼器：Vorbis | MP3 |
|---|---|---|---|---|---|---|
| Linux x64（Ryzen 9 5950X，GCC 16.2） | 出貨的設定（`-O3 -DNDEBUG`，SIMD 開） | 226.4 ms | 114.7 ms | 180.7 ms | 123.4 ms | 87.4 ms |
| Linux x64（Ryzen 9 5950X，GCC 16.2） | 加 LTO | 230.0 ms（+1.6%） | 112.9 ms（-1.5%） | 177.7 ms（-1.6%） | 123.8 ms（+0.3%） | 87.6 ms（+0.2%） |
| Linux x64（Ryzen 9 5950X，GCC 16.2） | `-O2` | 250.1 ms（+10.5%） | 115.9 ms（+1.1%） | 171.2 ms（-5.2%） | 139.7 ms（+13.2%） | 84.2 ms（-3.6%） |
| Linux x64（Ryzen 9 5950X，GCC 16.2） | 關掉自己的 SIMD kernel（`UNAUDIO_SIMD=OFF`） | 295.0 ms（+30.3%） | 181.1 ms（+58.0%） | 246.5 ms（+36.4%） | 122.2 ms（-1.0%） | 86.6 ms（-1.0%） |
| Linux x64（Ryzen 9 5950X，GCC 16.2） | 關掉 dr_mp3 的 SIMD（`-DDR_MP3_NO_SIMD`） | 221.1 ms（-2.3%） | 114.0 ms（-0.5%） | 208.7 ms（+15.5%） | 123.6 ms（+0.2%） | 114.2 ms（+30.7%） |
| Linux x64（Ryzen 9 5950X，GCC 16.2） | `-march=x86-64-v3`（AVX2、FMA） | 240.8 ms（+6.4%） | 110.5 ms（-3.6%） | 182.4 ms（+0.9%） | 140.2 ms（+13.6%） | 87.3 ms（-0.2%） |
| Mac mini M1（Apple clang 21） | 出貨的設定（`-O3 -DNDEBUG`，SIMD 開） | 178.6 ms | 73.7 ms | 132.8 ms | 101.6 ms | 61.7 ms |
| Mac mini M1（Apple clang 21） | 加 LTO | 179.2 ms（+0.3%） | 73.5 ms（-0.2%） | 132.6 ms（-0.1%） | 102.6 ms（+1.0%） | 61.3 ms（-0.6%） |
| Mac mini M1（Apple clang 21） | `-O2` | 181.2 ms（+1.5%） | 74.2 ms（+0.8%） | 133.9 ms（+0.9%） | 104.2 ms（+2.6%） | 62.9 ms（+2.0%） |
| Mac mini M1（Apple clang 21） | 關掉自己的 SIMD kernel（`UNAUDIO_SIMD=OFF`） | 230.2 ms（+28.9%） | 124.6 ms（+69.1%） | 183.5 ms（+38.2%） | 101.9 ms（+0.3%） | 61.7 ms（+0.0%） |
| Mac mini M1（Apple clang 21） | 關掉 dr_mp3 的 SIMD（`-DDR_MP3_NO_SIMD`） | 178.1 ms（-0.3%） | 73.9 ms（+0.3%） | 150.8 ms（+13.6%） | 101.8 ms（+0.3%） | 78.8 ms（+27.8%） |

怎麼讀：

- **LTO 沒有好處**（兩台都在 ±2% 以內），所以沒有開。熱的迴圈都在各自的一個檔案裡，跨檔案最佳化沒有東西可以做。iOS 是靜態函式庫，開 LTO 還會讓它依賴 Unity 那一端的連結器版本。
- **AVX2 沒有好處**：這個版本的 GCC 用 `-march=x86-64-v3` 編出來的 Vorbis 解碼慢了 13.6%，其他項目在雜訊範圍內。而且開了之後函式庫在沒有 AVX2 的處理器上跑不起來。所以沒有開。
- **`-O3` 是對的**：換成 `-O2`，Linux 上 Vorbis 慢 10% 到 13%，M1 上慢 1% 到 3%。
- **自己的 SIMD kernel 有作用**：關掉之後整段流程慢 29% 到 69%，最明顯的是幾乎只有重取樣的 PCM。
- **dr_mp3 的 SIMD 有作用**：關掉之後 MP3 解碼慢 28% 到 31%。
- **這一節沒有可以補上的選項**：該開的都開著，沒開的兩個量過沒有好處。iPhone 上慢的原因是 7.1 的優先權，不是編譯設定。

## 附錄 A：log 怎麼產生的、每個 log 是什麼

這個附錄與附錄 B、C 原本在 `Native~/Measurements/README.md`，照原文（英文）搬過來，只補上後來新增的 log。怎麼重跑仍然寫在 `Native~/Measurements/README.md`。

Every log starts with the commit it was measured on, the date, the machine and the command.

All logs but those named below were taken on commit
`1462fd4ed630a00925c992b6c278234d9fe536b6`, with builds made by `--clean-first` on that commit. "uncommitted_files" in a header is `git status --porcelain | wc -l`
when the header was written: modified and untracked files alike. It is 0 in every log that has
the field. The others:

- `macos_m1/*` and `waydroid/*` were measured away from the checkout (a `git archive` of the
  commit on the Mac, pushed binaries in Waydroid), so their headers carry the commit only.
- `linux/fuzz.txt`: its header was written when the run ended; the file says when it started.
- `linux/unity_player_bench_summary.txt` is computed from `unity_player_bench.txt`.
- Where a log's command line names a program or several steps rather than one of the scripts
  (the Unity runs, the APK probe, the comparisons with Unity, the bundle sweep, the fuzz run,
  the two files `remote_macos*.sh` do not write), its header and the program's output were put
  together by the session that ran it. Nothing in the output was edited.

- `pixel7a/gate.txt` and `iphone11/gate.txt` were taken on 2026-11-30 with the gate scripts
  of commit `3007b47`. The players on the phones are the ones built from `1462fd4` (their
  `build` line says so), so the library that ran is that commit's. The header of
  `iphone11/gate.txt` is written by `gate_ios.sh` and has no commit line. `gate_ios.sh` has
  changed since in one thing that matters to a reader of results: a run whose result came
  from a second start of the app now ends with exit status 3 instead of 0 (commit `fc4f50a`).
  The logged run is `started_once_more=no`, which ends with 0 before and after.
- `iphone11/gate_2_second_start.txt` and `iphone11/gate_3.txt` were taken later on 2026-11-30
  on the same iPhone with the same player, by `gate_ios.sh` of commit `fc4f50a` (the file run
  on the Mac has the SHA-256 of the one in the repository). The first is the result of a
  second start (`started_once_more=yes`; the script ended with exit status 3), the second of
  a first start (exit status 0).
- The two `gate_selftest.txt` were taken on 2026-11-30 with the scripts of commit `fc4f50a`.

- `linux/switch_stress.txt` and `macos_m1/switch_stress.txt` were taken on 2026-11-30 at commit
  `fb32d18`. `switch_stress_before.txt` next to each is the same tool (it uses the public C API
  only) built against the library of `197783f` and run right after it on the same machine: its
  `library=` line names that commit, its `commit=` line the checkout the tool came from. On the
  Mac the tool ran from a `git archive`; the path of its scratch directory is replaced by
  `<scratch>`. The pair was also run twice with the library of `350af3f` and once with that of
  `0021076`, before the fixes that followed the review were complete; those logs are in the
  history of the repository (commits `3531b63`, `a438808`).

- `iphone11/gate_decode_qos_1.txt` to `_4.txt` were taken on 2026-11-30 with a player re-exported
  at commit `83aafc0` (its `build` line names that commit and the library's SHA-256);
  `iphone11/gate_4.txt` and `gate_5.txt` with the earlier player (`1462fd4`) again, in turn
  with the fourth of the new ones. All by `gate_ios.sh` of `fc4f50a`, from a first start.
- `pixel7a/gate_2.txt`, `pixel7a/thread_sched.txt` and `thread_sched_raw.txt` are one run on
  2026-11-30 of the same APK as `pixel7a/gate.txt`. Its header says `commit=unknown`: the
  script ran from a copy on the Mac (with the SHA-256 of `gate_android.sh` in the repository),
  not from a checkout. The listing was taken by a copy of the loop that is now
  `scripts/android_thread_sched.sh`.
- `linux/tests_release.log`, `tests_asan_ubsan.log`, `tests_tsan.log`, `linux/symbols.txt`,
  `linux/seek_exact.txt`, `linux/editmode.txt`, `macos_m1/tests_release.log`,
  `tests_asan_ubsan.log` and `build.log`, and `waydroid/tests_release.log` were taken at
  `c8a6050` between 2026-11-30T22:33Z and 22:38Z (paths of the Mac replaced by `<repo>` in
  `build.log`); each is the first run of that build at that commit. `macos_m1/seek_exact.txt`
  and `ios_build.log` are of `fb32d18`, 2026-11-30, and were not taken again.
  `linux/tests_tsan_first_run.log` is of `fb32d18` too: the first TSan run of that round, with
  one test failing on a timing assertion (§2.1); the second run of that round, 162 of 162, was
  replaced by the log of `c8a6050` and is in the history of the repository (commit
  `a1786ee`). Every other log not named in this list is still of `1462fd4`.
- `linux/decode_tests_before.txt` is the 18 tests that `test_decode_ahead.cpp` and
  `test_decode_release.cpp` had at `350af3f`, built in a tree that is `197783f` plus those two
  files, `TestUtil` and the gate they count decode rounds with (`DecodeService::testRounds`, in
  `Engine.h` and `Services.cpp`). Its header was put together by the session that ran it; the
  paths of the two trees are replaced by `<tree>` and `<repo>`.
- `linux/decode_release_mutations.txt` is from a copy of `Native~` at `fb32d18`: one change at a
  time put into `Engine.h` or `Engine.cpp`, the tests rebuilt and the two suites run. Header
  and lines were put together by the session that ran it.
- `linux/stop_before_start_mutations.txt` is the same for what the review of
  `197783f..0de69ce` led to, on the tree of `c8a6050`: five changes taken out one at a time
  (`mutation=` lines; three of them make no test fail, and the file says so), and for each of
  the four error paths of the second pipeline which test reaches it (`path=` lines, counted in
  a copy with a line printed at each place). Its `history=` lines are the reviewer's test as
  it was written (`ReviewRace`, not in the repository), put into trees unpacked from three
  earlier commits, ten runs each. Header and lines were put together by the session that ran
  it; the load averages in its header were read off `uptime` then.
- `pixel7a/gate_seek_ahead.txt` and `iphone11/gate_seek_ahead.txt` were taken on 2026-11-30 with
  a player built from `fb32d18` (their `build` lines name the commit and the SHA-256 of the
  libraries). The two `gate_seek_ahead_350af3f.txt` and the two `gate_seek_ahead_0021076.txt`
  are the same earlier that day with players built from those commits, before the fixes that
  followed the review were complete; the two `gate_seek_ahead_before.txt` are the player
  project of `350af3f` with the library of `197783f` in it
  (`build commit=350af3f_player_with_the_library_of_197783f`). `DeviceGate.cs` is the same in
  all four. The gate scripts ran from copies on the Mac, not from a checkout (the Pixel's
  headers say `commit=unknown`), under the QA device lock. The four iPhone files are
  `started_once_more=no`.
- `*/auto_mode.txt` were taken on 2026-11-30 at `fc16bb8`.
- `*/build_flags.txt` (`057e69b`), `*/build_variants.txt` (`f762a5a`) and
  `macos_m1/decode_qos_engine.txt` (two commits, named in its header) were taken on 2026-11-30.

Since `1462fd4` the library changed ten times. Commit `fc16bb8` adds `UNA_LOAD_AUTO` (§3.5): the
decode worker, `Engine::ClipLoad`, `Engine::ClipInfo`, the C# enum and options, on every
platform. A clip loaded as Decode or Stream takes the same path as before, but the library
is a different build, so logs of `1462fd4` describe the earlier one. Commit `83aafc0` raises the QoS class of
decode workers on Apple platforms (`Native~/Source/Core/Platform.cpp`, inside the
`#elif defined(__APPLE__)` branch of `SetCurrentThreadRole`) and adds one test
(`Native~/Tests/test_regressions.cpp`); what other platforms compile from `Platform.cpp` is
unchanged by it. Commit `7634b16` has the decode worker decode first where a voice was sent
(§3.4): `Clip`, `DecodeService::Step`, how the mixer reads a Decode clip, `Engine::VoicePlay`
and `VoiceSeek`. Commit `35b81d2` ends the decode of a released clip nobody will hear (§3.3):
`Engine::ClipRelease`, `VoiceStop`, `StopAll`, `ReclaimVoices`, the worker; commits `ba57f1e`,
`0021076` and `fb32d18` are what its review led to (a voice that is fading out cannot be
stopped later, queued seeks and loops, the loop end, the mixer's write head per block; the
second of them split that write head in two and the third undid it). Commits `c005b36` and
`c8a6050` are what the review of `197783f..0de69ce` led to: where the range of a voice begins
that is told to stop before the mixer has started it (`Engine::NoteStopping`), and the order
of two lines in `Engine::StartVoice`; `e0554eb` adds two switches only tests turn on to the
decode worker. These eight are on every platform and in the path of every Decode clip and of
every Stop, so logs of earlier commits describe the earlier decode loop; the test suites were
run again at `c8a6050` (§2.1), the load timings of §5 were not, and neither were
`switch_stress`, `seek_exact` on the Mac and the two phones, which are of `fb32d18`.
The other commits change documentation, logs and
`Native~/Measurements/scripts` (gate scripts and the gate player, `switch_stress`, `seek_exact`,
`build_flags.py`, `build_variants.sh`, `android_thread_sched.sh`, `thread_sched_summary.py`).

The device measurements are the logs under `pixel7a/` (six runs of the device gate player)
and `iphone11/` (thirteen runs). Everything else is a Linux desktop (x86-64, and 32-bit x86 code for one check), a
Mac mini (M1) and Waydroid (an Android 13 x86_64 container on the same desktop). On the phones
only that player ran: no unit test, no benchmark tool, no fuzzing. Nothing was run on Windows
or on 32-bit ARM. The other Unity players that were run are Linux Standalone players.

| Log | What it is | Produced by |
|---|---|---|
| `linux/tests_release.log`, `tests_asan_ubsan.log`, `tests_tsan.log`, `tests_tsan_first_run.log` | whole gtest output, 168 tests each (162 in `tests_tsan_first_run.log`, an earlier commit); the sanitizer flags are in each header (UBSan with `float-cast-overflow` added) | `scripts/run_tests.sh` |
| `macos_m1/tests_release.log`, `waydroid/tests_release.log` | the same on macOS arm64 and in Waydroid | `scripts/remote_macos.sh`, `scripts/remote_waydroid.sh` |
| `macos_m1/tests_asan_ubsan.log` | the same on macOS arm64, built by clang with ASan + UBSan | `scripts/remote_macos_asan.sh` |
| `macos_m1/build.log`, `macos_m1/ios_build.log` | compiler, and the iOS static library build with its exported symbol count (compile only) | `scripts/remote_macos.sh` |
| `macos_m1/gate_ios_unsigned_build.txt` | `xcodebuild` of the Xcode project Unity exported for the device gate player, without signing: it compiles and links (the signed build that ran on the phone is not logged) | the command in its header |
| `linux/symbols.txt`, `android_build/symbols.txt` | exported symbols of `libUNAudio.so` (Linux, Android x86_64 / arm64-v8a / armeabi-v7a; armeabi-v7a was not run anywhere, and arm64-v8a ran only as the library inside the gate APK on the Pixel 7a) | `scripts/symbols.sh` |
| `android_build/apk_jar_probe.txt` | the bundles inside an APK built by Unity (IL2CPP), read in place by the Linux build of the probe: which entries the APK stores uncompressed, and what reading them gives. This log is the Linux probe reading the APK; the same APK (same SHA-256) is the one that ran on the Pixel 7a, `pixel7a/gate.txt` | `unzip -v`, `una_bundle_probe cost` / `decode` on `jar:file://` paths |
| `linux/pipewire_regression.log` | `Native~/Tests/test_linux_pipewire.sh` | that script |
| `linux/editmode.txt` | Unity 6000.3.21f1 EditMode run, one line per test | see `scripts/unity/README.md` |
| `linux/unity_player_bench.txt`, `unity_player_bench_summary.txt` | loading the same clips three ways inside a Linux Standalone Player, 9 runs each, and their medians | `scripts/unity/BundleBench.cs`, `scripts/player_summary.py` |
| `linux/gate_linux_player.txt` | the device gate player run headless on Linux (Mono, Null device): a bundle through `UnityWebRequestAssetBundle` and Unity's cache read by `UNAudioAssetBundles` and compared with `AudioClip.GetData`, the bundle file read natively, load timings. Its first line names the commit and library it was built from | `scripts/unity/DeviceGate.cs` |
| `pixel7a/gate.txt`, `iphone11/gate.txt` | the same player (IL2CPP, Development build) on a Pixel 7a (Android 17) and an iPhone 11 (iOS 26.5), through the phone's own output device: the cache and comparison checks, the bundle inside the APK or the app, and five loads of each of seven clips with time to ready, time to the first mixed frame, memory, xruns. One run each: the Pixel 7a's only run and the iPhone 11's first (its two later runs are the next row) | `scripts/gate_android.sh` (adb on the Mac the phone is attached to), `scripts/gate_ios.sh` (from ssh) |
| `iphone11/gate_2_second_start.txt`, `iphone11/gate_3.txt` | the same player on the same iPhone 11 later that day, after a fresh install each time: a run whose first start gave no result within 120 s and that was started once more (exit status 3), and a run from a first start (exit status 0) | `scripts/gate_ios.sh` at `fc4f50a`, under the QA device lock |
| `iphone11/gate_decode_qos_1.txt` to `_4.txt`, `iphone11/gate_4.txt`, `gate_5.txt` | the gate player on the same iPhone 11 with the library of `83aafc0` (decode workers at user-initiated QoS) four times, and with the library of `1462fd4` twice more; the last three runs alternate | `scripts/gate_ios.sh` at `fc4f50a`, under the QA device lock |
| `pixel7a/gate_2.txt`, `pixel7a/thread_sched.txt`, `pixel7a/thread_sched_raw.txt` | a second gate run on the Pixel 7a and, while it ran, the scheduling policy, real-time priority, nice value and last processor of every thread of the app, listed 29 times | `scripts/android_thread_sched.sh`, `scripts/thread_sched_summary.py` |
| `linux/build_flags.txt`, `macos_m1/build_flags.txt` | per target (Linux, Android arm64-v8a / armeabi-v7a / x86_64; macOS, iOS): the optimization and architecture flags of four translation units from their compile commands, the macros a probe unit sees with those flags, assert references in the library, instructions with vector operands per object | `scripts/build_flags.py` |
| `linux/build_variants.txt`, `macos_m1/build_variants.txt` | the same loads with the probe built as shipped, with LTO, at -O2, without the SIMD kernels, without dr_mp3's SIMD and (x86-64) for x86-64-v3; three rounds in turn | `scripts/build_variants.sh` |
| `macos_m1/decode_qos_engine.txt` | the engine flow of `575ab4c` and `83aafc0` in turn on the M1, three rounds | the loop named in its header |
| `linux/auto_mode.txt`, `macos_m1/auto_mode.txt` | every clip of the benchmark bundle loaded as Decode, as Stream and with `UNA_LOAD_AUTO`: which mode it became, memory, times; medians of 5 | `scripts/auto_mode.sh` |
| `linux/gate_selftest.txt`, `macos_m1/gate_selftest.txt` | `gate_android.sh`, `gate_ios.sh` and `gate_ios_find.py` against stand-ins for adb, launchctl, security, xcodebuild, plutil and devicectl (48 cases), then against 53 copies of the scripts with one check removed each. This says what they do with the tools' answers, not that the real tools take those options; that part is the two device runs above | `scripts/gate_selftest.sh` |
| `*/native_bench.txt` | per-stage timings (`decode`, best of 7) and the whole engine path (`engine`, median of 7); on macOS and Waydroid also the operating system's decoders | `scripts/bench_native.sh` |
| `linux/unpack_budget.txt` | what hostile and edge-of-budget files cost: time of Open and of every clip read, budget, peak memory | `scripts/unpack_budget.sh` |
| `linux/accuracy_vs_unity.txt` | UNAudio's decode of every clip against Unity's `AudioClip.GetData` | `scripts/compare_unity.py` |
| `linux/vorbis_variants.txt` | 238 Vorbis encodings (rates, channels, quality), decoded and aligned with their source | `scripts/vorbis_variants.py` |
| `linux/loadtype_banks.txt` | the banks Unity stores for one source under the three Load Types, compared byte by byte | `scripts/loadtype_banks.py` |
| `linux/mp3_bands.txt` | energy per band of one MP3 clip as decoded by UNAudio, Unity and ffmpeg | `scripts/mp3_bands.py` |
| `linux/cab_names.txt` | internal file name of 8 bundles against `CAB-` + MD4(bundle name) | `scripts/cab_names.py` |
| `linux/bundle_sweep.txt` | every bundle of a production project (Unity 6000.0.47f1 to 6000.0.60f1, Android and iOS, LZ4) opened, read and decoded; totals only | `scripts/sweep_bundles.sh`, `scripts/summarize_sweep.py` |
| `linux/vorbis_seek_levels.txt` | the vendored stb_vorbis seeking in a stream without usable page positions, at five optimization levels, before and after the fix | `scripts/vorbis_seek_levels.sh` |
| `linux/ogg_headers.txt` | the vendored stb_vorbis opening Ogg files whose headers cannot be trusted, before all of the header fixes (commit `f190814`) and now: exit status, time, peak memory; the setup-header files again as 32-bit x86 code; every `.ogg` fixture under ASan + UBSan in a 32-bit build | `scripts/ogg_headers.sh` |
| `macos_m1/ogg_headers.txt` | the setup-header files on arm64, before this round's fixes (the `stb_vorbis.c` of commit `be607ee`, whose SHA-256 is in the header) and now, and what ASan + UBSan report for the first of them before | `scripts/remote_macos_asan.sh` |
| `linux/vorbis_setup_sizes.txt` | what real setup headers make stb_vorbis allocate, and their codebook sizes, against the limits: FMOD's 161 embedded setups (each with every channel count it opens with), the Vorbis clips of two test bundles, the four good `.ogg` fixtures | `scripts/vorbis_setup_sizes.sh` |
| `linux/vorbis_setup_mutations.txt` | each setup-header and decode fix taken out of a copy of stb_vorbis, and the tests that then fail (ASan + UBSan) | `scripts/vorbis_setup_mutations.py` |
| `linux/fuzz.txt` | 12 processes of 480 s: bundles, banks, Ogg files (any byte; headers only) and generated Vorbis streams; 10 under ASan + UBSan, 2 without a sanitizer watching time and peak memory per input; then two leak-check processes | `scripts/fuzz_mutate.cpp` |
| `macos_m1/fuzz_ogg_headers.txt` | the header mutation and generator modes on arm64 under clang's ASan + UBSan, 4 processes of 300 s | `scripts/remote_macos_asan.sh` |
| `linux/switch_stress.txt`, `macos_m1/switch_stress.txt`, and `switch_stress_before.txt` next to each | changing the played clip quickly (four patterns, four intervals, Decode and Stream) and sending a voice into what is not decoded yet (two seeks, a start in the middle, six seeks in a row), on the Null device, as Release, ASan + UBSan and TSan builds; four 120 s Vorbis inputs whose SHA-256 are in the header. `_before` is the same tool on the library of `197783f`. Times are reported, not judged; what is judged is in the header of `scripts/switch_stress.cpp` | `scripts/switch_stress.sh` |
| `linux/seek_exact.txt`, `macos_m1/seek_exact.txt` | a second pipeline opened on the same data and sought to five places of each clip, compared sample for sample with the same frames decoded from the start: every clip of two benchmark bundles and three test files, at its own rate and resampled; also the time of the second open and of each seek | `scripts/seek_exact.sh` |
| `linux/decode_tests_before.txt` | the 18 gtests first written for §3.3 and §3.4 on the library from before those changes: 12 fail | the command in its header |
| `linux/decode_release_mutations.txt` | eight changes that followed the review of §3.3, each taken out of a copy of the library in turn, and the tests that then fail | the command in its header |
| `linux/stop_before_start_mutations.txt` | five changes that followed the review of `197783f..0de69ce`, each taken out in turn, with the tests that then fail (for three, none); which test reaches each of the four error paths of the second pipeline | the command in its header |
| `pixel7a/gate_seek_ahead.txt`, `iphone11/gate_seek_ahead.txt`, and `gate_seek_ahead_350af3f.txt`, `gate_seek_ahead_0021076.txt`, `gate_seek_ahead_before.txt` next to each | the gate player with two more parts, on the same two phones: everything the earlier runs have, then a voice sent to what is not decoded yet (three clips, two targets, three runs) and a clip released while its voice fades out (two clips, three runs). The first is the library of `fb32d18`, `_350af3f` and `_0021076` the libraries of those commits, `_before` the library of `197783f` | `scripts/gate_android.sh`, `scripts/gate_ios.sh`, under the QA device lock |
| `linux/fuzz_setup_mode_check.txt` | the same two modes run on the code before this round's fixes (`be607ee`): what each can find in a setup header | `scripts/fuzz_setup_mode_check.sh` |

The Unity bundles, Unity's reference decodes and the production project's bundles are not in
the repository; `scripts/unity/README.md` says how the first two are built. The test fixtures
under `Native~/Tests/fixtures` are the small set; the LZMA ones are rebuilt by
`Native~/Tools/gen_hostile_bundle_fixtures.py` and eight of the Ogg ones by
`Native~/Tools/gen_ogg_setup_fixtures.py`.

## 附錄 B：數字對到 log 的哪一部分

| Figure | Log |
|---|---|
| 168 gtests on Linux (Release, ASan + UBSan, TSan), macOS M1 (Release, ASan + UBSan), Waydroid | the six `tests_*.log` named in Appendix A: `[  PASSED  ] 168 tests.`, no `[  SKIPPED ]` line (`linux/tests_tsan_first_run.log` is of `fb32d18`: 161 of 162, one test failing on a timing assertion, §2.1) |
| 12 of the 18 tests first written for §3.3 and §3.4 fail on the library from before them | `linux/decode_tests_before.txt`: the `[  FAILED  ]` and `[       OK ]` lines |
| each of the eight changes that followed the review makes a test fail when it is taken out | `linux/decode_release_mutations.txt`: no line but `mutation=none` is without a `[  FAILED  ]` |
| without the fix of `c005b36` the race test fails 10 times of 10 in three builds; three other changes of that round make no test fail; each of the four error paths of the second pipeline is reached by one test | `linux/stop_before_start_mutations.txt`: the first `mutation=` line after `mutation=none`; the three `mutation=` lines other than `mutation=none` with `166 tests` and no `[  FAILED  ]`; the `path=` lines; the `history=` lines for the commits the hole was in |
| 44 exported `una_*` symbols, 0 others | `linux/symbols.txt`, `android_build/symbols.txt`, `macos_m1/ios_build.log`, `linux/pipewire_regression.log` |
| EditMode 38/38 | `linux/editmode.txt`, first line after the header |
| player table of §5.1 (blocking, ready, loaded, memory, managed bytes) | `linux/unity_player_bench_summary.txt` |
| stage and engine tables of §5.2 | `linux/`, `macos_m1/`, `waydroid/native_bench.txt` |
| LZ4 against LZMA read time; first-use cost of the Vorbis setup table (`first_use=1` row minus the best-of-7 row, `convert_ms`) | `*/native_bench.txt` |
| built-in against platform decoders: AudioToolbox 2.5x slower, MediaCodec 4.9x (MP3) and 5.6x (Vorbis) on 120 s clips, 53x on a 0.25 s effect | `decode_ms` of the `decoder=AudioToolbox` / `MediaCodec` rows over the `built-in` rows of the same clip in `macos_m1/` and `waydroid/native_bench.txt` |
| PCM and ADPCM equal to Unity sample for sample, Vorbis within 5.3e-5, all at lag 0 | `linux/accuracy_vs_unity.txt`, the `summary` lines |
| UNAudio's MP3 decode within 3.6e-7 of ffmpeg (the repository's MP3 test files) | `linux/tests_release.log`, the lines `max abs(ours - ffmpeg)` is printed on (the log writes it with vertical bars) |
| Unity's MP3 output lower between 16 and 22 kHz | `linux/mp3_bands.txt` (one 48 kHz mono clip) |
| 238 Vorbis variants decode, minimum correlation 0.667, Unity's stored sample rates | `linux/vorbis_variants.txt` |
| the three Load Types store the same audio data; 8 header bytes differ | `linux/loadtype_banks.txt` |
| unpack budget table, refusal times, cost of reading every clip of an LZMA archive | `linux/unpack_budget.txt` |
| 6866 clips of a production project read and decoded; Unity versions read and refused | `linux/bundle_sweep.txt` (`files=19453 opened=11566 opened_with_clips=4016`) |
| a bundle out of Unity's cache is read natively (28 clips, none created by Unity, 4 compared with `GetData`, 28 frame counts checked) | `linux/gate_linux_player.txt`, `pixel7a/gate.txt`, `iphone11/gate.txt`: the `cache` and `vfs` lines |
| the phone table of §5.3 (call, ready, first mixed frame, all decoded, memory; Unity's own load of the same clips; Pixel 7a RSS) | the `device way=` lines of `pixel7a/gate.txt` and `iphone11/gate.txt`: medians of the five runs of a clip and mode, `block_ms`, `ready_ms`, `first_mix_ms`, `loaded_ms`, `clip_bytes`, `peak_clip_bytes_seen`, `rss_delta_kb` |
| relative error against Unity on the phones: 0 for PCM and ADPCM, 1.19e-4 for Vorbis, 5.57e-2 for MP3 | the four `compared=yes` lines of each phone's log, `rel_err` |
| an APK stores `.bundle` uncompressed and a bundle without an extension deflated; the first is read in place, the second refused | `android_build/apk_jar_probe.txt` |
| comment header: exit 139 and 134 before; 4.4 s and 2.0 GiB for a 2 GB vendor length; 1.0 s and 179 MiB for the oversized codebook | `linux/ogg_headers.txt`, the `before` rows (`peak_rss_kb` / 2^20 and / 2^10) |
| setup header: 3.0 GiB and 2.4 s to refuse (lookup values); 4.0 GiB and 16.1 s, and the file opened (residue class tables); exit 139 for the empty codebook, on 64-bit and 32-bit x86 | `linux/ogg_headers.txt` |
| the same on arm64: exit 138 where a byte count wrapped; 12.4 s for the class tables; the heap-buffer-overflow WRITE that ASan reports | `macos_m1/ogg_headers.txt` |
| real streams need at most 0.44 MiB of the 8 MiB setup budget; largest codebook 6561 entries, most in one stream 19391 | `linux/vorbis_setup_sizes.txt`, the three `summary` lines |
| eight changes of this round (the lookup table check, the budget, both, 15 submaps, the stack block, the empty codebook, the residue clamp, the float `lookup1_values`) each make a test fail when taken out | `linux/vorbis_setup_mutations.txt`: no line but `mutation=none` has `failed=none` |
| fuzzing: 361036 bundle inputs, 372973 bank inputs, 324795 + 885204 Ogg inputs, 1080084 generated streams (456563 opened and decoded), no report | `linux/fuzz.txt`, the `totals` line |
| header mutation finds nothing in the code before the fixes (1110129 and 1128799 inputs in 60 s each), the generator ends each of its two 60 s runs in a crash or a timeout | `linux/fuzz_setup_mode_check.txt` |
| the nine iPhone 11 runs of §7.1 (whole-clip decode medians, Unity's own load; ready and first-mix ranges) | the nine `iphone11/gate*.txt`: lines 51 to 55 (`loaded_ms` of `clip=song_vorbis_dol mode=Decode`), the `song_mp3` and `song_pcm` `mode=Decode` lines, line 82 (`way=unity_audioclip`, `block_ms`); `ready_ms` and `first_mix_ms` of the `way=unaudio_file` lines, median of the five loads of a run, then the range over the runs of a library |
| Auto table of §3.5 | `linux/auto_mode.txt`, `macos_m1/auto_mode.txt`: per clip the `mode=decode16`, `mode=stream` and `mode=auto` lines; `became`, `clip_bytes`, `loaded_ms` |
| thread table of §9.1 | `pixel7a/thread_sched.txt`: the `thread=` lines |
| compile-setting table of §9.2 | `linux/build_flags.txt`, `macos_m1/build_flags.txt`: `last_O` and `flags` of the `unit=` lines, the `macros` line, `assert_references`, `with_128bit_vector_operands` of the `object=` lines |
| build-variant table of §9.3 | `linux/build_variants.txt`, `macos_m1/build_variants.txt`: `loaded_ms` of the `what=engine` lines and `decode_ms` of the `what=decode` lines, median of the three rounds of a build |
| changing the played clip quickly: 240 scenario lines after and 240 before, all `verdict=pass`, no starved frame in the 192 switching lines of either (48 of them, the fades, are where one could occur); the tables of §4.2 (first-mix times, live clips, decode jobs, clip memory, CPU time) | `linux/switch_stress.txt`, `macos_m1/switch_stress.txt` and the two `switch_stress_before.txt`: the `scenario=` lines other than `scenario=seek` (`first_mix_ms_median`, `first_mix_ms_max`, `peak_live_clips`, `peak_decode_jobs`, `peak_clip_mb`, `cpu_ms`, `back_to_nothing_ms`, `abandoned_before_ready`); the tables use the lines after `# build=release` |
| a voice sent to what is not decoded yet, desktop table of §4.3 | the same four logs: the `scenario=seek mode=Decode` lines (`seek_to`, `decoded_s_at_call`, `silence_ms`, `clip_fully_decoded_ms`, `voice_ended_ms`) after `# build=release` and `# build=tsan`; the Stream figures are `silence_ms` of the `scenario=seek mode=Stream` lines |
| the phone tables of §4.2 and §4.3 | `gate_seek_ahead.txt` and `gate_seek_ahead_before.txt` under `pixel7a/` and `iphone11/`: the `device way=release_in_fade` lines (`decode_ended_ms`, `clip_freed_ms`, `starved`) and the `device way=seek_ahead` lines (`silence_ms`, `loaded_ms`, `xruns`), range of the three runs |
| a seek gives the same samples as decoding from the start: 200 places, none different | `linux/seek_exact.txt`, `macos_m1/seek_exact.txt`: the last line, and `mismatches=0` on every `target=` line |
| whole-clip decode on the phones before and after (§2) | the five `way=unaudio_file clip=song_vorbis_dol mode=Decode` lines of `gate_seek_ahead_before.txt` and `gate_seek_ahead.txt` of each phone: median of `loaded_ms` |

## 附錄 C：不在任何 log 裡的

- The load averages of the Linux desktop quoted in §2.1 and §4.1 ("about 19", "about 14",
  "up to 38", "3.5–10.6", "55–76", "about 43") were read off `uptime` or `/proc/loadavg` when the
  runs were made (for §4.1 and the last round of §2.1, by the script that ran the chain, into
  a status file that was not kept in the repository). No log has them, except the header of
  `linux/stop_before_start_mutations.txt` for its own runs.
- The list of extensions Unity's Android build leaves uncompressed in an APK (`.unity3d`,
  `.ress`, `.resource`, `.obb`, `.bundle`, `.unityexp`): it is the `noCompress` line of the Gradle
  project Unity 6000.3.21f1 generated for the gate APK
  (`Library/Bee/Android/Prj/IL2CPP/Gradle/launcher/build.gradle`); the log only shows the two
  cases that were tried, `.bundle` and no extension.
- The 529 frames by which AudioToolbox and MediaCodec lead the built-in MP3 decoder (a
  constant in the code; the test `PlatformDecoder.KeepsTheBuiltInTimeline` checks the result
  of compensating for it).
- Some figures in comments of the source and in `Native~/ThirdParty/NOTICE.md` are rounded
  from earlier runs or in other units: "1.1 s and 177 MB" for the oversized codebook is the
  run of an earlier commit (this one's is in the table above); "4.2 GB" and "3.2 GB" there are
  the `peak_rss_kb` of the class-table and lookup-value files divided by a million (4199144 and
  3147400 KB in this log), which the documentation gives as 4.0 and 3.0 GiB; "8 MB" for the
  budget is 8 << 20 bytes.
- Sizes of files: "149", "163", "218", "230 bytes", "7 KB" and "about 1 KB" are the sizes of the
  fixtures `damaged_ogg_comment_count.ogg`, `…_comment_partial.ogg`, `…_residue_classdata.ogg`,
  `…_lookup*.ogg`, `…_codebook_entries.ogg` (6597 bytes) and `…_empty_codebook.ogg` (1174 bytes)
  under `Native~/Tests/fixtures`. The "4 GB" of the lookup table whose size wrapped is 65536 x
  16385 floats, computed; the log shows the crash (exit 138) and ASan's report of a write past
  a block of 262144 bytes. The "41 KB" of FMOD's packed setup table is the size of the array in
  `Native~/ThirdParty/fsb_vorbis_setups.inc`.
- A mutation check for the comment header fixes, the codebook entry limits, the frees on the
  error returns and the `dr_flac.h` guard: none was made. The entry limits have no test of
  their own any more: with them taken out, `Vorbis.OversizedCodebookIsRefusedAtOnce` still
  passes, because the setup budget refuses that file first. What they are for is the time an
  open takes (every entry is sorted); that is reasoning, with one unlogged measurement behind
  it (a codebook of 600000 entries, the most the budget lets through, took 40 ms to refuse
  without the limits; one of 65536 entries takes 4 ms).
- That the library inside the gate APK is the one named in the player's `build` line: Unity
  strips it, so sizes and SHA-256 differ (`android_build/apk_jar_probe.txt` shows the size in
  the APK); the GNU build IDs of the two were compared by hand and are equal for arm64-v8a and
  x86_64.
- The "3.4 GB" that the 480 KB archive of §5.4 unpacks to: it is what its
  generator was asked for (1.5 GB + 1.9 GB, `Native~/Tools/gen_hostile_bundle_fixtures.py`);
  the log shows that the archive is refused, not how large it would become.
- That decoder threads have 512 KB of stack on Apple platforms: that is the documented default
  for secondary threads there, not something measured here; the test decodes on a thread
  given that size.
- Android on arm64 other than the gate player on the Pixel 7a: an attempt to run binaries
  built by the NDK for arm64-v8a and armeabi-v7a under qemu-user failed before `main` for a
  good file too, so nothing is claimed from it.
- The first two of the three stalls of §7.2 on the iPhone 11: in 2 of the first 9 starts after a
  fresh install that `gate_ios.sh` or its steps made without a console, the app's process was
  there and no result had been written after 50 s and after 6 minutes; none of 8 starts with
  `--console` did that. These were counted in the session; `iphone11/gate.txt` is the ninth
  start, which ran (`started_once_more=no`). The tenth and eleventh starts are logged: a third
  stall (`iphone11/gate_2_second_start.txt`) and a start that ran (`iphone11/gate_3.txt`).
  The one time its container was listed it held Metal caches and no
  Unity bundle cache: it had stopped after the renderer came up and before the bundle
  download, a stretch that includes starting the UNAudio engine. Which line it stopped at was
  not known then; a system dialog over the app and a hang in the engine's start were both
  possible. Started again, the app ran all three times. The display was on and the
  phone not locked each time it was looked at. `gate_ios.sh` still starts the app once more
  when this happens, to bring back the figures of the build, and ends such a run with exit
  status 3 (never 0, never `ok:`): a result with `started_once_more=yes` is one more
  occurrence of this, not a pass. The cause was found on 2026-12-03 (§7.2,
  `iphone11/fresh_start_local_network.txt`): the Local Network prompt that the Development
  build's player connection raises; it was neither the engine nor a hang. `FixtureBuilder.BuildGate`
  now builds a non-Development player unless given `-gateDevelopment true`.
- Why the whole-song decode in the background takes longer on the iPhone 11 than Unity's own
  (822 ms against 292 ms in the log): decoder threads are given `QOS_CLASS_UTILITY` on Apple
  platforms (`Native~/Source/Core/Platform.cpp`), which was read in the code and not varied
  on the phone.
- The Ogg fuzz rounds run before this commit, and the two faults the generator found on the
  way to it (described at the end of `linux/fuzz.txt`).
- Figures in the documentation that are older than this directory (the output latency and
  mixer measurements, the device results of earlier versions).
