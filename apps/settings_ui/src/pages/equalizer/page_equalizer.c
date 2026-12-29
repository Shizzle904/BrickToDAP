#define _POSIX_C_SOURCE 200809L

#include "page.h"
#include "audio_ctrl.h"
#include <brick_ipc.h>
#include <hp_balance.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>

enum {
    EQ_SUB_CURVE = 0,
    EQ_SUB_DAC,
    EQ_SUB_PRESETS,
    EQ_SUB_COUNT
};

enum {
    EQ_PARAM_GAIN = 0,
    EQ_PARAM_FREQ,
    EQ_PARAM_Q,
    EQ_PARAM_TYPE,
    EQ_PARAM_PREAMP,
    EQ_PARAM_COUNT
};

#define EQ_CTRL_ROWS 11
/* Shown first: headphone attenuation (9) and balance (10); the numbers are what run_ctrl_item takes. */
static const int k_ctrl_order[EQ_CTRL_ROWS] = { 9, 10, 0, 1, 2, 3, 4, 5, 6, 7, 8 };
#define EQ_LOG_BUF   80
#define EQ_LOG_VIS   6

typedef struct {
    int           inited;
    int           sub_tab;
    int           user_picked_target;
    int           eq_band;
    int           eq_param;
    int           eq_dirty;
    uint32_t      eq_save_at_ms;

    int           ctrl_sel;
    int           ctrl_scroll;
    int           preset_sel;

    char          log_lines[EQ_LOG_BUF][160];
    int           log_count;
    int           log_scroll;
    uint32_t      next_poll_ms;

    int           save_modal_open;
    int           save_slot_sel;

    BuModal       confirm;
    int           confirm_uninstall;

    AudioSnapshot snap;
    UsbDacDetail  dac;
} EqPageState;

static EqPageState g_eq;
static HpBal g_hp;

static int hp_path(char *out, size_t sz) {
    char dir[512];
    if (bi_resolve_asset_path(BI_ASSET_CONFIG_DIR, NULL, dir, sizeof(dir)) != 0) return -1;
    snprintf(out, sz, "%s/" HP_BAL_CFG, dir);
    return 0;
}

/* The usbaudio service publishes the choice to the EQ plugin, which every output goes through. */
static void hp_store(HpBal b) {
    char path[600], buf[48];
    g_hp = hp_clamp(b);
    int n = snprintf(buf, sizeof(buf), "atten=%d\nbalance=%d\n", g_hp.atten, g_hp.balance);
    if (hp_path(path, sizeof(path)) != 0 || bi_write_file_atomic(path, buf, (size_t)n) != 0) {
        bu_toast_show(bu_tr("保存失败", "Could not save"), BU_TOAST_ERR, 1500);
        return;
    }
    FILE *f = fopen(USBEQ_RELOAD_FLAG, "w");
    if (f) fclose(f);
}

static void hp_text(int idx, char *out, size_t sz) {
    if (idx == 9) {
        if (g_hp.atten) snprintf(out, sz, "-%d dB", g_hp.atten);
        else snprintf(out, sz, "%s", bu_tr("关", "Off"));
    } else if (!g_hp.balance) {
        snprintf(out, sz, "%s", bu_tr("居中", "Centre"));
    } else {
        snprintf(out, sz, g_hp.balance > 0 ? bu_tr("偏右 %d dB", "Right %d dB") : bu_tr("偏左 %d dB", "Left %d dB"),
                 abs(g_hp.balance));
    }
}

static void hp_step(int idx, int delta) {
    HpBal b = g_hp;
    if (idx == 9) b.atten = ((b.atten / 6 + delta + 3) % 3) * 6;
    else b.balance += delta;
    hp_store(b);
}

static void flush_eq_if_dirty(int force) {
    if (!g_eq.eq_dirty) return;
    if (force || bp_now_ms() >= g_eq.eq_save_at_ms) {
        (void)audio_ctrl_save_settings();
        g_eq.eq_dirty = 0;
    }
}

static void mark_eq_dirty(void) {
    int tgt = audio_ctrl_get_eq_target();
    EqProfile prof;
    audio_ctrl_get_target_profile(tgt, &prof);
    if (strncmp(prof.active_preset_id, "custom", 6) != 0) {
        snprintf(prof.active_preset_id, sizeof(prof.active_preset_id), "modified");
        audio_ctrl_set_target_profile(tgt, &prof);
    }
    audio_ctrl_push_eq_live();
    g_eq.eq_dirty = 1;
    g_eq.eq_save_at_ms = bp_now_ms() + 600u;
}

static void cycle_eq_target(int delta) {
    flush_eq_if_dirty(1);
    g_eq.user_picked_target = 1;
    int cur = audio_ctrl_get_eq_target();
    int nxt = (cur + delta % EQ_TARGET_COUNT + EQ_TARGET_COUNT) % EQ_TARGET_COUNT;
    audio_ctrl_set_eq_target(nxt);
    char msg[96];
    snprintf(msg, sizeof(msg), "%s: %s",
             bu_tr("EQ 编辑对象", "EQ Target"), audio_ctrl_eq_target_label(nxt));
    bu_toast_show(msg, BU_TOAST_INFO, 1400);
}

static void refresh_logs(int stick_bottom) {
    g_eq.log_count = audio_ctrl_read_log_lines(g_eq.log_lines, EQ_LOG_BUF);
    int max_sc = (g_eq.log_count > EQ_LOG_VIS) ? (g_eq.log_count - EQ_LOG_VIS) : 0;
    if (stick_bottom || g_eq.log_scroll > max_sc) g_eq.log_scroll = max_sc;
    if (g_eq.log_scroll < 0) g_eq.log_scroll = 0;
}

static void ensure_ctrl_visible(int vis) {
    if (g_eq.ctrl_sel < g_eq.ctrl_scroll) g_eq.ctrl_scroll = g_eq.ctrl_sel;
    if (g_eq.ctrl_sel >= g_eq.ctrl_scroll + vis) g_eq.ctrl_scroll = g_eq.ctrl_sel - (vis - 1);
    if (g_eq.ctrl_scroll < 0) g_eq.ctrl_scroll = 0;
}

static void fmt_freq_short(float hz, char *buf, size_t sz) {
    if (hz >= 1000.0f) {
        float khz = hz / 1000.0f;
        if (fabsf(khz - roundf(khz)) < 0.05f) snprintf(buf, sz, "%.0fk", khz);
        else snprintf(buf, sz, "%.1fk", khz);
    } else {
        snprintf(buf, sz, "%.0f", hz);
    }
}

static void fmt_rate_khz(int hz, char *buf, size_t sz) {
    if (hz <= 0) { snprintf(buf, sz, "--"); return; }
    if ((hz % 1000) == 0) snprintf(buf, sz, "%d kHz", hz / 1000);
    else snprintf(buf, sz, "%.1f kHz", (double)hz / 1000.0);
}

