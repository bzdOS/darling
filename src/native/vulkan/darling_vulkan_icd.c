// START_AI_HEADER
// MODULE: darling_vulkan_icd.c
// PURPOSE: a Vulkan driver for the guest's loader that hands its three entry points to a driver of the host.
// INTENT: guest and host share one address space and one x86_64 calling convention, and the loader owns the first word
//         of every dispatchable object, so the host driver's functions go to the guest as they are. Only what names a
//         platform the host does not have, or would let the host call guest code, is answered here.
// DEPENDENCIES: elfcalls (host dlopen), Vulkan headers, vk_bridge_gen.h (made from vk.xml).
// PUBLIC_API: vk_icdNegotiateLoaderICDInterfaceVersion, vk_icdGetInstanceProcAddr, vk_icdGetPhysicalDeviceProcAddr
// END_AI_HEADER
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan_core.h>
#include <elfcalls.h>

#include "vk_bridge_gen.h"

extern struct elf_calls* _elfcalls;

#define EXPORT __attribute__((visibility("default")))
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
// declared by vulkan_metal.h, which wants Objective-C types this file has no use for
#define METAL_SURFACE "VK_EXT_metal_surface"

typedef VkResult(VKAPI_PTR* negotiate_fn)(uint32_t*);

static struct {
	negotiate_fn negotiate;
	PFN_vkGetInstanceProcAddr instance_proc;
	PFN_vkGetInstanceProcAddr physical_device_proc;
	PFN_vkEnumerateDeviceExtensionProperties device_extensions;
	PFN_vkCreateDevice create_device;
} host;
static pthread_once_t host_once = PTHREAD_ONCE_INIT;

// what the guest's platform needs of a driver; shown even where the host driver has no surfaces at all
static const VkExtensionProperties platform_extensions[] = {
	{ VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_SURFACE_SPEC_VERSION },
	{ METAL_SURFACE, 1 },
};

// START_LOAD_HOST_DRIVER
// The driver is a file of the host, lavapipe unless DARLING_VULKAN_DRIVER names another.
static void load_host_driver(void)
{
	const char* name = getenv("DARLING_VULKAN_DRIVER");
	if (!name || !name[0])
		name = "libvulkan_lvp.so";

	void* library = _elfcalls->dlopen(name);
	if (!library) {
		fprintf(stderr, "vulkan bridge: cannot load the host driver %s: %s\n", name, _elfcalls->dlerror());
		return;
	}
	negotiate_fn negotiate = (negotiate_fn)_elfcalls->dlsym(library, "vk_icdNegotiateLoaderICDInterfaceVersion");
	PFN_vkGetInstanceProcAddr instance_proc =
		(PFN_vkGetInstanceProcAddr)_elfcalls->dlsym(library, "vk_icdGetInstanceProcAddr");
	if (!negotiate || !instance_proc) {
		fprintf(stderr, "vulkan bridge: %s is not a Vulkan driver\n", name);
		return;
	}
	host.negotiate = negotiate;
	host.instance_proc = instance_proc;
	host.physical_device_proc =
		(PFN_vkGetInstanceProcAddr)_elfcalls->dlsym(library, "vk_icdGetPhysicalDeviceProcAddr");
}
// END_LOAD_HOST_DRIVER

static int listed(const char* name, const char* const* list, size_t count)
{
	for (size_t i = 0; i < count; i++)
		if (!strcmp(name, list[i]))
			return 1;
	return 0;
}

static int present(const char* name, const VkExtensionProperties* list, uint32_t count)
{
	for (uint32_t i = 0; i < count; i++)
		if (!strcmp(name, list[i].extensionName))
			return 1;
	return 0;
}

static uint32_t drop_hidden(VkExtensionProperties* list, uint32_t count)
{
	uint32_t kept = 0;
	for (uint32_t i = 0; i < count; i++)
		if (!listed(list[i].extensionName, vkb_hidden_extensions, COUNT(vkb_hidden_extensions)))
			list[kept++] = list[i];
	return kept;
}

// the two-call protocol of Vulkan over a list already held
static VkResult answer(const VkExtensionProperties* list, uint32_t count, uint32_t* room, VkExtensionProperties* out)
{
	if (!out) {
		*room = count;
		return VK_SUCCESS;
	}
	uint32_t given = *room < count ? *room : count;
	memcpy(out, list, given * sizeof(*out));
	*room = given;
	return given < count ? VK_INCOMPLETE : VK_SUCCESS;
}

// The host driver's instance extensions, with room for the platform's ones after them. The caller frees.
static VkResult host_instance_extensions(VkExtensionProperties** list, uint32_t* count)
{
	PFN_vkEnumerateInstanceExtensionProperties enumerate = (PFN_vkEnumerateInstanceExtensionProperties)
		host.instance_proc(NULL, "vkEnumerateInstanceExtensionProperties");
	*list = NULL;
	VkResult result = enumerate(NULL, count, NULL);
	if (result != VK_SUCCESS)
		return result;
	*list = calloc(*count + COUNT(platform_extensions), sizeof(**list));
	if (!*list)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	return enumerate(NULL, count, *list);
}

