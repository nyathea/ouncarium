// SPDX-License-Identifier: GPL-2.0
/*
 * Virtio devices that the program provides.
 *
 * The program sees guest RAM at the kernel's own addresses, so a queue is just
 * memory that both use: starting a queue hands over where it is, a kick is a
 * call, and an interrupt is a descriptor that becomes readable (irq.c).
 */
#include <linux/device.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/virtio.h>
#include <linux/virtio_config.h>
#include <linux/virtio_ring.h>
#include <irq_kern.h>
#include <os.h>
#include "host/uml_ounce_host.h"

struct ounce_virtio {
	struct virtio_device virtio;
	struct ounce_device host;
	unsigned int index;
	int irq;
	u8 status;
	struct virtqueue *queues[];
};

static struct ounce_virtio *to_ounce(struct virtio_device *virtio)
{
	return container_of(virtio, struct ounce_virtio, virtio);
}

static irqreturn_t device_interrupt(int irq, void *data)
{
	struct ounce_virtio *device = data;
	unsigned int index;
	char bytes[64];

	while (os_read_file(device->host.interrupt, bytes, sizeof(bytes)) > 0)
		;
	if (ounce_device_config_changed(device->index))
		virtio_config_changed(&device->virtio);
	for (index = 0; index < device->host.queues; index++)
		if (device->queues[index])
			vring_interrupt(irq, device->queues[index]);
	return IRQ_HANDLED;
}

static void get_config(struct virtio_device *virtio, unsigned int offset,
		       void *bytes, unsigned int length)
{
	ounce_device_config(to_ounce(virtio)->index, 0, offset, bytes, length);
}

static void set_config(struct virtio_device *virtio, unsigned int offset,
		       const void *bytes, unsigned int length)
{
	ounce_device_config(to_ounce(virtio)->index, 1, offset, (void *)bytes,
			    length);
}

static u8 get_status(struct virtio_device *virtio)
{
	return to_ounce(virtio)->status;
}

static void set_status(struct virtio_device *virtio, u8 status)
{
	struct ounce_virtio *device = to_ounce(virtio);
	bool start = status & ~device->status & VIRTIO_CONFIG_S_DRIVER_OK;
	struct ounce_device_queue queues[8] = {};
	unsigned int index;
	int error;

	device->status = status;
	if (!start)
		return;
	for (index = 0; index < device->host.queues; index++) {
		struct virtqueue *queue = device->queues[index];

		if (!queue)
			continue;
		queues[index].descriptors = virtqueue_get_desc_addr(queue);
		queues[index].driver = virtqueue_get_avail_addr(queue);
		queues[index].device = virtqueue_get_used_addr(queue);
	}
	error = ounce_device_start(device->index, virtio->features, queues,
				   device->host.queues);
	if (error < 0) {
		dev_err(&virtio->dev, "did not start, error %d\n", -error);
		device->status |= VIRTIO_CONFIG_S_NEEDS_RESET;
	}
}

static void reset(struct virtio_device *virtio)
{
	ounce_device_reset(to_ounce(virtio)->index);
	to_ounce(virtio)->status = 0;
}

static bool notify(struct virtqueue *queue)
{
	ounce_device_notify(to_ounce(queue->vdev)->index, queue->index);
	return true;
}

static void del_vqs(struct virtio_device *virtio)
{
	struct ounce_virtio *device = to_ounce(virtio);
	unsigned int index;

	if (device->irq >= 0)
		um_free_irq(device->irq, device);
	device->irq = -1;
	for (index = 0; index < device->host.queues; index++) {
		if (device->queues[index])
			vring_del_virtqueue(device->queues[index]);
		device->queues[index] = NULL;
	}
}

static int find_vqs(struct virtio_device *virtio, unsigned int count,
		    struct virtqueue *queues[], struct virtqueue_info infos[],
		    struct irq_affinity *affinity)
{
	struct ounce_virtio *device = to_ounce(virtio);
	unsigned int index, used = 0;
	int error;

