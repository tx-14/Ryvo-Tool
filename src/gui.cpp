// Aim-calibration GUI for Ryvo Tool.
// Small dark Win32 window with top tabs (Measure / Graphics / Hotkey / About),
// shown/hidden by a customizable hotkey (default PgUp, only while the host
// emulator window is foreground). Measurement hides the window for 15 s,
// then a beep + reopen shows suggested gains with Apply/Ignore. Emulator
// X/Y sensitivities are displayed as text suggestions only (never written).
#include "gui.h"
#include "flick_measure.h"
#include "hit_verify.h"
#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <shlobj.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

volatile LONG g_lastFpsTenths = 0;
// Shared with main.cpp (declared extern in gui.h): polled by the GL swap hook.
volatile LONG g_measuring = 0;
// Phase 0 hit-verification counters (see hit_verify.h). Fed from GL/input
// threads, reset/read from the GUI thread: every access takes g_hvMu.
static HitVerifyState g_hv;
static std::mutex g_hvMu;
// Shot/hit-pulse timestamps of the current drill (QPC us, same clock as the
// flick samples) so Analyze can link shots to flicks and pulses to shots.
static std::mutex g_hvTimesMu;
static std::vector<unsigned long long> g_shotTimes, g_hitTimes;

namespace {

FlickMeasurer g_meas;
unsigned long long g_deadlineUs = 0;
HWND g_hwnd = nullptr;
HANDLE g_thread = nullptr;
DWORD g_threadId = 0;
HHOOK g_kbdHook = nullptr;
HHOOK g_mouseHook = nullptr;
bool g_capturing = false;
DWORD g_captureTick = 0;
bool s_hotKeyDown = false;
bool s_watchDown = false;      // hotkey watchdog: key state at last poll
int s_watchPendingPolls = 0;   // hotkey watchdog: consecutive down-polls of a fresh edge (confirm at 4)
bool s_watchSuppress = false;  // hotkey watchdog: last edge came from injected input
int s_watchUpPolls = 0;        // consecutive watchdog polls with the key physically up
// drag vars kept for cleanup compatibility; drag is now native WM_NCHITTEST
// and requires no low-level mouse-position replay (that was the jitter bug).
DWORD s_lastHotkeyEventTick = 0; // last hk keydown/keyup seen by the hook (stuck-state timeout)
int g_hoverId = -1;
bool g_glassAcrylic = false;
WNDPROC g_sliderOrig = nullptr;

// Liquid Glass design tokens (single source for the material system)
const COLORREF kTokBgTop = RGB(20, 30, 46);
const COLORREF kTokBgBottom = RGB(11, 16, 24);
const COLORREF kTokPanelRgb = RGB(30, 42, 58);
const BYTE kTokPanelAlpha = 108;
const COLORREF kTokCyan = RGB(56, 189, 248);
const COLORREF kTokBlue = RGB(37, 99, 235);
const COLORREF kTokPanelBackdrop = RGB(26, 38, 54); // panel-over-gradient composite for button fills
double g_chartSamples[240];
int g_chartCount = 0;
int g_chartHead = 0;
DWORD s_lastToggleTick = 0;
int g_tab = 0;
HFONT g_fontBody = nullptr;
HFONT g_fontHead = nullptr;
HBITMAP g_logoBmp = nullptr; // embedded Ryvo emblem (resource 300)
HFONT g_fontSmall = nullptr;
HFONT g_fontLink = nullptr;
HBRUSH g_brushBg = nullptr;
HBRUSH g_brushHeader = nullptr;
HBRUSH g_brushPanel = nullptr;
HBRUSH g_brushFooter = nullptr;
HBRUSH g_brushNull = nullptr;
HANDLE g_fontMemSemi = nullptr;
HANDLE g_fontMemReg = nullptr;
HANDLE g_fontMemMed = nullptr;
const wchar_t* g_famSemi = L"Segoe UI";
const wchar_t* g_famReg = L"Segoe UI";
const wchar_t* g_famMed = L"Segoe UI";
HFONT g_fontBtn = nullptr;

struct PendingResult {
    bool valid = false;
    double hGain = 1.0, vGain = 1.0;
    double emuSensMult = 1.0, emuRatioMult = 1.0;
    int confidence = 0;
    int flicks = 0;
    bool hasH = false, hasV = false; // per-axis suggestion availability
    bool hasSmooth = false;         double smooth = 0.0;
    bool hasDeadzone = false;       int deadzone = 0;
    bool hasSpikeClamp = false;     int spikeClamp = 0;
    bool hasCursorSnap = false;     int cursorSnap = 0;
    bool hasCursorResyncMs = false; int cursorResyncMs = 0;
};
PendingResult g_pending;
bool g_measDone = false; // a measurement finished (controls Measure-again visibility)

std::vector<HWND> g_tabControls[5];
HMODULE g_dllMod = nullptr;

const wchar_t* kClassName = L"Tx14AimCalibrationWindow";
const UINT WM_TOGGLE_GUI = WM_USER + 1;
const UINT WM_CAPTURE_DONE = WM_USER + 2;

enum {
    IDC_TAB0 = 1001, IDC_TAB1 = 1002, IDC_TAB2 = 1003, IDC_TAB3 = 1004, IDC_TAB4 = 1005,
    IDC_SET_AA_LABEL = 6001, IDC_SET_MSAA0 = 6002, IDC_SET_MSAA2 = 6003, IDC_SET_MSAA4 = 6004, IDC_SET_AA_HINT = 6005,
    IDC_SET_PING = 6006, IDC_SET_PING_HINT = 6007, IDC_SET_FPS = 6008,
    IDC_MEAS_INSTR = 2001, IDC_MEAS_CUR = 2002, IDC_MEAS_START = 2003,
    IDC_MEAS_RESULT = 2004, IDC_MEAS_APPLY = 2005, IDC_MEAS_IGNORE = 2006,
    IDC_MEAS_RESTORE = 2007, IDC_MEAS_RETRY = 2008,
    IDC_GFX_LABEL = 2101, IDC_GFX_SLIDER = 2102, IDC_GFX_VALUES = 2103,
    IDC_GFX_FPS = 2104, IDC_GFX_HINT = 2105,
    IDC_GFX_PRESET0 = 2106, IDC_GFX_PRESET1 = 2107, IDC_GFX_PRESET2 = 2108, IDC_GFX_PRESET3 = 2109, IDC_GFX_CHART = 2110,
    IDC_HK_CUR = 3001, IDC_HK_CHANGE = 3002, IDC_HK_STATUS = 3003, IDC_HK_SOUND = 3004,
    IDC_HK_TIP = 3005, IDC_HK_NOTE = 3006,
    IDC_HDR_TITLE = 5000, IDC_HDR_SUB = 5001, IDC_HDR_VER = 5002, IDC_FOOTER = 5003,
    IDC_LINK_DISCORD = 5004, IDC_LINK_GITHUB = 5005,
    IDC_FOOTER_DOT = 5007, IDC_FOOTER_STATE = 5008, IDC_HDR_LOGO = 5010,
    IDC_ABOUT1 = 4001, IDC_ABOUT2 = 4002, IDC_ABOUT3 = 4003, IDC_ABOUT4 = 4004, IDC_ABOUT5 = 4005,
    IDC_TIMER = 1, IDC_HK_WATCH = 2
};

void DbgLog(const char* s)
{
    OutputDebugStringA("[RYVO-GUI] ");
    OutputDebugStringA(s);
    OutputDebugStringA("\n");
}

std::wstring KeyNameForVk(int vk)
{
    switch (vk) {
        case VK_PRIOR: return L"PgUp";
        case VK_NEXT: return L"PgDn";
        case VK_INSERT: return L"Insert";
        case VK_DELETE: return L"Delete";
        case VK_HOME: return L"Home";
        case VK_END: return L"End";
        case VK_SPACE: return L"Space";
        case VK_XBUTTON1: return L"Mouse X1";
        case VK_XBUTTON2: return L"Mouse X2";
        case VK_LBUTTON: return L"Mouse L";
        case VK_RBUTTON: return L"Mouse R";
        case VK_MBUTTON: return L"Mouse M";
        default: break;
    }
    if (vk >= VK_F1 && vk <= VK_F12) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::wstring(1, (wchar_t)vk);
    UINT scan = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
    wchar_t buf[64] = {0};
    if (scan && GetKeyNameTextW((LONG)(scan << 16), buf, 64)) return buf;
    return L"Key " + std::to_wstring(vk);
}

std::wstring HotkeyDisplay()
{
    int mods = TxUiHotkeyMods();
    std::wstring s;
    if (mods & MOD_CONTROL) s += L"Ctrl+";
    if (mods & MOD_ALT) s += L"Alt+";
    if (mods & MOD_SHIFT) s += L"Shift+";
    s += KeyNameForVk(TxUiHotkeyVk());
    return s;
}

int CurrentModsMask()
{
    int m = 0;
    if (GetAsyncKeyState(VK_CONTROL) & 0x8000) m |= MOD_CONTROL;
    if (GetAsyncKeyState(VK_MENU) & 0x8000) m |= MOD_ALT;
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) m |= MOD_SHIFT;
    return m;
}

// Foreground snapshot: captured ONCE per hotkey event and used for the
// whole decision. Re-querying after slow logging raced in the field
// (attempt log saw pidMatch=1, the gate milliseconds later saw pidMatch=0
// because BlueStacks activation moved the foreground window meanwhile).
struct FgSnapshot {
    HWND fg = nullptr;
    DWORD pid = 0;
    bool pidMatch = false;
    bool freeFire = false;
    bool ours = false;
    wchar_t cls[128] = {};
    wchar_t title[256] = {};
};

bool IsBlueStacksPlayerWindow(const wchar_t* cls, const wchar_t* title)
{
    if (wcsstr(cls, L"QWindowIcon")) return true;
    if (wcsstr(title, L"MSI App Player")) return true;
    if (wcsstr(title, L"BlueStacks")) return true;
    return false;
}

FgSnapshot CaptureForegroundSnapshot()
{
    FgSnapshot s;
    s.fg = GetForegroundWindow();
    if (!s.fg) return s;
    GetWindowThreadProcessId(s.fg, &s.pid);
    s.pidMatch = (s.pid == GetCurrentProcessId());
    s.freeFire = TxIsFreeFireForeground();
    GetClassNameW(s.fg, s.cls, 128);
    GetWindowTextW(s.fg, s.title, 256);
    // Accept our own window (toggle-off while the GUI itself is focused),
    // or ONLY while Free Fire is the displayed guest app (in the launcher
    // the hotkey is intentionally dead - by user request 2026-12-11).
    // This relies on the guest tracker in main.cpp, whose Player.log path
    // resolution was fixed the same day (SHGetFolderPathW); with the
    // tracker working, freeFire is true exactly while FF is displayed.
    // (Earlier field failure: the tracker silently never resolved its
    // path, so this gate rejected every press - pidMatch=1, freeFire=0.)
    s.ours = (s.fg == g_hwnd) ||
             (s.freeFire && (s.pidMatch || IsBlueStacksPlayerWindow(s.cls, s.title)));
    return s;
}

bool ForegroundIsOurs()
{
    return CaptureForegroundSnapshot().ours;
}

bool CaptureStillValid()
{
    if (!g_capturing) return false;
    if (GetTickCount() - g_captureTick > 10000) { g_capturing = false; return false; } // 10 s, not 30
    if (!ForegroundIsOurs()) { g_capturing = false; return false; }
    return true;
}

bool IsBareModifier(int vk)
{
    return vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU ||
           vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_LCONTROL ||
           vk == VK_RCONTROL || vk == VK_LMENU || vk == VK_RMENU;
}

void PlayRing()
{
    if (!TxUiSoundOn()) return;
    MessageBeep(MB_ICONASTERISK);
}

