#include "spirit/engine.h"
#include "spirit/platform.h"
#include "spirit/renderer.h"

#include "app/demo.h"

/* The composition root: the one place that picks which platform layer, which graphics
   backend and which application get wired together. Everything else depends only on
   interfaces. */
int main(void) {
    EngineConfig config = {
        .width = 1280,
        .height = 720,
        .title = "Spirit Engine",
    };
    App app = demo_app();

    return engine_run(platform_get_api(), renderer_get_api(RENDERER_BACKEND_VULKAN), &config, &app);
}