#pragma once
/* USB audio in -> tube -> crossfeed -> clock matching -> oversampling -> ALSA out (EQ plugin). */
#include "bi_sound.h"
#include "brick_ipc.h"

/* What the computer sees: a sound card, both, or only a keyboard. */
/* DAC_MODE_BT takes its sound from a phone over Bluetooth instead of the USB port. */
typedef enum { DAC_MODE_SOUND, DAC_MODE_BOTH, DAC_MODE_KEYS, DAC_MODE_BT, DAC_MODE_COUNT } DacMode;

/* A USB DAC running faster than this loses packets whenever the GPU draws: keep the picture still. */
#define DAC_CALM_RATE 192000

typedef enum { DAC_USB_STARTING, DAC_USB_READY, DAC_USB_FAILED } DacUsb;

typedef struct {
    DacUsb       usb;
    int          usb_error;      /* exit code of dac.sh when usb == DAC_USB_FAILED */
    int          connected;      /* a computer has configured the device */
    int          receiving;
    int          in_rate, in_bits;
    int          out_ok, out_rate, out_bits, swr_rate;
    int          headphones;
    int          dac_present;    /* a USB DAC is on the top port, in use or not */
    BiAudioRoute route;          /* BI_ROUTE_USB or BI_ROUTE_BUILTIN */
    char         out_name[64];
    int          muted;
    unsigned     dropouts;       /* the output ran dry */
    unsigned     overruns;       /* the input was not read in time, sound was lost */
    double       ppm, queued_ms;
} DacStatus;

/* rate 0 or bits 0: the computer picks, the engine follows and reports it in in_rate / in_bits */
int  engine_start(DacMode mode, int rate, int bits);               /* takes over the USB port in the background */
void engine_stop(void);                              /* gives it back; takes about a second */
void engine_set_format(DacMode mode, int rate, int bits);          /* what the computer is offered */
void engine_set_sound(const BiSoundCfg *c);
void engine_reload_output(void);
void engine_set_muted(int on);
void engine_set_metering(int on);                    /* off while nobody can see the needles */
void engine_vu(float *l, float *r);                  /* linear RMS */
void engine_status(DacStatus *s);
