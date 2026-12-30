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

/* One render pass shared by every surface. Pipelines are created
   against it, and Vulkan only requires compatibility (matching
   attachment formats), so all windows must use the same swapchain
   format. Created lazily once the first swapchain format is known. */
static VkRenderPass g_render_pass = VK_NULL_HANDLE;
static VkFormat     g_render_pass_format = VK_FORMAT_UNDEFINED;

/* Whether the device was created with wireframe drawing enabled. It's an optional
   Vulkan feature, off unless requested, and requested only if the GPU has it. */
static bool         g_supports_wireframe = false;

/* Format of every surface's depth buffer, chosen once from what the GPU supports. */
static VkFormat     g_depth_format = VK_FORMAT_UNDEFINED;

/* One command pool, created on the graphics queue family, that every
   surface allocates its per-frame command buffers from. The engine is
   single-threaded for now; multithreaded recording would need one pool
   per thread, since a pool must not be used from two threads at once. */
static VkCommandPool g_command_pool = VK_NULL_HANDLE;

/* How many frames the CPU may record ahead of the GPU. With 2, the CPU
   can be preparing frame N+1 while the GPU still renders frame N. More
   increases throughput slightly but adds input latency. */
#define MAX_FRAMES_IN_FLIGHT 2

/* Present mode policy: true = FIFO (vsync, caps the frame rate to the
   display's refresh). false = prefer MAILBOX/IMMEDIATE (uncapped). This
   becomes a user-facing setting later. */
static const bool g_vsync = true;

/* Background color each frame is cleared to. These are LINEAR values:
   the swapchain is sRGB, so the hardware converts on write, which makes
   this appear as a brighter slate blue than the raw numbers suggest. */
static const float g_clear_color[4] = { 0.02f, 0.03f, 0.06f, 1.0f };

struct RendererCommandList {
    VkCommandBuffer buffer;

    /* Vulkan's push constant call needs the layout of the pipeline the data is
       for, but the portable API doesn't expose layouts. So bind_pipeline records
       them here and cmd_push_constants reads them back. Reset every frame. */
    VkPipelineLayout bound_layout;
    uint32_t         bound_push_constant_size;
};

struct RendererSurface {
    VkSurfaceKHR    surface;
    PlatformWindow* window;

    VkSwapchainKHR swapchain;
    VkFormat       image_format;
    VkExtent2D     extent;

    uint32_t      image_count;
    VkImage*      images;      /* owned by the swapchain, not freed individually */
    VkImageView*  image_views; /* owned by us, must be destroyed individually */

    VkFramebuffer* framebuffers; /* one per swapchain image, wrapping its image view + the depth view */

    /* One depth buffer per surface, shared by every swapchain image: only one
       frame is being rasterized at a time on the graphics queue, and the render
       pass's subpass dependency orders consecutive frames' depth work. It must
       match the swapchain's size, so it is rebuilt whenever the swapchain is. */
    VkImage        depth_image;
    VkDeviceMemory depth_memory;
    VkImageView    depth_view;

    /* --- per-frame-in-flight resources (created once per surface) --- */
    RendererCommandList command_lists[MAX_FRAMES_IN_FLIGHT];
    VkSemaphore         image_available[MAX_FRAMES_IN_FLIGHT]; /* signaled when the presentation engine hands us an image */
    VkFence             in_flight[MAX_FRAMES_IN_FLIGHT];       /* signaled when the GPU finishes that frame's work */

    /* --- per-swapchain-image resources (recreated with the swapchain) ---
       One "render finished" semaphore per swapchain IMAGE rather than per
       frame in flight: the presentation engine may still be waiting on a
       semaphore after a frame's fence signals, so reusing a per-frame one
       can race. An image can only be re-acquired after its previous
       present has consumed the semaphore, so per-image is always safe. */
    VkSemaphore* render_finished;

    uint32_t current_frame;       /* 0..MAX_FRAMES_IN_FLIGHT-1, which in-flight slot we're on */
    uint32_t current_image_index; /* swapchain image acquired for the frame being recorded */
    bool     needs_recreate;      /* swapchain is out of date or suboptimal; begin_frame returns NULL until resized */
};

struct RendererBuffer {
    VkBuffer       buffer;
    VkDeviceMemory memory;
    VkDeviceSize   size;
    BufferUsage    usage; /* what it was created for, so misuse can be reported clearly */
    void*          mapped; /* persistently mapped pointer into the buffer's memory */
};

struct RendererShaderModule {
    VkShaderModule module;
    ShaderStage    stage;
};

struct RendererPipeline {
    VkPipeline       pipeline;
    VkPipelineLayout layout; /* holds the push constant range; descriptor set layouts get added with uniform/texture support */
    uint32_t         push_constant_size;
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

    /* Features are off unless asked for. Ask only for ones the GPU actually has,
       since requesting an unsupported feature makes device creation fail. */
    VkPhysicalDeviceFeatures supported;
    vkGetPhysicalDeviceFeatures(g_physical_device, &supported);

    VkPhysicalDeviceFeatures features;
    memset(&features, 0, sizeof(features));
    features.fillModeNonSolid = supported.fillModeNonSolid; /* wireframe */
    g_supports_wireframe = (supported.fillModeNonSolid == VK_TRUE);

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

/* ---------- swapchain ---------- */

typedef struct {
    VkSurfaceCapabilitiesKHR capabilities;
    VkSurfaceFormatKHR*      formats;
    uint32_t                 format_count;
    VkPresentModeKHR*        present_modes;
    uint32_t                 present_mode_count;
} SwapchainSupportDetails;

static SwapchainSupportDetails query_swapchain_support(VkSurfaceKHR surface) {
    SwapchainSupportDetails details;
    memset(&details, 0, sizeof(details));

    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_physical_device, surface, &details.capabilities);

    vkGetPhysicalDeviceSurfaceFormatsKHR(g_physical_device, surface, &details.format_count, NULL);
    if (details.format_count > 0) {
        details.formats = (VkSurfaceFormatKHR*)malloc(sizeof(VkSurfaceFormatKHR) * details.format_count);
        vkGetPhysicalDeviceSurfaceFormatsKHR(g_physical_device, surface, &details.format_count, details.formats);
    }

    vkGetPhysicalDeviceSurfacePresentModesKHR(g_physical_device, surface, &details.present_mode_count, NULL);
    if (details.present_mode_count > 0) {
        details.present_modes = (VkPresentModeKHR*)malloc(sizeof(VkPresentModeKHR) * details.present_mode_count);
        vkGetPhysicalDeviceSurfacePresentModesKHR(g_physical_device, surface, &details.present_mode_count, details.present_modes);
    }

    return details;
}

static void free_swapchain_support(SwapchainSupportDetails* details) {
    free(details->formats);
    free(details->present_modes);
}

static VkSurfaceFormatKHR choose_surface_format(const SwapchainSupportDetails* details) {
    for (uint32_t i = 0; i < details->format_count; i++) {
        if (details->formats[i].format == VK_FORMAT_B8G8R8A8_SRGB &&
            details->formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            return details->formats[i];
        }
    }
    /* Fall back to whatever the driver listed first rather than
       failing outright -- still correct, just not our preferred
       sRGB format. */
    return details->formats[0];
}

