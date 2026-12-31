#ifndef JELLYFIN_H
#define JELLYFIN_H

#include <stddef.h>
#include <stdint.h>

#define JF_MAX_STREAMS 16
#define JF_MAX_LIBS    24
#define JF_MAX_SERVERS 6

typedef enum {
    JF_QUAL_480P = 0,
    JF_QUAL_540P = 1,
    JF_QUAL_720P = 2,
    JF_QUAL_DIRECT = 3,
    JF_QUAL_COUNT
} JfQuality;

typedef enum {
    JF_DL_TRANSCODE = 0,
    JF_DL_DIRECT = 1
} JfDownloadMode;

typedef enum {
    JF_SORT_DATE_ADDED = 0,
    JF_SORT_NAME_ASC   = 1,
    JF_SORT_NAME_DESC  = 2,
    JF_SORT_YEAR_DESC  = 3,
    JF_SORT_RATING     = 4,
    JF_SORT_RANDOM     = 5,
    JF_SORT_COUNT
} JfSortMode;

typedef struct {
    char server[256];
    char servers[JF_MAX_SERVERS][256];
    int  server_count;
    int  active_server;
    char username[128];
    char password[128];
    char download_dir[256];
    int  quality;       /* JfQuality */
    int  download_mode; /* JfDownloadMode */
    char sub_lang[32];  /* Preferred subtitle language code, e.g. "zho" */
} JfConfig;

typedef struct {
    char token[128];
    char user_id[64];
    char user_name[128];
    char server_name[128];
    char server_version[32];
    char device_id[64];
    int  quick_connect_enabled;
} JfSession;

typedef struct {
    char id[48];
    char name[128];
    char collection_type[32];
} JfLibrary;

typedef struct {
    int  index;
    char codec[24];
    char lang[16];
    char title[96];
    int  is_default;
    int  is_external;
} JfStreamInfo;

typedef struct {
    char id[48];
    char name[256];
    char type[24];         /* Movie, Series, Season, Episode, Video, BoxSet */
    char series_id[48];
    char series_name[256];
    char season_id[48];
    char image_id[48];     /* Best ID for fetching poster */
    int  season_num;
    int  episode_num;
    int  year;
    double duration_sec;
    double resume_sec;
    double rating;
    int  played;
    int  is_folder;
    int  unplayed_count;
    int  has_image;
    char overview[768];
    char media_source_id[64];
    char container[24];
    uint64_t size_bytes;
    int  bitrate;
    int  video_w;
    int  video_h;
    double video_dar;
    char video_codec[24];
    char video_profile[32];
    char video_pix_fmt[24];
    char video_range[24];
    int  video_bit_depth;
    double video_fps;
    int  audio_count;
    JfStreamInfo audios[JF_MAX_STREAMS];
    int  sub_count;
    JfStreamInfo subs[JF_MAX_STREAMS];
} JfItem;

typedef struct {
    JfItem *items;
    int     count;
    int     total;
} JfItemList;

typedef struct {
    int  quality;        /* JfQuality */
    int  download_mode;  /* JfDownloadMode */
    int  sort_mode;      /* JfSortMode */
    int  scale_mode;     /* 0=fit, 1=fill, 2=stretch */
    int  audio_delay_ms; /* -300 .. 0 ms, step 25 */
    int  theme_override; /* 0=system, 1=dark */
    int  hw_decode;      /* 0=auto (Cedar HW), 1=sw_only */
    char shader[128];
} JfAppSettings;

void jf_config_init_defaults(JfConfig *cfg);
int  jf_config_add_server(JfConfig *cfg, const char *url);
int  jf_config_select_server(JfConfig *cfg, int idx);
int  jf_config_cycle_server(JfConfig *cfg, int dir);
int  jf_load_config(const char *path, JfConfig *cfg);
int  jf_save_config(const char *path, const JfConfig *cfg);

void jf_app_settings_init(JfAppSettings *s);
int  jf_clamp_audio_delay_ms(int ms);
int  jf_load_app_cfg(const char *path, JfAppSettings *s);
int  jf_save_app_cfg(const char *path, const JfAppSettings *s);
void jf_redact_url(const char *url, char *out, size_t out_sz);

