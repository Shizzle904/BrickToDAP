#define _GNU_SOURCE

#include "bt_rssi.h"

#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

/* Kernel ABI, spelled out so no BlueZ headers are needed */
#define PAD_AF_BLUETOOTH 31
#define PAD_BTPROTO_HCI  1
#define PAD_SOL_HCI      0
#define PAD_HCI_FILTER   2
#define PAD_HCIGETCONNINFO 0x800448D5UL
#define PAD_ACL_LINK     1
#define OP_READ_RSSI     0x1405u
#define EVT_CMD_COMPLETE 0x0E
#define REPLY_MS         100

struct sa_hci { unsigned short family, dev, channel; };
struct hci_filt { uint32_t type_mask, event_mask[2]; uint16_t opcode; };
struct conn_req {
    uint8_t bdaddr[6];
    uint8_t type;
    struct { uint16_t handle; uint8_t bdaddr[6]; uint8_t type, out; uint16_t state; uint32_t link_mode; } info;
};

int bt_rssi_parse(const uint8_t *ev, size_t len, uint16_t handle, int *db) {
    /* 04 0E plen ncmd op_lo op_hi status handle_lo handle_hi rssi */
    if (len < 10 || ev[0] != 0x04 || ev[1] != EVT_CMD_COMPLETE) return -1;
    if ((uint16_t)(ev[4] | ev[5] << 8) != OP_READ_RSSI || ev[6] != 0) return -1;
    if ((uint16_t)(ev[7] | ev[8] << 8) != handle) return -1;
    *db = (int8_t)ev[9];
    return 0;
}

int bt_rssi_read(const char *mac, int *db) {
    unsigned b[6];
    if (!mac || sscanf(mac, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return -1;
    int fd = socket(PAD_AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, PAD_BTPROTO_HCI);
    if (fd < 0) return -1;
    int rc = -1;
    struct sa_hci sa = { PAD_AF_BLUETOOTH, 0, 0 };
    struct conn_req cr;
    memset(&cr, 0, sizeof(cr));
    for (int i = 0; i < 6; i++) cr.bdaddr[i] = (uint8_t)b[5 - i];
    cr.type = PAD_ACL_LINK;
    struct hci_filt f = { 1u << 0x04, { 1u << EVT_CMD_COMPLETE, 0 }, OP_READ_RSSI };
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0 &&
        ioctl(fd, PAD_HCIGETCONNINFO, &cr) == 0 &&
        setsockopt(fd, PAD_SOL_HCI, PAD_HCI_FILTER, &f, sizeof(f)) == 0) {
        uint16_t h = cr.info.handle;
        uint8_t cmd[6] = { 0x01, OP_READ_RSSI & 0xFF, OP_READ_RSSI >> 8, 2, (uint8_t)(h & 0xFF), (uint8_t)(h >> 8) };
        uint8_t ev[64];
        struct pollfd p = { fd, POLLIN, 0 };
        if (write(fd, cmd, sizeof(cmd)) == (ssize_t)sizeof(cmd) && poll(&p, 1, REPLY_MS) == 1) {
            ssize_t n = read(fd, ev, sizeof(ev));
            if (n > 0) rc = bt_rssi_parse(ev, (size_t)n, h, db);
        }
    }
    close(fd);
    return rc;
}
