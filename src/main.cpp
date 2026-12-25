// MicMonitor - low-latency microphone monitoring for Windows (WASAPI)
// main.cpp - the window, tray icon, hotkey and settings.

#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "engine.h"
#include "../res/resource.h"

namespace {

const wchar_t* kAppName = L"MicMonitor";
const wchar_t* kWndClass = L"MicMonitorWnd";
const UINT WM_APP_TRAY = WM_APP + 1;
const UINT WM_APP_ENGINE = WM_APP + 2;
const UINT_PTR TIMER_UI = 1;
const UINT_PTR TIMER_RETRY = 2;
const int HOTKEY_MUTE = 1;

enum {
    IDC_IN = 101, IDC_CHMODE, IDC_EXCL_IN, IDC_OUT, IDC_EXCL_OUT, IDC_VOL, IDC_VOL_LABEL, IDC_MUTE,
    IDC_SAFE, IDC_SAFE_LABEL, IDC_METER, IDC_START, IDC_REFRESH, IDC_STATUS, IDC_AUTORUN,
    IDC_AUTOSTART, IDC_TRAYCLOSE, IDC_MUSIC_ON, IDC_MUSIC, IDC_MUSIC_VOL, IDC_MUSIC_VOL_LABEL, IDC_CALLS,
    IDM_SHOW = 201, IDM_TOGGLE, IDM_MUTE, IDM_CALLS, IDM_EXIT,
};

struct Settings {
    std::wstring inId, inName, outId, outName;
    int channelMode = CH_MIX;
    bool exclusiveIn = false;
    bool exclusiveOut = false;
    int gainDb10 = 0;      // tenths of dB
    bool mute = false;
    int safetyMs = 2;
    bool autoStart = true; // start monitoring when the app opens
    bool trayOnClose = true;
    bool callFriendly = true;  // Meet, Zoom, Discord can always use the mic and DAC
    bool musicOn = false;
    std::wstring musicId, musicName;
    int musicGainDb10 = 0;
};

HINSTANCE g_inst;
HWND g_wnd;
HWND g_in, g_chmode, g_exclIn, g_out, g_exclOut, g_vol, g_volLabel, g_mute, g_safe, g_safeLabel, g_meter,
    g_start, g_refresh, g_status, g_autorun, g_autostart, g_trayclose, g_musicOn, g_music, g_musicVol, g_musicVolLabel, g_calls;
HFONT g_font;
double g_scale = 1.0;
Settings g_set;
MonitorEngine g_engine;
std::vector<AudioDevice> g_inDevs, g_outDevs, g_musicDevs;
bool g_wantRunning = false;
std::wstring g_lastError;
bool g_trayAdded = false;
bool g_quitting = false;
NOTIFYICONDATAW g_nid = {};
int g_uiTick = 0;
float g_meterHold = 0;

int S(int v) { return (int)(v * g_scale + 0.5); }

// ---------------- settings ----------------
std::wstring SettingsPath() {
    wchar_t path[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, path))) {
        std::wstring dir = std::wstring(path) + L"\\MicMonitor";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\settings.ini";
    }
    return L"MicMonitor.ini";
}

std::wstring ReadStr(const wchar_t* key, const std::wstring& path) {
    wchar_t buf[1024];
    GetPrivateProfileStringW(L"MicMonitor", key, L"", buf, 1024, path.c_str());
    return buf;
}
int ReadInt(const wchar_t* key, int def, const std::wstring& path) {
    return (int)GetPrivateProfileIntW(L"MicMonitor", key, def, path.c_str());
}
void WriteStr(const wchar_t* key, const std::wstring& v, const std::wstring& path) {
    WritePrivateProfileStringW(L"MicMonitor", key, v.c_str(), path.c_str());
}
void WriteInt(const wchar_t* key, int v, const std::wstring& path) {
    WriteStr(key, std::to_wstring(v), path);
}

