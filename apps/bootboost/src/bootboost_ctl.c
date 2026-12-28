#define _POSIX_C_SOURCE 200809L

#include "bootboost_ctl.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static const BbItemMeta g_items[BB_ITEM_COUNT] = {
    {
        "fontconfig", 1,
        "跳过开机字体缓存重建", "Skip Boot Font Cache",
        "停用 S50fontconfig（fc-cache -f）。BrickToDAP 直接加载字体文件，完全不依赖 fontconfig。",
        "Disables S50fontconfig (fc-cache -f). BrickToDAP loads fonts directly without fontconfig.",
        "安全 · 提速明显", "Safe · Fast"
    },
    {
        "wpa_fix", 1,
        "修复原厂 Wi-Fi 启动空等 bug", "Fix Stock Wi-Fi Boot Loop",
        "修复 /etc/init.d/wpa_supplicant 缺空格与缺少 break 导致的 5×500ms 空等，保留完整备份。",
        "Fixes missing spaces and break in /etc/init.d/wpa_supplicant (5x500ms wasted wait).",
        "安全 · 约 -2.5s", "Safe · ~2.5s"
    },
    {
        "stock_daemons", 1,
        "BrickToDAP 下跳过冗余原厂服务", "Skip Unused Stock Daemons",
        "仅在进入 BrickToDAP 时跳过 musicserver / trimui_btmanager / trimui_scened；切回原厂桌面自动恢复。",
        "Skips musicserver, btmanager and scened under BrickToDAP only; stock UI still launches them.",
        "安全 · 降负载", "Safe · Lighter"
    },
    {
        "avahi", 1,
        "停用 mDNS 广播 (avahi-daemon)", "Disable mDNS (avahi-daemon)",
        "停用 S61avahi-daemon。局域网 IP 访问、SSH、Kikoeru、Jellyfin、Tailscale 均不受影响。",
        "Disables S61avahi-daemon. IP access, SSH, Kikoeru, Jellyfin and Tailscale keep working.",
        "安全 · 省内存", "Safe · Less RAM"
    },
    {
        "dnsmasq", 1,
        "停用本地 DHCP/DNS (dnsmasq)", "Disable dnsmasq",
        "停用 S60dnsmasq。掌机作为客户端连接路由器时无需本地 DHCP 服务。",
        "Disables S60dnsmasq. Not needed when connecting to a router as a Wi-Fi client.",
        "安全 · 省内存", "Safe · Less RAM"
    },
    {
        "stock_mtp", 1,
        "停用开机原厂 MTP 服务", "Disable Boot Stock MTP",
        "停用 S98mtp（开机自启 MtpDaemon）。BrickToDAP 的「USB 音乐传歌」仍会按需启动。",
        "Disables S98mtp at boot. BrickToDAP USB Music MTP still launches MtpDaemon on demand.",
        "安全 · 省内存", "Safe · Less RAM"
    },
    {
        "adbd", 0,
        "停用开机 ADB 调试 (高级)", "Disable Boot ADB (Advanced)",
        "停用 S80adbd。仅建议不通过 USB 使用 adb 的用户开启；不影响 Wi-Fi SSH 与 USB 传歌。",
        "Disables S80adbd at boot. Wi-Fi SSH and USB MTP remain available.",
        "高级 · 可选", "Advanced"
    }
};

const BbItemMeta *bb_item_meta(int idx) {
    if (idx < 0 || idx >= BB_ITEM_COUNT) return NULL;
    return &g_items[idx];
}

static const char *resolve_script_path(void) {
    const char *env = getenv("BOOTBOOST_SCRIPT");
    if (env && env[0]) return env;
    if (access("./bootboost.sh", R_OK) == 0) return "./bootboost.sh";
    return "/mnt/SDCARD/Apps/BrickBootBoost/bootboost.sh";
}

static int run_script(const char *arg1, const char *arg2, const char *arg3,
                      char *out, size_t out_sz) {
    const char *script = resolve_script_path();
    if (!script || !script[0]) return -1;

    int pfd[2] = { -1, -1 };
    if (out && out_sz > 0) {
        out[0] = '\0';
        if (pipe(pfd) != 0) return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        if (pfd[0] >= 0) { close(pfd[0]); close(pfd[1]); }
        return -1;
    }
    if (pid == 0) {
        if (pfd[1] >= 0) {
            close(pfd[0]);
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[1]);
        }
        if (arg3)      execl("/bin/sh", "sh", script, arg1, arg2, arg3, (char *)NULL);
        else if (arg2) execl("/bin/sh", "sh", script, arg1, arg2, (char *)NULL);
        else           execl("/bin/sh", "sh", script, arg1, (char *)NULL);
        _exit(127);
    }

    if (pfd[1] >= 0) close(pfd[1]);
    if (pfd[0] >= 0) {
        size_t pos = 0;
        while (pos + 1 < out_sz) {
            ssize_t r = read(pfd[0], out + pos, out_sz - 1 - pos);
            if (r > 0) pos += (size_t)r;
            else if (r < 0 && errno == EINTR) continue;
            else break;
        }
        out[pos] = '\0';
        close(pfd[0]);
    }

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

int bb_read_status(BbStatus *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->backup_ok = 1;

    char buf[1024];
    if (run_script("status", NULL, NULL, buf, sizeof(buf)) != 0) return -1;

    char *line = buf;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *eq = strchr(line, '=');
        if (eq) {
            *eq = '\0';
            const char *k = line;
            int v = atoi(eq + 1);
            if (strcmp(k, "recommended_active") == 0) out->recommended_active = v;
            else if (strcmp(k, "total_active") == 0) out->total_active = v;
            else if (strcmp(k, "backup_ok") == 0) out->backup_ok = v;
            else {
                for (int i = 0; i < BB_ITEM_COUNT; i++) {
                    if (strcmp(k, g_items[i].key) == 0) {
                        out->active[i] = (v != 0) ? 1 : 0;
                        break;
                    }
                }
            }
        }
        line = nl ? (nl + 1) : NULL;
    }
    return 0;
}

int bb_set_item(const char *key, int enable) {
    if (!key || !key[0]) return -1;
    return run_script("set", key, enable ? "1" : "0", NULL, 0);
}

int bb_apply_recommended(void) {
    return run_script("apply_recommended", NULL, NULL, NULL, 0);
}

int bb_restore_all(void) {
    return run_script("restore_all", NULL, NULL, NULL, 0);
}
