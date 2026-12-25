// MicMonitor - low-latency microphone monitoring for Windows (WASAPI)
// engine.cpp - capture from the mic endpoint, play to the DAC endpoint.
//
// Design
//  * One MMCSS "Pro Audio" thread runs both streams, event driven.
//  * Mic: WASAPI shared mode with the smallest engine period the driver
//    offers (IAudioClient3), or exclusive mode for the smallest device period.
//  * DAC: WASAPI shared mode (so music and other apps keep playing) with the
//    smallest engine period, and only ~1 period queued instead of a full buffer.
//  * The two USB devices run on separate clocks, so a small ring buffer sits
//    between them and an adaptive windowed-sinc resampler nudges the ratio
//    by a few ppm to hold the ring at its target fill. This also converts
//    between different sample rates (e.g. mic 48 kHz -> DAC 44.1/96 kHz).

#include "engine.h"
#include "bridge.h"

#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

const GUID kSubPCM   = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID kSubFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

template <class T> struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { Reset(); }
    void Reset() { if (p) { p->Release(); p = nullptr; } }
    T** operator&() { Reset(); return &p; }
    T* operator->() const { return p; }
    operator T*() const { return p; }
};

enum SampleKind { SK_UNKNOWN, SK_INT16, SK_INT24, SK_INT32, SK_FLOAT32 };

struct Fmt {
    int rate = 0;
    int channels = 0;
    int blockAlign = 0;
    int containerBits = 0;
    int validBits = 0;
    SampleKind kind = SK_UNKNOWN;
};

Fmt DescribeFormat(const WAVEFORMATEX* wf) {
    Fmt f;
    f.rate = (int)wf->nSamplesPerSec;
    f.channels = wf->nChannels;
    f.blockAlign = wf->nBlockAlign;
    f.containerBits = wf->wBitsPerSample;
    f.validBits = wf->wBitsPerSample;
    bool isFloat = false, isPcm = false;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) isFloat = true;
    else if (wf->wFormatTag == WAVE_FORMAT_PCM) isPcm = true;
    else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE* x = (const WAVEFORMATEXTENSIBLE*)wf;
        if (IsEqualGUID(x->SubFormat, kSubFloat)) isFloat = true;
        else if (IsEqualGUID(x->SubFormat, kSubPCM)) isPcm = true;
        if (x->Samples.wValidBitsPerSample) f.validBits = x->Samples.wValidBitsPerSample;
    }
    if (isFloat && f.containerBits == 32) f.kind = SK_FLOAT32;
    else if (isPcm && f.containerBits == 16) f.kind = SK_INT16;
    else if (isPcm && f.containerBits == 24) f.kind = SK_INT24;
    else if (isPcm && f.containerBits == 32) f.kind = SK_INT32;
    return f;
}

inline float ReadSample(const BYTE* p, SampleKind k) {
    switch (k) {
    case SK_FLOAT32: { float v; memcpy(&v, p, 4); return v; }
    case SK_INT16: { int16_t v; memcpy(&v, p, 2); return v * (1.0f / 32768.0f); }
    case SK_INT24: {
        int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24);
        return (float)(v * (1.0 / 2147483648.0));
    }
    case SK_INT32: { int32_t v; memcpy(&v, p, 4); return (float)(v * (1.0 / 2147483648.0)); }
    default: return 0.0f;
    }
}

// Leaves everything below -0.5 dBFS untouched and rounds off peaks above it,
// so mic + music never hard-clip.
inline float SoftClip(float x) {
    const float knee = 0.944f;  // -0.5 dBFS
    float a = std::fabs(x);
    if (a <= knee) return x;
    float y = knee + (1.0f - knee) * std::tanh((a - knee) / (1.0f - knee));
    return x < 0 ? -y : y;
}

