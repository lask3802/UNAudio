# AssetBundle 裡的 AudioClip：native 讀取（權威報告）

> **這份文件是這個功能唯一的事實來源。** 跑過什麼、量到什麼、還缺什麼，只寫在這裡。README、CHANGELOG、[效能與延遲](PerformanceGuide.md)、[平台相容性](PlatformCompatibility.md)、`Native~/Measurements/README.md` 與工作報告只連到這裡，不重抄數字；如果別處的說法和這裡不同，以這裡為準。
>
> **怎麼讀出處**：每張表上方或每個數字旁邊標了裝置、commit、log、日期。log 都在 repo 的 `Native~/Measurements/logs` 底下，文中寫成 `logs/<環境>/<檔名>`；每個 log 檔頭記了它執行時的 commit、日期、機器與指令。「函式庫 commit」是被量測的程式；之後的 commit 只改腳本、log 與文件（附錄 A 有檢查方法）。日期是 UTC。
>
> 最後更新：2026-11-30。範圍：AssetBundle 裡以一般匯入設定存放的 AudioClip 由 native 讀取與解碼，以及這個分支對不可信 Ogg 檔做的修正。輸出延遲、混音、長時間 soak 等其他量測不在這份文件，見 [效能與延遲](PerformanceGuide.md)。

## 1. 結論

AudioClip 照 Unity 原本的匯入設定打包，UNAudio 的 C++ 層自己從 bundle 取出壓縮資料、留在 native 記憶體解碼，Unity 不建立 AudioClip 物件。PCM、ADPCM、Vorbis、MP3 四種格式與三種 Load Type 都能讀。

- **正確性**：和 Unity 自己的 `AudioClip.GetData` 比對，frame 數全部相同；PCM 與 ADPCM 逐樣本相同，Vorbis 的差距不到 16-bit 的 2 個 LSB，MP3 的 sample 值和 Unity 的解碼器不同（UNAudio 和 ffmpeg 一致）。數字與出處在 6.2。
- **載入**：呼叫本身不佔主執行緒，幾毫秒到幾十毫秒後就能開始播，整首在背景解。桌機的數字在 5.1、5.2，手機的在 5.3。
- **實機**：檢查 App 在 Pixel 7a 上跑完一次、在 iPhone 11 上跑完三次（5.3、7.1）。**手機上只跑了這個 App**：單元測試、benchmark 工具、壞檔測試、平台解碼器、快速切換的壓力測試都沒有在手機上跑（第 2 節的表逐項列出）。
- **兩個還沒解的實機發現**（第 7 節）：Decode 模式在背景把整首歌解完，兩支手機上都比 Unity 自己的阻塞式解碼久，iPhone 11 又比 Pixel 7a 慢約一倍；iPhone 11 上全新安裝後的啟動有時不產生結果（11 次裡 3 次）。
- **Decode 與 Stream 由呼叫端每次載入時選**，預設是 Decode，和 Unity 的 Load Type 無關（第 3 節）。快速切換播放目標在桌機與 Mac 上沒有錯誤、沒有殘留，淡出中的舊聲音沒有缺資料（用的是不出聲的 Null 裝置，量不到真實輸出的 xrun；手機上沒有跑）；但 Decode 模式下「淡出舊的同時載入新的」會讓好幾首歌的整份 PCM 同時存在（第 4 節）。

## 2. 什麼在哪裡跑過

「沒有量」「沒有跑」在這份文件裡一律指這張表裡標 ❌ 的那一格，不是指整個平台。

| 環境 | 是不是實機 | 單元測試（gtest） | Unity 內的檢查 | 載入時間與記憶體 | 壞檔與 fuzz | 快速切換（第 4 節） | 函式庫 commit | 日期 | log |
|---|---|---|---|---|---|---|---|---|---|
| Linux x64 桌機（Ryzen 9 5950X） | 桌機 | ✅ Release、ASan + UBSan、TSan | ✅ EditMode；Linux Standalone Player（對照量測與 gate） | ✅ 5.1、5.2、5.4 | ✅ gtest 的壞檔 fixture（三種建置）、Ogg header、fuzz | ✅ Release、ASan + UBSan、TSan | `1462fd4` | 2026-11-27（切換：2026-11-30） | `logs/linux/*` |
| Mac mini M1（macOS 26.3，arm64） | 桌機 | ✅ Release、ASan + UBSan | ❌ | ✅ 5.2（含 AudioToolbox） | ✅ gtest 的壞檔 fixture（含 ASan + UBSan）、Ogg header 與 header fuzz | ✅ Release、ASan + UBSan、TSan | `1462fd4` | 2026-11-27（切換：2026-11-30） | `logs/macos_m1/*` |
| Waydroid（Android 13，x86_64 容器） | 模擬環境，不是手機 | ✅ Release | ❌ | ✅ 5.2（含 MediaCodec） | ✅ 只有 gtest 的壞檔 fixture；沒有 fuzz | ❌ | `1462fd4` | 2026-11-27 | `logs/waydroid/*` |
| **Pixel 7a**（Android 17，arm64-v8a） | **實機** | ❌ | ✅ gate player（IL2CPP），一次 | ✅ 5.3，一次執行 | ❌ | ❌ | `1462fd4`（player） | 2026-11-30T11:51:58Z | `logs/pixel7a/gate.txt` |
| **iPhone 11**（iOS 26.5，arm64） | **實機** | ❌ | ✅ gate player（IL2CPP），三次（其中一次是第二次啟動才有結果，7.2） | ✅ 5.3（第一次執行）、7.1（三次） | ❌ | ❌ | `1462fd4`（player） | 2026-11-30T11:51:34Z、14:45:27Z、14:46:33Z | `logs/iphone11/gate.txt`、`gate_2_second_start.txt`、`gate_3.txt` |
| Android armeabi-v7a | — | ❌ 只編譯 | ❌ | ❌ | ❌ | ❌ | `1462fd4` | 2026-11-27 | `logs/android_build/symbols.txt` |
| Windows | — | ❌ 這一版沒有編譯 | ❌ | ❌ | ❌ | ❌ | — | — | 無 |

