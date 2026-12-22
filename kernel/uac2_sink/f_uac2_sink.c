/*
 * f_uac2_sink.c -- USB Audio Class 2.0 function, host playback only
 *
 * Derived from f_uac2.c:
 *   Copyright (C) 2011 Yadwinder Singh (yadi.brar01@gmail.com)
 *                      Jaswinder Singh (jaswinder.singh@linaro.org)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Differences from f_uac2.c, all needed by the Allwinner A133 device controller, which has a
 * single isochronous endpoint:
 *  - no USB-IN stream, so one ISO endpoint and one clock source are enough;
 *  - the OUT endpoint is adaptive: there is no endpoint left for async rate feedback, and
 *    Windows refuses an async OUT endpoint without one;
 *  - the service interval shrinks automatically until a packet fits in 1024 bytes;
 *  - the PCM side is the shared u_audio.c.
 */

#include <linux/usb/audio.h>
#include <linux/usb/audio-v2.h>
#include <linux/module.h>

#include "u_audio.h"

#define SINK_DEF_CHMASK		0x3
#define SINK_DEF_SRATE		48000
#define SINK_DEF_SSIZE		2
#define SINK_DEF_REQ_NUM	8
#define SINK_MAX_REQ_NUM	32

#define USB_OUT_IT_ID	1
#define IO_OUT_OT_ID	2
#define USB_OUT_CLK_ID	4

#define CONTROL_RDONLY	1
#define CLK_FREQ_CTRL	0

struct f_uac2_opts {
	struct usb_function_instance	func_inst;
	int				c_chmask;
	int				c_srate;
	int				c_ssize;
	int				req_number;
	struct mutex			lock;
	int				refcnt;
};

struct f_uac2 {
	struct g_audio g_audio;
	u8 ac_intf, as_out_intf;
	u8 as_out_alt;
};

static inline struct f_uac2 *func_to_uac2(struct usb_function *f)
{
	return container_of(f, struct f_uac2, g_audio.func);
}

/* --------- descriptors ------------- */

enum {
	STR_ASSOC,
	STR_IF_CTRL,
	STR_CLKSRC_OUT,
	STR_USB_IT,
	STR_IO_OT,
	STR_AS_OUT_ALT0,
	STR_AS_OUT_ALT1,
};

static char clksrc_out[12];

static struct usb_string strings_fn[] = {
	[STR_ASSOC].s = "BrickToDAP DAC",
	[STR_IF_CTRL].s = "BrickToDAP DAC",
	[STR_CLKSRC_OUT].s = clksrc_out,
	[STR_USB_IT].s = "USB Stream",
	[STR_IO_OT].s = "BrickToDAP DAC",
	[STR_AS_OUT_ALT0].s = "Playback Inactive",
	[STR_AS_OUT_ALT1].s = "Playback Active",
	{ },
};

static struct usb_gadget_strings str_fn = {
	.language = 0x0409,	/* en-us */
	.strings = strings_fn,
};

static struct usb_gadget_strings *fn_strings[] = {
	&str_fn,
	NULL,
};

static struct usb_interface_assoc_descriptor iad_desc = {
	.bLength = sizeof iad_desc,
	.bDescriptorType = USB_DT_INTERFACE_ASSOCIATION,
	.bInterfaceCount = 2,
	.bFunctionClass = USB_CLASS_AUDIO,
	.bFunctionSubClass = UAC2_FUNCTION_SUBCLASS_UNDEFINED,
	.bFunctionProtocol = UAC_VERSION_2,
};

static struct usb_interface_descriptor std_ac_if_desc = {
	.bLength = sizeof std_ac_if_desc,
	.bDescriptorType = USB_DT_INTERFACE,
	.bInterfaceClass = USB_CLASS_AUDIO,
	.bInterfaceSubClass = USB_SUBCLASS_AUDIOCONTROL,
	.bInterfaceProtocol = UAC_VERSION_2,
};

