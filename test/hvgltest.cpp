// Synthetic Phase 0 hit-verification harness: loads the mod, starts a real
// 15s measurement in-process (IDC_MEAS_START), then swaps black/red/white
// frames through the hooked wglSwapBuffers so HitVerifyCaptureGL reads the
// center ROI. Expected log evidence in XAdyoGraphico.log:
//   hitverify: armed roi=160 minCount=20
//   hitverify: HIT red=<lots> ...      (black -> red)
//   hitverify: HIT white=<lots> ...    (-> white)
//   hitverify[cancel]: frames>0 shots=0 pulses>=2 dedup>=2
#include <windows.h>
#include <GL/gl.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <string>
#include <vector>

extern "C" {
HGLRC WINAPI wglCreateContext(HDC);
BOOL  WINAPI wglMakeCurrent(HDC, HGLRC);
BOOL  WINAPI wglSwapBuffers(HDC);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProc(h, m, w, l);
}

static void Pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    while (GetTickCount() < end) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(5);
    }
}

int main(int argc, char** argv)
{
    WNDCLASSA wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "xaHvTest";
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowA("xaHvTest", "xaHvTest", WS_OVERLAPPEDWINDOW,
                              50, 50, 340, 260, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) { printf("CreateWindow failed\n"); return 1; }

    HDC dc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    int pf = ChoosePixelFormat(dc, &pfd);
    if (!pf || !SetPixelFormat(dc, pf, &pfd)) { printf("pixel format failed\n"); return 1; }

    HGLRC rc = wglCreateContext(dc);
    if (!rc || !wglMakeCurrent(dc, rc)) { printf("context failed\n"); return 1; }

    // Load the rebuilt mod (it starts its own GUI + hooks + worker).
    // Path: argv[1], else ..\dinput8.dll (LoadLibrary relative paths resolve
    // against the executable's folder, i.e. test\..\ = project root).
    const char* dllPath = (argc > 1) ? argv[1] : "..\\dinput8.dll";
    // HitVerify is shipped OFF; enable it in the INI beside the DLL for this
    // run only, restoring the previous value at the end.
    char iniPath[MAX_PATH] = {};
    {
        const char* ds = strrchr(dllPath, '\\');
        if (ds && dllPath[1] == ':') snprintf(iniPath, sizeof(iniPath), "%.*s\\tx14Graphico.ini", (int)(ds - dllPath), dllPath);
        else {
            char exePath[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, exePath, MAX_PATH);
            char* es = strrchr(exePath, '\\');
            if (es) *es = 0;
            snprintf(iniPath, sizeof(iniPath), "%s\\..\\tx14Graphico.ini", exePath);
        }
    }
    const int prevHv = GetPrivateProfileIntA("calibration", "HitVerify", 0, iniPath);
    WritePrivateProfileStringA("calibration", "HitVerify", "1", iniPath);
    HMODULE mod = LoadLibraryA(dllPath);
    if (!mod && argc == 1) { dllPath = ".\\dinput8.dll"; mod = LoadLibraryA(dllPath); }
    printf("LoadLibrary(mod %s) = %p (err %lu)\n", dllPath, (void*)mod, GetLastError());
    if (!mod) { printf("HVGLTEST: FAIL (could not load mod DLL)\n"); return 1; }
    Sleep(800);

    HWND gui = FindWindowW(L"Tx14AimCalibrationWindow", nullptr);
    printf("gui=%p\n", (void*)gui);
    if (!gui) { printf("FAIL: GUI window not found\n"); return 1; }

    // Start the measurement (IDC_MEAS_START = 2003; same as guitest does).
    PostMessageW(gui, WM_COMMAND, 2003, 0);
    Pump(300);
    ShowWindow(hwnd, SW_SHOW);

    // Clear + one hooked swap, spaced >33ms so every frame is sampled.
    auto frames = [&](float r, float g, float b, int n) {
        for (int i = 0; i < n; ++i) {
            glViewport(0, 0, 320, 240);
            glClearColor(r, g, b, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            wglSwapBuffers(dc); // hooked: ROI read happens here (before swap)
            Pump(60);
        }
    };

    frames(0.0f, 0.0f, 0.0f, 3); // baseline (first sample initializes prev)
    frames(1.0f, 0.0f, 0.0f, 3); // black -> red: expect HIT red
    frames(0.0f, 0.0f, 0.0f, 2); // red gone: no new red
    frames(1.0f, 1.0f, 1.0f, 3); // -> white: expect HIT white

    // Cancel early via the toggle path (WM_USER+1 while measuring).
    PostMessageW(gui, WM_USER + 1, 0, 0);
    Pump(400);

    // Verify evidence in the mod log beside the DLL (last hitverify[cancel]: line).
    bool ok = false;
    {
        wchar_t logPath[MAX_PATH] = {};
        DWORD n = GetModuleFileNameW(mod, logPath, MAX_PATH);
        wchar_t* s = n ? wcsrchr(logPath, L'\\') : nullptr;
        if (s) {
            size_t rem = MAX_PATH - (size_t)(s + 1 - logPath);
            wcscpy_s(s + 1, rem, L"XAdyoGraphico.log");
            HANDLE h = CreateFileW(logPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER sz = {};
                if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart <= 4 * 1024 * 1024) {
                    std::string data((size_t)sz.QuadPart, '\0');
                    DWORD rd = 0;
                    if (ReadFile(h, &data[0], (DWORD)data.size(), &rd, nullptr) && rd == data.size()) {
                        const char* label = "hitverify[cancel]:";
                        const char* p = data.c_str();
                        const char* hit = nullptr;
                        while (true) {
                            const char* f = strstr(p, label);
                            if (!f) break;
                            hit = f;
                            p = f + strlen(label);
                        }
                        std::vector<unsigned long long> nums;
                        if (hit) {
                            const char* q = hit + strlen(label);
                            while (nums.size() < 5 && *q) {
                                while (*q && !std::isdigit((unsigned char)*q)) ++q;
                                if (!*q) break;
                                char* end = nullptr;
                                nums.push_back(std::strtoull(q, &end, 10));
                                q = end;
                            }
                        }
                        if (nums.size() >= 5) {
                            ok = (nums[0] > 0 && nums[2] >= 2 && nums[3] >= 2);
                            printf("log evidence: frames=%llu pulses=%llu dedup=%llu (expect >0/>=2/>=2)\n",
                                   nums[0], nums[2], nums[3]);
                        } else {
                            printf("log evidence: hitverify[cancel] summary not found/incomplete\n");
                        }
                    }
                }
                CloseHandle(h);
            }
        }
    }
    WritePrivateProfileStringA("calibration", "HitVerify", prevHv ? "1" : "0", iniPath); // restore shipped value
    printf(ok ? "HVGLTEST: PASS\n" : "HVGLTEST: FAIL\n");
    fflush(stdout);
    return ok ? 0 : 2;
}
