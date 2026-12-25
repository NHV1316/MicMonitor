// MicMonitor - low-latency microphone monitoring for Windows (WASAPI)
// engine.h - audio engine: capture from one endpoint, play to another.
#pragma once

#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AudioDevice {
    std::wstring id;
    std::wstring name;
    bool isDefault = false;
};

// eDataFlow: 0 = render (outputs), 1 = capture (inputs)
std::vector<AudioDevice> EnumerateDevices(bool capture);

enum ChannelMode {
    CH_MIX = 0,     // average L+R into mono, sent to both ears
    CH_LEFT = 1,    // input channel 1 only, sent to both ears
    CH_RIGHT = 2,   // input channel 2 only, sent to both ears
    CH_STEREO = 3,  // keep stereo as is (mono input is duplicated)
};

struct EngineConfig {
    std::wstring inputId;
    std::wstring outputId;
    bool exclusiveInput = false;   // exclusive mode on the mic (smaller period)
    bool exclusiveOutput = false;  // exclusive mode on the DAC (blocks other apps!)
    // Call-friendly mode: never take a device in exclusive mode, so Meet, Zoom,
    // Discord etc. can always open the mic and the DAC. Overrides both
    // exclusive options.
    bool callFriendly = true;
    // Music mode: capture everything Windows plays on this other output device
    // (WASAPI loopback) and mix it into the DAC stream. Empty = off.
    std::wstring musicId;
};

struct EngineInfo {
    std::wstring inputDesc;   // e.g. "48000 Hz, 2 ch, 24-bit, exclusive, period 3.00 ms"
    std::wstring outputDesc;
    std::wstring musicDesc;   // empty when music mode is off
    double inPeriodMs = 0;
    double outPeriodMs = 0;
    double outBufferMs = 0;
    double inStreamLatencyMs = 0;
    double outStreamLatencyMs = 0;
    int inRate = 0;
    int outRate = 0;
};

class MonitorEngine {
public:
    MonitorEngine();
    ~MonitorEngine();

    // Starts the audio thread. Returns false and fills err on failure.
    bool Start(const EngineConfig& cfg, HWND notifyWnd, UINT notifyMsg, std::wstring& err);
    void Stop();
    bool Running() const { return running_.load(); }

    // Live controls (safe from any thread)
    void SetGainDb(double db) { gainDb_.store(db); }
    void SetMute(bool m) { mute_.store(m); }
    void SetSafetyMs(double ms) { safetyMs_.store(ms); }
    void SetChannelMode(int m) { channelMode_.store(m); }
    void SetMusicGainDb(double db) { musicGainDb_.store(db); }

    EngineInfo Info();
    // Live statistics
    double FillMs() const { return fillMs_.load(); }
    double TargetMs() const { return targetMs_.load(); }
    double DriftPpm() const { return driftPpm_.load(); }
    unsigned Underruns() const { return underruns_.load(); }
    unsigned Overruns() const { return overruns_.load(); }
    bool MusicPlaying() const { return musicPlaying_.load(); }
    double MusicFillMs() const { return musicFillMs_.load(); }
    double PeakIn() { return peakIn_.exchange(0.0f); }
    // Estimated mic-to-ear software latency in ms (excludes USB/ADC/DAC hardware delay)
    double EstimatedLatencyMs();

private:
    void ThreadMain(EngineConfig cfg);

    std::thread thread_;
    HANDLE stopEvent_ = nullptr;
    HANDLE readyEvent_ = nullptr;
    std::atomic<bool> running_{false};
    HRESULT initResult_ = S_OK;
    std::wstring initError_;

    HWND notifyWnd_ = nullptr;
    UINT notifyMsg_ = 0;

    std::atomic<double> gainDb_{0.0};
    std::atomic<bool> mute_{false};
    std::atomic<double> safetyMs_{2.0};
    std::atomic<int> channelMode_{CH_MIX};
    std::atomic<double> musicGainDb_{0.0};
    std::atomic<bool> musicPlaying_{false};
    std::atomic<double> musicFillMs_{0};

    std::atomic<double> fillMs_{0};
    std::atomic<double> targetMs_{0};
    std::atomic<double> driftPpm_{0};
    std::atomic<unsigned> underruns_{0};
    std::atomic<unsigned> overruns_{0};
    std::atomic<float> peakIn_{0};

    std::mutex infoMutex_;
    EngineInfo info_;
};
