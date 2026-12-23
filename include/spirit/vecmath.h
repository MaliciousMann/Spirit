#ifndef SPIRIT_VECMATH_H
#define SPIRIT_VECMATH_H

#include <math.h> /* the C standard header: sqrtf. Named vecmath.h, not math.h, to avoid confusion with it. */

/* ============================================================
   Spirit math library
   ------------------------------------------------------------
   Small, dependency-free vector and matrix math in plain C.

   Split in two on purpose:
     - This header holds the types and the tiny vector operations as
       `static inline` functions. Operations like vec3_add are a few
       instructions, so a real function call would cost more than the
       work itself; inlining removes it.
     - src/math/math.c holds the matrix functions. They are larger,
       run far less often (per object or per camera, not per vertex),
       and are easy to optimize later without touching any caller.

   CONVENTIONS -- every function below follows these:

   * Angles are in RADIANS. Use deg_to_rad() to convert.

   * Matrices are COLUMN-MAJOR: the element at column c, row r is
     m[c * 4 + r]. This is the layout GLSL's mat4 uses, so a Mat4 can
     be copied straight into a uniform buffer with memcpy, no transpose.
     (Translation therefore lives in m[12], m[13], m[14].)

   * Vectors are COLUMN vectors, transformed as  result = M * v.
     mat4_mul(a, b) means "apply b first, then a", so the usual
     model-view-projection chain is written:
         mvp = mat4_mul(projection, mat4_mul(view, model));

   * The world is RIGHT-HANDED with +Y UP. In view space the camera sits
     at the origin looking down -Z, with +X to its right and +Y above it.
     Rotations follow the right-hand rule: a positive angle turns
     counter-clockwise when looking down the axis toward the origin.

   * Projection matrices (mat4_ortho, mat4_perspective) produce VULKAN
     clip space directly: depth runs 0 (near) to 1 (far), and +Y points
     DOWN the screen. The Y flip is built into the projection, so the rest
     of the engine can think in ordinary Y-up terms: an object higher in the
     world appears higher on screen. D3D12 and Metal share the 0..1 depth
     range, so this stays backend-neutral; an OpenGL backend must be set up
     for 0..1 depth (glClipControl) to match.
   ============================================================ */

#define SPIRIT_PI 3.14159265358979323846f

typedef struct { float x, y; }       Vec2;
typedef struct { float x, y, z; }    Vec3;
typedef struct { float x, y, z, w; } Vec4;

/* 4x4 matrix, column-major: element (column c, row r) is m[c * 4 + r]. */
typedef struct { float m[16]; } Mat4;

/* ---------- angles ---------- */

static inline float deg_to_rad(float degrees) { return degrees * (SPIRIT_PI / 180.0f); }
static inline float rad_to_deg(float radians) { return radians * (180.0f / SPIRIT_PI); }

/* ---------- Vec2 ---------- */

static inline Vec2  vec2_make(float x, float y)     { Vec2 v = { x, y }; return v; }
static inline Vec2  vec2_add(Vec2 a, Vec2 b)        { return vec2_make(a.x + b.x, a.y + b.y); }
static inline Vec2  vec2_sub(Vec2 a, Vec2 b)        { return vec2_make(a.x - b.x, a.y - b.y); }
static inline Vec2  vec2_scale(Vec2 v, float s)     { return vec2_make(v.x * s, v.y * s); }
static inline float vec2_dot(Vec2 a, Vec2 b)        { return a.x * b.x + a.y * b.y; }
static inline float vec2_length(Vec2 v)             { return sqrtf(vec2_dot(v, v)); }

/* ---------- Vec3 ---------- */

static inline Vec3  vec3_make(float x, float y, float z) { Vec3 v = { x, y, z }; return v; }
static inline Vec3  vec3_add(Vec3 a, Vec3 b)             { return vec3_make(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline Vec3  vec3_sub(Vec3 a, Vec3 b)             { return vec3_make(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline Vec3  vec3_scale(Vec3 v, float s)          { return vec3_make(v.x * s, v.y * s, v.z * s); }
static inline float vec3_dot(Vec3 a, Vec3 b)             { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline float vec3_length(Vec3 v)                  { return sqrtf(vec3_dot(v, v)); }

/* Right-handed cross product: cross(+X, +Y) = +Z. The result is perpendicular
   to both inputs; cross(a, b) = -cross(b, a). */
static inline Vec3 vec3_cross(Vec3 a, Vec3 b) {
    return vec3_make(a.y * b.z - a.z * b.y,
                     a.z * b.x - a.x * b.z,
                     a.x * b.y - a.y * b.x);
}

/* Returns a vector of length 1 pointing the same way. A zero-length vector has
   no direction, so it is returned unchanged (all zeros) rather than producing
   NaNs that would silently spread through later calculations. */
static inline Vec3 vec3_normalize(Vec3 v) {
    float len = vec3_length(v);
    if (len > 0.0f) {
        return vec3_scale(v, 1.0f / len);
    }
    return v;
}

/* ---------- Vec4 ---------- */

static inline Vec4  vec4_make(float x, float y, float z, float w) { Vec4 v = { x, y, z, w }; return v; }
static inline Vec4  vec4_add(Vec4 a, Vec4 b)    { return vec4_make(a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w); }
static inline Vec4  vec4_sub(Vec4 a, Vec4 b)    { return vec4_make(a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w); }
static inline Vec4  vec4_scale(Vec4 v, float s) { return vec4_make(v.x * s, v.y * s, v.z * s, v.w * s); }
static inline float vec4_dot(Vec4 a, Vec4 b)    { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }

/* ============================================================
   Matrix functions (implemented in src/math/math.c)
   ============================================================ */

Mat4 mat4_identity(void);

/* Returns a * b: applying the result to a vector applies b first, then a. */
Mat4 mat4_mul(Mat4 a, Mat4 b);

/* Returns m * v. Use w = 1 for a point (translation applies) and w = 0 for a
   direction (translation is ignored). */
Vec4 mat4_mul_vec4(Mat4 m, Vec4 v);

Mat4 mat4_translate(Vec3 offset);
Mat4 mat4_scale(Vec3 factors);
Mat4 mat4_rotate_x(float radians);
Mat4 mat4_rotate_y(float radians);
Mat4 mat4_rotate_z(float radians);

/* View matrix for a camera at `eye` looking toward `target`, with `up` giving
   the rough upward direction (usually +Y). `up` must not be parallel to the
   view direction, or there is no well-defined "sideways" and the result is
   degenerate. */
Mat4 mat4_look_at(Vec3 eye, Vec3 target, Vec3 up);

/* Orthographic projection: a box in view space (camera looking down -Z) maps to
   Vulkan clip space. `near` and `far` are positive distances in front of the
   camera. Requires right != left, top != bottom, far != near. */
Mat4 mat4_ortho(float left, float right, float bottom, float top, float near_dist, float far_dist);

/* Perspective projection. `fov_y` is the full vertical field of view in radians,
   `aspect` is width / height. `near_dist` and `far_dist` are positive distances in
   front of the camera. Requires 0 < near_dist < far_dist and aspect > 0. */
Mat4 mat4_perspective(float fov_y, float aspect, float near_dist, float far_dist);

#endif /* SPIRIT_VECMATH_H */