#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

/* Host unit test for wifi_mgr: spins up a real local AF_UNIX SOCK_DGRAM fake wpa_supplicant. */
#include "wifi_mgr.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

typedef enum {
    SCEN_OK = 0,
    SCEN_WRONG_KEY,
    SCEN_ASSOC_REJECT,
    SCEN_CANCEL_HANG
} MockScenario;

typedef struct {
    int          fd;
    char         sock_path[108];
    pthread_t    thr;
    volatile int stop;

    pthread_mutex_t mu;
    struct sockaddr_un ev_peer;
    socklen_t    ev_peer_len;
    int          has_ev_peer;

    MockScenario scenario;
    int          wpa_state; /* 0=DISCONNECTED, 1=4WAY, 2=COMPLETED */
    char         cur_ssid[64];
    char         cur_ip[32];
    int          save_count;
    int          remove_count;
    int          set_net_count;
    int          select_count;
    int          bss_flush_count;
    int          scan_busy_left;
    int          last_net_id;
    int          delayed_ip;
    uint64_t     ip_ready_at_ms;
    char         scan_results[2048];
    char         list_networks[1024];
} MockWpa;

static MockWpa g_mw;

static uint64_t test_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void send_ev(const char *msg) {
    pthread_mutex_lock(&g_mw.mu);
    if (g_mw.has_ev_peer) {
        char buf[256];
        int n = snprintf(buf, sizeof(buf), "<3>%s", msg);
        if (n > 0) {
            (void)sendto(g_mw.fd, buf, (size_t)n, 0,
                         (struct sockaddr *)&g_mw.ev_peer, g_mw.ev_peer_len);
        }
    }
    pthread_mutex_unlock(&g_mw.mu);
}

static void reset_mock(MockScenario scen) {
    pthread_mutex_lock(&g_mw.mu);
    g_mw.scenario = scen;
    g_mw.wpa_state = 0;
    g_mw.cur_ssid[0] = '\0';
    g_mw.cur_ip[0] = '\0';
    g_mw.save_count = 0;
    g_mw.remove_count = 0;
    g_mw.set_net_count = 0;
    g_mw.select_count = 0;
    g_mw.bss_flush_count = 0;
    g_mw.scan_busy_left = 0;
    g_mw.last_net_id = -1;
    g_mw.delayed_ip = 0;
    g_mw.ip_ready_at_ms = 0;
    pthread_mutex_unlock(&g_mw.mu);
}

