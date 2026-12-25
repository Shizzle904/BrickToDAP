/*
 * testbanner: "a test is running" cover for on-device tests. Test tool only, never
 * packaged. Driven by `scripts/brickdbg.py banner`; build with `make testbanner`.
 *
 *   testbanner run --image FILE --parent PID --max SECONDS --stop FILE [--no-grab] [--hold SECONDS]
 *   testbanner clear
 *
 * run    shows FILE (1024x768 BGRA) on its own display layer, above the desktop and the
 *        players, even while they are paused. It draws once and then only sleeps.
 *        - Every key device is grabbed, so nothing queues up in a paused program.
 *          Holding SELECT + START for 2 s creates the stop file and takes the cover off the
 *          screen at once; the keys are released when they are all up. --hold keeps them
 *          up to that long instead, for a test that paused programs and must resume them
 *          before keys reach them again.
 *          A key pressed while the panel is dark or nearly dark lights it for 10 s, then
 *          puts it back, whatever else changed the brightness meanwhile.
 *        - While it runs the handheld does not go to sleep.
 *        - It leaves when the parent process is gone, after --max seconds, or on a signal.
 *          The kernel releases the grab even if it is killed outright.
 * clear  removes a cover left behind by a killed instance.
 */
#define _GNU_SOURCE

#include "disp_layer.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define W 1024
#define H 768
#define BYTES ((size_t)W * H * 4u)
#define BUF_OFF 0x3000000u /* past everything brick_osd and powertuner use (they end at 45 MB) */
#define CHAN 0u            /* powertuner's channel, the layer above its panel: nothing is higher */
#define LAYER 1u
#define ZORDER 15u

#define LCD_SET_BL 0x102UL
#define LCD_GET_BL 0x103UL
#define PEEK_BL 46
#define DARK_BL 2 /* off, or dim mode. Low user levels are real brightness: step 3/14 is raw 4 */
#define PEEK_MS 10000
#define STOP_HOLD_MS 2000

#define STAY_DIR "/tmp/stay_awake.d"
#define STAY_FILE "/tmp/stay_awake"
#define PEEK_FLAG "/tmp/testbanner.peek"

#define MAX_DEVS 16

static volatile sig_atomic_t g_quit;

static void on_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

static long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int layer_ioctl(int disp, unsigned long cmd, SunxiDispLayerCfg *cfg) {
    unsigned long args[4] = { 0UL, (unsigned long)cfg, 1UL, 0UL };
    return ioctl(disp, cmd, args);
}

static int layer(int disp, unsigned long long phys, int enable) {
    SunxiDispLayerCfg c;
    memset(&c, 0, sizeof c);
    c.channel = CHAN;
    c.layer_id = LAYER;
    (void)layer_ioctl(disp, SUNXI_DISP_LAYER_GET_CONFIG, &c);
    c.channel = CHAN;
    c.layer_id = LAYER;
    c.enable = (uint8_t)enable;
    if (enable) {
        c.mode = 0;
        c.zorder = ZORDER;
        c.alpha_mode = 1; /* one alpha for the whole layer: opaque */
        c.alpha_value = 255;
        c.win_x = c.win_y = 0;
        c.win_w = W;
        c.win_h = H;
        c.fb_addr[0] = phys;
        c.fb_addr[1] = c.fb_addr[2] = 0;
        for (int i = 0; i < 3; i++) {
            c.fb_size[i].w = W;
            c.fb_size[i].h = H;
        }
        c.fb_format = 0; /* ARGB8888 */
        c.fb_pre_multiply = 0;
        c.crop_x = c.crop_y = 0;
        c.crop_w = (int64_t)W << 32;
        c.crop_h = (int64_t)H << 32;
    }
    return layer_ioctl(disp, SUNXI_DISP_LAYER_SET_CONFIG, &c);
}

