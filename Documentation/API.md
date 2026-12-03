# API 參考

命名空間 `UNAudio`。執行緒規則如下，事件與 `Task` 完成一律在主執行緒發生：

- **只能在主執行緒呼叫：** 初始化、`Shutdown`、所有 `UNAudioClip.Load*`。違反時丟 `InvalidOperationException`。
- **任何執行緒都可以呼叫：** voice 控制、時間查詢、混音控制。

## UNAudioEngine（static）

| 成員 | 說明 |
|---|---|
| `UNAudioConfig DefaultConfig` | 懶初始化使用的設定 |
| `UNAudioResult Initialize(UNAudioConfig)` | 明確初始化；預設裝置失敗時退回 Null device（`Device.Backend == Null`，不會出聲） |
| `void EnsureInitialized()` | 需要時以 `DefaultConfig` 初始化，失敗丟 `UNAudioException`；失敗後不再自動重試，直到明確呼叫 `Initialize` |
| `void Shutdown()` | 停止所有聲音、釋放所有 clip、關閉裝置；master / bus 音量保留到下一次初始化 |
| `bool SuspendWhenPaused` | 預設 true：`OnApplicationPause` 時暫停輸出串流 |
| `SetSuspended(bool)`、`bool IsSuspended` | 手動暫停 / 恢復輸出串流；暫停期間 dsp 時間軸凍結，已排程的 frame 仍然有效 |
| `bool IsInitialized` / `int Session` | `Session` 每次初始化遞增，舊 session 的 handle 全部失效 |
| `UNAudioDeviceInfo Device` | 取樣率、聲道、period、延遲、backend（`Wasapi` / `CoreAudio` / `AAudio` / `OpenSLES` / `Alsa` / `PipeWire` / `Null` / `Manual`） |
| `void Update()` | 每幀自動執行（PlayerLoop `EarlyUpdate`）；PlayerLoop 不跑時才需要自己呼叫 |
| `float MasterVolume`、`SetMasterVolume(v, ramp)` | |
| `SetBusVolume(bus, v, ramp)`、`SetBusPaused(bus, paused, atDsp)` | 16 條 bus |
| `StopAll(fade)` | |
| `UNAudioStats GetStats()` | callbacks、starved / `DeviceXRuns`（後端裝置 xrun 計數）/ dropped / late、active voices、CPU load、peak、clip 記憶體 |
| `Render(float[] buffer, int frames)` | 只用於 `Manual` 裝置 |
| 事件 `VoiceStarted / VoiceEnded / VoiceLooped(voice, dspFrame)`、`VoiceStarved(voice, frames)`、`DeviceChanged(sampleRate)`、`DeviceLost`、`ShutdownCompleted` | `DeviceLost` 在輸出裝置意外斷線時觸發（例如 PipeWire daemon 重啟或 ALSA 裝置遺失），背景自動重連或退回成功後會再觸發 `DeviceChanged` |
| 事件 `VoiceError(voice, UNAudioResult)` | 串流 voice 解碼失敗（開檔失敗 `UnsupportedFormat`；seek 失敗或資料中段損毀 `DecodeError`；記憶體不足 `OutOfMemory`）；已解出的資料播完後發出，之後一定接著同一個 dsp frame 的 `VoiceEnded` |

## UNAudioConfig

`deviceType`（Default / Null / Manual）、`sampleRate`、`bufferFrames`、`exclusive`、`maxVoices`、`maxClips`、`decodeThreads`、`autoStreamBytes`。0 代表交給引擎決定。

`autoStreamBytes` 只影響 `UNAudioLoadMode.Auto`：解碼後的 PCM 超過這個位元組數的壓縮 clip 會改用 Stream。0 是 4 MiB（48 kHz 立體聲 16-bit 約 22 秒）。

`decoder`（`UNAudioDecoder`）決定 Decode 模式整首解碼時用哪個解碼器：`Auto`（預設）與 `Software` 都是內建解碼器，每個平台輸出相同的 sample；`Platform` 在作業系統有對應解碼器時改用它（iOS / macOS 的 AudioToolbox 解 MP3、Android 的 MediaCodec 解 Vorbis 與 MP3），其餘格式仍是內建。Stream 模式一律用內建解碼器。`Auto` 為什麼是內建，見 [AssetBundle 裡的 AudioClip：權威報告](AssetBundleAudioClips.md) 6.3 的實測。

## UNAudioClip（class, IDisposable）