inline void WriteSample(BYTE* p, SampleKind k, float s) {
    if (s > 1.0f) s = 1.0f;
    if (s < -1.0f) s = -1.0f;
    switch (k) {
    case SK_FLOAT32: memcpy(p, &s, 4); break;
    case SK_INT16: { int16_t v = (int16_t)lrintf(s * 32767.0f); memcpy(p, &v, 2); break; }
    case SK_INT24: {
        int32_t v = (int32_t)lrint(s * 8388607.0);
        p[0] = (BYTE)(v & 0xff); p[1] = (BYTE)((v >> 8) & 0xff); p[2] = (BYTE)((v >> 16) & 0xff);
        break;
    }
    case SK_INT32: { int32_t v = (int32_t)lrint((double)s * 2147483647.0); memcpy(p, &v, 4); break; }
    default: break;
    }
}

std::wstring HrText(HRESULT hr) {
    const wchar_t* name = nullptr;
    switch (hr) {
    case AUDCLNT_E_DEVICE_IN_USE: name = L"the device is being used in exclusive mode by another app"; break;
    case AUDCLNT_E_DEVICE_INVALIDATED: name = L"the device was unplugged or disabled"; break;
    case AUDCLNT_E_UNSUPPORTED_FORMAT: name = L"the device does not accept this audio format"; break;
    case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED: name = L"exclusive mode is turned off for this device in Sound settings"; break;
    case AUDCLNT_E_ENGINE_PERIODICITY_LOCKED: name = L"another app has locked the audio engine period"; break;
    case AUDCLNT_E_CPUUSAGE_EXCEEDED: name = L"the audio engine is overloaded"; break;
    case E_ACCESSDENIED: name = L"access denied (check microphone privacy settings)"; break;
    case E_NOTFOUND: name = L"device not found"; break;
    default: break;
    }
    wchar_t buf[256];
    if (name) swprintf(buf, 256, L"%ls (0x%08lX)", name, (unsigned long)hr);
    else swprintf(buf, 256, L"error 0x%08lX", (unsigned long)hr);
    return buf;
}

struct Stream {
    bool capture = false;
    bool exclusive = false;
    Com<IMMDevice> dev;
    Com<IAudioClient> client;
    Com<IAudioCaptureClient> cap;
    Com<IAudioRenderClient> ren;
    std::vector<BYTE> fmtStore;
    Fmt f;
    UINT32 bufferFrames = 0;
    UINT32 periodFrames = 0;
    double streamLatencyMs = 0;
    HANDLE event = nullptr;
    std::wstring how;  // "shared (low-latency)", "shared", "exclusive"
    ~Stream() { if (event) CloseHandle(event); }
    const WAVEFORMATEX* wf() const { return (const WAVEFORMATEX*)fmtStore.data(); }
};

void StoreFormat(Stream& s, const WAVEFORMATEX* wf) {
    size_t sz = sizeof(WAVEFORMATEX) + wf->cbSize;
    s.fmtStore.assign((const BYTE*)wf, (const BYTE*)wf + sz);
    s.f = DescribeFormat(wf);
}

WAVEFORMATEXTENSIBLE MakeFormat(int rate, int ch, int container, int valid, bool isFloat) {
    WAVEFORMATEXTENSIBLE x = {};
    x.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    x.Format.nChannels = (WORD)ch;
    x.Format.nSamplesPerSec = (DWORD)rate;
    x.Format.wBitsPerSample = (WORD)container;
    x.Format.nBlockAlign = (WORD)(ch * container / 8);
    x.Format.nAvgBytesPerSec = x.Format.nBlockAlign * (DWORD)rate;
    x.Format.cbSize = 22;
    x.Samples.wValidBitsPerSample = (WORD)valid;
    x.dwChannelMask = ch == 1 ? SPEAKER_FRONT_CENTER : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
    x.SubFormat = isFloat ? kSubFloat : kSubPCM;
    return x;
}

HRESULT Activate(Stream& s) {
    return s.dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&s.client);
}

