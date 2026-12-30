#ifndef SPIRIT_RENDERER_H
#define SPIRIT_RENDERER_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "spirit/platform.h"

/* ============================================================
   Renderer Hardware Interface (RHI) interface
   ------------------------------------------------------------
   No implementation lives here. Each supported graphics API
   provides its own .c file (renderer_vulkan.c, renderer_opengl.c,
   renderer_d3d12.c) that fills in a RendererAPI struct with real
   function pointers.

   DESIGN NOTE: this interface is intentionally shaped around
   Vulkan's explicit model (command lists, explicit pipeline
   objects, explicit frame boundaries) since Vulkan is the primary
   target. Backends for less-explicit APIs (OpenGL) must simulate
   these concepts internally rather than this interface being
   watered down to their level -- that would throw away the
   control/performance reasons Vulkan was chosen as primary.

   SCOPE: this first pass only covers what's needed to get a
   triangle rendering: surfaces/swapchains, vertex buffers, shader
   modules, pipelines, and a basic draw command list. Textures,
   uniform/descriptor bindings, depth buffers, and multi-pass
   rendering are deliberately deferred to a later revision.
   ============================================================ */

/* ---------- Supporting types ---------- */

typedef enum {
    RENDERER_BACKEND_VULKAN = 0,
    RENDERER_BACKEND_OPENGL,
    RENDERER_BACKEND_D3D12,
} RendererBackend;

typedef enum {
    BUFFER_USAGE_VERTEX,
    BUFFER_USAGE_INDEX,
    /* BUFFER_USAGE_UNIFORM -- added once descriptor/uniform support lands */
} BufferUsage;

/* Width of each index in an index buffer. Only 16- and 32-bit exist:
   8-bit indices are a Vulkan extension that D3D12 doesn't support, so
   leaving them out keeps every backend able to implement this. */
typedef enum {
    INDEX_TYPE_UINT16, /* meshes up to 65,536 vertices; half the memory of 32-bit */
    INDEX_TYPE_UINT32,
} IndexType;

typedef enum {
    SHADER_STAGE_VERTEX,
    SHADER_STAGE_FRAGMENT,
} ShaderStage;

/* Vertex attribute formats. Named after their shape, not any one
   API's enum, since this list has to make sense for Vulkan, GL,
   and D3D12 alike. */
typedef enum {
    VERTEX_FORMAT_FLOAT1,
    VERTEX_FORMAT_FLOAT2,
    VERTEX_FORMAT_FLOAT3,
    VERTEX_FORMAT_FLOAT4,
} VertexFormat;

typedef struct {
    uint32_t     location;   /* matches `layout(location = N)` in the shader */
    VertexFormat format;
    uint32_t     offset;     /* byte offset within one vertex struct */
} VertexAttribute;

typedef struct {
    uint32_t               stride;      /* size of one vertex, in bytes */
    const VertexAttribute* attributes;
    uint32_t                attribute_count;
} VertexLayout;

typedef struct {
    BufferUsage usage;
    size_t      size;
    const void* initial_data; /* NULL if uploaded later via update_buffer */
} BufferCreateInfo;

typedef struct {
    ShaderStage     stage;
    const uint32_t* spirv_code; /* SPIR-V words, as produced by glslc */
    size_t          spirv_size; /* size in bytes */
} ShaderModuleCreateInfo;

/* Opaque handles. Only the backend implementation (Vulkan/GL/D3D12)
   knows the real contents. The rest of the engine treats these as
   IDs with a pointer's shape -- same pattern as PlatformWindow. */
typedef struct RendererSurface      RendererSurface;
typedef struct RendererBuffer       RendererBuffer;
typedef struct RendererShaderModule RendererShaderModule;
typedef struct RendererPipeline     RendererPipeline;
typedef struct RendererCommandList  RendererCommandList;

/* How a pipeline uses the depth buffer. Every surface has one: begin_frame clears
   it to 1.0 (the far plane) each frame. With depth testing, a pixel is only drawn
   if it is nearer than whatever was already drawn there, so overlapping objects
   look right whatever order they are drawn in. */
