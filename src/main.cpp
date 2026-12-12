// Ryvo Tool - OpenGL graphics-reduction proxy (dinput8.dll)
// + mouse input stabilizer + MSAA clamp + network latency trim.
//
// Developer : tx14
// GitHub    : https://github.com/tx-14
// Discord   : https://discord.gg/gXu2uyXFx
//
// v1.0 = v4 graphics/input tuning + performance & ping features:
//   * Selective LOD bias (two tiers: Bias / BiasLarge for huge textures).
//   * MSAA off everywhere: legacy GL_MULTISAMPLE blocked, and multisample
//     renderbuffer/texture allocations clamped to 1 sample.
//   * Aniso clamp 1x, trilinear -> bilinear mips, dither/smoothing off.
//   * Input stabilizer (legitimate symmetric delta filter, see below).
//   * Network trim: TCP_NODELAY on host-process sockets + 1ms timer
//     resolution; counters only, payloads are never modified, delayed or
//     inspected beyond send sizes.
//   * Diagnosis (static imports + runtime counters) showed BlueStacks does
//     NOT steer aim through DirectInput in the launcher, and it installs no
//     Raw Input registration there either. Its Qt platform plugin
//     (qwindows.dll) polls GetCursorPos, and it installs a WH_GETMESSAGE
//     hook. Depending on mode (UI vs Shooting), aim deltas may additionally
//     arrive as Raw Input. We therefore filter all three legitimate paths,
//     symmetric on X/Y, before the emulator converts them into touch swipes:
//       - GetRawInputData relative deltas        (delta filter, exact)
//       - GetCursorPos polled positions          (delta-integrated filter,
//         snap on teleports / pointer-lock warps, resync after idle)
//       - WM_MOUSEMOVE via WH_GETMESSAGE wrapper (same position filter)
//   * Filter is purely symmetric (X and Y treated the same):
//       - spike clamp  : ignore absurd single-event jumps
//       - deadzone     : zero tiny jitter counts
//       - smoothing    : EMA; steady motion preserved, brief lag on fast moves
//   * NO target logic, NO auto-aim, NO recoil compensation, NO Y-only tricks.
//     When Enabled=0 the delta is passed through byte-for-byte untouched.
//
// WARNING: unsigned injected DLL. Use only on software you are allowed to modify.
// May violate game/emulator terms of service. Use at your own risk.

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600 // inet_pton etc. on the i686 MinGW headers
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <unknwn.h>
#include <shlobj.h>
#include <GL/gl.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <cstdarg>
#include <cctype>
#include <string>
#include <mutex>
#include <unordered_set>
#include <unordered_map>
#include "MinHook.h"
#include "input_filter.h"
#include "gui.h"

// ---- GL constants that old MinGW headers may miss -------------------------
#ifndef GL_TEXTURE_LOD_BIAS
#define GL_TEXTURE_LOD_BIAS 0x8501
#endif
#ifndef GL_TEXTURE_BASE_LEVEL
#define GL_TEXTURE_BASE_LEVEL 0x813C
#endif
#ifndef GL_TEXTURE_MIN_FILTER
#define GL_TEXTURE_MIN_FILTER 0x2801
#endif
#ifndef GL_TEXTURE_MAG_FILTER
#define GL_TEXTURE_MAG_FILTER 0x2800
#endif
#ifndef GL_NEAREST
#define GL_NEAREST 0x2600
#endif
#ifndef GL_LINEAR_MIPMAP_NEAREST
#define GL_LINEAR_MIPMAP_NEAREST 0x2701
#endif
#ifndef GL_LINEAR_MIPMAP_LINEAR
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#endif
#ifndef GL_FOG
#define GL_FOG 0x0B60
#endif
#ifndef GL_LIGHTING
#define GL_LIGHTING 0x0B50
#endif
#ifndef GL_DITHER
#define GL_DITHER 0x0BD0
#endif
#ifndef GL_POLYGON_SMOOTH
#define GL_POLYGON_SMOOTH 0x0B41
#endif
#ifndef GL_LINE_SMOOTH
#define GL_LINE_SMOOTH 0x0B20
#endif
#ifndef GL_POINT_SMOOTH
#define GL_POINT_SMOOTH 0x0B10
#endif
#ifndef GL_MULTISAMPLE
#define GL_MULTISAMPLE 0x809D
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#ifndef GL_TEXTURE_CUBE_MAP
#define GL_TEXTURE_CUBE_MAP 0x8513
#endif
#ifndef GL_TEXTURE_CUBE_MAP_POSITIVE_X
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X 0x8515
#endif
#ifndef GL_TEXTURE_CUBE_MAP_NEGATIVE_Z
#define GL_TEXTURE_CUBE_MAP_NEGATIVE_Z 0x851A
#endif
#ifndef GL_TEXTURE_2D_MULTISAMPLE
#define GL_TEXTURE_2D_MULTISAMPLE 0x9100
#endif
#ifndef GL_TEXTURE_2D_MULTISAMPLE_ARRAY
#define GL_TEXTURE_2D_MULTISAMPLE_ARRAY 0x9102
#endif
#ifndef GL_TEXTURE_BUFFER
#define GL_TEXTURE_BUFFER 0x8C2A
#endif

// ---------------------------------------------------------------------------
static HINSTANCE g_self = nullptr;
static HMODULE   g_gl   = nullptr;
static bool      g_openglIsWrapper = false; // non-system opengl32 (ReShade-style): readback path disabled

// Build "<dll dir><leaf>" as a wide path (unicode-safe), then convert to
// the system ANSI codepage for the existing ANSI APIs. Returns false on
// truncation/failure.
static bool SiblingPathW(const wchar_t* leaf, wchar_t* out, size_t outChars)
{
    DWORD n = GetModuleFileNameW(g_self, out, (DWORD)outChars);
    if (!n || n >= outChars) return false;
    wchar_t* p = wcsrchr(out, L'\\');
    if (p) p[1] = 0; else out[0] = 0;
    size_t cur = wcslen(out);
    size_t llen = wcslen(leaf);
    if (cur + llen + 1 > outChars) return false;
    memcpy(out + cur, leaf, (llen + 1) * sizeof(wchar_t));
    return true;
}

static void WideToAcp(const wchar_t* w, char* out, size_t outSize)
{
    out[0] = 0;
    WideCharToMultiByte(CP_ACP, 0, w, -1, out, (int)outSize, nullptr, nullptr);
}

static bool FileExistsW2(const wchar_t* p)
{
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

// Debug-string only (no file IO): safe to call from DllMain under the
// loader lock, where Log()'s CreateFile/WriteFile could stall.
static void LogNoFile(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    OutputDebugStringA("[RYVO] ");
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
}

// True when the path itself is a reparse point (symlink/junction). Checked
// before open/write/truncate/delete so a planted link in the DLL dir is
// never followed. (GetFileInformationByHandleEx is absent from the 32-bit
// MinGW headers; this path check is the portable best-effort equivalent.)
static bool PathIsReparsePointW(const wchar_t* path)
{
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

static CRITICAL_SECTION g_logCs;
static bool g_logCsInit = false;

static void Log(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (g_logCsInit) EnterCriticalSection(&g_logCs);
    OutputDebugStringA("[RYVO] ");
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");

    wchar_t wpath[MAX_PATH];
    if (SiblingPathW(L"XAdyoGraphico.log", wpath, MAX_PATH) && !PathIsReparsePointW(wpath)) {
        // One WriteFile for text+CRLF under the log lock: concurrent callers
        // (worker/GUI/hooks) can no longer split each other's lines.
        size_t len = strlen(buf);
        if (len + 2 < sizeof(buf)) { buf[len++] = '\r'; buf[len++] = '\n'; }
        HANDLE h = CreateFileW(wpath, FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD w = 0;
            WriteFile(h, buf, (DWORD)len, &w, nullptr);
            CloseHandle(h);
        }
    }
    if (g_logCsInit) LeaveCriticalSection(&g_logCs);
}

// ------------------------------- Config ------------------------------------
struct Config {
    float bias          = 1.50f;   // LOD bias for world textures (matches shipped INI)
    float uiBias        = 0.0f;    // LOD bias for small (UI) textures
    int   minTexSize    = 256;     // min(w,h) >= this -> world texture
    bool  nearest       = false;   // force GL_NEAREST filtering
    bool  disableFog    = false;
    bool  disableLighting = false;
    bool  disableDither = true;
    bool  disableSmoothing = true;
    bool  disableMultisample = true;
    bool  disableAniso  = true;    // clamp GL_TEXTURE_MAX_ANISOTROPY_EXT to 1
    bool  cheapMips     = true;    // trilinear -> bilinear mips
    bool  samplerBias   = true;    // also bias sampler objects (matches shipped INI)
    int   statsSec      = 5;
    float biasLarge     = 2.00f;   // LOD bias for huge textures (>= LargeTexSize)
    int   largeTexSize  = 768;     // min(w,h) >= this -> BiasLarge tier
    bool  disableMsaaClamp = true; // legacy flag, kept in sync with msaaMaxSamples==1
    int   msaaMaxSamples   = 1;    // anti-aliasing cap: 1=off, 2, 4 (0=legacy unlimited)
    bool  adaptive        = false; // adaptive bias governor (opt-in; shipped off so detail stays constant)
    float adaptiveMinFps  = 50.0f; // below this fps, raise bias offset
    float adaptiveMaxBias = 2.25f; // ceiling for world-tier effective bias
    bool  fpsBoost          = false; // Settings "FPS Boost": vsync off + skip mip generation
    bool  allowWrapperGlHooks = false; // install GL hooks even with non-system opengl32 (ReShade wrapper)

    // ---- network latency trim (host process sockets) ----
    bool  netEnabled      = false;
    bool  netNoDelay      = false; // TCP_NODELAY after connect (shipped INI: off)
    bool  netTimerRes     = false; // timeBeginPeriod(1)
    bool  netPriorityBoost = false;
    bool  netLogStats     = true;
    std::string bestDns;           // chosen once on first Ping Optimization enable
    double bestDnsMs      = -1.0;   // measured median RTT; -1 = not measured

    // ---- input stabilizer (raw mouse deltas) ----
    bool  inEnabled     = true;    // master switch (0 = perfect pass-through)
    int   inDeadzone    = 0;       // counts; residual-carry deadzone (shipped 0 = direct slow aim)
    float inSmooth      = 0.03f;   // 0..0.95 EMA weight (higher = smoother/laggier; shipped light)
    int   inSpikeClamp  = 400;     // 0 = off; clamp per-axis delta to +/- this (embedded best)
    bool  inLogStats    = true;
    bool  inCursorFilter = true;   // filter GetCursorPos polls (qwindows only)
    bool  inWmFilter     = true;   // filter WM_MOUSEMOVE (WH_GETMESSAGE)
    int   inCursorSnap   = 400;    // px; single-poll jump above this -> snap
    int   inCursorResyncMs = 600;  // ms idle -> snap reported back to raw
    float inHGain        = 1.0f;   // horizontal delta gain (calibration)
    float inVGain        = 1.0f;   // vertical delta gain (calibration)
    bool  inLowLatency   = false;  // fast input: no EMA smoothing delay + AboveNormal threads (best default off)
    int   uiHotkeyVk     = VK_PRIOR; // default PgUp
    int   uiHotkeyMods   = 0;      // MOD_* bitmask (ALT=1 CONTROL=2 SHIFT=4)
    bool  uiSound        = true;   // ring sound when measurement finishes
    // Phase 0 hit verification (diagnostic: counters logged, never applied)
    bool  hvEnabled      = false;  // [calibration] HitVerify (opt-in diagnostic; shipped off)
    int   hvRoi          = 160;    // [calibration] HitVerifyRoi (center width px)
    int   hvMinCount     = 20;     // [calibration] HitVerifyMinCount (new px/pulse)
};

static Config g_cfg;
static CRITICAL_SECTION g_cfgCs;
static bool g_cfgCsInit = false;
static void CfgLock() { if (g_cfgCsInit) EnterCriticalSection(&g_cfgCs); }
static void CfgUnlock() { if (g_cfgCsInit) LeaveCriticalSection(&g_cfgCs); }

// hot-reload + shutdown + session state
static wchar_t g_iniPathW[MAX_PATH] = {0};
static FILETIME g_iniWriteTime = {};
static volatile LONG g_iniWriteHold = 0; // >0 while a GUI setter writes several keys
static volatile LONG g_stopWorker = 0;
static HANDLE g_workerThread = nullptr;
static bool g_timerBegun = false;
static CRITICAL_SECTION g_timerCs;
static bool g_timerCsInit = false;
static DWORD g_prevPrioClass = 0;
static bool g_prioBoosted = false;
static volatile LONG g_dnsApplyRequested = 0; // 1=worker should apply saved/probe-once DNS
static DWORD g_dnsRetryTick = 0;
static LONG g_dnsRetries = 0;
static thread_local bool g_inDnsProbe = false; // own probes bypass net hooks (declared early: DNS section precedes net hooks)
static void ApplyTimerPriority();
static volatile LONG g_adaptOffsetMilli = 0;
static volatile LONG g_largeTexTotal = 0;
static volatile LONG g_msaaSeenTotal = 0;
static volatile LONG g_msaaClampedTotal = 0;
static DWORD g_sessStartTick = 0;
static LONG g_sessStartSwaps = 0;
static volatile LONG g_sessSamples = 0;
static volatile LONG g_sessActive = 0;
static volatile LONG g_sessFpsTenths = 0;
static volatile LONG g_sessMaxFpsTenths = 0;

// Wide INI readers (file path may contain non-ACP characters). sec/key stay
// ANSI literals (converted here); values must parse COMPLETELY or the
// default is used - garbage like "Bias=abc" must not silently become 0.
static bool IniReadWide(const char* sec, const char* key, const wchar_t* file,
                        wchar_t* out, DWORD outChars)
{
    wchar_t wsec[64] = {0}, wkey[64] = {0};
    MultiByteToWideChar(CP_ACP, 0, sec, -1, wsec, (int)_countof(wsec));
    MultiByteToWideChar(CP_ACP, 0, key, -1, wkey, (int)_countof(wkey));
    DWORD n = GetPrivateProfileStringW(wsec, wkey, L"", out, outChars, file);
    return n > 0 && out[0] != 0;
}
static bool IniParseTailClean(const wchar_t* end)
{
    while (*end == L' ' || *end == L'\t') ++end;
    return *end == 0;
}
static float IniFloat(const char* sec, const char* key, float def, const wchar_t* file)
{
    wchar_t buf[64] = {0};
    if (!IniReadWide(sec, key, file, buf, (DWORD)_countof(buf))) return def;
    wchar_t* end = nullptr;
    double v = wcstod(buf, &end);
    if (end == buf || !IniParseTailClean(end)) return def;
    float fv = (float)v;
    return std::isfinite(fv) ? fv : def; // NaN/inf spellings fall back to default
}
static int IniInt(const char* sec, const char* key, int def, const wchar_t* file)
{
    wchar_t buf[64] = {0};
    if (!IniReadWide(sec, key, file, buf, (DWORD)_countof(buf))) return def;
    wchar_t* end = nullptr;
    long v = wcstol(buf, &end, 10);
    if (end == buf || !IniParseTailClean(end)) return def;
    if (v > 2147483647L || v < -2147483647L - 1) return def;
    return (int)v;
}

// Single source of truth for embedded defaults: LoadConfig starts from these
// (not from the live config), so deleting a key from the INI resets it.
static const Config& DefaultConfig()
{
    static const Config d;
    return d;
}
static Config SnapshotCfg()
{
    CfgLock();
    Config c = g_cfg;
    CfgUnlock();
    return c;
}

static void LoadConfig()
{
    Config next = DefaultConfig(); // parse+sanitize locally; publish atomically at end
    wchar_t wpath[MAX_PATH];
    if (!SiblingPathW(L"tx14Graphico.ini", wpath, MAX_PATH)) return;

    bool haveIni = FileExistsW2(wpath);
    bool legacyIni = false;
    if (!haveIni) {
        // Upgrade path: fall back to the pre-rename INI name if present.
        wchar_t wlegacy[MAX_PATH];
        if (SiblingPathW(L"XAdyoGraphico.ini", wlegacy, MAX_PATH) && FileExistsW2(wlegacy)) {
            wcscpy_s(wpath, MAX_PATH, wlegacy);
            haveIni = true;
            legacyIni = true;
        }
    }

    // remember chosen INI (hot-reload watch in Worker)
    wcscpy_s(g_iniPathW, MAX_PATH, wpath);
    {
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad))
            g_iniWriteTime = fad.ftLastWriteTime;
        else
            g_iniWriteTime = {};
    }

    if (legacyIni)
        Log("WARNING: tx14Graphico.ini not found; using legacy XAdyoGraphico.ini");
    else if (!haveIni)
        Log("WARNING: tx14Graphico.ini not found next to DLL; using built-in defaults");

    next.bias             = IniFloat("graphics", "Bias",              next.bias, wpath);
    next.uiBias           = IniFloat("graphics", "UIBias",            next.uiBias, wpath);
    next.minTexSize       = IniInt  ("graphics", "MinTexSize",        next.minTexSize, wpath);
    next.nearest          = IniInt  ("graphics", "Nearest",           0, wpath) != 0;
    next.disableFog       = IniInt  ("graphics", "DisableFog",        0, wpath) != 0;
    next.disableLighting  = IniInt  ("graphics", "DisableLighting",   0, wpath) != 0;
    next.disableDither    = IniInt  ("graphics", "DisableDither",     1, wpath) != 0;
    next.disableSmoothing = IniInt  ("graphics", "DisableSmoothing",  1, wpath) != 0;
    next.disableMultisample = IniInt("graphics", "DisableMultisample",1, wpath) != 0;
    next.disableAniso     = IniInt  ("graphics", "DisableAniso",      1, wpath) != 0;
    next.cheapMips        = IniInt  ("graphics", "CheapMips",         1, wpath) != 0;
    next.samplerBias      = IniInt  ("graphics", "SamplerBias",       next.samplerBias, wpath) != 0;
    next.statsSec         = IniInt  ("graphics", "StatsSec",          5, wpath);
    next.biasLarge        = IniFloat("graphics", "BiasLarge",         next.biasLarge, wpath);
    next.largeTexSize     = IniInt  ("graphics", "LargeTexSize",      next.largeTexSize, wpath);
    next.disableMsaaClamp = IniInt  ("graphics", "DisableMsaaClamp",  1, wpath) != 0;
    {
        int ms = IniInt("graphics", "MsaaSamples", -1, wpath);
        if (ms < 0) next.msaaMaxSamples = next.disableMsaaClamp ? 1 : 0; // legacy derivation
        else if (ms == 0) next.msaaMaxSamples = 0;
        else if (ms == 1) next.msaaMaxSamples = 1;
        else next.msaaMaxSamples = ms < 2 ? 1 : (ms > 16 ? 16 : ms);
        // AA above 1x is meaningless while GL_MULTISAMPLE enables are blocked.
        if (next.msaaMaxSamples > 1) next.disableMultisample = false;
        next.disableMsaaClamp = (next.msaaMaxSamples == 1);
    }
    next.adaptive         = IniInt  ("graphics", "Adaptive",          next.adaptive ? 1 : 0, wpath) != 0;
    next.adaptiveMinFps   = IniFloat("graphics", "AdaptiveMinFps",    next.adaptiveMinFps, wpath);
    next.adaptiveMaxBias  = IniFloat("graphics", "AdaptiveMaxBias",   next.adaptiveMaxBias, wpath);
    next.fpsBoost         = IniInt  ("graphics", "FpsBoost",          0, wpath) != 0;
    next.allowWrapperGlHooks = IniInt("graphics", "AllowWrapperGlHooks", next.allowWrapperGlHooks ? 1 : 0, wpath) != 0;

    // ---- network latency trim ----
    next.netEnabled       = IniInt  ("network", "Enabled",       0, wpath) != 0;
    next.netNoDelay       = IniInt  ("network", "NoDelay",       next.netNoDelay ? 1 : 0, wpath) != 0;
    next.netTimerRes      = IniInt  ("network", "TimerRes",      0, wpath) != 0;
    next.netPriorityBoost = IniInt  ("network", "PriorityBoost", 0, wpath) != 0;
    next.netLogStats      = IniInt  ("network", "LogStats",      1, wpath) != 0;
    {
        char dns[64] = {};
        wchar_t dnsW[64] = {};
        GetPrivateProfileStringW(L"network", L"BestDns", L"", dnsW, (DWORD)_countof(dnsW), wpath);
        WideCharToMultiByte(CP_ACP, 0, dnsW, -1, dns, sizeof(dns), nullptr, nullptr);
        next.bestDns = dns;
        next.bestDnsMs = IniFloat("network", "BestDnsMs", -1.0f, wpath);
        if (next.bestDns.size() > 15) next.bestDns.clear();
        if (!std::isfinite(next.bestDnsMs) || next.bestDnsMs < 0.0) next.bestDnsMs = -1.0;
    }

    // ---- input stabilizer ----
    next.inEnabled        = IniInt  ("input", "Enabled",    1, wpath) != 0;
    next.inDeadzone       = IniInt  ("input", "Deadzone",   next.inDeadzone, wpath);
    next.inSmooth         = IniFloat("input", "Smooth",     next.inSmooth, wpath);
    next.inSpikeClamp     = IniInt  ("input", "SpikeClamp", next.inSpikeClamp, wpath);
    next.inLogStats       = IniInt  ("input", "LogStats",   1, wpath) != 0;
    next.inCursorFilter   = IniInt  ("input", "CursorFilter", 1, wpath) != 0;
    next.inWmFilter       = IniInt  ("input", "WmFilter",   1, wpath) != 0;
    next.inCursorSnap     = IniInt  ("input", "CursorSnap", 400, wpath);
    next.inCursorResyncMs = IniInt  ("input", "CursorResyncMs", 600, wpath);
    next.inHGain          = IniFloat("input", "HGain",          next.inHGain, wpath);
    next.inVGain          = IniFloat("input", "VGain",          next.inVGain, wpath);
    next.inLowLatency     = IniInt  ("input", "LowLatency",     0, wpath) != 0;
    next.uiHotkeyVk       = IniInt  ("ui", "HotkeyVk",       VK_PRIOR, wpath);
    next.uiHotkeyMods     = IniInt  ("ui", "HotkeyMods",     0, wpath);
    next.uiSound          = IniInt  ("ui", "Sound",          1, wpath) != 0;

    // ---- Phase 0 hit verification (diagnostic only) ----
    next.hvEnabled        = IniInt  ("calibration", "HitVerify",         1, wpath) != 0;
    next.hvRoi            = IniInt  ("calibration", "HitVerifyRoi",      next.hvRoi, wpath);
    next.hvMinCount       = IniInt  ("calibration", "HitVerifyMinCount", next.hvMinCount, wpath);

    // sanitize (finite guards first: NaN comparisons are all false)
    if (!std::isfinite(next.bias)) next.bias = 1.50f;
    if (!std::isfinite(next.uiBias)) next.uiBias = 0.0f;
    if (!std::isfinite(next.biasLarge)) next.biasLarge = 2.00f;
    if (!std::isfinite(next.inSmooth)) next.inSmooth = 0.03f;
    if (!std::isfinite(next.adaptiveMinFps)) next.adaptiveMinFps = 50.0f;
    if (!std::isfinite(next.adaptiveMaxBias)) next.adaptiveMaxBias = 2.25f;
    if (!std::isfinite(next.inHGain) || next.inHGain <= 0.0f) next.inHGain = 1.0f;
    if (!std::isfinite(next.inVGain) || next.inVGain <= 0.0f) next.inVGain = 1.0f;
    if (next.bias < -2.0f) next.bias = -2.0f;
    if (next.bias > 4.0f)  next.bias = 4.0f;
    if (next.uiBias < -2.0f) next.uiBias = -2.0f;
    if (next.uiBias > 4.0f)  next.uiBias = 4.0f;
    if (next.minTexSize < 16)   next.minTexSize = 16;
    if (next.minTexSize > 8192) next.minTexSize = 8192;
    if (next.statsSec < 1)   next.statsSec = 1;
    if (next.statsSec > 60)  next.statsSec = 60;

    if (next.inDeadzone < 0)    next.inDeadzone = 0;
    if (next.inDeadzone > 64)   next.inDeadzone = 64;
    if (next.inSmooth < 0.0f)   next.inSmooth = 0.0f;
    if (next.inSmooth > 0.95f)  next.inSmooth = 0.95f;
    if (next.inSpikeClamp < 0)  next.inSpikeClamp = 0;
    if (next.inSpikeClamp > 4096) next.inSpikeClamp = 4096;
    if (next.inCursorSnap < 0)    next.inCursorSnap = 0;
    if (next.inCursorSnap > 8192) next.inCursorSnap = 8192;
    if (next.inCursorResyncMs < 0)    next.inCursorResyncMs = 0;
    if (next.inCursorResyncMs > 10000) next.inCursorResyncMs = 10000;

    if (next.hvRoi < 32)       next.hvRoi = 32;
    if (next.hvRoi > 400)      next.hvRoi = 400;
    if (next.hvMinCount < 4)   next.hvMinCount = 4;
    if (next.hvMinCount > 500) next.hvMinCount = 500;

    if (next.biasLarge < -2.0f) next.biasLarge = -2.0f;
    if (next.biasLarge > 4.0f)  next.biasLarge = 4.0f;
    if (next.largeTexSize < 16)   next.largeTexSize = 16;
    if (next.largeTexSize > 16384) next.largeTexSize = 16384;
    if (next.largeTexSize < next.minTexSize) next.largeTexSize = next.minTexSize;
    if (next.adaptiveMinFps < 5.0f) next.adaptiveMinFps = 5.0f;
    if (next.adaptiveMinFps > 500.0f) next.adaptiveMinFps = 500.0f;
    if (next.adaptiveMaxBias < 0.0f) next.adaptiveMaxBias = 0.0f;
    if (next.adaptiveMaxBias > 4.0f) next.adaptiveMaxBias = 4.0f;
    if (next.adaptiveMaxBias < next.bias) next.adaptiveMaxBias = next.bias;
    if (next.inHGain < 0.1f) next.inHGain = 0.1f;
    if (next.inHGain > 4.0f) next.inHGain = 4.0f;
    if (next.inVGain < 0.1f) next.inVGain = 0.1f;
    if (next.inVGain > 4.0f) next.inVGain = 4.0f;
    if (next.uiHotkeyVk < 1 || next.uiHotkeyVk > 255) next.uiHotkeyVk = VK_PRIOR;
    next.uiHotkeyMods &= 7;

    Log("config loaded: bias=%.2f biasLarge=%.2f largeTex=%d msaaClamp=%d adaptive=%d adaptMinFps=%.0f adaptMaxBias=%.2f uiBias=%.2f minTex=%d nearest=%d fog=%d light=%d dither=%d smooth=%d msaa=%d aniso=%d cheapMips=%d samplerBias=%d stats=%ds",
        next.bias, next.biasLarge, next.largeTexSize, (int)next.disableMsaaClamp,
        (int)next.adaptive, (double)next.adaptiveMinFps, (double)next.adaptiveMaxBias,
        next.uiBias, next.minTexSize, (int)next.nearest,
        (int)next.disableFog, (int)next.disableLighting, (int)next.disableDither,
        (int)next.disableSmoothing, (int)next.disableMultisample,
        (int)next.disableAniso, (int)next.cheapMips, (int)next.samplerBias, next.statsSec);

    Log("network config: enabled=%d noDelay=%d timerRes=%d priorityBoost=%d logStats=%d",
        (int)next.netEnabled, (int)next.netNoDelay, (int)next.netTimerRes,
        (int)next.netPriorityBoost, (int)next.netLogStats);

    Log("input config: enabled=%d deadzone=%d smooth=%.2f spikeClamp=%d logStats=%d cursorFilter=%d wmFilter=%d snap=%d resyncMs=%d hGain=%.2f vGain=%.2f lowLatency=%d",
        (int)next.inEnabled, next.inDeadzone, next.inSmooth,
        next.inSpikeClamp, (int)next.inLogStats,
        (int)next.inCursorFilter, (int)next.inWmFilter,
        next.inCursorSnap, next.inCursorResyncMs,
        (double)next.inHGain, (double)next.inVGain, (int)next.inLowLatency);

    Log("ui config: hotkeyVk=%d mods=%d sound=%d",
        next.uiHotkeyVk, next.uiHotkeyMods, (int)next.uiSound);
    CfgLock();
    g_cfg = next;
    CfgUnlock();
}

