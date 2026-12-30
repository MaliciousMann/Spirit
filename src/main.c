#include "spirit/platform.h"
#include "spirit/renderer.h"
#include "spirit/vecmath.h"
#include "spirit/camera.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

/* One vertex as it is laid out in the vertex buffer. The pipeline's VertexLayout
   (below) describes this struct to the GPU, so the two must always agree. */
typedef struct {
    float position[3]; /* x, y, z in model space: the object's own coordinates */
    float color[3];    /* r, g, b */
} Vertex;

/* A unit cube centered on the origin, in model space (the object's own coordinates,
   Y up like the rest of the engine).

   Why 24 vertices instead of 8? A cube has only 8 corners, but each corner touches
   three faces, and a vertex carries just one color. Giving every face its own color
   means each face needs its own 4 vertices. (With lighting later, the same applies
   to normals: each face points a different way.)

   Each face lists its corners COUNTER-CLOCKWISE as seen from OUTSIDE the cube,
   starting bottom-left: bottom-left, bottom-right, top-right, top-left. That winding
   is what lets CULL_MODE_BACK discard the faces turned away from the camera.
   Opposite faces get complementary colors so they're easy to tell apart. */
static const Vertex g_cube_vertices[24] = {
    /* +Z face (front),  red     */
    { { -0.5f, -0.5f,  0.5f }, { 1.0f, 0.0f, 0.0f } }, { {  0.5f, -0.5f,  0.5f }, { 1.0f, 0.0f, 0.0f } },
    { {  0.5f,  0.5f,  0.5f }, { 1.0f, 0.0f, 0.0f } }, { { -0.5f,  0.5f,  0.5f }, { 1.0f, 0.0f, 0.0f } },
    /* -Z face (back),   cyan    */
    { {  0.5f, -0.5f, -0.5f }, { 0.0f, 1.0f, 1.0f } }, { { -0.5f, -0.5f, -0.5f }, { 0.0f, 1.0f, 1.0f } },
    { { -0.5f,  0.5f, -0.5f }, { 0.0f, 1.0f, 1.0f } }, { {  0.5f,  0.5f, -0.5f }, { 0.0f, 1.0f, 1.0f } },
    /* +X face (right),  green   */
    { {  0.5f, -0.5f,  0.5f }, { 0.0f, 1.0f, 0.0f } }, { {  0.5f, -0.5f, -0.5f }, { 0.0f, 1.0f, 0.0f } },
    { {  0.5f,  0.5f, -0.5f }, { 0.0f, 1.0f, 0.0f } }, { {  0.5f,  0.5f,  0.5f }, { 0.0f, 1.0f, 0.0f } },
    /* -X face (left),   magenta */
    { { -0.5f, -0.5f, -0.5f }, { 1.0f, 0.0f, 1.0f } }, { { -0.5f, -0.5f,  0.5f }, { 1.0f, 0.0f, 1.0f } },
    { { -0.5f,  0.5f,  0.5f }, { 1.0f, 0.0f, 1.0f } }, { { -0.5f,  0.5f, -0.5f }, { 1.0f, 0.0f, 1.0f } },
    /* +Y face (top),    blue    */
    { { -0.5f,  0.5f,  0.5f }, { 0.0f, 0.0f, 1.0f } }, { {  0.5f,  0.5f,  0.5f }, { 0.0f, 0.0f, 1.0f } },
    { {  0.5f,  0.5f, -0.5f }, { 0.0f, 0.0f, 1.0f } }, { { -0.5f,  0.5f, -0.5f }, { 0.0f, 0.0f, 1.0f } },
    /* -Y face (bottom), yellow  */
    { { -0.5f, -0.5f, -0.5f }, { 1.0f, 1.0f, 0.0f } }, { {  0.5f, -0.5f, -0.5f }, { 1.0f, 1.0f, 0.0f } },
    { {  0.5f, -0.5f,  0.5f }, { 1.0f, 1.0f, 0.0f } }, { { -0.5f, -0.5f,  0.5f }, { 1.0f, 1.0f, 0.0f } },
};

/* Every face is a quad drawn as two triangles, 0-1-2 and 2-3-0, offset by 4 per face. */
static const uint16_t g_cube_indices[36] = {
     0,  1,  2,   2,  3,  0,
     4,  5,  6,   6,  7,  4,
     8,  9, 10,  10, 11,  8,
    12, 13, 14,  14, 15, 12,
    16, 17, 18,  18, 19, 16,
    20, 21, 22,  22, 23, 20,
};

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

/* ---------- debug view settings ----------
   Pipelines are immutable once created, so every combination of the settings below is
   built up front and the one to use is chosen each frame. That's cheap (a dozen
   small objects) and is how engines typically switch render states at runtime. */

