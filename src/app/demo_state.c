#include "demo_state.h"

#include <stdio.h>

OrbitCamera demo_default_camera(void) {
    return orbit_camera_make(vec3_make(0.0f, 0.0f, 0.0f), 0.6f, 0.4f, 3.5f);
}

void demo_state_init(DemoState* state, bool wireframe_available) {
    state->camera = demo_default_camera();
    state->spin = false;
    state->model_angle = 0.0f;
    state->cull_index = 0;
    state->depth_on = true;
    state->wireframe = false;
    state->wireframe_available = wireframe_available;
    state->title_dirty = true; /* write the initial title */
    state->quit_requested = false;
    state->notice = NULL;
}

void demo_state_update(DemoState* state, const InputState* input, float dt) {
    if (input->key_pressed[ENGINE_KEY_ESCAPE]) state->quit_requested = true;

    if (input->key_pressed[ENGINE_KEY_C]) {
        state->cull_index = (state->cull_index + 1) % DEMO_CULL_MODE_COUNT;
        state->title_dirty = true;
    }
    if (input->key_pressed[ENGINE_KEY_Z]) {
        state->depth_on = !state->depth_on;
        state->title_dirty = true;
    }
    if (input->key_pressed[ENGINE_KEY_F]) {
        if (state->wireframe_available) {
            state->wireframe = !state->wireframe;
            state->title_dirty = true;
        } else {
            state->notice = "Wireframe is not available on this GPU.";
        }
    }
    if (input->key_pressed[ENGINE_KEY_SPACE]) {
        state->spin = !state->spin;
        state->title_dirty = true;
    }
    if (input->key_pressed[ENGINE_KEY_R]) {
        state->camera = demo_default_camera();
    }

    /* Mouse: dragging with the left button orbits, the wheel zooms. */
    if (input->mouse_down[ENGINE_MOUSE_BUTTON_LEFT]) {
        orbit_camera_drag(&state->camera, (float)input->mouse_dx, (float)input->mouse_dy);
    }
    if (input->scroll_y != 0.0f) {
        orbit_camera_zoom(&state->camera, input->scroll_y);
    }

    /* Arrow keys: the camera moves in the arrow's direction, at a steady speed. */
    float arrow_step = DEMO_ARROW_ORBIT_RADIANS_PER_SECOND * dt;
    if (input->key_down[ENGINE_KEY_LEFT])  orbit_camera_rotate(&state->camera, -arrow_step, 0.0f);
    if (input->key_down[ENGINE_KEY_RIGHT]) orbit_camera_rotate(&state->camera,  arrow_step, 0.0f);
    if (input->key_down[ENGINE_KEY_UP])    orbit_camera_rotate(&state->camera, 0.0f,  arrow_step);
    if (input->key_down[ENGINE_KEY_DOWN])  orbit_camera_rotate(&state->camera, 0.0f, -arrow_step);

    if (state->spin) state->model_angle += DEMO_SPIN_RADIANS_PER_SECOND * dt;
}

Mat4 demo_state_model_matrix(const DemoState* state) {
    /* Spin around Y, after tipping around X at 5/8 the rate (X is applied first). */
    return mat4_mul(mat4_rotate_y(state->model_angle), mat4_rotate_x(state->model_angle * 0.625f));
}

const char* demo_state_cull_name(int cull_index) {
    static const char* names[DEMO_CULL_MODE_COUNT] = { "back", "none", "front" };
    return (cull_index >= 0 && cull_index < DEMO_CULL_MODE_COUNT) ? names[cull_index] : "?";
}

void demo_state_title(const DemoState* state, char* out, size_t capacity) {
    snprintf(out, capacity, "Spirit Engine | cull: %s | depth test: %s | %s | spin: %s",
             demo_state_cull_name(state->cull_index), state->depth_on ? "on" : "off",
             state->wireframe ? "wireframe" : "solid", state->spin ? "on" : "off");
}