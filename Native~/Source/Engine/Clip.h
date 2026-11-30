#pragma once
// Clip = loaded audio data shared by any number of voices.
//
// Lifetime: `refs` counts the API owner, every voice slot that plays it, every
// in-flight worker job and every Stream reading it (a Stream may outlive its voice
// slot on the stream thread). Only the control thread deletes a clip (in
// Engine::CollectClips) once the owner released it and refs reached zero; the
// audio thread never touches the count.

#include "../Decode/DecodePipeline.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace una {

class UnityBundle;

/// Unit in which a DECODE clip records what was decoded ahead of the frames decoded in order.
constexpr int64_t kDecodeBlock = DecodePipeline::kChunk;

struct Clip {
    uint32_t handle = 0;

    std::atomic<int> refs{1};
    std::atomic<bool> released{false};
    std::atomic<int> state{0};          // una_clip_state
    std::atomic<int> error{0};
    std::atomic<int> priority{0};

    // What is left to decode once the owner released the clip (DECODE mode). Written by the
    // control thread under the engine mutex, read by the worker.
    //   listeners  voices playing it that were not told to stop: one of them needs the whole clip;
    //   stopLo/Hi  the frames [stopLo, stopHi) the voices that were told to stop can still read.
    std::atomic<int> listeners{0};
    std::atomic<int64_t> stopLo{INT64_MAX};
    std::atomic<int64_t> stopHi{0};

    // Load request (immutable after creation)
    int requestedMode = 0;              // una_load_mode as asked for
    // una_load_mode in effect. A worker replaces UNA_LOAD_AUTO with its choice before state
    // becomes READY (release); immutable afterwards, like the format fields below.
    int mode = 0;
    int sampleFormat = 0;               // una_sample_format
    int flags = 0;
    int targetRate = 0;
    std::string path;                   // file load
    std::shared_ptr<UnityBundle> bundle; // bundle load: dropped by the worker once the bank is read
    int bundleIndex = -1;
    std::vector<uint8_t> owned;         // copied / file bytes
    const uint8_t* src = nullptr;       // == owned.data() or borrowed memory
    size_t srcSize = 0;
    bool borrowed = false;

    // Format — written by the worker before state becomes READY (release),
    // immutable afterwards.
    int channels = 0;
    int sourceChannels = 0;
    int sourceRate = 0;
    int storedRate = 0;
    int64_t totalFrames = 0;
    int64_t sourceFrames = 0;           // at sourceRate; lets stream decoders skip counting

    // PCM (DECODE mode): interleaved, allocated once, never moved.
    //
    // What is decoded is published in two parts, and a frame published as decoded is never
    // written again (voices read it without a lock):
    //   decodedFrames  frames decoded from the start of the clip without a gap;
    //   aheadBits      one bit per kDecodeBlock frames, set for a whole block that was decoded
    //                  out of order because a voice was sent there (a seek, a start position)
    //                  before the decode in order got to it. Allocated with the PCM, before
    //                  READY; aheadBlocks counts the bits set, so a reader skips them at 0.
    void* pcm = nullptr;
    size_t pcmBytes = 0;
    std::atomic<int64_t> decodedFrames{0};
    std::unique_ptr<std::atomic<uint64_t>[]> aheadBits;
    int64_t blockCount = 0;             // blocks in totalFrames; immutable once READY
    std::atomic<int64_t> aheadBlocks{0};
    std::atomic<int64_t> memoryBytes{0};

    /// A frame a voice was sent to, or was found waiting at, that may not be decoded yet;
    /// -1 when there is none. Written by the control and audio threads, taken by the worker.
    std::atomic<int64_t> seekHint{-1};

    // Worker-only decode state. `pipeline` decodes in order and never seeks; `aheadPipeline`
    // (opened on the first hint) is the one sent to where a voice waits.
    std::unique_ptr<DecodePipeline> pipeline;
    std::unique_ptr<DecodePipeline> aheadPipeline;
    int64_t headPos = 0;                // frames `pipeline` has produced
    int64_t headLimit = -1;             // where the first part decoded ahead of `headPos` begins; -1: not looked up
    int64_t aheadPos = -1;              // frame `aheadPipeline` decodes next (a block start); -1: idle
    bool aheadOff = false;              // this clip decodes in order only

    ~Clip();
    void FreeSource();

    bool AheadBit(int64_t block) const {
        return (aheadBits[static_cast<size_t>(block >> 6)].load(std::memory_order_acquire) >> (block & 63)) & 1u;
    }
    /// Length of the run of frames from `frame` on that are all decoded (`decoded` true) or all
    /// not decoded yet, at most `max`. DECODE clips from READY on; `frame` in [0, totalFrames),
    /// `max` > 0. Any thread; what a reader is told is decoded stays so.
    int64_t Span(int64_t frame, int64_t max, bool& decoded) const;
};

} // namespace una
