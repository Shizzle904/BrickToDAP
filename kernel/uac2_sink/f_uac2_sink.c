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
 *  - the PCM side is the shared u_audio.c with u_audio.patch.
 *
 * c_auto lets the host pick the format. Bit 0: any usual rate up to c_srate. Bit 1: 16, 24 or 32 bit.
 * c_now tells user space what it picked ("rate bytes streaming"). A change stops the recording,
 * which then has to be opened again.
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
#define CONTROL_RDWR	3
#define CLK_FREQ_CTRL	0

#define AUTO_RATE	1
#define AUTO_SIZE	2

/* with AUTO_SIZE, alternate settings 1 to 3 carry 2, 3 and 4 bytes per sample */
#define AUTO_ALTS	3

static const u32 auto_rates[] = {
	44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000
};

struct f_uac2_opts {
	struct usb_function_instance	func_inst;
	int				c_chmask;
	int				c_srate;
	int				c_ssize;
	int				c_auto;
	int				req_number;
	u32				now;	/* rate << 4 | streaming << 3 | bytes */
	struct mutex			lock;
	int				refcnt;
};

struct f_uac2 {
	struct g_audio g_audio;
	u8 ac_intf, as_out_intf;
	u8 as_out_alt;
	struct f_uac2_opts *opts;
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

static struct usb_interface_descriptor auto_if_desc[AUTO_ALTS];
static struct uac2_format_type_i_descriptor auto_fmt_desc[AUTO_ALTS];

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

#define SINK_ALT(ifd, fmt, ep)						\
	(struct usb_descriptor_header *)&(ifd),				\
	(struct usb_descriptor_header *)&as_out_hdr_desc,		\
	(struct usb_descriptor_header *)&(fmt),				\
	(struct usb_descriptor_header *)&(ep),				\
	(struct usb_descriptor_header *)&as_iso_out_desc

#define SINK_DESCS(...) {						\
	(struct usb_descriptor_header *)&iad_desc,			\
	(struct usb_descriptor_header *)&std_ac_if_desc,		\
	(struct usb_descriptor_header *)&ac_hdr_desc,			\
	(struct usb_descriptor_header *)&out_clk_src_desc,		\
	(struct usb_descriptor_header *)&usb_out_it_desc,		\
	(struct usb_descriptor_header *)&io_out_ot_desc,		\
	(struct usb_descriptor_header *)&std_as_out_if0_desc,		\
	__VA_ARGS__,							\
	NULL,								\
}

/* All settings share one endpoint descriptor: config_ep_by_speed() only looks at the address. */
#define AUTO_DESCS(ep) SINK_DESCS(					\
	SINK_ALT(auto_if_desc[0], auto_fmt_desc[0], ep),		\
	SINK_ALT(auto_if_desc[1], auto_fmt_desc[1], ep),		\
	SINK_ALT(auto_if_desc[2], auto_fmt_desc[2], ep))

static struct usb_descriptor_header *fs_audio_desc[] =
	SINK_DESCS(SINK_ALT(std_as_out_if1_desc, as_out_fmt1_desc, fs_epout_desc));
static struct usb_descriptor_header *hs_audio_desc[] =
	SINK_DESCS(SINK_ALT(std_as_out_if1_desc, as_out_fmt1_desc, hs_epout_desc));
static struct usb_descriptor_header *fs_auto_desc[] = AUTO_DESCS(fs_epout_desc);
static struct usb_descriptor_header *hs_auto_desc[] = AUTO_DESCS(hs_epout_desc);

struct cntrl_range_lay3 {
	__le16	wNumSubRanges;
	struct {
		__le32	dMIN;
		__le32	dMAX;
		__le32	dRES;
	} __packed r[ARRAY_SIZE(auto_rates)];
} __packed;

/* Largest packet for one service interval, with one spare frame for a host that runs fast */
static unsigned int packet_bytes(const struct f_uac2_opts *o, unsigned int packets_per_sec)
{
	return num_channels(o->c_chmask) * (o->c_auto & AUTO_SIZE ? AUTO_ALTS + 1 : o->c_ssize) *
		(DIV_ROUND_UP(o->c_srate, packets_per_sec) + 1);
}

