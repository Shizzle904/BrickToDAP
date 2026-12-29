#define _GNU_SOURCE
#include "bt_hid.h"
#include "hid_desc.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef BRICK_GAMEPAD_MOCK_BT
#include <dlfcn.h>
#endif

/* ---------------- Pure HIDP Protocol & Parser Layer ---------------- */

size_t bt_hidp_wrap_input(const PadHidPacket *pkt, uint8_t *out, size_t out_cap) {
    if (!pkt || !out || pkt->len == 0 || pkt->len + 1u > out_cap) return 0;
    out[0] = (uint8_t)(HIDP_TRANS_DATA | HIDP_DATA_RTYPE_INPUT); /* 0xA1 */
    memcpy(out + 1, pkt->data, pkt->len);
    return pkt->len + 1u;
}

int bt_hidp_handle_ctrl(const uint8_t *in, size_t in_len,
                        const PadHidPacket last_reports[3],
                        uint8_t *out, size_t out_cap, size_t *out_len,
                        int *out_unplug) {
    if (out_len)    *out_len = 0;
    if (out_unplug) *out_unplug = 0;
    if (!in || in_len == 0 || !out || out_cap < 2u) return -1;

    uint8_t hdr   = in[0];
    uint8_t trans = (uint8_t)(hdr & 0xF0u);
    uint8_t param = (uint8_t)(hdr & 0x0Fu);

    switch (trans) {
    case HIDP_TRANS_HANDSHAKE:
        return 0;

    case HIDP_TRANS_HID_CONTROL:
        if (param == HIDP_CTRL_VIRTUAL_UNPLUG) {
            if (out_unplug) *out_unplug = 1;
        }
        return 0;

    case HIDP_TRANS_GET_REPORT: {
        uint8_t rtype = (uint8_t)(param & 0x03u);
        if (rtype != HIDP_DATA_RTYPE_INPUT) {
            out[0] = (uint8_t)(HIDP_TRANS_HANDSHAKE | HIDP_HSHK_ERR_UNSUPP);
            if (out_len) *out_len = 1u;
            return 0;
        }
        uint8_t rid = (in_len >= 2u) ? in[1] : HID_RPT_ID_GAMEPAD;
        if (rid < 1u || rid > 3u || !last_reports) {
            out[0] = (uint8_t)(HIDP_TRANS_HANDSHAKE | HIDP_HSHK_ERR_INVALID_ID);
            if (out_len) *out_len = 1u;
            return 0;
        }
        const PadHidPacket *rp = &last_reports[rid - 1u];
        size_t need = hid_report_len(rid);
        if (rp->len == need && need + 1u <= out_cap) {
            size_t n = bt_hidp_wrap_input(rp, out, out_cap);
            if (out_len) *out_len = n;
        } else if (need > 0 && need + 1u <= out_cap) {
            out[0] = (uint8_t)(HIDP_TRANS_DATA | HIDP_DATA_RTYPE_INPUT);
            memset(out + 1, 0, need);
            out[1] = rid;
            if (rid == HID_RPT_ID_GAMEPAD) out[4] = 8u; /* Hat centered */
            if (out_len) *out_len = need + 1u;
        } else {
            out[0] = (uint8_t)(HIDP_TRANS_HANDSHAKE | HIDP_HSHK_ERR_INVALID_P);
            if (out_len) *out_len = 1u;
        }
        return 0;
    }

    case HIDP_TRANS_SET_REPORT:
    case HIDP_TRANS_SET_PROTOCOL:
    case HIDP_TRANS_SET_IDLE:
        out[0] = (uint8_t)(HIDP_TRANS_HANDSHAKE | HIDP_HSHK_SUCCESSFUL);
        if (out_len) *out_len = 1u;
        return 0;

    case HIDP_TRANS_GET_PROTOCOL:
        out[0] = (uint8_t)(HIDP_TRANS_DATA | 0x00u);
        out[1] = 0x01u; /* Report Protocol */
        if (out_len) *out_len = 2u;
        return 0;

    case HIDP_TRANS_GET_IDLE:
        out[0] = (uint8_t)(HIDP_TRANS_DATA | 0x00u);
        out[1] = 0x00u; /* Indefinite */
        if (out_len) *out_len = 2u;
        return 0;

    default:
        out[0] = (uint8_t)(HIDP_TRANS_HANDSHAKE | HIDP_HSHK_ERR_UNSUPP);
        if (out_len) *out_len = 1u;
        return 0;
    }
}

int bt_hid_retry_delay_s(int attempt) {
    static const int first[] = { 2, 3, 5, 10, 15 };
    if (attempt < 0 || attempt >= 24) return -1;   /* about ten minutes in all */
    return attempt < 5 ? first[attempt] : 30;
}

/* A host that closes the link itself shows up as ECONNRESET; anything else was not asked for. */
int bt_hid_drop_is_retryable(int err) {
    return err != ECONNRESET;
}

int bt_mac_is_valid(const char *mac) {
    if (!mac || strlen(mac) != 17u) return 0;
    for (int i = 0; i < 17; i++) {
        if ((i % 3) == 2) {
            if (mac[i] != ':') return 0;
        } else {
            if (!isxdigit((unsigned char)mac[i])) return 0;
        }
    }
    return 1;
}