	if (count > device->host.queues)
		return -ENOENT;
	for (index = 0; index < count; index++) {
		struct virtqueue_info *info = &infos[index];

		if (!info->name) {
			queues[index] = NULL;
			continue;
		}
		queues[index] = vring_create_virtqueue(used,
			device->host.queue_entries, SMP_CACHE_BYTES, virtio,
			true, false, info->ctx, notify, info->callback,
			info->name);
		if (!queues[index]) {
			error = -ENOMEM;
			goto fail;
		}
		queues[index]->num_max = device->host.queue_entries;
		device->queues[used++] = queues[index];
	}
	device->irq = um_request_irq(UM_IRQ_ALLOC, device->host.interrupt,
				     IRQ_READ, device_interrupt, 0,
				     dev_name(&virtio->dev), device);
	if (device->irq < 0) {
		error = device->irq;
		goto fail;
	}
	return 0;
fail:
	del_vqs(virtio);
	return error;
}

static void synchronize_cbs(struct virtio_device *virtio)
{
	if (to_ounce(virtio)->irq >= 0)
		synchronize_irq(to_ounce(virtio)->irq);
}

static u64 get_features(struct virtio_device *virtio)
{
	return to_ounce(virtio)->host.features;
}

static int finalize_features(struct virtio_device *virtio)
{
	vring_transport_features(virtio);
	return 0;
}

static bool get_shm_region(struct virtio_device *virtio,
			   struct virtio_shm_region *region, u8 id)
{
	struct ounce_virtio *device = to_ounce(virtio);

	/* VIRTIO_GPU_SHM_ID_HOST_VISIBLE; no other device has one. */
	if (!region || id != 1 || !device->host.window)
		return false;
	region->addr = OUNCE_WINDOW_PHYS;
	region->len = device->host.window;
	return true;
}

static const char *bus_name(struct virtio_device *virtio)
{
	return "ounce";
}

static const struct virtio_config_ops operations = {
	.get = get_config,
	.set = set_config,
	.get_status = get_status,
	.set_status = set_status,
	.reset = reset,
	.find_vqs = find_vqs,
	.del_vqs = del_vqs,
	.synchronize_cbs = synchronize_cbs,
	.get_features = get_features,
	.finalize_features = finalize_features,
	.bus_name = bus_name,
	.get_shm_region = get_shm_region,
};

static void release(struct device *device)
{
	kfree(to_ounce(dev_to_virtio(device)));
}

static int __init add_device(struct device *root, unsigned int index,
			     const struct ounce_device *host)
{
	struct platform_device *parent;
	struct ounce_virtio *device;
	int error;

	if (host->queues > 8)
		return -EINVAL;
	parent = platform_device_register_data(root, "virtio-uml", index, NULL, 0);
	if (IS_ERR(parent))
		return PTR_ERR(parent);
	device = kzalloc(struct_size(device, queues, host->queues), GFP_KERNEL);
	if (!device) {
		platform_device_unregister(parent);
		return -ENOMEM;
	}
	device->host = *host;
	device->index = index;
	device->irq = -1;
	device->virtio.id.device = host->id;
	device->virtio.id.vendor = VIRTIO_DEV_ANY_ID;
	device->virtio.config = &operations;
	device->virtio.dev.parent = &parent->dev;
	device->virtio.dev.release = release;
	error = register_virtio_device(&device->virtio);
	if (error)
		put_device(&device->virtio.dev);
	return error;
}

static int __init ounce_virtio_init(void)
{
	struct ounce_device host;
	struct device *root;
	unsigned int index;
	int error;

	if (ounce_device_describe(0, &host))
		return 0;
	/* The names of virtio_uml.c. Android's rules for who may read what in
	 * sysfs know the graphics card as virtio-uml-cmdline/virtio-uml.0. */
	root = root_device_register("virtio-uml-cmdline");
	if (IS_ERR(root))
		return PTR_ERR(root);
	for (index = 0; !ounce_device_describe(index, &host); index++) {
		error = add_device(root, index, &host);
		if (error)
			pr_err("virtio device %u: error %d\n", index, -error);
	}
	return 0;
}
device_initcall(ounce_virtio_init);
