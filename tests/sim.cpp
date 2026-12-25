// Linux simulation of MicMonitor's clock bridge (src/bridge.h).
// Models a USB mic and a USB DAC on separate, drifting clocks, with
// thread-wakeup jitter, and checks for dropouts, latency and drift tracking.
// Build: g++ -O2 -std=c++17 tests/sim.cpp -o build/sim && ./build/sim
#include "../src/bridge.h"
#include <cstdio>
#include <deque>
#include <random>

struct Scenario {
    const char* name;
    int inRate, outRate, inPeriod, outPeriod;
    double inPpm, outPpm;   // true clock error of each device
    double jitterMs;        // max extra wake-up delay of the app thread
    double safetyMs;
    double stallAtSec;      // one render-thread stall (0 = none)
    double stallMs;
    int halfTaps = 16;
};

struct Result { unsigned underruns, overruns, starve; double latMin, latMax, latAvg, drift, expectDrift; };

Result Run(const Scenario& sc, double seconds = 60.0) {
    Bridge b;
    b.Init(sc.inRate, sc.outRate, sc.inPeriod, sc.outPeriod, sc.halfTaps);
    std::mt19937 rng(1234);
    std::uniform_real_distribution<double> jit(0.0, sc.jitterMs / 1000.0);
    const double inRateTrue = sc.inRate * (1 + sc.inPpm * 1e-6);
    const double outRateTrue = sc.outRate * (1 + sc.outPpm * 1e-6);
    const uint32_t queue = (uint32_t)sc.outPeriod + (uint32_t)(sc.outRate / 1000);

    // device-side render buffer: queue of (value, captureTimeOfImpulse or -1)
    std::deque<float> dev;
    uint64_t capFrame = 0;     // next mic sample index
    uint64_t tick = 0;         // render engine tick counter
    double nextCap = (double)sc.inPeriod / inRateTrue + jit(rng);
    double nextTick = (double)sc.outPeriod / outRateTrue;
    double pendingWake = -1;   // render thread wake time after a tick
    const uint64_t impulseEvery = (uint64_t)sc.inRate / 2;  // 2 impulses/s
    std::deque<double> impulseTimes;  // capture times of impulses in flight
    unsigned starve = 0;
    double latSum = 0, latMin = 1e9, latMax = 0; int latN = 0;
    std::vector<float> buf;
    bool stalled = false;

    for (uint32_t i = 0; i < queue; i++) dev.push_back(0.0f);  // prefill silence

    double now = 0;
    auto topUp = [&]() {
        uint32_t pad = (uint32_t)dev.size();
        if (pad >= queue) return;
        uint32_t want = queue - pad;
        buf.resize(want * 2);
        b.Pull(buf.data(), want, sc.safetyMs, 1.0f, now);
        for (uint32_t i = 0; i < want; i++) dev.push_back(buf[i * 2]);
    };

    while (true) {
        double tNext = std::min(nextCap, std::min(nextTick, pendingWake < 0 ? 1e18 : pendingWake));
        if (tNext > seconds) break;
        now = tNext;
        if (tNext == nextCap) {
            for (int i = 0; i < sc.inPeriod; i++) {
                float v = 0.0f;
                if (capFrame % impulseEvery == impulseEvery / 2) {
                    v = 1.0f;
                    impulseTimes.push_back(capFrame / inRateTrue);
                }
                b.Push(v, v);
                capFrame++;
            }
            b.AfterPush(tNext);
            nextCap = (double)(capFrame + sc.inPeriod) / inRateTrue + jit(rng);
            if (!stalled) topUp();
        } else if (tNext == nextTick) {
            // engine consumes one period; sample k plays at tick time + k/rate
            for (int k = 0; k < sc.outPeriod; k++) {
                float v = 0.0f;
                if (!dev.empty()) { v = dev.front(); dev.pop_front(); }
                else if (k == 0) starve++;
                if (v > 0.5f && !impulseTimes.empty()) {
                    double playT = nextTick + (double)k / outRateTrue;
                    double lat = (playT - impulseTimes.front()) * 1000.0;
                    impulseTimes.pop_front();
                    if (nextTick > 5.0) {  // ignore the settling phase
                        latSum += lat; latN++;
                        latMin = std::min(latMin, lat); latMax = std::max(latMax, lat);
                    }
                }
            }
            tick++;
            double wake = nextTick + jit(rng);
            if (sc.stallAtSec > 0 && nextTick >= sc.stallAtSec && nextTick < sc.stallAtSec + sc.stallMs / 1000.0) {
                stalled = true;
                wake = sc.stallAtSec + sc.stallMs / 1000.0;
            } else stalled = false;
            pendingWake = wake;
            nextTick = (double)((tick + 1) * sc.outPeriod) / outRateTrue;
        } else {
            pendingWake = -1;
            stalled = false;
            topUp();
        }
        // drop impulse markers that were lost (dropouts / resyncs)
        while (!impulseTimes.empty() && tNext - impulseTimes.front() > 0.5) impulseTimes.pop_front();
    }
    Result r;
    r.underruns = b.underruns; r.overruns = b.overruns; r.starve = starve;
    r.latMin = latN ? latMin : -1; r.latMax = latN ? latMax : -1; r.latAvg = latN ? latSum / latN : -1;
    r.drift = b.driftPpm;
    r.expectDrift = (sc.inPpm - sc.outPpm);  // consume faster when the mic clock is fast
    return r;
}