void LoadSettings() {
    std::wstring p = SettingsPath();
    g_set.inId = ReadStr(L"InputId", p);
    g_set.inName = ReadStr(L"InputName", p);
    g_set.outId = ReadStr(L"OutputId", p);
    g_set.outName = ReadStr(L"OutputName", p);
    g_set.channelMode = ReadInt(L"ChannelMode", CH_MIX, p);
    if (g_set.channelMode < 0 || g_set.channelMode > 3) g_set.channelMode = CH_MIX;
    g_set.exclusiveIn = ReadInt(L"ExclusiveInput", 0, p) != 0;
    g_set.exclusiveOut = ReadInt(L"ExclusiveOutput", 0, p) != 0;
    g_set.gainDb10 = ReadInt(L"GainDb10", 0, p);
    if (g_set.gainDb10 > 120 || g_set.gainDb10 < -400) g_set.gainDb10 = 0;
    g_set.mute = ReadInt(L"Mute", 0, p) != 0;
    g_set.safetyMs = ReadInt(L"SafetyMs", 2, p);
    if (g_set.safetyMs < 0 || g_set.safetyMs > 50) g_set.safetyMs = 2;
    g_set.autoStart = ReadInt(L"AutoStart", 1, p) != 0;
    g_set.trayOnClose = ReadInt(L"TrayOnClose", 1, p) != 0;
    g_set.callFriendly = ReadInt(L"CallFriendly", 1, p) != 0;
    g_set.musicOn = ReadInt(L"MusicMode", 0, p) != 0;
    g_set.musicId = ReadStr(L"MusicId", p);
    g_set.musicName = ReadStr(L"MusicName", p);
    g_set.musicGainDb10 = ReadInt(L"MusicGainDb10", 0, p);
    if (g_set.musicGainDb10 > 120 || g_set.musicGainDb10 < -400) g_set.musicGainDb10 = 0;
}

void SaveSettings() {
    std::wstring p = SettingsPath();
    WriteStr(L"InputId", g_set.inId, p);
    WriteStr(L"InputName", g_set.inName, p);
    WriteStr(L"OutputId", g_set.outId, p);
    WriteStr(L"OutputName", g_set.outName, p);
    WriteInt(L"ChannelMode", g_set.channelMode, p);
    WriteInt(L"ExclusiveInput", g_set.exclusiveIn, p);
    WriteInt(L"ExclusiveOutput", g_set.exclusiveOut, p);
    WriteInt(L"GainDb10", g_set.gainDb10, p);
    WriteInt(L"Mute", g_set.mute, p);
    WriteInt(L"SafetyMs", g_set.safetyMs, p);
    WriteInt(L"AutoStart", g_set.autoStart, p);
    WriteInt(L"TrayOnClose", g_set.trayOnClose, p);
    WriteInt(L"CallFriendly", g_set.callFriendly, p);
    WriteInt(L"MusicMode", g_set.musicOn, p);
    WriteStr(L"MusicId", g_set.musicId, p);
    WriteStr(L"MusicName", g_set.musicName, p);
    WriteInt(L"MusicGainDb10", g_set.musicGainDb10, p);
}

const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

bool GetRunAtLogin() {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    DWORD type = 0, size = 0;
    bool ok = RegQueryValueExW(k, kAppName, nullptr, &type, nullptr, &size) == ERROR_SUCCESS;
    RegCloseKey(k);
    return ok;
}

void SetRunAtLogin(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tray";
        RegSetValueExW(k, kAppName, 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, kAppName);
    }
    RegCloseKey(k);
}

