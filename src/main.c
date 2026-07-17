#include "../include/spirit/platform.h"
#include "../include/spirit/renderer.h"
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

    const RendererAPI* renderer = renderer_get_api(RENDERER_BACKEND_VULKAN);
    if (!renderer->init(platform)) {
        fprintf(stderr, "Failed to initialize Vulkan renderer\n");
        platform->destroy_window(window);
        platform->shutdown();
        return 1;
    }

    RendererSurface* surface = renderer->create_surface(window);
    if (!surface) {
        fprintf(stderr, "Failed to create Vulkan surface (instance/device selection failed)\n");
        renderer->shutdown();
        platform->destroy_window(window);
        platform->shutdown();
        return 1;
    }

    printf("Vulkan instance, device, and surface created successfully.\n");
    printf("Window created. Press ESCAPE or close the window to exit.\n");

    while (!platform->window_should_close(window)) {
        platform->poll_events();

        if (platform->is_key_pressed_this_frame(ENGINE_KEY_ESCAPE)) {
            platform->set_window_should_close(window, true);
        }

        /* begin_frame/end_frame aren't implemented yet -- swapchain
           and the rest of the frame loop come next. This loop is
           currently only proving instance/device/surface creation
           succeeded and the window/message pump still works. */
        platform->sleep_ms(16);
    }

    renderer->wait_idle();
    renderer->destroy_surface(surface);
    renderer->shutdown();

    platform->destroy_window(window);
    platform->shutdown();

    printf("Shut down cleanly.\n");
    return 0;
}