static struct uac_clock_source_descriptor out_clk_src_desc = {
	.bLength = sizeof out_clk_src_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,
	.bDescriptorSubtype = UAC2_CLOCK_SOURCE,
	.bClockID = USB_OUT_CLK_ID,
	.bmAttributes = UAC_CLOCK_SOURCE_TYPE_INT_FIXED,
	.bmControls = (CONTROL_RDONLY << CLK_FREQ_CTRL),
};

static struct uac2_input_terminal_descriptor usb_out_it_desc = {
	.bLength = sizeof usb_out_it_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,
	.bDescriptorSubtype = UAC_INPUT_TERMINAL,
	.bTerminalID = USB_OUT_IT_ID,
	.wTerminalType = cpu_to_le16(UAC_TERMINAL_STREAMING),
	.bCSourceID = USB_OUT_CLK_ID,
};

static struct uac2_output_terminal_descriptor io_out_ot_desc = {
	.bLength = sizeof io_out_ot_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,
	.bDescriptorSubtype = UAC_OUTPUT_TERMINAL,
	.bTerminalID = IO_OUT_OT_ID,
	.wTerminalType = cpu_to_le16(UAC_OUTPUT_TERMINAL_SPEAKER),
	.bSourceID = USB_OUT_IT_ID,
	.bCSourceID = USB_OUT_CLK_ID,
};

static struct uac2_ac_header_descriptor ac_hdr_desc = {
	.bLength = sizeof ac_hdr_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,
	.bDescriptorSubtype = UAC_MS_HEADER,
	.bcdADC = cpu_to_le16(0x200),
	.bCategory = UAC2_FUNCTION_DESKTOP_SPEAKER,
	/* UAC2 4.7.2: the total includes this header */
	.wTotalLength = cpu_to_le16(sizeof(struct uac2_ac_header_descriptor)
			+ sizeof(struct uac_clock_source_descriptor)
			+ sizeof(struct uac2_input_terminal_descriptor)
			+ sizeof(struct uac2_output_terminal_descriptor)),
};

static struct usb_interface_descriptor std_as_out_if0_desc = {
	.bLength = sizeof std_as_out_if0_desc,
	.bDescriptorType = USB_DT_INTERFACE,
	.bAlternateSetting = 0,
	.bNumEndpoints = 0,
	.bInterfaceClass = USB_CLASS_AUDIO,
	.bInterfaceSubClass = USB_SUBCLASS_AUDIOSTREAMING,
	.bInterfaceProtocol = UAC_VERSION_2,
};

static struct usb_interface_descriptor std_as_out_if1_desc = {
	.bLength = sizeof std_as_out_if1_desc,
	.bDescriptorType = USB_DT_INTERFACE,
	.bAlternateSetting = 1,
	.bNumEndpoints = 1,
	.bInterfaceClass = USB_CLASS_AUDIO,
	.bInterfaceSubClass = USB_SUBCLASS_AUDIOSTREAMING,
	.bInterfaceProtocol = UAC_VERSION_2,
};

static struct uac2_as_header_descriptor as_out_hdr_desc = {
	.bLength = sizeof as_out_hdr_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,
	.bDescriptorSubtype = UAC_AS_GENERAL,
	.bTerminalLink = USB_OUT_IT_ID,
	.bFormatType = UAC_FORMAT_TYPE_I,
	.bmFormats = cpu_to_le32(UAC_FORMAT_TYPE_I_PCM),
};

static struct uac2_format_type_i_descriptor as_out_fmt1_desc = {
	.bLength = sizeof as_out_fmt1_desc,
	.bDescriptorType = USB_DT_CS_INTERFACE,
	.bDescriptorSubtype = UAC_FORMAT_TYPE,
	.bFormatType = UAC_FORMAT_TYPE_I,
};

/* wMaxPacketSize (and the high-speed bInterval) are filled in at bind time */
static struct usb_endpoint_descriptor fs_epout_desc = {
	.bLength = USB_DT_ENDPOINT_SIZE,
	.bDescriptorType = USB_DT_ENDPOINT,
	.bEndpointAddress = USB_DIR_OUT,
	.bmAttributes = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ADAPTIVE,
	.bInterval = 1,
};

