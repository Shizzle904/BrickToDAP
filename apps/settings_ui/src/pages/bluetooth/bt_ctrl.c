#define _POSIX_C_SOURCE 200809L

#include "bt_ctrl.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char g_appdir[256] = ".";
static char g_settings_path[320];
static char g_daemon_sh[320];
static BtSettings g_settings;

static const char *resolve_btaudio_dir(void) {
    if (access("/mnt/SDCARD/System/bricktodap/daemons/btaudio/scripts/daemon.sh", F_OK) == 0) {
        return "/mnt/SDCARD/System/bricktodap/daemons/btaudio";
    }
    if (access("/mnt/SDCARD/Apps/BtAudio/scripts/daemon.sh", F_OK) == 0) {
        return "/mnt/SDCARD/Apps/BtAudio";
    }
    return ".";
}

static void spawn_daemon_sh_async(const char *arg) {
    if (access(g_daemon_sh, F_OK) != 0) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t p2 = fork();
        if (p2 != 0) _exit(0);
        (void)setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        for (int fd = 3; fd < 256; fd++) close(fd);
        execl("/bin/sh", "sh", g_daemon_sh, arg, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    (void)waitpid(pid, &status, 0);
}

static int file_exists(const char *p) {
    return (p && access(p, F_OK) == 0);
}

static int read_daemon_pid_fast(void) {
    FILE *f = fopen("/tmp/btaudio_daemon.pid", "r");
    if (!f) return 0;
    int pid = 0;
    if (fscanf(f, "%d", &pid) != 1) pid = 0;
    fclose(f);
    if (pid <= 1 || kill((pid_t)pid, 0) != 0) return 0;
    char cmd_path[64], cmd[256];
    snprintf(cmd_path, sizeof(cmd_path), "/proc/%d/cmdline", pid);
    FILE *cf = fopen(cmd_path, "rb");
    if (!cf) return 0;
    size_t n = fread(cmd, 1, sizeof(cmd) - 1, cf);
    fclose(cf);
    if (n == 0) return 0;
    for (size_t i = 0; i < n; i++) {
        if (cmd[i] == '\0') cmd[i] = ' ';
    }
    cmd[n] = '\0';
    return strstr(cmd, "btaudio_daemon") ? pid : 0;
}

static int read_rfkill0_local(void) {
    FILE *f = fopen("/sys/class/rfkill/rfkill0/state", "r");
    if (!f) return 0;
    int v = 0;
    if (fscanf(f, "%d", &v) != 1) v = 0;
    fclose(f);
    return v;
}

static int send_daemon_cmd(const char *cmd_line) {
    if (!cmd_line || !cmd_line[0]) return -1;
    return bt_write_file_atomic(BTAUDIO_CMD_PATH, cmd_line, strlen(cmd_line));
}

void bt_ctrl_init(const char *appdir) {
    const char *base = (appdir && appdir[0]) ? appdir : resolve_btaudio_dir();
    snprintf(g_appdir, sizeof(g_appdir), "%s", base);
    snprintf(g_settings_path, sizeof(g_settings_path), "%s/settings.json", g_appdir);
    snprintf(g_daemon_sh, sizeof(g_daemon_sh), "%s/scripts/daemon.sh", g_appdir);

    if (bt_settings_load(g_settings_path, &g_settings) != 0) {
        bt_settings_default(&g_settings);
        (void)bt_settings_save(g_settings_path, &g_settings);
    }
    bt_write_args_env(&g_settings);
}

void bt_ctrl_ensure_started_async(void) {
    int need_daemon = (read_daemon_pid_fast() <= 0);
    int need_hook = (g_settings.hook_enabled && !bt_hook_is_active() && read_rfkill0_local() == 0);
    if (need_daemon && need_hook) {
        spawn_daemon_sh_async("ensure_started");
    } else if (need_daemon) {
        spawn_daemon_sh_async("start");
    } else if (need_hook) {
        spawn_daemon_sh_async("install_hook");
    }
}

const BtSettings *bt_ctrl_settings(void) {
    return &g_settings;
}

BtSettings *bt_ctrl_settings_mut(void) {
    return &g_settings;
}

int bt_ctrl_save_and_reload(void) {
    int rc = bt_settings_save(g_settings_path, &g_settings);
    bt_write_args_env(&g_settings);
    (void)bt_write_file_atomic(BTAUDIO_RELOAD_PATH, "1\n", 2);
    return rc;
}

void bt_ctrl_poll_snapshot(BtSnapshot *out) {
    if (!out) return;
    if (bt_snapshot_read_json(BTAUDIO_STATE_PATH, out) != 0) {
        memset(out, 0, sizeof(*out));
        snprintf(out->bt_chip, sizeof(out->bt_chip), "XR829_BT");
        snprintf(out->bt_lmp, sizeof(out->bt_lmp), "4.1 (EDR 2M/3M)");
        snprintf(out->acl_mtu, sizeof(out->acl_mtu), "1021:8");
        out->uart_baud = 1500000;
        out->uart_clk_mhz = 24;
    }
    int dpid = read_daemon_pid_fast();
    if (dpid <= 0) {
        out->daemon_running = 0;
        out->daemon_pid = 0;
        out->daemon_rss_kb = 0;
    } else {
        out->daemon_running = 1;
        out->daemon_pid = dpid;
    }
    out->hook_active = bt_hook_is_active();
    out->bt_rfkill = read_rfkill0_local();
    out->hci0_up = file_exists("/sys/class/bluetooth/hci0") ? 1 : 0;
}

void bt_ctrl_start_daemon_async(void) { spawn_daemon_sh_async("start"); }
void bt_ctrl_stop_daemon_async(void)  { spawn_daemon_sh_async("stop"); }

void bt_ctrl_install_hook_async(void) {
    g_settings.hook_enabled = 1;
    bt_settings_save(g_settings_path, &g_settings);
    bt_write_args_env(&g_settings);
    spawn_daemon_sh_async("install_hook");
}

void bt_ctrl_uninstall_hook_async(void) {
    g_settings.hook_enabled = 0;
    bt_settings_save(g_settings_path, &g_settings);
    spawn_daemon_sh_async("uninstall_hook");
}

void bt_ctrl_restart_bluealsa_async(void) {
    bt_write_args_env(&g_settings);
    spawn_daemon_sh_async("restart_bluealsa");
}

void bt_ctrl_set_bt_power_async(int on) {
    spawn_daemon_sh_async(on ? "bt_on" : "bt_off");
}

void bt_ctrl_reconnect_last_async(void) {
    if (read_daemon_pid_fast() > 0) {
        if (send_daemon_cmd("connect\n") == 0) return;
    }
    spawn_daemon_sh_async("reconnect");
}

int bt_ctrl_switch_codec(const char *codec) {
    if (!codec || !codec[0]) return -1;
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "codec %.48s\n", codec);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return -1;
    return send_daemon_cmd(buf);
}

