/*
 * usb_f_brick_keys.c -- keyboard + media keys USB function, one interrupt-IN endpoint only
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * The stock f_hid.c needs an IN and an OUT interrupt endpoint; the Allwinner A133 device
 * controller has a single one. It also dereferences a NULL request when the computer goes away
 * during a write. This function has no OUT endpoint, a fixed report descriptor, and a character
 * device that belongs to the module, not to the connection.
 *
 * /dev/brick_keys takes one report per write():
 *   01 MODIFIERS KEY1..KEY6   keyboard, 8 bytes
 *   02 LOW HIGH               consumer control usage, 3 bytes
 * Errors: ENODEV = no computer, EAGAIN = the computer has not fetched the previous report.
 */
#include <linux/hid.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/usb/composite.h>
#include <linux/wait.h>

#define REPORT_MAX	8
#define WAIT_MS		100

/* Not a multiple of 64 bytes: Windows asks for more than there is, and an answer that fills its last
 * packet needs an empty one after it. */
static const u8 report_desc[] = {
	0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01,	/* keyboard, report 1 */
	0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00,	/* modifier bits */
	0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
	0x19, 0x00, 0x29, 0x73, 0x15, 0x00, 0x26, 0x73, 0x00,	/* six keys, up to F24 */
	0x75, 0x08, 0x95, 0x06, 0x81, 0x00, 0xc0,
	0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02,	/* consumer control, report 2 */
	0x19, 0x00, 0x2a, 0x3c, 0x02, 0x15, 0x00, 0x26,
	0x3c, 0x02, 0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
	0xc0,
};

static struct {
	struct mutex		mu;	/* writers against unbind */
	spinlock_t		lock;	/* ready and busy; taken in interrupts */
	wait_queue_head_t	idle;
	struct usb_ep		*ep;	/* set from bind to unbind */
	struct usb_request	*req;
	bool			ready;	/* the computer has configured us */
	bool			busy;	/* req is on its way */
} keys;

static struct usb_interface_descriptor intf_desc = {
	.bLength		= sizeof(intf_desc),
	.bDescriptorType	= USB_DT_INTERFACE,
	.bNumEndpoints		= 1,
	.bInterfaceClass	= USB_CLASS_HID,
};

static struct hid_descriptor hid_desc = {
	.bLength		= sizeof(hid_desc),
	.bDescriptorType	= HID_DT_HID,
	.bcdHID			= cpu_to_le16(0x0111),
	.bNumDescriptors	= 1,
	.desc[0].bDescriptorType   = HID_DT_REPORT,
	.desc[0].wDescriptorLength = cpu_to_le16(sizeof(report_desc)),
};

static struct usb_endpoint_descriptor fs_in = {
	.bLength		= USB_DT_ENDPOINT_SIZE,
	.bDescriptorType	= USB_DT_ENDPOINT,
	.bEndpointAddress	= USB_DIR_IN,
	.bmAttributes		= USB_ENDPOINT_XFER_INT,
	.wMaxPacketSize		= cpu_to_le16(REPORT_MAX),
	.bInterval		= 4,			/* 4 ms */
};

static struct usb_endpoint_descriptor hs_in = {
	.bLength		= USB_DT_ENDPOINT_SIZE,
	.bDescriptorType	= USB_DT_ENDPOINT,
	.bEndpointAddress	= USB_DIR_IN,
	.bmAttributes		= USB_ENDPOINT_XFER_INT,
	.wMaxPacketSize		= cpu_to_le16(REPORT_MAX),
	.bInterval		= 6,			/* 2^5 * 125 us = 4 ms */
};

static struct usb_descriptor_header *fs_descs[] = {
	(struct usb_descriptor_header *)&intf_desc,
	(struct usb_descriptor_header *)&hid_desc,
	(struct usb_descriptor_header *)&fs_in,
	NULL,
};

static struct usb_descriptor_header *hs_descs[] = {
	(struct usb_descriptor_header *)&intf_desc,
	(struct usb_descriptor_header *)&hid_desc,
	(struct usb_descriptor_header *)&hs_in,
	NULL,
};

