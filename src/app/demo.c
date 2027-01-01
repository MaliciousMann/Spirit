#include "demo.h"
#include "demo_state.h"

#include "spirit/camera.h"
#include "spirit/vecmath.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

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

/* The cull modes the renderer understands, in the same order as DemoState.cull_index. */
static const CullMode k_cull_modes[DEMO_CULL_MODE_COUNT] = { CULL_MODE_BACK, CULL_MODE_NONE, CULL_MODE_FRONT };

/* Everything this application keeps between frames: the pure state (demo_state.h) plus
   the GPU resources it created. The engine hands a pointer to this back to every callback. */
typedef struct {
    DemoState state;

    /* Pipelines are immutable once created, so every combination of the debug view
       settings is built up front and one is chosen each frame: [wireframe][depth test][cull mode]. */
    RendererPipeline* pipelines[2][2][DEMO_CULL_MODE_COUNT];
    RendererBuffer*   vertex_buffer;
    RendererBuffer*   index_buffer;
} Demo;

static Demo g_demo;

static void demo_release(Demo* demo, Engine* engine) {
    const RendererAPI* renderer = engine->renderer;
    renderer->destroy_buffer(demo->index_buffer);
    renderer->destroy_buffer(demo->vertex_buffer);
    for (int fill = 0; fill < 2; fill++)
        for (int depth = 0; depth < 2; depth++)
            for (int cull = 0; cull < DEMO_CULL_MODE_COUNT; cull++)
                renderer->destroy_pipeline(demo->pipelines[fill][depth][cull]);
    memset(demo->pipelines, 0, sizeof(demo->pipelines));
    demo->index_buffer = NULL;
    demo->vertex_buffer = NULL;
}

static bool demo_init(void* user, Engine* engine) {
    Demo* demo = (Demo*)user;
    const RendererAPI* renderer = engine->renderer;
    memset(demo, 0, sizeof(*demo));

    /* Build every pipeline variant. The shader modules are only needed while the
       pipelines are being created, so they are destroyed right after. */
    RendererShaderModule* vert = engine_load_shader(engine, "shaders/triangle.vert.spv", SHADER_STAGE_VERTEX);
    RendererShaderModule* frag = engine_load_shader(engine, "shaders/triangle.frag.spv", SHADER_STAGE_FRAGMENT);

    if (vert && frag) {
        /* Describes the Vertex struct to the GPU: where each shader input
           (by location number) reads from within one vertex. */
        const VertexAttribute attributes[2] = {
            { .location = 0, .format = VERTEX_FORMAT_FLOAT3, .offset = (uint32_t)offsetof(Vertex, position) },
            { .location = 1, .format = VERTEX_FORMAT_FLOAT3, .offset = (uint32_t)offsetof(Vertex, color) },
        };

        for (int fill = 0; fill < 2; fill++) {
            for (int depth = 0; depth < 2; depth++) {
                for (int cull = 0; cull < DEMO_CULL_MODE_COUNT; cull++) {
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
                    demo->pipelines[fill][depth][cull] = renderer->create_pipeline(&pipeline_info);
                }
            }
        }
    }
    renderer->destroy_shader_module(vert);
    renderer->destroy_shader_module(frag);

    /* Solid pipelines are required; wireframe is optional (a GPU may lack it). */
    for (int depth = 0; depth < 2; depth++) {
        for (int cull = 0; cull < DEMO_CULL_MODE_COUNT; cull++) {
            if (!demo->pipelines[0][depth][cull]) {
                fprintf(stderr, "Failed to create graphics pipeline\n");
                demo_release(demo, engine);
                return false;
            }
        }
    }
    bool wireframe_available = (demo->pipelines[1][0][0] != NULL);
    printf("Graphics pipelines created (%s).\n", wireframe_available ? "solid + wireframe" : "solid only; wireframe unavailable");

    BufferCreateInfo vertex_buffer_info = {
        .usage = BUFFER_USAGE_VERTEX,
        .size = sizeof(g_cube_vertices),
        .initial_data = g_cube_vertices,
    };
    demo->vertex_buffer = renderer->create_buffer(&vertex_buffer_info);
    if (!demo->vertex_buffer) {
        fprintf(stderr, "Failed to create vertex buffer\n");
        demo_release(demo, engine);
        return false;
    }
    printf("Vertex buffer created (%zu bytes).\n", sizeof(g_cube_vertices));

    BufferCreateInfo index_buffer_info = {
        .usage = BUFFER_USAGE_INDEX,
        .size = sizeof(g_cube_indices),
        .initial_data = g_cube_indices,
    };
    demo->index_buffer = renderer->create_buffer(&index_buffer_info);
    if (!demo->index_buffer) {
        fprintf(stderr, "Failed to create index buffer\n");
        demo_release(demo, engine);
        return false;
    }
    printf("Index buffer created (%zu bytes).\n", sizeof(g_cube_indices));

    demo_state_init(&demo->state, wireframe_available);

    printf("Controls:\n"
           "  mouse drag      orbit the camera around the cube\n"
           "  mouse wheel     zoom\n"
           "  arrow keys      orbit (camera moves in the arrow's direction)\n"
           "  R               reset the camera\n"
           "  Space           start/stop the cube spinning\n"
           "  C               cycle back-face culling: back / none / front\n"
           "  Z               toggle depth testing\n"
           "  F               toggle wireframe\n"
           "  Escape          quit\n");
    return true;
}