static void *mock_wpa_loop(void *arg) {
    (void)arg;
    char buf[1024];
    while (!g_mw.stop) {
        struct pollfd pfd = { g_mw.fd, POLLIN, 0 };
        if (poll(&pfd, 1, 20) <= 0) continue;

        struct sockaddr_un peer;
        socklen_t plen = sizeof(peer);
        ssize_t n = recvfrom(g_mw.fd, buf, sizeof(buf) - 1, 0,
                             (struct sockaddr *)&peer, &plen);
        if (n <= 0) continue;
        buf[n] = '\0';

        char reply[2048];
        reply[0] = '\0';

        if (strcmp(buf, "PING") == 0) {
            snprintf(reply, sizeof(reply), "PONG\n");
        } else if (strcmp(buf, "ATTACH") == 0) {
            pthread_mutex_lock(&g_mw.mu);
            g_mw.ev_peer = peer;
            g_mw.ev_peer_len = plen;
            g_mw.has_ev_peer = 1;
            pthread_mutex_unlock(&g_mw.mu);
            snprintf(reply, sizeof(reply), "OK\n");
        } else if (strcmp(buf, "DETACH") == 0) {
            pthread_mutex_lock(&g_mw.mu);
            g_mw.has_ev_peer = 0;
            pthread_mutex_unlock(&g_mw.mu);
            snprintf(reply, sizeof(reply), "OK\n");
        } else if (strcmp(buf, "STATUS") == 0) {
            pthread_mutex_lock(&g_mw.mu);
            if (g_mw.wpa_state == 2) {
                if (g_mw.delayed_ip && test_now_ms() >= g_mw.ip_ready_at_ms) {
                    snprintf(g_mw.cur_ip, sizeof(g_mw.cur_ip), "192.0.2.55");
                    g_mw.delayed_ip = 0;
                }
                if (g_mw.cur_ip[0]) {
                    snprintf(reply, sizeof(reply),
                             "wpa_state=COMPLETED\nssid=%s\nip_address=%s\nfreq=2462\n",
                             g_mw.cur_ssid, g_mw.cur_ip);
                } else {
                    snprintf(reply, sizeof(reply),
                             "wpa_state=COMPLETED\nssid=%s\nfreq=2462\n",
                             g_mw.cur_ssid);
                }
            } else if (g_mw.wpa_state == 1) {
                snprintf(reply, sizeof(reply), "wpa_state=4WAY_HANDSHAKE\n");
            } else {
                snprintf(reply, sizeof(reply), "wpa_state=DISCONNECTED\n");
            }
            pthread_mutex_unlock(&g_mw.mu);
        } else if (strcmp(buf, "SIGNAL_POLL") == 0) {
            snprintf(reply, sizeof(reply), "RSSI=-34\nFREQUENCY=2462\n");
        } else if (strcmp(buf, "BSS_FLUSH 0") == 0) {
            pthread_mutex_lock(&g_mw.mu);
            g_mw.bss_flush_count++;
            pthread_mutex_unlock(&g_mw.mu);
            snprintf(reply, sizeof(reply), "OK\n");
        } else if (strcmp(buf, "SCAN") == 0) {
            int busy = 0;
            pthread_mutex_lock(&g_mw.mu);
            if (g_mw.scan_busy_left > 0) {
                g_mw.scan_busy_left--;
                busy = 1;
            }
            pthread_mutex_unlock(&g_mw.mu);
            if (busy) {
                snprintf(reply, sizeof(reply), "FAIL-BUSY\n");
            } else {
                snprintf(reply, sizeof(reply), "OK\n");
                (void)sendto(g_mw.fd, reply, strlen(reply), 0, (struct sockaddr *)&peer, plen);
                send_ev("CTRL-EVENT-SCAN-RESULTS");
                continue;
            }
        } else if (strcmp(buf, "SCAN_RESULTS") == 0) {
            pthread_mutex_lock(&g_mw.mu);
            snprintf(reply, sizeof(reply), "%s", g_mw.scan_results);
            pthread_mutex_unlock(&g_mw.mu);
        } else if (strncmp(buf, "BSS ", 4) == 0) {
            if (strcmp(buf + 4, "aa:bb:cc:dd:ee:06") == 0) {
                /* Sample RSN IE from a WPA3-only AP (SAE + MFPC + MFPR) */
                snprintf(reply, sizeof(reply),
                         "bssid=aa:bb:cc:dd:ee:06\n"
                         "ie=30140100000fac040100000fac040100000fac08cc00\n"
                         "flags=[WPA2--CCMP][WPS][ESS]\n");
            } else {
                snprintf(reply, sizeof(reply), "FAIL\n");
            }
        } else if (strcmp(buf, "LIST_NETWORKS") == 0) {
            pthread_mutex_lock(&g_mw.mu);
            snprintf(reply, sizeof(reply), "%s", g_mw.list_networks);
            pthread_mutex_unlock(&g_mw.mu);
        } else if (strcmp(buf, "ADD_NETWORK") == 0) {
            pthread_mutex_lock(&g_mw.mu);
            g_mw.last_net_id = 5;
            pthread_mutex_unlock(&g_mw.mu);
            snprintf(reply, sizeof(reply), "5\n");
        } else if (strncmp(buf, "SET_NETWORK ", 12) == 0) {
            pthread_mutex_lock(&g_mw.mu);
            g_mw.set_net_count++;
            pthread_mutex_unlock(&g_mw.mu);
            if (strstr(buf, "ieee80211w") != NULL) {
                snprintf(reply, sizeof(reply), "FAIL\n");
            } else {
                snprintf(reply, sizeof(reply), "OK\n");
            }
        } else if (strncmp(buf, "ENABLE_NETWORK ", 15) == 0) {
            snprintf(reply, sizeof(reply), "OK\n");
        } else if (strncmp(buf, "SELECT_NETWORK ", 15) == 0) {
            pthread_mutex_lock(&g_mw.mu);
            g_mw.select_count++;
            g_mw.last_net_id = atoi(buf + 15);
            if (g_mw.last_net_id == 0) snprintf(g_mw.cur_ssid, sizeof(g_mw.cur_ssid), "SavedHome");
            else                       snprintf(g_mw.cur_ssid, sizeof(g_mw.cur_ssid), "TestNet");
            MockScenario sc = g_mw.scenario;
            pthread_mutex_unlock(&g_mw.mu);
            snprintf(reply, sizeof(reply), "OK\n");
            (void)sendto(g_mw.fd, reply, strlen(reply), 0, (struct sockaddr *)&peer, plen);
            if (sc == SCEN_OK) {
                pthread_mutex_lock(&g_mw.mu);
                g_mw.wpa_state = 1;
                pthread_mutex_unlock(&g_mw.mu);
                struct timespec ts = { 0, 80000000L };
                nanosleep(&ts, NULL);
                pthread_mutex_lock(&g_mw.mu);
                g_mw.wpa_state = 2;
                g_mw.delayed_ip = 1;
                g_mw.ip_ready_at_ms = test_now_ms() + 180ULL;
                pthread_mutex_unlock(&g_mw.mu);
                send_ev("CTRL-EVENT-CONNECTED - Connection to 00:11:22:33:44:55 completed");
            } else if (sc == SCEN_WRONG_KEY) {
                struct timespec ts = { 0, 40000000L };
                nanosleep(&ts, NULL);
                send_ev("CTRL-EVENT-SSID-TEMP-DISABLED id=5 ssid=\"TestNet\" auth_failures=1 duration=10 reason=WRONG_KEY");
            } else if (sc == SCEN_ASSOC_REJECT) {
                struct timespec ts = { 0, 40000000L };
                nanosleep(&ts, NULL);
                send_ev("CTRL-EVENT-ASSOC-REJECT status_code=1");
            }
            continue;
        } else if (strcmp(buf, "RECONNECT") == 0) {
            snprintf(reply, sizeof(reply), "OK\n");
        } else if (strcmp(buf, "SAVE_CONFIG") == 0) {
            pthread_mutex_lock(&g_mw.mu);
            g_mw.save_count++;
            pthread_mutex_unlock(&g_mw.mu);
            snprintf(reply, sizeof(reply), "OK\n");
        } else if (strncmp(buf, "REMOVE_NETWORK ", 15) == 0) {
            pthread_mutex_lock(&g_mw.mu);
            g_mw.remove_count++;
            pthread_mutex_unlock(&g_mw.mu);
            snprintf(reply, sizeof(reply), "OK\n");
        } else {
            snprintf(reply, sizeof(reply), "UNKNOWN COMMAND\n");
        }

        (void)sendto(g_mw.fd, reply, strlen(reply), 0, (struct sockaddr *)&peer, plen);
    }
    return NULL;
}

