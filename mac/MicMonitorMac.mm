// MicMonitor for macOS - low-latency mic monitoring in the menu bar.
// Plays a USB mic through a USB DAC with small CoreAudio buffers. Other apps
// keep playing on the DAC as usual (CoreAudio mixes every client), so no
// exclusive or music mode is needed here.
//
// Capture and playback run on the two devices' own real-time IO threads,
// joined by the same clock bridge as the Windows version (src/bridge.h).

#import <AVFoundation/AVFoundation.h>
#import <Carbon/Carbon.h>
#import <Cocoa/Cocoa.h>
#import <ServiceManagement/ServiceManagement.h>
#include <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>
#include <vector>

#include "../src/bridge.h"

// ---------------------------------------------------------------------------
// CoreAudio helpers

static AudioObjectPropertyAddress Addr(AudioObjectPropertySelector sel,
                                       AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    AudioObjectPropertyAddress a = {sel, scope, kAudioObjectPropertyElementMain};
    return a;
}

template <class T> static bool GetProp(AudioObjectID obj, AudioObjectPropertySelector sel,
                                       AudioObjectPropertyScope scope, T& out) {
    AudioObjectPropertyAddress a = Addr(sel, scope);
    UInt32 size = sizeof(T);
    return AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, &out) == noErr;
}

static NSString* GetString(AudioObjectID obj, AudioObjectPropertySelector sel) {
    CFStringRef s = nullptr;
    if (!GetProp(obj, sel, kAudioObjectPropertyScopeGlobal, s) || !s) return nil;
    return (__bridge_transfer NSString*)s;
}

static int ChannelCount(AudioObjectID dev, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = Addr(kAudioDevicePropertyStreamConfiguration, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) != noErr || size == 0) return 0;
    std::vector<uint8_t> buf(size);
    AudioBufferList* list = (AudioBufferList*)buf.data();
    if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, list) != noErr) return 0;
    int n = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; i++) n += (int)list->mBuffers[i].mNumberChannels;
    return n;
}

static AudioObjectID FirstStream(AudioObjectID dev, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = Addr(kAudioDevicePropertyStreams, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(dev, &a, 0, nullptr, &size) != noErr || size < sizeof(AudioObjectID)) return 0;
    std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
    if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, ids.data()) != noErr) return 0;
    return ids.empty() ? 0 : ids[0];
}

// Frames of delay the device reports beyond its buffer (driver + safety offset + stream).
static UInt32 ExtraLatencyFrames(AudioObjectID dev, AudioObjectPropertyScope scope) {
    UInt32 lat = 0, safety = 0, streamLat = 0;
    GetProp(dev, kAudioDevicePropertyLatency, scope, lat);
    GetProp(dev, kAudioDevicePropertySafetyOffset, scope, safety);
    AudioObjectID st = FirstStream(dev, scope);
    if (st) GetProp(st, kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, streamLat);
    return lat + safety + streamLat;
}

static bool StreamIsFloat32(AudioObjectID dev, AudioObjectPropertyScope scope) {
    AudioObjectID st = FirstStream(dev, scope);
    if (!st) return false;
    AudioStreamBasicDescription d = {};
    if (!GetProp(st, kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, d)) return true;  // assume canonical
    return d.mFormatID == kAudioFormatLinearPCM && (d.mFormatFlags & kAudioFormatFlagIsFloat) && d.mBitsPerChannel == 32;
}

struct DeviceInfo {
    AudioObjectID id = 0;
    NSString* uid = nil;
    NSString* name = nil;
    int inputs = 0, outputs = 0;
};

static std::vector<DeviceInfo> AllDevices() {
    std::vector<DeviceInfo> out;
    AudioObjectPropertyAddress a = Addr(kAudioHardwarePropertyDevices);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, nullptr, &size) != noErr) return out;
    std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, ids.data()) != noErr) return out;
    for (AudioObjectID d : ids) {
        DeviceInfo di;
        di.id = d;
        di.uid = GetString(d, kAudioDevicePropertyDeviceUID);
        di.name = GetString(d, kAudioObjectPropertyName) ?: @"(unnamed device)";
        di.inputs = ChannelCount(d, kAudioObjectPropertyScopeInput);
        di.outputs = ChannelCount(d, kAudioObjectPropertyScopeOutput);
        if (di.uid) out.push_back(di);
    }
    return out;
}

