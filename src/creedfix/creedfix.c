/*
 * The Creed (1999) - Unofficial Patch v2 - creedfix (dinput.dll proxy)
 * by Andromeda Kiwi + Claude - MIT License
 *
 * Creed.exe imports DINPUT.dll. Windows loads this dinput.dll from the game
 * folder first; at load time it checks that Creed.exe is the original
 * v1.6 build 160 and applies the fixes in memory. DirectInput calls are
 * forwarded to the real dinput.dll in the system folder.
 *
 * Nothing is written to Creed.exe on disk. See docs/TECHNICAL.md for every
 * address used here.
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* State shared with the assembly stubs                                */
/* ------------------------------------------------------------------ */
volatile DWORD g_inactive = 0;          /* 1 while the game window is not the active app */
static char g_log_path[MAX_PATH];
static char g_game_dir[MAX_PATH];
static int  g_patch_ok = 0;
static char g_fail_reason[256];

static void log_line(const char *fmt, ...)
{
    FILE *f = fopen(g_log_path, "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* ------------------------------------------------------------------ */
/* Forwarding to the real dinput.dll                                   */
/* ------------------------------------------------------------------ */
static HMODULE g_real;

static FARPROC real_proc(const char *name)
{
    if (!g_real) {
        char path[MAX_PATH];
        UINT n = GetSystemDirectoryA(path, MAX_PATH);   /* SysWOW64 for a 32-bit process */
        if (n == 0 || n > MAX_PATH - 16) return NULL;
        strcat(path, "\\dinput.dll");
        g_real = LoadLibraryA(path);
        if (!g_real) { log_line("ERROR: could not load %s", path); return NULL; }
    }
    return GetProcAddress(g_real, name);
}

static void warn_once(void)
{
    static int shown = 0;
    if (shown || g_patch_ok) return;
    shown = 1;
    char msg[512];
    snprintf(msg, sizeof msg,
             "The Creed unofficial patch could not be applied:\n\n%s\n\n"
             "The game will run without the fixes. Details in creedfix.log.",
             g_fail_reason);
    MessageBoxA(NULL, msg, "The Creed - unofficial patch", MB_OK | MB_ICONWARNING);
}

typedef HRESULT (WINAPI *DICreateA)(HINSTANCE, DWORD, void **, void *);
typedef HRESULT (WINAPI *DICreateEx)(HINSTANCE, DWORD, const GUID *, void **, void *);

__declspec(dllexport) HRESULT WINAPI DirectInputCreateA(HINSTANCE h, DWORD v, void **o, void *u)
{
    warn_once();
    DICreateA f = (DICreateA)real_proc("DirectInputCreateA");
    return f ? f(h, v, o, u) : E_FAIL;
}
__declspec(dllexport) HRESULT WINAPI DirectInputCreateW(HINSTANCE h, DWORD v, void **o, void *u)
{
    DICreateA f = (DICreateA)real_proc("DirectInputCreateW");
    return f ? f(h, v, o, u) : E_FAIL;
}
__declspec(dllexport) HRESULT WINAPI DirectInputCreateEx(HINSTANCE h, DWORD v, const GUID *r, void **o, void *u)
{
    DICreateEx f = (DICreateEx)real_proc("DirectInputCreateEx");
    return f ? f(h, v, r, o, u) : E_FAIL;
}
__declspec(dllexport) HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }
__declspec(dllexport) HRESULT WINAPI DllGetClassObject(const CLSID *c, const IID *i, void **o)
{
    typedef HRESULT (WINAPI *F)(const CLSID *, const IID *, void **);
    F f = (F)real_proc("DllGetClassObject");
    return f ? f(c, i, o) : E_FAIL;
}

/* ------------------------------------------------------------------ */
/* Fixes implemented in C                                              */
/* ------------------------------------------------------------------ */

/* Replaces 0x00405CF0 (CD drive search). Hybrid No-CD: if the game folder has
 * cd1\Data\data.v00 (disc 1) or cd2\Data\Data.v01 (disc 2), use that folder as
 * the CD root (string at 0x004F5268, 256 bytes), else run the original search. */
extern int cd_original(void);          /* trampoline in asm below */

int __cdecl cd_find(void)
{
    BYTE disc = *(volatile BYTE *)0x4F5368;
    const char *sub  = (disc == 2) ? "cd2\\" : "cd1\\";
    const char *test = (disc == 2) ? "Data\\Data.v01" : "Data\\data.v00";
    char root[MAX_PATH], file[MAX_PATH];
    snprintf(root, sizeof root, "%s%s", g_game_dir, sub);
    snprintf(file, sizeof file, "%s%s", root, test);
    if (strlen(root) < 200 && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) {
        strcpy((char *)0x4F5268, root);
        return 1;
    }
    return cd_original();
}

/* Replaces 0x00431BB0 (music volume through the CD-audio mixer line, absent on
 * modern PCs): set ogg-winmm's CD volume instead. vol is 0..0xFFFF. */
void __cdecl music_volume(DWORD vol)
{
    typedef UINT (WINAPI *AUXSET)(UINT, DWORD);
    static AUXSET aux;
    if (!aux) {
        HMODULE w = GetModuleHandleA("winmm.dll");   /* the game folder's winmm.dll (ogg-winmm) */
        if (w) aux = (AUXSET)GetProcAddress(w, "auxSetVolume");
        if (!aux) return;
    }
    vol &= 0xFFFF;
    aux(0, vol | (vol << 16));
}

#define CHEAT_KEYS (*(volatile DWORD *)0x4F536C)   /* developer keys F4-F12 enabled */

static const char *ini_path(void)
{
    static char ini[MAX_PATH + 16];
    if (!ini[0]) snprintf(ini, sizeof ini, "%screedfix.ini", g_game_dir);
    return ini;
}

/* Options from creedfix.ini (game folder); a missing file or key means the
 * default. Called from stub_reg, after the game has read its registry key. */
void __cdecl apply_options(void)
{
    const char *ini = ini_path();

    /* Parent Lock. The speech is uncensored while the lock code [0x4F5384] is
     * the sum of the first three password characters (0x4F5388). The game never
     * loads the saved code back, so with a password in the registry (written by
     * the original installer) every start was censored. */
    const signed char *pw = (const signed char *)0x4F5388;
    int uncensored = GetPrivateProfileIntA("Options", "UncensoredSpeech", 1, ini) != 0;
    *(volatile int *)0x4F5384 = uncensored ? pw[0] + pw[1] + pw[2] : -1;

    /* Same flag as the registry value "Insomnia Entertainment", which decides
     * until the option has been saved once. */
    CHEAT_KEYS = GetPrivateProfileIntA("Options", "CheatKeys", CHEAT_KEYS != 0, ini) != 0;

    log_line("Options: speech %s, cheat keys %s",
             uncensored ? "uncensored" : "censored",
             CHEAT_KEYS ? "on" : "off");
}

/* Launcher dialog (template 311). Its controls grow with the Windows display
 * scale but the logo is a fixed-size bitmap, so above 100% it ended up small
 * and off centre. Stretch it to the area the template gives it (at 100% that
 * is exactly the bitmap's size and nothing changes). */
static void fit_logo(HWND dlg)
{
    HWND logo = NULL;
    while ((logo = FindWindowExA(dlg, logo, "Static", NULL)) != NULL)
        if ((GetWindowLongA(logo, GWL_STYLE) & SS_TYPEMASK) == SS_BITMAP) break;
    if (!logo) return;

    HBITMAP old = (HBITMAP)SendMessageA(logo, STM_GETIMAGE, IMAGE_BITMAP, 0);
    BITMAP bm;
    if (!old || !GetObjectA(old, sizeof bm, &bm)) return;

    RECT area = { 5, 5, 256, 73 }, win, client;     /* x, y, width, height */
    MapDialogRect(dlg, &area);
    GetWindowRect(logo, &win);
    GetClientRect(logo, &client);
    int w = area.right  - (win.right - win.left - client.right);    /* minus the border */
    int h = area.bottom - (win.bottom - win.top - client.bottom);
    if (w <= 0 || h <= 0 || (w == bm.bmWidth && h == bm.bmHeight)) return;

    HDC screen = GetDC(NULL), src = CreateCompatibleDC(screen), dst = CreateCompatibleDC(screen);
    HBITMAP fit = CreateCompatibleBitmap(screen, w, h);
    if (src && dst && fit) {
        HGDIOBJ s = SelectObject(src, old), d = SelectObject(dst, fit);
        SetStretchBltMode(dst, HALFTONE);
        SetBrushOrgEx(dst, 0, 0, NULL);
        BOOL ok = StretchBlt(dst, 0, 0, w, h, src, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
        SelectObject(src, s);
        SelectObject(dst, d);
        if (ok) {
            SendMessageA(logo, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)fit);
            log_line("Launcher: logo %ldx%ld -> %dx%d", bm.bmWidth, bm.bmHeight, w, h);
            fit = NULL;     /* in use by the control until the process ends */
        }
    }
    if (fit) DeleteObject(fit);
    if (src) DeleteDC(src);
    if (dst) DeleteDC(dst);
    ReleaseDC(NULL, screen);
}

INT_PTR CALLBACK launcher_dlgproc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    INT_PTR r = ((DLGPROC)0x43CAB0)(dlg, msg, wp, lp);
    if (msg == WM_INITDIALOG) fit_logo(dlg);
    return r;
}

