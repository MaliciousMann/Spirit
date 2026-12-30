#include "spirit/camera.h"

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

OrbitCamera orbit_camera_make(Vec3 target, float yaw, float pitch, float distance) {
    OrbitCamera camera;
    camera.target = target;
    camera.yaw = yaw;
    camera.pitch = pitch;
    camera.distance = distance;
    /* Run the inputs through the same limits as later changes. */
    orbit_camera_rotate(&camera, 0.0f, 0.0f);
    orbit_camera_zoom(&camera, 0.0f);
    return camera;
}

void orbit_camera_rotate(OrbitCamera* camera, float delta_yaw, float delta_pitch) {
    float max_pitch = deg_to_rad(ORBIT_MAX_PITCH_DEGREES);
    camera->yaw += delta_yaw;
    camera->pitch = clampf(camera->pitch + delta_pitch, -max_pitch, max_pitch);
}

void orbit_camera_drag(OrbitCamera* camera, float dx_pixels, float dy_pixels) {
    /* Moving the cursor right swings the CAMERA left around the object (yaw decreases),
       which makes the object appear to turn right under the cursor. Moving the cursor
       down raises the camera (pitch increases), tipping the object's front downward. */
    orbit_camera_rotate(camera, -dx_pixels * ORBIT_RADIANS_PER_PIXEL, dy_pixels * ORBIT_RADIANS_PER_PIXEL);
}

void orbit_camera_zoom(OrbitCamera* camera, float steps) {
    /* Multiplicative, so each notch feels the same whether you are close or far. */
    camera->distance = clampf(camera->distance * powf(ORBIT_ZOOM_FACTOR, steps),
                              ORBIT_MIN_DISTANCE, ORBIT_MAX_DISTANCE);
}

Vec3 orbit_camera_position(const OrbitCamera* camera) {
    float horizontal = cosf(camera->pitch) * camera->distance; /* distance along the ground plane */
    return vec3_add(camera->target,
                    vec3_make(horizontal * sinf(camera->yaw),
                              sinf(camera->pitch) * camera->distance,
                              horizontal * cosf(camera->yaw)));
}

Mat4 orbit_camera_view(const OrbitCamera* camera) {
    return mat4_look_at(orbit_camera_position(camera), camera->target, vec3_make(0.0f, 1.0f, 0.0f));
}