// ------------------------- GUI config accessors ----------------------------
static void IniWriteW(const wchar_t* sec, const wchar_t* key, const wchar_t* val)
{
    if (!g_iniPathW[0]) return;
    if (!WritePrivateProfileStringW(sec, key, val, g_iniPathW))
        Log("INI write FAILED (err=%lu) -- value not persisted", GetLastError());
}
static void IniWriteStringW(const wchar_t* sec, const wchar_t* key, const wchar_t* value)
{
    IniWriteW(sec, key, value);
}
static void IniWriteIntW(const wchar_t* sec, const wchar_t* key, int v)
{
    wchar_t b[32];
    swprintf_s(b, L"%d", v);
    IniWriteW(sec, key, b);
}
static void IniWriteDoubleW(const wchar_t* sec, const wchar_t* key, double v)
{
    wchar_t b[64];
    swprintf_s(b, L"%.4f", v);
    for (wchar_t* p = b; *p; ++p) if (*p == L',') *p = L'.'; // locale-proof decimal point
    IniWriteW(sec, key, b);
}

static void IniHoldBegin() { InterlockedIncrement(&g_iniWriteHold); }
static void IniHoldEnd() { InterlockedDecrement(&g_iniWriteHold); }

int TxUiHotkeyVk() { CfgLock(); int v = g_cfg.uiHotkeyVk; CfgUnlock(); return v; }
int TxUiHotkeyMods() { CfgLock(); int v = g_cfg.uiHotkeyMods; CfgUnlock(); return v; }
bool TxUiSoundOn() { CfgLock(); bool v = g_cfg.uiSound; CfgUnlock(); return v; }
void TxUiGains(double& hGain, double& vGain) { CfgLock(); hGain = g_cfg.inHGain; vGain = g_cfg.inVGain; CfgUnlock(); }

// Phase 0 hit verification config (diagnostic; see hit_verify.h).
bool TxUiHitVerifyOn() { CfgLock(); bool v = g_cfg.hvEnabled; CfgUnlock(); return v; }
void TxUiHitVerifyParams(int* roi, int* minCount)
{
    CfgLock();
    if (roi)      *roi = g_cfg.hvRoi;
    if (minCount) *minCount = g_cfg.hvMinCount;
    CfgUnlock();
}
const wchar_t* TxIniPathW() { return g_iniPathW; }
int TxUiMsaaSamples() { CfgLock(); int v = g_cfg.msaaMaxSamples; CfgUnlock(); return v; }
bool TxUiPingOptimizationOn() { CfgLock(); bool v = g_cfg.netEnabled; CfgUnlock(); return v; }
void TxUiSetPingOptimization(bool on)
{
    IniHoldBegin();
    CfgLock();
    g_cfg.netEnabled = on;
    g_cfg.netNoDelay = on;
    g_cfg.netTimerRes = on;
    CfgUnlock();
    IniWriteIntW(L"network", L"Enabled", on ? 1 : 0);
    IniWriteIntW(L"network", L"NoDelay", on ? 1 : 0);
    IniWriteIntW(L"network", L"TimerRes", on ? 1 : 0);
    ApplyTimerPriority();
    if (on) InterlockedExchange(&g_dnsApplyRequested, 1);
    else InterlockedExchange(&g_dnsApplyRequested, 0);
    bool dnsSaved = false;
    CfgLock(); dnsSaved = !g_cfg.bestDns.empty(); CfgUnlock();
    Log("ping optimization toggled: enabled=%d dnsSaved=%d", (int)on, (int)dnsSaved);
    IniHoldEnd();
}
bool TxUiFpsBoostOn() { CfgLock(); bool v = g_cfg.fpsBoost; CfgUnlock(); return v; }
void TxUiSetFpsBoost(bool on)
{
    CfgLock(); g_cfg.fpsBoost = on; CfgUnlock();
    IniWriteIntW(L"graphics", L"FpsBoost", on ? 1 : 0);
    Log("fps boost toggled: enabled=%d (vsyncOff+mipmapSkip)", (int)on);
}
void TxUiSetMsaaSamples(int cap)
{
    IniHoldBegin();
    if (cap != 1 && cap != 2 && cap != 4) cap = 1; // GUI offers Off/x2/x4 only
    CfgLock();
    g_cfg.msaaMaxSamples = cap;
    g_cfg.disableMsaaClamp = (cap == 1);
    g_cfg.disableMultisample = (cap == 1);
    CfgUnlock();
    IniWriteIntW(L"graphics", L"MsaaSamples", cap);
    IniWriteIntW(L"graphics", L"DisableMsaaClamp", cap == 1 ? 1 : 0);
    IniWriteIntW(L"graphics", L"DisableMultisample", cap == 1 ? 1 : 0);
    Log("anti-aliasing set: MsaaSamples=%d", cap);
    IniHoldEnd();
}
void TxUiBiasGains(double& bias, double& biasLarge) { CfgLock(); bias = g_cfg.bias; biasLarge = g_cfg.biasLarge; CfgUnlock(); }

void TxUiSetHotkey(int vk, int mods)
{
    IniHoldBegin();
    CfgLock();
    g_cfg.uiHotkeyVk = vk;
    g_cfg.uiHotkeyMods = mods & 7;
    CfgUnlock();
    IniWriteIntW(L"ui", L"HotkeyVk", vk);
    IniWriteIntW(L"ui", L"HotkeyMods", mods & 7);
    IniHoldEnd();
}

void TxUiSetSound(bool on)
{
    CfgLock();
    g_cfg.uiSound = on;
    CfgUnlock();
    IniWriteIntW(L"ui", L"Sound", on ? 1 : 0);
}

void TxUiSetBiasLive(double bias, double biasLarge)
{
    // Live-drag apply: update in-process config immediately (takes effect on
    // the next created textures), without touching the INI on every tick.
    // The settled value is persisted by TxUiSetBias on release / preset click.
    if (!std::isfinite(bias) || !std::isfinite(biasLarge)) return;
    if (bias < 0.5) bias = 0.5; if (bias > 4.0) bias = 4.0;
    if (biasLarge < 0.5) biasLarge = 0.5; if (biasLarge > 4.0) biasLarge = 4.0;
    CfgLock();
    g_cfg.bias = (float)bias;
    g_cfg.biasLarge = (float)biasLarge;
    CfgUnlock();
}

void TxUiSetBias(double bias, double biasLarge)
{
    IniHoldBegin();
    if (!std::isfinite(bias) || !std::isfinite(biasLarge)) { IniHoldEnd(); return; }
    if (bias < -2.0) bias = -2.0; if (bias > 4.0) bias = 4.0;
    if (biasLarge < -2.0) biasLarge = -2.0; if (biasLarge > 4.0) biasLarge = 4.0;
    CfgLock();
    g_cfg.bias = (float)bias;
    g_cfg.biasLarge = (float)biasLarge;
    CfgUnlock();
    IniWriteDoubleW(L"graphics", L"Bias", bias);
    IniWriteDoubleW(L"graphics", L"BiasLarge", biasLarge);
    IniHoldEnd();
}

bool TxUiCalApplied()
{
    return g_iniPathW[0] && GetPrivateProfileIntW(L"calibration", L"Applied", 0, g_iniPathW) != 0;
}

void TxUiApplyGains(double hGain, double vGain)
{
    IniHoldBegin();
    if (!std::isfinite(hGain) || hGain <= 0) hGain = 1.0;
    if (!std::isfinite(vGain) || vGain <= 0) vGain = 1.0;
    if (hGain < 0.1) hGain = 0.1; if (hGain > 4.0) hGain = 4.0;
    if (vGain < 0.1) vGain = 0.1; if (vGain > 4.0) vGain = 4.0;
    double prevH = 1.0, prevV = 1.0;
    CfgLock(); prevH = g_cfg.inHGain; prevV = g_cfg.inVGain; CfgUnlock();
    if (!TxUiCalApplied()) {
        IniWriteDoubleW(L"calibration", L"PrevHGain", prevH);
        IniWriteDoubleW(L"calibration", L"PrevVGain", prevV);
    }
    IniWriteIntW(L"calibration", L"Applied", 1);
    IniWriteDoubleW(L"input", L"HGain", hGain);
    IniWriteDoubleW(L"input", L"VGain", vGain);
    CfgLock();
    g_cfg.inHGain = (float)hGain;
    g_cfg.inVGain = (float)vGain;
    CfgUnlock();
    IniHoldEnd();
}

void TxUiInputParams(double& smooth, int& deadzone, int& spikeClamp,
                     int& cursorSnap, int& cursorResyncMs, bool& lowLatency)
{
    CfgLock();
    smooth = g_cfg.inSmooth;
    deadzone = g_cfg.inDeadzone;
    spikeClamp = g_cfg.inSpikeClamp;
    cursorSnap = g_cfg.inCursorSnap;
    cursorResyncMs = g_cfg.inCursorResyncMs;
    lowLatency = g_cfg.inLowLatency;
    CfgUnlock();
}

// Full calibration apply: gains + measured stabilizer proposals. Previous
// values of every written key are saved once (first apply) under
// [calibration] Prev* so Restore can return to them. When a Smooth proposal
// is applied, LowLatency is turned off so the smoothing actually takes
// effect (LowLatency forces effective smoothing to 0 in the filter).
void TxUiApplyCalibration(double hGain, double vGain,
                          bool hasSmooth, double smooth,
                          bool hasDeadzone, int deadzone,
                          bool hasSpikeClamp, int spikeClamp,
                          bool hasCursorSnap, int cursorSnap,
                          bool hasCursorResyncMs, int cursorResyncMs)
{
    IniHoldBegin();
    if (!std::isfinite(hGain) || hGain <= 0) hGain = 1.0;
    if (!std::isfinite(vGain) || vGain <= 0) vGain = 1.0;
    if (hGain < 0.1) hGain = 0.1; if (hGain > 4.0) hGain = 4.0;
    if (vGain < 0.1) vGain = 0.1; if (vGain > 4.0) vGain = 4.0;
    if (hasSmooth && (!std::isfinite(smooth) || smooth < 0.0)) hasSmooth = false;
    if (hasSmooth && smooth > 0.25) smooth = 0.25; // safety cap (field: 0.95 caused choppy aim)
    if (hasDeadzone) { if (deadzone < 0) deadzone = 0; if (deadzone > 3) deadzone = 3; } // safety cap
    if (hasSpikeClamp) {
        // Floor: below 200 the clamp would cut legitimate fast flicks; ignore
        // such proposals entirely instead of writing a harmful value.
        if (spikeClamp < 200) hasSpikeClamp = false;
        else if (spikeClamp > 4096) spikeClamp = 4096;
    }
    if (hasCursorSnap) { if (cursorSnap < 0) cursorSnap = 0; if (cursorSnap > 8192) cursorSnap = 8192; }
    if (hasCursorResyncMs) { if (cursorResyncMs < 300) cursorResyncMs = 300; if (cursorResyncMs > 1000) cursorResyncMs = 1000; }

    double prevSmooth = 0.0; int prevDz = 0, prevSpike = 0, prevSnap = 0, prevResync = 0; bool prevLow = false;
    double prevH = 1.0, prevV = 1.0;
    CfgLock();
    prevH = g_cfg.inHGain; prevV = g_cfg.inVGain;
    prevSmooth = g_cfg.inSmooth; prevDz = g_cfg.inDeadzone;
    prevSpike = g_cfg.inSpikeClamp; prevSnap = g_cfg.inCursorSnap;
    prevResync = g_cfg.inCursorResyncMs; prevLow = g_cfg.inLowLatency;
    CfgUnlock();
    if (!TxUiCalApplied()) {
        IniWriteDoubleW(L"calibration", L"PrevHGain", prevH);
        IniWriteDoubleW(L"calibration", L"PrevVGain", prevV);
        IniWriteDoubleW(L"calibration", L"PrevSmooth", prevSmooth);
        IniWriteIntW(L"calibration", L"PrevDeadzone", prevDz);
        IniWriteIntW(L"calibration", L"PrevSpikeClamp", prevSpike);
        IniWriteIntW(L"calibration", L"PrevCursorSnap", prevSnap);
        IniWriteIntW(L"calibration", L"PrevCursorResyncMs", prevResync);
        IniWriteIntW(L"calibration", L"PrevLowLatency", prevLow ? 1 : 0);
    }
    IniWriteIntW(L"calibration", L"Applied", 1);
    IniWriteDoubleW(L"input", L"HGain", hGain);
    IniWriteDoubleW(L"input", L"VGain", vGain);
    if (hasSmooth) { IniWriteDoubleW(L"input", L"Smooth", smooth); IniWriteIntW(L"input", L"LowLatency", 0); }
    if (hasDeadzone) IniWriteIntW(L"input", L"Deadzone", deadzone);
    if (hasSpikeClamp) IniWriteIntW(L"input", L"SpikeClamp", spikeClamp);
    if (hasCursorSnap) IniWriteIntW(L"input", L"CursorSnap", cursorSnap);
    if (hasCursorResyncMs) IniWriteIntW(L"input", L"CursorResyncMs", cursorResyncMs);
    CfgLock();
    g_cfg.inHGain = (float)hGain;
    g_cfg.inVGain = (float)vGain;
    if (hasSmooth) { g_cfg.inSmooth = (float)smooth; g_cfg.inLowLatency = false; }
    if (hasDeadzone) g_cfg.inDeadzone = deadzone;
    if (hasSpikeClamp) g_cfg.inSpikeClamp = spikeClamp;
    if (hasCursorSnap) g_cfg.inCursorSnap = cursorSnap;
    if (hasCursorResyncMs) g_cfg.inCursorResyncMs = cursorResyncMs;
    CfgUnlock();
    IniHoldEnd();
}

