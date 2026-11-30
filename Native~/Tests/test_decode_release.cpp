// A DECODE clip that is released while it is still decoding: the decode goes on only for as
// long as somebody will hear the result. A voice that plays on gets the whole clip; voices
// that were told to stop get what they can still read, and then the decode ends. The tests
// hold and count the background decode with DecodeGate.

#include "TestUtil.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <random>
#include <thread>

using namespace test;

namespace {

float Ramp(int i, int c) { return (c == 0 ? 1.0f : -1.0f) * float(i) * 1e-6f; }
float L(const std::vector<float>& out, int frame) { return out[size_t(frame) * 2]; }

constexpr int kTotal = 600000;
constexpr int kFirstSlice = 8192;   // decoded before READY
constexpr int kBlock = 2048;
constexpr int kRoundsToTheEnd = (kTotal - kFirstSlice + kBlock - 1) / kBlock;   // decoding in order
constexpr int64_t kNoLimit = 1000000;   // rounds: more than the clip has, and counted

una_stats Stats() {
    una_stats s{};
    una_get_stats(&s);
    return s;
}

// Waits until no decode job is left. False after 10 s.
bool WaitNoJob() {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (Stats().decode_jobs != 0) {
        if (std::chrono::steady_clock::now() > until) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
}

una_clip ReadyClip(int flags = 0, const std::vector<uint8_t>* bytes = nullptr) {
    static std::vector<uint8_t> wav;
    if (wav.empty()) wav = MakeWavFloat(48000, 2, kTotal, Ramp);
    una_clip c = LoadClip(bytes ? *bytes : wav, UNA_LOAD_DECODE, UNA_SAMPLE_FLOAT32, flags);
    EXPECT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
    return c;
}

una_voice Play(una_clip c, const una_play_params& p) {
    una_voice v = 0;
    EXPECT_EQ(una_voice_play(c, &p, &v), UNA_OK);
    return v;
}

bool Has(const std::vector<una_event>& ev, int type) {
    for (const auto& e : ev)
        if (e.type == type) return true;
    return false;
}

} // namespace

// Play, then release at once: the usual way to play something once. The clip is decoded to
// its end, as before.
TEST(DecodeRelease, AVoiceThatPlaysOnGetsTheWholeClip) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    Play(c, DefaultPlay());
    std::vector<float> out;
    e.Render(256, &out);
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    EXPECT_GE(gate.Done() - before, kRoundsToTheEnd);   // to the end of the clip
    e.Render(kTotal, &out, 1024);
    for (int i = 0; i < kTotal; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(i, 0)) << i;
    EXPECT_EQ(Stats().starved_frames, 0);
    una_update();
    EXPECT_TRUE(Has(DrainEvents(), UNA_EVENT_CLIP_FREED));
}

// Stopped without a fade, then released, and the mixer has not run since: the voice still
// holds the clip. The decode ends once the little the voice could still read is there; the
// compressed data goes at that point, the PCM when the voice is collected.
TEST(DecodeRelease, AStoppedVoiceDoesNotKeepTheDecodeRunning) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    const una_voice v = Play(c, DefaultPlay());
    e.Render(256);
    ASSERT_EQ(una_voice_stop(v, 0, 0.0f), UNA_OK);
    ASSERT_EQ(una_voice_stop(v, 0, 0.0f), UNA_OK);   // a second stop changes nothing
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    // From frame 255, what the mixer can render before it sees the command (two blocks of
    // 2048 and two buffers of 256) at 8 source frames each: up to frame 37123, 15 rounds.
    EXPECT_EQ(gate.Done() - before, 15);
    una_stats s = Stats();
    EXPECT_EQ(s.live_clips, 1);
    EXPECT_EQ(s.clip_memory_bytes, int64_t(kTotal) * 2 * 4);   // the PCM; the WAV it came from is gone
    EXPECT_FALSE(Has(DrainEvents(), UNA_EVENT_CLIP_LOADED));
    e.Render(256);
    una_update();
    s = Stats();
    EXPECT_EQ(s.live_clips, 0);
    EXPECT_EQ(s.clip_memory_bytes, 0);
    EXPECT_TRUE(Has(DrainEvents(), UNA_EVENT_CLIP_FREED));
}