int bt_parse_paired_devices(const char *text, BtPairedHost *out, int max_n) {
    if (!text || !out || max_n <= 0) return 0;
    int count = 0;
    const char *p = text;
    while (*p && count < max_n) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) len--;

        if (len >= 24 && strncmp(p, "Device ", 7) == 0) {
            char mac[18];
            memcpy(mac, p + 7, 17);
            mac[17] = '\0';
            for (int i = 0; i < 17; i++) mac[i] = (char)toupper((unsigned char)mac[i]);
            if (bt_mac_is_valid(mac)) {
                int dup = 0;
                for (int j = 0; j < count; j++) {
                    if (strcmp(out[j].mac, mac) == 0) { dup = 1; break; }
                }
                if (!dup) {
                    snprintf(out[count].mac, sizeof(out[count].mac), "%s", mac);
                    const char *name = p + 24;
                    size_t nlen = len > 24 ? len - 24 : 0;
                    while (nlen > 0 && (*name == ' ' || *name == '\t')) { name++; nlen--; }
                    if (nlen == 0) {
                        snprintf(out[count].name, sizeof(out[count].name), "%s", mac);
                    } else {
                        if (nlen >= sizeof(out[count].name)) nlen = sizeof(out[count].name) - 1u;
                        memcpy(out[count].name, name, nlen);
                        out[count].name[nlen] = '\0';
                    }
                    count++;
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return count;
}

/* ---------------- Runtime L2CAP + dlopen(libdbus-1) Server ---------------- */

#ifndef BRICK_GAMEPAD_MOCK_BT

/* Standard Linux BlueZ L2CAP ABI (zero libbluetooth-dev header dependency). */
#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH   31
#endif
#ifndef BTPROTO_L2CAP
#define BTPROTO_L2CAP  0
#endif
#ifndef SOL_L2CAP
#define SOL_L2CAP      6
#endif
#ifndef L2CAP_LM
#define L2CAP_LM       0x03
#endif
#ifndef BTPROTO_HCI
#define BTPROTO_HCI    1
#endif
#define L2CAP_CONNINFO_OPT 0x02
#define L2CAP_PSM_HID_CTRL 0x0011u
#define L2CAP_PSM_HID_INTR 0x0013u

typedef struct {
    uint8_t b[6];
} BrickBdAddr;

struct brick_sockaddr_l2 {
    sa_family_t l2_family;
    uint16_t    l2_psm;        /* little-endian on aarch64/x86_64 */
    BrickBdAddr l2_bdaddr;
    uint16_t    l2_cid;
    uint8_t     l2_bdaddr_type;
};

static uint16_t htobs16(uint16_t v) { return v; } /* LE host (aarch64 / x86_64) */

static void bdaddr_to_str(const BrickBdAddr *ba, char out[18]) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             ba->b[5], ba->b[4], ba->b[3], ba->b[2], ba->b[1], ba->b[0]);
}

static int str_to_bdaddr(const char *s, BrickBdAddr *ba) {
    unsigned int v[6];
    if (!bt_mac_is_valid(s)) return -1;
    if (sscanf(s, "%02x:%02x:%02x:%02x:%02x:%02x",
               &v[5], &v[4], &v[3], &v[2], &v[1], &v[0]) != 6) return -1;
    for (int i = 0; i < 6; i++) ba->b[i] = (uint8_t)v[i];
    return 0;
}

/* Minimal libdbus-1.so.3 runtime bindings (zero dbus/dbus.h header dependency). */
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage    DBusMessage;
typedef uint32_t              dbus_bool_t;

typedef struct {
    const char *name;
    const char *message;
    uint64_t    pad[16];
} DbusErrBuf;

typedef struct {
    void *dummy[24];
} DbusIterBuf;

typedef int (*DbusObjMsgFn)(DBusConnection *conn, DBusMessage *msg, void *user_data);
typedef void (*DbusObjUnregFn)(DBusConnection *conn, void *user_data);

typedef struct {
    DbusObjUnregFn unregister_function;
    DbusObjMsgFn   message_function;
    void          *internal_pad[4];
} DbusObjVTable;

enum {
    DBUS_BUS_SYSTEM_ID        = 1,
    DBUS_HANDLER_HANDLED      = 0,
    DBUS_HANDLER_NOT_HANDLED  = 1,
    DBUS_MSG_METHOD_CALL      = 1
};

typedef struct {
    void *dl;
    void            (*error_init)(DbusErrBuf *);
    void            (*error_free)(DbusErrBuf *);
    dbus_bool_t     (*error_is_set)(const DbusErrBuf *);
    DBusConnection *(*bus_get)(int, DbusErrBuf *);
    void            (*connection_unref)(DBusConnection *);
    dbus_bool_t     (*connection_register_object_path)(DBusConnection *, const char *, const DbusObjVTable *, void *);
    dbus_bool_t     (*connection_unregister_object_path)(DBusConnection *, const char *);
    DBusMessage    *(*connection_send_with_reply_and_block)(DBusConnection *, DBusMessage *, int, DbusErrBuf *);
    dbus_bool_t     (*connection_send)(DBusConnection *, DBusMessage *, uint32_t *);
    void            (*connection_flush)(DBusConnection *);
    dbus_bool_t     (*connection_read_write_dispatch)(DBusConnection *, int);
    dbus_bool_t     (*connection_get_unix_fd)(DBusConnection *, int *);
    int             (*connection_get_dispatch_status)(DBusConnection *);
    DBusMessage    *(*message_new_method_call)(const char *, const char *, const char *, const char *);
    DBusMessage    *(*message_new_method_return)(DBusMessage *);
    void            (*message_unref)(DBusMessage *);
    int             (*message_get_type)(DBusMessage *);
    const char     *(*message_get_member)(DBusMessage *);
    void            (*message_iter_init_append)(DBusMessage *, DbusIterBuf *);
    dbus_bool_t     (*message_iter_append_basic)(DbusIterBuf *, int, const void *);
    dbus_bool_t     (*message_iter_open_container)(DbusIterBuf *, int, const char *, DbusIterBuf *);
    dbus_bool_t     (*message_iter_close_container)(DbusIterBuf *, DbusIterBuf *);
} DbusApi;

static DbusApi s_dbus;

static int dbus_api_load(void) {
    if (s_dbus.dl) return 0;
    s_dbus.dl = dlopen("libdbus-1.so.3", RTLD_LAZY | RTLD_LOCAL);
    if (!s_dbus.dl) s_dbus.dl = dlopen("libdbus-1.so", RTLD_LAZY | RTLD_LOCAL);
    if (!s_dbus.dl) return -1;
#define LOAD_SYM(field, name) do { \
    *(void **)(&s_dbus.field) = dlsym(s_dbus.dl, name); \
    if (!s_dbus.field) { dlclose(s_dbus.dl); memset(&s_dbus, 0, sizeof(s_dbus)); return -1; } \
} while (0)
    LOAD_SYM(error_init,                           "dbus_error_init");
    LOAD_SYM(error_free,                           "dbus_error_free");
    LOAD_SYM(error_is_set,                         "dbus_error_is_set");
    LOAD_SYM(bus_get,                              "dbus_bus_get");
    LOAD_SYM(connection_unref,                     "dbus_connection_unref");
    LOAD_SYM(connection_register_object_path,      "dbus_connection_register_object_path");
    LOAD_SYM(connection_unregister_object_path,    "dbus_connection_unregister_object_path");
    LOAD_SYM(connection_send_with_reply_and_block, "dbus_connection_send_with_reply_and_block");
    LOAD_SYM(connection_send,                      "dbus_connection_send");
    LOAD_SYM(connection_flush,                     "dbus_connection_flush");
    LOAD_SYM(connection_read_write_dispatch,       "dbus_connection_read_write_dispatch");
    LOAD_SYM(message_new_method_call,              "dbus_message_new_method_call");
    LOAD_SYM(message_new_method_return,            "dbus_message_new_method_return");
    LOAD_SYM(message_unref,                        "dbus_message_unref");
    LOAD_SYM(message_get_type,                     "dbus_message_get_type");
    LOAD_SYM(message_get_member,                   "dbus_message_get_member");
    LOAD_SYM(message_iter_init_append,             "dbus_message_iter_init_append");
    LOAD_SYM(message_iter_append_basic,            "dbus_message_iter_append_basic");
    LOAD_SYM(message_iter_open_container,          "dbus_message_iter_open_container");
    LOAD_SYM(message_iter_close_container,         "dbus_message_iter_close_container");
