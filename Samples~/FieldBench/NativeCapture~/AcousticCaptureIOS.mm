// Test-only iOS CoreAudio RemoteIO input capture plugin for Unity & native acoustic loopback.
// Configures AVAudioSession (PlayAndRecord | DefaultToSpeaker | ModeMeasurement) and records
// via an independent RemoteIO input unit, subtracting AVAudioSession.inputLatency + sample offset
// from mach_absolute_time() mHostTime.
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <mach/mach_time.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

int64_t MachNowNs() {
    static mach_timebase_info_data_t tb{0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    return static_cast<int64_t>((static_cast<__uint128_t>(mach_absolute_time()) * tb.numer) / tb.denom);
}

int64_t HostTicksToNs(uint64_t ticks) {
    static mach_timebase_info_data_t tb{0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    return static_cast<int64_t>((static_cast<__uint128_t>(ticks) * tb.numer) / tb.denom);
}

struct Det2k {
    static constexpr int kWin = 24;
    double cosTab[kWin]{};
    double sinTab[kWin]{};
    double ring[kWin]{};
    int pos = 0;
    int filled = 0;

    void Init(int rate) {
        pos = 0; filled = 0;
        for (int k = 0; k < kWin; ++k) {
            double ph = 2.0 * 3.14159265358979 * 2000.0 * k / static_cast<double>(rate);
            cosTab[k] = std::cos(ph);
            sinTab[k] = std::sin(ph);
            ring[k] = 0.0;
        }
    }

    double Push(double x) {
        ring[pos] = x;
        pos = (pos + 1) % kWin;
        if (filled < kWin) { ++filled; return 0.0; }
        double c = 0.0, s = 0.0;
        for (int k = 0; k < kWin; ++k) {
            double v = ring[(pos + k) % kWin];
            c += v * cosTab[k];
            s += v * sinTab[k];
        }
        return std::sqrt(c * c + s * s) * (2.0 / kWin);
    }
};

struct State {
    AudioComponentInstance unit = nullptr;
    std::vector<float> buf;
    Det2k det;
    int rate = 48000;
    int ioBufFrames = 128;
    double hwInputLatSec = 0.0;
    double ioBufSec = 0.0;
    double floorSum = 0.0;
    int floorCount = 0;
    int floorSkip = 0;
    std::atomic<int> floorResetReq{0};
    std::atomic<double> noiseFloor{0.002};
    std::atomic<int64_t> armNs{0};
    std::atomic<int> ready{0};
    std::atomic<int64_t> rawNs{0};
    std::atomic<int64_t> hwTsNs{0};
    std::atomic<double> subMs{0.0};
    std::atomic<double> peak2k{0.0};
    std::atomic<double> maxSeen2k{0.0};
} g;

static OSStatus OnInput(void*, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* ts,
                        UInt32 bus, UInt32 nFrames, AudioBufferList*) {
    if (nFrames > g.buf.size()) return noErr;
    AudioBufferList abl{};
    abl.mNumberBuffers = 1;
    abl.mBuffers[0].mNumberChannels = 1;
    abl.mBuffers[0].mDataByteSize = nFrames * sizeof(float);
    abl.mBuffers[0].mData = g.buf.data();
    if (AudioUnitRender(g.unit, flags, ts, bus, nFrames, &abl) != noErr) return noErr;

    const int64_t nowNs = MachNowNs();
    const int64_t blockStartHostNs = (ts && (ts->mFlags & kAudioTimeStampHostTimeValid))
                                         ? HostTicksToNs(ts->mHostTime)
                                         : (nowNs - static_cast<int64_t>(nFrames) * 1000000000LL / g.rate);

    const int64_t armed = g.armNs.load(std::memory_order_acquire);
    if (armed == 0) {
        if (g.floorResetReq.exchange(0, std::memory_order_acq_rel) != 0) {
            g.floorSum = 0.0;
            g.floorCount = 0;
            g.floorSkip = 40;
            g.noiseFloor.store(0.002, std::memory_order_relaxed);
        }
        double pk = 0.0;
        for (UInt32 i = 0; i < nFrames; ++i) {
            double m = g.det.Push(g.buf[i]);
            if (m > pk) pk = m;
        }
        // Skip initial startup/route-switch transient blocks before measuring settled noise floor.
        if (g.floorSkip > 0) {
            --g.floorSkip;
        } else if (g.floorCount < 120) {
            g.floorSum += pk;
            ++g.floorCount;
            g.noiseFloor.store(g.floorSum / g.floorCount, std::memory_order_relaxed);
        }
        return noErr;
    }
    if (g.ready.load(std::memory_order_relaxed) != 0) return noErr;

    const double thresh = std::max(0.010, g.noiseFloor.load(std::memory_order_relaxed) * 4.5);
    double prevMax = g.maxSeen2k.load(std::memory_order_relaxed);
    for (UInt32 i = 0; i < nFrames; ++i) {
        double m = g.det.Push(g.buf[i]);
        if (m > prevMax) {
            prevMax = m;
            g.maxSeen2k.store(m, std::memory_order_relaxed);
        }
        if (m >= thresh) {
            // CoreAudio RemoteIO input mHostTime corresponds to when sample 0 of the rendered buffer
            // arrived at the IO cycle; subtract AVAudioSession.inputLatency to get mic-capsule ADC time.
            const int64_t sampleOffsetNs =
                (static_cast<int64_t>(i) - Det2k::kWin / 2) * 1000000000LL / g.rate;
            const int64_t hwInputLatNs = static_cast<int64_t>(g.hwInputLatSec * 1e9);
            const int64_t hwTs = blockStartHostNs + sampleOffsetNs - hwInputLatNs;
            if (hwTs >= armed) {
                g.rawNs.store(nowNs, std::memory_order_relaxed);
                g.hwTsNs.store(hwTs, std::memory_order_relaxed);
                g.subMs.store((nowNs - hwTs) * 1e-6, std::memory_order_relaxed);
                g.peak2k.store(m, std::memory_order_relaxed);
                g.ready.store(1, std::memory_order_release);
                break;
            }
        }
    }
    return noErr;
}

} // namespace

extern "C" {

int ac_start_with_mode(int useMeasurement, int* outRate, int* outBurst) {
    if (g.unit) return 0;
    AVAudioSession* sess = [AVAudioSession sharedInstance];
    NSError* err = nil;
    [sess setCategory:AVAudioSessionCategoryPlayAndRecord
          withOptions:AVAudioSessionCategoryOptionDefaultToSpeaker | AVAudioSessionCategoryOptionMixWithOthers
                error:&err];
    [sess setMode:(useMeasurement ? AVAudioSessionModeMeasurement : AVAudioSessionModeDefault) error:&err];
    [sess setPreferredSampleRate:48000.0 error:&err];
    [sess setPreferredIOBufferDuration:(128.0 / 48000.0) error:&err];
    [sess setActive:YES error:&err];

    g.rate = static_cast<int>(std::llround(sess.sampleRate > 0 ? sess.sampleRate : 48000.0));
    g.hwInputLatSec = sess.inputLatency;
    g.ioBufSec = sess.IOBufferDuration;
    g.ioBufFrames = static_cast<int>(std::llround(g.ioBufSec * g.rate));

    AudioComponentDescription desc{};
    desc.componentType = kAudioUnitType_Output;
    desc.componentSubType = kAudioUnitSubType_RemoteIO;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;
    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (!comp || AudioComponentInstanceNew(comp, &g.unit) != noErr) return -1;

    UInt32 one = 1, zero = 0;
    AudioUnitSetProperty(g.unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &one, sizeof(one));
    AudioUnitSetProperty(g.unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &zero, sizeof(zero));

    AudioStreamBasicDescription asbd{};
    asbd.mSampleRate = g.rate;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    asbd.mFramesPerPacket = 1;
    asbd.mChannelsPerFrame = 1;
    asbd.mBitsPerChannel = 32;
    asbd.mBytesPerFrame = 4;
    asbd.mBytesPerPacket = 4;
    AudioUnitSetProperty(g.unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &asbd, sizeof(asbd));

    AURenderCallbackStruct cb{};
    cb.inputProc = &OnInput;
    AudioUnitSetProperty(g.unit, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 1, &cb, sizeof(cb));

    g.buf.assign(4096, 0.0f);
    g.det.Init(g.rate);
    g.floorSum = 0.0;
    g.floorCount = 0;
    g.floorSkip = 120; // skip ~320 ms of AudioUnit start / route-switch transient
    g.noiseFloor.store(0.002);
    g.armNs.store(0);
    g.ready.store(0);
    g.maxSeen2k.store(0.0);

    if (AudioUnitInitialize(g.unit) != noErr || AudioOutputUnitStart(g.unit) != noErr) {
        AudioComponentInstanceDispose(g.unit);
        g.unit = nullptr;
        return -2;
    }
    if (outRate) *outRate = g.rate;
    if (outBurst) *outBurst = g.ioBufFrames;
    return 0;
}

int ac_start(int* outRate, int* outBurst) {
    return ac_start_with_mode(0, outRate, outBurst);
}

void ac_arm(int64_t tCallNs) {
    g.ready.store(0, std::memory_order_relaxed);
    g.maxSeen2k.store(0.0, std::memory_order_relaxed);
    g.armNs.store(tCallNs, std::memory_order_release);
}

void ac_disarm() { g.armNs.store(0, std::memory_order_release); }

void ac_reset_floor() {
    g.armNs.store(0, std::memory_order_release);
    g.floorResetReq.store(1, std::memory_order_release);
}

double ac_get_max_seen_2k() { return g.maxSeen2k.load(std::memory_order_relaxed); }

int ac_poll(int64_t* outRawNs, int64_t* outHwTsNs, double* outSubMs, double* outPeak, double* outNoise) {
    if (outNoise) *outNoise = g.noiseFloor.load(std::memory_order_relaxed);
    if (g.ready.load(std::memory_order_acquire) == 0) return 0;
    if (outRawNs) *outRawNs = g.rawNs.load(std::memory_order_relaxed);
    if (outHwTsNs) *outHwTsNs = g.hwTsNs.load(std::memory_order_relaxed);
    if (outSubMs) *outSubMs = g.subMs.load(std::memory_order_relaxed);
    if (outPeak) *outPeak = g.peak2k.load(std::memory_order_relaxed);
    return 1;
}

double ac_get_ios_input_latency_ms() { return g.hwInputLatSec * 1000.0; }
double ac_get_ios_io_buf_ms() { return g.ioBufSec * 1000.0; }

void ac_stop() {
    if (!g.unit) return;
    g.armNs.store(0, std::memory_order_release);
    AudioOutputUnitStop(g.unit);
    AudioUnitUninitialize(g.unit);
    AudioComponentInstanceDispose(g.unit);
    g.unit = nullptr;
}

} // extern "C"
