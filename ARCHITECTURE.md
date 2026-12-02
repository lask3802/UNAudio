# UNAudio 架構（v2）

這份文件說明 2.0 重寫後的設計：每個機制先講它要防止什麼問題，再講怎麼做，最後講它沒有涵蓋的部分。

## 1. 分層

```
Unity C#  (Runtime/Scripts)
  UNAudioEngine / UNAudioClock / UNAudioClip / UNAudioVoice / UNAudioAsset
        │  P/Invoke（blittable struct，C ABI，Native~/Include/unaudio.h）
        ▼
Native engine (Native~/Source/Engine)
  控制端：Engine.cpp      ← 任何非 audio 執行緒，持 mutex
  音訊端：Mixer.cpp       ← 只在 device callback 上執行，不鎖、不配置、不解碼
  服務：Services.cpp      ← DecodeService（worker pool）、StreamService（串流補資料）
  時鐘：Clock.cpp         ← DLL 平滑 + seqlock 發佈
        │
Decode (Native~/Source/Decode)   stb_vorbis、dr_mp3、dr_flac、WAV、polyphase 重取樣、downmix
Platform (Native~/Source/Platform) WASAPI / CoreAudio / Oboe / PipeWire + ALSA / Null / Manual
```

原始碼放在 `Native~/`，因為 Unity 會匯入套件裡所有資料夾，`.cpp` 會被當成 IL2CPP 外掛原始碼帶進 player build；結尾的 `~` 讓 Unity 完全忽略它。

## 2. 資料模型：Clip 與 Voice 分離

舊設計把「音檔」和「播放中的聲音」綁在一起，同一個音效疊播就得複製資料。v2 把它們拆開：

- **Clip**：解碼後的 PCM（或串流模式下的壓縮資料）。一個 clip 可以同時被任意數量的 voice 播放。
- **Voice**：一次播放，帶自己的位置、音量、pan、pitch、loop、bus。

兩者都用 32-bit handle `(slot + 1) | (generation << 16)`，0 永遠無效。slot 重複使用時 generation 會遞增，所以過期的 handle 會被拒絕（`UNA_E_INVALID_HANDLE`），而不是誤操作到別的聲音。

## 3. 執行緒模型

要防止的問題：audio callback 只有幾毫秒，任何鎖競爭、記憶體配置或解碼都可能讓它超時，造成爆音。

| 執行緒 | 做什麼 | 不做什麼 |
|---|---|---|
| Audio（device callback） | 取命令、混音、發事件、發佈時鐘 | 上鎖、malloc/free、解碼、系統呼叫（除了喚醒 semaphore） |
| 控制端（C# 主執行緒或任何執行緒） | 驗證參數、配置 voice/stream、推命令、回收 | 等 audio thread |
| DecodeService（1–2 個 worker） | 依 priority 解碼 clip，分段發佈進度 | 碰 voice 狀態 |
| StreamService（1 個） | 為每個串流 voice 預先解碼到 block ring | 碰 mixer 狀態 |

控制端到 audio 端走 `MpscQueue<Cmd>`（producer 端有 mutex，consumer 端 lock-free）；audio 端到控制端的事件走 `SpscQueue<una_event>`。佇列容量 8192，滿了就丟棄並計入 `dropped_commands`，不會阻塞。

Audio thread 每個 callback 都設定 flush-to-zero（SSE FTZ/DAZ、ARM FZ），避免 denormal 讓濾波運算變慢幾十倍。

## 4. 樣本精準排程

要防止的問題：如果命令只在 callback 邊界生效，時間精度就等於 buffer 長度（例如 10 ms），而且會隨裝置設定改變。

做法：每個命令帶一個 dsp frame。audio thread 把有時間的命令放進 min-heap（依 dsp、再依序號排序），處理一個 block 時，在下一個事件的位置把 block 切成子區段，事件剛好套用在指定的那個樣本上。`Play` 收到後立刻建立 voice（狀態 Scheduled），真正的開始是 heap 裡的一個內部 Start 事件。