static uint32_t wait_event(uint32_t prev_seq, BtWifiSnapshot *out, int timeout_ms) {
    uint64_t deadline = test_now_ms() + (uint64_t)timeout_ms;
    while (test_now_ms() < deadline) {
        wifi_mgr_get_snapshot(out);
        if (out->event_seq != prev_seq) return out->event_seq;
        struct timespec ts = { 0, 20000000L };
        nanosleep(&ts, NULL);
    }
    wifi_mgr_get_snapshot(out);
    assert(out->event_seq != prev_seq);
    return out->event_seq;
}

static void test_flag_parsing(void) {
    BtWifiSec sec;
    int pmf, secured;

    wifi_parse_ap_flags("[ESS]", &sec, &pmf, &secured);
    assert(sec == BT_WIFI_SEC_OPEN && pmf == 0 && secured == 0);

    wifi_parse_ap_flags("[WPA2-PSK-CCMP][ESS]", &sec, &pmf, &secured);
    assert(sec == BT_WIFI_SEC_WPA2 && pmf == 0 && secured == 1);

    wifi_parse_ap_flags("[WPA2-PSK+SAE-CCMP][ESS]", &sec, &pmf, &secured);
    assert(sec == BT_WIFI_SEC_WPA2_WPA3 && pmf == 0 && secured == 1);

    wifi_parse_ap_flags("[WPA2-SAE-CCMP][MFPR][ESS]", &sec, &pmf, &secured);
    assert(sec == BT_WIFI_SEC_WPA3_ONLY && pmf == 1 && secured == 1);

    wifi_parse_ap_flags("[WPA2-PSK-CCMP][MFPR][ESS]", &sec, &pmf, &secured);
    assert(sec == BT_WIFI_SEC_WPA2 && pmf == 1 && secured == 1);

    wifi_parse_ap_flags("[WPA2-EAP-CCMP][ESS]", &sec, &pmf, &secured);
    assert(sec == BT_WIFI_SEC_EAP && secured == 1);

    wifi_parse_ap_flags("[WEP][ESS]", &sec, &pmf, &secured);
    assert(sec == BT_WIFI_SEC_WEP && secured == 1);

    /* wpa_supplicant v2.6 prints unknown AKM (SAE/OWE) as empty string -> "[WPA2--CCMP]" */
    wifi_parse_ap_flags("[WPA2--CCMP][WPS][ESS]", &sec, &pmf, &secured);
    assert(sec == BT_WIFI_SEC_WPA3_ONLY && secured == 1);

    /* Sample RSN IE: CCMP + AKM 00-0f-ac:08 (SAE) + caps 0x00cc (MFPC+MFPR) */
    assert(wifi_parse_rsn_ie("30140100000fac040100000fac040100000fac08cc00", &sec, &pmf, &secured) == 1);
    assert(sec == BT_WIFI_SEC_WPA3_ONLY && pmf == 1 && secured == 1);

    /* Mixed WPA2/WPA3 (PSK 02 + SAE 08, caps 0x008c = MFPC only, not required) */
    assert(wifi_parse_rsn_ie("30180100000fac040100000fac040200000fac02000fac088c00", &sec, &pmf, &secured) == 1);
    assert(sec == BT_WIFI_SEC_WPA2_WPA3 && pmf == 0 && secured == 1);

    /* Standard WPA2-PSK (PSK 02, caps 0x008c = MFPC only) */
    assert(wifi_parse_rsn_ie("30140100000fac040100000fac040100000fac028c00", &sec, &pmf, &secured) == 1);
    assert(sec == BT_WIFI_SEC_WPA2 && pmf == 0 && secured == 1);
}