static void adjust_eq_param(int delta) {
    int tgt = audio_ctrl_get_eq_target();
    EqProfile prof;
    audio_ctrl_get_target_profile(tgt, &prof);
    UsbEqBand *b = &prof.bands[g_eq.eq_band];
    int param = (prof.eq_mode == EQ_MODE_GEQ && g_eq.eq_param != EQ_PARAM_PREAMP)
                ? EQ_PARAM_GAIN : g_eq.eq_param;

    switch (param) {
    case EQ_PARAM_GAIN: {
        float g = b->gain_db + (float)delta * 0.5f;
        if (g > 12.0f) g = 12.0f;
        if (g < -12.0f) g = -12.0f;
        b->gain_db = roundf(g * 2.0f) / 2.0f;
        if (!prof.eq_enabled && fabsf(b->gain_db) >= 0.5f) {
            prof.eq_enabled = 1;
            bu_toast_show(bu_tr("EQ 已自动开启", "EQ Auto-Enabled"), BU_TOAST_INFO, 1200);
        }
        break;
    }
    case EQ_PARAM_FREQ: {
        float factor = (delta > 0) ? 1.059463f : (1.0f / 1.059463f);
        float f = b->freq_hz * factor;
        if (f < 20.0f) f = 20.0f;
        if (f > 20000.0f) f = 20000.0f;
        b->freq_hz = roundf(f);
        break;
    }
    case EQ_PARAM_Q: {
        float q = b->q + (float)delta * 0.1f;
        if (q < 0.3f) q = 0.3f;
        if (q > 10.0f) q = 10.0f;
        b->q = roundf(q * 10.0f) / 10.0f;
        break;
    }
    case EQ_PARAM_TYPE:
        b->type = (b->type + (delta > 0 ? 1 : 2)) % 3;
        break;
    case EQ_PARAM_PREAMP:
        if (prof.auto_preamp && delta != 0) {
            prof.auto_preamp = 0;
            bu_toast_show(bu_tr("已切至手动 Preamp", "Manual Preamp"), BU_TOAST_INFO, 1200);
        } else {
            float p = prof.preamp_db + (float)delta * 0.5f;
            if (p > 6.0f) p = 6.0f;
            if (p < -15.0f) p = -15.0f;
            prof.preamp_db = roundf(p * 2.0f) / 2.0f;
        }
        break;
    }
    audio_ctrl_set_target_profile(tgt, &prof);
    mark_eq_dirty();
}

static void run_ctrl_item(int idx) {
    UsbAudioSettings *cfg = audio_ctrl_settings();
    switch (idx) {
    case 9:
        hp_step(9, 1);
        break;
    case 10: { /* A centres the balance */
        HpBal b = g_hp;
        b.balance = 0;
        hp_store(b);
        break;
    }
    case 0: /* Start / Stop daemon */
        if (g_eq.snap.daemon_running) {
            bu_toast_show(audio_ctrl_daemon_stop() == 0
                              ? bu_tr("已停止音量同步守护", "usbaudio_daemon stopped")
                              : bu_tr("停止守护失败", "Stop failed"),
                          BU_TOAST_INFO, 1500);
        } else {
            bu_toast_show(audio_ctrl_daemon_start() == 0
                              ? bu_tr("已启动音量同步守护", "usbaudio_daemon started")
                              : bu_tr("启动守护失败", "Start failed"),
                          BU_TOAST_OK, 1500);
        }
        audio_ctrl_poll(&g_eq.snap);
        (void)audio_ctrl_get_dac_detail(&g_eq.snap, &g_eq.dac);
        break;
    case 1: { /* Boot autostart */
        int nxt = !g_eq.snap.boot_autostart;
        if (audio_ctrl_set_boot_autostart(nxt) == 0) {
            g_eq.snap.boot_autostart = nxt;
            cfg->eq_install_on_boot = nxt;
            (void)audio_ctrl_save_settings();
            bu_toast_show(nxt ? bu_tr("已开启开机自启", "Boot autostart ON")
                              : bu_tr("已关闭开机自启", "Boot autostart OFF"),
                          BU_TOAST_OK, 1400);
        } else {
            bu_toast_show(bu_tr("写入开机脚本失败", "Failed updating boot script"), BU_TOAST_ERR, 1500);
        }
        break;
    }
    case 2:
        cycle_eq_target(1);
        break;
    case 3:
        cfg->eq_enabled = !cfg->eq_enabled;
        (void)audio_ctrl_save_settings();
        bu_toast_show(cfg->eq_enabled
                          ? bu_tr("USB DAC 全局 EQ: 开启", "USB DAC EQ: ON")
                          : bu_tr("USB DAC 全局 EQ: 直通", "USB DAC EQ: Bypass"),
                      BU_TOAST_INFO, 1400);
        break;
    case 4:
        cfg->builtin_eq.eq_enabled = !cfg->builtin_eq.eq_enabled;
        (void)audio_ctrl_save_settings();
        bu_toast_show(cfg->builtin_eq.eq_enabled
                          ? bu_tr("内置声卡全局 EQ: 开启", "Built-in EQ: ON")
                          : bu_tr("内置声卡全局 EQ: 直通", "Built-in EQ: Bypass"),
                      BU_TOAST_INFO, 1400);
        break;
    case 5:
        cfg->bt_eq.eq_enabled = !cfg->bt_eq.eq_enabled;
        (void)audio_ctrl_save_settings();
        bu_toast_show(cfg->bt_eq.eq_enabled
                          ? bu_tr("蓝牙音频全局 EQ: 开启", "Bluetooth EQ: ON")
                          : bu_tr("蓝牙音频全局 EQ: 直通", "Bluetooth EQ: Bypass"),
                      BU_TOAST_INFO, 1400);
        break;
    case 6:
        cfg->vol_curve = (cfg->vol_curve + 1) % VOL_CURVE_COUNT;
        (void)audio_ctrl_save_settings();
        bu_toast_show(vol_curve_label(cfg->vol_curve), BU_TOAST_INFO, 1400);
        break;
    case 7:
        if (g_eq.snap.eq_plugin_installed && g_eq.snap.asound_hooked &&
            g_eq.snap.builtin_dmix_eq_hooked && g_eq.snap.bt_eq_hooked) {
            g_eq.confirm_uninstall = 1;
            bu_modal_open(&g_eq.confirm, BU_MODAL_CONFIRM,
                          bu_tr("卸载全局 EQ 插件？", "Uninstall Global EQ Plugin?"),
                          bu_tr("将恢复 /etc/asound.conf 并移除 ALSA EQ 插件，之后仅保留音量同步。",
                                "Restores original /etc/asound.conf and removes ALSA usbeq plugin."),
                          bu_tr("卸载", "Uninstall"), bu_tr("取消", "Cancel"));
        } else {
            if (audio_ctrl_install_eq() == 0) {
                audio_ctrl_poll(&g_eq.snap);
                bu_toast_show(bu_tr("ALSA 全局 EQ 插件安装成功", "ALSA EQ Plugin Installed"), BU_TOAST_OK, 1600);
            } else {
                bu_toast_show(bu_tr("安装 ALSA EQ 插件失败", "Install EQ Plugin Failed"), BU_TOAST_ERR, 1600);
            }
        }
        break;
    case 8: {
        EqProfile prof;
        int tgt = audio_ctrl_get_eq_target();
        audio_ctrl_get_target_profile(tgt, &prof);
        for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
            prof.bands[i].type = EQ_TYPE_PK;
            prof.bands[i].enabled = 1;
            prof.bands[i].freq_hz = USBEQ_DEFAULT_FREQS[i];
            prof.bands[i].gain_db = 0.0f;
            prof.bands[i].q = 1.414f;
        }
        prof.auto_preamp = 1;
        prof.preamp_db = 0.0f;
        snprintf(prof.active_preset_id, sizeof(prof.active_preset_id), "flat");
        audio_ctrl_set_target_profile(tgt, &prof);
        (void)audio_ctrl_save_settings();
        bu_toast_show(bu_tr("当前目标 EQ 已复位平直", "EQ Reset to Flat"), BU_TOAST_OK, 1400);
        break;
    }
    }
}

static void step_ctrl_choice(int idx, int delta) {
    if (idx >= 9) {
        hp_step(idx, delta);
    } else if (idx == 2) {
        cycle_eq_target(delta);
    } else if (idx == 6) {
        UsbAudioSettings *cfg = audio_ctrl_settings();
        cfg->vol_curve = (cfg->vol_curve + delta + VOL_CURVE_COUNT) % VOL_CURVE_COUNT;
        (void)audio_ctrl_save_settings();
        bu_toast_show(vol_curve_label(cfg->vol_curve), BU_TOAST_INFO, 1400);
    } else if (idx >= 1 && idx <= 5) {
        run_ctrl_item(idx);
    }
}

