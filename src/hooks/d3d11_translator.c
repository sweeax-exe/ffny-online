/*
 * Stand up a graphics device for the push-buffer translator to draw through:
 * Direct3D 11 on Windows, the toolkit's Vulkan device elsewhere. The device,
 * the frame-end hook and the capture are the same on both; only the window
 * differs, and off Windows it lives in src/host_posix.c.
 *
 * Written for Direct3D 11 first, which is why the names say so:
 *
 * This title's Direct3D 8 is statically linked into the XBE, so it was
 * recompiled along with the game and never calls the runtime's own Direct3D.
 * That leaves the runtime's translator, src/nv2a/nv2a_pgraph_d3d11.c, with no
 * device: it renders through xbox_GetD3DDevice(), which only returns one after
 * something has gone through the factory's CreateDevice path.
 *
 * So the host program creates it. Nothing about it is the title's: it is our
 * window, our swap chain, and the title never learns it exists. The title
 * keeps building its own command stream exactly as it did, the executor in
 * src/kernel/nv2a_pb_exec.c keeps decoding it, and each decoded method is
 * handed to the translator, which turns it into draw calls against this
 * device.
 *
 * That is the documented upgrade path away from the executor's software
 * rasteriser, which can only draw flat untextured geometry already in screen
 * space. It also avoids the alternative, which is identifying and replacing
 * every Direct3D 8 entry point in the lifted image by address; this route
 * needs no symbols at all, because the command stream is the interface.
 *
 * Opt-in through RECOMP_PB_D3D11, which the same variable gates in the
 * executor. Without it nothing here runs and the software path is unchanged.
 */

#include "host.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <dxgi.h>
#endif
#include "d3d8_xbox.h"
#include "nv2a_pgraph_d3d11.h"
#include "texture_pack.h"            /* texture_pack_stats: the HD pack's resident bytes for frames.csv */
#include "pc_settings.h"
#include "pc_input.h"
#include "pc_ui.h"
#include "recomp_settings.h"
#include "recorder.h"
#include "input_latency.h"
#include "d3d8_present.h"
#include "frame_start.h"
#include "run_end.h"
#include "d3d8_readback.h"

/* The title sets a 640x480 mode. Matching it keeps the translator's screen
 * space and ours the same, so a vertex the title placed at 320,240 lands in
 * the middle rather than somewhere that needs explaining. */
#define TRANSLATOR_WIDTH   640
#define TRANSLATOR_HEIGHT  480

static void capture_backbuffer(IDirect3DDevice8 *dev);
/* F9 in the game window: the picture as it is now goes to picture-report-<time>.bmp beside
 * settings.ini, and the next frame's batches to the log (nv2a_pb_dump_next_frame), so a player
 * who sees something wrong on screen can send both. */
static volatile LONG s_report_shot;
static char s_report_path[MAX_PATH * 2];

/* F9, or a pad's four shoulder buttons held for two seconds (pc_ui.cpp report_pad_poll). Any thread. */
void d3d11_translator_f9(void)
{
    extern int bug_report_f9(void);     /* bug_report.c: one a minute */
    if (bug_report_f9()) InterlockedExchange(&s_report_shot, 1);
}

static int   s_ready;

void d3d11_translator_pump(void);
void d3d11_translator_report(void);

#if defined(_WIN32)

static HWND  s_window;

/* Borderless full screen: the window loses its frame and covers the monitor
 * it is on. No display-mode change, so Alt-Tab is instant and the swap chain
 * simply follows the window's new size (the toolkit's d3d8_present.c).
 *
 * Everything here runs on the window's own thread. A change that starts
 * anywhere else -- the settings file's owner, later an overlay -- is posted to
 * it as WM_APP_FULLSCREEN. */
#define WM_APP_FULLSCREEN  (WM_APP + 1)
#define WM_APP_RESIZE      (WM_APP + 2)     /* wParam, lParam: the client size to give the window */

static int s_fullscreen;
static WINDOWPLACEMENT s_windowed_placement = { sizeof(WINDOWPLACEMENT) };

