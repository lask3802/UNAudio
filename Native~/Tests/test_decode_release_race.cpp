// A voice is told to stop before the mixer has taken its Play, after the mixer's write head has
// moved on, and its clip is released. What the clip still decodes for it is counted from where
// the voice starts, not from where the timeline VoicePlay predicted would have it by then.
//
// This is the test of the review that found it (197783f..0de69ce). It needs a second thread
// in a callback long enough for a Play to be queued while it mixes, so it depends on timing:
// an attempt in which the Play did not get there tests nothing, and is tried again; a test in
// which no attempt got there is skipped, not passed.

#include "TestUtil.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using namespace test;

namespace {

float Ramp(int i, int c) { return (c == 0 ? 1.0f : -1.0f) * (0.1f + float(i % 997) * 1e-4f); }

una_stats Stats() {
    una_stats s{};
    una_get_stats(&s);
    return s;
}

bool WaitNoDecodeJob() {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (Stats().decode_jobs != 0) {
        if (std::chrono::steady_clock::now() > until) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
}

struct Outcome {
    bool reached = false;   // the Play was queued inside a callback, after its commands were taken
    int64_t starved = -1;   // frames the fade-out found undecoded
};

// `below`: how many frames before the part decoded ahead the stopped voice starts.
void Attempt(int below, Outcome* outcome) {
    constexpr int kTotal = 600000, kBlock = 2048, kPart = 150;
    DecodeGate gate;
    ManualEngine e(48000, 256, 128);
    static const std::vector<uint8_t> wav = MakeWavFloat(48000, 2, kTotal, Ramp);
    una_clip c = LoadClip(wav, UNA_LOAD_DECODE, UNA_SAMPLE_FLOAT32, 0);
    ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    const std::vector<uint8_t> sfx = MakeWavFloat(48000, 2, 4000, Ramp);
    una_clip s = LoadClip(sfx, UNA_LOAD_DECODE, UNA_SAMPLE_FLOAT32, 0);
    ASSERT_EQ(WaitClip(s, UNA_CLIP_LOADED), UNA_CLIP_LOADED);
    // Work for the mixer, so that a callback takes long enough for a Play to be queued in it.
    for (int i = 0; i < 110; ++i) {
        una_play_params p = DefaultPlay();
        p.loop = 1;
        p.pitch = 1.37f;
        p.volume = 0.01f;
        una_voice v = 0;
        ASSERT_EQ(una_voice_play(s, &p, &v), UNA_OK);
    }
    // A first voice is sent ahead, heard and ended: blocks kPart.. stay decoded ahead of the
    // decode in order.
    una_play_params p1 = DefaultPlay();
    p1.start_frame = int64_t(kPart) * kBlock + 100;
    una_voice v1 = 0;
    ASSERT_EQ(una_voice_play(c, &p1, &v1), UNA_OK);
    ASSERT_TRUE(gate.Rounds(40));
    e.Render(4096, nullptr, 2048);
    ASSERT_EQ(una_voice_stop(v1, 0, 0.0f), UNA_OK);
    e.Render(2048, nullptr, 2048);

    std::atomic<int> where{0};   // 0 before the callback, 1 inside it, 2 after it
    std::atomic<bool> go{false};
    std::atomic<int> renderFailed{0};
    std::thread render([&] {
        std::vector<float> buf(2048 * 2);
        where.store(1);
        if (una_render(buf.data(), 2048, 2) < 0) renderFailed.fetch_add(1);
        where.store(2);
        while (!go.load()) std::this_thread::yield();
        for (int i = 0; i < 8; ++i) {
            if (una_render(buf.data(), 2048, 2) < 0) renderFailed.fetch_add(1);
        }
    });
    while (where.load() == 0) {}
    std::this_thread::sleep_for(std::chrono::microseconds(150));
    // The voice starts `below` frames before the part decoded ahead; nothing there is decoded.
    una_play_params p2 = DefaultPlay();
    p2.start_frame = int64_t(kPart) * kBlock - below;
    una_voice v2 = 0;
    const int rcPlay = una_voice_play(c, &p2, &v2);
    const bool inside = where.load() == 1;
    while (where.load() != 2) {}
    // The callback is over. Still PENDING: its block took its commands before the Play was
    // queued. And the timeline VoicePlay predicted begins before the write head of now: the
    // Play read the head before that block moved it on.
    const bool pending = una_voice_get_state(v2) == UNA_VOICE_PENDING;
    una_voice_timing predicted{};
    const int rcTiming = una_voice_get_timing(v2, 0, &predicted);
    const bool headMovedOn = rcTiming == UNA_OK && predicted.seg_dsp_frame < e.MixFrame();
    const int64_t before = Stats().starved_frames;
    const int rcStop = una_voice_stop(v2, 0, 0.05f);   // 2400 frames of fade
    const int rcRelease = una_clip_release(c);
    gate.Open();
    const bool idle = WaitNoDecodeJob();
    go.store(true);
    render.join();
    outcome->reached = inside && pending && headMovedOn;
    outcome->starved = Stats().starved_frames - before;
    EXPECT_EQ(rcPlay, UNA_OK);
    EXPECT_EQ(rcStop, UNA_OK);
    EXPECT_EQ(rcRelease, UNA_OK);
    EXPECT_TRUE(idle);
    EXPECT_EQ(renderFailed.load(), 0);
    una_clip_release(s);
}

void StoppedBeforeItsPlayWasTaken(int below) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        Outcome o;
        Attempt(below, &o);
        if (::testing::Test::HasFatalFailure()) return;
        if (!o.reached) continue;
        EXPECT_EQ(o.starved, 0) << "the fade-out read frames the release left undecoded (attempt " << attempt << ")";
        return;
    }
    GTEST_SKIP() << "in 5 attempts no Play was queued inside a callback and left for the next: nothing was tested";
}

}  // namespace

// The voice starts 1000 frames before the part decoded ahead: less than the callback it was
// queued in. Counted from the predicted timeline, the range began inside that part and the
// decode ended with the first 1000 frames of the fade-out undecoded.
TEST(DecodeReleaseRace, AStopBeforeThePlayIsTakenCountsFromWhereTheVoiceStarts) { StoppedBeforeItsPlayWasTaken(1000); }

// 3000 frames before it, more than a callback (2048 frames at rate 1) away: never went wrong.
TEST(DecodeReleaseRace, AStopBeforeThePlayIsTakenFurtherBack) { StoppedBeforeItsPlayWasTaken(3000); }
