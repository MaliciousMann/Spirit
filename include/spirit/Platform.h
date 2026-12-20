#ifndef SPIRIT_PLATFORM_H
#define SPIRIT_PLATFORM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ============================================================
   Platform Abstraction Layer (PAL) interface
   ------------------------------------------------------------
   No implementation lives here. Each supported OS provides its
   own .c file (platform_win32.c, platform_linux.c, platform_macos.c)
   that fills in a PlatformAPI struct with real function pointers.

   The rest of the engine NEVER calls Win32/X11/Cocoa functions
   directly -- it only ever calls through this struct. This is
   what makes the engine loop OS-agnostic.

   MULTI-WINDOW NOTE:
   This interface supports creating and tracking any number of
   independent top-level OS windows (needed for "pop out" panels
   later). Docking/tabbing UI itself is NOT part of this layer --
   that is a UI-level concept with no OS equivalent, and will be
   built as its own subsystem on top of the renderer. This layer
   only guarantees: you can have N real windows, query/enumerate
   them, and know which one currently has focus.
   ============================================================ */

/* ---------- Supporting types ---------- */

typedef enum {
    ENGINE_KEY_UNKNOWN = 0,
    ENGINE_KEY_A, ENGINE_KEY_B, ENGINE_KEY_C, /* ... fill out full alphabet/keys later */
    ENGINE_KEY_W, ENGINE_KEY_S, ENGINE_KEY_D,
    ENGINE_KEY_SPACE,
    ENGINE_KEY_ESCAPE,
    ENGINE_KEY_COUNT
} EngineKey;

typedef enum {
    ENGINE_MOUSE_BUTTON_LEFT = 0,
    ENGINE_MOUSE_BUTTON_RIGHT,
    ENGINE_MOUSE_BUTTON_MIDDLE,
    ENGINE_MOUSE_BUTTON_COUNT
} EngineMouseButton;

typedef struct {
    int         width;
    int         height;
    int         x;              /* -1 = let the OS choose a default position */
    int         y;              /* -1 = let the OS choose a default position */
    const char* title;
    bool        resizable;
    bool        start_hidden;   /* create without showing yet (useful for pop-out panels) */
} WindowCreateInfo;

/* Opaque handle. Only the platform_<os>.c implementation knows
   the real contents (HWND, an X11 Display+Window pair, NSWindow*, etc). The
   rest of the engine treats this as an ID with a pointer's shape. */
typedef struct PlatformWindow PlatformWindow;

/* ---------- The interface itself ---------- */

typedef struct PlatformAPI {
    /* --- lifecycle --- */
    bool  (*init)(void);
    void  (*shutdown)(void);

    /* --- window creation / destruction --- */
    PlatformWindow* (*create_window)(const WindowCreateInfo* info);
    void            (*destroy_window)(PlatformWindow* window);

    /* --- multi-window enumeration ---
       The platform layer keeps an internal registry of every window
       created via create_window() that hasn't been destroyed yet.
       This lets the engine loop iterate "all open windows" each
       frame without maintaining its own duplicate bookkeeping. */
    int              (*get_window_count)(void);
    PlatformWindow*  (*get_window_at)(int index);   /* 0..get_window_count()-1, order unspecified */
    PlatformWindow*  (*get_focused_window)(void);    /* NULL if app has no OS focus at all */

    /* --- per-window state --- */
    bool  (*window_should_close)(const PlatformWindow* window);
    void  (*set_window_should_close)(PlatformWindow* window, bool value); /* programmatic close request */
    bool  (*is_window_focused)(const PlatformWindow* window);
    void  (*focus_window)(PlatformWindow* window);

    void  (*get_framebuffer_size)(const PlatformWindow* window, int* out_w, int* out_h);
    void  (*get_window_position)(const PlatformWindow* window, int* out_x, int* out_y);
    void  (*set_window_position)(PlatformWindow* window, int x, int y);
    void  (*set_window_title)(PlatformWindow* window, const char* title);

    void  (*show_window)(PlatformWindow* window);
    void  (*hide_window)(PlatformWindow* window);   /* used when a panel docks back in, if you
                                                        choose to hide rather than destroy it */

    /* --- native handle access (used only by renderer backends,
           e.g. to build a VkWin32SurfaceCreateInfoKHR,
           VkXlibSurfaceCreateInfoKHR, or VkMacOSSurfaceCreateInfoMVK).
           Each window has its own native handles, since each is a
           real independent OS-level window. --- */
    void* (*get_native_window_handle)(const PlatformWindow* window);
    void* (*get_native_display_handle)(const PlatformWindow* window);
    void* (*get_native_instance_handle)(const PlatformWindow* window); /* HINSTANCE on Win32, unused elsewhere */

    /* --- event loop ---
       Polls OS messages for ALL open windows in one call. Internally
       this updates each window's should_close flag, the global
       keyboard/mouse state, and the focused-window pointer. */
    void  (*poll_events)(void);

    /* --- keyboard input ---
       Global, not per-window: only one window can hold OS keyboard
       focus at a time, so there is exactly one keyboard state. Use
       get_focused_window() if you need to know which window the
       input should be routed to inside your engine/UI logic. --- */
    bool  (*is_key_down)(EngineKey key);
    bool  (*is_key_pressed_this_frame)(EngineKey key);   /* edge-triggered */
    bool  (*is_key_released_this_frame)(EngineKey key);  /* edge-triggered */

    /* --- mouse input ---
       Position/delta are reported relative to whichever window param
       you pass in (pass get_focused_window() for "the active one",
       or a specific window if you're doing per-window hit testing). --- */
    bool  (*is_mouse_button_down)(EngineMouseButton button);
    void  (*get_mouse_position)(const PlatformWindow* window, int* out_x, int* out_y);
    void  (*get_mouse_delta)(int* out_dx, int* out_dy);
    void  (*get_scroll_delta)(float* out_dx, float* out_dy);

    /* --- timing --- */
    double (*get_time_seconds)(void); /* monotonic, since init() */

    /* --- file I/O ---
       Reads an entire file into a heap buffer. The path is relative to
       the directory containing the executable, not the current working
       directory, so assets resolve the same way no matter how the
       program was launched. The buffer has a null terminator appended
       for convenience (not counted in out_size). The caller releases it
       with free(). Returns NULL on any failure. */
    void* (*read_file)(const char* path_relative_to_executable, size_t* out_size);

    /* --- misc --- */
    void  (*sleep_ms)(uint32_t milliseconds);

} PlatformAPI;

/* Each platform_<os>.c file implements exactly one of these.
   Only the implementation matching the current build target
   is compiled in, per the CMake conditional sources setup. */
const PlatformAPI* platform_get_api(void);

#endif /* SPIRIT_PLATFORM_H */