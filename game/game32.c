// Call of Duty: Black Ops (Mac, Aspyr, Steam 1.19 build 130363) on Recomp-Framework mac32.
//
// How the original starts (addresses in AppCoDSP):
//   main (3395)          Aspyr's Carbon setup, then posts itself an event and runs RunApplicationEventLoop
//   handler (3e1a)       on that event: a few Carbon handlers, then WinMain(0, 0, cmdline, 5)
//   WinMain (3b39f6)     the engine's Windows entry point, kept by Aspyr: init, Com_Init, then an endless loop
//                        { Com_Frame(); PunkBuster client frame; if onlinegame: PunkBuster server frame }
// The host instead calls game32_start once and game32_frame per display frame, so the setup of main, the handler and
// WinMain up to its loop is replayed here, and game32_frame runs one pass of the loop.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "game32.h"
#include "tables.h"

#define GAME_EXE_SHA256 "805c70f74b5e5e6d21990094728b623185ef9fca59fd8db7a142562086e4b43f"

const Rt32Game rt32_game = {
    .name = "Call of Duty: Black Ops",
    .app_bundle = "CoDBlackOps.app/Contents/AppCoDSP.app",
    .exe_name = "AppCoDSP",
    .steam_folder = "Call of Duty Black Ops - OSX",
    .prefs_domain = "com.blackops-recomp.sp", // own domain while the port is young: never touch the original's settings
    .support_dir = "BlackOps-recomp",
    .log_name = "BlackOps-recomp",
    .width = 1280,
    .height = 720,
    .exe_sha256 = GAME_EXE_SHA256,
    .exe_version = "Call of Duty: Black Ops for Mac (Aspyr) 1.19 (130363 steam), AppCoDSP",
    .gl_fast_buffers = 1,   // mapped buffers: upload only the pages written (was ~400 MB per frame at high settings)
    .metalfx = 1,   // a resolution below the window's (e.g. 2016x1260 on a 3024x1890 Retina screen) is upscaled with MetalFX
    .fullscreen_panel = 1, // fullscreen covers the whole panel (native 3024x1964 on a notched MacBook is offered in the menu)
    .hud_key = 109, // F10 shows/hides the performance overlay (fps, frame time, GPU time, memory); the game binds F10 to
                    // "acceptinvitation", which only multiplayer uses
    .gl_thread = 1, // GL thread of its own (glq.c): cuba-3 20.7 -> 15.4 ms/frame at 3024x1964; user play test 2026-12-11 OK
    .pace_free = 1, // no 60 Hz ceiling: com_maxfps (85 by default) and the display limit the frame rate (measured ~68 fps in Cuba)
};

// ---- engine functions (see docs/ENGINE.md for how they were identified) ----
#define FN_SIGNALS      0x3330u   // sigaction setup
#define FN_ASPYR_BUNDLE 0x1f194u  // Aspyr: bundle name, nib, localisation
#define FN_FLUSHEVENTS  0x1f868u  // FlushEvents wrapper
#define FN_AE_HANDLERS  0x20632u  // AEInstallEventHandler (quit / open documents)
#define FN_SET_APPNAME  0x241adu  // CFStringCreateCopy into a global
#define FN_ASPYR_2061B  0x2061bu
#define FN_ASPYR_1F9E9  0x1f9e9u
#define FN_PATHS        0x1ffc8u  // FSRefMakePath of the bundle
#define FN_SYSINFO      0x1f9eeu  // Gestalt, process information
#define FN_EULA_CHECK   0x211bfu  // "AspyrEulaAccepted" preference, else shows the EULA window; quits if declined
#define FN_PREF_CHECK   0x21190u  // "PrefsDialogAlways" or Command key held: preferences dialog
#define FN_7F6F2        0x7f6f2u
#define FN_7F6D5        0x7f6d5u
#define FN_SET_SHADER_OVERRIDE 0x52367u
#define FN_SHADER_OVERRIDE     0x35b5u
#define FN_BUILD_CMDLINE 0x2033eu // (argc, argv, extra): argv -> engine command line
#define FN_H_207AD      0x207adu  // handler: Carbon event handlers
#define FN_H_20895      0x20895u  // handler: Carbon event handlers ("lppao" ...)
#define SLOT_CMDLINE    0x71e00cu // non-lazy pointer to the command line pointer