// Frequency response of the music path: feed a sine, measure output level.
double SineGainDb(int inRate, int outRate, int halfTaps, double freq, double ppm) {
    Bridge b;
    b.Init(inRate, outRate, 480, 480, halfTaps);
    const double inTrue = inRate * (1 + ppm * 1e-6);
    double t = 0, phase = 0; uint64_t n = 0;
    std::vector<float> buf(480 * 2);
    double sum = 0; uint64_t cnt = 0;
    for (int blk = 0; blk < 3000; blk++) {           // 30 s of 10 ms blocks
        double tEnd = (blk + 1) * 480.0 / outRate;
        while (n / inTrue < tEnd) {                   // capture side
            for (int i = 0; i < 48; i++, n++) {
                float v = (float)(0.5 * std::sin(phase));
                phase += 2 * M_PI * freq / inRate;
                b.Push(v, v);
            }
            b.AfterPush(n / inTrue);
        }
        t = tEnd;
        b.Pull(buf.data(), 480, 8.0, 1.0f, t);
        if (blk > 1000) for (int i = 0; i < 480; i++) { sum += buf[i * 2] * buf[i * 2]; cnt++; }
    }
    double rms = std::sqrt(sum / cnt);
    return 20 * std::log10(rms / (0.5 / std::sqrt(2.0)));
}

int main() {
    printf("Music path level (64-tap sinc), 0 dB = unchanged:\n");
    int badResp = 0;
    struct R { int in, out; } rates[] = {{48000, 48000}, {44100, 48000}, {48000, 96000}, {96000, 48000}};
    for (auto r : rates) {
        printf("  %5d -> %5d Hz:", r.in, r.out);
        for (double f : {1000.0, 10000.0, 16000.0, 20000.0}) {
            if (f > 0.46 * std::min(r.in, r.out)) continue;
            double g = SineGainDb(r.in, r.out, 32, f, 80);
            printf("  %5.0f Hz %+5.2f dB", f, g);
            if (std::fabs(g) > 0.5) badResp++;
        }
        printf("\n");
    }
    printf("\n");
    const Scenario list[] = {
        {"shared mic 10 ms -> shared DAC 10 ms", 48000, 48000, 480, 480, +60, -40, 2.0, 2, 0, 0},
        {"exclusive mic 3 ms -> shared DAC 10 ms", 48000, 48000, 144, 480, +60, -40, 1.0, 2, 0, 0},
        {"low-latency both 2.67 ms (128 frames)", 48000, 48000, 128, 128, +60, -40, 0.7, 2, 0, 0},
        {"exclusive mic 3 ms, safety 0 ms (no jitter)", 48000, 48000, 144, 480, +60, -40, 0.0, 0, 0, 0},
        {"exclusive mic 3 ms, safety 0 ms (1 ms jitter)", 48000, 48000, 144, 480, +60, -40, 1.0, 0, 0, 0},
        {"exclusive mic 3 ms -> exclusive DAC 3 ms", 48000, 48000, 144, 144, +60, -40, 0.7, 2, 0, 0},
        {"rate change 48k mic -> 44.1k DAC", 48000, 44100, 480, 441, -80, +80, 2.0, 2, 0, 0},
        {"rate change 48k mic -> 96k DAC", 48000, 96000, 144, 960, +200, 0, 1.0, 2, 0, 0},
        {"big clock error (500 ppm)", 48000, 48000, 144, 480, +500, -300, 1.0, 2, 0, 0},
        {"music mode: loopback 10 ms -> excl. DAC 3 ms", 48000, 48000, 480, 144, +40, -40, 3.0, 10, 0, 0, 32},
        {"music mode: 44.1k loopback -> 48k excl. DAC", 44100, 48000, 441, 144, +40, -40, 3.0, 10, 0, 0, 32},
        {"macOS: 64-frame buffers both sides", 48000, 48000, 64, 64, +60, -40, 0.5, 1, 0, 0},
        {"macOS: 32-frame buffers both sides", 48000, 48000, 32, 32, +60, -40, 0.5, 1, 0, 0},
        {"macOS: 128-frame buffers, 44.1k DAC", 48000, 44100, 128, 118, +60, -40, 0.8, 1, 0, 0},
        {"one 40 ms hiccup at 20 s", 48000, 48000, 144, 480, +60, -40, 1.0, 2, 20.0, 40.0},
    };
    printf("%-42s %6s %6s %6s %20s %18s\n", "scenario", "drops", "resync", "starve", "latency min/avg/max", "drift est/true ppm");
    int bad = 0;
    for (const auto& sc : list) {
        Result r = Run(sc);
        printf("%-42s %6u %6u %6u %6.1f/%5.1f/%5.1f ms %8.0f /%6.0f\n", sc.name, r.underruns, r.overruns, r.starve,
               r.latMin, r.latAvg, r.latMax, r.drift, r.expectDrift);
        // A stall, or no safety margin against wake-up jitter, is expected to glitch.
        bool expectGlitch = sc.stallAtSec > 0 || sc.safetyMs < sc.jitterMs;
        if (!expectGlitch && (r.underruns || r.overruns || r.starve)) bad++;
        if (r.latAvg < 0) bad++;
    }
    bad += badResp;
    printf(bad ? "\nFAILED: %d check(s)\n" : "\nAll checks passed.\n", bad);
    return bad ? 1 : 0;
}