// --- emulator sensitivity suggestion (read-only text) -----------------------
struct EmuSens { bool found = false; double sens = 1.0; double ratioY = 0.4; };
EmuSens ReadEmulatorSens()
{
    EmuSens out;
    wchar_t exePath[MAX_PATH] = {0};
    if (!GetModuleFileNameW(nullptr, exePath, MAX_PATH)) return out;
    wchar_t* slash = wcsrchr(exePath, L'\\');
    if (!slash) return out;
    *slash = 0;
    wchar_t* dirName = slash;
    while (dirName > exePath && *(dirName - 1) != L'\\') --dirName;
    wchar_t pd[MAX_PATH] = {};
    {
        // SHGetFolderPathW(CSIDL_COMMON_APPDATA) dynamically (both header
        // sets declare it; a hand-typed FOLDERID GUID proved wrong in the
        // field - see main.cpp GetProgramDataDirW).
        typedef HRESULT (WINAPI *PFN_SHGetFolderPathW)(HWND, int, HANDLE, DWORD, LPWSTR);
        HMODULE sh32 = GetModuleHandleW(L"shell32.dll");
        if (!sh32) sh32 = LoadLibraryW(L"shell32.dll");
        PFN_SHGetFolderPathW pfn = sh32 ? (PFN_SHGetFolderPathW)GetProcAddress(sh32, "SHGetFolderPathW") : nullptr;
        bool ok = pfn && SUCCEEDED(pfn(nullptr, 0x0023 /*CSIDL_COMMON_APPDATA*/, nullptr, 0, pd)) && pd[0];
        if (!ok) {
            DWORD n = GetEnvironmentVariableW(L"ProgramData", pd, MAX_PATH);
            if (!n || n >= MAX_PATH) return out;
        }
    }
    wchar_t cfgPath[1024];
    swprintf_s(cfgPath, L"%s\\%s\\Engine\\UserData\\InputMapper\\com.dts.freefireth.cfg", pd, dirName);
    HANDLE h = CreateFileW(cfgPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return out;
    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 4 * 1024 * 1024) { CloseHandle(h); return out; }
    std::vector<char> buf((size_t)sz.QuadPart + 1);
    DWORD rd = 0;
    if (!ReadFile(h, buf.data(), (DWORD)sz.QuadPart, &rd, nullptr)) { CloseHandle(h); return out; }
    CloseHandle(h);
    std::string text(buf.data(), rd);
    auto findNum = [&](const char* key) -> double {
        std::string pat = std::string("\"") + key + "\"";
        size_t pos = text.find(pat);
        if (pos == std::string::npos) return -1.0;
        size_t colon = text.find(':', pos + pat.size());
        if (colon == std::string::npos) return -1.0;
        return strtod(text.c_str() + colon + 1, nullptr);
    };
    double s = findNum("Sensitivity");
    double r = findNum("SensitivityRatioY");
    if (s > 0 && r > 0) { out.found = true; out.sens = s; out.ratioY = r; }
    return out;
}

void RefreshLabels(bool syncSlider = true)
{
    if (!g_hwnd) return;
    double h, v;
    TxUiGains(h, v);
    wchar_t buf[256];
    HWND c = GetDlgItem(g_hwnd, IDC_MEAS_CUR);
    if (c) { swprintf_s(buf, L"Current gains:  HGain %.2f   ·   VGain %.2f", h, v); SetWindowTextW(c, buf); }
    c = GetDlgItem(g_hwnd, IDC_HK_CUR);
    if (c) { std::wstring t = L"Current hotkey: " + HotkeyDisplay(); SetWindowTextW(c, t.c_str()); InvalidateRect(c, nullptr, TRUE); }
    c = GetDlgItem(g_hwnd, IDC_HK_SOUND);
    if (c) SetWindowTextW(c, TxUiSoundOn() ? L"Sound: On" : L"Sound: Off");
    double bias = 0, bl = 0;
    TxUiBiasGains(bias, bl);
    c = GetDlgItem(g_hwnd, IDC_GFX_VALUES);
    if (c) { int red = (int)((bias - 1.0) / 2.0 * 100.0 + 0.5); if (red < 0) red = 0; if (red > 100) red = 100; swprintf_s(buf, L"Bias %.2f      BiasLarge %.2f      (reduction %d%%)", bias, bl, red); SetWindowTextW(c, buf); }
    c = GetDlgItem(g_hwnd, IDC_GFX_SLIDER);
    if (c && syncSlider) {
        int pct = (int)((bias - 1.0) / 2.0 * 100.0 + 0.5);
        if (pct < 0) pct = 0; if (pct > 100) pct = 100;
        SendMessageW(c, TBM_SETPOS, TRUE, pct);
        SendMessageW(c, TBM_SETSELSTART, TRUE, 0);
        SendMessageW(c, TBM_SETSELEND, TRUE, pct);
    }
    c = GetDlgItem(g_hwnd, IDC_MEAS_RESTORE);
    if (c) EnableWindow(c, TxUiCalApplied() ? TRUE : FALSE);
}

void ShowTab(int tab)
{
    if (tab < 0 || tab > 4 || !g_hwnd) return;
    g_tab = tab;
    for (int t = 0; t < 5; ++t)
        for (HWND h : g_tabControls[t]) ShowWindow(h, t == tab ? SW_SHOWNA : SW_HIDE);
    {   // Measure-again only after a finished measurement with no suggestion
        HWND retry = GetDlgItem(g_hwnd, IDC_MEAS_RETRY);
        if (retry) ShowWindow(retry, (tab == 0 && g_measDone && !g_pending.valid) ? SW_SHOWNA : SW_HIDE);
    }
    for (int i = 0; i < 5; ++i) InvalidateRect(GetDlgItem(g_hwnd, IDC_TAB0 + i), nullptr, TRUE);
    RefreshLabels();
}

// Phase 0: one-line hit-verification counter summary for XAdyoGraphico.log.
static void HitVerifySummary(const char* tag)
{
    unsigned long long frames, shots, pulses, dedup, redPx, yellowPx, whitePx, head, body;
    {
        std::lock_guard<std::mutex> lk(g_hvMu);
        frames = g_hv.frames; shots = g_hv.shots; pulses = g_hv.pulses; dedup = g_hv.pulsesDedup;
        redPx = g_hv.redPx; yellowPx = g_hv.yellowPx; whitePx = g_hv.whitePx;
        head = g_hv.headPulses; body = g_hv.bodyPulses;
    }
    char b[256];
    snprintf(b, sizeof(b),
             "hitverify[%s]: frames=%llu shots=%llu pulses=%llu dedup=%llu redpx=%llu yellowpx=%llu whitepx=%llu head=%llu body=%llu",
             tag, frames, shots, pulses, dedup, redPx, yellowPx, whitePx, head, body);
    TxGuiLog(b);
}

void StartMeasurement()
{
    g_capturing = false;
    g_meas.Clear();
    g_pending.valid = false;
    g_measDone = false;
    { std::lock_guard<std::mutex> lk(g_hvMu); g_hv.Reset(); } // Phase 0 counters start clean with each drill
    if (g_hwnd) EnableWindow(GetDlgItem(g_hwnd, IDC_MEAS_APPLY), FALSE);
    {
        std::lock_guard<std::mutex> lk(g_hvTimesMu);
        g_shotTimes.clear();
        g_hitTimes.clear();
    }
    InterlockedExchange(&g_measuring, 1);
    g_deadlineUs = TxQpcNowUs() + 15000000ULL;
    if (g_hwnd) ShowWindow(g_hwnd, SW_HIDE);
    DbgLog("measurement started (15s, window hidden)");
    TxGuiLog("measurement started (15s, window hidden)");
    if (TxUiHitVerifyOn()) {
        int roi = 160, mc = 20;
        TxUiHitVerifyParams(&roi, &mc);
        char b[128];
        snprintf(b, sizeof(b), "hitverify: armed roi=%d minCount=%d", roi, mc);
        TxGuiLog(b);
    } else {
        TxGuiLog("hitverify: OFF (HitVerify=0)");
    }
}

void FinishMeasurement()
{
    InterlockedExchange(&g_measuring, 0);
    HitVerifySummary("end"); // Phase 0: totals for the user's manual-count check
    std::vector<unsigned long long> shotT, hitT;
    {
        std::lock_guard<std::mutex> lk(g_hvTimesMu);
        shotT = g_shotTimes;
        hitT = g_hitTimes;
    }
    double curH = 1.0, curV = 1.0;
    TxUiGains(curH, curV);
    const bool hvActive = TxUiHitVerifyOn();
    HitColorCounts colors;
    {
        std::lock_guard<std::mutex> lk(g_hvMu);
        colors.head = (int)g_hv.headPulses;
        colors.body = (int)g_hv.bodyPulses;
    }
    CalibrationSuggestion s = g_meas.Analyze(curH, curV, hvActive ? &colors : nullptr);
    {
        // Full diagnostics go to the log only; the GUI shows values, not tests.
        char hb[512];
        snprintf(hb, sizeof(hb),
                 "hitverify[result]: hv=%d red=%d yellow=%d above=%d avgLift=%.1f flicks=%d enough=%d "
                 "medH=%.3f medV=%.3f iqrH=%.3f iqrV=%.3f nH=%d nV=%d "
                 "smooth=%.2f/%d dz=%d/%d spike=%d/%d snap=%d/%d resync=%d/%d dropped=%d emuMult=%.3f/%.3f",
                 (int)hvActive, colors.head, colors.body,
                 s.aboveCount, s.avgLiftPx, s.totalFlicks, (int)s.enough,
                 s.medianRatioH, s.medianRatioV, s.iqrRatioH, s.iqrRatioV, s.ratiosH, s.ratiosV,
                 s.suggestedSmooth, (int)s.hasSmooth, s.suggestedDeadzone, (int)s.hasDeadzone,
                 s.suggestedSpikeClamp, (int)s.hasSpikeClamp, s.suggestedCursorSnap, (int)s.hasCursorSnap,
                 s.suggestedCursorResyncMs, (int)s.hasCursorResyncMs, s.droppedSamples,
                 s.emuSensMultiplier, s.emuRatioMultiplier);
        TxGuiLog(hb);
    }
    g_pending.hGain = s.suggestedHGain;
    g_pending.vGain = s.suggestedVGain;
    g_pending.emuSensMult = s.emuSensMultiplier;
    g_pending.emuRatioMult = s.emuRatioMultiplier;
    g_pending.confidence = s.confidence;
    g_pending.flicks = s.totalFlicks;
    g_pending.valid = s.enough;
    g_pending.hasH = s.enoughH;
    g_pending.hasV = s.enoughV;
    g_pending.hasSmooth = s.hasSmooth;             g_pending.smooth = s.suggestedSmooth;
    g_pending.hasDeadzone = s.hasDeadzone;         g_pending.deadzone = s.suggestedDeadzone;
    g_pending.hasSpikeClamp = s.hasSpikeClamp;     g_pending.spikeClamp = s.suggestedSpikeClamp;
    g_pending.hasCursorSnap = s.hasCursorSnap;     g_pending.cursorSnap = s.suggestedCursorSnap;
    g_pending.hasCursorResyncMs = s.hasCursorResyncMs; g_pending.cursorResyncMs = s.suggestedCursorResyncMs;
    g_measDone = true;

    // GUI shows ONLY the suggested values (current -> proposed), nothing else.
    wchar_t buf[512];
    HWND res = GetDlgItem(g_hwnd, IDC_MEAS_RESULT);
    if (!s.enough) {
        swprintf_s(buf, L"No precise suggestion yet.");
    } else {
        double cSmooth = 0.0; int cDz = 0, cSpike = 0, cSnap = 0, cResync = 0; bool cLow = false;
        TxUiInputParams(cSmooth, cDz, cSpike, cSnap, cResync, cLow);
        wchar_t line[128];
        buf[0] = 0;
        if (s.enoughH) swprintf_s(buf, L"HGain %.2f -> %.2f", curH, s.suggestedHGain);
        if (s.enoughV) {
            swprintf_s(line, buf[0] ? L"\nVGain %.2f -> %.2f" : L"VGain %.2f -> %.2f", curV, s.suggestedVGain);
            wcscat_s(buf, line);
        }
        // Emulator X/Y suggestion (text only, never written): the same
        // per-axis median ratios, applied to the values read from the
        // emulator cfg. X shown only with H evidence, Y only with V.
        {
            EmuSens emu = ReadEmulatorSens();
            if (s.enoughH) {
                if (emu.found) swprintf_s(line, L"\nEmulator X: %.2f -> %.2f", emu.sens, emu.sens * s.emuSensMultiplier);
                else swprintf_s(line, L"\nEmulator X: x%.2f", s.emuSensMultiplier);
                wcscat_s(buf, line);
            }
            if (s.enoughV) {
                if (emu.found) swprintf_s(line, L"\nEmulator Y: %.2f -> %.2f", emu.ratioY, emu.ratioY * s.emuRatioMultiplier);
                else swprintf_s(line, L"\nEmulator Y: x%.2f", s.emuRatioMultiplier);
                wcscat_s(buf, line);
            }
        }
        if (s.hasSmooth) { swprintf_s(line, L"\nSmooth %.2f -> %.2f", cSmooth, s.suggestedSmooth); wcscat_s(buf, line); }
        if (s.hasDeadzone) { swprintf_s(line, L"\nDeadzone %d -> %d", cDz, s.suggestedDeadzone); wcscat_s(buf, line); }
        if (s.hasSpikeClamp) { swprintf_s(line, L"\nSpikeClamp %d -> %d", cSpike, s.suggestedSpikeClamp); wcscat_s(buf, line); }
        if (s.hasCursorSnap) { swprintf_s(line, L"\nCursorSnap %d -> %d", cSnap, s.suggestedCursorSnap); wcscat_s(buf, line); }
        if (s.hasCursorResyncMs) { swprintf_s(line, L"\nCursorResyncMs %d -> %d", cResync, s.suggestedCursorResyncMs); wcscat_s(buf, line); }
        (void)cLow;
    }
    if (res) SetWindowTextW(res, buf);
    {
        HWND retry = GetDlgItem(g_hwnd, IDC_MEAS_RETRY);
        if (retry) ShowWindow(retry, s.enough ? SW_HIDE : SW_SHOWNA);
    }
    EnableWindow(GetDlgItem(g_hwnd, IDC_MEAS_APPLY), s.enough ? TRUE : FALSE);
    EnableWindow(GetDlgItem(g_hwnd, IDC_MEAS_IGNORE), TRUE);
    PlayRing();
    if (g_hwnd) {
        ShowWindow(g_hwnd, SW_SHOWNORMAL);
        BringWindowToTop(g_hwnd);
        SetForegroundWindow(g_hwnd);
    }
    DbgLog("measurement finished");
    TxGuiLog("measurement finished");
}