static VkPresentModeKHR choose_present_mode(const SwapchainSupportDetails* details) {
    if (!g_vsync) {
        /* Uncapped: MAILBOX gives low-latency triple buffering without
           tearing; IMMEDIATE tears but has the lowest latency. */
        for (uint32_t i = 0; i < details->present_mode_count; i++) {
            if (details->present_modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) return VK_PRESENT_MODE_MAILBOX_KHR;
        }
        for (uint32_t i = 0; i < details->present_mode_count; i++) {
            if (details->present_modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) return VK_PRESENT_MODE_IMMEDIATE_KHR;
        }
    }
    /* FIFO is the one mode the spec guarantees every implementation has:
       standard vsync. It also paces the render loop for us, since
       presenting blocks until the display is ready for the next image. */
    return VK_PRESENT_MODE_FIFO_KHR;
}

static VkExtent2D choose_extent(const VkSurfaceCapabilitiesKHR* capabilities, int window_width, int window_height) {
    /* If currentExtent isn't the special "surface size follows
       window" sentinel, the surface dictates its own size and we
       must match it exactly. */
    if (capabilities->currentExtent.width != UINT32_MAX) {
        return capabilities->currentExtent;
    }

    VkExtent2D extent;
    extent.width = (uint32_t)window_width;
    extent.height = (uint32_t)window_height;

    if (extent.width < capabilities->minImageExtent.width) extent.width = capabilities->minImageExtent.width;
    if (extent.width > capabilities->maxImageExtent.width) extent.width = capabilities->maxImageExtent.width;
    if (extent.height < capabilities->minImageExtent.height) extent.height = capabilities->minImageExtent.height;
    if (extent.height > capabilities->maxImageExtent.height) extent.height = capabilities->maxImageExtent.height;

    return extent;
}

/* ---------- render pass + framebuffers ---------- */

/* A GPU has several kinds of memory ("memory types"), each with different
   properties: fast GPU-only memory, memory the CPU can write to, and so on.
   A buffer's memory requirements list which types it can live in (a bitmask),
   and we need one of those that also has the properties we want. */
static bool find_memory_type(uint32_t allowed_types_bitmask, VkMemoryPropertyFlags required, uint32_t* out_index) {
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(g_physical_device, &props);

    for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
        bool allowed = (allowed_types_bitmask & (1u << i)) != 0;
        bool has_properties = (props.memoryTypes[i].propertyFlags & required) == required;
        if (allowed && has_properties) {
            *out_index = i;
            return true;
        }
    }
    return false;
}

static bool format_has_stencil(VkFormat format) {
    return format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
           format == VK_FORMAT_D24_UNORM_S8_UINT ||
           format == VK_FORMAT_D16_UNORM_S8_UINT;
}

/* Picks the first depth format, in order of preference, that this GPU can use as a
   depth attachment. 32-bit float depth is best (most precision, no stencil we don't
   need); the others are fallbacks, since support for individual depth formats varies. */
static bool pick_depth_format(void) {
    const VkFormat candidates[] = { VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT };

    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(g_physical_device, candidates[i], &props);
        if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
            g_depth_format = candidates[i];
            return true;
        }
    }
    fprintf(stderr, "[vulkan] No supported depth format found.\n");
    return false;
}

/* Creates the depth image, its memory, and a view, all sized to the swapchain. */
static bool create_depth_resources(RendererSurface* rs) {
    VkImageCreateInfo image_info;
    memset(&image_info, 0, sizeof(image_info));
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.extent.width = rs->extent.width;
    image_info.extent.height = rs->extent.height;
    image_info.extent.depth = 1;
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.format = g_depth_format;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    image_info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkResult result = vkCreateImage(g_device, &image_info, NULL, &rs->depth_image);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateImage (depth) failed (VkResult = %d)\n", result);
        rs->depth_image = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(g_device, rs->depth_image, &requirements);

    /* Depth data is only ever touched by the GPU, so ask for its fastest memory. */
    uint32_t memory_type = 0;
    if (!find_memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory_type) &&
        !find_memory_type(requirements.memoryTypeBits, 0, &memory_type)) {
        fprintf(stderr, "[vulkan] No usable memory type for the depth buffer.\n");
        return false;
    }

    VkMemoryAllocateInfo alloc_info;
    memset(&alloc_info, 0, sizeof(alloc_info));
    alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_info.allocationSize = requirements.size;
    alloc_info.memoryTypeIndex = memory_type;

    result = vkAllocateMemory(g_device, &alloc_info, NULL, &rs->depth_memory);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkAllocateMemory (depth) failed (VkResult = %d)\n", result);
        rs->depth_memory = VK_NULL_HANDLE;
        return false;
    }
    result = vkBindImageMemory(g_device, rs->depth_image, rs->depth_memory, 0);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkBindImageMemory (depth) failed (VkResult = %d)\n", result);
        return false;
    }

    VkImageViewCreateInfo view_info;
    memset(&view_info, 0, sizeof(view_info));
    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view_info.image = rs->depth_image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = g_depth_format;
    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    if (format_has_stencil(g_depth_format)) {
        view_info.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    view_info.subresourceRange.baseMipLevel = 0;
    view_info.subresourceRange.levelCount = 1;
    view_info.subresourceRange.baseArrayLayer = 0;
    view_info.subresourceRange.layerCount = 1;

    result = vkCreateImageView(g_device, &view_info, NULL, &rs->depth_view);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateImageView (depth) failed (VkResult = %d)\n", result);
        rs->depth_view = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

static bool ensure_render_pass(VkFormat format) {
    if (g_render_pass != VK_NULL_HANDLE) {
        if (format != g_render_pass_format) {
            fprintf(stderr, "[vulkan] Warning: this surface's swapchain format (%d) differs from the shared "
                            "render pass format (%d). Pipelines may be incompatible with this surface.\n",
                    (int)format, (int)g_render_pass_format);
        }
        return true;
    }

    VkAttachmentDescription color_attachment;
    memset(&color_attachment, 0, sizeof(color_attachment));
    color_attachment.format = format;
    color_attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    color_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;       /* clear to a color at frame start */
    color_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;     /* keep the result so it can be presented */
    color_attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color_attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color_attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;  /* contents are cleared anyway */
    color_attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR; /* ready for the presentation engine */

    if (!pick_depth_format()) return false;

    /* The depth attachment. Its contents only matter within a frame: cleared to the
       far plane (1.0) at the start, and not kept afterwards, so DONT_CARE on store
       lets the GPU skip writing it back to memory. */
    VkAttachmentDescription depth_attachment;
    memset(&depth_attachment, 0, sizeof(depth_attachment));
    depth_attachment.format = g_depth_format;
    depth_attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    depth_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth_attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depth_attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth_attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depth_attachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference color_ref;
    memset(&color_ref, 0, sizeof(color_ref));
    color_ref.attachment = 0; /* index into the attachment array, not a shader location */
    color_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkAttachmentReference depth_ref;
    memset(&depth_ref, 0, sizeof(depth_ref));
    depth_ref.attachment = 1;
    depth_ref.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass;
    memset(&subpass, 0, sizeof(subpass));
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;
    subpass.pDepthStencilAttachment = &depth_ref;

    /* Orders this pass against whatever ran before it.
       Color: the pass waits until the color-output stage, which is the same stage
       our image-available semaphore waits on, so the swapchain image is ready first.
       Depth: unlike the color images, ONE depth buffer is reused by every frame, so
       this frame's depth clear/test must not start until the previous frame's depth
       writes are finished. Without the depth stages and access masks here, two frames
       in flight could read and write the same depth memory at the same time. */
    VkSubpassDependency dependency;
    memset(&dependency, 0, sizeof(dependency));
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
                              VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                               VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    VkAttachmentDescription attachments[2] = { color_attachment, depth_attachment };

    VkRenderPassCreateInfo create_info;
    memset(&create_info, 0, sizeof(create_info));
    create_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    create_info.attachmentCount = 2;
    create_info.pAttachments = attachments;
    create_info.subpassCount = 1;
    create_info.pSubpasses = &subpass;
    create_info.dependencyCount = 1;
    create_info.pDependencies = &dependency;

    VkResult result = vkCreateRenderPass(g_device, &create_info, NULL, &g_render_pass);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateRenderPass failed (VkResult = %d)\n", result);
        g_render_pass = VK_NULL_HANDLE;
        return false;
    }

    g_render_pass_format = format;
    return true;
}