#undef LOAD_SYM
    /* Optional: enables event-driven poll() instead of periodic polling. */
    *(void **)(&s_dbus.connection_get_unix_fd) = dlsym(s_dbus.dl, "dbus_connection_get_unix_fd");
    *(void **)(&s_dbus.connection_get_dispatch_status) = dlsym(s_dbus.dl, "dbus_connection_get_dispatch_status");
    return 0;
}

static void dbus_dict_add_str(DbusIterBuf *dict, const char *k, const char *v) {
    DbusIterBuf entry, var;
    s_dbus.message_iter_open_container(dict, 'e', NULL, &entry);
    s_dbus.message_iter_append_basic(&entry, 's', &k);
    s_dbus.message_iter_open_container(&entry, 'v', "s", &var);
    s_dbus.message_iter_append_basic(&var, 's', &v);
    s_dbus.message_iter_close_container(&entry, &var);
    s_dbus.message_iter_close_container(dict, &entry);
}

static void dbus_dict_add_bool(DbusIterBuf *dict, const char *k, dbus_bool_t v) {
    DbusIterBuf entry, var;
    s_dbus.message_iter_open_container(dict, 'e', NULL, &entry);
    s_dbus.message_iter_append_basic(&entry, 's', &k);
    s_dbus.message_iter_open_container(&entry, 'v', "b", &var);
    s_dbus.message_iter_append_basic(&var, 'b', &v);
    s_dbus.message_iter_close_container(&entry, &var);
    s_dbus.message_iter_close_container(dict, &entry);
}

/* Auto-accept pairing agent (NoInputNoOutput) and Profile1 stub responder */
static int on_dbus_obj_msg(DBusConnection *conn, DBusMessage *msg, void *user_data) {
    (void)user_data;
    if (s_dbus.message_get_type(msg) != DBUS_MSG_METHOD_CALL) return DBUS_HANDLER_NOT_HANDLED;
    const char *member = s_dbus.message_get_member(msg);
    if (!member) return DBUS_HANDLER_NOT_HANDLED;

    /* Empty method_return accepts AuthorizeService / RequestConfirmation / RequestAuthorization / Release */
    if (strcmp(member, "RequestConfirmation") == 0 ||
        strcmp(member, "RequestAuthorization") == 0 ||
        strcmp(member, "AuthorizeService") == 0 ||
        strcmp(member, "Release") == 0 ||
        strcmp(member, "Cancel") == 0 ||
        strcmp(member, "NewConnection") == 0 ||
        strcmp(member, "RequestDisconnection") == 0) {
        DBusMessage *rep = s_dbus.message_new_method_return(msg);
        if (rep) {
            s_dbus.connection_send(conn, rep, NULL);
            s_dbus.connection_flush(conn);
            s_dbus.message_unref(rep);
        }
        return DBUS_HANDLER_HANDLED;
    }
    return DBUS_HANDLER_NOT_HANDLED;
}

static int dbus_register_hid_and_agent(DBusConnection *conn, const char *bt_name) {
    static const char *k_prof_path  = "/org/brickgamepad/hid";
    static const char *k_agent_path = "/org/brickgamepad/agent";
    static const char *k_hid_uuid   = "00001124-0000-1000-8000-00805f9b34fb";
    static const char *k_cap        = "NoInputNoOutput";

    DbusObjVTable vt;
    memset(&vt, 0, sizeof(vt));
    vt.message_function = on_dbus_obj_msg;
    s_dbus.connection_register_object_path(conn, k_prof_path, &vt, NULL);
    s_dbus.connection_register_object_path(conn, k_agent_path, &vt, NULL);

    /* 1. RegisterProfile with composite HID SDP record */
    char xml[4096];
    if (hid_sdp_build_xml(bt_name, HID_DEFAULT_VID, HID_DEFAULT_PID, xml, sizeof(xml)) == 0) {
        return -1;
    }
    DBusMessage *m = s_dbus.message_new_method_call(
        "org.bluez", "/org/bluez", "org.bluez.ProfileManager1", "RegisterProfile");
    if (!m) return -1;
    DbusIterBuf it, dict;
    s_dbus.message_iter_init_append(m, &it);
    s_dbus.message_iter_append_basic(&it, 'o', &k_prof_path);
    s_dbus.message_iter_append_basic(&it, 's', &k_hid_uuid);
    s_dbus.message_iter_open_container(&it, 'a', "{sv}", &dict);
    dbus_dict_add_str(&dict, "Name", bt_name && bt_name[0] ? bt_name : "BrickGamepad");
    dbus_dict_add_str(&dict, "Role", "server");
    dbus_dict_add_bool(&dict, "RequireAuthentication", 0);
    dbus_dict_add_bool(&dict, "RequireAuthorization", 0);
    dbus_dict_add_bool(&dict, "AutoConnect", 1);
    dbus_dict_add_str(&dict, "ServiceRecord", xml);
    s_dbus.message_iter_close_container(&it, &dict);

    DbusErrBuf err;
    s_dbus.error_init(&err);
    DBusMessage *rep = s_dbus.connection_send_with_reply_and_block(conn, m, 3000, &err);
    s_dbus.message_unref(m);
    if (rep) s_dbus.message_unref(rep);
    int prof_err = s_dbus.error_is_set(&err) ? 1 : 0;
    s_dbus.error_free(&err);
    if (prof_err) return -2;

    /* 2. RegisterAgent + RequestDefaultAgent (best-effort) */
    m = s_dbus.message_new_method_call(
        "org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RegisterAgent");
    if (m) {
        s_dbus.message_iter_init_append(m, &it);
        s_dbus.message_iter_append_basic(&it, 'o', &k_agent_path);
        s_dbus.message_iter_append_basic(&it, 's', &k_cap);
        s_dbus.error_init(&err);
        rep = s_dbus.connection_send_with_reply_and_block(conn, m, 2000, &err);
        s_dbus.message_unref(m);
        if (rep) s_dbus.message_unref(rep);
        s_dbus.error_free(&err);
    }
    m = s_dbus.message_new_method_call(
        "org.bluez", "/org/bluez", "org.bluez.AgentManager1", "RequestDefaultAgent");
    if (m) {
        s_dbus.message_iter_init_append(m, &it);
        s_dbus.message_iter_append_basic(&it, 'o', &k_agent_path);
        s_dbus.error_init(&err);
        rep = s_dbus.connection_send_with_reply_and_block(conn, m, 2000, &err);
        s_dbus.message_unref(m);
        if (rep) s_dbus.message_unref(rep);
        s_dbus.error_free(&err);
    }
    return 0;
}

