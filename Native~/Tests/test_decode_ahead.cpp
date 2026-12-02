// A DECODE clip that is still decoding: a voice sent ahead of the decode (a seek, a start
// position) has that part decoded first, and nothing a voice was told is decoded is written
// again. The tests hold the background decode with DecodeService::testRounds, so that what is
// decoded when is not a matter of timing.

#include "TestUtil.h"

#include "Bundle/UnityBundle.h"
#include "Decode/DecodePipeline.h"
#include "Decode/Fsb.h"
#include "Engine/Engine.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <random>
#include <thread>

using namespace test;

namespace {

// Each frame encodes its own index so output can be checked frame-exactly (below full scale
// for the 600000 frames used here: the output is clamped).
float Ramp(int i, int c) { return (c == 0 ? 1.0f : -1.0f) * float(i) * 1e-6f; }
float L(const std::vector<float>& out, int frame) { return out[size_t(frame) * 2]; }

constexpr int kFirstSlice = 8192;   // decoded before READY
constexpr int kBlock = 2048;

una_clip_info Info(una_clip c) {
    una_clip_info info{};
    una_clip_get_info(c, &info);
    return info;
}

int64_t Starved() {
    una_stats s{};
    una_get_stats(&s);
    return s.starved_frames;
}

una_voice Play(una_clip c, int64_t startFrame = 0) {
    una_play_params p = DefaultPlay();
    p.start_frame = startFrame;
    una_voice v = 0;
    EXPECT_EQ(una_voice_play(c, &p, &v), UNA_OK);
    return v;
}

// Plays the whole clip from its start and returns what was mixed.
std::vector<float> RenderWhole(ManualEngine& e, una_clip c) {
    const una_voice v = Play(c);
    std::vector<float> out;
    e.Render(static_cast<int>(Info(c).total_frames) + 512, &out, 1024);
    una_voice_stop(v, 0, 0);
    return out;
}

void SetOggChecksum(uint8_t* page, size_t size) {
    std::memset(page + 22, 0, 4);
    uint32_t crc = 0;
    for (size_t i = 0; i < size; ++i) {
        crc ^= uint32_t(page[i]) << 24;
        for (int k = 0; k < 8; ++k) crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
    }
    for (int i = 0; i < 4; ++i) page[22 + i] = uint8_t(crc >> (8 * i));
}

} // namespace

TEST(DecodeAhead, ASeekIsServedBeforeTheDecodeInOrderGetsThere) {
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000, target = 300000;
    una_clip c = LoadClip(MakeWavFloat(48000, 2, total, Ramp));
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    ASSERT_EQ(Info(c).decoded_frames, kFirstSlice);

    const una_voice v = Play(c);
    std::vector<float> out;
    e.Render(256, &out);
    ASSERT_EQ(una_voice_seek(v, target, 0), UNA_OK);
    ASSERT_TRUE(gate.Rounds(3));

    // Three rounds: three chunks in order, and three blocks where the voice was sent.
    EXPECT_EQ(Info(c).state, UNA_CLIP_READY);
    EXPECT_EQ(Info(c).decoded_frames, kFirstSlice + 3 * kBlock);
    const int64_t starved = Starved();
    out.clear();
    e.Render(1024, &out);
    for (int i = 0; i < 1024; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(target + i, 0)) << i;
    EXPECT_EQ(Starved(), starved);

    // Round after round, across the point where a worker hands the clip back to the queue.
    ASSERT_TRUE(gate.Rounds(40));
    EXPECT_EQ(Info(c).state, UNA_CLIP_READY);
    EXPECT_EQ(Info(c).decoded_frames, kFirstSlice + 43 * kBlock);
    out.clear();
    e.Render(40 * kBlock, &out, 512);
    for (int i = 0; i < 40 * kBlock; i += 7) ASSERT_FLOAT_EQ(L(out, i), Ramp(target + 1024 + i, 0)) << i;
    EXPECT_EQ(Starved(), starved);

    // The rest is decoded as before, and the whole clip is what a decode in order makes of it.
    una_voice_stop(v, 0, 0);
    e.Render(256);
    gate.Open();
    ASSERT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    EXPECT_EQ(Info(c).decoded_frames, total);
    out = RenderWhole(e, c);
    for (int i = 0; i < total; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(i, 0)) << i;
    for (int i = 0; i < total; i += 997) ASSERT_FLOAT_EQ(out[size_t(i) * 2 + 1], Ramp(i, 1)) << i;
    EXPECT_EQ(Starved(), starved);
    una_clip_release(c);
}

