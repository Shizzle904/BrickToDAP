/* kt read SECONDS: prints key events of the gadget as the "computer" sees them; kt spam N: N presses, counts errors;
 * kt desc LEN: asks for the report descriptor with room to spare, as Windows does (Linux asks for the exact size) */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/input.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
static int desc(int len)
{
	glob_t g;
	glob("/dev/bus/usb/*/*", 0, NULL, &g);
	for (size_t i = 0; i < g.gl_pathc; i++) {
		unsigned char d[18], b[512];
		int f = open(g.gl_pathv[i], O_RDWR), n;
		if (f < 0 || read(f, d, 18) != 18 || d[8] != 0x6b || d[9] != 0x1d || d[10] != 6 || d[11] != 1) { close(f); continue; }
		struct usbdevfs_ioctl off = { 0, USBDEVFS_DISCONNECT, NULL }, on = { 0, USBDEVFS_CONNECT, NULL };
		struct usbdevfs_ctrltransfer t = { 0x81, 6, 0x2200, 0, len, 1000, b };
		ioctl(f, USBDEVFS_IOCTL, &off);
		n = ioctl(f, USBDEVFS_CONTROL, &t);
		printf("descriptor, %d asked: %d %s\n", len, n, n > 0 ? "ok" : strerror(errno));
		n = 0;
		ioctl(f, USBDEVFS_RELEASEINTERFACE, &n);
		ioctl(f, USBDEVFS_IOCTL, &on);
		close(f);
		return 0;
	}
	puts("descriptor: device not found");
	return 1;
}
int main(int c, char **v)
{
	if (!strcmp(v[1], "desc")) return desc(atoi(v[2]));
	if (!strcmp(v[1], "spam")) {
		int n = atoi(v[2]), ok = 0, again = 0, nodev = 0, other = 0, f = open("/dev/brick_keys", O_WRONLY);
		if (f < 0) { perror("brick_keys"); return 1; }
		for (int i = 0; i < n; i++) {
			unsigned char r[8] = { 1, 0, i & 1 ? 0 : 4 };
			if (write(f, r, 8) == 8) ok++;
			else if (errno == EAGAIN) again++;
			else if (errno == ENODEV) { nodev++; usleep(1000); }
			else { other++; usleep(1000); }
		}
		printf("spam: ok=%d again=%d nodev=%d other=%d (last %s)\n", ok, again, nodev, other, strerror(errno));
		return 0;
	}
	struct pollfd p[16]; int n = 0, keys = 0;
	for (int i = 0; i < 32 && n < 16; i++) {
		char s[64], name[64] = "";
		snprintf(s, sizeof s, "/dev/input/event%d", i);
		int f = open(s, O_RDONLY | O_NONBLOCK);
		if (f < 0) continue;
		ioctl(f, EVIOCGNAME(64), name);
		if (!strstr(name, "Brick")) { close(f); continue; }
		printf("input: %s\n", name);
		p[n].fd = f; p[n++].events = POLLIN;
	}
	fflush(stdout);
	int left = atoi(v[2]) * 10;
	while (left-- > 0) {
		poll(p, n, 100);
		for (int i = 0; i < n; i++) {
			struct input_event e;
			while (read(p[i].fd, &e, sizeof e) == sizeof e)
				if (e.type == EV_KEY) { if (keys++ < 24) printf("key %d %s\n", e.code, e.value ? "down" : "up"); }
		}
	}
	printf("key events: %d\n", keys);
	return 0;
}