static const CullMode k_cull_modes[3] = { CULL_MODE_BACK, CULL_MODE_NONE, CULL_MODE_FRONT };
static const char*    k_cull_names[3] = { "back", "none", "front" };

#define ARROW_ORBIT_RADIANS_PER_SECOND 1.5f   /* how fast the arrow keys swing the camera */
#define SPIN_RADIANS_PER_SECOND        (40.0f * (SPIRIT_PI / 180.0f))

static OrbitCamera default_camera(void) {
    /* From a little to the side and above, so three faces of the cube are visible. */
    return orbit_camera_make(vec3_make(0.0f, 0.0f, 0.0f), 0.6f, 0.4f, 3.5f);
}

int main(void) {
    int exit_code = 1;

    const PlatformAPI* platform = platform_get_api();
    const RendererAPI* renderer = renderer_get_api(RENDERER_BACKEND_VULKAN);

    bool platform_ready = false;
    bool renderer_ready = false;
    PlatformWindow*  window = NULL;
    RendererSurface* surface = NULL;
    RendererBuffer*  vertex_buffer = NULL;
    RendererBuffer*  index_buffer = NULL;

    /* One pipeline per combination of [wireframe][depth test][cull mode]. */
    RendererPipeline* pipelines[2][2][3] = { { { NULL } } };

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
        .title = "Spirit Engine",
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

    /* Build every pipeline variant. The shader modules are only needed while the
       pipelines are being created, so they are destroyed right after. */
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

            for (int fill = 0; fill < 2; fill++) {
                for (int depth = 0; depth < 2; depth++) {
                    for (int cull = 0; cull < 3; cull++) {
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
                            .depth_mode = depth ? DEPTH_MODE_READ_WRITE : DEPTH_MODE_DISABLED,
                            .cull_mode = k_cull_modes[cull],
                            .fill_mode = fill ? FILL_MODE_WIREFRAME : FILL_MODE_SOLID,
                        };
                        pipelines[fill][depth][cull] = renderer->create_pipeline(&pipeline_info);
                    }
                }
            }
        }

        renderer->destroy_shader_module(vert);
        renderer->destroy_shader_module(frag);
    }

    /* Solid pipelines are required; wireframe is optional (a GPU may lack it). */
    for (int depth = 0; depth < 2; depth++) {
        for (int cull = 0; cull < 3; cull++) {
            if (!pipelines[0][depth][cull]) {
                fprintf(stderr, "Failed to create graphics pipeline\n");
                goto cleanup;
            }
        }
    }
    bool wireframe_available = (pipelines[1][0][0] != NULL);
    printf("Graphics pipelines created (%s).\n", wireframe_available ? "solid + wireframe" : "solid only; wireframe unavailable");

    BufferCreateInfo vertex_buffer_info = {
        .usage = BUFFER_USAGE_VERTEX,
        .size = sizeof(g_cube_vertices),
        .initial_data = g_cube_vertices,
    };
    vertex_buffer = renderer->create_buffer(&vertex_buffer_info);
    if (!vertex_buffer) {
        fprintf(stderr, "Failed to create vertex buffer\n");
        goto cleanup;
    }
    printf("Vertex buffer created (%zu bytes).\n", sizeof(g_cube_vertices));

    BufferCreateInfo index_buffer_info = {
        .usage = BUFFER_USAGE_INDEX,
        .size = sizeof(g_cube_indices),
        .initial_data = g_cube_indices,
    };
    index_buffer = renderer->create_buffer(&index_buffer_info);
    if (!index_buffer) {
        fprintf(stderr, "Failed to create index buffer\n");
        goto cleanup;
    }
    printf("Index buffer created (%zu bytes).\n", sizeof(g_cube_indices));

    printf("Window created. Press ESCAPE or close the window to exit.\n");
    printf("Controls:\n"
           "  mouse drag      orbit the camera around the cube\n"
           "  mouse wheel     zoom\n"
           "  arrow keys      orbit (camera moves in the arrow's direction)\n"
           "  R               reset the camera\n"
           "  Space           start/stop the cube spinning\n"
           "  C               cycle back-face culling: back / none / front\n"
           "  Z               toggle depth testing\n"
           "  F               toggle wireframe\n");

    /* Debug view state. */
    OrbitCamera camera = default_camera();
    bool  spin = false;
    float model_angle = 0.0f; /* accumulates only while spinning, so the cube doesn't jump when toggled */
    int   cull_index = 0;
    bool  depth_on = true;
    bool  wireframe = false;
    bool  title_dirty = true;

    int last_width = 0, last_height = 0;
    platform->get_framebuffer_size(window, &last_width, &last_height);
    double last_time = platform->get_time_seconds();

    while (!platform->window_should_close(window)) {
        platform->poll_events();

        double now = platform->get_time_seconds();
        float dt = (float)(now - last_time);
        last_time = now;
        if (dt > 0.1f) dt = 0.1f; /* a long stall (dragging the window, a breakpoint) shouldn't fling the camera */

        /* ----- input ----- */
        if (platform->is_key_pressed_this_frame(ENGINE_KEY_ESCAPE)) {
            platform->set_window_should_close(window, true);
        }
        if (platform->is_key_pressed_this_frame(ENGINE_KEY_C)) { cull_index = (cull_index + 1) % 3; title_dirty = true; }
        if (platform->is_key_pressed_this_frame(ENGINE_KEY_Z)) { depth_on = !depth_on;              title_dirty = true; }
        if (platform->is_key_pressed_this_frame(ENGINE_KEY_F)) {
            if (wireframe_available) { wireframe = !wireframe; title_dirty = true; }
            else printf("Wireframe is not available on this GPU.\n");
        }
        if (platform->is_key_pressed_this_frame(ENGINE_KEY_SPACE)) { spin = !spin; title_dirty = true; }
        if (platform->is_key_pressed_this_frame(ENGINE_KEY_R))     { camera = default_camera(); }

        if (platform->is_mouse_button_down(ENGINE_MOUSE_BUTTON_LEFT)) {
            int dx = 0, dy = 0;
            platform->get_mouse_delta(&dx, &dy);
            orbit_camera_drag(&camera, (float)dx, (float)dy);
        }
        float scroll_x = 0.0f, scroll_y = 0.0f;
        platform->get_scroll_delta(&scroll_x, &scroll_y);
        if (scroll_y != 0.0f) orbit_camera_zoom(&camera, scroll_y);

        float arrow_step = ARROW_ORBIT_RADIANS_PER_SECOND * dt;
        if (platform->is_key_down(ENGINE_KEY_LEFT))  orbit_camera_rotate(&camera, -arrow_step, 0.0f);
        if (platform->is_key_down(ENGINE_KEY_RIGHT)) orbit_camera_rotate(&camera,  arrow_step, 0.0f);
        if (platform->is_key_down(ENGINE_KEY_UP))    orbit_camera_rotate(&camera, 0.0f,  arrow_step);
        if (platform->is_key_down(ENGINE_KEY_DOWN))  orbit_camera_rotate(&camera, 0.0f, -arrow_step);

        if (spin) model_angle += SPIN_RADIANS_PER_SECOND * dt;

        /* The window title doubles as a status line, so no text rendering is needed yet. */
        if (title_dirty) {
            char title[160];
            snprintf(title, sizeof(title), "Spirit Engine | cull: %s | depth test: %s | %s | spin: %s",
                     k_cull_names[cull_index], depth_on ? "on" : "off",
                     wireframe ? "wireframe" : "solid", spin ? "on" : "off");
            if (platform->set_window_title) platform->set_window_title(window, title);
            title_dirty = false;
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
           the model spins the cube, the view places the camera, and the
           projection turns the 3D scene into the window's image. */
        float aspect = (height > 0) ? (float)width / (float)height : 1.0f; /* keeps the cube's proportions at any window shape */
        Mat4 model = mat4_mul(mat4_rotate_y(model_angle), mat4_rotate_x(model_angle * 0.625f));
        Mat4 view = orbit_camera_view(&camera);
        Mat4 projection = mat4_perspective(deg_to_rad(60.0f), aspect, 0.1f, 100.0f);
        Mat4 mvp = mat4_mul(projection, mat4_mul(view, model));

        renderer->cmd_bind_pipeline(cmd, pipelines[wireframe ? 1 : 0][depth_on ? 1 : 0][cull_index]);
        renderer->cmd_push_constants(cmd, 0, (uint32_t)sizeof(mvp), &mvp);
        renderer->cmd_bind_vertex_buffer(cmd, vertex_buffer);
        renderer->cmd_bind_index_buffer(cmd, index_buffer, 0, INDEX_TYPE_UINT16);
        renderer->cmd_draw_indexed(cmd, (uint32_t)(sizeof(g_cube_indices) / sizeof(g_cube_indices[0])), 0);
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
        for (int fill = 0; fill < 2; fill++)
            for (int depth = 0; depth < 2; depth++)
                for (int cull = 0; cull < 3; cull++)
                    renderer->destroy_pipeline(pipelines[fill][depth][cull]);
        renderer->destroy_surface(surface);
        renderer->shutdown();
    }
    if (window) platform->destroy_window(window);
    if (platform_ready) platform->shutdown();

    if (exit_code == 0) printf("Shut down cleanly.\n");
    return exit_code;
}