static bool create_framebuffers(RendererSurface* rs) {
    rs->framebuffers = (VkFramebuffer*)calloc(rs->image_count, sizeof(VkFramebuffer));

    for (uint32_t i = 0; i < rs->image_count; i++) {
        VkFramebufferCreateInfo info;
        memset(&info, 0, sizeof(info));
        info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        VkImageView attachments[2] = { rs->image_views[i], rs->depth_view }; /* same order as the render pass */

        info.renderPass = g_render_pass;
        info.attachmentCount = 2;
        info.pAttachments = attachments;
        info.width = rs->extent.width;
        info.height = rs->extent.height;
        info.layers = 1;

        if (vkCreateFramebuffer(g_device, &info, NULL, &rs->framebuffers[i]) != VK_SUCCESS) {
            fprintf(stderr, "[vulkan] vkCreateFramebuffer failed for swapchain image %u\n", i);
            return false;
        }
    }
    return true;
}

static bool create_swapchain(RendererSurface* rs, int window_width, int window_height) {
    SwapchainSupportDetails support = query_swapchain_support(rs->surface);
    if (support.format_count == 0 || support.present_mode_count == 0) {
        fprintf(stderr, "[vulkan] Surface has no supported formats or present modes.\n");
        free_swapchain_support(&support);
        return false;
    }

    VkSurfaceFormatKHR surface_format = choose_surface_format(&support);
    VkPresentModeKHR   present_mode   = choose_present_mode(&support);
    VkExtent2D         extent         = choose_extent(&support.capabilities, window_width, window_height);

    /* Request one more image than the minimum to avoid stalling on
       the driver while it's still working on the previous image.
       Clamp to maxImageCount, where 0 means "no upper limit". */
    uint32_t image_count = support.capabilities.minImageCount + 1;
    if (support.capabilities.maxImageCount > 0 && image_count > support.capabilities.maxImageCount) {
        image_count = support.capabilities.maxImageCount;
    }

    VkSwapchainCreateInfoKHR create_info;
    memset(&create_info, 0, sizeof(create_info));
    create_info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    create_info.surface = rs->surface;
    create_info.minImageCount = image_count;
    create_info.imageFormat = surface_format.format;
    create_info.imageColorSpace = surface_format.colorSpace;
    create_info.imageExtent = extent;
    create_info.imageArrayLayers = 1;
    create_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

    uint32_t queue_family_indices[2] = { g_graphics_family, g_present_family };
    if (g_graphics_family != g_present_family) {
        /* Graphics and present are different queue families -- images
           must be shared across both without explicit ownership
           transfers. Simpler and correct, at a small perf cost versus
           VK_SHARING_MODE_EXCLUSIVE; fine for now since most hardware
           has graphics and present on the same family anyway. */
        create_info.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        create_info.queueFamilyIndexCount = 2;
        create_info.pQueueFamilyIndices = queue_family_indices;
    } else {
        create_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }

    create_info.preTransform = support.capabilities.currentTransform;
    create_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    create_info.presentMode = present_mode;
    create_info.clipped = VK_TRUE;
    create_info.oldSwapchain = VK_NULL_HANDLE;

    VkResult result = vkCreateSwapchainKHR(g_device, &create_info, NULL, &rs->swapchain);
    free_swapchain_support(&support);

    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateSwapchainKHR failed (VkResult = %d)\n", result);
        return false;
    }

    rs->image_format = surface_format.format;
    rs->extent = extent;

    vkGetSwapchainImagesKHR(g_device, rs->swapchain, &rs->image_count, NULL);
    rs->images = (VkImage*)malloc(sizeof(VkImage) * rs->image_count);
    vkGetSwapchainImagesKHR(g_device, rs->swapchain, &rs->image_count, rs->images);

    rs->image_views = (VkImageView*)calloc(rs->image_count, sizeof(VkImageView));
    for (uint32_t i = 0; i < rs->image_count; i++) {
        VkImageViewCreateInfo view_info;
        memset(&view_info, 0, sizeof(view_info));
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = rs->images[i];
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = rs->image_format;
        view_info.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
        view_info.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
        view_info.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
        view_info.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
        view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        view_info.subresourceRange.baseMipLevel = 0;
        view_info.subresourceRange.levelCount = 1;
        view_info.subresourceRange.baseArrayLayer = 0;
        view_info.subresourceRange.layerCount = 1;

        if (vkCreateImageView(g_device, &view_info, NULL, &rs->image_views[i]) != VK_SUCCESS) {
            fprintf(stderr, "[vulkan] vkCreateImageView failed for swapchain image %u\n", i);
            return false;
        }
    }

    if (!ensure_render_pass(rs->image_format)) return false;
    if (!create_depth_resources(rs)) return false;
    if (!create_framebuffers(rs)) return false;

    rs->render_finished = (VkSemaphore*)calloc(rs->image_count, sizeof(VkSemaphore));
    VkSemaphoreCreateInfo semaphore_info;
    memset(&semaphore_info, 0, sizeof(semaphore_info));
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    for (uint32_t i = 0; i < rs->image_count; i++) {
        if (vkCreateSemaphore(g_device, &semaphore_info, NULL, &rs->render_finished[i]) != VK_SUCCESS) {
            fprintf(stderr, "[vulkan] vkCreateSemaphore failed for swapchain image %u\n", i);
            return false;
        }
    }

    rs->needs_recreate = false;

    printf("[vulkan] Swapchain created: %u images, format=%d, extent=%ux%u, %u framebuffers, depth format=%d\n",
           rs->image_count, (int)rs->image_format, rs->extent.width, rs->extent.height, rs->image_count, (int)g_depth_format);

    return true;
}

