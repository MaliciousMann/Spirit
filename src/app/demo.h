#ifndef SPIRIT_DEMO_H
#define SPIRIT_DEMO_H

#include "spirit/engine.h"

/* The demo application: a cube you can orbit around, with debug toggles for
   culling, depth testing, wireframe and spin. Hand the result to engine_run. */
App demo_app(void);

#endif /* SPIRIT_DEMO_H */