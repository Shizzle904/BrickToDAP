#define _POSIX_C_SOURCE 200809L
#include "bt_common.h"
#include "cJSON.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

void bt_trim_ws(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' || s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

int bt_hook_is_active(void) {
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, " /usr/bin/bluealsa ") != NULL) {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

int bt_find_pid_by_comm(const char *target) {
    if (!target || !target[0]) return 0;
    DIR *d = opendir("/proc");
    if (!d) return 0;
    struct dirent *de;
    int found = 0;
    while ((de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        char path[64], comm[64];
        snprintf(path, sizeof(path), "/proc/%.20s/comm", de->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (fgets(comm, sizeof(comm), f)) {
            char *nl = strpbrk(comm, "\r\n");
            if (nl) *nl = '\0';
            if (strcmp(comm, target) == 0) {
                found = atoi(de->d_name);
                fclose(f);
                break;
            }
        }
        fclose(f);
    }
    closedir(d);
    return found;
}

void bt_settings_default(BtSettings *s) {
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->hook_enabled    = 1;
    s->codec_policy    = POLICY_AUTO_HD;
    s->ldac_quality    = LDAC_QUAL_STANDARD;
    s->ldac_rate       = LDAC_RATE_96K;
    s->ldac_abr        = 1;
    s->sbc_quality     = SBC_QUAL_XQPLUS;
    s->aac_afterburner = 1;
    s->a2dp_volume     = 1; /* Native AVRCP 1.6 hardware absolute volume (unlocked by BlueZ 5.54 hook) */
    s->hfp_battery     = 0; /* Opt-in experimental HFP battery reporting */
    s->silence_printk  = 1;
    s->cpu_floor_mhz   = 600;
}

static char *read_file_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || sz > 262144) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

int bt_write_file_atomic(const char *path, const char *data, size_t len) {
    char tmp[360];
    snprintf(tmp, sizeof(tmp), "%s.%d.tmp", path, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    fflush(f);
    int fd = fileno(f);
    if (fd >= 0) fsync(fd);
    fclose(f);
    if (w != len) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int jget_bool(const cJSON *obj, const char *k, int def) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, k);
    if (!it) return def;
    if (cJSON_IsBool(it)) return cJSON_IsTrue(it) ? 1 : 0;
    if (cJSON_IsNumber(it)) return (it->valueint != 0) ? 1 : 0;
    return def;
}

static int jget_int(const cJSON *obj, const char *k, int def) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, k);
    if (!it || !cJSON_IsNumber(it)) return def;
    return it->valueint;
}

static void jget_str(const cJSON *obj, const char *k, char *dst, size_t cap, const char *def) {
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, k);
    if (it && cJSON_IsString(it) && it->valuestring) {
        snprintf(dst, cap, "%s", it->valuestring);
    } else if (def) {
        snprintf(dst, cap, "%s", def);
    } else if (cap > 0) {
        dst[0] = '\0';
    }
}

int bt_settings_load(const char *path, BtSettings *s) {
    bt_settings_default(s);
    if (!path) return -1;
    char *txt = read_file_all(path);
    if (!txt) return -1;
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return -1;
    }
    s->hook_enabled    = jget_bool(root, "hook_enabled", s->hook_enabled);
    s->codec_policy    = jget_int(root, "codec_policy", s->codec_policy);
    if (s->codec_policy < 0 || s->codec_policy >= POLICY_COUNT) s->codec_policy = POLICY_AUTO_HD;
    s->ldac_quality    = jget_int(root, "ldac_quality", s->ldac_quality);
    if (s->ldac_quality < 0 || s->ldac_quality >= LDAC_QUAL_COUNT) s->ldac_quality = LDAC_QUAL_STANDARD;
    s->ldac_rate       = jget_int(root, "ldac_rate", s->ldac_rate);
    if (s->ldac_rate < 0 || s->ldac_rate >= LDAC_RATE_COUNT) s->ldac_rate = LDAC_RATE_96K;
    s->ldac_abr        = jget_bool(root, "ldac_abr", s->ldac_abr);
    s->sbc_quality     = jget_int(root, "sbc_quality", s->sbc_quality);
    if (s->sbc_quality < 0 || s->sbc_quality >= SBC_QUAL_COUNT) s->sbc_quality = SBC_QUAL_XQPLUS;
    s->aac_afterburner = jget_bool(root, "aac_afterburner", s->aac_afterburner);
    s->a2dp_volume     = jget_bool(root, "a2dp_volume", s->a2dp_volume);
    s->hfp_battery     = jget_bool(root, "hfp_battery", s->hfp_battery);
    s->silence_printk  = jget_bool(root, "silence_printk", s->silence_printk);
    s->cpu_floor_mhz   = jget_int(root, "cpu_floor_mhz", s->cpu_floor_mhz);
    if (s->cpu_floor_mhz != 0 && s->cpu_floor_mhz != 600 &&
        s->cpu_floor_mhz != 816 && s->cpu_floor_mhz != 1008) {
        s->cpu_floor_mhz = 600;
    }
    cJSON_Delete(root);
    return 0;
}

