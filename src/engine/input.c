#include "spirit/input.h"

void input_update(InputState* input, const PlatformAPI* platform, PlatformWindow* window) {
    for (int i = 0; i < ENGINE_KEY_COUNT; i++) {
        EngineKey key = (EngineKey)i;
        input->key_down[i]     = platform->is_key_down(key);
        input->key_pressed[i]  = platform->is_key_pressed_this_frame(key);
        input->key_released[i] = platform->is_key_released_this_frame(key);
    }

    for (int i = 0; i < ENGINE_MOUSE_BUTTON_COUNT; i++) {
        input->mouse_down[i] = platform->is_mouse_button_down((EngineMouseButton)i);
    }

    platform->get_mouse_position(window, &input->mouse_x, &input->mouse_y);
    platform->get_mouse_delta(&input->mouse_dx, &input->mouse_dy);
    platform->get_scroll_delta(&input->scroll_x, &input->scroll_y);
}