/* The format the host has picked. Called from the control request and from set_alt. */
static void set_format(struct f_uac2 *uac2, u32 rate, int ssize, int streaming)
{
	WRITE_ONCE(uac2->opts->now, rate << 4 | (streaming ? 8 : 0) | ssize);
	u_audio_set_capture_format(&uac2->g_audio, rate, ssize);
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
	int i, interval, ret;

	if (num_channels(opts->c_chmask) < 1 || opts->c_ssize < 2 || opts->c_ssize > 4 ||
	    opts->c_srate < (opts->c_auto & AUTO_RATE ? 44100 : 8000) || opts->c_srate > 384000 ||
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

	if (opts->c_auto & AUTO_RATE)
		strlcpy(clksrc_out, "Auto", sizeof(clksrc_out));
	else
		snprintf(clksrc_out, sizeof(clksrc_out), "%uHz", opts->c_srate);
	out_clk_src_desc.bmAttributes = opts->c_auto & AUTO_RATE ?
		UAC_CLOCK_SOURCE_TYPE_INT_PROG : UAC_CLOCK_SOURCE_TYPE_INT_FIXED;
	out_clk_src_desc.bmControls =
		(opts->c_auto & AUTO_RATE ? CONTROL_RDWR : CONTROL_RDONLY) << CLK_FREQ_CTRL;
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
	for (i = 0; i < AUTO_ALTS; i++) {
		auto_if_desc[i] = std_as_out_if1_desc;
		auto_if_desc[i].bAlternateSetting = i + 1;
		auto_fmt_desc[i] = as_out_fmt1_desc;
		auto_fmt_desc[i].bSubslotSize = i + 2;
		auto_fmt_desc[i].bBitResolution = (i + 2) * 8;
	}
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

	if (opts->c_auto & AUTO_SIZE)
		ret = usb_assign_descriptors(fn, fs_auto_desc, hs_auto_desc, NULL, NULL);
	else
		ret = usb_assign_descriptors(fn, fs_audio_desc, hs_audio_desc, NULL, NULL);
	if (ret)
		return ret;

	audio->out_ep_maxpsize = max(fs_bytes, hs_bytes);
	audio->params.p_chmask = 0;
	audio->params.c_chmask = opts->c_chmask;
	audio->params.c_srate = opts->c_auto & AUTO_RATE ? min(opts->c_srate, 48000) : opts->c_srate;
	audio->params.c_ssize = opts->c_ssize;
	uac2->opts = opts;
	WRITE_ONCE(opts->now, audio->params.c_srate << 4 | opts->c_ssize);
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
	struct uac_params *params = &uac2->g_audio.params;

	if (intf == uac2->ac_intf)
		return alt ? -EINVAL : 0;
	if (intf != uac2->as_out_intf || alt > (uac2->opts->c_auto & AUTO_SIZE ? AUTO_ALTS : 1))
		return -EINVAL;

	/* A repeated SET_INTERFACE restarts the stream */
	u_audio_stop_capture(&uac2->g_audio);
	uac2->as_out_alt = alt;
	set_format(uac2, params->c_srate,
		   alt && (uac2->opts->c_auto & AUTO_SIZE) ? alt + 1 : params->c_ssize, alt);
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
	set_format(uac2, uac2->g_audio.params.c_srate, uac2->g_audio.params.c_ssize, 0);
}

static bool rate_offered(const struct f_uac2_opts *opts, u32 rate)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(auto_rates); i++)
		if (auto_rates[i] == rate)
			return rate <= opts->c_srate;
	return false;
}

/* The rate itself arrives after the request; composite_setup() resets req for the next one */
static void rate_received(struct usb_ep *ep, struct usb_request *req)
{
	struct f_uac2 *uac2 = req->context;
	__le32 val;
	u32 rate;

	if (req->status || req->actual != sizeof(val))
		return;
	memcpy(&val, req->buf, sizeof(val));
	rate = le32_to_cpu(val);
	/* A rate that was never offered changes nothing; the host sees that when it reads it back */
	if (rate_offered(uac2->opts, rate))
		set_format(uac2, rate, uac2->g_audio.params.c_ssize, uac2->as_out_alt);
}

/* The only control is the sampling frequency of the clock source */
static int
clock_request(struct usb_function *fn, const struct usb_ctrlrequest *cr)
{
	struct f_uac2 *uac2 = func_to_uac2(fn);
	struct usb_request *req = fn->config->cdev->req;
	void *buf = req->buf;
	u16 w_length = le16_to_cpu(cr->wLength);
	u16 w_index = le16_to_cpu(cr->wIndex);
	u8 selector = le16_to_cpu(cr->wValue) >> 8;
	__le32 rate = cpu_to_le32(uac2->g_audio.params.c_srate);

	if ((w_index & 0xff) != uac2->ac_intf || (w_index >> 8) != USB_OUT_CLK_ID)
		return -EOPNOTSUPP;

	if (!(cr->bRequestType & USB_DIR_IN)) {
		if (cr->bRequest != UAC2_CS_CUR || selector != UAC2_CS_CONTROL_SAM_FREQ)
			return -EOPNOTSUPP;
		/* Some hosts set the rate even if it is the only one: accept that and ignore it */
		if (uac2->opts->c_auto & AUTO_RATE) {
			if (w_length != sizeof(rate))
				return -EOPNOTSUPP;
			req->context = uac2;
			req->complete = rate_received;
		}
		return min_t(u16, w_length, sizeof(rate));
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
		struct cntrl_range_lay3 r = { };
		int i, n = 0;

		if (!(uac2->opts->c_auto & AUTO_RATE))
			r.r[n].dMIN = r.r[n].dMAX = rate, n++;
		else
			for (i = 0; i < ARRAY_SIZE(auto_rates); i++)
				if (rate_offered(uac2->opts, auto_rates[i])) {
					r.r[n].dMIN = cpu_to_le32(auto_rates[i]);
					r.r[n].dMAX = r.r[n].dMIN;
					n++;
				}
		r.wNumSubRanges = cpu_to_le16(n);
		memcpy(buf, &r, sizeof(r));
		return min_t(u16, w_length, offsetof(struct cntrl_range_lay3, r) + n * sizeof(r.r[0]));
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
UAC2_ATTRIBUTE(c_auto);
UAC2_ATTRIBUTE(req_number);

static ssize_t f_uac2_opts_c_now_show(struct config_item *item, char *page)
{
	u32 now = READ_ONCE(to_f_uac2_opts(item)->now);

	return sprintf(page, "%u %u %u\n", now >> 4, now & 7, now >> 3 & 1);
}

CONFIGFS_ATTR_RO(f_uac2_opts_, c_now);

static struct configfs_attribute *f_uac2_attrs[] = {
	&f_uac2_opts_attr_c_chmask,
	&f_uac2_opts_attr_c_srate,
	&f_uac2_opts_attr_c_ssize,
	&f_uac2_opts_attr_c_auto,
	&f_uac2_opts_attr_c_now,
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