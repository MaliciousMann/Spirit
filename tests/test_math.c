/* Unit tests for the Spirit math library (include/spirit/vecmath.h, src/math/math.c).

   Run it directly (build/windows/Debug/test_math.exe) or through CTest. It prints
   one line per group and a line for each failing check, and exits with 0 only if
   every check passed.

   The tests double as documentation of the conventions: column-major layout,
   multiplication order, right-handed rotation, and Vulkan's clip space (depth
   0..1, +Y down the screen). If you change a convention, the matching test
   should fail first. */

#include "spirit/vecmath.h"
#include "spirit/camera.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_checks = 0;
static int g_failures = 0;

#define EPS 1e-5f

static void check_near(float actual, float expected, float eps, const char* expr, int line) {
    g_checks++;
    if (!(fabsf(actual - expected) <= eps)) { /* written so NaN fails */
        g_failures++;
        printf("  FAIL line %d: %s\n         got %.7f, expected %.7f\n", line, expr, (double)actual, (double)expected);
    }
}

static void check_true(int condition, const char* expr, int line) {
    g_checks++;
    if (!condition) {
        g_failures++;
        printf("  FAIL line %d: %s\n", line, expr);
    }
}

#define CHECK(cond)              check_true((cond) ? 1 : 0, #cond, __LINE__)
#define CHECK_NEAR(a, b)         check_near((a), (b), EPS, #a " == " #b, __LINE__)
#define CHECK_NEAR_EPS(a, b, e)  check_near((a), (b), (e), #a " == " #b, __LINE__)

#define CHECK_VEC3(v, ex, ey, ez) do { \
    CHECK_NEAR((v).x, (ex)); CHECK_NEAR((v).y, (ey)); CHECK_NEAR((v).z, (ez)); } while (0)
#define CHECK_VEC4(v, ex, ey, ez, ew) do { \
    CHECK_NEAR((v).x, (ex)); CHECK_NEAR((v).y, (ey)); CHECK_NEAR((v).z, (ez)); CHECK_NEAR((v).w, (ew)); } while (0)

static void check_mat4_near(Mat4 a, Mat4 b, int line) {
    for (int i = 0; i < 16; i++) {
        g_checks++;
        if (!(fabsf(a.m[i] - b.m[i]) <= EPS)) {
            g_failures++;
            printf("  FAIL line %d: matrices differ at element %d (column %d, row %d): got %.7f, expected %.7f\n",
                   line, i, i / 4, i % 4, (double)a.m[i], (double)b.m[i]);
        }
    }
}
#define CHECK_MAT4(a, b) check_mat4_near((a), (b), __LINE__)

/* Applies the perspective divide, turning clip coordinates into normalized device coordinates. */
static Vec3 to_ndc(Vec4 clip) {
    return vec3_make(clip.x / clip.w, clip.y / clip.w, clip.z / clip.w);
}

static Vec4 point(float x, float y, float z) { return vec4_make(x, y, z, 1.0f); }

/* ---------- tests ---------- */

static void test_angles(void) {
    CHECK_NEAR(deg_to_rad(180.0f), SPIRIT_PI);
    CHECK_NEAR(deg_to_rad(90.0f), SPIRIT_PI * 0.5f);
    CHECK_NEAR(rad_to_deg(SPIRIT_PI), 180.0f);
    CHECK_NEAR(rad_to_deg(deg_to_rad(37.0f)), 37.0f);
}

