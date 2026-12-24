#version 450

// Per-vertex data, supplied from a vertex buffer. The location numbers must
// match the `location` values in the VertexAttribute list that the C code
// passes when creating the pipeline.
layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_color;

layout(location = 0) out vec3 frag_color;

// Push constants: a small block of data written into the command buffer with
// cmd_push_constants. Here it holds one model-view-projection matrix. A GLSL
// mat4 is column-major, which is exactly how the C-side Mat4 is laid out, so
// the matrix is passed as-is with no transpose.
layout(push_constant) uniform PushConstants {
    mat4 mvp;
} push;

void main() {
    // The matrix already contains the Vulkan conventions (depth 0..1, +Y down
    // the screen), so this is the whole transform.
    gl_Position = push.mvp * vec4(in_position, 1.0);
    frag_color = in_color;
}