// ---------------- devices ----------------
void FillDeviceCombo(HWND combo, std::vector<AudioDevice>& devs, bool capture, std::wstring& savedId,
                     const std::wstring& savedName, const std::wstring& avoidId = L"") {
    devs = EnumerateDevices(capture);
    int sel = -1, def = -1;
    for (size_t i = 0; i < devs.size(); i++) {
        if (devs[i].id == savedId) sel = (int)i;
        if (devs[i].isDefault) def = (int)i;
    }
    if (!avoidId.empty() && sel < 0 && savedId.empty()) {
        // Pick a first choice that isn't the device we must avoid (the DAC).
        if (def >= 0 && devs[def].id == avoidId) def = -1;
        for (size_t i = 0; def < 0 && i < devs.size(); i++)
            if (devs[i].id != avoidId) def = (int)i;
    }
    if (sel < 0 && !savedId.empty()) {
        // Remember an unplugged device so it starts again when plugged back in.
        AudioDevice gone;
        gone.id = savedId;
        gone.name = (savedName.empty() ? std::wstring(L"Saved device") : savedName) + L"  (not connected)";
        devs.push_back(gone);
        sel = (int)devs.size() - 1;
    }
    if (sel < 0) sel = def >= 0 ? def : 0;
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    for (auto& d : devs) {
        std::wstring label = d.name + (d.isDefault ? L"  (Windows default)" : L"");
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)label.c_str());
    }
    if (!devs.empty()) {
        SendMessageW(combo, CB_SETCURSEL, sel, 0);
        savedId = devs[sel].id;
    }
}

void RefreshDevices() {
    FillDeviceCombo(g_in, g_inDevs, true, g_set.inId, g_set.inName);
    FillDeviceCombo(g_out, g_outDevs, false, g_set.outId, g_set.outName);
    for (auto& d : g_inDevs) if (d.id == g_set.inId && d.name.find(L"(not connected)") == std::wstring::npos) g_set.inName = d.name;
    for (auto& d : g_outDevs) if (d.id == g_set.outId && d.name.find(L"(not connected)") == std::wstring::npos) g_set.outName = d.name;
    FillDeviceCombo(g_music, g_musicDevs, false, g_set.musicId, g_set.musicName, g_set.outId);
    for (auto& d : g_musicDevs) if (d.id == g_set.musicId && d.name.find(L"(not connected)") == std::wstring::npos) g_set.musicName = d.name;
}

// ---------------- engine control ----------------
void UpdateTrayTip();
void UpdateStatus();

void ApplyLiveControls() {
    g_engine.SetGainDb(g_set.gainDb10 / 10.0);
    g_engine.SetMute(g_set.mute);
    g_engine.SetSafetyMs((double)g_set.safetyMs);
    g_engine.SetChannelMode(g_set.channelMode);
    g_engine.SetMusicGainDb(g_set.musicGainDb10 / 10.0);
}

bool StartEngine() {
    if (g_set.inId.empty() || g_set.outId.empty()) {
        g_lastError = L"Pick a microphone and an output device first.";
        return false;
    }
    EngineConfig cfg;
    cfg.inputId = g_set.inId;
    cfg.outputId = g_set.outId;
    cfg.exclusiveInput = g_set.exclusiveIn;
    cfg.exclusiveOutput = g_set.exclusiveOut;
    cfg.callFriendly = g_set.callFriendly;
    if (g_set.musicOn) {
        if (g_set.musicId.empty() || g_set.musicId == g_set.outId) {
            g_lastError = L"Music mode needs a different output device than your DAC (for example your PC's "
                          L"built-in speakers or an HDMI monitor). Set that device as the Windows default output.";
            return false;
        }
        cfg.musicId = g_set.musicId;
    }
    ApplyLiveControls();
    std::wstring err;
    if (!g_engine.Start(cfg, g_wnd, WM_APP_ENGINE, err)) {
        g_lastError = err;
        return false;
    }
    g_lastError.clear();
    KillTimer(g_wnd, TIMER_RETRY);
    return true;
}

void SetRunning(bool want) {
    g_wantRunning = want;
    if (want) {
        if (!StartEngine()) SetTimer(g_wnd, TIMER_RETRY, 3000, nullptr);
    } else {
        KillTimer(g_wnd, TIMER_RETRY);
        g_engine.Stop();
        g_lastError.clear();
    }
    SetWindowTextW(g_start, g_wantRunning ? L"Stop monitoring" : L"Start monitoring");
    UpdateStatus();
    UpdateTrayTip();
}

void RestartIfRunning() {
    if (g_wantRunning) {
        g_engine.Stop();
        SetRunning(true);
    }
}