/* ---------------- /dev/brick_keys ---------------- */

static void sent(struct usb_ep *ep, struct usb_request *req)
{
	unsigned long flags;

	spin_lock_irqsave(&keys.lock, flags);
	keys.busy = false;
	spin_unlock_irqrestore(&keys.lock, flags);
	wake_up(&keys.idle);
}

static ssize_t keys_write(struct file *file, const char __user *buf, size_t n, loff_t *off)
{
	u8 r[REPORT_MAX];
	unsigned long flags;
	int ret;

	if (n < 1 || n > REPORT_MAX)
		return -EINVAL;
	if (copy_from_user(r, buf, n))
		return -EFAULT;
	if (n != (r[0] == 1 ? 8 : r[0] == 2 ? 3 : 0))
		return -EINVAL;

	if (!(file->f_flags & O_NONBLOCK)) {
		long t = wait_event_interruptible_timeout(keys.idle, !keys.busy || !keys.ready,
							  msecs_to_jiffies(WAIT_MS));
		if (t < 0)
			return t;
	}

	mutex_lock(&keys.mu);
	spin_lock_irqsave(&keys.lock, flags);
	ret = !keys.ready ? -ENODEV : keys.busy ? -EAGAIN : 0;
	if (!ret)
		keys.busy = true;
	spin_unlock_irqrestore(&keys.lock, flags);
	if (!ret) {
		memcpy(keys.req->buf, r, n);
		keys.req->length = n;
		/* Not under the spinlock: a controller may complete the request right here. */
		ret = usb_ep_queue(keys.ep, keys.req, GFP_KERNEL);
		if (ret)
			sent(keys.ep, keys.req);
	}
	mutex_unlock(&keys.mu);
	return ret ? ret : n;
}

static const struct file_operations keys_fops = {
	.owner	= THIS_MODULE,
	.write	= keys_write,
	.llseek	= noop_llseek,
};

static struct miscdevice keys_dev = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "brick_keys",
	.fops	= &keys_fops,
};

/* ---------------- USB function ---------------- */

static void set_ready(bool on)
{
	unsigned long flags;

	spin_lock_irqsave(&keys.lock, flags);
	keys.ready = on;
	spin_unlock_irqrestore(&keys.lock, flags);
	wake_up(&keys.idle);
}

static void keys_disable(struct usb_function *f)
{
	set_ready(false);
	usb_ep_disable(keys.ep);	/* hands back a request that is still queued */
}

static int keys_set_alt(struct usb_function *f, unsigned int intf, unsigned int alt)
{
	int ret;

	keys_disable(f);
	ret = config_ep_by_speed(f->config->cdev->gadget, f, keys.ep);
	if (!ret)
		ret = usb_ep_enable(keys.ep);
	if (!ret)
		set_ready(true);
	return ret;
}

static int keys_setup(struct usb_function *f, const struct usb_ctrlrequest *ctrl)
{
	struct usb_composite_dev *cdev = f->config->cdev;
	u16 value = le16_to_cpu(ctrl->wValue), len = le16_to_cpu(ctrl->wLength);
	u8 *buf = cdev->req->buf;

	switch ((ctrl->bRequestType << 8) | ctrl->bRequest) {
	case ((USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_INTERFACE) << 8) | USB_REQ_GET_DESCRIPTOR:
		if (value >> 8 == HID_DT_HID) {
			len = min_t(u16, len, sizeof(hid_desc));
			memcpy(buf, &hid_desc, len);
		} else if (value >> 8 == HID_DT_REPORT) {
			len = min_t(u16, len, sizeof(report_desc));
			memcpy(buf, report_desc, len);
		} else {
			return -EOPNOTSUPP;
		}
		break;
	case ((USB_DIR_IN | USB_TYPE_CLASS | USB_RECIP_INTERFACE) << 8) | HID_REQ_GET_REPORT:
		len = min_t(u16, len, (value & 0xff) == 2 ? 3 : 8);	/* nothing pressed */
		memset(buf, 0, REPORT_MAX);
		buf[0] = value & 0xff;
		break;
	case ((USB_DIR_OUT | USB_TYPE_CLASS | USB_RECIP_INTERFACE) << 8) | HID_REQ_SET_IDLE:
		len = 0;
		break;
	default:
		return -EOPNOTSUPP;
	}
	cdev->req->zero = len < le16_to_cpu(ctrl->wLength);
	cdev->req->length = len;
	return usb_ep_queue(cdev->gadget->ep0, cdev->req, GFP_ATOMIC);
}