TEST(DecodeAhead, AVoiceStartedInTheMiddleIsServedToo) {
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000, start = 450123;
    una_clip c = LoadClip(MakeWavPcm(48000, 1, total, 16, [](int i, int) { return float((i * 7) % 20001 - 10000) / 32768.0f; }),
                          UNA_LOAD_DECODE, UNA_SAMPLE_INT16);
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    const una_voice v = Play(c, start);
    ASSERT_TRUE(gate.Rounds(2));
    EXPECT_LT(Info(c).decoded_frames, start);
    const int64_t starved = Starved();
    std::vector<float> out;
    e.Render(2048, &out);
    for (int i = 0; i < 2048; ++i) ASSERT_NEAR(L(out, i), float(((start + i) * 7) % 20001 - 10000) / 32768.0f, 1e-6f) << i;
    EXPECT_EQ(Starved(), starved);
    una_voice_stop(v, 0, 0);
    una_clip_release(c);
}

// A voice playing behind the decode in order must not pay for another one being served ahead.
TEST(DecodeAhead, TheVoiceBehindTheDecodeInOrderKeepsItsLead) {
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000, target = 400000;
    una_clip c = LoadClip(MakeWavFloat(48000, 2, total, Ramp));
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    const int64_t starved = Starved();
    const una_voice a = Play(c);
    const una_voice b = Play(c, target);
    una_voice_set_pan(a, -1.0f, 0);
    una_voice_set_pan(b, 1.0f, 0);
    // Two rounds, for the voice sent ahead to have what it starts with; from then on both
    // voices play as much as a round decodes.
    ASSERT_TRUE(gate.Rounds(2));
    std::vector<float> out;
    for (int round = 0; round < 40; ++round) {
        ASSERT_TRUE(gate.Rounds(1));
        e.Render(kBlock, &out, 256);
    }
    EXPECT_EQ(Starved(), starved);
    for (int i = 0; i < 40 * kBlock; i += 61) {
        ASSERT_NE(out[size_t(i) * 2], 0.0f) << i;       // voice a, hard left (frame 0 aside)
        ASSERT_NE(out[size_t(i) * 2 + 1], 0.0f) << i;   // voice b, hard right
        if (i == 0) i = 1 - 61;
    }
    una_stop_all(0);
    una_clip_release(c);
}

// The worker serves one place ahead at a time. What it decoded where it was before stays
// decoded, and a voice that runs out there is served again.
TEST(DecodeAhead, TwoVoicesSentToDifferentPlaces) {
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000, first = 200000, second = 400000;
    una_clip c = LoadClip(MakeWavFloat(48000, 2, total, Ramp));
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);

    const una_voice a = Play(c, first);
    ASSERT_TRUE(gate.Rounds(3));   // [198656, 204800) for a
    una_voice_pause(a, 0);
    e.Render(256);
    const una_voice b = Play(c, second);
    ASSERT_TRUE(gate.Rounds(3));   // [399360, 405504) for b
    int64_t starved = Starved();
    std::vector<float> out;
    e.Render(1024, &out);
    for (int i = 0; i < 1024; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(second + i, 0)) << i;
    EXPECT_EQ(Starved(), starved);
    una_voice_stop(b, 0, 0);
    una_voice_resume(a, 0);
    out.clear();
    e.Render(204800 - first, &out, 256);   // a plays what was decoded for it, to its last frame
    for (int i = 0; i < 204800 - first; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(first + i, 0)) << i;
    EXPECT_EQ(Starved(), starved);

    // a runs out: silence, counted, and the worker is told where it waits.
    out.clear();
    e.Render(256, &out);
    EXPECT_EQ(L(out, 0), 0.0f);
    EXPECT_EQ(Starved(), starved + 256);
    ASSERT_TRUE(gate.Rounds(4));
    starved = Starved();
    out.clear();
    e.Render(1024, &out);
    for (int i = 0; i < 1024; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(204800 + 256 + i, 0)) << i;
    EXPECT_EQ(Starved(), starved);

    una_stop_all(0);
    e.Render(256);
    gate.Open();
    ASSERT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    out = RenderWhole(e, c);
    for (int i = 0; i < total; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(i, 0)) << i;
    una_clip_release(c);
}