void TxUiRestoreGains()
{
    wchar_t buf[64] = {0};
    double ph = 1.0, pv = 1.0;
    if (GetPrivateProfileStringW(L"calibration", L"PrevHGain", L"1.0", buf, 64, g_iniPathW))
        ph = _wtof(buf);
    if (GetPrivateProfileStringW(L"calibration", L"PrevVGain", L"1.0", buf, 64, g_iniPathW))
        pv = _wtof(buf);
    if (!std::isfinite(ph) || ph <= 0) ph = 1.0;
    if (!std::isfinite(pv) || pv <= 0) pv = 1.0;
    if (ph < 0.1) ph = 0.1; if (ph > 4.0) ph = 4.0;
    if (pv < 0.1) pv = 0.1; if (pv > 4.0) pv = 4.0;
    // Everything returns to the values saved at first Apply under
    // [calibration] Prev* (embedded defaults only if never saved).
    IniHoldBegin();
    double pSmooth = 0.03;
    if (GetPrivateProfileStringW(L"calibration", L"PrevSmooth", L"0.03", buf, 64, g_iniPathW)) pSmooth = _wtof(buf);
    if (!std::isfinite(pSmooth) || pSmooth < 0.0) pSmooth = 0.03;
    if (pSmooth > 0.95) pSmooth = 0.95;
    int pDz = GetPrivateProfileIntW(L"calibration", L"PrevDeadzone", 0, g_iniPathW);
    if (pDz < 0) pDz = 0; if (pDz > 64) pDz = 64;
    int pSpike = GetPrivateProfileIntW(L"calibration", L"PrevSpikeClamp", 400, g_iniPathW);
    if (pSpike < 0) pSpike = 0; if (pSpike > 4096) pSpike = 4096;
    int pSnap = GetPrivateProfileIntW(L"calibration", L"PrevCursorSnap", 400, g_iniPathW);
    if (pSnap < 0) pSnap = 0; if (pSnap > 8192) pSnap = 8192;
    int pResync = GetPrivateProfileIntW(L"calibration", L"PrevCursorResyncMs", 600, g_iniPathW);
    if (pResync < 0) pResync = 0; if (pResync > 10000) pResync = 10000;
    const int prevLow = GetPrivateProfileIntW(L"calibration", L"PrevLowLatency", 0, g_iniPathW);
    IniWriteDoubleW(L"input", L"HGain", ph);
    IniWriteDoubleW(L"input", L"VGain", pv);
    IniWriteDoubleW(L"input", L"Smooth", pSmooth);
    IniWriteIntW(L"input", L"Deadzone", pDz);
    IniWriteIntW(L"input", L"SpikeClamp", pSpike);
    IniWriteIntW(L"input", L"CursorSnap", pSnap);
    IniWriteIntW(L"input", L"CursorResyncMs", pResync);
    IniWriteIntW(L"input", L"LowLatency", prevLow ? 1 : 0);
    IniWriteIntW(L"calibration", L"Applied", 0);
    CfgLock();
    g_cfg.inHGain = (float)ph;
    g_cfg.inVGain = (float)pv;
    g_cfg.inSmooth = (float)pSmooth;
    g_cfg.inDeadzone = pDz;
    g_cfg.inSpikeClamp = pSpike;
    g_cfg.inCursorSnap = pSnap;
    g_cfg.inCursorResyncMs = pResync;
    g_cfg.inLowLatency = (prevLow != 0);
    CfgUnlock();
    IniHoldEnd();
}

// ------------------------------- Proxy -------------------------------------
typedef HRESULT (WINAPI *pDirectInput8Create)(HINSTANCE, DWORD, const IID*, void**, IUnknown*);
typedef HRESULT (WINAPI *pDllCanUnloadNow)();
typedef HRESULT (WINAPI *pDllGetClassObject)(const CLSID*, const IID*, void**);
typedef HRESULT (WINAPI *pDllRegisterServer)();
typedef HRESULT (WINAPI *pDllUnregisterServer)();
typedef void*   (WINAPI *pGetdfDIJoystick)();

static HMODULE            g_real = nullptr;
static pDirectInput8Create     g_DirectInput8Create     = nullptr;
static pDllCanUnloadNow        g_DllCanUnloadNow        = nullptr;
static pDllGetClassObject      g_DllGetClassObject      = nullptr;
static pDllRegisterServer      g_DllRegisterServer      = nullptr;
static pDllUnregisterServer    g_DllUnregisterServer    = nullptr;
static pGetdfDIJoystick        g_GetdfDIJoystick        = nullptr;

static void InitProxy()
{
    char sys[MAX_PATH];
    if (!GetSystemDirectoryA(sys, MAX_PATH)) {
        LogNoFile("GetSystemDirectoryA failed (%lu)", GetLastError());
        return;
    }
    strncat(sys, "\\dinput8.dll", MAX_PATH - strlen(sys) - 1);

    g_real = LoadLibraryA(sys);
    if (!g_real) {
        LogNoFile("LoadLibraryA(%s) failed (%lu)", sys, GetLastError());
        return;
    }

    g_DirectInput8Create  = (pDirectInput8Create)  GetProcAddress(g_real, "DirectInput8Create");
    g_DllCanUnloadNow     = (pDllCanUnloadNow)     GetProcAddress(g_real, "DllCanUnloadNow");
    g_DllGetClassObject   = (pDllGetClassObject)   GetProcAddress(g_real, "DllGetClassObject");
    g_DllRegisterServer   = (pDllRegisterServer)   GetProcAddress(g_real, "DllRegisterServer");
    g_DllUnregisterServer = (pDllUnregisterServer) GetProcAddress(g_real, "DllUnregisterServer");
    g_GetdfDIJoystick     = (pGetdfDIJoystick)     GetProcAddress(g_real, "GetdfDIJoystick");

    LogNoFile("proxy loaded real dinput8: %s", sys);
}

// Exported forwarders (no __declspec: exports.def controls names).
extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE hinst, DWORD ver, const IID* riid, void** out, IUnknown* outer)
{
    if (!g_DirectInput8Create) return E_FAIL;
    return g_DirectInput8Create(hinst, ver, riid, out, outer);
}
extern "C" HRESULT WINAPI DllCanUnloadNow()
{
    // Never forward the real DLL's verdict: our own threads/hooks/GUI are
    // alive, so unloading on the real DLL's say-so would strand them.
    (void)g_DllCanUnloadNow;
    return S_FALSE;
}
extern "C" HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, LPVOID* out)
{
    if (!g_DllGetClassObject) return E_FAIL;
    return g_DllGetClassObject(&clsid, &iid, out);
}
extern "C" HRESULT WINAPI DllRegisterServer()
{
    if (!g_DllRegisterServer) return E_FAIL;
    return g_DllRegisterServer();
}
extern "C" HRESULT WINAPI DllUnregisterServer()
{
    if (!g_DllUnregisterServer) return E_FAIL;
    return g_DllUnregisterServer();
}
extern "C" void* WINAPI GetdfDIJoystick()
{
    if (!g_GetdfDIJoystick) return nullptr;
    return g_GetdfDIJoystick();
}

// ------------------------------- GL hooks ----------------------------------
typedef PROC  (WINAPI *PFN_wglGetProcAddress)(LPCSTR);
typedef BOOL  (WINAPI *PFN_wglSwapBuffers)(HDC);

typedef void  (APIENTRY *PFN_glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
typedef void  (APIENTRY *PFN_glCompressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void*);
typedef void  (APIENTRY *PFN_glTexStorage2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
typedef void  (APIENTRY *PFN_glTexParameterf)(GLenum, GLenum, GLfloat);
typedef void  (APIENTRY *PFN_glTexParameteri)(GLenum, GLenum, GLint);
typedef void  (APIENTRY *PFN_glEnable)(GLenum);
typedef void  (APIENTRY *PFN_glDisable)(GLenum);
typedef void  (APIENTRY *PFN_glBindSampler)(GLuint, GLuint);
typedef void  (APIENTRY *PFN_glSamplerParameterf)(GLuint, GLenum, GLfloat);
typedef void  (APIENTRY *PFN_glSamplerParameteri)(GLuint, GLenum, GLint);
typedef void  (APIENTRY *PFN_glRenderbufferStorageMultisample)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
typedef void  (APIENTRY *PFN_glTexImage2DMultisample)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLboolean);
typedef void  (APIENTRY *PFN_glTexImage2DMultisampleArray)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLsizei, GLboolean);
typedef void  (APIENTRY *PFN_glGenerateMipmap)(GLenum);
typedef BOOL  (WINAPI *PFN_wglSwapIntervalEXT)(int);

static PFN_wglGetProcAddress      o_wglGetProcAddress = nullptr;
static PFN_wglSwapBuffers         o_wglSwapBuffers    = nullptr;
static PFN_glTexImage2D           o_glTexImage2D      = nullptr;
static PFN_glCompressedTexImage2D o_glCompressedTexImage2D = nullptr;
static PFN_glTexStorage2D         o_glTexStorage2D    = nullptr;
static PFN_glTexParameterf        o_glTexParameterf   = nullptr;
static PFN_glTexParameteri        o_glTexParameteri   = nullptr;
static PFN_glEnable               o_glEnable          = nullptr;
static PFN_glDisable              o_glDisable         = nullptr;
static PFN_glBindSampler          o_glBindSampler     = nullptr;
static PFN_glSamplerParameterf    o_glSamplerParameterf = nullptr;
static PFN_glSamplerParameteri    o_glSamplerParameteri = nullptr;
static PFN_glRenderbufferStorageMultisample o_glRenderbufferStorageMultisample = nullptr;
static PFN_glRenderbufferStorageMultisample o_glRenderbufferStorageMultisampleEXT = nullptr;
static PFN_glTexImage2DMultisample        o_glTexImage2DMultisample = nullptr;
static PFN_glTexImage2DMultisampleArray   o_glTexImage2DMultisampleArray = nullptr;
static PFN_glGenerateMipmap               o_glGenerateMipmap = nullptr;
static PFN_wglSwapIntervalEXT             o_wglSwapIntervalEXT = nullptr;
typedef HGLRC (WINAPI *PFN_wglGetCurrentContext)(void);
static PFN_wglGetCurrentContext           o_wglGetCurrentContext = nullptr;
static volatile LONG g_mipSkipped = 0;
static volatile LONG g_vsyncForcedLogged = 0;

static volatile LONG g_swaps        = 0;
static volatile LONG g_world        = 0;
static volatile LONG g_ui           = 0;
static volatile LONG g_aniso        = 0;
static volatile LONG g_mip          = 0;
static volatile LONG g_samplerBinds = 0;
static volatile LONG g_stateBlocked = 0;
static volatile LONG g_initState    = 0;
static HGLRC        g_initCtxs[64]  = {};
static int          g_initCtxCount  = 0; // guarded by g_hookCs
static volatile LONG g_largeTex     = 0;
static volatile LONG g_msaaClamped  = 0;
static volatile LONG g_msaaSeen     = 0;

// ---- hook bookkeeping ------------------------------------------------------
#define MAX_HOOKS 64
struct HookRec { char name[40]; void* target; void* detour; };
static HookRec          g_recs[MAX_HOOKS];
static int              g_recCount = 0;
static void*            g_secondaryOrig[MAX_HOOKS] = {}; // trampolines of secondary-address hooks (never called by detours; primary chains)
static CRITICAL_SECTION g_hookCs;
static bool             g_hookCsInit = false;

static void* InstallNamed(const char* name, void* target, void* detour, void** orig);
static void* InstallByName(const char* name, void* target);

static bool IsBlocked(GLenum cap)
{
    const Config c = SnapshotCfg();
    if (c.disableFog       && cap == GL_FOG) return true;
    if (c.disableLighting  && cap == GL_LIGHTING) return true;
    if (c.disableDither    && cap == GL_DITHER) return true;
    if (c.disableSmoothing && (cap == GL_POLYGON_SMOOTH || cap == GL_LINE_SMOOTH || cap == GL_POINT_SMOOTH)) return true;
    if (c.disableMultisample && cap == GL_MULTISAMPLE) return true;
    return false;
}

static GLenum BiasTarget(GLenum target)
{
    if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)
        return GL_TEXTURE_CUBE_MAP;
    return target;
}

static bool BiasSupported(GLenum target)
{
    GLenum t = BiasTarget(target);
    if (t == GL_TEXTURE_2D_MULTISAMPLE || t == GL_TEXTURE_2D_MULTISAMPLE_ARRAY)
        return false;
    if (t == GL_TEXTURE_BUFFER)
        return false;
    return true;
}

static PFN_glTexParameterf BiasSetFn()
{
    if (o_glTexParameterf) return o_glTexParameterf;
    if (!g_gl) return nullptr;
    return (PFN_glTexParameterf)GetProcAddress(g_gl, "glTexParameterf");
}

typedef void (APIENTRY *PFN_glGetTexParameterfv)(GLenum, GLenum, GLfloat*);
static volatile LONG g_biasVerifyTotal = 0;
static volatile LONG g_biasVerifyOk = 0;
static volatile LONG g_biasVerifyBad = 0;
static PFN_glGetTexParameterfv ResolveGetTexParamFv()
{
    static PFN_glGetTexParameterfv cached = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (g_gl) cached = (PFN_glGetTexParameterfv)GetProcAddress(g_gl, "glGetTexParameterfv");
        if (!cached && o_wglGetProcAddress)
            cached = (PFN_glGetTexParameterfv)o_wglGetProcAddress("glGetTexParameterfv");
    }
    return cached;
}

static float TierBiasFor(GLsizei w, GLsizei h, const Config& cfg, bool* isWorld, bool* isLarge)
{
    int m = (w < h) ? w : h;
    bool large = (m >= cfg.largeTexSize);
    bool world = (m >= cfg.minTexSize);
    if (isWorld) *isWorld = world;
    if (isLarge) *isLarge = large;
    float b = large ? cfg.biasLarge : (world ? cfg.bias : cfg.uiBias);
    if (world) {
        long offM = InterlockedCompareExchange(&g_adaptOffsetMilli, 0, 0);
        b += (float)offM / 1000.0f;
    }
    if (!std::isfinite(b)) b = world ? cfg.bias : cfg.uiBias;
    if (b < -2.0f) b = -2.0f;
    if (b > 4.0f) b = 4.0f;
    return b;
}

static void ApplyBias(GLenum target, GLsizei w, GLsizei h)
{
    if (w <= 0 || h <= 0) return;
    if (!BiasSupported(target)) return;

    const Config cfg = SnapshotCfg();
    bool large = false, world = false;
    float b = TierBiasFor(w, h, cfg, &world, &large);

    PFN_glTexParameterf set = BiasSetFn();
    // Cube maps: parameters are per texture-object, so the base target
    // (GL_TEXTURE_CUBE_MAP via BiasTarget) is the correct parameter
    // target; face targets are only for image data calls.
    if (set) set(BiasTarget(target), GL_TEXTURE_LOD_BIAS, b);

    // Readback verification (first 512 creations only): confirm the driver
    // actually stored our bias on the bound texture. Counters land in the
    // stats line / session JSON as biasOk/biasBad (cumulative).
    if (set && InterlockedIncrement(&g_biasVerifyTotal) <= 512) {
        PFN_glGetTexParameterfv getFn = ResolveGetTexParamFv();
        if (getFn) {
            GLfloat rb = -999.0f;
            getFn(BiasTarget(target), GL_TEXTURE_LOD_BIAS, &rb);
            double diff = (double)rb - (double)b;
            if (diff < 0) diff = -diff;
            if (diff < 0.01) InterlockedIncrement(&g_biasVerifyOk);
            else InterlockedIncrement(&g_biasVerifyBad);
        }
    }

    if (world) InterlockedIncrement(&g_world);
    else       InterlockedIncrement(&g_ui);
    if (large) { InterlockedIncrement(&g_largeTex); InterlockedIncrement(&g_largeTexTotal); }

    // Sampler-object bias is handled in Detour_glBindSampler.
}

// ---- detours --------------------------------------------------------------
static void APIENTRY Detour_glTexImage2D(GLenum target, GLint level, GLint internalformat,
                                         GLsizei width, GLsizei height, GLint border,
                                         GLenum format, GLenum type, const void* pixels)
{
    o_glTexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
    if (level == 0) ApplyBias(target, width, height);
}

static void APIENTRY Detour_glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat,
                                                   GLsizei width, GLsizei height, GLint border,
                                                   GLsizei imageSize, const void* data)
{
    o_glCompressedTexImage2D(target, level, internalformat, width, height, border, imageSize, data);
    if (level == 0) ApplyBias(target, width, height);
}

static void APIENTRY Detour_glTexStorage2D(GLenum target, GLsizei levels, GLenum internalformat,
                                           GLsizei width, GLsizei height)
{
    o_glTexStorage2D(target, levels, internalformat, width, height);
    ApplyBias(target, width, height);
}

typedef void (APIENTRY *PFN_glGetTexLevelParameteriv)(GLenum, GLint, GLenum, GLint*);
typedef void (APIENTRY *PFN_glGetIntegerv)(GLenum, GLint*);
static volatile LONG g_paramBiasForced = 0;
static volatile LONG g_bindQueryFail = 0;
static PFN_glGetTexLevelParameteriv ResolveGetTexLevelParamIv(); // defined with the bind detour below
static PFN_glGetIntegerv ResolveGetIntegerv()
{
    static PFN_glGetIntegerv cached = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (g_gl) cached = (PFN_glGetIntegerv)GetProcAddress(g_gl, "glGetIntegerv");
        if (!cached && o_wglGetProcAddress)
            cached = (PFN_glGetIntegerv)o_wglGetProcAddress("glGetIntegerv");
    }
    return cached;
}
// Tier bias for the texture currently bound to `target` (by level-0 size).
// Used to override translator re-applications of guest texture parameters:
// AGA re-applies guest state (incl. LOD_BIAS default 0) after bind/create,
// silently undoing ApplyBias - forcing here wins because it happens at the
// exact call that would reset the value.
static bool ForcedBiasForBound(GLenum target, GLfloat& outBias)
{
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) return false;
    PFN_glGetIntegerv getI = ResolveGetIntegerv();
    PFN_glGetTexLevelParameteriv getLvl = ResolveGetTexLevelParamIv();
    if (!getI || !getLvl) return false;
    GLint tid = 0;
    getI(target == GL_TEXTURE_2D ? 0x8069 /*GL_TEXTURE_BINDING_2D*/ : 0x851A /*GL_TEXTURE_BINDING_CUBE_MAP*/, &tid);
    if (!tid) return false;
    GLint w = 0, h = 0;
    getLvl(target, 0, GL_TEXTURE_WIDTH, &w);
    getLvl(target, 0, GL_TEXTURE_HEIGHT, &h);
    if (w <= 0 || h <= 0) {
        InterlockedIncrement(&g_bindQueryFail);
        return false;
    }
    const Config cfg = SnapshotCfg();
    outBias = TierBiasFor((GLsizei)w, (GLsizei)h, cfg, nullptr, nullptr);
    return true;
}

static void APIENTRY Detour_glTexParameterf(GLenum target, GLenum pname, GLfloat param)
{
    if (pname == GL_TEXTURE_LOD_BIAS) {
        GLfloat forced;
        if (ForcedBiasForBound(target, forced)) {
            param = forced;
            InterlockedIncrement(&g_paramBiasForced);
        }
    } else if (pname == GL_TEXTURE_MAX_ANISOTROPY_EXT && SnapshotCfg().disableAniso) {
        param = 1.0f;
        InterlockedIncrement(&g_aniso);
    }
    o_glTexParameterf(target, pname, param);
}

static void APIENTRY Detour_glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    const Config cfg = SnapshotCfg();
    if (pname == GL_TEXTURE_LOD_BIAS) {
        GLfloat forced;
        if (ForcedBiasForBound(target, forced)) {
            InterlockedIncrement(&g_paramBiasForced);
            if (o_glTexParameterf) { o_glTexParameterf(target, pname, forced); return; }
        }
    }
    if (pname == GL_TEXTURE_MIN_FILTER) {
        if (cfg.fpsBoost) {
            // Mip generation is skipped under FPS Boost: force a non-mip
            // filter so textures stay complete (never incomplete/black).
            param = cfg.nearest ? GL_NEAREST : GL_LINEAR;
            InterlockedIncrement(&g_mip);
        } else if (cfg.nearest) {
            param = GL_NEAREST;
        } else if (cfg.cheapMips && param == GL_LINEAR_MIPMAP_LINEAR) {
            param = GL_LINEAR_MIPMAP_NEAREST;
            InterlockedIncrement(&g_mip);
        }
    } else if (pname == GL_TEXTURE_MAG_FILTER && cfg.nearest) {
        param = GL_NEAREST;
    } else if (pname == GL_TEXTURE_MAX_ANISOTROPY_EXT && cfg.disableAniso) {
        param = 1;
        InterlockedIncrement(&g_aniso);
    }
    o_glTexParameteri(target, pname, param);
}

static void APIENTRY Detour_glEnable(GLenum cap)
{
    if (IsBlocked(cap)) {
        // Swallowing glEnable is not enough: some caps (GL_DITHER,
        // GL_MULTISAMPLE) are ON by default, so force them OFF explicitly.
        if (o_glDisable) o_glDisable(cap);
        InterlockedIncrement(&g_stateBlocked);
        return;
    }
    o_glEnable(cap);
}

typedef void (APIENTRY *PFN_glBindTexture)(GLenum, GLuint);
typedef void (APIENTRY *PFN_glDeleteTextures)(GLsizei, const GLuint*);
typedef void (APIENTRY *PFN_glGetTexLevelParameteriv)(GLenum, GLint, GLenum, GLint*);
static PFN_glBindTexture    o_glBindTexture = nullptr;
static PFN_glDeleteTextures o_glDeleteTextures = nullptr;
static volatile LONG g_bindBiasApplied = 0;
static volatile LONG g_bindBaseForced = 0;
static std::mutex g_bindMu;
static std::unordered_set<unsigned long long> g_bindAppliedSet;

static PFN_glGetTexLevelParameteriv ResolveGetTexLevelParamIv()
{
    static PFN_glGetTexLevelParameteriv cached = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (g_gl) cached = (PFN_glGetTexLevelParameteriv)GetProcAddress(g_gl, "glGetTexLevelParameteriv");
        if (!cached && o_wglGetProcAddress)
            cached = (PFN_glGetTexLevelParameteriv)o_wglGetProcAddress("glGetTexLevelParameteriv");
    }
    return cached;
}