- 已經過去的時間：命令在最早的可能位置套用，計入 `late_commands`。加上 `UNA_PLAY_CATCH_UP` 時會跳過錯過的 frame，讓 voice 仍然對齊原本的時間軸；loop 中的 voice 會在 loop 區段內取模，落在「準時開始的話現在該在的位置」。
- Heap 容量 8192。帶時間的命令在控制端推送時就先預約一個 heap 位置，audio thread 套用後才歸還；預約滿了，API 直接回 `UNA_E_QUEUE_FULL`。這樣 heap 不會在 audio thread 上溢出，也就不會出現「API 回 OK，命令卻被提早套用」的情況。目標 voice 先結束的話，它的未來命令仍佔著位置，到期時才被丟棄並歸還。
- 暫停中（voice 或所在 bus）的 voice 收到帶 fade 的 Stop 會立即結束：沒有在前進的樣本可以淡出，等待只會讓 voice 永遠停在 fading 狀態。
- Ramp（淡入淡出、音量、pan、bus）會在 ramp 結束點切 chunk，所以斜率在整個長度上是精確線性的；master ramp 逐樣本計算。

測試（`test_engine.cpp`）用「每個樣本編碼自己的索引」的 ramp 訊號，驗證開始、結束、loop、pause、seek 落在確切的 frame，而且在 64 到 2048 的各種 block 大小下結果相同。

### SIMD

要防止的問題：混音成本隨 voice 數線性成長，而編譯器不會自動向量化這幾個迴圈：交錯的立體聲寫入、逐 frame 不同位置的 cubic 內插，以及 FIR 的浮點累加（沒有 fast-math 時不允許重排加法順序）。

做法：`Core/Simd.h` 在 x86/x64 選 SSE2（x64 的基本指令集，不需要執行期偵測），在 ARM 選 NEON（AArch64 一定有，NDK 對 armeabi-v7a 預設開啟）。`Engine/MixKernels.cpp` 把五個熱迴圈寫成 4-lane 版本：

- 1:1 mono / stereo：一次 4 frame；gain ramp 用 `l0 + dl × i` 逐 lane 算，和純量版同一個式子。
- Cubic 內插：位置不規則，所以 4 個 tap 用純量讀進來，多項式用 SIMD 算；stereo 版一個向量放兩個 frame 的 L/R。內插權重取 32.32 位置的 24 位小數，轉成 float 是精確的，所以純量和 SIMD 用的是同一個權重。
- int16 → float、master（gain、clip、peak）。
- 解碼端 resampler 的內積（`simd::Dot`），兩組累加器。

每個 kernel 在 `mix::scalar` 裡都有純量參考版，`test_simd.cpp` 用各種長度（含 0、奇數、非 4 倍數）和中途結束的 ramp 比對兩者；`-DUNAUDIO_SIMD=OFF` 會整個退回純量版，同一套測試也要通過。x64 上 64 voices 的實測：1:1 快 1.6–1.9 倍，cubic 與即時重取樣快約 2 倍，解碼時的重取樣快約 1.6–1.8 倍；256 voices 的立體聲 1:1 受記憶體頻寬限制，只快 1.2 倍。數字見 [效能與延遲](Documentation/PerformanceGuide.md)。

沒有涵蓋：沒有 AVX 路徑（要執行期偵測，而目前的瓶頸已經不在算術）；cubic 的 tap 讀取仍是純量。ARM 上編譯器可能把純量式子合併成 FMA，兩條路徑在最後一個 bit 可能不同，所以比對測試留了 2e-6 的容差。

## 5. 時鐘：「現在喇叭在播哪一個樣本」

要防止的問題：mixer 寫到哪裡（mix head）不等於玩家聽到哪裡，中間隔著整個輸出延遲；而 callback 的時間點有排程抖動，直接拿來用，時間會一格一格跳。

做法：

