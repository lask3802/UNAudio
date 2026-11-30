// Worker services: clip decode pool and the stream refill thread.

#include "Engine.h"

#include "../Bundle/UnityBundle.h"
#include "../Decode/Fsb.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

namespace una {

namespace {

constexpr int64_t kSliceFrames = 48000;   // decode quantum before yielding to other jobs
constexpr int64_t kFirstSliceFrames = 8192; // decoded before READY so playback can start
// Decoding ahead (where a voice was sent before the decode in order got there):
constexpr int64_t kAheadLead = 4;         // frames before the target that are decoded too (interpolation history)
constexpr int64_t kAheadMinGapBlocks = 4; // a target this close to the decode in order is left to it

bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = OpenFileUtf8(path.c_str());
    if (!f) return false;
    bool ok = false;
    if (std::fseek(f, 0, SEEK_END) == 0) {
        const long len = std::ftell(f);
        if (len > 0 && std::fseek(f, 0, SEEK_SET) == 0) {
            try {
                out.resize(static_cast<size_t>(len));
                ok = std::fread(out.data(), 1, out.size(), f) == out.size();
            } catch (...) {
                ok = false;
            }
        }
    }
    std::fclose(f);
    return ok;
}

// UNA_LOAD_AUTO: stream what would be large as PCM and is much smaller as it is stored.
// Written with divisions so a length a damaged header claims cannot overflow; such a clip
// streams, where decoding it would ask for memory it never fills.
int AutoLoadMode(int64_t totalFrames, uint64_t frameBytes, size_t sourceBytes, int64_t streamAboveBytes) {
    if (totalFrames <= 0 || frameBytes == 0) return UNA_LOAD_DECODE;
    const uint64_t frames = static_cast<uint64_t>(totalFrames);
    if (frames <= static_cast<uint64_t>(streamAboveBytes) / frameBytes) return UNA_LOAD_DECODE;  // small enough
    const uint64_t twice = 2 * static_cast<uint64_t>(sourceBytes);
    if (frames < (twice + frameBytes - 1) / frameBytes) return UNA_LOAD_DECODE;  // a stream would save little
    return UNA_LOAD_STREAM;
}

// Planar float → the clip's interleaved PCM, frames [at, at + n).
void StorePcm(Clip* clip, int64_t at, const float* const* planar, int n) {
    const int ch = clip->channels;
    if (clip->sampleFormat == UNA_SAMPLE_FLOAT32) {
        float* dst = static_cast<float*>(clip->pcm) + static_cast<size_t>(at) * ch;
        if (ch == 1) {
            std::memcpy(dst, planar[0], static_cast<size_t>(n) * sizeof(float));
        } else {
            for (int i = 0; i < n; ++i) { dst[2 * i] = planar[0][i]; dst[2 * i + 1] = planar[1][i]; }
        }
    } else {
        int16_t* dst = static_cast<int16_t*>(clip->pcm) + static_cast<size_t>(at) * ch;
        for (int c = 0; c < ch; ++c) {
            const float* src = planar[c];
            for (int i = 0; i < n; ++i) {
                float v = src[i] * 32767.0f;
                v = v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v);
                dst[static_cast<size_t>(i) * ch + c] = static_cast<int16_t>(v >= 0.0f ? v + 0.5f : v - 0.5f);
            }
        }
    }
}

// The second pipeline to frame `at`. False: it cannot get there (see StopAhead).
bool SeekAhead(Clip* clip, int64_t at) {
    return !DecodeService::testFailAheadSeek.load(std::memory_order_relaxed) && clip->aheadPipeline->Seek(at);
}

void StopAhead(Clip* clip) {
    clip->aheadPipeline.reset();
    clip->aheadPos = -1;
    clip->aheadOff = true;
}

