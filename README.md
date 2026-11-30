# UNAudio — Unity 低延遲原生音訊引擎

UNAudio 繞過 Unity 內建音訊，直接用各平台最低延遲的輸出 API 播放聲音，並把「現在喇叭正在播哪一個樣本」精準地交給 C#。適合音樂遊戲、節奏判定、需要樣本級對拍的玩法，以及想把大量音檔放在 AssetBundle 裡、又不想付 AudioClip 匯入與記憶體成本的專案。

- **低延遲輸出**：WASAPI（IAudioClient3 / exclusive）、CoreAudio（AUHAL / RemoteIO）、AAudio / OpenSL ES（Oboe）、Linux PipeWire（動態載入，預設，支援斷線偵測自動重連與 ALSA 退回）與 ALSA。
- **AudioClip 照原樣打包，native 直接讀**：bundle 裡用 Unity 一般匯入設定（PCM / ADPCM / Vorbis / MP3，任何 Load Type）的 AudioClip，由 C++ 層從 bundle 取出壓縮資料、留在 native 記憶體解碼，不必改匯入設定，Unity 也不會建立 AudioClip 物件。
- **AssetBundle 直接讀音檔**：OGG Vorbis、MP3、FLAC、WAV，依內容判斷格式。`TextAsset.GetData<byte>()` 的原生記憶體指標直接交給 native，不產生任何與音檔大小成比例的 managed `byte[]` 複製（單次 `Load(TextAsset)` 僅產生固定 `< 2048 B` 的 C# 包裝物件配置）。
- **Native 非同步解碼**：stb_vorbis / dr_mp3 / dr_flac + polyphase sinc 重取樣在 worker thread 執行，第一段 8192 frame 解完就能播，其餘在背景繼續。長音樂可用串流模式邊播邊解。seek 一律樣本精準，MP3 依 LAME 標頭去掉前後的 padding（gapless）。
- **SIMD mixer**：1:1 與 cubic 路徑、int16 轉換、master 段與重取樣器都有 SSE2（x64）與 NEON（ARM）版本，各自對照純量版本測試。
- **樣本精準排程**：play / stop / pause / seek / volume 都能指定 dsp frame，mixer 在 buffer 內切段套用，結果與 buffer 大小無關。
- **精準時間**：每個 callback 的「播放時間戳」經 delay-locked loop 平滑，`voice.Time` 回報已扣除 backend 自報輸出延遲、在 callback 之間連續前進且單調的播放位置。
- **C# 完全可控**：clip / voice handle、16 條 bus、master、事件（開始、結束、loop、資料不足、串流錯誤、裝置斷線／變更）都在主執行緒回呼；`UNAudioEngine.GetStats()` 回報各後端實際 `DeviceXRuns` 計數；資產可以設成 preload，引擎啟動後自動載入。

> 狀態：2.1.0（開發分支含 Linux PipeWire 後端與全平台實機實測）。已在 Windows、Linux 實機（PipeWire 1.6.9 / ALSA + Unity 6 Editor 與 Linux Standalone Player）、Android 實機（Google Pixel 7a，AAudio MMAP LowLatency + Unity IL2CPP APK）、Waydroid（Android 13，x86_64 與 arm64 轉譯 + Unity APK）、macOS（M4，arm64 / Rosetta）、iOS 模擬器（原生 + Unity IL2CPP App）與 **iOS 實機（iPhone 11，A13 Bionic，iOS 26.5，CoreAudio RemoteIO 60 秒實測 + Unity IL2CPP App）**全數完成解碼與低延遲實測，見 [平台相容性](Documentation/PlatformCompatibility.md)。

## 安裝

需求：Unity 6000.0 以上。

1. Package Manager → Add package from git URL：
   ```
   https://github.com/lask3802/UNAudio.git
   ```
