/* The Vulkan driver of the native Vulkan renderer (h5r_vk_api.h), in all three engines.
 *
 * The launcher's modes "vulkan", "vulkan-turnip" and "vulkan-panvk" (android/port.json) reach
 * GameActivity.nativeVulkanDriver as kind 0, 1 and 2. The system driver is libvulkan.so; Turnip
 * and PanVK are opened through libadrenotools.so with the launcher base's own function
 * (launcher/native/replacements/vulkan_driver.h, the one its probe process calls), from the folder
 * where the app unpacked the driver set (VulkanDrivers.java). The player's own driver arrives as
 * a full path in PORT_TURNIP_DRIVER or PORT_PANVK_DRIVER (Launch.attach) and replaces the
 * port's library; the system's Vulkan version plays no part in loading either of them.
 *
 * A Mesa driver that did not load, or that turned out to be another device, is an error of this
 * start: the renderer does not replace it with the system driver silently. h5r_device.c
 * records a renderer failure and stops; the launcher offers another renderer. */
#define _GNU_SOURCE
#include "h5r_vk_api.h"
#include "h5r_internal.h"
#include "panvk_identity.h"
#include "replacements/vulkan_driver.h"
#include <limits.h>
#include <stdlib.h>
#include <sys/system_properties.h>
#include <unistd.h>

#define H5R_TURNIP_DRIVER "libh5turnip.so"
#define LOGVKL(...) void_log("[h5r-vk] " __VA_ARGS__)

h5r_vk_api h5r_vk;
static int driver_kind;
static char driver_dir[PATH_MAX];
static char driver_path[PATH_MAX];
static PFN_vkGetInstanceProcAddr opened;

void h5r_vk_select_driver(int kind, const char *directory)
{
    driver_kind = kind == H5R_VK_DRIVER_TURNIP || kind == H5R_VK_DRIVER_PANVK ? kind : H5R_VK_DRIVER_SYSTEM;
    snprintf(driver_dir, sizeof driver_dir, "%s", directory ? directory : "");
}

int h5r_vk_driver_kind(void) { return driver_kind; }

const char *h5r_vk_driver_name(void)
{
    return driver_kind == H5R_VK_DRIVER_TURNIP ? "turnip" : driver_kind == H5R_VK_DRIVER_PANVK ? "panvk" : "system";
}

static int turnip_needs_sysmem(const char *model)
{
    const char *adreno = strstr(model, "Adreno");
    if (!adreno) return 0;
    if (adreno != model && ((adreno[-1] >= 'A' && adreno[-1] <= 'Z') ||
        (adreno[-1] >= 'a' && adreno[-1] <= 'z') || (adreno[-1] >= '0' && adreno[-1] <= '9'))) return 0;
    adreno += strlen("Adreno");
    while (*adreno == ' ' || *adreno == '\t') ++adreno;
    if (!strncmp(adreno, "(TM)", 4)) adreno += 4;
    while (*adreno == ' ' || *adreno == '\t') ++adreno;
    if (*adreno < '0' || *adreno > '9') return 0;
    /* The kernel appends the chip revision without a space: Adreno650v2, Adreno642Lv1. */
    unsigned long gpu = strtoul(adreno, NULL, 10);
    return gpu >= 600 && gpu < 700;
}

static int turnip_sysmem_policy(const char *model, const char *property)
{
    return !strcmp(property, "1") || (strcmp(property, "0") && turnip_needs_sysmem(model));
}

static PFN_vkGetInstanceProcAddr open_driver(char *error, size_t size)
{
    driver_path[0] = 0;
    if (driver_kind == H5R_VK_DRIVER_SYSTEM) {
        PFN_vkGetInstanceProcAddr get = port_open_system_vulkan();
        if (!get) {
            const char *detail = dlerror();
            snprintf(error, size, "system Vulkan loader: %s", detail ? detail : "unavailable");
        }
        return get;
    }
    int panvk = driver_kind == H5R_VK_DRIVER_PANVK;
    if (!driver_dir[0]) {
        snprintf(error, size, "the %s driver set is not installed", h5r_vk_driver_name());
        return NULL;
    }
    const char *custom = getenv(panvk ? "PORT_PANVK_DRIVER" : "PORT_TURNIP_DRIVER");
    if (custom && !*custom) custom = NULL;
    if (custom && custom[0] != '/') {
        snprintf(error, size, "the external Vulkan driver path must be absolute");
        return NULL;
    }
    if (panvk) {
        const char *page_error = port_panvk_page_size_error(!custom);
        if (page_error || access("/dev/mali0", R_OK | W_OK)) {
            snprintf(error, size, "%s", page_error ? page_error : "PanVK requires an accessible Mali GPU (/dev/mali0)");
            return NULL;
        }
        /* Some gralloc implementations cannot display PanVK's compressed window buffers. */
        const char *option = getenv("PORT_OPTION_MESA_GRALLOC_LINEAR");
        int wanted = !option || strcmp(option, "0");
        setenv("MESA_GRALLOC_LINEAR", wanted ? "1" : "0", 1);
        LOGVKL("PanVK linear window buffers: %s", wanted ? "on" : "off");
    } else {
        /* Native A650 first-map GMEM hang: original loader report, retained in audit V5.
         * STATE.md:1698-1699 records the newer-generation GMEM speed experiment only.
         * The inherited 6xx scope stays until affected hardware can retest it.
         * Property 0 suppresses our request, 1 forces it; existing TU_DEBUG wins
         * either way. Set before opening Mesa, which reads it during startup. */
        char model[128] = "", policy[PROP_VALUE_MAX] = "";
        FILE *gpu = fopen("/sys/class/kgsl/kgsl-3d0/gpu_model", "r");
        if (gpu) { if (!fgets(model, sizeof model, gpu)) model[0] = 0; fclose(gpu); }
        __system_property_get("debug.homm5.vk_sysmem", policy);
        int sysmem = turnip_sysmem_policy(model, policy);
        if (sysmem) setenv("TU_DEBUG", "sysmem", 0);
        LOGVKL("Turnip sysmem request: %s (model %s, effective TU_DEBUG=%s)", sysmem ? "on" : "off",
            model, getenv("TU_DEBUG") ? getenv("TU_DEBUG") : "");
    }
    const char *name = custom ? custom : panvk ? PORT_PANVK_DRIVER : H5R_TURNIP_DRIVER;
    if (snprintf(driver_path, sizeof driver_path, "%s%s%s", custom ? "" : driver_dir, custom ? "" : "/", name) >=
            (int)sizeof driver_path) {
        snprintf(error, size, "Vulkan driver path too long");
        return NULL;
    }
    return port_open_vulkan_driver(driver_dir, name, error, size);
}

