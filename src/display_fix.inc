// display_fix.inc - make Fullscreen behave like borderless fullscreen:
//   * losing focus must not minimize the game (GLFW auto-minimize);
//   * losing focus must not cause a flicker (DWM direct-flip transition).
//
// (1) Auto-minimize on focus loss
// The game's statically linked GLFW auto-iconifies a fullscreen window in its
// window procedure when it receives WM_KILLFOCUS (clicking the second monitor,
// the Windows snipping overlay Win+Shift+S, Alt+Tab, ...). That is GLFW's
// "autoIconify" behaviour for fullscreen windows (ShowWindow(hwnd, SW_MINIMIZE)).
// In this game build the code is (in-memory exe image, RVA 0x481090):
//   0x4810A1: cmp qword ptr [rsi+0x40], 0     ; autoIconify enabled?
//   0x4810A6: je  0x4810C0                    ; (74 18) if not -> skip
//   0x4810A8: cmp dword ptr [rsi+0x10], 0     ; fullscreen?
//   0x4810AC: je  0x4810C0
//   0x4810AE: mov rcx, [rsi+0x348]            ; hwnd
//   0x4810B5: mov edx, 6                      ; SW_MINIMIZE
//   0x4810BA: call qword ptr [ShowWindow]
//   0x4810C0: ...                             ; _glfwInputWindowFocus(window, false)
// We change the conditional jump at 0x4810A6 (74 18) into an unconditional
// jump (EB 18), so losing focus never minimizes the window. The patch is
// applied in memory only (1 byte, after verifying the surrounding bytes); the
// file on disk is never modified. If the game is updated the signature check
// fails and the original behaviour is kept.
//
// (2) Flicker on focus loss (DWM fullscreen direct flip)
// A borderless window that covers the monitor *exactly* is promoted by DWM to
// "fullscreen" direct flip while focused. When it loses focus DWM has to fall
// back to normal composition, which shows up as a brief screen flicker (and
// blocks screen capture for a moment). Windowed mode does not flicker because
// the window has a frame / does not match the monitor rect.
// Fix: when the game window is exactly the monitor rect (its Fullscreen mode),
// make it 1 pixel taller than the monitor. The extra row is off-screen (not
// visible), but the window no longer matches the monitor bounds, so DWM keeps
// it composed all the time: focus loss then has no composition transition and
// no flicker, exactly like a borderless window.
//
// Both parts are controlled by [display] keep_fullscreen in fsn_patch.ini
// (default 1; 0 = original game behaviour).

static const unsigned char kDisplayFixSig[48] = {
    0x81, 0x7E, 0x74, 0x03, 0x40, 0x03, 0x00, 0x75, 0x08, 0x48, 0x8B, 0xCE, 0xE8, 0x1F, 0xF9, 0xFF,
    0xFF, 0x48, 0x83, 0x7E, 0x40, 0x00, 0x74, 0x18, 0x83, 0x7E, 0x10, 0x00, 0x74, 0x12, 0x48, 0x8B,
    0x8E, 0x48, 0x03, 0x00, 0x00, 0xBA, 0x06, 0x00, 0x00, 0x00, 0xFF, 0x15, 0x28, 0xFA, 0x40, 0x00
};

static bool g_displayFixDone = false;
static HWND g_displayFixHwnd = NULL;
static ULONGLONG g_displayFixLastCheck = 0;
static bool g_displayFixResizeLogged = false;

// Called lazily from the GL hooks (the exe unpacks its code after DllMain, so
// the signature can only be checked once the game is running).
static void displayFixInit() {
    if (g_displayFixDone) return;
    g_displayFixDone = true;
    if (!g_hiCfg.keepFullscreen) return;
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return;
    unsigned char* p = (unsigned char*)exe + 0x481090;
    if (memcmp(p, kDisplayFixSig, sizeof(kDisplayFixSig)) != 0) {
        if (g_log) logf("displayfix: exe signature mismatch; Fullscreen focus fix disabled");
        return;
    }
    if (p[0x16] != 0x74) {
        if (g_log) logf("displayfix: unexpected opcode 0x%02X at 0x4810A6; skipped", (unsigned)p[0x16]);
        return;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(p, 0x1000, PAGE_EXECUTE_READWRITE, &oldProt)) {
        if (g_log) logf("displayfix: VirtualProtect failed err=%u", (unsigned)GetLastError());
        return;
    }
    p[0x16] = 0xEB;   // je -> jmp 0x4810C0: skip ShowWindow(SW_MINIMIZE) on WM_KILLFOCUS
    FlushInstructionCache(GetCurrentProcess(), p, 0x1000);
    DWORD tmp = 0;
    VirtualProtect(p, 0x1000, oldProt, &tmp);
    if (g_log) logf("displayfix: GLFW auto-minimize on focus loss disabled (Fullscreen stays visible)");
}

static BOOL CALLBACK displayFixFindWindow(HWND hwnd, LPARAM lParam) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(hwnd)) return TRUE;
    char cls[32] = {0};
    GetClassNameA(hwnd, cls, sizeof(cls));
    if (strcmp(cls, "GLFW30") != 0) return TRUE;
    if (!GetPropA(hwnd, "GLFW")) return TRUE;   // the main GLFW window (not the hidden helper)
    *(HWND*)lParam = hwnd;
    return FALSE;
}

// Periodic (throttled) window check: called from glViewport.
static void displayFixTick() {
    if (!g_displayFixDone) displayFixInit();
    if (!g_hiCfg.keepFullscreen) return;
    ULONGLONG now = GetTickCount64();
    if (now - g_displayFixLastCheck < 200) return;
    g_displayFixLastCheck = now;

    if (!g_displayFixHwnd || !IsWindow(g_displayFixHwnd)) {
        g_displayFixHwnd = NULL;
        EnumWindows(displayFixFindWindow, (LPARAM)&g_displayFixHwnd);
        if (!g_displayFixHwnd) return;
    }
    RECT wr;
    if (!GetWindowRect(g_displayFixHwnd, &wr)) return;
    HMONITOR mon = MonitorFromWindow(g_displayFixHwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return;

    // Only the engine's Fullscreen window matches the monitor rect exactly.
    // Make it 1 px taller than the monitor (extra row off-screen) so DWM does
    // not promote it to fullscreen direct flip / compose transitions.
    if (wr.left == mi.rcMonitor.left && wr.top == mi.rcMonitor.top &&
        wr.right == mi.rcMonitor.right && wr.bottom == mi.rcMonitor.bottom) {
        int w = wr.right - wr.left;
        int h = wr.bottom - wr.top;
        if (SetWindowPos(g_displayFixHwnd, NULL, wr.left, wr.top, w, h + 1,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING | SWP_NOOWNERZORDER)) {
            if (g_log && !g_displayFixResizeLogged) {
                g_displayFixResizeLogged = true;
                logf("displayfix: fullscreen window %dx%d -> %dx%d (composed mode, no DWM flip flicker)", w, h, w, h + 1);
            }
        }
    }
}