// A voice was sent to a frame (or found waiting at one): have the second pipeline decode from
// there, unless that part is decoded, about to be, or already being decoded ahead.
void TakeSeekHint(Clip* clip) {
    if (clip->seekHint.load(std::memory_order_relaxed) < 0) return;
    const int64_t want = clip->seekHint.exchange(-1, std::memory_order_acq_rel);
    if (want < 0 || clip->aheadOff || want >= clip->totalFrames) return;
    const int64_t head = clip->decodedFrames.load(std::memory_order_relaxed);
    int64_t b = std::max<int64_t>(0, want - kAheadLead) / kDecodeBlock;
    // Never in a block the decode in order has begun, nor right in front of it.
    if (b < (head + kDecodeBlock - 1) / kDecodeBlock + kAheadMinGapBlocks) return;
    while (b < clip->blockCount && clip->AheadBit(b)) ++b;   // decoded ahead earlier: go on after it
    if (b >= clip->blockCount) return;
    const int64_t at = b * kDecodeBlock;
    if (clip->aheadPos == at) return;
    if (!clip->aheadPipeline) {
        auto pipe = std::make_unique<DecodePipeline>();
        if (DecodeService::testFailAheadOpen.load(std::memory_order_relaxed) ||
            pipe->Open(clip->src, clip->srcSize, clip->targetRate, clip->sourceFrames, DecoderChoice::Software) != UNA_OK ||
            pipe->TotalFrames() != clip->totalFrames || pipe->StoredChannels() != clip->channels ||
            pipe->StoredRate() != clip->storedRate) {
            StopAhead(clip);
            return;
        }
        clip->aheadPipeline = std::move(pipe);
    }
    if (!SeekAhead(clip, at)) {
        StopAhead(clip);   // the decode in order is not affected: it has its own pipeline
        return;
    }
    clip->aheadPos = at;
    clip->headLimit = -1;  // a part may now begin before the one the decode in order was heading for
}

// One block at clip->aheadPos. Returns the frames decoded (0: decoding ahead has stopped).
int64_t DecodeAheadBlock(Clip* clip, float* const* planar) {
    const int64_t at = clip->aheadPos;
    const int64_t b = at / kDecodeBlock;
    const int n = static_cast<int>(std::min<int64_t>(kDecodeBlock, clip->totalFrames - at));
    int got = 0;
    while (got < n) {
        float* dst[2] = {planar[0] + got, planar[1] + got};
        const int r = DecodeService::testFailAheadRead.load(std::memory_order_relaxed) ? 0 : clip->aheadPipeline->Read(dst, n - got);
        if (r <= 0) {
            StopAhead(clip);   // nothing of this block is published; the decode in order will say what is wrong
            return 0;
        }
        got += r;
    }
    StorePcm(clip, at, planar, n);
    clip->aheadBits[static_cast<size_t>(b >> 6)].fetch_or(uint64_t(1) << (b & 63), std::memory_order_release);
    clip->aheadBlocks.fetch_add(1, std::memory_order_release);

    int64_t next = b + 1;
    if (next < clip->blockCount && clip->AheadBit(next)) {
        // Ran into a part decoded ahead earlier: go on after it.
        while (next < clip->blockCount && clip->AheadBit(next)) ++next;
        if (next < clip->blockCount && !SeekAhead(clip, next * kDecodeBlock)) {
            StopAhead(clip);
            return n;
        }
    }
    clip->aheadPos = next < clip->blockCount ? next * kDecodeBlock : -1;
    return n;
}

// All of [lo, hi) is decoded.
bool Covered(const Clip* clip, int64_t lo, int64_t hi) {
    hi = std::min(hi, clip->totalFrames);
    while (lo < hi) {
        bool decoded = false;
        const int64_t n = clip->Span(lo, hi - lo, decoded);
        if (!decoded) return false;
        lo += n;
    }
    return true;
}

// The owner released the clip, and nobody will hear what is not decoded yet: no voice holds
// it, or the voices that do were all told to stop and what they can still read is there.
// A voice that plays on (Play, then release) keeps the decode going to the end.
bool NobodyListens(const Clip* clip) {
    if (!clip->released.load(std::memory_order_acquire)) return false;
    if (clip->refs.load(std::memory_order_acquire) <= 1) return true;
    if (clip->listeners.load(std::memory_order_acquire) > 0 || !clip->pcm) return false;
    return Covered(clip, clip->stopLo.load(std::memory_order_acquire), clip->stopHi.load(std::memory_order_acquire));
}

} // namespace

