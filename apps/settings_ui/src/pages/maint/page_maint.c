/* Advanced & maintenance: boot speed-ups (formerly the BrickBootBoost app) and recovery. */
#define _POSIX_C_SOURCE 200809L

#include "page.h"
#include "power_ctrl.h"
#include "bootboost_ctl.h"
#include "storage.h"
#include "diag.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

enum { MT_SUB_BOOT = 0, MT_SUB_STORE };
enum { MODAL_NONE = 0, MODAL_APPLY_REC, MODAL_RESTORE_ALL, MODAL_REBOOT, MODAL_STOCK,
       MODAL_CLEAN, MODAL_DIAG, MODAL_INFO };
enum { ROW_CLEAN = ST_COUNT, ROW_DIAG, ROW_STOCK, STORE_ROWS };   /* after the categories */

#define BOOT_ROWS  (BB_ITEM_COUNT + 2) /* items, boost all, restore all */
#define MT_VIS     6
#define SD_ROOT    "/mnt/SDCARD"

static struct {
    int      sub;
    int      sel[2];
    int      scroll[2];
    BbStatus bb;
    int      bb_ok;
    BuModal  modal;
    int      modal_act;
    StUsage  use[ST_COUNT];
    int      tick[ST_COUNT];
} g_mt;

static void refresh_boot(void) { g_mt.bb_ok = (bb_read_status(&g_mt.bb) == 0); }

static void refresh_store(void) { st_scan(SD_ROOT, time(NULL), g_mt.use); }

static const char *cat_name(int c) {
    switch (c) {
    case ST_SONATA_COVERS:    return bu_tr("Sonata 缩略图与封面", "Sonata thumbnails");
    case ST_KIKOERU_COVERS:   return bu_tr("Kikoeru 封面缓存", "Kikoeru covers");
    case ST_JELLYFIN_POSTERS: return bu_tr("Jellyfin 海报缓存", "Jellyfin posters");
    case ST_DOWNLOAD_TEMP:    return bu_tr("下载临时文件", "Download temp files");
    case ST_LOGS:             return bu_tr("系统日志", "Logs");
    default:                  return bu_tr("更新留下的旧备份", "Old update backups");
    }
}

