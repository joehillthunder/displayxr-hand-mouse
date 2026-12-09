// SPDX-License-Identifier: Apache-2.0
// DisplayXR Hand Mouse: an Ultraleap hand as the Windows mouse, so any part
// of the DisplayXR Shell (and every 2D app under it) can be used touch-free.
//
//   Primary hand (right by default)  move            -> cursor
//                                    pinch           -> left button down (hold = drag)
//   Other hand                       pinch, release  -> right click
//                                    pinch + move    -> scroll (up/down, and sideways)
//   Ctrl+Alt+H                       enable / pause
//
// Reads hands straight from the Ultraleap tracking service through LeapC,
// which is loaded at run time from the user's Ultraleap install (nothing of
// Ultraleap's ships with this tool). It never changes the tracking mode: the
// DisplayXR Ultraleap provider holds the service in Desktop mode, which is
// what this mapping assumes (device on the desk, looking up).
//
// Apps that already read hands themselves (the DisplayXR model and splat
// viewers) would get a click AND their own gesture from one pinch, so the
// bridge pauses while one of them is the foreground window (--ignore).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <LeapC.h>  // types only; the functions are bound at run time

// ---------------------------------------------------------------- LeapC ---
using PFN_Create  = eLeapRS(LEAP_CALL*)(const LEAP_CONNECTION_CONFIG*, LEAP_CONNECTION*);
using PFN_Open    = eLeapRS(LEAP_CALL*)(LEAP_CONNECTION);
using PFN_Poll    = eLeapRS(LEAP_CALL*)(LEAP_CONNECTION, uint32_t, LEAP_CONNECTION_MESSAGE*);
using PFN_Close   = void(LEAP_CALL*)(LEAP_CONNECTION);
using PFN_Destroy = void(LEAP_CALL*)(LEAP_CONNECTION);

struct Leap {
    HMODULE dll = nullptr;
    PFN_Create create = nullptr;
    PFN_Open open = nullptr;
    PFN_Poll poll = nullptr;
    PFN_Close close = nullptr;
    PFN_Destroy destroy = nullptr;
};