std::atomic<int64_t> DecodeService::testRounds{-1};
std::atomic<int64_t> DecodeService::testRoundsDone{0};
std::atomic<bool> DecodeService::testFailAheadSeek{false};
std::atomic<bool> DecodeService::testFailAheadOpen{false};
std::atomic<bool> DecodeService::testFailAheadRead{false};

// ── DecodeService ──────────────────────────────────────────────

void DecodeService::Start(Engine* engine, int threads) {
    engine_ = engine;
    running_ = true;
    for (int i = 0; i < threads; ++i) threads_.emplace_back([this] { Run(); });
}

void DecodeService::Stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
    }
    cv_.notify_all();
    for (auto& t : threads_) t.join();
    threads_.clear();
    for (auto& job : queue_) {
        job.second->refs.fetch_sub(1, std::memory_order_acq_rel);
        pending_.fetch_sub(1, std::memory_order_relaxed);
    }
    queue_.clear();
}

void DecodeService::Submit(Clip* clip) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.emplace_back(seq_++, clip);
        pending_.fetch_add(1, std::memory_order_relaxed);
    }
    cv_.notify_one();
}

void DecodeService::Reprioritize() { cv_.notify_all(); }

void DecodeService::Run() {
    SetCurrentThreadName("UNAudio Decode");
    SetCurrentThreadRole(ThreadRole::Decoder);
    for (;;) {
        Clip* clip = nullptr;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
            if (!running_) return;
            // Highest priority first, FIFO within a priority (round-robin by re-queue).
            auto best = queue_.begin();
            for (auto it = queue_.begin(); it != queue_.end(); ++it) {
                const int pa = it->second->priority.load(std::memory_order_relaxed);
                const int pb = best->second->priority.load(std::memory_order_relaxed);
                if (pa > pb || (pa == pb && it->first < best->first)) best = it;
            }
            clip = best->second;
            queue_.erase(best);
        }

        const bool finished = Step(clip);
        if (finished) {
            pending_.fetch_sub(1, std::memory_order_relaxed);
            clip->refs.fetch_sub(1, std::memory_order_acq_rel);
        } else {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!running_) {
                    pending_.fetch_sub(1, std::memory_order_relaxed);
                    clip->refs.fetch_sub(1, std::memory_order_acq_rel);
                    return;
                }
                queue_.emplace_back(seq_++, clip);
            }
            cv_.notify_one();
        }
    }
}

DecodeService::Round DecodeService::TestRound() {
    int64_t left = testRounds.load(std::memory_order_relaxed);
    if (left < 0) return Round::Free;
    while (left > 0) {
        if (testRounds.compare_exchange_weak(left, left - 1, std::memory_order_relaxed)) return Round::Counted;
        if (left < 0) return Round::Free;
    }
    std::this_thread::sleep_for(std::chrono::microseconds(200));
    return Round::None;
}

