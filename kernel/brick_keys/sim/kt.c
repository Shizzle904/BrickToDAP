/* kt read SECONDS: prints key events of the gadget as the "computer" sees them; kt spam N: N presses, counts errors */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
int main(int c, char **v)
{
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