// Absolute paths only: a bare "LeapC.dll" could pick up another copy on PATH.
static bool LoadLeap(Leap& L) {
    const wchar_t* candidates[] = {
        L"C:\\Program Files\\Ultraleap\\LeapSDK\\lib\\x64\\LeapC.dll",
        L"C:\\Program Files\\Ultraleap\\TrackingService\\bin\\LeapC.dll",
    };
    for (const wchar_t* p : candidates) {
        L.dll = LoadLibraryExW(p, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (L.dll) { wprintf(L"LeapC: %ls\n", p); break; }
    }
    if (!L.dll) return false;
    L.create  = (PFN_Create)GetProcAddress(L.dll, "LeapCreateConnection");
    L.open    = (PFN_Open)GetProcAddress(L.dll, "LeapOpenConnection");
    L.poll    = (PFN_Poll)GetProcAddress(L.dll, "LeapPollConnection");
    L.close   = (PFN_Close)GetProcAddress(L.dll, "LeapCloseConnection");
    L.destroy = (PFN_Destroy)GetProcAddress(L.dll, "LeapDestroyConnection");
    return L.create && L.open && L.poll && L.close && L.destroy;
}

// --------------------------------------------------------------- filters ---
// One Euro filter (Casiez et al. 2012): steady when the hand is still, little
// lag when it moves fast.
struct OneEuro {
    float minCutoff = 1.0f, beta = 0.02f, dCutoff = 1.0f;
    bool init = false;
    float x = 0, dx = 0;
    static float alpha(float cutoff, float dt) {
        const float tau = 1.0f / (2.0f * 3.14159265f * cutoff);
        return 1.0f / (1.0f + tau / dt);
    }
    float filter(float v, float dt) {
        if (!init || dt <= 0) { init = true; x = v; dx = 0; return v; }
        const float d = (v - x) / dt;
        dx += alpha(dCutoff, dt) * (d - dx);
        const float cutoff = minCutoff + beta * std::fabs(dx);
        x += alpha(cutoff, dt) * (v - x);
        return x;
    }
    void reset() { init = false; }
};

struct Pinch {  // two thresholds so a jittery distance does not chatter
    bool on = false;
    bool update(float distMm, float enterMm, float exitMm) {
        on = on ? distMm < exitMm : distMm < enterMm;
        return on;
    }
};

// --------------------------------------------------------------- options ---
struct Options {
    int monitor = -1;            // -1 = primary
    float boxX = 130.f;          // half width of the hand box, mm
    float boxYLow = 130.f;       // box bottom above the device, mm
    float boxYHigh = 340.f;      // box top, mm
    float pinchEnterMm = 22.f;
    float pinchExitMm = 38.f;
    bool leftHanded = false;
    bool dryRun = false;         // report hands, send no input
    std::vector<std::wstring> ignore = {L"model_viewer_handle_vk_win.exe",
                                        L"gaussian_splatting_handle_vk_win.exe"};
};

static void Usage() {
    puts("hand_mouse [--monitor N] [--left-handed] [--box X,YLOW,YHIGH (mm)]\n"
         "           [--pinch ENTER,EXIT (mm)] [--ignore a.exe,b.exe | --ignore none] [--dry-run]\n"
         "Ctrl+Alt+H pauses / resumes. Ctrl+C quits.");
}

static std::vector<std::wstring> SplitW(const std::wstring& s) {
    std::vector<std::wstring> out;
    size_t a = 0;
    while (a <= s.size()) {
        size_t b = s.find(L',', a);
        if (b == std::wstring::npos) b = s.size();
        if (b > a) out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    return out;
}

static bool ParseArgs(Options& o) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return i + 1 < argc ? argv[++i] : L""; };
        if (a == L"--monitor") o.monitor = _wtoi(next().c_str());
        else if (a == L"--left-handed") o.leftHanded = true;
        else if (a == L"--dry-run") o.dryRun = true;
        else if (a == L"--box") {
            if (swscanf_s(next().c_str(), L"%f,%f,%f", &o.boxX, &o.boxYLow, &o.boxYHigh) != 3) return false;
        } else if (a == L"--pinch") {
            if (swscanf_s(next().c_str(), L"%f,%f", &o.pinchEnterMm, &o.pinchExitMm) != 2) return false;
        } else if (a == L"--ignore") {
            std::wstring v = next();
            o.ignore = (v == L"none") ? std::vector<std::wstring>{} : SplitW(v);
        } else { LocalFree(argv); return false; }
    }
    LocalFree(argv);
    return o.boxYHigh > o.boxYLow && o.boxX > 0 && o.pinchExitMm > o.pinchEnterMm;
}

// -------------------------------------------------------------- monitors ---
static std::vector<RECT> g_monitors;
static int g_primary = 0;
static BOOL CALLBACK MonEnum(HMONITOR m, HDC, LPRECT, LPARAM) {
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(m, &mi);
    if (mi.dwFlags & MONITORINFOF_PRIMARY) g_primary = (int)g_monitors.size();
    wprintf(L"  monitor %d: %ls  %ldx%ld at (%ld,%ld)%ls\n", (int)g_monitors.size(), mi.szDevice,
            mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
            mi.rcMonitor.left, mi.rcMonitor.top, (mi.dwFlags & MONITORINFOF_PRIMARY) ? L"  (primary)" : L"");
    g_monitors.push_back(mi.rcMonitor);
    return TRUE;
}

// ----------------------------------------------------------------- input ---
static bool g_dryRun = false;
static void SendMove(int x, int y) {
    // Absolute on the virtual desktop, so every monitor layout works.
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1);
    const int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1);
    if (g_dryRun) return;
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dx = (LONG)((x - vx) * 65535LL / vw);
    in.mi.dy = (LONG)((y - vy) * 65535LL / vh);
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &in, sizeof(in));
}
static void SendButton(DWORD flag) {
    if (g_dryRun) {
        printf("  [dry-run] %s\n", flag == MOUSEEVENTF_LEFTDOWN ? "left down" : flag == MOUSEEVENTF_LEFTUP ? "left up"
                                    : flag == MOUSEEVENTF_RIGHTDOWN ? "right down" : "right up");
        return;
    }
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    SendInput(1, &in, sizeof(in));
}
static void SendWheel(DWORD flag, int amount) {
    if (g_dryRun) { printf("  [dry-run] %s %d\n", flag == MOUSEEVENTF_WHEEL ? "wheel" : "hwheel", amount); return; }
    INPUT in = {};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flag;
    in.mi.mouseData = (DWORD)amount;
    SendInput(1, &in, sizeof(in));
}

