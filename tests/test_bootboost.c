#define _POSIX_C_SOURCE 200809L

#include "bootboost_ctl.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *ROOT = "/tmp/test_bootboost_root";

static const char *ORIG_WPA =
    "#!/bin/sh /etc/rc.common\n"
    "START=96\n"
    "start_service() {\n"
    "    procd_open_instance\n"
    "    ifconfig wlan0 up\n"
    "    for i in $(seq 1 5)\n"
    "    do\n"
    "\twlan=`ifconfig | grep wlan0 | awk '{print $1}'`\n"
    "\tif [ x$wlan==\"xwlan0\" ]; then\n"
    "\t\tusleep 500000\n"
    "\t\tprocd_set_param command wpa_supplicant -iwlan0\n"
    "\t\tprocd_close_instance\n"
    "\telse\n"
    "\t\tusleep 500000\n"
    "\t\tifconfig wlan0 up\n"
    "        fi\n"
    "    done\n"
    "}\n";

static const char *ORIG_RUN =
    "#!/bin/sh\n"
    "          runifnecessary \"keymon\" keymon\n"
    "          runifnecessary \"inputd\" trimui_inputd\n"
    "          runifnecessary \"scened\" trimui_scened\n"
    "          runifnecessary \"trimui_btmanager\" trimui_btmanager\n"
    "          runifnecessary \"hardwareservice\" hardwareservice\n"
    "          runifnecessary \"musicserver\" musicserver\n"
    "          runifnecessary \"trimui_osdd\" /usr/trimui/osd/trimui_osdd\n";

static void write_file(const char *path, const char *body, mode_t mode) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(body, 1, strlen(body), f) == strlen(body));
    fclose(f);
    chmod(path, mode);
}

static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1u);
    assert(buf != NULL);
    assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    buf[sz] = '\0';
    return buf;
}

static void mklink(const char *target, const char *path) {
    unlink(path);
    assert(symlink(target, path) == 0);
}

static void setup_sandbox(void) {
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", ROOT);
    assert(system(cmd) == 0);
    assert(mkdir("/tmp/test_bootboost_root", 0755) == 0);
    assert(mkdir("/tmp/test_bootboost_root/etc", 0755) == 0);
    assert(mkdir("/tmp/test_bootboost_root/etc/init.d", 0755) == 0);
    assert(mkdir("/tmp/test_bootboost_root/etc/rc.d", 0755) == 0);
    assert(mkdir("/tmp/test_bootboost_root/usr", 0755) == 0);
    assert(mkdir("/tmp/test_bootboost_root/usr/trimui", 0755) == 0);
    assert(mkdir("/tmp/test_bootboost_root/usr/trimui/bin", 0755) == 0);

    write_file("/tmp/test_bootboost_root/etc/init.d/wpa_supplicant", ORIG_WPA, 0755);
    write_file("/tmp/test_bootboost_root/etc/init.d/fontconfig", "#!/bin/sh\n", 0755);
    write_file("/tmp/test_bootboost_root/etc/init.d/avahi-daemon", "#!/bin/sh\n", 0755);
    write_file("/tmp/test_bootboost_root/etc/init.d/dnsmasq", "#!/bin/sh\n", 0755);
    write_file("/tmp/test_bootboost_root/etc/init.d/mtp", "#!/bin/sh\n", 0755);
    write_file("/tmp/test_bootboost_root/etc/init.d/adbd", "#!/bin/sh\n", 0755);
    write_file("/tmp/test_bootboost_root/usr/trimui/bin/runtrimui.sh", ORIG_RUN, 0755);

    mklink("../init.d/fontconfig",   "/tmp/test_bootboost_root/etc/rc.d/S50fontconfig");
    mklink("../init.d/avahi-daemon", "/tmp/test_bootboost_root/etc/rc.d/S61avahi-daemon");
    mklink("../init.d/dnsmasq",      "/tmp/test_bootboost_root/etc/rc.d/S60dnsmasq");
    mklink("../init.d/mtp",          "/tmp/test_bootboost_root/etc/rc.d/S98mtp");
    mklink("../init.d/adbd",         "/tmp/test_bootboost_root/etc/rc.d/S80adbd");
}

