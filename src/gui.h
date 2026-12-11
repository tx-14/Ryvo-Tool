// GUI + flick measurement bridge declarations (implemented in gui.cpp,
// config accessors implemented in main.cpp).
#pragma once

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600 // GetTickCount64 etc. on the i686 MinGW headers
#endif
#include <windows.h>

unsigned long long TxQpcNowUs();

// Set while a 15s measurement runs (0 otherwise); written by gui.cpp,
// polled by main.cpp's GL swap hook to gate center-ROI sampling.
extern volatile LONG g_measuring;

// Feed a raw mouse movement sample into the calibration engine.
// No-op unless a measurement is running. source: 0=raw, 1=cursor poll, 2=window msg.
void FlickFeed(unsigned long long tUs, long dx, long dy, bool rmb, unsigned char source);

// Phase 0 hit verification (diagnostic): ROI sample from the GL swap thread
// and fire-button edges from the input hooks, only while measuring. Counters
// are logged to XAdyoGraphico.log and never influence gains/suggestions.
void HitVerifyFeedFrame(unsigned long long tUs, const unsigned char* px, int w, int h);
void HitVerifyFeedShot(unsigned long long tUs, bool down);

void GuiStart();
void GuiStop();

// Implemented in main.cpp (own g_cfg / INI path):
int TxUiHotkeyVk();
int TxUiHotkeyMods();
bool TxUiSoundOn();
void TxUiGains(double& hGain, double& vGain);
const wchar_t* TxIniPathW();
void TxUiSetHotkey(int vk, int mods);
void TxUiSetSound(bool on);
void TxUiApplyGains(double hGain, double vGain);
void TxUiApplyCalibration(double hGain, double vGain,
                          bool hasSmooth, double smooth,
                          bool hasDeadzone, int deadzone,
                          bool hasSpikeClamp, int spikeClamp,
                          bool hasCursorSnap, int cursorSnap,
                          bool hasCursorResyncMs, int cursorResyncMs);
void TxUiRestoreGains();
void TxUiInputParams(double& smooth, int& deadzone, int& spikeClamp,
                     int& cursorSnap, int& cursorResyncMs, bool& lowLatency);
bool TxUiCalApplied();
void TxUiBiasGains(double& bias, double& biasLarge);
void TxUiSetBias(double bias, double biasLarge);
void TxUiSetBiasLive(double bias, double biasLarge);
int TxUiMsaaSamples();              // anti-aliasing cap: 1=off, 2=x2, 4=x4
void TxUiSetMsaaSamples(int cap);
bool TxUiPingOptimizationOn();
void TxUiSetPingOptimization(bool on);
bool TxUiFpsBoostOn();
void TxUiSetFpsBoost(bool on);
void TxGuiLog(const char* msg);
bool TxUiHitVerifyOn();                              // [calibration] HitVerify
void TxUiHitVerifyParams(int* roi, int* minCount);   // ROI width / pulse min px
void TxGuiInputCounters(unsigned long& cursorPolls, unsigned long& cursorWarps);
LONG TxGuiSwapsCount();
bool TxIsFreeFireForeground();
unsigned long TxLastWarpTick();
unsigned long TxLastRawTick();

// Updated by the Worker stats loop (tenths of fps), read by the GUI.
extern volatile LONG g_lastFpsTenths;
