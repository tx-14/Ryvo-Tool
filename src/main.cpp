// T1HAA GRAPHICS BOOST v1.0.5 - OpenGL graphics-reduction proxy (dinput8.dll)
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

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <unknwn.h>
#include <GL/gl.h>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <cstdarg>
#include "MinHook.h"
#include "input_filter.h"

// ---- GL constants that old MinGW headers may miss -------------------------
#ifndef GL_TEXTURE_LOD_BIAS
#define GL_TEXTURE_LOD_BIAS 0x8501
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

static void Log(const char* fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    OutputDebugStringA("[T1HAA] ");
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");

    wchar_t wpath[MAX_PATH];
    if (!SiblingPathW(L"XAdyoGraphico.log", wpath, MAX_PATH))
        return;
    char path[MAX_PATH];
    WideToAcp(wpath, path, sizeof(path));

    HANDLE h = CreateFileA(path, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, buf, (DWORD)strlen(buf), &w, nullptr);
        WriteFile(h, "\r\n", 2, &w, nullptr);
        CloseHandle(h);
    }
}

// ------------------------------- Config ------------------------------------
struct Config {
    float bias          = 2.25f;   // LOD bias for world textures (matches shipped INI default)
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
    bool  samplerBias   = false;   // also bias sampler objects (risky for UI)
    int   statsSec      = 5;
    float biasLarge     = 2.75f;   // LOD bias for huge textures (>= LargeTexSize)
    int   largeTexSize  = 1024;    // min(w,h) >= this -> BiasLarge tier
    bool  disableMsaaClamp = true; // clamp FBO multisample allocations to 1
    bool  adaptive        = false; // adaptive bias governor (Worker-driven)
    float adaptiveMinFps  = 50.0f; // below this fps, raise bias offset
    float adaptiveMaxBias = 3.25f; // ceiling for world-tier effective bias

    // ---- network latency trim (host process sockets) ----
    bool  netEnabled      = true;
    bool  netNoDelay      = true;  // TCP_NODELAY after connect
    bool  netTimerRes     = true;  // timeBeginPeriod(1)
    bool  netPriorityBoost = false;
    bool  netLogStats     = true;

    // ---- input stabilizer (raw mouse deltas) ----
    bool  inEnabled     = true;    // master switch (0 = perfect pass-through)
    int   inDeadzone    = 0;       // counts; per-axis |delta| <= this -> 0
    float inSmooth      = 0.03f;   // 0..0.95 EMA weight (higher = smoother/laggier; matches shipped INI)
    int   inSpikeClamp  = 0;       // 0 = off; clamp per-axis delta to +/- this
    bool  inLogStats    = true;
    bool  inCursorFilter = true;   // filter GetCursorPos polls (qwindows only)
    bool  inWmFilter     = true;   // filter WM_MOUSEMOVE (WH_GETMESSAGE)
    int   inCursorSnap   = 400;    // px; single-poll jump above this -> snap
    int   inCursorResyncMs = 600;  // ms idle -> snap reported back to raw
    float inHGain        = 1.0f;   // horizontal delta gain (calibration)
    float inVGain        = 1.0f;   // vertical delta gain (calibration)
    bool  inLowLatency   = false;  // fast input: no EMA smoothing delay + AboveNormal input threads
};

static Config g_cfg;

// hot-reload + shutdown + session state
static wchar_t g_iniPathW[MAX_PATH] = {0};
static FILETIME g_iniWriteTime = {};
static volatile LONG g_stopWorker = 0;
static HANDLE g_workerThread = nullptr;
static bool g_timerBegun = false;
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

static float IniFloat(const char* sec, const char* key, float def, const char* file)
{
    char buf[64] = {0};
    GetPrivateProfileStringA(sec, key, "", buf, sizeof(buf), file);
    if (buf[0] == 0) return def;
    float v = (float)atof(buf);
    return std::isfinite(v) ? v : def; // NaN/inf spellings fall back to default
}
static int IniInt(const char* sec, const char* key, int def, const char* file)
{
    char buf[64] = {0};
    GetPrivateProfileStringA(sec, key, "", buf, sizeof(buf), file);
    if (buf[0] == 0) return def;
    return atoi(buf);
}