bool DecodeService::Step(Clip* clip) {
    auto fail = [&](int err) {
        clip->pipeline.reset();
        clip->aheadPipeline.reset();
        clip->error.store(err, std::memory_order_relaxed);
        clip->state.store(UNA_CLIP_FAILED, std::memory_order_release);
        engine_->PostWorkerEvent(UNA_EVENT_CLIP_FAILED, clip->handle, err);
        return true;
    };

    // The compressed data is not read any more: give it back.
    auto releaseSource = [&] {
        if (clip->borrowed) {
            clip->src = nullptr;
            clip->srcSize = 0;
            engine_->PostWorkerEvent(UNA_EVENT_CLIP_SOURCE_RELEASED, clip->handle, 0);
        } else if (!clip->owned.empty()) {
            const int64_t freed = static_cast<int64_t>(clip->owned.size());
            clip->FreeSource();
            engine_->AddClipMemory(-freed);
            clip->memoryBytes.fetch_sub(freed, std::memory_order_relaxed);
        }
    };
    // Released, and nobody will hear the rest: the decode ends here. Voices that are fading out
    // keep the clip (and the PCM, allocated whole) until they end; the clip stays READY.
    auto drop = [&] {
        const bool held = clip->refs.load(std::memory_order_acquire) > 1;
        clip->pipeline.reset();
        clip->aheadPipeline.reset();
        if (held && clip->pcm) releaseSource();
        return true;
    };

    if (NobodyListens(clip)) return drop();

    const int st = clip->state.load(std::memory_order_acquire);
    if (st == UNA_CLIP_LOADED || st == UNA_CLIP_FAILED) return true;

    if (!clip->pipeline) {
        if (clip->bundle || !clip->path.empty()) {
            if (clip->bundle) {
                // The bank is read (and its archive blocks unpacked) here, on the worker.
                const int rc = clip->bundle->ReadClip(clip->bundleIndex, clip->owned);
                clip->bundle.reset();
                if (rc != UNA_OK) return fail(rc);
            } else if (!ReadWholeFile(clip->path, clip->owned)) {
                return fail(UNA_E_IO);
            }
            clip->src = clip->owned.data();
            clip->srcSize = clip->owned.size();
            engine_->AddClipMemory(static_cast<int64_t>(clip->srcSize));
            clip->memoryBytes.fetch_add(static_cast<int64_t>(clip->srcSize), std::memory_order_relaxed);
        }
        if (IsFsb5(clip->src, clip->srcSize)) {
            // Unity AudioClip data. Vorbis and MPEG banks are rewritten once, here, into the
            // standard stream the decoders read, so stream voices share it instead of each
            // rebuilding their own; PCM and ADPCM banks decode in place.
            // While it is rewritten the bank and the new stream exist side by side; count the new
            // one (about the bank's size) from the start so the memory statistics show that peak.
            const int64_t estimate = static_cast<int64_t>(clip->srcSize);
            auto account = [&](int64_t delta) {
                engine_->AddClipMemory(delta);
                clip->memoryBytes.fetch_add(delta, std::memory_order_relaxed);
            };
            account(estimate);
            std::vector<uint8_t> standard;
            const int rc = ConvertFsb5(clip->src, clip->srcSize, standard);
            if (rc <= 0) account(-estimate);
            if (rc < 0) return fail(rc);
            if (rc > 0) {
                const int64_t bank = static_cast<int64_t>(clip->owned.size());  // 0 for a borrowed bank
                clip->owned.swap(standard);
                clip->src = clip->owned.data();
                clip->srcSize = clip->owned.size();
                account(static_cast<int64_t>(clip->srcSize) - estimate);
                std::vector<uint8_t>().swap(standard);  // the bank goes now, not at the end of the decode
                account(-bank);
                if (clip->borrowed) {
                    // The caller's bank is not referenced any more.
                    clip->borrowed = false;
                    engine_->PostWorkerEvent(UNA_EVENT_CLIP_SOURCE_RELEASED, clip->handle, 0);
                }
            }
        }
        // Streams always read with the built-in decoders. UNA_LOAD_AUTO opens like a stream to
        // learn the length, and opens once more only when it decodes and the engine decodes whole
        // clips with a platform decoder.
        auto pipe = std::make_unique<DecodePipeline>();
        const DecoderChoice whole = engine_->DecodeChoice();
        int rc = pipe->Open(clip->src, clip->srcSize, clip->targetRate, 0,
                            clip->mode == UNA_LOAD_DECODE ? whole : DecoderChoice::Software);
        if (rc != UNA_OK) return fail(rc);
        if (clip->mode == UNA_LOAD_AUTO) {
            const uint64_t frameBytes = static_cast<uint64_t>(pipe->StoredChannels()) *
                                        (clip->sampleFormat == UNA_SAMPLE_FLOAT32 ? 4 : 2);
            const int mode = AutoLoadMode(pipe->TotalFrames(), frameBytes, clip->srcSize, engine_->AutoStreamBytes());
            if (mode == UNA_LOAD_DECODE && whole != DecoderChoice::Software) {
                pipe = std::make_unique<DecodePipeline>();
                rc = pipe->Open(clip->src, clip->srcSize, clip->targetRate, 0, whole);
                if (rc != UNA_OK) return fail(rc);
            }
            clip->mode = mode;  // read by other threads only once the state says READY or FAILED
        }

        clip->channels = pipe->StoredChannels();
        clip->sourceChannels = pipe->SourceChannels();
        clip->sourceRate = pipe->SourceRate();
        clip->storedRate = pipe->StoredRate();
        clip->totalFrames = pipe->TotalFrames();
        clip->sourceFrames = pipe->SourceFrames();

        if (clip->mode == UNA_LOAD_STREAM) {
            // Each stream voice opens its own pipeline on the shared bytes.
            clip->state.store(UNA_CLIP_READY, std::memory_order_release);
            engine_->PostWorkerEvent(UNA_EVENT_CLIP_READY, clip->handle, 0);
            clip->state.store(UNA_CLIP_LOADED, std::memory_order_release);
            engine_->PostWorkerEvent(UNA_EVENT_CLIP_LOADED, clip->handle, 0);
            return true;
        }

        const uint64_t bps = clip->sampleFormat == UNA_SAMPLE_FLOAT32 ? 4 : 2;
        const uint64_t frameBytes = static_cast<uint64_t>(clip->channels) * bps;
        // totalFrames comes from the file header; on 32-bit targets a large (or forged)
        // value must not wrap into a small allocation the decoder then overruns.
        if (clip->totalFrames < 0 ||
            static_cast<uint64_t>(clip->totalFrames) > static_cast<uint64_t>(SIZE_MAX) / frameBytes)
            return fail(UNA_E_OUT_OF_MEMORY);
        const size_t bytes = static_cast<size_t>(static_cast<uint64_t>(clip->totalFrames) * frameBytes);
        clip->pcm = std::malloc(bytes);
        if (!clip->pcm) return fail(UNA_E_OUT_OF_MEMORY);
        clip->pcmBytes = bytes;
        engine_->AddClipMemory(static_cast<int64_t>(bytes));
        clip->memoryBytes.fetch_add(static_cast<int64_t>(bytes), std::memory_order_relaxed);
        clip->blockCount = (clip->totalFrames + kDecodeBlock - 1) / kDecodeBlock;
        const size_t words = static_cast<size_t>((clip->blockCount + 63) / 64);
        clip->aheadBits.reset(new (std::nothrow) std::atomic<uint64_t>[words]);
        if (!clip->aheadBits) return fail(UNA_E_OUT_OF_MEMORY);
        for (size_t i = 0; i < words; ++i) clip->aheadBits[i].store(0, std::memory_order_relaxed);
        // A platform decoder seeks to the frame the platform makes of it and rounds differently
        // from the built-in ones: such a clip is decoded in order only.
        clip->aheadOff = whole != DecoderChoice::Software;
        clip->pipeline = std::move(pipe);
    }

    const int64_t total = clip->totalFrames;
    float planar[2][DecodePipeline::kChunk];
    float* pl[2] = {planar[0], planar[1]};

    // Each round decodes a block where a voice waits (if one does) and a chunk in order, so a
    // voice playing behind the decode in order keeps its lead while another is served ahead.
    int64_t head = clip->decodedFrames.load(std::memory_order_relaxed);
    int64_t budget = st == UNA_CLIP_LOADING ? kFirstSliceFrames : kSliceFrames;
    struct CountedRound {   // tests only, see DecodeService::testRounds
        bool open = false;
        void Close() { if (open) testRoundsDone.fetch_add(1, std::memory_order_release); open = false; }
        ~CountedRound() { Close(); }
    } counted;
    while (head < total && budget > 0) {
        if (NobodyListens(clip)) return drop();   // every round: at most a block and a chunk late
        if (st != UNA_CLIP_LOADING) {
            counted.Close();
            const Round round = TestRound();
            if (round == Round::None) return false;
            counted.open = round == Round::Counted;
            TakeSeekHint(clip);
            if (clip->aheadPos >= 0) budget -= DecodeAheadBlock(clip, pl);
        }

        if (clip->headPos < head) {
            // Behind a part that was decoded ahead and has no pipeline at its end: read through it.
            const int n = clip->pipeline->Read(pl, static_cast<int>(std::min<int64_t>(DecodePipeline::kChunk, head - clip->headPos)));
            if (n <= 0) return fail(UNA_E_FORMAT);
            clip->headPos += n;
            budget -= n;
            continue;
        }

        // The decode in order stops exactly where a part decoded ahead begins.
        if (clip->headLimit < 0) {
            int64_t b = (head + kDecodeBlock - 1) / kDecodeBlock;
            if (clip->aheadBlocks.load(std::memory_order_relaxed) == 0) b = clip->blockCount;
            while (b < clip->blockCount && !clip->AheadBit(b)) ++b;
            clip->headLimit = b < clip->blockCount ? b * kDecodeBlock : total;
        }
        const int64_t limit = clip->headLimit;
        if (limit == head) {
            clip->headLimit = -1;
            int64_t b = head / kDecodeBlock;
            while (b < clip->blockCount && clip->AheadBit(b)) ++b;
            const int64_t end = std::min(total, b * kDecodeBlock);
            if (end < total) {
                // Decoding goes on after that part with the pipeline that is, or can be put, there.
                if (clip->aheadPipeline && clip->aheadPos == end) {
                    clip->pipeline.swap(clip->aheadPipeline);
                    clip->aheadPos = -1;
                    clip->headPos = end;
                } else if (clip->aheadPipeline && clip->aheadPos < 0) {
                    if (SeekAhead(clip, end)) {
                        clip->pipeline.swap(clip->aheadPipeline);
                        clip->headPos = end;
                    } else {
                        StopAhead(clip);
                    }
                }
            }
            head = end;
            clip->decodedFrames.store(head, std::memory_order_release);
            continue;
        }

        // A whole chunk even when the block ahead used up the slice: the round is what is fair.
        const int want = static_cast<int>(std::min<int64_t>(DecodePipeline::kChunk, limit - head));
        const int n = clip->pipeline->Read(pl, want);
        // The pipeline guarantees TotalFrames(); a short read means corruption.
        if (n <= 0) return fail(UNA_E_FORMAT);
        StorePcm(clip, head, pl, n);
        head += n;
        clip->headPos = head;
        budget -= n;
        // Publish progress per chunk so a voice running ahead of the decoder waits less.
        clip->decodedFrames.store(head, std::memory_order_release);
    }

    if (st == UNA_CLIP_LOADING) {
        clip->state.store(UNA_CLIP_READY, std::memory_order_release);
        engine_->PostWorkerEvent(UNA_EVENT_CLIP_READY, clip->handle, 0);
    }

    if (head >= total) {
        clip->pipeline.reset();
        clip->aheadPipeline.reset();
        releaseSource();
        clip->state.store(UNA_CLIP_LOADED, std::memory_order_release);
        engine_->PostWorkerEvent(UNA_EVENT_CLIP_LOADED, clip->handle, 0);
        return true;
    }
    return false;
}