// First-bind bias application: textures that never pass through our
// creation hooks (created before hook installation, or sourced via
// EGLImage/gralloc in the AGA translator) still get their tier bias the
// first time they are bound for sampling. Once per texture id (cache is
// cleared per-id by the glDeleteTextures detour for id reuse safety).
static void APIENTRY Detour_glBindTexture(GLenum target, GLuint texture)
{
    o_glBindTexture(target, texture);
    if (!texture || target != GL_TEXTURE_2D) return;
    const unsigned long long key = ((unsigned long long)(unsigned int)target << 32) | (unsigned int)texture;
    {
        std::lock_guard<std::mutex> lk(g_bindMu);
        if (g_bindAppliedSet.find(key) != g_bindAppliedSet.end()) return;
    }
    PFN_glGetTexLevelParameteriv getLvl = ResolveGetTexLevelParamIv();
    if (!getLvl) { InterlockedIncrement(&g_bindQueryFail); return; }
    GLint w = 0, h = 0;
    getLvl(target, 0, GL_TEXTURE_WIDTH, &w);
    getLvl(target, 0, GL_TEXTURE_HEIGHT, &h);
    if (w <= 0 || h <= 0) {
        // Pre-upload bind (no image allocated yet): do NOT cache - the old
        // insert-before-query poisoned every texture whose first bind
        // preceded its upload (field: bindQueryFail == bindApplied, 818/818,
        // yet lobby textures stayed sharp). Retry on the next bind.
        InterlockedIncrement(&g_bindQueryFail);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_bindMu);
        if (!g_bindAppliedSet.insert(key).second) return; // raced by another thread
    }
    InterlockedIncrement(&g_bindBiasApplied);
    ApplyBias(target, (GLsizei)w, (GLsizei)h);
    // Force a coarse base mip level: guarantees a visible reduction even
    // at mild minification, and under FpsBoost's forced LINEAR min-filter
    // (which samples BASE_LEVEL). Probe level existence continuously so
    // the texture stays complete.
    const Config cfg = SnapshotCfg();
    bool isWorld = false, isLarge = false;
    (void)TierBiasFor((GLsizei)w, (GLsizei)h, cfg, &isWorld, &isLarge);
    const int desiredBase = isLarge ? (cfg.biasLarge >= 3.25f ? 4 : 3)
                                    : (isWorld ? (cfg.bias >= 2.5f ? 3 : 2) : 0);
    if (desiredBase > 0 && o_glTexParameteri) {
        int top = 0;
        for (int lvl = 1; lvl <= desiredBase; ++lvl) {
            GLint lw = 0;
            getLvl(target, lvl, GL_TEXTURE_WIDTH, &lw);
            if (lw <= 0) break;
            top = lvl;
        }
        if (top > 0) {
            o_glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, top);
            InterlockedIncrement(&g_bindBaseForced);
        }
    }
}

static void APIENTRY Detour_glDeleteTextures(GLsizei n, const GLuint* textures)
{
    o_glDeleteTextures(n, textures);
    if (!textures || n <= 0) return;
    std::lock_guard<std::mutex> lk(g_bindMu);
    for (GLsizei i = 0; i < n; ++i) {
        g_bindAppliedSet.erase(((unsigned long long)(unsigned int)GL_TEXTURE_2D << 32) | (unsigned int)textures[i]);
        g_bindAppliedSet.erase(((unsigned long long)(unsigned int)GL_TEXTURE_CUBE_MAP << 32) | (unsigned int)textures[i]);
    }
}

static void APIENTRY Detour_glBindSampler(GLuint unit, GLuint sampler)
{
    if (sampler != 0) {
        InterlockedIncrement(&g_samplerBinds);
        const Config cfg = SnapshotCfg();
        if (cfg.samplerBias && o_glSamplerParameterf)
            o_glSamplerParameterf(sampler, GL_TEXTURE_LOD_BIAS, cfg.bias);
    }
    o_glBindSampler(unit, sampler);
}

static void APIENTRY Detour_glSamplerParameterf(GLuint sampler, GLenum pname, GLfloat param)
{
    if (pname == GL_TEXTURE_LOD_BIAS) {
        const Config sc = SnapshotCfg();
        if (sc.samplerBias) {
            param = sc.bias;
            InterlockedIncrement(&g_paramBiasForced);
        }
    } else if (pname == GL_TEXTURE_MAX_ANISOTROPY_EXT && SnapshotCfg().disableAniso) {
        param = 1.0f;
        InterlockedIncrement(&g_aniso);
    }
    o_glSamplerParameterf(sampler, pname, param);
}

static void APIENTRY Detour_glSamplerParameteri(GLuint sampler, GLenum pname, GLint param)
{
    const Config cfg = SnapshotCfg();
    if (pname == GL_TEXTURE_MIN_FILTER && cfg.fpsBoost) {
        param = cfg.nearest ? GL_NEAREST : GL_LINEAR;
        InterlockedIncrement(&g_mip);
    } else if (pname == GL_TEXTURE_MAX_ANISOTROPY_EXT && cfg.disableAniso) {
        param = 1;
        InterlockedIncrement(&g_aniso);
    }
    o_glSamplerParameteri(sampler, pname, param);
}

// ---- FPS Boost detours (Settings toggle; passthrough while Off) ----------
static void APIENTRY Detour_glGenerateMipmap(GLenum target)
{
    if (SnapshotCfg().fpsBoost) { InterlockedIncrement(&g_mipSkipped); return; }
    o_glGenerateMipmap(target);
}

static BOOL WINAPI Detour_wglSwapIntervalEXT(int interval)
{
    if (!o_wglSwapIntervalEXT) return FALSE;
    if (SnapshotCfg().fpsBoost) {
        if (InterlockedExchange(&g_vsyncForcedLogged, 1) == 0)
            Log("fps boost: vsync off (swap interval forced to 0)");
        return o_wglSwapIntervalEXT(0);
    }
    return o_wglSwapIntervalEXT(interval);
}

// ---- MSAA clamp: allocations above the configured cap are clamped ----
// cap 1 = AA off (legacy), 2/4 = x2/x4 anti-aliasing, 0 = legacy unlimited.
static GLsizei ClampSamples(GLsizei samples)
{
    if (samples > 1) {
        InterlockedIncrement(&g_msaaSeen);
        InterlockedIncrement(&g_msaaSeenTotal);
        const int cap = SnapshotCfg().msaaMaxSamples;
        if (cap > 0 && samples > cap) {
            InterlockedIncrement(&g_msaaClamped);
            InterlockedIncrement(&g_msaaClampedTotal);
            return (GLsizei)cap;
        }
    }
    return samples;
}

static void APIENTRY Detour_glRenderbufferStorageMultisample(GLenum target, GLsizei samples,
                                                             GLenum internalformat, GLsizei width, GLsizei height)
{
    o_glRenderbufferStorageMultisample(target, ClampSamples(samples), internalformat, width, height);
}

static void APIENTRY Detour_glRenderbufferStorageMultisampleEXT(GLenum target, GLsizei samples,
                                                                GLenum internalformat, GLsizei width, GLsizei height)
{
    o_glRenderbufferStorageMultisampleEXT(target, ClampSamples(samples), internalformat, width, height);
}

static void APIENTRY Detour_glTexImage2DMultisample(GLenum target, GLsizei samples, GLenum internalformat,
                                                    GLsizei width, GLsizei height, GLboolean fixedsamplelocations)
{
    o_glTexImage2DMultisample(target, ClampSamples(samples), internalformat, width, height, fixedsamplelocations);
}

static void APIENTRY Detour_glTexImage2DMultisampleArray(GLenum target, GLsizei samples, GLenum internalformat,
                                                         GLsizei width, GLsizei height, GLsizei depth, GLboolean fixedsamplelocations)
{
    o_glTexImage2DMultisampleArray(target, ClampSamples(samples), internalformat, width, height, depth, fixedsamplelocations);
}

static void* InstallNamed(const char* name, void* target, void* detour, void** orig)
{
    if (!target || !g_hookCsInit) return nullptr;

    EnterCriticalSection(&g_hookCs);
    for (int i = 0; i < g_recCount; ++i) {
        if (strcmp(g_recs[i].name, name) == 0) {
            if (g_recs[i].target == target) {
                LeaveCriticalSection(&g_hookCs);
                return g_recs[i].detour;
            }
            // Second address for the same entry point (export thunk vs.
            // runtime-resolved dispatch - both reach the same function).
            // Hook it too: the shared detour chains via the PRIMARY
            // trampoline (*orig of the first record), so this hook's own
            // trampoline is stored but intentionally never called.
            void* result2 = nullptr;
            MH_STATUS st2 = MH_CreateHook(target, detour, &g_secondaryOrig[i]);
            if (st2 == MH_OK) {
                st2 = MH_EnableHook(target);
                if (st2 == MH_OK || st2 == MH_ERROR_ENABLED) {
                    result2 = detour;
                    Log("hooked %s (secondary addr) @ %p", name, target);
                } else {
                    Log("MH_EnableHook(%s secondary) failed: %d", name, (int)st2);
                }
            } else {
                Log("MH_CreateHook(%s secondary) failed: %d", name, (int)st2);
            }
            LeaveCriticalSection(&g_hookCs);
            return result2;
        }
    }

    void* result = nullptr;
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_ERROR_ALREADY_CREATED) {
        // Not created by us (ours are caught by the record scan above):
        // *orig was not written by MinHook here, so chaining through it
        // would dereference a stale/null trampoline. Refuse cleanly.
        Log("hook %s: already hooked by another party @ %p; skipping", name, target);
        LeaveCriticalSection(&g_hookCs);
        return nullptr;
    }
    if (st == MH_OK) {
        st = MH_EnableHook(target);
        if (st == MH_OK || st == MH_ERROR_ENABLED) {
            if (g_recCount < MAX_HOOKS) {
                strncpy(g_recs[g_recCount].name, name, sizeof(g_recs[g_recCount].name) - 1);
                g_recs[g_recCount].name[sizeof(g_recs[g_recCount].name) - 1] = 0;
                g_recs[g_recCount].target = target;
                g_recs[g_recCount].detour = detour;
                ++g_recCount;
            }
            result = detour;
            Log("hooked %s @ %p", name, target);
        } else {
            Log("MH_EnableHook(%s) failed: %d", name, (int)st);
        }
    } else {
        Log("MH_CreateHook(%s) failed: %d", name, (int)st);
    }
    LeaveCriticalSection(&g_hookCs);
    return result;
}

static void* InstallByName(const char* name, void* target)
{
    if (!name || !target) return nullptr;
    if (strcmp(name, "glTexImage2D") == 0)
        return InstallNamed(name, target, (void*)&Detour_glTexImage2D, (void**)&o_glTexImage2D);
    if (strcmp(name, "glCompressedTexImage2D") == 0)
        return InstallNamed(name, target, (void*)&Detour_glCompressedTexImage2D, (void**)&o_glCompressedTexImage2D);
    if (strcmp(name, "glTexStorage2D") == 0)
        return InstallNamed(name, target, (void*)&Detour_glTexStorage2D, (void**)&o_glTexStorage2D);
    if (strcmp(name, "glTexParameterf") == 0)
        return InstallNamed(name, target, (void*)&Detour_glTexParameterf, (void**)&o_glTexParameterf);
    if (strcmp(name, "glTexParameteri") == 0)
        return InstallNamed(name, target, (void*)&Detour_glTexParameteri, (void**)&o_glTexParameteri);
    if (strcmp(name, "glEnable") == 0)
        return InstallNamed(name, target, (void*)&Detour_glEnable, (void**)&o_glEnable);
    if (strcmp(name, "glBindSampler") == 0)
        return InstallNamed(name, target, (void*)&Detour_glBindSampler, (void**)&o_glBindSampler);
    if (strcmp(name, "glSamplerParameterf") == 0)
        return InstallNamed(name, target, (void*)&Detour_glSamplerParameterf, (void**)&o_glSamplerParameterf);
    if (strcmp(name, "glSamplerParameteri") == 0)
        return InstallNamed(name, target, (void*)&Detour_glSamplerParameteri, (void**)&o_glSamplerParameteri);
    if (strcmp(name, "glRenderbufferStorageMultisample") == 0)
        return InstallNamed(name, target, (void*)&Detour_glRenderbufferStorageMultisample, (void**)&o_glRenderbufferStorageMultisample);
    if (strcmp(name, "glRenderbufferStorageMultisampleEXT") == 0)
        return InstallNamed(name, target, (void*)&Detour_glRenderbufferStorageMultisampleEXT, (void**)&o_glRenderbufferStorageMultisampleEXT);
    if (strcmp(name, "glTexImage2DMultisample") == 0)
        return InstallNamed(name, target, (void*)&Detour_glTexImage2DMultisample, (void**)&o_glTexImage2DMultisample);
    if (strcmp(name, "glTexImage2DMultisampleArray") == 0)
        return InstallNamed(name, target, (void*)&Detour_glTexImage2DMultisampleArray, (void**)&o_glTexImage2DMultisampleArray);
    if (strcmp(name, "glGenerateMipmap") == 0)
        return InstallNamed(name, target, (void*)&Detour_glGenerateMipmap, (void**)&o_glGenerateMipmap);
    if (strcmp(name, "wglSwapIntervalEXT") == 0)
        return InstallNamed(name, target, (void*)&Detour_wglSwapIntervalEXT, (void**)&o_wglSwapIntervalEXT);
    if (strcmp(name, "glBindTexture") == 0)
        return InstallNamed(name, target, (void*)&Detour_glBindTexture, (void**)&o_glBindTexture);
    if (strcmp(name, "glDeleteTextures") == 0)
        return InstallNamed(name, target, (void*)&Detour_glDeleteTextures, (void**)&o_glDeleteTextures);
    return nullptr;
}

static PROC WINAPI Detour_wglGetProcAddress(LPCSTR name)
{
    PROC p = o_wglGetProcAddress ? o_wglGetProcAddress(name) : nullptr;
    if (!p || p == (PROC)1 || p == (PROC)2 || p == (PROC)3 || p == (PROC)-1)
        return p;
    void* d = InstallByName(name, (void*)p);
    return d ? (PROC)d : p;
}

static DWORD g_lastSwapTick = 0;
static volatile LONG g_maxFrameGapMs = 0;
static volatile LONG g_gapBuckets[7] = {0, 0, 0, 0, 0, 0, 0}; // <=16,33,50,100,250,1000,>1000 ms

// ---- Phase 0 hit verification: center-ROI readback (diagnostic) ----------
// While a 15s measurement runs, a small center ROI (default 160x120 of the
// 800x600 frame) is read with glReadPixels at <=30 Hz into a reused buffer
// and fed to HitVerifyFeedFrame for new saturated-red / bright-white pixel
// counting (damage-number hits). Pixel-pack state is saved and restored so
// the game never observes the sampling. Counters are logged and head/body
// pulses gate the analyzer's VGain suggestion; no frame files are written
// and rendering/input are untouched by the sampling itself. Off unless measuring.
typedef void (APIENTRY *PFN_tx_glGetIntegerv)(GLenum, GLint*);
typedef void (APIENTRY *PFN_tx_glPixelStorei)(GLenum, GLint);
typedef void (APIENTRY *PFN_tx_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void*);
typedef void (APIENTRY *PFN_tx_glReadBuffer)(GLenum);
typedef void (APIENTRY *PFN_tx_glBindBuffer)(GLenum, GLuint);

static PFN_tx_glGetIntegerv tx_glGetIntegerv = nullptr;
static PFN_tx_glPixelStorei  tx_glPixelStorei  = nullptr;
static PFN_tx_glReadPixels   tx_glReadPixels   = nullptr;
static PFN_tx_glReadBuffer   tx_glReadBuffer   = nullptr;
static PFN_tx_glBindBuffer   tx_glBindBuffer   = nullptr; // GL1.5: via wglGetProcAddress
static bool s_rbReady = false;
static bool s_rbFailed = false;
// Intentionally never freed: freeing at detach would race the swap thread
// mid-readback. One bounded buffer (~480KB max) leaks for the process life.
static unsigned char* s_roiBuf = nullptr;
static size_t s_roiBufSize = 0;
static unsigned long long s_roiLastUs = 0;

#ifndef GL_READ_BUFFER
#define GL_READ_BUFFER 0x0C02
#endif
#ifndef GL_PACK_ALIGNMENT
#define GL_PACK_ALIGNMENT 0x0D05
#endif
#ifndef GL_PACK_ROW_LENGTH
#define GL_PACK_ROW_LENGTH 0x0D03
#endif
#ifndef GL_PACK_SKIP_PIXELS
#define GL_PACK_SKIP_PIXELS 0x0D04
#endif
#ifndef GL_PACK_SKIP_ROWS
#define GL_PACK_SKIP_ROWS 0x0D06
#endif
#ifndef GL_PIXEL_PACK_BUFFER
#define GL_PIXEL_PACK_BUFFER 0x88EC
#endif
#ifndef GL_PIXEL_PACK_BUFFER_BINDING
#define GL_PIXEL_PACK_BUFFER_BINDING 0x88ED
#endif

static bool ResolveReadbackFns()
{
    if (s_rbReady || s_rbFailed) return s_rbReady;
    HMODULE glMod = GetModuleHandleW(L"opengl32.dll"); // exports GL1.1 entry points
    if (glMod) {
        tx_glGetIntegerv = (PFN_tx_glGetIntegerv)GetProcAddress(glMod, "glGetIntegerv");
        tx_glPixelStorei  = (PFN_tx_glPixelStorei)GetProcAddress(glMod, "glPixelStorei");
        tx_glReadPixels   = (PFN_tx_glReadPixels)GetProcAddress(glMod, "glReadPixels");
        tx_glReadBuffer   = (PFN_tx_glReadBuffer)GetProcAddress(glMod, "glReadBuffer");
    }
    if (o_wglGetProcAddress) { // saved original: GL1.5+ is not exported by opengl32.dll
        PROC p = o_wglGetProcAddress("glBindBuffer");
        if (p && p != (PROC)1 && p != (PROC)2 && p != (PROC)3 && p != (PROC)-1)
            tx_glBindBuffer = (PFN_tx_glBindBuffer)p;
    }
    if (!tx_glGetIntegerv || !tx_glPixelStorei || !tx_glReadPixels || !tx_glReadBuffer) {
        s_rbFailed = true;
        Log("hitverify: glReadPixels entry points unavailable; ROI sampling disabled");
        return false;
    }
    s_rbReady = true;
    return true;
}

static void HitVerifyCaptureGL()
{
    if (!InterlockedCompareExchange(&g_measuring, 0, 0)) return; // hot path: not measuring
    if (g_openglIsWrapper) return; // never glReadPixels through a wrapper stack (context/pbuffer interference)
    if (!TxUiHitVerifyOn() || s_rbFailed) return;
    if (!ResolveReadbackFns()) return;

    unsigned long long now = TxQpcNowUs();
    if (now - s_roiLastUs < 33000ULL) return; // <= ~30 Hz samples
    s_roiLastUs = now;

    int roiW = 160;
    TxUiHitVerifyParams(&roiW, nullptr);
    if (roiW < 32)  roiW = 32;
    if (roiW > 400) roiW = 400;
    int roiH = roiW * 3 / 4;

    GLint vp[4] = {0, 0, 0, 0};
    tx_glGetIntegerv(GL_VIEWPORT, vp);
    if (vp[2] < 16 || vp[3] < 16) return;
    if (roiW > (int)vp[2]) roiW = (int)vp[2];
    if (roiH > (int)vp[3]) roiH = (int)vp[3];
    const int rx = (int)vp[0] + ((int)vp[2] - roiW) / 2;
    const int ry = (int)vp[1] + ((int)vp[3] - roiH) / 2;

    const size_t need = (size_t)roiW * (size_t)roiH * 4;
    if (s_roiBufSize < need) { // reused across frames; grows at most once
        unsigned char* nb = (unsigned char*)realloc(s_roiBuf, need);
        if (!nb) { s_rbFailed = true; return; }
        s_roiBuf = nb;
        s_roiBufSize = need;
    }

    // Save pack state -> read back buffer -> restore (game must not see us).
    // ALL pack parameters are saved: a game-set PACK_ROW_LENGTH/SKIP would
    // otherwise stride our tightly sized buffer and corrupt the heap.
    GLint packAlign = 4, packRow = 0, packSkipPix = 0, packSkipRows = 0;
    GLint readBuf = (GLint)GL_BACK, pboBind = 0;
    tx_glGetIntegerv(GL_PACK_ALIGNMENT, &packAlign);
    tx_glGetIntegerv(GL_PACK_ROW_LENGTH, &packRow);
    tx_glGetIntegerv(GL_PACK_SKIP_PIXELS, &packSkipPix);
    tx_glGetIntegerv(GL_PACK_SKIP_ROWS, &packSkipRows);
    tx_glGetIntegerv(GL_READ_BUFFER, &readBuf);
    tx_glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pboBind);
    if (pboBind && !tx_glBindBuffer) return; // cannot unbind safely: skip sample
    tx_glPixelStorei(GL_PACK_ALIGNMENT, 1);
    tx_glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    tx_glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    tx_glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    tx_glReadBuffer(GL_BACK);
    if (tx_glBindBuffer) tx_glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    tx_glReadPixels(rx, ry, roiW, roiH, GL_RGBA, GL_UNSIGNED_BYTE, s_roiBuf);
    if (tx_glBindBuffer && pboBind) tx_glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)pboBind);
    tx_glReadBuffer((GLenum)readBuf);
    tx_glPixelStorei(GL_PACK_ALIGNMENT, packAlign);
    tx_glPixelStorei(GL_PACK_ROW_LENGTH, packRow);
    tx_glPixelStorei(GL_PACK_SKIP_PIXELS, packSkipPix);
    tx_glPixelStorei(GL_PACK_SKIP_ROWS, packSkipRows);

    HitVerifyFeedFrame(now, s_roiBuf, roiW, roiH);
}