static AudioObjectID DefaultDevice(bool input) {
    AudioObjectID d = 0;
    GetProp(kAudioObjectSystemObject, input ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice,
            kAudioObjectPropertyScopeGlobal, d);
    return d;
}

static double NowSec() {
    static mach_timebase_info_data_t tb = {0, 0};
    if (tb.denom == 0) mach_timebase_info(&tb);
    return (double)mach_absolute_time() * tb.numer / tb.denom * 1e-9;
}

// ---------------------------------------------------------------------------
// Engine

enum { CH_MIX = 0, CH_LEFT = 1, CH_RIGHT = 2, CH_STEREO = 3 };

class MacEngine {
public:
    std::atomic<double> gainDb{0.0};
    std::atomic<bool> mute{false};
    std::atomic<double> safetyMs{1.0};
    std::atomic<int> channelMode{CH_MIX};
    std::atomic<float> peakIn{0.0f};
    std::atomic<double> fillMs{0}, targetMs{0}, driftPpm{0};
    std::atomic<unsigned> underruns{0}, overruns{0};

    bool running = false;
    double inRate = 0, outRate = 0;
    UInt32 inFrames = 0, outFrames = 0;
    double extraLatencyMs = 0;  // device-reported delays on both sides
    AudioObjectID inDev = 0, outDev = 0;

    // Returns nil on success, or an error message.
    NSString* Start(AudioObjectID in, AudioObjectID out, UInt32 wantFrames) {
        Stop();
        inDev = in;
        outDev = out;
        if (!StreamIsFloat32(in, kAudioObjectPropertyScopeInput)) return @"The microphone doesn't use a supported format.";
        if (!StreamIsFloat32(out, kAudioObjectPropertyScopeOutput)) return @"The output device doesn't use a supported format.";
        inFrames = SetBufferFrames(in, wantFrames);
        outFrames = SetBufferFrames(out, wantFrames);
        Float64 r = 0;
        GetProp(in, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, r);
        inRate = r > 0 ? r : 48000;
        r = 0;
        GetProp(out, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, r);
        outRate = r > 0 ? r : 48000;
        extraLatencyMs = ExtraLatencyFrames(in, kAudioObjectPropertyScopeInput) * 1000.0 / inRate +
                         ExtraLatencyFrames(out, kAudioObjectPropertyScopeOutput) * 1000.0 / outRate;

        bridge_.Init((int)lrint(inRate), (int)lrint(outRate), (int)inFrames, (int)outFrames, 16);
        mixbuf_.assign(16384 * 2, 0.0f);
        gain_ = 0.0f;

        if (AudioDeviceCreateIOProcID(in, InProc, this, &inProc_) != noErr) return @"Could not open the microphone.";
        if (AudioDeviceCreateIOProcID(out, OutProc, this, &outProc_) != noErr) {
            AudioDeviceDestroyIOProcID(in, inProc_);
            inProc_ = nullptr;
            return @"Could not open the output device.";
        }
        if (AudioDeviceStart(out, outProc_) != noErr || AudioDeviceStart(in, inProc_) != noErr) {
            Stop();
            return @"Could not start the audio devices. Another app may be using one of them in exclusive (hog) mode.";
        }
        running = true;
        return nil;
    }

    void Stop() {
        if (inProc_) { AudioDeviceStop(inDev, inProc_); AudioDeviceDestroyIOProcID(inDev, inProc_); inProc_ = nullptr; }
        if (outProc_) { AudioDeviceStop(outDev, outProc_); AudioDeviceDestroyIOProcID(outDev, outProc_); outProc_ = nullptr; }
        running = false;
    }