| 成員 | 說明 |
|---|---|
| `static Load(TextAsset, UNAudioLoadOptions)` | 用 `GetData<byte>()` 的原生指標，無 managed 複製 |
| `static Load(NativeArray<byte>, options, name)` | |
| `static Load(byte[], options, name)` | borrow 時會 pin 住陣列直到 native 用完 |
| `static Load(ReadOnlySpan<byte>, options, name)` | 一律複製 |
| `static LoadFile(string path, options)` | native worker 讀檔（UTF-8 路徑） |
| `static bool TryProbe(ReadOnlySpan<byte>, out UNAudioClipInfo)` | 不需要引擎，同步讀取格式資訊 |
| `State`、`IsReady`、`IsLoaded`、`IsFailed`、`IsSourceReleased`、`IsDisposed` | `Dispose` 之後 `State` 就是 `Invalid`（即使還有 voice 在播它） |
| `Info`、`Channels`、`SampleRate`、`Frames`、`Length` | `SampleRate` 是儲存的取樣率（預設等於裝置取樣率） |
| `Task<UNAudioClip> WhenReady / WhenLoaded` | 失敗時 fault 成 `UNAudioException` |
| `IEnumerator WaitUntilReady() / WaitUntilLoaded()` | coroutine 用 |
| `int Priority { set; }` | |
| `UNAudioVoice Play()`、`Play(in UNAudioPlayParams)`、`PlayScheduled(long dspFrame)` | clip 未 READY 時丟 `UNAudioException(NotReady)` |
| `bool TryPlay(in UNAudioPlayParams, out UNAudioVoice)` | 不丟例外的版本 |
| 事件 `Ready / Loaded / Failed` | |
| `Dispose()` | 播放中的 voice 播完才真正釋放 |

## UNAudioLoadOptions

| 欄位 | 預設 | 說明 |
|---|---|---|
| `mode` | `Decode` | `Decode` 整段解碼；`Stream` 邊播邊解；`Auto` 由引擎讀到檔頭後二選一：解碼後的 PCM 超過 `UNAudioConfig.autoStreamBytes`、而且至少是壓縮資料的兩倍大時用 Stream，其餘用 Decode。選了哪一個看 `clip.Info.Mode`（clip Ready 之後）。怎麼選、量到什麼見 [權威報告](AssetBundleAudioClips.md) 3.5 |
| `sampleFormat` | `Int16` | 整段解碼時的 PCM 格式（`Decode`，或 `Auto` 選了 Decode） |
| `borrow` | false | 零複製，記憶體要活到 `IsSourceReleased` |
| `keepSourceRate` | false | 保留原始取樣率，mixer 即時重取樣 |
| `priority` | 0 | 數字大的先解碼 |

`UNAudioLoadOptions.Default`、`UNAudioLoadOptions.Streaming`、`UNAudioLoadOptions.Auto`。

## UNAudioPlayParams（struct）

`volume`、`pan`（−1..1）、`pitch`（速率倍數）、`loop`、`bus`（0..15）、`startPaused`、`catchUp`、`fadeInSeconds`、`startDspFrame`（0 = 立刻）、`startFrame`、`loopStart`、`loopEnd`（0 = clip 結尾）。

從 `UNAudioPlayParams.Default` 或 `UNAudioPlayParams.At(dspFrame)` 開始改。**`default` / `new UNAudioPlayParams()` 的 volume 是 0**，會播出無聲的 voice。

## UNAudioVoice（readonly struct）

輕量 handle，可以隨意複製。voice 結束後，或屬於舊的引擎 session（`Session` 欄位）時，所有控制都是無害的 no-op。

| 成員 | 說明 |
|---|---|
| `State`、`IsValid`、`IsAlive`、`IsPlaying` | voice 被回收後狀態是 `Invalid` |
| `UNAudioResult Error` | voice 因錯誤提前結束時的原因，否則 `Ok`。在 `VoiceError` 事件分派時記錄（主執行緒），保留到引擎 `Shutdown` |
| `double Time`、`double Frame` | 此刻被聽到的 clip 時間 / frame |
| `UNAudioVoiceTiming GetTiming(long hostNs = 0)` | 指定 host 時間的完整時間資訊 |
| `Stop(fade, atDsp)`、`Pause(atDsp)`、`Resume(atDsp)` | |
| `Seek(seconds, atDsp)`、`SeekFrame(frame, atDsp)` | |
| `SetVolume(v, ramp, atDsp)`、`SetPan(p, atDsp)`、`SetPitch(p, atDsp)`、`SetLoop(loop, start, end)` | |