int h5r_vk_open(char *error, size_t size)
{
    /* One driver for the process: the renderer's context is created once and kept. */
    if (!opened) opened = open_driver(error, size);
    if (!opened) return 0;
    memset(&h5r_vk, 0, sizeof h5r_vk);
    h5r_vk.GetInstanceProcAddr = opened;
    h5r_vk.CreateInstance = (PFN_vkCreateInstance)opened(VK_NULL_HANDLE, "vkCreateInstance");
    if (!h5r_vk.CreateInstance) {
        snprintf(error, size, "the %s driver has no vkCreateInstance", h5r_vk_driver_name());
        return 0;
    }
    return 1;
}

int h5r_vk_load_instance(VkInstance instance, char *error, size_t size)
{
#define H5R_VK_LOAD(name) \
    h5r_vk.name = (PFN_vk##name)h5r_vk.GetInstanceProcAddr(instance, "vk" #name); \
    if (!h5r_vk.name) { snprintf(error, size, "the %s driver has no vk" #name, h5r_vk_driver_name()); return 0; }
    H5R_VK_INSTANCE_FUNCTIONS(H5R_VK_LOAD)
#undef H5R_VK_LOAD
    return 1;
}

int h5r_vk_load_device(VkDevice device, char *error, size_t size)
{
#define H5R_VK_LOAD(name) \
    h5r_vk.name = (PFN_vk##name)h5r_vk.GetDeviceProcAddr(device, "vk" #name); \
    if (!h5r_vk.name) { snprintf(error, size, "the %s driver has no vk" #name, h5r_vk_driver_name()); return 0; }
    H5R_VK_DEVICE_FUNCTIONS(H5R_VK_LOAD)
#undef H5R_VK_LOAD
    return 1;
}

int h5r_vk_driver_active(VkInstance instance, VkPhysicalDevice gpu, const VkPhysicalDeviceProperties *properties,
    uint32_t instance_api)
{
    /* Failure recovery uses the same device + driver description as the isolated probe.
     * The numeric driver version is also recorded, without interpreting vendor encodings. */
    char version[32], description[600] = "";
    snprintf(version, sizeof version, "%u", properties->driverVersion);
    VkPhysicalDeviceDriverProperties identity = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    if (instance_api >= VK_API_VERSION_1_1 && properties->apiVersion >= VK_API_VERSION_1_2) {
        PFN_vkGetPhysicalDeviceProperties2 get = (PFN_vkGetPhysicalDeviceProperties2)
            h5r_vk.GetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2");
        if (get) {
            VkPhysicalDeviceProperties2 p = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &identity };
            get(gpu, &p);
            snprintf(description, sizeof description, "%.255s %.255s", identity.driverName, identity.driverInfo);
        }
    }
    setenv("HOMM5_VK_DEVICE", properties->deviceName, 1);
    setenv("HOMM5_VK_DRIVER", description, 1);
    setenv("HOMM5_VK_DRIVER_VERSION", version, 1);
    if (driver_kind == H5R_VK_DRIVER_SYSTEM) {
        LOGVKL("VULKAN_DRIVER system %s Vulkan %u.%u.%u", properties->deviceName, VK_API_VERSION_MAJOR(properties->apiVersion),
            VK_API_VERSION_MINOR(properties->apiVersion), VK_API_VERSION_PATCH(properties->apiVersion));
        return 1;
    }
    VkPhysicalDeviceDriverProperties driver = identity;
    int panvk = driver_kind == H5R_VK_DRIVER_PANVK;
    int correct = panvk ? properties->vendorID == 0x13B5 && driver.driverID == VK_DRIVER_ID_MESA_PANVK
                        : port_vulkan_is_turnip(properties, driver.driverID);
    if (!correct || !port_vulkan_driver_mapped(driver_path)) {
        LOGVKL("%s driver not active (device %s, vendor %04X, driver id %u, %s)", h5r_vk_driver_name(),
            properties->deviceName, properties->vendorID, (unsigned)driver.driverID, driver_path);
        return 0;
    }
    LOGVKL("VULKAN_DRIVER %s %s (%s) Vulkan %u.%u.%u", h5r_vk_driver_name(), properties->deviceName, driver_path,
        VK_API_VERSION_MAJOR(properties->apiVersion), VK_API_VERSION_MINOR(properties->apiVersion),
        VK_API_VERSION_PATCH(properties->apiVersion));
    return 1;
}