// The fade of a voice that plays as fast as a voice can, stopped at a later frame: every
// frame it reads is decoded, and the decode still ends far from the end of the clip.
TEST(DecodeRelease, AFadeOutIsHeardToItsEnd) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    una_play_params p = DefaultPlay();
    p.pitch = 7.9f;
    const una_voice v = Play(c, p);
    std::vector<float> out;
    e.Render(256, &out);
    ASSERT_EQ(una_voice_stop(v, e.MixFrame() + 2000, 0.1f), UNA_OK);   // 4800 frames of fade
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    // (2000 + 4800 + 4096 + 512) * 8 source frames from frame 2021: up to frame 93289.
    EXPECT_EQ(gate.Done() - before, 42);
    out.clear();
    e.Render(2000 + 4800 + 256, &out);
    EXPECT_EQ(Stats().starved_frames, 0);
    EXPECT_NE(L(out, 1999), 0.0f);
    EXPECT_NE(L(out, 2000 + 4700), 0.0f);            // still fading
    EXPECT_EQ(L(out, 2000 + 4800 + 100), 0.0f);      // ended
    EXPECT_GT(L(out, 2000 + 2400), Ramp(int(7.9 * (256 + 2000 + 2400)) - 64, 0) * 0.45f);   // half way down the fade
    una_update();
    EXPECT_EQ(Stats().live_clips, 0);
}

// StopAll counts as a stop of every voice; a borrowed source is handed back when the decode ends.
TEST(DecodeRelease, StopAllStopsTheDecodeToo) {
    DecodeGate gate;
    ManualEngine e;
    const std::vector<uint8_t> wav = MakeWavFloat(48000, 2, kTotal, Ramp);
    una_clip c = ReadyClip(UNA_CLIP_FLAG_BORROW, &wav);
    Play(c, DefaultPlay());
    una_play_params p = DefaultPlay();
    p.start_frame = 1000;
    Play(c, p);
    e.Render(256);
    DrainEvents();
    ASSERT_EQ(una_stop_all(0.05f), UNA_OK);   // 2400 frames
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    // (2400 + 4096 + 512) * 8 source frames from frame 1255: up to frame 57323, 24 rounds.
    EXPECT_EQ(gate.Done() - before, 24);
    EXPECT_TRUE(Has(DrainEvents(), UNA_EVENT_CLIP_SOURCE_RELEASED));
    e.Render(2400 + 256);
    EXPECT_EQ(Stats().starved_frames, 0);
    una_update();
    EXPECT_EQ(Stats().live_clips, 0);
}

// One voice is stopped, another plays on: the clip is decoded to its end.
TEST(DecodeRelease, OneVoiceStillPlayingKeepsTheDecodeRunning) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    const una_voice a = Play(c, DefaultPlay());
    una_play_params p = DefaultPlay();
    p.start_frame = 1000;
    Play(c, p);
    e.Render(256);
    ASSERT_EQ(una_voice_stop(a, 0, 0.0f), UNA_OK);
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    EXPECT_GE(gate.Done() - before, kRoundsToTheEnd);   // to the end of the clip
    std::vector<float> out;
    e.Render(kTotal, &out, 1024);
    for (int i = 0; i < kTotal - 1256; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(1256 + i, 0)) << i;
    EXPECT_EQ(Stats().starved_frames, 0);
}

// A voice that has ended is let go of by the release itself: no Update is needed for the
// decode to end.
TEST(DecodeRelease, AVoiceThatEndedIsCollectedByTheRelease) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    una_play_params p = DefaultPlay();
    p.start_frame = kTotal - 1000;
    Play(c, p);
    ASSERT_TRUE(gate.Rounds(2));   // the end of the clip, decoded ahead for this voice
    std::vector<float> out;
    e.Render(2048, &out);
    for (int i = 0; i < 1000; ++i) ASSERT_FLOAT_EQ(L(out, i), Ramp(kTotal - 1000 + i, 0)) << i;
    EXPECT_EQ(L(out, 1000), 0.0f);
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    EXPECT_EQ(gate.Done() - before, 0);
    una_update();
    EXPECT_EQ(Stats().live_clips, 0);
}