這張表說的是**這一版**（API v4，加入這個功能之後）。Windows、iOS 模擬器等平台在上一版（API v3）有編譯與測試的紀錄，寫在 [平台相容性](PlatformCompatibility.md) 的總表；那些紀錄不包含這個功能。

gate player 是 `Native~/Measurements/scripts/unity/DeviceGate.cs` 建出來的檢查 App：把 bundle 經 `UnityWebRequestAssetBundle` 與 Unity 的快取載入、由 native 讀出 AudioClip、和 `AudioClip.GetData` 比對，再經裝置真實的輸出載入並播放七種素材各 5 次。它的結果怎麼判讀見 `Native~/Measurements/scripts/unity/README.md`；結果檔沒有單一的通過／失敗行，腳本的 exit 0 只代表跑到結尾。

### 2.1 自動化測試的結果

> 出處：函式庫 commit `1462fd4`，2026-11-27。gtest：`logs/linux/tests_release.log`、`tests_asan_ubsan.log`、`tests_tsan.log`，`logs/macos_m1/tests_release.log`、`tests_asan_ubsan.log`，`logs/waydroid/tests_release.log`。EditMode：`logs/linux/editmode.txt`。

- **Native（`Native~/Tests`，129 個 gtest）**
  - 這一版（commit `1462fd4`）實際跑過的：Linux x64 的 Release、ASan + UBSan、TSan 各 129/129，sanitizer 沒有報告；macOS arm64（M1）Release 129/129、clang 的 ASan + UBSan 129/129；Waydroid x86_64（Android 13）129/129。
  - gtest 在這一版**沒有**跑的：Windows（沒有編譯）、iOS（只編譯函式庫）、Android 實機與 arm 的 ABI（只編譯函式庫）。兩支手機上跑的是 gate player，不是 gtest。其中 36 個是這一版新增的（AssetBundle 讀取、FSB5 解碼並對照 Unity 的 `AudioClip.GetData`、損毀與惡意的 bundle 與 Ogg 檔、平台解碼器對齊），所以它們在那些平台上從來沒跑過。
- **Unity（`Tests/Editor`，37 個 EditMode 測試）**
  - 其中 5 個是這一版新增的（建一個含 Vorbis / ADPCM / PCM AudioClip 的 bundle，驗證兩條 native 讀取路徑、與 `AudioClip.GetData` 比對、確認 Unity 沒有建立 AudioClip、讀不了時的錯誤說明）。**這 5 個只在 Linux 的 Unity 6000.3.21f1 Editor 跑過**（37/37，`Native~/Measurements/logs/linux/editmode.txt`）；AudioClip 這條路另外只在 Linux Standalone Player 跑過（效能對照在 5.1；Unity 快取 → native 讀取的檢查見 `logs/linux/gate_linux_player.txt`），EditMode 測試沒有在 Windows、macOS、Android、iOS 上跑過。Android 與 iOS 另由一個檢查 App（`Native~/Measurements/scripts/unity/DeviceGate.cs`）在 Pixel 7a 上跑過一次、iPhone 11 上跑過三次：28 個 clip 全部經 native 載入、frame 數與 Unity 相同、4 個逐 sample 比對，每次執行經手機的輸出裝置載入 35 次沒有 xrun（`logs/pixel7a/gate.txt`、`logs/iphone11/gate.txt`、`gate_2_second_start.txt`、`gate_3.txt`；數字在 5.3）。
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

程式位置（commit `1462fd4`）：模式列舉在 `Runtime/Scripts/UNAudioTypes.cs:59` 與 `Native~/Include/unaudio.h:165`；載入時提交解碼工作在 `Native~/Source/Engine/Engine.cpp:405`；前 8192 frames 與之後每 48000 frames 一段在 `Native~/Source/Engine/Services.cpp:18-19`、`:223-225`；Ready 在 `:257-260`，Loaded 在 `:262-276`；Stream 的 Ready／Loaded 在 `:192-199`；worker 數在 `Engine.cpp:123-128`；stream 緩衝大小在 `Native~/Source/Engine/Stream.h:32-33`。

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
| `mode` | `Decode` | `Decode` 或 `Stream`。沒有 Auto，也不會依長度或 Unity 的 Load Type 自動選 |
| `sampleFormat` | `Int16` | Decode 模式存 PCM 的格式（`Float32` 記憶體加倍） |
| `borrow` | false | 不複製來源記憶體。只對「從記憶體載入」有作用；從 bundle 或檔案路徑載入時資料由 native 自己讀，這個欄位沒有作用（`Engine.cpp:370-375`） |
| `keepSourceRate` | false | false 時在解碼階段重取樣到裝置取樣率；true 時保留原取樣率，由 mixer 即時重取樣 |
| `priority` | 0 | 數字大的先解。載入後可用 `clip.Priority` 再改 |

