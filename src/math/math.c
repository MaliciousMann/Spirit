#include "spirit/vecmath.h"

#include <string.h>

/* All matrices here are column-major: element (column c, row r) is m[c * 4 + r].
   See the conventions block in vecmath.h. */

Mat4 mat4_identity(void) {
    Mat4 r;
    memset(&r, 0, sizeof(r));
    r.m[0] = 1.0f;
    r.m[5] = 1.0f;
    r.m[10] = 1.0f;
    r.m[15] = 1.0f;
    return r;
}

Mat4 mat4_mul(Mat4 a, Mat4 b) {
    Mat4 r;
    /* result(col, row) = sum over k of a(k, row) * b(col, k) */
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            float sum = 0.0f;
            for (int k = 0; k < 4; k++) {
                sum += a.m[k * 4 + row] * b.m[col * 4 + k];
            }
            r.m[col * 4 + row] = sum;
        }
    }
    return r;
}

Vec4 mat4_mul_vec4(Mat4 m, Vec4 v) {
    Vec4 r;
    r.x = m.m[0] * v.x + m.m[4] * v.y + m.m[8]  * v.z + m.m[12] * v.w;
    r.y = m.m[1] * v.x + m.m[5] * v.y + m.m[9]  * v.z + m.m[13] * v.w;
    r.z = m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z + m.m[14] * v.w;
    r.w = m.m[3] * v.x + m.m[7] * v.y + m.m[11] * v.z + m.m[15] * v.w;
    return r;
}

Mat4 mat4_translate(Vec3 offset) {
    Mat4 r = mat4_identity();
    r.m[12] = offset.x;
    r.m[13] = offset.y;
    r.m[14] = offset.z;
    return r;
}

Mat4 mat4_scale(Vec3 factors) {
    Mat4 r = mat4_identity();
    r.m[0] = factors.x;
    r.m[5] = factors.y;
    r.m[10] = factors.z;
    return r;
}

/* Right-hand rule: a positive angle is counter-clockwise looking down the axis
   toward the origin. For example, rotating +X by +90 degrees about Z gives +Y. */

Mat4 mat4_rotate_x(float radians) {
    float c = cosf(radians);
    float s = sinf(radians);
    Mat4 r = mat4_identity();
    r.m[5] = c;   r.m[9]  = -s;
    r.m[6] = s;   r.m[10] = c;
    return r;
}

Mat4 mat4_rotate_y(float radians) {
    float c = cosf(radians);
    float s = sinf(radians);
    Mat4 r = mat4_identity();
    r.m[0] = c;   r.m[8]  = s;
    r.m[2] = -s;  r.m[10] = c;
    return r;
}

Mat4 mat4_rotate_z(float radians) {
    float c = cosf(radians);
    float s = sinf(radians);
    Mat4 r = mat4_identity();
    r.m[0] = c;   r.m[4] = -s;
    r.m[1] = s;   r.m[5] = c;
    return r;
}

Mat4 mat4_look_at(Vec3 eye, Vec3 target, Vec3 up) {
    /* Build the camera's three axes. In view space the camera looks down -Z,
       so the camera's "back" axis is the negated forward direction. */
    Vec3 forward = vec3_normalize(vec3_sub(target, eye));
    Vec3 right   = vec3_normalize(vec3_cross(forward, up));
    Vec3 cam_up  = vec3_cross(right, forward); /* already unit length: right and forward are perpendicular unit vectors */

    /* The view matrix is the inverse of the camera's own transform: its rotation
       part has the camera axes as ROWS, and the translation moves the eye to the
       origin. (Matrix is column-major, so rows are spread across columns.) */
    Mat4 r = mat4_identity();
    r.m[0] = right.x;    r.m[4] = right.y;    r.m[8]  = right.z;
    r.m[1] = cam_up.x;   r.m[5] = cam_up.y;   r.m[9]  = cam_up.z;
    r.m[2] = -forward.x; r.m[6] = -forward.y; r.m[10] = -forward.z;
    r.m[12] = -vec3_dot(right, eye);
    r.m[13] = -vec3_dot(cam_up, eye);
    r.m[14] =  vec3_dot(forward, eye);
    return r;
}

Mat4 mat4_ortho(float left, float right, float bottom, float top, float near_dist, float far_dist) {
    Mat4 r;
    memset(&r, 0, sizeof(r));

    /* x: left..right -> -1..1 */
    r.m[0]  = 2.0f / (right - left);
    r.m[12] = -(right + left) / (right - left);

    /* y: bottom..top -> +1..-1. Reversed on purpose: Vulkan clip space has +Y
       pointing down the screen, so flipping here keeps world +Y pointing up. */
    r.m[5]  = -2.0f / (top - bottom);
    r.m[13] = (top + bottom) / (top - bottom);

    /* z: the camera looks down -Z, so a point at view z = -near_dist maps to depth 0
       and z = -far_dist maps to depth 1 (Vulkan's 0..1 depth range). */
    r.m[10] = -1.0f / (far_dist - near_dist);
    r.m[14] = -near_dist / (far_dist - near_dist);

    r.m[15] = 1.0f;
    return r;
}

Mat4 mat4_perspective(float fov_y, float aspect, float near_dist, float far_dist) {
    float f = 1.0f / tanf(fov_y * 0.5f); /* cotangent of half the vertical field of view */

    Mat4 r;
    memset(&r, 0, sizeof(r));

    r.m[0] = f / aspect; /* x scaled by aspect so a wide window doesn't stretch the image */
    r.m[5] = -f;         /* negative: the Vulkan Y flip, see mat4_ortho */

    /* Depth: after the perspective divide (by w = -z_view), a point at
       z_view = -near_dist lands at depth 0 and z_view = -far_dist at depth 1. */
    r.m[10] = -far_dist / (far_dist - near_dist);
    r.m[14] = -(far_dist * near_dist) / (far_dist - near_dist);

    r.m[11] = -1.0f; /* w_clip = -z_view: the divide that makes distant things smaller */
    return r;
}