// A looping voice sent ahead, then faded out for longer than what is left of the loop: it
// wraps during the fade, into a part the decode in order had not reached. That part is
// decoded before the decode ends.
TEST(DecodeRelease, AFadeOutThatWrapsHasItsLoop) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    una_play_params p = DefaultPlay();
    p.start_frame = 300000;
    p.loop = 1;
    p.loop_start = 100000;
    p.loop_end = 301000;
    const una_voice v = Play(c, p);
    ASSERT_TRUE(gate.Rounds(2));
    std::vector<float> out;
    e.Render(256, &out);
    ASSERT_EQ(una_voice_stop(v, 0, 0.5f), UNA_OK);   // 24000 frames; the loop ends 744 frames on
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    // In order from 12288 up to the part decoded ahead at 299008: 140 rounds, not 289.
    EXPECT_EQ(gate.Done() - before, 140);
    out.clear();
    e.Render(24000 + 256, &out);
    EXPECT_EQ(Stats().starved_frames, 0);
    const int wrap = 301000 - 300256;   // output frame at which the voice is back at loop_start
    const float gain = 1.0f - float(wrap + 5000) / 24000.0f;
    EXPECT_NEAR(L(out, wrap + 5000), Ramp(100000 + 5000, 0) * gain, 1e-4f);
    EXPECT_EQ(L(out, 24000 + 100), 0.0f);
    una_update();
    EXPECT_EQ(Stats().live_clips, 0);
}

// A voice that catches up with a start time in the past begins further on than where it was
// told to start; stopped and released before the mixer has seen it, it still has its frames.
TEST(DecodeRelease, AVoiceThatCatchesUpHasItsFramesToo) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    e.Render(96000);   // the clock is at two seconds
    una_play_params p = DefaultPlay();
    p.flags = UNA_PLAY_CATCH_UP;
    p.start_dsp_frame = 96000 - 60000;   // it should have started 60000 frames ago
    const una_voice v = Play(c, p);
    ASSERT_EQ(una_voice_stop(v, 0, 0.05f), UNA_OK);
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    // (60000 + 2400 + 4096 + 512) * 8 source frames from the start: up to frame 536068.
    EXPECT_EQ(gate.Done() - before, 258);
    std::vector<float> out;
    e.Render(2400 + 256, &out);
    EXPECT_EQ(Stats().starved_frames, 0);
    EXPECT_NEAR(L(out, 1200), Ramp(60000 + 1200, 0) * 0.5f, 1e-4f);   // half way down the fade, 60000 frames in
    una_update();
    EXPECT_EQ(Stats().live_clips, 0);
}

// A voice that is fading out is told to stop again with a longer fade, by itself or with every
// other voice. What it can still read was settled by the first stop, and the decode of the rest
// ends with the release: the longer fade must not begin, or it would be a fade of silence.
TEST(DecodeRelease, AFadeOutCannotBeMadeLongerByAnotherStop) {
    for (int all = 0; all < 2; ++all) {
        DecodeGate gate;
        ManualEngine e;
        una_clip c = ReadyClip();
        const una_voice v = Play(c, DefaultPlay());
        e.Render(256);
        ASSERT_TRUE(gate.Rounds(20));   // in order to frame 49152
        ASSERT_EQ(una_voice_stop(v, 0, 0.02f), UNA_OK);   // 960 frames
        ASSERT_EQ(all ? una_stop_all(2.0f) : una_voice_stop(v, 0, 2.0f), UNA_OK);   // 96000 frames
        ASSERT_EQ(una_clip_release(c), UNA_OK);
        const int64_t before = gate.Done();
        gate.Allow(kNoLimit);
        ASSERT_TRUE(WaitNoJob());
        EXPECT_LT(gate.Done() - before, 20) << all;   // not to the end of the clip
        std::vector<float> out;
        e.Render(96000 + 256, &out);
        EXPECT_EQ(Stats().starved_frames, 0) << all;
        EXPECT_NE(L(out, 900), 0.0f) << all;        // still in the first fade
        EXPECT_EQ(L(out, 960 + 64), 0.0f) << all;   // which ended when it was meant to
        EXPECT_EQ(una_voice_get_state(v), UNA_VOICE_ENDED) << all;
        una_update();
        EXPECT_EQ(Stats().live_clips, 0) << all;
    }
}