// Whatever the source and the stored format, a clip part of which was decoded ahead ends up
// bit for bit the clip a decode in order makes.
TEST(DecodeAhead, TheClipIsTheSameAsDecodedInOrder) {
    const char* files[] = {"tone_48k_stereo_3s.ogg", "tone_44k_mono_2s.ogg", "mp3_44k_stereo_vbr.mp3", "mp3_48k_id3.mp3",
                           "mp3_22k_mono.mp3",       "flac_48k_stereo_16.flac", "flac_44k_mono_24.flac", "flac_48k_51.flac"};
    for (const char* file : files) {
        const std::vector<uint8_t> bytes = ReadFixture(file);
        ASSERT_FALSE(bytes.empty()) << file;
        for (int rate : {48000, 44100}) {
            for (int format : {UNA_SAMPLE_FLOAT32, UNA_SAMPLE_INT16}) {
                SCOPED_TRACE(std::string(file) + " rate " + std::to_string(rate) + " format " + std::to_string(format));
                auto run = [&](bool ahead, std::vector<float>* part, int64_t* start) {
                    std::unique_ptr<DecodeGate> gate;
                    if (ahead) gate = std::make_unique<DecodeGate>();
                    ManualEngine e(rate);
                    una_clip c = LoadClip(bytes, UNA_LOAD_DECODE, format);
                    if (ahead) {
                        EXPECT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
                        *start = Info(c).total_frames * 3 / 5;
                        const una_voice v = Play(c, *start);
                        EXPECT_TRUE(gate->Rounds(4));
                        EXPECT_LT(Info(c).decoded_frames, *start);
                        const int64_t starved = Starved();
                        e.Render(1024, part);
                        EXPECT_EQ(Starved(), starved);   // decoded ahead, or it would be silence
                        una_voice_stop(v, 0, 0);
                        e.Render(256);
                        gate->Open();
                    }
                    EXPECT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
                    std::vector<float> out = RenderWhole(e, c);
                    una_clip_release(c);
                    return out;
                };
                std::vector<float> part;
                int64_t start = 0;
                const std::vector<float> inOrder = run(false, nullptr, nullptr);
                const std::vector<float> withAhead = run(true, &part, &start);
                ASSERT_EQ(inOrder.size(), withAhead.size());
                ASSERT_EQ(std::memcmp(inOrder.data(), withAhead.data(), inOrder.size() * sizeof(float)), 0);
                ASSERT_EQ(part.size(), size_t(2048));
                ASSERT_EQ(std::memcmp(part.data(), inOrder.data() + size_t(start) * 2, part.size() * sizeof(float)), 0);
            }
        }
    }
}

// A source in which the second pipeline cannot seek (damaged data; here the test makes every
// seek fail) is decoded in order only: the voice sent ahead waits as it did before there was
// decoding ahead, and the clip comes out whole.
TEST(DecodeAhead, AClipThatCannotSeekIsDecodedInOrder) {
    struct FailSeeks {
        FailSeeks() { una::DecodeService::testFailAheadSeek.store(true); }
        ~FailSeeks() { una::DecodeService::testFailAheadSeek.store(false); }
    } fail;
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000;
    una_clip c = LoadClip(MakeWavFloat(48000, 2, total, Ramp));
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    const int64_t starved = Starved();
    const una_voice v = Play(c, total / 2);
    ASSERT_TRUE(gate.Rounds(4));
    std::vector<float> out;
    e.Render(256, &out);
    EXPECT_EQ(L(out, 100), 0.0f);
    EXPECT_EQ(Starved(), starved + 256);
    EXPECT_EQ(Info(c).state, UNA_CLIP_READY);
    EXPECT_EQ(Info(c).decoded_frames, kFirstSlice + 4 * kBlock);
    una_voice_stop(v, 0, 0);
    e.Render(256);
    gate.Open();
    ASSERT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    out = RenderWhole(e, c);
    for (int i = 0; i < total; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(i, 0)) << i;
    una_clip_release(c);
}

// Parts were decoded ahead in two places; from then on no seek succeeds. The decode in order
// reads through those parts (it has no pipeline to continue with behind them) without
// writing them again, and the clip comes out whole.
TEST(DecodeAhead, PartsDecodedAheadAreReadThroughWhenNoPipelineCanContinueBehindThem) {
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000;
    una_clip c = LoadClip(MakeWavFloat(48000, 2, total, Ramp));
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    const una_voice a = Play(c, 200000);
    ASSERT_TRUE(gate.Rounds(3));
    const una_voice b = Play(c, 400000);
    ASSERT_TRUE(gate.Rounds(3));
    std::vector<float> out;
    e.Render(512, &out);   // both are heard: a + b, frame by frame
    for (int i = 0; i < 512; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(200000 + i, 0) + Ramp(400000 + i, 0)) << i;
    una_voice_stop(a, 0, 0);
    una_voice_stop(b, 0, 0);
    e.Render(256);
    una::DecodeService::testFailAheadSeek.store(true);
    gate.Open();
    const int state = WaitClip(c, UNA_CLIP_LOADED);
    una::DecodeService::testFailAheadSeek.store(false);
    ASSERT_EQ(state, UNA_CLIP_LOADED);
    out = RenderWhole(e, c);
    for (int i = 0; i < total; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(i, 0)) << i;
    una_clip_release(c);
}