static void demo_update(void* user, Engine* engine) {
    Demo* demo = (Demo*)user;
    DemoState* state = &demo->state;

    demo_state_update(state, &engine->input, engine->dt);

    if (state->notice) {
        printf("%s\n", state->notice);
        state->notice = NULL;
    }
    if (state->quit_requested) engine_request_quit(engine);

    if (state->title_dirty) {
        char title[160];
        demo_state_title(state, title, sizeof(title));
        if (engine->platform->set_window_title) engine->platform->set_window_title(engine->window, title);
        state->title_dirty = false;
    }
}

static void demo_render(void* user, Engine* engine, RendererCommandList* cmd) {
    Demo* demo = (Demo*)user;
    const DemoState* state = &demo->state;
    const RendererAPI* renderer = engine->renderer;

    /* Build this frame's model-view-projection matrix. Read right to left: the model
       spins the cube, the view places the camera, and the projection turns the 3D
       scene into the window's image. */
    float aspect = (engine->height > 0) ? (float)engine->width / (float)engine->height : 1.0f; /* keeps the cube's proportions at any window shape */
    Mat4 model = demo_state_model_matrix(state);
    Mat4 view = orbit_camera_view(&state->camera);
    Mat4 projection = mat4_perspective(deg_to_rad(60.0f), aspect, 0.1f, 100.0f);
    Mat4 mvp = mat4_mul(projection, mat4_mul(view, model));

    renderer->cmd_bind_pipeline(cmd, demo->pipelines[state->wireframe ? 1 : 0][state->depth_on ? 1 : 0][state->cull_index]);
    renderer->cmd_push_constants(cmd, 0, (uint32_t)sizeof(mvp), &mvp);
    renderer->cmd_bind_vertex_buffer(cmd, demo->vertex_buffer);
    renderer->cmd_bind_index_buffer(cmd, demo->index_buffer, 0, INDEX_TYPE_UINT16);
    renderer->cmd_draw_indexed(cmd, (uint32_t)(sizeof(g_cube_indices) / sizeof(g_cube_indices[0])), 0);
}

static void demo_shutdown(void* user, Engine* engine) {
    demo_release((Demo*)user, engine);
}

App demo_app(void) {
    App app;
    memset(&app, 0, sizeof(app));
    app.name = "Spirit demo";
    app.user = &g_demo;
    app.init = demo_init;
    app.update = demo_update;
    app.render = demo_render;
    app.shutdown = demo_shutdown;
    return app;
}