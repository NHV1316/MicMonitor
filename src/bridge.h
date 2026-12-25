// MicMonitor - bridge.h
// Platform-neutral core: ring buffer + adaptive resampler (windowed sinc) that joins two
// audio devices running on separate clocks. Used by the Windows engine
// (one thread), the macOS engine (capture and playback on two different
// audio threads) and the Linux tests in tests/.
//
// Threading: Push()/AfterPush() may run on one thread and Pull() on another
// (single producer, single consumer). Nothing else is shared.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include <cstdint>
#include <vector>

class Bridge {
public:
    // halfTaps: half length of the windowed-sinc interpolator. 16 (32 taps) is
    // plenty for a voice monitor; 32 (64 taps) keeps music flat to ~20 kHz.
    void Init(int inRate, int outRate, int inPeriodFrames, int outPeriodFrames, int halfTaps = 16) {
        inRate_ = inRate;
        outRate_ = outRate;
        inPeriod_ = inPeriodFrames;
        outPeriod_ = outPeriodFrames;
        baseStep_ = (double)inRate / outRate;
        size_t cap = 1;
        while (cap < (size_t)inRate) cap <<= 1;  // >= 1 second
        cap_ = cap;
        mask_ = cap - 1;
        ring_.assign(cap * 2, 0.0f);
        H_ = std::max(4, std::min(64, halfTaps));
        // Keep the passband as wide as possible (flat to ~20 kHz even from a
        // 44.1 kHz source); when lowering the rate, cut below the new Nyquist.
        BuildKernel(outRate >= inRate ? 0.49 : 0.47 * (double)outRate / inRate);
        wlocal_ = (uint64_t)H_;  // frames before rpos are silence (filter history)
        wpos_.store(wlocal_);
        rpos_.store(wlocal_);
        resync_.store(false);
        lastArrival_.store(0.0);
        haveArrival_.store(false);
        frac_ = 0.0;
        priming_ = true;
        filtInit_ = false;
        integPpm_ = 0.0;
        gain_ = 0.0f;
        underruns = overruns = 0;
    }

    // Capture side: append one stereo frame.
    inline void Push(float l, float r) {
        float* d = &ring_[(wlocal_ & mask_) * 2];
        d[0] = l;
        d[1] = r;
        wlocal_++;
    }
    // Call after each captured packet, with the current time in seconds.
    void AfterPush(double nowSec) {
        // Publish the new frames (release: the ring data is visible first).
        wpos_.store(wlocal_, std::memory_order_release);
        lastArrival_.store(nowSec, std::memory_order_release);
        haveArrival_.store(true, std::memory_order_release);
        // Playback side stalled for most of a second: ask it to skip ahead.
        if (wlocal_ - rpos_.load(std::memory_order_acquire) > cap_ / 2) resync_.store(true);
    }

    // Render side: produce `want` interleaved stereo frames at the output rate.
    // targetGain is linear (0 when muted); it is smoothed over ~5 ms.
    // nowSec must use the same clock as AfterPush().
    void Pull(float* outStereo, uint32_t want, double safetyMs, float targetGain, double nowSec) {
        std::fill(outStereo, outStereo + (size_t)want * 2, 0.0f);
        double safetyFrames = safetyMs * inRate_ / 1000.0;
        double chunk = outPeriod_ * baseStep_;
        // The mic hands over audio in packets, so the raw fill jumps by a whole
        // packet depending on where we are between two packets. Add the audio
        // captured since the last packet ("in flight") to get a smooth figure
        // that tracks true delay, whatever the phase between the two clocks.
        uint64_t wpos = wpos_.load(std::memory_order_acquire);
        uint64_t rpos = rpos_.load(std::memory_order_relaxed);
        if (resync_.exchange(false)) {
            rpos = wpos - (uint64_t)(inPeriod_ + chunk + 2 * H_);
            frac_ = 0.0;
            overruns++;
        }
        double inFlight = 0.0;
        if (haveArrival_.load(std::memory_order_acquire))
            inFlight = std::max(0.0, std::min(3.0 * inPeriod_, (nowSec - lastArrival_.load(std::memory_order_acquire)) * inRate_));
        // Wanted (smoothed) fill just before a render pull: one render chunk,
        // one full mic packet (worst-case phase), interpolation look-ahead and
        // the user's safety margin for scheduling jitter.
        double target = chunk + inPeriod_ + (double)H_ + 2.0 + safetyFrames;
        targetMs = target * 1000.0 / inRate_;
        double fill = (double)(wpos - rpos) - frac_ + inFlight;

        if (priming_ && fill >= target) {
            // Start (or restart after a dropout) exactly at the target fill,
            // dropping any extra so we don't begin with added delay.
            if (fill > target + 1.0) {
                uint64_t skip = (uint64_t)(fill - target);
                rpos += skip;
                fill -= (double)skip;
            }
            priming_ = false;
            filtInit_ = false;
        }
        if (!priming_) {
            double overLimit = target + std::max(0.030 * inRate_, 2.0 * inPeriod_ + chunk);
            if (fill > overLimit) {  // far behind (e.g. after a stall): jump to target
                uint64_t skip = (uint64_t)(fill - target);
                rpos += skip;
                fill -= (double)skip;
                filtInit_ = false;
                overruns++;
            }
            double dt = (double)want / outRate_;
            if (!filtInit_) { filt_ = fill; filtInit_ = true; }
            double alpha = std::min(1.0, dt / 0.25);
            filt_ += (fill - filt_) * alpha;
            double errMs = (filt_ - target) * 1000.0 / inRate_;
            // PI control of the resampling ratio. The P part reacts within a few
            // seconds; the slow I part learns the constant clock difference.
            if (std::fabs(errMs) < 3.0) integPpm_ += 20.0 * errMs * dt;
            integPpm_ = std::max(-2000.0, std::min(2000.0, integPpm_));
            double corrPpm = 300.0 * errMs + integPpm_;
            corrPpm = std::max(-4000.0, std::min(4000.0, corrPpm));
            driftPpm = integPpm_;
            double corr = corrPpm * 1e-6;
            double step = baseStep_ * (1.0 + corr);

            for (uint32_t i = 0; i < want; i++) {
                if (wpos - rpos < (uint64_t)H_ + 1) {  // ran dry
                    underruns++;
                    priming_ = true;
                    break;
                }
                Interp(rpos, frac_, &outStereo[i * 2]);
                frac_ += step;
                while (frac_ >= 1.0) { frac_ -= 1.0; rpos++; }
            }
        }
        rpos_.store(rpos, std::memory_order_release);
        fillMs = fill * 1000.0 / inRate_;

        float gt = priming_ ? 0.0f : targetGain;
        const float k = 1.0f - std::exp(-1.0f / (0.005f * outRate_));
        for (uint32_t i = 0; i < want; i++) {
            gain_ += (gt - gain_) * k;
            outStereo[i * 2] *= gain_;
            outStereo[i * 2 + 1] *= gain_;
        }
    }