int main(void) {
    test_flag_parsing();

    mkdir(BT_WIFI_CTRL_DIR, 0755);
    memset(&g_mw, 0, sizeof(g_mw));
    pthread_mutex_init(&g_mw.mu, NULL);
    snprintf(g_mw.sock_path, sizeof(g_mw.sock_path), "%s/%s", BT_WIFI_CTRL_DIR, BT_WIFI_IFACE);
    unlink(g_mw.sock_path);

    g_mw.fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert(g_mw.fd >= 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", g_mw.sock_path);
    assert(bind(g_mw.fd, (struct sockaddr *)&sa, sizeof(sa)) == 0);

    snprintf(g_mw.list_networks, sizeof(g_mw.list_networks),
             "network id / ssid / bssid / flags\n"
             "0\tSavedHome\tany\t[CURRENT]\n");
    /* Duplicate SSID with WPA3-only weak BSSID + compatible stronger BSSID */
    snprintf(g_mw.scan_results, sizeof(g_mw.scan_results),
             "bssid / frequency / signal level / flags / ssid\n"
             "aa:bb:cc:dd:ee:01\t2412\t-30\t[WPA2-SAE-CCMP][MFPR][ESS]\tWiFi7Only\n"
             "aa:bb:cc:dd:ee:02\t2437\t-45\t[WPA2-PSK-CCMP][ESS]\tSavedHome\n"
             "aa:bb:cc:dd:ee:03\t2437\t-20\t[WPA2-SAE-CCMP][MFPR][ESS]\tMixedNet\n"
             "aa:bb:cc:dd:ee:04\t2462\t-60\t[WPA2-PSK+SAE-CCMP][ESS]\tMixedNet\n"
             "aa:bb:cc:dd:ee:05\t2462\t-50\t[ESS]\tOpenCafe\n"
             "aa:bb:cc:dd:ee:06\t2412\t-34\t[WPA2--CCMP][WPS][ESS]\tDemoWiFi7\n");

    assert(pthread_create(&g_mw.thr, NULL, mock_wpa_loop, NULL) == 0);

    wifi_mgr_init();
    BtWifiSnapshot snap;
    wifi_mgr_get_snapshot(&snap);
    uint32_t seq = snap.event_seq;

    /* 1. Scan & dedup preference + saved flag */
    wifi_mgr_scan_async();
    seq = wait_event(seq, &snap, 3000);
    assert(snap.event_kind == BT_WIFI_EV_SCAN_DONE);
    assert(snap.ap_count == 5);
    assert(strcmp(snap.aps[0].ssid, "SavedHome") == 0 && snap.aps[0].saved == 1 && snap.aps[0].saved_id == 0);
    int found_mixed = 0, found_v7 = 0;
    for (int i = 0; i < snap.ap_count; i++) {
        if (strcmp(snap.aps[i].ssid, "MixedNet") == 0) {
            found_mixed = 1;
            assert(snap.aps[i].sec == BT_WIFI_SEC_WPA2_WPA3 && snap.aps[i].pmf_required == 0);
        } else if (strcmp(snap.aps[i].ssid, "DemoWiFi7") == 0) {
            found_v7 = 1;
            assert(snap.aps[i].sec == BT_WIFI_SEC_WPA3_ONLY && snap.aps[i].pmf_required == 1 && snap.aps[i].secured == 1);
        }
    }
    assert(found_mixed && found_v7);

    /* 1b. Manual rescan flushes BSS cache, discards stale scan event, retries FAIL-BUSY, picks up new AP */
    reset_mock(SCEN_OK);
    pthread_mutex_lock(&g_mw.mu);
    g_mw.scan_busy_left = 2;
    snprintf(g_mw.scan_results, sizeof(g_mw.scan_results),
             "bssid / frequency / signal level / flags / ssid\n"
             "aa:bb:cc:dd:ee:06\t2412\t-34\t[WPA2-PSK+SAE-CCMP][ESS]\tDemoWiFi7_Mix\n");
    pthread_mutex_unlock(&g_mw.mu);
    send_ev("CTRL-EVENT-SCAN-RESULTS"); /* stale event before scan starts */
    wifi_mgr_scan_async();
    uint64_t s1b_dl = test_now_ms() + 4000ULL;
    while (test_now_ms() < s1b_dl) {
        seq = wait_event(seq, &snap, 4000);
        if (g_mw.bss_flush_count == 1 && snap.event_kind == BT_WIFI_EV_SCAN_DONE &&
            snap.ap_count == 1 && strcmp(snap.aps[0].ssid, "DemoWiFi7_Mix") == 0) {
            break;
        }
    }
    assert(snap.event_kind == BT_WIFI_EV_SCAN_DONE);
    assert(g_mw.bss_flush_count == 1);
    assert(snap.ap_count == 1 && strcmp(snap.aps[0].ssid, "DemoWiFi7_Mix") == 0);

    /* 2. Normal connect verifies L2 + DHCP before SAVE_CONFIG */
    reset_mock(SCEN_OK);
    wifi_mgr_connect_async("TestNet", "secret123", -1, BT_WIFI_SEC_WPA2, 0);
    seq = wait_event(seq, &snap, 4000);
    assert(snap.event_kind == BT_WIFI_EV_CONNECTED);
    assert(strcmp(snap.event_ip, "192.0.2.55") == 0);
    assert(g_mw.save_count == 1 && g_mw.set_net_count > 0);

    /* 3. Saved network direct connect skips SET_NETWORK */
    reset_mock(SCEN_OK);
    wifi_mgr_connect_async("SavedHome", "", 0, BT_WIFI_SEC_WPA2, 0);
    seq = wait_event(seq, &snap, 4000);
    assert(snap.event_kind == BT_WIFI_EV_CONNECTED);
    assert(g_mw.set_net_count == 0 && g_mw.select_count == 1);

    /* 4. Wrong password fails honestly, removes temp network, never calls SAVE_CONFIG */
    reset_mock(SCEN_WRONG_KEY);
    wifi_mgr_connect_async("TestNet", "badpass123", -1, BT_WIFI_SEC_WPA2, 0);
    seq = wait_event(seq, &snap, 3000);
    assert(snap.event_kind == BT_WIFI_EV_FAILED);
    assert(snap.event_err == BT_WIFI_ERR_WRONG_PASSWORD);
    assert(g_mw.remove_count == 1 && g_mw.save_count == 0);

    /* 5. Pure WPA3 / PMF-required rejected immediately without touching wpa_supplicant */
    reset_mock(SCEN_OK);
    wifi_mgr_connect_async("WiFi7Only", "12345678", -1, BT_WIFI_SEC_WPA3_ONLY, 1);
    seq = wait_event(seq, &snap, 2000);
    assert(snap.event_kind == BT_WIFI_EV_FAILED && snap.event_err == BT_WIFI_ERR_UNSUPPORTED_WPA3);
    assert(g_mw.select_count == 0);

    reset_mock(SCEN_OK);
    wifi_mgr_connect_async("PmfNet", "12345678", -1, BT_WIFI_SEC_WPA2, 1);
    seq = wait_event(seq, &snap, 2000);
    assert(snap.event_kind == BT_WIFI_EV_FAILED && snap.event_err == BT_WIFI_ERR_PMF_REQUIRED);
    assert(g_mw.select_count == 0);

    /* 6. Association rejection */
    reset_mock(SCEN_ASSOC_REJECT);
    wifi_mgr_connect_async("TestNet", "secret123", -1, BT_WIFI_SEC_WPA2, 0);
    seq = wait_event(seq, &snap, 3000);
    assert(snap.event_kind == BT_WIFI_EV_FAILED && snap.event_err == BT_WIFI_ERR_ASSOC_REJECTED);
    assert(g_mw.remove_count == 1 && g_mw.save_count == 0);

    /* 7. Cancel in-flight connect */
    reset_mock(SCEN_CANCEL_HANG);
    wifi_mgr_connect_async("TestNet", "secret123", -1, BT_WIFI_SEC_WPA2, 0);
    struct timespec ts = { 0, 120000000L };
    nanosleep(&ts, NULL);
    wifi_mgr_cancel_async();
    uint64_t dl = test_now_ms() + 2000ULL;
    while (test_now_ms() < dl) {
        wifi_mgr_get_snapshot(&snap);
        if (snap.phase == BT_WIFI_IDLE && snap.last_err == BT_WIFI_ERR_CANCELLED) break;
        struct timespec s2 = { 0, 20000000L };
        nanosleep(&s2, NULL);
    }
    assert(snap.phase == BT_WIFI_IDLE && snap.last_err == BT_WIFI_ERR_CANCELLED);
    assert(g_mw.remove_count == 1 && g_mw.save_count == 0);

    wifi_mgr_shutdown();
    g_mw.stop = 1;
    (void)pthread_join(g_mw.thr, NULL);
    close(g_mw.fd);
    unlink(g_mw.sock_path);
    rmdir(BT_WIFI_CTRL_DIR);
    pthread_mutex_destroy(&g_mw.mu);

    puts("test_wifi_mgr: OK");
    return 0;
}