namespace {
struct FailAhead {
    explicit FailAhead(std::atomic<bool>& flag) : flag_(flag) { flag_.store(true); }
    ~FailAhead() { flag_.store(false); }
    std::atomic<bool>& flag_;
};
}  // namespace

// The second pipeline cannot be opened (here the test says so): as with a source that cannot
// seek, the voice sent ahead waits for the decode in order and the clip comes out whole.
TEST(DecodeAhead, AClipWhoseSecondPipelineCannotBeOpenedIsDecodedInOrder) {
    FailAhead fail(una::DecodeService::testFailAheadOpen);
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000;
    una_clip c = LoadClip(MakeWavFloat(48000, 2, total, Ramp));
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    const int64_t starved = Starved();
    const una_voice v = Play(c, total / 2);
    ASSERT_TRUE(gate.Rounds(4));
    std::vector<float> out;
    e.Render(256, &out);
    EXPECT_EQ(L(out, 100), 0.0f);
    EXPECT_EQ(Starved(), starved + 256);
    EXPECT_EQ(Info(c).decoded_frames, kFirstSlice + 4 * kBlock);
    una_voice_stop(v, 0, 0);
    e.Render(256);
    gate.Open();
    ASSERT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    out = RenderWhole(e, c);
    for (int i = 0; i < total; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(i, 0)) << i;
    una_clip_release(c);
}

// A read of the second pipeline fails in the middle of a part. The block it was decoding is
// not handed to voices, what was decoded ahead before it stays, nothing more is decoded
// ahead, and the decode in order makes the clip whole.
TEST(DecodeAhead, AReadThatFailsAheadLeavesTheRestToTheDecodeInOrder) {
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000, target = 300000;
    const int partStart = (target - 4) / kBlock * kBlock;   // the block the target (and its history) is in
    una_clip c = LoadClip(MakeWavFloat(48000, 2, total, Ramp));
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    const una_voice v = Play(c, target);
    ASSERT_TRUE(gate.Rounds(2));   // two blocks ahead
    {
        FailAhead fail(una::DecodeService::testFailAheadRead);
        ASSERT_TRUE(gate.Rounds(1));   // the third is read and not published
    }
    ASSERT_TRUE(gate.Rounds(2));   // in order only from here on, though reads work again
    EXPECT_EQ(Info(c).decoded_frames, kFirstSlice + 5 * kBlock);
    const int have = partStart + 2 * kBlock - target;   // frames from the target on that were decoded ahead
    const int64_t starved = Starved();
    std::vector<float> out;
    const int rendered = have / 256 * 256 + 512;
    e.Render(rendered, &out);
    for (int i = 0; i < have - 256; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(target + i, 0)) << i;
    EXPECT_EQ(L(out, have + 300), 0.0f);
    EXPECT_EQ(Starved() - starved, rendered - have);   // the third block is not there for the voice
    ASSERT_TRUE(gate.Rounds(3));   // the mixer said where the voice waits; nobody decodes there
    out.clear();
    e.Render(256, &out);
    EXPECT_EQ(L(out, 100), 0.0f);
    EXPECT_EQ(Info(c).decoded_frames, kFirstSlice + 8 * kBlock);
    una_voice_stop(v, 0, 0);
    e.Render(256);
    gate.Open();
    ASSERT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    out = RenderWhole(e, c);
    for (int i = 0; i < total; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(i, 0)) << i;
    una_clip_release(c);
}

