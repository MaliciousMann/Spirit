#include "spirit/renderer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define VK_USE_PLATFORM_WIN32_KHR
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <vulkan/vulkan.h>

/* ============================================================
   Internal state
   ------------------------------------------------------------
   Instance is created in init(). Physical/logical device
   selection is deferred until the first create_surface() call,
   since Vulkan needs a real VkSurfaceKHR to correctly query
   present support per queue family. Once selected, the device
   is reused for all subsequent surfaces/windows.
   ============================================================ */

static const PlatformAPI* g_platform = NULL;

static VkInstance               g_instance = VK_NULL_HANDLE;
static VkDebugUtilsMessengerEXT g_debug_messenger = VK_NULL_HANDLE;

static VkPhysicalDevice g_physical_device = VK_NULL_HANDLE;
static VkDevice         g_device = VK_NULL_HANDLE;
static VkQueue          g_graphics_queue = VK_NULL_HANDLE;
static VkQueue          g_present_queue = VK_NULL_HANDLE;
static uint32_t         g_graphics_family = UINT32_MAX;
static uint32_t         g_present_family = UINT32_MAX;
static bool              g_device_ready = false;

struct RendererSurface {
    VkSurfaceKHR    surface;
    PlatformWindow* window;
    /* swapchain, image views, framebuffers, sync objects --
       added in the next step */
};

#ifndef NDEBUG
static const bool g_validation_enabled = true;
#else
static const bool g_validation_enabled = false;
#endif

static const char* g_validation_layers[] = {
    "VK_LAYER_KHRONOS_validation",
};

static const char* g_device_extensions[] = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME,
};

/* ---------- validation / debug messenger ---------- */

static VKAPI_ATTR VkBool32 VKAPI_CALL vk_debug_callback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT* callback_data,
    void* user_data)
{
    (void)type;
    (void)user_data;
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        fprintf(stderr, "[vulkan] %s\n", callback_data->pMessage);
    }
    return VK_FALSE; /* don't abort the call that triggered this */
}

static bool check_validation_layer_support(void) {
    uint32_t layer_count = 0;
    vkEnumerateInstanceLayerProperties(&layer_count, NULL);
    VkLayerProperties* available = (VkLayerProperties*)malloc(sizeof(VkLayerProperties) * layer_count);
    vkEnumerateInstanceLayerProperties(&layer_count, available);

    bool found = false;
    for (uint32_t i = 0; i < layer_count; i++) {
        if (strcmp(available[i].layerName, g_validation_layers[0]) == 0) {
            found = true;
            break;
        }
    }
    free(available);
    return found;
}

static void populate_debug_messenger_create_info(VkDebugUtilsMessengerCreateInfoEXT* info) {
    memset(info, 0, sizeof(*info));
    info->sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    info->messageSeverity =
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    info->messageType =
        VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    info->pfnUserCallback = vk_debug_callback;
}

static bool create_debug_messenger(void) {
    VkDebugUtilsMessengerCreateInfoEXT create_info;
    populate_debug_messenger_create_info(&create_info);

    /* vkCreateDebugUtilsMessengerEXT is an extension function, not
       part of the core loader -- must be looked up manually. */
    PFN_vkCreateDebugUtilsMessengerEXT func =
        (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_instance, "vkCreateDebugUtilsMessengerEXT");

    if (!func) return false;
    return func(g_instance, &create_info, NULL, &g_debug_messenger) == VK_SUCCESS;
}

static void destroy_debug_messenger(void) {
    if (g_debug_messenger == VK_NULL_HANDLE) return;
    PFN_vkDestroyDebugUtilsMessengerEXT func =
        (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_instance, "vkDestroyDebugUtilsMessengerEXT");
    if (func) func(g_instance, g_debug_messenger, NULL);
    g_debug_messenger = VK_NULL_HANDLE;
}

/* ---------- instance ---------- */