int main(void) {
    setup_sandbox();
    setenv("BOOTBOOST_ROOT", ROOT, 1);
    setenv("BOOTBOOST_SCRIPT", "apps/settings_ui/pkg/bootboost.sh", 1);

    /* 1. Initial status is all stock (0) */
    BbStatus st;
    assert(bb_read_status(&st) == 0);
    assert(st.recommended_active == 0 && st.total_active == 0 && st.backup_ok == 1);

    /* 2. Apply recommended: 6 recommended items enabled, adbd untouched */
    assert(bb_apply_recommended() == 0);
    assert(bb_read_status(&st) == 0);
    assert(st.recommended_active == 6 && st.total_active == 6 && st.backup_ok == 1);
    assert(st.active[6] == 0); /* adbd remains enabled */

    /* Verify patched scripts pass sh -n and keep critical stock daemons */
    assert(system("sh -n /tmp/test_bootboost_root/etc/init.d/wpa_supplicant") == 0);
    assert(system("sh -n /tmp/test_bootboost_root/usr/trimui/bin/runtrimui.sh") == 0);
    char *wpa_p = read_all("/tmp/test_bootboost_root/etc/init.d/wpa_supplicant");
    char *run_p = read_all("/tmp/test_bootboost_root/usr/trimui/bin/runtrimui.sh");
    assert(strstr(wpa_p, "BOOTBOOST_WPA_FIX=1") != NULL);
    assert(strstr(wpa_p, "usleep 50000") != NULL);
    assert(strstr(wpa_p, "break") != NULL);
    assert(strstr(wpa_p, "[ \"$wlan\" = \"wlan0\" ]") != NULL);
    assert(strstr(run_p, "BOOTBOOST_STOCK_DAEMONS=1") != NULL);
    assert(strstr(run_p, "if [ ! -x /mnt/SDCARD/System/bricktodap/bricktodap ]") != NULL);
    free(wpa_p);
    free(run_p);

    /* 3. Toggle advanced adbd item on and off */
    assert(bb_set_item("adbd", 1) == 0);
    assert(bb_read_status(&st) == 0 && st.active[6] == 1 && st.total_active == 7);
    assert(access("/tmp/test_bootboost_root/etc/rc.d/S80adbd", F_OK) != 0);
    assert(bb_set_item("adbd", 0) == 0);
    assert(bb_read_status(&st) == 0 && st.active[6] == 0 && st.total_active == 6);
    assert(access("/tmp/test_bootboost_root/etc/rc.d/S80adbd", F_OK) == 0);

    /* 4. Restore all: byte-for-byte identical to originals and all symlinks restored */
    assert(bb_restore_all() == 0);
    assert(bb_read_status(&st) == 0);
    assert(st.recommended_active == 0 && st.total_active == 0 && st.backup_ok == 1);
    assert(access("/tmp/test_bootboost_root/etc/rc.d/S50fontconfig", F_OK) == 0);
    assert(access("/tmp/test_bootboost_root/etc/rc.d/S61avahi-daemon", F_OK) == 0);
    assert(access("/tmp/test_bootboost_root/etc/rc.d/S60dnsmasq", F_OK) == 0);
    assert(access("/tmp/test_bootboost_root/etc/rc.d/S98mtp", F_OK) == 0);
    assert(access("/tmp/test_bootboost_root/etc/rc.d/S80adbd", F_OK) == 0);

    char *wpa_r = read_all("/tmp/test_bootboost_root/etc/init.d/wpa_supplicant");
    char *run_r = read_all("/tmp/test_bootboost_root/usr/trimui/bin/runtrimui.sh");
    assert(strcmp(wpa_r, ORIG_WPA) == 0);
    assert(strcmp(run_r, ORIG_RUN) == 0);
    free(wpa_r);
    free(run_r);

    assert(system("rm -rf /tmp/test_bootboost_root") == 0);
    puts("test_bootboost: OK");
    return 0;
}