static std::wstring ForegroundExe() {
    HWND w = GetForegroundWindow();
    DWORD pid = 0;
    if (!w || !GetWindowThreadProcessId(w, &pid)) return L"";
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    wchar_t buf[MAX_PATH];
    DWORD n = MAX_PATH;
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &n)) {
        out = buf;
        size_t s = out.find_last_of(L"\\/");
        if (s != std::wstring::npos) out = out.substr(s + 1);
    }
    CloseHandle(h);
    return out;
}

static std::atomic<bool> g_quit{false};
static BOOL WINAPI CtrlHandler(DWORD) { g_quit = true; return TRUE; }

// ------------------------------------------------------------------ main ---
int wmain() {
    setvbuf(stdout, nullptr, _IONBF, 0);  // status lines show at once, even redirected
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Options opt;
    if (!ParseArgs(opt)) { Usage(); return 2; }
    g_dryRun = opt.dryRun;

    puts("DisplayXR Hand Mouse");
    EnumDisplayMonitors(nullptr, nullptr, MonEnum, 0);
    const int mon = (opt.monitor >= 0 && opt.monitor < (int)g_monitors.size()) ? opt.monitor : g_primary;
    const RECT R = g_monitors[mon];
    printf("Driving monitor %d. Primary hand: %s. Ctrl+Alt+H pauses, Ctrl+C quits.\n", mon,
           opt.leftHanded ? "left" : "right");

    Leap L;
    if (!LoadLeap(L)) {
        puts("LeapC not found: install Ultraleap Hand Tracking (Gemini 5+) and try again.");
        return 1;
    }
    LEAP_CONNECTION conn = nullptr;
    if (L.create(nullptr, &conn) != eLeapRS_Success || L.open(conn) != eLeapRS_Success) {
        puts("Could not open a LeapC connection.");
        return 1;
    }
    SetConsoleCtrlHandler(CtrlHandler, TRUE);
    RegisterHotKey(nullptr, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'H');

    bool enabled = true;
    bool leftDown = false;
    Pinch pinchMain, pinchOther;
    OneEuro fx, fy;
    // Click lock: on pinch the knuckle still twitches a little; hold the
    // cursor where the pinch began until the hand really moves.
    float lockX = 0, lockY = 0, lockMmX = 0, lockMmY = 0;
    bool locked = false;
    // Other hand: right click or scroll.
    bool otherActive = false, otherScrolled = false;
    float otherStartX = 0, otherStartY = 0, scrollAccY = 0, scrollAccX = 0, otherLastX = 0, otherLastY = 0;
    int64_t lastTs = 0;
    ULONGLONG lastReport = 0;
    bool handSeen = false, pausedByApp = false;

    while (!g_quit) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_HOTKEY && msg.wParam == 1) {
                enabled = !enabled;
                puts(enabled ? "Hand mouse ON" : "Hand mouse PAUSED");
            }
        }

        LEAP_CONNECTION_MESSAGE m;
        if (L.poll(conn, 100, &m) != eLeapRS_Success) continue;
        if (m.type == eLeapEventType_Device) puts("Ultraleap device connected.");
        if (m.type != eLeapEventType_Tracking) continue;
        const LEAP_TRACKING_EVENT* te = m.tracking_event;

        const float dt = lastTs ? (float)(te->info.timestamp - lastTs) * 1e-6f : 0.f;
        lastTs = te->info.timestamp;

        const eLeapHandType mainType = opt.leftHanded ? eLeapHandType_Left : eLeapHandType_Right;
        const LEAP_HAND* mainHand = nullptr;
        const LEAP_HAND* otherHand = nullptr;
        for (uint32_t i = 0; i < te->nHands; ++i) {
            const LEAP_HAND& h = te->pHands[i];
            if (h.type == mainType) mainHand = &h; else otherHand = &h;
        }
        // One hand only, whichever it is, drives the cursor.
        if (!mainHand && otherHand && te->nHands == 1) { mainHand = otherHand; otherHand = nullptr; }

        bool appPause = false;
        if (!opt.ignore.empty()) {
            const std::wstring fg = ForegroundExe();
            for (const auto& e : opt.ignore) if (_wcsicmp(fg.c_str(), e.c_str()) == 0) appPause = true;
        }
        if (appPause != pausedByApp) {
            pausedByApp = appPause;
            puts(appPause ? "Paused: a hands-aware app is in front." : "Resumed.");
        }

        const bool active = enabled && !appPause;
        if (!active || !mainHand) {
            if (leftDown) { SendButton(MOUSEEVENTF_LEFTUP); leftDown = false; }
            pinchMain.on = false; locked = false;
            fx.reset(); fy.reset();
        }
        if (!active || !otherHand) { otherActive = false; pinchOther.on = false; }
        if (!active) continue;

        if (mainHand) {
            if (!handSeen) { handSeen = true; puts("Hand detected: move to point, pinch to click / drag."); }
            // Index knuckle: steady through a pinch, unlike the fingertips.
            const LEAP_VECTOR k = mainHand->index.proximal.prev_joint;
            const float mx = fx.filter(k.x, dt), my = fy.filter(k.y, dt);
            float u = (mx + opt.boxX) / (2.f * opt.boxX);
            float v = 1.f - (my - opt.boxYLow) / (opt.boxYHigh - opt.boxYLow);
            u = std::clamp(u, 0.f, 1.f); v = std::clamp(v, 0.f, 1.f);
            const float sx = R.left + u * (R.right - R.left - 1);
            const float sy = R.top + v * (R.bottom - R.top - 1);

            const bool pinched = pinchMain.update(mainHand->pinch_distance, opt.pinchEnterMm, opt.pinchExitMm);
            if (pinched && !leftDown) {
                locked = true; lockX = sx; lockY = sy; lockMmX = mx; lockMmY = my;
                SendMove((int)sx, (int)sy);
                SendButton(MOUSEEVENTF_LEFTDOWN); leftDown = true;
            } else if (!pinched && leftDown) {
                SendButton(MOUSEEVENTF_LEFTUP); leftDown = false; locked = false;
            }
            if (locked && std::hypot(mx - lockMmX, my - lockMmY) > 12.f) locked = false;
            if (locked) SendMove((int)lockX, (int)lockY);
            else SendMove((int)sx, (int)sy);
            if (opt.dryRun && GetTickCount64() - lastReport > 1000) {
                lastReport = GetTickCount64();
                printf("  [dry-run] %s hand knuckle (%.0f, %.0f, %.0f) mm -> cursor (%.0f, %.0f), pinch %.0f mm%s\n",
                       mainHand->type == eLeapHandType_Right ? "right" : "left", k.x, k.y, k.z, sx, sy,
                       mainHand->pinch_distance, pinched ? " PINCH" : "");
            }
        }

        if (otherHand) {
            const LEAP_VECTOR p = otherHand->palm.position;
            const bool pinched = pinchOther.update(otherHand->pinch_distance, opt.pinchEnterMm, opt.pinchExitMm);
            if (pinched && !otherActive) {
                otherActive = true; otherScrolled = false;
                otherStartX = otherLastX = p.x; otherStartY = otherLastY = p.y;
                scrollAccX = scrollAccY = 0;
            } else if (pinched && otherActive) {
                if (!otherScrolled && std::hypot(p.x - otherStartX, p.y - otherStartY) > 20.f) otherScrolled = true;
                if (otherScrolled) {
                    // 1 mm of hand travel = 6 wheel units (120 = one notch).
                    scrollAccY += (p.y - otherLastY) * 6.f;
                    scrollAccX += (p.x - otherLastX) * 6.f;
                    const int wy = (int)scrollAccY, wx = (int)scrollAccX;
                    if (wy) { SendWheel(MOUSEEVENTF_WHEEL, wy); scrollAccY -= wy; }
                    if (wx) { SendWheel(MOUSEEVENTF_HWHEEL, wx); scrollAccX -= wx; }
                }
                otherLastX = p.x; otherLastY = p.y;
            } else if (!pinched && otherActive) {
                if (!otherScrolled) { SendButton(MOUSEEVENTF_RIGHTDOWN); SendButton(MOUSEEVENTF_RIGHTUP); }
                otherActive = false;
            }
        }
    }

    if (leftDown) SendButton(MOUSEEVENTF_LEFTUP);
    L.close(conn);
    L.destroy(conn);
    puts("Bye.");
    return 0;
}