static BOOL WINAPI Detour_wglSwapBuffers(HDC hdc)
{
    {
        DWORD now = GetTickCount();
        if (g_lastSwapTick) {
            DWORD gap = now - g_lastSwapTick;
            if ((LONG)gap > g_maxFrameGapMs) g_maxFrameGapMs = (LONG)gap;
            int bi = (gap <= 16) ? 0 : (gap <= 33) ? 1 : (gap <= 50) ? 2 :
                     (gap <= 100) ? 3 : (gap <= 250) ? 4 : (gap <= 1000) ? 5 : 6;
            InterlockedIncrement(&g_gapBuckets[bi]);
        }
        g_lastSwapTick = now;
    }
    {
        // Apply default-off caps once PER CONTEXT: a second context would
        // otherwise silently re-enable GL_DITHER/GL_MULTISAMPLE defaults.
        HGLRC ctx = o_wglGetCurrentContext ? o_wglGetCurrentContext() : nullptr;
        bool needInit = false;
        if (ctx && g_hookCsInit) {
            EnterCriticalSection(&g_hookCs);
            bool seen = false;
            for (int i = 0; i < g_initCtxCount; ++i) if (g_initCtxs[i] == ctx) { seen = true; break; }
            if (!seen && g_initCtxCount < 64) { g_initCtxs[g_initCtxCount++] = ctx; needInit = true; }
            LeaveCriticalSection(&g_hookCs);
        } else {
            needInit = (InterlockedExchange(&g_initState, 1) == 0);
        }
        if (needInit && o_glDisable) {
            const Config c = SnapshotCfg();
            if (c.disableFog)       o_glDisable(GL_FOG);
            if (c.disableLighting)  o_glDisable(GL_LIGHTING);
            if (c.disableDither)    o_glDisable(GL_DITHER);
            if (c.disableSmoothing) { o_glDisable(GL_POLYGON_SMOOTH); o_glDisable(GL_LINE_SMOOTH); o_glDisable(GL_POINT_SMOOTH); }
            if (c.disableMultisample) o_glDisable(GL_MULTISAMPLE);
            Log("initial GL state applied ctx=%p", (void*)ctx);
        }
    }
    InterlockedIncrement(&g_swaps);
    HitVerifyCaptureGL(); // Phase 0 diagnostic: no-op unless a drill is running
    return o_wglSwapBuffers(hdc);
}

// ----------------------------- Input hooks ---------------------------------
// Aim input in BlueStacks travels via Raw Input deltas, polled GetCursorPos
// (qwindows.dll) and WM_MOUSEMOVE (WH_GETMESSAGE) depending on mode; all
// three legitimate paths are filtered symmetrically. See header comment.
typedef UINT (WINAPI *PFN_GetRawInputData)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
typedef BOOL (WINAPI *PFN_RegisterRawInputDevices)(PCRAWINPUTDEVICE, UINT, UINT);

static PFN_GetRawInputData         o_GetRawInputData = nullptr;
static PFN_RegisterRawInputDevices o_RegisterRawInputDevices = nullptr;

static volatile LONG g_rawCalls      = 0;
static volatile LONG g_rawMouse      = 0;
static volatile LONG g_rawFiltered   = 0;
static volatile LONG g_rawClamped    = 0;
static volatile LONG g_rawZeroed     = 0;
static volatile LONG g_rawAbsSumX    = 0;
static volatile LONG g_rawAbsSumY    = 0;
static volatile LONG g_rawMaxAbs     = 0;
static volatile LONG g_rawRegistered = 0;
static volatile LONG g_keyDowns      = 0;
static volatile LONG g_wmInput       = 0;

static InputFilterState g_ifState;
static CRITICAL_SECTION g_ifCs;
static bool g_ifCsInit = false;
static DWORD g_lastRawTick = 0;
static bool g_rawDevLogged = false;

// Low-latency mode: raise the calling (host input-processing) thread once.
static void MaybeBoostInputThread()
{
    if (!SnapshotCfg().inLowLatency) return;
    thread_local bool boosted = false;
    if (boosted) return;
    boosted = true;
    if (SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL))
        Log("input thread boosted (AboveNormal) tid=%lu", (unsigned long)GetCurrentThreadId());
}

static UINT WINAPI Detour_GetRawInputData(HRAWINPUT hRawInput, UINT uiCommand,
                                          LPVOID pData, PUINT pcbSize, UINT cbSizeHeader)
{
    MaybeBoostInputThread();
    UINT r = o_GetRawInputData(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader);
    InterlockedIncrement(&g_rawCalls);

    if (r == (UINT)-1 || !pData || uiCommand != RID_INPUT)
        return r;
    if (r < sizeof(RAWINPUTHEADER))
        return r; // never read past the caller's returned byte count

    RAWINPUT* ri = (RAWINPUT*)pData;
    if (ri->header.dwType != RIM_TYPEMOUSE)
        return r;

    InterlockedIncrement(&g_rawMouse);
    RAWMOUSE* m = &ri->data.mouse;

    if (r < sizeof(RAWINPUT))
        return r; // mouse payload not fully present in the returned bytes
    // Absolute coordinates are positions, not deltas: never touch them.
    // (Windows: MOUSE_MOVE_RELATIVE == 0, MOUSE_MOVE_ABSOLUTE == 0x0001)
    if (m->usFlags & MOUSE_MOVE_ABSOLUTE)
        return r;

    long dx = m->lLastX;
    long dy = m->lLastY;

    FlickFeed(TxQpcNowUs(), dx, dy, (m->usButtonFlags & 0x0002) != 0, 0);

    // Phase 0: fire button (left) edges feed the shot counter while measuring.
    if (m->usButtonFlags & 0x0001) HitVerifyFeedShot(TxQpcNowUs(), true);  // BUTTON1_DOWN
    if (m->usButtonFlags & 0x0004) HitVerifyFeedShot(TxQpcNowUs(), false); // BUTTON1_UP

    const long ax = (dx < 0) ? -dx : dx;
    const long ay = (dy < 0) ? -dy : dy;
    InterlockedExchangeAdd(&g_rawAbsSumX, ax);
    InterlockedExchangeAdd(&g_rawAbsSumY, ay);
    if (ax > g_rawMaxAbs) InterlockedExchange(&g_rawMaxAbs, ax);
    if (ay > g_rawMaxAbs) InterlockedExchange(&g_rawMaxAbs, ay);

    const Config sc = SnapshotCfg();
    InputFilterCfg cfg;
    cfg.enabled    = sc.inEnabled;
    cfg.deadzone   = sc.inDeadzone;
    cfg.smooth     = sc.inLowLatency ? 0.0f : sc.inSmooth;
    cfg.spikeClamp = sc.inSpikeClamp;
    cfg.gainX      = sc.inHGain;
    cfg.gainY      = sc.inVGain;

    bool clamped = false, zeroed = false, changed = false;
    if (g_ifCsInit) EnterCriticalSection(&g_ifCs);
    {
        DWORD nowTick = GetTickCount();
        unsigned long dtMs = g_lastRawTick ? (nowTick - g_lastRawTick) : 0;
        g_lastRawTick = nowTick;
        changed = FilterDelta(cfg, g_ifState, dx, dy, &clamped, &zeroed, dtMs);
    }
    if (g_ifCsInit) LeaveCriticalSection(&g_ifCs);
    if (changed) {
        InterlockedIncrement(&g_rawFiltered);
        if (clamped) InterlockedIncrement(&g_rawClamped);
        if (zeroed)  InterlockedIncrement(&g_rawZeroed);
        m->lLastX = (LONG)dx;
        m->lLastY = (LONG)dy;
    }
    return r;
}

static BOOL WINAPI Detour_RegisterRawInputDevices(PCRAWINPUTDEVICE pRawInputDevices,
                                                  UINT uiNumDevices, UINT cbSize)
{
    if (!g_rawDevLogged && pRawInputDevices && uiNumDevices) {
        g_rawDevLogged = true;
        // Bound the log scan by the caller's declared element size.
        UINT maxDev = cbSize >= sizeof(RAWINPUTDEVICE) ? cbSize / (UINT)sizeof(RAWINPUTDEVICE) : 0;
        if (uiNumDevices > maxDev) uiNumDevices = maxDev;
        for (UINT i = 0; i < uiNumDevices; ++i) {
            Log("rawinput device[%u]: usagePage=0x%04X usage=0x%04X flags=0x%08X target=%p",
                i,
                (unsigned)pRawInputDevices[i].usUsagePage,
                (unsigned)pRawInputDevices[i].usUsage,
                (unsigned)pRawInputDevices[i].dwFlags,
                (void*)pRawInputDevices[i].hwndTarget);
        }
    }
    InterlockedIncrement(&g_rawRegistered);
    return o_RegisterRawInputDevices(pRawInputDevices, uiNumDevices, cbSize);
}

// --------------------- diagnostic: hook type + cursor ----------------------
typedef HHOOK (WINAPI *PFN_SetWindowsHookExW)(int, HOOKPROC, HINSTANCE, DWORD);
static PFN_SetWindowsHookExW o_SetWindowsHookExW = nullptr;

typedef BOOL (WINAPI *PFN_SetCursorPos)(int, int);
static PFN_SetCursorPos o_SetCursorPos = nullptr;
typedef BOOL (WINAPI *PFN_GetCursorPos)(LPPOINT);
static PFN_GetCursorPos o_GetCursorPos = nullptr;

static volatile LONG g_hookExCalls   = 0;
static volatile LONG g_setCursorCalls= 0;
static volatile LONG g_getCursorCalls= 0;
static volatile LONG g_cursorFiltered= 0;
static volatile LONG g_cursorSnapped = 0;
static volatile LONG g_wmFiltered    = 0;
static volatile LONG g_wmSnapped     = 0;
static volatile LONG g_subFiltered   = 0;
static volatile LONG g_subSnapped    = 0;

// GUI diagnostics bridge (hotkey attempt logging + input-path activity).
void TxGuiLog(const char* msg) { Log("%s", msg); }
void TxGuiInputCounters(unsigned long& cursorPolls, unsigned long& cursorWarps)
{
    cursorPolls = (unsigned long)g_getCursorCalls;
    cursorWarps = (unsigned long)g_setCursorCalls;
}
LONG TxGuiSwapsCount() { return g_swaps; }

// ---- guest foreground-package tracker (BlueStacks Player.log) --------------
// BlueStacks logs `hcallOnActivityDisplayedClbk : package = <pkg>` every
// time an Android app becomes the displayed guest app (Nova launcher at
// boot, com.dts.freefireth when Free Fire runs, launcher again on exit).
// We tail that log incrementally and track the last displayed package;
// the GUI hotkey gate (gui.cpp CaptureForegroundSnapshot) opens the GUI
// only while Free Fire is displayed (plus toggle-off on its own window).
static CRITICAL_SECTION g_guestPkgCs;
static bool g_guestPkgCsInit = false;
static std::string g_guestPackage; // last displayed package ("" = unknown)
static unsigned long long g_playerLogOffset = 0;
static std::string g_playerLogPartial;
static wchar_t g_playerLogPathW[MAX_PATH * 2] = {0};

static void GuestPkgSet(const std::string& pkg)
{
    bool changed = false;
    EnterCriticalSection(&g_guestPkgCs);
    if (g_guestPackage != pkg) { g_guestPackage = pkg; changed = true; }
    LeaveCriticalSection(&g_guestPkgCs);
    if (changed)
        Log("guest package -> %s (freefire=%d)", pkg.c_str(), (int)(pkg == "com.dts.freefireth"));
}

bool TxIsFreeFireForeground()
{
    if (!g_guestPkgCsInit) return false;
    EnterCriticalSection(&g_guestPkgCs);
    bool ff = (g_guestPackage == "com.dts.freefireth");
    LeaveCriticalSection(&g_guestPkgCs);
    return ff;
}

static void GuestTrackerScanLine(const char* line, size_t len)
{
    std::string s(line, len);
    const char* markers[] = {"hcallOnActivityDisplayedClbk", "hcallSetAppConfigDbParamsClbk"};
    for (const char* m : markers) {
        size_t p = s.find(m);
        if (p == std::string::npos) continue;
        size_t q = s.find("package", p);
        if (q == std::string::npos) continue;
        q = s.find_first_of("=:", q);
        if (q == std::string::npos) continue;
        ++q;
        while (q < s.size() && s[q] == ' ') ++q;
        size_t e = q;
        while (e < s.size()) {
            char c = s[e];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_') ++e;
            else break;
        }
        if (e > q) GuestPkgSet(s.substr(q, e - q));
        break;
    }
}

static unsigned long long GuestTrackerReadRange(HANDLE h, unsigned long long start, unsigned long long end)
{
    if (end <= start) return 0;
    LARGE_INTEGER off;
    off.QuadPart = (long long)start;
    if (!SetFilePointerEx(h, off, nullptr, FILE_BEGIN)) return 0;
    std::string buf;
    buf.resize((size_t)(end - start));
    DWORD rd = 0;
    if (!ReadFile(h, &buf[0], (DWORD)(end - start), &rd, nullptr)) return 0;
    buf.resize(rd);
    std::string all = g_playerLogPartial + buf;
    size_t pos = 0;
    for (;;) {
        size_t nl = all.find('\n', pos);
        if (nl == std::string::npos) break;
        GuestTrackerScanLine(all.data() + pos, nl - pos);
        pos = nl + 1;
    }
    g_playerLogPartial = (pos <= all.size()) ? all.substr(pos) : std::string();
    if (g_playerLogPartial.size() > 262144)
        g_playerLogPartial.erase(0, g_playerLogPartial.size() - 131072);
    return rd; // caller advances its offset by exactly what was consumed
}

static bool GetProgramDataDirW(wchar_t* out, size_t outChars)
{
    // SHGetFolderPathW(CSIDL_COMMON_APPDATA) resolved dynamically: declared
    // in both MinGW header sets (SHGetKnownFolderPath is not on i686, and a
    // hand-typed FOLDERID GUID constant proved error-prone - field failure
    // 2026-12-11: wrong GUID bytes silently disabled the guest tracker).
    // Callers pass >= MAX_PATH buffers as this API requires.
    HMODULE sh32 = GetModuleHandleW(L"shell32.dll");
    if (!sh32) sh32 = LoadLibraryW(L"shell32.dll");
    if (sh32) {
        typedef HRESULT (WINAPI *PFN_SHGetFolderPathW)(HWND, int, HANDLE, DWORD, LPWSTR);
        PFN_SHGetFolderPathW pfn = (PFN_SHGetFolderPathW)GetProcAddress(sh32, "SHGetFolderPathW");
        if (pfn && SUCCEEDED(pfn(nullptr, 0x0023 /*CSIDL_COMMON_APPDATA*/, nullptr, 0, out)) &&
            out[0] && wcslen(out) < outChars)
            return true;
    }
    DWORD n = GetEnvironmentVariableW(L"ProgramData", out, (DWORD)outChars);
    return n > 0 && n < outChars;
}

static void GuestTrackerResolvePath()
{
    wchar_t exePath[MAX_PATH * 2] = {0};
    if (!GetModuleFileNameW(nullptr, exePath, MAX_PATH * 2)) return;
    wchar_t* slash = wcsrchr(exePath, L'\\');
    if (!slash) return;
    *slash = 0;
    wchar_t* dirName = slash;
    while (dirName > exePath && *(dirName - 1) != L'\\') --dirName;
    wchar_t pd[MAX_PATH * 2] = {};
    if (!GetProgramDataDirW(pd, _countof(pd))) return;
    swprintf_s(g_playerLogPathW, L"%s\\%s\\Logs\\Player.log", pd, dirName);
}

static void PollGuestPackageLog(bool seed = false)
{
    if (!g_guestPkgCsInit) return;
    if (!g_playerLogPathW[0]) GuestTrackerResolvePath();
    if (!g_playerLogPathW[0]) return;
    HANDLE h = CreateFileW(g_playerLogPathW, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(h, &sz)) { CloseHandle(h); return; }
    unsigned long long fileSize = (unsigned long long)sz.QuadPart;
    if (seed || fileSize < g_playerLogOffset) {
        if (fileSize < g_playerLogOffset) g_playerLogPartial.clear();
        unsigned long long start = fileSize > 524288ULL ? fileSize - 524288ULL : 0;
        unsigned long long consumed = GuestTrackerReadRange(h, start, fileSize);
        g_playerLogOffset = start + consumed; // short read: never skip unread bytes
    } else if (fileSize > g_playerLogOffset) {
        unsigned long long end = g_playerLogOffset + 262144ULL;
        if (end > fileSize) end = fileSize;
        g_playerLogOffset += GuestTrackerReadRange(h, g_playerLogOffset, end);
    }
    CloseHandle(h);
}

// Resolve the BlueStacks instance CONF beside ProgramData's Logs directory.
// This is deliberately separate from Windows adapter DNS; only bst.dns_server
// in the emulator instance file is edited.
static bool ResolveEmulatorConfPath(wchar_t* out, size_t outChars)
{
    if (!g_playerLogPathW[0] || !out || outChars < 8) return false;
    wchar_t root[MAX_PATH * 2] = {};
    wcscpy_s(root, _countof(root), g_playerLogPathW);
    wchar_t* slash = wcsrchr(root, L'\\'); // Player.log -> Logs
    if (!slash) return false;
    *slash = 0;
    slash = wcsrchr(root, L'\\');          // Logs -> instance directory
    if (!slash) return false;
    *slash = 0;
    wchar_t pattern[MAX_PATH * 2] = {};
    if (swprintf_s(pattern, L"%s\\*.CONF", root) < 0) return false;
    WIN32_FIND_DATAW fd = {};
    HANDLE find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return false;
    wchar_t cands[8][MAX_PATH * 2] = {};
    int candCount = 0;
    do {
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (candCount < 8 && swprintf_s(cands[candCount], L"%s\\%s", root, fd.cFileName) >= 0) ++candCount;
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    if (!candCount) return false;
    // Prefer the CONF that actually carries bst.dns_server: enumeration
    // order is arbitrary and unrelated *.CONF files may coexist.
    int chosen = 0;
    for (int i = 0; i < candCount; ++i) {
        HANDLE h = CreateFileW(cands[i], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER sz = {};
        bool has = false;
        if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart <= 1024 * 1024) {
            std::string data((size_t)sz.QuadPart, '\0');
            DWORD rd = 0;
            if (ReadFile(h, &data[0], (DWORD)data.size(), &rd, nullptr) && rd == data.size())
                has = data.find("bst.dns_server") != std::string::npos;
        }
        CloseHandle(h);
        if (has) { chosen = i; break; }
    }
    wcscpy_s(out, outChars, cands[chosen]);
    return true;
}

static bool ReadEmulatorConf(std::string& data, wchar_t* pathOut, size_t pathChars)
{
    if (!ResolveEmulatorConfPath(pathOut, pathChars) || PathIsReparsePointW(pathOut)) return false;
    HANDLE h = CreateFileW(pathOut, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || size.QuadPart > 1024 * 1024) {
        CloseHandle(h); return false;
    }
    data.assign((size_t)size.QuadPart, '\0');
    DWORD read = 0;
    bool ok = data.empty() || (ReadFile(h, &data[0], (DWORD)data.size(), &read, nullptr) && read == data.size());
    CloseHandle(h);
    if (!ok) { data.clear(); return false; }
    return true;
}

static std::string ReadDnsServerFromConf(const std::string& data)
{
    const char* key = "bst.dns_server";
    size_t pos = 0;
    while (pos < data.size()) {
        size_t end = data.find_first_of("\r\n", pos);
        if (end == std::string::npos) end = data.size();
        size_t p = pos;
        while (p < end && (data[p] == ' ' || data[p] == '\t')) ++p;
        const size_t klen = strlen(key);
        if (end - p > klen && data.compare(p, klen, key) == 0) {
            size_t q = p + klen;
            while (q < end && (data[q] == ' ' || data[q] == '\t')) ++q;
            if (q < end && data[q] == '=') {
                ++q;
                while (q < end && (data[q] == ' ' || data[q] == '\t')) ++q;
                if (q < end && data[q] == '\"') {
                    size_t e = data.find('\"', q + 1);
                    if (e != std::string::npos && e < end) return data.substr(q + 1, e - q - 1);
                }
            }
        }
        pos = end + 1;
    }
    return std::string();
}

static bool IsIpv6Literal(const char* ip)
{
    if (!ip || !*ip) return false;
    unsigned char buf[16] = {};
    return inet_pton(AF_INET6, ip, buf) == 1;
}

static bool IsValidIpLiteral(const char* ip)
{
    if (!ip || !*ip) return false;
    unsigned char buf[16] = {};
    return inet_pton(AF_INET, ip, buf) == 1 || IsIpv6Literal(ip);
}

static bool WriteEmulatorDnsServer(const char* ip)
{
    if (!IsValidIpLiteral(ip)) return false;
    wchar_t path[MAX_PATH * 2] = {};
    std::string data;
    if (!ReadEmulatorConf(data, path, _countof(path))) {
        Log("dns: cannot read emulator CONF or path is a reparse point");
        return false;
    }
    const std::string existingDns = ReadDnsServerFromConf(data);
    if (existingDns == ip) {
        Log("dns: emulator resolver already %s; no CONF rewrite needed", ip);
        return true;
    }
    const char* key = "bst.dns_server";
    bool replaced = false;
    size_t pos = 0;
    while (pos < data.size()) {
        size_t end = data.find_first_of("\r\n", pos);
        if (end == std::string::npos) end = data.size();
        size_t p = pos;
        while (p < end && (data[p] == ' ' || data[p] == '\t')) ++p;
        size_t klen = strlen(key);
        if (end - p > klen && data.compare(p, klen, key) == 0) {
            size_t q = p + klen;
            while (q < end && (data[q] == ' ' || data[q] == '\t')) ++q;
            if (q < end && data[q] == '=') {
                data.replace(p, end - p, std::string(key) + "=\"" + ip + "\""); // keeps leading indent
                replaced = true;
                break;
            }
        }
        pos = end + 1;
    }
    if (!replaced) {
        if (!data.empty() && data.back() != '\n') data += "\r\n";
        data += std::string(key) + "=\"" + ip + "\"\r\n";
    }

    // Preserve the original once, then atomically replace via a unique sibling.
    std::wstring backup(path);
    backup += L".ryvo-dns.bak";
    if (GetFileAttributesW(backup.c_str()) == INVALID_FILE_ATTRIBUTES && !CopyFileW(path, backup.c_str(), TRUE)) {
        Log("dns: failed to create emulator CONF backup (%lu)", GetLastError());
        return false;
    }
    wchar_t temp[MAX_PATH * 2] = {};
    if (swprintf_s(temp, L"%s.ryvo-%lu-%lu.tmp", path,
                   (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount()) < 0) return false;
    HANDLE h = CreateFileW(temp, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) { Log("dns: temp CONF create failed (%lu)", GetLastError()); return false; }
    DWORD written = 0;
    bool ok = WriteFile(h, data.data(), (DWORD)data.size(), &written, nullptr) && written == data.size() && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok || !ReplaceFileW(path, temp, nullptr, REPLACEFILE_WRITE_THROUGH, nullptr, nullptr)) {
        DWORD e = GetLastError();
        DeleteFileW(temp);
        Log("dns: emulator CONF replacement failed (%lu)", e);
        return false;
    }
    return true;
}

static bool ProbeDnsResolver(const char* ip, double& medianMs)
{
    if (!ip || inet_addr(ip) == INADDR_NONE) return false;
    g_inDnsProbe = true; // own probes: no net-hook counting / TCP_NODELAY attempts
    WSADATA wd = {};
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) { g_inDnsProbe = false; return false; }
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) { g_inDnsProbe = false; WSACleanup(); return false; }
    DWORD timeout = 450;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));
    sockaddr_in peer = {};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(53);
    peer.sin_addr.s_addr = inet_addr(ip);
    bool connected = connect(s, (sockaddr*)&peer, sizeof(peer)) == 0;
    double times[3] = {};
    int valid = 0;
    static volatile LONG dnsId = 0;
    for (int attempt = 0; connected && attempt < 3; ++attempt) {
        unsigned char q[64] = {};
        unsigned short id = (unsigned short)(InterlockedIncrement(&dnsId) ^ GetTickCount() ^ GetCurrentProcessId());
        q[0] = (unsigned char)(id >> 8); q[1] = (unsigned char)id;
        q[2] = 0x01; q[5] = 0x01; // recursion desired, one question
        int n = 12;
        const char* labels[] = {"example", "com"};
        for (const char* label : labels) {
            size_t len = strlen(label); q[n++] = (unsigned char)len;
            memcpy(q + n, label, len); n += (int)len;
        }
        q[n++] = 0; q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1; // A / IN
        LARGE_INTEGER a = {}, b = {}, freq = {};
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&a);
        int sent = send(s, (const char*)q, n, 0);
        unsigned char r[512] = {};
        int got = sent == n ? recv(s, (char*)r, sizeof(r), 0) : SOCKET_ERROR;
        QueryPerformanceCounter(&b);
        if (got >= 12 && r[0] == q[0] && r[1] == q[1] && (r[2] & 0x80) && (r[3] & 0x0f) == 0) {
            times[valid++] = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)freq.QuadPart;
        }
    }
    closesocket(s);
    WSACleanup();
    g_inDnsProbe = false;
    if (valid < 2) return false;
    if (times[0] > times[1]) { double t = times[0]; times[0] = times[1]; times[1] = t; }
    if (valid == 3 && times[1] > times[2]) { double t = times[1]; times[1] = times[2]; times[2] = t; }
    if (valid == 3 && times[0] > times[1]) { double t = times[0]; times[0] = times[1]; times[1] = t; }
    medianMs = (valid == 2) ? (times[0] + times[1]) * 0.5 : times[valid / 2];
    return true;
}