- **預設值在哪裡決定**：`UNAudioLoadOptions.Default` 是全零的結構，也就是 Decode、Int16、複製來源、重取樣到裝置取樣率（`Runtime/Scripts/UNAudioClip.cs:15-36`）。`UNAudioAssetBundles.LoadClip` 在沒給 options 時用它（`Runtime/Scripts/UNAudioAssetBundles.cs:104-107`）；`UNAudioBundle.LoadClip` 的參數預設也是它（`Runtime/Scripts/UNAudioBundle.cs:133`、`:140`）。native 端只接受這兩個值，其餘回 `InvalidArgument`（`Engine.cpp:358`）。
- **狀態**：`Loading` → `Ready`（可以播）→ `Loaded`（整首解完，或 Stream 準備好）。`clip.WhenReady`、`clip.WhenLoaded` 是對應的 Task（`UNAudioClip.cs:275`、`:278`）。Ready 之前呼叫 `Play` 會得到 `NotReady`（`Engine.cpp:547`）。
- **Seek**：`voice.Seek(seconds)` 或 `voice.SeekFrame(frame)`（`Runtime/Scripts/UNAudioVoice.cs:181-190`）。
- **釋放**：`clip.Dispose()` 立刻返回；還在播的 voice 會把 clip 留到播完（`UNAudioClip.cs:336`、`Engine.cpp:409-439`）。

### 3.3 能不能依需求決定要不要完整解碼

**可以，每一次載入用 `mode` 選。** 同一份資料也可以各載一次（一個 Decode、一個 Stream）。

現在做不到、要知道的四件事：

1. **載入之後不能換模式。** 要換就再載一次。
2. **Decode 沒有「先不要解完」「只解到某處」。** 一載入就會解到完。`Dispose()` 之後，只要沒有 voice 還掛著這個 clip，解碼工作在下一個分段的邊界被丟掉（最多再解 48000 frames）；有 voice 掛著就會繼續解到完，包括正在播的、淡出中的，以及已經停掉但還沒被下一次 `Update` 收回的（`Services.cpp:125-128`、`Engine.cpp:603`、`:511-524`）。程式裡有一個沒有被使用的取消旗標（`Native~/Source/Engine/Clip.h:30`）。記憶體和「還在不在解」無關：整份 PCM 在解碼開始時就一次配置（`Services.cpp:208-212`），clip 被 voice 留著的期間都佔著。
3. **seek 不會改變解碼的順序。** Decode 模式一律從頭解到尾（3.4）。
4. **沒有依長度自動選模式。** 忘了指定就是 Decode，一首 120 秒的歌是約 23 MB。

這四件事是現況的描述，這一輪沒有改程式。如果要補，可以做的方向有三個，都沒有實作，要不要做是 API 設計的決定：

- **`Auto` 模式**：依解碼後的大小自動選 Decode 或 Stream（例如超過某個秒數就 Stream），補第 4 點。預設值改不改會影響現有呼叫端，要另外決定。
- **seek 到還沒解到的位置時先解那裡**：讓解碼工作從 seek 目標接著解、之後再回頭補前面，消掉 3.4 的靜音。要改解碼工作與 mixer 判斷「這一段解了沒」的方式（現在只有一個「解到第幾個 frame」的數字）。
- **可取消的解碼**：`Dispose()` 時不等 voice 就停掉解碼。省的是 CPU，不是記憶體（PCM 已經配置，淡出中的 voice 還要讀它）；淡出時要省記憶體，現在的做法是用 Stream（4.2）。

### 3.4 整首解碼和 seek 的關係

**seek 不會觸發整首解碼，也不會等它。** seek 只是把那個 voice 的讀取位置改掉（`Engine.cpp:650-655`、`Native~/Source/Engine/Mixer.cpp:269-278`）：

- **Decode、目標已經解到**：下一個 block 就從那裡讀，樣本精準，沒有額外成本。整首解完（Loaded）之後的任何 seek 都是這種。
- **Decode、目標還沒解到**：voice 不等、不失敗，從目標位置開始輸出**靜音**，位置照常前進，直到背景解碼追上它目前的位置才有聲音。這段靜音計入 `starved_frames`，並發一次 `VoiceStarved` 事件（`Mixer.cpp:620-623`、`:655-660`）。seek 到接近結尾時，如果解碼在 voice 走到結尾前追不上，這個 voice 會無聲地結束。
- **Stream**：stream 執行緒在壓縮資料裡 seek 再重新填滿緩衝，期間 voice 輸出靜音；量到的是一到兩個裝置週期（4.3）。

所以整首解碼的時間只影響一種情況：**在 Decode 模式、剛載入就跳到後面（`Seek`，或 `UNAudioPlayParams.startFrame` 從中段開始播）、而且要立刻有聲音**。從頭播、或等 `WhenLoaded` 之後再 seek，都不受它影響。需要「載入後立刻從中段開始」的場合（例如從副歌試聽），請用 Stream，或等 `WhenLoaded` 再播。實際量到的靜音長度在 4.3。

## 4. 快速切換播放目標

### 4.1 測了什麼

> 出處：`Native~/Measurements/scripts/switch_stress.cpp`（只用公開的 C API，Null 裝置：實時節拍的輸出執行緒、輸出丟棄，256 frames @ 48 kHz，decode worker 數用預設值）。Linux x64 桌機（Ryzen 9 5950X）`logs/linux/switch_stress.txt`，Mac mini M1（macOS 26.3）`logs/macos_m1/switch_stress.txt`；commit `e6f9a32`（函式庫原始碼與 `1462fd4` 相同）；2026-11-30。輸入是 4 個 120 秒、44.1 kHz 立體聲的 Ogg Vorbis（腳本用 ffmpeg 產生，SHA-256 在 log 檔頭）。**沒有在手機上跑。**
>
> 這個工具用 `una_clip_load_memory` 載入已經讀進記憶體的獨立 .ogg 檔，**不經過 bundle**。從 bundle 載入多一步讀取，Vorbis 與 MP3 還多一步重排（重排時 bank 與新串流短暫並存，見 6.5），所以這裡的時間與記憶體峰值不含那一段；切換與釋放的邏輯是同一份。