static const char *pg_title(void) {
    return bu_tr("均衡器 EQ", "Equalizer");
}

static int pg_init(void) {
    memset(&g_eq, 0, sizeof(g_eq));
    audio_ctrl_init(NULL);
    audio_ctrl_poll(&g_eq.snap);
    (void)audio_ctrl_get_dac_detail(&g_eq.snap, &g_eq.dac);
    g_eq.inited = 1;
    return 0;
}

static void pg_shutdown(void) {
    if (g_eq.inited) {
        flush_eq_if_dirty(1);
        g_eq.inited = 0;
    }
}

static void pg_on_enter(void) {
    char path[600];
    if (hp_path(path, sizeof(path)) == 0) hp_cfg_load(path, &g_hp);
    (void)audio_ctrl_reload_settings_if_changed();
    if (!g_eq.user_picked_target) {
        (void)audio_ctrl_select_target_from_active_route();
    }
    audio_ctrl_poll(&g_eq.snap);
    (void)audio_ctrl_get_dac_detail(&g_eq.snap, &g_eq.dac);
    if (g_eq.sub_tab == EQ_SUB_PRESETS) refresh_logs(0);
}

static void pg_on_leave(void) {
    flush_eq_if_dirty(1);
    g_eq.save_modal_open = 0;
    g_eq.confirm.open = 0;
    g_eq.confirm_uninstall = 0;
}

static int pg_handle_input(const BpInputEvent *ev, int *out_want_quit) {
    (void)out_want_quit;
    if (!ev) return 0;

    if (g_eq.confirm.open) {
        BuModalResult mr = bu_modal_handle_input(&g_eq.confirm, ev);
        if (mr == BU_MODAL_RES_PRIMARY && g_eq.confirm_uninstall) {
            if (audio_ctrl_uninstall_eq() == 0) {
                bu_toast_show(bu_tr("已卸载全局 EQ 插件", "ALSA EQ Plugin Uninstalled"), BU_TOAST_OK, 1500);
            } else {
                bu_toast_show(bu_tr("卸载 EQ 插件失败", "Uninstall Failed"), BU_TOAST_ERR, 1500);
            }
            audio_ctrl_poll(&g_eq.snap);
        }
        if (mr != BU_MODAL_RES_PENDING) g_eq.confirm_uninstall = 0;
        return 1;
    }

    if (g_eq.save_modal_open) {
        if (ev->kind == BP_EV_DIR_PRESS) {
            if (ev->btn == BP_BTN_UP)   g_eq.save_slot_sel = (g_eq.save_slot_sel + USBEQ_CUSTOM_SLOTS - 1) % USBEQ_CUSTOM_SLOTS;
            if (ev->btn == BP_BTN_DOWN) g_eq.save_slot_sel = (g_eq.save_slot_sel + 1) % USBEQ_CUSTOM_SLOTS;
            return 1;
        }
        if (ev->kind == BP_EV_PRESS) {
            if (ev->btn == BP_BTN_B) {
                g_eq.save_modal_open = 0;
                return 1;
            }
            if (ev->btn == BP_BTN_A) {
                flush_eq_if_dirty(1);
                if (audio_ctrl_save_custom_preset(g_eq.save_slot_sel) == 0) {
                    char msg[64];
                    snprintf(msg, sizeof(msg), "%s %d",
                             bu_tr("已存至自定义槽", "Saved to Custom"), g_eq.save_slot_sel + 1);
                    bu_toast_show(msg, BU_TOAST_OK, 1500);
                } else {
                    bu_toast_show(bu_tr("保存预设失败", "Save Failed"), BU_TOAST_ERR, 1500);
                }
                g_eq.save_modal_open = 0;
                return 1;
            }
        }
        return 1;
    }

    if (ev->kind == BP_EV_PRESS && ev->btn == BP_BTN_SELECT) {
        flush_eq_if_dirty(1);
        g_eq.sub_tab = (g_eq.sub_tab + 1) % EQ_SUB_COUNT;
        if (g_eq.sub_tab == EQ_SUB_DAC) {
            audio_ctrl_poll(&g_eq.snap);
            (void)audio_ctrl_get_dac_detail(&g_eq.snap, &g_eq.dac);
        } else if (g_eq.sub_tab == EQ_SUB_PRESETS) {
            refresh_logs(1);
        }
        return 1;
    }

    if (ev->kind == BP_EV_DIR_PRESS) {
        if (g_eq.sub_tab == EQ_SUB_CURVE) {
            if (ev->btn == BP_BTN_LEFT)  { g_eq.eq_band = (g_eq.eq_band + USBEQ_MAX_BANDS - 1) % USBEQ_MAX_BANDS; return 1; }
            if (ev->btn == BP_BTN_RIGHT) { g_eq.eq_band = (g_eq.eq_band + 1) % USBEQ_MAX_BANDS; return 1; }
            if (ev->btn == BP_BTN_UP)    { adjust_eq_param(+1); return 1; }
            if (ev->btn == BP_BTN_DOWN)  { adjust_eq_param(-1); return 1; }
        } else if (g_eq.sub_tab == EQ_SUB_DAC) {
            if (ev->btn == BP_BTN_UP)    { g_eq.ctrl_sel = (g_eq.ctrl_sel + EQ_CTRL_ROWS - 1) % EQ_CTRL_ROWS; ensure_ctrl_visible(5); return 1; }
            if (ev->btn == BP_BTN_DOWN)  { g_eq.ctrl_sel = (g_eq.ctrl_sel + 1) % EQ_CTRL_ROWS; ensure_ctrl_visible(5); return 1; }
            if (ev->btn == BP_BTN_LEFT)  { step_ctrl_choice(k_ctrl_order[g_eq.ctrl_sel], -1); return 1; }
            if (ev->btn == BP_BTN_RIGHT) { step_ctrl_choice(k_ctrl_order[g_eq.ctrl_sel], +1); return 1; }
        } else if (g_eq.sub_tab == EQ_SUB_PRESETS) {
            int pcount = 0;
            (void)audio_ctrl_presets(&pcount);
            if (pcount > 0) {
                if (ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_RIGHT) {
                    int col = g_eq.preset_sel % 2;
                    int row = g_eq.preset_sel / 2;
                    int cand = row * 2 + (1 - col);
                    if (cand < pcount) g_eq.preset_sel = cand;
                    return 1;
                }
                if (ev->btn == BP_BTN_UP) {
                    g_eq.preset_sel = (g_eq.preset_sel - 2 + pcount) % pcount;
                    if (g_eq.preset_sel >= pcount) g_eq.preset_sel = pcount - 1;
                    return 1;
                }
                if (ev->btn == BP_BTN_DOWN) {
                    g_eq.preset_sel = (g_eq.preset_sel + 2);
                    if (g_eq.preset_sel >= pcount) g_eq.preset_sel %= 2;
                    return 1;
                }
            }
        }
    } else if (ev->kind == BP_EV_PRESS) {
        if (g_eq.sub_tab == EQ_SUB_CURVE) {
            int tgt = audio_ctrl_get_eq_target();
            EqProfile prof;
            audio_ctrl_get_target_profile(tgt, &prof);
            if (ev->btn == BP_BTN_A) {
                prof.eq_enabled = !prof.eq_enabled;
                audio_ctrl_set_target_profile(tgt, &prof);
                (void)audio_ctrl_save_settings();
                char msg[96];
                snprintf(msg, sizeof(msg), "%s EQ %s",
                         audio_ctrl_eq_target_label(tgt),
                         prof.eq_enabled ? bu_tr("已开启", "ON") : bu_tr("直通", "Bypass"));
                bu_toast_show(msg, BU_TOAST_INFO, 1400);
                return 1;
            }
            if (ev->btn == BP_BTN_X) {
                prof.eq_mode = (prof.eq_mode == EQ_MODE_GEQ) ? EQ_MODE_PEQ : EQ_MODE_GEQ;
                if (prof.eq_mode == EQ_MODE_GEQ &&
                    g_eq.eq_param != EQ_PARAM_GAIN && g_eq.eq_param != EQ_PARAM_PREAMP) {
                    g_eq.eq_param = EQ_PARAM_GAIN;
                }
                audio_ctrl_set_target_profile(tgt, &prof);
                (void)audio_ctrl_save_settings();
                bu_toast_show(prof.eq_mode == EQ_MODE_PEQ ? bu_tr("切至 PEQ 参数模式", "PEQ Parametric Mode")
                                                          : bu_tr("切至 GEQ 图示模式", "GEQ Graphic Mode"),
                              BU_TOAST_INFO, 1400);
                return 1;
            }
            if (ev->btn == BP_BTN_Y) {
                cycle_eq_target(1);
                return 1;
            }
            if (ev->btn == BP_BTN_L2 || ev->btn == BP_BTN_R2) {
                int d = (ev->btn == BP_BTN_R2) ? 1 : -1;
                if (prof.eq_mode == EQ_MODE_GEQ) {
                    g_eq.eq_param = (g_eq.eq_param == EQ_PARAM_GAIN) ? EQ_PARAM_PREAMP : EQ_PARAM_GAIN;
                } else {
                    g_eq.eq_param = (g_eq.eq_param + d + EQ_PARAM_COUNT) % EQ_PARAM_COUNT;
                }
                return 1;
            }
            if (ev->btn == BP_BTN_START) {
                if (g_eq.eq_param == EQ_PARAM_PREAMP && !prof.auto_preamp) {
                    prof.auto_preamp = 1;
                    audio_ctrl_set_target_profile(tgt, &prof);
                    (void)audio_ctrl_save_settings();
                    bu_toast_show(bu_tr("已开启自动防削波 Preamp", "Auto Preamp Enabled"), BU_TOAST_OK, 1400);
                } else {
                    g_eq.save_modal_open = 1;
                    g_eq.save_slot_sel = 0;
                }
                return 1;
            }
        } else if (g_eq.sub_tab == EQ_SUB_DAC) {
            if (ev->btn == BP_BTN_A)  { run_ctrl_item(k_ctrl_order[g_eq.ctrl_sel]); return 1; }
            if (ev->btn == BP_BTN_L2) { step_ctrl_choice(k_ctrl_order[g_eq.ctrl_sel], -1); return 1; }
            if (ev->btn == BP_BTN_R2) { step_ctrl_choice(k_ctrl_order[g_eq.ctrl_sel], +1); return 1; }
            if (ev->btn == BP_BTN_X) {
                audio_ctrl_poll(&g_eq.snap);
                (void)audio_ctrl_get_dac_detail(&g_eq.snap, &g_eq.dac);
                bu_toast_show(bu_tr("已刷新设备状态", "DAC Status Refreshed"), BU_TOAST_INFO, 1200);
                return 1;
            }
            if (ev->btn == BP_BTN_Y) { cycle_eq_target(1); return 1; }
        } else if (g_eq.sub_tab == EQ_SUB_PRESETS) {
            int pcount = 0;
            EqPreset *presets = audio_ctrl_presets(&pcount);
            if (ev->btn == BP_BTN_A && pcount > 0) {
                if (audio_ctrl_apply_preset(g_eq.preset_sel) == 0) {
                    char msg[128];
                    snprintf(msg, sizeof(msg), "%s -> %s",
                             presets[g_eq.preset_sel].name,
                             audio_ctrl_eq_target_label(audio_ctrl_get_eq_target()));
                    bu_toast_show(msg, BU_TOAST_OK, 1500);
                }
                return 1;
            }
            if (ev->btn == BP_BTN_L2) { cycle_eq_target(-1); return 1; }
            if (ev->btn == BP_BTN_R2) { cycle_eq_target(+1); return 1; }
            if (ev->btn == BP_BTN_START && g_eq.preset_sel >= USBEQ_BUILTIN_PRESETS) {
                int slot = g_eq.preset_sel - USBEQ_BUILTIN_PRESETS;
                if (audio_ctrl_save_custom_preset(slot) == 0) {
                    bu_toast_show(bu_tr("已覆写自定义槽位", "Custom Slot Updated"), BU_TOAST_OK, 1400);
                }
                return 1;
            }
            if (ev->btn == BP_BTN_Y) {
                if (g_eq.preset_sel >= USBEQ_BUILTIN_PRESETS) {
                    int slot = g_eq.preset_sel - USBEQ_BUILTIN_PRESETS;
                    if (audio_ctrl_reset_custom_preset(slot) == 0) {
                        bu_toast_show(bu_tr("已复位自定义槽位", "Custom Slot Reset"), BU_TOAST_INFO, 1400);
                    }
                } else {
                    audio_ctrl_clear_log();
                    refresh_logs(0);
                    bu_toast_show(bu_tr("已清空日志", "Logs Cleared"), BU_TOAST_OK, 1200);
                }
                return 1;
            }
            if (ev->btn == BP_BTN_X) {
                refresh_logs(1);
                bu_toast_show(bu_tr("已刷新日志", "Log Refreshed"), BU_TOAST_INFO, 1100);
                return 1;
            }
        }
    }
    return 0;
}