1. 每個 callback，backend 回報這個 buffer 第一個 frame 的 **presentNs**：它在 host 時鐘上被聽到的時刻。WASAPI 用 `IAudioClock::GetPosition` 的 QPC 位置加上 padding；CoreAudio 用 `mHostTime` 加上裝置與 stream latency（並以 `mSampleTime` 斷點統計 `device_xruns`）；AAudio 用 `getTimestamp`（在獨立執行緒輪詢，因為它在 callback 內會上鎖，並輪詢 `getXRunCount()` 統計 `device_xruns`，串流重開前會將舊串流計數併入累積值避免回退）；Linux 優先用 PipeWire（透過 `dlopen("libpipewire-0.3.so.0")` 動態載入，無執行期硬相依；全程序共用一個 `pw_thread_loop`／`pw_context`，以 `pw_stream_get_time_n` 的 graph 剩餘時間加 stream delay 計算 presentNs，並以 `pw_time.ticks` 斷點與回呼超時統計 `device_xruns`），系統未提供 PipeWire 或設定 `UNAUDIO_LINUX_BACKEND=alsa` 時自動退回 ALSA（以 `snd_pcm_delay` 計算，並統計 `EPIPE` 與超過 `2 × max(buffer, 2 × period)` 的 wall-clock 停頓 xrun，以捕捉 `pipewire-alsa` 等虛擬插件上的長停頓；1×–2× buffer 之間的短停頓不計以避免誤報）。當 PipeWire 串流或核心發生意外斷線（`pw_core_events.error` 或 `ERROR`/`UNCONNECTED`）時——不論正在播放或處於 `una_set_suspended(1)` 暫停期間——`LinuxDevice` 會拆掉失效串流、發出 `UNA_EVENT_DEVICE_LOST`（暫停期間發生的斷線於恢復時觸發並自動重開）、嘗試重連 PipeWire（3 次後自動退回 ALSA），恢復後先發 `OnDeviceChanged` 再重新啟動串流；若因斷線退回 ALSA，背景會每 5 秒探測一次 PipeWire，daemon 恢復後自動切回低延遲 PipeWire 並發出 `OnDeviceChanged`。註：ALSA 路徑的 `Reconnect()` 僅在裝置遺失的異常重連時於 render thread 呼叫 `OnDeviceLost`，穩態音訊 callback 路徑仍全程無鎖無配置。
2. `Clock` 用二階 delay-locked loop（Adriaensen）平滑這些 (frame, presentNs) 對：settling 期間頻寬 2 Hz，之後 0.4 Hz。誤差超過 `max(8 ms, 3 個 period)` 就重新錨定並計為 discontinuity（xrun、裝置重啟）。period 取「這次 callback 的 frame 數」與「名目 period」中較大的一個，因為 legacy AAudio 啟動後會先送幾個只有 2 frames 的 callback，它們的時間戳抖動和完整 callback 一樣大，只用 callback 大小算容差，會把正常抖動誤判成 discontinuity。DLL 同時量出裝置時鐘相對 host 時鐘的實際速率，追得上 ±300 ppm 的漂移。
3. 結果（anchor frame、anchor ns、ns/frame）用 seqlock 發佈，任何執行緒都能無鎖讀取。`AudibleNow` 在同一個 epoch 內單調，而且不會超過 mix head。

每個 voice 另外記錄最近 16 段線性時間軸 `source = src0 + (dsp − dsp0) × rate`：開始、pause（rate 0）、pitch 改變、seek、loop 折返都會新增一段。查詢 voice 時間就是「把 audible dsp frame 代入對應的那一段」，所以排程中的 voice 回報負時間，暫停時停住，loop 時正確折返。

沒有涵蓋：backend 回報的延遲本身若不準（例如藍牙耳機的編碼延遲沒被系統計入），DLL 只能平滑、不能修正，這要靠遊戲內的使用者校準。

## 6. 解碼與記憶體

- **格式**：依內容判斷，不看副檔名。
  - **Ogg Vorbis**：stb_vorbis v1.22，已修正 residue type 2 在超過 2 聲道時被截斷的錯誤。
  - **WAV**：PCM 8/16/24/32、float 32/64、EXTENSIBLE。
  - **MP3**：MPEG-1/2/2.5 Layer III，dr_mp3。
    - **Gapless**：LAME／Lavf／Lavc 的 Info tag 會去掉開頭的 encoder delay 加 529 個 decoder 延遲樣本，以及結尾的 padding，結果和 ffmpeg 逐樣本一致；沒有 tag 的檔案不修剪。
    - **Open 與 seek**：Open 只掃 frame header，建立 seek index（3 分鐘的檔案約 0.1–0.2 ms）。seek 時先重建 bit reservoir，再解前兩個 frame 重建 overlap-add 狀態，所以結果是樣本精準的。
    - **不支援**：free-format、Layer I/II。
  - **FLAC**：native FLAC，4–32 bit、最多 8 聲道，dr_flac。
    - **seek**：用 SEEKTABLE 或二分搜尋。
    - **長度**：檔頭沒寫長度時，clip 載入時整檔解一次來算；串流 voice 開自己的 decoder 時沿用這個長度（`Clip::sourceFrames`），不會在串流執行緒上再解一次。
    - **拒絕的情況**：STREAMINFO 有長度但最後一個 frame 解不出來的檔案（截斷），以及 32-bit 立體聲（side channel 需要 33 bit）。
  - **函式庫來源**：dr_mp3／dr_flac 釘在 mackron/dr_libs 的固定 commit。dr_flac 有一個本地 patch，讓 sample size code 7 代表 32 bit。