int bt_settings_save(const char *path, const BtSettings *s) {
    if (!path || !s) return -1;
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;
    cJSON_AddBoolToObject(root, "hook_enabled", s->hook_enabled != 0);
    cJSON_AddNumberToObject(root, "codec_policy", s->codec_policy);
    cJSON_AddNumberToObject(root, "ldac_quality", s->ldac_quality);
    cJSON_AddNumberToObject(root, "ldac_rate", s->ldac_rate);
    cJSON_AddBoolToObject(root, "ldac_abr", s->ldac_abr != 0);
    cJSON_AddNumberToObject(root, "sbc_quality", s->sbc_quality);
    cJSON_AddBoolToObject(root, "aac_afterburner", s->aac_afterburner != 0);
    cJSON_AddBoolToObject(root, "a2dp_volume", s->a2dp_volume != 0);
    cJSON_AddBoolToObject(root, "hfp_battery", s->hfp_battery != 0);
    cJSON_AddBoolToObject(root, "silence_printk", s->silence_printk != 0);
    cJSON_AddNumberToObject(root, "cpu_floor_mhz", s->cpu_floor_mhz);

    char *out = cJSON_Print(root);
    cJSON_Delete(root);
    if (!out) return -1;
    int rc = bt_write_file_atomic(path, out, strlen(out));
    free(out);
    return rc;
}

const char *bt_policy_label(int policy) {
    switch (policy) {
        case POLICY_AUTO_HD:       return "自动最高清 (LDAC/aptX-HD/AAC/SBC-XQ)";
        case POLICY_PREFER_LDAC:   return "优先 LDAC (索尼高解析)";
        case POLICY_PREFER_APTX_HD:return "优先 aptX-HD (禁用 LDAC, 576k 最稳)";
        case POLICY_PREFER_APTX:   return "优先 aptX (低延迟 352k)";
        case POLICY_PREFER_AAC:    return "优先 AAC (禁用 LDAC/aptX)";
        case POLICY_FORCE_SBC_XQ:  return "强制 SBC-XQ (通用高码率)";
        default:                   return "自动最高清";
    }
}

const char *bt_policy_short(int policy) {
    switch (policy) {
        case POLICY_AUTO_HD:        return "自动最高清";
        case POLICY_PREFER_LDAC:    return "优先 LDAC";
        case POLICY_PREFER_APTX_HD: return "优先 aptX-HD";
        case POLICY_PREFER_APTX:    return "优先 aptX";
        case POLICY_PREFER_AAC:     return "优先 AAC";
        case POLICY_FORCE_SBC_XQ:   return "强制 SBC-XQ";
        default:                    return "自动最高清";
    }
}

const char *bt_ldac_qual_arg(int q) {
    switch (q) {
        case LDAC_QUAL_HIGH:     return "high";
        case LDAC_QUAL_MOBILE:   return "mobile";
        case LDAC_QUAL_STANDARD:
        default:                 return "standard";
    }
}

const char *bt_ldac_qual_label(int q) {
    switch (q) {
        case LDAC_QUAL_HIGH:     return "high (990 kbps · 串口临界)";
        case LDAC_QUAL_MOBILE:   return "mobile (330 kbps · 最稳)";
        case LDAC_QUAL_STANDARD:
        default:                 return "standard (660 kbps · 推荐)";
    }
}

