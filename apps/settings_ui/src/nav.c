#include "nav.h"

#include <string.h>

static const SuTab k_tabs[SU_TAB_COUNT] = {
    { "常规与交互", "General", 3, {
        { SU_PAGE_SYSTEM, SYS_VIEW_DISPLAY, "显示与主题", "Display" },
        { SU_PAGE_SYSTEM, SYS_VIEW_KEYS,    "按键与灯效", "Keys & LEDs" },
        { SU_PAGE_SYSTEM, SYS_VIEW_SLEEP,   "休眠与系统", "Sleep & Power" },
    } },
    { "网络与传输", "Network", 4, {
        { SU_PAGE_SYSTEM,    SYS_VIEW_WIFI, "Wi-Fi 与传歌", "Wi-Fi & MTP" },
        { SU_PAGE_TAILSCALE, TS_VIEW_CTRL,  "Tailscale",    "Tailscale" },
        { SU_PAGE_TAILSCALE, TS_VIEW_PEERS, "节点列表",     "Peers" },
        { SU_PAGE_TAILSCALE, TS_VIEW_LOGS,  "配置与日志",   "Logs" },
    } },
    { "音频与蓝牙", "Audio & BT", 6, {
        { SU_PAGE_EQUALIZER, EQ_VIEW_CURVE,   "10 段 EQ",   "10-Band EQ" },
        { SU_PAGE_EQUALIZER, EQ_VIEW_TUNE,    "调音",       "Tuning" },
        { SU_PAGE_EQUALIZER, EQ_VIEW_PRESETS, "EQ 预设",    "Presets" },
        { SU_PAGE_BLUETOOTH, BT_VIEW_STATUS,  "蓝牙开关",   "Bluetooth" },
        { SU_PAGE_BLUETOOTH, BT_VIEW_DEVS,    "蓝牙耳机",   "Headsets" },
        { SU_PAGE_BLUETOOTH, BT_VIEW_CODEC,   "蓝牙音质",   "Codec" },
    } },
    { "性能与电源", "Power", 3, {
        { SU_PAGE_POWER, PW_VIEW_TELEM,   "功耗与曲线",     "Power Graph" },
        { SU_PAGE_POWER, PW_VIEW_CPU,     "CPU 频压与温控", "CPU & Thermal" },
        { SU_PAGE_POWER, PW_VIEW_BATTERY, "电池与供电",     "Battery & USB" },
    } },
    { "高级与维护", "Advanced", 5, {
        { SU_PAGE_MAINT,     MT_VIEW_BOOT,    "开机加速",   "Boot Speed" },
        { SU_PAGE_EQUALIZER, EQ_VIEW_SERVICE, "DAC 底层",   "DAC Service" },
        { SU_PAGE_BLUETOOTH, BT_VIEW_SERVICE, "蓝牙服务",   "BT Service" },
        { SU_PAGE_BLUETOOTH, BT_VIEW_DIAG,    "蓝牙日志",   "BT Logs" },
        { SU_PAGE_MAINT,     MT_VIEW_STORE,   "存储与恢复", "Storage" },
    } },
};

const SuTab *su_nav_tab(int tab) {
    if (tab < 0 || tab >= SU_TAB_COUNT) tab = 0;
    return &k_tabs[tab];
}

void su_nav_find(const char *name, int *tab, int *view) {
    static const struct { const char *name; SuPageId page; int view; } k_names[] = {
        { "system",     SU_PAGE_SYSTEM,    SYS_VIEW_DISPLAY },
        { "general",    SU_PAGE_SYSTEM,    SYS_VIEW_DISPLAY },
        { "equalizer",  SU_PAGE_EQUALIZER, EQ_VIEW_CURVE },
        { "eq",         SU_PAGE_EQUALIZER, EQ_VIEW_CURVE },
        { "bluetooth",  SU_PAGE_BLUETOOTH, BT_VIEW_STATUS },
        { "bt",         SU_PAGE_BLUETOOTH, BT_VIEW_STATUS },
        { "power",      SU_PAGE_POWER,     PW_VIEW_TELEM },
        { "powertuner", SU_PAGE_POWER,     PW_VIEW_TELEM },
        { "tailscale",  SU_PAGE_TAILSCALE, TS_VIEW_CTRL },
        { "ts",         SU_PAGE_TAILSCALE, TS_VIEW_CTRL },
        { "bootboost",  SU_PAGE_MAINT,     MT_VIEW_BOOT },
    };
    *tab = 0;
    *view = 0;
    for (size_t i = 0; name && i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (strcmp(name, k_names[i].name) != 0) continue;
        for (int t = 0; t < SU_TAB_COUNT; t++) {
            for (int v = 0; v < k_tabs[t].n; v++) {
                if (k_tabs[t].views[v].page == k_names[i].page && k_tabs[t].views[v].view == k_names[i].view) {
                    *tab = t;
                    *view = v;
                    return;
                }
            }
        }
    }
}