// The other way round still works: a second stop with a shorter fade ends the voice sooner.
TEST(DecodeRelease, AFadeOutCanBeMadeShorterByAnotherStop) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    const una_voice v = Play(c, DefaultPlay());
    e.Render(256);
    ASSERT_EQ(una_voice_stop(v, 0, 2.0f), UNA_OK);
    e.Render(256);
    ASSERT_EQ(una_voice_stop(v, 0, 0.02f), UNA_OK);
    std::vector<float> out;
    e.Render(2048, &out);
    EXPECT_NE(L(out, 900), 0.0f);
    EXPECT_EQ(L(out, 960 + 64), 0.0f);
    EXPECT_EQ(una_voice_get_state(v), UNA_VOICE_ENDED);
    gate.Open();
    ASSERT_EQ(una_clip_release(c), UNA_OK);
}

// A seek the mixer has not applied yet when the stop is queued: the voice's timeline still
// says it is where it was. Nothing is worked out from it then; the clip is decoded to its end.
TEST(DecodeRelease, ASeekQueuedBeforeTheStopIsHeard) {
    for (int scheduled = 0; scheduled < 2; ++scheduled) {
        DecodeGate gate;
        ManualEngine e;
        una_clip c = ReadyClip();
        const una_voice v = Play(c, DefaultPlay());
        e.Render(256);
        ASSERT_TRUE(gate.Rounds(20));   // in order to frame 49152
        const int64_t now = e.MixFrame();
        // At once, or at a frame in the future with the stop after it.
        ASSERT_EQ(una_voice_seek(v, 400000, scheduled ? now + 512 : 0), UNA_OK);
        ASSERT_EQ(una_voice_stop(v, scheduled ? now + 1024 : 0, 0.02f), UNA_OK);
        ASSERT_EQ(una_clip_release(c), UNA_OK);
        const int64_t before = gate.Done();
        gate.Allow(kNoLimit);
        ASSERT_TRUE(WaitNoJob());
        // Every frame of the clip: 98 rounds from the target to the end next to as many in
        // order, then the rest of the way to the target in order (171 in all; 1 without this).
        EXPECT_GE(gate.Done() - before, 150) << scheduled;
        std::vector<float> out;
        e.Render(1024 + 960 + 256, &out);
        EXPECT_EQ(Stats().starved_frames, 0) << scheduled;
        const int at = scheduled ? 700 : 100;          // a frame after the seek, in or before the fade
        const int src = 400000 + at - (scheduled ? 512 : 0);
        if (scheduled) EXPECT_FLOAT_EQ(L(out, at), Ramp(src, 0));   // before the fade begins at 1024
        else EXPECT_NEAR(L(out, at), Ramp(src, 0) * (1.0f - float(at) / 960.0f), 2e-3f);
        una_update();
        EXPECT_EQ(Stats().live_clips, 0) << scheduled;
    }
}

// A voice sent somewhere else after it was told to stop, while the clip is not released yet:
// what was worked out at the stop no longer holds, so the whole clip is kept.
TEST(DecodeRelease, ASeekAfterTheStopBeforeTheReleaseIsHeard) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    const una_voice v = Play(c, DefaultPlay());
    e.Render(256);
    ASSERT_TRUE(gate.Rounds(20));
    ASSERT_EQ(una_voice_stop(v, e.MixFrame() + 4096, 0.02f), UNA_OK);
    e.Render(256);
    ASSERT_EQ(una_voice_seek(v, 400000, 0), UNA_OK);
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    EXPECT_GE(gate.Done() - before, 150);   // every frame of the clip, as in the test above
    std::vector<float> out;
    e.Render(4096 + 960 + 256, &out);
    EXPECT_EQ(Stats().starved_frames, 0);
    EXPECT_FLOAT_EQ(L(out, 1000), Ramp(401000, 0));
}