static int pg_update(uint32_t now_ms) {
    flush_eq_if_dirty(0);
    if (now_ms >= g_eq.next_poll_ms) {
        g_eq.next_poll_ms = now_ms + 600u;
        int ext_chg = 0;
        if (!g_eq.eq_dirty && audio_ctrl_reload_settings_if_changed()) {
            ext_chg = 1;
        }
        AudioSnapshot prev = g_eq.snap;
        audio_ctrl_poll(&g_eq.snap);
        if (g_eq.sub_tab == EQ_SUB_DAC) {
            (void)audio_ctrl_get_dac_detail(&g_eq.snap, &g_eq.dac);
        }
        if (g_eq.sub_tab == EQ_SUB_PRESETS) refresh_logs(0);
        return ext_chg || (memcmp(&prev, &g_eq.snap, sizeof(prev)) != 0);
    }
    return 0;
}

static void draw_scrollbar(int x, int y, int h, int offset, int vis, int total) {
    if (total <= vis || h < 24) return;
    const BuTheme *th = bu_theme_get_active();
    bu_fill_round_rect(x, y, 6, h, 3, th->colors[BU_COL_CARD]);
    int th_h = (h * vis) / total;
    if (th_h < 20) th_h = 20;
    int max_off = total - vis;
    int th_y = y + ((h - th_h) * offset) / (max_off > 0 ? max_off : 1);
    bu_fill_round_rect(x, th_y, 6, th_h, 3, th->colors[BU_COL_ACCENT]);
}