// ---------------- UI ----------------
void UpdateVolLabel() {
    wchar_t buf[32];
    swprintf(buf, 32, L"%+.1f dB", g_set.gainDb10 / 10.0);
    SetWindowTextW(g_volLabel, buf);
}
void UpdateMusicVolLabel() {
    wchar_t buf[32];
    swprintf(buf, 32, L"%+.1f dB", g_set.musicGainDb10 / 10.0);
    SetWindowTextW(g_musicVolLabel, buf);
}
void UpdateMusicEnable() {
    EnableWindow(g_music, g_set.musicOn);
    EnableWindow(g_musicVol, g_set.musicOn);
    // Call-friendly mode overrides the exclusive options, so grey them out.
    EnableWindow(g_exclIn, !g_set.callFriendly);
    EnableWindow(g_exclOut, !g_set.callFriendly);
}
void UpdateSafeLabel() {
    wchar_t buf[32];
    swprintf(buf, 32, L"%d ms", g_set.safetyMs);
    SetWindowTextW(g_safeLabel, buf);
}

void UpdateStatus() {
    std::wstring s;
    if (g_engine.Running()) {
        EngineInfo i = g_engine.Info();
        wchar_t buf[600];
        swprintf(buf, 600,
                 L"Monitoring.  Delay added by MicMonitor: about %.0f ms\r\n"
                 L"(Windows and the USB mic/DAC add a few ms more)\r\n"
                 L"Mic:  %ls\r\n"
                 L"DAC:  %ls, queue %.1f ms\r\n"
                 L"Buffer %.1f / %.1f ms   clock drift %+.0f ppm   dropouts %u   resyncs %u",
                 g_engine.EstimatedLatencyMs(), i.inputDesc.c_str(), i.outputDesc.c_str(), i.outBufferMs,
                 g_engine.FillMs(), g_engine.TargetMs(), g_engine.DriftPpm(), g_engine.Underruns(),
                 g_engine.Overruns());
        s = buf;
        if (g_set.callFriendly) {
            s += L"\r\nCall-friendly mode is on: Meet, Zoom and Discord can use the mic and DAC.";
        } else if (g_set.exclusiveIn || g_set.exclusiveOut) {
            s += g_set.exclusiveIn ? L"\r\nWarning: Exclusive mic is on, so Meet, Zoom and Discord can't use the mic."
                                   : L"\r\nWarning: Exclusive DAC is on, so other apps can't play on the DAC.";
        }
        if (!i.musicDesc.empty()) {
            wchar_t mb[300];
            swprintf(mb, 300, L"\r\nMusic:  %ls  -  %ls", i.musicDesc.c_str(),
                     g_engine.MusicPlaying() ? L"playing" : L"waiting for sound");
            s += mb;
        }
    } else if (g_wantRunning) {
        s = L"Not running: " + g_lastError + L"\r\nTrying again every 3 seconds...";
    } else if (!g_lastError.empty()) {
        s = L"Stopped: " + g_lastError;
    } else {
        s = L"Stopped. Pick your mic and your DAC, then press Start.\r\n"
            L"Tip: Ctrl+Alt+M mutes or unmutes monitoring from anywhere.";
    }
    SetWindowTextW(g_status, s.c_str());
}

void UpdateTrayTip() {
    if (!g_trayAdded) return;
    std::wstring tip = std::wstring(L"MicMonitor: ") +
                       (g_engine.Running() ? (g_set.mute ? L"muted" : L"monitoring") : L"stopped");
    wcsncpy(g_nid.szTip, tip.c_str(), ARRAYSIZE(g_nid.szTip) - 1);
    g_nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

void AddTray() {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_wnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    g_nid.hIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                    GetSystemMetrics(SM_CYSMICON), 0);
    wcscpy(g_nid.szTip, L"MicMonitor");
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
    UpdateTrayTip();
}

void RemoveTray() {
    if (g_trayAdded) Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_trayAdded = false;
}

void ShowMain() {
    ShowWindow(g_wnd, SW_SHOW);
    ShowWindow(g_wnd, SW_RESTORE);
    SetForegroundWindow(g_wnd);
}

