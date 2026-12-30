#include "spirit/platform.h"

#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <windowsx.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define SPIRIT_MAX_WINDOWS 16

struct PlatformWindow {
    HWND hwnd;
    bool in_use;
    bool should_close;
};

static struct PlatformWindow g_windows[SPIRIT_MAX_WINDOWS];
static HINSTANCE             g_hinstance;
static PlatformWindow*       g_focused_window = NULL;

static bool  g_key_state[ENGINE_KEY_COUNT];
static bool  g_key_pressed_this_frame[ENGINE_KEY_COUNT];
static bool  g_key_released_this_frame[ENGINE_KEY_COUNT];
static bool  g_mouse_button_state[ENGINE_MOUSE_BUTTON_COUNT];
static int   g_mouse_x, g_mouse_y;
static int   g_mouse_last_x, g_mouse_last_y;
static bool  g_mouse_position_known = false;
static float g_scroll_dx, g_scroll_dy;

static LARGE_INTEGER g_perf_freq;
static LARGE_INTEGER g_perf_start;

static const wchar_t* SPIRIT_WNDCLASS = L"SpiritWindowClass";

/* ---------- helpers ---------- */

/* Fails to compile if someone reorders the enum in platform.h: the arithmetic in
   win32_vk_to_engine_key relies on the letters and digits being contiguous and in order. */
typedef char engine_key_letters_are_contiguous[(ENGINE_KEY_Z - ENGINE_KEY_A == 25) ? 1 : -1];
typedef char engine_key_digits_are_contiguous[(ENGINE_KEY_9 - ENGINE_KEY_0 == 9) ? 1 : -1];

static EngineKey win32_vk_to_engine_key(WPARAM vk) {
    /* Windows uses the ASCII codes for letters and digits as its virtual-key codes. */
    if (vk >= 'A' && vk <= 'Z') return (EngineKey)(ENGINE_KEY_A + (int)(vk - 'A'));
    if (vk >= '0' && vk <= '9') return (EngineKey)(ENGINE_KEY_0 + (int)(vk - '0'));

    switch (vk) {
        case VK_LEFT:    return ENGINE_KEY_LEFT;
        case VK_RIGHT:   return ENGINE_KEY_RIGHT;
        case VK_UP:      return ENGINE_KEY_UP;
        case VK_DOWN:    return ENGINE_KEY_DOWN;
        case VK_SPACE:   return ENGINE_KEY_SPACE;
        case VK_ESCAPE:  return ENGINE_KEY_ESCAPE;
        case VK_TAB:     return ENGINE_KEY_TAB;
        case VK_RETURN:  return ENGINE_KEY_ENTER;
        case VK_SHIFT:   return ENGINE_KEY_SHIFT;   /* Windows reports either Shift key as VK_SHIFT */
        case VK_CONTROL: return ENGINE_KEY_CONTROL;
        default:         return ENGINE_KEY_UNKNOWN;
    }
}

static void clear_input_state(void) {
    memset(g_key_state, 0, sizeof(g_key_state));
    memset(g_mouse_button_state, 0, sizeof(g_mouse_button_state));
}

static bool any_mouse_button_down(void) {
    for (int i = 0; i < ENGINE_MOUSE_BUTTON_COUNT; i++) {
        if (g_mouse_button_state[i]) return true;
    }
    return false;
}

/* Records the cursor position. The very first position seen also becomes the
   "previous" one, so the first movement doesn't report a huge jump from (0, 0). */
static void update_mouse_position(int x, int y) {
    if (!g_mouse_position_known) {
        g_mouse_position_known = true;
        g_mouse_last_x = x;
        g_mouse_last_y = y;
    }
    g_mouse_x = x;
    g_mouse_y = y;
}