static void set_fullscreen(HWND h, int on)
{
    if (!!on == s_fullscreen)
        return;
    if (on) {
        MONITORINFO mi;
        mi.cbSize = sizeof(mi);
        if (!GetWindowPlacement(h, &s_windowed_placement) ||
            !GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi))
            return;
        s_fullscreen = 1;
        SetWindowLongPtrW(h, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        s_fullscreen = 0;
        SetWindowLongPtrW(h, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPlacement(h, &s_windowed_placement);
        SetWindowPos(h, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    fprintf(stderr, "[TRANS] %s\n", on ? "full screen" : "windowed");
    fflush(stderr);
}

/* The pointer. It hides over the game when it has been still for two seconds
 * (always, in full screen), and in full screen it cannot leave the window, so
 * a click aimed at the game never lands on another monitor and takes the focus
 * away. [input] hide_cursor and confine_cursor turn each off. */
#define CURSOR_TIMER      1
#define CURSOR_IDLE_MS    2000

static ULONGLONG s_mouse_moved;
static int s_cursor_hidden;
static int s_clipped;

static int cursor_hide_wanted(void)
{
    /* Never while the overlay is open: it is a menu, and the pointer is how you use it. */
    return recomp_settings_get("input", "hide_cursor", 1) && !pc_ui_overlay_open();
}

static void update_cursor(HWND h)
{
    POINT p;
    RECT client;
    int focused = GetForegroundWindow() == h && !IsIconic(h);
    int clip = focused && s_fullscreen && recomp_settings_get("input", "confine_cursor", 1);

    if (clip != s_clipped) {
        if (clip) {
            RECT r;
            POINT tl;
            tl.x = tl.y = 0;
            if (GetClientRect(h, &r) && ClientToScreen(h, &tl)) {
                r.left += tl.x; r.right += tl.x; r.top += tl.y; r.bottom += tl.y;
                ClipCursor(&r);
            }
        } else {
            ClipCursor(NULL);
        }
        s_clipped = clip;
        fprintf(stderr, "[TRANS] pointer %s\n", clip ? "confined to the window" : "released");
        fflush(stderr);
    }
    if (!cursor_hide_wanted()) {
        s_cursor_hidden = 0;
        return;
    }
    if (!s_cursor_hidden && focused && GetCursorPos(&p) && ScreenToClient(h, &p) &&
        GetClientRect(h, &client) && PtInRect(&client, p) &&
        GetTickCount64() - s_mouse_moved > CURSOR_IDLE_MS) {
        s_cursor_hidden = 1;
        SetCursor(NULL);
    }
}

/* Remember the size the player dragged the window to. */
static void remember_window_size(HWND h)
{
    RECT r;
    if (s_fullscreen || IsZoomed(h) || IsIconic(h) || !GetClientRect(h, &r))
        return;
    if (r.right > 0 && r.bottom > 0) {
        pc_display_set("window_width", (int)r.right);
        pc_display_set("window_height", (int)r.bottom);
    }
}

static LRESULT CALLBACK translator_wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    /* Keys, mouse buttons, the wheel and focus go to the input layer first; it
     * only watches, so the cases below handle them as before. */
    if (pc_ui_window_message(h, msg, wp, lp))
        return 0;
    pc_input_window_message(h, msg, wp, lp);
    switch (msg) {
    case WM_SYSKEYDOWN:
        /* Alt+Enter. Bit 30 is set on auto-repeat: one toggle per press. */
        if (wp == VK_RETURN && (lp & (1 << 29)) && !(lp & (1 << 30))) {
            pc_display_set("fullscreen", !s_fullscreen);
            return 0;
        }
        break;
    case WM_SYSCHAR:
        if (wp == VK_RETURN)
            return 0;   /* no beep for the Alt+Enter just handled */
        break;
    case WM_KEYDOWN:
        if (wp == VK_F9 && !(lp & (1 << 30))) {     /* a picture report: see capture_backbuffer */
            d3d11_translator_f9();
            return 0;
        }
        if (wp == VK_F11 && !(lp & (1 << 30))) {
            pc_display_set("fullscreen", !s_fullscreen);
            return 0;
        }
        break;
    case WM_APP_FULLSCREEN:
        set_fullscreen(h, (int)wp);
        return 0;
    case WM_APP_RESIZE: {
        /* The window-size setting changed (from the overlay): give a windowed, unmaximised window that size. */
        RECT now, want;
        if (s_fullscreen || IsZoomed(h) || IsIconic(h) || !GetClientRect(h, &now))
            return 0;
        if (now.right == (LONG)wp && now.bottom == (LONG)lp)
            return 0;
        want.left = want.top = 0;
        want.right = (LONG)wp;
        want.bottom = (LONG)lp;
        AdjustWindowRect(&want, WS_OVERLAPPEDWINDOW, FALSE);
        SetWindowPos(h, NULL, 0, 0, want.right - want.left, want.bottom - want.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_EXITSIZEMOVE:
        remember_window_size(h);
        break;
    case WM_MOUSEMOVE:
        s_mouse_moved = GetTickCount64();
        if (s_cursor_hidden) {
            s_cursor_hidden = 0;
            SetCursor(LoadCursorW(NULL, IDC_ARROW));
        }
        break;
    case WM_TIMER:
        if (wp == CURSOR_TIMER) {
            update_cursor(h);
            return 0;
        }
        break;
    case WM_SIZE: case WM_MOVE:
        /* The confinement rectangle follows the window. */
        if (s_clipped) {
            ClipCursor(NULL);
            s_clipped = 0;
        }
        update_cursor(h);
        break;
    case WM_SETFOCUS: case WM_KILLFOCUS:
        update_cursor(h);
        break;
    case WM_SETCURSOR:
        /* No pointer over the picture in full screen, or once it has been
         * still for a while. */
        if (LOWORD(lp) == HTCLIENT && cursor_hide_wanted() && (s_fullscreen || s_cursor_hidden)) {
            SetCursor(NULL);
            return TRUE;
        }
        break;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = 320;
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = 240;
        return 0;
    case WM_ERASEBKGND:
        return 1;       /* the renderer paints every pixel, bars included */
    }
    /* Closing the window ends the run. Left to DefWindowProc it would destroy
     * the window and leave the title running with nothing to draw into; the
     * log line keeps a deliberate close from reading like a crash. */
    if (msg == WM_CLOSE) {
        pc_input_stop();        /* a pad must not be left vibrating */
        run_end_closing();
        fprintf(stderr, "[TRANS] window closed by the user; exiting\n");
        fflush(stderr);
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 0);
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static HWND make_window(void)
{
    WNDCLASSEXW wc;
    RECT r, work;
    int x, y, w, h;

    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = translator_wndproc;
    wc.hInstance     = GetModuleHandleW(NULL);
    wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
    /* The shield from the exe's own resources (src/defjam.rc.in, id 1): title bar, taskbar, Alt+Tab. */
    wc.hIcon         = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    wc.hIconSm       = (HICON)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                         GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.lpszClassName = L"DefJamRecompTranslator";
    RegisterClassExW(&wc);

    /* The window is the size the settings ask for, no larger than the desktop
     * allows, and centred. The title still renders 640x480 units into its own
     * target; the picture is scaled into whatever this turns out to be. */
    r.left = 0; r.top = 0;
    r.right = pc_display("window_width", TRANSLATOR_WIDTH * 2);
    r.bottom = pc_display("window_height", TRANSLATOR_HEIGHT * 2);
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    w = r.right - r.left;
    h = r.bottom - r.top;
    x = y = CW_USEDEFAULT;
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        if (w > work.right - work.left) w = work.right - work.left;
        if (h > work.bottom - work.top) h = work.bottom - work.top;
        x = work.left + (work.right - work.left - w) / 2;
        y = work.top + (work.bottom - work.top - h) / 2;
    }

    /* RECOMP_WINDOW_BACKGROUND=1 (test runs): the window opens beyond the left edge of the
     * desktop and without taking the focus, so a run never covers what the person at the PC
     * is doing; the picture is still rendered and captured as usual. */
    if (getenv("RECOMP_WINDOW_BACKGROUND")) {
        x = GetSystemMetrics(SM_XVIRTUALSCREEN) - w - 64;
        y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        /* RECOMP_TEST_WINDOW_AT=<x>,<y>[,full]: on the desktop after all, still without the focus, for a
         * run that measures what the display shows (latency, pacing); full: borderless on that monitor. */
        if (getenv("RECOMP_TEST_WINDOW_AT"))
            sscanf(getenv("RECOMP_TEST_WINDOW_AT"), "%d,%d", &x, &y);
    }

    return CreateWindowExW(getenv("RECOMP_WINDOW_BACKGROUND") ? WS_EX_NOACTIVATE : 0, L"DefJamRecompTranslator",
                           L"Def Jam: Fight for NY", WS_OVERLAPPEDWINDOW,
                           x, y, w, h,
                           NULL, NULL, GetModuleHandleW(NULL), NULL);
}

/* display.window_width or window_height changed, on whichever thread changed it. */
static void window_size_setting_changed(int width, int height)
{
    if (s_window)
        PostMessageW(s_window, WM_APP_RESIZE, (WPARAM)width, (LPARAM)height);
}

/* display.fullscreen changed, on whichever thread changed it. */
static void fullscreen_setting_changed(int fullscreen)
{
    if (s_window)
        PostMessageW(s_window, WM_APP_FULLSCREEN, (WPARAM)fullscreen, 0);
}

/* The window lives on a thread of its own, which creates it and then does
 * nothing but pump its messages.
 *
 * A window's messages go to the thread that created it. This one used to be
 * created on the main thread, which then becomes the title's main thread and
 * never looks at its queue again, while the pump ran on the GPU executor's
 * thread -- where PeekMessage sees only that thread's own windows. Nothing
 * ever serviced the window. That went unnoticed until something needed an
 * answer from it: a click, focus leaving or returning, Alt-Tab. Five seconds
 * later Windows marked it Not Responding and painted a frozen ghost over it
 * for good. Direct3D presents from the executor thread as before; a swap
 * chain does not need its window's thread, only for that thread to answer. */
static HANDLE s_window_ready;

static DWORD WINAPI window_thread(LPVOID unused)
{
    MSG msg;
    (void)unused;
    /* Real pixels on a scaled desktop: without this Windows renders the
     * window small and stretches it, which blurs the picture and makes "full
     * screen" less than the display's resolution. Windows 10 1703 and later;
     * absent, the window is merely scaled. */
    {
        typedef BOOL (WINAPI *SetDpiContext)(HANDLE);
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        SetDpiContext set = user32
            ? (SetDpiContext)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext") : NULL;
        if (set)
            set((HANDLE)(INT_PTR)-4);   /* PER_MONITOR_AWARE_V2 */
    }
    s_window = make_window();
    if (s_window) {
        ShowWindow(s_window, getenv("RECOMP_WINDOW_BACKGROUND") ? SW_SHOWNOACTIVATE : SW_SHOW);
        s_mouse_moved = GetTickCount64();
        SetTimer(s_window, CURSOR_TIMER, 250, NULL);
        pc_input_set_focus(GetFocus() == s_window);
        pc_settings_on_fullscreen(fullscreen_setting_changed);
        pc_settings_on_window_size(window_size_setting_changed);
        pc_ui_set_window(s_window);
        if (pc_display("fullscreen", 0) && !getenv("RECOMP_WINDOW_BACKGROUND"))
            set_fullscreen(s_window, 1);
        if (getenv("RECOMP_WINDOW_BACKGROUND") && getenv("RECOMP_TEST_WINDOW_AT") &&
            strstr(getenv("RECOMP_TEST_WINDOW_AT"), "full"))
            set_fullscreen(s_window, 1);
    }
    SetEvent(s_window_ready);
    if (!s_window)
        return 1;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

#else

int host_posix_open_window(int width, int height, const char *title);

#endif /* _WIN32 */

int d3d11_translator_init(void)
{
    IDirect3D8 *d3d;
    IDirect3DDevice8 *dev = NULL;
    D3DPRESENT_PARAMETERS pp;
    HRESULT hr;

    if (s_ready)
        return 1;
    if (!getenv("RECOMP_PB_D3D11"))
        return 0;

#if defined(_WIN32)
    s_window_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    {
        HANDLE th = s_window_ready ? CreateThread(NULL, 0, window_thread, NULL, 0, NULL) : NULL;
        if (!th) {
            fprintf(stderr, "[TRANS] could not start the window thread (error %lu)\n",
                    GetLastError());
            return 0;
        }
        CloseHandle(th);
    }
    WaitForSingleObject(s_window_ready, INFINITE);
    if (!s_window) {
        fprintf(stderr, "[TRANS] could not create a window\n");
        return 0;
    }
#else
    /* No window is not fatal here: the device then draws off screen, which
     * is what a run without a display uses. */
    if (!host_posix_open_window(pc_display("window_width", TRANSLATOR_WIDTH * 2),
                                pc_display("window_height", TRANSLATOR_HEIGHT * 2),
                                "Def Jam: Fight for NY"))
        fprintf(stderr, "[TRANS] no window; frames are drawn off screen\n");
#endif

    d3d = xbox_Direct3DCreate8(0);
    if (!d3d) {
        fprintf(stderr, "[TRANS] Direct3DCreate8 returned nothing\n");
        return 0;
    }

    memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth        = TRANSLATOR_WIDTH;
    pp.BackBufferHeight       = TRANSLATOR_HEIGHT;
    pp.BackBufferFormat       = D3DFMT_A8R8G8B8;
    pp.BackBufferCount        = 1;
    pp.SwapEffect             = D3DSWAPEFFECT_DISCARD;
#if defined(_WIN32)
    pp.hDeviceWindow          = s_window;
#endif
    pp.Windowed               = TRUE;
    pp.EnableAutoDepthStencil = FALSE;

    hr = d3d->lpVtbl->CreateDevice(d3d, 0, 1 /* HAL */,
#if defined(_WIN32)
                                   s_window,
#else
                                   NULL,
#endif
                                   0x00000040 /* SOFTWARE_VERTEXPROCESSING */,
                                   &pp, &dev);
    if (FAILED(hr) || !dev) {
        fprintf(stderr, "[TRANS] CreateDevice failed (0x%08lX)\n", (unsigned long)hr);
        return 0;
    }

#if defined(_WIN32)
    /* At most one frame queued ahead of the display (RECOMP_FRAME_LATENCY=1..3; DXGI's default is
     * 3). With vsync on, the default let the title run three presents ahead of the screen, about
     * 50 ms between a press and its picture, offline as well: counters and grabs came late
     * (players' reports, 2026-10-24). */
    {
        extern void *d3d8_GetD3D11Device(void);
        const char *e = getenv("RECOMP_FRAME_LATENCY");
        int frames = e && *e >= '1' && *e <= '3' ? *e - '0' : 1;
        IUnknown *device = (IUnknown *)d3d8_GetD3D11Device();
        IDXGIDevice1 *dxgi = NULL;
        if (device && SUCCEEDED(device->lpVtbl->QueryInterface(device, &IID_IDXGIDevice1, (void **)&dxgi))) {
            HRESULT lr = dxgi->lpVtbl->SetMaximumFrameLatency(dxgi, (UINT)frames);
            fprintf(stderr, "[TRANS] frames queued ahead of the display: at most %d%s\n", frames,
                    SUCCEEDED(lr) ? "" : " (not taken)");
            dxgi->lpVtbl->Release(dxgi);
        }
    }
#endif
    pgraph_d3d11_init();
    s_ready = 1;
    fprintf(stderr, "[TRANS] translator ready: %ux%u picture in a %dx%d window, "
                    "push-buffer methods will be forwarded\n",
            TRANSLATOR_WIDTH, TRANSLATOR_HEIGHT,
            pc_display("window_width", 0), pc_display("window_height", 0));
    fflush(stderr);
    return 1;
}

/* The play-test recorder's share of a frame (recorder.c): a picture for its
 * ring when it asks for one, and the frame's measurements. Nothing runs unless
 * [debug] record is on.
 *
 * The picture is read back asynchronously where the device can
 * (tools/xboxrecomp/src/d3d/d3d8_readback.h: Direct3D 11 and Vulkan): the copy
 * starts here and is collected a frame or two later, filed under the frame that
 * asked (recorder_picture_tagged). Where it cannot (OpenGL, a multisampled
 * target, every slot busy) the picture is read back at once, the way
 * capture_backbuffer reads it. RECOMP_RECORD_SYNC=1 always reads at once, to
 * compare the two costs (capture_ms in frames.csv). */
static void recorder_picture_now(IDirect3DDevice8 *dev, uint64_t tag, const uint8_t (*gamma)[256])
{
    IDirect3DSurface8 *surf = NULL;
    D3DLOCKED_RECT lr;
    extern unsigned d3d8_GetRenderScale(void);
    extern float d3d8_GetCanvasScaleX(void);
    uint32_t sw = (uint32_t)(TRANSLATOR_WIDTH * d3d8_GetCanvasScaleX() + 0.5f);
    uint32_t sh = TRANSLATOR_HEIGHT * d3d8_GetRenderScale();

    if (FAILED(dev->lpVtbl->GetBackBuffer(dev, 0, 0, &surf)) || !surf)
        return;
    memset(&lr, 0, sizeof(lr));
    if (SUCCEEDED(surf->lpVtbl->LockRect(surf, &lr, NULL, D3DLOCK_READONLY)) && lr.pBits) {
        if (tag)
            recorder_picture_tagged(tag, (const uint8_t *)lr.pBits, lr.Pitch, (int)sw, (int)sh, 0, gamma);
        else
            recorder_picture((const uint8_t *)lr.pBits, lr.Pitch, (int)sw, (int)sh, gamma);
        surf->lpVtbl->UnlockRect(surf);
    }
    /* Direct3D 11's GetBackBuffer makes a new surface, holding the texture, every call. */
    surf->lpVtbl->Release(surf);
}

static double recorder_capture(IDirect3DDevice8 *dev)
{
    static int async = -1;          /* -1 not decided, 0 read at once, 1 asynchronous */
    extern uint8_t g_recomp_gamma[3][256];
    extern int g_recomp_gamma_on;
    const uint8_t (*gamma)[256] = g_recomp_gamma_on ? (const uint8_t (*)[256])g_recomp_gamma : NULL;
    D3D8Readback rb;
    double start = 0.0;
    int polled = 0;

    if (async < 0) {
        const char *e = getenv("RECOMP_RECORD_SYNC");
        async = (e && *e == '1') ? 0 : 1;
    }
    if (async) {
        start = recorder_now_ms();
        /* The pictures asked for a frame or two ago. */
        while (d3d8_readback_poll(&rb)) {
            recorder_picture_tagged(rb.tag, rb.pixels, rb.pitch, (int)rb.width, (int)rb.height, rb.bgra, gamma);
            polled = 1;
        }
    }
    if (!recorder_picture_wanted())
        return polled ? recorder_now_ms() - start : 0.0;
    if (!polled)
        start = recorder_now_ms();
    if (async) {
        uint64_t tag = recorder_picture_request();
        int r = tag ? d3d8_readback_begin(tag) : 1;
        if (r < 0) {
            async = 0;              /* this device has no asynchronous path: stop asking */
            fprintf(stderr, "[RECORD] pictures are read back synchronously on this device\n");
        }
        if (r <= 0)
            recorder_picture_now(dev, tag, gamma);
    } else {
        recorder_picture_now(dev, 0, gamma);
    }
    return recorder_now_ms() - start;
}

static void recorder_frame_done(double present_ms, double capture_ms)
{
    extern int g_xa2_dropped, g_xa2_starved;
    extern long long defjam_test_current_step(void);
    PgraphD3D11Stats st;
    RecorderFrameIn in;

    memset(&in, 0, sizeof in);
    pgraph_d3d11_get_stats(&st);
    in.present_ms = present_ms;
    in.capture_ms = capture_ms;
    in.draws = st.draw_calls;
    in.vertices = st.vertices_submitted;
    in.clears = st.clears;
    in.audio_dropped = g_xa2_dropped;
    in.audio_dry = g_xa2_starved;
    in.step = defjam_test_current_step();
    in.tex_uploads = st.textures_uploaded;
    in.tex_evictions = st.texture_evictions;
    in.tex_upload_bytes = st.texture_upload_bytes;
    in.tex_cached = st.textures_cached;
    in.tex_cache_bytes = st.texture_cache_bytes;
    {
        uint64_t resident = 0;
        texture_pack_stats(&resident, NULL);
        in.hd_cache_bytes = resident;
    }
    /* Where the log has got to: with this in every row, scripts/bug-bundle.py puts each
     * log line on the frames' clock without the log's format changing. Flushing once a
     * frame also keeps the log's end on disk if the process is killed. */
    fflush(stderr);
    in.log_bytes = (long long)ftell(stderr);
    recorder_frame_end(&in);
}

#if defined(_WIN32)
/* Windows only: the refresh rate is read through Win32, and the presenter that
 * paces frames (d3d8_present.c) is the Direct3D 11 one. */

/* The refresh rate of the display the window is on, 0 when unknown. Whole
 * hertz, as the presenter reads it: a 59.94 Hz mode reads 59. */
static unsigned window_refresh_hz(void)
{
    MONITORINFOEXW mi;
    DEVMODEW mode;
    if (!s_window)
        return 0;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    memset(&mode, 0, sizeof mode);
    mode.dmSize = sizeof mode;
    if (!GetMonitorInfoW(MonitorFromWindow(s_window, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&mi) ||
        !EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &mode))
        return 0;
    return (unsigned)mode.dmDisplayFrequency;
}

/* One log line when the display's refresh rate, the window mode or who paces
 * the frames changes, read about once a second. Whether vsync paces the game
 * depends on the refresh rate (a multiple of 60 Hz) as well as the setting, and
 * a 60 fps game on a 75, 144 or 165 Hz display shows its frames for an uneven
 * number of refreshes, which looks choppy while the frame counter says 60
 * (issue #67). Without this line a log cannot tell that case apart. */
static void log_display_pacing(void)
{
    extern int d3d8_present_sync_interval(void);
    extern int d3d8_present_display_paced(void);
    static unsigned countdown, last_hz = ~0u;
    static int last_interval = -2, last_fullscreen = -1, last_paced = -1;
    unsigned hz;
    int interval, paced, vsync;

    if (countdown) {
        countdown--;
        return;
    }
    countdown = 60;
    hz = window_refresh_hz();
    interval = d3d8_present_sync_interval();
    paced = d3d8_present_display_paced();
    if (hz == last_hz && interval == last_interval && s_fullscreen == last_fullscreen && paced == last_paced)
        return;
    last_hz = hz;
    last_interval = interval;
    last_fullscreen = s_fullscreen;
    last_paced = paced;
    vsync = pc_display("vsync", 1);
    if (paced)
        fprintf(stderr, "[DISPLAY] refresh %u Hz, %s, vsync on: the display paces frames "
                        "(sync interval %d)\n",
                hz, s_fullscreen ? "full screen" : "windowed", interval);
    else
        fprintf(stderr, "[DISPLAY] refresh %u Hz, %s, vsync %s: the game's 60 fps timer paces frames%s\n",
                hz, s_fullscreen ? "full screen" : "windowed", vsync ? "on" : "off",
                !vsync ? ""
                : hz ? " (refresh is not a multiple of 60 Hz; motion can judder)"
                     : " (refresh rate unknown)");
}
#endif /* _WIN32 */

/* Put the frame on screen.
 *
 * pgraph_d3d11_flush() submits whatever geometry was still batched and counts
 * the frame, but it does not present: the translator draws into a device it
 * did not create and does not own the swap chain. So the host presents, which
 * is also where the window has to be pumped and the counters read. Without
 * this every frame is rendered correctly and then discarded, which looks
 * exactly like a renderer that does nothing. */
void defjam_occluder_frame_end(void);

/* Whose the present is: the executor's thread owns the D3D11 contexts and presents every frame (below); the game's
 * thread presents only a stall's picture again (present_again), and only while the executor has nothing to run.
 * There is no ID3D11Multithread protection: the two must never be in D3D together. */
enum { PRESENT_FREE, PRESENT_EXECUTOR, PRESENT_AGAIN };
static volatile LONG s_present_owner = PRESENT_FREE;

/* RECOMP_TEST_SLOW_EXECUTOR=<ms> (tests): one frame's end takes this long, the first one that comes while an online
 * fight has waited 8 ms or more for another player: what a driver's stall then looks like to present_again. */
static void test_slow_executor(void)
{
    extern volatile LONG g_netplay_step_wait;
    static int ms = -1;
    if (ms < 0) {
        const char *e = getenv("RECOMP_TEST_SLOW_EXECUTOR");
        ms = e && *e ? atoi(e) : 0;
    }
    if (ms > 0 && InterlockedCompareExchange(&g_netplay_step_wait, 0, 0) >= 8) {
        int t = ms;
        ms = 0;
        fprintf(stderr, "[TRANS] test: the executor sleeps %d ms in a frame's end (thread %lu)\n", t, (unsigned long)GetCurrentThreadId());
        Sleep((DWORD)t);
        fprintf(stderr, "[TRANS] test: the executor goes on\n");
    }
}

void d3d11_translator_frame_end(void)
{
    defjam_occluder_frame_end();
    IDirect3DDevice8 *dev;

    if (!s_ready)
        return;
    dev = xbox_GetD3DDevice();
    if (dev) {
#if defined(_WIN32)
        extern uint64_t g_xbox_nv2a_flip_stall_ns, xbox_HostNowNs(void);
        uint64_t spare = xbox_HostNowNs() - g_xbox_nv2a_flip_stall_ns;     /* the frame lay finished this long */
        int drawn = d3d8_present_frame_drawn();
#endif
        while (InterlockedCompareExchange(&s_present_owner, PRESENT_EXECUTOR, PRESENT_FREE) != PRESENT_FREE)
            Sleep(0);       /* a present_again under way: at most a display refresh */
        test_slow_executor();
        double capture_ms = 0.0, present_at = 0.0;
        int recording = recorder_on();
        capture_backbuffer(dev);
        if (recording) {
            recorder_frame_begin();
            capture_ms = recorder_capture(dev);
            present_at = recorder_now_ms();
        }
        {
#if defined(_WIN32)
            if (input_latency_on())
                input_latency_flip(xbox_HostNowNs() - g_xbox_nv2a_flip_stall_ns, input_latency_semaphore());
#endif
            input_latency_present(1);
        }
#if defined(_WIN32)
        uint64_t presenting = xbox_HostNowNs();
#endif
        dev->lpVtbl->Present(dev, NULL, NULL, NULL, NULL);
        input_latency_present(0);
#if defined(_WIN32)
        /* A present the display paces waits for it: that is spare time too, and the GPU has until the
         * blank after it. */
        if (d3d8_present_display_paced())
            frame_start_presented(spare + (xbox_HostNowNs() - presenting), 1, 1);
        else
            frame_start_presented(spare, drawn, 0);
        {
            unsigned queued = 0, shown = 0;
            long long qpc = 0;
            if (input_latency_on() && d3d8_present_statistics(&queued, &shown, &qpc))
                input_latency_shown(queued, shown, qpc);
        }
#endif
        if (recording)
            recorder_frame_done(recorder_now_ms() - present_at, capture_ms);
        /* While the display paces the presents (display.vsync on a 60, 120,
         * 180 or 240 Hz display) it is the frame clock, and the executor's
         * 60 Hz flip timer would drift against it. Loosen the timer to a
         * ceiling just above 60 instead of removing it: a minimised or covered
         * window presents at once, and the title must not run away then. */
        {
            extern void xbox_Nv2aSetFlipHz(int hz);
            xbox_Nv2aSetFlipHz(d3d8_present_display_paced() ? 63 : 0);
        }
#if defined(_WIN32)
        log_display_pacing();
#endif
        InterlockedExchange(&s_present_owner, PRESENT_FREE);
    }
    d3d11_translator_pump();
    d3d11_translator_report();
}

/* Save what was actually rendered, straight out of the back buffer.
 *
 * Needed because the alternative is screenshotting the desktop, which catches
 * whatever else is on it. This reads only our own render target, so it is
 * bounded to the thing being tested, and it is also what the golden-image
 * comparison in docs/02-test-plan.md needs.
 *
 * Writes a 24-bit BMP, which needs no library and which anything opens. Set
 * RECOMP_TRANS_SHOT=<path> and the next presented frame lands there. */
static void capture_backbuffer(IDirect3DDevice8 *dev)
{
    const char *path = getenv("RECOMP_TRANS_SHOT");
    IDirect3DSurface8 *surf = NULL;
    D3DLOCKED_RECT lr;
    FILE *f;
    uint32_t w = TRANSLATOR_WIDTH, h = TRANSLATOR_HEIGHT;
    uint32_t row = ((w * 3) + 3) & ~3u;
    uint8_t hdr[54];
    uint32_t y, x, size;
    extern unsigned d3d8_GetRenderScale(void);
    extern float d3d8_GetCanvasScaleX(void);
    uint32_t sc = d3d8_GetRenderScale();
    /* The target's size: the title's times the render scale, wider across when
     * it is a widescreen canvas (docs/widescreen/02-design.md). */
    uint32_t sw = (uint32_t)(TRANSLATOR_WIDTH * d3d8_GetCanvasScaleX() + 0.5f);
    uint32_t sh = TRANSLATOR_HEIGHT * sc;
    const char *native_shot = getenv("RECOMP_TRANS_SHOT_NATIVE");
    const char *wide_shot = getenv("RECOMP_TRANS_SHOT_WIDE");
    /* HD review needs actual rendered pixels; regression captures stay 640x480
     * (a widescreen canvas squeezed to the title's coordinates); WIDE keeps the
     * canvas's shape at the title's height. */
    if (native_shot && !strcmp(native_shot,"1")) {
        w = sw; h = sh;
    } else if (wide_shot && !strcmp(wide_shot, "1")) {
        w = (sw + sc / 2) / sc;
    }
    row = ((w * 3) + 3) & ~3u;

    char named[512];
    /* The frames the caller asked for, ascending. One frame writes to the path
     * as given; a list ("1300,1900,2600") writes one file per frame with the
     * frame number before the extension, so a single run shows when the
     * picture changes. The first few frames are cleared and nothing else,
     * because the title is still loading, so frame zero says nothing. */
    static uint32_t want[16];
    static int nwant = -1, next;
    static uint32_t seen;
    /* Or by time: RECOMP_TRANS_SHOT_SECS=150,165.5 takes the first frame
     * presented after each point, in seconds since process start (or since
     * RECOMP_SCRIPT_ANCHOR's file open) -- the clock
     * RECOMP_PAD_SCRIPT uses. Frame numbers drift by hundreds between runs, so
     * a frame list cannot be aimed at the screen a scripted press leads to.
     * Files are named <stem>-<secs>s<ext>. An "@file#N" entry puts the times
     * after it on xbox_FileOpenSeconds's clock instead, as in RECOMP_PAD_SCRIPT:
     * RECOMP_TRANS_SHOT_SECS=20,@main.mus#1,3,10. */
    static double want_secs[16];
    static char want_base[16][64];
    static int by_secs;
    double now_secs = 0.0;
    long step_shot = 0;

    /* A capture asked for at a fight step (RECOMP_TEST_SHOT, test_telemetry.c):
     * with step-timed input and pinned seeds the game's state at a step is the
     * same every run, so this frame can be compared with a baseline. It takes
     * precedence over, and does not consume, the frame and time lists below. */
    {
        extern long defjam_test_shot_due(void);
        const char *stem = getenv("RECOMP_TEST_SHOT");
        step_shot = (stem && *stem) ? defjam_test_shot_due() : 0;
        if (step_shot) {
            const char *dot = strrchr(stem, '.');
            int n = dot ? (int)(dot - stem) : (int)strlen(stem);
            snprintf(named, sizeof(named), "%.*s-step%ld%s", n, stem, step_shot, dot ? dot : "");
            path = named;
        }
    }
    {
        /* RECOMP_TEST_PICTURE_REPORT_SECS=<secs>: a test presses F9 once at that point on the pad
         * script's clock (RECOMP_SCRIPT_ANCHOR). Only with RECOMP_ACCOUNT_SERVER set, so a test's
         * report goes to a local service (or a closed port), never to the players' one. */
        static double test_f9 = -2.0;
        if (test_f9 == -2.0) {
            const char *e = getenv("RECOMP_TEST_PICTURE_REPORT_SECS");
            const char *acc = getenv("RECOMP_ACCOUNT_SERVER");
            test_f9 = (e && *e && acc && *acc) ? atof(e) : -1.0;
        }
        {   /* RECOMP_TEST_PICTURE_REPORT_STEP=<n>: the same at lockstep step n of the first online match */
            static long test_step = -2;
            if (test_step == -2) {
                const char *e = getenv("RECOMP_TEST_PICTURE_REPORT_STEP");
                const char *acc = getenv("RECOMP_ACCOUNT_SERVER");
                test_step = (e && *e && acc && *acc) ? atol(e) : -1;
            }
            if (test_step > 0) {
                extern unsigned netplay_test_step(void);
                extern int bug_report_f9(void);
                unsigned st = netplay_test_step();
                if (st >= (unsigned)test_step) {
                    test_step = -1;
                    fprintf(stderr, "[REPORT] test: F9 at online step %u\n", st);
                    if (bug_report_f9())
                        InterlockedExchange(&s_report_shot, 1);
                }
            }
        }
        if (test_f9 >= 0.0) {
            extern double xbox_ScriptSeconds(void);
            extern int bug_report_f9(void);
            double t = xbox_ScriptSeconds();
            if (t >= test_f9) {
                test_f9 = -1.0;
                fprintf(stderr, "[REPORT] test: F9 at %.1f s\n", t);
                if (bug_report_f9())
                    InterlockedExchange(&s_report_shot, 1);
            }
        }
    }
    if (!step_shot && InterlockedExchange(&s_report_shot, 0)) {
        const char *ini = pc_settings_path(), *slash;
        SYSTEMTIME t;
        GetLocalTime(&t);
        slash = ini ? strrchr(ini, '\\') : NULL;
        snprintf(s_report_path, sizeof(s_report_path), "%.*s%spicture-report-%04u%02u%02u-%02u%02u%02u.bmp",
                 slash ? (int)(slash - ini) : 0, slash ? ini : "", slash ? "\\" : "",
                 t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        path = s_report_path;
        step_shot = -1;             /* taken now, whatever the frame and time lists say */
        {
            extern void nv2a_pb_dump_next_frame(void);
            nv2a_pb_dump_next_frame();
        }
        fprintf(stderr, "[REPORT] picture report: %s, and the next frame's draws below\n", path);
        {
            extern void defjam_camera_report(void);     /* camera_watch.c: the camera and the fighters */
            defjam_camera_report();
        }
    }
    if (!step_shot) {
    if (!path || !*path)
        return;
    if (nwant < 0) {
        const char *s = getenv("RECOMP_TRANS_SHOT_FRAME");
        const char *t = getenv("RECOMP_TRANS_SHOT_SECS");
        nwant = 0;
        if (t && *t) {
            by_secs = 1;
            s = t;
        }
        while (s && *s && nwant < 16) {
            char *end;
            if (by_secs && *s == '@') {
                size_t n = strcspn(s + 1, ",");
                char base[64];
                int k;
                snprintf(base, sizeof base, "%.*s", (int)n, s + 1);
                for (k = nwant; k < 16; k++)
                    strcpy(want_base[k], base);
                {
                    /* A watch starts at its first query: make it now. */
                    extern double xbox_FileOpenSeconds(const char *spec);
                    (void)xbox_FileOpenSeconds(base);
                }
                s += 1 + n;
                s = (*s == ',') ? s + 1 : "";
                continue;
            }
            if (by_secs)
                want_secs[nwant++] = strtod(s, &end);
            else
                want[nwant++] = (uint32_t)strtoul(s, &end, 0);
            s = (*end == ',') ? end + 1 : "";
        }
    }
    if (by_secs) {
        extern double xbox_ScriptSeconds(void);   /* honours RECOMP_SCRIPT_ANCHOR */
        extern double xbox_FileOpenSeconds(const char *spec);
        if (next >= nwant)
            return;
        now_secs = want_base[next][0] ? xbox_FileOpenSeconds(want_base[next])
                                      : xbox_ScriptSeconds();
        if (now_secs < 0.0 || now_secs < want_secs[next])
            return;
    } else if (nwant > 0 && (next >= nwant || seen++ < want[next])) {
        return;
    }
    if (nwant > 1 || by_secs) {
        const char *dot = strrchr(path, '.');
        int stem = dot ? (int)(dot - path) : (int)strlen(path);
        if (by_secs)
            snprintf(named, sizeof(named), "%.*s-%gs%s", stem, path, want_secs[next],
                     dot ? dot : "");
        else
            snprintf(named, sizeof(named), "%.*s-%u%s", stem, path, seen - 1,
                     dot ? dot : "");
        path = named;
    }
    }   /* !step_shot */
    if (FAILED(dev->lpVtbl->GetBackBuffer(dev, 0, 0, &surf)) || !surf)
        return;
    memset(&lr, 0, sizeof(lr));
    if (FAILED(surf->lpVtbl->LockRect(surf, &lr, NULL, 0)) || !lr.pBits) {
        fprintf(stderr, "[TRANS] could not lock the back buffer\n");
        return;
    }

    /* The picture is made in memory and written at once: a row of captures for a video must not hold up the game. */
    uint8_t *pic = (uint8_t *)calloc(h, row), *dst;
    f = pic ? fopen(path, "wb") : NULL;
    if (f) {
        size = 54 + row * h;
        memset(hdr, 0, sizeof(hdr));
        hdr[0] = 'B'; hdr[1] = 'M';
        hdr[2] = (uint8_t)size; hdr[3] = (uint8_t)(size >> 8);
        hdr[4] = (uint8_t)(size >> 16); hdr[5] = (uint8_t)(size >> 24);
        hdr[10] = 54; hdr[14] = 40;
        hdr[18] = (uint8_t)w; hdr[19] = (uint8_t)(w >> 8);
        hdr[22] = (uint8_t)h; hdr[23] = (uint8_t)(h >> 8);
        hdr[26] = 1; hdr[28] = 24;
        fwrite(hdr, 1, sizeof(hdr), f);
        /* BMP rows run bottom to top. At a render scale above 1 the back
         * buffer is that many times the title's size, and each pixel written
         * is the mean of the block of target pixels it covers -- what the
         * window shows. (sc x sc for the usual 4:3 target.) */
        for (y = 0; y < h; y++) {
            uint32_t sy0 = (uint32_t)(((uint64_t)(h - 1 - y) * sh) / h);
            uint32_t sy1 = (uint32_t)(((uint64_t)(h - y) * sh) / h);
            if (sy1 <= sy0) sy1 = sy0 + 1;
            dst = pic + (size_t)y * row;
            /* The runtime's swap chain is R8G8B8A8 (d3d8_device.c), so the
             * locked bytes run R, G, B, A and a BMP wants B, G, R. Written in
             * the locked order, every capture had red and blue swapped -- skin
             * blue, a blue jersey orange, the Xbox B button blue -- while the
             * window was right. */
            for (x = 0; x < w; x++) {
                uint32_t sum[3] = { 0, 0, 0 }, i, j, c;
                uint32_t sx0 = (uint32_t)(((uint64_t)x * sw) / w);
                uint32_t sx1 = (uint32_t)(((uint64_t)(x + 1) * sw) / w);
                if (sx1 <= sx0) sx1 = sx0 + 1;
                for (j = sy0; j < sy1; j++) {
                    const uint8_t *src = (const uint8_t *)lr.pBits + (size_t)j * lr.Pitch;
                    for (i = sx0; i < sx1; i++)
                        for (c = 0; c < 3; c++)
                            sum[c] += src[i * 4 + c];
                }
                for (c = 0; c < 3; c++) {
                    /* The title's gamma ramp is applied at presentation,
                     * after this read; apply it here so a capture is what
                     * the window shows (recomp_manual.c). */
                    extern uint8_t g_recomp_gamma[3][256];
                    extern int g_recomp_gamma_on;
                    if (w != sw || h != sh)
                        sum[c] /= (sx1 - sx0) * (sy1 - sy0);
                    if (g_recomp_gamma_on)
                        sum[c] = g_recomp_gamma[c][sum[c] & 0xFF];
                }
                *dst++ = (uint8_t)sum[2];   /* B */
                *dst++ = (uint8_t)sum[1];   /* G */
                *dst++ = (uint8_t)sum[0];   /* R */
            }
        }
        fwrite(pic, row, h, f);
        fclose(f);
        fprintf(stderr, "[TRANS] captured the back buffer to %s\n", path);
        {
            /* And, with RECOMP_PB_BATCH_DUMP=shot, the next frame's batches. */
            extern void nv2a_pb_request_dump_next(void);
            nv2a_pb_request_dump_next();
        }
        if (step_shot == -1) {      /* F9: send it with the log */
            extern void bug_report_send(const char *kind, const char *log_path, const char *picture_path);
            /* This is the game's frame alone. The overlay (the online screens, the settings) is drawn
             * over it in this frame's Present, and pc_ui.cpp replaces the file with the window's
             * picture then, before the report reads it. The [BATCH] draws stay the game's. */
            extern void pc_ui_report_shot(const char *path);
            extern int pc_ui_report_ask(const char *path);
            pc_ui_report_shot(path);
            /* The overlay then asks the player what is wrong and sends it (pc_ui.cpp); in an online
             * match, which cannot pause, it does not ask, and the report goes now. */
            if (!pc_ui_report_ask(path))
                bug_report_send("picture", NULL, path);
        }
        if (!step_shot && ++next >= nwant)
            _putenv_s("RECOMP_TRANS_SHOT", "");   /* every requested frame taken */
    }
    free(pic);
    surf->lpVtbl->UnlockRect(surf);
    fflush(stderr);
}

/* Kept for its callers: the window's own thread pumps it now (window_thread
 * above), and a PeekMessage here, on the executor's thread, could only ever
 * see that thread's windows. */
void d3d11_translator_pump(void)
{
}

/* Build 109: the last picture once more, with the overlay drawn over it (pc_ui's notices), from the game thread
 * while an online fight waits for another player's entries (netplay.c stall_notice): the game draws nothing
 * meanwhile, so a wait of seconds was a frozen picture with nothing said. The present path scales the title's
 * last frame and puts its pipeline state back (d3d8_present.c), and the overlay restores its own; the frame
 * capture and the recorder are left out.
 *
 * Build 110: only while the executor has run everything the title submitted (the GPU's GET is at PUT: it writes GET
 * once a run is over, and only a submission moves PUT again, which the waiting game does not do) and is not in a
 * frame's end. Until then, e.g. a shader compile or a driver's stall over a second into the wait, the picture is left
 * alone; nothing here waits for the executor, the next try is 33 ms later. */
#define NV2A_USER_PUT 0x800040u
#define NV2A_USER_GET 0x800044u
static int executor_idle(void)
{
    extern volatile uint32_t *xbox_Nv2aRegPtr(uint32_t offset);
    volatile uint32_t *put = xbox_Nv2aRegPtr(NV2A_USER_PUT), *get = xbox_Nv2aRegPtr(NV2A_USER_GET);
    int idle = put && get && ((*put ^ *get) & 0x0FFFFFFFu) == 0;
    MemoryBarrier();        /* what the executor wrote before GET is seen after it */
    return idle;
}

void d3d11_translator_present_again(void)
{
    static unsigned done, skipped;
    IDirect3DDevice8 *dev;
    if (!s_ready)
        return;
    dev = xbox_GetD3DDevice();
    if (!dev)
        return;
    if (!executor_idle() ||
        InterlockedCompareExchange(&s_present_owner, PRESENT_AGAIN, PRESENT_FREE) != PRESENT_FREE) {
        if (skipped++ % 100 == 0)
            fprintf(stderr, "[TRANS] present again: skipped, the executor is at work (#%u, %u done)\n", skipped, done);
        return;
    }
    if (!executor_idle()) {     /* a run begun in between: its frame's end waits for this, its draws would not */
        skipped++;
    } else {
        if (done++ == 0)
            fprintf(stderr, "[TRANS] present again: on thread %lu\n", (unsigned long)GetCurrentThreadId());
        dev->lpVtbl->Present(dev, NULL, NULL, NULL, NULL);
    }
    InterlockedExchange(&s_present_owner, PRESENT_FREE);
}

/* What the translator actually did, which is the only way to tell "no methods
 * arrived" from "methods arrived and were all ignored" from "it drew and the
 * result is off screen". Called on a timer from the host so a run reports
 * without needing the title to exit. */
void d3d11_translator_report(void)
{
    static PgraphD3D11Stats prev;
    PgraphD3D11Stats st;

    if (!s_ready)
        return;
    pgraph_d3d11_get_stats(&st);
    if (memcmp(&st, &prev, sizeof(st)) == 0)
        return;
    prev = st;
    fprintf(stderr, "[TRANS] frames %u  draws %u  vertices %u  "
                    "methods handled %u ignored %u  clears %u\n",
            st.frames, st.draw_calls, st.vertices_submitted,
            st.methods_handled, st.methods_ignored, st.clears);
    fflush(stderr);
}