static struct usb_endpoint_descriptor hs_epout_desc = {
	.bLength = USB_DT_ENDPOINT_SIZE,
	.bDescriptorType = USB_DT_ENDPOINT,
	.bmAttributes = USB_ENDPOINT_XFER_ISOC | USB_ENDPOINT_SYNC_ADAPTIVE,
};

static struct uac2_iso_endpoint_descriptor as_iso_out_desc = {
	.bLength = sizeof as_iso_out_desc,
	.bDescriptorType = USB_DT_CS_ENDPOINT,
	.bDescriptorSubtype = UAC_EP_GENERAL,
};

#define SINK_DESCS(ep) {						\
	(struct usb_descriptor_header *)&iad_desc,			\
	(struct usb_descriptor_header *)&std_ac_if_desc,		\
	(struct usb_descriptor_header *)&ac_hdr_desc,			\
	(struct usb_descriptor_header *)&out_clk_src_desc,		\
	(struct usb_descriptor_header *)&usb_out_it_desc,		\
	(struct usb_descriptor_header *)&io_out_ot_desc,		\
	(struct usb_descriptor_header *)&std_as_out_if0_desc,		\
	(struct usb_descriptor_header *)&std_as_out_if1_desc,		\
	(struct usb_descriptor_header *)&as_out_hdr_desc,		\
	(struct usb_descriptor_header *)&as_out_fmt1_desc,		\
	(struct usb_descriptor_header *)&(ep),				\
	(struct usb_descriptor_header *)&as_iso_out_desc,		\
	NULL,								\
}

static struct usb_descriptor_header *fs_audio_desc[] = SINK_DESCS(fs_epout_desc);
static struct usb_descriptor_header *hs_audio_desc[] = SINK_DESCS(hs_epout_desc);

struct cntrl_range_lay3 {
	__le16	wNumSubRanges;
	__le32	dMIN;
	__le32	dMAX;
	__le32	dRES;
} __packed;

/* Largest packet for one service interval, with one spare frame for a host that runs fast */
static unsigned int packet_bytes(const struct f_uac2_opts *o, unsigned int packets_per_sec)
{
	return num_channels(o->c_chmask) * o->c_ssize *
		(DIV_ROUND_UP(o->c_srate, packets_per_sec) + 1);
}

/* --------- function ------------- */

