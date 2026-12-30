#ifndef SPIRIT_CAMERA_H
#define SPIRIT_CAMERA_H

#include "spirit/vecmath.h"

/* ============================================================
   Orbit camera
   ------------------------------------------------------------
   A camera that circles a target point at a fixed distance, always
   looking at it: the standard "inspect an object" camera. Pure math
   with no input or window code, so it can be driven by a mouse, keys,
   a script, or a test.

   It follows the engine's conventions (see vecmath.h): right-handed,
   Y up. With yaw = 0 and pitch = 0 the camera sits on the +Z side of
   the target, looking toward -Z.
   ============================================================ */

typedef struct {
    Vec3  target;   /* the point being orbited and looked at */
    float yaw;      /* radians around the Y axis: 0 = on the +Z side, +90 degrees = on the +X side */
    float pitch;    /* radians above the horizon: 0 = level, positive = above the target */
    float distance; /* how far the camera is from the target */
} OrbitCamera;

OrbitCamera orbit_camera_make(Vec3 target, float yaw, float pitch, float distance);

/* Rotates the camera by explicit angles. Pitch is limited to just short of straight
   up/down: looking exactly along the Y axis would leave "up" undefined and flip the
   view. */
void orbit_camera_rotate(OrbitCamera* camera, float delta_yaw, float delta_pitch);

/* Drags the scene with the mouse, given the cursor's movement in pixels (+x right,
   +y DOWN, as window coordinates are). The scene follows the cursor, as if you were
   grabbing the object: drag right and the object turns to the right; drag down and
   its front tips downward. (The camera moves the opposite way around the object.) */
void orbit_camera_drag(OrbitCamera* camera, float dx_pixels, float dy_pixels);

/* Moves the camera closer (positive steps) or farther (negative steps), by a fixed
   fraction per step, within a sensible range. One mouse wheel notch is one step. */
void orbit_camera_zoom(OrbitCamera* camera, float steps);

Vec3 orbit_camera_position(const OrbitCamera* camera);

/* The view matrix, ready to use as the "view" in projection * view * model. */
Mat4 orbit_camera_view(const OrbitCamera* camera);

/* Tuning values, exposed so callers and tests agree on them. */
#define ORBIT_RADIANS_PER_PIXEL 0.005f  /* drag sensitivity */
#define ORBIT_ZOOM_FACTOR       0.9f    /* distance multiplier per zoom step */
#define ORBIT_MIN_DISTANCE      0.5f
#define ORBIT_MAX_DISTANCE      50.0f
#define ORBIT_MAX_PITCH_DEGREES 89.0f

#endif /* SPIRIT_CAMERA_H */