每一次「切換」是：載入下一個檔、等它 Ready、播放、等到 `VoiceStarted`。差別在怎麼處理上一個目標：

- **舊的停掉並釋放**：先 `Stop`（不淡出）、`Dispose`，再載新的。
- **舊的淡出 0.25 秒、clip 立刻釋放**：交叉淡出的寫法。
- **舊的停掉但不釋放**：忘了 `Dispose` 的寫法，最後才一起釋放。
- **連續載入 24 個、只播最後一個**：使用者快速捲過清單，中間的都沒播就丟掉。

每種情境在兩次切換之間等 0、5、30、100 ms 各跑一輪，Decode 與 Stream 各一遍，再用 Release、ASan + UBSan、TSan 三種建置各跑一遍。

**判定**（不成立時該情境標 FAIL、程式以非 0 結束）：任何呼叫、clip、voice 回報錯誤；等待超過 30 秒；有命令被丟掉；全部停止並釋放後 15 秒內，引擎沒有回到「沒有 clip、沒有 clip 記憶體、沒有解碼工作、沒有 stream、沒有 voice」。時間只列出來，不判定。

**這個工具看得到什麼、看不到什麼**：看得到的是錯誤、卡住、釋放後的殘留，以及 voice 讀到還沒解出來的位置（`starved_frames`）。看不到的是真實輸出裝置的 xrun（Null 裝置不回報，`device_xruns` 在這裡永遠是 0）與排程命令遲到（工具沒有用排程時間下命令，`late_commands` 在這裡永遠是 0），所以這兩個數字不當成證據。

### 4.2 結果

兩台機器、三種建置合計 216 個情境，216 個通過；sanitizer 沒有任何報告。192 個切換情境的 `starved_frames` 全部是 0；其中真正有可能不是 0 的是「淡出」的 48 個情境（其他三種情境的 voice 活不過 Ready 時已經解好的 8192 frames，約 171 ms，不可能缺資料）。全部釋放後引擎回到空的時間最長 104.2 ms（TSan 建置）。「連續載入」在間隔 0 ms 時，24 個裡有 18 到 23 個是還沒 Ready 就被釋放的，也都正常收掉。

Release 建置的數字（時間從「載入新目標的呼叫」算起；第一個 frame 進混音的時間受 5.3 ms 的裝置週期量化）：

| 平台 | 模式 | 情境 | 新目標第一個 frame 進混音（四種間隔的中位數範圍） | 單次最大 | 同時存活的 clip 最多 | clip 記憶體最高 |
|---|---|---|---|---|---|---|
| Linux x64 | Decode | 舊的停掉並釋放 | 1.9–6.5 ms | 6.8 ms | 3 | 73.7 MB |
| Linux x64 | Decode | 舊的淡出 0.25 秒、clip 立刻釋放 | 6.5–10.7 ms | 16.0 ms | 16 | 392.9 MB |
| Linux x64 | Decode | 舊的停掉但不釋放 | 5.0–7.2 ms | 10.5 ms | 8 | 196.4 MB |
| Linux x64 | Decode | 連續載入 24 個、只播最後一個 | 1.9–6.5 ms | 6.5 ms | 6 | 78.2 MB |
| Linux x64 | Stream | 舊的停掉並釋放 | 2.0–6.5 ms | 7.5 ms | 2 | 3.0 MB |
| Linux x64 | Stream | 舊的淡出 0.25 秒、clip 立刻釋放 | 2.0–6.5 ms | 7.3 ms | 16 | 24.3 MB |
| Linux x64 | Stream | 舊的停掉但不釋放 | 4.5–6.5 ms | 7.3 ms | 8 | 12.1 MB |
| Linux x64 | Stream | 連續載入 24 個、只播最後一個 | 2.2–6.6 ms | 6.6 ms | 3 | 4.6 MB |
| macOS arm64（M1） | Decode | 舊的停掉並釋放 | 5.0–5.5 ms | 10.2 ms | 3 | 73.7 MB |
| macOS arm64（M1） | Decode | 舊的淡出 0.25 秒、clip 立刻釋放 | 4.4–7.1 ms | 11.0 ms | 16 | 392.9 MB |
| macOS arm64（M1） | Decode | 舊的停掉但不釋放 | 4.9–7.1 ms | 8.0 ms | 8 | 196.4 MB |
| macOS arm64（M1） | Decode | 連續載入 24 個、只播最後一個 | 2.2–6.5 ms | 6.5 ms | 4 | 52.1 MB |
| macOS arm64（M1） | Stream | 舊的停掉並釋放 | 5.5–8.1 ms | 13.0 ms | 3 | 4.6 MB |
| macOS arm64（M1） | Stream | 舊的淡出 0.25 秒、clip 立刻釋放 | 5.5–9.9 ms | 15.1 ms | 16 | 24.3 MB |
| macOS arm64（M1） | Stream | 舊的停掉但不釋放 | 5.6–7.6 ms | 12.2 ms | 8 | 12.1 MB |
| macOS arm64（M1） | Stream | 連續載入 24 個、只播最後一個 | 5.1–11.1 ms | 11.1 ms | 7 | 10.6 MB |

怎麼讀：