// A new loop region queued just before the stop is not in the mixer yet either.
TEST(DecodeRelease, ALoopQueuedBeforeTheStopKeepsTheWholeClip) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    const una_voice v = Play(c, DefaultPlay());
    e.Render(256);
    ASSERT_EQ(una_voice_set_loop(v, 1, 100000, 200000), UNA_OK);
    ASSERT_EQ(una_voice_stop(v, 0, 0.02f), UNA_OK);
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    EXPECT_GE(gate.Done() - before, kRoundsToTheEnd - 2);
    e.Render(960 + 256);
    EXPECT_EQ(Stats().starved_frames, 0);
}

// A voice one frame past the end of its loop region (a seek put it there) does not wrap: it
// plays on towards the end of the clip, and that is what has to be decoded for its fade.
TEST(DecodeRelease, AVoicePastItsLoopEndPlaysOn) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    una_play_params p = DefaultPlay();
    p.loop = 1;
    p.loop_start = 1000;
    p.loop_end = 8192;
    const una_voice v = Play(c, p);
    e.Render(256);
    ASSERT_EQ(una_voice_pause(v, 0), UNA_OK);
    ASSERT_EQ(una_voice_seek(v, 8193, 0), UNA_OK);
    e.Render(8192);   // the seek is applied, and long enough ago to be in the timeline for sure
    ASSERT_EQ(una_voice_stop(v, e.MixFrame() + 1000, 0.02f), UNA_OK);
    ASSERT_EQ(una_voice_resume(v, 0), UNA_OK);
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    EXPECT_LT(gate.Done() - before, 40);   // (1000 + 960 + 4096 + 512) * 8 frames from 8192: far from the end
    std::vector<float> out;
    e.Render(2000 + 256, &out);
    EXPECT_EQ(Stats().starved_frames, 0);
    EXPECT_FLOAT_EQ(L(out, 500), Ramp(8193 + 500, 0));
}

// The release collects the ended voices of the clip it releases, not those of other clips:
// their handles stay ENDED until the next update, as before.
TEST(DecodeRelease, TheReleaseLeavesTheVoicesOfOtherClipsToUpdate) {
    DecodeGate gate;
    ManualEngine e;
    una_clip a = ReadyClip();
    una_clip b = ReadyClip();
    const una_voice va = Play(a, DefaultPlay());
    const una_voice vb = Play(b, DefaultPlay());
    e.Render(256);
    ASSERT_EQ(una_voice_stop(va, 0, 0.0f), UNA_OK);
    ASSERT_EQ(una_voice_stop(vb, 0, 0.0f), UNA_OK);
    e.Render(256);
    ASSERT_EQ(una_voice_get_state(va), UNA_VOICE_ENDED);
    ASSERT_EQ(una_clip_release(b), UNA_OK);
    EXPECT_EQ(una_voice_get_state(va), UNA_VOICE_ENDED);
    EXPECT_EQ(una_voice_get_state(vb), UNA_VOICE_INVALID);
    una_update();
    EXPECT_EQ(una_voice_get_state(va), UNA_VOICE_INVALID);
    gate.Open();
    ASSERT_EQ(una_clip_release(a), UNA_OK);
}

// The same with a seek scheduled so far ahead that the mixer's write head is long past the
// frame of the call when the stop is queued, and the seek still waits for its frame.
TEST(DecodeRelease, ASeekScheduledWellAheadOfTheStopIsHeard) {
    DecodeGate gate;
    ManualEngine e;
    una_clip c = ReadyClip();
    const una_voice v = Play(c, DefaultPlay());
    e.Render(256);
    ASSERT_TRUE(gate.Rounds(45));   // in order to frame 100352
    const int64_t now = e.MixFrame();
    ASSERT_EQ(una_voice_seek(v, 400000, now + 6000), UNA_OK);
    e.Render(4352);   // more than two blocks later, the seek is not applied yet
    ASSERT_EQ(una_voice_stop(v, now + 6500, 0.02f), UNA_OK);
    ASSERT_EQ(una_clip_release(c), UNA_OK);
    const int64_t before = gate.Done();
    gate.Allow(kNoLimit);
    ASSERT_TRUE(WaitNoJob());
    EXPECT_GE(gate.Done() - before, 100);   // every frame of the clip (146 rounds; 0 without the rule)
    std::vector<float> out;
    e.Render(6000 - 4352 + 500 + 960 + 256, &out);
    EXPECT_EQ(Stats().starved_frames, 0);
    EXPECT_FLOAT_EQ(L(out, 6000 - 4352 + 300), Ramp(400300, 0));   // after the seek, before the fade
}