void CancelMeasurementShow()
{
    InterlockedExchange(&g_measuring, 0);
    if (g_hwnd) EnableWindow(GetDlgItem(g_hwnd, IDC_MEAS_APPLY), FALSE);
    HitVerifySummary("cancel");
    if (g_hwnd) {
        ShowWindow(g_hwnd, SW_SHOWNORMAL);
        SetForegroundWindow(g_hwnd);
    }
}

// --- low-level hooks ---------------------------------------------------------
bool RequestToggleGuiEx(bool preAuthorized)
{
    DWORD now = GetTickCount();
    if (now - s_lastToggleTick < 180) { TxGuiLog("gui-toggle: rejected (debounce)"); return false; }
    if (!g_hwnd) { TxGuiLog("gui-toggle: rejected (no window)"); return false; }
    // lParam=1 carries the snapshot decision to the handler so it does not
    // re-derive the foreground gate after the fact (another race).
    if (!PostMessageW(g_hwnd, WM_USER + 1, 0, preAuthorized ? 1 : 0)) {
        TxGuiLog("gui-toggle: rejected (post failed)");
        return false;
    }
    s_lastToggleTick = now;
    return true;
}

bool RequestToggleGui()
{
    return RequestToggleGuiEx(false);
}

void WideToAnsi(const wchar_t* w, char* out, size_t outSize)
{
    out[0] = 0;
    if (!w || !outSize) return;
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, (int)outSize, nullptr, nullptr);
    for (char* p = out; *p; ++p) if (*p == '\r' || *p == '\n') *p = '?';
}

// Attempt log from the entry snapshot (never re-queries the foreground).
void LogHotkeyAttemptSnap(const char* src, int vk, bool injected, const FgSnapshot& snap)
{
    char cls[128] = "";
    char title[256] = "";
    WideToAnsi(snap.cls, cls, sizeof(cls));
    WideToAnsi(snap.title, title, sizeof(title));
    // No EnumWindows probe here: this runs in the LL keyboard hook, where
    // slow work risks the OS silently removing the hook (300ms budget).
    const int overlayVis = -1;
    unsigned long polls = 0, warps = 0;
    TxGuiInputCounters(polls, warps);
    unsigned long nowTick = (unsigned long)GetTickCount();
    unsigned long warpT = TxLastWarpTick(), rawT = TxLastRawTick();
    unsigned long warpAge = warpT ? (nowTick - warpT) : 9999999UL;
    unsigned long rawAge = rawT ? (nowTick - rawT) : 9999999UL;
    char buf[768];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                "gui-hotkey src=%s vk=%d injected=%d fg=%p pidMatch=%d freeFire=%d guiVisible=%d overlayVis=%d warpAgeMs=%lu rawAgeMs=%lu fgClass=%.100s fgTitle=%.200s cursorPolls=%lu cursorWarps=%lu",
                src, vk, (int)injected, (void*)snap.fg, (int)snap.pidMatch, (int)snap.freeFire,
                (g_hwnd && IsWindowVisible(g_hwnd)) ? 1 : 0, overlayVis, warpAge, rawAge, cls, title, polls, warps);
    TxGuiLog(buf);
}

// Why a hotkey attempt did not toggle, with the full entry snapshot (fg
// handle/class/title and both PIDs) so the next failure is diagnosable
// from XAdyoGraphico.log alone.
void LogHotkeyRejectSnap(const char* src, int vk, const char* reason, const FgSnapshot& snap)
{
    char cls[128] = "";
    char title[256] = "";
    WideToAnsi(snap.cls, cls, sizeof(cls));
    WideToAnsi(snap.title, title, sizeof(title));
    char buf[640];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                "gui-hotkey REJECTED src=%s vk=%d reason=%s mods=%d wantMods=%d freeFire=%d pidMatch=%d fg=%p fgPid=%lu curPid=%lu ours=%d guiVisible=%d fgClass=%.100s fgTitle=%.200s",
                src, vk, reason, CurrentModsMask(), TxUiHotkeyMods(),
                (int)snap.freeFire, (int)snap.pidMatch, (void*)snap.fg,
                (unsigned long)snap.pid, (unsigned long)GetCurrentProcessId(), (int)snap.ours,
                (g_hwnd && IsWindowVisible(g_hwnd)) ? 1 : 0, cls, title);
    TxGuiLog(buf);
}

// Hotkey watchdog: a 50 ms GetAsyncKeyState poll that recovers from two hook
// failures seen in the field -- a keydown the BlueStacks hook chain swallowed
// (press produced no gui-hotkey line at all), and a keyup we never saw (which
// left s_hotKeyDown stuck and silently debounced every later press). The hook
// path stays primary: if it already owns this press (s_hotKeyDown) the poll
// does nothing. A fresh edge only ARMs; it fires after 4 consecutive down
// polls (~200ms), which an instant synthetic tap (SendInput down+up) can
// never survive and which gives the hook ample time to flag injected input
// (the observed race: poll before the hook callback sets s_watchSuppress).
static void WatchHotkeyPoll()
{
    const int hkVk = TxUiHotkeyVk();
    const bool down = (GetAsyncKeyState(hkVk) & 0x8000) != 0;
    if (!down) {
        if (s_watchDown) { // physical release: clear even if the hook missed it
            s_hotKeyDown = false;
            s_watchSuppress = false;
        }
        // Unconditional stuck-state recovery: two consecutive up polls clear
        // the down flag even if this watchdog never saw the press (quick tap
        // swallowed by the hook chain + missed keyup left it stuck forever).
        if (++s_watchUpPolls >= 2) {
            s_hotKeyDown = false;
            s_watchSuppress = false;
        }
        s_watchPendingPolls = 0; // an unconfirmed edge dies with the release
        s_watchDown = false;
        return;
    }
    s_watchUpPolls = 0;
    if (!s_watchDown) {
        s_watchDown = true;
        s_watchPendingPolls = 1; // fresh edge: needs 4 consecutive down-polls (~200ms)
        return;
    }
    if (s_watchPendingPolls) {
        // Confirm only after ~200ms of continuous hold: an injected edge
        // gives the hook ample time to flag s_watchSuppress first (the old
        // 2-poll/100ms window could be beaten by a delayed hook callback).
        if (++s_watchPendingPolls < 4) return;
        s_watchPendingPolls = 0;
        if (!s_watchSuppress && !s_hotKeyDown && !g_capturing) {
            // Snapshot first, decide on it, log after: never re-query the
            // foreground after slow logging (the observed pidMatch flip).
            const FgSnapshot snap = CaptureForegroundSnapshot();
            if (CurrentModsMask() != TxUiHotkeyMods()) {
                LogHotkeyAttemptSnap("watch", hkVk, false, snap);
                LogHotkeyRejectSnap("watch", hkVk, "mods", snap);
            } else if (!snap.ours) {
                LogHotkeyAttemptSnap("watch", hkVk, false, snap);
                LogHotkeyRejectSnap("watch", hkVk, "foreground", snap);
            } else {
                // Reserve the down flag only after the toggle attempt, so a
                // debounced/failed post never wedges the state by itself.
                RequestToggleGuiEx(true);
                s_hotKeyDown = true;
                s_lastHotkeyEventTick = GetTickCount();
                LogHotkeyAttemptSnap("watch", hkVk, false, snap);
            }
        }
    }
}

LRESULT CALLBACK KbdProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION) {
        KBDLLHOOKSTRUCT* k = (KBDLLHOOKSTRUCT*)lParam;
        const bool injected = (k->flags & LLKHF_INJECTED) != 0;
        if (g_capturing && CaptureStillValid()) {
            // A release seen during capture must clear the hotkey-down state,
            // otherwise a missed keyup later debounced every fresh press.
            if (!injected && (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) &&
                (int)k->vkCode == TxUiHotkeyVk())
                s_hotKeyDown = false;
            if (!injected && (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN)) {
                if (k->vkCode == VK_ESCAPE) {
                    g_capturing = false;
                    if (g_hwnd) PostMessageW(g_hwnd, WM_USER + 2, 0, 0);
                    return 1;
                }
                if (!IsBareModifier((int)k->vkCode)) {
                    TxUiSetHotkey((int)k->vkCode, CurrentModsMask());
                    s_hotKeyDown = true;
                    g_capturing = false;
                    if (g_hwnd) PostMessageW(g_hwnd, WM_USER + 2, 0, 0);
                    return 1;
                }
            }
            return CallNextHookEx(g_kbdHook, code, wParam, lParam);
        }
        const int hkVk = TxUiHotkeyVk();
        if ((int)k->vkCode == hkVk) {
            if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
                s_hotKeyDown = false;
                s_watchSuppress = false; // any release re-arms the watchdog
                s_watchDown = false;
                s_watchPendingPolls = 0;
                s_lastHotkeyEventTick = GetTickCount();
            } else if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
                if (injected) s_watchSuppress = true; // synthetic: watchdog must skip it too
                else s_watchSuppress = false; // physical press must disarm injected state
                // Stuck-state timeout: a keydown arriving >1s after the last
                // hk hook event cannot be an auto-repeat of the stuck press
                // (repeats arrive far faster), so treat it as a fresh press.
                const DWORD nowEv = GetTickCount();
                if (s_hotKeyDown && s_lastHotkeyEventTick &&
                    nowEv - s_lastHotkeyEventTick > 1000) {
                    s_hotKeyDown = false;
                    TxGuiLog("gui-hotkey: recovered stuck down-state (event-gap timeout)");
                }
                s_lastHotkeyEventTick = nowEv;
                const bool first = !s_hotKeyDown;
                // Snapshot the foreground ONCE, decide on it, log afterwards.
                // (Field failure: the slow attempt log flipped pidMatch
                // between the log and a re-queried gate check.)
                const FgSnapshot snap = CaptureForegroundSnapshot();
                if (injected) {
                    if (first) {
                        LogHotkeyAttemptSnap("kbd", hkVk, injected, snap);
                        LogHotkeyRejectSnap("kbd", hkVk, "injected", snap);
                    }
                } else if (CurrentModsMask() != TxUiHotkeyMods()) {
                    if (first) {
                        LogHotkeyAttemptSnap("kbd", hkVk, injected, snap);
                        LogHotkeyRejectSnap("kbd", hkVk, "mods", snap);
                    }
                } else if (!snap.ours) {
                    if (first) {
                        LogHotkeyAttemptSnap("kbd", hkVk, injected, snap);
                        LogHotkeyRejectSnap("kbd", hkVk, "foreground", snap);
                    }
                } else {
                    // Toggle attempt first; reserve the down flag only after
                    // it (still within this press, so repeats stay suppressed
                    // and the watchdog/keyup/timeout layers can clear it).
                    if (first) {
                        RequestToggleGuiEx(true);
                        LogHotkeyAttemptSnap("kbd", hkVk, injected, snap);
                    }
                    s_hotKeyDown = true;
                    return 1; // swallow repeats / debounced presses while game is foreground
                }
            }
        }
    }
    return CallNextHookEx(g_kbdHook, code, wParam, lParam);
}