HRESULT OpenShared(Stream& s, bool classicOnly) {
    HRESULT hr = Activate(s);
    if (FAILED(hr)) return hr;
    WAVEFORMATEX* mix = nullptr;
    hr = s.client->GetMixFormat(&mix);
    if (FAILED(hr)) return hr;
    StoreFormat(s, mix);
    CoTaskMemFree(mix);

    // 1) IAudioClient3: request the smallest shared engine period the driver supports.
    Com<IAudioClient3> c3;
    bool done = false;
    if (!classicOnly && SUCCEEDED(s.client->QueryInterface(__uuidof(IAudioClient3), (void**)&c3))) {
        UINT32 def = 0, fund = 0, mn = 0, mx = 0;
        if (SUCCEEDED(c3->GetSharedModeEnginePeriod(s.wf(), &def, &fund, &mn, &mx)) && mn > 0) {
            hr = c3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, mn, s.wf(), nullptr);
            if (FAILED(hr)) {
                // Another stream already runs the engine at a fixed period: join it.
                WAVEFORMATEX* cf = nullptr;
                UINT32 cur = 0;
                if (SUCCEEDED(c3->GetCurrentSharedModeEnginePeriod(&cf, &cur)) && cur > 0) {
                    if (cf) CoTaskMemFree(cf);
                    hr = c3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, cur, s.wf(), nullptr);
                }
            }
            if (SUCCEEDED(hr)) {
                WAVEFORMATEX* cf = nullptr;
                UINT32 cur = 0;
                if (SUCCEEDED(c3->GetCurrentSharedModeEnginePeriod(&cf, &cur)) && cur > 0) s.periodFrames = cur;
                else s.periodFrames = mn;
                if (cf) CoTaskMemFree(cf);
                s.how = (s.periodFrames < def) ? L"shared, low-latency engine" : L"shared";
                done = true;
            }
        }
    }
    c3.Reset();

    // 2) Classic shared mode with the smallest buffer.
    if (!done) {
        s.client.Reset();
        hr = Activate(s);
        if (FAILED(hr)) return hr;
        hr = s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, s.wf(), nullptr);
        if (FAILED(hr)) return hr;
        REFERENCE_TIME def = 0, mn = 0;
        s.client->GetDevicePeriod(&def, &mn);
        s.periodFrames = (UINT32)llround(def * 1e-7 * s.f.rate);
        s.how = L"shared";
    }
    s.exclusive = false;
    return S_OK;
}

HRESULT OpenExclusive(Stream& s, int preferredRate) {
    HRESULT hr = Activate(s);
    if (FAILED(hr)) return hr;

    // Pick a format the device accepts in exclusive mode, preferring the
    // other device's rate so no rate conversion is needed.
    WAVEFORMATEX* mix = nullptr;
    int mixCh = 2, mixRate = 48000;
    if (SUCCEEDED(s.client->GetMixFormat(&mix))) {
        mixCh = mix->nChannels;
        mixRate = (int)mix->nSamplesPerSec;
        CoTaskMemFree(mix);
    }
    std::vector<int> rates;
    for (int r : {preferredRate, mixRate, 48000, 44100, 96000, 88200, 192000, 32000, 16000})
        if (r > 0 && std::find(rates.begin(), rates.end(), r) == rates.end()) rates.push_back(r);
    std::vector<int> chans;
    for (int c : {s.capture ? 2 : 2, mixCh, 1})
        if (std::find(chans.begin(), chans.end(), c) == chans.end()) chans.push_back(c);
    struct B { int container, valid; bool isFloat; };
    const B bits[] = {{32, 24, false}, {24, 24, false}, {32, 32, false}, {32, 32, true}, {16, 16, false}};

    bool found = false;
    WAVEFORMATEXTENSIBLE chosen = {};
    for (int r : rates) {
        for (int c : chans) {
            for (const B& b : bits) {
                WAVEFORMATEXTENSIBLE x = MakeFormat(r, c, b.container, b.valid, b.isFloat);
                if (s.client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &x.Format, nullptr) == S_OK) {
                    chosen = x; found = true; break;
                }
            }
            if (found) break;
        }
        if (found) break;
    }
    if (!found) return AUDCLNT_E_UNSUPPORTED_FORMAT;
    StoreFormat(s, &chosen.Format);

    REFERENCE_TIME def = 0, mn = 0;
    hr = s.client->GetDevicePeriod(&def, &mn);
    if (FAILED(hr)) return hr;
    REFERENCE_TIME period = mn;
    hr = s.client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, period, s.wf(), nullptr);
    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        UINT32 frames = 0;
        s.client->GetBufferSize(&frames);
        period = (REFERENCE_TIME)(10000000.0 * frames / s.f.rate + 0.5);
        s.client.Reset();
        hr = Activate(s);
        if (FAILED(hr)) return hr;
        hr = s.client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, period, s.wf(), nullptr);
    }
    if (FAILED(hr)) return hr;
    UINT32 frames = 0;
    s.client->GetBufferSize(&frames);
    s.periodFrames = frames;
    s.exclusive = true;
    s.how = L"exclusive";
    return S_OK;
}