- **新目標多久有聲音**不太受切換方式影響：各情境的中位數在 1.9–11.1 ms，單次最大 16.0 ms（裝置週期是 5.3 ms）。這是桌機與 M1；手機的單次載入時間見 5.3，手機上的切換沒有量。同優先權的解碼工作輪流各解一段（48000 frames），新 clip 最多等排在前面的每個工作各解一段，不必等它們整首解完（`Services.cpp:85-110`）；還在解的舊 clip 越多，這段等待越長（Linux 上「淡出」的 Decode 那一列比較慢，M1 上看不出這個差別）。要讓新目標插到前面，載入時給它較大的 `priority`。
- **Decode 模式會疊記憶體。** 整份 PCM 在解碼開始時就配置，而淡出中的 voice 留著舊 clip，所以快速切換 16 次時有 16 首歌的整份 PCM 同時存在（表裡的 392.9 MB），和舊 clip 解完了沒有無關；忘了釋放也是同樣的結果。這不是洩漏（釋放後都回到 0），但在手機上足以被系統砍掉。**會快速切換的目標請用 Stream**（同一情境是 24.3 MB），或先停掉舊的、不要淡出。
- **「舊的停掉並釋放」在 Decode 模式也會短暫同時存在 3 個 clip**：被釋放的 clip 要等停掉的 voice 被下一次 `Update` 收回、解碼工作在下一段邊界被丟掉，才真的釋放。

### 4.3 剛開始播就 seek

一開始播就 seek 到還沒解到的位置（3.4 描述的行為），實際量到的：

| 平台 | 建置 | 模式 | seek 到 | seek 時已解到 | seek 之後的靜音 | 解碼追到目標 | voice 結束（從 seek 算） |
|---|---|---|---|---|---|---|---|
| Linux x64 | Release | Decode | 結尾前 2 秒 | 2.1 秒 | 154.7 ms | 157.3 ms | 2005.6 ms |
| Linux x64 | Release | Decode | 中間（60 秒） | 3.0 秒 | 74.7 ms | 76.5 ms | 沒有結束（量到追上後 1 秒為止） |
| Linux x64 | Release | Stream | 結尾前 2 秒 | 不適用 | 5.3 ms | 不適用 | 2005.3 ms |
| Linux x64 | Release | Stream | 中間（60 秒） | 不適用 | 5.3 ms | 不適用 | 沒有結束（量到追上後 1 秒為止） |
| Linux x64 | TSan | Decode | 結尾前 2 秒 | 0.3 秒 | 2000.0 ms | 沒追到（voice 先結束） | 2003.8 ms |
| Linux x64 | TSan | Decode | 中間（60 秒） | 0.2 秒 | 3597.3 ms | 3389.8 ms | 沒有結束（量到追上後 1 秒為止） |
| macOS arm64（M1） | Release | Decode | 結尾前 2 秒 | 3.5 秒 | 133.3 ms | 136.1 ms | 2005.7 ms |
| macOS arm64（M1） | Release | Decode | 中間（60 秒） | 0.2 秒 | 117.3 ms | 120.5 ms | 沒有結束（量到追上後 1 秒為止） |
| macOS arm64（M1） | Release | Stream | 結尾前 2 秒 | 不適用 | 5.3 ms | 不適用 | 2005.7 ms |
| macOS arm64（M1） | Release | Stream | 中間（60 秒） | 不適用 | 5.3 ms | 不適用 | 沒有結束（量到追上後 1 秒為止） |
| macOS arm64（M1） | TSan | Decode | 結尾前 2 秒 | 0.2 秒 | 2000.0 ms | 沒追到（voice 先結束） | 2006.8 ms |
| macOS arm64（M1） | TSan | Decode | 中間（60 秒） | 0.2 秒 | 3136.0 ms | 2984.2 ms | 沒有結束（量到追上後 1 秒為止） |

- **Decode**：靜音的長度就是背景解碼追到目標所需的時間，位置在這段時間照常前進。桌機與 M1 的 Release 建置約 0.1 秒。
- **解碼慢的時候**（這裡拿 TSan 建置當例子：seek 到中間時，解碼追到目標花了 3.0–3.4 秒，Release 是 0.08–0.12 秒）：seek 到結尾前 2 秒，2 秒全部是靜音，voice 沒有發出任何聲音就結束了。
- **套到手機上是推論，沒有量**：iPhone 11 上 120 秒 Vorbis 整首解完的中位數是 822–829 ms（7.1），所以在那支手機上剛載入就 seek 到後段，最壞大約會有同樣長度的靜音。
- **Stream**：靜音是一到兩個裝置週期（Release 與 ASan 建置 5.3 ms，TSan 建置 seek 到中間是 10.7 ms），和目標位置無關。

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

> 出處：iPhone 11（機型代號 iPhone12,1，iOS 26.5）`logs/iphone11/gate.txt`，2026-11-30T11:51:34Z；Pixel 7a（Android 17）`logs/pixel7a/gate.txt`，2026-11-30T11:51:58Z。兩支手機上的 player 都由 commit `1462fd4` 建置（各自結果裡的 `build` 行）；執行用的腳本是 commit `3007b47`。**各一支手機；表裡是每支手機第一次執行的結果。** iPhone 11 同一天後來又跑了兩次（`logs/iphone11/gate_2_second_start.txt`、`gate_3.txt`，腳本 commit `fc4f50a`），整首解碼時間三次的對照在 7.1。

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

全部在 commit `1462fd4` 上執行，log 在 `Native~/Measurements/logs`。兩支手機上的 gate player 也是由 `1462fd4` 建置，在 2026-11-30 執行。