/* Configuration dialog (template 331): adds a "Cheat Keys" checkbox in a new
 * row at the bottom. OK saves it to creedfix.ini; Cancel leaves it alone. */
#define IDC_CHEATS 1200      /* not used by the game's dialog */
#define CHEATS_ROW 15        /* height of the new row, dialog units */

static void add_cheats_checkbox(HWND dlg)
{
    RECT row = { 10, 94, 150, CHEATS_ROW }, win;    /* x, y, width, height */
    MapDialogRect(dlg, &row);
    GetWindowRect(dlg, &win);
    SetWindowPos(dlg, NULL, 0, 0, win.right - win.left, win.bottom - win.top + row.bottom,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    HWND box = CreateWindowExA(0, "BUTTON", "Cheat Keys (F4-F12)",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                               row.left, row.top, row.right, row.bottom,
                               dlg, (HMENU)IDC_CHEATS, GetModuleHandleA(NULL), NULL);
    if (!box) { log_line("ERROR: Cheat Keys checkbox (%lu)", GetLastError()); return; }
    SendMessageA(box, WM_SETFONT, SendMessageA(dlg, WM_GETFONT, 0, 0), TRUE);
    CheckDlgButton(dlg, IDC_CHEATS, CHEAT_KEYS ? BST_CHECKED : BST_UNCHECKED);
}

static void save_cheats(HWND dlg)
{
    if (!GetDlgItem(dlg, IDC_CHEATS)) return;
    DWORD on = IsDlgButtonChecked(dlg, IDC_CHEATS) == BST_CHECKED;
    if (on == CHEAT_KEYS) return;
    CHEAT_KEYS = on;
    if (WritePrivateProfileStringA("Options", "CheatKeys", on ? "1" : "0", ini_path()))
        log_line("Configuration: cheat keys %s", on ? "on" : "off");
    else
        log_line("ERROR: could not save CheatKeys to creedfix.ini (%lu)", GetLastError());
}

INT_PTR CALLBACK config_dlgproc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_COMMAND && LOWORD(wp) == IDOK) save_cheats(dlg);
    INT_PTR r = ((DLGPROC)0x43CE90)(dlg, msg, wp, lp);
    if (msg == WM_INITDIALOG) add_cheats_checkbox(dlg);
    return r;
}