int bt_ldac_rate_hz(int r) {
    switch (r) {
        case LDAC_RATE_96K:  return 96000;
        case LDAC_RATE_88K2: return 88200;
        case LDAC_RATE_48K:  return 48000;
        case LDAC_RATE_44K1: return 44100;
        default:             return 0;
    }
}

const char *bt_ldac_rate_hex(int r) {
    /* Sony LDAC A2DP config: 2d010000 (Sony LE) + aa00 (LDAC LE) + freq_bit + 01 (Stereo) */
    switch (r) {
        case LDAC_RATE_96K:  return "2d010000aa000401";
        case LDAC_RATE_88K2: return "2d010000aa000801";
        case LDAC_RATE_48K:  return "2d010000aa001001";
        case LDAC_RATE_44K1: return "2d010000aa002001";
        default:             return NULL;
    }
}

const char *bt_ldac_rate_label(int r) {
    switch (r) {
        case LDAC_RATE_96K:  return "96 kHz / 24-bit (超采样推荐)";
        case LDAC_RATE_88K2: return "88.2 kHz / 24-bit (44.1k 整数2x)";
        case LDAC_RATE_48K:  return "48 kHz / 24-bit";
        case LDAC_RATE_44K1: return "44.1 kHz / 24-bit (CD 原生)";
        case LDAC_RATE_AUTO:
        default:             return "跟随耳机默认协商";
    }
}

const char *bt_ldac_rate_short(int r) {
    switch (r) {
        case LDAC_RATE_96K:  return "96 kHz";
        case LDAC_RATE_88K2: return "88.2 kHz";
        case LDAC_RATE_48K:  return "48 kHz";
        case LDAC_RATE_44K1: return "44.1 kHz";
        case LDAC_RATE_AUTO:
        default:             return "自动协商";
    }
}

const char *bt_sbc_qual_arg(int q) {
    switch (q) {
        case SBC_QUAL_XQ:   return "xq";
        case SBC_QUAL_HIGH: return "high";
        case SBC_QUAL_XQPLUS:
        default:            return "xq+";
    }
}

const char *bt_sbc_qual_label(int q) {
    switch (q) {
        case SBC_QUAL_XQ:     return "xq (452 kbps · 兼容优)";
        case SBC_QUAL_HIGH:   return "high (328 kbps · 标准)";
        case SBC_QUAL_XQPLUS:
        default:              return "xq+ (551 kbps · 推荐)";
    }
}

int bt_write_args_env(const BtSettings *s) {
    if (!s) return -1;
    char codecs[160];
    switch (s->codec_policy) {
        case POLICY_PREFER_APTX_HD:
            snprintf(codecs, sizeof(codecs), "-c -LDAC -c aptX-HD -c aptX -c AAC -c SBC");
            break;
        case POLICY_PREFER_APTX:
            snprintf(codecs, sizeof(codecs), "-c -LDAC -c -aptX-HD -c aptX -c AAC -c SBC");
            break;
        case POLICY_PREFER_AAC:
            snprintf(codecs, sizeof(codecs), "-c -LDAC -c -aptX-HD -c -aptX -c AAC -c SBC");
            break;
        case POLICY_FORCE_SBC_XQ:
            snprintf(codecs, sizeof(codecs), "-c -LDAC -c -aptX-HD -c -aptX -c -AAC -c SBC");
            break;
        case POLICY_PREFER_LDAC:
        case POLICY_AUTO_HD:
        default:
            snprintf(codecs, sizeof(codecs), "-c LDAC -c aptX-HD -c aptX -c AAC -c SBC");
            break;
    }

    char buf[512];
    int n = snprintf(buf, sizeof(buf),
        "EXTRA_ARGS=\"%s --ldac-quality=%s%s --sbc-quality=%s%s%s%s\"\n",
        codecs,
        bt_ldac_qual_arg(s->ldac_quality),
        s->ldac_abr ? " --ldac-abr" : "",
        bt_sbc_qual_arg(s->sbc_quality),
        s->aac_afterburner ? " --aac-afterburner" : "",
        s->a2dp_volume ? " --a2dp-volume" : "",
        s->hfp_battery ? " -p hfp-ag --xapl-resp-name=BrickToDAP" : "");
    if (n <= 0 || (size_t)n >= sizeof(buf)) return -1;
    return bt_write_file_atomic(BTAUDIO_ARGS_ENV_PATH, buf, (size_t)n);
}

