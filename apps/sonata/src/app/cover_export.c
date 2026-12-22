/*
 * Now-playing cover export for the BrickToDAP desktop shell.
 *
 * Sonata decodes the current track's cover (embedded art or folder image via
 * art_extract, else a generated cover) on a private worker thread once per track
 * change and hands the pixels to brick_ipc (bi_cover_publish -> /tmp/vibe_cover.rgba). The matching
 * rev is published in vibe_state.json as "cover_rev"; the desktop reloads its
 * texture only when that rev changes.
 *
 * Theme hook (reserved): styling of the exported cover is left to the desktop
 * theme engine. When Sonata adopts the global palette/skin later, read
 * bu_theme_get_active() in the UI layer; this module must stay UI-agnostic.
 */
#define _GNU_SOURCE
#include "app_state.h"
#include "ui/auto_cover.h"
#include "brick_ipc.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t  g_cx_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t   g_cx_cv = PTHREAD_COND_INITIALIZER;
static pthread_t        g_cx_thr;
static int              g_cx_started = 0;
static int              g_cx_quit = 0;
static int              g_cx_has_job = 0;
static char             g_cx_path[512];
static char             g_cx_title[128];
static uint32_t         g_cx_job_rev = 0;
static int              g_cx_last_song = -2;
static volatile uint32_t g_cx_rev = 0;
static volatile int      g_cx_generated = 0;   /* the exported cover is a generated one */

static void *cover_export_main(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_cx_mu);
        while (!g_cx_quit && !g_cx_has_job) pthread_cond_wait(&g_cx_cv, &g_cx_mu);
        if (g_cx_quit) { pthread_mutex_unlock(&g_cx_mu); break; }
        char path[512], title[128];
        snprintf(path, sizeof(path), "%s", g_cx_path);
        snprintf(title, sizeof(title), "%s", g_cx_title);
        uint32_t rev = g_cx_job_rev;
        g_cx_has_job = 0;
        pthread_mutex_unlock(&g_cx_mu);

        if (!path[0]) {
            bi_cover_clear(BI_PLAYER_SONATA);
            __atomic_store_n(&g_cx_rev, 0u, __ATOMIC_RELEASE);
            continue;
        }
        Img im = { NULL, 0 };
        int ok = (art_extract(path, BI_COVER_SIZE, &im) == 0 && im.px && im.size > 0);
        int generated = !ok;
        if (generated) {
            free(im.px);
            im.px = auto_cover_render(title, BI_COVER_SIZE);
            im.size = BI_COVER_SIZE;
            ok = im.px != NULL;
            rev ^= 0x5A5A5A5Au;    /* not the rev of the real cover, so the desktop reloads if one turns up */
            if (!rev) rev = 1;
        }
        pthread_mutex_lock(&g_cx_mu);
        int superseded = g_cx_has_job; /* A newer track arrived while decoding: skip this one */
        pthread_mutex_unlock(&g_cx_mu);
        if (!superseded) {
            __atomic_store_n(&g_cx_generated, generated, __ATOMIC_RELEASE);
            if (ok && bi_cover_publish(BI_PLAYER_SONATA, rev, im.px, im.size, im.size) == 0) {
                __atomic_store_n(&g_cx_rev, rev, __ATOMIC_RELEASE);
            } else {
                bi_cover_clear(BI_PLAYER_SONATA);
                __atomic_store_n(&g_cx_rev, 0u, __ATOMIC_RELEASE);
            }
        }
        free(im.px);
    }
    return NULL;
}

void cover_export_song(int song) {
    if (song == g_cx_last_song) return;
    g_cx_last_song = song;
    pthread_mutex_lock(&g_cx_mu);
    if (song >= 0 && song < g_nsongs) {
        snprintf(g_cx_path, sizeof(g_cx_path), "%s", g_songs[song].path);
        art_album_title(song, g_cx_title, sizeof(g_cx_title));
        g_cx_job_rev = bi_cover_key(g_cx_path);
    } else {
        g_cx_path[0] = '\0';
        g_cx_job_rev = 0;
    }
    g_cx_has_job = 1;
    if (!g_cx_started) {
        g_cx_quit = 0;
        if (pthread_create(&g_cx_thr, NULL, cover_export_main, NULL) == 0) g_cx_started = 1;
    }
    pthread_cond_signal(&g_cx_cv);
    pthread_mutex_unlock(&g_cx_mu);
}

/* Artwork may have been added: look again for a track that so far has only a generated cover. */
void cover_export_retry(void) {
    if (__atomic_load_n(&g_cx_generated, __ATOMIC_ACQUIRE)) g_cx_last_song = -2;
}

uint32_t cover_export_rev(void) {
    return __atomic_load_n(&g_cx_rev, __ATOMIC_ACQUIRE);
}

void cover_export_shutdown(void) {
    pthread_mutex_lock(&g_cx_mu);
    g_cx_quit = 1;
    pthread_cond_signal(&g_cx_cv);
    int started = g_cx_started;
    g_cx_started = 0;
    pthread_mutex_unlock(&g_cx_mu);
    if (started) pthread_join(g_cx_thr, NULL);
    bi_cover_clear(BI_PLAYER_SONATA);
    __atomic_store_n(&g_cx_rev, 0u, __ATOMIC_RELEASE);
    g_cx_last_song = -2;
}