LRESULT CALLBACK MouseProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION && wParam == WM_MOUSEMOVE && g_hwnd && IsWindowVisible(g_hwnd)) {
        MSLLHOOKSTRUCT* mm = (MSLLHOOKSTRUCT*)lParam;
        POINT pt = mm->pt;
        ScreenToClient(g_hwnd, &pt);
        HWND child = ChildWindowFromPoint(g_hwnd, pt);
        int hid = child ? GetDlgCtrlID(child) : -1;
        bool isBtn = (hid >= IDC_TAB0 && hid <= IDC_TAB4) || hid == IDC_MEAS_START || hid == IDC_MEAS_RETRY || hid == IDC_MEAS_APPLY ||
                     (hid >= IDC_SET_MSAA0 && hid <= IDC_SET_MSAA4) || hid == IDC_SET_PING || hid == IDC_SET_FPS ||
                     hid == IDC_MEAS_IGNORE || hid == IDC_MEAS_RESTORE ||
                     (hid >= IDC_GFX_PRESET0 && hid <= IDC_GFX_PRESET3) || hid == IDC_HK_CHANGE || hid == IDC_HK_SOUND;
        if (!isBtn) hid = -1;
        if (hid != g_hoverId) {
            int old = g_hoverId;
            g_hoverId = hid;
            PostMessageW(g_hwnd, WM_USER + 3, (WPARAM)hid, (LPARAM)old);
        }
        return CallNextHookEx(g_mouseHook, code, wParam, lParam);
    }
    if (code == HC_ACTION && wParam == WM_XBUTTONDOWN) {
        MSLLHOOKSTRUCT* m = (MSLLHOOKSTRUCT*)lParam;
        const bool injected = (m->flags & LLMHF_INJECTED) != 0;
        int xb = (int)HIWORD(m->mouseData); // 1=X1, 2=X2
        if (!injected && g_capturing && CaptureStillValid() && xb >= 1 && xb <= 2) {
            TxUiSetHotkey(xb == 1 ? VK_XBUTTON1 : VK_XBUTTON2, CurrentModsMask());
            g_capturing = false;
            if (g_hwnd) PostMessageW(g_hwnd, WM_USER + 2, 0, 0);
            return 1;
        }
        int hk = TxUiHotkeyVk();
        if ((hk == VK_XBUTTON1 && xb == 1) || (hk == VK_XBUTTON2 && xb == 2)) {
            const FgSnapshot snap = CaptureForegroundSnapshot();
            if (injected) {
                LogHotkeyAttemptSnap("mouse", hk, injected, snap);
                LogHotkeyRejectSnap("mouse", hk, "injected", snap);
            } else if (CurrentModsMask() != TxUiHotkeyMods()) {
                LogHotkeyAttemptSnap("mouse", hk, injected, snap);
                LogHotkeyRejectSnap("mouse", hk, "mods", snap);
            } else if (!snap.ours) {
                LogHotkeyAttemptSnap("mouse", hk, injected, snap);
                LogHotkeyRejectSnap("mouse", hk, "foreground", snap);
            } else {
                s_hotKeyDown = true; // like the keyboard path: watchdog must not re-fire while held
                RequestToggleGuiEx(true);
                LogHotkeyAttemptSnap("mouse", hk, injected, snap);
                return 1; // swallow even when debounced, like the keyboard path
            }
        }
    }
    if (code == HC_ACTION && wParam == WM_XBUTTONUP) s_hotKeyDown = false;
    return CallNextHookEx(g_mouseHook, code, wParam, lParam);
}

HWND AddControl(HWND parent, int tab, const wchar_t* cls, const wchar_t* text, DWORD style,
                int id, int x, int y, int w, int h, HFONT font)
{
    HWND c = CreateWindowExW(0, cls, text, style | WS_CHILD, x, y, w, h, parent, (HMENU)(INT_PTR)id, g_dllMod, nullptr);
    if (c) {
        if (font) SendMessageW(c, WM_SETFONT, (WPARAM)font, TRUE);
        if (tab >= 0 && tab < 5) g_tabControls[tab].push_back(c);
    } else {
        DbgLog("control create failed");
    }
    return c;
}

// (Removed: unused GlassFill*/GlassShapeOnDC raster helpers - no callers
// remained after the layered-window material rewrite; see ApplyGlass.)

int SliderPosFromX(HWND sl, int x)
{
    RECT rc;
    GetClientRect(sl, &rc);
    const int thumbW = 22;
    int span = (rc.right - rc.left) - thumbW;
    if (span < 1) span = 1;
    int pos = (int)(((x - thumbW / 2) * 100 + span / 2) / span);
    if (pos < 0) pos = 0;
    if (pos > 100) pos = 100;
    return pos;
}

void SliderNotify(HWND sl, int pos, bool release)
{
    HWND parent = GetParent(sl);
    if (!parent) return;
    SendMessageW(sl, TBM_SETPOS, TRUE, pos);
    PostMessageW(parent, WM_HSCROLL, MAKEWPARAM(SB_THUMBTRACK, pos), (LPARAM)sl);
    if (release) {
        NMHDR nm = {};
        nm.hwndFrom = sl;
        nm.idFrom = IDC_GFX_SLIDER;
        nm.code = NM_RELEASEDCAPTURE;
        SendMessageW(parent, WM_NOTIFY, (WPARAM)sl, (LPARAM)&nm);
    }
}