| 平台 | 編譯 | 測試 | log | 備註 |
|---|---|---|---|---|
| Linux x64 | ✅ GCC 16.2 | ✅ 129 個 gtest：Release、ASan + UBSan（另加 `float-cast-overflow`）、TSan 各 129/129，sanitizer 沒有報告；Unity 6000.3.21f1 EditMode 37/37；Linux Standalone Player 對照量測；Linux Player 跑 gate（Unity 快取 → VFS、與 `GetData` 比對） | `linux/tests_*.log`、`linux/editmode.txt`、`linux/unity_player_bench.txt`、`linux/gate_linux_player.txt` | bundle 由同一版 Unity 打包：LZ4、LZ4 + `AssetBundleStripUnityVersion`、LZMA、未壓縮、`DisableWriteTypeTree` |
| macOS arm64 | ✅ Apple Clang 21（Mac mini M1，macOS 26.3） | ✅ Release 129/129，含 AudioToolbox 對齊測試；clang 的 ASan + UBSan（含 `float-cast-overflow`）129/129，沒有報告 | `macos_m1/tests_release.log`、`macos_m1/tests_asan_ubsan.log` | 讀的是 Android 與 Linux 目標的 bundle |
| Android x86_64 | ✅ NDK（android-23） | ✅ Waydroid（Android 13）129/129，含 MediaCodec 對齊測試（native 測試程式，從 shell 執行） | `waydroid/tests_release.log` | 模擬環境，不是手機；Unity App 沒有在上面跑 |
| Android arm64-v8a / armeabi-v7a | ✅ 編譯（各 44 個 `una_*` 符號、0 個其他符號）；arm64-v8a 與 x86_64 另打進一個 Unity IL2CPP 的 APK | ✅ arm64-v8a：gate player 在 Pixel 7a（Android 17）上跑完，28/28 個 clip 經 native 載入、frame 數與 Unity 相同、Unity 沒有建立 AudioClip；4 個逐 sample 比對（PCM、ADPCM 相同，Vorbis 相對誤差（RMS）1.19e-4，MP3 5.57e-2（就是桌機比對裡 `a44s_mp3_dol` 的訊雜比 25.1 dB，`logs/linux/accuracy_vs_unity.txt`），見 6.2 的 MP3 一段）；經 AAudio 載入 35 次，0 xrun、0 starved。❌ gtest 沒有在手機上跑；armeabi-v7a 未執行 | `android_build/symbols.txt`、`android_build/apk_jar_probe.txt`、`pixel7a/gate.txt` | 一支手機、一次執行。APK 裡沒有副檔名的 bundle 讀不了（預期，見下方 APK 一條），`.bundle` 讀得到 |
| iOS arm64 | ✅ 編譯（靜態函式庫，44 個 `una_*` 符號）；Unity 匯出的 Xcode 專案（IL2CPP）簽章後裝到手機 | ✅ gate player 在 iPhone 11（iOS 26.5）上跑完，28/28 個 clip 經 native 載入、frame 數與 Unity 相同、Unity 沒有建立 AudioClip；4 個逐 sample 比對的結果和 Pixel 7a 相同；經 CoreAudio 載入 35 次，0 xrun、0 starved。❌ gtest 沒有在手機上跑 | `macos_m1/ios_build.log`、`macos_m1/gate_ios_unsigned_build.txt`、`iphone11/gate.txt`、`iphone11/gate_2_second_start.txt`、`iphone11/gate_3.txt` | 一支手機、同一天三次執行（三個 log 裡不是時間或記憶體取樣的內容，也就是 `build`、`cache`、`vfs`、`file`、`device backend` 這些行，逐行相同）；記憶體只有 UNAudio 自己的計數。全新安裝後的啟動有時不產生結果，見 7.2 |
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

## 7. 兩個還沒解的實機發現

### 7.1 整首歌在背景解完：兩支手機都比 Unity 久，iPhone 11 又特別慢

- **「822 對 292 ms」是哪裡來的**：iPhone 11（iPhone12,1，iOS 26.5）**實機**，`logs/iphone11/gate.txt`，2026-11-30T11:51:34Z 那一次執行，player 由 commit `1462fd4` 建置（該檔第 6 行的 `build`）。
  - **822 ms** 是 UNAudio 以 Decode 模式載入 120 秒 Vorbis 歌曲（`clip=song_vorbis_dol mode=Decode`）5 次的 `loaded_ms` 的中位數：第 51–55 行，五個值是 822.275、825.738、819.200、813.478、825.077。
  - **292 ms** 是同一個 App 裡 Unity 自己用 Decompress On Load 載入同一個 clip **一次**的時間：第 82 行（`way=unity_audioclip`，`block_ms=291.995`、`loaded_ms=292.006`：這個呼叫佔住主執行緒 292 ms，返回時已經解完）。
  - 所以這是「五次的中位數」對「單次」。
- **同一支手機重跑的結果**（同一天、同一個 player，全新安裝後再跑；行號相同，第 51–55 與第 82 行）：

| 執行 | log | UNAudio Decode，120 秒 Vorbis（5 次的中位數） | 120 秒 MP3 | 120 秒 PCM | Unity Decompress On Load，120 秒 Vorbis（單次） |
|---|---|---|---|---|---|
| 11:51:34Z | `logs/iphone11/gate.txt` | 822.3 ms | 561.2 ms | 361.1 ms | 292.0 ms |
| 14:45:27Z（第二次啟動才有結果，7.2） | `logs/iphone11/gate_2_second_start.txt` | 828.8 ms | 569.6 ms | 367.1 ms | 292.1 ms |
| 14:46:33Z | `logs/iphone11/gate_3.txt` | 825.9 ms | 565.2 ms | 370.3 ms | 292.8 ms |

  三次之間的差距：Vorbis 不到 1%，MP3 約 1.5%，PCM 約 2.5%，Unity 那一欄約 0.3%。所以這不是單次的偶發值；仍然只有一支手機、一個機型。
