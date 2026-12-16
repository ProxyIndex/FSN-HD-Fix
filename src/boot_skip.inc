// boot_skip.inc - skip the startup notice ("bootlogo" / attention screen).
//
// The game shows root/system/bootlogo.conf (attention_us.png) once at startup:
// ~1.5 s fade-in + 5..7 s display (cannot be skipped by input) + 1.5 s fade-out
// + 1 s wait (~9-11 s). The screen is driven by a small controller object owned
// by MainFrame:
//   MainFrame*      = *(void**)(exe + 0xC71028)        (exe global)
//   boot controller = *(void**)(MainFrame + 0x320)
//   controller + 0x68 : state (signed byte): 0 idle, 1 loading config,
//                       2 ready, 3 displaying, 4/5 finishing,
//                       6 finished -> clears the overlay fields, sets the
//                       "done" flag +0x6f and returns to 0.
//   controller + 0x6f : done flag waited for by MainFrame.
//   controller + 0x8c : overlay fade direction (non-zero = MainFrame's draw
//                       pass paints the notice background + picture).
//
// When the controller becomes ready (state 2, before any frame is drawn) we set
// its state to 6. On the next engine tick the controller runs its own normal
// completion handler (clears the overlay fields, sets the done flag and goes
// idle) and the boot sequence continues without rendering the notice.
//
// One subtlety: later in the boot the engine's SubFrameLogo stage re-arms the
// overlay fields (+0x8c = 1, duration 0) directly, expecting the notice state
// machine to clear them when it finishes. Since we already completed the
// controller, that re-arm would leave the solid background (white) on screen
// forever. So after completion we keep guarding the controller: whenever it is
// idle and the overlay got re-armed, we clear the overlay fields again (same
// cleanup as the engine's state 6 handler). If the notice controller is ever
// triggered again (state 2/3), it is completed again.
//
// The offsets/signatures are for the current Steam build of the game. The
// signature check runs once against the in-memory exe image; if the game is
// updated the feature disables itself and the game boots normally.
// Controlled by [boot] skip_notice in fsn_patch.ini (default 1). When
// skip_notice=0 and the debug log is on, the state changes are only logged.

static const unsigned char kBootSkipSigRender[32] = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x8B, 0x05, 0x77, 0x0D, 0x8B,
    0x00, 0x48, 0x8B, 0xD9, 0x0F, 0x29, 0x74, 0x24, 0x50, 0x0F, 0x29, 0x7C, 0x24, 0x40, 0x66, 0x0F
};
static const unsigned char kBootSkipSigState[32] = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x57, 0x41, 0x56, 0x48, 0x81,
    0xEC, 0x90, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, 0x64, 0x7A, 0x80, 0x00, 0x48, 0x33, 0xC4, 0x48
};

static volatile LONG g_bootSkipOff = 0;      // 1 = feature off (disabled / mismatch / observe finished)
static bool g_bootSkipSigChecked = false;
static bool g_bootSkipForced = false;        // notice skipped; waiting for completion / guarding
static bool g_bootSkipCompleted = false;     // completion observed; guard mode active
static bool g_bootSkipSeenShown = false;     // observe-only: notice was displayed
static int g_bootSkipLastState = -99;
static int g_bootSkipSuppressed = 0;
static ULONGLONG g_bootSkipStart = 0;
static ULONGLONG g_bootSkipForcedAt = 0;