/* Black backdrop for the videos. The game's DirectShow player (0x0040B7A0:
 * startup, attract and the three endings) leaves full screen first. Its video
 * window covers the monitor, but the margins beside the 4:3 picture are not
 * painted, so the desktop and the taskbar stayed visible there. A black window
 * is kept directly behind the video window. It has its own thread because the
 * game does not process messages in the player or in the menu. */
static volatile HWND g_backdrop;
static int  g_video_active;      /* the game has been the foreground app during this video */
static int  g_video_found;

#define WM_BACKDROP_END (WM_APP + 1)    /* wParam: ms until it goes away */
#define BACKDROP_LINGER 2000

static LRESULT CALLBACK backdrop_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;    /* a click must not raise it over the video */
    case WM_SETCURSOR:     SetCursor(NULL); return TRUE;
    case WM_CLOSE:         return 0;
    case WM_BACKDROP_END:  if (SetTimer(w, 1, wp, NULL)) return 0;   /* else now */
                           /* fall through */
    case WM_TIMER:         DestroyWindow(w); return 0;
    case WM_DESTROY:       PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(w, msg, wp, lp);
}

static void monitor_rect(HWND w, RECT *r)
{
    MONITORINFO mi = { .cbSize = sizeof mi };
    if (GetMonitorInfoA(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &mi)) *r = mi.rcMonitor;
    else SetRect(r, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
}

static DWORD WINAPI backdrop_thread(LPVOID ready)
{
    HINSTANCE inst = GetModuleHandleA(NULL);
    WNDCLASSA wc = { .lpfnWndProc = backdrop_proc, .hInstance = inst,
                     .hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH),
                     .lpszClassName = "CreedFixBackdrop" };
    RECT r;
    MSG m;

    RegisterClassA(&wc);        /* fails harmlessly from the second video on */
    monitor_rect(*(HWND *)0x4F69EC, &r);
    HWND w = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                             wc.lpszClassName, "", WS_POPUP,
                             r.left, r.top, r.right - r.left, r.bottom - r.top,
                             NULL, NULL, inst, NULL);
    if (w) {
        ShowWindow(w, SW_SHOWNOACTIVATE);
        UpdateWindow(w);
    } else log_line("ERROR: video backdrop (%lu)", GetLastError());
    g_backdrop = w;
    SetEvent((HANDLE)ready);
    if (w) while (GetMessageA(&m, NULL, 0, 0) > 0) DispatchMessageA(&m);
    return 0;
}