// The second pipeline runs into a part it decoded earlier and cannot seek to behind it:
// decoding ahead ends there, both parts stay, and the decode in order does the rest.
TEST(DecodeAhead, ASeekThatFailsBehindAnEarlierPartEndsDecodingAhead) {
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000, first = 150 * kBlock + 100, second = 148 * kBlock + 100;
    una_clip c = LoadClip(MakeWavFloat(48000, 2, total, Ramp));
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    const una_voice a = Play(c, first);
    ASSERT_TRUE(gate.Rounds(3));   // blocks 150 to 152
    const una_voice b = Play(c, second);
    ASSERT_TRUE(gate.Rounds(1));   // block 148
    {
        FailAhead fail(una::DecodeService::testFailAheadSeek);
        ASSERT_TRUE(gate.Rounds(1));   // block 149, then the seek to block 153 fails
    }
    ASSERT_TRUE(gate.Rounds(2));
    EXPECT_EQ(Info(c).decoded_frames, kFirstSlice + 7 * kBlock);
    const int64_t starved = Starved();
    std::vector<float> out;
    e.Render(512, &out);   // both are heard: a + b, frame by frame
    for (int i = 0; i < 512; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(first + i, 0) + Ramp(second + i, 0)) << i;
    EXPECT_EQ(Starved(), starved);
    una_voice_stop(a, 0, 0);
    una_voice_stop(b, 0, 0);
    e.Render(256);
    const una_voice behind = Play(c, 153 * kBlock + 100);   // not decoded ahead any more
    ASSERT_TRUE(gate.Rounds(2));
    out.clear();
    e.Render(256, &out);
    EXPECT_EQ(L(out, 100), 0.0f);
    una_voice_stop(behind, 0, 0);
    e.Render(256);
    gate.Open();
    ASSERT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    out = RenderWhole(e, c);
    for (int i = 0; i < total; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(i, 0)) << i;
    una_clip_release(c);
}

// The decode in order comes to a part decoded ahead while the second pipeline is idle (it
// went on to the end of the clip), and the seek that would let that pipeline go on behind
// the part fails: the decode in order reads through the part without writing it again.
TEST(DecodeAhead, ASeekThatFailsWhereTheDecodeInOrderMeetsAPartIsReadThrough) {
    DecodeGate gate;
    ManualEngine e;
    const int total = 600000;
    una_clip c = LoadClip(MakeWavFloat(48000, 2, total, Ramp));
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    const una_voice a = Play(c, 100 * kBlock + 100);
    ASSERT_TRUE(gate.Rounds(3));   // blocks 100 to 102
    const una_voice b = Play(c, total - 3 * kBlock);
    ASSERT_TRUE(gate.Rounds(6));   // the last four blocks of the clip: the second pipeline is idle
    EXPECT_EQ(Info(c).state, UNA_CLIP_READY);
    una_voice_stop(a, 0, 0);
    una_voice_stop(b, 0, 0);
    e.Render(256);
    {
        FailAhead fail(una::DecodeService::testFailAheadSeek);
        ASSERT_TRUE(gate.Rounds(96));   // the decode in order gets to block 100 and through the part
    }
    EXPECT_GE(Info(c).decoded_frames, 103 * kBlock);
    EXPECT_EQ(Info(c).state, UNA_CLIP_READY);
    // Decoding ahead has ended for this clip: a voice sent ahead now waits for the decode in order.
    const int64_t starved = Starved();
    const una_voice later = Play(c, 200 * kBlock + 100);
    ASSERT_TRUE(gate.Rounds(2));
    std::vector<float> out;
    e.Render(256, &out);
    EXPECT_EQ(L(out, 100), 0.0f);
    EXPECT_EQ(Starved() - starved, 256);
    una_voice_stop(later, 0, 0);
    e.Render(256);
    gate.Open();
    ASSERT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    out = RenderWhole(e, c);
    for (int i = 0; i < total; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(i, 0)) << i;
    una_clip_release(c);
}

