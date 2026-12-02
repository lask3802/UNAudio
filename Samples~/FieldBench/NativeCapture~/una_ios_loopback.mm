// Native iOS CoreAudio RemoteIO physical acoustic loopback benchmark (128f & 64f, 20 trials each).
// Uses UIApplicationMain so iOS FrontBoard never terminates it, configures AVAudioSession
// (PlayAndRecord | DefaultToSpeaker | ModeMeasurement), records via RemoteIO input unit
// with AVAudioSession.inputLatency + mHostTime subtraction, and logs LOOPBACK_JSON.
#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>

#include "Core/Platform.h"
#include "unaudio.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

extern "C" {
int ac_start(int* outRate, int* outBurst);
void ac_arm(int64_t tCallNs);
void ac_disarm();
int ac_poll(int64_t* outRawNs, int64_t* outHwTsNs, double* outSubMs, double* outPeak, double* outNoise);
double ac_get_ios_input_latency_ms();
double ac_get_ios_io_buf_ms();
void ac_stop();
}

namespace {

double Pct(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[static_cast<size_t>(p * (v.size() - 1))];
}

std::vector<uint8_t> MakeBurst2kWav(int rate) {
    const int n = rate / 100; // 10 ms
    const int rise = std::max(1, rate / 2000); // 0.5 ms
    const int fall = std::max(1, rate / 500);  // 2.0 ms
    std::vector<uint8_t> wav(44 + n * 4);
    auto u32 = [&](size_t o, uint32_t v) { std::memcpy(wav.data() + o, &v, 4); };
    auto u16 = [&](size_t o, uint16_t v) { std::memcpy(wav.data() + o, &v, 2); };
    std::memcpy(wav.data(), "RIFF", 4); u32(4, 36 + n * 4);
    std::memcpy(wav.data() + 8, "WAVEfmt ", 8); u32(16, 16); u16(20, 1); u16(22, 2);
    u32(24, rate); u32(28, rate * 4); u16(32, 4); u16(34, 16);
    std::memcpy(wav.data() + 36, "data", 4); u32(40, n * 4);
    auto* pcm = reinterpret_cast<int16_t*>(wav.data() + 44);
    for (int i = 0; i < n; ++i) {
        double env = 1.0;
        if (i < rise) env = 0.5 - 0.5 * std::cos(3.14159265358979 * i / rise);
        else if (i > n - fall) env = 0.5 - 0.5 * std::cos(3.14159265358979 * (n - i) / fall);
        const int16_t s = static_cast<int16_t>(29500.0 * env * std::sin(2.0 * 3.14159265358979 * 2000.0 * i / rate));
        pcm[2 * i] = s;
        pcm[2 * i + 1] = s;
    }
    return wav;
}

void RunOneMode(const char* label, int reqBuf, int trials) {
    AVAudioSession* sess = [AVAudioSession sharedInstance];
    NSError* err = nil;
    [sess setPreferredIOBufferDuration:(static_cast<double>(reqBuf) / 48000.0) error:&err];
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    int capRate = 48000, capBurst = 0;
    const int rc = ac_start(&capRate, &capBurst);
    if (rc != 0) {
        std::printf("IOS_LOOPBACK_ERROR mode=%s ac_start=%d\n", label, rc);
        std::fflush(stdout);
        return;
    }

    una_config cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.device_type = UNA_DEVICE_DEFAULT;
    cfg.buffer_frames = reqBuf;
    if (una_init(&cfg) != UNA_OK) {
        ac_stop();
        std::printf("IOS_LOOPBACK_ERROR mode=%s una_init failed\n", label);
        std::fflush(stdout);
        return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    una_update();
    una_device_info di{};
    una_get_device_info(&di);

    auto wav = MakeBurst2kWav(capRate);
    una_clip_params cp{};
    cp.struct_size = sizeof(cp);
    cp.mode = UNA_LOAD_DECODE;
    una_clip clip = 0;
    una_clip_load_memory(wav.data(), static_cast<int64_t>(wav.size()), &cp, &clip);
    una_clip_info ci{};
    for (int i = 0; i < 1000; ++i) {
        una_clip_get_info(clip, &ci);
        if (ci.state == UNA_CLIP_LOADED) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    std::vector<double> rawMs, hwMs, subMs, repMs, peaks;
    double lastNoise = 0.0;
    for (int t = 0; t < trials; ++t) {
        una_event evBuf[64];
        while (una_poll_events(evBuf, 64) > 0) {}

        const int64_t tCall = una_host_time_ns();
        ac_arm(tCall);

        una_play_params pp{};
        pp.struct_size = sizeof(pp);
        pp.volume = 0.90f;
        pp.pitch = 1.0f;
        una_voice v = 0;
        una_voice_play(clip, &pp, &v);

        int64_t startedDsp = -1;
        int64_t rawNs = 0, hwNs = 0;
        double capSub = 0.0, peak = 0.0;
        bool got = false;
        const int64_t deadline = tCall + 350000000LL;
        while (una_host_time_ns() < deadline) {
            if (startedDsp < 0) {
                const int n = una_poll_events(evBuf, 64);
                for (int k = 0; k < n; ++k) {
                    if (evBuf[k].type == UNA_EVENT_VOICE_STARTED && evBuf[k].handle == v) startedDsp = evBuf[k].dsp_frame;
                }
            }
            if (!got && ac_poll(&rawNs, &hwNs, &capSub, &peak, &lastNoise) == 1) got = true;
            if (got && startedDsp >= 0) break;
            std::this_thread::sleep_for(std::chrono::microseconds(400));
        }
        ac_disarm();

        if (got) {
            rawMs.push_back((rawNs - tCall) * 1e-6);
            hwMs.push_back((hwNs - tCall) * 1e-6);
            subMs.push_back(capSub);
            peaks.push_back(peak);
        }
        if (startedDsp >= 0) {
            una_clock ck{};
            una_get_clock(&ck);
            const double nsPerFrame = ck.frames_per_second > 0.0 ? 1e9 / ck.frames_per_second : (1e9 / di.sample_rate);
            const double presentNs = ck.anchor_host_ns + (startedDsp - ck.anchor_frame) * nsPerFrame;
            repMs.push_back((presentNs - tCall) * 1e-6);
        }
        una_update();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }

    const double iosInputLatMs = ac_get_ios_input_latency_ms();
    const double iosIoBufMs = ac_get_ios_io_buf_ms();
    const double iosOutLatMs = [AVAudioSession sharedInstance].outputLatency * 1000.0;
    ac_stop();
    una_get_device_info(&di);
    una_clip_release(clip);
    una_shutdown();

    std::printf("LOOPBACK_JSON {\"mode\":\"%s\",\"backend\":\"CoreAudio\",\"play_rate\":%d,\"play_period\":%d,"
                "\"play_live_lat_ms\":%.2f,\"ios_out_lat_ms\":%.2f,\"ios_in_lat_ms\":%.2f,\"ios_io_buf_ms\":%.2f,"
                "\"cap_rate\":%d,\"cap_burst\":%d,\"trials\":%d,\"detected\":%zu,"
                "\"noise_2k\":%.4f,\"peak_2k_p50\":%.4f,"
                "\"raw_rt_min_ms\":%.2f,\"raw_rt_p50_ms\":%.2f,\"raw_rt_max_ms\":%.2f,"
                "\"input_sub_p50_ms\":%.2f,"
                "\"hw_ts_min_ms\":%.2f,\"hw_ts_p50_ms\":%.2f,\"hw_ts_p95_ms\":%.2f,\"hw_ts_max_ms\":%.2f,"
                "\"reported_p50_ms\":%.2f}\n",
                label, di.sample_rate, di.buffer_frames,
                di.sample_rate ? di.latency_frames * 1000.0 / di.sample_rate : 0.0,
                iosOutLatMs, iosInputLatMs, iosIoBufMs,
                capRate, capBurst, trials, hwMs.size(),
                lastNoise, Pct(peaks, 0.5),
                Pct(rawMs, 0.0), Pct(rawMs, 0.5), Pct(rawMs, 1.0),
                Pct(subMs, 0.5),
                Pct(hwMs, 0.0), Pct(hwMs, 0.5), Pct(hwMs, 0.95), Pct(hwMs, 1.0),
                Pct(repMs, 0.5));
    std::fflush(stdout);
}

} // namespace

@interface AcousticAppDelegate : UIResponder <UIApplicationDelegate>
@property (strong, nonatomic) UIWindow* window;
@property (strong, nonatomic) UILabel* label;
@end

@implementation AcousticAppDelegate
- (BOOL)application:(UIApplication*)application didFinishLaunchingWithOptions:(NSDictionary*)launchOptions {
    self.window = [[UIWindow alloc] initWithFrame:[UIScreen mainScreen].bounds];
    UIViewController* vc = [[UIViewController alloc] init];
    vc.view.backgroundColor = [UIColor blackColor];
    self.label = [[UILabel alloc] initWithFrame:CGRectInset(vc.view.bounds, 20, 60)];
    self.label.textColor = [UIColor greenColor];
    self.label.numberOfLines = 0;
    self.label.text = @"UNAudio iOS Acoustic Loopback\nRequesting microphone permission...";
    [vc.view addSubview:self.label];
    self.window.rootViewController = vc;
    [self.window makeKeyAndVisible];

    [[AVAudioSession sharedInstance] requestRecordPermission:^(BOOL granted) {
        if (!granted) {
            std::printf("IOS_LOOPBACK_ERROR mic_permission_denied\n");
            std::fflush(stdout);
            dispatch_async(dispatch_get_main_queue(), ^{
                self.label.text = @"Microphone permission DENIED";
            });
            return;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            self.label.text = @"Running RemoteIO 128f + 64f (20 trials each)...";
        });
        std::thread([] {
            RunOneMode("RemoteIO_128f", 128, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            RunOneMode("RemoteIO_64f", 64, 20);
            std::printf("IOS_LOOPBACK_ALL_DONE\n");
            std::fflush(stdout);
            dispatch_async(dispatch_get_main_queue(), ^{
                exit(0);
            });
        }).detach();
    }];
    return YES;
}
@end

int main(int argc, char* argv[]) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([AcousticAppDelegate class]));
    }
}
