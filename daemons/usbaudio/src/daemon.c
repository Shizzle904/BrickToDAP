#define _GNU_SOURCE

#include <eq_common.h>
#include <hp_balance.h>
#include "brick_ipc.h"
#include "cJSON.h"
#include "usb_logic.h"

#include <alloca.h>
#include <alsa/asoundlib.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;
static char g_appdir[256] = "/mnt/SDCARD/Apps/UsbAudio";

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static FILE  *g_log_fp = NULL;
static size_t g_log_bytes = 0;

static void log_close(void) {
    if (g_log_fp) {
        fflush(g_log_fp);
        fclose(g_log_fp);
        g_log_fp = NULL;
        g_log_bytes = 0;
    }
}

static void log_msg(const char *fmt, ...) {
    if (g_log_fp && g_log_bytes > 131072) {
        fclose(g_log_fp);
        g_log_fp = fopen(USBEQ_DAEMON_LOG, "w");
        g_log_bytes = 0;
        if (g_log_fp) setvbuf(g_log_fp, NULL, _IOLBF, 0);
    }
    if (!g_log_fp) {
        struct stat st;
        if (stat(USBEQ_DAEMON_LOG, &st) == 0 && st.st_size > 131072) {
            g_log_fp = fopen(USBEQ_DAEMON_LOG, "w");
            g_log_bytes = 0;
        } else {
            g_log_fp = fopen(USBEQ_DAEMON_LOG, "a");
            g_log_bytes = (stat(USBEQ_DAEMON_LOG, &st) == 0 && st.st_size > 0) ? (size_t)st.st_size : 0;
        }
        if (!g_log_fp) return;
        setvbuf(g_log_fp, NULL, _IOLBF, 0);
    }
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char tbuf[32];
    strftime(tbuf, sizeof(tbuf), "%m-%d %H:%M:%S", &tm_now);
    int n1 = fprintf(g_log_fp, "[%s] ", tbuf);
    va_list ap;
    va_start(ap, fmt);
    int n2 = vfprintf(g_log_fp, fmt, ap);
    va_end(ap);
    fputc('\n', g_log_fp);
    if (n1 > 0) g_log_bytes += (size_t)n1;
    if (n2 > 0) g_log_bytes += (size_t)n2;
    g_log_bytes += 1;
}

static int read_self_rss_kb(void) {
    FILE *fp = fopen("/proc/self/status", "r");
    if (!fp) return 0;
    char line[128];
    int rss = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "VmRSS:", 6) == 0) {
            rss = atoi(line + 6);
            break;
        }
    }
    fclose(fp);
    return rss;
}

static int write_pid_file(void) {
    FILE *fp = fopen(USBEQ_DAEMON_PID, "w");
    if (!fp) return -1;
    fprintf(fp, "%d\n", (int)getpid());
    fclose(fp);
    return 0;
}

/* TrimUI Brick card 0 digital volume bijection:
 * vol 0 -> 63; vol 1..20 -> (20 - vol) * 38 / 20
 */
static const int k_card0_vol_table[21] = {
    63, 36, 34, 32, 30, 28, 26, 24, 22, 20,
    19, 17, 15, 13, 11,  9,  7,  5,  3,  1, 0
};

static int map_card0_raw_to_vol(long raw) {
    int best_vol = 0;
    long best_diff = 100000;
    for (int v = 0; v <= 20; v++) {
        long d = raw - k_card0_vol_table[v];
        if (d < 0) d = -d;
        if (d < best_diff) {
            best_diff = d;
            best_vol = v;
        }
    }
    return best_vol;
}

static int is_usb_audio_card(int idx) {
    if (idx < 0) return 0;
    char p[64];
    snprintf(p, sizeof(p), "/proc/asound/card%d/usbid", idx);
    if (access(p, F_OK) == 0) return 1;
    snprintf(p, sizeof(p), "/proc/asound/card%d/stream0", idx);
    return (access(p, F_OK) == 0) ? 1 : 0;
}

static int open_card0_ctl(snd_ctl_t **out_ctl, unsigned int *out_numid) {
    snd_ctl_t *ctl = NULL;
    /* Open built-in Allwinner audiocodec by ALSA card ID so it works even when
     * a USB DAC plugged in at boot enumerates as card 0 and audiocodec shifts to card 1. */
    if (snd_ctl_open(&ctl, "hw:audiocodec", SND_CTL_NONBLOCK) < 0) {
        if (is_usb_audio_card(0) || snd_ctl_open(&ctl, "hw:0", SND_CTL_NONBLOCK) < 0) {
            return -1;
        }
    }
    snd_ctl_subscribe_events(ctl, 1);

    snd_ctl_elem_list_t *list;
    snd_ctl_elem_list_alloca(&list);
    if (snd_ctl_elem_list(ctl, list) < 0) {
        snd_ctl_close(ctl);
        return -1;
    }
    unsigned int count = snd_ctl_elem_list_get_count(list);
    unsigned int found_numid = 0;
    if (count > 0 && snd_ctl_elem_list_alloc_space(list, count) == 0) {
        if (snd_ctl_elem_list(ctl, list) >= 0) {
            for (unsigned int i = 0; i < count; i++) {
                const char *nm = snd_ctl_elem_list_get_name(list, i);
                if (nm && strcmp(nm, "digital volume") == 0) {
                    found_numid = snd_ctl_elem_list_get_numid(list, i);
                    break;
                }
            }
        }
        snd_ctl_elem_list_free_space(list);
    }
    if (found_numid == 0) found_numid = 4; /* fallback known numid */
    *out_ctl = ctl;
    *out_numid = found_numid;
    return 0;
}

static int read_card0_sys_vol(snd_ctl_t *ctl, unsigned int numid, int *out_vol) {
    if (!ctl) return -1;
    snd_ctl_elem_id_t *id;
    snd_ctl_elem_value_t *val;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_numid(id, numid);
    snd_ctl_elem_value_set_id(val, id);
    if (snd_ctl_elem_read(ctl, val) < 0) return -1;
    long raw = snd_ctl_elem_value_get_integer(val, 0);
    *out_vol = map_card0_raw_to_vol(raw);
    return 0;
}

static int write_card0_sys_vol(snd_ctl_t *ctl, unsigned int numid, int vol) {
    if (!ctl) return -1;
    if (vol < 0) vol = 0;
    if (vol > 20) vol = 20;
    snd_ctl_elem_id_t *id;
    snd_ctl_elem_value_t *val;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_numid(id, numid);
    snd_ctl_elem_value_set_id(val, id);
    snd_ctl_elem_value_set_integer(val, 0, k_card0_vol_table[vol]);
    return (snd_ctl_elem_write(ctl, val) < 0) ? -1 : 0;
}

/* TrimUI libshmvar.so runtime loader (zero extra NEEDED dep).
 * keymon updates shmvar key 0 ("vol", 0..20) on every Brick hardware VOL+/VOL-
 * press, even when a USB DAC booted as card 0 and keymon's hardcoded hw:0 mixer
 * call fails. Monitoring shmvar keeps Brick volume keys working in ALL card orders. */
typedef struct {
    int   id;
    void *addr;
    char  pad[48];
} TrimuiKeyShmInfo;

typedef int (*fn_init_key_shm)(TrimuiKeyShmInfo *);
typedef int (*fn_get_key_shm)(TrimuiKeyShmInfo *, int);
typedef int (*fn_set_key_shm)(TrimuiKeyShmInfo *, int, int);
typedef int (*fn_uninit_key_shm)(TrimuiKeyShmInfo *);

static void             *g_shmvar_dl = NULL;
static TrimuiKeyShmInfo  g_keyshm;
static int               g_keyshm_ok = 0;
static fn_init_key_shm   g_fn_init_shm = NULL;
static fn_get_key_shm    g_fn_get_shm = NULL;
static fn_set_key_shm    g_fn_set_shm = NULL;
static fn_uninit_key_shm g_fn_uninit_shm = NULL;

static void shmvar_init(void) {
    memset(&g_keyshm, 0, sizeof(g_keyshm));
    g_keyshm.id = -1;
    g_keyshm.addr = (void *)-1;
    void *dl = dlopen("/usr/trimui/lib/libshmvar.so", RTLD_LAZY);
    if (!dl) dl = dlopen("libshmvar.so", RTLD_LAZY);
    if (!dl) return;
    g_fn_init_shm   = (fn_init_key_shm)dlsym(dl, "InitKeyShm");
    g_fn_get_shm    = (fn_get_key_shm)dlsym(dl, "GetKeyShm");
    g_fn_set_shm    = (fn_set_key_shm)dlsym(dl, "SetKeyShm");
    g_fn_uninit_shm = (fn_uninit_key_shm)dlsym(dl, "UninitKeyShm");
    if (!g_fn_init_shm || !g_fn_get_shm || !g_fn_set_shm) {
        dlclose(dl);
        return;
    }
    if (g_fn_init_shm(&g_keyshm) == 0 && g_keyshm.addr && g_keyshm.addr != (void *)-1) {
        g_shmvar_dl = dl;
        g_keyshm_ok = 1;
        log_msg("Attached TrimUI libshmvar.so (vol=%d)", g_fn_get_shm(&g_keyshm, 0));
    } else {
        dlclose(dl);
    }
}

static void shmvar_close(void) {
    if (g_keyshm_ok && g_fn_uninit_shm) {
        g_fn_uninit_shm(&g_keyshm);
    }
    g_keyshm_ok = 0;
    if (g_shmvar_dl) {
        dlclose(g_shmvar_dl);
        g_shmvar_dl = NULL;
    }
}

static int shmvar_read_vol(int *out_vol) {
    if (!g_keyshm_ok || !g_fn_get_shm) return -1;
    int v = g_fn_get_shm(&g_keyshm, 0);
    if (v < 0 || v > 20) return -1;
    *out_vol = v;
    return 0;
}

static void sync_shmvar_vol(int vol) {
    if (vol < 0) vol = 0;
    if (vol > 20) vol = 20;
    if (g_keyshm_ok && g_fn_set_shm) {
        g_fn_set_shm(&g_keyshm, 0, vol);
        return;
    }
    if (access("/usr/trimui/bin/shmvar", X_OK) != 0) return;
    char vbuf[16];
    snprintf(vbuf, sizeof(vbuf), "%d", vol);
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execl("/usr/trimui/bin/shmvar", "shmvar", "vol", vbuf, (char *)NULL);
        _exit(127);
    } else if (pid > 0) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
}

static int is_usbdsd_lock_active(void) {
    if (bi_usbdsd_is_locked()) return 1;
    unlink("/tmp/usbaudio_usbdsd.lock");
    return 0;
}