void ToggleMute() {
    g_set.mute = !g_set.mute;
    SendMessageW(g_mute, BM_SETCHECK, g_set.mute ? BST_CHECKED : BST_UNCHECKED, 0);
    g_engine.SetMute(g_set.mute);
    SaveSettings();
    UpdateTrayTip();
}

void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_SHOW, L"Show MicMonitor");
    AppendMenuW(m, MF_STRING, IDM_TOGGLE, g_wantRunning ? L"Stop monitoring" : L"Start monitoring");
    AppendMenuW(m, MF_STRING | (g_set.mute ? MF_CHECKED : 0), IDM_MUTE, L"Mute\tCtrl+Alt+M");
    AppendMenuW(m, MF_STRING | (g_set.callFriendly ? MF_CHECKED : 0), IDM_CALLS, L"Call-friendly mode");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"Exit");
    SetMenuDefaultItem(m, IDM_SHOW, FALSE);
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_wnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_wnd, nullptr);
    PostMessageW(g_wnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

HWND Make(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), g_wnd,
                             (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}

void CreateControls() {
    const int L = 16, W = 468;
    Make(L"STATIC", L"Microphone (input)", 0, L, 12, 300, 18, 0);
    g_in = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, L, 31, W, 300, IDC_IN);

    Make(L"STATIC", L"Mic channels", 0, L, 66, 100, 18, 0);
    g_chmode = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP, 118, 62, 170, 200, IDC_CHMODE);
    for (const wchar_t* t : {L"Mono (mix L+R)", L"Mono (left only)", L"Mono (right only)", L"Stereo"})
        SendMessageW(g_chmode, CB_ADDSTRING, 0, (LPARAM)t);
    g_exclIn = Make(L"BUTTON", L"Exclusive mic (lower delay)", BS_AUTOCHECKBOX | WS_TABSTOP, 300, 63, 190, 20, IDC_EXCL_IN);

    Make(L"STATIC", L"Play through (your USB DAC / earphones)", 0, L, 100, 400, 18, 0);
    g_out = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, L, 119, W, 300, IDC_OUT);
    g_exclOut = Make(L"BUTTON", L"Exclusive DAC (lowest delay; other apps go silent unless music mode is on)",
                     BS_AUTOCHECKBOX | WS_TABSTOP, L, 150, W, 20, IDC_EXCL_OUT);

    g_musicOn = Make(L"BUTTON", L"Music mode: also play everything Windows sends to this device",
                     BS_AUTOCHECKBOX | WS_TABSTOP, L, 182, W, 20, IDC_MUSIC_ON);
    g_music = Make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 36, 205, W - 20, 300, IDC_MUSIC);
    Make(L"STATIC", L"Music volume", 0, L, 242, 100, 18, 0);
    g_musicVol = Make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, 112, 237, 290, 28, IDC_MUSIC_VOL);
    SendMessageW(g_musicVol, TBM_SETRANGE, TRUE, MAKELPARAM(-400, 120));
    SendMessageW(g_musicVol, TBM_SETPAGESIZE, 0, 10);
    g_musicVolLabel = Make(L"STATIC", L"", 0, 408, 242, 76, 18, IDC_MUSIC_VOL_LABEL);

    Make(L"STATIC", L"Monitor volume", 0, L, 270, 100, 18, 0);
    g_vol = Make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, 112, 265, 290, 28, IDC_VOL);
    SendMessageW(g_vol, TBM_SETRANGE, TRUE, MAKELPARAM(-400, 120));  // -40.0 .. +12.0 dB
    SendMessageW(g_vol, TBM_SETPAGESIZE, 0, 10);
    g_volLabel = Make(L"STATIC", L"", 0, 408, 270, 76, 18, IDC_VOL_LABEL);
    g_mute = Make(L"BUTTON", L"Mute mic  (Ctrl+Alt+M)", BS_AUTOCHECKBOX | WS_TABSTOP, 118, 296, 200, 20, IDC_MUTE);

    Make(L"STATIC", L"Safety buffer", 0, L, 330, 100, 18, 0);
    g_safe = Make(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, 112, 325, 290, 28, IDC_SAFE);
    SendMessageW(g_safe, TBM_SETRANGE, TRUE, MAKELPARAM(0, 30));
    g_safeLabel = Make(L"STATIC", L"", 0, 408, 330, 76, 18, IDC_SAFE_LABEL);

    Make(L"STATIC", L"Mic level", 0, L, 364, 100, 18, 0);
    g_meter = Make(PROGRESS_CLASSW, L"", PBS_SMOOTH, 118, 366, 284, 12, IDC_METER);
    SendMessageW(g_meter, PBM_SETRANGE, 0, MAKELPARAM(0, 600));  // -60 dBFS .. 0 dBFS in 0.1 dB

    g_start = Make(L"BUTTON", L"Start monitoring", BS_DEFPUSHBUTTON | WS_TABSTOP, L, 390, 160, 32, IDC_START);
    g_refresh = Make(L"BUTTON", L"Refresh devices", BS_PUSHBUTTON | WS_TABSTOP, 186, 390, 140, 32, IDC_REFRESH);

    g_status = Make(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, L, 434, W, 118, IDC_STATUS);

    g_calls = Make(L"BUTTON", L"Call-friendly mode: let Meet, Zoom and Discord use the mic and DAC too",
                   BS_AUTOCHECKBOX | WS_TABSTOP, L, 558, W, 20, IDC_CALLS);
    g_autorun = Make(L"BUTTON", L"Start with Windows (in the tray)", BS_AUTOCHECKBOX | WS_TABSTOP, L, 582, 240, 20, IDC_AUTORUN);
    g_autostart = Make(L"BUTTON", L"Start monitoring when opened", BS_AUTOCHECKBOX | WS_TABSTOP, 262, 582, 222, 20, IDC_AUTOSTART);
    g_trayclose = Make(L"BUTTON", L"Keep running in the tray when I close the window", BS_AUTOCHECKBOX | WS_TABSTOP, L, 606, W, 20, IDC_TRAYCLOSE);

    SendMessageW(g_chmode, CB_SETCURSEL, g_set.channelMode, 0);
    SendMessageW(g_exclIn, BM_SETCHECK, g_set.exclusiveIn ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_exclOut, BM_SETCHECK, g_set.exclusiveOut ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_vol, TBM_SETPOS, TRUE, g_set.gainDb10);
    SendMessageW(g_mute, BM_SETCHECK, g_set.mute ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_safe, TBM_SETPOS, TRUE, g_set.safetyMs);
    SendMessageW(g_autorun, BM_SETCHECK, GetRunAtLogin() ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_autostart, BM_SETCHECK, g_set.autoStart ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_trayclose, BM_SETCHECK, g_set.trayOnClose ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_musicOn, BM_SETCHECK, g_set.musicOn ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_calls, BM_SETCHECK, g_set.callFriendly ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(g_musicVol, TBM_SETPOS, TRUE, g_set.musicGainDb10);
    UpdateMusicVolLabel();
    UpdateMusicEnable();
    UpdateVolLabel();
    UpdateSafeLabel();
}