static void test_vec2_vec4(void) {
    Vec2 a = vec2_make(3.0f, 4.0f);
    CHECK_NEAR(vec2_length(a), 5.0f);
    CHECK_NEAR(vec2_dot(a, vec2_make(1.0f, 2.0f)), 11.0f);
    Vec2 s = vec2_add(a, vec2_scale(vec2_make(1.0f, 1.0f), 2.0f));
    CHECK_NEAR(s.x, 5.0f);
    CHECK_NEAR(s.y, 6.0f);
    Vec2 d = vec2_sub(a, vec2_make(1.0f, 1.0f));
    CHECK_NEAR(d.x, 2.0f);
    CHECK_NEAR(d.y, 3.0f);

    Vec4 v = vec4_make(1.0f, 2.0f, 3.0f, 4.0f);
    CHECK_NEAR(vec4_dot(v, v), 30.0f);
    CHECK_VEC4(vec4_add(v, v), 2.0f, 4.0f, 6.0f, 8.0f);
    CHECK_VEC4(vec4_sub(v, v), 0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_VEC4(vec4_scale(v, 0.5f), 0.5f, 1.0f, 1.5f, 2.0f);
}

static void test_vec3(void) {
    Vec3 x = vec3_make(1.0f, 0.0f, 0.0f);
    Vec3 y = vec3_make(0.0f, 1.0f, 0.0f);
    Vec3 z = vec3_make(0.0f, 0.0f, 1.0f);

    CHECK_VEC3(vec3_add(x, y), 1.0f, 1.0f, 0.0f);
    CHECK_VEC3(vec3_sub(x, y), 1.0f, -1.0f, 0.0f);
    CHECK_VEC3(vec3_scale(vec3_make(1.0f, 2.0f, 3.0f), 2.0f), 2.0f, 4.0f, 6.0f);

    CHECK_NEAR(vec3_dot(x, y), 0.0f);
    CHECK_NEAR(vec3_dot(vec3_make(1.0f, 2.0f, 3.0f), vec3_make(4.0f, 5.0f, 6.0f)), 32.0f);
    CHECK_NEAR(vec3_length(vec3_make(3.0f, 4.0f, 0.0f)), 5.0f);
    CHECK_NEAR(vec3_length(vec3_make(1.0f, 2.0f, 2.0f)), 3.0f);

    /* Right-handed cross product. */
    CHECK_VEC3(vec3_cross(x, y), 0.0f, 0.0f, 1.0f);
    CHECK_VEC3(vec3_cross(y, z), 1.0f, 0.0f, 0.0f);
    CHECK_VEC3(vec3_cross(z, x), 0.0f, 1.0f, 0.0f);
    CHECK_VEC3(vec3_cross(y, x), 0.0f, 0.0f, -1.0f); /* anti-commutative */

    Vec3 a = vec3_make(1.0f, 2.0f, 3.0f);
    Vec3 b = vec3_make(-2.0f, 0.5f, 4.0f);
    Vec3 c = vec3_cross(a, b);
    CHECK_NEAR(vec3_dot(c, a), 0.0f); /* perpendicular to both inputs */
    CHECK_NEAR(vec3_dot(c, b), 0.0f);

    Vec3 n = vec3_normalize(vec3_make(10.0f, 0.0f, 0.0f));
    CHECK_VEC3(n, 1.0f, 0.0f, 0.0f);
    CHECK_NEAR(vec3_length(vec3_normalize(a)), 1.0f);

    /* Zero vector: stays zero instead of becoming NaN. */
    Vec3 zero = vec3_normalize(vec3_make(0.0f, 0.0f, 0.0f));
    CHECK_VEC3(zero, 0.0f, 0.0f, 0.0f);
}

static void test_mat4_layout(void) {
    /* Column-major layout matters: it is exactly what a GLSL mat4 expects when
       the matrix is memcpy'd into a uniform buffer. */
    Mat4 id = mat4_identity();
    for (int i = 0; i < 16; i++) {
        CHECK_NEAR(id.m[i], (i % 5 == 0) ? 1.0f : 0.0f); /* diagonal is indices 0, 5, 10, 15 */
    }

    Mat4 t = mat4_translate(vec3_make(1.0f, 2.0f, 3.0f));
    CHECK_NEAR(t.m[12], 1.0f); /* translation lives in the 4th COLUMN */
    CHECK_NEAR(t.m[13], 2.0f);
    CHECK_NEAR(t.m[14], 3.0f);
    CHECK_NEAR(t.m[15], 1.0f);
    CHECK_NEAR(t.m[3], 0.0f);  /* and NOT in the 4th row */
    CHECK_NEAR(t.m[7], 0.0f);
    CHECK_NEAR(t.m[11], 0.0f);

    float c = cosf(0.6f), s = sinf(0.6f);
    Mat4 rz = mat4_rotate_z(0.6f);
    CHECK_NEAR(rz.m[0], c);  /* column 0 = where +X goes: (cos, sin, 0) */
    CHECK_NEAR(rz.m[1], s);
    CHECK_NEAR(rz.m[4], -s); /* column 1 = where +Y goes: (-sin, cos, 0) */
    CHECK_NEAR(rz.m[5], c);

    Mat4 sc = mat4_scale(vec3_make(2.0f, 3.0f, 4.0f));
    CHECK_NEAR(sc.m[0], 2.0f);
    CHECK_NEAR(sc.m[5], 3.0f);
    CHECK_NEAR(sc.m[10], 4.0f);
    CHECK_NEAR(sc.m[15], 1.0f);
}

static void test_mat4_transforms(void) {
    Vec4 p = point(1.0f, 2.0f, 3.0f);
    CHECK_VEC4(mat4_mul_vec4(mat4_identity(), p), 1.0f, 2.0f, 3.0f, 1.0f);

    /* Points are moved by translation; directions (w = 0) are not. */
    Mat4 t = mat4_translate(vec3_make(10.0f, 20.0f, 30.0f));
    CHECK_VEC4(mat4_mul_vec4(t, p), 11.0f, 22.0f, 33.0f, 1.0f);
    CHECK_VEC4(mat4_mul_vec4(t, vec4_make(1.0f, 2.0f, 3.0f, 0.0f)), 1.0f, 2.0f, 3.0f, 0.0f);

    Mat4 s = mat4_scale(vec3_make(2.0f, 3.0f, 4.0f));
    CHECK_VEC4(mat4_mul_vec4(s, p), 2.0f, 6.0f, 12.0f, 1.0f);

    /* Right-hand rule rotations by +90 degrees. */
    float quarter = deg_to_rad(90.0f);
    CHECK_VEC4(mat4_mul_vec4(mat4_rotate_z(quarter), point(1.0f, 0.0f, 0.0f)), 0.0f, 1.0f, 0.0f, 1.0f); /* +X -> +Y */
    CHECK_VEC4(mat4_mul_vec4(mat4_rotate_x(quarter), point(0.0f, 1.0f, 0.0f)), 0.0f, 0.0f, 1.0f, 1.0f); /* +Y -> +Z */
    CHECK_VEC4(mat4_mul_vec4(mat4_rotate_y(quarter), point(0.0f, 0.0f, 1.0f)), 1.0f, 0.0f, 0.0f, 1.0f); /* +Z -> +X */

    /* Rotation never changes length, and a rotation undone by its opposite is a no-op. */
    Vec4 r = mat4_mul_vec4(mat4_mul(mat4_rotate_x(0.7f), mat4_rotate_y(1.3f)), point(1.0f, 2.0f, 3.0f));
    CHECK_NEAR(vec3_length(vec3_make(r.x, r.y, r.z)), vec3_length(vec3_make(1.0f, 2.0f, 3.0f)));
    CHECK_MAT4(mat4_mul(mat4_rotate_y(0.9f), mat4_rotate_y(-0.9f)), mat4_identity());
    CHECK_MAT4(mat4_mul(mat4_rotate_x(0.9f), mat4_rotate_x(-0.9f)), mat4_identity());
    CHECK_MAT4(mat4_mul(mat4_rotate_z(0.9f), mat4_rotate_z(-0.9f)), mat4_identity());
}

static void test_mat4_multiplication(void) {
    Mat4 m = mat4_mul(mat4_translate(vec3_make(1.0f, 2.0f, 3.0f)), mat4_rotate_y(0.8f));
    CHECK_MAT4(mat4_mul(mat4_identity(), m), m);
    CHECK_MAT4(mat4_mul(m, mat4_identity()), m);

    /* mat4_mul(a, b) applies b FIRST, then a. */
    Mat4 translate = mat4_translate(vec3_make(1.0f, 0.0f, 0.0f));
    Mat4 scale = mat4_scale(vec3_make(2.0f, 2.0f, 2.0f));
    Vec4 p = point(1.0f, 0.0f, 0.0f);
    CHECK_VEC4(mat4_mul_vec4(mat4_mul(translate, scale), p), 3.0f, 0.0f, 0.0f, 1.0f); /* scale to 2, then move to 3 */
    CHECK_VEC4(mat4_mul_vec4(mat4_mul(scale, translate), p), 4.0f, 0.0f, 0.0f, 1.0f); /* move to 2, then scale to 4 */

    Mat4 rotate = mat4_rotate_z(deg_to_rad(90.0f));
    CHECK_VEC4(mat4_mul_vec4(mat4_mul(rotate, translate), point(0.0f, 0.0f, 0.0f)), 0.0f, 1.0f, 0.0f, 1.0f); /* move to +X, then spin to +Y */

    /* Associativity: (A * B) * C == A * (B * C). */
    Mat4 a = mat4_rotate_x(0.4f);
    Mat4 b = mat4_translate(vec3_make(3.0f, -1.0f, 2.0f));
    Mat4 c = mat4_scale(vec3_make(1.5f, 0.5f, 2.0f));
    CHECK_MAT4(mat4_mul(mat4_mul(a, b), c), mat4_mul(a, mat4_mul(b, c)));
}

static void test_look_at(void) {
    Vec3 up = vec3_make(0.0f, 1.0f, 0.0f);

    /* Camera at +Z looking back at the origin: the default "standing on the Z axis" view. */
    Mat4 v = mat4_look_at(vec3_make(0.0f, 0.0f, 5.0f), vec3_make(0.0f, 0.0f, 0.0f), up);
    CHECK_VEC4(mat4_mul_vec4(v, point(0.0f, 0.0f, 5.0f)), 0.0f, 0.0f, 0.0f, 1.0f);   /* the eye becomes the origin */
    CHECK_VEC4(mat4_mul_vec4(v, point(0.0f, 0.0f, 0.0f)), 0.0f, 0.0f, -5.0f, 1.0f);  /* the target is straight ahead, 5 away (-Z) */
    CHECK_VEC4(mat4_mul_vec4(v, point(1.0f, 0.0f, 0.0f)), 1.0f, 0.0f, -5.0f, 1.0f);  /* world +X is camera-right */
    CHECK_VEC4(mat4_mul_vec4(v, point(0.0f, 1.0f, 0.0f)), 0.0f, 1.0f, -5.0f, 1.0f);  /* world +Y is camera-up */

    /* Camera at +X looking at the origin: it has turned 90 degrees, so what is on
       its right is now world -Z. */
    Mat4 side = mat4_look_at(vec3_make(5.0f, 0.0f, 0.0f), vec3_make(0.0f, 0.0f, 0.0f), up);
    CHECK_VEC4(mat4_mul_vec4(side, point(5.0f, 0.0f, 0.0f)), 0.0f, 0.0f, 0.0f, 1.0f);
    CHECK_VEC4(mat4_mul_vec4(side, point(0.0f, 0.0f, 0.0f)), 0.0f, 0.0f, -5.0f, 1.0f);
    CHECK_VEC4(mat4_mul_vec4(side, point(0.0f, 0.0f, -1.0f)), 1.0f, 0.0f, -5.0f, 1.0f);

    /* A tilted camera: the view must preserve distances (it is a pure rotation + translation). */
    Mat4 tilted = mat4_look_at(vec3_make(3.0f, 4.0f, 5.0f), vec3_make(-1.0f, 0.5f, 0.0f), up);
    Vec4 a = mat4_mul_vec4(tilted, point(1.0f, 2.0f, 3.0f));
    Vec4 b = mat4_mul_vec4(tilted, point(-2.0f, 0.0f, 4.0f));
    float world_dist = vec3_length(vec3_sub(vec3_make(1.0f, 2.0f, 3.0f), vec3_make(-2.0f, 0.0f, 4.0f)));
    float view_dist = vec3_length(vec3_sub(vec3_make(a.x, a.y, a.z), vec3_make(b.x, b.y, b.z)));
    CHECK_NEAR_EPS(view_dist, world_dist, 1e-4f);
}

static void test_ortho(void) {
    /* A box 8 wide, 6 tall, from 1 to 11 units in front of the camera. */
    Mat4 o = mat4_ortho(-4.0f, 4.0f, -3.0f, 3.0f, 1.0f, 11.0f);

    /* Top-left of the near plane -> top-left of the screen. In Vulkan clip space
       the TOP of the screen is y = -1, and the near plane is depth 0. */
    CHECK_VEC4(mat4_mul_vec4(o, point(-4.0f, 3.0f, -1.0f)), -1.0f, -1.0f, 0.0f, 1.0f);
    /* Bottom-right of the far plane -> bottom-right of the screen, depth 1. */
    CHECK_VEC4(mat4_mul_vec4(o, point(4.0f, -3.0f, -11.0f)), 1.0f, 1.0f, 1.0f, 1.0f);
    /* Center of the box, halfway through the depth range. */
    CHECK_VEC4(mat4_mul_vec4(o, point(0.0f, 0.0f, -6.0f)), 0.0f, 0.0f, 0.5f, 1.0f);

    /* Off-center boxes work too: a box from x = 10..20 puts x = 15 in the middle. */
    Mat4 off = mat4_ortho(10.0f, 20.0f, 0.0f, 4.0f, 0.1f, 10.0f);
    Vec4 mid = mat4_mul_vec4(off, point(15.0f, 2.0f, -5.0f));
    CHECK_NEAR(mid.x, 0.0f);
    CHECK_NEAR(mid.y, 0.0f);
}

static void test_perspective(void) {
    float fov = deg_to_rad(60.0f);
    float aspect = 16.0f / 9.0f;
    float near_d = 0.1f;
    float far_d = 100.0f;
    Mat4 p = mat4_perspective(fov, aspect, near_d, far_d);
    float half_tan = tanf(fov * 0.5f);

    /* Vulkan depth range: the near plane is 0 and the far plane is 1. */
    CHECK_NEAR(to_ndc(mat4_mul_vec4(p, point(0.0f, 0.0f, -near_d))).z, 0.0f);
    CHECK_NEAR_EPS(to_ndc(mat4_mul_vec4(p, point(0.0f, 0.0f, -far_d))).z, 1.0f, 1e-4f);

    /* w_clip equals the distance in front of the camera (that is the perspective divide). */
    CHECK_NEAR(mat4_mul_vec4(p, point(0.0f, 0.0f, -7.0f)).w, 7.0f);

    /* At ANY distance, the top edge of the field of view lands at y = -1 (top of the
       screen in Vulkan), the bottom edge at +1, and the right edge (scaled by the
       aspect ratio) at x = +1. */
    float distances[4] = { 0.5f, 2.0f, 10.0f, 50.0f };
    for (int i = 0; i < 4; i++) {
        float d = distances[i];
        CHECK_NEAR(to_ndc(mat4_mul_vec4(p, point(0.0f,  d * half_tan, -d))).y, -1.0f);
        CHECK_NEAR(to_ndc(mat4_mul_vec4(p, point(0.0f, -d * half_tan, -d))).y,  1.0f);
        CHECK_NEAR(to_ndc(mat4_mul_vec4(p, point( aspect * d * half_tan, 0.0f, -d))).x,  1.0f);
        CHECK_NEAR(to_ndc(mat4_mul_vec4(p, point(-aspect * d * half_tan, 0.0f, -d))).x, -1.0f);
    }

    /* A point behind the camera ends up with a negative w, which is how the GPU
       knows to clip it away. */
    CHECK(mat4_mul_vec4(p, point(0.0f, 0.0f, 1.0f)).w < 0.0f);

    /* Depth increases monotonically with distance. */
    float d1 = to_ndc(mat4_mul_vec4(p, point(0.0f, 0.0f, -1.0f))).z;
    float d2 = to_ndc(mat4_mul_vec4(p, point(0.0f, 0.0f, -5.0f))).z;
    float d3 = to_ndc(mat4_mul_vec4(p, point(0.0f, 0.0f, -50.0f))).z;
    CHECK(d1 < d2 && d2 < d3);
}

static void test_full_pipeline(void) {
    /* The whole chain the renderer will use: projection * view * model.
       The camera is on the +Z axis looking at the origin, Y up. */
    Mat4 view = mat4_look_at(vec3_make(0.0f, 0.0f, 5.0f), vec3_make(0.0f, 0.0f, 0.0f), vec3_make(0.0f, 1.0f, 0.0f));
    Mat4 proj = mat4_perspective(deg_to_rad(60.0f), 1.0f, 0.1f, 100.0f);
    Mat4 vp = mat4_mul(proj, view);

    /* The origin is dead center. */
    Vec3 origin = to_ndc(mat4_mul_vec4(vp, point(0.0f, 0.0f, 0.0f)));
    CHECK_NEAR(origin.x, 0.0f);
    CHECK_NEAR(origin.y, 0.0f);
    CHECK(origin.z > 0.0f && origin.z < 1.0f);

    /* THE convention test: a point higher in the world must appear higher on the
       screen. In Vulkan clip space the top of the screen is NEGATIVE y, so a world
       point with +Y must come out with negative NDC y. Right stays right. */
    CHECK(to_ndc(mat4_mul_vec4(vp, point(0.0f,  1.0f, 0.0f))).y < 0.0f);
    CHECK(to_ndc(mat4_mul_vec4(vp, point(0.0f, -1.0f, 0.0f))).y > 0.0f);
    CHECK(to_ndc(mat4_mul_vec4(vp, point( 1.0f, 0.0f, 0.0f))).x > 0.0f);
    CHECK(to_ndc(mat4_mul_vec4(vp, point(-1.0f, 0.0f, 0.0f))).x < 0.0f);

    /* Nearer to the camera means smaller depth. */
    CHECK(to_ndc(mat4_mul_vec4(vp, point(0.0f, 0.0f, 1.0f))).z <
          to_ndc(mat4_mul_vec4(vp, point(0.0f, 0.0f, -1.0f))).z);

    /* A model transform slots in on the right: moving the object up moves it up the screen. */
    Mat4 model = mat4_translate(vec3_make(0.0f, 2.0f, 0.0f));
    Mat4 mvp = mat4_mul(vp, model);
    CHECK(to_ndc(mat4_mul_vec4(mvp, point(0.0f, 0.0f, 0.0f))).y < 0.0f);
}

static void test_orbit_camera(void) {
    Vec3 origin = vec3_make(0.0f, 0.0f, 0.0f);

    /* yaw 0, pitch 0: on the +Z side of the target, which is where the first demo camera sat. */
    OrbitCamera cam = orbit_camera_make(origin, 0.0f, 0.0f, 3.0f);
    CHECK_VEC3(orbit_camera_position(&cam), 0.0f, 0.0f, 3.0f);

    /* yaw swings toward +X; pitch rises toward +Y; distance is always preserved. */
    OrbitCamera side = orbit_camera_make(origin, deg_to_rad(90.0f), 0.0f, 3.0f);
    CHECK_VEC3(orbit_camera_position(&side), 3.0f, 0.0f, 0.0f);
    OrbitCamera high = orbit_camera_make(origin, 0.0f, deg_to_rad(45.0f), 3.0f);
    Vec3 hp = orbit_camera_position(&high);
    CHECK_NEAR(hp.x, 0.0f);
    CHECK_NEAR(hp.y, 3.0f * sinf(deg_to_rad(45.0f)));
    CHECK_NEAR(hp.z, 3.0f * cosf(deg_to_rad(45.0f)));
    OrbitCamera odd = orbit_camera_make(origin, 1.1f, -0.7f, 4.2f);
    CHECK_NEAR(vec3_length(orbit_camera_position(&odd)), 4.2f);

    /* A target that is not the origin: the camera orbits around it. */
    OrbitCamera off = orbit_camera_make(vec3_make(5.0f, 1.0f, -2.0f), 0.0f, 0.0f, 3.0f);
    CHECK_VEC3(orbit_camera_position(&off), 5.0f, 1.0f, 1.0f);

    /* The view matrix puts the camera at the origin and the target straight ahead (-Z). */
    Mat4 view = orbit_camera_view(&odd);
    Vec3 eye = orbit_camera_position(&odd);
    CHECK_VEC4(mat4_mul_vec4(view, vec4_make(eye.x, eye.y, eye.z, 1.0f)), 0.0f, 0.0f, 0.0f, 1.0f);
    CHECK_VEC4(mat4_mul_vec4(view, point(0.0f, 0.0f, 0.0f)), 0.0f, 0.0f, -4.2f, 1.0f);

    /* From +X looking back at the origin, world +Z is on the camera's LEFT. */
    Mat4 side_view = orbit_camera_view(&side);
    CHECK(mat4_mul_vec4(side_view, point(0.0f, 0.0f, 1.0f)).x < 0.0f);
    CHECK(mat4_mul_vec4(side_view, point(0.0f, 0.0f, -1.0f)).x > 0.0f);

    /* Dragging: the scene follows the cursor. Cursor right -> camera swings toward -X
       (yaw decreases); cursor down -> camera rises (pitch increases). */
    OrbitCamera drag = orbit_camera_make(origin, 0.0f, 0.0f, 3.0f);
    orbit_camera_drag(&drag, 100.0f, 0.0f);
    CHECK_NEAR(drag.yaw, -100.0f * ORBIT_RADIANS_PER_PIXEL);
    CHECK(orbit_camera_position(&drag).x < 0.0f);
    orbit_camera_drag(&drag, 0.0f, 100.0f);
    CHECK_NEAR(drag.pitch, 100.0f * ORBIT_RADIANS_PER_PIXEL);
    CHECK(orbit_camera_position(&drag).y > 0.0f);

    /* Pitch stops short of straight up/down, where "up" would be undefined and the
       view would flip. The view matrix must stay finite right at the limit. */
    OrbitCamera limit = orbit_camera_make(origin, 0.3f, 0.0f, 3.0f);
    orbit_camera_drag(&limit, 0.0f, 100000.0f);
    CHECK_NEAR(limit.pitch, deg_to_rad(ORBIT_MAX_PITCH_DEGREES));
    orbit_camera_drag(&limit, 0.0f, -1000000.0f);
    CHECK_NEAR(limit.pitch, -deg_to_rad(ORBIT_MAX_PITCH_DEGREES));
    Mat4 limit_view = orbit_camera_view(&limit);
    int all_finite = 1;
    for (int i = 0; i < 16; i++) all_finite = all_finite && isfinite(limit_view.m[i]);
    CHECK(all_finite);
    CHECK(mat4_mul_vec4(limit_view, point(0.0f, 0.0f, 0.0f)).z < 0.0f); /* the target is still in front */

    /* Zoom: a fixed fraction per notch, and clamped to the allowed range. */
    OrbitCamera zoom = orbit_camera_make(origin, 0.0f, 0.0f, 3.0f);
    orbit_camera_zoom(&zoom, 1.0f);
    CHECK_NEAR(zoom.distance, 3.0f * ORBIT_ZOOM_FACTOR);
    orbit_camera_zoom(&zoom, -1.0f);
    CHECK_NEAR(zoom.distance, 3.0f);
    orbit_camera_zoom(&zoom, 1000.0f);
    CHECK_NEAR(zoom.distance, ORBIT_MIN_DISTANCE);
    orbit_camera_zoom(&zoom, -1000.0f);
    CHECK_NEAR(zoom.distance, ORBIT_MAX_DISTANCE);

    /* Out-of-range inputs to orbit_camera_make go through the same limits. */
    OrbitCamera wild = orbit_camera_make(origin, 0.0f, 5.0f, 9999.0f);
    CHECK_NEAR(wild.pitch, deg_to_rad(ORBIT_MAX_PITCH_DEGREES));
    CHECK_NEAR(wild.distance, ORBIT_MAX_DISTANCE);
}

/* ---------- runner ---------- */

typedef void (*TestFn)(void);

static void run(const char* name, TestFn fn) {
    int failures_before = g_failures;
    int checks_before = g_checks;
    fn();
    int failed = g_failures - failures_before;
    printf("%-24s %s (%d checks%s)\n", name, failed == 0 ? "ok  " : "FAIL",
           g_checks - checks_before, failed == 0 ? "" : ", some failed");
}

int main(void) {
    run("angles",                test_angles);
    run("vec2 / vec4",           test_vec2_vec4);
    run("vec3",                  test_vec3);
    run("mat4 memory layout",    test_mat4_layout);
    run("mat4 transforms",       test_mat4_transforms);
    run("mat4 multiplication",   test_mat4_multiplication);
    run("look_at",               test_look_at);
    run("ortho",                 test_ortho);
    run("perspective",           test_perspective);
    run("full MVP pipeline",     test_full_pipeline);
    run("orbit camera",          test_orbit_camera);

    printf("\n%d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}