static void LoadConfig()
{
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

    char path[MAX_PATH];
    WideToAcp(wpath, path, sizeof(path));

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

    g_cfg.bias             = IniFloat("graphics", "Bias",              g_cfg.bias, path);
    g_cfg.uiBias           = IniFloat("graphics", "UIBias",            g_cfg.uiBias, path);
    g_cfg.minTexSize       = IniInt  ("graphics", "MinTexSize",        g_cfg.minTexSize, path);
    g_cfg.nearest          = IniInt  ("graphics", "Nearest",           0, path) != 0;
    g_cfg.disableFog       = IniInt  ("graphics", "DisableFog",        0, path) != 0;
    g_cfg.disableLighting  = IniInt  ("graphics", "DisableLighting",   0, path) != 0;
    g_cfg.disableDither    = IniInt  ("graphics", "DisableDither",     1, path) != 0;
    g_cfg.disableSmoothing = IniInt  ("graphics", "DisableSmoothing",  1, path) != 0;
    g_cfg.disableMultisample = IniInt("graphics", "DisableMultisample",1, path) != 0;
    g_cfg.disableAniso     = IniInt  ("graphics", "DisableAniso",      1, path) != 0;
    g_cfg.cheapMips        = IniInt  ("graphics", "CheapMips",         1, path) != 0;
    g_cfg.samplerBias      = IniInt  ("graphics", "SamplerBias",       0, path) != 0;
    g_cfg.statsSec         = IniInt  ("graphics", "StatsSec",          5, path);
    g_cfg.biasLarge        = IniFloat("graphics", "BiasLarge",         g_cfg.biasLarge, path);
    g_cfg.largeTexSize     = IniInt  ("graphics", "LargeTexSize",      g_cfg.largeTexSize, path);
    g_cfg.disableMsaaClamp = IniInt  ("graphics", "DisableMsaaClamp",  1, path) != 0;
    g_cfg.adaptive         = IniInt  ("graphics", "Adaptive",          0, path) != 0;
    g_cfg.adaptiveMinFps   = IniFloat("graphics", "AdaptiveMinFps",    g_cfg.adaptiveMinFps, path);
    g_cfg.adaptiveMaxBias  = IniFloat("graphics", "AdaptiveMaxBias",   g_cfg.adaptiveMaxBias, path);

    // ---- network latency trim ----
    g_cfg.netEnabled       = IniInt  ("network", "Enabled",       1, path) != 0;
    g_cfg.netNoDelay       = IniInt  ("network", "NoDelay",       1, path) != 0;
    g_cfg.netTimerRes      = IniInt  ("network", "TimerRes",      1, path) != 0;
    g_cfg.netPriorityBoost = IniInt  ("network", "PriorityBoost", 0, path) != 0;
    g_cfg.netLogStats      = IniInt  ("network", "LogStats",      1, path) != 0;

    // ---- input stabilizer ----
    g_cfg.inEnabled        = IniInt  ("input", "Enabled",    1, path) != 0;
    g_cfg.inDeadzone       = IniInt  ("input", "Deadzone",   0, path);
    g_cfg.inSmooth         = IniFloat("input", "Smooth",     g_cfg.inSmooth, path);
    g_cfg.inSpikeClamp     = IniInt  ("input", "SpikeClamp", 0, path);
    g_cfg.inLogStats       = IniInt  ("input", "LogStats",   1, path) != 0;
    g_cfg.inCursorFilter   = IniInt  ("input", "CursorFilter", 1, path) != 0;
    g_cfg.inWmFilter       = IniInt  ("input", "WmFilter",   1, path) != 0;
    g_cfg.inCursorSnap     = IniInt  ("input", "CursorSnap", 400, path);
    g_cfg.inCursorResyncMs = IniInt  ("input", "CursorResyncMs", 600, path);
    g_cfg.inHGain          = IniFloat("input", "HGain",          g_cfg.inHGain, path);
    g_cfg.inVGain          = IniFloat("input", "VGain",          g_cfg.inVGain, path);
    g_cfg.inLowLatency     = IniInt  ("input", "LowLatency",     0, path) != 0;

    // sanitize (finite guards first: NaN comparisons are all false)
    if (!std::isfinite(g_cfg.bias)) g_cfg.bias = 2.25f;
    if (!std::isfinite(g_cfg.uiBias)) g_cfg.uiBias = 0.0f;
    if (!std::isfinite(g_cfg.biasLarge)) g_cfg.biasLarge = 2.75f;
    if (!std::isfinite(g_cfg.inSmooth)) g_cfg.inSmooth = 0.03f;
    if (!std::isfinite(g_cfg.adaptiveMinFps)) g_cfg.adaptiveMinFps = 50.0f;
    if (!std::isfinite(g_cfg.adaptiveMaxBias)) g_cfg.adaptiveMaxBias = 3.25f;
    if (!std::isfinite(g_cfg.inHGain) || g_cfg.inHGain <= 0.0f) g_cfg.inHGain = 1.0f;
    if (!std::isfinite(g_cfg.inVGain) || g_cfg.inVGain <= 0.0f) g_cfg.inVGain = 1.0f;
    if (g_cfg.bias < -2.0f) g_cfg.bias = -2.0f;
    if (g_cfg.bias > 4.0f)  g_cfg.bias = 4.0f;
    if (g_cfg.uiBias < -2.0f) g_cfg.uiBias = -2.0f;
    if (g_cfg.uiBias > 4.0f)  g_cfg.uiBias = 4.0f;
    if (g_cfg.minTexSize < 16)   g_cfg.minTexSize = 16;
    if (g_cfg.minTexSize > 8192) g_cfg.minTexSize = 8192;
    if (g_cfg.statsSec < 1)   g_cfg.statsSec = 1;
    if (g_cfg.statsSec > 60)  g_cfg.statsSec = 60;

    if (g_cfg.inDeadzone < 0)    g_cfg.inDeadzone = 0;
    if (g_cfg.inDeadzone > 64)   g_cfg.inDeadzone = 64;
    if (g_cfg.inSmooth < 0.0f)   g_cfg.inSmooth = 0.0f;
    if (g_cfg.inSmooth > 0.95f)  g_cfg.inSmooth = 0.95f;
    if (g_cfg.inSpikeClamp < 0)  g_cfg.inSpikeClamp = 0;
    if (g_cfg.inSpikeClamp > 4096) g_cfg.inSpikeClamp = 4096;
    if (g_cfg.inCursorSnap < 0)    g_cfg.inCursorSnap = 0;
    if (g_cfg.inCursorSnap > 8192) g_cfg.inCursorSnap = 8192;
    if (g_cfg.inCursorResyncMs < 0)    g_cfg.inCursorResyncMs = 0;
    if (g_cfg.inCursorResyncMs > 10000) g_cfg.inCursorResyncMs = 10000;

    if (g_cfg.biasLarge < -2.0f) g_cfg.biasLarge = -2.0f;
    if (g_cfg.biasLarge > 4.0f)  g_cfg.biasLarge = 4.0f;
    if (g_cfg.largeTexSize < 16)   g_cfg.largeTexSize = 16;
    if (g_cfg.largeTexSize > 16384) g_cfg.largeTexSize = 16384;
    if (g_cfg.largeTexSize < g_cfg.minTexSize) g_cfg.largeTexSize = g_cfg.minTexSize;
    if (g_cfg.adaptiveMinFps < 5.0f) g_cfg.adaptiveMinFps = 5.0f;
    if (g_cfg.adaptiveMinFps > 500.0f) g_cfg.adaptiveMinFps = 500.0f;
    if (g_cfg.adaptiveMaxBias < 0.0f) g_cfg.adaptiveMaxBias = 0.0f;
    if (g_cfg.adaptiveMaxBias > 4.0f) g_cfg.adaptiveMaxBias = 4.0f;
    if (g_cfg.adaptiveMaxBias < g_cfg.bias) g_cfg.adaptiveMaxBias = g_cfg.bias;
    if (g_cfg.inHGain < 0.1f) g_cfg.inHGain = 0.1f;
    if (g_cfg.inHGain > 4.0f) g_cfg.inHGain = 4.0f;
    if (g_cfg.inVGain < 0.1f) g_cfg.inVGain = 0.1f;
    if (g_cfg.inVGain > 4.0f) g_cfg.inVGain = 4.0f;

    Log("config loaded: bias=%.2f biasLarge=%.2f largeTex=%d msaaClamp=%d adaptive=%d adaptMinFps=%.0f adaptMaxBias=%.2f uiBias=%.2f minTex=%d nearest=%d fog=%d light=%d dither=%d smooth=%d msaa=%d aniso=%d cheapMips=%d samplerBias=%d stats=%ds",
        g_cfg.bias, g_cfg.biasLarge, g_cfg.largeTexSize, (int)g_cfg.disableMsaaClamp,
        (int)g_cfg.adaptive, (double)g_cfg.adaptiveMinFps, (double)g_cfg.adaptiveMaxBias,
        g_cfg.uiBias, g_cfg.minTexSize, (int)g_cfg.nearest,
        (int)g_cfg.disableFog, (int)g_cfg.disableLighting, (int)g_cfg.disableDither,
        (int)g_cfg.disableSmoothing, (int)g_cfg.disableMultisample,
        (int)g_cfg.disableAniso, (int)g_cfg.cheapMips, (int)g_cfg.samplerBias, g_cfg.statsSec);

    Log("network config: enabled=%d noDelay=%d timerRes=%d priorityBoost=%d logStats=%d",
        (int)g_cfg.netEnabled, (int)g_cfg.netNoDelay, (int)g_cfg.netTimerRes,
        (int)g_cfg.netPriorityBoost, (int)g_cfg.netLogStats);

    Log("input config: enabled=%d deadzone=%d smooth=%.2f spikeClamp=%d logStats=%d cursorFilter=%d wmFilter=%d snap=%d resyncMs=%d hGain=%.2f vGain=%.2f lowLatency=%d",
        (int)g_cfg.inEnabled, g_cfg.inDeadzone, g_cfg.inSmooth,
        g_cfg.inSpikeClamp, (int)g_cfg.inLogStats,
        (int)g_cfg.inCursorFilter, (int)g_cfg.inWmFilter,
        g_cfg.inCursorSnap, g_cfg.inCursorResyncMs,
        (double)g_cfg.inHGain, (double)g_cfg.inVGain, (int)g_cfg.inLowLatency);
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
        Log("GetSystemDirectoryA failed (%lu)", GetLastError());
        return;
    }
    strncat(sys, "\\dinput8.dll", MAX_PATH - strlen(sys) - 1);

    g_real = LoadLibraryA(sys);
    if (!g_real) {
        Log("LoadLibraryA(%s) failed (%lu)", sys, GetLastError());
        return;
    }

    g_DirectInput8Create  = (pDirectInput8Create)  GetProcAddress(g_real, "DirectInput8Create");
    g_DllCanUnloadNow     = (pDllCanUnloadNow)     GetProcAddress(g_real, "DllCanUnloadNow");
    g_DllGetClassObject   = (pDllGetClassObject)   GetProcAddress(g_real, "DllGetClassObject");
    g_DllRegisterServer   = (pDllRegisterServer)   GetProcAddress(g_real, "DllRegisterServer");
    g_DllUnregisterServer = (pDllUnregisterServer) GetProcAddress(g_real, "DllUnregisterServer");
    g_GetdfDIJoystick     = (pGetdfDIJoystick)     GetProcAddress(g_real, "GetdfDIJoystick");

    Log("proxy loaded real dinput8: %s", sys);
}