    // Mic-to-ear delay: the bridge's buffer, one output buffer, and what the
    // devices themselves report (driver latency and safety offsets).
    double EstimatedLatencyMs() const {
        return targetMs.load() + outFrames * 1000.0 / outRate + extraLatencyMs;
    }

private:
    static UInt32 SetBufferFrames(AudioObjectID dev, UInt32 want) {
        AudioValueRange range = {0, 0};
        if (GetProp(dev, kAudioDevicePropertyBufferFrameSizeRange, kAudioObjectPropertyScopeGlobal, range)) {
            want = (UInt32)std::max<double>(range.mMinimum, std::min<double>(range.mMaximum, want));
        }
        AudioObjectPropertyAddress a = Addr(kAudioDevicePropertyBufferFrameSize);
        AudioObjectSetPropertyData(dev, &a, 0, nullptr, sizeof(want), &want);
        UInt32 got = want;
        GetProp(dev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, got);
        return got;
    }

    static float Sample(const AudioBufferList* list, int ch, UInt32 frame) {
        int base = 0;
        for (UInt32 b = 0; b < list->mNumberBuffers; b++) {
            const AudioBuffer& buf = list->mBuffers[b];
            int n = (int)buf.mNumberChannels;
            if (ch < base + n) return ((const float*)buf.mData)[frame * n + (ch - base)];
            base += n;
        }
        return 0.0f;
    }

    static OSStatus InProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList* in, const AudioTimeStamp*,
                           AudioBufferList*, const AudioTimeStamp*, void* client) {
        MacEngine* e = (MacEngine*)client;
        if (!in || in->mNumberBuffers == 0) return noErr;
        int channels = 0;
        for (UInt32 b = 0; b < in->mNumberBuffers; b++) channels += (int)in->mBuffers[b].mNumberChannels;
        if (channels == 0) return noErr;
        const AudioBuffer& first = in->mBuffers[0];
        UInt32 frames = first.mNumberChannels ? first.mDataByteSize / (first.mNumberChannels * sizeof(float)) : 0;
        const int mode = e->channelMode.load();
        float peak = 0.0f;
        for (UInt32 i = 0; i < frames; i++) {
            float a = Sample(in, 0, i);
            float b = channels > 1 ? Sample(in, 1, i) : a;
            float l, r;
            switch (mode) {
            case CH_LEFT: l = r = a; break;
            case CH_RIGHT: l = r = b; break;
            case CH_STEREO: l = a; r = b; break;
            default: l = r = 0.5f * (a + b); break;
            }
            peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
            e->bridge_.Push(l, r);
        }
        e->bridge_.AfterPush(NowSec());
        if (peak > e->peakIn.load()) e->peakIn.store(peak);
        return noErr;
    }

    static OSStatus OutProc(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                            AudioBufferList* out, const AudioTimeStamp*, void* client) {
        MacEngine* e = (MacEngine*)client;
        if (!out || out->mNumberBuffers == 0) return noErr;
        AudioBuffer& first = out->mBuffers[0];
        if (first.mNumberChannels == 0) return noErr;
        UInt32 frames = first.mDataByteSize / (first.mNumberChannels * sizeof(float));
        frames = std::min<UInt32>(frames, 16384);
        float gt = e->mute.load() ? 0.0f : (float)std::pow(10.0, e->gainDb.load() / 20.0);
        e->bridge_.Pull(e->mixbuf_.data(), frames, e->safetyMs.load(), gt, NowSec());
        e->fillMs.store(e->bridge_.fillMs);
        e->targetMs.store(e->bridge_.targetMs);
        e->driftPpm.store(e->bridge_.driftPpm);
        e->underruns.store(e->bridge_.underruns);
        e->overruns.store(e->bridge_.overruns);
        // Write L to channel 1, R to channel 2, silence elsewhere.
        int base = 0;
        for (UInt32 b = 0; b < out->mNumberBuffers; b++) {
            AudioBuffer& buf = out->mBuffers[b];
            int n = (int)buf.mNumberChannels;
            float* d = (float*)buf.mData;
            UInt32 bufFrames = n ? std::min<UInt32>(frames, buf.mDataByteSize / (n * sizeof(float))) : 0;
            for (UInt32 i = 0; i < bufFrames; i++) {
                for (int c = 0; c < n; c++) {
                    int ch = base + c;
                    float v = 0.0f;
                    if (ch == 0) v = e->mixbuf_[i * 2];
                    else if (ch == 1) v = e->mixbuf_[i * 2 + 1];
                    d[i * n + c] = std::max(-1.0f, std::min(1.0f, v));
                }
            }
            base += n;
        }
        return noErr;
    }

    Bridge bridge_;
    std::vector<float> mixbuf_;
    float gain_ = 0.0f;
    AudioDeviceIOProcID inProc_ = nullptr, outProc_ = nullptr;
};