bool Checked(HWND h) { return SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED; }

void OnCommand(int id, int code) {
    switch (id) {
    case IDC_IN:
    case IDC_OUT:
    case IDC_MUSIC:
        if (code == CBN_SELCHANGE) {
            HWND c = id == IDC_IN ? g_in : id == IDC_OUT ? g_out : g_music;
            auto& devs = id == IDC_IN ? g_inDevs : id == IDC_OUT ? g_outDevs : g_musicDevs;
            int sel = (int)SendMessageW(c, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (int)devs.size()) {
                if (id == IDC_IN) { g_set.inId = devs[sel].id; g_set.inName = devs[sel].name; }
                else if (id == IDC_OUT) { g_set.outId = devs[sel].id; g_set.outName = devs[sel].name; }
                else { g_set.musicId = devs[sel].id; g_set.musicName = devs[sel].name; }
                SaveSettings();
                RestartIfRunning();
            }
        }
        break;
    case IDC_CHMODE:
        if (code == CBN_SELCHANGE) {
            g_set.channelMode = (int)SendMessageW(g_chmode, CB_GETCURSEL, 0, 0);
            g_engine.SetChannelMode(g_set.channelMode);
            SaveSettings();
        }
        break;
    case IDC_EXCL_IN:
        g_set.exclusiveIn = Checked(g_exclIn);
        SaveSettings();
        RestartIfRunning();
        break;
    case IDC_EXCL_OUT:
        g_set.exclusiveOut = Checked(g_exclOut);
        SaveSettings();
        RestartIfRunning();
        break;
    case IDC_CALLS:
        g_set.callFriendly = Checked(g_calls);
        UpdateMusicEnable();
        SaveSettings();
        RestartIfRunning();
        if (!g_wantRunning) UpdateStatus();
        break;
    case IDM_CALLS:
        g_set.callFriendly = !g_set.callFriendly;
        SendMessageW(g_calls, BM_SETCHECK, g_set.callFriendly ? BST_CHECKED : BST_UNCHECKED, 0);
        UpdateMusicEnable();
        SaveSettings();
        RestartIfRunning();
        break;
    case IDC_MUSIC_ON:
        g_set.musicOn = Checked(g_musicOn);
        UpdateMusicEnable();
        SaveSettings();
        RestartIfRunning();
        if (!g_wantRunning) UpdateStatus();
        break;
    case IDC_MUTE:
        g_set.mute = Checked(g_mute);
        g_engine.SetMute(g_set.mute);
        SaveSettings();
        UpdateTrayTip();
        break;
    case IDC_START:
        SetRunning(!g_wantRunning);
        break;
    case IDC_REFRESH:
        RefreshDevices();
        SaveSettings();
        RestartIfRunning();
        break;
    case IDC_AUTORUN:
        SetRunAtLogin(Checked(g_autorun));
        break;
    case IDC_AUTOSTART:
        g_set.autoStart = Checked(g_autostart);
        SaveSettings();
        break;
    case IDC_TRAYCLOSE:
        g_set.trayOnClose = Checked(g_trayclose);
        SaveSettings();
        break;
    case IDM_SHOW: ShowMain(); break;
    case IDM_TOGGLE: SetRunning(!g_wantRunning); break;
    case IDM_MUTE: ToggleMute(); break;
    case IDM_EXIT:
        g_quitting = true;
        DestroyWindow(g_wnd);
        break;
    }
}