#define FN_COM_INIT     0x32b4ceu
#define FN_COM_FRAME    0x32ce5fu
#define FN_PB_CL_FRAME  0x46a956u
#define FN_PB_SV_FRAME  0x46bb8eu
#define FN_DVAR_GETBOOL 0x3a0ae0u // Dvar_GetBool(name)
#define FN_SYS_ISARG    0x3ad80fu // (cmdline, "name"): command line contains the switch
#define SLOT_G_WV       0x71f318u // non-lazy pointer to g_wv (WinVars: +8 hWnd, +0xc hInstance, +0x14 minimized)

static uint32_t g_wv;
static int g_started;

static uint32_t call(CPU *c, uint32_t fn, int n, ...) {
    uint32_t a[8];
    __builtin_va_list ap;
    __builtin_va_start(ap, n);
    for (int i = 0; i < n && i < 8; i++)
        a[i] = __builtin_va_arg(ap, uint32_t);
    __builtin_va_end(ap);
    c->fn = fn;
    return guest_call(c, fn, n, a);
}

static uint32_t gstr(const char *s) {
    uint32_t n = (uint32_t)strlen(s) + 1, g = gmalloc(n);
    memcpy(G2H(g), s, n);
    return g;
}

// main (3395) up to RunApplicationEventLoop, without the Carbon menus and the ptrace anti-debugging call
static void replay_main(CPU *c) {
    call(c, FN_SIGNALS, 0);
    call(c, FN_ASPYR_BUNDLE, 0);
    call(c, FN_FLUSHEVENTS, 1, 1u);
    call(c, FN_AE_HANDLERS, 0);
    call(c, FN_SET_APPNAME, 1, 0x754aa4u);
    call(c, FN_ASPYR_2061B, 0);
    call(c, FN_ASPYR_1F9E9, 0);
    call(c, FN_PATHS, 0);
    // FN_SYSINFO (Aspyr requirements check) is skipped: see H_SystemRequirementsCheck
    // FN_EULA_CHECK shows Aspyr's EULA (a Carbon nib window, which current macOS cannot show) on the first start and
    // quits unless it is accepted: skipped, see H_AspyrEula. FN_PREF_CHECK opens the preferences dialog when the
    // Command key is held: kept, it finds no key down.
    call(c, FN_PREF_CHECK, 0);
    call(c, FN_7F6F2, 1, 3u);
    call(c, FN_7F6D5, 1, 2u);
    call(c, FN_SET_SHADER_OVERRIDE, 1, FN_SHADER_OVERRIDE);
    // argv: the original executable path, then RT32_GAME_ARGS split at spaces
    uint32_t argv = gmalloc(4 * 34), argc = 0;
    char exe[2048];
    snprintf(exe, sizeof exe, "%s/../MacOS/AppCoDSP", host_resources_dir());
    wr32(argv + 4 * argc++, gstr(exe));
    const char *ga = getenv("RT32_GAME_ARGS");
    if (ga && *ga) {
        char *dup = strdup(ga), *save = NULL;
        for (char *t = strtok_r(dup, " ", &save); t && argc < 32; t = strtok_r(NULL, " ", &save))
            wr32(argv + 4 * argc++, gstr(t));
        free(dup);
    }
    wr32(argv + 4 * argc, 0);
    call(c, FN_BUILD_CMDLINE, 3, argc, argv, 0u);
    // the event handler (3e1a)
    call(c, FN_H_207AD, 0);
    call(c, FN_AE_HANDLERS, 0);
    call(c, FN_H_20895, 0);
}