// ---------------------------------------------------------------------------
// Menu bar app

static NSString* const kInUID = @"InputUID";
static NSString* const kOutUID = @"OutputUID";
static NSString* const kChannel = @"ChannelMode";
static NSString* const kGain = @"GainDb";
static NSString* const kMute = @"Mute";
static NSString* const kBuffer = @"BufferFrames";
static NSString* const kSafety = @"SafetyMs";
static NSString* const kAutoStart = @"StartMonitoringOnLaunch";

@interface AppDelegate : NSObject <NSApplicationDelegate, NSMenuDelegate>
@end

static AppDelegate* gApp = nil;

@implementation AppDelegate {
    MacEngine _engine;
    NSStatusItem* _item;
    NSMenu* _menu;
    NSMenuItem* _statusLine;
    NSMenuItem* _detailLine;
    NSMenuItem* _levelLine;
    NSMenuItem* _startItem;
    NSMenuItem* _muteItem;
    NSSlider* _volSlider;
    NSTextField* _volLabel;
    NSMenu* _inMenu;
    NSMenu* _outMenu;
    NSMenu* _chMenu;
    NSMenu* _bufMenu;
    NSMenu* _safeMenu;
    NSMenuItem* _loginItem;
    NSTimer* _uiTimer;
    NSTimer* _retryTimer;
    BOOL _wantRunning;
    NSString* _lastError;
    float _meter;
    EventHotKeyRef _hotKey;
    BOOL _menuOpen;
    std::vector<AudioObjectID> _watched;
}

- (NSUserDefaults*)defs { return [NSUserDefaults standardUserDefaults]; }

- (void)applicationDidFinishLaunching:(NSNotification*)note {
    gApp = self;
    [[self defs] registerDefaults:@{kChannel : @0, kGain : @0.0, kMute : @NO, kBuffer : @64, kSafety : @1.0, kAutoStart : @YES}];
    [self applyLiveSettings];

    _item = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
    _menu = [[NSMenu alloc] init];
    _menu.delegate = self;
    _menu.autoenablesItems = NO;
    _item.menu = _menu;
    [self buildMenu];
    [self updateIcon];

    [self registerHotKey];
    [self listenForDeviceChanges];

    _uiTimer = [NSTimer timerWithTimeInterval:0.25 target:self selector:@selector(tick) userInfo:nil repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:_uiTimer forMode:NSRunLoopCommonModes];

    [self requestMicAccessThen:^(BOOL granted) {
        if (!granted) {
            self->_lastError = @"Microphone access is off. Turn on MicMonitor in System Settings → Privacy & Security → Microphone.";
            [self refreshStatus];
            return;
        }
        if ([[self defs] boolForKey:kAutoStart]) [self setRunning:YES];
    }];
}

- (void)applicationWillTerminate:(NSNotification*)note { _engine.Stop(); }

- (void)requestMicAccessThen:(void (^)(BOOL))done {
    AVAuthorizationStatus st = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    if (st == AVAuthorizationStatusAuthorized) { done(YES); return; }
    if (st == AVAuthorizationStatusNotDetermined) {
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) {
            dispatch_async(dispatch_get_main_queue(), ^{ done(granted); });
        }];
        return;
    }
    done(NO);
}

- (void)applyLiveSettings {
    _engine.gainDb.store([[self defs] doubleForKey:kGain]);
    _engine.mute.store([[self defs] boolForKey:kMute]);
    _engine.safetyMs.store([[self defs] doubleForKey:kSafety]);
    _engine.channelMode.store((int)[[self defs] integerForKey:kChannel]);
}

// ---- devices ----