static void render_subtabs(const BuTheme *th) {
    const char *names[EQ_SUB_COUNT] = {
        bu_tr("10段频响 EQ", "10-Band EQ"),
        bu_tr("设备与控制", "Devices & Ctrl"),
        bu_tr("预设与日志", "Presets & Logs")
    };
    int tw = 216;
    int gap = 12;
    for (int i = 0; i < EQ_SUB_COUNT; i++) {
        int x = SU_CONTENT_X + i * (tw + gap);
        int act = (i == g_eq.sub_tab);
        bu_fill_round_rect(x, SU_CONTENT_Y, tw, 38, 10,
                           act ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        bu_draw_round_outline(x, SU_CONTENT_Y, tw, 38, 10, act ? 2 : 1,
                              act ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_CARD_BORDER]);
        bu_draw_text_vcenter(BU_FONT_XS, names[i], x + 10, SU_CONTENT_Y, 38, tw - 20,
                             BU_ALIGN_CENTER,
                             act ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
    }
    bu_draw_text_vcenter(BU_FONT_XS, bu_tr("SELECT 切子页", "SELECT Subtab"),
                         SU_CONTENT_X + SU_CONTENT_W - 220, SU_CONTENT_Y, 38, 220,
                         BU_ALIGN_RIGHT, th->colors[BU_COL_TEXT_MUTED]);
}

static void draw_eq_graph(const BuTheme *th, int gx, int gy, int gw, int gh, const UsbEqShm *shm) {
    bu_fill_round_rect(gx, gy, gw, gh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(gx, gy, gw, gh, th->layout.card_radius, 1, th->colors[BU_COL_CARD_BORDER]);

    SDL_Renderer *ren = bu_gfx_renderer();
    if (!ren) return;

    int pad_l = 48, pad_r = 18, pad_t = 14, pad_b = 26;
    int px = gx + pad_l, py = gy + pad_t;
    int pw = gw - pad_l - pad_r, ph = gh - pad_t - pad_b;
    double mid_y = py + ph * 0.5;

    static const int db_ticks[5] = { 12, 6, 0, -6, -12 };
    BuColor grid_col = th->colors[BU_COL_CARD_BORDER];
    BuColor zero_col = th->colors[BU_COL_TEXT_MUTED];
    for (int i = 0; i < 5; i++) {
        int yy = py + (int)((12.0 - (double)db_ticks[i]) / 24.0 * ph);
        BuColor gc = (db_ticks[i] == 0) ? zero_col : grid_col;
        SDL_SetRenderDrawColor(ren, gc.r, gc.g, gc.b, 180);
        SDL_RenderDrawLine(ren, px, yy, px + pw, yy);
        char lbl[12];
        snprintf(lbl, sizeof(lbl), "%+d", db_ticks[i]);
        bu_draw_text(BU_FONT_XS, db_ticks[i] == 0 ? "0dB" : lbl, px - 46, yy - 12, 42,
                     BU_ALIGN_RIGHT, th->colors[BU_COL_TEXT_MUTED]);
    }

    double log_min = log10(20.0);
    double log_max = log10(20000.0);
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        double f = USBEQ_DEFAULT_FREQS[i];
        int xx = px + (int)((log10(f) - log_min) / (log_max - log_min) * pw);
        SDL_SetRenderDrawColor(ren, grid_col.r, grid_col.g, grid_col.b, 140);
        SDL_RenderDrawLine(ren, xx, py, xx, py + ph);
        char fl[12];
        fmt_freq_short((float)f, fl, sizeof(fl));
        bu_draw_text(BU_FONT_XS, fl, xx - 22, py + ph + 2, 44, BU_ALIGN_CENTER,
                     th->colors[BU_COL_TEXT_MUTED]);
    }

    const int samples = 160;
    int prev_x = 0, prev_y = 0;
    BuColor line_col = shm->enabled ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_TEXT_MUTED];
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    for (int s = 0; s <= samples; s++) {
        double frac = (double)s / (double)samples;
        double f = pow(10.0, log_min + frac * (log_max - log_min));
        double db = eq_eval_response_db(shm, f, 48000.0);
        if (db > 12.0) db = 12.0;
        if (db < -12.0) db = -12.0;
        int cx = px + (int)(frac * pw);
        int cy = py + (int)((12.0 - db) / 24.0 * ph);

        SDL_SetRenderDrawColor(ren, line_col.r, line_col.g, line_col.b, 42);
        SDL_RenderDrawLine(ren, cx, (int)mid_y, cx, cy);

        if (s > 0) {
            SDL_SetRenderDrawColor(ren, line_col.r, line_col.g, line_col.b, 255);
            SDL_RenderDrawLine(ren, prev_x, prev_y, cx, cy);
            SDL_RenderDrawLine(ren, prev_x, prev_y + 1, cx, cy + 1);
        }
        prev_x = cx;
        prev_y = cy;
    }
    /* brick_ui draws everything with BLEND; leaving NONE here made every later scrim opaque */
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    const UsbEqBand *selb = &shm->bands[g_eq.eq_band];
    double bf = selb->freq_hz;
    if (bf < 20.0) bf = 20.0;
    if (bf > 20000.0) bf = 20000.0;
    double bfrac = (log10(bf) - log_min) / (log_max - log_min);
    double bdb = selb->gain_db;
    if (bdb > 12.0) bdb = 12.0;
    if (bdb < -12.0) bdb = -12.0;
    int bx = px + (int)(bfrac * pw);
    int by = py + (int)((12.0 - bdb) / 24.0 * ph);
    bu_fill_round_rect(bx - 6, by - 6, 12, 12, 6, th->colors[BU_COL_ACCENT_2]);
    bu_draw_round_outline(bx - 6, by - 6, 12, 12, 6, 2, th->colors[BU_COL_TEXT]);
}