static void destroy_swapchain(RendererSurface* rs) {
    if (rs->render_finished) {
        for (uint32_t i = 0; i < rs->image_count; i++) {
            if (rs->render_finished[i] != VK_NULL_HANDLE) {
                vkDestroySemaphore(g_device, rs->render_finished[i], NULL);
            }
        }
        free(rs->render_finished);
        rs->render_finished = NULL;
    }

    /* Order matters: framebuffers reference image views, which
       reference swapchain images, so destroy in reverse of creation. */
    if (rs->framebuffers) {
        for (uint32_t i = 0; i < rs->image_count; i++) {
            if (rs->framebuffers[i] != VK_NULL_HANDLE) {
                vkDestroyFramebuffer(g_device, rs->framebuffers[i], NULL);
            }
        }
        free(rs->framebuffers);
        rs->framebuffers = NULL;
    }

    /* Depth resources go after the framebuffers that reference the view. */
    if (rs->depth_view != VK_NULL_HANDLE) {
        vkDestroyImageView(g_device, rs->depth_view, NULL);
        rs->depth_view = VK_NULL_HANDLE;
    }
    if (rs->depth_image != VK_NULL_HANDLE) {
        vkDestroyImage(g_device, rs->depth_image, NULL);
        rs->depth_image = VK_NULL_HANDLE;
    }
    if (rs->depth_memory != VK_NULL_HANDLE) {
        vkFreeMemory(g_device, rs->depth_memory, NULL);
        rs->depth_memory = VK_NULL_HANDLE;
    }

    if (rs->image_views) {
        for (uint32_t i = 0; i < rs->image_count; i++) {
            vkDestroyImageView(g_device, rs->image_views[i], NULL);
        }
        free(rs->image_views);
        rs->image_views = NULL;
    }
    free(rs->images);
    rs->images = NULL;
    rs->image_count = 0;

    if (rs->swapchain != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(g_device, rs->swapchain, NULL);
        rs->swapchain = VK_NULL_HANDLE;
    }
}

/* ---------- command pool, frame resources, device teardown ---------- */

static bool create_command_pool(void) {
    VkCommandPoolCreateInfo info;
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    /* RESET_COMMAND_BUFFER lets us re-record one command buffer each frame
       (vkResetCommandBuffer) instead of resetting the whole pool. */
    info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    info.queueFamilyIndex = g_graphics_family;

    VkResult result = vkCreateCommandPool(g_device, &info, NULL, &g_command_pool);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateCommandPool failed (VkResult = %d)\n", result);
        g_command_pool = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

/* Destroys everything tied to the logical device, then the device itself.
   Used both for normal shutdown and for backing out of a failed setup. */
static void destroy_device_objects(void) {
    if (g_device == VK_NULL_HANDLE) return;

    vkDeviceWaitIdle(g_device);
    if (g_command_pool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(g_device, g_command_pool, NULL);
        g_command_pool = VK_NULL_HANDLE;
    }
    if (g_render_pass != VK_NULL_HANDLE) {
        vkDestroyRenderPass(g_device, g_render_pass, NULL);
        g_render_pass = VK_NULL_HANDLE;
        g_render_pass_format = VK_FORMAT_UNDEFINED;
    }
    vkDestroyDevice(g_device, NULL);
    g_device = VK_NULL_HANDLE;
    g_supports_wireframe = false;
    g_graphics_queue = VK_NULL_HANDLE;
    g_present_queue = VK_NULL_HANDLE;
}

static bool create_frame_resources(RendererSurface* rs) {
    VkCommandBuffer buffers[MAX_FRAMES_IN_FLIGHT];

    VkCommandBufferAllocateInfo alloc_info;
    memset(&alloc_info, 0, sizeof(alloc_info));
    alloc_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc_info.commandPool = g_command_pool;
    alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; /* submitted directly to a queue */
    alloc_info.commandBufferCount = MAX_FRAMES_IN_FLIGHT;

    VkResult result = vkAllocateCommandBuffers(g_device, &alloc_info, buffers);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkAllocateCommandBuffers failed (VkResult = %d)\n", result);
        return false;
    }
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        rs->command_lists[i].buffer = buffers[i];
    }

    VkSemaphoreCreateInfo semaphore_info;
    memset(&semaphore_info, 0, sizeof(semaphore_info));
    semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    /* Fences start SIGNALED so the very first begin_frame's wait returns
       immediately instead of waiting forever on work that never ran. */
    VkFenceCreateInfo fence_info;
    memset(&fence_info, 0, sizeof(fence_info));
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        if (vkCreateSemaphore(g_device, &semaphore_info, NULL, &rs->image_available[i]) != VK_SUCCESS ||
            vkCreateFence(g_device, &fence_info, NULL, &rs->in_flight[i]) != VK_SUCCESS) {
            fprintf(stderr, "[vulkan] Failed to create sync objects for frame %u\n", i);
            return false;
        }
    }
    return true;
}

/* Safe on a partially built surface: only non-null handles are destroyed. */
static void destroy_frame_resources(RendererSurface* rs) {
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        if (rs->in_flight[i] != VK_NULL_HANDLE) {
            vkDestroyFence(g_device, rs->in_flight[i], NULL);
            rs->in_flight[i] = VK_NULL_HANDLE;
        }
        if (rs->image_available[i] != VK_NULL_HANDLE) {
            vkDestroySemaphore(g_device, rs->image_available[i], NULL);
            rs->image_available[i] = VK_NULL_HANDLE;
        }
    }

    if (rs->command_lists[0].buffer != VK_NULL_HANDLE) {
        VkCommandBuffer buffers[MAX_FRAMES_IN_FLIGHT];
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
            buffers[i] = rs->command_lists[i].buffer;
            rs->command_lists[i].buffer = VK_NULL_HANDLE;
        }
        vkFreeCommandBuffers(g_device, g_command_pool, MAX_FRAMES_IN_FLIGHT, buffers);
    }
}

/* ---------- RendererAPI: lifecycle ---------- */

static bool vulkan_init(const PlatformAPI* platform) {
    g_platform = platform;
    return create_instance();
    /* Physical/logical device selection happens on first
       create_surface() call -- see comment at top of file. */
}

static void vulkan_shutdown(void) {
    destroy_device_objects();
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
        bool ok = pick_physical_device(surface) && create_logical_device() && create_command_pool();
        if (!ok) {
            destroy_device_objects(); /* back out of anything half-created */
            vkDestroySurfaceKHR(g_instance, surface, NULL);
            return NULL;
        }
        g_device_ready = true;
    }

    RendererSurface* rs = (RendererSurface*)malloc(sizeof(RendererSurface));
    memset(rs, 0, sizeof(RendererSurface));
    rs->surface = surface;
    rs->window = window;

    int width, height;
    g_platform->get_framebuffer_size(window, &width, &height);

    if (!create_swapchain(rs, width, height) || !create_frame_resources(rs)) {
        destroy_frame_resources(rs); /* both are safe on partially built state */
        destroy_swapchain(rs);
        vkDestroySurfaceKHR(g_instance, surface, NULL);
        free(rs);
        return NULL;
    }

    printf("[vulkan] Frame resources created: %u frames in flight, %u render-finished semaphores\n",
           (unsigned)MAX_FRAMES_IN_FLIGHT, rs->image_count);

    return rs;
}