- (AudioObjectID)deviceForUID:(NSString*)uid input:(BOOL)input {
    std::vector<DeviceInfo> all = AllDevices();
    if (uid) {
        for (auto& d : all)
            if ([d.uid isEqualToString:uid] && (input ? d.inputs : d.outputs) > 0) return d.id;
        return 0;  // saved device is unplugged: wait for it rather than switching devices
    }
    return DefaultDevice(input);
}

- (NSString*)savedOrDefaultUID:(BOOL)input {
    NSString* uid = [[self defs] stringForKey:input ? kInUID : kOutUID];
    if (uid) return uid;
    AudioObjectID d = DefaultDevice(input);
    return d ? GetString(d, kAudioDevicePropertyDeviceUID) : nil;
}

// ---- running ----

- (BOOL)startEngine {
    NSString* inUID = [self savedOrDefaultUID:YES];
    NSString* outUID = [self savedOrDefaultUID:NO];
    AudioObjectID in = [self deviceForUID:inUID input:YES];
    AudioObjectID out = [self deviceForUID:outUID input:NO];
    if (!in) { _lastError = @"The microphone isn't connected."; return NO; }
    if (!out) { _lastError = @"The output device isn't connected."; return NO; }
    [self applyLiveSettings];
    NSString* err = _engine.Start(in, out, (UInt32)[[self defs] integerForKey:kBuffer]);
    if (err) { _lastError = err; return NO; }
    _lastError = nil;
    [self watchDevice:in];
    [self watchDevice:out];
    return YES;
}

- (void)setRunning:(BOOL)want {
    _wantRunning = want;
    [_retryTimer invalidate];
    _retryTimer = nil;
    if (want) {
        if (![self startEngine]) [self scheduleRetry];
    } else {
        _engine.Stop();
        _lastError = nil;
    }
    [self refreshStatus];
    [self updateIcon];
}

- (void)restartIfRunning {
    if (_wantRunning) [self setRunning:YES];
}

- (void)scheduleRetry {
    [_retryTimer invalidate];
    _retryTimer = [NSTimer scheduledTimerWithTimeInterval:3.0 repeats:YES block:^(NSTimer* t) {
        if (!self->_wantRunning || self->_engine.running) { [t invalidate]; return; }
        if ([self startEngine]) { [t invalidate]; [self updateIcon]; }
        [self refreshStatus];
    }];
}

- (void)watchDevice:(AudioObjectID)dev {
    // Restart when the device disappears or its sample rate changes.
    if (std::find(_watched.begin(), _watched.end(), dev) != _watched.end()) return;
    _watched.push_back(dev);
    AudioObjectPropertyAddress alive = Addr(kAudioDevicePropertyDeviceIsAlive);
    AudioObjectPropertyAddress rate = Addr(kAudioDevicePropertyNominalSampleRate);
    AudioObjectPropertyListenerBlock blk = ^(UInt32 count, const AudioObjectPropertyAddress* addrs) {
        if (!self->_wantRunning) return;
        if (dev != self->_engine.inDev && dev != self->_engine.outDev) return;
        self->_engine.Stop();
        self->_lastError = @"Audio stopped (a device was unplugged or changed).";
        [self scheduleRetry];
        [self refreshStatus];
        [self updateIcon];
    };
    AudioObjectAddPropertyListenerBlock(dev, &alive, dispatch_get_main_queue(), blk);
    AudioObjectAddPropertyListenerBlock(dev, &rate, dispatch_get_main_queue(), blk);
}

- (void)listenForDeviceChanges {
    AudioObjectPropertyAddress a = Addr(kAudioHardwarePropertyDevices);
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &a, dispatch_get_main_queue(),
                                        ^(UInt32 count, const AudioObjectPropertyAddress* addrs) {
                                            [self rebuildDeviceMenus];
                                            if (self->_wantRunning && !self->_engine.running) [self scheduleRetry];
                                        });
}

// ---- menu ----

- (NSMenuItem*)addItem:(NSString*)title action:(SEL)sel to:(NSMenu*)menu {
    NSMenuItem* it = [[NSMenuItem alloc] initWithTitle:title action:sel keyEquivalent:@""];
    it.target = self;
    [menu addItem:it];
    return it;
}