typedef enum {
    DEPTH_MODE_DISABLED = 0, /* ignore the depth buffer: later draws simply cover earlier ones (good for 2D/UI) */
    DEPTH_MODE_READ_WRITE,   /* test against the depth buffer AND record new depths: normal opaque 3D geometry */
    DEPTH_MODE_READ_ONLY,    /* test but don't record: for things that must hide behind solid objects yet not hide each other, such as transparent ones */
} DepthMode;

/* Which triangles to discard before drawing. A triangle is "front facing" when its
   vertices go COUNTER-CLOCKWISE as seen on screen, which, since the projection keeps
   the world Y-up, means counter-clockwise as seen from the camera. So list each face's
   vertices counter-clockwise as seen from OUTSIDE the shape, and CULL_MODE_BACK discards
   the faces turned away from the camera, which for a closed shape are never visible. */
typedef enum {
    CULL_MODE_NONE = 0, /* draw both sides of every triangle */
    CULL_MODE_BACK,     /* discard triangles facing away from the camera */
    CULL_MODE_FRONT,    /* discard triangles facing the camera (shows the inside of a shape) */
} CullMode;

/* Whether triangles are filled in or drawn as outlines. Wireframe shows the actual
   triangles a mesh is made of, which makes it the best tool for seeing what culling
   and depth testing are doing: with back-face culling on, only the edges of the
   triangles facing the camera appear. Culling still applies in wireframe. */
typedef enum {
    FILL_MODE_SOLID = 0,
    FILL_MODE_WIREFRAME, /* create_pipeline fails (returns NULL) if the GPU can't draw lines this way; near-universal on desktop */
} FillMode;

/* Largest push constant block every backend is guaranteed to support. Vulkan
   guarantees 128 bytes, and D3D12's equivalent (root constants) comfortably
   covers it, so staying within this keeps pipelines portable. */
#define RENDERER_MAX_PUSH_CONSTANT_SIZE 128

typedef struct {
    RendererShaderModule* vertex_shader;
    RendererShaderModule* fragment_shader;
    VertexLayout          vertex_layout;

    /* Size in bytes of the push constant block the shaders declare, or 0 for
       none. Must be a multiple of 4 and at most RENDERER_MAX_PUSH_CONSTANT_SIZE;
       create_pipeline fails otherwise. Both shader stages can read it. */
    uint32_t              push_constant_size;

    DepthMode             depth_mode; /* default (0): DEPTH_MODE_DISABLED */
    CullMode              cull_mode;  /* default (0): CULL_MODE_NONE */
    FillMode              fill_mode;  /* default (0): FILL_MODE_SOLID */
} PipelineCreateInfo;

/* ---------- The interface itself ---------- */