// Exported forwarders (no __declspec: exports.def controls names).
extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE hinst, DWORD ver, const IID* riid, void** out, IUnknown* outer)
{
    if (!g_DirectInput8Create) return E_FAIL;
    return g_DirectInput8Create(hinst, ver, riid, out, outer);
}
extern "C" HRESULT WINAPI DllCanUnloadNow()
{
    if (!g_DllCanUnloadNow) return S_FALSE;
    return g_DllCanUnloadNow();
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

static volatile LONG g_swaps        = 0;
static volatile LONG g_world        = 0;
static volatile LONG g_ui           = 0;
static volatile LONG g_aniso        = 0;
static volatile LONG g_mip          = 0;
static volatile LONG g_samplerBinds = 0;
static volatile LONG g_stateBlocked = 0;
static volatile LONG g_initState    = 0;
static volatile LONG g_largeTex     = 0;
static volatile LONG g_msaaClamped  = 0;
static volatile LONG g_msaaSeen     = 0;

// ---- hook bookkeeping ------------------------------------------------------
#define MAX_HOOKS 40
struct HookRec { char name[40]; void* target; void* detour; };
static HookRec          g_recs[MAX_HOOKS];
static int              g_recCount = 0;
static CRITICAL_SECTION g_hookCs;
static bool             g_hookCsInit = false;

static void* InstallNamed(const char* name, void* target, void* detour, void** orig);
static void* InstallByName(const char* name, void* target);

static bool IsBlocked(GLenum cap)
{
    if (g_cfg.disableFog       && cap == GL_FOG) return true;
    if (g_cfg.disableLighting  && cap == GL_LIGHTING) return true;
    if (g_cfg.disableDither    && cap == GL_DITHER) return true;
    if (g_cfg.disableSmoothing && (cap == GL_POLYGON_SMOOTH || cap == GL_LINE_SMOOTH || cap == GL_POINT_SMOOTH)) return true;
    if (g_cfg.disableMultisample && cap == GL_MULTISAMPLE) return true;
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

static void ApplyBias(GLenum target, GLsizei w, GLsizei h)
{
    if (w <= 0 || h <= 0) return;
    if (!BiasSupported(target)) return;

    int m = (w < h) ? w : h;
    bool large = (m >= g_cfg.largeTexSize);
    bool world = (m >= g_cfg.minTexSize);
    float b = large ? g_cfg.biasLarge : (world ? g_cfg.bias : g_cfg.uiBias);
    if (world) {
        long offM = InterlockedCompareExchange(&g_adaptOffsetMilli, 0, 0);
        b += (float)offM / 1000.0f;
    }
    if (!std::isfinite(b)) b = world ? g_cfg.bias : g_cfg.uiBias;
    if (b < -2.0f) b = -2.0f;
    if (b > 4.0f) b = 4.0f;

    PFN_glTexParameterf set = BiasSetFn();
    // Cube maps: parameters are per texture-object, so the base target
    // (GL_TEXTURE_CUBE_MAP via BiasTarget) is the correct parameter
    // target; face targets are only for image data calls.
    if (set) set(BiasTarget(target), GL_TEXTURE_LOD_BIAS, b);

    if (world) InterlockedIncrement(&g_world);
    else       InterlockedIncrement(&g_ui);
    if (large) { InterlockedIncrement(&g_largeTex); InterlockedIncrement(&g_largeTexTotal); }

    if (world && g_cfg.samplerBias) {
        // best effort: sampler objects override per-texture bias
    }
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

static void APIENTRY Detour_glTexParameterf(GLenum target, GLenum pname, GLfloat param)
{
    if (pname == GL_TEXTURE_MAX_ANISOTROPY_EXT && g_cfg.disableAniso) {
        param = 1.0f;
        InterlockedIncrement(&g_aniso);
    }
    o_glTexParameterf(target, pname, param);
}

static void APIENTRY Detour_glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    if (pname == GL_TEXTURE_MIN_FILTER) {
        if (g_cfg.nearest) {
            param = GL_NEAREST;
        } else if (g_cfg.cheapMips && param == GL_LINEAR_MIPMAP_LINEAR) {
            param = GL_LINEAR_MIPMAP_NEAREST;
            InterlockedIncrement(&g_mip);
        }
    } else if (pname == GL_TEXTURE_MAG_FILTER && g_cfg.nearest) {
        param = GL_NEAREST;
    } else if (pname == GL_TEXTURE_MAX_ANISOTROPY_EXT && g_cfg.disableAniso) {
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

static void APIENTRY Detour_glBindSampler(GLuint unit, GLuint sampler)
{
    if (sampler != 0) {
        InterlockedIncrement(&g_samplerBinds);
        if (g_cfg.samplerBias && o_glSamplerParameterf)
            o_glSamplerParameterf(sampler, GL_TEXTURE_LOD_BIAS, g_cfg.bias);
    }
    o_glBindSampler(unit, sampler);
}

static void APIENTRY Detour_glSamplerParameterf(GLuint sampler, GLenum pname, GLfloat param)
{
    if (pname == GL_TEXTURE_MAX_ANISOTROPY_EXT && g_cfg.disableAniso) {
        param = 1.0f;
        InterlockedIncrement(&g_aniso);
    }
    o_glSamplerParameterf(sampler, pname, param);
}

static void APIENTRY Detour_glSamplerParameteri(GLuint sampler, GLenum pname, GLint param)
{
    if (pname == GL_TEXTURE_MAX_ANISOTROPY_EXT && g_cfg.disableAniso) {
        param = 1;
        InterlockedIncrement(&g_aniso);
    }
    o_glSamplerParameteri(sampler, pname, param);
}

// ---- MSAA clamp: any multisample allocation above 1 sample becomes 1 ----
static GLsizei ClampSamples(GLsizei samples)
{
    if (samples > 1) {
        InterlockedIncrement(&g_msaaSeen);
        InterlockedIncrement(&g_msaaSeenTotal);
        if (g_cfg.disableMsaaClamp) {
            InterlockedIncrement(&g_msaaClamped);
            InterlockedIncrement(&g_msaaClampedTotal);
            return 1;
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
            void* d = (g_recs[i].target == target) ? g_recs[i].detour : nullptr;
            if (!d) Log("hook %s: second address %p ignored", name, target);
            LeaveCriticalSection(&g_hookCs);
            return d;
        }
    }

    void* result = nullptr;
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_OK || st == MH_ERROR_ALREADY_CREATED) {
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
    if (InterlockedExchange(&g_initState, 1) == 0 && o_glDisable) {
        if (g_cfg.disableFog)       o_glDisable(GL_FOG);
        if (g_cfg.disableLighting)  o_glDisable(GL_LIGHTING);
        if (g_cfg.disableDither)    o_glDisable(GL_DITHER);
        if (g_cfg.disableSmoothing) { o_glDisable(GL_POLYGON_SMOOTH); o_glDisable(GL_LINE_SMOOTH); o_glDisable(GL_POINT_SMOOTH); }
        if (g_cfg.disableMultisample) o_glDisable(GL_MULTISAMPLE);
        Log("initial GL state applied");
    }
    InterlockedIncrement(&g_swaps);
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
static DWORD g_lastRawTick = 0;
static bool g_rawDevLogged = false;

// Low-latency mode: raise the calling (host input-processing) thread once.
static void MaybeBoostInputThread()
{
    if (!g_cfg.inLowLatency) return;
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

    RAWINPUT* ri = (RAWINPUT*)pData;
    if (ri->header.dwType != RIM_TYPEMOUSE)
        return r;

    InterlockedIncrement(&g_rawMouse);
    RAWMOUSE* m = &ri->data.mouse;

    // Absolute coordinates are positions, not deltas: never touch them.
    // (Windows: MOUSE_MOVE_RELATIVE == 0, MOUSE_MOVE_ABSOLUTE == 0x0001)
    if (m->usFlags & MOUSE_MOVE_ABSOLUTE)
        return r;

    long dx = m->lLastX;
    long dy = m->lLastY;

    const long ax = (dx < 0) ? -dx : dx;
    const long ay = (dy < 0) ? -dy : dy;
    InterlockedExchangeAdd(&g_rawAbsSumX, ax);
    InterlockedExchangeAdd(&g_rawAbsSumY, ay);
    if (ax > g_rawMaxAbs) InterlockedExchange(&g_rawMaxAbs, ax);
    if (ay > g_rawMaxAbs) InterlockedExchange(&g_rawMaxAbs, ay);

    InputFilterCfg cfg;
    cfg.enabled    = g_cfg.inEnabled;
    cfg.deadzone   = g_cfg.inDeadzone;
    cfg.smooth     = g_cfg.inLowLatency ? 0.0f : g_cfg.inSmooth;
    cfg.spikeClamp = g_cfg.inSpikeClamp;
    cfg.gainX      = g_cfg.inHGain;
    cfg.gainY      = g_cfg.inVGain;

    DWORD nowTick = GetTickCount();
    unsigned long dtMs = g_lastRawTick ? (nowTick - g_lastRawTick) : 0;
    g_lastRawTick = nowTick;

    bool clamped = false, zeroed = false;
    if (FilterDelta(cfg, g_ifState, dx, dy, &clamped, &zeroed, dtMs)) {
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

// --- position filters (polled absolute positions) ---
static PosFilterState  g_cursorPosState;
static PosFilterState  g_wmPosState;
static PosFilterState  g_subPosState;
static CRITICAL_SECTION g_cursorPosCs;
static CRITICAL_SECTION g_wmPosCs;
static CRITICAL_SECTION g_subPosCs;
static bool g_posCsInit = false;

static InputFilterCfg MakeInputCfg()
{
    InputFilterCfg c;
    c.enabled    = g_cfg.inEnabled;
    c.deadzone   = g_cfg.inDeadzone;
    c.smooth     = g_cfg.inLowLatency ? 0.0f : g_cfg.inSmooth;
    c.spikeClamp = g_cfg.inSpikeClamp;
    c.gainX      = g_cfg.inHGain;
    c.gainY      = g_cfg.inVGain;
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

// --- WH_GETMESSAGE wrapping (diagnostic) ---
static HOOKPROC o_origGetMsg = nullptr;
static int g_wmMouseLog = 0;

static LRESULT CALLBACK WrappedGetMsgProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode >= 0 && lParam) {
        MSG* msg = (MSG*)lParam;
        if (msg->message == WM_MOUSEMOVE) {
            if (g_wmMouseLog < 30) {
                int cx = (short)LOWORD(msg->lParam);
                int cy = (short)HIWORD(msg->lParam);
                ++g_wmMouseLog;
                Log("WM_MOUSEMOVE[%d]: pt=(%ld,%ld) client=(%d,%d) hwnd=%p time=%lu wParam=0x%lX",
                    g_wmMouseLog, msg->pt.x, msg->pt.y, cx, cy, (void*)msg->hwnd,
                    (unsigned long)msg->time, (unsigned long)msg->wParam);
            }
            if (g_cfg.inEnabled && g_cfg.inWmFilter && g_posCsInit) {
                const long origX = msg->pt.x;
                const long origY = msg->pt.y;
                const long ox = origX - (long)(short)LOWORD(msg->lParam);
                const long oy = origY - (long)(short)HIWORD(msg->lParam);
                long fx = origX, fy = origY;
                int r;
                EnterCriticalSection(&g_wmPosCs);
                r = FilterPosition(MakeInputCfg(), g_wmPosState, origX, origY, fx, fy,
                                   GetTickCount(), g_cfg.inCursorSnap, g_cfg.inCursorResyncMs);
                LeaveCriticalSection(&g_wmPosCs);
                if (r == PF_FILTERED) InterlockedIncrement(&g_wmFiltered);
                if (r == PF_SNAPPED)  InterlockedIncrement(&g_wmSnapped);
                if (fx != origX || fy != origY) {
                    msg->pt.x = fx;
                    msg->pt.y = fy;
                    long ncx = fx - ox;
                    long ncy = fy - oy;
                    msg->lParam = MAKELPARAM(LOWORD(ncx), LOWORD(ncy));
                }
            }
        }
    }
    return o_origGetMsg(nCode, wParam, lParam);
}

static const char* HookTypeName(int id)
{
    switch (id) {
        case WH_JOURNALRECORD:   return "WH_JOURNALRECORD";
        case WH_JOURNALPLAYBACK: return "WH_JOURNALPLAYBACK";
        case WH_KEYBOARD:        return "WH_KEYBOARD";
        case WH_GETMESSAGE:      return "WH_GETMESSAGE";
        case WH_CALLWNDPROC:     return "WH_CALLWNDPROC";
        case WH_CBT:             return "WH_CBT";
        case WH_SYSMSGFILTER:    return "WH_SYSMSGFILTER";
        case WH_MOUSE:           return "WH_MOUSE";
        case WH_HARDWARE:        return "WH_HARDWARE";
        case WH_DEBUG:           return "WH_DEBUG";
        case WH_SHELL:           return "WH_SHELL";
        case WH_FOREGROUNDIDLE:  return "WH_FOREGROUNDIDLE";
        case WH_CALLWNDPROCRET:  return "WH_CALLWNDPROCRET";
        case WH_KEYBOARD_LL:     return "WH_KEYBOARD_LL";
        case WH_MOUSE_LL:        return "WH_MOUSE_LL";
        default:                 return "?";
    }
}

static HHOOK WINAPI Detour_SetWindowsHookExW(int idHook, HOOKPROC lpfn, HINSTANCE hMod, DWORD dwThreadId)
{
    InterlockedIncrement(&g_hookExCalls);
    Log("SetWindowsHookExW: idHook=%d(%s) lpfn=%p hMod=%p thread=%lu",
        idHook, HookTypeName(idHook), (void*)lpfn, (void*)hMod, (unsigned long)dwThreadId);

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
    // Pointer-lock warps land here: resync the position filter to the warp
    // target so the next poll measures movement from the new origin.
    if (g_cfg.inEnabled && g_cfg.inCursorFilter && g_posCsInit) {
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
    if (r && pt && g_cfg.inEnabled && g_cfg.inCursorFilter && g_posCsInit) {
        // Only the Qt platform plugin polls the cursor for aim tracking.
        if (CallerIsQWindows(__builtin_return_address(0))) {
            long fx = pt->x, fy = pt->y;
            int fr;
            EnterCriticalSection(&g_cursorPosCs);
            fr = FilterPosition(MakeInputCfg(), g_cursorPosState, (long)pt->x, (long)pt->y,
                                fx, fy, GetTickCount(),
                                g_cfg.inCursorSnap, g_cfg.inCursorResyncMs);
            LeaveCriticalSection(&g_cursorPosCs);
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
struct SubWin { HWND h; WNDPROC orig; };
static SubWin g_sub[64];
static int g_subCount = 0;

static LRESULT CALLBACK SubclassProc(HWND h, UINT msg, WPARAM w, LPARAM l)
{
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        MaybeBoostInputThread();
        InterlockedIncrement(&g_keyDowns);
    } else if (msg == WM_INPUT) {
        MaybeBoostInputThread();
        InterlockedIncrement(&g_wmInput);
    }
    if (msg == WM_MOUSEMOVE) {
        int cx = (short)LOWORD(l);
        int cy = (short)HIWORD(l);
        POINT scr = {cx, cy};
        ClientToScreen(h, &scr);
        if (g_wmMouseLog < 30) {
            ++g_wmMouseLog;
            Log("SUBCLASS WM_MOUSEMOVE[%d]: hwnd=%p client=(%d,%d) screen=(%ld,%ld) wParam=0x%lX",
                g_wmMouseLog, (void*)h, cx, cy, scr.x, scr.y, (unsigned long)w);
        }
        if (g_cfg.inEnabled && g_cfg.inWmFilter && g_posCsInit) {
            long fx = scr.x, fy = scr.y;
            int r;
            EnterCriticalSection(&g_subPosCs);
            r = FilterPosition(MakeInputCfg(), g_subPosState, (long)scr.x, (long)scr.y,
                               fx, fy, GetTickCount(),
                               g_cfg.inCursorSnap, g_cfg.inCursorResyncMs);
            LeaveCriticalSection(&g_subPosCs);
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
    for (int i = 0; i < g_subCount; ++i)
        if (g_sub[i].h == h) { orig = g_sub[i].orig; break; }
    return orig ? CallWindowProc(orig, h, msg, w, l) : DefWindowProc(h, msg, w, l);
}

static void TrySubclass(HWND h)
{
    for (int i = 0; i < g_subCount; ++i)
        if (g_sub[i].h == h) return;
    if (g_subCount >= 64) return;

    WNDPROC orig = (WNDPROC)SetWindowLongPtr(h, GWLP_WNDPROC, (LONG_PTR)&SubclassProc);
    if (orig) {
        g_sub[g_subCount].h = h;
        g_sub[g_subCount].orig = orig;
        ++g_subCount;
        Log("subclassed hwnd=%p", (void*)h);
    }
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
    if (g_subCount != s_lastCount) {
        s_lastCount = g_subCount;
        Log("window subclassing attempted; count=%d", g_subCount);
    }
}

static void InstallInputHooks()
{
    if (!g_posCsInit) {
        InitializeCriticalSection(&g_cursorPosCs);
        InitializeCriticalSection(&g_wmPosCs);
        InitializeCriticalSection(&g_subPosCs);
        g_posCsInit = true;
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

static PFN_connect    o_connect    = nullptr;
static PFN_WSAConnect o_WSAConnect = nullptr;
static PFN_send       o_send       = nullptr;
static PFN_WSASend    o_WSASend    = nullptr;
static PFN_setsockopt o_setsockopt = nullptr;
static PFN_getsockopt o_getsockopt = nullptr;
static volatile LONG g_nodelayFailLogged = 0;

static volatile LONG g_netConnects = 0;
static volatile LONG g_netSends    = 0;
static volatile LONG g_netSmall    = 0;
static volatile LONG g_netNoDelayApplied = 0;

static void NetApplyNoDelay(SOCKET s)
{
    if (!g_cfg.netEnabled || !g_cfg.netNoDelay || !o_setsockopt || s == INVALID_SOCKET)
        return;
    int one = 1;
    if (o_setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one)) == 0) {
        InterlockedIncrement(&g_netNoDelayApplied);
    } else if (InterlockedExchange(&g_nodelayFailLogged, 1) == 0) {
        int err = WSAGetLastError();
        int type = -1, tlen = (int)sizeof(type);
        if (o_getsockopt)
            o_getsockopt(s, 0xFFFF /*SOL_SOCKET*/, 0x1003 /*SO_TYPE*/, (char*)&type, &tlen);
        Log("nodelay not applied (setsockopt err=%d socketType=%d; 1=stream 2=dgram)", err, type);
    }
}

static int WSAAPI Detour_connect(SOCKET s, const struct sockaddr* name, int namelen)
{
    int r = o_connect(s, name, namelen);
    int err = (r == 0) ? 0 : WSAGetLastError();
    if (r == 0 || err == WSAEWOULDBLOCK) {
        InterlockedIncrement(&g_netConnects);
        NetApplyNoDelay(s);
    }
    WSASetLastError(err);
    return r;
}

static int WSAAPI Detour_WSAConnect(SOCKET s, const struct sockaddr* name, int namelen,
                                    LPWSABUF lpCallerData, LPWSABUF lpCalleeData,
                                    LPQOS lpSQOS, LPQOS lpGQOS)
{
    int r = o_WSAConnect(s, name, namelen, lpCallerData, lpCalleeData, lpSQOS, lpGQOS);
    int err = (r == 0) ? 0 : WSAGetLastError();
    if (r == 0 || err == WSAEWOULDBLOCK) {
        InterlockedIncrement(&g_netConnects);
        NetApplyNoDelay(s);
    }
    WSASetLastError(err);
    return r;
}

static int WSAAPI Detour_send(SOCKET s, const char* buf, int len, int flags)
{
    InterlockedIncrement(&g_netSends);
    if (len > 0 && len < 256) InterlockedIncrement(&g_netSmall);
    return o_send(s, buf, len, flags);
}

static int WSAAPI Detour_WSASend(SOCKET s, LPWSABUF lpBuffers, DWORD dwBufferCount,
                                 LPDWORD lpNumberOfBytesSent, DWORD dwFlags,
                                 LPWSAOVERLAPPED lpOverlapped,
                                 LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine)
{
    InterlockedIncrement(&g_netSends);
    long total = 0;
    if (lpBuffers && dwBufferCount > 0) {
        DWORD n = dwBufferCount < 16 ? dwBufferCount : 16;
        for (DWORD i = 0; i < n; ++i) total += (long)lpBuffers[i].len;
    }
    if (total > 0 && total < 256) InterlockedIncrement(&g_netSmall);
    return o_WSASend(s, lpBuffers, dwBufferCount, lpNumberOfBytesSent, dwFlags, lpOverlapped, lpCompletionRoutine);
}

static void InstallNetworkHooks()
{
    if (!g_cfg.netEnabled) {
        Log("network hooks skipped (network Enabled=0)");
        return;
    }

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

    if (pc)  InstallNamed("connect", pc, (void*)&Detour_connect, (void**)&o_connect);
    if (pwc) InstallNamed("WSAConnect", pwc, (void*)&Detour_WSAConnect, (void**)&o_WSAConnect);
    if (ps)  InstallNamed("send", ps, (void*)&Detour_send, (void**)&o_send);
    if (pws) InstallNamed("WSASend", pws, (void*)&Detour_WSASend, (void**)&o_WSASend);

    Log("network hooks: connect=%p WSAConnect=%p send=%p WSASend=%p setsockopt=%p",
        pc, pwc, ps, pws, o_setsockopt);
}

static void InstallGLHooks(HMODULE gl)
{
    void* swap = (void*)GetProcAddress(gl, "wglSwapBuffers");
    void* gpa  = (void*)GetProcAddress(gl, "wglGetProcAddress");
    o_glDisable = (PFN_glDisable)GetProcAddress(gl, "glDisable");

    // export thunks first (glTexParameterf must exist before ApplyBias runs)
    InstallByName("glTexParameterf",        (void*)GetProcAddress(gl, "glTexParameterf"));
    InstallByName("glTexParameteri",        (void*)GetProcAddress(gl, "glTexParameteri"));
    InstallByName("glEnable",               (void*)GetProcAddress(gl, "glEnable"));
    InstallByName("glTexImage2D",           (void*)GetProcAddress(gl, "glTexImage2D"));
    InstallByName("glRenderbufferStorageMultisample", (void*)GetProcAddress(gl, "glRenderbufferStorageMultisample"));
    InstallByName("glTexImage2DMultisample",          (void*)GetProcAddress(gl, "glTexImage2DMultisample"));

    if (gpa) InstallNamed("wglGetProcAddress", gpa, (void*)&Detour_wglGetProcAddress, (void**)&o_wglGetProcAddress);
    if (swap) InstallNamed("wglSwapBuffers", swap, (void*)&Detour_wglSwapBuffers, (void**)&o_wglSwapBuffers);

    Log("GL hooks installed (bind-free v3): swap=%p gpa=%p tex2d=%p storage=%p comp=%p",
        swap, gpa, o_glTexImage2D, o_glTexStorage2D, o_glCompressedTexImage2D);
}

static void RotateLogIfOversized()
{
    wchar_t wp[MAX_PATH];
    if (!SiblingPathW(L"XAdyoGraphico.log", wp, MAX_PATH)) return;
    HANDLE h = CreateFileW(wp, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz = {};
    bool big = GetFileSizeEx(h, &sz) && sz.QuadPart > 1024 * 1024;
    CloseHandle(h); // close BEFORE delete so rotation can succeed
    if (big) DeleteFileW(wp);
}

static void ApplyTimerPriority()
{
    if (g_cfg.netTimerRes && !g_timerBegun) {
        UINT tr = timeBeginPeriod(1);
        g_timerBegun = true;
        Log("timeBeginPeriod(1) -> %u", (unsigned)tr);
    } else if (!g_cfg.netTimerRes && g_timerBegun) {
        timeEndPeriod(1);
        g_timerBegun = false;
        Log("timeEndPeriod(1)");
    }
    if (g_cfg.netPriorityBoost) {
        BOOL ok = SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
        Log("SetPriorityClass(HIGH) -> %d (err=%lu)", (int)ok, GetLastError());
    }
}

static void CheckIniReload()
{
    if (!g_iniPathW[0] || g_stopWorker) return;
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
        "  \"product\": \"T1HAA Graphics Boost\",\n"
        "  \"version\": \"1.0.5\",\n"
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
        "  \"adaptOffset\": %.2f\n"
        "}\n",
        (unsigned long)GetCurrentProcessId(), secs,
        (long)g_sessSamples, (long)act, avg,
        (double)g_sessMaxFpsTenths / 10.0,
        (long)(g_swaps - g_sessStartSwaps),
        (long)g_world, (long)g_ui,
        (long)g_largeTexTotal, (long)g_msaaSeenTotal, (long)g_msaaClampedTotal,
        (double)InterlockedCompareExchange(&g_adaptOffsetMilli, 0, 0) / 1000.0);
    if (n <= 0) return;
    if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
    HANDLE h = CreateFileW(wp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w = 0;
    WriteFile(h, buf, (DWORD)n, &w, nullptr);
    CloseHandle(h);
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

    // Install input hooks before GL init: aiming input starts earlier.
    InstallInputHooks();
    InstallNetworkHooks();

    // Wait for the OpenGL module. Early, tight polling so wglGetProcAddress is
    // hooked before the emulator resolves its GL entry points.
    for (int i = 0; i < 6000 && !g_gl; ++i) {
        g_gl = GetModuleHandleA("opengl32.dll");
        if (!g_gl) Sleep(i < 3000 ? 1 : 20);
    }
    if (!g_gl) {
        Log("opengl32.dll never loaded; GL hooks skipped");
    } else {
        char mod[MAX_PATH] = {0};
        GetModuleFileNameA(g_gl, mod, MAX_PATH);
        Log("opengl32 module: %s", mod);
        InstallGLHooks(g_gl);
    }

    SubclassAllOwnWindows();   // diagnostic window-proc tap (also periodic below)
    DWORD lastSubclassTick = GetTickCount();
    int iniChunkCounter = 0;

    DWORD last = GetTickCount();
    LONG  lastSwaps = 0;
    for (;;) {
        {
            DWORD remain = (DWORD)g_cfg.statsSec * 1000;
            while (remain > 0 && !g_stopWorker) {
                DWORD c = remain > 500 ? 500 : remain;
                Sleep(c);
                remain -= c;
                // LowLatency: check INI file every ~2s instead of 500ms to
                // keep the background thread off the input path.
                if (++iniChunkCounter >= (g_cfg.inLowLatency ? 4 : 1)) {
                    iniChunkCounter = 0;
                    CheckIniReload();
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

        InterlockedIncrement(&g_sessSamples);
        if (deltaSwaps > 0) {
            LONG ft = (LONG)(fps * 10.0 + 0.5);
            InterlockedIncrement(&g_sessActive);
            InterlockedExchangeAdd(&g_sessFpsTenths, ft);
            if (ft > g_sessMaxFpsTenths) g_sessMaxFpsTenths = ft;
        }
        {
            long offM = InterlockedCompareExchange(&g_adaptOffsetMilli, 0, 0);
            if (g_cfg.adaptive && deltaSwaps > 0) {
                if (fps < (double)g_cfg.adaptiveMinFps) {
                    long mx = (long)((g_cfg.adaptiveMaxBias - g_cfg.bias) * 1000.0f);
                    if (mx < 0) mx = 0;
                    offM += 250; if (offM > mx) offM = mx;
                } else if (fps > (double)g_cfg.adaptiveMinFps * 1.8 && offM > 0) {
                    offM -= 250; if (offM < 0) offM = 0;
                }
                InterlockedExchange(&g_adaptOffsetMilli, offM);
            }
        }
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

        Log("stats: fps=%.1f swaps=%ld worldTex=%ld uiTex=%ld largeTex=%ld msaaSeen=%ld msaaClamped=%ld aniso=%ld cheapMips=%ld samplerBinds=%ld blockedEnables=%ld gapP95Ms=%ld adaptOff=%.3f",
            fps, (long)swaps, (long)g_world, (long)g_ui, (long)lrg, (long)mss, (long)msc,
            (long)g_aniso, (long)g_mip, (long)g_samplerBinds, (long)g_stateBlocked,
            (long)gapP95, (double)adaptOffNow);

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

        if (g_cfg.netLogStats) {
            LONG nconn = InterlockedExchange(&g_netConnects, 0);
            LONG nsends = InterlockedExchange(&g_netSends, 0);
            LONG nsmall = InterlockedExchange(&g_netSmall, 0);
            LONG nnd = InterlockedExchange(&g_netNoDelayApplied, 0);
            LONG gap = InterlockedExchange(&g_maxFrameGapMs, 0);
            Log("net: connects=%ld sends=%ld smallSends=%ld nodelayApplied=%ld maxFrameGapMs=%ld",
                (long)nconn, (long)nsends, (long)nsmall, (long)nnd, (long)gap);
        }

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

        Log("===== T1HAA GRAPHICS BOOST v1.0.5 (by tx14) =====");
        Log("loaded into pid=%lu", (unsigned long)GetCurrentProcessId());

        InitProxy();
        g_workerThread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    } else if (reason == DLL_PROCESS_DETACH) {
        InterlockedExchange(&g_stopWorker, 1);
        if (g_workerThread) {
            WaitForSingleObject(g_workerThread, 3000);
            CloseHandle(g_workerThread);
            g_workerThread = nullptr;
        }
        WriteSessionJson();
        for (int i = 0; i < g_subCount; ++i) {
            if (g_sub[i].h && IsWindow(g_sub[i].h))
                SetWindowLongPtr(g_sub[i].h, GWLP_WNDPROC, (LONG_PTR)g_sub[i].orig);
        }
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        if (g_timerBegun) { timeEndPeriod(1); g_timerBegun = false; }
        if (g_posCsInit) {
            DeleteCriticalSection(&g_cursorPosCs);
            DeleteCriticalSection(&g_wmPosCs);
            DeleteCriticalSection(&g_subPosCs);
            g_posCsInit = false;
        }
        if (g_hookCsInit) { DeleteCriticalSection(&g_hookCs); g_hookCsInit = false; }
    }
    return TRUE;
}