`UNAudioVoiceTiming`：`State`、`AudibleFrame`、`AudibleSeconds`（排程前為負）、`MixFrame`、`StartDspFrame`、`HostNs`、`Rate`（暫停時 0）、`StoredRate`。

## UNAudioClock（static）

| 成員 | 說明 |
|---|---|
| `long HostTimeNs` | 單調 host 時鐘（QPC / mach_absolute_time / CLOCK_MONOTONIC） |
| `int SampleRate` | |
| `long MixFrame` | mixer 下一個要產生的 dsp frame |
| `double AudibleFrame`、`AudibleTime` | 此刻被聽到的 dsp frame / 秒 |
| `double OutputLatency` | mix head − audible，秒 |
| `double MeasuredSampleRate` | DLL 量到的實際裝置速率 |
| `long Discontinuities` | `Initialize` 之後時鐘重新對齊的次數：callback 的時間和預測差超過 max(8 ms, 3 個 period) 就算一次，例如輸出 underrun、平台回報的延遲跳動。裝置變更後的重開（拔耳機、斷線重連）會讓時鐘重新開始、不計數，累計值保留。`SetSuspended` 之後的每次恢復（預設在 `OnApplicationPause`）通常加 1，所以要算的是「恢復到下一次暫停之間」增加多少；啟動後最初幾秒也常多一兩次（延遲還在收斂）。Android 沒有 AAudio（API 27 以下）、Oboe 改用 OpenSL ES 時，`DeviceXRuns` 永遠是 0，只能靠這個值看出輸出斷掉 |
| `FrameHostNs`、`FrameAudibleFrame`、`FrameAudibleTime`、`FrameMixFrame` | 本幀開始時的快照 |
| `double AudibleFrameAt(long hostNs)`、`long HostNsOfFrame(double dspFrame)` | 兩個時間軸互換 |
| `long EarliestScheduleFrame(double safety = 0.005)` | 不會遲到的最早排程 frame |
| `long DspFrameHeardIn(double seconds)` | 要在 x 秒後被聽到該排在哪個 frame |
| `SecondsToFrames`、`FramesToSeconds` | |
| `RealtimeToHostNs(double)`、`HostNsToRealtime(long)` | 與 `Time.realtimeSinceStartupAsDouble` 互換 |

## UNAudioAsset（ScriptableObject）

由 importer 產生。`Data`（原始檔案的 TextAsset）、`LoadOptions`、`Channels`、`SampleRate`、`Frames`、`Length`、`Format`；`Load(options)` 建立獨立 clip；`Clip` 共用 clip；`IsClipLoaded`；`LoadAsync()`；`Play()`；`Unload()`。

`PreloadAudioData`（importer 的 **Preload Audio Data** 選項，預設關閉）對應 AudioClip 的同名設定：資產在執行中的遊戲裡被載入（場景參照、Resources、AssetBundle）後的下一幀，共用的 `Clip` 就開始 native 解碼，而不是等到第一次使用。preload **不會自己初始化引擎**（否則會搶在你的 `Initialize(config)` 之前用 `DefaultConfig` 初始化），所以它從引擎初始化後的第一幀開始，每次重新初始化後也會重跑。想在載入畫面就開始解碼，就在啟動流程呼叫 `UNAudioEngine.Initialize(config)` 或 `EnsureInitialized()`。資產卸載時 clip 一起釋放。

## UNAudioBundle（class, IDisposable）

由 native 直接讀的 AssetBundle 檔：Unity 不必開這個 bundle。裡面的 AudioClip 不論匯入設定都能載入。

| 成員 | 說明 |
|---|---|
| `static UNAudioBundle Open(path, offset = 0, length = 0)` | 開檔並讀目錄與物件表（不讀音訊）。`offset` / `length` 指向包在大檔案裡的 bundle；Android 的 `jar:file://…apk!/assets/…`（StreamingAssets）在 APK 以不壓縮方式存放時可以原地開啟；Unity 的建置只對 `.bundle`、`.unity3d`、`.resource`、`.ress`、`.obb`、`.unityexp` 這幾種副檔名不壓縮，其他檔名會被壓縮，開啟時丟 `IOError` |
| `static UNAudioBundle Open(NativeArray<byte>)` / `Open(byte[])` | 記憶體中的 bundle（會複製一份） |
| `int ClipCount`、`UNAudioBundleClipInfo GetClipInfo(index)` | bundle 裡的 AudioClip：名稱、資產路徑、聲道、取樣率、長度、Unity 的壓縮格式與 Load Type、壓縮資料大小 |
| `int FindClip(name)`、`bool Contains(name)` | 和 `AssetBundle.LoadAsset` 一樣接受資產路徑、檔名（有無副檔名）或 clip 名稱，不分大小寫；找不到回 -1 |
| `UNAudioClip LoadClip(name 或 index, options)` | 立刻返回；讀檔、解壓 bundle 區塊、解碼都在 native worker |
| `Task<UNAudioClip> LoadClipAsync(name, options)` | 等到 clip 可以播放 |
| `Dispose()` | 關檔。載入中的 clip 會讀完；已載入的 clip 不受影響。引擎 `Shutdown` 也會關閉所有 bundle |