static void render_curve_sub(const BuTheme *th) {
    int tgt = audio_ctrl_get_eq_target();
    EqProfile prof;
    audio_ctrl_get_target_profile(tgt, &prof);
    UsbEqShm shm;
    eq_profile_to_shm(&prof, &shm);
    float eff_preamp = eq_compute_effective_preamp_db(&shm);

    int active_tgt = EQ_TARGET_BUILTIN;
    BiAudioRouteState rst;
    memset(&rst, 0, sizeof(rst));
    if (bi_audio_route_read(&rst, NULL) == 0) {
        if (rst.effective == BI_ROUTE_BT) active_tgt = EQ_TARGET_BLUETOOTH;
        else if (rst.effective == BI_ROUTE_USB) active_tgt = EQ_TARGET_USB;
    }
    int is_live_tgt = (tgt == active_tgt);

    /* Top strip */
    int sy = SU_CONTENT_Y + 46;
    bu_fill_round_rect(SU_CONTENT_X, sy, SU_CONTENT_W, 42, 10, th->colors[BU_COL_BG_ALT]);
    int x = SU_CONTENT_X + 10;
    BuColor tcol = (tgt == EQ_TARGET_BUILTIN)
        ? th->colors[BU_COL_OK]
        : ((tgt == EQ_TARGET_BLUETOOTH) ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_ACCENT_2]);
    char tlbl[48];
    snprintf(tlbl, sizeof(tlbl), "%s%s",
             audio_ctrl_eq_target_label(tgt), is_live_tgt ? " \xE2\x97\x8F" : "");
    bu_draw_pill(x, sy + 6, 138, 30, th->colors[BU_COL_PILL_BG], tcol, BU_FONT_XS,
                 tlbl, tcol);
    x += 146;
    bu_draw_pill(x, sy + 6, 74, 30, th->colors[BU_COL_PILL_BG], th->colors[BU_COL_ACCENT_2],
                 BU_FONT_XS, prof.eq_mode == EQ_MODE_PEQ ? "PEQ" : "GEQ", th->colors[BU_COL_ACCENT_2]);
    x += 82;
    BuColor ecol = prof.eq_enabled ? th->colors[BU_COL_OK] : th->colors[BU_COL_WARN];
    bu_draw_pill(x, sy + 6, 86, 30, th->colors[BU_COL_PILL_BG], ecol, BU_FONT_XS,
                 prof.eq_enabled ? bu_tr("开启", "ON") : bu_tr("直通", "OFF"), ecol);
    x += 96;
    char info[160];
    snprintf(info, sizeof(info), "%s: %s  |  Preamp %+.1f dB (%s)",
             bu_tr("预设", "Preset"), audio_ctrl_active_preset_name(),
             eff_preamp, prof.auto_preamp ? bu_tr("自动", "Auto") : bu_tr("手动", "Man"));
    bu_draw_text_vcenter(BU_FONT_XS, info, x, sy + 6, 30, SU_CONTENT_X + SU_CONTENT_W - x - 12,
                         BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    /* Graph */
    int gy = sy + 50;
    int gh = 172;
    draw_eq_graph(th, SU_CONTENT_X, gy, SU_CONTENT_W, gh, &shm);

    /* 10-band sliders */
    int by = gy + gh + 10;
    int bh = 212;
    int gap = 6;
    int col_w = (SU_CONTENT_W - gap * (USBEQ_MAX_BANDS - 1)) / USBEQ_MAX_BANDS;
    for (int i = 0; i < USBEQ_MAX_BANDS; i++) {
        const UsbEqBand *b = &prof.bands[i];
        int cx = SU_CONTENT_X + i * (col_w + gap);
        int is_sel = (i == g_eq.eq_band);

        bu_fill_round_rect(cx, by, col_w, bh, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) bu_draw_round_outline(cx, by, col_w, bh, 10, 2, th->colors[BU_COL_FOCUS_RING]);

        char gtxt[16];
        snprintf(gtxt, sizeof(gtxt), "%+.1f", b->gain_db);
        BuColor gc = (is_sel && g_eq.eq_param == EQ_PARAM_GAIN)
            ? th->colors[BU_COL_ACCENT]
            : (fabsf(b->gain_db) > 0.05f ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_MUTED]);
        bu_draw_text(BU_FONT_XS, gtxt, cx + 2, by + 6, col_w - 4, BU_ALIGN_CENTER, gc);

        int tr_x = cx + col_w / 2 - 6;
        int tr_y = by + 34;
        int tr_w = 12;
        int tr_h = 122;
        int zero_y = tr_y + tr_h / 2;
        bu_fill_round_rect(tr_x, tr_y, tr_w, tr_h, 6, th->colors[BU_COL_PROG_TRACK]);

        float cl = b->gain_db;
        if (cl > 12.0f) cl = 12.0f;
        if (cl < -12.0f) cl = -12.0f;
        int knob_y = tr_y + (int)((12.0f - cl) / 24.0f * tr_h);
        BuColor fcol = prof.eq_enabled
            ? (b->gain_db >= 0.0f ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_ACCENT_2])
            : th->colors[BU_COL_TEXT_MUTED];
        if (knob_y < zero_y) {
            bu_fill_round_rect(tr_x + 2, knob_y, tr_w - 4, zero_y - knob_y, 3, fcol);
        } else if (knob_y > zero_y) {
            bu_fill_round_rect(tr_x + 2, zero_y, tr_w - 4, knob_y - zero_y, 3, fcol);
        }
        bu_fill_rect(tr_x - 3, zero_y - 1, tr_w + 6, 2, th->colors[BU_COL_TEXT_MUTED]);
        bu_fill_round_rect(cx + col_w / 2 - 11, knob_y - 5, 22, 10, 5,
                           is_sel ? th->colors[BU_COL_TEXT] : fcol);

        char fl[16];
        fmt_freq_short(b->freq_hz, fl, sizeof(fl));
        bu_draw_text(BU_FONT_XS, fl, cx + 2, by + 162, col_w - 4, BU_ALIGN_CENTER,
                     (is_sel && g_eq.eq_param == EQ_PARAM_FREQ)
                         ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_TEXT]);

        if (prof.eq_mode == EQ_MODE_PEQ) {
            char ql[20];
            snprintf(ql, sizeof(ql), "%s %.1f", eq_type_short_name(b->type), b->q);
            bu_draw_text(BU_FONT_XS, ql, cx + 2, by + 186, col_w - 4, BU_ALIGN_CENTER,
                         th->colors[BU_COL_ACCENT_2]);
        } else {
            bu_draw_text(BU_FONT_XS, "Hz", cx + 2, by + 186, col_w - 4, BU_ALIGN_CENTER,
                         th->colors[BU_COL_TEXT_MUTED]);
        }
    }

    /* Parameter bar */
    int py = by + bh + 10;
    int ph = SU_CONTENT_H - (py - SU_CONTENT_Y);
    if (ph < 44) ph = 44;
    bu_fill_round_rect(SU_CONTENT_X, py, SU_CONTENT_W, ph, 10, th->colors[BU_COL_BG_ALT]);
    const UsbEqBand *sb = &prof.bands[g_eq.eq_band];
    char pitems[EQ_PARAM_COUNT][40];
    snprintf(pitems[0], 40, "%s %+.1fdB", bu_tr("增益", "Gain"), sb->gain_db);
    snprintf(pitems[1], 40, "%s %.0fHz",  bu_tr("频率", "Freq"), sb->freq_hz);
    snprintf(pitems[2], 40, "Q %.1f", sb->q);
    snprintf(pitems[3], 40, "%s %s",      bu_tr("类型", "Type"), eq_type_short_name(sb->type));
    snprintf(pitems[4], 40, "Preamp %+.1f", eff_preamp);

    int max_p = (prof.eq_mode == EQ_MODE_PEQ) ? EQ_PARAM_COUNT : 2;
    int p_idx[5] = { EQ_PARAM_GAIN, EQ_PARAM_PREAMP, EQ_PARAM_FREQ, EQ_PARAM_Q, EQ_PARAM_TYPE };
    if (prof.eq_mode == EQ_MODE_PEQ) {
        for (int k = 0; k < 5; k++) p_idx[k] = k;
    }
    int px = SU_CONTENT_X + 10;
    for (int k = 0; k < max_p; k++) {
        int pidx = p_idx[k];
        int act = (g_eq.eq_param == pidx);
        int bw = bu_text_width(BU_FONT_XS, pitems[pidx]) + 22;
        int pby = py + (ph - 34) / 2;
        bu_fill_round_rect(px, pby, bw, 34, 8, act ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (act) bu_draw_round_outline(px, pby, bw, 34, 8, 2, th->colors[BU_COL_FOCUS_RING]);
        bu_draw_text_vcenter(BU_FONT_XS, pitems[pidx], px + 4, pby, 34, bw - 8, BU_ALIGN_CENTER,
                             act ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        px += bw + 8;
    }
    bu_draw_text_vcenter(BU_FONT_XS, bu_tr("L2/R2 参数  Y 切设备", "L2/R2 Param  Y Target"),
                         SU_CONTENT_X + SU_CONTENT_W - 250, py, ph, 238, BU_ALIGN_RIGHT,
                         th->colors[BU_COL_TEXT_MUTED]);
}

static void render_dac_sub(const BuTheme *th) {
    const UsbAudioSettings *cfg = audio_ctrl_settings();
    int hy = SU_CONTENT_Y + 48;
    int hh = 136;
    bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1,
                          g_eq.snap.connected ? th->colors[BU_COL_OK] : th->colors[BU_COL_CARD_BORDER]);

    const char *st_lbl = g_eq.snap.connected ? bu_tr("USB DAC 已连", "USB DAC On")
                        : (g_eq.snap.hp_plugged ? bu_tr("3.5mm 耳机", "3.5mm Jack") : bu_tr("内置扬声器", "Speaker"));
    BuColor st_col = g_eq.snap.connected ? th->colors[BU_COL_OK]
                   : (g_eq.snap.hp_plugged ? th->colors[BU_COL_ACCENT_2] : th->colors[BU_COL_TEXT_SUB]);
    bu_draw_pill(SU_CONTENT_X + 16, hy + 12, 156, 30, th->colors[BU_COL_PILL_BG], st_col,
                 BU_FONT_XS, st_lbl, st_col);

    char h1[220];
    if (g_eq.snap.connected) {
        snprintf(h1, sizeof(h1), "card %d: %s  |  %d/20 (%.1f dB)",
                 g_eq.snap.card_index,
                 g_eq.snap.card_name[0] ? g_eq.snap.card_name : "USB Audio",
                 g_eq.snap.sys_vol, g_eq.snap.db_cur);
    } else {
        snprintf(h1, sizeof(h1), "audiocodec (card %d)  |  %s %d/20",
                 g_eq.snap.builtin_card_index >= 0 ? g_eq.snap.builtin_card_index : 0,
                 bu_tr("系统音量", "Vol"), g_eq.snap.sys_vol);
    }
    bu_draw_text_vcenter(BU_FONT_S, h1, SU_CONTENT_X + 182, hy + 12, 30, SU_CONTENT_W - 200,
                         BU_ALIGN_LEFT, th->colors[BU_COL_TEXT]);

    char h2[240], h3[240];
    if (g_eq.dac.valid && g_eq.dac.hw_active) {
        char sr[24];
        fmt_rate_khz(g_eq.dac.hw_rate, sr, sizeof(sr));
        snprintf(h2, sizeof(h2), "%s: %s · %s · %dch  |  Altsets: %d",
                 bu_tr("硬件输出", "HW Active"), g_eq.dac.hw_format, sr,
                 g_eq.dac.hw_channels, g_eq.dac.num_altsets);
    } else if (g_eq.dac.valid) {
        snprintf(h2, sizeof(h2), "USB %s  |  Altsets: %d  |  HID: %s",
                 g_eq.dac.usbid[0] ? g_eq.dac.usbid : "--",
                 g_eq.dac.num_altsets,
                 g_eq.snap.hid_connected ? bu_tr("已连接", "Yes") : bu_tr("无", "No"));
    } else {
        snprintf(h2, sizeof(h2), "USB:%s(%s)  |  %s:%s(%s)  |  %s:%s(%s)",
                 cfg->eq_enabled ? "ON" : "OFF", audio_ctrl_preset_name_for_target(EQ_TARGET_USB),
                 bu_tr("内置", "Bi"), cfg->builtin_eq.eq_enabled ? "ON" : "OFF",
                 audio_ctrl_preset_name_for_target(EQ_TARGET_BUILTIN),
                 bu_tr("蓝牙", "BT"), cfg->bt_eq.eq_enabled ? "ON" : "OFF",
                 audio_ctrl_preset_name_for_target(EQ_TARGET_BLUETOOTH));
    }
    bu_draw_text(BU_FONT_XS, h2, SU_CONTENT_X + 16, hy + 54, SU_CONTENT_W - 32,
                 BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    int all_hooked = (g_eq.snap.eq_plugin_installed && g_eq.snap.asound_hooked &&
                      g_eq.snap.builtin_dmix_eq_hooked && g_eq.snap.bt_eq_hooked);
    snprintf(h3, sizeof(h3), "usbaudio_daemon: %s (PID %d)  |  ALSA Hook: %s  |  %s: %s",
             g_eq.snap.daemon_running ? bu_tr("运行中", "Running") : bu_tr("未运行", "Stopped"),
             g_eq.snap.daemon_pid,
             all_hooked ? bu_tr("三链已挂载", "Tri-Hooked") : bu_tr("未完整挂载", "Incomplete"),
             bu_tr("编辑对象", "Target"),
             audio_ctrl_eq_target_label(audio_ctrl_get_eq_target()));
    bu_draw_text(BU_FONT_XS, h3, SU_CONTENT_X + 16, hy + 90, SU_CONTENT_W - 32,
                 BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_MUTED]);

    char atten_txt[24], bal_txt[32];
    hp_text(9, atten_txt, sizeof(atten_txt));
    hp_text(10, bal_txt, sizeof(bal_txt));
    const char *labels[EQ_CTRL_ROWS] = {
        g_eq.snap.daemon_running ? bu_tr("停止音量同步守护", "Stop usbaudio_daemon")
                                 : bu_tr("启动音量同步守护", "Start usbaudio_daemon"),
        bu_tr("开机自启与挂载 EQ", "Start on Boot"),
        bu_tr("切换 EQ 编辑对象", "Switch EQ Target"),
        bu_tr("USB DAC 全局 EQ 开关", "USB DAC Global EQ"),
        bu_tr("内置声卡全局 EQ 开关", "Built-in Global EQ"),
        bu_tr("蓝牙音频全局 EQ 开关", "Bluetooth Global EQ"),
        bu_tr("USB 音量映射曲线", "USB Volume Curve"),
        all_hooked ? bu_tr("卸载 ALSA 全局 EQ 插件", "Uninstall ALSA EQ Plugin")
                   : bu_tr("安装 / 更新 ALSA EQ 插件", "Install / Update ALSA EQ Plugin"),
        bu_tr("复位当前目标 EQ 为平直", "Reset Current EQ to Flat"),
        bu_tr("耳机衰减 (高灵敏耳机)", "Headphone Attenuation"),
        bu_tr("左右平衡 (按 A 居中)", "L/R Balance (A: centre)")
    };
    const char *vals[EQ_CTRL_ROWS] = {
        g_eq.snap.daemon_running ? bu_tr("运行中", "Running") : bu_tr("已停止", "Stopped"),
        g_eq.snap.boot_autostart ? bu_tr("开", "ON") : bu_tr("关", "OFF"),
        audio_ctrl_eq_target_label(audio_ctrl_get_eq_target()),
        cfg->eq_enabled ? bu_tr("开启", "ON") : bu_tr("直通", "Bypass"),
        cfg->builtin_eq.eq_enabled ? bu_tr("开启", "ON") : bu_tr("直通", "Bypass"),
        cfg->bt_eq.eq_enabled ? bu_tr("开启", "ON") : bu_tr("直通", "Bypass"),
        vol_curve_label(cfg->vol_curve),
        all_hooked ? bu_tr("已挂载", "Hooked") : bu_tr("待更新", "Needs Hook"),
        bu_tr("按 A 复位", "Press A"),
        atten_txt,
        bal_txt
    };
    static const int IS_CHOICE[EQ_CTRL_ROWS] = { 0, 1, 1, 1, 1, 1, 1, 0, 0, 1, 1 };

    int ly = hy + hh + 12;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1,
                          th->colors[BU_COL_CARD_BORDER]);

    const int vis = 5;
    int row_h = (lh - 24 - (vis - 1) * 8) / vis;
    if (row_h > 62) row_h = 62;
    for (int k = 0; k < vis; k++) {
        int pos = g_eq.ctrl_scroll + k;
        if (pos >= EQ_CTRL_ROWS) break;
        int i = k_ctrl_order[pos];
        int ry = ly + 12 + k * (row_h + 8);
        int rx = SU_CONTENT_X + 14;
        int rw = SU_CONTENT_W - 40;
        int is_sel = (pos == g_eq.ctrl_sel);

        bu_fill_round_rect(rx, ry, rw, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) bu_draw_round_outline(rx, ry, rw, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
        bu_draw_text_vcenter(BU_FONT_M, labels[i], rx + 16, ry, row_h, rw - 260, BU_ALIGN_LEFT,
                             is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
        if (IS_CHOICE[i]) {
            char disp[80];
            snprintf(disp, sizeof(disp), "< %s >", vals[i]);
            bu_draw_text_vcenter(BU_FONT_S, disp, rx + rw - 240, ry, row_h, 226, BU_ALIGN_RIGHT,
                                 th->colors[BU_COL_ACCENT]);
        } else {
            bu_draw_text_vcenter(BU_FONT_S, vals[i], rx + rw - 220, ry, row_h, 206, BU_ALIGN_RIGHT,
                                 th->colors[BU_COL_ACCENT]);
        }
    }
    draw_scrollbar(SU_CONTENT_X + SU_CONTENT_W - 18, ly + 12, lh - 24, g_eq.ctrl_scroll, vis, EQ_CTRL_ROWS);
}

static void render_presets_sub(const BuTheme *th) {
    int pcount = 0;
    EqPreset *presets = audio_ctrl_presets(&pcount);
    int tgt = audio_ctrl_get_eq_target();
    EqProfile prof;
    audio_ctrl_get_target_profile(tgt, &prof);

    int gy = SU_CONTENT_Y + 46;
    int col_w = (SU_CONTENT_W - 12) / 2;
    int row_h = 46;
    for (int i = 0; i < pcount; i++) {
        int col = i % 2;
        int row = i / 2;
        int x = SU_CONTENT_X + col * (col_w + 12);
        int y = gy + row * (row_h + 6);
        int is_sel = (i == g_eq.preset_sel);
        int active = (strcmp(presets[i].id, prof.active_preset_id) == 0);

        bu_fill_round_rect(x, y, col_w, row_h, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) bu_draw_round_outline(x, y, col_w, row_h, 10, 2, th->colors[BU_COL_FOCUS_RING]);

        bu_draw_text_vcenter(BU_FONT_S, presets[i].name, x + 16, y, row_h, col_w - 130,
                             BU_ALIGN_LEFT,
                             is_sel ? th->colors[BU_COL_TEXT]
                                    : (active ? th->colors[BU_COL_ACCENT] : th->colors[BU_COL_TEXT_SUB]));
        if (active) {
            bu_draw_pill(x + col_w - 94, y + 9, 80, 28, th->colors[BU_COL_PILL_BG],
                         th->colors[BU_COL_OK], BU_FONT_XS, bu_tr("当前", "Active"), th->colors[BU_COL_OK]);
        } else if (presets[i].is_custom) {
            bu_draw_pill(x + col_w - 94, y + 9, 80, 28, th->colors[BU_COL_PILL_BG],
                         th->colors[BU_COL_ACCENT_2], BU_FONT_XS, bu_tr("自定", "Custom"),
                         th->colors[BU_COL_ACCENT_2]);
        }
    }

    int ly = gy + 6 * (row_h + 6) + 8;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1,
                          th->colors[BU_COL_CARD_BORDER]);

    char hdr[128];
    snprintf(hdr, sizeof(hdr), "%s  |  %s: %s (L2/R2)",
             bu_tr("日志 (/tmp/usbaudio_daemon.log)", "Log (/tmp/usbaudio_daemon.log)"),
             bu_tr("目标", "Target"), audio_ctrl_eq_target_label(tgt));
    bu_draw_text(BU_FONT_XS, hdr, SU_CONTENT_X + 14, ly + 8, SU_CONTENT_W - 28, BU_ALIGN_LEFT,
                 th->colors[BU_COL_ACCENT]);

    if (g_eq.log_count <= 0) {
        bu_draw_text_vcenter(BU_FONT_XS, bu_tr("暂无日志", "No Log Entries"),
                             SU_CONTENT_X, ly + 28, lh - 32, SU_CONTENT_W, BU_ALIGN_CENTER,
                             th->colors[BU_COL_TEXT_MUTED]);
    } else {
        for (int r = 0; r < EQ_LOG_VIS; r++) {
            int i = g_eq.log_scroll + r;
            if (i >= g_eq.log_count) break;
            bu_draw_text(BU_FONT_XS, g_eq.log_lines[i], SU_CONTENT_X + 14, ly + 34 + r * 24,
                         SU_CONTENT_W - 28, BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);
        }
    }
}

