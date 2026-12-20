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

struct RendererSurface {
    VkSurfaceKHR    surface;
    PlatformWindow* window;

    VkSwapchainKHR swapchain;
    VkFormat       image_format;
    VkExtent2D     extent;

    uint32_t      image_count;
    VkImage*      images;      /* owned by the swapchain, not freed individually */
    VkImageView*  image_views; /* owned by us, must be destroyed individually */

    VkFramebuffer* framebuffers; /* one per swapchain image, wrapping its image view */
};

struct RendererShaderModule {
    VkShaderModule module;
    ShaderStage    stage;
};

struct RendererPipeline {
    VkPipeline       pipeline;
    VkPipelineLayout layout; /* empty for now; descriptor set layouts get added with uniform support */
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
    for (uint32_t i = 0; i < details->present_mode_count; i++) {
        if (details->present_modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) {
            return details->present_modes[i]; /* low-latency triple buffering, if available */
        }
    }
    return VK_PRESENT_MODE_FIFO_KHR; /* guaranteed available by the spec -- standard vsync */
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

    VkAttachmentReference color_ref;
    memset(&color_ref, 0, sizeof(color_ref));
    color_ref.attachment = 0; /* index into the attachment array, not a shader location */
    color_ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    VkSubpassDescription subpass;
    memset(&subpass, 0, sizeof(subpass));
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;

    /* Without this, the implicit transition at the start of the pass
       could happen before the swapchain image is actually acquired.
       This makes the pass wait until the color-output stage, which is
       the same stage our image-available semaphore will wait on later. */
    VkSubpassDependency dependency;
    memset(&dependency, 0, sizeof(dependency));
    dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    dependency.dstSubpass = 0;
    dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.srcAccessMask = 0;
    dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkRenderPassCreateInfo create_info;
    memset(&create_info, 0, sizeof(create_info));
    create_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    create_info.attachmentCount = 1;
    create_info.pAttachments = &color_attachment;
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
        info.renderPass = g_render_pass;
        info.attachmentCount = 1;
        info.pAttachments = &rs->image_views[i];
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
    if (!create_framebuffers(rs)) return false;

    printf("[vulkan] Swapchain created: %u images, format=%d, extent=%ux%u, %u framebuffers\n",
           rs->image_count, (int)rs->image_format, rs->extent.width, rs->extent.height, rs->image_count);

    return true;
}

static void destroy_swapchain(RendererSurface* rs) {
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
        if (g_render_pass != VK_NULL_HANDLE) {
            vkDestroyRenderPass(g_device, g_render_pass, NULL);
            g_render_pass = VK_NULL_HANDLE;
            g_render_pass_format = VK_FORMAT_UNDEFINED;
        }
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
    memset(rs, 0, sizeof(RendererSurface));
    rs->surface = surface;
    rs->window = window;

    int width, height;
    g_platform->get_framebuffer_size(window, &width, &height);

    if (!create_swapchain(rs, width, height)) {
        destroy_swapchain(rs); /* safe on partially built state */
        vkDestroySurfaceKHR(g_instance, surface, NULL);
        free(rs);
        return NULL;
    }

    return rs;
}

static void vulkan_destroy_surface(RendererSurface* surface) {
    if (!surface) return;
    destroy_swapchain(surface);
    vkDestroySurfaceKHR(g_instance, surface->surface, NULL);
    free(surface);
}

/* ---------- RendererAPI: not yet implemented ----------
   Filled in over the next several steps: swapchain/resize,
   buffers + device memory allocation, shader modules, graphics
   pipeline, command pool/buffers, sync objects, and the actual
   begin_frame/end_frame + cmd_* recording logic. */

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
    }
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
    rasterizer.lineWidth = 1.0f;
    /* Culling is off for now so a winding-order mistake can't make the
       first triangle silently vanish. We'll turn on back-face culling once
       meshes with a known winding convention exist. */
    rasterizer.cullMode = VK_CULL_MODE_NONE;
    rasterizer.frontFace = VK_FRONT_FACE_CLOCKWISE;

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

    /* Pipeline layout describes the resources (descriptor sets, push
       constants) shaders can access. This shader needs none yet. */
    VkPipelineLayoutCreateInfo layout_info;
    memset(&layout_info, 0, sizeof(layout_info));
    layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;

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
    return pipeline;
}

static void vulkan_destroy_pipeline(RendererPipeline* pipeline) {
    if (!pipeline) return;
    vkDestroyPipeline(g_device, pipeline->pipeline, NULL);
    vkDestroyPipelineLayout(g_device, pipeline->layout, NULL);
    free(pipeline);
}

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