static bool create_instance(void) {
    bool use_validation = g_validation_enabled && check_validation_layer_support();
    if (g_validation_enabled && !use_validation) {
        fprintf(stderr, "[vulkan] Validation layers requested but not available -- continuing without them.\n");
    }

    VkApplicationInfo app_info;
    memset(&app_info, 0, sizeof(app_info));
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "Spirit";
    app_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.pEngineName = "Spirit Engine";
    app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.apiVersion = VK_API_VERSION_1_3;

    /* Required instance extensions: generic surface support, plus
       the platform-specific one for actually creating a surface. */
    const char* extensions[8];
    uint32_t extension_count = 0;
    extensions[extension_count++] = VK_KHR_SURFACE_EXTENSION_NAME;
#if defined(_WIN32)
    extensions[extension_count++] = VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
#endif
    if (use_validation) {
        extensions[extension_count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
    }

    VkInstanceCreateInfo create_info;
    memset(&create_info, 0, sizeof(create_info));
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.pApplicationInfo = &app_info;
    create_info.enabledExtensionCount = extension_count;
    create_info.ppEnabledExtensionNames = extensions;

    VkDebugUtilsMessengerCreateInfoEXT debug_create_info;
    if (use_validation) {
        create_info.enabledLayerCount = 1;
        create_info.ppEnabledLayerNames = g_validation_layers;

        /* Chaining this onto pNext lets validation catch errors in
           vkCreateInstance/vkDestroyInstance themselves, which the
           separate debug messenger (created after the instance
           exists) can't observe. */
        populate_debug_messenger_create_info(&debug_create_info);
        create_info.pNext = &debug_create_info;
    } else {
        create_info.enabledLayerCount = 0;
    }

    VkResult result = vkCreateInstance(&create_info, NULL, &g_instance);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateInstance failed (VkResult = %d)\n", result);
        return false;
    }

    if (use_validation) {
        create_debug_messenger();
    }

    return true;
}

/* ---------- physical device selection ---------- */

typedef struct {
    uint32_t graphics_family;
    uint32_t present_family;
    bool     has_graphics;
    bool     has_present;
} QueueFamilyIndices;

static QueueFamilyIndices find_queue_families(VkPhysicalDevice device, VkSurfaceKHR surface) {
    QueueFamilyIndices indices;
    memset(&indices, 0, sizeof(indices));

    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, NULL);
    VkQueueFamilyProperties* families = (VkQueueFamilyProperties*)malloc(sizeof(VkQueueFamilyProperties) * count);
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families);

    for (uint32_t i = 0; i < count; i++) {
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            indices.graphics_family = i;
            indices.has_graphics = true;
        }

        VkBool32 present_support = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &present_support);
        if (present_support) {
            indices.present_family = i;
            indices.has_present = true;
        }

        if (indices.has_graphics && indices.has_present) break;
    }

    free(families);
    return indices;
}

static bool device_supports_required_extensions(VkPhysicalDevice device) {
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(device, NULL, &count, NULL);
    VkExtensionProperties* available = (VkExtensionProperties*)malloc(sizeof(VkExtensionProperties) * count);
    vkEnumerateDeviceExtensionProperties(device, NULL, &count, available);

    bool all_found = true;
    for (size_t req = 0; req < sizeof(g_device_extensions) / sizeof(g_device_extensions[0]); req++) {
        bool found = false;
        for (uint32_t i = 0; i < count; i++) {
            if (strcmp(available[i].extensionName, g_device_extensions[req]) == 0) {
                found = true;
                break;
            }
        }
        if (!found) { all_found = false; break; }
    }

    free(available);
    return all_found;
}

static bool pick_physical_device(VkSurfaceKHR surface) {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(g_instance, &count, NULL);
    if (count == 0) {
        fprintf(stderr, "[vulkan] No GPUs with Vulkan support found.\n");
        return false;
    }

    VkPhysicalDevice* devices = (VkPhysicalDevice*)malloc(sizeof(VkPhysicalDevice) * count);
    vkEnumeratePhysicalDevices(g_instance, &count, devices);

    VkPhysicalDevice fallback = VK_NULL_HANDLE;
    QueueFamilyIndices fallback_indices;
    memset(&fallback_indices, 0, sizeof(fallback_indices));

    for (uint32_t i = 0; i < count; i++) {
        if (!device_supports_required_extensions(devices[i])) continue;

        QueueFamilyIndices indices = find_queue_families(devices[i], surface);
        if (!indices.has_graphics || !indices.has_present) continue;

        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(devices[i], &props);

        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            /* Prefer a discrete GPU immediately. */
            g_physical_device = devices[i];
            g_graphics_family = indices.graphics_family;
            g_present_family = indices.present_family;
            free(devices);
            return true;
        }

        if (fallback == VK_NULL_HANDLE) {
            fallback = devices[i];
            fallback_indices = indices;
        }
    }

    free(devices);

    if (fallback == VK_NULL_HANDLE) {
        fprintf(stderr, "[vulkan] No suitable GPU found (need graphics + present queue support and VK_KHR_swapchain).\n");
        return false;
    }

    g_physical_device = fallback;
    g_graphics_family = fallback_indices.graphics_family;
    g_present_family = fallback_indices.present_family;
    return true;
}