- (NSMenuItem*)addInfo:(NSString*)title {
    NSMenuItem* it = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    it.enabled = NO;
    [_menu addItem:it];
    return it;
}

- (NSMenu*)addSubmenu:(NSString*)title {
    NSMenuItem* it = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    NSMenu* sub = [[NSMenu alloc] initWithTitle:title];
    it.submenu = sub;
    [_menu addItem:it];
    return sub;
}

- (void)buildMenu {
    [_menu removeAllItems];
    _statusLine = [self addInfo:@"Stopped"];
    _detailLine = [self addInfo:@""];
    _levelLine = [self addInfo:@"Mic level"];
    [_menu addItem:[NSMenuItem separatorItem]];

    _startItem = [self addItem:@"Start Monitoring" action:@selector(toggleRunning:) to:_menu];
    _muteItem = [self addItem:@"Mute Mic   (⌃⌥M)" action:@selector(toggleMute:) to:_menu];

    // Volume slider inside the menu
    NSView* v = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 260, 30)];
    NSTextField* title = [NSTextField labelWithString:@"Volume"];
    title.frame = NSMakeRect(20, 6, 54, 18);
    _volSlider = [NSSlider sliderWithValue:[[self defs] doubleForKey:kGain] minValue:-40 maxValue:12
                                    target:self action:@selector(volumeChanged:)];
    _volSlider.frame = NSMakeRect(74, 5, 124, 20);
    _volSlider.continuous = YES;
    _volLabel = [NSTextField labelWithString:@""];
    _volLabel.frame = NSMakeRect(200, 6, 58, 18);
    [v addSubview:title];
    [v addSubview:_volSlider];
    [v addSubview:_volLabel];
    NSMenuItem* volItem = [[NSMenuItem alloc] init];
    volItem.view = v;
    [_menu addItem:volItem];
    [self updateVolumeLabel];

    [_menu addItem:[NSMenuItem separatorItem]];
    _inMenu = [self addSubmenu:@"Microphone"];
    _chMenu = [self addSubmenu:@"Mic Channels"];
    _outMenu = [self addSubmenu:@"Play Through"];
    _bufMenu = [self addSubmenu:@"Buffer Size"];
    _safeMenu = [self addSubmenu:@"Safety Buffer"];
    [self rebuildDeviceMenus];
    [self rebuildOptionMenus];

    [_menu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* autoStart = [self addItem:@"Start Monitoring When Opened" action:@selector(toggleAutoStart:) to:_menu];
    autoStart.state = [[self defs] boolForKey:kAutoStart] ? NSControlStateValueOn : NSControlStateValueOff;
    if (@available(macOS 13.0, *)) {
        _loginItem = [self addItem:@"Open at Login" action:@selector(toggleLogin:) to:_menu];
        _loginItem.state = SMAppService.mainAppService.status == SMAppServiceStatusEnabled ? NSControlStateValueOn
                                                                                          : NSControlStateValueOff;
    }
    [_menu addItem:[NSMenuItem separatorItem]];
    NSMenuItem* quit = [[NSMenuItem alloc] initWithTitle:@"Quit MicMonitor" action:@selector(terminate:) keyEquivalent:@"q"];
    [_menu addItem:quit];
    [self refreshStatus];
}

- (void)fillDeviceMenu:(NSMenu*)menu input:(BOOL)input {
    [menu removeAllItems];
    NSString* current = [self savedOrDefaultUID:input];
    AudioObjectID def = DefaultDevice(input);
    BOOL found = NO;
    for (auto& d : AllDevices()) {
        if ((input ? d.inputs : d.outputs) == 0) continue;
        NSString* title = d.id == def ? [d.name stringByAppendingString:@"  (system default)"] : d.name;
        NSMenuItem* it = [self addItem:title action:input ? @selector(pickInput:) : @selector(pickOutput:) to:menu];
        it.representedObject = d.uid;
        if ([d.uid isEqualToString:current]) { it.state = NSControlStateValueOn; found = YES; }
    }
    if (!found && current) {
        NSMenuItem* it = [self addItem:@"Saved device (not connected)" action:nil to:menu];
        it.state = NSControlStateValueOn;
        it.enabled = NO;
    }
}