/* Is a USB audio device physically there? The interfaces stay in sysfs while a player has
 * detached snd-usb-audio for Native DSD, and vanish when the DAC is pulled out. */
static int usb_audio_device_present(void) {
    DIR *dir = opendir("/sys/bus/usb/devices");
    if (!dir) return 1; /* cannot tell: keep trusting the player's lock */
    int found = 0;
    struct dirent *de;
    while (!found && (de = readdir(dir)) != NULL) {
        if (!strchr(de->d_name, ':')) continue; /* interfaces only */
        char path[320];
        snprintf(path, sizeof(path), "/sys/bus/usb/devices/%s/bInterfaceClass", de->d_name);
        FILE *fp = fopen(path, "r");
        if (!fp) continue;
        char cls[8] = "";
        if (fgets(cls, (int)sizeof(cls), fp) && strncmp(cls, "01", 2) == 0) found = 1;
        fclose(fp);
    }
    closedir(dir);
    return found;
}

static void osd_show_volume(int vol) {
    if (access("/tmp/trimui_osd", W_OK) != 0) return;
    FILE *fp = fopen("/tmp/trimui_osd/osd_toast_msg", "w");
    if (!fp) return;
    fprintf(fp,
            "{\n"
            "  \"type\":\"volume\",\n"
            "  \"id\":\"com.trimui.osd.msg.volumeglobal\",\n"
            "  \"duration\":1000,\n"
            "  \"size\":0,\n"
            "  \"x\":40,\n"
            "  \"y\":80,\n"
            "  \"w\":300,\n"
            "  \"h\":80,\n"
            "  \"message\":\"%d / 20\",\n"
            "  \"font\":\"\",\n"
            "  \"bg\":\"\",\n"
            "  \"icon\":\"\",\n"
            "  \"fontsize\":24,\n"
            "  \"fontcolor\":\"FFFFFFFF\"\n"
            "}\n",
            vol);
    fclose(fp);
}

static void osd_show_dac_toast(const char *msg) {
    if (!msg || !msg[0] || access("/tmp/trimui_osd", W_OK) != 0) return;
    FILE *fp = fopen("/tmp/trimui_osd/osd_toast_msg", "w");
    if (!fp) return;
    fprintf(fp,
            "{\n"
            "  \"type\":\"default\",\n"
            "  \"id\":\"com.usbaudio.osd.dacbtn\",\n"
            "  \"duration\":900,\n"
            "  \"size\":0,\n"
            "  \"x\":362,\n"
            "  \"y\":620,\n"
            "  \"w\":300,\n"
            "  \"h\":68,\n"
            "  \"message\":\"%s\",\n"
            "  \"font\":\"\",\n"
            "  \"bg\":\"\",\n"
            "  \"icon\":\"\",\n"
            "  \"fontsize\":22,\n"
            "  \"fontcolor\":\"FFFFFFFF\"\n"
            "}\n",
            msg);
    fclose(fp);
}

/* ============================ USB DAC HID button capture ============================ */
#define MAX_HID_FDS 4
#ifndef KEY_VOICECOMMAND
#define KEY_VOICECOMMAND 582
#endif

typedef struct {
    int            fd;
    int            grabbed;
    char           dev_name[32];
    char           name[128];
    unsigned short vid;
    unsigned short pid;
} HidDevice;

static HidDevice g_hids[MAX_HID_FDS];
static int g_volkey_fd = -1;

static void volkey_close(void) {
    if (g_volkey_fd >= 0) {
        close(g_volkey_fd);
        g_volkey_fd = -1;
    }
}

static void hid_init_slots(void) {
    for (int i = 0; i < MAX_HID_FDS; i++) {
        memset(&g_hids[i], 0, sizeof(g_hids[i]));
        g_hids[i].fd = -1;
    }
}

static void hid_close_slot(int idx) {
    if (idx < 0 || idx >= MAX_HID_FDS) return;
    if (g_hids[idx].fd >= 0) {
        if (g_hids[idx].grabbed) {
            ioctl(g_hids[idx].fd, EVIOCGRAB, (void *)0);
        }
        close(g_hids[idx].fd);
        log_msg("[HID] Closed %s (%s)", g_hids[idx].dev_name, g_hids[idx].name);
    }
    memset(&g_hids[idx], 0, sizeof(g_hids[idx]));
    g_hids[idx].fd = -1;
}

static void hid_close_all(void) {
    for (int i = 0; i < MAX_HID_FDS; i++) {
        hid_close_slot(i);
    }
}

static int ev_test_bit(int bit, const unsigned long *arr, size_t nbytes) {
    size_t bits_per_long = sizeof(unsigned long) * 8;
    size_t idx = (size_t)bit / bits_per_long;
    if ((idx + 1) * sizeof(unsigned long) > nbytes) return 0;
    return (arr[idx] & (1UL << ((size_t)bit % bits_per_long))) != 0;
}

static void volkey_open_if_needed(void) {
    if (g_volkey_fd >= 0) return;
    DIR *dir = opendir("/dev/input");
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        if (de->d_name[5] < '0' || de->d_name[5] > '9') continue;
        char dev_path[280];
        snprintf(dev_path, sizeof(dev_path), "/dev/input/%s", de->d_name);
        int fd = open(dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        struct input_id id;
        memset(&id, 0, sizeof(id));
        if (ioctl(fd, EVIOCGID, &id) < 0 || id.bustype == BUS_USB) {
            close(fd);
            continue;
        }
        unsigned long keybits[(KEY_MAX + sizeof(unsigned long) * 8) / (sizeof(unsigned long) * 8)];
        memset(keybits, 0, sizeof(keybits));
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0 ||
            !ev_test_bit(KEY_VOLUMEUP, keybits, sizeof(keybits)) ||
            !ev_test_bit(KEY_VOLUMEDOWN, keybits, sizeof(keybits))) {
            close(fd);
            continue;
        }
        g_volkey_fd = fd;
        log_msg("[VOLKEY] Watching built-in volume keys on %s (no grab)", dev_path);
        break;
    }
    closedir(dir);
}

static int is_usb_sysfs_input(const char *ev_name) {
    char link_path[320];
    char resolved[PATH_MAX];
    snprintf(link_path, sizeof(link_path), "/sys/class/input/%.255s/device", ev_name);
    if (!realpath(link_path, resolved)) return 0;
    return (strstr(resolved, "/usb") != NULL) ? 1 : 0;
}

static int hid_already_open(const char *ev_name) {
    for (int i = 0; i < MAX_HID_FDS; i++) {
        if (g_hids[i].fd >= 0 && strcmp(g_hids[i].dev_name, ev_name) == 0) return 1;
    }
    return 0;
}

static int hid_rescan_usb_devices(void) {
    int changed = 0;
    /* Drop any device whose node disappeared */
    for (int i = 0; i < MAX_HID_FDS; i++) {
        if (g_hids[i].fd >= 0) {
            char p[64];
            snprintf(p, sizeof(p), "/dev/input/%s", g_hids[i].dev_name);
            if (access(p, F_OK) != 0) {
                hid_close_slot(i);
                changed = 1;
            }
        }
    }

    DIR *dir = opendir("/dev/input");
    if (!dir) return changed;

    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        if (de->d_name[5] < '0' || de->d_name[5] > '9') continue;
        if (hid_already_open(de->d_name)) continue;
        if (!is_usb_sysfs_input(de->d_name)) continue;

        int slot = -1;
        for (int i = 0; i < MAX_HID_FDS; i++) {
            if (g_hids[i].fd < 0) { slot = i; break; }
        }
        if (slot < 0) break;

        char dev_path[280];
        snprintf(dev_path, sizeof(dev_path), "/dev/input/%s", de->d_name);
        int fd = open(dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        struct input_id id;
        memset(&id, 0, sizeof(id));
        if (ioctl(fd, EVIOCGID, &id) < 0 || id.bustype != BUS_USB) {
            close(fd);
            continue;
        }

        unsigned long keybits[(KEY_MAX + sizeof(unsigned long) * 8) / (sizeof(unsigned long) * 8)];
        memset(keybits, 0, sizeof(keybits));
        if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0) {
            close(fd);
            continue;
        }

        /* Must declare media/volume Consumer Control keys and NOT be a full QWERTY keyboard */
        int has_media = ev_test_bit(KEY_VOLUMEUP, keybits, sizeof(keybits)) ||
                        ev_test_bit(KEY_VOLUMEDOWN, keybits, sizeof(keybits)) ||
                        ev_test_bit(KEY_MUTE, keybits, sizeof(keybits)) ||
                        ev_test_bit(KEY_PLAYPAUSE, keybits, sizeof(keybits)) ||
                        ev_test_bit(KEY_PLAY, keybits, sizeof(keybits)) ||
                        ev_test_bit(KEY_PAUSE, keybits, sizeof(keybits)) ||
                        ev_test_bit(KEY_NEXTSONG, keybits, sizeof(keybits)) ||
                        ev_test_bit(KEY_PREVIOUSSONG, keybits, sizeof(keybits)) ||
                        ev_test_bit(KEY_STOPCD, keybits, sizeof(keybits));
        int is_qwerty = ev_test_bit(KEY_A, keybits, sizeof(keybits)) &&
                        ev_test_bit(KEY_ENTER, keybits, sizeof(keybits)) &&
                        ev_test_bit(KEY_SPACE, keybits, sizeof(keybits));
        if (!has_media || is_qwerty) {
            close(fd);
            continue;
        }

        char name[128] = "USB Audio HID";
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        name[sizeof(name) - 1] = '\0';

        int grabbed = (ioctl(fd, EVIOCGRAB, (void *)1) == 0) ? 1 : 0;

        g_hids[slot].fd = fd;
        g_hids[slot].grabbed = grabbed;
        snprintf(g_hids[slot].dev_name, sizeof(g_hids[slot].dev_name), "%.31s", de->d_name);
        snprintf(g_hids[slot].name, sizeof(g_hids[slot].name), "%s", name);
        g_hids[slot].vid = id.vendor;
        g_hids[slot].pid = id.product;

        log_msg("[HID] Attached %s (%s, %04x:%04x, grab=%d)",
                g_hids[slot].dev_name, g_hids[slot].name,
                g_hids[slot].vid, g_hids[slot].pid, grabbed);
        changed = 1;
    }
    closedir(dir);
    return changed;
}

