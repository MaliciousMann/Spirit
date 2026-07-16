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
set(SPIRIT_SOURCES
    src/main.c
    src/engine/engine.c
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
# Target
# ------------------------------------------------------------
add_executable(Spirit ${SPIRIT_SOURCES})

target_include_directories(Spirit PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)

target_link_libraries(Spirit PRIVATE
    Vulkan::Vulkan
)

if(SPIRIT_RENDERER_D3D12 AND WIN32)
    target_link_libraries(Spirit PRIVATE d3d12 dxgi d3dcompiler)
endif()

if(WIN32)
    target_link_libraries(Spirit PRIVATE user32 gdi32)
endif()