- (void)rebuildDeviceMenus {
    [self fillDeviceMenu:_inMenu input:YES];
    [self fillDeviceMenu:_outMenu input:NO];
}

- (void)rebuildOptionMenus {
    [_chMenu removeAllItems];
    NSArray* chNames = @[ @"Mono (mix L+R)", @"Mono (left only)", @"Mono (right only)", @"Stereo" ];
    NSInteger ch = [[self defs] integerForKey:kChannel];
    for (NSInteger i = 0; i < 4; i++) {
        NSMenuItem* it = [self addItem:chNames[i] action:@selector(pickChannel:) to:_chMenu];
        it.tag = i;
        it.state = i == ch ? NSControlStateValueOn : NSControlStateValueOff;
    }
    [_bufMenu removeAllItems];
    NSInteger buf = [[self defs] integerForKey:kBuffer];
    double rate = _engine.outRate > 0 ? _engine.outRate : 48000;
    for (NSNumber* n in @[ @16, @32, @64, @128, @256, @512 ]) {
        NSString* t = [NSString stringWithFormat:@"%@ frames (%.1f ms)", n, n.doubleValue * 1000.0 / rate];
        NSMenuItem* it = [self addItem:t action:@selector(pickBuffer:) to:_bufMenu];
        it.tag = n.integerValue;
        it.state = n.integerValue == buf ? NSControlStateValueOn : NSControlStateValueOff;
    }
    [_safeMenu removeAllItems];
    double safe = [[self defs] doubleForKey:kSafety];
    for (NSNumber* n in @[ @0, @1, @2, @4, @8 ]) {
        NSMenuItem* it = [self addItem:[NSString stringWithFormat:@"%@ ms", n] action:@selector(pickSafety:) to:_safeMenu];
        it.tag = n.integerValue;
        it.state = fabs(n.doubleValue - safe) < 0.01 ? NSControlStateValueOn : NSControlStateValueOff;
    }
}

- (void)menuWillOpen:(NSMenu*)menu {
    if (menu == _menu) _menuOpen = YES;
}

- (void)menuDidClose:(NSMenu*)menu {
    if (menu == _menu) _menuOpen = NO;
}

- (void)menuNeedsUpdate:(NSMenu*)menu {
    if (menu == _menu) {
        [self rebuildDeviceMenus];
        [self rebuildOptionMenus];
        [self refreshStatus];
    }
}

- (void)refreshStatus {
    if (_engine.running) {
        _statusLine.title = [NSString stringWithFormat:@"Monitoring · about %.0f ms mic-to-ear", _engine.EstimatedLatencyMs()];
        _detailLine.title = [NSString stringWithFormat:@"Mic %.0f Hz / %u · DAC %.0f Hz / %u · drift %+.0f ppm · dropouts %u",
                                                       _engine.inRate, _engine.inFrames, _engine.outRate, _engine.outFrames,
                                                       _engine.driftPpm.load(), _engine.underruns.load()];
        _detailLine.hidden = NO;
    } else if (_wantRunning) {
        _statusLine.title = [NSString stringWithFormat:@"Not running: %@", _lastError ?: @"waiting"];
        _detailLine.title = @"Trying again every 3 seconds…";
        _detailLine.hidden = NO;
    } else {
        _statusLine.title = _lastError ? [@"Stopped: " stringByAppendingString:_lastError] : @"Stopped";
        _detailLine.hidden = YES;
    }
    _startItem.title = _wantRunning ? @"Stop Monitoring" : @"Start Monitoring";
    _muteItem.state = _engine.mute.load() ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)tick {
    float pk = _engine.running ? _engine.peakIn.exchange(0.0f) : 0.0f;
    float db = pk > 1e-6f ? 20.0f * log10f(pk) : -60.0f;
    float v = std::max(0.0f, std::min(1.0f, (db + 60.0f) / 60.0f));
    _meter = v > _meter ? v : std::max(0.0f, _meter - 0.06f);
    int bars = (int)lrintf(_meter * 20);
    NSString* bar = [@"" stringByPaddingToLength:bars withString:@"▮" startingAtIndex:0];
    _levelLine.title = [NSString stringWithFormat:@"Mic level  %@", bar];
    if (_menuOpen) [self refreshStatus];
}