/* ---------- logical device ---------- */

static bool create_logical_device(void) {
    float queue_priority = 1.0f;

    VkDeviceQueueCreateInfo queue_infos[2];
    uint32_t queue_info_count = 0;

    memset(&queue_infos[0], 0, sizeof(VkDeviceQueueCreateInfo));
    queue_infos[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_infos[0].queueFamilyIndex = g_graphics_family;
    queue_infos[0].queueCount = 1;
    queue_infos[0].pQueuePriorities = &queue_priority;
    queue_info_count = 1;

    if (g_present_family != g_graphics_family) {
        memset(&queue_infos[1], 0, sizeof(VkDeviceQueueCreateInfo));
        queue_infos[1].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_infos[1].queueFamilyIndex = g_present_family;
        queue_infos[1].queueCount = 1;
        queue_infos[1].pQueuePriorities = &queue_priority;
        queue_info_count = 2;
    }

    VkPhysicalDeviceFeatures features;
    memset(&features, 0, sizeof(features)); /* no special features required yet */

    VkDeviceCreateInfo device_create_info;
    memset(&device_create_info, 0, sizeof(device_create_info));
    device_create_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_create_info.pQueueCreateInfos = queue_infos;
    device_create_info.queueCreateInfoCount = queue_info_count;
    device_create_info.pEnabledFeatures = &features;
    device_create_info.enabledExtensionCount = sizeof(g_device_extensions) / sizeof(g_device_extensions[0]);
    device_create_info.ppEnabledExtensionNames = g_device_extensions;

    VkResult result = vkCreateDevice(g_physical_device, &device_create_info, NULL, &g_device);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateDevice failed (VkResult = %d)\n", result);
        return false;
    }

    vkGetDeviceQueue(g_device, g_graphics_family, 0, &g_graphics_queue);
    vkGetDeviceQueue(g_device, g_present_family, 0, &g_present_queue);
    return true;
}

/* ---------- RendererAPI: lifecycle ---------- */

static bool vulkan_init(const PlatformAPI* platform) {
    g_platform = platform;
    return create_instance();
    /* Physical/logical device selection happens on first
       create_surface() call -- see comment at top of file. */
}

static void vulkan_shutdown(void) {
    if (g_device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(g_device);
        vkDestroyDevice(g_device, NULL);
        g_device = VK_NULL_HANDLE;
    }
    destroy_debug_messenger();
    if (g_instance != VK_NULL_HANDLE) {
        vkDestroyInstance(g_instance, NULL);
        g_instance = VK_NULL_HANDLE;
    }
    g_device_ready = false;
}

static void vulkan_wait_idle(void) {
    if (g_device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(g_device);
    }
}

/* ---------- RendererAPI: surface ---------- */

static RendererSurface* vulkan_create_surface(PlatformWindow* window) {
    VkSurfaceKHR surface = VK_NULL_HANDLE;

#if defined(_WIN32)
    HWND hwnd = (HWND)g_platform->get_native_window_handle(window);
    HINSTANCE hinstance = (HINSTANCE)g_platform->get_native_instance_handle(window);

    VkWin32SurfaceCreateInfoKHR create_info;
    memset(&create_info, 0, sizeof(create_info));
    create_info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    create_info.hwnd = hwnd;
    create_info.hinstance = hinstance;

    VkResult result = vkCreateWin32SurfaceKHR(g_instance, &create_info, NULL, &surface);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateWin32SurfaceKHR failed (VkResult = %d)\n", result);
        return NULL;
    }
#else
    fprintf(stderr, "[vulkan] Surface creation not yet implemented for this platform.\n");
    return NULL;
#endif

    if (!g_device_ready) {
        if (!pick_physical_device(surface) || !create_logical_device()) {
            vkDestroySurfaceKHR(g_instance, surface, NULL);
            return NULL;
        }
        g_device_ready = true;
    }

    RendererSurface* rs = (RendererSurface*)malloc(sizeof(RendererSurface));
    rs->surface = surface;
    rs->window = window;
    /* TODO next step: swapchain, image views, render pass,
       framebuffers, and sync objects get created here too. */
    return rs;
}

static void vulkan_destroy_surface(RendererSurface* surface) {
    if (!surface) return;
    vkDestroySurfaceKHR(g_instance, surface->surface, NULL);
    free(surface);
}

