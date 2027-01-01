#include "spirit/engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FRAME_DT 0.1

float engine_frame_dt(double now, double previous) {
    double dt = now - previous;
    if (dt < 0.0) dt = 0.0;
    if (dt > MAX_FRAME_DT) dt = MAX_FRAME_DT;
    return (float)dt;
}

void engine_request_quit(Engine* engine) {
    engine->quit_requested = true;
}

RendererShaderModule* engine_load_shader(Engine* engine, const char* path, ShaderStage stage) {
    size_t size = 0;
    void* code = engine->platform->read_file(path, &size);
    if (!code) {
        fprintf(stderr, "Failed to read '%s' (did the shader build step run?)\n", path);
        return NULL;
    }

    ShaderModuleCreateInfo info = {
        .stage = stage,
        .spirv_code = (const uint32_t*)code,
        .spirv_size = size,
    };
    RendererShaderModule* module = engine->renderer->create_shader_module(&info);
    free(code);
    return module;
}

int engine_run(const PlatformAPI* platform, const RendererAPI* renderer,
               const EngineConfig* config, const App* app) {
    if (!platform || !renderer || !config || !app) {
        fprintf(stderr, "engine_run: a platform, a renderer backend, a config and an app are all required.\n");
        return 1;
    }

    int exit_code = 1;
    bool platform_ready = false;
    bool renderer_ready = false;
    bool app_ready = false;

    Engine engine;
    memset(&engine, 0, sizeof(engine));
    engine.platform = platform;
    engine.renderer = renderer;

    if (!platform->init()) {
        fprintf(stderr, "Failed to initialize platform layer\n");
        return 1;
    }
    platform_ready = true;

    WindowCreateInfo window_info = {
        .width = config->width,
        .height = config->height,
        .x = -1,
        .y = -1,
        .title = config->title ? config->title : "Spirit Engine",
        .resizable = true,
        .start_hidden = false,
    };
    engine.window = platform->create_window(&window_info);
    if (!engine.window) {
        fprintf(stderr, "Failed to create window\n");
        goto cleanup;
    }

    if (!renderer->init(platform)) {
        fprintf(stderr, "Failed to initialize the renderer\n");
        goto cleanup;
    }
    renderer_ready = true;

    engine.surface = renderer->create_surface(engine.window);
    if (!engine.surface) {
        fprintf(stderr, "Failed to create a surface (instance/device selection failed)\n");
        goto cleanup;
    }
    printf("Renderer and surface created successfully.\n");

    if (app->init) {
        if (!app->init(app->user, &engine)) {
            fprintf(stderr, "Application init failed\n");
            goto cleanup;
        }
    }
    app_ready = true;

    platform->get_framebuffer_size(engine.window, &engine.width, &engine.height);
    int last_width = engine.width;
    int last_height = engine.height;
    double last_time = platform->get_time_seconds();

    while (!platform->window_should_close(engine.window)) {
        platform->poll_events();

        engine.time = platform->get_time_seconds();
        engine.dt = engine_frame_dt(engine.time, last_time);
        last_time = engine.time;

        input_update(&engine.input, platform, engine.window);

        if (app->update) app->update(app->user, &engine);
        if (engine.quit_requested) platform->set_window_should_close(engine.window, true);

        /* Keep the swapchain matched to the window. A size of 0 x 0 means the window
           is minimized; resize_surface handles that by releasing the swapchain until a
           real size comes back. */
        platform->get_framebuffer_size(engine.window, &engine.width, &engine.height);
        if (engine.width != last_width || engine.height != last_height) {
            renderer->resize_surface(engine.surface, engine.width, engine.height);
            last_width = engine.width;
            last_height = engine.height;
        }

        RendererCommandList* cmd = renderer->begin_frame(engine.surface);
        if (!cmd) {
            /* Nothing to draw into: minimized, or the swapchain went out of date.
               Rebuild it if the window has a real size, then retry next frame. */
            if (engine.width > 0 && engine.height > 0) {
                renderer->resize_surface(engine.surface, engine.width, engine.height);
            }
            platform->sleep_ms(16); /* don't spin while minimized */
            continue;
        }

        if (app->render) app->render(app->user, &engine, cmd);
        renderer->end_frame(engine.surface, cmd);

        /* No sleep here: presenting with vsync blocks until the display is ready,
           which paces the loop to the refresh rate. */
    }

    exit_code = 0;

cleanup:
    if (renderer_ready) {
        renderer->wait_idle(); /* the GPU must be done with everything destroyed below */
        if (app_ready && app->shutdown) app->shutdown(app->user, &engine);
        renderer->destroy_surface(engine.surface);
        renderer->shutdown();
    }
    if (engine.window) platform->destroy_window(engine.window);
    if (platform_ready) platform->shutdown();

    if (exit_code == 0) printf("Shut down cleanly.\n");
    return exit_code;
}