void jf_session_init(JfSession *sess);
int  jf_load_session(const char *path, JfSession *sess);
int  jf_save_session(const char *path, const JfSession *sess);
void jf_clear_session(const char *path, JfSession *sess);

/* Public & Auth */
int jf_check_public_info(const JfConfig *cfg, JfSession *sess, char *err, size_t err_sz);
int jf_auth_password(const JfConfig *cfg, JfSession *sess, char *err, size_t err_sz);
int jf_qc_initiate(const JfConfig *cfg, const JfSession *sess, char *code_out, size_t code_sz,
                   char *secret_out, size_t secret_sz, char *err, size_t err_sz);
int jf_qc_poll(const JfConfig *cfg, const JfSession *sess, const char *secret,
               int *authenticated_out, char *err, size_t err_sz);
int jf_qc_authenticate(const JfConfig *cfg, JfSession *sess, const char *secret,
                       char *err, size_t err_sz);
int jf_validate_session(const JfConfig *cfg, JfSession *sess, char *err, size_t err_sz);

/* Browsing */
int jf_get_libraries(const JfConfig *cfg, const JfSession *sess,
                     JfLibrary *out, int max_count, int *out_count, char *err, size_t err_sz);
int jf_get_resume(const JfConfig *cfg, const JfSession *sess, int limit,
                  JfItemList *out, char *err, size_t err_sz);
int jf_get_latest(const JfConfig *cfg, const JfSession *sess, int limit,
                  JfItemList *out, char *err, size_t err_sz);
int jf_get_library_items(const JfConfig *cfg, const JfSession *sess, const char *parent_id,
                         int start_index, int limit, int sort_mode, const char *search_term,
                         JfItemList *out, char *err, size_t err_sz);
int jf_get_seasons(const JfConfig *cfg, const JfSession *sess, const char *series_id,
                   JfItemList *out, char *err, size_t err_sz);
int jf_get_episodes(const JfConfig *cfg, const JfSession *sess, const char *series_id,
                    const char *season_id, JfItemList *out, char *err, size_t err_sz);
int jf_get_item_detail(const JfConfig *cfg, const JfSession *sess, const char *item_id,
                       JfItem *out, char *err, size_t err_sz);
void jf_item_list_free(JfItemList *list);

const char *jf_sort_label(int sort_mode);

/* Poster & stream helpers */
int jf_fetch_poster(const JfConfig *cfg, const JfSession *sess, const char *item_id,
                    int max_w, uint8_t **out_data, size_t *out_len);

void jf_quality_params(int quality, int *out_max_w, int *out_max_h,
                       int *out_dec_w, int *out_dec_h, int *out_vbitrate, int *out_fps);
void jf_effective_transcode_bitrates(const JfItem *item, int quality,
                                     int *out_vbitrate, int *out_abitrate);
const char *jf_quality_label(int quality);

int jf_pick_default_audio(const JfItem *item);
int jf_pick_default_sub(const JfItem *item, const char *pref_lang);

void jf_build_stream_url(const JfConfig *cfg, const JfSession *sess, const JfItem *item,
                         int audio_idx, int sub_idx, int quality, double start_sec,
                         const char *play_session_id, char *out, size_t out_sz);
int jf_prepare_hls_playlist(const char *m3u8_url, double start_sec,
                            const char *out_m3u8_path, double *rem_sec_out,
                            char *err, size_t err_sz);
void jf_build_download_url(const JfConfig *cfg, const JfSession *sess, const JfItem *item,
                           int audio_idx, int sub_idx, int quality, int dl_mode,
                           char *out, size_t out_sz);
void jf_build_download_url_ex(const JfConfig *cfg, const JfSession *sess, const JfItem *item,
                              int audio_idx, int sub_idx, int quality, int dl_mode,
                              const char *play_session_id, char *out, size_t out_sz);
void jf_build_auth_header(const JfSession *sess, char *out, size_t out_sz);

/* Playback reporting, active transcode cleanup & watched toggle */
int jf_report_playing(const JfConfig *cfg, const JfSession *sess, const char *action,
                      const JfItem *item, double pos_sec, int paused, int is_direct,
                      const char *play_session_id);
int jf_stop_active_encoding(const JfConfig *cfg, const JfSession *sess, const char *play_session_id);
int jf_set_played(const JfConfig *cfg, const JfSession *sess, const char *item_id, int played);

#endif