支援未壓縮、LZ4、LZMA 的 UnityFS bundle（格式 6–8），有沒有 type tree 都可以；只接受 serialized file 格式 22，其他版本回 `UnsupportedFormat`。**實際讀過的**是 Unity 6000.3.21f1 打的測試 bundle，以及一個上線專案 Unity 6000.0.47f1–6000.0.60f1 的 Android／iOS bundle（只在 Linux 上驗證）；其他 Unity 版本沒有驗證。不支援加密的 bundle。

bundle 被當成不可信的輸入，有兩個會讓合法檔案失敗的上限：

- **解壓預算**：每次 `Open`、每次載入一個 clip 最多解壓 `max(2 MB, 16 × bundle 檔案大小)`（上限 4 GB）。LZMA 的 bundle 要解到 clip 為止，排在它前面的資料都算。超過時 `Open` 丟 `UNAudioException(UnsupportedFormat)`，載入中的 clip 以 `UnsupportedFormat` 失敗。只有壓縮率超過 16:1 的 bundle 會碰到（例如幾乎全是數位靜音的 PCM clip）。
- **單一 clip 的壓縮資料上限 512 MB**（超過以 `OutOfMemory` 失敗）。

各項限制與實測的最壞情況見 [AssetBundle 裡的 AudioClip：權威報告](AssetBundleAudioClips.md)（6.5 與 5.4）。Decode 與 Stream 怎麼選、seek 與快速切換時的行為見同一份報告的第 3、4 節。

## UNAudioAssetBundles（static）

| 成員 | 說明 |
|---|---|
| `Task<UNAudioClip> LoadClipAsync(AssetBundle, name, options)` | 非同步載入並等到 clip 可以播放。資產是 **AudioClip** 時走 native 路徑：用 `AsyncReadManager` 把 bundle 的物件表與該 clip 的壓縮資料讀進 native buffer，引擎原地讀取，Unity 不建立 AudioClip；資產是 UNAudioAsset 或 TextAsset 時和以前一樣 |
| `UNAudioClip LoadClip(...)` | 同步版本：壓縮資料在呼叫中讀完（和 `AssetBundle.LoadAsset` 一樣會佔住主執行緒，大檔請用 Async），解碼在背景 |
| `string GetNativeReadError(AssetBundle)` | `CanReadNatively` 為 false 的原因（內部檔名不是 `CAB-<MD4>`、serialized file 太大、native 讀取器拒絕以及它的格式版本）；讀得了時回 null。對這種 bundle 要求載入 AudioClip 時，`LoadClip` / `LoadClipAsync` 會在 Unity 載入那個 clip **之前**丟出帶同樣說明的 `UNAudioException(UnsupportedFormat)`；UNAudioAsset 與 TextAsset 資產不受影響 |
| `UNAudioBundleClipInfo[] GetAudioClips(AssetBundle)`、`bool CanReadNatively(AssetBundle)` | native 讀到的 AudioClip 清單；bundle 的內部檔名不是 `CAB-<bundle 名稱的 MD4>`（`BuildPipeline.BuildAssetBundles` 的規則）或格式不支援時為 false，此時 AudioClip 資產無法由這個類別載入 |
| `Task<UNAudioAsset[]> PreloadAsync(AssetBundle)` | 載入 bundle 裡所有 UNAudioAsset 並啟動它們的共用 clip，全部可以播放時完成；之後 `asset.Play()` 直接使用。某個 clip 失敗時 task fault，其他的仍保持載入 |

## UNAudioPlayer（MonoBehaviour）

場景裡擺放用的簡單元件：asset、play on enable、loop、volume、pan、pitch、bus、停用時淡出。clip 載入失敗或串流解碼失敗時記錄錯誤、設定 `LastError` 並觸發 `Error(player, UNAudioResult)` 事件。