static void keys_unbind(struct usb_configuration *c, struct usb_function *f)
{
	mutex_lock(&keys.mu);
	set_ready(false);
	if (keys.req) {
		kfree(keys.req->buf);
		usb_ep_free_request(keys.ep, keys.req);
	}
	keys.req = NULL;
	keys.ep = NULL;
	keys.busy = false;
	mutex_unlock(&keys.mu);
	usb_free_all_descriptors(f);
}

static int keys_bind(struct usb_configuration *c, struct usb_function *f)
{
	int ret;

	if (keys.ep)
		return -EBUSY;
	ret = usb_interface_id(c, f);
	if (ret < 0)
		return ret;
	intf_desc.bInterfaceNumber = ret;
	keys.ep = usb_ep_autoconfig(c->cdev->gadget, &fs_in);
	if (!keys.ep)
		return -ENODEV;
	hs_in.bEndpointAddress = fs_in.bEndpointAddress;
	keys.req = usb_ep_alloc_request(keys.ep, GFP_KERNEL);
	if (keys.req) {
		keys.req->buf = kmalloc(REPORT_MAX, GFP_KERNEL);
		keys.req->complete = sent;
	}
	ret = keys.req && keys.req->buf ? usb_assign_descriptors(f, fs_descs, hs_descs, NULL, NULL) : -ENOMEM;
	if (ret)
		keys_unbind(c, f);
	return ret;
}

static void keys_free(struct usb_function *f)
{
	kfree(f);
}

static struct usb_function *brick_keys_alloc(struct usb_function_instance *fi)
{
	struct usb_function *f = kzalloc(sizeof(*f), GFP_KERNEL);

	if (!f)
		return ERR_PTR(-ENOMEM);
	f->name = "brick_keys";
	f->bind = keys_bind;
	f->unbind = keys_unbind;
	f->set_alt = keys_set_alt;
	f->disable = keys_disable;
	f->setup = keys_setup;
	f->free_func = keys_free;
	return f;
}

static void item_release(struct config_item *item)
{
	usb_put_function_instance(container_of(to_config_group(item), struct usb_function_instance, group));
}

static struct configfs_item_operations item_ops = { .release = item_release };
static struct config_item_type item_type = { .ct_item_ops = &item_ops, .ct_owner = THIS_MODULE };

static void inst_free(struct usb_function_instance *fi)
{
	kfree(fi);
}

static struct usb_function_instance *brick_keys_alloc_inst(void)
{
	struct usb_function_instance *fi = kzalloc(sizeof(*fi), GFP_KERNEL);

	if (!fi)
		return ERR_PTR(-ENOMEM);
	fi->free_func_inst = inst_free;
	config_group_init_type_name(&fi->group, "", &item_type);
	return fi;
}

DECLARE_USB_FUNCTION(brick_keys, brick_keys_alloc_inst, brick_keys_alloc);

static int __init keys_init(void)
{
	int ret;

	mutex_init(&keys.mu);
	spin_lock_init(&keys.lock);
	init_waitqueue_head(&keys.idle);
	ret = misc_register(&keys_dev);
	if (ret)
		return ret;
	ret = usb_function_register(&brick_keysusb_func);
	if (ret)
		misc_deregister(&keys_dev);
	return ret;
}

static void __exit keys_exit(void)
{
	usb_function_unregister(&brick_keysusb_func);
	misc_deregister(&keys_dev);
}

module_init(keys_init);
module_exit(keys_exit);
MODULE_DESCRIPTION("Keyboard and media keys USB function");
MODULE_LICENSE("GPL");