static void vulkan_destroy_surface(RendererSurface* surface) {
    if (!surface) return;
    vkDeviceWaitIdle(g_device); /* nothing may still be using what we're about to destroy */
    destroy_frame_resources(surface);
    destroy_swapchain(surface);
    vkDestroySurfaceKHR(g_instance, surface->surface, NULL);
    free(surface);
}

/* ---------- RendererAPI: resize and buffers ----------
   Buffers currently live in host-visible, host-coherent memory: simple, and
   the CPU can write to them at any time. Later, static geometry will move to
   GPU-only memory (faster to read) filled through a staging buffer. */

static void vulkan_resize_surface(RendererSurface* surface, int width, int height) {
    if (!surface) return;

    /* width/height can legitimately be 0 while a window is minimized;
       Vulkan doesn't allow creating a swapchain with a zero extent,
       so just tear down and wait until a real resize/restore comes
       in with nonzero dimensions. */
    if (width == 0 || height == 0) {
        vkDeviceWaitIdle(g_device);
        destroy_swapchain(surface);
        return;
    }

    vkDeviceWaitIdle(g_device); /* ensure nothing is still using the old swapchain's images */
    destroy_swapchain(surface);

    if (!create_swapchain(surface, width, height)) {
        fprintf(stderr, "[vulkan] Failed to recreate swapchain after resize.\n");
        surface->needs_recreate = true; /* begin_frame keeps returning NULL; the caller can retry */
    }
}

static RendererBuffer* vulkan_create_buffer(const BufferCreateInfo* info) {
    if (g_device == VK_NULL_HANDLE) {
        fprintf(stderr, "[vulkan] create_buffer: no device yet -- call create_surface first.\n");
        return NULL;
    }
    if (!info || info->size == 0) {
        fprintf(stderr, "[vulkan] create_buffer: size must be greater than zero.\n");
        return NULL;
    }

    VkBufferUsageFlags usage = 0;
    switch (info->usage) {
        case BUFFER_USAGE_VERTEX: usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT; break;
        case BUFFER_USAGE_INDEX:  usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;  break;
        default:
            fprintf(stderr, "[vulkan] create_buffer: unknown buffer usage.\n");
            return NULL;
    }

    /* Step 1: the VkBuffer object itself. It's only a handle describing size and
       usage; it has no memory behind it yet. */
    VkBufferCreateInfo buffer_info;
    memset(&buffer_info, 0, sizeof(buffer_info));
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = (VkDeviceSize)info->size;
    buffer_info.usage = usage;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE; /* only the graphics queue touches it */

    VkBuffer vk_buffer = VK_NULL_HANDLE;
    VkResult result = vkCreateBuffer(g_device, &buffer_info, NULL, &vk_buffer);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateBuffer failed (VkResult = %d)\n", result);
        return NULL;
    }

    /* Step 2: ask what memory this buffer needs (size, alignment, allowed types)
       and allocate it. HOST_VISIBLE lets the CPU write to it directly; HOST_COHERENT
       means those writes become visible to the GPU without a manual flush. The spec
       guarantees at least one memory type with both properties exists. */
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(g_device, vk_buffer, &requirements);

    uint32_t memory_type = 0;
    if (!find_memory_type(requirements.memoryTypeBits,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &memory_type)) {
        fprintf(stderr, "[vulkan] create_buffer: no host-visible, host-coherent memory type available.\n");
        vkDestroyBuffer(g_device, vk_buffer, NULL);
        return NULL;
    }

    VkMemoryAllocateInfo alloc_info;
    memset(&alloc_info, 0, sizeof(alloc_info));
    alloc_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    alloc_info.allocationSize = requirements.size; /* may be larger than the requested size (alignment) */
    alloc_info.memoryTypeIndex = memory_type;

    VkDeviceMemory memory = VK_NULL_HANDLE;
    result = vkAllocateMemory(g_device, &alloc_info, NULL, &memory);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkAllocateMemory failed (VkResult = %d)\n", result);
        vkDestroyBuffer(g_device, vk_buffer, NULL);
        return NULL;
    }

    /* Step 3: attach the memory to the buffer, then map it so the CPU gets a pointer. */
    result = vkBindBufferMemory(g_device, vk_buffer, memory, 0);
    void* mapped = NULL;
    if (result == VK_SUCCESS) {
        result = vkMapMemory(g_device, memory, 0, VK_WHOLE_SIZE, 0, &mapped);
    }
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] binding or mapping buffer memory failed (VkResult = %d)\n", result);
        vkFreeMemory(g_device, memory, NULL);
        vkDestroyBuffer(g_device, vk_buffer, NULL);
        return NULL;
    }

    RendererBuffer* buffer = (RendererBuffer*)malloc(sizeof(RendererBuffer));
    buffer->buffer = vk_buffer;
    buffer->memory = memory;
    buffer->size = (VkDeviceSize)info->size;
    buffer->usage = info->usage;
    buffer->mapped = mapped;

    if (info->initial_data) {
        memcpy(buffer->mapped, info->initial_data, info->size);
    }
    return buffer;
}

static void vulkan_destroy_buffer(RendererBuffer* buffer) {
    if (!buffer) return;
    /* The caller must make sure the GPU is no longer using this buffer (wait_idle,
       or know the frames using it have completed) -- see renderer.h. */
    vkUnmapMemory(g_device, buffer->memory);
    vkDestroyBuffer(g_device, buffer->buffer, NULL);
    vkFreeMemory(g_device, buffer->memory, NULL);
    free(buffer);
}

static void vulkan_update_buffer(RendererBuffer* buffer, const void* data, size_t size, size_t offset) {
    if (!buffer || !data || size == 0) return;
    /* Written to avoid overflow: compare against the remaining space rather
       than computing offset + size. */
    if ((VkDeviceSize)offset > buffer->size || (VkDeviceSize)size > buffer->size - (VkDeviceSize)offset) {
        fprintf(stderr, "[vulkan] update_buffer: range (offset %zu, size %zu) exceeds buffer size %llu -- ignored.\n",
                offset, size, (unsigned long long)buffer->size);
        return;
    }
    memcpy((unsigned char*)buffer->mapped + offset, data, size);
}

/* ---------- RendererAPI: shader modules ---------- */

static RendererShaderModule* vulkan_create_shader_module(const ShaderModuleCreateInfo* info) {
    if (g_device == VK_NULL_HANDLE) {
        fprintf(stderr, "[vulkan] create_shader_module: no device yet -- call create_surface first.\n");
        return NULL;
    }
    /* SPIR-V is a stream of 32-bit words, so a valid size is always a multiple of 4. */
    if (!info || !info->spirv_code || info->spirv_size == 0 || (info->spirv_size % 4) != 0) {
        fprintf(stderr, "[vulkan] create_shader_module: invalid SPIR-V data.\n");
        return NULL;
    }

    VkShaderModuleCreateInfo create_info;
    memset(&create_info, 0, sizeof(create_info));
    create_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    create_info.codeSize = info->spirv_size;
    create_info.pCode = info->spirv_code;

    VkShaderModule module = VK_NULL_HANDLE;
    VkResult result = vkCreateShaderModule(g_device, &create_info, NULL, &module);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateShaderModule failed (VkResult = %d)\n", result);
        return NULL;
    }

    RendererShaderModule* shader = (RendererShaderModule*)malloc(sizeof(RendererShaderModule));
    shader->module = module;
    shader->stage = info->stage;
    return shader;
}