## Editor

- `UNAudioImporter`：`.ogg` / `.wav` / `.mp3` / `.flac` 的 importer override。
- `UNAudioImporterUtility.UseUNAudio(path)` / `UseAudioClip(path)`，以及 **Assets ▸ UNAudio** 選單。
- UNAudioAsset inspector：格式資訊、解碼後大小估計、試聽。

## 原生 C API

`Native~/Include/unaudio.h`，前綴 `una_`，`UNA_API_VERSION 4`（v3 新增 `una_stats.device_xruns` 與 `UNA_EVENT_DEVICE_LOST = 21`；v4 新增 `una_bundle_open_file` / `una_bundle_open_memory` / `una_bundle_close` / `una_bundle_clip_count` / `una_bundle_get_clip_info` / `una_bundle_get_clip_name` / `una_bundle_find_clip` / `una_clip_load_bundle` 與 `una_config.decoder`，`una_clip_load_memory` 與 `una_probe` 也接受 FSB5）。所有輸入設定 struct（`una_config`、`una_clip_params`、`una_play_params`）皆有 `struct_size` 欄位做 ABI 檢查；輸出查詢 struct（如 `una_stats`、`una_device_info`）不含 `struct_size`，跨版本整合請以 `una_get_api_version()` 比對 `UNA_API_VERSION`（C# 層於初始化時強制檢查版本相符）。Linux 與 Android 透過 linker version script（`Native~/Source/Engine/unaudio.map`）嚴格只匯出 44 個 `una_*` 動態符號。C# 層是它的薄包裝，其他引擎或工具也可以直接使用。

帶時間的命令超過 8192 筆待執行時，API 回 `UNA_E_QUEUE_FULL`，不會被提早套用。串流 clip 搭配 `UNA_CLIP_FLAG_BORROW` 時，借用的記憶體要保留到 `UNA_EVENT_CLIP_FREED`。

串流 voice 的 decoder 打不開、seek 失敗，或解碼器在 clip 載入時算出的長度之前就解不出資料（資料損毀、借用的記憶體在載入後被改動）時，先發 `UNA_EVENT_VOICE_ERROR`（`value` 是 `una_result`：`UNA_E_FORMAT`、`UNA_E_DECODE`、`UNA_E_OUT_OF_MEMORY`），再在同一個 dsp frame 發 `UNA_EVENT_VOICE_ENDED`。失敗前已經解出的資料會先播完，結束點就在最後一個解出的 frame 之後，不會出現 `STARVED`，也不會有沒發生的 `LOOPED`。

載入前就被截斷的檔案不會觸發這個事件：clip 載入時就失敗，或者長度變短、照常播完。要偵測下載不完整，請比對檔案大小或雜湊。能不能偵測到損毀，取決於格式（主要行為由 `test_stream_errors.cpp` 的截斷與損毀測試鎖定）：

| 格式 | 載入前就截斷的檔案 | 中段損毀（clip 仍能載入時） |
|---|---|---|
| Vorbis | 截斷得多時載入失敗（`UnsupportedFormat`）；否則長度變短，不算錯誤 | 損毀大到 page 解不開時，在那裡停止並回報 `DecodeError`，之前可能先播出一小段靜音。stb_vorbis 不檢查 page CRC，小範圍損毀會解出失真的聲音而不回報；損毀落在 page header 時，載入時算出的長度可能變短 |
| FLAC | STREAMINFO 有長度時載入失敗（`UnsupportedFormat`，載入時會試解最後一個 frame）；沒有長度時長度變短，不算錯誤 | CRC 不符的 frame 被 dr_flac 跳過，之後的聲音提早，到結尾才因為長度不足回報 `DecodeError`；損毀在檔頭附近時可能一開播就回報 |
| MP3 | 長度取自實際存在的完整 frame，不算錯誤 | 不回報。frame header 損毀時，那個 frame 在載入時就被略過（長度變短）；資料區損毀時照樣解出，聲音可能失真 |
| WAV | 長度取自實際的資料大小，不算錯誤 | 無法偵測（PCM 沒有檢查碼） |

Vorbis 檔的第一個 page 的 granule 不是 0 時（例如從直播串流剪下來的檔案），宣告長度會比實際能解出的長，串流 voice 會在播完後回報 `DecodeError`。Decode 模式的 clip 遇到資料不足會補靜音，clip 仍然是 `Loaded`。