static void fmt_size(uint64_t bytes, char *out, size_t n) {
    if (bytes >= 1024u * 1024u) snprintf(out, n, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else snprintf(out, n, "%u KB", (unsigned)((bytes + 1023u) / 1024u));
}

/* Number of ticked categories that have something in them, and their total size. */
static int ticked(uint64_t *bytes) {
    int n = 0;
    *bytes = 0;
    for (int c = 0; c < ST_COUNT; c++)
        if (g_mt.tick[c] && g_mt.use[c].files > 0) { n++; *bytes += g_mt.use[c].bytes; }
    return n;
}

static int row_count(void) { return g_mt.sub == MT_SUB_BOOT ? BOOT_ROWS : STORE_ROWS; }

static void ask(int act, const char *title, const char *body, const char *yes) {
    g_mt.modal_act = act;
    bu_modal_open(&g_mt.modal, BU_MODAL_CONFIRM, title, body, yes, bu_tr("取消", "Cancel"));
}

static void toggle_item(int idx) {
    const BbItemMeta *m = bb_item_meta(idx);
    if (!m || !g_mt.bb_ok) {
        bu_toast_show(bu_tr("读不到开机加速状态", "Boot speed status unavailable"), BU_TOAST_ERR, 1500);
        return;
    }
    int on = !g_mt.bb.active[idx];
    if (bb_set_item(m->key, on) == 0) {
        bu_toast_show(on ? bu_tr("已开启，重启后生效", "On. Takes effect after reboot")
                         : bu_tr("已复原，重启后生效", "Restored. Takes effect after reboot"),
                      BU_TOAST_OK, 1500);
    } else {
        bu_toast_show(bu_tr("修改失败（备份或校验未通过）", "Change failed (backup check)"), BU_TOAST_ERR, 1800);
    }
    refresh_boot();
}

static void activate(int sel) {
    if (g_mt.sub == MT_SUB_BOOT) {
        if (sel < BB_ITEM_COUNT) {
            toggle_item(sel);
        } else if (sel == BB_ITEM_COUNT) {
            ask(MODAL_APPLY_REC, bu_tr("开启全部推荐加速？", "Apply all recommended?"),
                bu_tr("会先备份原厂文件，重启后生效。", "Stock files are backed up first. Reboot to apply."),
                bu_tr("开启", "Apply"));
        } else {
            ask(MODAL_RESTORE_ALL, bu_tr("全部复原原厂启动？", "Restore stock boot?"),
                bu_tr("按备份还原所有改过的文件。", "Restores every changed file from backup."),
                bu_tr("复原", "Restore"));
        }
    } else if (sel < ST_COUNT) {
        g_mt.tick[sel] = !g_mt.tick[sel];
    } else if (sel == ROW_CLEAN) {
        uint64_t bytes;
        int n = ticked(&bytes);
        if (n == 0) {
            bu_toast_show(bu_tr("勾选的项目里没有可清理的文件", "Nothing to clean"), BU_TOAST_INFO, 1500);
            return;
        }
        char body[200], size[24];
        fmt_size(bytes, size, sizeof(size));
        snprintf(body, sizeof(body), bu_tr("%d 项，共 %s。曲库、离线下载和设置不会动。",
                                           "%d groups, %s. Music, downloads and settings stay."), n, size);
        ask(MODAL_CLEAN, bu_tr("清理勾选的项目？", "Clean ticked items?"), body, bu_tr("清理", "Clean"));
    } else if (sel == ROW_DIAG) {
        ask(MODAL_DIAG, bu_tr("导出诊断包？", "Export diagnostics?"),
            bu_tr("版本、进程、设置和日志存成一个文本，密码和地址会抹掉。不会上传。",
                  "Versions, processes, settings and logs in one text file, secrets removed. No upload."),
            bu_tr("导出", "Export"));
    } else {
        ask(MODAL_STOCK, bu_tr("临时切回原厂 MainUI？", "Switch to Stock MainUI?"),
            bu_tr("仅本次会话有效，重启掌机将自动回到 BrickToDAP。",
                  "This session only. Reboot returns to BrickToDAP."),
            bu_tr("切换", "Switch"));
    }
}

static void do_clean(void) {
    uint64_t bytes = 0;
    int files = 0;
    time_t now = time(NULL);
    for (int c = 0; c < ST_COUNT; c++) {
        if (!g_mt.tick[c]) continue;
        StUsage u = st_clean(SD_ROOT, now, (StCategory)c);
        files += u.files;
        bytes += u.bytes;
    }
    refresh_store();
    char msg[96], size[24];
    fmt_size(bytes, size, sizeof(size));
    snprintf(msg, sizeof(msg), bu_tr("已删除 %d 个文件，腾出 %s", "Removed %d files, %s freed"), files, size);
    bu_toast_show(msg, BU_TOAST_OK, 2200);
}

static void do_diag(void) {
    char path[512], body[256];
    DiagStats st;
    if (diag_export(SD_ROOT, "", time(NULL), path, sizeof(path), &st) != 0) {
        bu_toast_show(bu_tr("导出失败，检查 SD 卡空间", "Export failed. Check SD card space"), BU_TOAST_ERR, 2200);
        return;
    }
    snprintf(body, sizeof(body),
             bu_tr("抹掉密钥 %d 处、地址 %d 处。在 System/bricktodap/diag/。日志里可能有歌名，发人前先看看。",
                   "Removed %d secrets, %d addresses. In System/bricktodap/diag/. Logs may list song names."),
             st.secrets, st.addresses);
    g_mt.modal_act = MODAL_INFO;
    bu_modal_open(&g_mt.modal, BU_MODAL_INFO, bu_tr("诊断包已保存", "Report saved"), body, bu_tr("好", "OK"), NULL);
}

static const char *pg_title(void) { return bu_tr("高级与维护", "Advanced"); }

static int pg_init(void) {
    memset(&g_mt, 0, sizeof(g_mt));
    for (int c = 0; c < ST_COUNT; c++) g_mt.tick[c] = (c != ST_BACKUPS);   /* backups: opt in */
    return 0;
}

static void pg_shutdown(void) {}

static void pg_on_enter(void) {
    if (g_mt.sub == MT_SUB_BOOT) refresh_boot();
    else refresh_store();
}

static void pg_on_leave(void) { g_mt.modal.open = 0; }

static int pg_is_modal_active(void) { return g_mt.modal.open; }

static int pg_handle_input(const BpInputEvent *ev, int *out_want_quit) {
    if (!ev) return 0;
    if (g_mt.modal.open) {
        BuModalResult mr = bu_modal_handle_input(&g_mt.modal, ev);
        if (mr == BU_MODAL_RES_PRIMARY) {
            if (g_mt.modal_act == MODAL_APPLY_REC || g_mt.modal_act == MODAL_RESTORE_ALL) {
                int rc = g_mt.modal_act == MODAL_APPLY_REC ? bb_apply_recommended() : bb_restore_all();
                bu_toast_show(rc == 0 ? bu_tr("完成，重启后生效", "Done. Reboot to apply")
                                      : bu_tr("部分项目未能修改", "Some items could not be changed"),
                              rc == 0 ? BU_TOAST_OK : BU_TOAST_ERR, 1800);
                refresh_boot();
            } else if (g_mt.modal_act == MODAL_REBOOT && out_want_quit) {
                *out_want_quit = 2;
            } else if (g_mt.modal_act == MODAL_CLEAN) {
                do_clean();
            } else if (g_mt.modal_act == MODAL_DIAG) {
                g_mt.modal.open = 0;
                do_diag();                 /* opens the result box, so keep modal_act */
                return 1;
            } else if (g_mt.modal_act == MODAL_STOCK) {
                (void)power_ctrl_request_stock_mainui();
                if (out_want_quit) *out_want_quit = 1;
            }
        }
        if (mr != BU_MODAL_RES_PENDING) g_mt.modal_act = MODAL_NONE;
        return 1;
    }

    int n = row_count();
    int *sel = &g_mt.sel[g_mt.sub];
    int *scroll = &g_mt.scroll[g_mt.sub];
    if (ev->kind == BP_EV_DIR_PRESS) {
        if (ev->btn == BP_BTN_UP)        *sel = (*sel + n - 1) % n;
        else if (ev->btn == BP_BTN_DOWN) *sel = (*sel + 1) % n;
        else if ((ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_RIGHT) &&
                 g_mt.sub == MT_SUB_BOOT && *sel < BB_ITEM_COUNT) toggle_item(*sel);
        else if ((ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_RIGHT) &&
                 g_mt.sub == MT_SUB_STORE && *sel < ST_COUNT) g_mt.tick[*sel] = !g_mt.tick[*sel];
        else return 0;
        if (*sel < *scroll) *scroll = *sel;
        if (*sel >= *scroll + MT_VIS) *scroll = *sel - MT_VIS + 1;
        return 1;
    }
    if (ev->kind != BP_EV_PRESS) return 0;
    if (ev->btn == BP_BTN_A) {
        activate(*sel);
        return 1;
    }
    if (ev->btn == BP_BTN_START && g_mt.sub == MT_SUB_BOOT) {
        ask(MODAL_REBOOT, bu_tr("确认重启掌机？", "Reboot Device?"),
            bu_tr("重启后开机加速的改动生效。", "Boot speed changes apply after reboot."),
            bu_tr("重启", "Reboot"));
        return 1;
    }
    return 0;
}

static int pg_update(uint32_t now_ms) {
    (void)now_ms;
    return 0;
}

static void draw_row(const BuTheme *th, int y, int h, int sel, const char *label, const char *value) {
    int x = SU_CONTENT_X + 14, w = SU_CONTENT_W - 40;
    bu_fill_round_rect(x, y, w, h, 10, th->colors[sel ? BU_COL_CARD_SEL : BU_COL_CARD]);
    if (sel) bu_draw_round_outline(x, y, w, h, 10, 2, th->colors[BU_COL_FOCUS_RING]);
    bu_draw_text_vcenter(BU_FONT_M, label, x + 16, y, h, w - 280, BU_ALIGN_LEFT,
                         th->colors[sel ? BU_COL_TEXT : BU_COL_TEXT_SUB]);
    bu_draw_text_vcenter(BU_FONT_S, value, x + w - 260, y, h, 244, BU_ALIGN_RIGHT, th->colors[BU_COL_ACCENT]);
}

static void pg_render(uint32_t now_ms) {
    const BuTheme *th = bu_theme_get_active();
    int sel = g_mt.sel[g_mt.sub];
    int hy = SU_CONTENT_Y + 46, hh = 116;
    bu_fill_round_rect(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, hy, SU_CONTENT_W, hh, th->layout.card_radius, 1,
                          th->colors[BU_COL_CARD_BORDER]);

    char head[192];
    const char *desc;
    if (g_mt.sub == MT_SUB_BOOT) {
        if (!g_mt.bb_ok) {
            snprintf(head, sizeof(head), "%s", bu_tr("读不到开机加速状态", "Boot speed status unavailable"));
        } else {
            snprintf(head, sizeof(head), bu_tr("已开启 %d / %d 项 · %s", "%d / %d on · %s"),
                     g_mt.bb.total_active, BB_ITEM_COUNT,
                     g_mt.bb.backup_ok ? bu_tr("原厂备份完好", "Backup OK")
                                       : bu_tr("备份校验异常", "Backup WARN"));
        }
        const BbItemMeta *m = bb_item_meta(sel);
        desc = m ? bu_tr(m->desc_zh, m->desc_en)
                 : bu_tr("改动写入前先备份到 /usr/trimui/bootboost_orig，重启后生效；恢复原厂桌面时自动复原。",
                         "Originals are backed up to /usr/trimui/bootboost_orig; reboot to apply.");
    } else {
        snprintf(head, sizeof(head), "%s", bu_tr("存储与恢复", "Storage & Recovery"));
        desc = bu_tr("勾选后一次清理，只删缓存、日志和备份，不碰曲库、离线下载和设置。",
                     "Tick, then clean at once. Only caches, logs and backups. Music and settings stay.");
    }
    bu_draw_text(BU_FONT_S, head, SU_CONTENT_X + 18, hy + 12, SU_CONTENT_W - 36, BU_ALIGN_LEFT,
                 th->colors[g_mt.sub == MT_SUB_BOOT && g_mt.bb_ok && !g_mt.bb.backup_ok ? BU_COL_WARN : BU_COL_TEXT]);
    bu_draw_text_wrap(BU_FONT_XS, desc, SU_CONTENT_X + 18, hy + 50, SU_CONTENT_W - 36, hh - 56,
                      BU_ALIGN_LEFT, th->colors[BU_COL_TEXT_SUB]);

    int ly = hy + hh + 12;
    int lh = SU_CONTENT_H - (ly - SU_CONTENT_Y);
    bu_fill_round_rect(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, th->colors[BU_COL_BG_ALT]);
    bu_draw_round_outline(SU_CONTENT_X, ly, SU_CONTENT_W, lh, th->layout.card_radius, 1,
                          th->colors[BU_COL_CARD_BORDER]);

    int n = row_count();
    int row_h = (lh - 24 - (MT_VIS - 1) * 8) / MT_VIS;
    if (row_h > 62) row_h = 62;
    for (int k = 0; k < MT_VIS; k++) {
        int i = g_mt.scroll[g_mt.sub] + k;
        if (i >= n) break;
        char label[128], text[64];
        const char *value;
        if (g_mt.sub == MT_SUB_STORE) {
            if (i < ST_COUNT) {
                char size[24];
                fmt_size(g_mt.use[i].bytes, size, sizeof(size));
                snprintf(label, sizeof(label), "%s %s", g_mt.tick[i] ? "[\xE2\x88\x9A]" : "[  ]", cat_name(i));
                snprintf(text, sizeof(text), bu_tr("%d 个 · %s", "%d · %s"), g_mt.use[i].files, size);
                value = text;
            } else if (i == ROW_CLEAN) {
                uint64_t bytes;
                char size[24];
                int cnt = ticked(&bytes);
                fmt_size(bytes, size, sizeof(size));
                snprintf(label, sizeof(label), bu_tr("清理已勾选的 %d 项", "Clean %d ticked"), cnt);
                snprintf(text, sizeof(text), "%s  \xE2\x80\xBA", size);
                value = text;
            } else {
                snprintf(label, sizeof(label), "%s", i == ROW_DIAG
                             ? bu_tr("导出诊断包（已脱敏）", "Export diagnostics (redacted)")
                             : bu_tr("临时切回原厂 MainUI", "Temporary Stock MainUI"));
                value = "\xE2\x80\xBA";
            }
        } else if (i < BB_ITEM_COUNT) {
            const BbItemMeta *m = bb_item_meta(i);
            snprintf(label, sizeof(label), "%s%s", bu_tr(m->title_zh, m->title_en),
                     m->recommended ? "" : bu_tr("（高级）", " (ADV)"));
            value = !g_mt.bb_ok ? "--"
                  : g_mt.bb.active[i] ? bu_tr("< 已加速 >", "< Boost >") : bu_tr("< 原厂 >", "< Stock >");
        } else {
            snprintf(label, sizeof(label), "%s", i == BB_ITEM_COUNT ? bu_tr("一键推荐加速", "Apply Recommended")
                                                                    : bu_tr("一键复原原厂", "Restore Stock Boot"));
            value = "\xE2\x80\xBA";
        }
        draw_row(th, ly + 12 + k * (row_h + 8), row_h, i == sel, label, value);
    }

    if (g_mt.modal.open) bu_modal_render(&g_mt.modal, now_ms);
}

static int pg_get_hints(BuHintItem *out, int max_n) {
    if (!out || max_n < 4) return 0;
    out[0].key_label = "L1/R1";
    out[0].action_label = bu_tr("切换模块", "Page");
    out[1].key_label = "SELECT";
    out[1].action_label = bu_tr("子视图", "Subtab");
    out[2].key_label = g_mt.sub == MT_SUB_BOOT ? "A / START" : "A";
    out[2].action_label = g_mt.sub == MT_SUB_BOOT ? bu_tr("切换/重启", "Toggle/Reboot") : bu_tr("选择", "Pick");
    out[3].key_label = "B";
    out[3].action_label = bu_tr("返回桌面", "Desktop");
    return 4;
}

static void pg_set_view(int view) {
    g_mt.sub = (view == MT_VIEW_STORE) ? MT_SUB_STORE : MT_SUB_BOOT;
    if (g_mt.sub == MT_SUB_BOOT) refresh_boot();
    else refresh_store();
}

static const SuPage k_maint_page = {
    .id = SU_PAGE_MAINT,
    .title = pg_title,
    .init = pg_init,
    .shutdown = pg_shutdown,
    .on_enter = pg_on_enter,
    .on_leave = pg_on_leave,
    .handle_input = pg_handle_input,
    .update = pg_update,
    .render = pg_render,
    .get_hints = pg_get_hints,
    .is_modal_active = pg_is_modal_active,
    .set_view = pg_set_view
};

const SuPage *su_page_maint(void) {
    return &k_maint_page;
}