// Music mode: a loopback capture of another output device. Polled on every
// wake-up of the audio thread (loopback events are unreliable on some
// Windows versions), with a generous buffer since music delay matters little.
HRESULT OpenLoopback(Stream& s) {
    HRESULT hr = Activate(s);
    if (FAILED(hr)) return hr;
    WAVEFORMATEX* mix = nullptr;
    hr = s.client->GetMixFormat(&mix);
    if (FAILED(hr)) return hr;
    StoreFormat(s, mix);
    CoTaskMemFree(mix);
    hr = s.client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000 /*200 ms*/, 0, s.wf(), nullptr);
    if (FAILED(hr)) return hr;
    REFERENCE_TIME def = 0, mn = 0;
    s.client->GetDevicePeriod(&def, &mn);
    s.periodFrames = (UINT32)llround(def * 1e-7 * s.f.rate);
    hr = s.client->GetBufferSize(&s.bufferFrames);
    if (FAILED(hr)) return hr;
    s.how = L"loopback";
    s.exclusive = false;
    return s.client->GetService(__uuidof(IAudioCaptureClient), (void**)&s.cap);
}

HRESULT FinishOpen(Stream& s) {
    HRESULT hr = s.client->GetBufferSize(&s.bufferFrames);
    if (FAILED(hr)) return hr;
    if (s.periodFrames == 0 || s.periodFrames > s.bufferFrames) s.periodFrames = s.bufferFrames;
    s.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    hr = s.client->SetEventHandle(s.event);
    if (FAILED(hr)) return hr;
    REFERENCE_TIME lat = 0;
    if (SUCCEEDED(s.client->GetStreamLatency(&lat))) s.streamLatencyMs = lat / 10000.0;
    if (s.capture) hr = s.client->GetService(__uuidof(IAudioCaptureClient), (void**)&s.cap);
    else hr = s.client->GetService(__uuidof(IAudioRenderClient), (void**)&s.ren);
    if (FAILED(hr)) return hr;
    if (!s.capture && !s.exclusive) {
        // Opt out of Windows' "reduce other sounds during calls", so your own
        // voice doesn't drop to 20% the moment Meet or Zoom starts a call.
        Com<IAudioSessionControl> sc;
        if (SUCCEEDED(s.client->GetService(__uuidof(IAudioSessionControl), (void**)&sc))) {
            Com<IAudioSessionControl2> sc2;
            if (SUCCEEDED(sc->QueryInterface(__uuidof(IAudioSessionControl2), (void**)&sc2))) sc2->SetDuckingPreference(TRUE);
        }
    }
    return S_OK;
}

std::wstring Describe(const Stream& s) {
    const wchar_t* kind = L"?";
    switch (s.f.kind) {
    case SK_FLOAT32: kind = L"32-bit float"; break;
    case SK_INT16: kind = L"16-bit"; break;
    case SK_INT24: kind = L"24-bit"; break;
    case SK_INT32: kind = s.f.validBits == 24 ? L"24-bit (in 32)" : L"32-bit"; break;
    default: break;
    }
    wchar_t buf[256];
    swprintf(buf, 256, L"%d Hz, %d ch, %ls, %ls, period %.2f ms", s.f.rate, s.f.channels, kind,
             s.how.c_str(), s.periodFrames * 1000.0 / s.f.rate);
    return buf;
}

}  // namespace