static int send_fifo_cmd_nonblock(const char *fifo_path, const char *cmd) {
    int fd = open(fifo_path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    char msg[64];
    int len = snprintf(msg, sizeof(msg), "%s\n", cmd);
    int ok = 0;
    if (len > 0) {
        ssize_t w = write(fd, msg, (size_t)len);
        if (w == (ssize_t)len) ok = 1;
    }
    close(fd);
    return ok;
}

static int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static int dispatch_media_cmd(const char *cmd, char *target_out, size_t target_sz) {
    if (target_out && target_sz > 0) target_out[0] = '\0';

    BiPlayerState ps;
    if (bi_player_get_active(&ps)) {
        if (bi_player_send_cmd(ps.player, cmd) == 0) {
            if (target_out) {
                snprintf(target_out, target_sz, "%s",
                         ps.player == BI_PLAYER_KIKOERU ? "KikoeruBrick" : "SonataBrick");
            }
            return 1;
        }
    }
    /* Fallback: JellyfinBrick (/tmp/jellyfin.ctl, if present) */
    if (access("/tmp/jellyfin.ctl", F_OK) == 0) {
        if (send_fifo_cmd_nonblock("/tmp/jellyfin.ctl", cmd)) {
            if (target_out) snprintf(target_out, target_sz, "JellyfinBrick");
            return 1;
        }
    }
    return 0;
}

static int find_usb_card_index(void) {
    for (int idx = 0; idx < 8; idx++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/snd/controlC%d", idx);
        if (access(path, F_OK) == 0 && is_usb_audio_card(idx)) return idx;
    }
    return -1;
}

static int find_builtin_card_index(void) {
    int idx = snd_card_get_index("audiocodec");
    if (idx >= 0) return idx;
    for (int i = 0; i < 8; i++) {
        char p[64];
        snprintf(p, sizeof(p), "/proc/asound/card%d/id", i);
        FILE *fp = fopen(p, "r");
        if (!fp) continue;
        char id[64] = "";
        int match = 0;
        if (fgets(id, (int)sizeof(id), fp)) {
            size_t l = strlen(id);
            while (l > 0 && (id[l - 1] == '\n' || id[l - 1] == '\r' || id[l - 1] == ' ')) id[--l] = '\0';
            if (strcmp(id, "audiocodec") == 0) match = 1;
        }
        fclose(fp);
        if (match) return i;
    }
    return -1;
}

/* ==================== Built-in 3.5mm Audio Jack monitor (read-only, NO EVIOCGRAB!) ==================== */
static int g_jack_fd = -1;
static int g_hp_plugged = 0;

static void jack_close(void) {
    if (g_jack_fd >= 0) {
        close(g_jack_fd);
        g_jack_fd = -1;
    }
}

static void jack_open_if_needed(void) {
    if (g_jack_fd >= 0) return;
    DIR *dir = opendir("/dev/input");
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        if (de->d_name[5] < '0' || de->d_name[5] > '9') continue;
        char dev_path[280];
        snprintf(dev_path, sizeof(dev_path), "/dev/input/%s", de->d_name);
        int fd = open(dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        char name[128] = "";
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) < 0 ||
            (!strstr(name, "Audio Jack") && !strstr(name, "Headphone") && !strstr(name, "audiocodec"))) {
            close(fd);
            continue;
        }
        unsigned long swbits[(SW_MAX + sizeof(unsigned long) * 8) / (sizeof(unsigned long) * 8)];
        memset(swbits, 0, sizeof(swbits));
        if (ioctl(fd, EVIOCGBIT(EV_SW, sizeof(swbits)), swbits) < 0 ||
            !ev_test_bit(SW_HEADPHONE_INSERT, swbits, sizeof(swbits))) {
            close(fd);
            continue;
        }
        unsigned long swstate[(SW_MAX + sizeof(unsigned long) * 8) / (sizeof(unsigned long) * 8)];
        memset(swstate, 0, sizeof(swstate));
        if (ioctl(fd, EVIOCGSW(sizeof(swstate)), swstate) >= 0) {
            g_hp_plugged = ev_test_bit(SW_HEADPHONE_INSERT, swstate, sizeof(swstate)) ? 1 : 0;
        }
        g_jack_fd = fd;
        log_msg("[JACK] Monitoring %s (%s), hp_plugged=%d", de->d_name, name, g_hp_plugged);
        break;
    }
    closedir(dir);
}

/* Headphone attenuation and balance for the EQ plugin: the saved choice plus the jack state. */
static HpBal g_hp_bal;

static void hp_bal_load(void) {
    char dir[512], path[600];
    if (bi_resolve_asset_path(BI_ASSET_CONFIG_DIR, NULL, dir, sizeof(dir)) != 0) return;
    snprintf(path, sizeof(path), "%s/" HP_BAL_CFG, dir);
    hp_cfg_load(path, &g_hp_bal);
}

static void hp_publish(void) {
    static char last[32];
    char line[32];
    int n = hp_publish_format(line, sizeof(line), g_hp_bal, g_hp_plugged);
    if (strcmp(line, last) == 0) return;
    if (bi_write_file_atomic(HP_BAL_FILE, line, (size_t)n) == 0) memcpy(last, line, sizeof(last));
}

static void get_card_name(int card_idx, char *buf, size_t sz) {
    char *longname = NULL;
    if (snd_card_get_longname(card_idx, &longname) == 0 && longname) {
        snprintf(buf, sz, "%s", longname);
        free(longname);
        return;
    }
    char path[64];
    snprintf(path, sizeof(path), "/proc/asound/card%d/id", card_idx);
    FILE *fp = fopen(path, "r");
    if (fp) {
        if (fgets(buf, (int)sz, fp)) {
            size_t l = strlen(buf);
            while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
        }
        fclose(fp);
        return;
    }
    snprintf(buf, sz, "USB Audio Card %d", card_idx);
}

#define MAX_SUPPORTED_RATES 16

typedef struct {
    int   connected;
    int   card_idx;
    char  card_name[128];
    char  mixer_name[64];
    long  hw_min;
    long  hw_max;
    long  hw_cur;
    double db_min;
    double db_max;
    double db_cur;
    int   has_hw_vol;
    int   has_hw_db;
    int   sw_vol_fallback;
    int   sys_vol;
    int   muted;
    int   vol_curve;
    int   supported_rates[MAX_SUPPORTED_RATES];
    int   num_supported_rates;
    int   hid_connected;
    char  hid_dev[32];
    char  hid_name[128];
    char  hid_last_key[48];
    int   builtin_card_idx;
    int   hp_plugged;
    int   usb_eq_enabled;
    int   builtin_eq_enabled;
    int   bt_eq_enabled;
} DaemonState;

static void refresh_state_hid_info(DaemonState *st) {
    st->hid_connected = 0;
    st->hid_dev[0] = '\0';
    st->hid_name[0] = '\0';
    for (int i = 0; i < MAX_HID_FDS; i++) {
        if (g_hids[i].fd >= 0) {
            st->hid_connected = 1;
            snprintf(st->hid_dev, sizeof(st->hid_dev), "%s", g_hids[i].dev_name);
            snprintf(st->hid_name, sizeof(st->hid_name), "%s", g_hids[i].name);
            break;
        }
    }
}

static void fire_media_action(const char *cmd, const char *kname, const char *toast,
                              const char *dev_name, DaemonState *st) {
    char target[32] = "";
    int dispatched = dispatch_media_cmd(cmd, target, sizeof(target));
    if (dispatched) {
        snprintf(st->hid_last_key, sizeof(st->hid_last_key), "%s -> %s", kname, target);
        log_msg("[HID] %s (%s) -> %s (%s)", kname, dev_name ? dev_name : "hid", target, cmd);
        osd_show_dac_toast(toast);
    } else {
        snprintf(st->hid_last_key, sizeof(st->hid_last_key), "%s (无活动播放器)", kname);
        log_msg("[HID] %s (%s) -> no active player ctl", kname, dev_name ? dev_name : "hid");
        osd_show_dac_toast("DAC 按键: 未检测到播放器");
    }
}

static void add_unique_rate(int *rates, int *count, int max_rates, int r) {
    if (r < 8000 || r > 384000) return;
    for (int i = 0; i < *count; i++) {
        if (rates[i] == r) return;
    }
    if (*count < max_rates) {
        rates[(*count)++] = r;
    }
}

static void parse_usb_supported_rates(int card_idx, int *rates, int *out_count, int max_rates) {
    *out_count = 0;
    if (card_idx < 0) return;
    char path[64];
    snprintf(path, sizeof(path), "/proc/asound/card%d/stream0", card_idx);
    FILE *fp = fopen(path, "r");
    if (!fp) return;

    char line[256];
    int in_playback = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "Playback:", 9) == 0) {
            in_playback = 1;
            continue;
        }
        if (strncmp(line, "Capture:", 8) == 0) {
            in_playback = 0;
            continue;
        }
        if (!in_playback) continue;

        char *p = strstr(line, "Rates:");
        if (!p) continue;
        p += 6;
        if (strstr(p, "continuous")) {
            long lo = 0, hi = 0;
            if (sscanf(p, " %ld - %ld", &lo, &hi) == 2 && hi >= lo) {
                static const int std_rates[] = {
                    44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000
                };
                for (size_t i = 0; i < sizeof(std_rates) / sizeof(std_rates[0]); i++) {
                    if (std_rates[i] >= lo && std_rates[i] <= hi) {
                        add_unique_rate(rates, out_count, max_rates, std_rates[i]);
                    }
                }
            }
        } else {
            while (*p) {
                while (*p && (*p < '0' || *p > '9')) p++;
                if (!*p) break;
                char *endp = NULL;
                long v = strtol(p, &endp, 10);
                if (endp == p) break;
                add_unique_rate(rates, out_count, max_rates, (int)v);
                p = endp;
            }
        }
    }
    fclose(fp);

    /* Sort ascending */
    for (int i = 0; i < *out_count; i++) {
        for (int j = i + 1; j < *out_count; j++) {
            if (rates[j] < rates[i]) {
                int tmp = rates[i];
                rates[i] = rates[j];
                rates[j] = tmp;
            }
        }
    }
}

static int score_selem_name(const char *nm) {
    static const char *const prio[] = {
        "PCM", "Headphone", "Speaker", "Master", "Headset", "DAC", "Digital", "Line"
    };
    if (!nm) return 100;
    for (size_t i = 0; i < sizeof(prio) / sizeof(prio[0]); i++) {
        if (strcasecmp(nm, prio[i]) == 0) return (int)i;
    }
    for (size_t i = 0; i < sizeof(prio) / sizeof(prio[0]); i++) {
        if (strstr(nm, prio[i]) != NULL) return (int)(i + 20);
    }
    return 50;
}