void __cdecl backdrop_show(void)
{
    g_video_active = g_video_found = 0;

    HANDLE ready = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE t = ready ? CreateThread(NULL, 0, backdrop_thread, ready, 0, NULL) : NULL;
    if (t) {
        WaitForSingleObject(ready, INFINITE);
        CloseHandle(t);
    } else log_line("ERROR: video backdrop thread (%lu)", GetLastError());
    if (ready) CloseHandle(ready);
}

/* The video window: the largest visible top-level window of this process that
 * is neither the game window nor the backdrop. */
static BOOL CALLBACK find_video(HWND w, LPARAM out)
{
    DWORD pid;
    RECT r, best;
    GetWindowThreadProcessId(w, &pid);
    if (pid != GetCurrentProcessId() || w == g_backdrop || w == *(HWND *)0x4F69EC ||
        !IsWindowVisible(w) || !GetWindowRect(w, &r) || IsRectEmpty(&r)) return TRUE;
    if (!*(HWND *)out || !GetWindowRect(*(HWND *)out, &best) ||
        (r.right - r.left) * (r.bottom - r.top) >
        (best.right - best.left) * (best.bottom - best.top)) *(HWND *)out = w;
    return TRUE;
}

/* Called from the player's wait loop (at least every 300 ms). */
void __cdecl backdrop_tick(void)
{
    MSG m;
    RECT r;
    DWORD pid = 0;
    HWND video = NULL, fg = GetForegroundWindow();

    if (!g_backdrop) return;
    PeekMessageA(&m, NULL, 0, 0, PM_NOREMOVE);      /* keep the game "responding" */

    /* After Alt+Tab do not cover the other programs. */
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) g_video_active = 1;
    else if (pid && g_video_active) {
        ShowWindow(g_backdrop, SW_HIDE);
        return;
    }

    EnumWindows(find_video, (LPARAM)&video);
    if (!video) return;
    monitor_rect(video, &r);
    if (!g_video_found || !IsWindowVisible(g_backdrop) ||
        !(GetWindowLongA(video, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
        /* first time, or back from another program: backdrop up, video over it */
        SetWindowPos(g_backdrop, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetWindowPos(video, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    SetWindowPos(g_backdrop, video, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOACTIVATE);
    if (!g_video_found) {
        RECT v;
        GetWindowRect(video, &v);
        log_line("Video: window %ld,%ld %ldx%ld, backdrop %ld,%ld %ldx%ld",
                 v.left, v.top, v.right - v.left, v.bottom - v.top,
                 r.left, r.top, r.right - r.left, r.bottom - r.top);
        g_video_found = 1;
    }
}

/* Called when the player returns: exclusive mode is set again and the textures
 * are reloaded, but the game only fills the screen when it draws. Stay behind
 * the game window for that moment, then go away. */
void __cdecl backdrop_end(void)
{
    if (!g_backdrop) return;
    SetWindowPos(g_backdrop, *(HWND *)0x4F69EC, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    PostMessageA(g_backdrop, WM_BACKDROP_END, BACKDROP_LINGER, 0);
    g_backdrop = NULL;
}

/* ------------------------------------------------------------------ */
/* Fixes that need exact register/stack handling: naked asm stubs      */
/* (game addresses are absolute: Creed.exe has no relocations and      */
/*  always loads at 0x00400000; we check that before patching)         */
/* ------------------------------------------------------------------ */
#define JMPABS(a) "push " #a "\n ret\n"

/* trampoline: the 6 bytes replaced at 0x00405CF0, then continue the original */
__attribute__((naked)) int cd_original(void)
{
    __asm__(
        "sub esp, 0x20c\n"
        JMPABS(0x405cf6)
    );
}

/* 0x00405CF0 -> calls into C */
__attribute__((naked)) void stub_cd(void)
{
    __asm__(
        "jmp _cd_find\n"
    );
}

/* 0x00425670: clip every dirty rectangle (list 0x4B689C, count 0x4B6898) to
 * 640x480 before the background restore (BltFast) and the depth copy use it. */
__attribute__((naked)) void stub_clip(void)
{
    __asm__(
        "movzx ecx, word ptr ds:0x4b6898\n"
        "mov edx, 0x4b689c\n"
        "xor eax, eax\n"
        "1: test ecx, ecx\n"
        " je 9f\n"
        " cmp dword ptr [edx], eax\n"
        " jge 2f\n"
        " mov dword ptr [edx], eax\n"
        "2: cmp dword ptr [edx+4], eax\n"
        " jge 3f\n"
        " mov dword ptr [edx+4], eax\n"
        "3: cmp dword ptr [edx+8], 0x280\n"
        " jle 4f\n"
        " mov dword ptr [edx+8], 0x280\n"
        "4: cmp dword ptr [edx+12], 0x1e0\n"
        " jle 5f\n"
        " mov dword ptr [edx+12], 0x1e0\n"
        "5: add edx, 16\n"
        " dec ecx\n"
        " jmp 1b\n"
        "9: mov eax, dword ptr ds:0x4f6eec\n"   /* replaced instructions */
        " sub esp, 0xec\n"
        JMPABS(0x42567b)
    );
}

/* 0x0043C7D1, after the registry read: behave as if the Hardware Accelerated
 * data (Scene16) and a full install were registered, then apply creedfix.ini.
 * (eax, ecx and edx are free here; the C call preserves the rest.) */
__attribute__((naked)) void stub_reg(void)
{
    __asm__(
        "mov dword ptr ds:0x4f7234, 1\n"
        "mov byte ptr ds:0x4f5368, 1\n"
        "call _apply_options\n"
        "mov ecx, dword ptr [esp+0x24]\n"      /* replaced instructions */
        "push 0x80\n"
        JMPABS(0x43c7da)
    );
}

/* 0x0043C3FA in the window procedure (esi = msg, edi = wParam):
 * remember WM_ACTIVATEAPP. */
__attribute__((naked)) void stub_wndproc(void)
{
    __asm__(
        "cmp esi, 0x1c\n"
        "jne 1f\n"
        "xor eax, eax\n"
        "test edi, edi\n"
        "sete al\n"
        "mov dword ptr [_g_inactive], eax\n"
        "1: cmp esi, 0x10\n"
        "ja 2f\n"
        JMPABS(0x43c3ff)
        "2:\n"
        JMPABS(0x43c423)
    );
}

/* 0x0042A205: enter the focus-loss pause only while inactive
 * (was: while IDirectDraw4::TestCooperativeLevel fails, which never recovers). */
__attribute__((naked)) void stub_pause_enter(void)
{
    __asm__(
        "cmp dword ptr [_g_inactive], 0\n"
        "je 1f\n"
        JMPABS(0x42a218)
        "1:\n"
        JMPABS(0x42a2a0)
    );
}

/* 0x0042A254: leave the pause when active again; drop the mouse movement made
 * while paused (immediate-mode deltas), then the original restore/reload. */
__attribute__((naked)) void stub_pause_leave(void)
{
    __asm__(
        "cmp dword ptr [_g_inactive], 0\n"
        "je 1f\n"
        JMPABS(0x42a21e)
        "1: mov eax, dword ptr ds:0x4f69fc\n"
        " push 0x4e7bf0\n"
        " push 0x10\n"
        " push eax\n"
        " mov ecx, dword ptr [eax]\n"
        " call dword ptr [ecx+0x24]\n"          /* IDirectInputDevice::GetDeviceState */
        JMPABS(0x42a263)
    );
}

/* 0x00408367: play the startup intro only in single player and when the
 * Configuration checkbox "Intro Videos" ([0x4F5258], Config.dat) is ticked. */
__attribute__((naked)) void stub_intro(void)
{
    __asm__(
        "mov dword ptr ds:0x4f5374, 1\n"       /* replaced instruction */
        "cmp dword ptr ds:0x4bcd90, 0\n"
        "jne 1f\n"
        "cmp dword ptr ds:0x4f5258, 0\n"
        "je 1f\n"
        JMPABS(0x40837a)
        "1:\n"
        JMPABS(0x4083be)
    );
}

/* Video player, three places: after the switch to windowed mode, in the wait
 * loop (ebx = timeGetTime), and at the end, with full screen set again. */
__attribute__((naked)) void stub_video_start(void)
{
    __asm__(
        "call _backdrop_show\n"
        "mov edi, dword ptr [esp+0x24]\n"      /* replaced instructions */
        "mov ebx, dword ptr ds:0x4f9404\n"
        JMPABS(0x40b7d0)
    );
}
__attribute__((naked)) void stub_video_wait(void)
{
    __asm__(
        "call _backdrop_tick\n"
        "call ebx\n"                           /* replaced instructions */
        "cmp esi, eax\n"
        "jae 1f\n"
        JMPABS(0x40b926)
        "1:\n"
        JMPABS(0x40b959)
    );
}
__attribute__((naked)) void stub_video_end(void)
{
    __asm__(
        "call _backdrop_end\n"
        "pop edi\n"                            /* replaced instructions */
        "pop esi\n"
        "pop ebp\n"
        "pop ebx\n"
        "add esp, 0x10\n"
        "ret\n"
    );
}

/* 0x0043C840: open the launcher dialog with our dialog procedure
 * (was: push 0x43CAB0, which launcher_dlgproc calls). */
__attribute__((naked)) void stub_launcher(void)
{
    __asm__(
        "push offset _launcher_dlgproc@16\n"
        JMPABS(0x43c845)
    );
}

/* 0x0043CAFB: open the Configuration dialog with our dialog procedure
 * (was: push 0x43CE90, which config_dlgproc calls). */
__attribute__((naked)) void stub_config(void)
{
    __asm__(
        "push offset _config_dlgproc@16\n"
        JMPABS(0x43cb00)
    );
}

/* 0x00431BB0 -> C (cdecl, argument on the stack is untouched) */
__attribute__((naked)) void stub_volume(void)
{
    __asm__("jmp _music_volume\n");
}

/* ------------------------------------------------------------------ */
/* Patching                                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    DWORD addr;           /* VA in Creed.exe */
    const char *orig;     /* original bytes (hex) */
    int len;              /* bytes overwritten */
    void *target;         /* jmp target, or NULL for a plain byte patch */
    const char *bytes;    /* replacement bytes (hex) when target == NULL */
    const char *what;
} PATCH;

static PATCH patches[] = {
    { 0x406D15, "00180000", 4, NULL, "40280000",
      "background buffer caps TEXTURE -> OFFSCREENPLAIN|3DDEVICE (black menus, cursor trails)" },
    { 0x405FC2, "09", 1, NULL, "0a",
      "DirectInput keyboard EXCLUSIVE|BACKGROUND -> NONEXCLUSIVE|BACKGROUND" },
    { 0x405CF0, "81ec0c0200", 5, stub_cd, NULL, "hybrid No-CD (cd1\\ / cd2\\ folders)" },
    { 0x408367, "a190cd4b00c70574534f000100000085c07544", 19, stub_intro, NULL,
      "startup intro follows the 'Intro Videos' option" },
    { 0x40B7C6, "8b7c24248b1d04944f00", 10, stub_video_start, NULL,
      "videos: black backdrop over the desktop (start)" },
    { 0x40B920, "ffd33bf07333", 6, stub_video_wait, NULL, "videos: black backdrop (playing)" },
    { 0x40BA2C, "5f5e5d5b83c410c3", 8, stub_video_end, NULL, "videos: black backdrop (end)" },
    { 0x425670, "a1ec6e4f0081ecec000000", 11, stub_clip, NULL,
      "clip dirty rectangles to the screen (gameplay crash, edge trails)" },
    /* jne -> jmp: the first scene load of a session also updated dead actors */
    { 0x4299CD, "803df0c84800ff7520", 9, NULL, "803df0c84800ffeb20",
      "first scene load skips dead actors (exploding corpses, crash on Retrieval)" },
    /* Path finder (A*): path costs are cut to whole numbers, so the one pair of
     * waypoints less than 1 m apart is joined at no cost and each can become the
     * other's parent; walking the finished path then never ends. Keep the costs
     * as floats (same instruction sizes, no code in the DLL). */
    { 0x4164F0, "e80ba30600568be8", 8, NULL, "51d91c245d569090",
      "path finder: step cost kept as a float (freeze on 'Assassinate Government Official')" },
    { 0x416532, "df6c2410", 4, NULL, "d9442410", "path finder: float cost (open node)" },
    { 0x41659A, "df6c2410", 4, NULL, "d9442410", "path finder: float cost (closed node)" },
    { 0x4165EA, "df6c2414", 4, NULL, "d9442414", "path finder: float cost (new node)" },
    { 0x4167AE, "e84da0060089442410", 9, NULL, "d95c24109090909090",
      "path finder: float cost when a shorter route is passed on" },
    { 0x4167E9, "df6c2418", 4, NULL, "d9442418", "path finder: float cost (passed on)" },
    { 0x42A205, "a1086a4f00508b10ff526885c00f8488000000", 19, stub_pause_enter, NULL,
      "focus-loss pause driven by WM_ACTIVATEAPP (enter)" },
    { 0x42A254, "a1086a4f00508b08ff516885c075bb", 15, stub_pause_leave, NULL,
      "focus-loss pause driven by WM_ACTIVATEAPP (leave, mouse flush)" },
    { 0x431BB0, "81ec78010000", 6, stub_volume, NULL, "music volume -> ogg-winmm auxSetVolume" },
    { 0x43C3FA, "83fe107724", 5, stub_wndproc, NULL, "window procedure: track WM_ACTIVATEAPP" },
    { 0x43C840, "68b0ca4300", 5, stub_launcher, NULL, "launcher: logo follows the display scale" },
    { 0x43CAFB, "6890ce4300", 5, stub_config, NULL, "Configuration: 'Cheat Keys' checkbox" },
    { 0x43C7D1, "8b4c24246880000000", 9, stub_reg, NULL,
      "no registry needed (Hardware Accelerated, full install); creedfix.ini options" },
};

static int hexbytes(const char *hex, BYTE *out, int max)
{
    int n = 0;
    while (hex[0] && hex[1] && n < max) {
        unsigned v;
        sscanf(hex, "%2x", &v);
        out[n++] = (BYTE)v;
        hex += 2;
    }
    return n;
}

static int write_mem(void *dst, const void *src, SIZE_T len)
{
    DWORD old;
    if (!VirtualProtect(dst, len, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy(dst, src, len);
    VirtualProtect(dst, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), dst, len);
    return 1;
}

/* Rename the Configuration checkbox "Intro Attract" -> "Intro Videos " in the
 * in-memory resource (same UTF-16 length, so the dialog template is unchanged). */
static void patch_label(BYTE *base)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY rd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE];
    const WCHAR from[] = L"Intro Attract", to[] = L"Intro Videos ";
    SIZE_T n = sizeof from - sizeof(WCHAR);
    BYTE *p = base + rd.VirtualAddress, *end = p + rd.Size - n;
    for (; p < end; p += 2) {
        if (memcmp(p, from, n) == 0) {
            if (write_mem(p, to, n)) log_line("  ok   0x%08lX  Configuration label 'Intro Attract' -> 'Intro Videos'", (unsigned long)(p - base) + 0x400000UL);
            return;
        }
    }
    log_line("  note Configuration label not found (left as is)");
}

static void apply_patches(void)
{
    BYTE *base = (BYTE *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);

    if ((DWORD_PTR)base != 0x400000) {
        snprintf(g_fail_reason, sizeof g_fail_reason, "unexpected load address %p", base);
        log_line("ERROR: %s", g_fail_reason);
        return;
    }
    if (nt->FileHeader.TimeDateStamp != 0x3692CA5C) {
        snprintf(g_fail_reason, sizeof g_fail_reason,
                 "Creed.exe is not the original v1.6 build 160 (timestamp %08lX).\n"
                 "If you used patch v1.x, put back your original Creed.exe "
                 "(Creed.exe.original or your backup).",
                 (unsigned long)nt->FileHeader.TimeDateStamp);
        log_line("ERROR: %s", g_fail_reason);
        return;
    }

    /* verify every site first: all or nothing */
    int i, n = sizeof patches / sizeof patches[0];
    for (i = 0; i < n; i++) {
        BYTE want[64];
        int len = hexbytes(patches[i].orig, want, sizeof want);
        if (len != patches[i].len || memcmp((void *)patches[i].addr, want, len) != 0) {
            snprintf(g_fail_reason, sizeof g_fail_reason,
                     "Creed.exe does not match the original at 0x%08lX.\n"
                     "If you used patch v1.x, put back your original Creed.exe.",
                     (unsigned long)patches[i].addr);
            log_line("ERROR: %s", g_fail_reason);
            return;
        }
    }
    for (i = 0; i < n; i++) {
        BYTE buf[64];
        int len = patches[i].len;
        if (patches[i].target) {
            DWORD rel = (DWORD)patches[i].target - (patches[i].addr + 5);
            buf[0] = 0xE9;
            memcpy(buf + 1, &rel, 4);
            memset(buf + 5, 0x90, len - 5);
        } else {
            hexbytes(patches[i].bytes, buf, sizeof buf);
        }
        if (!write_mem((void *)patches[i].addr, buf, len)) {
            log_line("  FAIL 0x%08lX  %s (VirtualProtect %lu)", (unsigned long)patches[i].addr,
                 patches[i].what, GetLastError());
            snprintf(g_fail_reason, sizeof g_fail_reason, "could not write to Creed.exe memory");
            return;
        }
        log_line("  ok   0x%08lX  %s", (unsigned long)patches[i].addr, patches[i].what);
    }
    patch_label(base);
    g_patch_ok = 1;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
        char *slash = (n && n < MAX_PATH) ? strrchr(exe, '\\') : NULL;
        if (slash) { slash[1] = 0; strcpy(g_game_dir, exe); }
        snprintf(g_log_path, sizeof g_log_path, "%screedfix.log", g_game_dir);
        DeleteFileA(g_log_path);
        log_line("The Creed unofficial patch v2.0 (creedfix dinput.dll) - by Andromeda Kiwi + Claude");
        log_line("Game folder: %s", g_game_dir);
        apply_patches();
        log_line(g_patch_ok ? "All fixes applied." : "Fixes NOT applied - game runs unpatched.");
    }
    return TRUE;
}
