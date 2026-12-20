#ifndef DOWNLOAD_H
#define DOWNLOAD_H

#include "jellyfin.h"
#include <stddef.h>
#include <stdint.h>

typedef enum {
    DL_ST_QUEUED = 0,
    DL_ST_RUNNING,
    DL_ST_DONE,
    DL_ST_FAILED,
    DL_ST_CANCELLED
} DlJobState;

typedef struct {
    JfItem   item;
    uint64_t file_bytes;
    int64_t  updated_at;
    int      pos_dirty;
    int      is_downloading;
} DlLocalEntry;

typedef struct {
    int        job_id;
    DlJobState state;
    char       item_id[48];
    char       title[256];
    char       subtitle[256];
    int        audio_idx;
    int        sub_idx;
    int        quality;
    int        dl_mode;
    uint64_t   cur_bytes;
    uint64_t   est_total_bytes;
    int        total_is_est;
    double     speed_bps;
    char       error[160];
} DlJobSnap;

typedef struct {
    int      item_count;
    uint64_t used_bytes;
    uint64_t free_bytes;
    int      active_jobs;
    int      queued_jobs;
    int      has_active;
    DlJobSnap active_snap;
} DlStats;

int      dl_init(const JfConfig *cfg, const JfSession *sess, const char *download_dir);
void     dl_shutdown(void);
void     dl_update_session(const JfConfig *cfg, const JfSession *sess);
void     dl_rescan(void);
uint32_t dl_index_generation(void);

/* Enqueue single item or season batch. Returns >0 job_id (or count), 0 if duplicate, -1 on error. */
int dl_enqueue_item(const JfItem *item, int audio_idx, int sub_idx, int quality, int dl_mode);
int dl_enqueue_season(const JfItemList *episodes, int quality, int dl_mode, const char *pref_sub_lang);

int  dl_cancel_job(int job_id);
int  dl_retry_job(int job_id);
void dl_clear_finished_jobs(void);
int  dl_get_jobs(DlJobSnap *out, int max_count);
void dl_get_stats(DlStats *out);

/* Local library queries */
int  dl_list_items(DlLocalEntry *out, int max_count);
int  dl_has_local_video(const char *item_id);
int  dl_get_local_video_path(const char *item_id, char *path_out, size_t path_sz);
int  dl_read_local_poster(const char *item_id, uint8_t **data, size_t *len);
int  dl_is_item_downloading(const char *item_id);
int  dl_delete_item(const char *item_id);

/* Offline watch position persistence & sync */
int  dl_update_local_pos(const char *item_id, double pos_sec, int played);
int  dl_sync_pending_progress(const JfConfig *cfg, const JfSession *sess);

void dl_fmt_bytes(uint64_t bytes, char *buf, size_t sz);

#endif