// ── StreamService ──────────────────────────────────────────────

void StreamService::Start() {
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { Run(); });
}

void StreamService::Stop() {
    if (!running_.exchange(false)) return;
    sem_.Signal();
    if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> lock(mutex_);
    streams_.clear();
    scratch_.clear();
}

void StreamService::Add(const std::shared_ptr<Stream>& s) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        streams_.push_back(s);
    }
    sem_.Signal();
}

void StreamService::Remove(Stream* s) {
    std::lock_guard<std::mutex> lock(mutex_);
    streams_.erase(std::remove_if(streams_.begin(), streams_.end(),
                                  [s](const std::shared_ptr<Stream>& p) { return p.get() == s; }),
                   streams_.end());
}

int StreamService::Count() {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(streams_.size());
}

void StreamService::Run() {
    SetCurrentThreadName("UNAudio Stream");
    SetCurrentThreadRole(ThreadRole::StreamService);
    while (running_.load(std::memory_order_acquire)) {
        sem_.Wait(4);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            scratch_.assign(streams_.begin(), streams_.end());
        }
        for (auto& s : scratch_) {
            if (!s->dead.load(std::memory_order_acquire)) s->Refill();
        }
        // Releasing here may destroy streams the control thread already dropped.
        scratch_.clear();
    }
}

} // namespace una
