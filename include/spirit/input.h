#ifndef SPIRIT_INPUT_H
#define SPIRIT_INPUT_H

#include "spirit/platform.h"

/* ============================================================
   Input snapshot
   ------------------------------------------------------------
   Everything the player is doing during ONE frame, copied out of the platform
   layer in one go. Game code reads this instead of calling the platform directly,
   which does three things:

     * Consistency: every system sees the same values within a frame, however
       many of them ask.
     * Decoupling: game code depends on this plain struct, not on a window system,
       so it can be unit-tested by filling the struct in by hand.
     * One place to grow: action mapping ("jump" bound to Space or a gamepad
       button), routing input to the focused window, and recording/replaying
       input for tests all belong here.

   The engine refreshes the snapshot at the start of every frame, before update.
   ============================================================ */

typedef struct {
    bool key_down[ENGINE_KEY_COUNT];     /* held right now */
    bool key_pressed[ENGINE_KEY_COUNT];  /* went down since the last frame: true for ONE frame only */
    bool key_released[ENGINE_KEY_COUNT]; /* came up since the last frame: true for ONE frame only */

    bool mouse_down[ENGINE_MOUSE_BUTTON_COUNT];
    int  mouse_x, mouse_y;   /* cursor position in window pixels, +y down */
    int  mouse_dx, mouse_dy; /* cursor movement since the last frame, in pixels */

    float scroll_x, scroll_y; /* wheel notches since the last frame; positive y = away from the user */
} InputState;

/* Overwrites `input` with the platform's current state. The values for one frame
   replace the previous frame's; nothing accumulates. */
void input_update(InputState* input, const PlatformAPI* platform, PlatformWindow* window);

#endif /* SPIRIT_INPUT_H */