static void dbus_unregister_hid_and_agent(DBusConnection *conn) {
    if (!conn || !s_dbus.dl) return;
    static const char *k_prof_path  = "/org/brickgamepad/hid";
    static const char *k_agent_path = "/org/brickgamepad/agent";
    DbusIterBuf it;
    DbusErrBuf err;

    DBusMessage *m = s_dbus.message_new_method_call(
        "org.bluez", "/org/bluez", "org.bluez.ProfileManager1", "UnregisterProfile");
    if (m) {
        s_dbus.message_iter_init_append(m, &it);
        s_dbus.message_iter_append_basic(&it, 'o', &k_prof_path);
        s_dbus.error_init(&err);
        DBusMessage *rep = s_dbus.connection_send_with_reply_and_block(conn, m, 1500, &err);
        s_dbus.message_unref(m);
        if (rep) s_dbus.message_unref(rep);
        s_dbus.error_free(&err);
    }
    m = s_dbus.message_new_method_call(
        "org.bluez", "/org/bluez", "org.bluez.AgentManager1", "UnregisterAgent");
    if (m) {
        s_dbus.message_iter_init_append(m, &it);
        s_dbus.message_iter_append_basic(&it, 'o', &k_agent_path);
        s_dbus.error_init(&err);
        DBusMessage *rep = s_dbus.connection_send_with_reply_and_block(conn, m, 1500, &err);
        s_dbus.message_unref(m);
        if (rep) s_dbus.message_unref(rep);
        s_dbus.error_free(&err);
    }
    s_dbus.connection_unregister_object_path(conn, k_prof_path);
    s_dbus.connection_unregister_object_path(conn, k_agent_path);
}

/* ---------------- Server Thread State ---------------- */

enum {
    CMD_NONE = 0,
    CMD_DISCOVERABLE_ON,
    CMD_DISCOVERABLE_OFF,
    CMD_CONNECT,
    CMD_DISCONNECT,
    CMD_FORGET,
    CMD_REFRESH_PAIRED
};

static struct {
    pthread_mutex_t mu;
    pthread_t       thr;
    int             running;
    int             quit;
    int             wake_pipe[2];
    int             notify_fd;
    char            bt_name[32];
    int             tx_fd;   /* Interrupt channel published to bt_hid_send_report, -1 = none */

    /* Pending latest report per Report ID (coalesced so rapid presses never queue stale frames) */
    PadHidPacket    last_rpt[3];
    int             dirty_rpt[3];

    /* Pending control command */
    int             cmd;
    int             cmd_arg_int;
    char            cmd_arg_mac[18];

    BtHidStatus     st;
} s_srv = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .wake_pipe = { -1, -1 },
    .notify_fd = -1,
    .tx_fd = -1
};

static void wake_server(void) {
    if (s_srv.wake_pipe[1] >= 0) {
        uint8_t b = 1;
        ssize_t r = write(s_srv.wake_pipe[1], &b, 1);
        (void)r;
    }
}

static void notify_ui(void) {
    pthread_mutex_lock(&s_srv.mu);
    int fd = s_srv.notify_fd;
    pthread_mutex_unlock(&s_srv.mu);
    if (fd >= 0) {
        ssize_t r = write(fd, "", 1);
        (void)r;
    }
}

/* Caller holds s_srv.mu. Sends slot r now; leaves it dirty for the server thread if the
 * link is congested. Never blocks. */
static void send_slot_locked(int r) {
    if (s_srv.tx_fd < 0) return;
    uint8_t frame[HID_RPT_MAX_LEN + 2u];
    size_t flen = bt_hidp_wrap_input(&s_srv.last_rpt[r], frame, sizeof(frame));
    s_srv.dirty_rpt[r] = 0;
    if (flen == 0) return;
    ssize_t w = send(s_srv.tx_fd, frame, flen, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (w == (ssize_t)flen) {
        s_srv.st.tx_reports++;
    } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        s_srv.dirty_rpt[r] = 1;
        s_srv.st.tx_dropped++;
    }
    /* Other errors: the server thread sees POLLERR/POLLHUP and closes the link. */
}

/* Keep this ACL link out of sniff/hold/park: a sniffing link only carries HID reports once per
 * sniff interval (tens of ms). Both settings are per connection and vanish on disconnect. */
