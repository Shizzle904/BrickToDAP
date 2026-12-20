#ifndef USBAUDIO_INTERNAL_H
#define USBAUDIO_INTERNAL_H

#include "usbaudio_link.h"
#include "sysfs_util.h"
#include <eq_common.h>

#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

typedef struct {
    time_t sec;
    long   nsec;
    off_t  size;
    ino_t  ino;
    int    valid;
} FileStamp;

/* Shared link state owned by usbaudio_link.c */
extern UsbLinkState g_usblink_state;

/* FileStamp & numeric helpers */
static inline int usblink_stamp_matches(const FileStamp *a, const struct stat *st) {
    return a->valid && a->sec == st->st_mtime &&
           a->nsec == st->st_mtim.tv_nsec &&
           a->size == st->st_size && a->ino == st->st_ino;
}

static inline void usblink_stamp_set(FileStamp *a, const struct stat *st) {
    a->sec = st->st_mtime;
    a->nsec = st->st_mtim.tv_nsec;
    a->size = st->st_size;
    a->ino = st->st_ino;
    a->valid = 1;
}

static inline float usblink_clamp_f(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline double usblink_clamp_d(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline char *usblink_read_whole_file(const char *path) {
    return file_read_all(path, 512 * 1024);
}

static inline int usblink_write_file_atomic(const char *path, const char *data) {
    return file_write_atomic(path, data, strlen(data), 0);
}

/* usbaudio_procfs.c */
void usbaudio_procfs_query_caps(int card_idx, int *out_rates, int *out_n, int max_rates,
                                unsigned int *out_fmt_mask, int *out_max_native_dsd_osr);

/* usbaudio_eq.c */
void        usbaudio_eq_init(void);
void        usbaudio_eq_load_presets_if_changed(int force);
void        usbaudio_eq_load_settings_if_changed(int force);
const char *usbaudio_eq_localized_preset_name(int idx);

#endif /* USBAUDIO_INTERNAL_H */
