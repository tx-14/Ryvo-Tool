// Minimal WGL test harness to verify the dinput8 proxy installs GL hooks
// and applies the v3 selective bias / state changes.
#include <windows.h>
#include <GL/gl.h>
#include <cstdio>
#include <cstring>

extern "C" {
HGLRC WINAPI wglCreateContext(HDC);
BOOL  WINAPI wglMakeCurrent(HDC, HGLRC);
BOOL  WINAPI wglDeleteContext(HGLRC);
BOOL  WINAPI wglSwapBuffers(HDC);
PROC  WINAPI wglGetProcAddress(LPCSTR);
}

#ifndef GL_TEXTURE_LOD_BIAS
#define GL_TEXTURE_LOD_BIAS 0x8501
#endif
#ifndef GL_TEXTURE_BASE_LEVEL
#define GL_TEXTURE_BASE_LEVEL 0x813C
#endif
#ifndef GL_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE
#endif
#ifndef GL_LINEAR_MIPMAP_NEAREST
#define GL_LINEAR_MIPMAP_NEAREST 0x2701
#endif
#ifndef GL_LINEAR_MIPMAP_LINEAR
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#endif

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProc(h, m, w, l);
}

static float GetBias(GLuint tex)
{
    glBindTexture(GL_TEXTURE_2D, tex);
    GLfloat v = -99.0f;
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, &v);
    return v;
}

