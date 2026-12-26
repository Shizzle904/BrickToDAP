/* Host-side unit tests for atomic JSON file helpers and Jellyfin download queue persistence. */
#define _POSIX_C_SOURCE 200809L

#include "brick_json_file.h"
#include "download.h"
#include "jellyfin.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Lightweight stubs for brick_platform keep-awake hooks referenced by apps/jellyfin/src/download.c */
void bp_keep_awake_acquire(const char *owner) { (void)owner; }
void bp_keep_awake_release(const char *owner) { (void)owner; }

static void test_brick_json_file(void) {
    char dir[] = "/tmp/test_bjf_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char path[160], bad[180];
    snprintf(path, sizeof(path), "%s/sample.json", dir);
    snprintf(bad, sizeof(bad), "%s.bad", path);

    /* Missing file -> returns 0, no quarantine */
    cJSON *root = NULL;
    int quar = 0;
    assert(bi_json_file_load_checked(path, 4096, &root, &quar) == 0);
    assert(root == NULL && quar == 0);

    /* Atomic save & roundtrip */
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddNumberToObject(obj, "schema_version", 1);
    cJSON_AddStringToObject(obj, "name", "BrickDemo");
    assert(bi_json_file_save_atomic(path, obj) == 0);
    cJSON_Delete(obj);

    assert(bi_json_file_load_checked(path, 4096, &root, &quar) == 1 && root != NULL);
    assert(cJSON_GetObjectItemCaseSensitive(root, "schema_version")->valueint == 1);
    assert(strcmp(cJSON_GetObjectItemCaseSensitive(root, "name")->valuestring, "BrickDemo") == 0);
    cJSON_Delete(root);

    /* Oversized file -> quarantined to .bad */
    assert(bi_json_file_load_checked(path, 4, &root, &quar) == -1 && quar == 1);
    assert(access(bad, F_OK) == 0 && access(path, F_OK) != 0);
    unlink(bad);

    /* Malformed JSON -> quarantined to .bad */
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fputs("{not valid json", fp);
    fclose(fp);
    assert(bi_json_file_load_checked(path, 4096, &root, &quar) == -1 && quar == 1);
    assert(access(bad, F_OK) == 0);
    unlink(bad);
    rmdir(dir);
}

static void test_jellyfin_queue_persistence(void) {
    char dir[] = "/tmp/test_jf_q_XXXXXX";
    assert(mkdtemp(dir) != NULL);
    char qpath[160], qbad[180], tdir[180], tpart[220];
    snprintf(qpath, sizeof(qpath), "%s/queue.json", dir);
    snprintf(qbad, sizeof(qbad), "%s.bad", qpath);
    snprintf(tdir, sizeof(tdir), "%s/JF_oldtx", dir);
    snprintf(tpart, sizeof(tpart), "%s/video.mp4.tpart", tdir);

    /* Seed stale transcode .tpart and corrupt queue.json */
    assert(mkdir(tdir, 0755) == 0);
    FILE *tp = fopen(tpart, "wb");
    assert(tp != NULL);
    fputs("stale", tp);
    fclose(tp);
    FILE *cor = fopen(qpath, "wb");
    assert(cor != NULL);
    fputs("{\"schema_version\":99,\"jobs\":[]}", cor);
    fclose(cor);

    JfConfig cfg;
    JfSession sess;
    jf_config_init_defaults(&cfg);
    jf_session_init(&sess); /* empty token keeps worker idle so no network I/O occurs */
    snprintf(sess.token, sizeof(sess.token), "%s", "");
    assert(dl_init(&cfg, &sess, dir) == 0);
    assert(access(tpart, F_OK) != 0); /* .tpart cleaned */
    assert(access(qbad, F_OK) == 0);  /* unsupported schema quarantined */
    unlink(qbad);

    /* Batch enqueue season (2 episodes -> single atomic save) */
    JfItem eps_arr[2];
    memset(eps_arr, 0, sizeof(eps_arr));
    snprintf(eps_arr[0].id, sizeof(eps_arr[0].id), "ep001");
    snprintf(eps_arr[0].name, sizeof(eps_arr[0].name), "Episode 1");
    snprintf(eps_arr[0].series_name, sizeof(eps_arr[0].series_name), "Demo Show");
    snprintf(eps_arr[1].id, sizeof(eps_arr[1].id), "ep002");
    snprintf(eps_arr[1].name, sizeof(eps_arr[1].name), "Episode 2");
    snprintf(eps_arr[1].series_name, sizeof(eps_arr[1].series_name), "Demo Show");
    JfItemList list = { eps_arr, 2, 2 };
    assert(dl_enqueue_season(&list, JF_QUAL_DIRECT, JF_DL_DIRECT, "zho") == 2);
    dl_shutdown();

    /* Inject invalid traversal entry + RUNNING entry to verify recovery sanitization */
    cJSON *root = NULL;
    assert(bi_json_file_load_checked(qpath, 512 * 1024, &root, NULL) == 1);
    cJSON *jobs = cJSON_GetObjectItemCaseSensitive(root, "jobs");
    assert(cJSON_GetArraySize(jobs) == 2);
    cJSON *evil = cJSON_CreateObject();
    cJSON_AddStringToObject(evil, "item_id", "../escape");
    cJSON_AddNumberToObject(evil, "state", 0);
    cJSON_AddItemToArray(jobs, evil);
    cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(jobs, 0), "state")->valueint = (int)DL_ST_RUNNING;
    assert(bi_json_file_save_atomic(qpath, root) == 0);
    cJSON_Delete(root);

    /* Verify queue.json contains zero credential keywords */
    FILE *fr = fopen(qpath, "rb");
    assert(fr != NULL);
    char qbuf[4096];
    size_t nr = fread(qbuf, 1, sizeof(qbuf) - 1, fr);
    fclose(fr);
    qbuf[nr] = '\0';
    assert(strstr(qbuf, "token") == NULL && strstr(qbuf, "password") == NULL && strstr(qbuf, "api_key") == NULL);

    /* Restart restores 2 valid jobs as QUEUED and drops ../escape */
    assert(dl_init(&cfg, &sess, dir) == 0);
    DlJobSnap snaps[8];
    int n = dl_get_jobs(snaps, 8);
    assert(n == 2);
    assert(strcmp(snaps[0].item_id, "ep001") == 0 && snaps[0].state == DL_ST_QUEUED);
    assert(strcmp(snaps[1].item_id, "ep002") == 0 && snaps[1].state == DL_ST_QUEUED);
    assert(dl_cancel_job(snaps[0].job_id) == 0);
    dl_shutdown();

    /* After restart, cancelled job must NOT reappear */
    assert(dl_init(&cfg, &sess, dir) == 0);
    n = dl_get_jobs(snaps, 8);
    assert(n == 1 && strcmp(snaps[0].item_id, "ep002") == 0);
    dl_shutdown();

    unlink(qpath);
    rmdir(tdir);
    rmdir(dir);
}

int main(void) {
    test_brick_json_file();
    test_jellyfin_queue_persistence();
    puts("test_dl_queue: OK");
    return 0;
}