- **Pixel 7a 的對照**（`logs/pixel7a/gate.txt`，2026-11-30T11:51:58Z，一次執行）：同一項是第 55–59 行，中位數 387.470 ms；Unity 是第 86 行（`block_ms=339.989`、`loaded_ms=340.036`）。
- **這裡其實是兩件事**：
  - **兩支手機上，UNAudio 在背景解完都比 Unity 的阻塞式解碼久**（iPhone 11：822 對 292 ms；Pixel 7a：387 對 340 ms）。兩邊不是同一件工作：UNAudio 的數字包含重取樣到裝置的 48 kHz，而且是一邊混音一邊在背景解；Unity 解成 44.1 kHz，解的時候主執行緒被佔住。
  - **iPhone 11 比 Pixel 7a 慢約一倍**（三種整首解碼都是），這才是還沒解釋的部分。
- **可能的原因（沒有驗證）**：到 Ready 與第一個 frame 是 iPhone 比較快，整首解完卻比較慢，所以比較像背景執行緒的排程而不是解碼器。解碼執行緒在 Apple 平台被設成 `QOS_CLASS_UTILITY`（`Native~/Source/Core/Platform.cpp:125`），這一級在 iPhone 上通常排到效率核心。這是讀程式得到的指向，沒有在手機上改設定驗證。
- **不是這一版才有的**：上一版（API v3）用另一個工具、另一次執行量的裝置解碼速度，也是 iPhone 11 比 Pixel 7a 慢，而且差距在需要重取樣時比較大；那組數字在 [效能與延遲](PerformanceGuide.md) 的「120 秒實戰音軌解碼速度」表，這裡不重抄。
- **影響**：播放不受影響（Ready 之後就能播）。受影響的是 3.4 說的那一種情況（剛載入就跳到後面），以及 Decode 模式下「還沒解完」持續的時間。

### 7.2 iPhone 11 上全新安裝後的啟動有時不產生結果

- **看到什麼**：gate player 全新安裝後、不帶 console 啟動 11 次，其中 3 次 App 的行程在，但沒有寫出結果檔。前兩次（一次等了 50 秒，一次等了 6 分鐘）是寫腳本時遇到的，次數是當時數的，沒有 log。第三次是 2026-11-30T14:43Z 用現在的腳本跑的：等了 120 秒沒有結果，腳本重啟 App 後跑完，以 exit 3 結束，結果在 `logs/iphone11/gate_2_second_start.txt`（檔頭 `started_once_more=yes`）。三次重新啟動後都跑完。帶 console 的 8 次啟動（其中 6 次是全新安裝後）沒有發生；次數少，不能據此說 console 有影響。`logs/iphone11/gate.txt` 與 `gate_3.txt` 是沒有發生的兩次（檔頭 `started_once_more=no`）。
- **停在哪裡**：不知道。看過一次 App 的資料夾：有 Metal 快取、沒有 Unity 的 bundle 快取，也就是畫面起來之後、下載 bundle 之前，這一段包含 UNAudio 引擎的初始化。系統對話框蓋住 App 與引擎初始化卡住，兩個都沒有排除。
- **腳本怎麼處理**：`gate_ios.sh` 遇到時會重啟 App 一次把數字拿回來，但以 **exit 3** 結束、不印 `ok:`，結果檔頭記 `started_once_more=yes`。這樣的一次要算成這個問題又發生一次，不算通過。這條路徑與正常的 exit 0 路徑都在這支手機上實際走過（上面第三次，以及一分鐘後的 `gate_3.txt`）。
- **沒有做的**：沒有把每次啟動的 console 存檔，也沒有讓 player 邊跑邊寫進度，所以還沒有能指出停在哪一行的資料。

## 8. 沒做到、沒量到的

- **手機上只有 gate player**：gtest、`una_bundle_probe` 的各階段時間、預算的最壞情況、壞檔的 fixture 與 fuzz、平台解碼器（MediaCodec、AudioToolbox）、第 4 節的快速切換與 seek，都沒有在手機上跑。arm64 的 sanitizer 結果來自 Mac mini M1，不是手機。
- **手機各只有一支**：Pixel 7a 跑了一次，iPhone 11 同一天跑了三次；沒有其他機型，也沒有隔天重跑。
- **這一版沒有在 Windows 上編譯或執行**（上一版的 Windows 紀錄不含這個功能）；Android armeabi-v7a 只編譯。
- **第 7 節的兩個發現原因都沒有確認。**
- **gate 腳本的失敗路徑**裡，實機上走過的只有「第一次啟動沒有結果、重啟後以 exit 3 結束」（7.2）；手機鎖住、沒有 profile、Mac 沒人登入這些只用假工具驗過。
- **結果沒有機器可讀的總判定**：gate 的結果要逐行讀（`Native~/Measurements/scripts/unity/README.md` 列了哪些值代表失敗）。
- **Unity 版本、bundle 種類、不可信輸入的驗證範圍**的限制在 6.5。
- **原始碼與第三方檔案裡的註解**（`Native~/ThirdParty/stb_vorbis.c`、`Native~/ThirdParty/NOTICE.md`、gate 腳本的註解）還留著一些較早四捨五入的數字或次數（例如 `gate_ios.sh` 的註解寫 9 次裡 2 次），沒有改，因為改它們會動到被量測的檔案；附錄 C 逐一對照，以這份文件為準。另外有四處原始碼註解說平台解碼器的數字在「平台相容性」（`Native~/Include/unaudio.h`、`Native~/Source/Decode/SourceDecoder.h`、`Native~/Source/Platform/Android/MediaCodecDecoder.cpp`、`Runtime/Scripts/UNAudioTypes.cs`）：那一節現在只剩一個指到這份文件 6.3 的連結，註解沒有改。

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
  `e6f9a32`, whose library sources are those of `1462fd4`.

