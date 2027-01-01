/* Tests for the demo's logic (src/app/demo_state.c): hand it an InputState, check the
   state that comes out. No window, no GPU. */
#include "app/demo_state.h"
#include "check.h"

static InputState no_input(void) { InputState in; memset(&in, 0, sizeof(in)); return in; }

static DemoState fresh(bool wireframe_available) {
    DemoState s; demo_state_init(&s, wireframe_available); s.title_dirty = false; return s;
}

static void test_initial_state(void) {
    DemoState s; demo_state_init(&s, true);
    OrbitCamera d = demo_default_camera();
    CHECK_NEAR(s.camera.yaw, d.yaw);
    CHECK_NEAR(s.camera.pitch, d.pitch);
    CHECK_NEAR(s.camera.distance, d.distance);
    CHECK_NEAR(d.yaw, 0.6f); CHECK_NEAR(d.pitch, 0.4f); CHECK_NEAR(d.distance, 3.5f);
    CHECK(!s.spin); CHECK(s.depth_on); CHECK(!s.wireframe); CHECK(s.cull_index == 0);
    CHECK(s.title_dirty);          /* the first title still has to be written */
    CHECK(!s.quit_requested); CHECK(s.notice == NULL);
}

static void test_keys_act_on_press_not_hold(void) {
    DemoState s = fresh(true);
    InputState in = no_input();
    in.key_down[ENGINE_KEY_C] = true;           /* held, but not newly pressed */
    in.key_down[ENGINE_KEY_Z] = true;
    demo_state_update(&s, &in, 1.0f / 60.0f);
    CHECK(s.cull_index == 0); CHECK(s.depth_on); CHECK(!s.title_dirty);
}

static void test_cull_cycle(void) {
    DemoState s = fresh(true);
    InputState in = no_input(); in.key_pressed[ENGINE_KEY_C] = true;
    int expected[5] = { 1, 2, 0, 1, 2 };            /* back -> none -> front -> back ... */
    const char* names[3] = { "back", "none", "front" };
    for (int i = 0; i < 5; i++) {
        demo_state_update(&s, &in, 0.016f);
        CHECK(s.cull_index == expected[i]);
        CHECK(s.title_dirty);
        s.title_dirty = false;
    }
    CHECK_STR(demo_state_cull_name(0), names[0]);
    CHECK_STR(demo_state_cull_name(1), names[1]);
    CHECK_STR(demo_state_cull_name(2), names[2]);
    CHECK_STR(demo_state_cull_name(7), "?");
}

static void test_depth_and_wireframe_toggles(void) {
    DemoState s = fresh(true);
    InputState z = no_input(); z.key_pressed[ENGINE_KEY_Z] = true;
    InputState f = no_input(); f.key_pressed[ENGINE_KEY_F] = true;
    demo_state_update(&s, &z, 0.016f); CHECK(!s.depth_on);
    demo_state_update(&s, &z, 0.016f); CHECK(s.depth_on);
    demo_state_update(&s, &f, 0.016f); CHECK(s.wireframe);
    demo_state_update(&s, &f, 0.016f); CHECK(!s.wireframe);
    CHECK(s.notice == NULL);
}

static void test_wireframe_unavailable(void) {
    DemoState s = fresh(false);   /* a GPU without wireframe support */
    InputState f = no_input(); f.key_pressed[ENGINE_KEY_F] = true;
    demo_state_update(&s, &f, 0.016f);
    CHECK(!s.wireframe);
    CHECK(!s.title_dirty);        /* nothing changed, so no title rewrite */
    CHECK(s.notice != NULL);      /* but the user is told why */
}

static void test_spin_accumulates_only_while_on(void) {
    DemoState s = fresh(true);
    InputState none = no_input();
    InputState space = no_input(); space.key_pressed[ENGINE_KEY_SPACE] = true;
    float dt = 1.0f / 60.0f;

    for (int i = 0; i < 10; i++) demo_state_update(&s, &none, dt);
    CHECK_NEAR(s.model_angle, 0.0f);                       /* off by default: no motion */

    demo_state_update(&s, &space, dt);                      /* the press frame already spins */
    CHECK(s.spin);
    CHECK_NEAR(s.model_angle, DEMO_SPIN_RADIANS_PER_SECOND * dt);
    for (int i = 0; i < 34; i++) demo_state_update(&s, &none, dt);   /* 35 spinning frames in total */
    CHECK_NEAR(s.model_angle, DEMO_SPIN_RADIANS_PER_SECOND * dt * 35.0f);

    demo_state_update(&s, &space, dt);                      /* the stop frame does not spin */
    float frozen = s.model_angle;
    for (int i = 0; i < 10; i++) demo_state_update(&s, &none, dt);
    CHECK(!s.spin);
    CHECK_NEAR(s.model_angle, frozen);
    CHECK_NEAR(frozen, DEMO_SPIN_RADIANS_PER_SECOND * dt * 35.0f);   /* matches the scripted scenario from the earlier GPU tests */
}

static void test_model_matrix(void) {
    DemoState s = fresh(true);
    Mat4 id = mat4_identity();
    Mat4 m = demo_state_model_matrix(&s);
    for (int i = 0; i < 16; i++) CHECK_NEAR(m.m[i], id.m[i]);   /* no spin: the cube is left as modeled */
    s.model_angle = 0.8f;
    Mat4 expected = mat4_mul(mat4_rotate_y(0.8f), mat4_rotate_x(0.8f * 0.625f));
    m = demo_state_model_matrix(&s);
    for (int i = 0; i < 16; i++) CHECK_NEAR(m.m[i], expected.m[i]);
}