static int
afunc_bind(struct usb_configuration *cfg, struct usb_function *fn)
{
	struct f_uac2 *uac2 = func_to_uac2(fn);
	struct g_audio *audio = &uac2->g_audio;
	struct usb_composite_dev *cdev = cfg->cdev;
	struct usb_gadget *gadget = cdev->gadget;
	struct f_uac2_opts *opts = container_of(fn->fi, struct f_uac2_opts, func_inst);
	struct usb_string *us;
	unsigned int fs_bytes, hs_bytes;
	int interval, ret;

	if (num_channels(opts->c_chmask) < 1 || opts->c_ssize < 2 || opts->c_ssize > 4 ||
	    opts->c_srate < 8000 || opts->c_srate > 384000 ||
	    opts->req_number < 2 || opts->req_number > SINK_MAX_REQ_NUM) {
		dev_err(&gadget->dev, "uac2: unsupported stream settings\n");
		return -EINVAL;
	}

	/* 1 ms packets when they fit, else 500 / 250 / 125 us */
	for (interval = 4; interval > 1; interval--)
		if (packet_bytes(opts, 8000 >> (interval - 1)) <= 1024)
			break;
	hs_bytes = packet_bytes(opts, 8000 >> (interval - 1));
	if (hs_bytes > 1024) {
		dev_err(&gadget->dev, "uac2: stream needs %u-byte packets\n", hs_bytes);
		return -EINVAL;
	}
	/*
	 * Never above the high-speed size: requests are sized for the larger of the two, and the
	 * Allwinner controller switches to DMA (unfit for ISO) when a request exceeds one packet.
	 * A full-speed link cannot carry the rates that this limits anyway.
	 */
	fs_bytes = min(packet_bytes(opts, 1000), hs_bytes);

	snprintf(clksrc_out, sizeof(clksrc_out), "%uHz", opts->c_srate);
	us = usb_gstrings_attach(cdev, fn_strings, ARRAY_SIZE(strings_fn));
	if (IS_ERR(us))
		return PTR_ERR(us);
	iad_desc.iFunction = us[STR_ASSOC].id;
	std_ac_if_desc.iInterface = us[STR_IF_CTRL].id;
	out_clk_src_desc.iClockSource = us[STR_CLKSRC_OUT].id;
	usb_out_it_desc.iTerminal = us[STR_USB_IT].id;
	io_out_ot_desc.iTerminal = us[STR_IO_OT].id;
	std_as_out_if0_desc.iInterface = us[STR_AS_OUT_ALT0].id;
	std_as_out_if1_desc.iInterface = us[STR_AS_OUT_ALT1].id;

	usb_out_it_desc.bNrChannels = num_channels(opts->c_chmask);
	usb_out_it_desc.bmChannelConfig = cpu_to_le32(opts->c_chmask);
	as_out_hdr_desc.bNrChannels = num_channels(opts->c_chmask);
	as_out_hdr_desc.bmChannelConfig = cpu_to_le32(opts->c_chmask);
	as_out_fmt1_desc.bSubslotSize = opts->c_ssize;
	as_out_fmt1_desc.bBitResolution = opts->c_ssize * 8;

	ret = usb_interface_id(cfg, fn);
	if (ret < 0)
		return ret;
	iad_desc.bFirstInterface = ret;
	std_ac_if_desc.bInterfaceNumber = ret;
	uac2->ac_intf = ret;

	ret = usb_interface_id(cfg, fn);
	if (ret < 0)
		return ret;
	std_as_out_if0_desc.bInterfaceNumber = ret;
	std_as_out_if1_desc.bInterfaceNumber = ret;
	uac2->as_out_intf = ret;
	uac2->as_out_alt = 0;

	audio->gadget = gadget;
	fs_epout_desc.bEndpointAddress = USB_DIR_OUT;
	fs_epout_desc.wMaxPacketSize = cpu_to_le16(fs_bytes);
	audio->out_ep = usb_ep_autoconfig(gadget, &fs_epout_desc);
	if (!audio->out_ep) {
		dev_err(&gadget->dev, "uac2: no isochronous OUT endpoint\n");
		return -ENODEV;
	}
	hs_epout_desc.bEndpointAddress = fs_epout_desc.bEndpointAddress;
	hs_epout_desc.wMaxPacketSize = cpu_to_le16(hs_bytes);
	hs_epout_desc.bInterval = interval;

	ret = usb_assign_descriptors(fn, fs_audio_desc, hs_audio_desc, NULL, NULL);
	if (ret)
		return ret;

	audio->out_ep_maxpsize = max(fs_bytes, hs_bytes);
	audio->params.p_chmask = 0;
	audio->params.c_chmask = opts->c_chmask;
	audio->params.c_srate = opts->c_srate;
	audio->params.c_ssize = opts->c_ssize;
	audio->params.req_number = opts->req_number;
	ret = g_audio_setup(audio, "BrickToDAP USB In", "UAC2_Gadget");
	if (ret)
		usb_free_all_descriptors(fn);
	return ret;
}

static int
afunc_set_alt(struct usb_function *fn, unsigned intf, unsigned alt)
{
	struct f_uac2 *uac2 = func_to_uac2(fn);

	if (intf == uac2->ac_intf)
		return alt ? -EINVAL : 0;
	if (intf != uac2->as_out_intf || alt > 1)
		return -EINVAL;

	/* A repeated SET_INTERFACE restarts the stream */
	u_audio_stop_capture(&uac2->g_audio);
	uac2->as_out_alt = alt;
	return alt ? u_audio_start_capture(&uac2->g_audio) : 0;
}

