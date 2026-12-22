#version 450

// Per-vertex data, supplied from a vertex buffer. The location numbers must
// match the `location` values in the VertexAttribute list that the C code
// passes when creating the pipeline.
layout(location = 0) in vec2 in_position;
layout(location = 1) in vec3 in_color;

layout(location = 0) out vec3 frag_color;

void main() {
    // Vulkan's clip space has +Y pointing DOWN, so negative Y is the top.
    gl_Position = vec4(in_position, 0.0, 1.0);
    frag_color = in_color;
}