// WinMain (3b39f6) with hInstance 0, hPrevInstance 0, nCmdShow 5, up to its main loop at 3b3ced
static int replay_winmain(CPU *c, uint32_t cmd) {
    wr8(0x748b98u, 1);
    uint32_t dump = 1;
    if (call(c, FN_SYS_ISARG, 2, cmd, 0x617bbbu)) // "autominidump"
        dump = 0;
    else
        call(c, FN_SYS_ISARG, 2, cmd, 0x617bc8u); // "minidump"
    call(c, 0x3b3da8u, 1, dump);
    if (call(c, FN_SYS_ISARG, 2, cmd, 0x617bd1u)) // "usedevlsg"
        wr8(0x149aa90u, 1);
    else if (call(c, FN_SYS_ISARG, 2, cmd, 0x617bdbu)) // "useprodlsg"
        wr8(0x149aa90u, 0);
    call(c, 0x3af750u, 0);
    call(c, 0x3380abu, 0); // CPU count (hw.logicalcpu)
    call(c, 0x3abea2u, 0);
    call(c, 0x3b2cf4u, 0); // localization.txt
    wr32(0x373e008u, call(c, FN_SYS_ISARG, 2, cmd, 0x617be6u) != 0); // "nosnd"
    call(c, 0x3ac2ffu, 0);
    call(c, 0x3a38a8u, 0); // sv_cheats, random seed
    call(c, 0x3af0ceu, 0);
    wr32(0x373e020u, call(c, 0x3380a1u, 0));
    wrd(0x373e010u, rdd(0x64e1f0u) / (rdd(rd32(0x71e9f0u)) * rdd(0x650f98u)));
    wr32(0x373e028u, call(c, 0x3af7e5u, 0));
    call(c, 0x3afa18u, 2, 0x200u, 0x373e02cu);
    wr8(0x373e22cu, (uint8_t)call(c, 0x3afbfdu, 0));
    call(c, 0x3afac0u, 2, 0x373e22du, 0x373e23au);
    call(c, 0x3afc2cu, 1, 0x373e010u);
    g_wv = rd32(SLOT_G_WV);
    wr32(g_wv + 0xc, 0); // hInstance
    call(c, 0x3ad5cbu, 3, 0x373e7e0u, cmd, 0x400u); // copy the command line
    if (rd8(0x373ebe0u)) { // automated map run
        call(c, 0x3ada02u, 3, 0x373e7e0u, 0x400u, 0x617becu);
        call(c, 0x3ada02u, 3, 0x373e7e0u, 0x400u, 0x373ebe0u);
    }
    uint32_t wc = gmalloc(0x30);
    memset(G2H(wc), 0, 0x30);
    wr32(wc + 0x00, 0x30);
    wr32(wc + 0x08, rd32(0x71f6ecu)); // window procedure
    wr32(wc + 0x14, rd32(g_wv + 0xc));
    wr32(wc + 0x18, call(c, 0xa5a84u, 2, rd32(g_wv + 0xc), 1u)); // LoadIcon
    wr32(wc + 0x1c, call(c, 0xa56b0u, 2, 0u, 0x7f00u));          // LoadCursor(IDC_ARROW)
    wr32(wc + 0x28, 0x617c5du);                                   // "CoDBlackOps"
    if (!(call(c, 0xa3eefu, 1, wc) & 0xFFFF)) {
        fprintf(stderr, "[game32] RegisterClass failed\n");
        return 0;
    }
    call(c, 0x9c74fu, 1, 1u);
    call(c, 0x3b495du, 0); // Sys_Milliseconds baseline
    call(c, 0x3af74bu, 0);
    call(c, 0x33945du, 1, 0x900000u);
    call(c, FN_COM_INIT, 2, 0x373e7e0u, 0u);
    call(c, 0x3258e4u, 2, 0u, 0x617c3bu); // "readStats\n"
    uint32_t cwd = gmalloc(0x100);
    call(c, 0x9f7f8u, 2, cwd, 0x100u);
    call(c, 0x3295c2u, 3, 0x10u, 0x617c46u, cwd); // "Working directory: %s\n"
    call(c, 0xa3bb8u, 1, rd32(g_wv + 8));        // SetFocus(hWnd)
    return 1;
}

