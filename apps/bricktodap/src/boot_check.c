#include "brick_platform.h"

int main(void) {
    /* Return 0 when L2 + R2 are both held during cold-boot window (escape to MainUI.stock) */
    return bp_boot_check_l2_r2_held(1200) ? 0 : 1;
}
