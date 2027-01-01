#ifndef SPIRIT_ENGINE_H
#define SPIRIT_ENGINE_H

#include "spirit/platform.h"
#include "spirit/renderer.h"
#include "spirit/input.h"

/* ============================================================
   Engine
   ------------------------------------------------------------
   The engine owns everything that is the same for every application: starting
   the platform and renderer, the window and its swapchain, the frame loop and
   timing, input snapshots, and resize/minimize handling. An application supplies
   an App: a few callbacks the engine invokes at the right moments.

   Each frame, in order:
       poll OS events -> measure dt -> snapshot input -> app->update
       -> resize the surface if the window changed -> begin_frame
       -> app->render (recording draw commands) -> end_frame (submit + present)

   Dependencies point one way: the application knows the engine, the engine does
   not know the application, and neither names Win32 or Vulkan directly.
   ============================================================ */

typedef struct Engine {
    /* The backends and the main window. Read-only for applications. */
    const PlatformAPI* platform;
    const RendererAPI* renderer;
    PlatformWindow*    window;
    RendererSurface*   surface;

    /* Refreshed by the engine at the start of every frame. */
    InputState input;
    float      dt;     /* seconds since the previous frame, clamped to a sane range */
    double     time;   /* seconds since the platform started */
    int        width;  /* the window's drawable size in pixels; 0 x 0 while minimized */
    int        height;

    bool       quit_requested; /* set through engine_request_quit */
} Engine;

/* An application is a name, some state, and callbacks. Every callback is optional.

   RESOURCE OWNERSHIP: the app creates its own GPU resources (buffers, pipelines, ...)
   in init and destroys them in shutdown. Before calling shutdown, the engine waits
   for the GPU to finish all work, so destroying anything there is safe.

   If init returns false, shutdown is NOT called: init must release whatever it
   created before failing. */
typedef struct App {
    const char* name;
    void*       user; /* the app's own state, passed back to every callback */

    bool (*init)(void* user, Engine* engine);
    void (*update)(void* user, Engine* engine); /* once per frame: read engine->input and engine->dt */
    void (*render)(void* user, Engine* engine, RendererCommandList* cmd); /* only when there is a surface to draw into; record draw commands */
    void (*shutdown)(void* user, Engine* engine);
} App;

typedef struct {
    int         width;
    int         height;
    const char* title;
} EngineConfig;

/* Runs the application until its window closes or it asks to quit. Returns 0 on a
   clean exit and nonzero if startup failed. */
int engine_run(const PlatformAPI* platform, const RendererAPI* renderer,
               const EngineConfig* config, const App* app);

/* Asks the loop to finish after the current frame. */
void engine_request_quit(Engine* engine);

/* Reads a compiled SPIR-V file (a path relative to the executable) and wraps it in a
   shader module. Returns NULL and prints a message if either step fails. The module
   holds its own copy of the code, so it can be destroyed as soon as the pipelines
   that need it have been created. */
RendererShaderModule* engine_load_shader(Engine* engine, const char* path, ShaderStage stage);

/* Time between two frames as the engine measures it: never negative, and capped at
   0.1 s so a long stall (dragging the window, stopping at a breakpoint) can't fling
   a camera or an object across the world. Exposed so it can be tested. */
float engine_frame_dt(double now, double previous);

#endif /* SPIRIT_ENGINE_H */