#pragma once
/*
 * EQ of one process only: a second parameter block that replaces the shared EQ (never the
 * software volume) for as long as its file exists. Header-only so the host test can use it.
 */
#include <eq_common.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    char            path[128];      /* "" = no override for this process */
    const UsbEqShm *shm;
    dev_t           dev;
    ino_t           ino;
    time_t          check;
    uint32_t        ver;
} EqOverride;

static void eq_override_unmap(EqOverride *o) {
    if (o->shm) munmap((void *)o->shm, sizeof(UsbEqShm));
    o->shm = NULL;
}

/* Follows the file at most once a second. Returns 1 when it appeared, was replaced or went away. */
static int eq_override_refresh(EqOverride *o, int force) {
    if (!o->path[0]) return 0;
    time_t now = time(NULL);
    if (!force && now == o->check) return 0;
    o->check = now;

    struct stat st;
    int have = stat(o->path, &st) == 0 && (size_t)st.st_size >= sizeof(UsbEqShm);
    if (o->shm && have && st.st_dev == o->dev && st.st_ino == o->ino) return 0;
    int changed = o->shm != NULL;
    eq_override_unmap(o);
    if (!have) return changed;

    int fd = open(o->path, O_RDONLY);
    if (fd < 0) return changed;
    void *p = MAP_FAILED;
    if (fstat(fd, &st) == 0 && (size_t)st.st_size >= sizeof(UsbEqShm))
        p = mmap(NULL, sizeof(UsbEqShm), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return changed;
    o->shm = (const UsbEqShm *)p;
    o->dev = st.st_dev;
    o->ino = st.st_ino;
    o->ver = 0;
    return 1;
}

/* Consistent copy of a block its writer may be updating. */
static int eq_block_read(const UsbEqShm *shm, UsbEqShm *snap) {
    for (int tries = 0; tries < 4; tries++) {
        uint32_t v1 = __atomic_load_n(&shm->version, __ATOMIC_ACQUIRE);
        if (v1 & 1u) continue;
        *snap = *shm;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t v2 = __atomic_load_n(&shm->version, __ATOMIC_ACQUIRE);
        if (v1 == v2) return snap->magic == USBEQ_MAGIC && snap->abi_ver == USBEQ_ABI_VER;
    }
    return 0;
}

static int eq_block_changed(const UsbEqShm *shm, uint32_t last_ver) {
    uint32_t ver = __atomic_load_n(&shm->version, __ATOMIC_ACQUIRE);
    return (ver & 1u) != 0u || ver != last_ver;
}

/* What this process plays with: the override's EQ if there is one, always the shared volume.
 * Returns 0 when neither block is readable. */
static int eq_block_merge(const UsbEqShm *shared, uint32_t *shared_ver, EqOverride *o, UsbEqShm *out) {
    UsbEqShm mine;
    int got = shared && eq_block_read(shared, out);
    int own = o->shm && eq_block_read(o->shm, &mine);
    if (got) *shared_ver = out->version;
    if (own) {
        o->ver = mine.version;
        mine.sw_vol_active = got ? out->sw_vol_active : 0;
        mine.sw_vol_gain = got ? out->sw_vol_gain : 1.0f;
        *out = mine;
    }
    return got || own;
}