/* ---------- RendererAPI: not yet implemented ----------
   Filled in over the next several steps: swapchain/resize,
   buffers + device memory allocation, shader modules, graphics
   pipeline, command pool/buffers, sync objects, and the actual
   begin_frame/end_frame + cmd_* recording logic. */

static void vulkan_resize_surface(RendererSurface* surface, int width, int height) {
    (void)surface; (void)width; (void)height;
    fprintf(stderr, "[vulkan] resize_surface: not yet implemented.\n");
}

static RendererBuffer* vulkan_create_buffer(const BufferCreateInfo* info) {
    (void)info;
    fprintf(stderr, "[vulkan] create_buffer: not yet implemented.\n");
    return NULL;
}

static void vulkan_destroy_buffer(RendererBuffer* buffer) { (void)buffer; }
static void vulkan_update_buffer(RendererBuffer* buffer, const void* data, size_t size, size_t offset) {
    (void)buffer; (void)data; (void)size; (void)offset;
}

static RendererShaderModule* vulkan_create_shader_module(const ShaderModuleCreateInfo* info) {
    (void)info;
    fprintf(stderr, "[vulkan] create_shader_module: not yet implemented.\n");
    return NULL;
}
static void vulkan_destroy_shader_module(RendererShaderModule* shader) { (void)shader; }

static RendererPipeline* vulkan_create_pipeline(const PipelineCreateInfo* info) {
    (void)info;
    fprintf(stderr, "[vulkan] create_pipeline: not yet implemented.\n");
    return NULL;
}
static void vulkan_destroy_pipeline(RendererPipeline* pipeline) { (void)pipeline; }

static RendererCommandList* vulkan_begin_frame(RendererSurface* surface) {
    (void)surface;
    return NULL; /* not yet implemented -- caller sees this the same
                    as "swapchain out of date, try again next frame" */
}
static void vulkan_end_frame(RendererSurface* surface, RendererCommandList* cmd) {
    (void)surface; (void)cmd;
}

static void vulkan_cmd_set_viewport(RendererCommandList* cmd, float x, float y, float w, float h) {
    (void)cmd; (void)x; (void)y; (void)w; (void)h;
}
static void vulkan_cmd_bind_pipeline(RendererCommandList* cmd, RendererPipeline* pipeline) {
    (void)cmd; (void)pipeline;
}
static void vulkan_cmd_bind_vertex_buffer(RendererCommandList* cmd, RendererBuffer* buffer) {
    (void)cmd; (void)buffer;
}
static void vulkan_cmd_bind_index_buffer(RendererCommandList* cmd, RendererBuffer* buffer) {
    (void)cmd; (void)buffer;
}
static void vulkan_cmd_draw(RendererCommandList* cmd, uint32_t vertex_count, uint32_t first_vertex) {
    (void)cmd; (void)vertex_count; (void)first_vertex;
}
static void vulkan_cmd_draw_indexed(RendererCommandList* cmd, uint32_t index_count, uint32_t first_index) {
    (void)cmd; (void)index_count; (void)first_index;
}

/* ---------- API table ---------- */

static const RendererAPI g_vulkan_api = {
    .init = vulkan_init,
    .shutdown = vulkan_shutdown,
    .wait_idle = vulkan_wait_idle,

    .create_surface = vulkan_create_surface,
    .destroy_surface = vulkan_destroy_surface,
    .resize_surface = vulkan_resize_surface,

    .create_buffer = vulkan_create_buffer,
    .destroy_buffer = vulkan_destroy_buffer,
    .update_buffer = vulkan_update_buffer,

    .create_shader_module = vulkan_create_shader_module,
    .destroy_shader_module = vulkan_destroy_shader_module,

    .create_pipeline = vulkan_create_pipeline,
    .destroy_pipeline = vulkan_destroy_pipeline,

    .begin_frame = vulkan_begin_frame,
    .end_frame = vulkan_end_frame,

    .cmd_set_viewport = vulkan_cmd_set_viewport,
    .cmd_bind_pipeline = vulkan_cmd_bind_pipeline,
    .cmd_bind_vertex_buffer = vulkan_cmd_bind_vertex_buffer,
    .cmd_bind_index_buffer = vulkan_cmd_bind_index_buffer,
    .cmd_draw = vulkan_cmd_draw,
    .cmd_draw_indexed = vulkan_cmd_draw_indexed,
};

const RendererAPI* renderer_get_api(RendererBackend backend) {
    if (backend == RENDERER_BACKEND_VULKAN) {
        return &g_vulkan_api;
    }
    return NULL;
}