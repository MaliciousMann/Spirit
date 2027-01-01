/* Tests for the engine loop (src/engine/engine.c). The engine only talks to the platform
   and renderer through their interface structs, so here both are fakes that write every
   call into a log. The tests then compare that log with the order the engine is supposed
   to use. No window, no GPU. */
#include "spirit/engine.h"
#include "check.h"

#include <stdlib.h>

/* ---------- the call log ---------- */
static char g_log[4096];
static void ev(const char* text) {
    size_t len = strlen(g_log);
    snprintf(g_log + len, sizeof(g_log) - len, "%s%s", len ? " " : "", text);
}
static void evf(const char* fmt, int a, int b) { char t[64]; snprintf(t, sizeof(t), fmt, a, b); ev(t); }

/* ---------- scenario controls (what the fakes do) ---------- */
#define MAX_FRAMES 16
static int    g_frame;                       /* number of poll_events calls so far */
static bool   g_fail_platform_init, g_fail_window, g_fail_renderer_init, g_fail_surface, g_fail_app_init;
static bool   g_should_close;
static int    g_close_after_polls;           /* the window "closes" after this many polls (0 = never) */
static int    g_size[MAX_FRAMES + 2][2];     /* framebuffer size by frame; {0,0} entries mean 1280x720 unless explicitly minimized */
static bool   g_minimized[MAX_FRAMES + 2];
static bool   g_begin_null[MAX_FRAMES + 2];  /* begin_frame returns NULL on this frame */
static double g_time[MAX_FRAMES + 2];        /* get_time_seconds by frame (0 = use frame * 0.016) */
static int    g_quit_at_frame;               /* the app calls engine_request_quit on this frame (0 = never) */
static bool   g_read_file_fails;

static int    g_window_object, g_surface_object, g_cmd_object;

/* what the app saw each frame */
static float  g_seen_dt[MAX_FRAMES + 2];
static bool   g_seen_left_held[MAX_FRAMES + 2], g_seen_c_pressed[MAX_FRAMES + 2];
static int    g_seen_dx[MAX_FRAMES + 2], g_seen_width[MAX_FRAMES + 2];
static int    g_app_frame;

static void reset_scenario(void) {
    g_log[0] = 0; g_frame = 0; g_app_frame = 0;
    g_fail_platform_init = g_fail_window = g_fail_renderer_init = g_fail_surface = g_fail_app_init = false;
    g_should_close = false; g_close_after_polls = 0; g_quit_at_frame = 0; g_read_file_fails = false;
    memset(g_size, 0, sizeof(g_size)); memset(g_minimized, 0, sizeof(g_minimized));
    memset(g_begin_null, 0, sizeof(g_begin_null)); memset(g_time, 0, sizeof(g_time));
    memset(g_seen_dt, 0, sizeof(g_seen_dt)); memset(g_seen_left_held, 0, sizeof(g_seen_left_held));
    memset(g_seen_c_pressed, 0, sizeof(g_seen_c_pressed)); memset(g_seen_dx, 0, sizeof(g_seen_dx)); memset(g_seen_width, 0, sizeof(g_seen_width));
}

/* ---------- fake platform ---------- */
static bool fp_init(void)      { ev("p.init"); return !g_fail_platform_init; }
static void fp_shutdown(void)  { ev("p.shutdown"); }
static PlatformWindow* fp_create_window(const WindowCreateInfo* info) { (void)info; ev("p.window"); return g_fail_window ? NULL : (PlatformWindow*)&g_window_object; }
static void fp_destroy_window(PlatformWindow* w) { (void)w; ev("p.window_destroy"); }
static bool fp_should_close(const PlatformWindow* w) { (void)w; return g_should_close; }
static void fp_set_should_close(PlatformWindow* w, bool v) { (void)w; g_should_close = v; }
static void fp_get_size(const PlatformWindow* w, int* ow, int* oh) {
    (void)w;
    if (g_minimized[g_frame]) { *ow = 0; *oh = 0; return; }
    *ow = g_size[g_frame][0] ? g_size[g_frame][0] : 1280;
    *oh = g_size[g_frame][1] ? g_size[g_frame][1] : 720;
}
static void fp_poll(void) { g_frame++; ev("p.poll"); if (g_close_after_polls && g_frame >= g_close_after_polls) g_should_close = true; }
static bool fp_key_down(EngineKey k)    { return (g_frame == 2 && k == ENGINE_KEY_LEFT); }
static bool fp_key_pressed(EngineKey k) { return (g_frame == 2 && k == ENGINE_KEY_C); }
static bool fp_key_released(EngineKey k){ (void)k; return false; }
static bool fp_mouse_down(EngineMouseButton b) { return (g_frame == 2 && b == ENGINE_MOUSE_BUTTON_LEFT); }
static void fp_mouse_pos(const PlatformWindow* w, int* x, int* y) { (void)w; *x = 10; *y = 20; }
static void fp_mouse_delta(int* dx, int* dy) { *dx = (g_frame == 2) ? 9 : 0; *dy = 0; }
static void fp_scroll(float* sx, float* sy) { *sx = 0; *sy = 0; }
static double fp_time(void) { return g_time[g_frame] != 0.0 ? g_time[g_frame] : g_frame * 0.016; }
static void* fp_read_file(const char* path, size_t* size) {
    (void)path;
    if (g_read_file_fails) { *size = 0; return NULL; }
    *size = 8; return calloc(1, 9);
}
static void fp_sleep(uint32_t ms) { (void)ms; ev("p.sleep"); }