static int
afunc_get_alt(struct usb_function *fn, unsigned intf)
{
	struct f_uac2 *uac2 = func_to_uac2(fn);

	if (intf == uac2->ac_intf)
		return 0;
	if (intf == uac2->as_out_intf)
		return uac2->as_out_alt;
	return -EINVAL;
}

static void
afunc_disable(struct usb_function *fn)
{
	struct f_uac2 *uac2 = func_to_uac2(fn);

	uac2->as_out_alt = 0;
	u_audio_stop_capture(&uac2->g_audio);
}

/* The only control is the read-only sampling frequency of the clock source */
static int
clock_request(struct usb_function *fn, const struct usb_ctrlrequest *cr)
{
	struct f_uac2 *uac2 = func_to_uac2(fn);
	void *buf = fn->config->cdev->req->buf;
	u16 w_length = le16_to_cpu(cr->wLength);
	u16 w_index = le16_to_cpu(cr->wIndex);
	u8 selector = le16_to_cpu(cr->wValue) >> 8;
	__le32 rate = cpu_to_le32(uac2->g_audio.params.c_srate);

	if ((w_index & 0xff) != uac2->ac_intf || (w_index >> 8) != USB_OUT_CLK_ID)
		return -EOPNOTSUPP;

	if (!(cr->bRequestType & USB_DIR_IN)) {
		/* Some hosts set the one rate we offer: accept it and ignore the payload */
		if (cr->bRequest == UAC2_CS_CUR && selector == UAC2_CS_CONTROL_SAM_FREQ)
			return min_t(u16, w_length, sizeof(rate));
		return -EOPNOTSUPP;
	}

	if (cr->bRequest == UAC2_CS_CUR && selector == UAC2_CS_CONTROL_SAM_FREQ) {
		memcpy(buf, &rate, sizeof(rate));
		return min_t(u16, w_length, sizeof(rate));
	}
	if (cr->bRequest == UAC2_CS_CUR && selector == UAC2_CS_CONTROL_CLOCK_VALID) {
		*(u8 *)buf = 1;
		return min_t(u16, w_length, 1);
	}
	if (cr->bRequest == UAC2_CS_RANGE && selector == UAC2_CS_CONTROL_SAM_FREQ) {
		struct cntrl_range_lay3 r = {
			.wNumSubRanges = cpu_to_le16(1),
			.dMIN = rate,
			.dMAX = rate,
		};

		memcpy(buf, &r, sizeof(r));
		return min_t(u16, w_length, sizeof(r));
	}
	return -EOPNOTSUPP;
}

static int
afunc_setup(struct usb_function *fn, const struct usb_ctrlrequest *cr)
{
	struct usb_composite_dev *cdev = fn->config->cdev;
	struct usb_request *req = cdev->req;
	int value;

	if ((cr->bRequestType & USB_TYPE_MASK) != USB_TYPE_CLASS ||
	    (cr->bRequestType & USB_RECIP_MASK) != USB_RECIP_INTERFACE)
		return -EOPNOTSUPP;

	value = clock_request(fn, cr);
	if (value >= 0) {
		req->length = value;
		req->zero = value < le16_to_cpu(cr->wLength);
		value = usb_ep_queue(cdev->gadget->ep0, req, GFP_ATOMIC);
		if (value < 0)
			req->status = 0;
	}
	return value;
}

/* --------- configfs ------------- */

static inline struct f_uac2_opts *to_f_uac2_opts(struct config_item *item)
{
	return container_of(to_config_group(item), struct f_uac2_opts,
			    func_inst.group);
}

static void f_uac2_attr_release(struct config_item *item)
{
	usb_put_function_instance(&to_f_uac2_opts(item)->func_inst);
}

static struct configfs_item_operations f_uac2_item_ops = {
	.release	= f_uac2_attr_release,
};

#define UAC2_ATTRIBUTE(name)						\
static ssize_t f_uac2_opts_##name##_show(struct config_item *item,	\
					 char *page)			\
{									\
	struct f_uac2_opts *opts = to_f_uac2_opts(item);		\
	int result;							\
									\
	mutex_lock(&opts->lock);					\
	result = sprintf(page, "%u\n", opts->name);			\
	mutex_unlock(&opts->lock);					\
	return result;							\
}									\
									\