static void mouse_button_changed(HWND hwnd, EngineMouseButton button, bool down, LPARAM lparam) {
    update_mouse_position(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
    bool was_dragging = any_mouse_button_down();
    g_mouse_button_state[button] = down;
    bool is_dragging = any_mouse_button_down();

    /* Capture the mouse for the length of a drag, so a button released outside the
       window still reaches us instead of leaving the button stuck down. */
    if (!was_dragging && is_dragging) SetCapture(hwnd);
    if (was_dragging && !is_dragging) ReleaseCapture();
}

static PlatformWindow* find_window_by_hwnd(HWND hwnd) {
    for (int i = 0; i < SPIRIT_MAX_WINDOWS; i++) {
        if (g_windows[i].in_use && g_windows[i].hwnd == hwnd) return &g_windows[i];
    }
    return NULL;
}

static LRESULT CALLBACK spirit_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    PlatformWindow* window = find_window_by_hwnd(hwnd);

    switch (msg) {
        case WM_CLOSE:
            if (window) window->should_close = true;
            return 0;

        case WM_SETFOCUS:
            if (window) g_focused_window = window;
            return 0;

        case WM_KILLFOCUS:
            if (g_focused_window == window) g_focused_window = NULL;
            /* The key-up and button-up events will go to whichever window has focus
               next, so anything held down now would otherwise stay "down" forever. */
            clear_input_state();
            return 0;

        case WM_CAPTURECHANGED:
            /* Another window took the mouse mid-drag; we won't see the release. */
            memset(g_mouse_button_state, 0, sizeof(g_mouse_button_state));
            return 0;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            EngineKey key = win32_vk_to_engine_key(wparam);
            if (key != ENGINE_KEY_UNKNOWN) {
                if (!g_key_state[key]) g_key_pressed_this_frame[key] = true;
                g_key_state[key] = true;
            }
            return 0;
        }

        case WM_KEYUP:
        case WM_SYSKEYUP: {
            EngineKey key = win32_vk_to_engine_key(wparam);
            if (key != ENGINE_KEY_UNKNOWN) {
                g_key_state[key] = false;
                g_key_released_this_frame[key] = true;
            }
            return 0;
        }

        case WM_LBUTTONDOWN: mouse_button_changed(hwnd, ENGINE_MOUSE_BUTTON_LEFT,   true,  lparam); return 0;
        case WM_LBUTTONUP:   mouse_button_changed(hwnd, ENGINE_MOUSE_BUTTON_LEFT,   false, lparam); return 0;
        case WM_RBUTTONDOWN: mouse_button_changed(hwnd, ENGINE_MOUSE_BUTTON_RIGHT,  true,  lparam); return 0;
        case WM_RBUTTONUP:   mouse_button_changed(hwnd, ENGINE_MOUSE_BUTTON_RIGHT,  false, lparam); return 0;
        case WM_MBUTTONDOWN: mouse_button_changed(hwnd, ENGINE_MOUSE_BUTTON_MIDDLE, true,  lparam); return 0;
        case WM_MBUTTONUP:   mouse_button_changed(hwnd, ENGINE_MOUSE_BUTTON_MIDDLE, false, lparam); return 0;

        case WM_MOUSEMOVE:
            /* GET_X_LPARAM/GET_Y_LPARAM are signed: while a drag is captured, the cursor
               can be left of or above the window, giving negative coordinates. */
            update_mouse_position(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            return 0;

        case WM_MOUSEWHEEL:
            g_scroll_dy += (float)GET_WHEEL_DELTA_WPARAM(wparam) / (float)WHEEL_DELTA;
            return 0;

        case WM_DESTROY:
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

/* ---------- lifecycle ---------- */

static bool win32_init(void) {
    g_hinstance = GetModuleHandleW(NULL);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize        = sizeof(WNDCLASSEXW);
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc   = spirit_wndproc;
    wc.hInstance     = g_hinstance;
    wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = SPIRIT_WNDCLASS;

    if (!RegisterClassExW(&wc)) return false;

    QueryPerformanceFrequency(&g_perf_freq);
    QueryPerformanceCounter(&g_perf_start);

    memset(g_windows, 0, sizeof(g_windows));
    return true;
}

static void win32_shutdown(void) {
    for (int i = 0; i < SPIRIT_MAX_WINDOWS; i++) {
        if (g_windows[i].in_use) {
            DestroyWindow(g_windows[i].hwnd);
            g_windows[i].in_use = false;
        }
    }
    UnregisterClassW(SPIRIT_WNDCLASS, g_hinstance);
}

/* ---------- window creation / destruction ---------- */

static PlatformWindow* win32_create_window(const WindowCreateInfo* info) {
    int slot = -1;
    for (int i = 0; i < SPIRIT_MAX_WINDOWS; i++) {
        if (!g_windows[i].in_use) { slot = i; break; }
    }
    if (slot < 0) return NULL; /* hit SPIRIT_MAX_WINDOWS limit */

    DWORD style = WS_OVERLAPPEDWINDOW;
    if (!info->resizable) style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);

    RECT rect = { 0, 0, info->width, info->height };
    AdjustWindowRect(&rect, style, FALSE);

    int x = (info->x >= 0) ? info->x : CW_USEDEFAULT;
    int y = (info->y >= 0) ? info->y : CW_USEDEFAULT;

    int wtitle_len = MultiByteToWideChar(CP_UTF8, 0, info->title, -1, NULL, 0);
    wchar_t* wtitle = (wchar_t*)malloc(sizeof(wchar_t) * (size_t)wtitle_len);
    MultiByteToWideChar(CP_UTF8, 0, info->title, -1, wtitle, wtitle_len);

    HWND hwnd = CreateWindowExW(
        0, SPIRIT_WNDCLASS, wtitle, style,
        x, y, rect.right - rect.left, rect.bottom - rect.top,
        NULL, NULL, g_hinstance, NULL);

    free(wtitle);
    if (!hwnd) return NULL;

    g_windows[slot].hwnd = hwnd;
    g_windows[slot].in_use = true;
    g_windows[slot].should_close = false;

    if (!info->start_hidden) {
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
    }

    return &g_windows[slot];
}

static void win32_destroy_window(PlatformWindow* window) {
    if (!window) return;
    if (g_focused_window == window) g_focused_window = NULL;
    DestroyWindow(window->hwnd);
    window->in_use = false;
}

/* ---------- enumeration ---------- */

static int win32_get_window_count(void) {
    int count = 0;
    for (int i = 0; i < SPIRIT_MAX_WINDOWS; i++) {
        if (g_windows[i].in_use) count++;
    }
    return count;
}

static PlatformWindow* win32_get_window_at(int index) {
    int seen = 0;
    for (int i = 0; i < SPIRIT_MAX_WINDOWS; i++) {
        if (g_windows[i].in_use) {
            if (seen == index) return &g_windows[i];
            seen++;
        }
    }
    return NULL;
}

static PlatformWindow* win32_get_focused_window(void) {
    return g_focused_window;
}

/* ---------- per-window state ---------- */

static bool win32_window_should_close(const PlatformWindow* window) {
    return window ? window->should_close : true;
}

static void win32_set_window_should_close(PlatformWindow* window, bool value) {
    if (window) window->should_close = value;
}

static bool win32_is_window_focused(const PlatformWindow* window) {
    return g_focused_window == window;
}

static void win32_focus_window(PlatformWindow* window) {
    if (window) SetFocus(window->hwnd);
}

static void win32_get_framebuffer_size(const PlatformWindow* window, int* out_w, int* out_h) {
    RECT rect;
    GetClientRect(window->hwnd, &rect);
    if (out_w) *out_w = rect.right - rect.left;
    if (out_h) *out_h = rect.bottom - rect.top;
}

static void win32_get_window_position(const PlatformWindow* window, int* out_x, int* out_y) {
    RECT rect;
    GetWindowRect(window->hwnd, &rect);
    if (out_x) *out_x = rect.left;
    if (out_y) *out_y = rect.top;
}

static void win32_set_window_position(PlatformWindow* window, int x, int y) {
    SetWindowPos(window->hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

static void win32_set_window_title(PlatformWindow* window, const char* title) {
    int len = MultiByteToWideChar(CP_UTF8, 0, title, -1, NULL, 0);
    wchar_t* wtitle = (wchar_t*)malloc(sizeof(wchar_t) * (size_t)len);
    MultiByteToWideChar(CP_UTF8, 0, title, -1, wtitle, len);
    SetWindowTextW(window->hwnd, wtitle);
    free(wtitle);
}

static void win32_show_window(PlatformWindow* window) {
    ShowWindow(window->hwnd, SW_SHOW);
}

static void win32_hide_window(PlatformWindow* window) {
    ShowWindow(window->hwnd, SW_HIDE);
}

/* ---------- native handles ---------- */

static void* win32_get_native_window_handle(const PlatformWindow* window) {
    return (void*)window->hwnd;
}

static void* win32_get_native_display_handle(const PlatformWindow* window) {
    (void)window;
    return NULL; /* unused on Win32; relevant for X11 */
}

static void* win32_get_native_instance_handle(const PlatformWindow* window) {
    (void)window;
    return (void*)g_hinstance;
}

/* ---------- event loop ---------- */

static void win32_poll_events(void) {
    memset(g_key_pressed_this_frame, 0, sizeof(g_key_pressed_this_frame));
    memset(g_key_released_this_frame, 0, sizeof(g_key_released_this_frame));
    g_scroll_dx = 0.0f;
    g_scroll_dy = 0.0f;
    g_mouse_last_x = g_mouse_x;
    g_mouse_last_y = g_mouse_y;

    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

/* ---------- input ---------- */

static bool win32_is_key_down(EngineKey key)              { return g_key_state[key]; }
static bool win32_is_key_pressed_this_frame(EngineKey key) { return g_key_pressed_this_frame[key]; }
static bool win32_is_key_released_this_frame(EngineKey key){ return g_key_released_this_frame[key]; }
static bool win32_is_mouse_button_down(EngineMouseButton b){ return g_mouse_button_state[b]; }

static void win32_get_mouse_position(const PlatformWindow* window, int* out_x, int* out_y) {
    (void)window; /* one cursor and one set of window-relative coordinates for now; per-window tracking comes with multi-window input */
    if (out_x) *out_x = g_mouse_x;
    if (out_y) *out_y = g_mouse_y;
}

static void win32_get_mouse_delta(int* out_dx, int* out_dy) {
    if (out_dx) *out_dx = g_mouse_x - g_mouse_last_x;
    if (out_dy) *out_dy = g_mouse_y - g_mouse_last_y;
}

static void win32_get_scroll_delta(float* out_dx, float* out_dy) {
    if (out_dx) *out_dx = g_scroll_dx;
    if (out_dy) *out_dy = g_scroll_dy;
}

/* ---------- timing ---------- */

static double win32_get_time_seconds(void) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - g_perf_start.QuadPart) / (double)g_perf_freq.QuadPart;
}

static void win32_sleep_ms(uint32_t milliseconds) {
    Sleep(milliseconds);
}

/* ---------- file I/O ---------- */

static void* win32_read_file(const char* relative_path, size_t* out_size) {
    if (out_size) *out_size = 0;
    if (!relative_path) return NULL;

    /* Directory containing the running .exe, including the trailing backslash. */
    wchar_t exe_dir[MAX_PATH];
    DWORD exe_len = GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    if (exe_len == 0 || exe_len >= MAX_PATH) return NULL;
    wchar_t* last_slash = wcsrchr(exe_dir, L'\\');
    if (!last_slash) return NULL;
    *(last_slash + 1) = L'\0';

    wchar_t rel[MAX_PATH];
    if (!MultiByteToWideChar(CP_UTF8, 0, relative_path, -1, rel, MAX_PATH)) return NULL;
    for (wchar_t* c = rel; *c; c++) {
        if (*c == L'/') *c = L'\\'; /* normalize so callers can use forward slashes */
    }

    size_t dir_len = wcslen(exe_dir);
    size_t rel_len = wcslen(rel);
    wchar_t full[MAX_PATH * 2];
    if (dir_len + rel_len + 1 > MAX_PATH * 2) return NULL;
    memcpy(full, exe_dir, dir_len * sizeof(wchar_t));
    memcpy(full + dir_len, rel, (rel_len + 1) * sizeof(wchar_t));

    HANDLE file = CreateFileW(full, GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 0x7FFFFFFF) {
        CloseHandle(file);
        return NULL;
    }

    size_t byte_count = (size_t)size.QuadPart;
    unsigned char* data = (unsigned char*)malloc(byte_count + 1);
    if (!data) {
        CloseHandle(file);
        return NULL;
    }

    DWORD bytes_read = 0;
    BOOL ok = (byte_count == 0) ? TRUE : ReadFile(file, data, (DWORD)byte_count, &bytes_read, NULL);
    CloseHandle(file);

    if (!ok || bytes_read != (DWORD)byte_count) {
        free(data);
        return NULL;
    }

    data[byte_count] = 0;
    if (out_size) *out_size = byte_count;
    return data;
}

/* ---------- API table ---------- */

static const PlatformAPI g_win32_api = {
    .init = win32_init,
    .shutdown = win32_shutdown,

    .create_window = win32_create_window,
    .destroy_window = win32_destroy_window,

    .get_window_count = win32_get_window_count,
    .get_window_at = win32_get_window_at,
    .get_focused_window = win32_get_focused_window,

    .window_should_close = win32_window_should_close,
    .set_window_should_close = win32_set_window_should_close,
    .is_window_focused = win32_is_window_focused,
    .focus_window = win32_focus_window,

    .get_framebuffer_size = win32_get_framebuffer_size,
    .get_window_position = win32_get_window_position,
    .set_window_position = win32_set_window_position,
    .set_window_title = win32_set_window_title,

    .show_window = win32_show_window,
    .hide_window = win32_hide_window,

    .get_native_window_handle = win32_get_native_window_handle,
    .get_native_display_handle = win32_get_native_display_handle,
    .get_native_instance_handle = win32_get_native_instance_handle,

    .poll_events = win32_poll_events,

    .is_key_down = win32_is_key_down,
    .is_key_pressed_this_frame = win32_is_key_pressed_this_frame,
    .is_key_released_this_frame = win32_is_key_released_this_frame,

    .is_mouse_button_down = win32_is_mouse_button_down,
    .get_mouse_position = win32_get_mouse_position,
    .get_mouse_delta = win32_get_mouse_delta,
    .get_scroll_delta = win32_get_scroll_delta,

    .get_time_seconds = win32_get_time_seconds,
    .read_file = win32_read_file,
    .sleep_ms = win32_sleep_ms,
};

const PlatformAPI* platform_get_api(void) {
    return &g_win32_api;
}