int main(int argc, char** argv)
{
    WNDCLASSA wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "xaGLTest";
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowA("xaGLTest", "xaGLTest", WS_OVERLAPPEDWINDOW,
                              50, 50, 320, 240, nullptr, nullptr, wc.hInstance, nullptr);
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

    printf("GL_RENDERER: %s\n", glGetString(GL_RENDERER));
    printf("GL_VERSION : %s\n", glGetString(GL_VERSION));

    // Load the rebuilt mod into this process (emulates the game loading it).
    // Path: argv[1], else ..\dinput8.dll (LoadLibrary relative paths resolve
    // against the executable's folder, i.e. test\..\ = project root).
    const char* dllPath = (argc > 1) ? argv[1] : "..\\dinput8.dll";
    HMODULE mod = LoadLibraryA(dllPath);
    if (!mod && argc == 1) { dllPath = ".\\dinput8.dll"; mod = LoadLibraryA(dllPath); }
    printf("LoadLibrary(mod %s) = %p (err %lu)\n", dllPath, (void*)mod, GetLastError());
    if (!mod) { printf("RESULT: FAIL (could not load mod DLL)\n"); return 1; }
    Sleep(600); // let the worker install its hooks

    // --- small texture (UI) must stay sharp (bias 0) -----------------------
    GLuint small = 0;
    glGenTextures(1, &small);
    glBindTexture(GL_TEXTURE_2D, small);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    // --- large texture (world) must get Bias ------------------------------
    GLuint large = 0;
    glGenTextures(1, &large);
    glBindTexture(GL_TEXTURE_2D, large);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    float bSmall = GetBias(small);
    float bLarge = GetBias(large);

    // --- anisotropic filtering clamp --------------------------------------
    glBindTexture(GL_TEXTURE_2D, large);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8.0f);
    GLfloat aniso = -1.0f;
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, &aniso);

    // --- trilinear -> bilinear mips ---------------------------------------
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    GLint minFilter = -1;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &minFilter);

    // --- huge texture (large tier) must get BiasLarge -----------------------
    GLuint huge = 0;
    glGenTextures(1, &huge);
    glBindTexture(GL_TEXTURE_2D, huge);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1024, 1024, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    float bHuge = GetBias(huge);

    // --- translator-style reapply: setting LOD_BIAS=0 must be forced back ---
    float bForced = -999.0f;
    {
        glBindTexture(GL_TEXTURE_2D, huge);
        glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, 0.0f);
        glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, &bForced); // no rebind: read the forced value back
    }
    printf("VERIFY: forced_param_bias=%.2f (expect 2.00: param reset overridden)\n", bForced);

    // --- base-level forcing on a mipmapped texture ---
    GLint baseLvl = -1;
    {
        GLuint mipTex = 0;
        glGenTextures(1, &mipTex);
        glBindTexture(GL_TEXTURE_2D, mipTex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA, 128, 128, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexImage2D(GL_TEXTURE_2D, 2, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, mipTex); // first post-upload bind: bind detour must force BASE_LEVEL=2 (world tier)
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, &baseLvl);
        printf("VERIFY: base_level=%d (expect 2 on mipmapped world texture)\n", (int)baseLvl);
        glDeleteTextures(1, &mipTex);
    }

    // --- MSAA clamp (soft: needs GL3/ARB pointers via wglGetProcAddress) ----
    int msaaSamples = -2; // -2 = skipped, otherwise clamped samples value
    {
        typedef void (APIENTRY *PFN_rbms)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
        typedef void (APIENTRY *PFN_genrb)(GLsizei, GLuint*);
        typedef void (APIENTRY *PFN_bindrb)(GLenum, GLuint);
        typedef void (APIENTRY *PFN_getrb)(GLenum, GLenum, GLint*);
        PFN_rbms  p_rbms  = (PFN_rbms)wglGetProcAddress("glRenderbufferStorageMultisampleEXT");
        PFN_genrb p_gen   = (PFN_genrb)wglGetProcAddress("glGenRenderbuffersEXT");
        PFN_bindrb p_bind = (PFN_bindrb)wglGetProcAddress("glBindRenderbufferEXT");
        PFN_getrb p_get   = (PFN_getrb)wglGetProcAddress("glGetRenderbufferParameterivEXT");
        if (p_rbms && p_gen && p_bind && p_get) {
            const GLenum GL_RENDERBUFFER_T = 0x8D41;
            const GLenum GL_RENDERBUFFER_SAMPLES = 0x8CAB;
            GLuint rb = 0;
            p_gen(1, &rb);
            printf("msaa-check: rb=%u errAfterGen=0x%X\n", rb, (unsigned)glGetError());
            p_bind(GL_RENDERBUFFER_T, rb);
            printf("msaa-check: errAfterBind=0x%X\n", (unsigned)glGetError());
            p_rbms(GL_RENDERBUFFER_T, 4, 0x1908 /*GL_RGBA*/, 64, 64);
            printf("msaa-check: errAfterStorage=0x%X\n", (unsigned)glGetError());
            GLint s = -1;
            p_get(GL_RENDERBUFFER_T, GL_RENDERBUFFER_SAMPLES, &s);
            printf("msaa-check: errAfterGet=0x%X\n", (unsigned)glGetError());
            msaaSamples = s;
        } else {
            printf("msaa-check: pointers rbms=%p gen=%p bind=%p get=%p\n",
                   (void*)p_rbms, (void*)p_gen, (void*)p_bind, (void*)p_get);
        }
    }

    // --- TCP_NODELAY applied by the mod's connect hook (dynamic ws2_32) -----
    int noDelayVal = -1;
    {
        HMODULE w = GetModuleHandleA("ws2_32.dll");
        if (!w) w = LoadLibraryA("ws2_32.dll");
        if (w) {
            typedef int (WINAPI *PFN_WSAStartup)(unsigned short, void*);
            typedef unsigned long long (WINAPI *PFN_socket)(int, int, int);
            typedef int (WINAPI *PFN_bind)(unsigned long long, const void*, int);
            typedef int (WINAPI *PFN_listen)(unsigned long long, int);
            typedef int (WINAPI *PFN_connect)(unsigned long long, const void*, int);
            typedef int (WINAPI *PFN_getsockopt)(unsigned long long, int, int, char*, int*);
            typedef int (WINAPI *PFN_closes)(unsigned long long);
            PFN_WSAStartup p_start = (PFN_WSAStartup)GetProcAddress(w, "WSAStartup");
            PFN_socket p_sock = (PFN_socket)GetProcAddress(w, "socket");
            PFN_bind p_bind2 = (PFN_bind)GetProcAddress(w, "bind");
            PFN_listen p_list = (PFN_listen)GetProcAddress(w, "listen");
            PFN_connect p_conn = (PFN_connect)GetProcAddress(w, "connect");
            PFN_getsockopt p_gso = (PFN_getsockopt)GetProcAddress(w, "getsockopt");
            PFN_closes p_close = (PFN_closes)GetProcAddress(w, "closesocket");
            struct SockAddrIn { unsigned short family; unsigned short port; unsigned long addr; char zero[8]; };
            char wsabuf[512];
            if (p_start && p_sock && p_bind2 && p_list && p_conn && p_gso && p_close &&
                p_start(0x0202, wsabuf) == 0) {
                unsigned long long srv = p_sock(2, 1, 6);
                SockAddrIn sa = {}; sa.family = 2; sa.port = 0; sa.addr = 0;
                // port 45678 in network byte order: 45678 = 0xB26E -> bytes 0xB2,0x6E
                sa.port = (unsigned short)0x6EB2;
                if (p_bind2(srv, &sa, (int)sizeof(sa)) == 0 && p_list(srv, 4) == 0) {
                    unsigned long long cli = p_sock(2, 1, 6);
                    SockAddrIn ca = {}; ca.family = 2; ca.port = (unsigned short)0x6EB2;
                    ca.addr = 0x0100007F; // 127.0.0.1 in network order memory layout
                    if (p_conn(cli, &ca, (int)sizeof(ca)) == 0) {
                        int v = 0, vl = (int)sizeof(int);
                        if (p_gso(cli, 6 /*IPPROTO_TCP*/, 1 /*TCP_NODELAY*/, (char*)&v, &vl) == 0)
                            noDelayVal = v;
                    }
                    p_close(cli);
                }
                p_close(srv);
            }
        }
    }

    // Expected TCP_NODELAY comes from the INI beside the DLL (not "either").
    int expectedNoDelay = 0;
    {
        char iniPath[MAX_PATH] = "";
        const char* slash = strrchr(dllPath, '\\');
        if (slash) snprintf(iniPath, sizeof(iniPath), "%.*s\\tx14Graphico.ini", (int)(slash - dllPath), dllPath);
        else snprintf(iniPath, sizeof(iniPath), "tx14Graphico.ini");
        int en = GetPrivateProfileIntA("network", "Enabled", 0, iniPath);
        int nd = GetPrivateProfileIntA("network", "NoDelay", 0, iniPath);
        expectedNoDelay = (en && nd) ? 1 : 0;
        printf("ini beside dll: %s Enabled=%d NoDelay=%d -> expect tcp_nodelay=%d\n", iniPath, en, nd, expectedNoDelay);
    }

    // --- state blocking: dither off, fog untouched (INI: DisableFog=0) -----
    glEnable(GL_DITHER);
    glEnable(GL_FOG);
    GLboolean ditherOn = glIsEnabled(GL_DITHER);
    GLboolean fogOn = glIsEnabled(GL_FOG);

    for (int i = 0; i < 40; ++i) {
        glViewport(0, 0, 320, 240);
        glClearColor(0.1f, 0.2f, 0.3f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        wglSwapBuffers(dc);
        SwapBuffers(dc);
        Sleep(15);
    }

    printf("VERIFY: ui_bias=%.2f world_bias=%.2f huge_bias=%.2f (expect 0.00 / 1.50 / 2.00 shipped defaults)\n", bSmall, bLarge, bHuge);
    printf("VERIFY: aniso=%.1f (expect 1.0)\n", aniso);
    printf("VERIFY: min_filter=0x%04X (expect 0x%04X)\n", (unsigned)minFilter, (unsigned)GL_LINEAR_MIPMAP_NEAREST);
    printf("VERIFY: dither_enabled=%d (expect 0) fog_enabled=%d (expect 1)\n",
           (int)ditherOn, (int)fogOn);
    if (msaaSamples == -2) printf("VERIFY: msaa_samples=SKIP (pointers unavailable)\n");
    else printf("VERIFY: msaa_samples=%d (expect 1 after clamp from 4)\n", msaaSamples);
    printf("VERIFY: tcp_nodelay=%d (expect %d from INI [network] Enabled+NoDelay)\n", noDelayVal, expectedNoDelay);

    bool ok = (bSmall == 0.0f) && (bLarge > 1.4f) && (bLarge < 1.6f) &&
              (bHuge > 1.9f) && (bHuge < 2.1f) && (bForced > 1.9f) && (bForced < 2.1f) && (baseLvl == 2) &&
              (aniso == 1.0f) && (minFilter == GL_LINEAR_MIPMAP_NEAREST) &&
              (ditherOn == GL_FALSE) && (fogOn == GL_TRUE) &&
              (noDelayVal == expectedNoDelay) &&
              (msaaSamples == 1);
    printf(ok ? "RESULT: PASS\n" : "RESULT: FAIL\n");

    glDeleteTextures(1, &small);
    glDeleteTextures(1, &large);
    glDeleteTextures(1, &huge);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(rc);
    ReleaseDC(hwnd, dc);
    DestroyWindow(hwnd);
    printf("TEST DONE\n");
    return ok ? 0 : 2;
}