- **Pipeline**：來源解碼（planar float）→ downmix 到 ≤ 2 聲道（依 Vorbis / WAV 聲道順序表，FLAC 用 WAV 順序，係數正規化避免削波）→ 重取樣到裝置取樣率。
- **重取樣**：polyphase windowed-sinc（Kaiser β = 8，cutoff 0.92），升取樣 32 taps，降取樣按比例加長（上限 160）。輸出 frame k 對應輸入 k·M/L 以整數計算，所以 seek 是樣本精準的。放在解碼階段做，mixer 在速率相同時就能走 1:1 fast path。
- **Clip 儲存**：int16 或 float32 interleaved，一次配置完成。第一段（8192 frame）解完就進入 READY，可以邊解邊播；mixer 遇到還沒解到的位置會播靜音並計入 starved。
- **解到哪裡怎麼公告**：`decodedFrames`（atomic）是「從頭連續解到哪」；另有一張每 2048 frame 一個 bit 的表（`aheadBits`），標出因為 voice 被送到後面（seek、從中段開始播）而先解好的整段。一個 frame 一旦被公告為已解就不再被寫，mixer 不必上鎖。循序解用的 pipeline 不 seek；先解用第二個 pipeline，seek 失敗或用平台解碼器時就只循序解。行為與量測見 `Documentation/AssetBundleAudioClips.md` 3.4、4.3。
- **釋放後解到哪裡為止**：clip 記 `listeners`（還沒被叫停的 voice 數）與 `stopLo`／`stopHi`（被叫停的 voice 還讀得到的範圍，control thread 在 `Stop`／`StopAll` 時算）。`una_clip_release` 之後，worker 每一輪檢查：沒有 voice 留著它就丟掉工作；留著它的 voice 都被叫停、而且那個範圍已經解好，也丟掉工作並放掉壓縮資料（PCM 等 voice 結束才釋放）。有 voice 還要繼續播就解到完。範圍從 voice 會讀的位置起算，mixer 還沒開始播的 voice（`Play` 還沒被取走，或排程在之後）從它的起點算。範圍只在第一次叫停時算一次，所以 mixer 讓已經在淡出的 voice 只能被後來的 `Stop`／`StopAll` 提早結束、不能拉長；`Stop` 之前排著還沒被 mixer 套用的 seek 或 loop 變更時不估範圍，整首照舊解完。`una_clip_release` 只收回這個 clip 已經結束的 voice，其他 clip 的留給 `una_update`。見同一份報告的 3.3、4.2。
- **來源記憶體**：預設在呼叫 `una_clip_load_memory` 時複製一次；`BORROW` 模式不複製，解碼完成時（串流模式則是 clip 釋放時）發 `CLIP_SOURCE_RELEASED`。

## 7. 串流模式

給長音樂用：記憶體只放壓縮資料，每個 voice 有自己的解碼器與 16 個 1024-frame block 的環。StreamService 在背景補滿；mixer 只讀。