void OnTimer(UINT_PTR id) {
    if (id == TIMER_RETRY) {
        if (g_wantRunning && !g_engine.Running()) {
            if (StartEngine()) { UpdateTrayTip(); }
        }
        UpdateStatus();
        return;
    }
    // meter: peak in dBFS with a slow fall
    double pk = g_engine.Running() ? g_engine.PeakIn() : 0.0;
    float db = pk > 1e-6 ? (float)(20.0 * log10(pk)) : -60.0f;
    if (db < -60.0f) db = -60.0f;
    float v = (db + 60.0f) * 10.0f;
    g_meterHold = v > g_meterHold ? v : g_meterHold - 25.0f;
    if (g_meterHold < 0) g_meterHold = 0;
    SendMessageW(g_meter, PBM_SETPOS, (WPARAM)g_meterHold, 0);
    if (++g_uiTick % 5 == 0 && IsWindowVisible(g_wnd)) UpdateStatus();
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE:
        g_wnd = h;
        CreateControls();
        RefreshDevices();
        SaveSettings();
        AddTray();
        RegisterHotKey(h, HOTKEY_MUTE, MOD_CONTROL | MOD_ALT | 0x4000 /*MOD_NOREPEAT*/, 'M');
        SetTimer(h, TIMER_UI, 100, nullptr);
        if (g_set.autoStart) SetRunning(true);
        else UpdateStatus();
        return 0;
    case WM_COMMAND:
        OnCommand(LOWORD(wp), HIWORD(wp));
        return 0;
    case WM_HSCROLL:
        if ((HWND)lp == g_vol) {
            g_set.gainDb10 = (int)SendMessageW(g_vol, TBM_GETPOS, 0, 0);
            g_engine.SetGainDb(g_set.gainDb10 / 10.0);
            UpdateVolLabel();
            if (LOWORD(wp) == TB_ENDTRACK) SaveSettings();
        } else if ((HWND)lp == g_musicVol) {
            g_set.musicGainDb10 = (int)SendMessageW(g_musicVol, TBM_GETPOS, 0, 0);
            g_engine.SetMusicGainDb(g_set.musicGainDb10 / 10.0);
            UpdateMusicVolLabel();
            if (LOWORD(wp) == TB_ENDTRACK) SaveSettings();
        } else if ((HWND)lp == g_safe) {
            g_set.safetyMs = (int)SendMessageW(g_safe, TBM_GETPOS, 0, 0);
            g_engine.SetSafetyMs(g_set.safetyMs);
            UpdateSafeLabel();
            if (LOWORD(wp) == TB_ENDTRACK) SaveSettings();
        }
        return 0;
    case WM_TIMER:
        OnTimer(wp);
        return 0;
    case WM_HOTKEY:
        if (wp == HOTKEY_MUTE) ToggleMute();
        return 0;
    case WM_APP_ENGINE: {
        // The audio thread stopped on an error (usually a device was unplugged).
        g_engine.Stop();
        g_lastError = L"Audio stopped (a device may have been unplugged or changed).";
        if (g_wantRunning) SetTimer(h, TIMER_RETRY, 3000, nullptr);
        UpdateStatus();
        UpdateTrayTip();
        return 0;
    }
    case WM_APP_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK) {
            if (IsWindowVisible(h)) ShowWindow(h, SW_HIDE);
            else ShowMain();
        } else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) {
            ShowTrayMenu();
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_MINIMIZE && g_trayAdded) { ShowWindow(h, SW_HIDE); return 0; }
        break;
    case WM_CLOSE:
        if (g_set.trayOnClose && g_trayAdded && !g_quitting) { ShowWindow(h, SW_HIDE); return 0; }
        DestroyWindow(h);
        return 0;
    case WM_ENDSESSION:
        if (wp) { g_engine.Stop(); SaveSettings(); }
        return 0;
    case WM_DESTROY:
        KillTimer(h, TIMER_UI);
        KillTimer(h, TIMER_RETRY);
        UnregisterHotKey(h, HOTKEY_MUTE);
        g_engine.Stop();
        SaveSettings();
        RemoveTray();
        PostQuitMessage(0);
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    }
    if (m == RegisterWindowMessageW(L"TaskbarCreated")) {  // Explorer restarted
        g_trayAdded = false;
        AddTray();
        return 0;
    }
    if (m == RegisterWindowMessageW(L"MicMonitorShow")) {  // second instance asked us to show
        ShowMain();
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int show) {
    g_inst = inst;
    bool startHidden = cmd && wcsstr(cmd, L"--tray") != nullptr;

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\MicMonitorSingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        PostMessageW(HWND_BROADCAST, RegisterWindowMessageW(L"MicMonitorShow"), 0, 0);
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_BAR_CLASSES | ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    HDC dc = GetDC(nullptr);
    g_scale = GetDeviceCaps(dc, LOGPIXELSY) / 96.0;
    ReleaseDC(nullptr, dc);

    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);

    LoadSettings();

    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = kWndClass;
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = {0, 0, S(500), S(636)};
    AdjustWindowRect(&r, style, FALSE);
    HWND w = CreateWindowExW(0, kWndClass, L"MicMonitor - hear your mic through your DAC", style, CW_USEDEFAULT,
                             CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    if (!w) return 1;
    if (!startHidden) {
        ShowWindow(w, show);
        UpdateWindow(w);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(w, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    DeleteObject(g_font);
    CoUninitialize();
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return 0;
}
