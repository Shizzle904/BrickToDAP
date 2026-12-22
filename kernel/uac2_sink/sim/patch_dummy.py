# dummy_hcd has no isochronous support; add it, paced by real time, for OUT streams.
# Also give it the endpoint list of the Allwinner controller (one ISO endpoint, either direction).
import re,sys
p=sys.argv[1]; s=open(p).read()
def sub(a,b,n=1):
    global s
    assert s.count(a)>=1,a
    s=s.replace(a,b,n)
i=s.index('	/* act like a pxa250'); j=s.index('#undef EP_INFO')
s=s[:i]+'''	EP_INFO("ep1in-bulk", USB_EP_CAPS(USB_EP_CAPS_TYPE_BULK, USB_EP_CAPS_DIR_IN)),
	EP_INFO("ep1out-bulk", USB_EP_CAPS(USB_EP_CAPS_TYPE_BULK, USB_EP_CAPS_DIR_OUT)),
	EP_INFO("ep2in-bulk", USB_EP_CAPS(USB_EP_CAPS_TYPE_BULK, USB_EP_CAPS_DIR_IN)),
	EP_INFO("ep2out-bulk", USB_EP_CAPS(USB_EP_CAPS_TYPE_BULK, USB_EP_CAPS_DIR_OUT)),
	EP_INFO("ep3-iso", USB_EP_CAPS(USB_EP_CAPS_TYPE_ISO, USB_EP_CAPS_DIR_ALL)),
	EP_INFO("ep4-int", USB_EP_CAPS(USB_EP_CAPS_TYPE_INT, USB_EP_CAPS_DIR_ALL)),

'''+s[j:]
sub('	unsigned			halted:1;','	u64				iso_next;\n	unsigned			halted:1;')
sub('	u32			miter_started;\n','	u32			miter_started;\n	int			iso_pkt;\n')
sub('	urbp->miter_started = 0;','	urbp->miter_started = 0;\n	urbp->iso_pkt = 0;')
sub('usb_ep_set_maxpacket_limit(&ep->ep, ~0);','usb_ep_set_maxpacket_limit(&ep->ep, strstr(ep_info[i].name, "-iso") ? 1024 : (u16)~0);')
sub('''/* drive both sides of the transfers; looks''','''static unsigned long iso_ok, iso_lost, iso_over;
module_param(iso_ok, ulong, 0444);
module_param(iso_lost, ulong, 0444);
module_param(iso_over, ulong, 0444);

/* returns 1 once every packet of the URB has been sent; dum->lock is held */
static int iso_out(struct dummy *dum, struct dummy_ep *ep, struct urbp *urbp)
{
	struct urb *urb = urbp->urb;
	u64 now = ktime_get_ns();
	u64 step = (u64)urb->interval *
		(dum->gadget.speed == USB_SPEED_HIGH ? 125000 : 1000000);

	if (ep->iso_next + 100000000ULL < now)
		ep->iso_next = now;
	while (urbp->iso_pkt < urb->number_of_packets) {
		struct usb_iso_packet_descriptor *d;
		struct dummy_request *req;
		unsigned int len;

		if (urb->unlinked || !ep->desc)
			return 1;
		if (ep->iso_next > now)
			return 0;
		ep->iso_next += step;
		d = &urb->iso_frame_desc[urbp->iso_pkt++];
		d->status = 0;
		d->actual_length = d->length;
		urb->actual_length += d->length;
		if (list_empty(&ep->queue)) {
			iso_lost++;
			continue;
		}
		req = list_first_entry(&ep->queue, struct dummy_request, queue);
		len = min(d->length, req->req.length);
		if (d->length > len || d->length > ep->ep.maxpacket)
			iso_over++;
		else
			iso_ok++;
		memcpy(req->req.buf, urb->transfer_buffer + d->offset, len);
		req->req.actual = len;
		req->req.status = 0;
		list_del_init(&req->queue);
		spin_unlock(&dum->lock);
		usb_gadget_giveback_request(&ep->ep, &req->req);
		spin_lock(&dum->lock);
	}
	return 1;
}

/* drive both sides of the transfers; looks''')
i=s.index('			/* FIXME is it urb->interval since the last xfer?\n			 * use urb->iso_frame_desc[i].')
j=s.index('			break;',i)
s=s[:i]+'''			if (usb_pipeout(urb->pipe))
				status = iso_out(dum, ep, urbp) ? 0 : -EINPROGRESS;
			else
				status = -ENOSYS;
'''+s[j:]
open(p,'w').write(s)