static void tune_link_latency(int l2_fd) {
    struct { uint16_t hci_handle; uint8_t dev_class[3]; } info;
    socklen_t len = sizeof(info);
    memset(&info, 0, sizeof(info));
    if (getsockopt(l2_fd, SOL_L2CAP, L2CAP_CONNINFO_OPT, &info, &len) != 0) return;

    int hci = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (hci < 0) return;
    struct { sa_family_t family; uint16_t dev; uint16_t channel; } sa = { AF_BLUETOOTH, 0, 0 };
    if (bind(hci, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
        uint8_t lo = (uint8_t)(info.hci_handle & 0xFFu), hi = (uint8_t)(info.hci_handle >> 8);
        /* HCI_Write_Link_Policy_Settings (0x080D): role switch only */
        const uint8_t policy[] = { 0x01, 0x0D, 0x08, 0x04, lo, hi, 0x01, 0x00 };
        /* HCI_Exit_Sniff_Mode (0x0804): harmless error if the link is already active */
        const uint8_t unsniff[] = { 0x01, 0x04, 0x08, 0x02, lo, hi };
        if (write(hci, policy, sizeof(policy)) < 0 || write(hci, unsniff, sizeof(unsniff)) < 0)
            perror("[bt_hid] link latency tuning");
    }
    close(hci);
}

static int run_shell_rc(const char *cmd) {
    int rc = system(cmd);
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : 99;
}

static void run_capture(const char *cmd, char *out, size_t cap) {
    out[0] = '\0';
    FILE *p = popen(cmd, "r");
    if (!p) return;
    size_t n = fread(out, 1, cap - 1u, p);
    out[n] = '\0';
    pclose(p);
}

static void refresh_paired_locked_outside(void) {
    char buf[4096];
    run_capture("bluetoothctl paired-devices < /dev/null 2>/dev/null", buf, sizeof(buf));
    BtPairedHost list[BT_HID_MAX_HOSTS];
    int n = bt_parse_paired_devices(buf, list, BT_HID_MAX_HOSTS);
    pthread_mutex_lock(&s_srv.mu);
    memcpy(s_srv.st.paired, list, sizeof(list));
    s_srv.st.paired_count = n;
    pthread_mutex_unlock(&s_srv.mu);
    notify_ui();
}

static void trust_and_lookup_host(const char *mac, char *name_out, size_t name_cap) {
    if (!bt_mac_is_valid(mac)) return;
    char cmd[128], buf[1024];
    snprintf(cmd, sizeof(cmd), "bluetoothctl trust %s < /dev/null >/dev/null 2>&1", mac);
    (void)run_shell_rc(cmd);
    snprintf(cmd, sizeof(cmd), "bluetoothctl info %s < /dev/null 2>/dev/null", mac);
    run_capture(cmd, buf, sizeof(buf));
    const char *p = strstr(buf, "Alias:");
    if (!p) p = strstr(buf, "Name:");
    if (p) {
        p = strchr(p, ':');
        if (p) {
            p++;
            while (*p == ' ' || *p == '\t') p++;
            const char *nl = strpbrk(p, "\r\n");
            size_t len = nl ? (size_t)(nl - p) : strlen(p);
            if (len >= name_cap) len = name_cap - 1u;
            memcpy(name_out, p, len);
            name_out[len] = '\0';
            return;
        }
    }
    snprintf(name_out, name_cap, "%s", mac);
}

static int l2cap_listen_psm(uint16_t psm) {
    int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, BTPROTO_L2CAP);
    if (fd < 0) return -1;
    int reuse = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct brick_sockaddr_l2 addr;
    memset(&addr, 0, sizeof(addr));
    addr.l2_family = AF_BLUETOOTH;
    addr.l2_psm    = htobs16(psm);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 2) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* The kernel times a connecting channel with SO_SNDTIMEO. Closing the socket at the moment
 * that timer fires crashes Linux 4.9 (use-after-free in l2cap_chan_timeout), so connect
 * without blocking, outwait the timer and only then close. */
#define L2CAP_CHAN_MS 8000 /* longer than the 5 s page timeout */

static int l2cap_connect_psm(const char *mac, uint16_t psm) {
    BrickBdAddr ba;
    if (str_to_bdaddr(mac, &ba) != 0) return -1;
    int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_CLOEXEC, BTPROTO_L2CAP);
    if (fd < 0) return -1;
    struct timeval tv = { .tv_sec = L2CAP_CHAN_MS / 1000, .tv_usec = 0 };
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0) {
        close(fd);
        return -1;
    }

    struct brick_sockaddr_l2 addr;
    memset(&addr, 0, sizeof(addr));
    addr.l2_family = AF_BLUETOOTH;
    addr.l2_psm    = htobs16(psm);
    addr.l2_bdaddr = ba;
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    struct pollfd p = { .fd = fd, .events = POLLOUT };
    int n;
    do {
        n = poll(&p, 1, L2CAP_CHAN_MS + 2000);
    } while (n < 0 && errno == EINTR);
    int err = 0;
    socklen_t len = sizeof(err);
    if (n == 1 && p.revents == POLLOUT &&
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0) {
        return fd;
    }
    usleep(200000); /* let the kernel finish tearing the channel down */
    close(fd);
    return -1;
}
static void close_client(int *ctrl_fd, int *intr_fd) {
    pthread_mutex_lock(&s_srv.mu);
    s_srv.tx_fd = -1; /* unpublish before close so no sender touches a recycled fd */
    pthread_mutex_unlock(&s_srv.mu);
    if (*intr_fd >= 0) { close(*intr_fd); *intr_fd = -1; }
    if (*ctrl_fd >= 0) { close(*ctrl_fd); *ctrl_fd = -1; }
    pthread_mutex_lock(&s_srv.mu);
    s_srv.st.host_mac[0]  = '\0';
    s_srv.st.host_name[0] = '\0';
    if (s_srv.st.state == BT_HID_CONNECTED || s_srv.st.state == BT_HID_CONNECTING) {
        s_srv.st.state = s_srv.st.discoverable ? BT_HID_PAIRING : BT_HID_READY;
    }
    pthread_mutex_unlock(&s_srv.mu);
    notify_ui();
}

static time_t mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}

/* Set after a link is lost; the server thread pages the same host again. */
typedef struct {
    char   mac[18];    /* empty = nothing to do */
    int    attempt;
    time_t at;
} Retry;

static void retry_schedule(Retry *r) {
    int d = bt_hid_retry_delay_s(r->attempt);
    if (d < 0) r->mac[0] = '\0';
    else r->at = mono_sec() + d;
}

/* Closes a link that failed on its own and, if it was fully up, arranges to reconnect. */
static void drop_client(int *ctrl_fd, int *intr_fd, int err, Retry *r) {
    char mac[18];
    pthread_mutex_lock(&s_srv.mu);
    int was_up = s_srv.st.state == BT_HID_CONNECTED;
    snprintf(mac, sizeof(mac), "%s", s_srv.st.host_mac);
    pthread_mutex_unlock(&s_srv.mu);
    close_client(ctrl_fd, intr_fd);
    fprintf(stderr, "[bt_hid] link closed, error %d\n", err);
    if (was_up && bt_hid_drop_is_retryable(err) && bt_mac_is_valid(mac)) {
        snprintf(r->mac, sizeof(r->mac), "%s", mac);
        r->attempt = 0;
        retry_schedule(r);
    }
}