2. 放入原生外掛。套件不含預先編好的 binary，請從 CI artifact 取得或自行編譯（見 [編譯原生外掛](#編譯原生外掛)），放到：

   | 平台 | 路徑 |
   |---|---|
   | Windows x64 | `Runtime/Plugins/x86_64/UNAudio.dll` |
   | macOS | `Runtime/Plugins/macOS/libUNAudio.dylib`（arm64 + x86_64 universal） |
   | Linux x64 | `Runtime/Plugins/x86_64/libUNAudio.so` |
   | Android | `Runtime/Plugins/Android/<abi>/libUNAudio.so` |
   | iOS | `Runtime/Plugins/iOS/libUNAudio.a`（`__Internal` 靜態連結） |

   Android 的 `.so` 要在 Plugin Inspector 勾選 Android 並設定對應的 CPU。自己產生 `.meta` 時，Unity 6 只認 map 格式的 `platformData`（`platformData:` 底下直接寫 `Android:`，裡面是 `enabled: 1` 與 `settings: {CPU: ARM64}`）；舊的 `- first: / second:` list 格式會被判成不相容，`.so` 不會打進 APK。

## 快速開始

在 Project 視窗選取 `.ogg` / `.wav` / `.mp3` / `.flac`，執行 **Assets ▸ UNAudio ▸ Import as UNAudio Asset**。檔案會變成 `UNAudioAsset`，原始位元組原封不動存在子資產 TextAsset 裡（不重新編碼、不產生 AudioClip）。

```csharp
using UNAudio;

public class Example : MonoBehaviour
{
    public UNAudioAsset shot;

    async void Start()
    {
        await shot.LoadAsync();          // native 背景解碼，載入畫面期間做
    }

    void Fire()
    {
        var p = UNAudioPlayParams.Default;
        p.pitch = Random.Range(0.95f, 1.05f);
        shot.Play(p);
    }
}
```

## 從 AssetBundle 載入

```csharp
// 1. Unity 已經開好的 bundle（檔案、記憶體、串流、APK、下載快取都可以）
var bundle = AssetBundle.LoadFromFile(path);
UNAudioClip clip = await UNAudioAssetBundles.LoadClipAsync(bundle, "theme");
bundle.Unload(true);    // 壓縮資料已經在 native 記憶體，bundle 可以馬上卸載
clip.Play();

// 2. 只有 bundle 檔案路徑：Unity 完全不用開這個 bundle
using var file = UNAudioBundle.Open(path);
UNAudioClip sfx = file.LoadClip("explosion");    // 馬上返回，讀檔、解壓、解碼都在 native worker
```

**bundle 裡放一般的 AudioClip 就好**，匯入設定（PCM / ADPCM / Vorbis / MP3；Decompress On Load / Compressed In Memory / Streaming）不用為 UNAudio 改。Unity 打包時把每個 AudioClip 存成 FSB5（FMOD 的容器，Vorbis 沒有 Ogg 外殼也沒有 header），UNAudio 的 C++ 層自己讀 bundle 的目錄與物件表、取出該 clip 的壓縮資料、在 native 記憶體解碼；Unity 不會建立 AudioClip 物件，也沒有與音檔大小成比例的 managed 配置。`TextAsset` 讀不到這些資料：`bundle.LoadAsset<TextAsset>("以 AudioClip 匯入的資產")` 回傳 `null`（Unity 6000.3.21f1 實測）。

兩條路的差別只在誰讀檔：第 1 條用 Unity 的 `AsyncReadManager` 從它掛載的 `archive:/CAB-…` 讀進 native buffer，所以 Unity 開得了的 bundle 都行；第 2 條由 native 直接讀 bundle 檔（未壓縮、LZ4、LZMA），連 `AssetBundle.LoadFromFile` 都省掉。LZMA bundle 沒有隨機存取，讀一個 clip 要解掉排在它前面的所有資料，請用 LZ4（`ChunkBasedCompression`）。native 讀檔把 bundle 當成不可信的輸入：每次開檔、每次讀一個 clip 最多解壓 `max(2 MB, 16 × 檔案大小)`，超過就拒絕。限制與各平台驗證程度見 [平台相容性](Documentation/PlatformCompatibility.md)，實測數字見 [效能與延遲](Documentation/PerformanceGuide.md)。

Bundle 裡也可以是 `UNAudioAsset`，或單純的 `.bytes` TextAsset（內容是 OGG / MP3 / FLAC / WAV）。資料路徑是 bundle 的原生記憶體 → `una_clip_load_memory`，中間不產生 managed `byte[]` 複製（僅固定 `< 2048 B` C# 包裝配置）。`UNAudioLoadOptions.borrow = true` 連 native 那一次 memcpy 都省掉，但 bundle 要保留到 `clip.IsSourceReleased`（解碼模式在解碼完成時，串流模式在 clip 釋放時；Editor 與 Development build 會在 `TextAsset` 提前被 `AssetBundle.Unload(true)` 銷毀時記錄錯誤）。

## 載入來源一覽

所有入口都回傳 `UNAudioClip`，之後的播放、排程、時間 API 完全相同；格式一律依內容判斷，四種格式都能用 Decode 或 Stream 模式。

| 來源 | API | 備註 |
|---|---|---|
| 匯入成 `UNAudioAsset` 的資產（場景參照、Resources、Addressables、bundle 皆可） | `asset.Clip` / `asset.LoadAsync()` / `asset.Play()`（共用 clip）、`asset.Load(options)`（獨立 clip） | 可勾 Preload Audio Data；`UNAudioPlayer` 元件也吃這個 |
| AssetBundle 裡的 AudioClip（一般 Unity 匯入設定） | `UNAudioAssetBundles.LoadClipAsync(bundle, name)`、`LoadClip(bundle, name)`；或 `UNAudioBundle.Open(path).LoadClip(name)` | native 讀取與解碼，Unity 不建立 AudioClip；Decode / Stream 由 `UNAudioLoadOptions` 決定，和匯入的 Load Type 無關 |
| AssetBundle 裡的 `UNAudioAsset` 或純 `.bytes` TextAsset | `UNAudioAssetBundles.LoadClipAsync(bundle, name)`、`LoadClip(bundle, name)`；整包 `PreloadAsync(bundle)` | `PreloadAsync` 只處理 `UNAudioAsset` |
| 任何 TextAsset | `UNAudioClip.Load(textAsset)` | 讀原生記憶體，沒有 managed 複製 |
| 獨立檔案（下載快取、使用者檔案、persistentDataPath） | `UNAudioClip.LoadFile(path)` | native worker 讀檔；Android 的 StreamingAssets 在 APK 裡，不是一般路徑，改用下一列 |
| 記憶體中的資料（`UnityWebRequest`、自己的封包格式） | `UNAudioClip.Load(NativeArray<byte>)`、`Load(byte[])`、`Load(ReadOnlySpan<byte>)` | `byte[]` 搭配 borrow 時會 pin 住 |

## Preload 與串流錯誤

匯入設定勾 **Preload Audio Data** 的資產，一載入（場景參照、Resources、AssetBundle）就在引擎初始化後的下一幀開始解碼共用的 `asset.Clip`；它不會自己初始化引擎，要在載入畫面就開始，請在啟動流程先呼叫 `UNAudioEngine.Initialize(config)`（或用預設設定的 `EnsureInitialized()`）。整個 bundle 可以用 `await UNAudioAssetBundles.PreloadAsync(bundle)` 一次等完。

串流 voice 失敗時（seek 失敗、資料中段損毀、借用的記憶體在載入後被改動），已解出的部分會先播完，然後觸發 `UNAudioEngine.VoiceError(voice, UNAudioResult)`，同一個 dsp frame 接著 `VoiceEnded`；事後也能查 `voice.Error`。載入前就截斷的檔案不會走到這裡（載入失敗或長度變短），各格式能偵測到哪些損毀見 [API 參考](Documentation/API.md)。

```csharp
UNAudioEngine.VoiceError += (voice, error) => Debug.LogWarning($"stream failed: {error}");
```

## 精準時間與排程

```csharp
// 讓歌曲在確定的 dsp frame 開始
long start = UNAudioClock.EarliestScheduleFrame() + UNAudioClock.SecondsToFrames(0.2);
UNAudioVoice song = songClip.PlayScheduled(start);

// 每一幀：玩家此刻聽到的歌曲時間（已扣輸出延遲，平滑、單調）
double t = song.GetTiming(UNAudioClock.FrameHostNs).AudibleSeconds;

// 打擊音落在第 n 拍的那一個樣本上
long beatDsp = start + UNAudioClock.SecondsToFrames(firstBeat + n * 60.0 / bpm);
hitClip.PlayScheduled(beatDsp);
```

排程前的 voice 會回報負的時間（距離開始還有多久）；暫停時時間停住；loop 時會折返。輸入事件的時間戳可以用 `UNAudioClock.RealtimeToHostNs` 換算後丟給 `GetTiming(hostNs)`，取得按鍵那一刻的歌曲位置。詳見 [Getting Started](Documentation/GettingStarted.md)。

## 效能

48 kHz、256-frame buffer（預算 5333 µs），`una_bench`（`Native~/Tests/bench_mixer.cpp`）每個 buffer 的混音時間：

| 情境 | Ryzen 9 5950X（Linux SSE2）64 voices | Apple M4（NEON）64 voices | iPhone 11 A13（NEON）64 voices | Pixel 7a Tensor G2（NEON）64 voices |
|---|---|---|---|---|
| 立體聲 int16，1:1 fast path | 11.3 µs（0.21%） | 17.0 µs（0.32%） | 12.1 µs（0.23%） | 39.7 µs（0.74%） |
| 單聲道 int16，1:1 fast path | 9.1 µs（0.17%） | 10.3 µs（0.19%） | 10.9 µs（0.21%） | 22.8 µs（0.43%） |
| 變速 pitch 1.37（cubic 內插） | 35.3 µs（0.66%） | 32.0 µs（0.60%） | 45.4 µs（0.85%） | 70.6 µs（1.32%） |
| 44.1 kHz clip 即時重取樣 | 33.2 µs（0.62%） | 22.0 µs（0.41%） | 40.7 µs（0.76%） | 54.5 µs（1.02%） |

x64 上 SIMD 版本比純量版本（`UNAUDIO_SIMD=OFF`）快：64 voices 時 1:1 約 1.6–1.9 倍、cubic 與即時重取樣約 2 倍；256 voices 的立體聲 1:1 只快 1.2 倍，那裡主要受記憶體頻寬限制。

Audio thread 不上鎖、不配置記憶體、不解碼；所有控制經由 lock-free 佇列傳到 mixer。延遲實測與調校見 [效能與延遲](Documentation/PerformanceGuide.md)。

## 編譯原生外掛

原始碼在 `Native~/`（結尾的 `~` 讓 Unity 不匯入 C++ 檔）。需要 CMake 3.22+。

```bash
# Windows（VS 2022/2026 開發者命令列）、Linux、macOS
cmake -S Native~ -B build -DCMAKE_BUILD_TYPE=Release -DUNAUDIO_BUILD_TESTS=ON
cmake --build build --config Release
build/UNAudioTests              # 129 個 gtest，不需要音效卡
build/una_bench                 # mixer 吞吐量（64 / 256 voices）
build/una_device_probe 3 0 1    # 實際裝置：播 3 秒、exclusive，印出延遲

# Android（每個 ABI 各一次）
cmake -S Native~ -B build-android -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
      -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-23 -DCMAKE_BUILD_TYPE=Release
# macOS universal
cmake -S Native~ -B build-mac -DCMAKE_BUILD_TYPE=Release "-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64"
# iOS
cmake -S Native~ -B build-ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64
```

`-DUNAUDIO_SIMD=OFF` 建出純量版本（用來對照或除錯）。Linux 預設開啟 `-DUNAUDIO_PIPEWIRE=ON`（要求 `libpipewire-0.3-dev >= 0.3.50`，找不到會直接以 `FATAL_ERROR` 失敗，避免靜默退化為純 ALSA；若要建置純 ALSA 外掛請明確傳入 `-DUNAUDIO_PIPEWIRE=OFF`）。CI（`.github/workflows/native-build.yml`）會建出所有平台、檢查 `libUNAudio.so` 零 `libpipewire` 連結相依與嚴格 44 個 `una_*` 匯出符號，並在 headless PipeWire + WirePlumber 環境執行 `Native~/Tests/test_linux_pipewire.sh`。

## 測試

- Native：`Native~/Tests`，129 個 gtest，涵蓋解碼（Vorbis 對照 libvorbis，MP3 / FLAC 對照 ffmpeg）、樣本精準 seek、SIMD 與純量結果一致、重取樣、時鐘 DLL、樣本精準排程、串流與串流錯誤、壓力測試與 review 找到的問題的回歸測試。
  - 這一版（commit `1462fd4`）實際跑過的：Linux x64 的 Release、ASan + UBSan、TSan 各 129/129，sanitizer 沒有報告；macOS arm64（M1）Release 129/129、clang 的 ASan + UBSan 129/129；Waydroid x86_64（Android 13）129/129。log 在 `Native~/Measurements/logs`。
  - 這一版**沒有**跑的：Windows、iOS（只編譯）、Android 實機與 arm 的 ABI（只編譯）。其中 36 個是這一版新增的（AssetBundle 讀取、FSB5 解碼並對照 Unity 的 `AudioClip.GetData`、損毀與惡意的 bundle 與 Ogg 檔、平台解碼器對齊），所以它們在那些平台上從來沒跑過。
  - 原有的 93 個在上一版的紀錄是 Windows、macOS（arm64 / x86_64）、iOS 模擬器與實機（iPhone 11）、Waydroid（x86_64 與 arm64 轉譯）與 Android 實機（Pixel 7a）全過；那是上一版的結果，這一版沒有在那些裝置上重跑。
  - Linux 另有自動化回歸腳本 `Native~/Tests/test_linux_pipewire.sh`（符號表、PipeWire probe、非獨佔低延遲、強制 ALSA、`dlopen` 失敗退回、斷線自動恢復），這一版跑過（`logs/linux/pipewire_regression.log`）。
- Unity：`Tests/Editor`，37 個 EditMode 測試，包含「匯入 → 建 AssetBundle → 刪除原始資產 → 從 bundle 載入 → 解碼 → 樣本精準播放」的完整流程、bundle 裡的純 `.bytes` TextAsset、`LoadFile` 讀獨立檔案、MP3 / FLAC 匯入與播放、preload 與串流錯誤事件。
  - 其中 5 個是這一版新增的（建一個含 Vorbis / ADPCM / PCM AudioClip 的 bundle，驗證兩條 native 讀取路徑、與 `AudioClip.GetData` 比對、確認 Unity 沒有建立 AudioClip、讀不了時的錯誤說明）。**這 5 個只在 Linux 的 Unity 6000.3.21f1 Editor 跑過**（37/37，`Native~/Measurements/logs/linux/editmode.txt`）；AudioClip 這條路另外只在 Linux Standalone Player 跑過（效能對照見 [效能與延遲](Documentation/PerformanceGuide.md)；Unity 快取 → native 讀取的檢查見 `Native~/Measurements/logs/linux/gate_linux_player.txt`），EditMode 測試沒有在 Windows、macOS、Android、iOS 上跑過。Android 與 iOS 另由一個檢查 App（`Native~/Measurements/scripts/unity/DeviceGate.cs`）在 Pixel 7a 與 iPhone 11 上各跑過一次：28 個 clip 全部經 native 載入、frame 數與 Unity 相同、4 個逐 sample 比對，經手機的輸出裝置載入 35 次沒有 xrun（`Native~/Measurements/logs/pixel7a/gate.txt`、`logs/iphone11/gate.txt`；數字見 [效能與延遲](Documentation/PerformanceGuide.md)）。
  - 原有的 32 個在上一版的紀錄是 Windows、macOS、Linux 的 Unity 6000.3 全過，並在 Linux Standalone Player、Android Pixel 7a、Waydroid、iOS 模擬器與 iOS 實機（iPhone 11）驗證過從 AssetBundle 直取壓縮音訊。那些實機驗證走的都是 **TextAsset / UNAudioAsset 這條路**（不產生與音檔大小成比例的 managed `byte[]` 複製；Editor Mono 測試斷言單次 `Load(TextAsset)` 配置 `< 2048 B`），不是這一版新增的 AudioClip 路徑。
  - 基準素材產生腳本見 `Native~/Tests/gen_bench_fixtures.sh`，Unity 對照測試腳本見 `Samples~/FieldBench/UNAudioFieldBench.cs`。在專案的 `Packages/manifest.json` 加上 `"testables": ["com.lask3802.unaudio"]` 後用 Test Runner 執行。

## 文件

- [Getting Started](Documentation/GettingStarted.md)
- [API 參考](Documentation/API.md)
- [效能與延遲](Documentation/PerformanceGuide.md)
- [平台相容性](Documentation/PlatformCompatibility.md)
- [架構](ARCHITECTURE.md)

## 授權

MIT。內含 [stb_vorbis](https://github.com/nothings/stb)（public domain，已修正 >2 聲道 residue type 2 的解碼錯誤）、[dr_mp3 與 dr_flac](https://github.com/mackron/dr_libs)（public domain 或 MIT-0 擇一，固定在 commit b4264c5，dr_flac 已修正 32-bit sample size code）與 [Oboe](https://github.com/google/oboe)（Apache 2.0，Android 編譯時下載）。