// ---- thread-local variables (Mach-O __thread_vars) ----
// The game has one: the Win32 layer's last-error value (SetLastError at 9ba6c reads it via `call [descriptor]`).
// dyld would bind each descriptor's thunk to _tlv_get_addr; here it is a native function returning, in eax, the
// address of the calling thread's copy (descriptor: thunk, key, offset). __thread_bss is zero-initialised.
#include <pthread.h>
uint32_t rt_host_fn(gfn f);
#define TLV_DESC 0x756334u
static pthread_key_t tlv_key;
static pthread_once_t tlv_once = PTHREAD_ONCE_INIT;
static void tlv_mk(void) { pthread_key_create(&tlv_key, NULL); }
static void tlv_get_addr(CPU *c) {
    pthread_once(&tlv_once, tlv_mk);
    uint32_t base = (uint32_t)(uintptr_t)pthread_getspecific(tlv_key);
    if (!base) {
        base = gmalloc(256);
        memset(G2H(base), 0, 256);
        pthread_setspecific(tlv_key, (void *)(uintptr_t)base);
    }
    c->eax = base + rd32(c->eax + 8);
}

int game32_start(CPU *c) {
    wr32(TLV_DESC, rt_host_fn(tlv_get_addr));
    host_pad_read(0, NULL);
    // the engine finds its data relative to the working directory: CoDBlackOps.app/Contents/GameData
    {
        char gd[2048];
        snprintf(gd, sizeof gd, "%s", host_resources_dir());
        char *q = strstr(gd, "/AppCoDSP.app/Contents/Resources");
        if (q)
            strcpy(q, "/GameData");
        if (chdir(gd) != 0)
            fprintf(stderr, "[game32] chdir(%s) failed\n", gd);
    }
    replay_main(c);
    uint32_t cmd = rd32(rd32(SLOT_CMDLINE));
    if (!replay_winmain(c, cmd))
        return 0;
    g_started = 1;
    return 1;
}

void game32_frame(CPU *c) {
    if (!g_started)
        return;
    call(c, FN_COM_FRAME, 0);
    call(c, FN_PB_CL_FRAME, 0);
    if (call(c, FN_DVAR_GETBOOL, 1, 0x60290cu) & 0xFF) // "onlinegame"
        call(c, FN_PB_SV_FRAME, 0);
}

// The engine picks its own resolution (r_mode, 1024x768 by default) and draws into the window at that size.
// Report what gl.c saw it draw, so the host scales and letterboxes the real picture; 1280x720 until then.
void game32_window_size(CPU *c, float *w, float *h) {
    (void)c;
    extern volatile int gl_engine_w, gl_engine_h;
    int ew = gl_engine_w, eh = gl_engine_h;
    *w = ew >= 320 ? (float)ew : 1280;
    *h = eh >= 200 ? (float)eh : 720;
}
// The game's Fullscreen option: cf.c notes it from the window placement the game asks for (top-left corner =
// fullscreen); the host then switches macOS fullscreen on or off to match.
int game32_windowed(CPU *c) {
    (void)c;
    extern volatile int rt_game_fullscreen;
    return !rt_game_fullscreen;
}
int game32_quit_requested(CPU *c) {
    (void)c;
    return 0;
}

// input: not connected yet (the engine reads it through Aspyr's Win32 message emulation)
void game32_mouse_move(CPU *c, float x, float y) {}
void game32_mouse_button(CPU *c, int button, int down, int clicks) {}
void game32_wheel(CPU *c, int delta) {}
void game32_key(CPU *c, int down, uint32_t ch, uint32_t mods) {}
void game32_modifier(CPU *c, int which, int down) {}