static void *server_thread(void *arg) {
    (void)arg;
    char cmd[192];
    snprintf(cmd, sizeof(cmd), "sh ./btpad.sh on '%s' >/tmp/brick_gamepad_bt.log 2>&1", s_srv.bt_name);
    int rc = run_shell_rc(cmd);
    if (rc != 0) {
        pthread_mutex_lock(&s_srv.mu);
        s_srv.st.state = BT_HID_FAILED;
        s_srv.st.error_code = rc;
        pthread_mutex_unlock(&s_srv.mu);
        notify_ui();
        return NULL;
    }

    DBusConnection *dbus_conn = NULL;
    int dbus_fd = -1;
    if (dbus_api_load() == 0) {
        DbusErrBuf err;
        s_dbus.error_init(&err);
        dbus_conn = s_dbus.bus_get(DBUS_BUS_SYSTEM_ID, &err);
        s_dbus.error_free(&err);
        if (dbus_conn) {
            if (dbus_register_hid_and_agent(dbus_conn, s_srv.bt_name) != 0) {
                s_dbus.connection_unref(dbus_conn);
                dbus_conn = NULL;
            } else if (s_dbus.connection_get_unix_fd) {
                if (!s_dbus.connection_get_unix_fd(dbus_conn, &dbus_fd)) dbus_fd = -1;
            }
        }
    }

    int srv_ctrl = l2cap_listen_psm(L2CAP_PSM_HID_CTRL);
    int srv_intr = l2cap_listen_psm(L2CAP_PSM_HID_INTR);
    if (srv_ctrl < 0 || srv_intr < 0) {
        if (srv_ctrl >= 0) close(srv_ctrl);
        if (srv_intr >= 0) close(srv_intr);
        dbus_unregister_hid_and_agent(dbus_conn);
        if (dbus_conn) s_dbus.connection_unref(dbus_conn);
        pthread_mutex_lock(&s_srv.mu);
        s_srv.st.state = BT_HID_FAILED;
        s_srv.st.error_code = 10; /* PSM 17/19 bind failed */
        pthread_mutex_unlock(&s_srv.mu);
        notify_ui();
        return NULL;
    }

    refresh_paired_locked_outside();
    pthread_mutex_lock(&s_srv.mu);
    s_srv.st.state = BT_HID_READY;
    pthread_mutex_unlock(&s_srv.mu);
    notify_ui();

    int cli_ctrl = -1, cli_intr = -1;
    time_t discov_until = 0;
    int just_connected = 0;
    Retry retry = { "", 0, 0 };

    for (;;) {
        pthread_mutex_lock(&s_srv.mu);
        int quit = s_srv.quit;
        int want_cmd = s_srv.cmd;
        int want_int = s_srv.cmd_arg_int;
        char want_mac[18];
        snprintf(want_mac, sizeof(want_mac), "%s", s_srv.cmd_arg_mac);
        s_srv.cmd = CMD_NONE;

        /* Update discoverable countdown */
        int discov_notify = 0;
        if (discov_until > 0) {
            time_t now = mono_sec();
            if (now >= discov_until) {
                discov_until = 0;
                s_srv.st.discoverable = 0;
                s_srv.st.discoverable_left_s = 0;
                if (s_srv.st.state == BT_HID_PAIRING) s_srv.st.state = BT_HID_READY;
                want_cmd = CMD_DISCOVERABLE_OFF;
                discov_notify = 1;
            } else {
                int new_left = (int)(discov_until - now);
                if (new_left != s_srv.st.discoverable_left_s) {
                    s_srv.st.discoverable_left_s = new_left;
                    discov_notify = 1;
                }
            }
        }
        pthread_mutex_unlock(&s_srv.mu);
        if (discov_notify) notify_ui();
        if (quit) break;

        /* Anything the user asks for ends the automatic retries; otherwise page when due. */
        int retrying = 0;
        if (want_cmd == CMD_CONNECT || want_cmd == CMD_DISCONNECT || want_cmd == CMD_FORGET ||
            want_cmd == CMD_DISCOVERABLE_ON) {
            retry.mac[0] = '\0';
        } else if (want_cmd == CMD_NONE && retry.mac[0] && cli_ctrl < 0 && cli_intr < 0 &&
                   discov_until == 0 && mono_sec() >= retry.at) {
            want_cmd = CMD_CONNECT;
            snprintf(want_mac, sizeof(want_mac), "%s", retry.mac);
            retrying = 1;
        }

        if (want_cmd == CMD_DISCOVERABLE_ON) {
            int win = want_int > 0 ? want_int : 180;
            snprintf(cmd, sizeof(cmd), "sh ./btpad.sh discoverable on %d >>/tmp/brick_gamepad_bt.log 2>&1", win);
            (void)run_shell_rc(cmd);
            discov_until = mono_sec() + win;
            pthread_mutex_lock(&s_srv.mu);
            s_srv.st.discoverable = 1;
            s_srv.st.discoverable_left_s = win;
            if (s_srv.st.state == BT_HID_READY) s_srv.st.state = BT_HID_PAIRING;
            pthread_mutex_unlock(&s_srv.mu);
            notify_ui();
        } else if (want_cmd == CMD_DISCOVERABLE_OFF) {
            (void)run_shell_rc("sh ./btpad.sh discoverable off >>/tmp/brick_gamepad_bt.log 2>&1");
            discov_until = 0;
            pthread_mutex_lock(&s_srv.mu);
            s_srv.st.discoverable = 0;
            s_srv.st.discoverable_left_s = 0;
            if (s_srv.st.state == BT_HID_PAIRING) s_srv.st.state = BT_HID_READY;
            pthread_mutex_unlock(&s_srv.mu);
            notify_ui();
        } else if (want_cmd == CMD_DISCONNECT) {
            close_client(&cli_ctrl, &cli_intr);
            (void)run_shell_rc("sh ./btpad.sh disconnect >>/tmp/brick_gamepad_bt.log 2>&1");
        } else if (want_cmd == CMD_FORGET && bt_mac_is_valid(want_mac)) {
            if (strcmp(s_srv.st.host_mac, want_mac) == 0) close_client(&cli_ctrl, &cli_intr);
            snprintf(cmd, sizeof(cmd), "bluetoothctl remove %s < /dev/null >/dev/null 2>&1", want_mac);
            (void)run_shell_rc(cmd);
            refresh_paired_locked_outside();
        } else if (want_cmd == CMD_REFRESH_PAIRED) {
            refresh_paired_locked_outside();
        } else if (want_cmd == CMD_CONNECT && bt_mac_is_valid(want_mac)) {
            close_client(&cli_ctrl, &cli_intr);
            pthread_mutex_lock(&s_srv.mu);
            s_srv.st.state = BT_HID_CONNECTING;
            snprintf(s_srv.st.host_mac, sizeof(s_srv.st.host_mac), "%s", want_mac);
            pthread_mutex_unlock(&s_srv.mu);
            notify_ui();

            int cfd = l2cap_connect_psm(want_mac, L2CAP_PSM_HID_CTRL);
            int ifd = (cfd >= 0) ? l2cap_connect_psm(want_mac, L2CAP_PSM_HID_INTR) : -1;
            if (cfd >= 0 && ifd >= 0) {
                cli_ctrl = cfd;
                cli_intr = ifd;
                just_connected = 1;
            } else {
                if (ifd >= 0) close(ifd);
                if (cfd >= 0) close(cfd);
                close_client(&cli_ctrl, &cli_intr);
                if (retrying) {
                    retry.attempt++;
                    retry_schedule(&retry);
                }
            }
        }

        if (just_connected && cli_intr < 0) just_connected = 0; /* dropped before setup */
        if (just_connected) {
            just_connected = 0;
            retry.mac[0] = '\0';
            char mac[18], hname[64];
            tune_link_latency(cli_intr);
            pthread_mutex_lock(&s_srv.mu);
            s_srv.tx_fd = cli_intr;
            s_srv.st.state = BT_HID_CONNECTED;
            snprintf(mac, sizeof(mac), "%s", s_srv.st.host_mac);
            snprintf(s_srv.st.host_name, sizeof(s_srv.st.host_name), "%s", mac);
            s_srv.st.discoverable = 0;
            s_srv.st.discoverable_left_s = 0;
            pthread_mutex_unlock(&s_srv.mu);
            notify_ui();

            /* Inquiry/page scans steal air time from the live link, so end the pairing window. */
            if (discov_until > 0) {
                discov_until = 0;
                (void)run_shell_rc("sh ./btpad.sh discoverable off >>/tmp/brick_gamepad_bt.log 2>&1");
            }
            trust_and_lookup_host(mac, hname, sizeof(hname));
            refresh_paired_locked_outside();
            pthread_mutex_lock(&s_srv.mu);
            if (cli_intr >= 0) snprintf(s_srv.st.host_name, sizeof(s_srv.st.host_name), "%s", hname);
            pthread_mutex_unlock(&s_srv.mu);
            notify_ui();
        }

        /* Retry reports that hit a congested link (the normal path sends from the caller). */
        if (cli_intr >= 0) {
            pthread_mutex_lock(&s_srv.mu);
            for (int r = 0; r < 3; r++)
                if (s_srv.dirty_rpt[r]) send_slot_locked(r);
            pthread_mutex_unlock(&s_srv.mu);
        }

        if (dbus_conn) {
            s_dbus.connection_read_write_dispatch(dbus_conn, 0);
            if (s_dbus.connection_get_dispatch_status) {
                for (int di = 0; di < 16 && s_dbus.connection_get_dispatch_status(dbus_conn) == 0; di++) {
                    s_dbus.connection_read_write_dispatch(dbus_conn, 0);
                }
            }
        }

        int have_dirty = 0;
        pthread_mutex_lock(&s_srv.mu);
        have_dirty = (cli_intr >= 0) && (s_srv.dirty_rpt[0] || s_srv.dirty_rpt[1] || s_srv.dirty_rpt[2]);
        pthread_mutex_unlock(&s_srv.mu);

        struct pollfd pfds[6];
        pfds[0] = (struct pollfd){ .fd = s_srv.wake_pipe[0], .events = POLLIN };
        pfds[1] = (struct pollfd){ .fd = srv_ctrl,           .events = POLLIN };
        pfds[2] = (struct pollfd){ .fd = srv_intr,           .events = POLLIN };
        pfds[3] = (struct pollfd){ .fd = cli_ctrl,           .events = cli_ctrl >= 0 ? POLLIN : 0 };
        pfds[4] = (struct pollfd){ .fd = cli_intr,           .events = cli_intr >= 0 ? (POLLIN | (have_dirty ? POLLOUT : 0)) : 0 };
        pfds[5] = (struct pollfd){ .fd = dbus_fd,            .events = dbus_fd >= 0 ? POLLIN : 0 };

        int poll_ms;
        if (dbus_conn && dbus_fd < 0) {
            poll_ms = discov_until > 0 ? 200 : 500;
        } else if (discov_until > 0) {
            poll_ms = 1000;
        } else {
            poll_ms = -1;
        }
        if (retry.mac[0] && cli_ctrl < 0 && cli_intr < 0 && discov_until == 0) {
            time_t now = mono_sec();
            int rem_ms = (retry.at > now) ? (int)((retry.at - now) * 1000) : 0;
            if (rem_ms > 30000) rem_ms = 30000;
            if (poll_ms < 0 || rem_ms < poll_ms) poll_ms = rem_ms;
        }

        int prc = poll(pfds, 6, poll_ms);
        if (prc <= 0) continue;

        if (pfds[0].revents & POLLIN) {
            uint8_t drain[32];
            while (read(s_srv.wake_pipe[0], drain, sizeof(drain)) > 0) {}
        }

        if (pfds[1].revents & POLLIN) {
            struct brick_sockaddr_l2 peer;
            socklen_t plen = sizeof(peer);
            int fd = accept(srv_ctrl, (struct sockaddr *)&peer, &plen);
            if (fd >= 0) {
                int fl = fcntl(fd, F_GETFL, 0);
                if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
                if (cli_ctrl >= 0) close_client(&cli_ctrl, &cli_intr);
                cli_ctrl = fd;
                char mac[18];
                bdaddr_to_str(&peer.l2_bdaddr, mac);
                pthread_mutex_lock(&s_srv.mu);
                snprintf(s_srv.st.host_mac, sizeof(s_srv.st.host_mac), "%s", mac);
                pthread_mutex_unlock(&s_srv.mu);
            }
        }

        if (pfds[2].revents & POLLIN) {
            struct brick_sockaddr_l2 peer;
            socklen_t plen = sizeof(peer);
            int fd = accept(srv_intr, (struct sockaddr *)&peer, &plen);
            if (fd >= 0) {
                int fl = fcntl(fd, F_GETFL, 0);
                if (fl >= 0) (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
                pthread_mutex_lock(&s_srv.mu);
                s_srv.tx_fd = -1;
                pthread_mutex_unlock(&s_srv.mu);
                if (cli_intr >= 0) close(cli_intr);
                cli_intr = fd;
                char mac[18];
                bdaddr_to_str(&peer.l2_bdaddr, mac);
                pthread_mutex_lock(&s_srv.mu);
                snprintf(s_srv.st.host_mac, sizeof(s_srv.st.host_mac), "%s", mac);
                pthread_mutex_unlock(&s_srv.mu);
                just_connected = 1; /* handled at the top of the next iteration */
                wake_server();
            }
        }

        if (cli_ctrl >= 0 && (pfds[3].revents & (POLLIN | POLLHUP | POLLERR))) {
            uint8_t rx[64], tx[64];
            ssize_t n = recv(cli_ctrl, rx, sizeof(rx), MSG_DONTWAIT);
            if (n <= 0) {
                if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                    drop_client(&cli_ctrl, &cli_intr, n == 0 ? 0 : errno, &retry);
                }
            } else {
                PadHidPacket snap[3];
                pthread_mutex_lock(&s_srv.mu);
                memcpy(snap, s_srv.last_rpt, sizeof(snap));
                pthread_mutex_unlock(&s_srv.mu);
                size_t tx_len = 0;
                int unplug = 0;
                if (bt_hidp_handle_ctrl(rx, (size_t)n, snap, tx, sizeof(tx), &tx_len, &unplug) == 0) {
                    if (tx_len > 0) {
                        ssize_t r = send(cli_ctrl, tx, tx_len, MSG_DONTWAIT | MSG_NOSIGNAL);
                        (void)r;
                    }
                    if (unplug) close_client(&cli_ctrl, &cli_intr);
                }
            }
        }

        if (cli_intr >= 0 && (pfds[4].revents & (POLLIN | POLLHUP | POLLERR))) {
            uint8_t rx[64];
            ssize_t n = recv(cli_intr, rx, sizeof(rx), MSG_DONTWAIT);
            if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                drop_client(&cli_ctrl, &cli_intr, n == 0 ? 0 : errno, &retry);
            }
        }
    }

    close_client(&cli_ctrl, &cli_intr);
    close(srv_ctrl);
    close(srv_intr);
    dbus_unregister_hid_and_agent(dbus_conn);
    if (dbus_conn) s_dbus.connection_unref(dbus_conn);
    (void)run_shell_rc("sh ./btpad.sh off >>/tmp/brick_gamepad_bt.log 2>&1");
    return NULL;
}