static void render_save_modal(const BuTheme *th) {
    bu_draw_modal_backdrop(1.0f);
    int mw = 520, mh = 360;
    int mx = (BU_SCREEN_W - mw) / 2, my = (BU_SCREEN_H - mh) / 2;
    bu_fill_round_rect(mx, my, mw, mh, 16, th->colors[BU_COL_MODAL_BG]);
    bu_draw_round_outline(mx, my, mw, mh, 16, 2, th->colors[BU_COL_FOCUS_RING]);

    bu_draw_text(BU_FONT_L, bu_tr("保存当前 EQ 到自定义槽", "Save EQ to Custom Slot"),
                 mx + 20, my + 18, mw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT]);

    int pcount = 0;
    EqPreset *presets = audio_ctrl_presets(&pcount);
    for (int i = 0; i < USBEQ_CUSTOM_SLOTS; i++) {
        int idx = USBEQ_BUILTIN_PRESETS + i;
        int iy = my + 78 + i * 56;
        int is_sel = (i == g_eq.save_slot_sel);
        bu_fill_round_rect(mx + 28, iy, mw - 56, 46, 10,
                           is_sel ? th->colors[BU_COL_CARD_SEL] : th->colors[BU_COL_CARD]);
        if (is_sel) bu_draw_round_outline(mx + 28, iy, mw - 56, 46, 10, 2, th->colors[BU_COL_FOCUS_RING]);
        const char *nm = (idx < pcount) ? presets[idx].name : bu_tr("自定义槽", "Custom Slot");
        bu_draw_text_vcenter(BU_FONT_M, nm, mx + 36, iy, 46, mw - 72, BU_ALIGN_CENTER,
                             is_sel ? th->colors[BU_COL_TEXT] : th->colors[BU_COL_TEXT_SUB]);
    }
    bu_draw_text(BU_FONT_XS, bu_tr("上/下 选择槽位  A 保存  B 取消", "Up/Dn Pick  A Save  B Cancel"),
                 mx + 20, my + mh - 38, mw - 40, BU_ALIGN_CENTER, th->colors[BU_COL_TEXT_MUTED]);
}

