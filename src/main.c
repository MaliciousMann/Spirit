#include "..\include\spirit\platform.h"
#include <stdio.h>

int main(void) {
    const PlatformAPI* platform = platform_get_api();

    if (!platform->init()) {
        fprintf(stderr, "Failed to initialize platform layer\n");
        return 1;
    }

    WindowCreateInfo window_info = {
        .width = 1280,
        .height = 720,
        .x = -1,
        .y = -1,
        .title = "Spirit Engine - Toolchain Test",
        .resizable = true,
        .start_hidden = false,
    };

    PlatformWindow* window = platform->create_window(&window_info);
    if (!window) {
        fprintf(stderr, "Failed to create window\n");
        platform->shutdown();
        return 1;
    }

    printf("Window created. Press ESCAPE or close the window to exit.\n");

    while (!platform->window_should_close(window)) {
        platform->poll_events();

        if (platform->is_key_pressed_this_frame(ENGINE_KEY_ESCAPE)) {
            platform->set_window_should_close(window, true);
        }

        /* No rendering yet -- this loop only proves the platform
           layer, window, and message pump work end to end. */
        platform->sleep_ms(16); /* crude frame pacing until we have vsync/present */
    }

    platform->destroy_window(window);
    platform->shutdown();

    printf("Shut down cleanly.\n");
    return 0;
}