// DNS policy (rewritten after field failures: forced 1.1.1.1, dead-resolver
// lock-in, IPv6 resolver clobbered by IPv4 publics):
//   1. A WORKING current CONF resolver always wins and is never overwritten
//      (IPv6 literals are kept outright - never probed, never replaced).
//   2. The saved resolver is re-validated every launch; it is only written
//      when the current one is missing/dead AND the saved one answers now.
//   3. Public resolvers are probed only when both are dead; only a measured
//      answering resolver is ever persisted/written. If nothing answers we
//      leave the CONF untouched (BlueStacks' dns_server2=10.0.2.3 NAT
//      fallback still applies) and retry on a later launch - there is NO
//      unmeasured permanent fallback anymore.
static bool ApplyOrMeasureBestDns()
{
    if (!SnapshotCfg().netEnabled) return false;

    auto saveBest = [&](const std::string& ip, double ms) {
        wchar_t wbest[64] = {};
        MultiByteToWideChar(CP_ACP, 0, ip.c_str(), -1, wbest, (int)_countof(wbest));
        CfgLock(); g_cfg.bestDns = ip; g_cfg.bestDnsMs = ms; CfgUnlock();
        IniWriteStringW(L"network", L"BestDns", wbest);
        IniWriteDoubleW(L"network", L"BestDnsMs", ms);
    };

    wchar_t confPath[MAX_PATH * 2] = {};
    std::string conf;
    const bool confRead = ReadEmulatorConf(conf, confPath, _countof(confPath));
    const std::string current = confRead ? ReadDnsServerFromConf(conf) : std::string();
    std::string saved;
    { CfgLock(); saved = g_cfg.bestDns; CfgUnlock(); }

    // 1) Working current resolver wins outright.
    if (!current.empty()) {
        if (IsIpv6Literal(current.c_str())) {
            Log("dns: keeping IPv6 emulator resolver %s (never overwritten by IPv4)", current.c_str());
            if (saved != current) saveBest(current, -1.0);
            return true;
        }
        double ms = 0.0;
        if (ProbeDnsResolver(current.c_str(), ms)) {
            Log("dns: keeping working emulator resolver %s (%.2fms)", current.c_str(), ms);
            if (saved != current) saveBest(current, ms);
            return true;
        }
        Log("dns: emulator resolver %s did not answer; looking for a working replacement", current.c_str());
    } else if (!confRead) {
        Log("dns: emulator CONF not readable; validating saved/public resolvers, will retry applying later");
    }

    // 2) Saved resolver, only if it answers NOW (or is an IPv6 literal).
    if (!saved.empty() && saved != current) {
        if (IsIpv6Literal(saved.c_str())) {
            bool applied = WriteEmulatorDnsServer(saved.c_str());
            Log("dns: applying saved IPv6 resolver %s applied=%d", saved.c_str(), (int)applied);
            return applied;
        }
        double ms = 0.0;
        if (ProbeDnsResolver(saved.c_str(), ms)) {
            saveBest(saved, ms);
            bool applied = WriteEmulatorDnsServer(saved.c_str());
            Log("dns: applying validated saved resolver %s (%.2fms) applied=%d", saved.c_str(), ms, (int)applied);
            return applied;
        }
        Log("dns: saved resolver %s no longer answers; probing alternatives", saved.c_str());
    }

    // 3) Publics: persist/write ONLY a measured-working resolver.
    const char* publics[] = {"1.1.1.1", "8.8.8.8", "9.9.9.9"};
    std::string best;
    double bestMs = 1e9;
    for (const char* ip : publics) {
        if (ip == saved || ip == current) continue; // already probed above (dead)
        double ms = 0.0;
        if (ProbeDnsResolver(ip, ms)) {
            Log("dns probe: resolver=%s medianMs=%.2f", ip, ms);
            if (ms < bestMs) { bestMs = ms; best = ip; }
        } else {
            Log("dns probe: resolver=%s no valid response", ip);
        }
    }
    if (best.empty()) {
        Log("dns: no resolver answered; leaving emulator CONF unchanged (dns_server2 fallback intact)");
        return false;
    }
    saveBest(best, bestMs);
    bool applied = WriteEmulatorDnsServer(best.c_str());
    Log("dns: selected working resolver %s (%.2fms) saved=1 emulatorConfigApplied=%d", best.c_str(), bestMs, (int)applied);
    return applied;
}

static void ProcessDnsApplyRequest()
{
    if (InterlockedCompareExchange(&g_dnsApplyRequested, 1, 1) != 1) return;
    if (g_dnsRetryTick && (LONG)(GetTickCount() - g_dnsRetryTick) < 0) return; // backoff window
    InterlockedExchange(&g_dnsApplyRequested, 0);
    if (!SnapshotCfg().netEnabled) { g_dnsRetries = 0; g_dnsRetryTick = 0; return; }
    if (ApplyOrMeasureBestDns()) {
        g_dnsRetries = 0;
        g_dnsRetryTick = 0;
    } else if (g_dnsRetries < 4) {
        // e.g. emulator CONF still locked at startup: retry a few times
        // instead of silently dropping the request.
        ++g_dnsRetries;
        g_dnsRetryTick = GetTickCount() + 15000;
        InterlockedExchange(&g_dnsApplyRequested, 1);
        Log("dns: apply failed; will retry (attempt %ld)", (long)g_dnsRetries);
    }
}

static void GuestTrackerInit()
{
    InitializeCriticalSection(&g_guestPkgCs);
    g_guestPkgCsInit = true;
    GuestTrackerResolvePath();
    PollGuestPackageLog(true); // seed current state from existing log tail
    EnterCriticalSection(&g_guestPkgCs);
    std::string cur = g_guestPackage;
    LeaveCriticalSection(&g_guestPkgCs);
    Log("guest tracker ready: initial package=%s freefire=%d",
        cur.empty() ? "(unknown)" : cur.c_str(), (int)(cur == "com.dts.freefireth"));
}
volatile LONG g_lastWarpTick = 0;
unsigned long TxLastWarpTick() { return (unsigned long)g_lastWarpTick; }
unsigned long TxLastRawTick() { return (unsigned long)g_lastRawTick; }

// --- position filters (polled absolute positions) ---
static PosFilterState  g_cursorPosState;
static PosFilterState  g_wmPosState;
static long g_lastPollX = 0, g_lastPollY = 0;
static bool g_lastPollInit = false;
static CRITICAL_SECTION g_cursorPosCs;
static CRITICAL_SECTION g_wmPosCs;
static CRITICAL_SECTION g_subCs; // guards g_sub[] (Worker appends, window threads read)
static bool g_subCsInit = false;
static bool g_posCsInit = false;

static InputFilterCfg MakeInputCfg()
{
    const Config sc = SnapshotCfg();
    InputFilterCfg c;
    c.enabled    = sc.inEnabled;
    c.deadzone   = sc.inDeadzone;
    c.smooth     = sc.inLowLatency ? 0.0f : sc.inSmooth;
    c.spikeClamp = sc.inSpikeClamp;
    c.gainX      = sc.inHGain;
    c.gainY      = sc.inVGain;
    return c;
}

// qwindows.dll range cache (Qt platform plugin = GetCursorPos poller).
// Only its calls are filtered; other callers in the process stay untouched.
static unsigned long long g_qwinBase = 0;
static unsigned long long g_qwinEnd  = 0;
static volatile LONG g_qwinResolved = 0;

static bool CallerIsQWindows(void* ret)
{
    if (!ret) return false;
    if (!g_qwinResolved) {
        HMODULE h = GetModuleHandleA("qwindows.dll");
        if (!h) return false;
        BYTE* baseB = (BYTE*)h;
        unsigned long long base = (unsigned long long)baseB;
        unsigned long long end = 0;
        // module is already loaded by the Windows loader: headers are valid
        IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)baseB;
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(baseB + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE)
                end = base + nt->OptionalHeader.SizeOfImage;
        }
        if (end > base) {
            g_qwinBase = base;
            g_qwinEnd = end;
            InterlockedExchange(&g_qwinResolved, 1);
            Log("qwindows.dll range: base=0x%llX end=0x%llX", base, end);
        } else {
            return false;
        }
    }
    unsigned long long r = (unsigned long long)ret;
    return r >= g_qwinBase && r < g_qwinEnd;
}

// --- WH_GETMESSAGE wrapping (observation only; filtering is in subclass) ---
static HOOKPROC o_origGetMsg = nullptr;

static LRESULT CALLBACK WrappedGetMsgProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    // Observation only. Coordinate filtering happens exactly ONCE, in the
    // per-window subclass proc: filtering here as well applied the EMA /
    // deadzone twice to the same queued message. Kept installed because
    // replacing the host's hook chain entry is what lets the subclass
    // path coexist with the host's own WH_GETMESSAGE consumer.
    (void)nCode; (void)wParam;
    return o_origGetMsg ? o_origGetMsg(nCode, wParam, lParam) : 0;
}

static HHOOK WINAPI Detour_SetWindowsHookExW(int idHook, HOOKPROC lpfn, HINSTANCE hMod, DWORD dwThreadId)
{
    InterlockedIncrement(&g_hookExCalls); // counted only; per-install logging removed (production hygiene)

    // Only wrap current-thread installs: never substitute into a global
    // (dwThreadId==0) or other-thread hook, where lpfn/hMod mismatch
    // semantics are undefined and the proc would run in other processes.
    if (idHook == WH_GETMESSAGE && lpfn && !o_origGetMsg && dwThreadId == GetCurrentThreadId()) {
        o_origGetMsg = lpfn;
        lpfn = &WrappedGetMsgProc;
        Log("WH_GETMESSAGE hook wrapped (diagnostic); original=%p", (void*)o_origGetMsg);
    }
    return o_SetWindowsHookExW(idHook, lpfn, hMod, dwThreadId);
}

static BOOL WINAPI Detour_SetCursorPos(int x, int y)
{
    InterlockedIncrement(&g_setCursorCalls);
    g_lastWarpTick = (LONG)GetTickCount(); // pointer-lock activity (aiming in game)
    // Pointer-lock warps land here: resync the position filter to the warp
    // target so the next poll measures movement from the new origin.
    const Config sc = SnapshotCfg();
    if (sc.inEnabled && sc.inCursorFilter && g_posCsInit) {
        EnterCriticalSection(&g_cursorPosCs);
        g_cursorPosState.lastRawX = x;
        g_cursorPosState.lastRawY = y;
        g_cursorPosState.lastRepX = x;
        g_cursorPosState.lastRepY = y;
        g_cursorPosState.init = true;
        g_cursorPosState.lastTickMs = GetTickCount();
        g_cursorPosState.ema.fx = 0.0f;
        g_cursorPosState.ema.fy = 0.0f;
        LeaveCriticalSection(&g_cursorPosCs);
    }
    return o_SetCursorPos(x, y);
}