static void pg_render(uint32_t now_ms) {
    const BuTheme *th = bu_theme_get_active();
    render_subtabs(th);
    if (g_eq.sub_tab == EQ_SUB_CURVE) render_curve_sub(th);
    else if (g_eq.sub_tab == EQ_SUB_DAC) render_dac_sub(th);
    else render_presets_sub(th);

    if (g_eq.confirm.open) bu_modal_render(&g_eq.confirm, now_ms);
    if (g_eq.save_modal_open) render_save_modal(th);
}

static int pg_get_hints(BuHintItem *out, int max_n) {
    if (!out || max_n < 4) return 0;
    out[0].key_label = "L1/R1";
    out[0].action_label = bu_tr("切换模块", "Page");
    out[1].key_label = "SELECT";
    out[1].action_label = bu_tr("子视图", "Subtab");
    if (g_eq.sub_tab == EQ_SUB_CURVE) {
        out[2].key_label = "◀▶/▲▼";
        out[2].action_label = bu_tr("选频段/增益", "Band/Gain");
        out[3].key_label = "A/X/START";
        out[3].action_label = bu_tr("开关/模式/保存", "On/Mode/Save");
    } else if (g_eq.sub_tab == EQ_SUB_DAC) {
        out[2].key_label = "L2/R2 · A";
        out[2].action_label = bu_tr("快切/执行", "Quick/Apply");
        out[3].key_label = "B";
        out[3].action_label = bu_tr("返回桌面", "Desktop");
    } else {
        out[2].key_label = "L2/R2 · A";
        out[2].action_label = bu_tr("切目标/应用", "Target/Apply");
        out[3].key_label = "B";
        out[3].action_label = bu_tr("返回桌面", "Desktop");
    }
    return 4;
}

static const SuPage k_equalizer_page = {
    .id = SU_PAGE_EQUALIZER,
    .title = pg_title,
    .init = pg_init,
    .shutdown = pg_shutdown,
    .on_enter = pg_on_enter,
    .on_leave = pg_on_leave,
    .handle_input = pg_handle_input,
    .update = pg_update,
    .render = pg_render,
    .get_hints = pg_get_hints
};

const SuPage *su_page_equalizer(void) {
    return &k_equalizer_page;
}