// Custom slider interaction: drag from anywhere on the track + mouse-wheel.
// The native trackbar tracking loop is bypassed (it interacted badly with
// live selection updates); all position notifications still flow through the
// parent's existing WM_HSCROLL / NM_RELEASEDCAPTURE handlers.
LRESULT CALLBACK SliderProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_LBUTTONDOWN) {
        SetCapture(hwnd);
        SliderNotify(hwnd, SliderPosFromX(hwnd, (short)LOWORD(lParam)), false);
        return 0;
    }
    if (msg == WM_MOUSEMOVE && GetCapture() == hwnd) {
        int pos = SliderPosFromX(hwnd, (short)LOWORD(lParam));
        int cur = (int)SendMessageW(hwnd, TBM_GETPOS, 0, 0);
        if (pos != cur) SliderNotify(hwnd, pos, false);
        return 0;
    }
    if (msg == WM_LBUTTONUP) {
        int pos = SliderPosFromX(hwnd, (short)LOWORD(lParam));
        if (GetCapture() == hwnd) ReleaseCapture();
        SliderNotify(hwnd, pos, true);
        return 0;
    }
    if (msg == WM_MOUSEWHEEL) {
        int steps = (short)HIWORD(wParam) / 120;
        if (!steps) steps = ((short)HIWORD(wParam) > 0) ? 1 : -1;
        int cur = (int)SendMessageW(hwnd, TBM_GETPOS, 0, 0);
        int pos = cur + steps * 4;
        if (pos < 0) pos = 0;
        if (pos > 100) pos = 100;
        if (pos != cur) SliderNotify(hwnd, pos, true);
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        // WM_PAINT below repaints the whole client area every time.
        return 1;
    }
    if (msg == WM_PAINT) {
        // Fully custom draw: the native trackbar paints a white channel with a
        // jagged selection edge that clashes with the dark glass panel, so its
        // paint is suppressed entirely (drag/wheel/scroll logic above is intact).
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        const int W = rc.right, H = rc.bottom;
        if (W > 0 && H > 0) {
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, W, H);
            if (mem && bmp) {
                HBITMAP oldBmp = (HBITMAP)SelectObject(mem, bmp);
                HBRUSH bgBr = CreateSolidBrush(RGB(8, 8, 8));
                FillRect(mem, &rc, bgBr);
                DeleteObject(bgBr);
                int pos = (int)SendMessageW(hwnd, TBM_GETPOS, 0, 0);
                if (pos < 0) pos = 0;
                if (pos > 100) pos = 100;
                const int mgn = 11;            // half the thumb travel (thumb = 22)
                const int th = 8;              // track height
                const int y0 = (H - th) / 2;
                const int xa = mgn;
                const int xb = (W > 2 * mgn) ? (W - mgn) : mgn;
                const int tx = xa + (xb - xa) * pos / 100;
                HBRUSH brTrack = CreateSolidBrush(RGB(13, 18, 27));
                HBRUSH brFill = CreateSolidBrush(RGB(210, 210, 210));
                HBRUSH brThumb = CreateSolidBrush(RGB(245, 247, 250));
                HBRUSH ob = (HBRUSH)SelectObject(mem, brTrack);
                HPEN op = (HPEN)SelectObject(mem, GetStockObject(NULL_PEN));
                RoundRect(mem, xa, y0, xb, y0 + th, th, th);              // channel
                SelectObject(mem, brFill);
                RoundRect(mem, xa, y0, tx, y0 + th, th, th);              // filled part
                SelectObject(mem, brThumb);
                RoundRect(mem, tx - 7, (H - 26) / 2, tx + 7, (H - 26) / 2 + 26, 7, 7); // thumb
                SelectObject(mem, ob);
                SelectObject(mem, op);
                DeleteObject(brTrack);
                DeleteObject(brFill);
                DeleteObject(brThumb);
                BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
                SelectObject(mem, oldBmp);
            }
            if (mem) DeleteDC(mem);
            if (bmp) DeleteObject(bmp);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    return CallWindowProcW(g_sliderOrig, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_NCHITTEST: {
        // Borderless native caption drag. Only the title/header band counts;
        // every child tab/button keeps its normal hit-test and click behavior.
        POINT pt = {LOWORD(lParam), HIWORD(lParam)};
        RECT rc; GetWindowRect(hwnd, &rc);
        int y = pt.y - rc.top;
        if (y >= 0 && y < 72) {
            POINT cli = pt;
            ScreenToClient(hwnd, &cli);
            HWND child = ChildWindowFromPoint(hwnd, cli);
            int cid = child ? GetDlgCtrlID(child) : -1;
            if (!(cid >= IDC_TAB0 && cid <= IDC_TAB4))
                return HTCAPTION;
        }
        return HTCLIENT;
    }
    case WM_CREATE: {
        g_hwnd = hwnd; // must be set before creating child controls / ShowTab
        g_fontHead = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, g_famSemi);
        g_fontBody = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, g_famReg);
        g_fontSmall = CreateFontW(-11, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, g_famReg);
        g_fontLink = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 1, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, g_famReg);
        g_fontBtn = CreateFontW(-13, 0, 0, 0, FW_MEDIUM, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, g_famMed);
        const wchar_t* tabNames[5] = {L"Measure", L"Graphics", L"Hotkey", L"Settings", L"About"};
        for (int i = 0; i < 5; ++i) {
            // top menu strip, compact rectangular tabs
            AddControl(hwnd, -1, L"BUTTON", tabNames[i], BS_OWNERDRAW, IDC_TAB0 + i, 10 + i * 77, 40, 72, 26, g_fontBtn);
            ShowWindow(GetDlgItem(hwnd, IDC_TAB0 + i), SW_SHOWNA);
        }
        // Measure tab (content panel: x12..308, y78..310)
        AddControl(hwnd, 0, L"STATIC", L"Fire freely for 15s in Training.\nThis window closes during measurement.",
                   SS_LEFT, IDC_MEAS_INSTR, 14, 78, 368, 30, g_fontBody);
        AddControl(hwnd, 0, L"STATIC", L"Current gains:  HGain 1.00   ·   VGain 1.00",
                   SS_LEFT, IDC_MEAS_CUR, 14, 112, 368, 14, g_fontBody);
        AddControl(hwnd, 0, L"BUTTON", L"Measure my flick (15s)", BS_OWNERDRAW, IDC_MEAS_START, 14, 130, 368, 26, g_fontBtn);
        AddControl(hwnd, 0, L"STATIC", L"No measurement yet.",
                   SS_LEFT | SS_NOPREFIX, IDC_MEAS_RESULT, 14, 158, 368, 92, g_fontSmall);
        AddControl(hwnd, 0, L"BUTTON", L"Measure again", BS_OWNERDRAW, IDC_MEAS_RETRY, 272, 160, 104, 22, g_fontSmall);
        AddControl(hwnd, 0, L"BUTTON", L"Apply", BS_OWNERDRAW, IDC_MEAS_APPLY, 14, 254, 116, 24, g_fontBtn);
        AddControl(hwnd, 0, L"BUTTON", L"Ignore", BS_OWNERDRAW, IDC_MEAS_IGNORE, 138, 254, 116, 24, g_fontBtn);
        AddControl(hwnd, 0, L"BUTTON", L"Restore", BS_OWNERDRAW, IDC_MEAS_RESTORE, 262, 254, 116, 24, g_fontBtn);
        // Graphics tab
        AddControl(hwnd, 1, L"STATIC", L"Graphics reduction", SS_LEFT, IDC_GFX_LABEL, 14, 78, 368, 16, g_fontHead);
        {
            HWND tr = AddControl(hwnd, 1, TRACKBAR_CLASSW, L"", WS_TABSTOP | TBS_NOTICKS | TBS_ENABLESELRANGE, IDC_GFX_SLIDER, 14, 98, 368, 24, nullptr);
            if (tr) {
                SendMessageW(tr, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
                SendMessageW(tr, TBM_SETPAGESIZE, 0, 10);
                SendMessageW(tr, TBM_SETTHUMBLENGTH, 22, 0);
                g_sliderOrig = (WNDPROC)SetWindowLongPtrW(tr, GWLP_WNDPROC, (LONG_PTR)&SliderProc);
            }
        }
        AddControl(hwnd, 1, L"STATIC", L"Bias", SS_LEFT, IDC_GFX_VALUES, 14, 126, 368, 16, g_fontBody);
        {
            const wchar_t* presetNames[4] = {L"Quality", L"Balanced", L"Boost", L"Max FPS"};
            for (int i = 0; i < 4; ++i) {
                int col = i % 2, row = i / 2;
                AddControl(hwnd, 1, L"BUTTON", presetNames[i], BS_OWNERDRAW,
                           IDC_GFX_PRESET0 + i, 14 + col * 188, 148 + row * 30, 180, 26, g_fontSmall);
            }
        }
        AddControl(hwnd, 1, L"STATIC", L"FPS: --", SS_LEFT, IDC_GFX_FPS, 14, 208, 368, 16, g_fontHead);
        AddControl(hwnd, 1, L"STATIC", L"", SS_OWNERDRAW, IDC_GFX_CHART, 14, 226, 368, 42, g_fontSmall);
        AddControl(hwnd, 1, L"STATIC", L"Bias changes apply live.",
                   SS_LEFT, IDC_GFX_HINT, 14, 270, 368, 12, g_fontSmall);
        // Hotkey tab
        AddControl(hwnd, 2, L"STATIC", L"Current hotkey: PgUp", SS_OWNERDRAW | SS_LEFT, IDC_HK_CUR, 14, 78, 368, 26, g_fontHead);
        AddControl(hwnd, 2, L"BUTTON", L"Change hotkey", BS_OWNERDRAW, IDC_HK_CHANGE, 14, 110, 180, 26, g_fontBtn);
        AddControl(hwnd, 2, L"BUTTON", L"Sound: On", BS_OWNERDRAW, IDC_HK_SOUND, 202, 110, 180, 26, g_fontBtn);
        AddControl(hwnd, 2, L"STATIC", L"Opens only inside Free Fire. PgUp again closes.",
                   SS_LEFT, IDC_HK_STATUS, 14, 144, 368, 30, g_fontBody);
        AddControl(hwnd, 2, L"STATIC", L"Tip: PgUp, F-key, letter, or X1/X2.",
                   SS_LEFT, IDC_HK_TIP, 14, 180, 368, 20, g_fontSmall);
        AddControl(hwnd, 2, L"STATIC", L"Synthetic key events are ignored.",
                   SS_LEFT, IDC_HK_NOTE, 14, 206, 368, 20, g_fontSmall);
        // Settings tab
        AddControl(hwnd, 3, L"STATIC", L"Anti-aliasing (MSAA)", SS_LEFT, IDC_SET_AA_LABEL, 14, 78, 368, 18, g_fontHead);
        AddControl(hwnd, 3, L"BUTTON", L"Off", BS_OWNERDRAW, IDC_SET_MSAA0, 14, 104, 116, 26, g_fontBtn);
        AddControl(hwnd, 3, L"BUTTON", L"x2", BS_OWNERDRAW, IDC_SET_MSAA2, 138, 104, 116, 26, g_fontBtn);
        AddControl(hwnd, 3, L"BUTTON", L"x4", BS_OWNERDRAW, IDC_SET_MSAA4, 262, 104, 116, 26, g_fontBtn);
        AddControl(hwnd, 3, L"STATIC", L"Applies to newly created framebuffers. Restart the emulator for full effect.",
                   SS_LEFT, IDC_SET_AA_HINT, 14, 140, 368, 30, g_fontSmall);
        AddControl(hwnd, 3, L"BUTTON", L"Network latency trim: Off", BS_OWNERDRAW, IDC_SET_PING, 14, 184, 368, 26, g_fontBtn);
        AddControl(hwnd, 3, L"STATIC", L"TCP_NODELAY (TCP sockets only) + 1ms timer. DNS validated each launch; working resolver kept.",
                   SS_LEFT, IDC_SET_PING_HINT, 14, 216, 368, 28, g_fontSmall);
        SetWindowTextW(GetDlgItem(hwnd, IDC_SET_PING), TxUiPingOptimizationOn() ? L"Network latency trim: On" : L"Network latency trim: Off");
        AddControl(hwnd, 3, L"BUTTON", L"FPS Boost: Off", BS_OWNERDRAW, IDC_SET_FPS, 14, 248, 368, 24, g_fontBtn);
        SetWindowTextW(GetDlgItem(hwnd, IDC_SET_FPS), TxUiFpsBoostOn() ? L"FPS Boost: On" : L"FPS Boost: Off");
        // About tab
        AddControl(hwnd, 4, L"STATIC", L"RYVO TOOL v1.1.10", SS_LEFT, IDC_ABOUT1, 14, 78, 368, 18, g_fontHead);
        AddControl(hwnd, 4, L"STATIC", L"Developer: tx14", SS_LEFT, IDC_ABOUT2, 14, 100, 368, 16, g_fontBody);
        AddControl(hwnd, 4, L"STATIC", L"GitHub: tx-14", SS_LEFT | SS_NOTIFY, IDC_ABOUT3, 14, 124, 368, 18, g_fontLink);
        AddControl(hwnd, 4, L"STATIC", L"Discord: link not provided", SS_LEFT, IDC_ABOUT4, 14, 148, 368, 18, g_fontSmall);
        AddControl(hwnd, 4, L"STATIC", L"Local calibration. Emulator values are text-only.",
                   SS_LEFT, IDC_ABOUT5, 14, 176, 368, 30, g_fontSmall);

        // Header band + footer (always visible, tab=-1)
        {
            HWND logo = AddControl(hwnd, -1, L"STATIC", L"", SS_BITMAP, IDC_HDR_LOGO, 8, 3, 36, 36, nullptr); // BMP is pre-sized 36x36
            g_logoBmp = (HBITMAP)LoadImageW(g_dllMod, MAKEINTRESOURCEW(300), IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION);
            if (logo && g_logoBmp)
                SendMessageW(logo, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)g_logoBmp);
            if (logo) ShowWindow(logo, SW_SHOWNA);
        }
        AddControl(hwnd, -1, L"STATIC", L"RYVO TOOL", SS_LEFT, IDC_HDR_TITLE, 46, 6, 170, 20, g_fontHead);
        AddControl(hwnd, -1, L"STATIC", L"v1.1.10", SS_RIGHT, IDC_HDR_VER, 302, 6, 80, 18, g_fontBody);
        AddControl(hwnd, -1, L"BUTTON", L"GitHub", BS_OWNERDRAW, IDC_LINK_GITHUB, 14, 288, 66, 20, g_fontBtn);
        AddControl(hwnd, -1, L"BUTTON", L"Discord", BS_OWNERDRAW, IDC_LINK_DISCORD, 86, 288, 66, 20, g_fontBtn);
        AddControl(hwnd, -1, L"STATIC", L"●", SS_CENTER, IDC_FOOTER_DOT, 156, 292, 10, 14, g_fontSmall);
        AddControl(hwnd, -1, L"STATIC", L"Free Fire", SS_LEFT, IDC_FOOTER_STATE, 166, 291, 70, 16, g_fontSmall);
        AddControl(hwnd, -1, L"STATIC", L"FPS --", SS_RIGHT, IDC_FOOTER, 300, 291, 82, 16, g_fontSmall);
        ShowWindow(GetDlgItem(hwnd, IDC_HDR_TITLE), SW_SHOWNA);
        ShowWindow(GetDlgItem(hwnd, IDC_HDR_VER), SW_SHOWNA);
        ShowWindow(GetDlgItem(hwnd, IDC_LINK_DISCORD), SW_SHOWNA);
        ShowWindow(GetDlgItem(hwnd, IDC_LINK_GITHUB), SW_SHOWNA);
        ShowWindow(GetDlgItem(hwnd, IDC_FOOTER), SW_SHOWNA);
        ShowWindow(GetDlgItem(hwnd, IDC_FOOTER_DOT), SW_SHOWNA);
        ShowWindow(GetDlgItem(hwnd, IDC_FOOTER_STATE), SW_SHOWNA);

        EnableWindow(GetDlgItem(hwnd, IDC_MEAS_APPLY), FALSE);
        EnableWindow(GetDlgItem(hwnd, IDC_MEAS_IGNORE), FALSE);
        ShowTab(0);
        SetTimer(hwnd, IDC_TIMER, 250, nullptr);
        SetTimer(hwnd, IDC_HK_WATCH, 50, nullptr); // hotkey watchdog poll
        return 0;
    }
    case WM_TIMER:
        if (wParam == IDC_HK_WATCH) {
            WatchHotkeyPoll();
            return 0;
        }
        if (wParam == IDC_TIMER) {
            if (InterlockedCompareExchange(&g_measuring, 0, 0) && TxQpcNowUs() >= g_deadlineUs)
                FinishMeasurement();
            // Instantaneous FPS straight from the swap counter (250ms
            // window, EMA 0.5): footer, Graphics label and chart all show
            // this same live value instead of the Worker's 5s average
            // (g_lastFpsTenths, kept for session statistics only).
            static DWORD s_fpsTick = 0;
            static LONG s_fpsSwaps = 0;
            static double s_fpsShown = 0.0;
            {
                DWORD nowTick = GetTickCount();
                LONG sw = TxGuiSwapsCount();
                if (s_fpsTick) {
                    DWORD dt = nowTick - s_fpsTick;
                    if (dt >= 100) {
                        double inst = (dt < 10000) ? (double)(sw - s_fpsSwaps) * 1000.0 / (double)dt : 0.0;
                        s_fpsShown = (s_fpsShown > 0.0 && dt < 5000)
                                         ? (inst * 0.5 + s_fpsShown * 0.5)
                                         : inst;
                        s_fpsSwaps = sw;
                        s_fpsTick = nowTick;
                        g_chartSamples[g_chartHead] = s_fpsShown;
                        g_chartHead = (g_chartHead + 1) % 240;
                        if (g_chartCount < 240) ++g_chartCount;
                    }
                } else {
                    s_fpsTick = nowTick;
                    s_fpsSwaps = sw;
                }
            }
            HWND fps = GetDlgItem(hwnd, IDC_GFX_FPS);
            if (fps && IsWindowVisible(fps)) {
                wchar_t buf[64];
                swprintf_s(buf, L"FPS: %.1f", s_fpsShown);
                SetWindowTextW(fps, buf);
            }
            HWND foot = GetDlgItem(hwnd, IDC_FOOTER);
            if (foot) {
                wchar_t fb[64];
                swprintf_s(fb, L"FPS %.1f", s_fpsShown);
                SetWindowTextW(foot, fb);
                HWND st = GetDlgItem(hwnd, IDC_FOOTER_STATE);
                if (st) SetWindowTextW(st, TxIsFreeFireForeground() ? L"Free Fire" : L"Other app");
                InvalidateRect(GetDlgItem(hwnd, IDC_FOOTER_DOT), nullptr, TRUE);
            }
            {
                HWND ch = GetDlgItem(hwnd, IDC_GFX_CHART);
                if (ch && IsWindowVisible(ch)) InvalidateRect(ch, nullptr, FALSE);
            }
        }
        return 0;
    case WM_USER + 1: // toggle GUI visibility
        if (InterlockedCompareExchange(&g_measuring, 0, 0)) {
            TxGuiLog("gui-toggle: measurement cancelled (window shown)");
            CancelMeasurementShow();
        } else if (IsWindowVisible(hwnd)) {
            g_capturing = false;
            ShowWindow(hwnd, SW_HIDE);
            TxGuiLog("gui-toggle: hidden");
        } else if (!lParam && !TxIsFreeFireForeground()) {
            // lParam=1: the press was already authorized by its entry
            // snapshot -- do not re-derive the gate here (post race).
            TxGuiLog("gui-hotkey BLOCKED show: guest foreground package is not Free Fire");
        } else {
            ShowWindow(hwnd, SW_SHOWNORMAL);
            BringWindowToTop(hwnd);
            SetForegroundWindow(hwnd);
            RefreshLabels();
            TxGuiLog("gui-toggle: shown");
        }
        return 0;
    case WM_USER + 3: // hover changed (posted by mouse hook)
        if ((int)lParam > 0) InvalidateRect(GetDlgItem(hwnd, (int)lParam), nullptr, TRUE);
        if ((int)wParam > 0) InvalidateRect(GetDlgItem(hwnd, (int)wParam), nullptr, TRUE);
        return 0;
    case WM_USER + 2: // capture done
        RefreshLabels();
        {
            HWND st = GetDlgItem(hwnd, IDC_HK_STATUS);
            if (st) SetWindowTextW(st, L"Opens only inside Free Fire. PgUp again closes.");
        }
        return 0;
    case WM_HSCROLL: {
        // Live slider drag: apply bias immediately (in-process), persist on release.
        if ((HWND)lParam == GetDlgItem(hwnd, IDC_GFX_SLIDER)) {
            static int s_lastDragPos = -1;
            int pct = (int)SendMessageW((HWND)lParam, TBM_GETPOS, 0, 0);
            if (pct != s_lastDragPos) {
                s_lastDragPos = pct;
                double bias = 1.0 + (pct / 100.0) * 2.0;
                double bl = bias + 0.4; if (bl > 3.5) bl = 3.5;
                TxUiSetBiasLive(bias, bl);
                SendMessageW((HWND)lParam, TBM_SETSELSTART, TRUE, 0);
                SendMessageW((HWND)lParam, TBM_SETSELEND, TRUE, pct);
                RefreshLabels(false);
            }
        }
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        { char cb[96]; _snprintf_s(cb, sizeof(cb), _TRUNCATE, "wm-command id=%d hi=%u", id, (unsigned)HIWORD(wParam)); TxGuiLog(cb); }
        if (id >= IDC_TAB0 && id <= IDC_TAB4) { ShowTab(id - IDC_TAB0); return 0; }
        if (id >= IDC_SET_MSAA0 && id <= IDC_SET_MSAA4) {
            int cap = (id == IDC_SET_MSAA0) ? 1 : (id == IDC_SET_MSAA2 ? 2 : 4);
            TxUiSetMsaaSamples(cap);
            for (int i = 0; i < 3; ++i)
                InvalidateRect(GetDlgItem(hwnd, IDC_SET_MSAA0 + i), nullptr, TRUE);
            return 0;
        }
        if (id == IDC_SET_PING) {
            bool on = !TxUiPingOptimizationOn();
            TxUiSetPingOptimization(on);
            HWND b = GetDlgItem(hwnd, IDC_SET_PING);
            if (b) {
                SetWindowTextW(b, on ? L"Network latency trim: On" : L"Network latency trim: Off");
                InvalidateRect(b, nullptr, TRUE);
            }
            return 0;
        }
        if (id == IDC_SET_FPS) {
            bool on = !TxUiFpsBoostOn();
            TxUiSetFpsBoost(on);
            HWND b = GetDlgItem(hwnd, IDC_SET_FPS);
            if (b) {
                SetWindowTextW(b, on ? L"FPS Boost: On" : L"FPS Boost: Off");
                InvalidateRect(b, nullptr, TRUE);
            }
            return 0;
        }
        if (id == IDC_ABOUT3 && HIWORD(wParam) == STN_CLICKED) {
            ShellExecuteW(hwnd, L"open", L"https://github.com/tx-14", nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        if (id == IDC_LINK_DISCORD) {
            // Discord invite is intentionally not opened until the owner provides a real URL.
            TxGuiLog("discord link unavailable: invite URL not configured");
            return 0;
        }
        if (id >= IDC_GFX_PRESET0 && id <= IDC_GFX_PRESET3) {
            TxGuiLog("graphics preset handler entered");
            static const double presetBias[4] = {1.50, 2.25, 2.85, 3.20};
            double bias = presetBias[id - IDC_GFX_PRESET0];
            double bl = bias + 0.4; if (bl > 3.5) bl = 3.5;
            TxUiSetBias(bias, bl);
            TxGuiLog("graphics preset bias persisted");
            RefreshLabels(true);
            for (int i = 0; i < 4; ++i) InvalidateRect(GetDlgItem(hwnd, IDC_GFX_PRESET0 + i), nullptr, TRUE);
            { char pb[96]; _snprintf_s(pb, sizeof(pb), _TRUNCATE, "graphics preset applied bias=%.2f biasLarge=%.2f", bias, bl); TxGuiLog(pb); }
            return 0;
        }
        switch (id) {
        case IDC_MEAS_START: StartMeasurement(); return 0;
        case IDC_MEAS_RETRY: StartMeasurement(); return 0;
        case IDC_MEAS_APPLY:
            if (g_pending.valid) {
                TxUiApplyCalibration(g_pending.hGain, g_pending.vGain,
                                     g_pending.hasSmooth, g_pending.smooth,
                                     g_pending.hasDeadzone, g_pending.deadzone,
                                     g_pending.hasSpikeClamp, g_pending.spikeClamp,
                                     g_pending.hasCursorSnap, g_pending.cursorSnap,
                                     g_pending.hasCursorResyncMs, g_pending.cursorResyncMs);
                DbgLog("calibration applied");
                TxGuiLog("calibration applied");
            }
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        case IDC_MEAS_IGNORE:
            g_pending.valid = false;
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        case IDC_MEAS_RESTORE:
            TxUiRestoreGains();
            RefreshLabels();
            return 0;
        case IDC_HK_CHANGE: {
            g_capturing = true;
            g_captureTick = GetTickCount();
            HWND st = GetDlgItem(hwnd, IDC_HK_STATUS);
            if (st) SetWindowTextW(st, L"Press any key or mouse side button... (Esc cancels)");
            return 0;
        }
        case IDC_HK_SOUND: {
            bool on = !TxUiSoundOn();
            TxUiSetSound(on);
            HWND b = GetDlgItem(hwnd, IDC_HK_SOUND);
            if (b) { SetWindowTextW(b, on ? L"Sound: On" : L"Sound: Off"); InvalidateRect(b, nullptr, TRUE); }
            return 0;
        }
        }
        break;
    }
    case WM_NOTIFY: {
        LPNMHDR nh = (LPNMHDR)lParam;
        if (nh && nh->idFrom == IDC_GFX_SLIDER && nh->code == NM_RELEASEDCAPTURE) {
            HWND tr = nh->hwndFrom;
            int pct = (int)SendMessageW(tr, TBM_GETPOS, 0, 0);
            double bias = 1.0 + (pct / 100.0) * 2.0;
            double bl = bias + 0.4; if (bl > 3.5) bl = 3.5;
            TxUiSetBias(bias, bl);
            RefreshLabels();
        }
        break;
    }
    case WM_DRAWITEM: {
        LPDRAWITEMSTRUCT dis = (LPDRAWITEMSTRUCT)lParam;
        if (!dis) break;
        if (dis->CtlType == ODT_STATIC && (int)dis->CtlID == IDC_GFX_CHART) {
            RECT rc = dis->rcItem;
            HBRUSH bgB = CreateSolidBrush(RGB(18, 25, 38));
            HPEN bPen = CreatePen(PS_SOLID, 1, RGB(110, 135, 160));
            HBRUSH ob = (HBRUSH)SelectObject(dis->hDC, bgB);
            HPEN op = (HPEN)SelectObject(dis->hDC, bPen);
            RoundRect(dis->hDC, rc.left, rc.top, rc.right, rc.bottom, 12, 12);
            SelectObject(dis->hDC, ob);
            SelectObject(dis->hDC, op);
            DeleteObject(bgB);
            DeleteObject(bPen);
            double maxV = 60.0;
            for (int i = 0; i < g_chartCount; ++i) {
                double v = g_chartSamples[(g_chartHead - g_chartCount + i + 240) % 240];
                if (v > maxV) maxV = v;
            }
            double yMax = ceil(maxV * 1.15 / 10.0) * 10.0;
            if (yMax < 60) yMax = 60;
            if (yMax > 240) yMax = 240;
            int plotL = rc.left + 10, plotR = rc.right - 10, plotT = rc.top + 18, plotB = rc.bottom - 10;
            if (plotB <= plotT) plotB = plotT + 1;
            HPEN gridPen = CreatePen(PS_SOLID, 1, RGB(62, 76, 96));
            HPEN oldG = (HPEN)SelectObject(dis->hDC, gridPen);
            for (int gy = 1; gy <= 3; ++gy) {
                int y = plotT + (plotB - plotT) * gy / 4;
                MoveToEx(dis->hDC, plotL, y, nullptr);
                LineTo(dis->hDC, plotR, y);
            }
            SelectObject(dis->hDC, oldG);
            DeleteObject(gridPen);
            if (g_chartCount > 1) {
                POINT pts[240];
                int n = 0;
                for (int i = 0; i < g_chartCount; ++i) {
                    double v = g_chartSamples[(g_chartHead - g_chartCount + i + 240) % 240];
                    int x = plotL + (plotR - plotL) * i / (g_chartCount - 1);
                    int y = plotB - (int)(v / yMax * (plotB - plotT));
                    pts[n++] = {x, y};
                }
                POINT poly[242];
                int pn = 0;
                poly[pn++] = {pts[0].x, plotB};
                for (int i = 0; i < n; ++i) poly[pn++] = pts[i];
                poly[pn++] = {pts[n - 1].x, plotB};
                HBRUSH fb = CreateSolidBrush(RGB(28, 28, 28));
                HPEN fp = CreatePen(PS_SOLID, 1, RGB(220, 220, 220));
                HBRUSH ofb = (HBRUSH)SelectObject(dis->hDC, fb);
                HPEN ofp = (HPEN)SelectObject(dis->hDC, fp);
                Polygon(dis->hDC, poly, pn);
                SelectObject(dis->hDC, ofb);
                SelectObject(dis->hDC, ofp);
                DeleteObject(fb);
                DeleteObject(fp);
                HBRUSH db = CreateSolidBrush(RGB(245, 247, 250));
                HBRUSH odb = (HBRUSH)SelectObject(dis->hDC, db);
                Ellipse(dis->hDC, pts[n - 1].x - 3, pts[n - 1].y - 3, pts[n - 1].x + 4, pts[n - 1].y + 4);
                SelectObject(dis->hDC, odb);
                DeleteObject(db);
            }
            SetBkMode(dis->hDC, TRANSPARENT);
            HFONT ofont = (HFONT)SelectObject(dis->hDC, g_fontSmall ? g_fontSmall : (HFONT)GetStockObject(DEFAULT_GUI_FONT));
            RECT tr = {rc.left + 10, rc.top + 3, rc.left + 200, rc.top + 20};
            SetTextColor(dis->hDC, RGB(170, 170, 170));
            DrawTextW(dis->hDC, L"FPS - last 60s", -1, &tr, DT_LEFT | DT_TOP | DT_SINGLELINE);
            wchar_t mb[48];
            swprintf_s(mb, L"max %.0f", yMax);
            RECT mr = {rc.right - 110, rc.top + 3, rc.right - 10, rc.top + 20};
            SetTextColor(dis->hDC, RGB(210, 210, 210));
            DrawTextW(dis->hDC, mb, -1, &mr, DT_RIGHT | DT_TOP | DT_SINGLELINE);
            SelectObject(dis->hDC, ofont);
            return TRUE;
        }
        if (dis->CtlType == ODT_STATIC && (int)dis->CtlID == IDC_HK_CUR) {
            // Glass pill badge for the current hotkey
            {
                const COLORREF bgBehind = kTokPanelBackdrop;
                const int ba2 = 110;
                COLORREF fill = RGB((70 * ba2 + GetRValue(bgBehind) * (255 - ba2)) / 255,
                                    (70 * ba2 + GetGValue(bgBehind) * (255 - ba2)) / 255,
                                    (70 * ba2 + GetBValue(bgBehind) * (255 - ba2)) / 255);
                HBRUSH br = CreateSolidBrush(fill);
                HPEN pen = CreatePen(PS_SOLID, 1, RGB(150, 150, 150));
                HBRUSH oldBr = (HBRUSH)SelectObject(dis->hDC, br);
                HPEN oldPen = (HPEN)SelectObject(dis->hDC, pen);
                Rectangle(dis->hDC, dis->rcItem.left, dis->rcItem.top, dis->rcItem.right, dis->rcItem.bottom);
                SelectObject(dis->hDC, oldBr);
                SelectObject(dis->hDC, oldPen);
                DeleteObject(br);
                DeleteObject(pen);
            }
            wchar_t txt[128] = {0};
            GetWindowTextW(dis->hwndItem, txt, 128);
            SetBkMode(dis->hDC, TRANSPARENT);
            SetTextColor(dis->hDC, RGB(240, 240, 240));
            HFONT old = (HFONT)SelectObject(dis->hDC, g_fontHead ? g_fontHead : (HFONT)GetStockObject(DEFAULT_GUI_FONT));
            DrawTextW(dis->hDC, txt, -1, &dis->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dis->hDC, old);
            return TRUE;
        }
        if (dis->CtlType != ODT_BUTTON) break;
        const int id = (int)dis->CtlID;
        const bool hot = (id == g_hoverId);
        const bool sel = (dis->itemState & ODS_SELECTED) != 0;
        const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
        COLORREF tint;
        BYTE ta;
        if (id == IDC_MEAS_APPLY || id == IDC_MEAS_START) { tint = RGB(255, 255, 255); ta = disabled ? 36 : (BYTE)(hot ? 75 : 58); }
        else if (id == IDC_MEAS_RESTORE) { tint = RGB(170, 170, 170); ta = (BYTE)(hot ? 55 : 42); }
        else if (id == IDC_HK_SOUND || id == IDC_SET_PING || id == IDC_SET_FPS) {
            bool on = (id == IDC_SET_PING) ? TxUiPingOptimizationOn()
                    : (id == IDC_SET_FPS) ? TxUiFpsBoostOn() : TxUiSoundOn();
            tint = RGB(210, 210, 210);
            ta = (BYTE)(hot ? 65 : (on ? 55 : 36));
        }
        else {
            bool accent = (id >= IDC_TAB0 && id <= IDC_TAB4 && g_tab == id - IDC_TAB0);
            if (id >= IDC_GFX_PRESET0 && id <= IDC_GFX_PRESET3) {
                static const double presetBias[4] = {1.50, 2.25, 2.85, 3.20};
                double cb = 0, cbl = 0;
                TxUiBiasGains(cb, cbl);
                accent = (cb > presetBias[id - IDC_GFX_PRESET0] - 0.01 && cb < presetBias[id - IDC_GFX_PRESET0] + 0.01);
            }
            if (id >= IDC_SET_MSAA0 && id <= IDC_SET_MSAA4) {
                int cap = (id == IDC_SET_MSAA0) ? 1 : (id == IDC_SET_MSAA2 ? 2 : 4);
                accent = (TxUiMsaaSamples() == cap);
            }
            tint = accent ? RGB(255, 255, 255) : RGB(150, 150, 150);
            ta = accent ? (BYTE)(hot ? 70 : 50) : (BYTE)(hot ? 42 : 24);
        }
        {
            // Composite the glass tint over the known panel backdrop, then fill
            // solid: AlphaBlend would otherwise blend over the button class's
            // opaque light face-color and wash out.
            const COLORREF bgBehind = kTokPanelBackdrop;
            COLORREF fill = RGB((GetRValue(tint) * ta + GetRValue(bgBehind) * (255 - ta)) / 255,
                                (GetGValue(tint) * ta + GetGValue(bgBehind) * (255 - ta)) / 255,
                                (GetBValue(tint) * ta + GetBValue(bgBehind) * (255 - ta)) / 255);
            COLORREF border = RGB(GetRValue(fill) + (255 - GetRValue(fill)) * 45 / 100,
                                  GetGValue(fill) + (255 - GetGValue(fill)) * 45 / 100,
                                  GetBValue(fill) + (255 - GetBValue(fill)) * 45 / 100);
            COLORREF hi = RGB(GetRValue(fill) + (255 - GetRValue(fill)) * 28 / 100,
                              GetGValue(fill) + (255 - GetGValue(fill)) * 28 / 100,
                              GetBValue(fill) + (255 - GetBValue(fill)) * 28 / 100);
            HBRUSH br = CreateSolidBrush(fill);
            HPEN pen = CreatePen(PS_SOLID, 1, border);
            HBRUSH oldBr = (HBRUSH)SelectObject(dis->hDC, br);
            HPEN oldPen = (HPEN)SelectObject(dis->hDC, pen);
            Rectangle(dis->hDC, dis->rcItem.left, dis->rcItem.top, dis->rcItem.right, dis->rcItem.bottom);
            RECT hl = {dis->rcItem.left + 7, dis->rcItem.top + 2, dis->rcItem.right - 7, dis->rcItem.top + 3};
            HBRUSH hib = CreateSolidBrush(hi);
            FillRect(dis->hDC, &hl, hib);
            DeleteObject(hib);
            {
                HBRUSH nullBr = (HBRUSH)SelectObject(dis->hDC, GetStockObject(NULL_BRUSH));
                Rectangle(dis->hDC, dis->rcItem.left, dis->rcItem.top, dis->rcItem.right, dis->rcItem.bottom);
                SelectObject(dis->hDC, nullBr);
            }
            SelectObject(dis->hDC, oldBr);
            SelectObject(dis->hDC, oldPen);
            DeleteObject(br);
            DeleteObject(pen);
        }
        wchar_t txt[128] = {0};
        GetWindowTextW(dis->hwndItem, txt, 128);
        SetBkMode(dis->hDC, TRANSPARENT);
        SetTextColor(dis->hDC, disabled ? RGB(120, 120, 120) : RGB(238, 238, 238));
        HFONT old = (HFONT)SelectObject(dis->hDC, g_fontBtn ? g_fontBtn : (g_fontHead ? g_fontHead : (HFONT)GetStockObject(DEFAULT_GUI_FONT)));
        DrawTextW(dis->hDC, txt, -1, &dis->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dis->hDC, old);
        if (dis->itemState & ODS_FOCUS) DrawFocusRect(dis->hDC, &dis->rcItem);
        return TRUE;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wParam;
        int id = GetDlgCtrlID((HWND)lParam);
        HBRUSH brush = g_brushPanel ? g_brushPanel : g_brushBg;
        COLORREF bk = RGB(8, 8, 8);
        COLORREF c = RGB(230, 230, 230);
        if (id == IDC_HDR_TITLE) { c = RGB(255, 255, 255); }
        else if (id == IDC_HDR_SUB || id == IDC_HDR_VER) { c = RGB(170, 170, 170); }
        else if (id == IDC_FOOTER) c = RGB(210, 210, 210);
        else if (id == IDC_FOOTER_DOT) c = TxIsFreeFireForeground() ? RGB(255, 255, 255) : RGB(160, 160, 160);
        else if (id == IDC_FOOTER_STATE) c = RGB(170, 170, 170);
        else if (id == IDC_MEAS_RESULT) c = g_pending.valid ? RGB(255, 255, 255) : RGB(170, 170, 170);
        else if (id == IDC_GFX_FPS || id == IDC_GFX_VALUES) c = RGB(220, 220, 220);
        else if (id == IDC_MEAS_INSTR || id == IDC_GFX_HINT || id == IDC_HK_STATUS || id == IDC_HK_TIP || id == IDC_HK_NOTE || id == IDC_ABOUT5 || id == IDC_SET_AA_HINT) c = RGB(170, 170, 170);
        else if (id == IDC_ABOUT3 || id == IDC_ABOUT4) c = RGB(220, 220, 220);
        else if (id == IDC_ABOUT1 || id == IDC_HK_CUR || id == IDC_GFX_LABEL || id == IDC_SET_AA_LABEL) c = RGB(255, 255, 255);
        if (id == IDC_GFX_VALUES || id == IDC_GFX_FPS || id == IDC_FOOTER || id == IDC_FOOTER_DOT || id == IDC_FOOTER_STATE ||
            id == IDC_GFX_LABEL || id == IDC_GFX_HINT || id == IDC_MEAS_INSTR || id == IDC_MEAS_CUR || id == IDC_MEAS_RESULT ||
            id == IDC_HK_STATUS || id == IDC_HK_TIP || id == IDC_HK_NOTE ||
            id == IDC_SET_AA_LABEL || id == IDC_SET_AA_HINT || id == IDC_SET_PING_HINT ||
            (id >= IDC_ABOUT1 && id <= IDC_ABOUT5)) {
            // Panel texts need an opaque backdrop matched to the panel: with a
            // transparent background every repaint draws the new glyphs over the
            // stale ones (the glass erase does not fully clear them), producing
            // the doubled/ghosted look.
            SetBkMode(dc, OPAQUE);
            SetBkColor(dc, RGB(8, 8, 8));
            SetTextColor(dc, c);
            return (LRESULT)(g_brushPanel ? g_brushPanel : g_brushBg);
        }
        SetBkMode(dc, TRANSPARENT); // glass surfaces show through behind static text
        SetTextColor(dc, c);
        return (LRESULT)(g_brushNull ? g_brushNull : GetStockObject(NULL_BRUSH));
    }
    case WM_ERASEBKGND: {
        HDC dc = (HDC)wParam;
        RECT r;
        GetClientRect(hwnd, &r);
        const int W = r.right, H = r.bottom;
        HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &r, black);
        DeleteObject(black);

        // Sharp, flat structure: top tab strip + full-width content pane.
        RECT pane = {0, 72, W, H - 28};
        HBRUSH paneBr = CreateSolidBrush(RGB(8, 8, 8));
        FillRect(dc, &pane, paneBr);
        DeleteObject(paneBr);

        HPEN border = CreatePen(PS_SOLID, 1, RGB(72, 72, 72));
        HPEN oldPen = (HPEN)SelectObject(dc, border);
        HBRUSH oldBr = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, 0, 0, W, H);
        MoveToEx(dc, 0, 72, nullptr); LineTo(dc, W, 72);
        MoveToEx(dc, 0, H - 28, nullptr); LineTo(dc, W, H - 28);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBr);
        DeleteObject(border);
        return 1;
    }
    case WM_CLOSE:
        g_capturing = false;
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_DESTROY:
        if (g_fontHead) { DeleteObject(g_fontHead); g_fontHead = nullptr; }
        if (g_fontBody) { DeleteObject(g_fontBody); g_fontBody = nullptr; }
        if (g_fontSmall) { DeleteObject(g_fontSmall); g_fontSmall = nullptr; }
        if (g_fontLink) { DeleteObject(g_fontLink); g_fontLink = nullptr; }
        if (g_fontBtn) { DeleteObject(g_fontBtn); g_fontBtn = nullptr; }
        if (g_logoBmp) { DeleteObject(g_logoBmp); g_logoBmp = nullptr; }
        if (g_brushBg) { DeleteObject(g_brushBg); g_brushBg = nullptr; }
        if (g_brushHeader) { DeleteObject(g_brushHeader); g_brushHeader = nullptr; }
        if (g_brushPanel) { DeleteObject(g_brushPanel); g_brushPanel = nullptr; }
        if (g_brushFooter) { DeleteObject(g_brushFooter); g_brushFooter = nullptr; }
        g_brushNull = nullptr; // stock object: never deleted
        KillTimer(hwnd, IDC_TIMER);
        KillTimer(hwnd, IDC_HK_WATCH);
        if (g_kbdHook) { UnhookWindowsHookEx(g_kbdHook); g_kbdHook = nullptr; }
        if (g_mouseHook) { UnhookWindowsHookEx(g_mouseHook); g_mouseHook = nullptr; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HANDLE LoadOneMemFont(int resId)
{
    if (!g_dllMod) return nullptr;
    HRSRC res = FindResourceW(g_dllMod, MAKEINTRESOURCEW(resId), L"RCDATA");
    if (!res) return nullptr;
    DWORD size = SizeofResource(g_dllMod, res);
    HGLOBAL hg = LoadResource(g_dllMod, res);
    if (!hg || size == 0) return nullptr;
    const void* data = LockResource(hg);
    if (!data) return nullptr;
    return AddFontMemResourceEx((PVOID)data, size, nullptr, nullptr);
}

void LoadEmbeddedUiFonts()
{
    // Titles: SF Pro Display Semibold | Texts: SF Pro Text Regular | Buttons: SF Pro Display Medium
    g_fontMemSemi = LoadOneMemFont(201);
    if (g_fontMemSemi) g_famSemi = L"SF Pro AR Display Semibold";
    g_fontMemReg = LoadOneMemFont(202);
    if (g_fontMemReg) g_famReg = L"SF Pro AR Display";
    g_fontMemMed = LoadOneMemFont(203);
    if (g_fontMemMed) g_famMed = L"SF Pro Display";
}

struct TxBlurBehind {
    DWORD dwFlags;
    BOOL fEnable;
    HRGN hRgnBlur;
    BOOL fTransitionOnMaximized;
};

struct TxAccentPolicy { int AccentState; UINT AccentFlags; DWORD GradientColor; DWORD AnimationId; };
struct TxWcaData { int Attribute; void* Data; SIZE_T SizeOfData; };

void ApplyGlass(HWND hwnd)
{
    // Empirical result on this OS/framework stack (Win32 GDI + layered window):
    //  - DwmEnableBlurBehindWindow: produced unreadable ghosting (screenshot-verified).
    //  - SetWindowCompositionAttribute Acrylic: backdrop renders but GDI child
    //    content disappears (screenshot-verified blank window).
    // True backdrop blur is therefore not viable here without a full
    // UpdateLayeredWindow rewrite; the closest faithful equivalent is used
    // instead: drawn ambient gradient + premultiplied AlphaBlend glass layer
    // (panels/buttons are genuinely translucent over the gradient/glows).
    g_glassAcrylic = false;
    SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
}

DWORD WINAPI GuiThread(LPVOID)
{
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_BAR_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    g_brushBg = CreateSolidBrush(RGB(0, 0, 0));
    g_brushHeader = CreateSolidBrush(RGB(0, 0, 0));
    g_brushPanel = CreateSolidBrush(RGB(8, 8, 8));
    g_brushFooter = CreateSolidBrush(RGB(0, 0, 0));
    g_brushNull = (HBRUSH)GetStockObject(NULL_BRUSH);

    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&GuiThread, &g_dllMod);
    LoadEmbeddedUiFonts();

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = g_dllMod;
    wc.hbrBackground = g_brushBg;
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc)) {
        DbgLog("window class register failed");
        if (g_brushBg) { DeleteObject(g_brushBg); g_brushBg = nullptr; }
        if (g_brushHeader) { DeleteObject(g_brushHeader); g_brushHeader = nullptr; }
        if (g_brushPanel) { DeleteObject(g_brushPanel); g_brushPanel = nullptr; }
        if (g_brushFooter) { DeleteObject(g_brushFooter); g_brushFooter = nullptr; }
        if (g_fontMemSemi) { RemoveFontMemResourceEx(g_fontMemSemi); g_fontMemSemi = nullptr; }
        if (g_fontMemReg) { RemoveFontMemResourceEx(g_fontMemReg); g_fontMemReg = nullptr; }
        if (g_fontMemMed) { RemoveFontMemResourceEx(g_fontMemMed); g_fontMemMed = nullptr; }
        return 0;
    }

    g_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, kClassName, L"Ryvo Tool",
                             WS_POPUP,
                             CW_USEDEFAULT, CW_USEDEFAULT, 396, 312,
                             nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_hwnd) {
        DbgLog("window create failed");
        UnregisterClassW(kClassName, wc.hInstance);
        if (g_brushBg) { DeleteObject(g_brushBg); g_brushBg = nullptr; }
        if (g_brushHeader) { DeleteObject(g_brushHeader); g_brushHeader = nullptr; }
        if (g_brushPanel) { DeleteObject(g_brushPanel); g_brushPanel = nullptr; }
        if (g_brushFooter) { DeleteObject(g_brushFooter); g_brushFooter = nullptr; }
        if (g_fontMemSemi) { RemoveFontMemResourceEx(g_fontMemSemi); g_fontMemSemi = nullptr; }
        if (g_fontMemReg) { RemoveFontMemResourceEx(g_fontMemReg); g_fontMemReg = nullptr; }
        if (g_fontMemMed) { RemoveFontMemResourceEx(g_fontMemMed); g_fontMemMed = nullptr; }
        return 0;
    }
    ApplyGlass(g_hwnd);
    {
        // Block lower-integrity delivery of sender-controlled/pointer messages;
        // same-process and system messages are unaffected. Loaded dynamically
        // because MSGFLT_DISALLOW/ChangeWindowMessageFilterEx are absent from
        // the 32-bit MinGW headers.
        // Accepted residual (focused audit): same-integrity processes can
        // still post these messages -- they run with the user's own rights
        // and could write the INI directly, so this grants them nothing
        // new. The filter's job is only to stop lower-integrity senders.
        typedef BOOL(WINAPI* PFN_CWMFE)(HWND, UINT, DWORD, void*);
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        PFN_CWMFE pfn = u32 ? (PFN_CWMFE)GetProcAddress(u32, "ChangeWindowMessageFilterEx") : nullptr;
        if (pfn) {
            const UINT filtMsgs[] = {WM_COMMAND, WM_NOTIFY, WM_DRAWITEM, WM_HSCROLL, WM_CTLCOLORSTATIC,
                                     WM_ERASEBKGND, WM_CLOSE, WM_DESTROY, WM_CREATE, WM_USER + 1, WM_USER + 2, WM_USER + 3};
            for (UINT m : filtMsgs) pfn(g_hwnd, m, 1 /*MSGFLT_DISALLOW*/, nullptr);
        }
    }

    g_kbdHook = SetWindowsHookExW(WH_KEYBOARD_LL, KbdProc, g_dllMod, 0);
    if (!g_kbdHook) DbgLog("keyboard LL hook install failed");
    g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, g_dllMod, 0);
    if (!g_mouseHook) DbgLog("mouse LL hook install failed");
    DbgLog("gui thread ready (hidden)");

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_hwnd) { DestroyWindow(g_hwnd); g_hwnd = nullptr; }
    UnregisterClassW(kClassName, g_dllMod); // allow a later GuiStart in this process
    return 0;
}

} // namespace