- (void)updateIcon {
    NSString* name = !_wantRunning ? @"mic" : (_engine.mute.load() ? @"mic.slash.fill" : @"mic.fill");
    NSImage* img = [NSImage imageWithSystemSymbolName:name accessibilityDescription:@"MicMonitor"];
    [img setTemplate:YES];
    _item.button.image = img;
    _item.button.toolTip = !_wantRunning ? @"MicMonitor: stopped" : (_engine.mute.load() ? @"MicMonitor: muted" : @"MicMonitor: monitoring");
}

- (void)updateVolumeLabel {
    _volLabel.stringValue = [NSString stringWithFormat:@"%+.1f dB", _volSlider.doubleValue];
}

// ---- actions ----

- (void)toggleRunning:(id)sender { [self setRunning:!_wantRunning]; }

- (void)toggleMute:(id)sender {
    BOOL m = !_engine.mute.load();
    _engine.mute.store(m);
    [[self defs] setBool:m forKey:kMute];
    [self refreshStatus];
    [self updateIcon];
}

- (void)volumeChanged:(NSSlider*)s {
    double db = std::round(s.doubleValue * 2.0) / 2.0;  // 0.5 dB steps
    _engine.gainDb.store(db);
    [[self defs] setDouble:db forKey:kGain];
    [self updateVolumeLabel];
}

- (void)pickInput:(NSMenuItem*)it {
    [[self defs] setObject:it.representedObject forKey:kInUID];
    [self restartIfRunning];
}

- (void)pickOutput:(NSMenuItem*)it {
    [[self defs] setObject:it.representedObject forKey:kOutUID];
    [self restartIfRunning];
}

- (void)pickChannel:(NSMenuItem*)it {
    [[self defs] setInteger:it.tag forKey:kChannel];
    _engine.channelMode.store((int)it.tag);
}

- (void)pickBuffer:(NSMenuItem*)it {
    [[self defs] setInteger:it.tag forKey:kBuffer];
    [self restartIfRunning];
}

- (void)pickSafety:(NSMenuItem*)it {
    [[self defs] setDouble:(double)it.tag forKey:kSafety];
    _engine.safetyMs.store((double)it.tag);
}

- (void)toggleAutoStart:(NSMenuItem*)it {
    BOOL on = ![[self defs] boolForKey:kAutoStart];
    [[self defs] setBool:on forKey:kAutoStart];
    it.state = on ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)toggleLogin:(NSMenuItem*)it {
    if (@available(macOS 13.0, *)) {
        NSError* err = nil;
        SMAppService* svc = SMAppService.mainAppService;
        if (svc.status == SMAppServiceStatusEnabled) [svc unregisterAndReturnError:&err];
        else [svc registerAndReturnError:&err];
        it.state = svc.status == SMAppServiceStatusEnabled ? NSControlStateValueOn : NSControlStateValueOff;
        if (err) {
            _lastError = @"macOS didn't allow Open at Login. Check System Settings → General → Login Items.";
            [self refreshStatus];
        }
    }
}

// ---- global hotkey: Control-Option-M toggles mute ----

static OSStatus HotKeyHandler(EventHandlerCallRef, EventRef, void*) {
    dispatch_async(dispatch_get_main_queue(), ^{ [gApp toggleMute:nil]; });
    return noErr;
}

- (void)registerHotKey {
    EventTypeSpec spec = {kEventClassKeyboard, kEventHotKeyPressed};
    InstallApplicationEventHandler(&HotKeyHandler, 1, &spec, nullptr, nullptr);
    EventHotKeyID hkid = {'MicM', 1};
    RegisterEventHotKey(kVK_ANSI_M, controlKey | optionKey, hkid, GetApplicationEventTarget(), 0, &_hotKey);
}

@end

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        NSApplication* app = [NSApplication sharedApplication];
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
        AppDelegate* d = [[AppDelegate alloc] init];
        app.delegate = d;
        [app run];
    }
    return 0;
}