// SEH-safe probe: reads the controller pointer and its state/done/overlay fields.
// Kept free of C++ objects so __try/__except is allowed.
static bool bootSkipProbe(HMODULE exe, void** outCtrl, int* outState, int* outDone, int* outOverlay) {
    *outCtrl = nullptr;
    *outState = -1;
    *outDone = 0;
    *outOverlay = 0;
    __try {
        void* mf = *(void**)((unsigned char*)exe + 0xC71028);
        if (mf) {
            void* ctrl = *(void**)((unsigned char*)mf + 0x320);
            *outCtrl = ctrl;
            if (ctrl) {
                *outState = (int)*(signed char*)((unsigned char*)ctrl + 0x68);
                *outDone = (int)*(unsigned char*)((unsigned char*)ctrl + 0x6f);
                *outOverlay = (int)*(int*)((unsigned char*)ctrl + 0x8c);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *outCtrl = nullptr;
        return false;
    }
}

// Same cleanup the engine's boot-logo state 6 handler performs: stop drawing the
// notice overlay (fade direction + timing fields) without touching the state.
static void bootSkipClearOverlay(void* ctrl) {
    *(long long*)((unsigned char*)ctrl + 0x8c) = 0;
    *(long long*)((unsigned char*)ctrl + 0x84) = 0;
    *(int*)((unsigned char*)ctrl + 0x80) = 0;
}

static void bootSkipTick() {
    if (g_bootSkipOff) return;
    const bool observeOnly = !g_hiCfg.skipNotice;
    if (observeOnly && !g_log) return;   // disabled and no diagnostics
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return;
    if (!g_bootSkipSigChecked) {
        const unsigned char* p = (const unsigned char*)exe;
        bool ok = memcmp(p + 0x3C02A0, kBootSkipSigRender, sizeof(kBootSkipSigRender)) == 0 &&
                  memcmp(p + 0x3C0840, kBootSkipSigState, sizeof(kBootSkipSigState)) == 0;
        g_bootSkipSigChecked = true;
        g_bootSkipStart = GetTickCount64();
        if (!ok) {
            if (g_log) logf("bootskip: exe signature mismatch; feature disabled");
            g_bootSkipOff = 1;
            return;
        }
        if (g_log) logf("bootskip: exe signature ok (%s)",
                        observeOnly ? "skip_notice=0: notice will be shown, observing only"
                                    : "startup notice will be skipped");
    }
    void* ctrl = nullptr;
    int state = -1, done = 0, overlay = 0;
    if (!bootSkipProbe(exe, &ctrl, &state, &done, &overlay)) {
        if (g_log) logf("bootskip: memory probe failed; feature disabled");
        g_bootSkipOff = 1;
        return;
    }
    ULONGLONG now = GetTickCount64();
    if (!ctrl) {
        if (now - g_bootSkipStart > 120000) {
            if (g_log) logf("bootskip: timeout (no controller); feature disabled");
            g_bootSkipOff = 1;
        }
        return;
    }

    if (!g_bootSkipForced) {
        // Waiting for the notice to become ready; observe-only mode logs the
        // engine's own transitions and stops when the notice finished.
        if (state != g_bootSkipLastState) {
            g_bootSkipLastState = state;
            if (g_log && (state == 0 || state == 1 || state == 2 || state == 3 || state == 4 || state == 5 || state == 6))
                logf("bootskip: controller=%p state=%d t=%llu ms", ctrl, state, now - g_bootSkipStart);
        }
        if (state == 2 || state == 3) {
            if (observeOnly) {
                if (state == 3) g_bootSkipSeenShown = true;   // engine is drawing the notice
            } else {
                // Ready (or just started displaying): complete it through the
                // engine's own state 6 handler before the first frame is drawn.
                *(signed char*)((unsigned char*)ctrl + 0x68) = 6;
                g_bootSkipForced = true;
                g_bootSkipForcedAt = now;
                if (g_log) logf("bootskip: state %d -> 6 at t=%llu ms (notice skipped)", state, now - g_bootSkipStart);
            }
        } else if (observeOnly && g_bootSkipSeenShown && (done || state == 0)) {
            if (g_log) logf("bootskip: notice finished naturally at t=%llu ms (state=%d done=%d)", now - g_bootSkipStart, state, done);
            g_bootSkipOff = 1;
        } else if (now - g_bootSkipStart > 120000) {
            if (g_log) logf("bootskip: timeout waiting for notice (state=%d); stopped watching", state);
            g_bootSkipOff = 1;
        }
        return;
    }

    if (!g_bootSkipCompleted) {
        // Forced: wait until the engine's completion handler runs (state -> 0, done flag set).
        if (done || state == 0) {
            g_bootSkipCompleted = true;
            if (g_log) logf("bootskip: completed at t=%llu ms (state=%d done=%d)", now - g_bootSkipStart, state, done);
            // fall through to the guard check below
        } else if (state == 2 || state == 3) {
            *(signed char*)((unsigned char*)ctrl + 0x68) = 6;   // safety: trigger again if it restarted
            if (g_log) logf("bootskip: state %d -> 6 again (t=%llu ms)", state, now - g_bootSkipStart);
            return;
        } else if (now - g_bootSkipForcedAt > 10000) {
            if (g_log) logf("bootskip: warning: completion not observed (state=%d done=%d)", state, done);
            g_bootSkipOff = 1;
            return;
        } else {
            return;
        }
    }

    // Guard mode: the notice is skipped, but SubFrameLogo may re-arm the overlay
    // fields (+0x8c = 1) later in the boot expecting the notice state machine to
    // clear them. Clear them again while the controller is idle so the notice
    // background never covers the screen.
    if (state == 2 || state == 3) {
        *(signed char*)((unsigned char*)ctrl + 0x68) = 6;
        if (g_log) logf("bootskip: guard: state %d -> 6 (t=%llu ms)", state, now - g_bootSkipStart);
    } else if (state == 0 && overlay != 0) {
        bootSkipClearOverlay(ctrl);
        g_bootSkipSuppressed++;
        if (g_log && (g_bootSkipSuppressed <= 4 || (g_bootSkipSuppressed % 100) == 0))
            logf("bootskip: cleared re-armed notice overlay (count=%d overlay=%d t=%llu ms)",
                 g_bootSkipSuppressed, overlay, now - g_bootSkipStart);
    }
}
