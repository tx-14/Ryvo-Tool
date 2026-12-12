// Headless stubs for the GUI/measurement bridge (gui.h contract).
// Linked INSTEAD of gui.cpp for the custom no-GUI build
// (build-headless.ps1): no window, no hotkey hooks, no watchdog poll,
// no flick measurement, no hit verification - the DLL loads, filters
// input and hooks GL exactly like the GUI build, it just has no UI at
// all. All tuning is via tx14Graphico.ini only.
#include "gui.h"

volatile LONG g_measuring = 0;
volatile LONG g_lastFpsTenths = 0;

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

void FlickFeed(unsigned long long tUs, long dx, long dy, bool rmb, unsigned char source)
{
    (void)tUs; (void)dx; (void)dy; (void)rmb; (void)source; // no measurement engine headless
}

void HitVerifyFeedFrame(unsigned long long tUs, const unsigned char* px, int w, int h)
{
    (void)tUs; (void)px; (void)w; (void)h; // no ROI readback consumer headless
}

void HitVerifyFeedShot(unsigned long long tUs, bool down)
{
    (void)tUs; (void)down;
}

void GuiStart() {} // no window, no LL hooks, no hotkey watchdog - by design
void GuiStop() {}