static int backlight(int disp, unsigned long cmd, int value) {
    unsigned long args[4] = { 0UL, (unsigned long)value, 0UL, 0UL };
    return ioctl(disp, cmd, args);
}

/* Returns the physical address of the buffer with the picture in it, 0 on failure. */
static unsigned long long load_image(const char *path) {
    struct fb_fix_screeninfo fi;
    int fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fb < 0) return 0;
    memset(&fi, 0, sizeof fi);
    if (ioctl(fb, FBIOGET_FSCREENINFO, &fi) != 0 || !fi.smem_start || fi.smem_len < BUF_OFF + BYTES) {
        close(fb);
        return 0;
    }
    unsigned char *mem = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fb, (off_t)BUF_OFF);
    close(fb);
    if (mem == MAP_FAILED) return 0;
    FILE *f = fopen(path, "rb");
    size_t got = f ? fread(mem, 1, BYTES, f) : 0;
    if (f) fclose(f);
    __sync_synchronize();
    munmap(mem, BYTES);
    return got == BYTES ? (unsigned long long)fi.smem_start + BUF_OFF : 0;
}

/* Every input device that has keys, grabbed. */
static int grab_keys(struct pollfd *fds) {
    int n = 0;
    DIR *d = opendir("/dev/input");
    if (!d) return 0;
    struct dirent *e;
    while (n < MAX_DEVS && (e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char path[300];
        unsigned long types = 0;
        snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGBIT(0, sizeof types), &types) < 0 || !(types & (1UL << EV_KEY)) ||
            ioctl(fd, EVIOCGRAB, 1) != 0) {
            close(fd);
            continue;
        }
        fds[n].fd = fd;
        fds[n].events = POLLIN;
        n++;
    }
    closedir(d);
    return n;
}

static void touch(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) close(fd);
}