typedef struct RendererAPI {
    /* --- lifecycle ---
       init() sets up API-global state (Vulkan instance + physical/
       logical device selection, or GL context creation, etc). Not
       tied to any one window -- call create_surface per window
       afterward. */
    bool  (*init)(const PlatformAPI* platform);
    void  (*shutdown)(void);
    void  (*wait_idle)(void); /* block until the GPU is done with all
                                  in-flight work -- call before shutdown
                                  and before destroying resources still
                                  in use by a pending frame */

    /* --- surface / swapchain ---
       One surface per window that wants to render. Tied to the
       platform layer's PlatformWindow via its native handles. */
    RendererSurface* (*create_surface)(PlatformWindow* window);
    void             (*destroy_surface)(RendererSurface* surface);
    void             (*resize_surface)(RendererSurface* surface, int width, int height);

    /* --- resources ---
       BUFFER LIFETIME RULES (the GPU runs asynchronously from the CPU, so
       a buffer can still be in use after the call that drew with it):
         - destroy_buffer: the GPU must be finished with the buffer first.
           Call wait_idle() beforehand, or be certain every frame that used
           it has completed.
         - update_buffer: writes straight into memory the GPU may be reading.
           It is only safe when no in-flight frame uses the buffer: for the
           initial fill, right after wait_idle(), or for a buffer that is
           written once and then only read. Data that changes EVERY frame
           (e.g. per-frame transforms) needs one buffer per frame in flight,
           which comes later with uniform buffers.
         - update_buffer with a range outside the buffer is ignored and an
           error is logged. */
    RendererBuffer* (*create_buffer)(const BufferCreateInfo* info);
    void            (*destroy_buffer)(RendererBuffer* buffer);
    void            (*update_buffer)(RendererBuffer* buffer, const void* data, size_t size, size_t offset);

    RendererShaderModule* (*create_shader_module)(const ShaderModuleCreateInfo* info);
    void                  (*destroy_shader_module)(RendererShaderModule* shader);

    RendererPipeline* (*create_pipeline)(const PipelineCreateInfo* info);
    void              (*destroy_pipeline)(RendererPipeline* pipeline);

    /* --- frame lifecycle ---
       begin_frame acquires the next swapchain image and returns a
       command list ready for recording. By the time it returns, the
       surface has already been cleared to the engine's background
       color, its depth buffer has been cleared to the far plane (1.0),
       and its viewport/scissor cover the whole surface, so
       callers only need cmd_set_viewport to draw into a sub-region.
       end_frame submits the recorded commands and presents.

       begin_frame returns NULL when there is nothing to draw into:
       the window is minimized (the surface has no swapchain), or the
       swapchain is out of date or suboptimal (e.g. after a resize).
       This is normal, not an error -- skip drawing, call
       resize_surface with the window's current size (when nonzero),
       and try again next frame.

       Each successful begin_frame must be paired with exactly one
       end_frame on the same surface. The returned command list is
       only valid until that end_frame. */
    RendererCommandList* (*begin_frame)(RendererSurface* surface);
    void                  (*end_frame)(RendererSurface* surface, RendererCommandList* cmd);

    /* --- command recording ---
       All of these record into the command list returned by
       begin_frame; nothing here executes immediately. */
    void (*cmd_set_viewport)(RendererCommandList* cmd, float x, float y, float width, float height);
    void (*cmd_bind_pipeline)(RendererCommandList* cmd, RendererPipeline* pipeline);

    /* Writes a small block of data straight into the command stream for shaders
       to read: the cheapest way to hand them per-draw values such as a
       model-view-projection matrix. There is no buffer to manage, and no
       synchronization problem, because the data is copied when the command is
       recorded rather than read from memory later.

       Applies to the pipeline most recently bound with cmd_bind_pipeline, so
       call it AFTER binding. `offset` and `size` are in bytes, must be multiples
       of 4, and must fit inside the push_constant_size that pipeline was created
       with; anything else is rejected with an error. The values stay in effect
       for later draws until overwritten, or until a pipeline with a different
       push constant layout is bound. A Mat4 can be passed as-is: it is already
       laid out the way shaders expect. */
    void (*cmd_push_constants)(RendererCommandList* cmd, uint32_t offset, uint32_t size, const void* data);
    void (*cmd_bind_vertex_buffer)(RendererCommandList* cmd, RendererBuffer* buffer);
    /* The index type is supplied when binding, not stored on the buffer: a
       buffer is just bytes, and this call says how to read them. That lets one
       large buffer hold several meshes, each addressed by offset. `offset` is
       in bytes and must be a multiple of the index size (2 for UINT16, 4 for
       UINT32); a misaligned or out-of-range offset is rejected with an error. */
    void (*cmd_bind_index_buffer)(RendererCommandList* cmd, RendererBuffer* buffer, size_t offset, IndexType type);
    void (*cmd_draw)(RendererCommandList* cmd, uint32_t vertex_count, uint32_t first_vertex);
    void (*cmd_draw_indexed)(RendererCommandList* cmd, uint32_t index_count, uint32_t first_index);

} RendererAPI;

/* Each renderer_<backend>.c file implements exactly one of these.
   Which one is compiled in is controlled by the SPIRIT_RENDERER_*
   CMake options; renderer_get_api() returns whichever backend the
   engine was built with (or was selected, once multiple backends
   are compiled in side by side). */
const RendererAPI* renderer_get_api(RendererBackend backend);

#endif /* SPIRIT_RENDERER_H */