int bt_snapshot_write_json(const char *path, const BtSnapshot *st) {
    if (!path || !st) return -1;
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;

    cJSON_AddBoolToObject(root, "daemon_running", st->daemon_running != 0);
    cJSON_AddNumberToObject(root, "daemon_pid", st->daemon_pid);
    cJSON_AddNumberToObject(root, "daemon_rss_kb", st->daemon_rss_kb);
    cJSON_AddBoolToObject(root, "hook_active", st->hook_active != 0);
    cJSON_AddBoolToObject(root, "bluealsa_running", st->bluealsa_running != 0);
    cJSON_AddNumberToObject(root, "bluealsa_pid", st->bluealsa_pid);
    cJSON_AddStringToObject(root, "bluealsa_version", st->bluealsa_version);
    cJSON_AddStringToObject(root, "bluealsa_codecs", st->bluealsa_codecs);

    cJSON_AddNumberToObject(root, "bt_rfkill", st->bt_rfkill);
    cJSON_AddNumberToObject(root, "hci0_up", st->hci0_up);
    cJSON_AddStringToObject(root, "bt_chip", st->bt_chip);
    cJSON_AddStringToObject(root, "bt_lmp", st->bt_lmp);
    cJSON_AddStringToObject(root, "acl_mtu", st->acl_mtu);
    cJSON_AddNumberToObject(root, "uart_baud", st->uart_baud);
    cJSON_AddNumberToObject(root, "uart_clk_mhz", st->uart_clk_mhz);

    cJSON_AddBoolToObject(root, "connected", st->connected != 0);
    cJSON_AddBoolToObject(root, "stream_running", st->stream_running != 0);
    cJSON_AddBoolToObject(root, "preview_playing", st->preview_playing != 0);
    cJSON_AddStringToObject(root, "dev_mac", st->dev_mac);
    cJSON_AddStringToObject(root, "dev_name", st->dev_name);
    cJSON_AddStringToObject(root, "pcm_path", st->pcm_path);
    cJSON_AddStringToObject(root, "active_codec", st->active_codec);

    cJSON *arr = cJSON_AddArrayToObject(root, "avail_codecs");
    if (arr) {
        for (int i = 0; i < st->avail_codec_count && i < BT_MAX_AVAIL_CODECS; i++) {
            cJSON_AddItemToArray(arr, cJSON_CreateString(st->avail_codecs[i]));
        }
    }

    cJSON_AddStringToObject(root, "format", st->format);
    cJSON_AddNumberToObject(root, "sample_rate", st->sample_rate);
    cJSON_AddNumberToObject(root, "channels", st->channels);
    cJSON_AddNumberToObject(root, "delay_tenth_ms", st->delay_tenth_ms);
    cJSON_AddNumberToObject(root, "vol_l", st->vol_l);
    cJSON_AddNumberToObject(root, "vol_r", st->vol_r);
    cJSON_AddBoolToObject(root, "soft_volume", st->soft_volume != 0);
    cJSON_AddNumberToObject(root, "bat_pct", st->bat_pct);

    cJSON_AddBoolToObject(root, "wifi_up", st->wifi_up != 0);
    cJSON_AddNumberToObject(root, "cpu_mhz", st->cpu_mhz);
    cJSON_AddBoolToObject(root, "printk_silenced", st->printk_silenced != 0);
    cJSON_AddStringToObject(root, "last_action", st->last_action);

    cJSON *parr = cJSON_AddArrayToObject(root, "paired_devices");
    if (parr) {
        for (int i = 0; i < st->paired_count && i < BT_MAX_PAIRED; i++) {
            cJSON *po = cJSON_CreateObject();
            if (!po) continue;
            cJSON_AddStringToObject(po, "mac", st->paired[i].mac);
            cJSON_AddStringToObject(po, "name", st->paired[i].name);
            cJSON_AddBoolToObject(po, "connected", st->paired[i].connected != 0);
            cJSON_AddItemToArray(parr, po);
        }
    }

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!out) return -1;
    int rc = bt_write_file_atomic(path, out, strlen(out));
    free(out);
    return rc;
}