The commits after `1462fd4` change documentation, these logs and the measurement scripts;
`git diff 1462fd4 HEAD -- Native~/Source Native~/ThirdParty Native~/Tests Native~/Tools Runtime Tests`
is empty, and `git diff --stat 1462fd4 HEAD -- Native~/Measurements/scripts` shows seven files:
`gate_ios.sh`, `gate_ios_find.py`, `gate_selftest.sh`, comments in `gate_android.sh`,
`unity/README.md`, `switch_stress.cpp` and `switch_stress.sh`. Nothing that is compiled into
the library or a player changed.

Four logs are device measurements: one run of the device gate player on a Pixel 7a and three
on an iPhone 11. Everything else is a Linux desktop (x86-64, and 32-bit x86 code for one check), a
Mac mini (M1) and Waydroid (an Android 13 x86_64 container on the same desktop). On the phones
only that player ran: no unit test, no benchmark tool, no fuzzing. Nothing was run on Windows
or on 32-bit ARM. The other Unity players that were run are Linux Standalone players.

| Log | What it is | Produced by |
|---|---|---|
| `linux/tests_release.log`, `tests_asan_ubsan.log`, `tests_tsan.log` | whole gtest output, 129 tests each; the sanitizer flags are in each header (UBSan with `float-cast-overflow` added) | `scripts/run_tests.sh` |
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
| `linux/switch_stress.txt`, `macos_m1/switch_stress.txt` | changing the played clip quickly (four patterns, four intervals, Decode and Stream) and seeking into what is not decoded yet, on the Null device, as Release, ASan + UBSan and TSan builds; four 120 s Vorbis inputs whose SHA-256 are in the header. Times are reported, not judged; what is judged is in the header of `scripts/switch_stress.cpp` | `scripts/switch_stress.sh` |
| `linux/fuzz_setup_mode_check.txt` | the same two modes run on the code before this round's fixes (`be607ee`): what each can find in a setup header | `scripts/fuzz_setup_mode_check.sh` |

The Unity bundles, Unity's reference decodes and the production project's bundles are not in
the repository; `scripts/unity/README.md` says how the first two are built. The test fixtures
under `Native~/Tests/fixtures` are the small set; the LZMA ones are rebuilt by
`Native~/Tools/gen_hostile_bundle_fixtures.py` and eight of the Ogg ones by
`Native~/Tools/gen_ogg_setup_fixtures.py`.

## 附錄 B：數字對到 log 的哪一部分

| Figure | Log |
|---|---|
| 129 gtests on Linux (Release, ASan + UBSan, TSan), macOS M1 (Release, ASan + UBSan), Waydroid | the six `tests_*.log`: `[  PASSED  ] 129 tests.` |
| 44 exported `una_*` symbols, 0 others | `linux/symbols.txt`, `android_build/symbols.txt`, `macos_m1/ios_build.log`, `linux/pipewire_regression.log` |
| EditMode 37/37 | `linux/editmode.txt`, first line after the header |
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
| the three iPhone 11 runs of §7.1 (whole-clip decode medians, Unity's own load) | `iphone11/gate.txt`, `gate_2_second_start.txt`, `gate_3.txt`: lines 51 to 55 (`loaded_ms` of `clip=song_vorbis_dol mode=Decode`), the `song_mp3` and `song_pcm` `mode=Decode` lines, line 82 (`way=unity_audioclip`) |
| changing the played clip quickly: 216 scenario lines, all `verdict=pass`, no starved frame in the 192 switching lines (48 of them, the fades, are where one could occur); first-mix times, live clips and clip memory of §4.2; silence after a seek of §4.3 | `linux/switch_stress.txt`, `macos_m1/switch_stress.txt`: the `scenario=` lines (`first_mix_ms_median`, `first_mix_ms_max`, `peak_live_clips`, `peak_clip_mb`, `silence_ms_after_seek`, `decoder_reached_target_ms`, `voice_ended_ms`), the tables use the lines after `# build=release` unless they say TSan |

## 附錄 C：不在任何 log 裡的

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
  download, a stretch that includes starting the UNAudio engine. Which line it stopped at is
  not known. A system dialog over the app and a hang in the engine's start are both possible;
  neither was ruled out. Started again, the app ran all three times. The display was on and the
  phone not locked each time it was looked at. `gate_ios.sh` still starts the app once more
  when this happens, to bring back the figures of the build, and ends such a run with exit
  status 3 (never 0, never `ok:`): a result with `started_once_more=yes` is one more
  occurrence of this, not a pass.
- Why the whole-song decode in the background takes longer on the iPhone 11 than Unity's own
  (822 ms against 292 ms in the log): decoder threads are given `QOS_CLASS_UTILITY` on Apple
  platforms (`Native~/Source/Core/Platform.cpp`), which was read in the code and not varied
  on the phone.
- The Ogg fuzz rounds run before this commit, and the two faults the generator found on the
  way to it (described at the end of `linux/fuzz.txt`).
- Figures in the documentation that are older than this directory (the output latency and
  mixer measurements, the device results of earlier versions).