typedef struct {
    int               card_idx;
    snd_mixer_t      *mixer;
    snd_mixer_elem_t *best_vol;
    snd_mixer_elem_t *sw_elem;
    char              card_name[128];
    char              mixer_name[64];
    long              hw_min;
    long              hw_max;
    int               has_hw_vol;
    int               has_hw_db;
    long              dmin;
    long              dmax;
    double            db_min;
    double            db_max;
} UsbMixerCache;

static UsbMixerCache g_usb_mx = { .card_idx = -1 };

static void usb_mx_close(void) {
    if (g_usb_mx.mixer) {
        snd_mixer_close(g_usb_mx.mixer);
    }
    memset(&g_usb_mx, 0, sizeof(g_usb_mx));
    g_usb_mx.card_idx = -1;
}

static int usb_mx_ensure(int card_idx) {
    if (g_usb_mx.mixer && g_usb_mx.card_idx == card_idx) return 0;
    usb_mx_close();

    char hw_dev[32];
    snprintf(hw_dev, sizeof(hw_dev), "hw:%d", card_idx);

    snd_mixer_t *mixer = NULL;
    if (snd_mixer_open(&mixer, 0) < 0) return -1;
    if (snd_mixer_attach(mixer, hw_dev) < 0) {
        snd_mixer_close(mixer);
        return -1;
    }
    if (snd_mixer_selem_register(mixer, NULL, NULL) < 0 ||
        snd_mixer_load(mixer) < 0) {
        snd_mixer_close(mixer);
        return -1;
    }

    snd_mixer_elem_t *best_vol = NULL;
    int best_score = 999;
    snd_mixer_elem_t *sw_elem = NULL;
    for (snd_mixer_elem_t *el = snd_mixer_first_elem(mixer); el; el = snd_mixer_elem_next(el)) {
        if (snd_mixer_selem_has_playback_volume(el)) {
            int sc = score_selem_name(snd_mixer_selem_get_name(el));
            if (sc < best_score) {
                best_score = sc;
                best_vol = el;
            }
        }
        if (snd_mixer_selem_has_playback_switch(el)) {
            if (!sw_elem || strcasecmp(snd_mixer_selem_get_name(el), "PCM") == 0 ||
                strcasecmp(snd_mixer_selem_get_name(el), "Headphone") == 0) {
                sw_elem = el;
            }
        }
    }

    g_usb_mx.card_idx = card_idx;
    g_usb_mx.mixer = mixer;
    g_usb_mx.best_vol = best_vol;
    g_usb_mx.sw_elem = sw_elem;
    get_card_name(card_idx, g_usb_mx.card_name, sizeof(g_usb_mx.card_name));

    if (best_vol) {
        snprintf(g_usb_mx.mixer_name, sizeof(g_usb_mx.mixer_name), "%s",
                 snd_mixer_selem_get_name(best_vol));
        snd_mixer_selem_get_playback_volume_range(best_vol, &g_usb_mx.hw_min, &g_usb_mx.hw_max);
        g_usb_mx.has_hw_vol = (g_usb_mx.hw_max > g_usb_mx.hw_min) ? 1 : 0;
        long dmin = 0, dmax = 0;
        g_usb_mx.has_hw_db = (snd_mixer_selem_get_playback_dB_range(best_vol, &dmin, &dmax) == 0 && dmax > dmin);
        g_usb_mx.dmin = dmin;
        g_usb_mx.dmax = dmax;
        if (g_usb_mx.has_hw_db) {
            g_usb_mx.db_min = (double)dmin / 100.0;
            g_usb_mx.db_max = (double)dmax / 100.0;
        } else {
            g_usb_mx.db_min = -60.0;
            g_usb_mx.db_max = 0.0;
        }
    } else {
        snprintf(g_usb_mx.mixer_name, sizeof(g_usb_mx.mixer_name), "Software Fallback");
        g_usb_mx.hw_min = 0;
        g_usb_mx.hw_max = 100;
        g_usb_mx.db_min = -45.0;
        g_usb_mx.db_max = 0.0;
    }
    return 0;
}

static int apply_usb_card_volume(int card_idx, int sys_vol, int muted, int vol_curve, DaemonState *st) {
    st->connected = 1;
    st->card_idx = card_idx;
    st->sys_vol = sys_vol;
    st->muted = muted;
    st->vol_curve = vol_curve;

    if (usb_mx_ensure(card_idx) != 0) {
        get_card_name(card_idx, st->card_name, sizeof(st->card_name));
        return -1;
    }

    snprintf(st->card_name, sizeof(st->card_name), "%s", g_usb_mx.card_name);
    snd_mixer_elem_t *best_vol = g_usb_mx.best_vol;
    snd_mixer_elem_t *sw_elem = g_usb_mx.sw_elem;
    int io_err = 0;

    if (best_vol) {
        long pmin = g_usb_mx.hw_min;
        long pmax = g_usb_mx.hw_max;
        long dmin = g_usb_mx.dmin;
        long dmax = g_usb_mx.dmax;
        int has_db = g_usb_mx.has_hw_db;

        snprintf(st->mixer_name, sizeof(st->mixer_name), "%s", g_usb_mx.mixer_name);
        st->hw_min = pmin;
        st->hw_max = pmax;
        st->has_hw_vol = g_usb_mx.has_hw_vol;
        st->has_hw_db = has_db;
        st->db_min = g_usb_mx.db_min;
        st->db_max = g_usb_mx.db_max;

        if (muted || sys_vol <= 0) {
            if (sw_elem && snd_mixer_selem_set_playback_switch_all(sw_elem, 0) < 0) io_err = 1;
            if (st->has_hw_vol && snd_mixer_selem_set_playback_volume_all(best_vol, pmin) < 0) io_err = 1;
            st->hw_cur = pmin;
            st->db_cur = st->db_min;
        } else {
            if (sw_elem && snd_mixer_selem_set_playback_switch_all(sw_elem, 1) < 0) io_err = 1;

            if (vol_curve != VOL_CURVE_LINEAR && has_db && st->has_hw_vol) {
                double target_db;
                if (vol_curve == VOL_CURVE_MATCH_SPEAKER) {
                    double lo_db = -45.0;
                    double hi_db = st->db_max;
                    if (lo_db < st->db_min) lo_db = st->db_min;
                    if (lo_db > hi_db) lo_db = st->db_min;
                    target_db = lo_db + ((double)(sys_vol - 1) / 19.0) * (hi_db - lo_db);
                } else {
                    target_db = st->db_min + ((double)(sys_vol - 1) / 19.0) * (st->db_max - st->db_min);
                }
                long target_mb = (long)llround(target_db * 100.0);
                if (target_mb < dmin) target_mb = dmin;
                if (target_mb > dmax) target_mb = dmax;
                if (snd_mixer_selem_set_playback_dB_all(best_vol, target_mb, 0) < 0) io_err = 1;
            } else if (st->has_hw_vol) {
                long raw = pmin + (pmax - pmin) * sys_vol / 20;
                if (snd_mixer_selem_set_playback_volume_all(best_vol, raw) < 0) io_err = 1;
            }

            long cur_v = pmin;
            if (snd_mixer_selem_get_playback_volume(best_vol, SND_MIXER_SCHN_FRONT_LEFT, &cur_v) < 0) io_err = 1;
            st->hw_cur = cur_v;
            long cur_db = 0;
            if (has_db && snd_mixer_selem_get_playback_dB(best_vol, SND_MIXER_SCHN_FRONT_LEFT, &cur_db) == 0) {
                st->db_cur = (double)cur_db / 100.0;
            } else if (pmax > pmin) {
                st->db_cur = st->db_min + ((double)(cur_v - pmin) / (double)(pmax - pmin)) * (st->db_max - st->db_min);
            }
        }
        if (io_err) {
            usb_mx_close();
            return -1;
        }
        st->sw_vol_fallback = 0;
        eq_shm_set_sw_vol(0, 1.0f);
    } else {
        /* Fallback: USB DAC has no hardware playback volume control */
        snprintf(st->mixer_name, sizeof(st->mixer_name), "Software Fallback");
        st->has_hw_vol = 0;
        st->has_hw_db = 0;
        st->sw_vol_fallback = 1;
        st->hw_min = 0;
        st->hw_max = 100;
        st->db_min = -45.0;
        st->db_max = 0.0;
        if (sw_elem && snd_mixer_selem_set_playback_switch_all(sw_elem, (muted || sys_vol <= 0) ? 0 : 1) < 0) {
            usb_mx_close();
            return -1;
        }
        float gain = 0.0f;
        if (!muted && sys_vol > 0) {
            double db = -45.0 + ((double)(sys_vol - 1) / 19.0) * 45.0;
            gain = (float)pow(10.0, db / 20.0);
            st->db_cur = db;
            st->hw_cur = sys_vol * 5;
        } else {
            st->db_cur = -60.0;
            st->hw_cur = 0;
        }
        eq_shm_set_sw_vol(1, gain);
    }

    return 0;
}

static void scan_asound_markers(int *has_eq, int *has_dmix_eq, int *has_bt_eq) {
    *has_eq = 0;
    *has_dmix_eq = 0;
    *has_bt_eq = 0;
    FILE *fp = fopen("/etc/asound.conf", "r");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        if (!*has_eq && strstr(line, "BEGIN USBAUDIO_EQ")) *has_eq = 1;
        if (!*has_dmix_eq && strstr(line, "pcm.!Playback")) *has_dmix_eq = 1;
        if (!*has_bt_eq && strstr(line, "pcm.!bluealsa_direct")) *has_bt_eq = 1;
        if (*has_eq && *has_dmix_eq && *has_bt_eq) break;
    }
    fclose(fp);
}