int bt_snapshot_read_json(const char *path, BtSnapshot *st) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    if (!path) return -1;
    char *txt = read_file_all(path);
    if (!txt) return -1;
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return -1;
    }

    st->daemon_running   = jget_bool(root, "daemon_running", 0);
    st->daemon_pid       = jget_int(root, "daemon_pid", 0);
    st->daemon_rss_kb    = jget_int(root, "daemon_rss_kb", 0);
    st->hook_active      = jget_bool(root, "hook_active", 0);
    st->bluealsa_running = jget_bool(root, "bluealsa_running", 0);
    st->bluealsa_pid     = jget_int(root, "bluealsa_pid", 0);
    jget_str(root, "bluealsa_version", st->bluealsa_version, sizeof(st->bluealsa_version), "");
    jget_str(root, "bluealsa_codecs",  st->bluealsa_codecs,  sizeof(st->bluealsa_codecs),  "");

    st->bt_rfkill    = jget_int(root, "bt_rfkill", 0);
    st->hci0_up      = jget_int(root, "hci0_up", 0);
    jget_str(root, "bt_chip", st->bt_chip, sizeof(st->bt_chip), "XR829_BT");
    jget_str(root, "bt_lmp",  st->bt_lmp,  sizeof(st->bt_lmp),  "4.1");
    jget_str(root, "acl_mtu", st->acl_mtu, sizeof(st->acl_mtu), "1021:8");
    st->uart_baud    = jget_int(root, "uart_baud", 1500000);
    st->uart_clk_mhz = jget_int(root, "uart_clk_mhz", 24);

    st->connected       = jget_bool(root, "connected", 0);
    st->stream_running  = jget_bool(root, "stream_running", 0);
    st->preview_playing = jget_bool(root, "preview_playing", 0);
    jget_str(root, "dev_mac",      st->dev_mac,      sizeof(st->dev_mac),      "");
    jget_str(root, "dev_name",     st->dev_name,     sizeof(st->dev_name),     "");
    jget_str(root, "pcm_path",     st->pcm_path,     sizeof(st->pcm_path),     "");
    jget_str(root, "active_codec", st->active_codec, sizeof(st->active_codec), "");

    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "avail_codecs");
    st->avail_codec_count = 0;
    if (cJSON_IsArray(arr)) {
        const cJSON *el = NULL;
        cJSON_ArrayForEach(el, arr) {
            if (cJSON_IsString(el) && el->valuestring && st->avail_codec_count < BT_MAX_AVAIL_CODECS) {
                snprintf(st->avail_codecs[st->avail_codec_count],
                         sizeof(st->avail_codecs[0]), "%s", el->valuestring);
                st->avail_codec_count++;
            }
        }
    }

    jget_str(root, "format", st->format, sizeof(st->format), "");
    st->sample_rate    = jget_int(root, "sample_rate", 0);
    st->channels       = jget_int(root, "channels", 0);
    st->delay_tenth_ms = jget_int(root, "delay_tenth_ms", 0);
    st->vol_l          = jget_int(root, "vol_l", 0);
    st->vol_r          = jget_int(root, "vol_r", 0);
    st->soft_volume    = jget_bool(root, "soft_volume", 0);
    st->bat_pct        = jget_int(root, "bat_pct", -1);
    if (st->bat_pct < -1 || st->bat_pct > 100) st->bat_pct = -1;

    st->wifi_up         = jget_bool(root, "wifi_up", 0);
    st->cpu_mhz         = jget_int(root, "cpu_mhz", 0);
    st->printk_silenced = jget_bool(root, "printk_silenced", 0);
    jget_str(root, "last_action", st->last_action, sizeof(st->last_action), "");

    cJSON_Delete(root);
    return 0;
}

int bt_is_valid_mac(const char *s) {
    if (!s || strlen(s) != 17) return 0;
    for (int i = 0; i < 17; i++) {
        if ((i % 3) == 2) {
            if (s[i] != ':') return 0;
        } else if (!isxdigit((unsigned char)s[i])) {
            return 0;
        }
    }
    return 1;
}

