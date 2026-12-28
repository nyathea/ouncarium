/* SPDX-License-Identifier: GPL-2.0-or-later */
/* libvulkan.so.1 for the test host: Mesa's software driver without a loader. */
#include <string.h>

typedef void (*function)(void);
extern function vk_icdGetInstanceProcAddr(void *instance, const char *name);

/* The driver names its device functions only for an instance. */
static void *known_instance;

/* The driver has none, and answers the second question about them with an error. */
static int no_layers(unsigned *count, void *layers)
{
	(void)layers;
	*count = 0;
	return 0;
}

function vkGetInstanceProcAddr(void *instance, const char *name)
{
	if (!strcmp(name, "vkEnumerateInstanceLayerProperties"))
		return (function)no_layers;
	if (instance)
		known_instance = instance;
	return vk_icdGetInstanceProcAddr(instance, name);
}

function vkGetDeviceProcAddr(void *device, const char *name)
{
	typedef function (*get)(void *, const char *);
	static get device_function;
	if (!device_function)
		device_function = (get)vk_icdGetInstanceProcAddr(known_instance, "vkGetDeviceProcAddr");
	return device_function ? device_function(device, name) : 0;
}
