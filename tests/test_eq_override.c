/* Host test: the usbeq plugin's per-process EQ block, written by the app side (brick_ipc). */
#define _GNU_SOURCE
#include "eq_override.h"
#include "brick_ipc.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

int main(void) {
    char dir[] = "/tmp/eq_ovr_XXXXXX", shared_p[64];
    assert(mkdtemp(dir));
    snprintf(shared_p, sizeof(shared_p), "%s/shared", dir);
    assert(sizeof(BiEqShm) == sizeof(UsbEqShm));

    BiEqShm sys, mine;
    assert(bi_common_eq_compose(BI_EQ_TGT_USB, 1, "bass", &sys) == 0);
    sys.sw_vol_active = 1; sys.sw_vol_gain = 0.25f;
    assert(bi_eq_shm_write(shared_p, &sys, 0) == 0);

    EqOverride so, o;                         /* "so" only maps the shared block for the test */
    memset(&so, 0, sizeof(so));
    memset(&o, 0, sizeof(o));
    snprintf(so.path, sizeof(so.path), "%s", shared_p);
    assert(eq_override_refresh(&so, 1) == 1 && so.shm);
    assert(eq_override_refresh(&o, 1) == 0);  /* no variable = never an override */
    snprintf(o.path, sizeof(o.path), "%s/mine", dir);

    UsbEqShm out;
    uint32_t ver = 0;
    assert(eq_override_refresh(&o, 1) == 0 && eq_block_merge(so.shm, &ver, &o, &out) == 1);
    assert(out.enabled == 1 && out.bands[0].gain_db == sys.bands[0].gain_db && !eq_block_changed(so.shm, ver));

    /* Override: its own EQ, the shared volume */
    assert(bi_common_eq_compose(BI_EQ_TGT_USB, 1, "night", &mine) == 0);
    assert(bi_eq_shm_write(o.path, &mine, 0) == 0);
    assert(eq_override_refresh(&o, 1) == 1 && eq_block_merge(so.shm, &ver, &o, &out) == 1);
    assert(memcmp(out.bands, mine.bands, sizeof(out.bands)) == 0);
    assert(out.sw_vol_active == 1 && out.sw_vol_gain == 0.25f);
    assert(!eq_block_changed(o.shm, o.ver) && eq_override_refresh(&o, 1) == 0);

    /* Edited in place: seen without a new mapping */
    mine.enabled = 0;
    assert(bi_eq_shm_write(o.path, &mine, 0) == 0 && eq_block_changed(o.shm, o.ver));
    assert(eq_block_merge(so.shm, &ver, &o, &out) == 1 && out.enabled == 0);

    /* Without the shared block the volume stays at unity */
    assert(eq_block_merge(NULL, &ver, &o, &out) == 1 && out.sw_vol_active == 0 && out.sw_vol_gain == 1.0f);

    /* Removed: back to the shared EQ; written again: picked up again */
    unlink(o.path);
    assert(eq_override_refresh(&o, 1) == 1 && !o.shm);
    assert(eq_block_merge(so.shm, &ver, &o, &out) == 1 && out.enabled == 1 && out.bands[0].gain_db == sys.bands[0].gain_db);
    assert(bi_eq_shm_write(o.path, &mine, 0) == 0 && eq_override_refresh(&o, 1) == 1 && o.shm);

    eq_override_unmap(&o);
    eq_override_unmap(&so);
    unlink(o.path);
    unlink(shared_p);
    rmdir(dir);
    puts("test_eq_override: OK");
    return 0;
}