    bool Priming() const { return priming_; }

    // stats (read by the engine after each Pull)
    double fillMs = 0, targetMs = 0, driftPpm = 0;
    unsigned underruns = 0, overruns = 0;

private:
    static double BesselI0(double x) {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 50; k++) {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
            if (term < 1e-12 * sum) break;
        }
        return sum;
    }

    // Polyphase table of a Kaiser-windowed sinc low-pass. cutoff is in cycles
    // per input sample (0.5 = Nyquist). Row p holds the taps for a fractional
    // position of p / kPhases; rows are normalised to unity gain.
    void BuildKernel(double cutoff) {
        const int taps = 2 * H_;
        const double beta = 7.0, i0b = BesselI0(beta);
        table_.assign((size_t)(kPhases + 1) * taps, 0.0f);
        for (int p = 0; p <= kPhases; p++) {
            double t = (double)p / kPhases;
            double sum = 0.0;
            float* row = &table_[(size_t)p * taps];
            for (int k = 0; k < taps; k++) {
                double d = (double)(k - (H_ - 1)) - t;  // distance from the output point
                double r = d / H_;
                double w = (r * r < 1.0) ? BesselI0(beta * std::sqrt(1.0 - r * r)) / i0b : 0.0;
                double x = 2.0 * cutoff * d;
                double sinc = std::fabs(x) < 1e-9 ? 1.0 : std::sin(M_PI * x) / (M_PI * x);
                double v = 2.0 * cutoff * sinc * w;
                row[k] = (float)v;
                sum += v;
            }
            for (int k = 0; k < taps; k++) row[k] = (float)(row[k] / sum);
        }
    }

    // Interpolated stereo frame at position rpos_ + t (0 <= t < 1).
    inline void Interp(uint64_t rpos, double t, float* outLR) const {
        const int taps = 2 * H_;
        double pp = t * kPhases;
        int p = (int)pp;
        if (p >= kPhases) p = kPhases - 1;
        float a = (float)(pp - p);
        const float* r0 = &table_[(size_t)p * taps];
        const float* r1 = r0 + taps;
        uint64_t base = rpos - (uint64_t)(H_ - 1);
        float l = 0.0f, r = 0.0f;
        for (int k = 0; k < taps; k++) {
            float c = r0[k] + (r1[k] - r0[k]) * a;
            const float* f = &ring_[((base + k) & mask_) * 2];
            l += c * f[0];
            r += c * f[1];
        }
        outLR[0] = l;
        outLR[1] = r;
    }

    static const int kPhases = 256;
    int H_ = 16;
    std::vector<float> table_;
    int inRate_ = 48000, outRate_ = 48000, inPeriod_ = 480, outPeriod_ = 480;
    double baseStep_ = 1.0;
    size_t cap_ = 0;
    uint64_t mask_ = 0;
    std::vector<float> ring_;
    uint64_t wlocal_ = 1;                 // producer only
    std::atomic<uint64_t> wpos_{1};       // published by producer
    std::atomic<uint64_t> rpos_{1};       // published by consumer
    std::atomic<bool> resync_{false};
    double frac_ = 0.0;
    bool priming_ = true;
    double filt_ = 0.0, integPpm_ = 0.0;
    bool filtInit_ = false;
    float gain_ = 0.0f;
    std::atomic<double> lastArrival_{0.0};
    std::atomic<bool> haveArrival_{false};
};
