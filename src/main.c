#include "spirit/platform.h"
#include "spirit/renderer.h"
#include "spirit/vecmath.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

/* One vertex as it is laid out in the vertex buffer. The pipeline's VertexLayout
   (below) describes this struct to the GPU, so the two must always agree. */
typedef struct {
    float position[3]; /* x, y, z in model space: the object's own coordinates */
    float color[3];    /* r, g, b */
} Vertex;

/* A rectangle needs only 4 corners, but the GPU draws triangles, so it takes two
   of them (6 corners). Rather than repeating the two shared corners in the vertex
   buffer, the index buffer lists which vertices make up each triangle. Corners are
   listed once and reused by number:

       0 ---- 1        triangle A = 0, 1, 2
       |  \   |        triangle B = 2, 3, 0
       3 ---- 2                                                              */
/* Model space is the object's own coordinate system, Y up like the rest of the
   engine: a 1 x 1 square centered on the origin, lying flat against the XY plane.
   The projection matrix handles the screen, so no clip-space tricks are needed here. */
static const Vertex g_quad_vertices[4] = {
    { { -0.5f,  0.5f, 0.0f }, { 1.0f, 0.0f, 0.0f } }, /* 0: top left,     red    */
    { {  0.5f,  0.5f, 0.0f }, { 0.0f, 1.0f, 0.0f } }, /* 1: top right,    green  */
    { {  0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f } }, /* 2: bottom right, blue   */
    { { -0.5f, -0.5f, 0.0f }, { 1.0f, 1.0f, 0.0f } }, /* 3: bottom left,  yellow */
};

/* 16-bit indices are enough for any mesh with up to 65,536 vertices. */
static const uint16_t g_quad_indices[6] = { 0, 1, 2,  2, 3, 0 };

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
    RendererBuffer*   vertex_buffer = NULL;
    RendererBuffer*   index_buffer = NULL;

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
            /* Describes the Vertex struct to the GPU: where each shader input
               (by location number) reads from within one vertex. */
            const VertexAttribute attributes[2] = {
                { .location = 0, .format = VERTEX_FORMAT_FLOAT3, .offset = (uint32_t)offsetof(Vertex, position) },
                { .location = 1, .format = VERTEX_FORMAT_FLOAT3, .offset = (uint32_t)offsetof(Vertex, color) },
            };

            PipelineCreateInfo pipeline_info = {
                .vertex_shader = vert,
                .fragment_shader = frag,
                .vertex_layout = {
                    .stride = (uint32_t)sizeof(Vertex),
                    .attributes = attributes,
                    .attribute_count = 2,
                },
                /* One 4x4 matrix (64 bytes) pushed to the vertex shader each frame. */
                .push_constant_size = (uint32_t)sizeof(Mat4),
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

    BufferCreateInfo vertex_buffer_info = {
        .usage = BUFFER_USAGE_VERTEX,
        .size = sizeof(g_quad_vertices),
        .initial_data = g_quad_vertices,
    };
    vertex_buffer = renderer->create_buffer(&vertex_buffer_info);
    if (!vertex_buffer) {
        fprintf(stderr, "Failed to create vertex buffer\n");
        goto cleanup;
    }
    printf("Vertex buffer created (%zu bytes).\n", sizeof(g_quad_vertices));

    BufferCreateInfo index_buffer_info = {
        .usage = BUFFER_USAGE_INDEX,
        .size = sizeof(g_quad_indices),
        .initial_data = g_quad_indices,
    };
    index_buffer = renderer->create_buffer(&index_buffer_info);
    if (!index_buffer) {
        fprintf(stderr, "Failed to create index buffer\n");
        goto cleanup;
    }
    printf("Index buffer created (%zu bytes).\n", sizeof(g_quad_indices));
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

        /* Build this frame's model-view-projection matrix. Read right to left:
           the model spins the quad, the view places the camera, and the
           projection turns the 3D scene into the window's image. */
        float seconds = (float)platform->get_time_seconds();
        float aspect = (height > 0) ? (float)width / (float)height : 1.0f; /* keeps the quad square at any window shape */
        Mat4 model = mat4_rotate_y(seconds * deg_to_rad(45.0f));           /* 45 degrees per second around the Y axis */
        Mat4 view = mat4_look_at(vec3_make(0.0f, 0.0f, 3.0f),              /* camera 3 units out along +Z... */
                                 vec3_make(0.0f, 0.0f, 0.0f),              /* ...looking at the origin... */
                                 vec3_make(0.0f, 1.0f, 0.0f));             /* ...with +Y as up */
        Mat4 projection = mat4_perspective(deg_to_rad(60.0f), aspect, 0.1f, 100.0f);
        Mat4 mvp = mat4_mul(projection, mat4_mul(view, model));

        renderer->cmd_bind_pipeline(cmd, pipeline);
        renderer->cmd_push_constants(cmd, 0, (uint32_t)sizeof(mvp), &mvp);
        renderer->cmd_bind_vertex_buffer(cmd, vertex_buffer);
        renderer->cmd_bind_index_buffer(cmd, index_buffer, 0, INDEX_TYPE_UINT16);
        renderer->cmd_draw_indexed(cmd, 6, 0);
        renderer->end_frame(surface, cmd);

        /* No sleep here: presenting with vsync (FIFO) blocks until the
           display is ready, which paces the loop to the refresh rate. */
    }

    exit_code = 0;

cleanup:
    if (renderer_ready) {
        renderer->wait_idle(); /* the GPU must be done with everything we destroy below */
        renderer->destroy_buffer(index_buffer);
        renderer->destroy_buffer(vertex_buffer);
        renderer->destroy_pipeline(pipeline);
        renderer->destroy_surface(surface);
        renderer->shutdown();
    }
    if (window) platform->destroy_window(window);
    if (platform_ready) platform->shutdown();

    if (exit_code == 0) printf("Shut down cleanly.\n");
    return exit_code;
}