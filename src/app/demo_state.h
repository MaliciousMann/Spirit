#ifndef SPIRIT_DEMO_STATE_H
#define SPIRIT_DEMO_STATE_H

#include <stdbool.h>
#include <stddef.h>

#include "spirit/camera.h"
#include "spirit/input.h"
#include "spirit/vecmath.h"

/* ============================================================
   Demo state
   ------------------------------------------------------------
   Everything the demo decides, with no window and no GPU in sight: the orbit
   camera, the spin, and the debug view toggles. demo_state_update turns one
   frame's input into the next state, which makes the behavior unit-testable by
   filling in an InputState by hand. The rendering side (demo.c) only READS this.
   ============================================================ */

#define DEMO_CULL_MODE_COUNT 3                 /* back, none, front (see demo_state_cull_name) */
#define DEMO_ARROW_ORBIT_RADIANS_PER_SECOND 1.5f
#define DEMO_SPIN_RADIANS_PER_SECOND (40.0f * (SPIRIT_PI / 180.0f))

typedef struct {
    OrbitCamera camera;

    bool  spin;
    float model_angle;        /* accumulates only while spinning, so the cube doesn't jump when toggled */

    int   cull_index;         /* 0 = back, 1 = none, 2 = front */
    bool  depth_on;
    bool  wireframe;
    bool  wireframe_available; /* set once by the renderer side: some GPUs can't draw wireframe */

    bool  title_dirty;         /* the title bar needs rewriting; the renderer side clears this */
    bool  quit_requested;
    const char* notice;        /* a message for the user, shown once by the renderer side, then set back to NULL */
} DemoState;

/* The camera the demo starts with and returns to on R: a little to the side and above,
   so three faces of the cube are visible. */
OrbitCamera demo_default_camera(void);

void demo_state_init(DemoState* state, bool wireframe_available);

/* Advances the state by one frame. `dt` is in seconds. Keys act on the frame they are
   PRESSED (key_pressed); held keys (key_down) are only used for continuous movement. */
void demo_state_update(DemoState* state, const InputState* input, float dt);

/* The model matrix for the cube: its spin. Identity while model_angle is 0. */
Mat4 demo_state_model_matrix(const DemoState* state);

const char* demo_state_cull_name(int cull_index);

/* The window title doubles as a status line, since there is no text rendering yet. */
void demo_state_title(const DemoState* state, char* out, size_t capacity);

#endif /* SPIRIT_DEMO_STATE_H */