static PlatformAPI make_platform(void) {
    PlatformAPI api; memset(&api, 0, sizeof(api));
    api.init = fp_init; api.shutdown = fp_shutdown; api.create_window = fp_create_window; api.destroy_window = fp_destroy_window;
    api.window_should_close = fp_should_close; api.set_window_should_close = fp_set_should_close; api.get_framebuffer_size = fp_get_size;
    api.poll_events = fp_poll; api.is_key_down = fp_key_down; api.is_key_pressed_this_frame = fp_key_pressed;
    api.is_key_released_this_frame = fp_key_released; api.is_mouse_button_down = fp_mouse_down; api.get_mouse_position = fp_mouse_pos;
    api.get_mouse_delta = fp_mouse_delta; api.get_scroll_delta = fp_scroll; api.get_time_seconds = fp_time;
    api.read_file = fp_read_file; api.sleep_ms = fp_sleep;
    return api;
}

/* ---------- fake renderer ---------- */
static bool fr_init(const PlatformAPI* p) { (void)p; ev("r.init"); return !g_fail_renderer_init; }
static void fr_shutdown(void) { ev("r.shutdown"); }
static void fr_idle(void) { ev("r.idle"); }
static RendererSurface* fr_create_surface(PlatformWindow* w) { (void)w; ev("r.surface"); return g_fail_surface ? NULL : (RendererSurface*)&g_surface_object; }
static void fr_destroy_surface(RendererSurface* s) { (void)s; ev("r.surface_destroy"); }
static void fr_resize(RendererSurface* s, int w, int h) { (void)s; evf("r.resize(%dx%d)", w, h); }
static RendererCommandList* fr_begin(RendererSurface* s) { (void)s; ev("r.begin"); return g_begin_null[g_frame] ? NULL : (RendererCommandList*)&g_cmd_object; }
static void fr_end(RendererSurface* s, RendererCommandList* c) { (void)s; (void)c; ev("r.end"); }
static RendererShaderModule* fr_make_shader(const ShaderModuleCreateInfo* i) { return (i && i->spirv_code && i->spirv_size == 8) ? (RendererShaderModule*)&g_cmd_object : NULL; }

static RendererAPI make_renderer(void) {
    RendererAPI api; memset(&api, 0, sizeof(api));
    api.init = fr_init; api.shutdown = fr_shutdown; api.wait_idle = fr_idle; api.create_surface = fr_create_surface;
    api.destroy_surface = fr_destroy_surface; api.resize_surface = fr_resize; api.begin_frame = fr_begin; api.end_frame = fr_end;
    api.create_shader_module = fr_make_shader;
    return api;
}

/* ---------- a test application ---------- */
static bool a_init(void* u, Engine* e) { (void)u; (void)e; ev("a.init"); return !g_fail_app_init; }
static void a_update(void* u, Engine* e) {
    (void)u; ev("a.update");
    int f = ++g_app_frame;
    g_seen_dt[f] = e->dt; g_seen_left_held[f] = e->input.key_down[ENGINE_KEY_LEFT] && e->input.mouse_down[ENGINE_MOUSE_BUTTON_LEFT];
    g_seen_c_pressed[f] = e->input.key_pressed[ENGINE_KEY_C]; g_seen_dx[f] = e->input.mouse_dx; g_seen_width[f] = e->width;
    if (g_quit_at_frame && f == g_quit_at_frame) engine_request_quit(e);
}
static void a_render(void* u, Engine* e, RendererCommandList* c) { (void)u; (void)e; (void)c; ev("a.render"); }
static void a_shutdown(void* u, Engine* e) { (void)u; (void)e; ev("a.shutdown"); }

