/* libavutil was built against the toolchain's glibc 2.28 sysroot; the Brick has
 * 2.27. Same -Wl,--wrap=fcntl64 forwarding the apps use. */
#include <stdarg.h>

extern int cv_fcntl_217(int fd, int cmd, ...);
__asm__(".symver cv_fcntl_217,fcntl@GLIBC_2.17");

int __wrap_fcntl64(int fd, int cmd, ...);
int __wrap_fcntl64(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    return cv_fcntl_217(fd, cmd, arg);
}