static void vulkan_destroy_shader_module(RendererShaderModule* shader) {
    if (!shader) return;
    vkDestroyShaderModule(g_device, shader->module, NULL);
    free(shader);
}

/* ---------- RendererAPI: pipeline ---------- */

static VkFormat vertex_format_to_vk(VertexFormat format) {
    switch (format) {
        case VERTEX_FORMAT_FLOAT1: return VK_FORMAT_R32_SFLOAT;
        case VERTEX_FORMAT_FLOAT2: return VK_FORMAT_R32G32_SFLOAT;
        case VERTEX_FORMAT_FLOAT3: return VK_FORMAT_R32G32B32_SFLOAT;
        case VERTEX_FORMAT_FLOAT4: return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
    return VK_FORMAT_UNDEFINED;
}

static RendererPipeline* vulkan_create_pipeline(const PipelineCreateInfo* info) {
    if (g_render_pass == VK_NULL_HANDLE) {
        /* The shared render pass is created when the first swapchain is. */
        fprintf(stderr, "[vulkan] create_pipeline: no render pass yet -- call create_surface first.\n");
        return NULL;
    }
    if (!info || !info->vertex_shader || !info->fragment_shader) {
        fprintf(stderr, "[vulkan] create_pipeline: both a vertex and a fragment shader are required.\n");
        return NULL;
    }
    if (info->push_constant_size > RENDERER_MAX_PUSH_CONSTANT_SIZE || (info->push_constant_size % 4) != 0) {
        fprintf(stderr, "[vulkan] create_pipeline: push_constant_size %u is invalid (must be a multiple of 4, at most %d).\n",
                (unsigned)info->push_constant_size, RENDERER_MAX_PUSH_CONSTANT_SIZE);
        return NULL;
    }

    /* --- shader stages --- */
    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = info->vertex_shader->module;
    stages[0].pName = "main";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = info->fragment_shader->module;
    stages[1].pName = "main";

    /* --- vertex input: translated from the backend-neutral VertexLayout --- */
    const VertexLayout* layout = &info->vertex_layout;
    VkVertexInputBindingDescription binding;
    memset(&binding, 0, sizeof(binding));
    VkVertexInputAttributeDescription* attributes = NULL;

    VkPipelineVertexInputStateCreateInfo vertex_input;
    memset(&vertex_input, 0, sizeof(vertex_input));
    vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    if (layout->attribute_count > 0) {
        binding.binding = 0;
        binding.stride = layout->stride;
        binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

        attributes = (VkVertexInputAttributeDescription*)malloc(
            sizeof(VkVertexInputAttributeDescription) * layout->attribute_count);
        for (uint32_t i = 0; i < layout->attribute_count; i++) {
            attributes[i].location = layout->attributes[i].location;
            attributes[i].binding = 0;
            attributes[i].format = vertex_format_to_vk(layout->attributes[i].format);
            attributes[i].offset = layout->attributes[i].offset;
        }
        vertex_input.vertexBindingDescriptionCount = 1;
        vertex_input.pVertexBindingDescriptions = &binding;
        vertex_input.vertexAttributeDescriptionCount = layout->attribute_count;
        vertex_input.pVertexAttributeDescriptions = attributes;
    }
    /* With attribute_count == 0 (like the hardcoded triangle shader), the
       vertex input state stays empty: no bindings, no attributes. */

    VkPipelineInputAssemblyStateCreateInfo input_assembly;
    memset(&input_assembly, 0, sizeof(input_assembly));
    input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    input_assembly.primitiveRestartEnable = VK_FALSE;

    /* Viewport and scissor are dynamic: only their counts are fixed here,
       and the real rectangles are set while recording commands. That means
       a window resize never forces the pipeline to be rebuilt. */
    VkPipelineViewportStateCreateInfo viewport_state;
    memset(&viewport_state, 0, sizeof(viewport_state));
    viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport_state.viewportCount = 1;
    viewport_state.scissorCount = 1;

    VkDynamicState dynamic_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamic_state;
    memset(&dynamic_state, 0, sizeof(dynamic_state));
    dynamic_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic_state.dynamicStateCount = 2;
    dynamic_state.pDynamicStates = dynamic_states;

    VkPipelineRasterizationStateCreateInfo rasterizer;
    memset(&rasterizer, 0, sizeof(rasterizer));
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.polygonMode = VK_POLYGON_MODE_FILL;
    if (info->fill_mode == FILL_MODE_WIREFRAME) {
        if (!g_supports_wireframe) {
            fprintf(stderr, "[vulkan] create_pipeline: this GPU does not support wireframe drawing.\n");
            free(attributes);
            return NULL;
        }
        rasterizer.polygonMode = VK_POLYGON_MODE_LINE;
    }
    rasterizer.lineWidth = 1.0f;
    switch (info->cull_mode) {
        case CULL_MODE_BACK:  rasterizer.cullMode = VK_CULL_MODE_BACK_BIT;  break;
        case CULL_MODE_FRONT: rasterizer.cullMode = VK_CULL_MODE_FRONT_BIT; break;
        case CULL_MODE_NONE:
        default:              rasterizer.cullMode = VK_CULL_MODE_NONE;      break;
    }
    /* Vulkan judges "counter-clockwise" in framebuffer space, where Y points down, and
       counts it as it APPEARS on screen. Our projection flips Y so the image is upright,
       so a face that is counter-clockwise as seen from the camera is counter-clockwise
       on screen: the usual convention, with no special cases in mesh data. */
    rasterizer.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;

    VkPipelineDepthStencilStateCreateInfo depth_stencil;
    memset(&depth_stencil, 0, sizeof(depth_stencil));
    depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth_stencil.depthTestEnable = (info->depth_mode != DEPTH_MODE_DISABLED) ? VK_TRUE : VK_FALSE;
    depth_stencil.depthWriteEnable = (info->depth_mode == DEPTH_MODE_READ_WRITE) ? VK_TRUE : VK_FALSE;
    depth_stencil.depthCompareOp = VK_COMPARE_OP_LESS; /* depth runs 0 (near) to 1 (far): nearer wins */

    VkPipelineMultisampleStateCreateInfo multisample;
    memset(&multisample, 0, sizeof(multisample));
    multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState blend_attachment;
    memset(&blend_attachment, 0, sizeof(blend_attachment));
    blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                      VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    blend_attachment.blendEnable = VK_FALSE;

    VkPipelineColorBlendStateCreateInfo color_blend;
    memset(&color_blend, 0, sizeof(color_blend));
    color_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    color_blend.attachmentCount = 1;
    color_blend.pAttachments = &blend_attachment;

    /* Pipeline layout describes the resources (descriptor sets, push constants)
       shaders can access. Descriptor sets aren't used yet; push constants are one
       range starting at byte 0, visible to both shader stages so either can read it. */
    VkPushConstantRange push_range;
    memset(&push_range, 0, sizeof(push_range));
    push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    push_range.offset = 0;
    push_range.size = info->push_constant_size;

    VkPipelineLayoutCreateInfo layout_info;
    memset(&layout_info, 0, sizeof(layout_info));
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    if (info->push_constant_size > 0) {
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges = &push_range;
    }

    VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
    VkResult result = vkCreatePipelineLayout(g_device, &layout_info, NULL, &pipeline_layout);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreatePipelineLayout failed (VkResult = %d)\n", result);
        free(attributes);
        return NULL;
    }

    VkGraphicsPipelineCreateInfo pipeline_info;
    memset(&pipeline_info, 0, sizeof(pipeline_info));
    pipeline_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipeline_info.stageCount = 2;
    pipeline_info.pStages = stages;
    pipeline_info.pVertexInputState = &vertex_input;
    pipeline_info.pInputAssemblyState = &input_assembly;
    pipeline_info.pViewportState = &viewport_state;
    pipeline_info.pRasterizationState = &rasterizer;
    pipeline_info.pMultisampleState = &multisample;
    pipeline_info.pDepthStencilState = &depth_stencil; /* required, since the render pass has a depth attachment */
    pipeline_info.pColorBlendState = &color_blend;
    pipeline_info.pDynamicState = &dynamic_state;
    pipeline_info.layout = pipeline_layout;
    pipeline_info.renderPass = g_render_pass;
    pipeline_info.subpass = 0;

    VkPipeline vk_pipeline = VK_NULL_HANDLE;
    result = vkCreateGraphicsPipelines(g_device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &vk_pipeline);
    free(attributes); /* Vulkan copied what it needed during creation */

    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkCreateGraphicsPipelines failed (VkResult = %d)\n", result);
        vkDestroyPipelineLayout(g_device, pipeline_layout, NULL);
        return NULL;
    }

    RendererPipeline* pipeline = (RendererPipeline*)malloc(sizeof(RendererPipeline));
    pipeline->pipeline = vk_pipeline;
    pipeline->layout = pipeline_layout;
    pipeline->push_constant_size = info->push_constant_size;
    return pipeline;
}