static App make_app(void) {
    App app; memset(&app, 0, sizeof(app));
    app.name = "test"; app.init = a_init; app.update = a_update; app.render = a_render; app.shutdown = a_shutdown;
    return app;
}

static int run_engine(const App* app) {
    PlatformAPI p = make_platform(); RendererAPI r = make_renderer();
    EngineConfig cfg = { 640, 360, "test" };
    return engine_run(&p, &r, &cfg, app);
}

#define FRAME "p.poll a.update r.begin a.render r.end"

/* ---------- tests ---------- */
static void test_startup_loop_shutdown_order(void) {
    reset_scenario(); g_quit_at_frame = 3;
    App app = make_app();
    int code = run_engine(&app);
    CHECK(code == 0);
    CHECK_STR(g_log,
        "p.init p.window r.init r.surface a.init "
        FRAME " " FRAME " " FRAME " "       /* the frame that requests quit is still drawn, then the loop ends */
        "r.idle a.shutdown r.surface_destroy r.shutdown p.window_destroy p.shutdown");
}

static void test_failure_paths_clean_up_exactly_what_exists(void) {
    App app = make_app(); int code;

    reset_scenario(); g_fail_platform_init = true; code = run_engine(&app);
    CHECK(code != 0); CHECK_STR(g_log, "p.init");

    reset_scenario(); g_fail_window = true; code = run_engine(&app);
    CHECK(code != 0); CHECK_STR(g_log, "p.init p.window p.shutdown");

    reset_scenario(); g_fail_renderer_init = true; code = run_engine(&app);
    CHECK(code != 0); CHECK_STR(g_log, "p.init p.window r.init p.window_destroy p.shutdown");

    reset_scenario(); g_fail_surface = true; code = run_engine(&app);
    CHECK(code != 0); CHECK_STR(g_log, "p.init p.window r.init r.surface r.idle r.surface_destroy r.shutdown p.window_destroy p.shutdown");

    /* The app failed to start: its shutdown must NOT run (init is responsible for its own cleanup),
       but the engine still tears down everything it made. */
    reset_scenario(); g_fail_app_init = true; code = run_engine(&app);
    CHECK(code != 0);
    CHECK_STR(g_log, "p.init p.window r.init r.surface a.init r.idle r.surface_destroy r.shutdown p.window_destroy p.shutdown");
}

static void test_resize_happens_before_the_frame_that_needs_it(void) {
    reset_scenario(); g_quit_at_frame = 4;
    for (int f = 3; f <= 4; f++) { g_size[f][0] = 800; g_size[f][1] = 600; }
    App app = make_app();
    run_engine(&app);
    CHECK(strstr(g_log, "p.poll a.update r.resize(800x600) r.begin a.render r.end") != NULL);
    int count = 0; for (const char* s = g_log; (s = strstr(s, "r.resize")) != NULL; s++) count++;
    CHECK(count == 1);                       /* once for the change, not once per frame */
    CHECK(g_seen_width[2] == 1280);
}

static void test_swapchain_out_of_date_skips_the_frame_and_rebuilds(void) {
    reset_scenario(); g_quit_at_frame = 3; g_begin_null[2] = true;
    App app = make_app();
    run_engine(&app);
    /* Frame 2: begin_frame says "nothing to draw into". The app is NOT asked to render, the engine rebuilds
       the swapchain at the current size, and sleeps instead of spinning. */
    CHECK(strstr(g_log, "p.poll a.update r.begin r.resize(1280x720) p.sleep p.poll") != NULL);
    int renders = 0; for (const char* s = g_log; (s = strstr(s, "a.render")) != NULL; s++) renders++;
    CHECK(renders == 2);                     /* frames 1 and 3 only */
}

static void test_minimized_window(void) {
    reset_scenario(); g_quit_at_frame = 4;
    g_minimized[2] = g_minimized[3] = true; g_begin_null[2] = g_begin_null[3] = true;
    App app = make_app();
    run_engine(&app);
    /* The surface is told the window is 0x0 once; while minimized the engine must NOT try to rebuild a
       swapchain of that size, and must not spin. On restore, it resizes back. */
    CHECK(strstr(g_log, "p.poll a.update r.resize(0x0) r.begin p.sleep p.poll a.update r.begin p.sleep p.poll a.update r.resize(1280x720) r.begin a.render r.end") != NULL);
    int zero_resizes = 0; for (const char* s = g_log; (s = strstr(s, "r.resize(0x0)")) != NULL; s++) zero_resizes++;
    CHECK(zero_resizes == 1);
}

