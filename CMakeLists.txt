cmake_minimum_required(VERSION 3.25)
project(Spirit LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# ------------------------------------------------------------
# Vulkan SDK (found via the VULKAN_SDK environment variable
# that the SDK installer sets automatically -- not via vcpkg)
# ------------------------------------------------------------
find_package(Vulkan REQUIRED)

# ------------------------------------------------------------
# Source file list
# ------------------------------------------------------------
# The engine (loop, input snapshot) and the demo application. The engine code talks to the
# platform and renderer only through their interface structs, so it has no OS or
# graphics-API dependencies of its own.
set(SPIRIT_SOURCES
    src/main.c
    src/engine/engine.c
    src/engine/input.c
    src/app/demo.c
    src/app/demo_state.c
)

# Platform layer: exactly one implementation compiled in,
# matching the OS you're building on.
if(WIN32)
    list(APPEND SPIRIT_SOURCES src/platform/platform_win32.c)
elseif(APPLE)
    list(APPEND SPIRIT_SOURCES src/platform/platform_macos.c)
elseif(UNIX)
    list(APPEND SPIRIT_SOURCES src/platform/platform_linux.c)
endif()

# Renderer backend(s): start with Vulkan only. Additional backends
# get added behind their own option() flags as they're implemented.
option(SPIRIT_RENDERER_VULKAN "Build the Vulkan renderer backend" ON)
option(SPIRIT_RENDERER_OPENGL "Build the OpenGL renderer backend" OFF)
option(SPIRIT_RENDERER_D3D12  "Build the DirectX 12 renderer backend" OFF)

if(SPIRIT_RENDERER_VULKAN)
    list(APPEND SPIRIT_SOURCES src/renderer/renderer_vulkan.c)
endif()
if(SPIRIT_RENDERER_OPENGL)
    list(APPEND SPIRIT_SOURCES src/renderer/renderer_opengl.c)
endif()
if(SPIRIT_RENDERER_D3D12)
    list(APPEND SPIRIT_SOURCES src/renderer/renderer_d3d12.c)
endif()

# ------------------------------------------------------------
# Math library: vectors, matrices and the orbit camera, built once as a static library that
# the engine and the tests both link against. (The small vector operations
# are inline in include/spirit/vecmath.h; the matrix code lives in math.c.)
# ------------------------------------------------------------
add_library(SpiritMath STATIC
    src/math/math.c
    src/math/camera.c
)
target_include_directories(SpiritMath PUBLIC ${CMAKE_SOURCE_DIR}/include)
if(UNIX)
    # sinf/cosf/tanf/sqrtf live in a separate libm on Linux and macOS.
    # MSVC has them built in, so this is skipped on Windows.
    target_link_libraries(SpiritMath PUBLIC m)
endif()

# ------------------------------------------------------------
# Target
# ------------------------------------------------------------
add_executable(Spirit ${SPIRIT_SOURCES})

target_include_directories(Spirit PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(Spirit PRIVATE
    Vulkan::Vulkan
    SpiritMath
)

# ------------------------------------------------------------
# Shaders: compile GLSL -> SPIR-V with glslc (ships with the Vulkan SDK)
# Every .vert/.frag/.comp in assets/shaders/ is picked up automatically
# (CONFIGURE_DEPENDS re-scans when files are added), and the .spv output
# lands in a "shaders" folder next to the executable, which is where the
# engine's platform->read_file("shaders/...") looks for it.
# ------------------------------------------------------------
if(NOT Vulkan_GLSLC_EXECUTABLE)
    message(FATAL_ERROR "glslc was not found. It ships with the Vulkan SDK; check that the SDK install is complete.")
endif()

file(GLOB SPIRIT_SHADER_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/assets/shaders/*.vert
    ${CMAKE_SOURCE_DIR}/assets/shaders/*.frag
    ${CMAKE_SOURCE_DIR}/assets/shaders/*.comp
)

set(SPIRIT_SHADER_COMMANDS "")
foreach(shader_source ${SPIRIT_SHADER_SOURCES})
    get_filename_component(shader_name ${shader_source} NAME)
    list(APPEND SPIRIT_SHADER_COMMANDS
        COMMAND ${Vulkan_GLSLC_EXECUTABLE} ${shader_source}
                -o $<TARGET_FILE_DIR:Spirit>/shaders/${shader_name}.spv
    )
endforeach()

# A custom target (rather than a POST_BUILD step) re-runs every build, so
# editing a shader and pressing Build always refreshes its .spv, even when
# no C file changed. glslc takes milliseconds on files this small.
add_custom_target(SpiritShaders ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:Spirit>/shaders
    ${SPIRIT_SHADER_COMMANDS}
    SOURCES ${SPIRIT_SHADER_SOURCES}
    COMMENT "Compiling shaders to SPIR-V"
    VERBATIM
)
add_dependencies(Spirit SpiritShaders)

if(SPIRIT_RENDERER_D3D12 AND WIN32)
    target_link_libraries(Spirit PRIVATE d3d12 dxgi d3dcompiler)
endif()

if(WIN32)
    target_link_libraries(Spirit PRIVATE user32 gdi32)
endif()

# ------------------------------------------------------------
# Tests
# test_math.exe is built next to Spirit.exe and can be run directly, or all
# tests can be run through CTest ("CMake: Run Tests" in VS Code).
# ------------------------------------------------------------
option(SPIRIT_BUILD_TESTS "Build the unit tests" ON)
if(SPIRIT_BUILD_TESTS)
    enable_testing()

    add_executable(test_math tests/test_math.c)
    target_link_libraries(test_math PRIVATE SpiritMath)
    add_test(NAME math COMMAND test_math)

    # The input snapshot, against a fake platform layer.
    add_executable(test_input tests/test_input.c src/engine/input.c)
    target_include_directories(test_input PRIVATE ${CMAKE_SOURCE_DIR}/include)
    add_test(NAME input COMMAND test_input)

    # The demo's logic (camera, toggles, spin), with no window or GPU involved.
    add_executable(test_demo tests/test_demo.c src/app/demo_state.c)
    target_include_directories(test_demo PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(test_demo PRIVATE SpiritMath)
    add_test(NAME demo COMMAND test_demo)

    # The engine loop, against fake platform and renderer backends that log every call.
    add_executable(test_engine tests/test_engine.c src/engine/engine.c src/engine/input.c)
    target_include_directories(test_engine PRIVATE ${CMAKE_SOURCE_DIR}/include)
    add_test(NAME engine COMMAND test_engine)
endif()