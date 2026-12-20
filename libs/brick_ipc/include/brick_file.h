#ifndef BRICK_FILE_H
#define BRICK_FILE_H

#include <stdio.h>
#include <unistd.h>

/*
 * Last step of a "write <tmp>, rename over <dst>" save; closes f.
 * <dst> is only replaced when every byte reached the card: on a full or failing card the
 * previous file stays and <tmp> is removed. Returns 0 on success, -1 otherwise.
 * The includer needs _POSIX_C_SOURCE / _GNU_SOURCE (fileno, fsync).
 */
static inline int bi_file_commit(FILE *f, const char *tmp, const char *dst)
{
    int ok = !ferror(f);
    if (fflush(f) != 0) ok = 0;
    if (ok && fsync(fileno(f)) != 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    if (ok && rename(tmp, dst) == 0) return 0;
    unlink(tmp);
    return -1;
}

#endif /* BRICK_FILE_H */