- **Loop**：由 producer 端處理，在 loop end 時 seek 回 loop start 繼續填，mixer 看到的是連續資料。播放中改變 loop 設定只更新 producer 的參數，不立刻 seek：多數情況下 ring 裡的資料仍然正確（例如 loop end 還在前方）。每個 block 記錄它的 `clipPos`，mixer 讀之前比對 ring 開頭的位置與 voice 自己的位置，只有兩者不符（ring 裡是舊 loop 順序的資料），或 loop 已啟用但 producer 已經讀到結尾時，才從目前位置 seek 一次；代價是一次補資料的時間。
- **Clip 參考**：每個 Stream 自己持有一個 clip 參考，最後一個 `shared_ptr` 消失時才放掉。stream thread 在 `Refill` 時可能握著最後一個參考，光靠 voice slot 的參考不足以保證 `clip->src` 還活著。所以串流 clip 的 `CLIP_FREED` 可能比 voice 回收晚一次 `una_update`，借用的記憶體要等到 `CLIP_FREED` 才能釋放。
- **Seek**：控制端提高 epoch；producer 看到新 epoch 就丟棄舊 block、從新位置開始填。每個 block 帶 `streamPos`，mixer 用它對齊，遲到的資料直接跳過，所以 seek 後時間軸不會偏移。
- **開始**：立即播放的 voice 會等 ring 有資料（primed）才開始；排程播放則準時開始，資料不足的部分播靜音並發 `VOICE_STARVED`。
- **失敗**：clip 載入時已經 probe 過，所以 voice 自己的 decoder 開不起來，只會是借用的位元組被改掉，或記憶體不足；seek 失敗則是資料損毀（stb_vorbis seek 失敗時會回到開頭，繼續播會讓聲音和時間軸錯開）。第三種是 decoder 在 clip 載入時算出的長度之前就解不出資料（中段損毀，或借用的位元組在載入後被改掉；載入前就截斷的檔案在載入時已經失敗或得到較短的長度，各格式的差異見 API.md）：`DecodePipeline` 記錄 source 已經交出的 frame 數，decoder 提早回 0 時標記 `SourceEndedEarly()`，並換算出真正資料結束的 stored frame。Decode 模式照舊補靜音，讓 clip 的長度維持不變；串流則把最後一個 block 截在那個 frame，丟掉補進去的靜音後失敗（`UNA_E_DECODE`）。這個規則的前提是每個 decoder 對正常檔案都剛好交出宣告的長度，`EveryFixtureDeliversItsDeclaredLength` 測試在原始取樣率與重取樣兩種情況下都驗證這件事。三種情況下 producer 都停止，並記錄 `una_result`（在最後一次 `head_` store 之後才設 `failed_`，所以 consumer 看到失敗時，ring 已經是最終內容）。mixer 先把失敗前已經解出的資料播完，再發 `VOICE_ERROR`（帶錯誤碼），然後在同一個 frame 發 `VOICE_ENDED`。資料可能在 render chunk 中途用完：`RenderVoice` 在 `Peek` 之前先讀失敗旗標，失敗時只播到資料結束處，並在每一輪開頭檢查 `Failed()`。因此結束點正好落在最後一個解出的 frame 之後，不會被當成 starvation，也不會為了沒發生的 loop 回繞發出 `LOOPED`。等待資料的立即播放 voice 在失敗時不會先發 `VOICE_STARTED`：mixer 先問 `Primed()` 再問 `Failed()`，因為失敗也會讓 `Primed()` 成立，而 `failed_` 只會從 false 變成 true。

## 8. 生命週期

- Clip 有參考計數（擁有者 + 每個 voice + 解碼工作）。`una_clip_release` 只放掉擁有者的參考；真正刪除只在控制端的 `CollectClips` 發生，發 `CLIP_FREED`。
- Voice 結束時，audio thread 先把它從 active list 移除，之後才把 phase 設成 Ended；控制端在 `una_update`（或沒有空 slot 時）回收。這個順序保證 slot 被重用時 audio thread 已經不會再碰它。
- `Shutdown` 停止 device 時不持有控制端 mutex，因為 device 執行緒可能正在呼叫 `OnDeviceChanged`；device 相關資訊用獨立的 `devMutex_` 保護。`Init`、`Shutdown`、`una_set_suspended` 與 Manual device 的 `una_render` 由 `lifeMutex_` 串行化，所以 Shutdown 的兩段加鎖之間不會插入 Init，Manual render 也不會在 clip 被刪除時還在混音。
- Handle 的 generation 每個 session 從不同的 base 起算，free list 採 FIFO。前者讓舊 session 留下的 handle 不會對上新 session 同一個 slot 的 voice；後者讓 16-bit generation 盡量晚才繞回來。
- Master 與 bus 音量屬於混音設定，跨 `una_shutdown` / `una_init` 保留，也可以在第一次 init 前設定；bus 的暫停狀態則屬於 session。
- `una_set_suspended(1)` 停止輸出串流但不拆掉 engine。dsp 時間軸跟著凍結，所以已排程的 frame 仍然有效；恢復時 clock 會偵測到時間空檔並重新 anchor，算一次 discontinuity；`AudibleNow` 只保證同一個 epoch 內單調，所以恢復後讀到的時間可能跳一次。suspend 期間 dsp 不前進，一般沒有往回跳的問題。
- 全域 engine 物件刻意不在 DLL unload 時解構：Windows 在 loader lock 下 join 執行緒會 deadlock。

## 9. C# 層

