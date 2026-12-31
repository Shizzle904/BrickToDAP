/* The diagnostic report must not carry secrets or addresses. All values here are made up. */
#define _GNU_SOURCE
#include "diag.h"
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void rm_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            char sub[768];
            while ((de = readdir(d)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                snprintf(sub, sizeof sub, "%s/%s", path, de->d_name);
                rm_tree(sub);
            }
            closedir(d);
        }
        rmdir(path);
    } else {
        unlink(path);
    }
}

static void gone(const char *line, const char *secret) {
    char out[1024];
    DiagStats st = { 0, 0 };
    diag_redact(line, out, sizeof out, &st);
    if (strstr(out, secret)) {
        fprintf(stderr, "leaked: %s -> %s\n", line, out);
        abort();
    }
    assert(st.secrets + st.addresses > 0);
}

static void kept(const char *line) {
    char out[1024];
    DiagStats st = { 0, 0 };
    diag_redact(line, out, sizeof out, &st);
    if (strcmp(out, line) != 0) {
        fprintf(stderr, "changed: %s -> %s\n", line, out);
        abort();
    }
}

static void write_file(const char *root, const char *rel, const char *text) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", root, rel);
    FILE *f = fopen(path, "w");
    assert(f);
    fputs(text, f);
    fclose(f);
}

int main(void) {
    gone("password=hunter2", "hunter2");
    gone("psk=\"correct horse\"", "horse");
    gone("  \"AccessToken\": \"abc123\",", "abc123");
    gone("api_key: sk-zzzz", "sk-zzzz");
    gone("Authorization: Bearer qqqq", "qqqq");
    gone("ssid=MyHomeWifi", "MyHomeWifi");
    gone("GET http://media.example.com:8096/Items?k=1 failed", "example.com");
    gone("connect to 192.168.7.21:22", "192.168");
    gone("bt device AA:BB:CC:DD:EE:FF connected", "CC:DD");
    gone("/var/lib/bluetooth/AA_BB_CC_DD_EE_FF", "CC_DD");
    gone("addr fe80::1a2b:3c4d:5e6f:7a8b", "3c4d");
    gone("login someone@example.org ok", "someone");
    gone("peer brick.tail1234.ts.net up", "tail1234");
    gone("session 0123456789abcdef0123456789abcdef done", "0123456789abcdef");
    gone("[auth] token expired; retry token=myPass123", "myPass123");
    gone("bad psk, psk=mywifi99", "mywifi99");
    gone("invalid password for user; password=hunter2", "hunter2");
    gone("client ::ffff:192.0.2.55 connected", "0.2.55");
    gone("pw=supersecret", "supersecret");
    gone("user=alice", "alice");
    gone("req Bearer shorttok123 ok", "shorttok123");
    gone("hdr Basic dXNlcjpwYXNz ok", "dXNlcjpwYXNz");
    gone("tailscale up --authkey tskey-auth-123456", "tskey-auth-123456");
    gone("eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV_adQssw5c", "eyJzdWI");
    gone("peer box.home.arpa up", "home.arpa");

    kept("listening on 127.0.0.1");
    kept("12:34:56 engine started, rate=44100");
    kept("version 1.2.3");
    kept("usb_link_enabled=1");
    kept("/mnt/SDCARD/Apps/SonataBrick/cache/thumbs");
    kept("/mnt/SDCARD/Apps/SonataBrick/cache/very_long_directory_name_1234567890");

    char root[] = "/tmp/diagtestXXXXXX";
    assert(mkdtemp(root));
    char p[512];
    const char *dirs[] = { "System", "System/bricktodap", "Apps", "Apps/SonataBrick", "Apps/Kikoeru", "tmp" };
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        snprintf(p, sizeof p, "%s/%s", root, dirs[i]);
        assert(mkdir(p, 0755) == 0);
    }
    write_file(root, "System/bricktodap/led.conf", "mode=1\n");
    {
        char longline[1600];
        memset(longline, 'x', 1050);
        memcpy(longline, "token=", 6);
        memcpy(longline + 1020, "TAILSECRET99", 12);
        longline[1050] = '\n';
        longline[1051] = '\0';
        char buf[2048];
        snprintf(buf, sizeof buf, "token=topsecretvalue\nhost 10.1.2.3\n%safter=ok\n", longline);
        write_file(root, "Apps/SonataBrick/app.log", buf);
    }
    {
        char src[512], dst[512];
        snprintf(src, sizeof src, "%s/System/bricktodap/led.conf", root);
        snprintf(dst, sizeof dst, "%s/Apps/Kikoeru/app.log", root);
        assert(symlink(src, dst) == 0);
    }

    char out[512], text[4096];
    DiagStats st;
    assert(diag_export(root, root, 1700000000, out, sizeof out, &st) == 0);
    FILE *f = fopen(out, "r");
    assert(f);
    size_t n = fread(text, 1, sizeof text - 1, f);
    text[n] = '\0';
    fclose(f);
    assert(strstr(text, "mode=1"));
    assert(!strstr(text, "topsecretvalue") && !strstr(text, "10.1.2.3"));
    assert(!strstr(text, "TAILSECRET99"));
    assert(strstr(text, "[truncated]"));
    assert(strstr(text, "after=ok"));
    assert(!strstr(text, "Apps/Kikoeru/app.log")); /* symlink rejected */
    assert(st.secrets == 2 && st.addresses == 1);
    rm_tree(root);

    printf("test_diag: OK\n");
    return 0;
}
