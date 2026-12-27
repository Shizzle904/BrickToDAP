/* DAC app: which reports a button press sends to the computer. */
#define _GNU_SOURCE
#include "remote.h"
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fd;
static void expect(const char *want, int n) {
    uint8_t b[64];
    int got = (int)read(fd, b, sizeof(b));
    if (got < 0) got = 0;
    assert(got == n && memcmp(b, want, (size_t)n) == 0);
}
static int ev(BpInputEventKind k, BpButton b, RemoteLayout l) { return remote_input(l, &(BpInputEvent){ .kind = k, .btn = b, .value = 1 }); }

int main(void) {
    unlink(REMOTE_DEV);
    assert(ev(BP_EV_PRESS, BP_BTN_A, REMOTE_MEDIA) == 1);              /* no computer: swallowed, not stuck */
    assert(mkfifo(REMOTE_DEV, 0600) == 0);
    fd = open(REMOTE_DEV, O_RDWR | O_NONBLOCK);
    remote_tick();
    expect("", 0);
    assert(ev(BP_EV_PRESS, BP_BTN_A, REMOTE_MEDIA) == 1);              /* a tap: down and up */
    expect("\x02\xcd\x00\x02\x00\x00", 6);
    assert(ev(BP_EV_DIR_PRESS, BP_BTN_UP, REMOTE_MEDIA) == 1);         /* held until released */
    expect("\x02\xe9\x00", 3);
    remote_tick();
    expect("", 0);
    assert(ev(BP_EV_DIR_RELEASE, BP_BTN_LEFT, REMOTE_MEDIA) == 1);     /* some other direction */
    expect("", 0);
    assert(ev(BP_EV_DIR_RELEASE, BP_BTN_UP, REMOTE_MEDIA) == 1);
    expect("\x02\x00\x00", 3);
    ev(BP_EV_DIR_PRESS, BP_BTN_LEFT, REMOTE_KEYBOARD);                 /* a second key lets go of the first */
    ev(BP_EV_PRESS, BP_BTN_Y, REMOTE_KEYBOARD);
    expect("\x01\x00\x50\x00\x00\x00\x00\x00" "\x01\x00\x00\x00\x00\x00\x00\x00"
           "\x01\x00\x2c\x00\x00\x00\x00\x00" "\x01\x00\x00\x00\x00\x00\x00\x00", 32);
    ev(BP_EV_PRESS, BP_BTN_SELECT, REMOTE_MEDIA);                       /* browser back: a usage above 255 */
    ev(BP_EV_PRESS, BP_BTN_R2, REMOTE_MEDIA);
    expect("\x02\x24\x02\x02\x00\x00" "\x02\xb3\x00\x02\x00\x00", 12);
    assert(ev(BP_EV_PRESS, BP_BTN_F1, REMOTE_MEDIA) == 0);              /* default: follow global */
    assert(ev(BP_EV_PRESS, BP_BTN_F2, REMOTE_MEDIA) == 0);
    expect("", 0);
    remote_set_fn(REMOTE_FN_SPACE, REMOTE_FN_ESC);
    assert(ev(BP_EV_PRESS, BP_BTN_F1, REMOTE_MEDIA) == 1);              /* Space / Esc when configured */
    assert(ev(BP_EV_PRESS, BP_BTN_F2, REMOTE_MEDIA) == 1);
    expect("\x01\x00\x2c\x00\x00\x00\x00\x00" "\x01\x00\x00\x00\x00\x00\x00\x00"
           "\x01\x00\x29\x00\x00\x00\x00\x00" "\x01\x00\x00\x00\x00\x00\x00\x00", 32);
    remote_set_fn(REMOTE_FN_GLOBAL, REMOTE_FN_F11);                     /* independent F1/F2 override */
    assert(ev(BP_EV_PRESS, BP_BTN_F1, REMOTE_KEYBOARD) == 0);
    assert(ev(BP_EV_PRESS, BP_BTN_F2, REMOTE_KEYBOARD) == 1);
    expect("\x01\x00\x44\x00\x00\x00\x00\x00" "\x01\x00\x00\x00\x00\x00\x00\x00", 16);
    remote_set_fn(REMOTE_FN_PLAY, REMOTE_FN_MUTE);                      /* consumer media usages */
    assert(ev(BP_EV_PRESS, BP_BTN_F1, REMOTE_MEDIA) == 1);
    assert(ev(BP_EV_PRESS, BP_BTN_F2, REMOTE_MEDIA) == 1);
    expect("\x02\xcd\x00\x02\x00\x00" "\x02\xe2\x00\x02\x00\x00", 12);
    remote_set_fn(REMOTE_FN_GLOBAL, REMOTE_FN_GLOBAL);
    {
        int cnt = 0;
        const RemoteHelp *hm = remote_help(REMOTE_MEDIA, &cnt);
        assert(cnt == 10 && hm != NULL);
        const RemoteHelp *hk = remote_help(REMOTE_KEYBOARD, &cnt);
        assert(cnt == 10 && hk != NULL);
        for (int i = 0; i < REMOTE_FN_COUNT; i++) {
            assert(remote_fn_name((RemoteFnKey)i, 1)[0] && remote_fn_name((RemoteFnKey)i, 0)[0]);
            assert(remote_fn_short((RemoteFnKey)i, 1)[0] && remote_fn_short((RemoteFnKey)i, 0)[0]);
        }
    }
    assert(ev(BP_EV_PRESS, BP_BTN_MENU, REMOTE_MEDIA) == 0 && ev(BP_EV_MENU_START, BP_BTN_START, REMOTE_MEDIA) == 0);
    expect("", 0);
    unlink(REMOTE_DEV);
    puts("test_dac_remote: OK");
    return 0;
}
