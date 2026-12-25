// Two-thread stress test for src/bridge.h (as on macOS, where capture and
// playback run on separate audio threads). Run with ThreadSanitizer:
//   g++ -O1 -g -std=c++17 -fsanitize=thread tests/threads.cpp -o threads -pthread && ./threads
#include "../src/bridge.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

static double Now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

int main() {
    const int rate = 48000, period = 64;
    Bridge b;
    b.Init(rate, rate, period, period, 16);
    std::atomic<bool> stop{false};
    std::atomic<unsigned long long> produced{0};
    // Feed a ramp so the consumer can check that samples arrive in order.
    std::thread producer([&] {
        double next = Now();
        unsigned long long n = 0;
        while (!stop) {
            next += (double)period / rate;
            std::this_thread::sleep_until(std::chrono::steady_clock::time_point(
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(next))));
            for (int i = 0; i < period; i++, n++) {
                float v = (float)((n % 1000) / 1000.0);
                b.Push(v, -v);
            }
            b.AfterPush(Now());
            produced = n;
        }
    });
    std::vector<float> out(period * 2);
    double next = Now();
    unsigned pulls = 0;
    double t0 = Now();
    float maxAbs = 0;
    while (Now() - t0 < 5.0) {
        next += (double)period / rate * (1.0 + 120e-6);  // playback clock 120 ppm slow
        std::this_thread::sleep_until(std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(next))));
        b.Pull(out.data(), period, 4.0, 1.0f, Now());
        for (float v : out) maxAbs = std::max(maxAbs, std::fabs(v));
        pulls++;
    }
    stop = true;
    producer.join();
    printf("pulls %u, produced %llu frames, dropouts %u, resyncs %u, fill %.2f ms (target %.2f), peak %.2f\n",
           pulls, (unsigned long long)produced, b.underruns, b.overruns, b.fillMs, b.targetMs, maxAbs);
    bool ok = maxAbs > 0.5f && maxAbs < 1.2f;
    printf(ok ? "OK\n" : "FAILED\n");
    return ok ? 0 : 1;
}