int bt_ctrl_switch_device(const char *mac) {
    if (!bt_is_valid_mac(mac)) return -1;
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "switch %.17s\n", mac);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return -1;
    return send_daemon_cmd(buf);
}

int bt_ctrl_disconnect_device(void) {
    return send_daemon_cmd("disconnect\n");
}

int bt_ctrl_avrcp_max(void)     { return send_daemon_cmd("avrcp_max\n"); }
int bt_ctrl_preview_start(void) { return send_daemon_cmd("preview_start\n"); }
int bt_ctrl_preview_stop(void)  { return send_daemon_cmd("preview_stop\n"); }

int bt_ctrl_boot_enabled(void) {
    return file_exists(BTAUDIO_BOOT_SCRIPT);
}

int bt_ctrl_set_boot_enabled(int on) {
    if (!on) {
        unlink(BTAUDIO_BOOT_SCRIPT);
        return 0;
    }
    mkdir("/mnt/SDCARD/System", 0755);
    mkdir("/mnt/SDCARD/System/starts", 0755);
    char script[384];
    int n = snprintf(script, sizeof(script),
                     "#!/bin/sh\n'%s/scripts/daemon.sh' boot >/tmp/btaudio_boot.log 2>&1 &\n",
                     g_appdir);
    if (n <= 0 || (size_t)n >= sizeof(script)) return -1;
    if (bt_write_file_atomic(BTAUDIO_BOOT_SCRIPT, script, (size_t)n) != 0) return -1;
    chmod(BTAUDIO_BOOT_SCRIPT, 0755);
    return 0;
}

int bt_ctrl_read_logs(char lines[][160], int max_lines, int which_log) {
    if (!lines || max_lines <= 0) return 0;
    const char *path = (which_log == 1) ? BTAUDIO_BLUEALSA_LOG : BTAUDIO_DAEMON_LOG;
    FILE *f = fopen(path, "r");
    if (!f) return 0;

    char (*ring)[160] = (char (*)[160])malloc((size_t)max_lines * 160u);
    if (!ring) {
        fclose(f);
        return 0;
    }
    int total = 0;
    char buf[256];
    while (fgets(buf, sizeof(buf), f)) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
        snprintf(ring[total % max_lines], 160, "%.159s", buf);
        total++;
    }
    fclose(f);

    int count = (total < max_lines) ? total : max_lines;
    int start = (total < max_lines) ? 0 : (total % max_lines);
    for (int i = 0; i < count; i++) {
        memcpy(lines[i], ring[(start + i) % max_lines], 160);
    }
    free(ring);
    return count;
}

void bt_ctrl_clear_logs(void) {
    FILE *f1 = fopen(BTAUDIO_DAEMON_LOG, "w");
    if (f1) fclose(f1);
    FILE *f2 = fopen(BTAUDIO_BLUEALSA_LOG, "w");
    if (f2) fclose(f2);
}
