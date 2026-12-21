#include "spirit/platform.h"
#include "spirit/renderer.h"
#include <stdio.h>
#include <stdlib.h>

/* Reads a compiled SPIR-V file through the platform layer and wraps it in a
   shader module. The module keeps its own copy of the code, so the file
   buffer is released immediately. */
static RendererShaderModule* load_shader(const PlatformAPI* platform, const RendererAPI* renderer,
                                         const char* path, ShaderStage stage) {
    size_t size = 0;
    void* code = platform->read_file(path, &size);
    if (!code) {
        fprintf(stderr, "Failed to read '%s' (did the shader build step run?)\n", path);
        return NULL;
    }

    ShaderModuleCreateInfo info = {
        .stage = stage,
        .spirv_code = (const uint32_t*)code,
        .spirv_size = size,
    };
    RendererShaderModule* module = renderer->create_shader_module(&info);
    free(code);
    return module;
}

int main(void) {
    int exit_code = 1;

    const PlatformAPI* platform = platform_get_api();
    const RendererAPI* renderer = renderer_get_api(RENDERER_BACKEND_VULKAN);

    bool platform_ready = false;
    bool renderer_ready = false;
    PlatformWindow*  window = NULL;
    RendererSurface* surface = NULL;
    RendererPipeline* pipeline = NULL;

    if (!renderer) {
        fprintf(stderr, "Vulkan renderer backend is not compiled in\n");
        return 1;
    }

    if (!platform->init()) {
        fprintf(stderr, "Failed to initialize platform layer\n");
        return 1;
    }
    platform_ready = true;

    WindowCreateInfo window_info = {
        .width = 1280,
        .height = 720,
        .x = -1,
        .y = -1,
        .title = "Spirit Engine - Toolchain Test",
        .resizable = true,
        .start_hidden = false,
    };

    window = platform->create_window(&window_info);
    if (!window) {
        fprintf(stderr, "Failed to create window\n");
        goto cleanup;
    }

    if (!renderer->init(platform)) {
        fprintf(stderr, "Failed to initialize Vulkan renderer\n");
        goto cleanup;
    }
    renderer_ready = true;

    surface = renderer->create_surface(window);
    if (!surface) {
        fprintf(stderr, "Failed to create Vulkan surface (instance/device selection failed)\n");
        goto cleanup;
    }
    printf("Vulkan instance, device, and surface created successfully.\n");

    /* Build the triangle pipeline. The shader modules are only needed while
       the pipeline is being created, so they are destroyed right after. */
    {
        RendererShaderModule* vert = load_shader(platform, renderer, "shaders/triangle.vert.spv", SHADER_STAGE_VERTEX);
        RendererShaderModule* frag = load_shader(platform, renderer, "shaders/triangle.frag.spv", SHADER_STAGE_FRAGMENT);

        if (vert && frag) {
            PipelineCreateInfo pipeline_info = {
                .vertex_shader = vert,
                .fragment_shader = frag,
                /* Empty layout: the triangle's vertices are hardcoded in the shader. */
                .vertex_layout = { .stride = 0, .attributes = NULL, .attribute_count = 0 },
            };
            pipeline = renderer->create_pipeline(&pipeline_info);
        }

        renderer->destroy_shader_module(vert);
        renderer->destroy_shader_module(frag);
    }

    if (!pipeline) {
        fprintf(stderr, "Failed to create graphics pipeline\n");
        goto cleanup;
    }
    printf("Graphics pipeline created successfully.\n");
    printf("Window created. Press ESCAPE or close the window to exit.\n");

    int last_width = 0, last_height = 0;
    platform->get_framebuffer_size(window, &last_width, &last_height);

    while (!platform->window_should_close(window)) {
        platform->poll_events();

        if (platform->is_key_pressed_this_frame(ENGINE_KEY_ESCAPE)) {
            platform->set_window_should_close(window, true);
        }

        /* Keep the swapchain matched to the window. A size of 0x0 means the
           window is minimized; resize_surface handles that by releasing the
           swapchain until a real size comes back. */
        int width, height;
        platform->get_framebuffer_size(window, &width, &height);
        if (width != last_width || height != last_height) {
            renderer->resize_surface(surface, width, height);
            last_width = width;
            last_height = height;
        }

        RendererCommandList* cmd = renderer->begin_frame(surface);
        if (!cmd) {
            /* Nothing to draw into: minimized, or the swapchain went out of
               date. Rebuild it if the window has a real size, then retry. */
            if (width > 0 && height > 0) {
                renderer->resize_surface(surface, width, height);
            }
            platform->sleep_ms(16); /* don't spin while minimized */
            continue;
        }

        renderer->cmd_bind_pipeline(cmd, pipeline);
        renderer->cmd_draw(cmd, 3, 0); /* the triangle's vertices live in the vertex shader */
        renderer->end_frame(surface, cmd);

        /* No sleep here: presenting with vsync (FIFO) blocks until the
           display is ready, which paces the loop to the refresh rate. */
    }

    exit_code = 0;

cleanup:
    if (renderer_ready) {
        renderer->wait_idle();
        renderer->destroy_pipeline(pipeline);
        renderer->destroy_surface(surface);
        renderer->shutdown();
    }
    if (window) platform->destroy_window(window);
    if (platform_ready) platform->shutdown();

    if (exit_code == 0) printf("Shut down cleanly.\n");
    return exit_code;
}