// ---- replaced engine functions (game/hle.txt) ----
void H_SystemRequirementsCheck(CPU *c) {
    fprintf(stderr, "[game32] Aspyr system requirements check skipped\n");
    c->eax = 0;
}
void H_AspyrEula(CPU *c) {
    fprintf(stderr, "[game32] Aspyr EULA window skipped (cannot be shown on current macOS)\n");
}

// Com_OutOfMemoryError(file, line): the engine's allocators end here. Log where, with the guest call chain.
void rt_fatal_dump(CPU *c, const char *why);
void H_OutOfMemory(CPU *c) {
    const char *f = ARG(0) ? (const char *)G2H(ARG(0)) : "?";
    fprintf(stderr, "[bo] Out of memory: file '%s', line %d\n", f, (int)ARG(1));
    rt_fatal_dump(c, "engine out of memory");
    _exit(1);
}

// Demonware's sleep(ms) (0xe15c6). Its only caller is bdNetImpl's pump (0xdf4c4), which the engine calls once per
// frame from the main loop (via 0x1e4174) while the online layer is started, even in single player. Each call
// pumps the sockets and then sleeps 20 ms, so the main loop could never run faster than about 30 fps (measured: 48%
// of the main thread asleep here, frame interval pinned at 33 ms while render thread and GPU needed far less).
// On the game's main thread the sleep is skipped: the pump still runs every frame.
#include <pthread.h>
void H_BdSleep(CPU *c) {
    if (pthread_main_np()) return;
    usleep(ARG(0) * 1000u);
}

// Dvar_RegisterEnum(name, valueList, defaultIndex, flags, description) (0x3a2534), for r_mode only: the renderer
// registers r_mode with the first resolution of at least 640x480 as its default, i.e. the smallest one in the
// (sorted) list. That default is used on a fresh config and whenever the saved r_mode does not fit the screen (e.g.
// 3024x1964 saved on the MacBook, then started on a 1920x1200 monitor: it fell back to 1280x800). The list
// (cf.c curated_modes) ends at the screen's native size, so the default becomes the biggest entry: the native one.
void H_DvarRegisterEnum(CPU *c) {
    uint32_t a[5] = { ARG(0), ARG(1), ARG(2), ARG(3), ARG(4) };
    const char *name = a[0] ? (const char *)G2H(a[0]) : "";
    if (!strcmp(name, "r_mode") && a[1]) {
        uint32_t best = a[2]; long area = -1;
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t sp = rd32(a[1] + 4 * i); if (!sp) break;
            int w = 0, h = 0; if (sscanf((const char *)G2H(sp), "%dx%d", &w, &h) == 2 && (long)w * h > area) { area = (long)w * h; best = i; }
        }
        if (best != a[2]) fprintf(stderr, "[bo] r_mode default: %s instead of %s (the screen's native size)\n",
                                  (const char *)G2H(rd32(a[1] + 4 * best)), (const char *)G2H(rd32(a[1] + 4 * a[2])));
        a[2] = best;
    }
    c->eax = guest_call(c, 0x3a2534, 5, a);
}

// ---- "Resume" in the campaign menu ----
// The campaign menu shows "Resume" when sv_saveGameAvailable is set. Pressing a key on the title screen runs
// select_save_device (0x340399): it clears sv_saveGameAvailable, then stops unless the controller's gamer profile is
// logged in (0x3b1496: profile[controller].loggedIn). The profile is only logged in once the game has signed in to
// DemonWare / Steam online, which never happens in this offline port, so "Resume" stayed hidden until the main menu
// was opened a second time (its onOpen runs update_sv_savegameavailable only when ui_skipMainLockout is set).
// H_ProfileLoggedIn answers "logged in" for that one call, so select_save_device goes on to check the last save
// (update path 0x340456: SaveExists on sv_lastSaveGame).
void H_ProfileLoggedIn(CPU *c) {
    uint32_t a[1] = { ARG(0) }, ret = rd32(c->esp);
    c->eax = guest_call(c, 0x3b1496, 1, a);
    if (ret == 0x340415 && !(c->eax & 0xff))
        c->eax = 1;
}