// Clips loaded, played, stopped in every way and released while a real-time device mixes and
// the workers decode them a little at a time. For the sanitizer builds; what is checked is
// that the engine comes back to nothing.
TEST(DecodeRelease, ChurnOnARealTimeDevice) {
    DecodeGate gate;
    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_NULL;
    cfg.sample_rate = 48000;
    cfg.buffer_frames = 128;
    cfg.max_voices = 32;
    ASSERT_EQ(una_init(&cfg), UNA_OK);
    const std::vector<uint8_t> wav = MakeWavPcm(48000, 2, 400000, 16, [](int i, int c) { return float((i * (c + 3)) % 2001 - 1000) / 4096.0f; });
    std::atomic<bool> stop{false};
    std::thread feeder([&] {   // a few rounds every fraction of a millisecond: clips stay half decoded for a while
        while (!stop.load()) {
            gate.Allow(6);
            std::this_thread::sleep_for(std::chrono::microseconds(300));
        }
    });
    std::mt19937 rng(11);
    for (int k = 0; k < 60; ++k) {
        una_clip c = LoadClip(wav, UNA_LOAD_DECODE, k % 2 ? UNA_SAMPLE_INT16 : UNA_SAMPLE_FLOAT32);
        ASSERT_EQ(WaitClip(c, UNA_CLIP_READY), UNA_CLIP_READY);
        una_voice voices[3] = {0, 0, 0};
        const int count = 1 + rng() % 3;
        for (int i = 0; i < count; ++i) {
            una_play_params p = DefaultPlay();
            p.start_frame = rng() % 3 ? 0 : rng() % 400000;
            p.pitch = rng() % 4 ? 1.0f : 3.0f;
            p.loop = rng() % 5 == 0;
            ASSERT_EQ(una_voice_play(c, &p, &voices[i]), UNA_OK);
        }
        if (rng() % 2) std::this_thread::sleep_for(std::chrono::microseconds(rng() % 3000));
        switch (rng() % 5) {
            case 0: break;                                             // released while they play on
            case 1: una_stop_all(0.02f); break;
            case 2: for (int i = 0; i < count; ++i) una_voice_stop(voices[i], 0, 0.0f); break;
            case 3: for (int i = 0; i < count; ++i) una_voice_stop(voices[i], 0, 0.01f * float(rng() % 4)); break;
            default: una_voice_stop(voices[0], 0, 0.02f); break;       // the others play on
        }
        if (rng() % 3 == 0) una_voice_seek(voices[rng() % count], rng() % 400000, 0);
        ASSERT_EQ(una_clip_release(c), UNA_OK);
        if (rng() % 4 == 0) una_stop_all(0.0f);
        if (k % 4 == 0) {
            una_update();
            DrainEvents();
        }
    }
    una_stop_all(0.0f);
    una_stats s{};
    for (int i = 0; i < 2000; ++i) {
        una_update();
        DrainEvents();
        una_get_stats(&s);
        if (s.live_clips == 0 && s.decode_jobs == 0 && s.active_voices == 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    stop = true;
    feeder.join();
    EXPECT_EQ(s.live_clips, 0);
    EXPECT_EQ(s.decode_jobs, 0);
    EXPECT_EQ(s.active_voices, 0);
    EXPECT_EQ(s.clip_memory_bytes, 0);
    EXPECT_EQ(s.dropped_commands, 0);
    una_shutdown();
}