static BOOL WINAPI Detour_GetCursorPos(LPPOINT pt)
{
    MaybeBoostInputThread();
    InterlockedIncrement(&g_getCursorCalls);
    BOOL r = o_GetCursorPos(pt);
    if (r && pt && g_posCsInit) {
        // Only the Qt platform plugin polls the cursor for aim tracking.
        // Measurement feeds run regardless of the filter toggles (they are
        // observations of the hand, not of the filter); filtering itself is
        // a pass-through inside FilterPosition when disabled.
        if (CallerIsQWindows(__builtin_return_address(0))) {
            const Config sc = SnapshotCfg();
            long fx = pt->x, fy = pt->y;
            int fr = PF_PASS;
            long feedDx = 0, feedDy = 0;
            bool feedInit = false;
            EnterCriticalSection(&g_cursorPosCs);
            if (g_lastPollInit) {
                feedDx = (long)pt->x - g_lastPollX;
                feedDy = (long)pt->y - g_lastPollY;
                feedInit = true;
            }
            g_lastPollX = pt->x; g_lastPollY = pt->y; g_lastPollInit = true;
            if (sc.inCursorFilter)
                fr = FilterPosition(MakeInputCfg(), g_cursorPosState, (long)pt->x, (long)pt->y,
                                    fx, fy, GetTickCount(),
                                    sc.inCursorSnap, sc.inCursorResyncMs);
            LeaveCriticalSection(&g_cursorPosCs);
            if (feedInit)
                FlickFeed(TxQpcNowUs(), feedDx, feedDy,
                          (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0, 1);
            // Phase 0: fire-button state seen while polling the cursor.
            HitVerifyFeedShot(TxQpcNowUs(), (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
            if (fr == PF_FILTERED) {
                InterlockedIncrement(&g_cursorFiltered);
                pt->x = fx;
                pt->y = fy;
            } else if (fr == PF_SNAPPED) {
                InterlockedIncrement(&g_cursorSnapped);
            }
        }
    }
    return r;
}

// --------------------- diagnostic: window proc subclass --------------------
// Per-window position state (the old shared globals jumped between windows),
// an explicit exclusion for our own GUI window (periodic rescans subclassed
// it and warped its button coordinates), locked registry access, and slot
// cleanup on WM_DESTROY (stale handles must never be restored at detach).
struct SubWin {
    HWND h = nullptr;
    WNDPROC orig = nullptr;
    long lastX = 0, lastY = 0;
    bool init = false;
    PosFilterState pos;
};
static SubWin g_sub[128];
static int g_subCount = 0; // active entries (guarded by g_subCs)

static SubWin* FindSubWinLocked(HWND h)
{
    for (int i = 0; i < 128; ++i)
        if (g_sub[i].h == h && g_sub[i].orig) return &g_sub[i];
    return nullptr;
}

static LRESULT CALLBACK SubclassProc(HWND h, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        MaybeBoostInputThread();
        InterlockedIncrement(&g_keyDowns);
    } else if (msg == WM_INPUT) {
        MaybeBoostInputThread();
        InterlockedIncrement(&g_wmInput);
    }
    // Phase 0: fire-button edges from the subclassed window's message stream.
    if (msg == WM_LBUTTONDOWN)
        HitVerifyFeedShot(TxQpcNowUs(), true);
    else if (msg == WM_LBUTTONUP)
        HitVerifyFeedShot(TxQpcNowUs(), false);
    if (msg == WM_MOUSEMOVE) {
        int cx = (short)LOWORD(l);
        int cy = (short)HIWORD(l);
        POINT scr = {cx, cy};
        ClientToScreen(h, &scr);
        const Config sc = SnapshotCfg();
        if (sc.inEnabled && sc.inWmFilter && g_subCsInit) {
            long fx = scr.x, fy = scr.y;
            int r = PF_PASS;
            long feedDx = 0, feedDy = 0;
            bool feedInit = false;
            EnterCriticalSection(&g_subCs);
            SubWin* sw = FindSubWinLocked(h);
            if (sw) {
                if (sw->init) {
                    feedDx = (long)scr.x - sw->lastX;
                    feedDy = (long)scr.y - sw->lastY;
                    feedInit = true;
                }
                sw->lastX = scr.x; sw->lastY = scr.y; sw->init = true;
                r = FilterPosition(MakeInputCfg(), sw->pos, (long)scr.x, (long)scr.y,
                                   fx, fy, GetTickCount(),
                                   sc.inCursorSnap, sc.inCursorResyncMs);
            }
            LeaveCriticalSection(&g_subCs);
            if (feedInit)
                FlickFeed(TxQpcNowUs(), feedDx, feedDy, (w & MK_RBUTTON) != 0, 2);
            if (r == PF_FILTERED) InterlockedIncrement(&g_subFiltered);
            if (r == PF_SNAPPED)  InterlockedIncrement(&g_subSnapped);
            if (fx != scr.x || fy != scr.y) {
                long ox = (long)scr.x - cx;
                long oy = (long)scr.y - cy;
                long ncx = fx - ox;
                long ncy = fy - oy;
                l = MAKELPARAM(LOWORD(ncx), LOWORD(ncy));
            }
        }
    }
    WNDPROC orig = nullptr;
    if (g_subCsInit) {
        EnterCriticalSection(&g_subCs);
        SubWin* sw = FindSubWinLocked(h);
        if (sw) orig = sw->orig;
        LeaveCriticalSection(&g_subCs);
    }
    LRESULT res = orig ? CallWindowProc(orig, h, msg, w, l) : DefWindowProc(h, msg, w, l);
    if (msg == WM_DESTROY && g_subCsInit) {
        // Free the slot after the original proc ran: stale handles must not
        // be deduped against or restored at detach.
        EnterCriticalSection(&g_subCs);
        SubWin* sw = FindSubWinLocked(h);
        if (sw) { sw->h = nullptr; sw->orig = nullptr; sw->init = false; --g_subCount; }
        LeaveCriticalSection(&g_subCs);
    }
    return res;
}

static void TrySubclass(HWND h)
{
    if (!h || !g_subCsInit) return;
    wchar_t cls[128] = {};
    if (GetClassNameW(h, cls, 128) && wcscmp(cls, L"Tx14AimCalibrationWindow") == 0)
        return; // never warp our own GUI's mouse coordinates

    EnterCriticalSection(&g_subCs);
    if (FindSubWinLocked(h)) { LeaveCriticalSection(&g_subCs); return; }
    int freeSlot = -1, active = 0;
    for (int i = 0; i < 128; ++i) {
        if (g_sub[i].h && g_sub[i].orig) ++active;
        else if (!g_sub[i].h && freeSlot < 0) freeSlot = i;
    }
    if (active >= 128 || freeSlot < 0) { LeaveCriticalSection(&g_subCs); return; }

    WNDPROC orig = (WNDPROC)SetWindowLongPtr(h, GWLP_WNDPROC, (LONG_PTR)&SubclassProc);
    if (orig) {
        SubWin& sw = g_sub[freeSlot];
        sw.h = h;
        sw.orig = orig;
        sw.lastX = sw.lastY = 0;
        sw.init = false;
        sw.pos = PosFilterState{};
        g_subCount = active + 1;
        Log("subclassed hwnd=%p", (void*)h);
    }
    LeaveCriticalSection(&g_subCs);
}

static BOOL CALLBACK SubclassChildEnumProc(HWND h, LPARAM)
{
    TrySubclass(h);
    return TRUE;
}

static BOOL CALLBACK SubclassEnumProc(HWND h, LPARAM)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    // top-level windows: subclass visible ones plus their whole subtree
    // (the game surface is a child window in this build).
    if (IsWindowVisible(h)) TrySubclass(h);
    EnumChildWindows(h, SubclassChildEnumProc, 0);
    return TRUE;
}

static void SubclassAllOwnWindows()
{
    EnumWindows(SubclassEnumProc, 0);
    static int s_lastCount = -1;
    int active = 0;
    if (g_subCsInit) {
        EnterCriticalSection(&g_subCs);
        active = g_subCount;
        LeaveCriticalSection(&g_subCs);
    }
    if (active != s_lastCount) {
        s_lastCount = active;
        Log("window subclassing attempted; count=%d", active);
    }
}

static void InstallInputHooks()
{
    if (!g_posCsInit) {
        InitializeCriticalSection(&g_cursorPosCs);
        InitializeCriticalSection(&g_wmPosCs);
        InitializeCriticalSection(&g_ifCs);
        g_ifCsInit = true;
        g_posCsInit = true;
    }
    if (!g_subCsInit) {
        InitializeCriticalSection(&g_subCs);
        g_subCsInit = true;
    }

    HMODULE u32 = GetModuleHandleA("user32.dll");
    if (!u32) {
        Log("user32.dll not loaded; input hooks skipped");
        return;
    }

    void* gpid = (void*)GetProcAddress(u32, "GetRawInputData");
    void* rrid = (void*)GetProcAddress(u32, "RegisterRawInputDevices");

    if (gpid) InstallNamed("GetRawInputData", gpid,
                           (void*)&Detour_GetRawInputData, (void**)&o_GetRawInputData);
    if (rrid) InstallNamed("RegisterRawInputDevices", rrid,
                           (void*)&Detour_RegisterRawInputDevices, (void**)&o_RegisterRawInputDevices);

    // diagnostics
    void* swe = (void*)GetProcAddress(u32, "SetWindowsHookExW");
    void* scp = (void*)GetProcAddress(u32, "SetCursorPos");
    void* gcp = (void*)GetProcAddress(u32, "GetCursorPos");
    if (swe) InstallNamed("SetWindowsHookExW", swe, (void*)&Detour_SetWindowsHookExW, (void**)&o_SetWindowsHookExW);
    if (scp) InstallNamed("SetCursorPos", scp, (void*)&Detour_SetCursorPos, (void**)&o_SetCursorPos);
    if (gcp) InstallNamed("GetCursorPos", gcp, (void*)&Detour_GetCursorPos, (void**)&o_GetCursorPos);

    Log("input hooks: GetRawInputData=%p (orig=%p) RegisterRawInputDevices=%p (orig=%p)",
        gpid, o_GetRawInputData, rrid, o_RegisterRawInputDevices);
    Log("cursor hooks: GetCursorPos=%p (orig=%p) SetCursorPos=%p (orig=%p) SetWindowsHookExW=%p (orig=%p)",
        gcp, o_GetCursorPos, scp, o_SetCursorPos, swe, o_SetWindowsHookExW);
}

// ----------------------------- Network hooks -------------------------------
// Legitimate latency trim for the host process's own sockets (the emulator
// engine carries guest traffic over them): count connections/sends and set
// TCP_NODELAY after connect so small packets are not held by Nagle.
// Payloads are never modified, delayed, dropped or inspected beyond sizes.
typedef int (WSAAPI *PFN_connect)(SOCKET, const struct sockaddr*, int);
typedef int (WSAAPI *PFN_WSAConnect)(SOCKET, const struct sockaddr*, int, LPWSABUF, LPWSABUF, LPQOS, LPQOS);
typedef int (WSAAPI *PFN_send)(SOCKET, const char*, int, int);
typedef int (WSAAPI *PFN_WSASend)(SOCKET, LPWSABUF, DWORD, LPDWORD, DWORD, LPWSAOVERLAPPED, LPWSAOVERLAPPED_COMPLETION_ROUTINE);
typedef int (WSAAPI *PFN_setsockopt)(SOCKET, int, int, const char*, int);
typedef int (WSAAPI *PFN_getsockopt)(SOCKET, int, int, char*, int*);
typedef int (WSAAPI *PFN_closesocket)(SOCKET);
typedef int (WSAAPI *PFN_WSAConnectEx)(SOCKET, const struct sockaddr*, int, LPWSABUF, DWORD, LPDWORD, LPWSAOVERLAPPED);
typedef BOOL (WINAPI *PFN_ConnectEx)(SOCKET, const struct sockaddr*, int, PVOID, DWORD, LPDWORD, LPOVERLAPPED);

static PFN_connect    o_connect    = nullptr;
static PFN_WSAConnect o_WSAConnect = nullptr;
static PFN_send       o_send       = nullptr;
static PFN_WSASend    o_WSASend    = nullptr;
static PFN_setsockopt o_setsockopt = nullptr;
static PFN_getsockopt o_getsockopt = nullptr;
static PFN_closesocket o_closesocket = nullptr;
static PFN_WSAConnectEx o_WSAConnectEx = nullptr;
static PFN_ConnectEx o_ConnectEx = nullptr;
static volatile LONG g_nodelayFailLogged = 0;

static volatile LONG g_netConnects = 0;
static volatile LONG g_netSends    = 0;
static volatile LONG g_netSmall    = 0;
static volatile LONG g_netNoDelayApplied = 0;
static volatile LONG g_netNoDelaySkipped = 0; // non-TCP sockets (counted once per socket)

// TCP_NODELAY state per socket. Empirically (socktest on this host):
//   * UDP sockets            -> setsockopt fails 10022 (WSAEINVAL) always
//   * TCP connect-in-progress -> setsockopt fails 10022 until connect done
//   * TCP connected/listener -> succeeds
// BlueStacks carries guest traffic mostly over UDP, so the old "apply on
// every connect" path failed everywhere (nodelayApplied stayed 0) and only
// ever logged one misleading failure. Fix: gate on SO_TYPE==SOCK_STREAM,
// skip non-TCP silently once per socket, and retry pending TCP sockets
// lazily on first send (by then the connect has completed).
static std::mutex g_ndMu;
static std::unordered_set<SOCKET> g_ndDone;
static std::unordered_map<SOCKET, int> g_ndAttempts;

static void NetTryNoDelay(SOCKET s)
{
    const Config nc = SnapshotCfg();
    if (!nc.netEnabled || !nc.netNoDelay || !o_setsockopt || s == INVALID_SOCKET)
        return;
    {
        std::lock_guard<std::mutex> lk(g_ndMu);
        if (g_ndDone.find(s) != g_ndDone.end()) return;
    }
    int type = -1, tlen = (int)sizeof(type);
    bool typeKnown = o_getsockopt &&
                     o_getsockopt(s, SOL_SOCKET, SO_TYPE, (char*)&type, &tlen) == 0;
    if (typeKnown && type != SOCK_STREAM) {
        std::lock_guard<std::mutex> lk(g_ndMu);
        if (g_ndDone.insert(s).second)
            InterlockedIncrement(&g_netNoDelaySkipped);
        return;
    }
    int one = 1;
    if (o_setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one)) == 0) {
        std::lock_guard<std::mutex> lk(g_ndMu);
        g_ndDone.insert(s);
        g_ndAttempts.erase(s);
        InterlockedIncrement(&g_netNoDelayApplied);
        return;
    }
    int err = WSAGetLastError();
    int attempts;
    {
        std::lock_guard<std::mutex> lk(g_ndMu);
        attempts = ++g_ndAttempts[s];
        if (attempts >= 50) { // give up on this socket rather than retry per send forever
            g_ndDone.insert(s);
            g_ndAttempts.erase(s);
        }
    }
    if (InterlockedExchange(&g_nodelayFailLogged, 1) == 0) {
        Log("nodelay not yet applied (setsockopt err=%d socketType=%d attempts=%d; pending connects retry on send)",
            err, typeKnown ? type : -1, attempts);
    }
}

static int WSAAPI Detour_closesocket(SOCKET s)
{
    if (!o_closesocket) { WSASetLastError(WSAEINVAL); return -1; } // never call the hooked entry directly (recursion)
    int r = o_closesocket(s);
    {
        std::lock_guard<std::mutex> lk(g_ndMu);
        g_ndDone.erase(s);
        g_ndAttempts.erase(s);
    }
    return r;
}

static int WSAAPI Detour_connect(SOCKET s, const struct sockaddr* name, int namelen)
{
    if (g_inDnsProbe || !SnapshotCfg().netEnabled) return o_connect(s, name, namelen);
    int r = o_connect(s, name, namelen);
    int err = (r == 0) ? 0 : WSAGetLastError();
    if (r == 0 || err == WSAEWOULDBLOCK) {
        InterlockedIncrement(&g_netConnects);
        NetTryNoDelay(s);
    }
    WSASetLastError(err);
    return r;
}

static int WSAAPI Detour_WSAConnect(SOCKET s, const struct sockaddr* name, int namelen,
                                    LPWSABUF lpCallerData, LPWSABUF lpCalleeData,
                                    LPQOS lpSQOS, LPQOS lpGQOS)
{
    if (g_inDnsProbe || !SnapshotCfg().netEnabled) return o_WSAConnect(s, name, namelen, lpCallerData, lpCalleeData, lpSQOS, lpGQOS);
    int r = o_WSAConnect(s, name, namelen, lpCallerData, lpCalleeData, lpSQOS, lpGQOS);
    int err = (r == 0) ? 0 : WSAGetLastError();
    if (r == 0 || err == WSAEWOULDBLOCK) {
        InterlockedIncrement(&g_netConnects);
        NetTryNoDelay(s);
    }
    WSASetLastError(err);
    return r;
}

static int WSAAPI Detour_send(SOCKET s, const char* buf, int len, int flags)
{
    if (g_inDnsProbe || !SnapshotCfg().netEnabled) return o_send(s, buf, len, flags);
    NetTryNoDelay(s); // lazy retry for pending nonblocking connects
    InterlockedIncrement(&g_netSends);
    if (len > 0 && len < 256) InterlockedIncrement(&g_netSmall);
    return o_send(s, buf, len, flags);
}

static int WSAAPI Detour_WSASend(SOCKET s, LPWSABUF lpBuffers, DWORD dwBufferCount,
                                 LPDWORD lpNumberOfBytesSent, DWORD dwFlags,
                                 LPWSAOVERLAPPED lpOverlapped,
                                 LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine)
{
    if (g_inDnsProbe || !SnapshotCfg().netEnabled) return o_WSASend(s, lpBuffers, dwBufferCount, lpNumberOfBytesSent, dwFlags, lpOverlapped, lpCompletionRoutine);
    NetTryNoDelay(s); // lazy retry for pending nonblocking connects
    InterlockedIncrement(&g_netSends);
    long total = 0;
    if (lpBuffers && dwBufferCount > 0) {
        DWORD n = dwBufferCount < 16 ? dwBufferCount : 16;
        for (DWORD i = 0; i < n; ++i) total += (long)lpBuffers[i].len;
    }
    if (total > 0 && total < 256) InterlockedIncrement(&g_netSmall);
    return o_WSASend(s, lpBuffers, dwBufferCount, lpNumberOfBytesSent, dwFlags, lpOverlapped, lpCompletionRoutine);
}

static int WSAAPI Detour_WSAConnectEx(SOCKET s, const struct sockaddr* name, int namelen,
                                      LPWSABUF lpCallerData, DWORD dwSendDataLen,
                                      LPDWORD lpBytesSent, LPWSAOVERLAPPED lpOverlapped)
{
    if (g_inDnsProbe || !SnapshotCfg().netEnabled) return o_WSAConnectEx(s, name, namelen, lpCallerData, dwSendDataLen, lpBytesSent, lpOverlapped);
    int r = o_WSAConnectEx(s, name, namelen, lpCallerData, dwSendDataLen, lpBytesSent, lpOverlapped);
    int err = (r == 0) ? 0 : WSAGetLastError();
    if (r == 0 || err == WSAEWOULDBLOCK) {
        InterlockedIncrement(&g_netConnects);
        NetTryNoDelay(s);
    }
    WSASetLastError(err);
    return r;
}

static BOOL WINAPI Detour_ConnectEx(SOCKET s, const struct sockaddr* name, int namelen,
                                    PVOID lpSendBuffer, DWORD dwSendDataLen,
                                    LPDWORD lpBytesSent, LPOVERLAPPED lpOverlapped)
{
    if (g_inDnsProbe || !SnapshotCfg().netEnabled) return o_ConnectEx(s, name, namelen, lpSendBuffer, dwSendDataLen, lpBytesSent, lpOverlapped);
    BOOL r = o_ConnectEx(s, name, namelen, lpSendBuffer, dwSendDataLen, lpBytesSent, lpOverlapped);
    int err = r ? 0 : WSAGetLastError();
    if (r || err == WSAEWOULDBLOCK) {
        InterlockedIncrement(&g_netConnects);
        NetTryNoDelay(s);
    }
    WSASetLastError(err);
    return r;
}

static void InstallNetworkHooks()
{
    // Hooks are installed even while the feature is Off so Settings can enable
    // NoDelay immediately without restart. All detours are pass-through while
    // netEnabled==false.
    HMODULE w = GetModuleHandleA("ws2_32.dll");
    if (!w) {
        // Absolute System32 path (same pattern as InitProxy): never a
        // bare-name search-order load.
        char sys[MAX_PATH] = {0};
        if (GetSystemDirectoryA(sys, MAX_PATH) && strlen(sys) + strlen("\\ws2_32.dll") < MAX_PATH) {
            strncat(sys, "\\ws2_32.dll", MAX_PATH - strlen(sys) - 1);
            w = LoadLibraryA(sys);
        }
    }
    if (!w) {
        Log("ws2_32.dll not available; network hooks skipped");
        return;
    }

    o_setsockopt = (PFN_setsockopt)GetProcAddress(w, "setsockopt");
    o_getsockopt = (PFN_getsockopt)GetProcAddress(w, "getsockopt");

    void* pc  = (void*)GetProcAddress(w, "connect");
    void* pwc = (void*)GetProcAddress(w, "WSAConnect");
    void* ps  = (void*)GetProcAddress(w, "send");
    void* pws = (void*)GetProcAddress(w, "WSASend");
    void* pcl = (void*)GetProcAddress(w, "closesocket");

    if (pc)  InstallNamed("connect", pc, (void*)&Detour_connect, (void**)&o_connect);
    if (pwc) InstallNamed("WSAConnect", pwc, (void*)&Detour_WSAConnect, (void**)&o_WSAConnect);
    if (ps)  InstallNamed("send", ps, (void*)&Detour_send, (void**)&o_send);
    if (pws) InstallNamed("WSASend", pws, (void*)&Detour_WSASend, (void**)&o_WSASend);
    if (pcl) InstallNamed("closesocket", pcl, (void*)&Detour_closesocket, (void**)&o_closesocket);
    void* pwcx = (void*)GetProcAddress(w, "WSAConnectEx");
    if (pwcx) InstallNamed("WSAConnectEx", pwcx, (void*)&Detour_WSAConnectEx, (void**)&o_WSAConnectEx);
    // ConnectEx is exported by mswsock.dll, not ws2_32.dll.
    HMODULE ms = GetModuleHandleA("mswsock.dll");
    if (!ms) {
        char sys2[MAX_PATH] = {0};
        if (GetSystemDirectoryA(sys2, MAX_PATH) && strlen(sys2) + strlen("\\mswsock.dll") < MAX_PATH) {
            strncat(sys2, "\\mswsock.dll", MAX_PATH - strlen(sys2) - 1);
            ms = LoadLibraryA(sys2);
        }
    }
    void* pcex = ms ? (void*)GetProcAddress(ms, "ConnectEx") : nullptr;
    if (pcex) InstallNamed("ConnectEx", pcex, (void*)&Detour_ConnectEx, (void**)&o_ConnectEx);

    Log("network hooks: connect=%p WSAConnect=%p send=%p WSASend=%p setsockopt=%p",
        pc, pwc, ps, pws, o_setsockopt);
}

static void InstallGLHooks(HMODULE gl)
{
    void* swap = (void*)GetProcAddress(gl, "wglSwapBuffers");
    void* gpa  = (void*)GetProcAddress(gl, "wglGetProcAddress");
    o_glDisable = (PFN_glDisable)GetProcAddress(gl, "glDisable");
    o_wglGetCurrentContext = (PFN_wglGetCurrentContext)GetProcAddress(gl, "wglGetCurrentContext");

    // wglGetProcAddress + wglSwapBuffers FIRST: every other install takes
    // time (thread suspension inside MinHook), and functions the host
    // resolves in that window would bypass the runtime hooks entirely.
    if (gpa) InstallNamed("wglGetProcAddress", gpa, (void*)&Detour_wglGetProcAddress, (void**)&o_wglGetProcAddress);
    if (swap) InstallNamed("wglSwapBuffers", swap, (void*)&Detour_wglSwapBuffers, (void**)&o_wglSwapBuffers);

    // Proactively hook RUNTIME-RESOLVED addresses now (the dispatch pointers
    // the host actually calls, possibly already cached before our detour
    // existed). Patching the function entry intercepts cached pointers too.
    // These become the primary records; export-thunk installs below then
    // add secondary-address hooks for the GL 1.1 export paths.
    if (o_wglGetProcAddress) {
        static const char* kRuntimeNames[] = {
            "glTexImage2D", "glCompressedTexImage2D", "glTexStorage2D",
            "glTexParameterf", "glTexParameteri", "glEnable",
            "glBindSampler", "glSamplerParameterf", "glSamplerParameteri",
            "glRenderbufferStorageMultisample", "glRenderbufferStorageMultisampleEXT",
            "glTexImage2DMultisample", "glTexImage2DMultisampleArray",
            "glGenerateMipmap", "wglSwapIntervalEXT",
            "glBindTexture", "glDeleteTextures",
        };
        for (const char* nm : kRuntimeNames) {
            PROC p = o_wglGetProcAddress(nm);
            if (p && p != (PROC)1 && p != (PROC)2 && p != (PROC)3 && p != (PROC)-1)
                InstallByName(nm, (void*)p);
        }
    }

    // then export thunks (glTexParameterf must exist before ApplyBias runs)
    InstallByName("glTexParameterf",        (void*)GetProcAddress(gl, "glTexParameterf"));
    InstallByName("glTexParameteri",        (void*)GetProcAddress(gl, "glTexParameteri"));
    InstallByName("glEnable",               (void*)GetProcAddress(gl, "glEnable"));
    InstallByName("glBindTexture",          (void*)GetProcAddress(gl, "glBindTexture"));
    InstallByName("glDeleteTextures",       (void*)GetProcAddress(gl, "glDeleteTextures"));
    InstallByName("glTexImage2D",           (void*)GetProcAddress(gl, "glTexImage2D"));
    InstallByName("glRenderbufferStorageMultisample", (void*)GetProcAddress(gl, "glRenderbufferStorageMultisample"));
    InstallByName("glTexImage2DMultisample",          (void*)GetProcAddress(gl, "glTexImage2DMultisample"));
    InstallByName("glGenerateMipmap",                 (void*)GetProcAddress(gl, "glGenerateMipmap"));
    InstallByName("wglSwapIntervalEXT",               (void*)GetProcAddress(gl, "wglSwapIntervalEXT"));

    Log("GL hooks installed (bind-free v3): swap=%p gpa=%p tex2d=%p storage=%p comp=%p",
        swap, gpa, o_glTexImage2D, o_glTexStorage2D, o_glCompressedTexImage2D);
}