// START_INSTANCE_EXTENSIONS
static VKAPI_ATTR VkResult VKAPI_CALL enumerate_instance_extensions(const char* layer, uint32_t* room,
                                                                    VkExtensionProperties* out)
{
	if (layer)
		return ((PFN_vkEnumerateInstanceExtensionProperties)host.instance_proc(
			NULL, "vkEnumerateInstanceExtensionProperties"))(layer, room, out);

	VkExtensionProperties* list;
	uint32_t count = 0;
	VkResult result = host_instance_extensions(&list, &count);
	if (result == VK_SUCCESS) {
		count = drop_hidden(list, count);
		for (size_t i = 0; i < COUNT(platform_extensions); i++)
			if (!present(platform_extensions[i].extensionName, list, count))
				list[count++] = platform_extensions[i];
		result = answer(list, count, room, out);
	}
	free(list);
	return result;
}
// END_INSTANCE_EXTENSIONS

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_device_extensions(VkPhysicalDevice gpu, const char* layer,
                                                                  uint32_t* room, VkExtensionProperties* out)
{
	uint32_t count = 0;
	VkResult result = host.device_extensions(gpu, layer, &count, NULL);
	if (result != VK_SUCCESS)
		return result;
	VkExtensionProperties* list = calloc(count ? count : 1, sizeof(*list));
	if (!list)
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	result = host.device_extensions(gpu, layer, &count, list);
	if (result == VK_SUCCESS)
		result = answer(list, drop_hidden(list, count), room, out);
	free(list);
	return result;
}

// Allocation callbacks are guest code the host driver would run on its own threads: refused aloud.
static VkResult refuse_allocator(const char* command)
{
	fprintf(stderr, "vulkan bridge: %s with allocation callbacks is not supported\n", command);
	return VK_ERROR_INITIALIZATION_FAILED;
}

// START_CREATE_INSTANCE
// A platform extension the host driver does not have itself is taken off before the driver sees the request.
static VKAPI_ATTR VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo* info,
                                                      const VkAllocationCallbacks* allocator, VkInstance* instance)
{
	if (allocator)
		return refuse_allocator("vkCreateInstance");

	VkExtensionProperties* list;
	uint32_t count = 0;
	VkResult result = host_instance_extensions(&list, &count);
	const char** names = calloc(info->enabledExtensionCount + 1, sizeof(*names));
	if (result == VK_SUCCESS && !names)
		result = VK_ERROR_OUT_OF_HOST_MEMORY;
	if (result == VK_SUCCESS) {
		VkInstanceCreateInfo asked = *info;
		asked.enabledExtensionCount = 0;
		asked.ppEnabledExtensionNames = names;
		for (uint32_t i = 0; i < info->enabledExtensionCount; i++) {
			const char* name = info->ppEnabledExtensionNames[i];
			int of_platform = 0;
			for (size_t p = 0; p < COUNT(platform_extensions); p++)
				of_platform |= !strcmp(name, platform_extensions[p].extensionName);
			if (!of_platform || present(name, list, count))
				names[asked.enabledExtensionCount++] = name;
		}
		result = ((PFN_vkCreateInstance)host.instance_proc(NULL, "vkCreateInstance"))(&asked, NULL, instance);
	}
	free(names);
	free(list);
	return result;
}
// END_CREATE_INSTANCE

static VKAPI_ATTR VkResult VKAPI_CALL create_device(VkPhysicalDevice gpu, const VkDeviceCreateInfo* info,
                                                    const VkAllocationCallbacks* allocator, VkDevice* device)
{
	if (allocator)
		return refuse_allocator("vkCreateDevice");
	return host.create_device(gpu, info, NULL, device);
}

EXPORT VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t* version)
{
	pthread_once(&host_once, load_host_driver);
	return host.negotiate ? host.negotiate(version) : VK_ERROR_INCOMPATIBLE_DRIVER;
}

// START_INSTANCE_PROC
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char* name)
{
	pthread_once(&host_once, load_host_driver);
	if (!host.instance_proc || listed(name, vkb_hidden_commands, COUNT(vkb_hidden_commands)))
		return NULL;
	if (!strcmp(name, "vkGetInstanceProcAddr"))
		return (PFN_vkVoidFunction)vk_icdGetInstanceProcAddr;

	PFN_vkVoidFunction function = host.instance_proc(instance, name);
	if (!function)
		return NULL;
	if (!strcmp(name, "vkEnumerateInstanceExtensionProperties"))
		return (PFN_vkVoidFunction)enumerate_instance_extensions;
	if (!strcmp(name, "vkCreateInstance"))
		return (PFN_vkVoidFunction)create_instance;
	if (!strcmp(name, "vkEnumerateDeviceExtensionProperties")) {
		host.device_extensions = (PFN_vkEnumerateDeviceExtensionProperties)function;
		return (PFN_vkVoidFunction)enumerate_device_extensions;
	}
	if (!strcmp(name, "vkCreateDevice")) {
		host.create_device = (PFN_vkCreateDevice)function;
		return (PFN_vkVoidFunction)create_device;
	}
	return function;
}
// END_INSTANCE_PROC

// START_PHYSICAL_DEVICE_PROC
// The host driver says whether the name is a command of a physical device; the command itself has one source for both
// entry points, so what is hidden or replaced in one is hidden and replaced in the other.
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char* name)
{
	pthread_once(&host_once, load_host_driver);
	if (!host.physical_device_proc || !host.physical_device_proc(instance, name))
		return NULL;
	return vk_icdGetInstanceProcAddr(instance, name);
}
// END_PHYSICAL_DEVICE_PROC
