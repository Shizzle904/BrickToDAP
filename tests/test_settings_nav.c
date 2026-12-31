/* Host test: every Settings screen is reachable and appears once. */
#include "nav.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    int seen[SU_PAGE_COUNT][8];
    memset(seen, 0, sizeof(seen));
    for (int t = 0; t < SU_TAB_COUNT; t++) {
        const SuTab *tab = su_nav_tab(t);
        assert(tab->n > 0 && tab->n <= SU_TAB_MAX_VIEWS);
        for (int v = 0; v < tab->n; v++) {
            assert(seen[tab->views[v].page][tab->views[v].view]++ == 0);
        }
    }
    const int views[SU_PAGE_COUNT] = { 4, 3, 4, 5, 3, 2 };
    for (int p = 0; p < SU_PAGE_COUNT; p++) {
        for (int v = 0; v < views[p]; v++) assert(seen[p][v] == 1);
    }

    /* Names other apps already pass */
    static const char *const names[] = { "system", "equalizer", "bluetooth", "power", "tailscale" };
    static const SuPageId pages[] = { SU_PAGE_SYSTEM, SU_PAGE_EQUALIZER, SU_PAGE_BLUETOOTH,
                                      SU_PAGE_POWER, SU_PAGE_TAILSCALE };
    for (int i = 0; i < 5; i++) {
        int t = -1, v = -1;
        su_nav_find(names[i], &t, &v);
        assert(su_nav_tab(t)->views[v].page == pages[i]);
    }
    int t = -1, v = -1;
    su_nav_find("nonsense", &t, &v);
    assert(t == 0 && v == 0);
    puts("test_settings_nav: OK");
    return 0;
}