int main(int argc, char **argv) {
    const char *image = NULL, *stop = NULL;
    int parent = 0, max_s = 0, grab = 1, hold_s = 0;
    int disp = open("/dev/disp", O_RDWR | O_CLOEXEC);
    if (disp < 0) {
        perror("/dev/disp");
        return 1;
    }
    if (argc > 1 && !strcmp(argv[1], "clear")) return layer(disp, 0, 0) != 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--no-grab")) grab = 0;
        else if (i + 1 >= argc) break;
        else if (!strcmp(argv[i], "--image")) image = argv[++i];
        else if (!strcmp(argv[i], "--stop")) stop = argv[++i];
        else if (!strcmp(argv[i], "--parent")) parent = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--max")) max_s = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--hold")) hold_s = atoi(argv[++i]);
    }
    /* No parent or no time limit would be a cover nothing ever removes */
    if (argc < 2 || strcmp(argv[1], "run") || !image || !stop || parent <= 1 || max_s <= 0) {
        fprintf(stderr, "usage: testbanner run --image F --parent PID --max S --stop F [--no-grab] [--hold S] | clear\n");
        return 2;
    }

    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    if (signal(SIGHUP, on_signal) == SIG_IGN) signal(SIGHUP, SIG_IGN); /* a detached start stays detached */

    unsigned long long phys = load_image(image);
    if (!phys || layer(disp, phys, 1) != 0) {
        fprintf(stderr, "testbanner: cannot show %s\n", image);
        return 1;
    }

    /* A live pid in this folder stops a closing player from removing stay_awake */
    char marker[64];
    int had_stay = access(STAY_FILE, F_OK) == 0;
    mkdir(STAY_DIR, 0755);
    snprintf(marker, sizeof marker, STAY_DIR "/%ld", (long)getpid());
    touch(marker);
    touch(STAY_FILE);

    struct pollfd fds[MAX_DEVS];
    int ndev = grab ? grab_keys(fds) : 0;
    fprintf(stderr, "testbanner: showing, %d key devices grabbed\n", ndev);

    int select_down = 0, start_down = 0, down = 0;
    long long end = now_ms() + (long long)max_s * 1000;
    long long chord_since = 0, peek_until = 0, leave_at = 0;
    int peek_from = 0, user_stop = 0; /* brightness before the peek; left because of the chord */

    while (!g_quit) {
        long long now = now_ms();
        if (now >= end || (leave_at && now >= leave_at)) break;
        if (kill(parent, 0) != 0 && errno == ESRCH) break;
        if (access(STAY_FILE, F_OK) != 0) touch(STAY_FILE);
        if (chord_since && now - chord_since >= STOP_HOLD_MS) {
            touch(stop);
            chord_since = 0;
            fprintf(stderr, "testbanner: stop asked for\n");
            user_stop = 1;
            /* Gone as soon as the two seconds are up, while the keys are still down */
            layer(disp, 0, 0);
            int bl = backlight(disp, LCD_GET_BL, 0);
            if (bl >= 0 && bl <= DARK_BL) backlight(disp, LCD_SET_BL, PEEK_BL);
            unlink(PEEK_FLAG);
            peek_until = 0;
            if (hold_s <= 0) break;
            leave_at = now + (long long)hold_s * 1000; /* the test restores and exits before this */
        }
        if (peek_until && now >= peek_until) {
            fprintf(stderr, "testbanner: peek over, backlight %d back to %d\n",
                    backlight(disp, LCD_GET_BL, 0), peek_from);
            backlight(disp, LCD_SET_BL, peek_from);
            unlink(PEEK_FLAG);
            peek_until = 0;
        }

        if (poll(fds, (nfds_t)ndev, chord_since || peek_until ? 100 : 500) <= 0) continue;
        for (int i = 0; i < ndev; i++) {
            if (fds[i].revents & (POLLERR | POLLHUP)) fds[i].fd = -1;
            if (!(fds[i].revents & POLLIN)) continue;
            struct input_event ev;
            while (read(fds[i].fd, &ev, sizeof ev) == (ssize_t)sizeof ev) {
                if (ev.type != EV_KEY || ev.value == 2) continue;
                down += ev.value ? 1 : -1;
                if (down < 0) down = 0;
                if (ev.code == BTN_SELECT) select_down = ev.value;
                if (ev.code == BTN_START) start_down = ev.value;
                if (!ev.value || user_stop) continue;
                int bl = backlight(disp, LCD_GET_BL, 0);
                if (!peek_until) {
                    if (bl < 0 || bl > DARK_BL) continue;
                    peek_from = bl;
                    fprintf(stderr, "testbanner: key while backlight %d, lighting\n", bl);
                }
                touch(PEEK_FLAG);
                backlight(disp, LCD_SET_BL, PEEK_BL);
                peek_until = now_ms() + PEEK_MS;
            }
        }
        if (!(select_down && start_down)) chord_since = 0;
        else if (!chord_since && !leave_at) chord_since = now_ms();
    }

    layer(disp, 0, 0);
    /* Let go of the keys only once they are up, or a program would see half a press.
     * Timed, not counted: a held key may keep sending repeat events. */
    for (long long give_up = now_ms() + 10000; down > 0 && now_ms() < give_up;) {
        if (poll(fds, (nfds_t)ndev, 100) <= 0) continue;
        for (int i = 0; i < ndev; i++) {
            struct input_event ev;
            while (fds[i].fd >= 0 && read(fds[i].fd, &ev, sizeof ev) == (ssize_t)sizeof ev)
                if (ev.type == EV_KEY && ev.value != 2 && down + (ev.value ? 1 : -1) >= 0) down += ev.value ? 1 : -1;
        }
    }
    for (int i = 0; i < ndev; i++)
        if (fds[i].fd >= 0) close(fds[i].fd);
    if (peek_until) backlight(disp, LCD_SET_BL, peek_from);
    unlink(PEEK_FLAG);
    unlink(marker);
    if (!had_stay) unlink(STAY_FILE); /* a player still running holds its own marker and touches it again */
    return 0;
}