static void vulkan_destroy_pipeline(RendererPipeline* pipeline) {
    if (!pipeline) return;
    vkDestroyPipeline(g_device, pipeline->pipeline, NULL);
    vkDestroyPipelineLayout(g_device, pipeline->layout, NULL);
    free(pipeline);
}

/* ---------- RendererAPI: frame lifecycle ----------
   One frame, in order:
     begin_frame : wait until this frame slot's previous work is done (fence),
                   acquire a swapchain image, start recording, begin the render pass
     cmd_*       : the caller records draw commands
     end_frame   : end the render pass, submit to the GPU, present the image

   GPU-side ordering uses semaphores:
     image_available[frame]   acquire  --signals-->  submit waits (color-output stage)
     render_finished[image]   submit   --signals-->  present waits
   CPU/GPU pacing uses the fence in_flight[frame], signaled when the submit completes. */

static RendererCommandList* vulkan_begin_frame(RendererSurface* rs) {
    /* NULL means "nothing to draw into right now": the window is minimized
       (no swapchain), or the swapchain is out of date / suboptimal. The caller
       should call resize_surface with the current size and try again. */
    if (!rs || rs->swapchain == VK_NULL_HANDLE || rs->needs_recreate) return NULL;

    uint32_t frame = rs->current_frame;

    /* Don't touch this slot's command buffer until the GPU has finished the
       frame that last used it. */
    vkWaitForFences(g_device, 1, &rs->in_flight[frame], VK_TRUE, UINT64_MAX);

    uint32_t image_index = 0;
    VkResult result = vkAcquireNextImageKHR(g_device, rs->swapchain, UINT64_MAX,
                                            rs->image_available[frame], VK_NULL_HANDLE, &image_index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        rs->needs_recreate = true; /* e.g. the window was resized; nothing was acquired */
        return NULL;
    }
    if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
        fprintf(stderr, "[vulkan] vkAcquireNextImageKHR failed (VkResult = %d)\n", result);
        return NULL;
    }
    /* SUBOPTIMAL still returned an image, so we render this frame normally and
       just flag the swapchain to be rebuilt before the next one. */
    if (result == VK_SUBOPTIMAL_KHR) rs->needs_recreate = true;

    rs->current_image_index = image_index;

    RendererCommandList* list = &rs->command_lists[frame];
    vkResetCommandBuffer(list->buffer, 0);
    list->bound_layout = VK_NULL_HANDLE; /* nothing is bound in a freshly reset command buffer */
    list->bound_push_constant_size = 0;

    VkCommandBufferBeginInfo begin_info;
    memset(&begin_info, 0, sizeof(begin_info));
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    if (vkBeginCommandBuffer(list->buffer, &begin_info) != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkBeginCommandBuffer failed\n");
        return NULL;
    }

    /* One clear value per attachment, in attachment order: color, then depth. */
    VkClearValue clears[2];
    memset(clears, 0, sizeof(clears));
    for (int i = 0; i < 4; i++) clears[0].color.float32[i] = g_clear_color[i];
    clears[1].depthStencil.depth = 1.0f; /* the far plane: everything drawn is nearer than this */
    clears[1].depthStencil.stencil = 0;

    VkRenderPassBeginInfo pass_info;
    memset(&pass_info, 0, sizeof(pass_info));
    pass_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass_info.renderPass = g_render_pass;
    pass_info.framebuffer = rs->framebuffers[image_index];
    pass_info.renderArea.offset.x = 0;
    pass_info.renderArea.offset.y = 0;
    pass_info.renderArea.extent = rs->extent;
    pass_info.clearValueCount = 2;
    pass_info.pClearValues = clears;
    vkCmdBeginRenderPass(list->buffer, &pass_info, VK_SUBPASS_CONTENTS_INLINE);

    /* Viewport and scissor are dynamic pipeline state, so they must be set
       before any draw. Default them to the whole surface so callers only need
       cmd_set_viewport when they want to render to a sub-rectangle. */
    VkViewport viewport;
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = (float)rs->extent.width;
    viewport.height = (float)rs->extent.height;
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(list->buffer, 0, 1, &viewport);

    VkRect2D scissor;
    scissor.offset.x = 0;
    scissor.offset.y = 0;
    scissor.extent = rs->extent;
    vkCmdSetScissor(list->buffer, 0, 1, &scissor);

    return list;
}