void bt_normalize_mac(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    for (; src[i] && i + 1 < cap; i++) {
        dst[i] = (char)toupper((unsigned char)src[i]);
    }
    dst[i] = '\0';
}

int bt_mac_to_dbus_path(const char *mac, char *out, size_t cap) {
    if (!out || cap < 38 || !bt_is_valid_mac(mac)) return -1;
    char norm[24];
    bt_normalize_mac(mac, norm, sizeof(norm));
    for (int i = 0; i < 17; i++) {
        if (norm[i] == ':') norm[i] = '_';
    }
    int n = snprintf(out, cap, "/org/bluez/hci0/dev_%s", norm);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

int bt_last_mac_load(const char *path, char *out_mac, size_t cap) {
    if (out_mac && cap > 0) out_mac[0] = '\0';
    if (!path || !out_mac || cap < 18) return -1;
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char buf[64] = "";
    if (!fgets(buf, sizeof(buf), f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    bt_trim_ws(buf);
    if (!bt_is_valid_mac(buf)) return -1;
    bt_normalize_mac(buf, out_mac, cap);
    return 0;
}

int bt_last_mac_save_if_changed(const char *path, const char *mac) {
    if (!path || !bt_is_valid_mac(mac)) return -1;
    char norm[24];
    bt_normalize_mac(mac, norm, sizeof(norm));
    char cur[24] = "";
    if (bt_last_mac_load(path, cur, sizeof(cur)) == 0 && strcasecmp(cur, norm) == 0) {
        return 0; /* Avoid redundant FAT32 SD write */
    }
    char data[24];
    int n = snprintf(data, sizeof(data), "%s\n", norm);
    if (n <= 0 || (size_t)n >= sizeof(data)) return -1;
    return bt_write_file_atomic(path, data, (size_t)n);
}

void bt_last_mac_clear_if_matching(const char *path, const char *mac) {
    if (!path || !bt_is_valid_mac(mac)) return;
    char cur[24] = "";
    if (bt_last_mac_load(path, cur, sizeof(cur)) == 0 && strcasecmp(cur, mac) == 0) {
        unlink(path);
    }
}

const char *bt_classify_dbus_error(const char *err_text, int *out_retryable,
                                    int *out_already_conn, int *out_fallback_generic) {
    int retryable = 1;
    int already_conn = 0;
    int fallback_generic = 1;
    const char *msg = "耳机暂未响应";

    if (err_text && err_text[0]) {
        if (strstr(err_text, "AlreadyConnected") || strstr(err_text, "Already Connected")) {
            already_conn = 1;
            retryable = 0;
            fallback_generic = 0;
            msg = "已连接";
        } else if (strstr(err_text, "InProgress") || strstr(err_text, "In Progress")) {
            retryable = 1;
            fallback_generic = 0;
            msg = "连接进行中，请稍候";
        } else if (strstr(err_text, "Host is down") || strstr(err_text, "HostDown") ||
                   strstr(err_text, "Page Timeout") || strstr(err_text, "br-connection-page-timeout")) {
            retryable = 1;
            fallback_generic = 0;
            msg = "耳机未开机或不在附近";
        } else if (strstr(err_text, "DoesNotExist") || strstr(err_text, "UnknownObject") ||
                   strstr(err_text, "NotSupported") || strstr(err_text, "InvalidArguments") ||
                   strstr(err_text, "NotAvailable")) {
            retryable = 0;
            fallback_generic = 1;
            msg = "设备不支持当前音频通道";
        } else if (strstr(err_text, "Authentication") || strstr(err_text, "KeyMissing") ||
                   strstr(err_text, "NotAuthorized") || strstr(err_text, "Not Permitted")) {
            retryable = 0;
            fallback_generic = 0;
            msg = "配对密钥失效，请重新配对";
        } else if (strstr(err_text, "Connection refused") || strstr(err_text, "br-connection-refused") ||
                   strstr(err_text, "Failed")) {
            retryable = 1;
            fallback_generic = 1;
            msg = "耳机暂未响应";
        }
    }

    if (out_retryable) *out_retryable = retryable;
    if (out_already_conn) *out_already_conn = already_conn;
    if (out_fallback_generic) *out_fallback_generic = fallback_generic;
    return msg;
}