static void test_dt_is_measured_and_clamped(void) {
    reset_scenario(); g_quit_at_frame = 4;
    g_time[1] = 0.016; g_time[2] = 5.0; g_time[3] = 5.016; g_time[4] = 5.032;   /* frame 2 follows a 5-second stall */
    App app = make_app();
    run_engine(&app);
    CHECK_NEAR(g_seen_dt[1], 0.016f);
    CHECK_NEAR(g_seen_dt[2], 0.1f);          /* clamped, not 4.984 */
    CHECK_NEAR(g_seen_dt[3], 0.016f);
    CHECK_NEAR(engine_frame_dt(0.016, 0.0), 0.016f);
    CHECK_NEAR(engine_frame_dt(1.0, 0.0), 0.1f);
    CHECK_NEAR(engine_frame_dt(0.0, 1.0), 0.0f);   /* a clock that went backward gives 0, never a negative step */
    CHECK_NEAR(engine_frame_dt(5.0, 5.0), 0.0f);
}

static void test_input_reaches_the_app_each_frame(void) {
    reset_scenario(); g_quit_at_frame = 3;
    App app = make_app();
    run_engine(&app);
    CHECK(!g_seen_left_held[1] && g_seen_left_held[2] && !g_seen_left_held[3]);
    CHECK(!g_seen_c_pressed[1] && g_seen_c_pressed[2] && !g_seen_c_pressed[3]);   /* a press lasts one frame */
    CHECK(g_seen_dx[1] == 0 && g_seen_dx[2] == 9 && g_seen_dx[3] == 0);
}

static void test_every_callback_is_optional(void) {
    reset_scenario(); g_close_after_polls = 3;
    App empty; memset(&empty, 0, sizeof(empty)); empty.name = "empty";
    int code = run_engine(&empty);
    CHECK(code == 0);
    CHECK_STR(g_log,
        "p.init p.window r.init r.surface "
        "p.poll r.begin r.end p.poll r.begin r.end p.poll r.begin r.end "
        "r.idle r.surface_destroy r.shutdown p.window_destroy p.shutdown");
}

static void test_missing_arguments(void) {
    PlatformAPI p = make_platform(); RendererAPI r = make_renderer(); EngineConfig cfg = { 640, 360, "t" }; App app = make_app();
    reset_scenario();
    CHECK(engine_run(NULL, &r, &cfg, &app) != 0);
    CHECK(engine_run(&p, NULL, &cfg, &app) != 0);
    CHECK(engine_run(&p, &r, NULL, &app) != 0);
    CHECK(engine_run(&p, &r, &cfg, NULL) != 0);
    CHECK_STR(g_log, "");                    /* nothing was started */
}

static void test_load_shader_helper(void) {
    reset_scenario();
    PlatformAPI p = make_platform(); RendererAPI r = make_renderer();
    Engine e; memset(&e, 0, sizeof(e)); e.platform = &p; e.renderer = &r;
    CHECK(engine_load_shader(&e, "shaders/x.spv", SHADER_STAGE_VERTEX) != NULL);
    g_read_file_fails = true;
    fprintf(stderr, "(the next line is an expected error message from the failure case)\n");
    CHECK(engine_load_shader(&e, "shaders/missing.spv", SHADER_STAGE_VERTEX) == NULL);
}

int main(void) {
    run_test("startup / loop / shutdown order",      test_startup_loop_shutdown_order);
    run_test("failure paths clean up what exists",    test_failure_paths_clean_up_exactly_what_exists);
    run_test("resize before the frame that needs it", test_resize_happens_before_the_frame_that_needs_it);
    run_test("out-of-date swapchain",                 test_swapchain_out_of_date_skips_the_frame_and_rebuilds);
    run_test("minimized window",                      test_minimized_window);
    run_test("dt measured and clamped",               test_dt_is_measured_and_clamped);
    run_test("input reaches the app each frame",      test_input_reaches_the_app_each_frame);
    run_test("every callback is optional",            test_every_callback_is_optional);
    run_test("missing arguments",                     test_missing_arguments);
    run_test("shader loading helper",                 test_load_shader_helper);
    printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}