// The audio thread of a real-time device reads the clip while the workers decode it in two
// places and the voices are sent somewhere else again and again. For the sanitizer builds:
// nothing here can be checked by ear (the Null device discards what is mixed).
// Every voice loops: the test runs in real time, and how long it runs depends on the
// platform (std::this_thread::sleep_for(1 ms) sleeps about 15.6 ms on Windows), so a voice
// that does not loop and lands near the end of the clip can play out before its next seek.
TEST(DecodeAhead, SeeksWhileTheClipDecodesOnARealTimeDevice) {
    DecodeGate gate;
    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_NULL;
    cfg.sample_rate = 48000;
    cfg.buffer_frames = 128;
    cfg.max_voices = 16;
    ASSERT_EQ(una_init(&cfg), UNA_OK);
    const int total = 2000000;
    una_clip c = LoadClip(MakeWavPcm(48000, 2, total, 16, [](int i, int c) { return float((i * (c + 3)) % 2001 - 1000) / 4096.0f; }),
                          UNA_LOAD_DECODE, UNA_SAMPLE_INT16);
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    std::mt19937 rng(7);
    std::vector<una_voice> voices;
    for (int i = 0; i < 4; ++i) {
        una_play_params p = DefaultPlay();
        p.start_frame = rng() % total;
        p.pitch = i < 2 ? 1.0f : 0.7f + 0.3f * i;   // two of them through the interpolating kernels
        p.loop = true;
        una_voice v = 0;
        ASSERT_EQ(una_voice_play(c, &p, &v), UNA_OK);
        voices.push_back(v);
    }
    // 400 rounds decode 1.6 million frames at most: the clip is still decoding at the end.
    for (int step = 0; step < 100; ++step) {
        ASSERT_TRUE(gate.Rounds(4));
        ASSERT_EQ(una_voice_seek(voices[rng() % voices.size()], rng() % total, 0), UNA_OK);
        if (step % 10 == 0) {
            una_update();
            DrainEvents();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(Info(c).state, UNA_CLIP_READY);
    gate.Open();
    ASSERT_EQ(WaitClip(c, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    EXPECT_EQ(Info(c).decoded_frames, total);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    una_stats st{};
    una_get_stats(&st);
    EXPECT_EQ(st.dropped_commands, 0);
    EXPECT_EQ(st.active_voices, 4);
    una_stop_all(0.0f);
    una_clip_release(c);
    una_shutdown();
}

// What decoding ahead rests on, for the clips of an AssetBundle (too short for the engine to
// decode any of them ahead): a pipeline that seeks and reads gives the samples of one that
// read up to there.
TEST(DecodeAhead, BundleClipsDecodeTheSameAfterASeek) {
    int checked = 0;
    for (const char* file : {"bundles/linux_lz4.bundle", "bundles/android_lz4.bundle"}) {
        int error = 0;
        const auto bundle = una::UnityBundle::Open(una::OpenFileSource(FixturePath(file).c_str(), 0, 0), error);
        ASSERT_TRUE(bundle) << file << " " << error;
        for (size_t i = 0; i < bundle->Clips().size(); ++i) {
            std::vector<uint8_t> bank, standard;
            ASSERT_EQ(bundle->ReadClip(static_cast<int>(i), bank), UNA_OK);
            if (una::IsFsb5(bank.data(), bank.size())) {
                const int rc = una::ConvertFsb5(bank.data(), bank.size(), standard);
                ASSERT_GE(rc, 0);
                if (rc > 0) bank.swap(standard);
            }
            for (int targetRate : {0, 48000}) {
                SCOPED_TRACE(std::string(file) + " " + bundle->Clips()[i].name + " rate " + std::to_string(targetRate));
                una::DecodePipeline inOrder, seeking;
                ASSERT_EQ(inOrder.Open(bank.data(), bank.size(), targetRate), UNA_OK);
                ASSERT_EQ(seeking.Open(bank.data(), bank.size(), targetRate, inOrder.SourceFrames()), UNA_OK);
                const int ch = inOrder.StoredChannels();
                const int64_t total = inOrder.TotalFrames();
                std::vector<float> ref[2];
                for (int c = 0; c < ch; ++c) ref[c].resize(size_t(total));
                for (int64_t done = 0; done < total;) {
                    float* pl[2] = {ref[0].data() + done, ch > 1 ? ref[1].data() + done : nullptr};
                    const int n = inOrder.Read(pl, static_cast<int>(std::min<int64_t>(2048, total - done)));
                    ASSERT_GT(n, 0);
                    done += n;
                }
                for (int64_t at : {total / 2, total / 3, int64_t{1}, total - 100}) {
                    ASSERT_TRUE(seeking.Seek(at));
                    std::vector<float> got[2];
                    for (int c = 0; c < ch; ++c) got[c].resize(size_t(total - at));
                    for (int64_t done = 0; done < total - at;) {
                        float* pl[2] = {got[0].data() + done, ch > 1 ? got[1].data() + done : nullptr};
                        const int n = seeking.Read(pl, static_cast<int>(std::min<int64_t>(2048, total - at - done)));
                        ASSERT_GT(n, 0);
                        done += n;
                    }
                    for (int c = 0; c < ch; ++c)
                        ASSERT_EQ(std::memcmp(got[c].data(), ref[c].data() + at, size_t(total - at) * sizeof(float)), 0) << "channel " << c << " from " << at;
                }
                ++checked;
            }
        }
    }
    EXPECT_GE(checked, 20);
}