static void vulkan_end_frame(RendererSurface* rs, RendererCommandList* cmd) {
    if (!rs || !cmd) return;

    uint32_t frame = rs->current_frame;
    uint32_t image_index = rs->current_image_index;

    vkCmdEndRenderPass(cmd->buffer);
    if (vkEndCommandBuffer(cmd->buffer) != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkEndCommandBuffer failed\n");
        return;
    }

    /* The fence is reset only now, immediately before the submit that will
       signal it again. Resetting it earlier risks a later wait that never
       returns if the frame bails out before submitting. */
    vkResetFences(g_device, 1, &rs->in_flight[frame]);

    /* Wait at the color-output stage, not earlier: vertex work can start
       before the image is actually available. */
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkSubmitInfo submit_info;
    memset(&submit_info, 0, sizeof(submit_info));
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.waitSemaphoreCount = 1;
    submit_info.pWaitSemaphores = &rs->image_available[frame];
    submit_info.pWaitDstStageMask = &wait_stage;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &cmd->buffer;
    submit_info.signalSemaphoreCount = 1;
    submit_info.pSignalSemaphores = &rs->render_finished[image_index];

    VkResult result = vkQueueSubmit(g_graphics_queue, 1, &submit_info, rs->in_flight[frame]);
    if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkQueueSubmit failed (VkResult = %d)\n", result);
        return;
    }

    VkPresentInfoKHR present_info;
    memset(&present_info, 0, sizeof(present_info));
    present_info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores = &rs->render_finished[image_index];
    present_info.swapchainCount = 1;
    present_info.pSwapchains = &rs->swapchain;
    present_info.pImageIndices = &image_index;

    result = vkQueuePresentKHR(g_present_queue, &present_info);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        rs->needs_recreate = true; /* picked up by the next begin_frame */
    } else if (result != VK_SUCCESS) {
        fprintf(stderr, "[vulkan] vkQueuePresentKHR failed (VkResult = %d)\n", result);
    }

    rs->current_frame = (frame + 1) % MAX_FRAMES_IN_FLIGHT;
}

/* ---------- RendererAPI: command recording ---------- */

static void vulkan_cmd_set_viewport(RendererCommandList* cmd, float x, float y, float w, float h) {
    if (!cmd) return;

    VkViewport viewport;
    viewport.x = x;
    viewport.y = y;
    viewport.width = w;
    viewport.height = h;
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd->buffer, 0, 1, &viewport);

    /* The scissor must also be set (both are dynamic). Matching it to the
       viewport means "render to this rectangle" behaves as expected.
       Scissor offsets can't be negative, so clamp. */
    VkRect2D scissor;
    scissor.offset.x = (x > 0.0f) ? (int32_t)x : 0;
    scissor.offset.y = (y > 0.0f) ? (int32_t)y : 0;
    scissor.extent.width = (w > 0.0f) ? (uint32_t)w : 0;
    scissor.extent.height = (h > 0.0f) ? (uint32_t)h : 0;
    vkCmdSetScissor(cmd->buffer, 0, 1, &scissor);
}

static void vulkan_cmd_bind_pipeline(RendererCommandList* cmd, RendererPipeline* pipeline) {
    if (!cmd || !pipeline) return;
    vkCmdBindPipeline(cmd->buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline);
    cmd->bound_layout = pipeline->layout;
    cmd->bound_push_constant_size = pipeline->push_constant_size;
}

static void vulkan_cmd_push_constants(RendererCommandList* cmd, uint32_t offset, uint32_t size, const void* data) {
    if (!cmd || !data || size == 0) return;
    if (cmd->bound_layout == VK_NULL_HANDLE) {
        fprintf(stderr, "[vulkan] push_constants: no pipeline is bound yet -- bind one first. Ignored.\n");
        return;
    }
    if ((offset % 4) != 0 || (size % 4) != 0) {
        fprintf(stderr, "[vulkan] push_constants: offset (%u) and size (%u) must be multiples of 4. Ignored.\n",
                (unsigned)offset, (unsigned)size);
        return;
    }
    /* Written as a subtraction so a huge offset can't overflow the comparison. */
    if (offset > cmd->bound_push_constant_size || size > cmd->bound_push_constant_size - offset) {
        fprintf(stderr, "[vulkan] push_constants: range (offset %u, size %u) does not fit the bound pipeline's "
                        "push constant block (%u bytes). Ignored.\n",
                (unsigned)offset, (unsigned)size, (unsigned)cmd->bound_push_constant_size);
        return;
    }
    vkCmdPushConstants(cmd->buffer, cmd->bound_layout,
                       VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, offset, size, data);
}
static void vulkan_cmd_bind_vertex_buffer(RendererCommandList* cmd, RendererBuffer* buffer) {
    if (!cmd || !buffer) return;
    if (buffer->usage != BUFFER_USAGE_VERTEX) {
        fprintf(stderr, "[vulkan] bind_vertex_buffer: this buffer was not created with BUFFER_USAGE_VERTEX -- ignored.\n");
        return;
    }
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd->buffer, 0, 1, &buffer->buffer, &offset); /* binding slot 0 */
}
static void vulkan_cmd_bind_index_buffer(RendererCommandList* cmd, RendererBuffer* buffer, size_t offset, IndexType type) {
    if (!cmd || !buffer) return;
    if (buffer->usage != BUFFER_USAGE_INDEX) {
        fprintf(stderr, "[vulkan] bind_index_buffer: this buffer was not created with BUFFER_USAGE_INDEX -- ignored.\n");
        return;
    }

    VkIndexType vk_type;
    size_t index_size;
    switch (type) {
        case INDEX_TYPE_UINT16: vk_type = VK_INDEX_TYPE_UINT16; index_size = 2; break;
        case INDEX_TYPE_UINT32: vk_type = VK_INDEX_TYPE_UINT32; index_size = 4; break;
        default:
            fprintf(stderr, "[vulkan] bind_index_buffer: unknown index type -- ignored.\n");
            return;
    }

    /* Vulkan requires the offset to be a multiple of the index size and to lie
       inside the buffer. Checked here so a mistake gets a clear message in every
       build, instead of undefined behavior when validation layers are off. */
    if ((offset % index_size) != 0) {
        fprintf(stderr, "[vulkan] bind_index_buffer: offset %zu is not a multiple of the index size (%zu) -- ignored.\n",
                offset, index_size);
        return;
    }
    if ((VkDeviceSize)offset >= buffer->size) {
        fprintf(stderr, "[vulkan] bind_index_buffer: offset %zu is outside the buffer (size %llu) -- ignored.\n",
                offset, (unsigned long long)buffer->size);
        return;
    }

    vkCmdBindIndexBuffer(cmd->buffer, buffer->buffer, (VkDeviceSize)offset, vk_type);
}
static void vulkan_cmd_draw(RendererCommandList* cmd, uint32_t vertex_count, uint32_t first_vertex) {
    if (!cmd) return;
    vkCmdDraw(cmd->buffer, vertex_count, 1, first_vertex, 0);
}
static void vulkan_cmd_draw_indexed(RendererCommandList* cmd, uint32_t index_count, uint32_t first_index) {
    if (!cmd) return;
    /* One instance, and no base-vertex offset: indices are used as-is. Both
       get exposed once instancing and mesh pooling need them. */
    vkCmdDrawIndexed(cmd->buffer, index_count, 1, first_index, 0, 0);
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
    .cmd_push_constants = vulkan_cmd_push_constants,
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