static ssize_t f_uac2_opts_##name##_store(struct config_item *item,	\
					  const char *page, size_t len)	\
{									\
	struct f_uac2_opts *opts = to_f_uac2_opts(item);		\
	u32 num;							\
	int ret = kstrtou32(page, 0, &num);				\
									\
	if (ret)							\
		return ret;						\
	mutex_lock(&opts->lock);					\
	if (opts->refcnt)						\
		ret = -EBUSY;						\
	else								\
		opts->name = num;					\
	mutex_unlock(&opts->lock);					\
	return ret ? ret : len;						\
}									\
									\
CONFIGFS_ATTR(f_uac2_opts_, name)

UAC2_ATTRIBUTE(c_chmask);
UAC2_ATTRIBUTE(c_srate);
UAC2_ATTRIBUTE(c_ssize);
UAC2_ATTRIBUTE(req_number);

static struct configfs_attribute *f_uac2_attrs[] = {
	&f_uac2_opts_attr_c_chmask,
	&f_uac2_opts_attr_c_srate,
	&f_uac2_opts_attr_c_ssize,
	&f_uac2_opts_attr_req_number,
	NULL,
};

static struct config_item_type f_uac2_func_type = {
	.ct_item_ops	= &f_uac2_item_ops,
	.ct_attrs	= f_uac2_attrs,
	.ct_owner	= THIS_MODULE,
};

static void afunc_free_inst(struct usb_function_instance *f)
{
	kfree(container_of(f, struct f_uac2_opts, func_inst));
}

static struct usb_function_instance *afunc_alloc_inst(void)
{
	struct f_uac2_opts *opts = kzalloc(sizeof(*opts), GFP_KERNEL);

	if (!opts)
		return ERR_PTR(-ENOMEM);

	mutex_init(&opts->lock);
	opts->func_inst.free_func_inst = afunc_free_inst;
	config_group_init_type_name(&opts->func_inst.group, "",
				    &f_uac2_func_type);

	opts->c_chmask = SINK_DEF_CHMASK;
	opts->c_srate = SINK_DEF_SRATE;
	opts->c_ssize = SINK_DEF_SSIZE;
	opts->req_number = SINK_DEF_REQ_NUM;
	return &opts->func_inst;
}

static void afunc_free(struct usb_function *f)
{
	struct f_uac2_opts *opts = container_of(f->fi, struct f_uac2_opts, func_inst);

	kfree(func_to_uac2(f));
	mutex_lock(&opts->lock);
	--opts->refcnt;
	mutex_unlock(&opts->lock);
}

static void afunc_unbind(struct usb_configuration *c, struct usb_function *f)
{
	struct g_audio *audio = func_to_g_audio(f);

	g_audio_cleanup(audio);
	usb_free_all_descriptors(f);
	audio->gadget = NULL;
}

static struct usb_function *afunc_alloc(struct usb_function_instance *fi)
{
	struct f_uac2_opts *opts = container_of(fi, struct f_uac2_opts, func_inst);
	struct f_uac2 *uac2 = kzalloc(sizeof(*uac2), GFP_KERNEL);
	struct usb_function *func;

	if (!uac2)
		return ERR_PTR(-ENOMEM);

	mutex_lock(&opts->lock);
	++opts->refcnt;
	mutex_unlock(&opts->lock);

	func = &uac2->g_audio.func;
	func->name = "uac2_func";
	func->bind = afunc_bind;
	func->unbind = afunc_unbind;
	func->set_alt = afunc_set_alt;
	func->get_alt = afunc_get_alt;
	func->disable = afunc_disable;
	func->setup = afunc_setup;
	func->free_func = afunc_free;
	return func;
}

DECLARE_USB_FUNCTION_INIT(uac2, afunc_alloc_inst, afunc_alloc);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("USB Audio Class 2.0 sink (host playback only, adaptive)");
MODULE_AUTHOR("Yadwinder Singh");
MODULE_AUTHOR("Jaswinder Singh");