unsigned long long TxQpcNowUs()
{
    static LARGE_INTEGER freq = {};
    static volatile LONG freqState = 0; // 0=unknown 2=initializing 1=ready -1=unavailable
    if (InterlockedCompareExchange(&freqState, 0, 0) == 0) {
        if (InterlockedCompareExchange(&freqState, 2, 0) == 0) {
            LARGE_INTEGER f = {};
            if (QueryPerformanceFrequency(&f) && f.QuadPart > 0) {
                freq = f;
                InterlockedExchange(&freqState, 1);
            } else {
                InterlockedExchange(&freqState, -1);
            }
        }
    }
    if (InterlockedCompareExchange(&freqState, 1, 1) == 1 && freq.QuadPart > 0) {
        LARGE_INTEGER t = {};
        QueryPerformanceCounter(&t);
        return (unsigned long long)((double)t.QuadPart * 1000000.0 / (double)freq.QuadPart);
    }
    return (unsigned long long)(GetTickCount64() * 1000ULL); // fallback while initializing / QPC unavailable
}

// ---- Phase 0 hit verification (diagnostic: logged, never applied) ---------
// Fed from the GL swap thread (frames) and the input hooks (shots); both are
// no-ops unless a measurement is running.
void HitVerifyFeedFrame(unsigned long long tUs, const unsigned char* px, int w, int h)
{
    if (!InterlockedCompareExchange(&g_measuring, 0, 0)) return;
    int minCount = 20;
    TxUiHitVerifyParams(nullptr, &minCount);
    int nr = 0, ny = 0, nw = 0;
    unsigned long long head = 0, body = 0;
    bool pulse = false;
    {
        std::lock_guard<std::mutex> lk(g_hvMu);
        pulse = g_hv.FeedFrame(tUs, px, w, h, minCount, &nr, &ny, &nw) != 0;
        if (pulse) {
            head = g_hv.headPulses;
            body = g_hv.bodyPulses;
            std::lock_guard<std::mutex> lk2(g_hvTimesMu);
            if (g_hitTimes.size() < 256) g_hitTimes.push_back(tUs);
        }
    }
    if (pulse) {
        char b[160];
        snprintf(b, sizeof(b), "hitverify: HIT red=%d yellow=%d white=%d head=%llu body=%llu t=%llu",
                 nr, ny, nw, head, body, tUs);
        TxGuiLog(b);
    }
}