- `UNAudioEngine` 懶初始化；預設裝置失敗時退回 Null device，時間軸照樣前進。
- PlayerLoop 在 `EarlyUpdate` 最前面插入一個系統：拍下時鐘快照（`UNAudioClock.Frame*`）、呼叫 `una_update`、分派事件。所以事件與 `Task` 完成都在主執行緒，同一幀的所有腳本看到同一個時間。Edit mode 用 `EditorApplication.update` 補上。
- Domain reload、離開 Play Mode、`Application.quitting` 時關閉 native engine；`UNAudioEngine.Session` 讓快取的 clip 與 voice 知道自己屬於舊 session，舊 voice 的所有控制都變成 no-op。
- 載入 clip 與初始化只能在主執行緒呼叫（clip 登記表與 PlayerLoop 都不是 thread-safe，違反時直接丟例外）；voice 控制與時間查詢可以在任何執行緒呼叫。
- `Task` 一律以 `RunContinuationsAsynchronously` 建立，continuation 不會在事件分派或 `Shutdown` 的迴圈中途執行。
- `UNAudioAsset.PreloadAudioData`：資產的 `OnEnable` 只把自己登記到 `UNAudioPreloader`，因為 `OnEnable` 發生在資產還在整合的時候（例如非同步載入 AssetBundle），這時去讀同一個資產裡的 TextAsset 會觸發同步載入。真正開始載入由 `UNAudioEngine.Update` 的 tick 負責（Play Mode 的主執行緒）：每個引擎 session 第一次 tick 時啟動所有已登記的資產，之後有新資產登記就再跑一次。preload 從不自己初始化引擎。如果它用 `DefaultConfig` 初始化，遊戲自己在 `Awake`／`Start` 呼叫的 `Initialize(config)` 會回 `AlreadyInitialized`，設定就被悄悄丟掉；而且 Editor（`BeforeSceneLoad`）和 Player（第一個 `EarlyUpdate`）的時序不同，結果還會因環境而異。登記清單跨 session 保留，因為關閉 domain reload 時資產留在記憶體裡、不會再收到 `OnEnable`。`OnDisable`（資產卸載）會取消登記並釋放 clip。
- 隱藏的 `UNAudioPauseHandler` 接收 `OnApplicationPause`，在 `SuspendWhenPaused` 為 true（預設）時暫停輸出。不用 `Application.focusChanged`，因為桌面版切換視窗也會觸發，而設定了 `runInBackground` 的遊戲不該因此停止聲音。
- `UNAudioClip.Load(TextAsset)` 用 `GetData<byte>()` 取得原生記憶體指標，不產生與音檔大小成比例的 managed `byte[]` 複製（EditMode 測試以 `GC.GetAllocatedBytesForCurrentThread` 斷言單次 `Load(TextAsset)` 的 C# 包裝物件配置 `< 2048 B`）；使用 `borrow = true` 時，Editor 與 Development build 會在每幀檢查借用的 `TextAsset` 是否在 `IsSourceReleased` 之前被 `AssetBundle.Unload(true)` 銷毀並記錄錯誤。

## 10. 平台 backend 介面

`AudioDevice`（`Native~/Source/Platform/AudioDevice.h`）提供 Open / Start / Stop / Close / Info / XRunCount，並透過 `DeviceCallback` 回報 `OnRender`、`OnDeviceChanged` 與 `OnDeviceLost`。約定：

- `Stop()` 返回後保證沒有 `OnRender` 正在執行。
- `OnDeviceChanged` 只在 device 停止渲染的狀態下呼叫（Start 之前的變更延後到 Start 時通知），engine 藉此重算速率與時鐘。
- 在 `OnRender` / `OnDeviceChanged` 裡呼叫 `Stop` / `Close` 會 deadlock，backend 不檢查。
- `Info()` 可以在任何執行緒呼叫（backend 自己加鎖）。Oboe（AAudio 回報實際時間戳後）與 Linux backend（PipeWire 的 `pw_stream_get_time_n`、ALSA 的 `snd_pcm_delay`）都會持續更新實際的 `latencyFrames`，而且不經過 `OnDeviceChanged`，所以 `una_get_device_info` 每次都向 backend 取最新的延遲，不用 Init 或上次裝置變更時的快照；只有 backend 的取樣率和 engine 相同時才採用，因為 stream 重開到 `OnDeviceChanged` 之間，backend 的 frame 數是新取樣率的。C# 的 `UNAudioEngine.Device` 每幀在 `Update` 更新一次。

各 backend 的驗證程度見 [平台相容性](Documentation/PlatformCompatibility.md)。
