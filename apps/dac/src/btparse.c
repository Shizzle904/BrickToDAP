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

/* `object path "/org/bluez/hciX/dev_.../playerN"`; only the last part is returned. */
int bt_parse_addressed_player(const char *reply, char *out, int cap) {
    const char *p = strstr(reply, "object path \"");
    const char *end = p ? strchr(p + 13, '"') : NULL;
    if (!end) return 0;
    const char *name = end;
    while (name > p + 13 && name[-1] != '/') name--;
    if (end - name <= 6 || strncmp(name, "player", 6) != 0) return 0;
    for (const char *d = name + 6; d < end; d++) if (!isdigit((unsigned char)*d)) return 0;
    if (end - name >= cap) return 0;
    snprintf(out, (size_t)cap, "%.*s", (int)(end - name), name);
    return 1;
}

int bt_parse_player_nodes(const char *xml, char out[][16], int max_nodes) {
    int count = 0;
    if (!xml || !out || max_nodes <= 0) return 0;
    const char *p = xml;
    while (count < max_nodes && (p = strstr(p, "<node name=\"player")) != NULL) {
        p += 12;
        const char *d = p + 6;
        while (isdigit((unsigned char)*d)) d++;
        int n = (int)(d - p);
        if (n > 6 && n < 16 && *d == '"') {
            char cand[16];
            memcpy(cand, p, (size_t)n);
            cand[n] = '\0';
            int dup = 0;
            for (int i = 0; i < count; i++) {
                if (strcmp(out[i], cand) == 0) { dup = 1; break; }
            }
            if (!dup) {
                memcpy(out[count++], cand, (size_t)n + 1);
            }
        }
        p = d;
    }
    return count;
}

int bt_parse_player_node(const char *xml, char *out, int cap) {
    char nodes[1][16];
    if (!out || cap <= 0) return 0;
    if (bt_parse_player_nodes(xml, nodes, 1) < 1) return 0;
    if ((int)strlen(nodes[0]) >= cap) return 0;
    snprintf(out, (size_t)cap, "%s", nodes[0]);
    return 1;
}

/* dbus-send prints a string value as it is, so it may be long, hold line breaks or contain quotes.
 * It ends at the quote that closes its dict entry: optional spaces, then a newline and ")", or
 * end of input. Requiring a newline avoids truncating titles such as `Song ("Live")`. */
static const char *value_string(const char *open, char *out, size_t cap) {
    const char *a = open + 1, *b = a;
    while ((b = strchr(b, '"')) != NULL) {
        const char *q = b + 1;
        int saw_nl = 0;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') {
            if (*q == '\n') saw_nl = 1;
            q++;
        }
        if (!*q || (saw_nl && *q == ')')) break;
        b++;
    }
    size_t n = b ? (size_t)(b - a) : 0;
    if (n >= cap) {             /* cut on a UTF-8 character boundary */
        n = cap - 1;
        while (n > 0 && ((unsigned char)a[n] & 0xC0) == 0x80) n--;
    }
    for (size_t i = 0; i < n; i++) out[i] = a[i] == '\n' || a[i] == '\r' ? ' ' : a[i];
    out[n] = '\0';
    return b ? b + 1 : NULL;
}

void bt_parse_player(const char *reply, BtTrack *t) {
    memset(t, 0, sizeof(*t));
    char key[32] = "";
    for (const char *p = reply; p && *p;) {
        const char *s = p + strspn(p, " \t");
        const char *end = strchr(s, '\n');
        p = end ? end + 1 : NULL;

        if (strncmp(s, "string \"", 8) == 0) {             /* a dictionary key */
            const char *q = strchr(s + 8, '"');
            int n = q ? (int)(q - (s + 8)) : 0;
            snprintf(key, sizeof(key), "%.*s", n, s + 8);
        } else if (strncmp(s, "variant", 7) == 0) {
            s += 7;
            s += strspn(s, " \t");
            if (strncmp(s, "string \"", 8) == 0) {
                char *dst = NULL;
                size_t cap = 0;
                if (!strcmp(key, "Status")) { dst = t->status; cap = sizeof(t->status); }
                else if (!strcmp(key, "Title")) { dst = t->title; cap = sizeof(t->title); }
                else if (!strcmp(key, "Artist")) { dst = t->artist; cap = sizeof(t->artist); }
                else if (!strcmp(key, "Album")) { dst = t->album; cap = sizeof(t->album); }
                char skip[1];
                p = value_string(s + 7, dst ? dst : skip, dst ? cap : sizeof(skip));
            } else if (strncmp(s, "uint32 ", 7) == 0) {
                unsigned v = (unsigned)strtoul(s + 7, NULL, 10);
                if (v == 0xFFFFFFFFu) v = 0;            /* AVRCP "unknown" */
                if (!strcmp(key, "Duration")) t->duration_ms = v;
                else if (!strcmp(key, "Position")) t->position_ms = v;
            }
        }
    }
}