void HitVerifyFeedShot(unsigned long long tUs, bool down)
{
    if (!InterlockedCompareExchange(&g_measuring, 0, 0)) return;
    bool counted = false;
    {
        std::lock_guard<std::mutex> lk(g_hvMu);
        counted = g_hv.FeedShot(tUs, down) != 0;
        if (counted) {
            std::lock_guard<std::mutex> lk2(g_hvTimesMu);
            if (g_shotTimes.size() < 256) g_shotTimes.push_back(tUs);
        }
    }
    if (counted) {
        char b[96];
        snprintf(b, sizeof(b), "hitverify: SHOT t=%llu", tUs);
        TxGuiLog(b);
    }
}

void FlickFeed(unsigned long long tUs, long dx, long dy, bool rmb, unsigned char source)
{
    if (!InterlockedCompareExchange(&g_measuring, 0, 0)) return;
    g_meas.Add(tUs, dx, dy, rmb, source);
}

void GuiStart()
{
    if (g_thread) return;
    g_thread = CreateThread(nullptr, 0, GuiThread, nullptr, 0, &g_threadId);
    if (!g_thread) DbgLog("gui thread create failed");
}

void GuiStop()
{
    if (g_hwnd) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    if (g_threadId) PostThreadMessageW(g_threadId, WM_QUIT, 0, 0);
    bool exited = true;
    if (g_thread) {
        exited = (WaitForSingleObject(g_thread, 2000) == WAIT_OBJECT_0);
        CloseHandle(g_thread);
        g_thread = nullptr;
        g_threadId = 0;
    }
    if (!exited) {
        // Owner thread is wedged: destroying its window or removing its
        // font resources from here would race it. Leave both untouched.
        DbgLog("GuiStop: GUI thread did not exit; window/fonts left untouched");
        return;
    }
    // The owner thread destroyed the window (and its font objects) itself
    // before returning from GuiThread; never DestroyWindow from here.
    g_hwnd = nullptr;
    if (g_fontMemSemi) { RemoveFontMemResourceEx(g_fontMemSemi); g_fontMemSemi = nullptr; }
    if (g_fontMemReg) { RemoveFontMemResourceEx(g_fontMemReg); g_fontMemReg = nullptr; }
    if (g_fontMemMed) { RemoveFontMemResourceEx(g_fontMemMed); g_fontMemMed = nullptr; }
}
