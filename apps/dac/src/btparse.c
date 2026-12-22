#include "btparse.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int bt_parse_sink_pcm(const char *list, char *path, int path_cap, char mac[18]) {
    for (const char *p = list; p && *p;) {
        const char *end = strchr(p, '\n');
        int len = end ? (int)(end - p) : (int)strlen(p);
        char line[200];
        if (len > 0 && len < (int)sizeof(line)) {
            memcpy(line, p, (size_t)len);
            line[len] = '\0';
            line[strcspn(line, "\r ")] = '\0';
            const char *dev = strstr(line, "/dev_");
            if (dev && strstr(line, "/a2dpsnk/source") && strlen(dev) >= 22) {
                int ok = 1;
                for (int i = 0; i < 17; i++) {
                    char c = dev[5 + i];
                    if (i % 3 == 2) { ok &= c == '_'; mac[i] = ':'; }
                    else { ok &= isxdigit((unsigned char)c) != 0; mac[i] = c; }
                }
                mac[17] = '\0';
                if (ok) {
                    snprintf(path, (size_t)path_cap, "%s", line);
                    return 1;
                }
            }
        }
        p = end ? end + 1 : NULL;
    }
    return 0;
}

int bt_parse_pcm_info(const char *info, char *codec, int codec_cap) {
    const char *r = strstr(info, "Sampling:");
    int rate = r ? atoi(r + 9) : 0;
    const char *c = strstr(info, "Selected codec:");
    if (c) c += 15;
    else if ((c = strstr(info, "\nCodec:")) != NULL) c += 7;
    if (codec_cap > 0) codec[0] = '\0';
    if (c && codec_cap > 0) {
        while (*c == ' ') c++;
        int n = (int)strcspn(c, "\r\n :");
        snprintf(codec, (size_t)codec_cap, "%.*s", n, c);
    }
    return rate >= 8000 && rate <= 192000 ? rate : 0;
}

int bt_parse_player_node(const char *xml, char *out, int cap) {
    const char *p = strstr(xml, "<node name=\"player");
    if (!p) return 0;
    p += 12;
    int n = (int)strspn(p, "abcdefghijklmnopqrstuvwxyz0123456789");
    if (p[n] != '"') return 0;
    snprintf(out, (size_t)cap, "%.*s", n, p);
    return 1;
}

/* `string "..."`: everything between the first and the last quote of the line. */
static void quoted(const char *line, char *out, size_t cap) {
    const char *a = strchr(line, '"'), *b = strrchr(line, '"');
    if (!a || b <= a) { out[0] = '\0'; return; }
    size_t n = (size_t)(b - a - 1);
    if (n >= cap) {             /* cut on a UTF-8 character boundary */
        n = cap - 1;
        while (n > 0 && ((unsigned char)a[1 + n] & 0xC0) == 0x80) n--;
    }
    memcpy(out, a + 1, n);
    out[n] = '\0';
}

void bt_parse_player(const char *reply, BtTrack *t) {
    memset(t, 0, sizeof(*t));
    char key[32] = "";
    for (const char *p = reply; p && *p;) {
        const char *end = strchr(p, '\n');
        int len = end ? (int)(end - p) : (int)strlen(p);
        char line[512];
        if (len >= (int)sizeof(line)) len = (int)sizeof(line) - 1;
        memcpy(line, p, (size_t)len);
        line[len] = '\0';
        p = end ? end + 1 : NULL;

        char *s = line + strspn(line, " \t");
        if (strncmp(s, "string \"", 8) == 0) {
            quoted(s, key, sizeof(key));
        } else if (strncmp(s, "variant", 7) == 0) {
            s += 7;
            s += strspn(s, " \t");
            if (strncmp(s, "string ", 7) == 0) {
                if (!strcmp(key, "Status")) quoted(s, t->status, sizeof(t->status));
                else if (!strcmp(key, "Title")) quoted(s, t->title, sizeof(t->title));
                else if (!strcmp(key, "Artist")) quoted(s, t->artist, sizeof(t->artist));
                else if (!strcmp(key, "Album")) quoted(s, t->album, sizeof(t->album));
            } else if (strncmp(s, "uint32 ", 7) == 0) {
                unsigned v = (unsigned)strtoul(s + 7, NULL, 10);
                if (v == 0xFFFFFFFFu) v = 0;            /* AVRCP "unknown" */
                if (!strcmp(key, "Duration")) t->duration_ms = v;
                else if (!strcmp(key, "Position")) t->position_ms = v;
            }
        }
    }
}