static void write_state_json(const DaemonState *st) {
    int asound_hooked = 0, dmix_eq_hooked = 0, bt_eq_hooked = 0;
    scan_asound_markers(&asound_hooked, &dmix_eq_hooked, &bt_eq_hooked);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "daemon_running", 1);
    cJSON_AddNumberToObject(root, "daemon_pid", (int)getpid());
    cJSON_AddNumberToObject(root, "rss_kb", read_self_rss_kb());
    cJSON_AddBoolToObject(root, "connected", st->connected ? 1 : 0);
    cJSON_AddNumberToObject(root, "card_index", st->card_idx);
    cJSON_AddStringToObject(root, "card_name", st->card_name);
    cJSON_AddStringToObject(root, "mixer_name", st->mixer_name);
    cJSON_AddNumberToObject(root, "hw_min", (double)st->hw_min);
    cJSON_AddNumberToObject(root, "hw_max", (double)st->hw_max);
    cJSON_AddNumberToObject(root, "hw_cur", (double)st->hw_cur);
    cJSON_AddNumberToObject(root, "db_min", st->db_min);
    cJSON_AddNumberToObject(root, "db_max", st->db_max);
    cJSON_AddNumberToObject(root, "db_cur", st->db_cur);
    cJSON_AddNumberToObject(root, "sys_vol", st->sys_vol);
    cJSON_AddBoolToObject(root, "muted", st->muted ? 1 : 0);
    cJSON_AddNumberToObject(root, "vol_curve", st->vol_curve);
    cJSON_AddBoolToObject(root, "sw_vol_fallback", st->sw_vol_fallback ? 1 : 0);
    cJSON_AddBoolToObject(root, "eq_plugin_installed", access(USBEQ_PLUGIN_DST, F_OK) == 0 ? 1 : 0);
    cJSON_AddBoolToObject(root, "asound_hooked", asound_hooked);
    cJSON_AddStringToObject(root, "appdir", g_appdir);
    cJSON *rates_arr = cJSON_CreateArray();
    for (int i = 0; i < st->num_supported_rates; i++) {
        cJSON_AddItemToArray(rates_arr, cJSON_CreateNumber(st->supported_rates[i]));
    }
    cJSON_AddItemToObject(root, "supported_rates", rates_arr);
    cJSON_AddBoolToObject(root, "hid_connected", st->hid_connected ? 1 : 0);
    cJSON_AddStringToObject(root, "hid_dev", st->hid_dev);
    cJSON_AddStringToObject(root, "hid_name", st->hid_name);
    cJSON_AddStringToObject(root, "hid_last_key", st->hid_last_key);

    /* Built-in audiocodec metadata (strictly additive; preserves legacy USB fields) */
    cJSON_AddNumberToObject(root, "builtin_card_index", st->builtin_card_idx);
    cJSON_AddStringToObject(root, "builtin_card_name", "audiocodec");
    cJSON *brates = cJSON_CreateArray();
    static const int k_builtin_rates[4] = { 44100, 48000, 96000, 192000 };
    for (int i = 0; i < 4; i++) cJSON_AddItemToArray(brates, cJSON_CreateNumber(k_builtin_rates[i]));
    cJSON_AddItemToObject(root, "builtin_rates", brates);
    cJSON *bfmts = cJSON_CreateArray();
    cJSON_AddItemToArray(bfmts, cJSON_CreateString("S16_LE"));
    cJSON_AddItemToArray(bfmts, cJSON_CreateString("S24_LE"));
    cJSON_AddItemToObject(root, "builtin_formats", bfmts);
    cJSON_AddBoolToObject(root, "hp_plugged", st->hp_plugged ? 1 : 0);
    cJSON_AddBoolToObject(root, "eq_enabled", st->usb_eq_enabled ? 1 : 0);
    cJSON_AddBoolToObject(root, "builtin_eq_enabled", st->builtin_eq_enabled ? 1 : 0);
    cJSON_AddBoolToObject(root, "builtin_dmix_eq_hooked", dmix_eq_hooked);
    cJSON_AddBoolToObject(root, "bt_eq_enabled", st->bt_eq_enabled ? 1 : 0);
    cJSON_AddBoolToObject(root, "bt_eq_hooked", bt_eq_hooked);

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) return;

    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s.tmp", USBEQ_STATE_PATH);
    FILE *fp = fopen(tmp, "wb");
    if (fp) {
        fputs(out, fp);
        fputc('\n', fp);
        fflush(fp);
        fclose(fp);
        rename(tmp, USBEQ_STATE_PATH);
    }
    free(out);
}

typedef struct {
    UsbAudioSettings *cfg;
    DaemonState      *st;
    int               changed;
} UsbCmdCtx;

static int handle_usbaudio_cmd(char *line, UsbAudioSettings *cfg, DaemonState *st);

static void on_usbaudio_cmd_line(const char *line, void *userdata) {
    UsbCmdCtx *ctx = (UsbCmdCtx *)userdata;
    char tmp[USB_LINEBUF_CAP];
    size_t len = strlen(line);
    if (len >= sizeof(tmp)) return;
    memcpy(tmp, line, len + 1);
    if (handle_usbaudio_cmd(tmp, ctx->cfg, ctx->st)) ctx->changed = 1;
}

static UsbLineBuf g_cmd_lb;

#define USBEQ_CMD_FIFO "/tmp/usbaudio_cmd"
static int g_cmd_rd = -1;
static int g_cmd_wr = -1;

static void cmd_fifo_init(void) {
    unlink(USBEQ_CMD_FIFO);
    if (mkfifo(USBEQ_CMD_FIFO, 0600) == 0 || errno == EEXIST) {
        chmod(USBEQ_CMD_FIFO, 0600);
        g_cmd_rd = open(USBEQ_CMD_FIFO, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        g_cmd_wr = open(USBEQ_CMD_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    }
}

static void cmd_fifo_close(void) {
    if (g_cmd_rd >= 0) { close(g_cmd_rd); g_cmd_rd = -1; }
    if (g_cmd_wr >= 0) { close(g_cmd_wr); g_cmd_wr = -1; }
    unlink(USBEQ_CMD_FIFO);
}

static void push_all_shm(const UsbAudioSettings *cfg) {
    UsbEqShm shm_usb, shm_bi, shm_bt;
    eq_settings_to_shm(cfg, &shm_usb);
    eq_shm_write(&shm_usb, 1);
    eq_profile_to_shm(&cfg->builtin_eq, &shm_bi);
    eq_shm_write_builtin(&shm_bi);
    eq_profile_to_shm(&cfg->bt_eq, &shm_bt);
    eq_shm_write_bt(&shm_bt);
}

static void load_settings_and_push_shm(UsbAudioSettings *cfg) {
    char spath[320];
    snprintf(spath, sizeof(spath), "%s/settings.json", g_appdir);
    eq_load_settings_json(spath, cfg);
    push_all_shm(cfg);
}

static int handle_usbaudio_cmd(char *line, UsbAudioSettings *cfg, DaemonState *st) {
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' ')) {
        line[--len] = '\0';
    }
    if (!line[0]) return 0;

    if (strcmp(line, "reload") == 0) {
        unlink(USBEQ_RELOAD_FLAG);
        load_settings_and_push_shm(cfg);
        st->usb_eq_enabled = cfg->eq_enabled ? 1 : 0;
        st->builtin_eq_enabled = cfg->builtin_eq.eq_enabled ? 1 : 0;
        st->bt_eq_enabled = cfg->bt_eq.eq_enabled ? 1 : 0;
        log_msg("[CMD] 'reload' -> usb_eq=%d builtin_eq=%d bt_eq=%d",
                cfg->eq_enabled, cfg->builtin_eq.eq_enabled, cfg->bt_eq.eq_enabled);
        return 1;
    }

    char tgt[24] = "";
    char preset_id[32] = "";
    if (sscanf(line, "eq_preset %23s %31s", tgt, preset_id) == 2) {
        int eq_tgt = -1;
        if (strcmp(tgt, "usb") == 0) eq_tgt = EQ_TARGET_USB;
        else if (strcmp(tgt, "builtin") == 0) eq_tgt = EQ_TARGET_BUILTIN;
        else if (strcmp(tgt, "bt") == 0 || strcmp(tgt, "bluetooth") == 0) eq_tgt = EQ_TARGET_BLUETOOTH;
        if (eq_tgt < 0) return 0;

        char spath[320], ppath[320];
        snprintf(spath, sizeof(spath), "%s/settings.json", g_appdir);
        snprintf(ppath, sizeof(ppath), "%s/eq_presets.json", g_appdir);

        UsbAudioSettings disk_cfg;
        if (eq_load_settings_json(spath, &disk_cfg) == 0) {
            *cfg = disk_cfg;
        }

        EqProfile prof;
        eq_settings_get_profile(cfg, eq_tgt, &prof);

        if (strcmp(preset_id, "off") == 0 || strcmp(preset_id, "bypass") == 0) {
            prof.eq_enabled = 0;
        } else {
            EqPreset presets[USBEQ_MAX_PRESETS];
            int pcount = eq_load_presets_json(ppath, presets, USBEQ_MAX_PRESETS);
            const EqPreset *found = NULL;
            for (int i = 0; i < pcount; i++) {
                if (strcmp(presets[i].id, preset_id) == 0) {
                    found = &presets[i];
                    break;
                }
            }
            if (!found) {
                log_msg("[CMD] eq_preset unknown id '%s'", preset_id);
                return 0;
            }
            eq_apply_preset_to_profile(found, &prof);
            prof.eq_enabled = 1;
        }

        eq_settings_set_profile(cfg, eq_tgt, &prof);
        st->usb_eq_enabled = cfg->eq_enabled ? 1 : 0;
        st->builtin_eq_enabled = cfg->builtin_eq.eq_enabled ? 1 : 0;
        st->bt_eq_enabled = cfg->bt_eq.eq_enabled ? 1 : 0;

        eq_save_settings_json(spath, cfg);
        push_all_shm(cfg);
        log_msg("[CMD] '%s' -> target=%s preset=%s enabled=%d",
                line, tgt, prof.active_preset_id, prof.eq_enabled);
        return 1;
    }

    int val = -1;
    int is_toggle = 0;
    if (sscanf(line, "eq_set %23s %d", tgt, &val) == 2) {
        val = val ? 1 : 0;
    } else if (sscanf(line, "eq_toggle %23s", tgt) == 1) {
        is_toggle = 1;
    } else {
        return 0;
    }

    char spath[320];
    snprintf(spath, sizeof(spath), "%s/settings.json", g_appdir);
    UsbAudioSettings disk_cfg;
    if (eq_load_settings_json(spath, &disk_cfg) == 0) {
        *cfg = disk_cfg;
    }

    int changed = 0;
    if (strcmp(tgt, "usb") == 0) {
        int nv = is_toggle ? !cfg->eq_enabled : val;
        cfg->eq_enabled = nv;
        changed = 1;
    } else if (strcmp(tgt, "builtin") == 0) {
        int nv = is_toggle ? !cfg->builtin_eq.eq_enabled : val;
        cfg->builtin_eq.eq_enabled = nv;
        changed = 1;
    } else if (strcmp(tgt, "bt") == 0 || strcmp(tgt, "bluetooth") == 0) {
        int nv = is_toggle ? !cfg->bt_eq.eq_enabled : val;
        cfg->bt_eq.eq_enabled = nv;
        changed = 1;
    }

    if (changed) {
        st->usb_eq_enabled = cfg->eq_enabled ? 1 : 0;
        st->builtin_eq_enabled = cfg->builtin_eq.eq_enabled ? 1 : 0;
        st->bt_eq_enabled = cfg->bt_eq.eq_enabled ? 1 : 0;
        eq_save_settings_json(spath, cfg);
        push_all_shm(cfg);
        log_msg("[CMD] '%s' -> usb_eq=%d builtin_eq=%d bt_eq=%d",
                line, cfg->eq_enabled, cfg->builtin_eq.eq_enabled, cfg->bt_eq.eq_enabled);
    }
    return changed;
}