static void test_mouse_drag_and_scroll(void) {
    DemoState s = fresh(true);
    float yaw0 = s.camera.yaw, pitch0 = s.camera.pitch, dist0 = s.camera.distance;
    InputState in = no_input();

    in.mouse_dx = 100; in.mouse_dy = 40;                     /* the mouse moved, but no button is held */
    demo_state_update(&s, &in, 0.016f);
    CHECK_NEAR(s.camera.yaw, yaw0); CHECK_NEAR(s.camera.pitch, pitch0);

    in.mouse_down[ENGINE_MOUSE_BUTTON_LEFT] = true;          /* now it's a drag */
    demo_state_update(&s, &in, 0.016f);
    CHECK_NEAR(s.camera.yaw, yaw0 - 100.0f * ORBIT_RADIANS_PER_PIXEL);
    CHECK_NEAR(s.camera.pitch, pitch0 + 40.0f * ORBIT_RADIANS_PER_PIXEL);

    in = no_input(); in.scroll_y = 2.0f;
    demo_state_update(&s, &in, 0.016f);
    CHECK_NEAR(s.camera.distance, dist0 * ORBIT_ZOOM_FACTOR * ORBIT_ZOOM_FACTOR);
}

static void test_arrow_keys(void) {
    DemoState s = fresh(true);
    float yaw0 = s.camera.yaw, pitch0 = s.camera.pitch;
    InputState in = no_input();
    float step = DEMO_ARROW_ORBIT_RADIANS_PER_SECOND * 0.1f;

    in.key_down[ENGINE_KEY_RIGHT] = true; demo_state_update(&s, &in, 0.1f);
    CHECK_NEAR(s.camera.yaw, yaw0 + step);
    in.key_down[ENGINE_KEY_RIGHT] = false; in.key_down[ENGINE_KEY_LEFT] = true; demo_state_update(&s, &in, 0.1f);
    CHECK_NEAR(s.camera.yaw, yaw0);
    in.key_down[ENGINE_KEY_LEFT] = false; in.key_down[ENGINE_KEY_UP] = true; demo_state_update(&s, &in, 0.1f);
    CHECK_NEAR(s.camera.pitch, pitch0 + step);
    in.key_down[ENGINE_KEY_UP] = false; in.key_down[ENGINE_KEY_DOWN] = true; demo_state_update(&s, &in, 0.1f);
    CHECK_NEAR(s.camera.pitch, pitch0);

    /* The speed is per second, so a long frame moves further than a short one. */
    DemoState a = fresh(true), b = fresh(true);
    InputState hold = no_input(); hold.key_down[ENGINE_KEY_RIGHT] = true;
    demo_state_update(&a, &hold, 0.01f); demo_state_update(&b, &hold, 0.02f);
    CHECK_NEAR(b.camera.yaw - yaw0, 2.0f * (a.camera.yaw - yaw0));
}

static void test_reset_and_quit(void) {
    DemoState s = fresh(true);
    InputState drag = no_input(); drag.mouse_down[ENGINE_MOUSE_BUTTON_LEFT] = true; drag.mouse_dx = 300; drag.mouse_dy = -90; drag.scroll_y = 3.0f;
    demo_state_update(&s, &drag, 0.016f);
    CHECK(fabsf(s.camera.yaw - 0.6f) > 0.1f);

    InputState reset = no_input(); reset.key_pressed[ENGINE_KEY_R] = true;
    demo_state_update(&s, &reset, 0.016f);
    CHECK_NEAR(s.camera.yaw, 0.6f); CHECK_NEAR(s.camera.pitch, 0.4f); CHECK_NEAR(s.camera.distance, 3.5f);

    CHECK(!s.quit_requested);
    InputState esc = no_input(); esc.key_pressed[ENGINE_KEY_ESCAPE] = true;
    demo_state_update(&s, &esc, 0.016f);
    CHECK(s.quit_requested);
}

static void test_title(void) {
    DemoState s = fresh(true);
    char title[160];
    demo_state_title(&s, title, sizeof(title));
    CHECK_STR(title, "Spirit Engine | cull: back | depth test: on | solid | spin: off");
    s.cull_index = 2; s.depth_on = false; s.wireframe = true; s.spin = true;
    demo_state_title(&s, title, sizeof(title));
    CHECK_STR(title, "Spirit Engine | cull: front | depth test: off | wireframe | spin: on");
    char tiny[10];                                  /* a too-small buffer must truncate safely, never overflow */
    demo_state_title(&s, tiny, sizeof(tiny));
    CHECK(strlen(tiny) == 9);
}

int main(void) {
    run_test("initial state",                 test_initial_state);
    run_test("keys act on press, not hold",   test_keys_act_on_press_not_hold);
    run_test("cull mode cycle",               test_cull_cycle);
    run_test("depth + wireframe toggles",     test_depth_and_wireframe_toggles);
    run_test("wireframe unavailable",         test_wireframe_unavailable);
    run_test("spin only accumulates while on", test_spin_accumulates_only_while_on);
    run_test("model matrix",                  test_model_matrix);
    run_test("mouse drag + scroll",           test_mouse_drag_and_scroll);
    run_test("arrow keys",                    test_arrow_keys);
    run_test("reset + quit",                  test_reset_and_quit);
    run_test("title text",                    test_title);
    printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}