// ---------------------------------------------------------------------------

std::vector<AudioDevice> EnumerateDevices(bool capture) {
    std::vector<AudioDevice> out;
    Com<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en)))
        return out;
    EDataFlow flow = capture ? eCapture : eRender;
    std::wstring defId;
    {
        Com<IMMDevice> d;
        if (SUCCEEDED(en->GetDefaultAudioEndpoint(flow, eConsole, &d))) {
            LPWSTR id = nullptr;
            if (SUCCEEDED(d->GetId(&id))) { defId = id; CoTaskMemFree(id); }
        }
    }
    Com<IMMDeviceCollection> col;
    if (FAILED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &col))) return out;
    UINT n = 0;
    col->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        Com<IMMDevice> d;
        if (FAILED(col->Item(i, &d))) continue;
        AudioDevice ad;
        LPWSTR id = nullptr;
        if (FAILED(d->GetId(&id))) continue;
        ad.id = id;
        CoTaskMemFree(id);
        Com<IPropertyStore> ps;
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps))) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) ad.name = pv.pwszVal;
            PropVariantClear(&pv);
        }
        if (ad.name.empty()) ad.name = L"(unnamed device)";
        ad.isDefault = (ad.id == defId);
        out.push_back(ad);
    }
    return out;
}

MonitorEngine::MonitorEngine() {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    readyEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

MonitorEngine::~MonitorEngine() {
    Stop();
    CloseHandle(stopEvent_);
    CloseHandle(readyEvent_);
}

bool MonitorEngine::Start(const EngineConfig& cfg, HWND wnd, UINT msg, std::wstring& err) {
    Stop();
    notifyWnd_ = wnd;
    notifyMsg_ = msg;
    ResetEvent(stopEvent_);
    ResetEvent(readyEvent_);
    initResult_ = E_FAIL;
    initError_.clear();
    underruns_ = 0;
    overruns_ = 0;
    thread_ = std::thread(&MonitorEngine::ThreadMain, this, cfg);
    if (WaitForSingleObject(readyEvent_, 8000) != WAIT_OBJECT_0) {
        err = L"The audio devices did not respond in time.";
        Stop();
        return false;
    }
    if (FAILED(initResult_)) {
        err = initError_;
        Stop();
        return false;
    }
    return true;
}

void MonitorEngine::Stop() {
    if (thread_.joinable()) {
        SetEvent(stopEvent_);
        thread_.join();
    }
    running_ = false;
}

EngineInfo MonitorEngine::Info() {
    std::lock_guard<std::mutex> lk(infoMutex_);
    return info_;
}

double MonitorEngine::EstimatedLatencyMs() {
    // targetMs = how old the oldest unread mic sample is when we hand audio to
    // the DAC; outBufferMs = how far ahead of the DAC we keep its queue.
    // (Matches the timing simulation in tests/sim.cpp. Windows' own engine and
    // the USB hardware add a few ms on top, which we can't measure from here.)
    EngineInfo i = Info();
    return targetMs_.load() + i.outBufferMs;
}

void MonitorEngine::ThreadMain(EngineConfig cfg) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool coInit = SUCCEEDED(hr);

    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (mmcss) AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_HIGH);
    else SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    Stream in, out, music;
    in.capture = true;
    out.capture = false;
    music.capture = true;
    const bool musicOn = !cfg.musicId.empty();
    const bool exclOut = cfg.exclusiveOutput && !cfg.callFriendly;
    const bool exclIn = cfg.exclusiveInput && !cfg.callFriendly;
    auto fail = [&](const wchar_t* what, HRESULT h) {
        initResult_ = FAILED(h) ? h : E_FAIL;
        initError_ = std::wstring(what) + L": " + HrText(h);
        SetEvent(readyEvent_);
    };

    {
        Com<IMMDeviceEnumerator> en;
        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en);
        if (FAILED(hr)) { fail(L"Audio system unavailable", hr); goto cleanup; }
        hr = en->GetDevice(cfg.inputId.c_str(), &in.dev);
        if (FAILED(hr)) { fail(L"Microphone not found", hr); goto cleanup; }
        hr = en->GetDevice(cfg.outputId.c_str(), &out.dev);
        if (FAILED(hr)) { fail(L"Output device not found", hr); goto cleanup; }
        if (musicOn) {
            hr = en->GetDevice(cfg.musicId.c_str(), &music.dev);
            if (FAILED(hr)) { fail(L"Music device not found", hr); goto cleanup; }
        }
    }

    if (musicOn) {
        hr = OpenLoopback(music);
        if (FAILED(hr)) { fail(L"Could not listen to the music device", hr); goto cleanup; }
        if (music.f.kind == SK_UNKNOWN) { fail(L"Unsupported music format", AUDCLNT_E_UNSUPPORTED_FORMAT); goto cleanup; }
    }

    // Output before the mic, so an exclusive mic can match the DAC's rate. An
    // exclusive DAC prefers the music device's rate, so music isn't resampled.
    hr = exclOut ? OpenExclusive(out, musicOn ? music.f.rate : 0) : OpenShared(out, false);
    if (FAILED(hr)) { fail(L"Could not open the output device", hr); goto cleanup; }
    hr = FinishOpen(out);
    if (FAILED(hr)) { fail(L"Could not open the output device", hr); goto cleanup; }

    hr = exclIn ? OpenExclusive(in, out.f.rate) : OpenShared(in, false);
    if (FAILED(hr)) { fail(L"Could not open the microphone", hr); goto cleanup; }
    hr = FinishOpen(in);
    if (FAILED(hr)) { fail(L"Could not open the microphone", hr); goto cleanup; }

    if (in.f.kind == SK_UNKNOWN) { fail(L"Unsupported microphone format", AUDCLNT_E_UNSUPPORTED_FORMAT); goto cleanup; }
    if (out.f.kind == SK_UNKNOWN) { fail(L"Unsupported output format", AUDCLNT_E_UNSUPPORTED_FORMAT); goto cleanup; }

    {
        const int inRate = in.f.rate, outRate = out.f.rate;

        // How much we keep queued in the DAC's buffer. Exclusive mode always
        // hands over a whole buffer (= one period). In shared mode, queue one
        // engine period plus a little slack instead of filling the whole buffer.
        UINT32 renderQueue = out.exclusive ? out.bufferFrames
                                           : std::min(out.bufferFrames, out.periodFrames + (UINT32)(outRate / 1000));

        {
            std::lock_guard<std::mutex> lk(infoMutex_);
            info_.inputDesc = Describe(in);
            info_.outputDesc = Describe(out);
            info_.musicDesc = musicOn ? Describe(music) : L"";
            info_.inPeriodMs = in.periodFrames * 1000.0 / inRate;
            info_.outPeriodMs = out.periodFrames * 1000.0 / outRate;
            info_.outBufferMs = renderQueue * 1000.0 / outRate;
            info_.inStreamLatencyMs = in.streamLatencyMs;
            info_.outStreamLatencyMs = out.exclusive ? 0.0 : out.streamLatencyMs;
            info_.inRate = inRate;
            info_.outRate = outRate;
        }

        LARGE_INTEGER qpf;
        QueryPerformanceFrequency(&qpf);
        auto nowSec = [&]() -> double {
            LARGE_INTEGER c;
            QueryPerformanceCounter(&c);
            return (double)c.QuadPart / (double)qpf.QuadPart;
        };
        Bridge bridge;
        bridge.Init(inRate, outRate, (int)in.periodFrames, (int)out.periodFrames, 16);
        Bridge musicBridge;  // 64-tap filter: flat to ~20 kHz
        if (musicOn) musicBridge.Init(music.f.rate, outRate, (int)music.periodFrames, (int)out.periodFrames, 32);
        std::vector<float> mixbuf, musicbuf;
        const double kMusicSafetyMs = 10.0;  // music can afford a steadier buffer

        auto renderFrames = [&](UINT32 want, BYTE* dst) -> void {
            mixbuf.resize((size_t)want * 2);
            float gt = mute_.load() ? 0.0f : (float)std::pow(10.0, gainDb_.load() / 20.0);
            bridge.Pull(mixbuf.data(), want, safetyMs_.load(), gt, nowSec());
            targetMs_.store(bridge.targetMs);
            fillMs_.store(bridge.fillMs);
            driftPpm_.store(bridge.driftPpm);
            underruns_.store(bridge.underruns);
            overruns_.store(bridge.overruns);

            if (musicOn) {
                musicbuf.resize((size_t)want * 2);
                float mg = (float)std::pow(10.0, musicGainDb_.load() / 20.0);
                musicBridge.Pull(musicbuf.data(), want, kMusicSafetyMs, mg, nowSec());
                musicPlaying_.store(!musicBridge.Priming());
                musicFillMs_.store(musicBridge.fillMs);
                for (size_t i = 0; i < (size_t)want * 2; i++) mixbuf[i] = SoftClip(mixbuf[i] + musicbuf[i]);
            }

            // Write to the device format.
            const int och = out.f.channels;
            const int bps = out.f.containerBits / 8;
            for (UINT32 i = 0; i < want; i++) {
                BYTE* frame = dst + (size_t)i * out.f.blockAlign;
                float l = mixbuf[i * 2], r = mixbuf[i * 2 + 1];
                if (och == 1) {
                    WriteSample(frame, out.f.kind, 0.5f * (l + r));
                } else {
                    WriteSample(frame, out.f.kind, l);
                    WriteSample(frame + bps, out.f.kind, r);
                    for (int c = 2; c < och; c++) WriteSample(frame + c * bps, out.f.kind, 0.0f);
                }
            }
        };

        // Pre-fill the DAC with silence, then start both streams.
        {
            UINT32 n = out.exclusive ? out.bufferFrames : renderQueue;
            BYTE* buf = nullptr;
            if (SUCCEEDED(out.ren->GetBuffer(n, &buf))) out.ren->ReleaseBuffer(n, AUDCLNT_BUFFERFLAGS_SILENT);
        }
        if (musicOn) {
            hr = music.client->Start();
            if (FAILED(hr)) { fail(L"Could not start listening to the music device", hr); goto cleanup; }
        }
        hr = in.client->Start();
        if (FAILED(hr)) { if (musicOn) music.client->Stop(); fail(L"Could not start the microphone", hr); goto cleanup; }
        hr = out.client->Start();
        if (FAILED(hr)) { in.client->Stop(); fail(L"Could not start the output device", hr); goto cleanup; }

        initResult_ = S_OK;
        running_ = true;
        SetEvent(readyEvent_);

        HANDLE waits[3] = {stopEvent_, in.event, out.event};
        HRESULT runErr = S_OK;
        const int ich = in.f.channels, ibps = in.f.containerBits / 8;

        while (runErr == S_OK) {
            DWORD w = WaitForMultipleObjects(3, waits, FALSE, 500);
            if (w == WAIT_OBJECT_0) break;
            if (w == WAIT_FAILED) { runErr = HRESULT_FROM_WIN32(GetLastError()); break; }

            // --- capture: drain everything the mic has delivered ---
            for (;;) {
                UINT32 pkt = 0;
                hr = in.cap->GetNextPacketSize(&pkt);
                if (FAILED(hr)) { runErr = hr; break; }
                if (pkt == 0) break;
                BYTE* data = nullptr;
                UINT32 n = 0;
                DWORD flags = 0;
                hr = in.cap->GetBuffer(&data, &n, &flags, nullptr, nullptr);
                if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
                if (FAILED(hr)) { runErr = hr; break; }
                const int mode = channelMode_.load();
                const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                float peak = 0.0f;
                for (UINT32 i = 0; i < n; i++) {
                    float a = 0.0f, b = 0.0f;
                    if (!silent) {
                        const BYTE* fr = data + (size_t)i * in.f.blockAlign;
                        a = ReadSample(fr, in.f.kind);
                        b = ich > 1 ? ReadSample(fr + ibps, in.f.kind) : a;
                    }
                    float l, r;
                    switch (mode) {
                    case CH_LEFT: l = r = a; break;
                    case CH_RIGHT: l = r = b; break;
                    case CH_STEREO: l = a; r = b; break;
                    default: l = r = 0.5f * (a + b); break;
                    }
                    peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
                    bridge.Push(l, r);
                }
                in.cap->ReleaseBuffer(n);
                bridge.AfterPush(nowSec());
                if (peak > peakIn_.load()) peakIn_.store(peak);
            }
            if (runErr != S_OK) break;

            // --- music (loopback): drain whatever Windows has mixed ---
            if (musicOn) {
                const int mch = music.f.channels, mbps = music.f.containerBits / 8;
                for (;;) {
                    UINT32 pkt = 0;
                    hr = music.cap->GetNextPacketSize(&pkt);
                    if (FAILED(hr)) { runErr = hr; break; }
                    if (pkt == 0) break;
                    BYTE* data = nullptr;
                    UINT32 n = 0;
                    DWORD flags = 0;
                    hr = music.cap->GetBuffer(&data, &n, &flags, nullptr, nullptr);
                    if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
                    if (FAILED(hr)) { runErr = hr; break; }
                    const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                    for (UINT32 i = 0; i < n; i++) {
                        float a = 0.0f, b = 0.0f;
                        if (!silent) {
                            const BYTE* fr = data + (size_t)i * music.f.blockAlign;
                            a = ReadSample(fr, music.f.kind);
                            b = mch > 1 ? ReadSample(fr + mbps, music.f.kind) : a;
                        }
                        musicBridge.Push(a, b);
                    }
                    music.cap->ReleaseBuffer(n);
                    musicBridge.AfterPush(nowSec());
                }
                if (runErr != S_OK) break;
            }

            // --- render: top the DAC buffer up to the queue target ---
            UINT32 want = 0;
            if (out.exclusive) {
                if (w == WAIT_OBJECT_0 + 2) want = out.bufferFrames;
            } else {
                UINT32 pad = 0;
                hr = out.client->GetCurrentPadding(&pad);
                if (FAILED(hr)) { runErr = hr; break; }
                if (pad == 0 && w == WAIT_OBJECT_0 + 2 && renderQueue < out.bufferFrames) {
                    // The DAC ran empty: give it more slack (up to its full buffer).
                    renderQueue = std::min(out.bufferFrames, renderQueue + (UINT32)(outRate / 1000));
                    std::lock_guard<std::mutex> lk(infoMutex_);
                    info_.outBufferMs = renderQueue * 1000.0 / outRate;
                }
                want = pad < renderQueue ? renderQueue - pad : 0;
            }
            if (want > 0) {
                BYTE* buf = nullptr;
                hr = out.ren->GetBuffer(want, &buf);
                if (FAILED(hr)) { runErr = hr; break; }
                renderFrames(want, buf);
                hr = out.ren->ReleaseBuffer(want, 0);
                if (FAILED(hr)) { runErr = hr; break; }
            }
        }

        in.client->Stop();
        out.client->Stop();
        if (musicOn) music.client->Stop();
        if (runErr != S_OK && notifyWnd_) PostMessageW(notifyWnd_, notifyMsg_, (WPARAM)runErr, 0);
    }

cleanup:
    if (initResult_ == E_FAIL && initError_.empty()) { initError_ = L"Unknown error"; SetEvent(readyEvent_); }
    running_ = false;
    in.cap.Reset();
    music.cap.Reset();
    music.client.Reset();
    music.dev.Reset();
    out.ren.Reset();
    in.client.Reset();
    out.client.Reset();
    in.dev.Reset();
    out.dev.Reset();
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
    if (coInit) CoUninitialize();
}