int bt_hid_start(const char *bt_name) {
    pthread_mutex_lock(&s_srv.mu);
    if (s_srv.running) {
        pthread_mutex_unlock(&s_srv.mu);
        return 0;
    }
    memset(&s_srv.st, 0, sizeof(s_srv.st));
    s_srv.st.state = BT_HID_STARTING;
    s_srv.quit = 0;
    s_srv.cmd  = CMD_NONE;
    memset(s_srv.dirty_rpt, 0, sizeof(s_srv.dirty_rpt));
    {
        size_t j = 0;
        const char *src = (bt_name && bt_name[0]) ? bt_name : "BrickGamepad";
        for (size_t i = 0; src[i] && j + 1u < sizeof(s_srv.bt_name); i++) {
            unsigned char c = (unsigned char)src[i];
            if (isalnum(c) || c == '-' || c == '_' || c == ' ') s_srv.bt_name[j++] = (char)c;
        }
        while (j > 0 && s_srv.bt_name[j - 1] == ' ') j--;
        s_srv.bt_name[j] = '\0';
        if (j == 0) snprintf(s_srv.bt_name, sizeof(s_srv.bt_name), "%s", "BrickGamepad");
    }
    if (pipe2(s_srv.wake_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
        s_srv.wake_pipe[0] = s_srv.wake_pipe[1] = -1;
    }
    int ok = (pthread_create(&s_srv.thr, NULL, server_thread, NULL) == 0);
    s_srv.running = ok;
    if (!ok) {
        s_srv.st.state = BT_HID_FAILED;
        s_srv.st.error_code = 98;
    }
    pthread_mutex_unlock(&s_srv.mu);
    return ok ? 0 : -1;
}

void bt_hid_stop(void) {
    pthread_mutex_lock(&s_srv.mu);
    int run = s_srv.running;
    s_srv.quit = 1;
    pthread_mutex_unlock(&s_srv.mu);
    wake_server();
    if (run) {
        pthread_join(s_srv.thr, NULL);
        pthread_mutex_lock(&s_srv.mu);
        s_srv.running = 0;
        s_srv.st.state = BT_HID_STOPPED;
        pthread_mutex_unlock(&s_srv.mu);
    }
    if (s_srv.wake_pipe[0] >= 0) { close(s_srv.wake_pipe[0]); s_srv.wake_pipe[0] = -1; }
    if (s_srv.wake_pipe[1] >= 0) { close(s_srv.wake_pipe[1]); s_srv.wake_pipe[1] = -1; }
}

void bt_hid_set_notify_fd(int fd) {
    pthread_mutex_lock(&s_srv.mu);
    s_srv.notify_fd = fd;
    pthread_mutex_unlock(&s_srv.mu);
}

void bt_hid_status(BtHidStatus *out) {
    if (!out) return;
    pthread_mutex_lock(&s_srv.mu);
    *out = s_srv.st;
    pthread_mutex_unlock(&s_srv.mu);
}

void bt_hid_send_report(const PadHidPacket *pkt) {
    if (!pkt || pkt->len == 0) return;
    uint8_t rid = pkt->data[0];
    if (rid < 1u || rid > 3u) return;
    pthread_mutex_lock(&s_srv.mu);
    s_srv.last_rpt[rid - 1u]  = *pkt;
    s_srv.dirty_rpt[rid - 1u] = 1;
    send_slot_locked(rid - 1u); /* straight to the socket: no thread hop, no waiting on scripts */
    int retry = s_srv.tx_fd >= 0 && s_srv.dirty_rpt[rid - 1u];
    pthread_mutex_unlock(&s_srv.mu);
    if (retry) wake_server();
}

void bt_hid_set_discoverable(int on, int window_sec) {
    pthread_mutex_lock(&s_srv.mu);
    s_srv.cmd         = on ? CMD_DISCOVERABLE_ON : CMD_DISCOVERABLE_OFF;
    s_srv.cmd_arg_int = window_sec;
    pthread_mutex_unlock(&s_srv.mu);
    wake_server();
}

void bt_hid_connect(const char *mac) {
    if (!bt_mac_is_valid(mac)) return;
    pthread_mutex_lock(&s_srv.mu);
    s_srv.cmd = CMD_CONNECT;
    snprintf(s_srv.cmd_arg_mac, sizeof(s_srv.cmd_arg_mac), "%s", mac);
    pthread_mutex_unlock(&s_srv.mu);
    wake_server();
}

void bt_hid_disconnect(void) {
    pthread_mutex_lock(&s_srv.mu);
    s_srv.cmd = CMD_DISCONNECT;
    pthread_mutex_unlock(&s_srv.mu);
    wake_server();
}

void bt_hid_forget(const char *mac) {
    if (!bt_mac_is_valid(mac)) return;
    pthread_mutex_lock(&s_srv.mu);
    s_srv.cmd = CMD_FORGET;
    snprintf(s_srv.cmd_arg_mac, sizeof(s_srv.cmd_arg_mac), "%s", mac);
    pthread_mutex_unlock(&s_srv.mu);
    wake_server();
}

void bt_hid_refresh_paired(void) {
    pthread_mutex_lock(&s_srv.mu);
    s_srv.cmd = CMD_REFRESH_PAIRED;
    pthread_mutex_unlock(&s_srv.mu);
    wake_server();
}

#endif /* !BRICK_GAMEPAD_MOCK_BT */
