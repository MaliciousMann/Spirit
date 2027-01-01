/* Tests for the input snapshot (src/engine/input.c), using a fake platform layer whose
   answers the test controls. */
#include "spirit/input.h"
#include "check.h"

static bool  f_down[ENGINE_KEY_COUNT], f_pressed[ENGINE_KEY_COUNT], f_released[ENGINE_KEY_COUNT];
static bool  f_mouse[ENGINE_MOUSE_BUTTON_COUNT];
static int   f_x, f_y, f_dx, f_dy;
static float f_sx, f_sy;
static const PlatformWindow* f_position_window;

static bool p_down(EngineKey k)     { return f_down[k]; }
static bool p_pressed(EngineKey k)  { return f_pressed[k]; }
static bool p_released(EngineKey k) { return f_released[k]; }
static bool p_mouse(EngineMouseButton b) { return f_mouse[b]; }
static void p_position(const PlatformWindow* w, int* x, int* y) { f_position_window = w; *x = f_x; *y = f_y; }
static void p_delta(int* dx, int* dy) { *dx = f_dx; *dy = f_dy; }
static void p_scroll(float* sx, float* sy) { *sx = f_sx; *sy = f_sy; }

static PlatformAPI make_platform(void) {
    PlatformAPI api;
    memset(&api, 0, sizeof(api));
    api.is_key_down = p_down;
    api.is_key_pressed_this_frame = p_pressed;
    api.is_key_released_this_frame = p_released;
    api.is_mouse_button_down = p_mouse;
    api.get_mouse_position = p_position;
    api.get_mouse_delta = p_delta;
    api.get_scroll_delta = p_scroll;
    return api;
}

static void reset_fake(void) {
    memset(f_down, 0, sizeof(f_down)); memset(f_pressed, 0, sizeof(f_pressed)); memset(f_released, 0, sizeof(f_released));
    memset(f_mouse, 0, sizeof(f_mouse));
    f_x = f_y = f_dx = f_dy = 0; f_sx = f_sy = 0.0f; f_position_window = NULL;
}

static void test_snapshot_copies_everything(void) {
    reset_fake();
    PlatformAPI api = make_platform();
    InputState in;
    memset(&in, 0xAB, sizeof(in)); /* garbage that must be overwritten, not merged */

    f_down[ENGINE_KEY_W] = true;
    f_down[ENGINE_KEY_SHIFT] = true;
    f_pressed[ENGINE_KEY_SPACE] = true;
    f_released[ENGINE_KEY_ESCAPE] = true;
    f_mouse[ENGINE_MOUSE_BUTTON_RIGHT] = true;
    f_x = 640; f_y = 360; f_dx = -7; f_dy = 12; f_sx = 0.0f; f_sy = 2.0f;

    PlatformWindow* window = (PlatformWindow*)&in; /* any non-NULL pointer; it's only passed through */
    input_update(&in, &api, window);

    for (int k = 0; k < ENGINE_KEY_COUNT; k++) {
        bool want_down = (k == ENGINE_KEY_W || k == ENGINE_KEY_SHIFT);
        CHECK(in.key_down[k] == want_down);
        CHECK(in.key_pressed[k] == (k == ENGINE_KEY_SPACE));
        CHECK(in.key_released[k] == (k == ENGINE_KEY_ESCAPE));
    }
    CHECK(!in.mouse_down[ENGINE_MOUSE_BUTTON_LEFT]);
    CHECK(in.mouse_down[ENGINE_MOUSE_BUTTON_RIGHT]);
    CHECK(!in.mouse_down[ENGINE_MOUSE_BUTTON_MIDDLE]);
    CHECK(in.mouse_x == 640 && in.mouse_y == 360);
    CHECK(in.mouse_dx == -7 && in.mouse_dy == 12);
    CHECK_NEAR(in.scroll_x, 0.0f);
    CHECK_NEAR(in.scroll_y, 2.0f);
    CHECK(f_position_window == window); /* the window is handed to the platform for position queries */
}

static void test_each_frame_replaces_the_last(void) {
    reset_fake();
    PlatformAPI api = make_platform();
    InputState in;

    f_pressed[ENGINE_KEY_C] = true; f_dx = 5; f_sy = 1.0f;
    input_update(&in, &api, NULL);
    CHECK(in.key_pressed[ENGINE_KEY_C]);
    CHECK(in.mouse_dx == 5);
    CHECK_NEAR(in.scroll_y, 1.0f);

    /* Next frame: the platform reports nothing. "Pressed" must be a one-frame event, so
       the snapshot must not remember it, and deltas must not accumulate. */
    reset_fake();
    input_update(&in, &api, NULL);
    CHECK(!in.key_pressed[ENGINE_KEY_C]);
    CHECK(in.mouse_dx == 0);
    CHECK_NEAR(in.scroll_y, 0.0f);
}

int main(void) {
    run_test("snapshot copies everything", test_snapshot_copies_everything);
    run_test("each frame replaces the last", test_each_frame_replaces_the_last);
    printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}