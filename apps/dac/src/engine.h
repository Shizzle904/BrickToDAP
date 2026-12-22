#pragma once
/* USB audio in -> tube -> crossfeed -> clock matching -> oversampling -> ALSA out (EQ plugin). */
#include "bi_sound.h"
#include "brick_ipc.h"

typedef enum { DAC_USB_STARTING, DAC_USB_READY, DAC_USB_FAILED } DacUsb;

typedef struct {
    DacUsb       usb;
    int          usb_error;      /* exit code of dac.sh when usb == DAC_USB_FAILED */
    int          connected;      /* a computer has configured the device */
    int          receiving;
    int          in_rate, in_bits;
    int          out_ok, out_rate, out_bits;
    int          headphones;
    BiAudioRoute route;          /* BI_ROUTE_USB or BI_ROUTE_BUILTIN */
    char         out_name[64];
    int          muted;
    unsigned     dropouts;
    double       ppm, queued_ms;
} DacStatus;

int  engine_start(int rate, int bits);               /* takes over the USB port in the background */
void engine_stop(void);                              /* gives it back; takes about a second */
void engine_set_format(int rate, int bits);          /* what the computer is offered */
void engine_set_sound(const BiSoundCfg *c);
void engine_reload_output(void);
void engine_set_muted(int on);
void engine_set_metering(int on);                    /* off while nobody can see the needles */
void engine_vu(float *l, float *r);                  /* linear RMS */
void engine_status(DacStatus *s);