int main(int argc, char **argv) {
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--appdir") == 0) {
            snprintf(g_appdir, sizeof(g_appdir), "%s", argv[i + 1]);
        }
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);

    write_pid_file();
    log_msg("usbaudio_daemon starting (pid=%d, appdir=%s)", (int)getpid(), g_appdir);

    UsbAudioSettings cfg;
    load_settings_and_push_shm(&cfg);

    snd_ctl_t *ctl0 = NULL;
    unsigned int numid0 = 4;
    if (open_card0_ctl(&ctl0, &numid0) < 0) {
        log_msg("WARN: failed to open audiocodec ctl, will retry");
    } else {
        log_msg("Opened audiocodec ctl (digital volume numid=%u)", numid0);
    }

    shmvar_init();

    int inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    int wd_snd = -1, wd_sys = -1, wd_tmp = -1, wd_input = -1;
    if (inotify_fd >= 0) {
        wd_snd = inotify_add_watch(inotify_fd, "/dev/snd", IN_CREATE | IN_DELETE);
        wd_input = inotify_add_watch(inotify_fd, "/dev/input", IN_CREATE | IN_DELETE | IN_ATTRIB);
        mkdir("/tmp/system", 0755);
        wd_sys = inotify_add_watch(inotify_fd, "/tmp/system", IN_CREATE | IN_DELETE | IN_MOVED_TO);
        wd_tmp = inotify_add_watch(inotify_fd, "/tmp", IN_CREATE | IN_MOVED_TO);
    }

    hid_init_slots();
    hid_rescan_usb_devices();
    jack_open_if_needed();
    volkey_open_if_needed();
    cmd_fifo_init();
    unlink(HP_BAL_RELOAD);
    hp_bal_load();
    hp_publish();

    DaemonState st;
    memset(&st, 0, sizeof(st));
    st.card_idx = -1;
    st.builtin_card_idx = find_builtin_card_index();
    st.hp_plugged = g_hp_plugged;
    st.usb_eq_enabled = cfg.eq_enabled ? 1 : 0;
    st.builtin_eq_enabled = cfg.builtin_eq.eq_enabled ? 1 : 0;
    st.bt_eq_enabled = cfg.bt_eq.eq_enabled ? 1 : 0;
    refresh_state_hid_info(&st);

    int last_vol = -1;
    int last_shm_vol = -1;
    int last_ctl_vol = -1;
    int last_muted = -1;
    int last_card = -2;
    int first_scan = 1;
    char last_card_name[128] = "";
    int pre_mute_vol = 7;
    int force_sync = 1;
    int state_dirty = 0;
    BiFileCache route_cache;
    BiFileCache bt_cache;
    BiBtState bt_st;
    int bt_ok = 0;
    BiAudioRouteState cur_route;
    memset(&route_cache, 0, sizeof(route_cache));
    memset(&bt_cache, 0, sizeof(bt_cache));
    memset(&bt_st, 0, sizeof(bt_st));
    memset(&cur_route, 0, sizeof(cur_route));
    BiAudioRoute prev_eff_route = BI_ROUTE_BUILTIN;
    int route_initialized = 0;

    /* On cold boot with USB DAC as card 0, audiocodec digital volume defaults to 0 (=20/20, 0dB).
     * Seed audiocodec from TrimUI shmvar vol first so startup never blasts full volume! */
    {
        int init_sv = -1;
        if (shmvar_read_vol(&init_sv) == 0) {
            last_shm_vol = init_sv;
            if (ctl0) {
                write_card0_sys_vol(ctl0, numid0, init_sv);
                last_ctl_vol = init_sv;
            }
        } else if (ctl0 && read_card0_sys_vol(ctl0, numid0, &init_sv) == 0) {
            last_ctl_vol = init_sv;
        }
    }

    /* Multi-click state machine for KEY_PLAYPAUSE (1x=toggle, 2x=next, 3x=prev) */
    UsbMultiClick pp_mc;
    usb_mc_reset(&pp_mc);
    usb_linebuf_init(&g_cmd_lb);

    int skip_refresh = 0;
    int64_t last_full_ms = 0;
    int64_t vol_burst_until_ms = 0;
    int card_idx = -1;
    int usbdsd_active = 0;

    while (g_running) {
        if (!skip_refresh) {
            last_full_ms = monotonic_ms();
            if (!ctl0) open_card0_ctl(&ctl0, &numid0);

            if (access(USBEQ_RELOAD_FLAG, F_OK) == 0) {
                unlink(USBEQ_RELOAD_FLAG);
                load_settings_and_push_shm(&cfg);
                hp_bal_load();
                hp_publish();
                st.usb_eq_enabled = cfg.eq_enabled ? 1 : 0;
                st.builtin_eq_enabled = cfg.builtin_eq.eq_enabled ? 1 : 0;
                st.bt_eq_enabled = cfg.bt_eq.eq_enabled ? 1 : 0;
                force_sync = 1;
                log_msg("Reloaded settings (curve=%d, usb_eq=%d, builtin_eq=%d, bt_eq=%d)",
                        cfg.vol_curve, cfg.eq_enabled, cfg.builtin_eq.eq_enabled, cfg.bt_eq.eq_enabled);
            }

            card_idx = find_usb_card_index();
            /* The lock alone would keep a pulled-out DAC "connected" for as long as the player
             * holds it, and the player only learns of the unplug from us. */
            usbdsd_active = is_usbdsd_lock_active() && (card_idx >= 0 || usb_audio_device_present());

        /* Unified audio route arbitration (usb > bt > builtin; honors manual_override when valid) */
        int bt_rc = bi_bt_state_read(&bt_st, &bt_cache);
        if (bt_rc == 0) bt_ok = 1;
        else if (bt_rc < 0) { bt_ok = 0; memset(&bt_st, 0, sizeof(bt_st)); }
        int bt_avail = (bt_ok && bt_st.daemon_running && bt_st.connected);
        int usb_avail = (card_idx >= 0) || usbdsd_active;
        BiAudioRoute auto_r = BI_ROUTE_BUILTIN;
        BiAudioRoute eff_r = BI_ROUTE_BUILTIN;
        int was_usb_route = 0;
        {
            int route_lfd = bi_audio_route_lock();
            if (route_lfd < 0) {
                log_msg("WARN: audio_route.lock busy, skipping route write this tick");
                usb_arbitrate_route(usb_avail, bt_avail, cur_route.manual_override,
                                    cur_route.manual_route, &auto_r, &eff_r);
                was_usb_route = (route_initialized && prev_eff_route == BI_ROUTE_USB);
            } else {
                BiAudioRouteState disk_route;
                if (bi_audio_route_read(&disk_route, &route_cache) == 0) {
                    cur_route = disk_route;
                }
                usb_arbitrate_route(usb_avail, bt_avail, cur_route.manual_override,
                                    cur_route.manual_route, &auto_r, &eff_r);
                was_usb_route = (route_initialized && prev_eff_route == BI_ROUTE_USB);
                if (!route_initialized || eff_r != cur_route.effective || auto_r != cur_route.auto_route) {
                    cur_route.effective = eff_r;
                    cur_route.auto_route = auto_r;
                    cur_route.updated_ms = (uint64_t)monotonic_ms();
                    bi_audio_route_write(&cur_route);
                    if (route_initialized && prev_eff_route == BI_ROUTE_BT && eff_r != BI_ROUTE_BT) {
                        force_sync = 1;
                    }
                    if (route_initialized && prev_eff_route != eff_r) {
                        log_msg("[ROUTE] effective=%s (auto=%s, manual=%d:%s)",
                                bi_audio_route_name(eff_r), bi_audio_route_name(auto_r),
                                cur_route.manual_override, bi_audio_route_name(cur_route.manual_route));
                    }
                    prev_eff_route = eff_r;
                    route_initialized = 1;
                }
                bi_audio_route_unlock(route_lfd);
            }
        }

        int shm_vol = -1;
        int shm_ok = (eff_r == BI_ROUTE_BT) ? 0 : (shmvar_read_vol(&shm_vol) == 0);
        int ctl_vol = -1;
        int ctl_ok = (eff_r == BI_ROUTE_BT) ? 0 : (ctl0 && read_card0_sys_vol(ctl0, numid0, &ctl_vol) == 0);

        int sys_vol = (last_vol >= 0) ? last_vol : 7;
        if (eff_r != BI_ROUTE_BT) {
            if (shm_ok && shm_vol != last_shm_vol) {
                sys_vol = shm_vol;
                last_shm_vol = shm_vol;
                if (ctl0 && (!ctl_ok || ctl_vol != sys_vol)) {
                    write_card0_sys_vol(ctl0, numid0, sys_vol);
                }
                last_ctl_vol = sys_vol;
            } else if (ctl_ok && ctl_vol != last_ctl_vol) {
                sys_vol = ctl_vol;
                last_ctl_vol = ctl_vol;
                if (shm_ok && shm_vol != sys_vol) {
                    sync_shmvar_vol(sys_vol);
                    last_shm_vol = sys_vol;
                }
            } else if (last_vol < 0) {
                if (shm_ok) sys_vol = shm_vol;
                else if (ctl_ok) sys_vol = ctl_vol;
            }
        }
        if (sys_vol > 0) pre_mute_vol = sys_vol;
        int muted = (access("/tmp/system/muted", F_OK) == 0) || (sys_vol <= 0);

        int card_changed = (!usbdsd_active && card_idx != last_card);
        if (usbdsd_active || card_idx < 0 || (g_usb_mx.card_idx >= 0 && g_usb_mx.card_idx != card_idx)) {
            usb_mx_close();
        }
        int vol_sync_due = (eff_r != BI_ROUTE_BT) && (force_sync || sys_vol != last_vol || muted != last_muted || card_changed);
        if (card_changed || vol_sync_due) {
            if (eff_r != BI_ROUTE_BT) force_sync = 0;
            if (card_idx >= 0 && !usbdsd_active) {
                if (card_idx != last_card) {
                    usleep(80000); /* allow USB audio mixer node to settle */
                    hid_rescan_usb_devices();
                }
                if (eff_r != BI_ROUTE_BT) {
                    int rc = apply_usb_card_volume(card_idx, sys_vol, muted, cfg.vol_curve, &st);
                    if (rc != 0) {
                        usleep(120000);
                        rc = apply_usb_card_volume(card_idx, sys_vol, muted, cfg.vol_curve, &st);
                    }
                    if (rc == 0) {
                        if (card_idx != last_card || st.num_supported_rates == 0) {
                            parse_usb_supported_rates(card_idx, st.supported_rates,
                                                      &st.num_supported_rates, MAX_SUPPORTED_RATES);
                        }
                        if (card_idx != last_card) {
                            log_msg("Connected USB audio card %d (%s), mixer='%s' [%ld..%ld], rates=%d",
                                    card_idx, st.card_name, st.mixer_name, st.hw_min, st.hw_max,
                                    st.num_supported_rates);
                        }
                        log_msg("Sync vol=%d/20 muted=%d -> hw=%ld (%.1f dB)",
                                sys_vol, muted, st.hw_cur, st.db_cur);
                    } else {
                        log_msg("WARN: failed to apply volume on card %d", card_idx);
                    }
                    if (!st.card_name[0]) get_card_name(card_idx, st.card_name, sizeof(st.card_name));
                    if (card_idx != last_card) {
                        snprintf(last_card_name, sizeof(last_card_name), "%s", st.card_name);
                        if (!first_scan) bi_osd_device_toast_send("usb", st.card_name, 1, 2200);
                    }
                } else if (card_idx != last_card) {
                    /* BT route active: still refresh card identity & supported rates without touching volume */
                    st.card_idx = card_idx;
                    get_card_name(card_idx, st.card_name, sizeof(st.card_name));
                    parse_usb_supported_rates(card_idx, st.supported_rates,
                                              &st.num_supported_rates, MAX_SUPPORTED_RATES);
                    snprintf(last_card_name, sizeof(last_card_name), "%s", st.card_name);
                    if (!first_scan) bi_osd_device_toast_send("usb", st.card_name, 1, 2200);
                    log_msg("USB audio card %d detected while BT route active", card_idx);
                }
                last_card = card_idx;
            } else if (usbdsd_active && eff_r != BI_ROUTE_BT) {
                /* Player holds USB Audio interface via usbdevfs for Native DSD256:
                 * keep connected=true and publish updated sys_vol / target dB so
                 * the usbdevfs backend can mirror hardware Feature Unit volume live. */
                st.sys_vol = sys_vol;
                st.muted = muted;
                st.vol_curve = cfg.vol_curve;
                if (muted || sys_vol <= 0) {
                    st.db_cur = st.db_min;
                } else if (cfg.vol_curve == VOL_CURVE_MATCH_SPEAKER) {
                    double lo = (-45.0 < st.db_min) ? st.db_min : -45.0;
                    if (lo > st.db_max) lo = st.db_min;
                    st.db_cur = lo + ((double)(sys_vol - 1) / 19.0) * (st.db_max - lo);
                } else {
                    st.db_cur = st.db_min + ((double)(sys_vol - 1) / 19.0) * (st.db_max - st.db_min);
                }
            } else if (!usbdsd_active) {
                if (last_card >= 0) {
                    log_msg("USB audio card %d disconnected", last_card);
                    if (!first_scan) {
                        if (was_usb_route) {
                            (void)bi_player_send_cmd(BI_PLAYER_SONATA, "pause");
                            (void)bi_player_send_cmd(BI_PLAYER_KIKOERU, "pause");
                            if (access("/tmp/jellyfin.ctl", F_OK) == 0) {
                                (void)send_fifo_cmd_nonblock("/tmp/jellyfin.ctl", "pause");
                            }
                            log_msg("USB-Q2: USB DAC disconnected while active -> paused players");
                        }
                        bi_osd_device_toast_send("usb", last_card_name[0] ? last_card_name : st.card_name, 0, 2200);
                    }
                }
                last_card_name[0] = '\0';
                char saved_last_key[48];
                snprintf(saved_last_key, sizeof(saved_last_key), "%s", st.hid_last_key);
                memset(&st, 0, sizeof(st));
                st.card_idx = -1;
                st.sys_vol = sys_vol;
                st.muted = muted;
                st.vol_curve = cfg.vol_curve;
                snprintf(st.hid_last_key, sizeof(st.hid_last_key), "%s", saved_last_key);
                eq_shm_set_sw_vol(0, 1.0f);
                hid_rescan_usb_devices();
                last_card = card_idx;
            }
            if (eff_r != BI_ROUTE_BT) {
                last_vol = sys_vol;
                last_muted = muted;
            }
            st.builtin_card_idx = find_builtin_card_index();
            st.hp_plugged = g_hp_plugged;
            st.usb_eq_enabled = cfg.eq_enabled ? 1 : 0;
            st.builtin_eq_enabled = cfg.builtin_eq.eq_enabled ? 1 : 0;
            st.bt_eq_enabled = cfg.bt_eq.eq_enabled ? 1 : 0;
            refresh_state_hid_info(&st);
            write_state_json(&st);
            state_dirty = 0;
        } else if (state_dirty) {
            st.builtin_card_idx = find_builtin_card_index();
            st.hp_plugged = g_hp_plugged;
            st.usb_eq_enabled = cfg.eq_enabled ? 1 : 0;
            st.builtin_eq_enabled = cfg.builtin_eq.eq_enabled ? 1 : 0;
            st.bt_eq_enabled = cfg.bt_eq.eq_enabled ? 1 : 0;
            refresh_state_hid_info(&st);
            write_state_json(&st);
            state_dirty = 0;
        }
        first_scan = 0;
        }
        skip_refresh = 0;

        /* Build pollfd list */
        struct pollfd fds[16];
        nfds_t nfds = 0;
        int ctl_nfds = 0;
        if (ctl0) {
            ctl_nfds = snd_ctl_poll_descriptors_count(ctl0);
            if (ctl_nfds > 0 && ctl_nfds <= 6) {
                ctl_nfds = snd_ctl_poll_descriptors(ctl0, fds, (unsigned int)ctl_nfds);
                if (ctl_nfds > 0) nfds = (nfds_t)ctl_nfds;
            }
        }
        int ino_slot = -1;
        if (inotify_fd >= 0 && nfds < 16) {
            ino_slot = (int)nfds;
            fds[nfds].fd = inotify_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        int jack_slot = -1;
        if (g_jack_fd >= 0 && nfds < 16) {
            jack_slot = (int)nfds;
            fds[nfds].fd = g_jack_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        int volkey_slot = -1;
        if (g_volkey_fd >= 0 && nfds < 16) {
            volkey_slot = (int)nfds;
            fds[nfds].fd = g_volkey_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        int cmd_slot = -1;
        if (g_cmd_rd >= 0 && nfds < 16) {
            cmd_slot = (int)nfds;
            fds[nfds].fd = g_cmd_rd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        int hid_poll_slot[MAX_HID_FDS];
        for (int i = 0; i < MAX_HID_FDS; i++) {
            hid_poll_slot[i] = -1;
            if (g_hids[i].fd >= 0 && nfds < 16) {
                hid_poll_slot[i] = (int)nfds;
                fds[nfds].fd = g_hids[i].fd;
                fds[nfds].events = POLLIN;
                fds[nfds].revents = 0;
                nfds++;
            }
        }

        int in_vol_burst = (vol_burst_until_ms > 0 && monotonic_ms() < vol_burst_until_ms);
        int poll_timeout = 1500;
        if (g_keyshm_ok && prev_eff_route != BI_ROUTE_BT &&
            (card_idx >= 0 || usbdsd_active)) {
            if (g_volkey_fd < 0 || in_vol_burst) poll_timeout = 60;
            else if (usbdsd_active)              poll_timeout = 250;
        }
        int64_t mc_rem = usb_mc_remaining_ms(&pp_mc, monotonic_ms());
        if (mc_rem >= 0 && mc_rem < poll_timeout) {
            poll_timeout = (int)mc_rem;
        }

        int pr = poll(fds, nfds, poll_timeout);
        if (pr == 0 && poll_timeout <= 60 && pp_mc.clicks == 0 && !force_sync && !state_dirty) {
            /*
             * The 60 ms tick exists only to mirror keymon's shared-memory volume onto the DAC.
             * Rescanning cards, locking the route file and reading the mixer 16x per second was pure
             * overhead: plug events, routes, reload and mute all arrive through inotify/ALSA polls.
             */
            int v = -1;
            int64_t full_iv = usbdsd_active ? 250 : 1000;
            if (shmvar_read_vol(&v) == 0 && v == last_shm_vol &&
                (monotonic_ms() - last_full_ms) < full_iv) {
                skip_refresh = 1;
            }
        }
        if (pr > 0) {
            int other_events = 0;
            int relevant_tmp = 0;
            int need_hid_rescan = 0;
            if (ctl0 && ctl_nfds > 0) {
                unsigned short rev = 0;
                snd_ctl_poll_descriptors_revents(ctl0, fds, (unsigned int)ctl_nfds, &rev);
                if (rev & POLLIN) {
                    other_events = 1;
                    snd_ctl_event_t *ev;
                    snd_ctl_event_alloca(&ev);
                    while (snd_ctl_read(ctl0, ev) > 0) {
                        /* drained */
                    }
                }
            }
            if (ino_slot >= 0 && (fds[ino_slot].revents & POLLIN)) {
                char ibuf[1024] __attribute__((aligned(__alignof__(struct inotify_event))));
                ssize_t n;
                while ((n = read(inotify_fd, ibuf, sizeof(ibuf))) > 0) {
                    ssize_t off = 0;
                    while (off < n) {
                        struct inotify_event *ie = (struct inotify_event *)(ibuf + off);
                        if (ie->mask & IN_Q_OVERFLOW) {
                            log_msg("WARN: inotify queue overflow, forcing full resync");
                            force_sync = 1;
                            relevant_tmp = 1;
                            need_hid_rescan = 1;
                        } else if (ie->wd == wd_tmp && ie->len > 0) {
                            if (strcmp(ie->name, HP_BAL_RELOAD_NAME) == 0) {
                                unlink(HP_BAL_RELOAD);
                                hp_bal_load();
                                hp_publish();
                            } else if (strcmp(ie->name, "usbaudio_reload") == 0) {
                                force_sync = 1;
                                relevant_tmp = 1;
                            } else if (strcmp(ie->name, "audio_route") == 0 ||
                                       strcmp(ie->name, "btaudio_state.json") == 0 ||
                                       strcmp(ie->name, "usbaudio_usbdsd.lock") == 0) {
                                relevant_tmp = 1;
                            } else if (strcmp(ie->name, "system") == 0 && wd_sys < 0) {
                                wd_sys = inotify_add_watch(inotify_fd, "/tmp/system",
                                                           IN_CREATE | IN_DELETE | IN_MOVED_TO);
                                relevant_tmp = 1;
                            }
                        } else if (ie->wd == wd_snd || ie->wd == wd_sys) {
                            force_sync = 1;
                            relevant_tmp = 1;
                            if (ie->wd == wd_snd) need_hid_rescan = 1;
                        } else if (ie->wd == wd_input) {
                            need_hid_rescan = 1;
                        }
                        off += (ssize_t)(sizeof(struct inotify_event) + ie->len);
                    }
                }
                if (need_hid_rescan) {
                    usleep(50000);
                    if (g_jack_fd < 0) { jack_open_if_needed(); hp_publish(); }
                    if (g_volkey_fd < 0) volkey_open_if_needed();
                    if (hid_rescan_usb_devices()) state_dirty = 1;
                }
            }

            if (cmd_slot >= 0 && (fds[cmd_slot].revents & POLLIN)) {
                other_events = 1;
                char cbuf[512];
                UsbCmdCtx cctx = { &cfg, &st, 0 };
                for (;;) {
                    ssize_t nr = read(g_cmd_rd, cbuf, sizeof(cbuf));
                    if (nr > 0) {
                        usb_linebuf_feed(&g_cmd_lb, cbuf, (size_t)nr, on_usbaudio_cmd_line, &cctx);
                    } else if (nr < 0 && errno == EINTR) {
                        continue;
                    } else {
                        break;
                    }
                }
                if (cctx.changed) {
                    st.builtin_card_idx = find_builtin_card_index();
                    st.hp_plugged = g_hp_plugged;
                    refresh_state_hid_info(&st);
                    write_state_json(&st);
                    state_dirty = 0;
                }
            }

            /* Handle built-in 3.5mm Audio Jack switch events (read-only) */
            if (jack_slot >= 0 && g_jack_fd >= 0) {
                short jrev = fds[jack_slot].revents;
                if (jrev & (POLLERR | POLLHUP | POLLNVAL)) {
                    other_events = 1;
                    jack_close();
                } else if (jrev & POLLIN) {
                    other_events = 1;
                    struct input_event jev[16];
                    ssize_t nr;
                    while ((nr = read(g_jack_fd, jev, sizeof(jev))) > 0) {
                        size_t cnt = (size_t)nr / sizeof(struct input_event);
                        for (size_t k = 0; k < cnt; k++) {
                            if (jev[k].type == EV_SW && jev[k].code == SW_HEADPHONE_INSERT) {
                                int plugged = jev[k].value ? 1 : 0;
                                if (plugged != g_hp_plugged) {
                                    g_hp_plugged = plugged;
                                    hp_publish();
                                    log_msg("[JACK] 3.5mm Headphone %s", plugged ? "inserted" : "removed");
                                    bi_osd_device_toast_send("jack", "", plugged, 2000);
                                    state_dirty = 1;
                                }
                            }
                        }
                    }
                    if (nr == 0 || (nr < 0 && errno != EAGAIN && errno != EINTR)) {
                        jack_close();
                    }
                }
            }

            /* Watch built-in hardware VOL+/VOL- keys (non-grabbing) to trigger 60ms shmvar burst sync */
            if (volkey_slot >= 0 && g_volkey_fd >= 0) {
                short vrev = fds[volkey_slot].revents;
                if (vrev & (POLLERR | POLLHUP | POLLNVAL)) {
                    volkey_close();
                } else if (vrev & POLLIN) {
                    struct input_event vev[16];
                    ssize_t nr;
                    while ((nr = read(g_volkey_fd, vev, sizeof(vev))) > 0) {
                        size_t cnt = (size_t)nr / sizeof(struct input_event);
                        for (size_t k = 0; k < cnt; k++) {
                            if (vev[k].type == EV_KEY &&
                                (vev[k].code == KEY_VOLUMEUP || vev[k].code == KEY_VOLUMEDOWN)) {
                                vol_burst_until_ms = monotonic_ms() + 800;
                                other_events = 1;
                            }
                        }
                    }
                    if (nr == 0 || (nr < 0 && errno != EAGAIN && errno != EINTR)) {
                        volkey_close();
                    }
                }
            }

            /* Handle USB DAC HID input events */
            for (int i = 0; i < MAX_HID_FDS; i++) {
                int ps = hid_poll_slot[i];
                if (ps < 0 || g_hids[i].fd < 0) continue;
                short rev = fds[ps].revents;
                if (rev & (POLLERR | POLLHUP | POLLNVAL)) {
                    other_events = 1;
                    hid_close_slot(i);
                    usb_mc_reset(&pp_mc);
                    state_dirty = 1;
                    continue;
                }
                if (!(rev & POLLIN)) continue;
                other_events = 1;

                struct input_event iev[16];
                ssize_t nr;
                while ((nr = read(g_hids[i].fd, iev, sizeof(iev))) > 0) {
                    size_t cnt = (size_t)nr / sizeof(struct input_event);
                    for (size_t k = 0; k < cnt; k++) {
                        if (iev[k].type != EV_KEY) continue;
                        unsigned short code = iev[k].code;
                        int val = iev[k].value;

                        if ((code == KEY_VOLUMEUP || code == KEY_VOLUMEDOWN) && (val == 1 || val == 2)) {
                            int cur = (last_vol >= 0) ? last_vol : 7;
                            if (shmvar_read_vol(&cur) != 0 && ctl0) read_card0_sys_vol(ctl0, numid0, &cur);
                            int nxt = cur + (code == KEY_VOLUMEUP ? 1 : -1);
                            if (nxt < 0) nxt = 0;
                            if (nxt > 20) nxt = 20;
                            if (ctl0) write_card0_sys_vol(ctl0, numid0, nxt);
                            sync_shmvar_vol(nxt);
                            last_shm_vol = nxt;
                            last_ctl_vol = nxt;
                            osd_show_volume(nxt);
                            snprintf(st.hid_last_key, sizeof(st.hid_last_key), "%s (%d/20)",
                                     code == KEY_VOLUMEUP ? "VOL+" : "VOL-", nxt);
                            log_msg("[HID] %s (%s) -> sys_vol %d/20",
                                    code == KEY_VOLUMEUP ? "KEY_VOLUMEUP" : "KEY_VOLUMEDOWN",
                                    g_hids[i].dev_name, nxt);
                            force_sync = 1;
                            state_dirty = 1;
                        } else if (code == KEY_MUTE && val == 1) {
                            int cur = (last_vol >= 0) ? last_vol : 7;
                            if (shmvar_read_vol(&cur) != 0 && ctl0) read_card0_sys_vol(ctl0, numid0, &cur);
                            int nxt = (cur > 0) ? 0 : (pre_mute_vol > 0 ? pre_mute_vol : 7);
                            if (cur > 0) pre_mute_vol = cur;
                            if (ctl0) write_card0_sys_vol(ctl0, numid0, nxt);
                            sync_shmvar_vol(nxt);
                            last_shm_vol = nxt;
                            last_ctl_vol = nxt;
                            osd_show_volume(nxt);
                            snprintf(st.hid_last_key, sizeof(st.hid_last_key), "%s (%d/20)",
                                     nxt == 0 ? "MUTE" : "UNMUTE", nxt);
                            log_msg("[HID] KEY_MUTE (%s) -> sys_vol %d/20", g_hids[i].dev_name, nxt);
                            force_sync = 1;
                            state_dirty = 1;
                        } else if (code == KEY_PLAYPAUSE && val == 1) {
                            if (usb_mc_press(&pp_mc, monotonic_ms(), g_hids[i].dev_name) == USB_MC_PREV) {
                                fire_media_action("prev", "3x PLAY/PAUSE (PREV)", "DAC: 上一曲", pp_mc.dev, &st);
                                state_dirty = 1;
                            }
                        } else if ((code == KEY_PLAY || code == KEY_PAUSE ||
                                    code == KEY_STOPCD || code == KEY_NEXTSONG || code == KEY_PREVIOUSSONG) &&
                                   val == 1) {
                            const char *cmd = "toggle";
                            const char *kname = "PLAY/PAUSE";
                            const char *toast = "DAC: 播放 / 暂停";
                            if (code == KEY_PLAY) {
                                cmd = "play"; kname = "PLAY"; toast = "DAC: 播放";
                            } else if (code == KEY_PAUSE || code == KEY_STOPCD) {
                                cmd = "pause"; kname = "PAUSE"; toast = "DAC: 暂停";
                            } else if (code == KEY_NEXTSONG) {
                                cmd = "next"; kname = "NEXT"; toast = "DAC: 下一曲";
                            } else if (code == KEY_PREVIOUSSONG) {
                                cmd = "prev"; kname = "PREV"; toast = "DAC: 上一曲";
                            }
                            fire_media_action(cmd, kname, toast, g_hids[i].dev_name, &st);
                            state_dirty = 1;
                        } else if (val == 1) {
                            snprintf(st.hid_last_key, sizeof(st.hid_last_key), "KEY_%u", (unsigned)code);
                            log_msg("[HID] Unmapped key code=%u (%s)", (unsigned)code, g_hids[i].dev_name);
                            state_dirty = 1;
                        }
                    }
                }
                if (nr == 0 || (nr < 0 && errno != EAGAIN && errno != EINTR)) {
                    hid_close_slot(i);
                    usb_mc_reset(&pp_mc);
                    state_dirty = 1;
                }
            }
            if (!other_events && !relevant_tmp && !need_hid_rescan &&
                !force_sync && !state_dirty && pp_mc.clicks == 0) {
                skip_refresh = 1;
            }
        }

        /* Flush pending KEY_PLAYPAUSE multi-click once window expires */
        {
            UsbMultiClickAction mca = usb_mc_poll(&pp_mc, monotonic_ms());
            if (mca == USB_MC_TOGGLE) {
                fire_media_action("toggle", "1x PLAY/PAUSE", "DAC: 播放 / 暂停", pp_mc.dev, &st);
                state_dirty = 1;
            } else if (mca == USB_MC_NEXT) {
                fire_media_action("next", "2x PLAY/PAUSE (NEXT)", "DAC: 下一曲", pp_mc.dev, &st);
                state_dirty = 1;
            }
        }
    }

    usb_mx_close();
    cmd_fifo_close();
    volkey_close();
    jack_close();
    hid_close_all();
    shmvar_close();
    if (ctl0) snd_ctl_close(ctl0);
    if (inotify_fd >= 0) close(inotify_fd);
    unlink(USBEQ_DAEMON_PID);
    log_msg("usbaudio_daemon stopped");
    log_close();
    return 0;
}