static void RotateLogIfOversized()
{
    wchar_t wp[MAX_PATH];
    if (!SiblingPathW(L"XAdyoGraphico.log", wp, MAX_PATH)) return;
    if (PathIsReparsePointW(wp)) return; // planted link: never delete through it
    HANDLE h = CreateFileW(wp, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz = {};
    bool big = GetFileSizeEx(h, &sz) && sz.QuadPart > 1024 * 1024;
    CloseHandle(h); // close BEFORE delete so rotation can succeed
    if (big) {
        wchar_t oldPath[MAX_PATH] = {};
        wcscpy_s(oldPath, wp);
        wcscat_s(oldPath, L".old");
        DeleteFileW(oldPath); // previous generation
        MoveFileW(wp, oldPath); // keep one rotated generation instead of discarding history
    }
}

static void ApplyTimerPriority()
{
    if (!g_timerCsInit) return;
    EnterCriticalSection(&g_timerCs);
    const Config sc = SnapshotCfg();
    if (sc.netTimerRes && !g_timerBegun) {
        UINT tr = timeBeginPeriod(1);
        if (tr == TIMERR_NOERROR) {
            g_timerBegun = true;
            Log("timeBeginPeriod(1) -> %u", (unsigned)tr);
        } else {
            Log("timeBeginPeriod(1) failed -> %u", (unsigned)tr);
        }
    } else if (!sc.netTimerRes && g_timerBegun) {
        timeEndPeriod(1);
        g_timerBegun = false;
        Log("timeEndPeriod(1)");
    }
    if (sc.netPriorityBoost && !g_prioBoosted) {
        DWORD prev = GetPriorityClass(GetCurrentProcess());
        BOOL ok = SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
        DWORD err = ok ? 0 : GetLastError();
        if (ok) {
            g_prevPrioClass = prev;
            g_prioBoosted = true;
            Log("SetPriorityClass(HIGH) -> 1 (prev=%lu)", (unsigned long)prev);
        } else {
            Log("SetPriorityClass(HIGH) -> 0 (err=%lu)", (unsigned long)err);
        }
    } else if (!sc.netPriorityBoost && g_prioBoosted) {
        DWORD restore = g_prevPrioClass ? g_prevPrioClass : NORMAL_PRIORITY_CLASS;
        SetPriorityClass(GetCurrentProcess(), restore);
        g_prioBoosted = false;
        Log("process priority restored -> %lu", (unsigned long)restore);
    }
    LeaveCriticalSection(&g_timerCs);
}

static void CheckIniReload()
{
    if (!g_iniPathW[0] || g_stopWorker) return;
    if (InterlockedCompareExchange(&g_iniWriteHold, 0, 0) > 0) return; // GUI batch write in progress
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (!GetFileAttributesExW(g_iniPathW, GetFileExInfoStandard, &fad)) return;
    if (CompareFileTime(&fad.ftLastWriteTime, &g_iniWriteTime) != 0) {
        Log("INI changed on disk; reloading");
        LoadConfig(); // re-captures g_iniPathW/g_iniWriteTime
        ApplyTimerPriority();
    }
}

static void WriteSessionJson()
{
    wchar_t wp[MAX_PATH];
    if (!SiblingPathW(L"tx14_session_stats.json", wp, MAX_PATH)) return;
    DWORD now = GetTickCount();
    double secs = (now - g_sessStartTick) / 1000.0;
    LONG act = InterlockedCompareExchange(&g_sessActive, 0, 0);
    double avg = act ? (double)g_sessFpsTenths / ((double)act * 10.0) : 0.0;
    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
        "{\n"
        "  \"product\": \"Ryvo Tool\",\n"
        "  \"version\": \"1.1.10\",\n"
        "  \"developer\": \"tx14\",\n"
        "  \"pid\": %lu,\n"
        "  \"session_seconds\": %.1f,\n"
        "  \"samples\": %ld,\n"
        "  \"active_samples\": %ld,\n"
        "  \"avg_active_fps\": %.1f,\n"
        "  \"max_fps\": %.1f,\n"
        "  \"total_swaps\": %ld,\n"
        "  \"worldTex\": %ld,\n"
        "  \"uiTex\": %ld,\n"
        "  \"largeTexTotal\": %ld,\n"
        "  \"msaaSeenTotal\": %ld,\n"
        "  \"msaaClampedTotal\": %ld,\n"
        "  \"adaptOffset\": %.2f,\n"
        "  \"biasVerifyOk\": %ld,\n"
        "  \"biasVerifyBad\": %ld,\n"
        "  \"bindBiasApplied\": %ld,\n"
        "  \"paramBiasForced\": %ld,\n"
        "  \"bindQueryFail\": %ld,\n"
        "  \"bindBaseForced\": %ld\n"
        "}\n",
        (unsigned long)GetCurrentProcessId(), secs,
        (long)g_sessSamples, (long)act, avg,
        (double)g_sessMaxFpsTenths / 10.0,
        (long)(g_swaps - g_sessStartSwaps),
        (long)g_world, (long)g_ui,
        (long)g_largeTexTotal, (long)g_msaaSeenTotal, (long)g_msaaClampedTotal,
        (double)InterlockedCompareExchange(&g_adaptOffsetMilli, 0, 0) / 1000.0,
        (long)InterlockedCompareExchange(&g_biasVerifyOk, 0, 0),
        (long)InterlockedCompareExchange(&g_biasVerifyBad, 0, 0),
        (long)InterlockedCompareExchange(&g_bindBiasApplied, 0, 0),
        (long)InterlockedCompareExchange(&g_paramBiasForced, 0, 0),
        (long)InterlockedCompareExchange(&g_bindQueryFail, 0, 0),
        (long)InterlockedCompareExchange(&g_bindBaseForced, 0, 0));
    if (n <= 0) return;
    if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
    if (PathIsReparsePointW(wp)) return; // never truncate through a planted link
    HANDLE h = CreateFileW(wp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w = 0;
    WriteFile(h, buf, (DWORD)n, &w, nullptr);
    CloseHandle(h);
}

static bool OpenglIsSystem(HMODULE gl)
{
    wchar_t path[MAX_PATH * 2] = {};
    if (!GetModuleFileNameW(gl, path, _countof(path))) return true; // unknown: don't break the GL path
    wchar_t sys[MAX_PATH * 2] = {};
    if (!GetSystemDirectoryW(sys, MAX_PATH)) return true;
    wcscat_s(sys, L"\\opengl32.dll");
    return _wcsicmp(path, sys) == 0;
}

static DWORD WINAPI Worker(LPVOID)
{
    g_sessStartTick = GetTickCount();
    g_sessStartSwaps = g_swaps;
    RotateLogIfOversized();
    LoadConfig();
    ApplyTimerPriority();

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) {
        Log("MH_Initialize failed: %d", (int)st);
        return 0;
    }

    // GL hooks FIRST (before input/network/guest init): texture creation
    // races us at process startup - every hook install and the 512KB
    // Player.log seed read before this point let early textures be
    // created unhooked and cached for the whole session (field failure:
    // graphics quality unchanged despite bias counters moving later).
    // Wait for the OpenGL module. Early, tight polling so wglGetProcAddress is
    // hooked before the emulator resolves its GL entry points.
    DWORD lastGuestPollTick = GetTickCount();
    for (int i = 0; i < 6000 && !g_gl; ++i) {
        g_gl = GetModuleHandleA("opengl32.dll");
        if (!g_gl) {
            DWORD nowTick = GetTickCount();
            if (nowTick - lastGuestPollTick >= 250) { // keep guest-package state fresh pre-GL (no-op until GuestTrackerInit below seeds it)
                lastGuestPollTick = nowTick;
                PollGuestPackageLog();
            }
            Sleep(i < 3000 ? 1 : 20);
        }
    }
    if (!g_gl) {
        Log("opengl32.dll never loaded; GL hooks skipped");
    } else {
        char mod[MAX_PATH] = {0};
        GetModuleFileNameA(g_gl, mod, MAX_PATH);
        Log("opengl32 module: %s", mod);
        if (!OpenglIsSystem(g_gl)) {
            g_openglIsWrapper = true;
            // ReShade-style sideloaded wrapper: two interceptors on the same
            // GL API produce resource-leak warnings and pbuffer release
            // failures in the wrapper's log. Skip our GL hooks (input,
            // network and GUI remain active) unless the user opted in.
            if (!SnapshotCfg().allowWrapperGlHooks) {
                Log("WARNING: non-system opengl32.dll detected (likely a ReShade-style wrapper). "
                    "Skipping GL hooks to avoid double interception; remove that opengl32.dll from "
                    "the emulator folder to enable Ryvo graphics, or set [graphics] AllowWrapperGlHooks=1 to force.");
            } else {
                Log("WARNING: non-system opengl32.dll detected; AllowWrapperGlHooks=1 - installing GL hooks in ReShade-compatible mode (hooks chain through the wrapper; pixel readback disabled).");
                InstallGLHooks(g_gl);
            }
        } else {
            InstallGLHooks(g_gl);
        }
    }

    InstallInputHooks();
    InstallNetworkHooks();

    GuestTrackerInit();
    GuiStart(); // GUI must work even without OpenGL (DX/Vulkan hosts)
    // DNS apply/probe is DEFERRED until after GL hooks above: probing first
    // blocked this thread for seconds while the host could resolve (and
    // cache) unhooked GL entry points.

    if (SnapshotCfg().netEnabled) InterlockedExchange(&g_dnsApplyRequested, 1); // handled in the loop below
    SubclassAllOwnWindows();   // diagnostic window-proc tap (also periodic below)
    DWORD lastSubclassTick = GetTickCount();
    int iniChunkCounter = 0;

    DWORD last = GetTickCount();
    LONG  lastSwaps = 0;
    // Smart governor fast path: evaluate FPS every ~1s inside the chunk loop
    // so effect-heavy drops are absorbed within a second, not at the 5s
    // stats interval. Raises bias quickly (+0.50/step), relaxes slowly
    // (-0.25/step) to avoid oscillation/popping.
    DWORD govTick = GetTickCount();
    LONG  govSwaps = 0;
    int   govChunks = 0;
    int   pollChunks = 0;
    int govBelow = 0, govAbove = 0; // adaptive-governor debounce counters
    for (;;) {
        {
            DWORD remain = (DWORD)g_cfg.statsSec * 1000;
            while (remain > 0 && !g_stopWorker) {
                DWORD c = remain > 500 ? 500 : remain;
                Sleep(c);
                remain -= c;
                ProcessDnsApplyRequest();
                // LowLatency: check INI file every ~2s instead of 500ms to
                // keep the background thread off the input path.
                if (++iniChunkCounter >= (g_cfg.inLowLatency ? 4 : 1)) {
                    iniChunkCounter = 0;
                    CheckIniReload();
                }
                // Guest package changes are rare; 1s polling is plenty and
                // halves the Player.log tailing cost on the worker thread.
                if (++pollChunks >= 2) {
                    pollChunks = 0;
                    PollGuestPackageLog();
                }
                if (++govChunks >= 2) {
                    govChunks = 0;
                    DWORD nowG = GetTickCount();
                    double secsG = (nowG - govTick) / 1000.0;
                    LONG swG = g_swaps;
                    LONG dG = swG - govSwaps;
                    govTick = nowG;
                    govSwaps = swG;
                    const Config gc = SnapshotCfg();
                    if (gc.adaptive && dG > 0 && secsG >= 0.5) {
                        double fpsG = (double)dG / secsG;
                        long offM = InterlockedCompareExchange(&g_adaptOffsetMilli, 0, 0);
                        long mx = (long)((gc.adaptiveMaxBias - gc.bias) * 1000.0f);
                        if (mx < 0) mx = 0;
                        if (offM > mx) { offM = mx; InterlockedExchange(&g_adaptOffsetMilli, offM); } // clamp after live bias edits
                        // Debounced steps (+0.25): 2 consecutive low readings
                        // to raise, 3 consecutive high readings to relax, so
                        // detail level does not flap with transient FPS dips.
                        if (fpsG < (double)gc.adaptiveMinFps) {
                            govAbove = 0;
                            if (++govBelow >= 2) {
                                govBelow = 0;
                                offM += 250; if (offM > mx) offM = mx;
                                InterlockedExchange(&g_adaptOffsetMilli, offM);
                            }
                        } else if (fpsG > (double)gc.adaptiveMinFps * 1.8 && offM > 0) {
                            govBelow = 0;
                            if (++govAbove >= 3) {
                                govAbove = 0;
                                offM -= 250; if (offM < 0) offM = 0;
                                InterlockedExchange(&g_adaptOffsetMilli, offM);
                            }
                        } else {
                            govBelow = 0;
                            govAbove = 0;
                        }
                    }
                }
            }
        }
        if (g_stopWorker) break;
        DWORD now = GetTickCount();
        LONG swaps = g_swaps;
        LONG deltaSwaps = swaps - lastSwaps;
        double secs = (now - last) / 1000.0;
        if (secs < 0.5) secs = 0.5;
        double fps = (double)deltaSwaps / secs;
        last = now;
        lastSwaps = swaps;

        g_lastFpsTenths = (LONG)(fps * 10.0 + 0.5);
        InterlockedIncrement(&g_sessSamples);
        if (deltaSwaps > 0) {
            LONG ft = (LONG)(fps * 10.0 + 0.5);
            InterlockedIncrement(&g_sessActive);
            InterlockedExchangeAdd(&g_sessFpsTenths, ft);
            if (ft > g_sessMaxFpsTenths) g_sessMaxFpsTenths = ft;
        }
        // Adaptive bias is driven by the 1s fast path in the chunk loop
        // above (quick absorb of effect spikes, slow relax); the stats
        // interval below only reports adaptOffNow.
        LONG gapP95 = 0;
        {
            LONG buckets[7];
            LONG tot = 0;
            for (int i = 0; i < 7; ++i) { buckets[i] = InterlockedExchange(&g_gapBuckets[i], 0); tot += buckets[i]; }
            if (tot > 0) {
                static const LONG bounds[7] = {16, 33, 50, 100, 250, 1000, 5000};
                LONG thr = (tot * 95 + 99) / 100;
                LONG cum = 0;
                for (int i = 0; i < 7; ++i) { cum += buckets[i]; if (cum >= thr) { gapP95 = bounds[i]; break; } }
            }
        }
        double adaptOffNow = (double)InterlockedCompareExchange(&g_adaptOffsetMilli, 0, 0) / 1000.0;

        LONG rc  = InterlockedExchange(&g_rawCalls, 0);
        LONG rm  = InterlockedExchange(&g_rawMouse, 0);
        LONG rf  = InterlockedExchange(&g_rawFiltered, 0);
        LONG rcl = InterlockedExchange(&g_rawClamped, 0);
        LONG rz  = InterlockedExchange(&g_rawZeroed, 0);
        LONG sx  = InterlockedExchange(&g_rawAbsSumX, 0);
        LONG sy  = InterlockedExchange(&g_rawAbsSumY, 0);
        LONG mx  = InterlockedExchange(&g_rawMaxAbs, 0);
        LONG rg  = InterlockedExchange(&g_rawRegistered, 0);
        LONG rk  = InterlockedExchange(&g_keyDowns, 0);
        LONG rw  = InterlockedExchange(&g_wmInput, 0);
        double adx = rm ? (double)sx / (double)rm : 0.0;
        double ady = rm ? (double)sy / (double)rm : 0.0;

        LONG lrg = InterlockedExchange(&g_largeTex, 0);
        LONG msc = InterlockedExchange(&g_msaaClamped, 0);
        LONG mss = InterlockedExchange(&g_msaaSeen, 0);
        LONG msk = InterlockedExchange(&g_mipSkipped, 0);

        Log("stats: fps=%.1f swaps=%ld worldTex=%ld uiTex=%ld largeTex=%ld msaaSeen=%ld msaaClamped=%ld aniso=%ld cheapMips=%ld samplerBinds=%ld blockedEnables=%ld gapP95Ms=%ld adaptOff=%.3f mipSkipped=%ld biasOk=%ld biasBad=%ld bindApplied=%ld paramForced=%ld bindQueryFail=%ld bindBaseForced=%ld",
            fps, (long)swaps, (long)g_world, (long)g_ui, (long)lrg, (long)mss, (long)msc,
            (long)g_aniso, (long)g_mip, (long)g_samplerBinds, (long)g_stateBlocked,
            (long)gapP95, (double)adaptOffNow, (long)msk,
            (long)InterlockedCompareExchange(&g_biasVerifyOk, 0, 0),
            (long)InterlockedCompareExchange(&g_biasVerifyBad, 0, 0),
            (long)InterlockedCompareExchange(&g_bindBiasApplied, 0, 0),
            (long)InterlockedCompareExchange(&g_paramBiasForced, 0, 0),
            (long)InterlockedCompareExchange(&g_bindQueryFail, 0, 0),
            (long)InterlockedCompareExchange(&g_bindBaseForced, 0, 0));

        if (g_cfg.inLogStats) {
            Log("input: rawCalls=%ld rawMouse=%ld filtered=%ld clamped=%ld zeroed=%ld avgDx=%.1f avgDy=%.1f maxD=%ld regDevices=%ld keys=%ld wmInput=%ld",
                (long)rc, (long)rm, (long)rf, (long)rcl, (long)rz, adx, ady, (long)mx, (long)rg, (long)rk, (long)rw);
        }
        {
            LONG swe = InterlockedExchange(&g_hookExCalls, 0);
            LONG scp = InterlockedExchange(&g_setCursorCalls, 0);
            LONG gcp = InterlockedExchange(&g_getCursorCalls, 0);
            LONG cf  = InterlockedExchange(&g_cursorFiltered, 0);
            LONG csn = InterlockedExchange(&g_cursorSnapped, 0);
            LONG wf  = InterlockedExchange(&g_wmFiltered, 0);
            LONG wsn = InterlockedExchange(&g_wmSnapped, 0);
            LONG sf  = InterlockedExchange(&g_subFiltered, 0);
            LONG ssn = InterlockedExchange(&g_subSnapped, 0);
            if (g_cfg.inLogStats && (cf || csn || wf || wsn || sf || ssn || swe))
                Log("input-cursor: getCursor=%ld cursorFiltered=%ld cursorSnapped=%ld wmFiltered=%ld wmSnapped=%ld subFiltered=%ld subSnapped=%ld setCursor=%ld hookEx=%ld",
                    (long)gcp, (long)cf, (long)csn, (long)wf, (long)wsn, (long)sf, (long)ssn, (long)scp, (long)swe);
            else if (swe || scp)
                Log("input-diag: hookExCalls=%ld setCursor=%ld getCursor=%ld", (long)swe, (long)scp, (long)gcp);
        }

        LONG frameGapMax = InterlockedExchange(&g_maxFrameGapMs, 0); // always reset, even if net logging off
        if (g_cfg.netLogStats) {
            LONG nconn = InterlockedExchange(&g_netConnects, 0);
            LONG nsends = InterlockedExchange(&g_netSends, 0);
            LONG nsmall = InterlockedExchange(&g_netSmall, 0);
            LONG nnd = InterlockedExchange(&g_netNoDelayApplied, 0);
            LONG nsk = InterlockedExchange(&g_netNoDelaySkipped, 0);
            LONG gap = frameGapMax;
            Log("net: connects=%ld sends=%ld smallSends=%ld nodelayApplied=%ld nodelaySkippedNonTcp=%ld maxFrameGapMs=%ld",
                (long)nconn, (long)nsends, (long)nsmall, (long)nnd, (long)nsk, (long)gap);
        }

        RotateLogIfOversized(); // periodic: a long session cannot grow the log without bound

        {
            DWORD nowT = GetTickCount();
            // LowLatency: scan for new windows at most once a minute instead
            // of every stats interval (less user32 contention on input path).
            if (!g_cfg.inLowLatency || nowT - lastSubclassTick >= 60000) {
                SubclassAllOwnWindows();   // catch windows created after startup
                lastSubclassTick = nowT;
            }
        }
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = hinst;
        DisableThreadLibraryCalls(hinst);

        // Heavy work (log rotation, config load, timer/priority, hook
        // installs) runs on the Worker thread, not under the loader lock.
        // InitProxy stays here so exported forwarders are ready as soon
        // as module load completes.
        InitializeCriticalSection(&g_hookCs);
        g_hookCsInit = true;
        InitializeCriticalSection(&g_cfgCs);
        g_cfgCsInit = true;
        InitializeCriticalSection(&g_timerCs);
        g_timerCsInit = true;
        InitializeCriticalSection(&g_logCs);
        g_logCsInit = true;

        LogNoFile("===== Ryvo Tool v1.1.10 (by tx14) =====");
        LogNoFile("loaded into pid=%lu", (unsigned long)GetCurrentProcessId());

        InitProxy();
        g_workerThread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    } else if (reason == DLL_PROCESS_DETACH) {
        InterlockedExchange(&g_stopWorker, 1);
        bool workerExited = true;
        if (g_workerThread) {
            workerExited = (WaitForSingleObject(g_workerThread, 5000) == WAIT_OBJECT_0);
            CloseHandle(g_workerThread);
            g_workerThread = nullptr;
        }
        if (!workerExited) {
            // Worker may still touch config/log state: deleting critical
            // sections or uninitializing MinHook now would be UAF. Leak the
            // teardown state instead (process is exiting anyway).
            LogNoFile("detach: worker did not exit in time; skipping teardown deletes");
            return TRUE;
        }
        WriteSessionJson();
        GuiStop();
        if (g_subCsInit) {
            EnterCriticalSection(&g_subCs);
            for (int i = 0; i < 128; ++i) {
                if (g_sub[i].h && g_sub[i].orig && IsWindow(g_sub[i].h))
                    SetWindowLongPtr(g_sub[i].h, GWLP_WNDPROC, (LONG_PTR)g_sub[i].orig);
                g_sub[i].orig = nullptr;
            }
            g_subCount = 0;
            LeaveCriticalSection(&g_subCs);
        }
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        if (g_timerBegun) { timeEndPeriod(1); g_timerBegun = false; }
        if (g_timerCsInit) { g_timerCsInit = false; DeleteCriticalSection(&g_timerCs); }
        if (g_logCsInit) { g_logCsInit = false; DeleteCriticalSection(&g_logCs); }
        if (g_ifCsInit) { g_ifCsInit = false; DeleteCriticalSection(&g_ifCs); }
        if (g_posCsInit) {
            DeleteCriticalSection(&g_cursorPosCs);
            DeleteCriticalSection(&g_wmPosCs);
            g_posCsInit = false;
        }
        if (g_subCsInit) { DeleteCriticalSection(&g_subCs); g_subCsInit = false; }
        if (g_hookCsInit) { DeleteCriticalSection(&g_hookCs); g_hookCsInit = false; }
        if (g_cfgCsInit) { DeleteCriticalSection(&g_cfgCs); g_cfgCsInit = false; }
    }
    return TRUE;
}
