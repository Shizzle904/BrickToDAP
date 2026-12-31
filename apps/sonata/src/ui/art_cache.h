#ifndef ART_CACHE_H
#define ART_CACHE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ART_THB_MAGIC      0x54484231u
#define ART_THB_DIR        "cache/thumbs"
#define ART_THB_MAX_BYTES  (40ULL * 1024ULL * 1024ULL)
#define ART_THB_TRIM_BYTES (32ULL * 1024ULL * 1024ULL)
#define ART_GEN_DIR        "cache/covers"
#define ART_GEN_MAX_BYTES  (8ULL * 1024ULL * 1024ULL)
#define ART_GEN_TRIM_BYTES (6ULL * 1024ULL * 1024ULL)

uint64_t art_cache_fnv_update(uint64_t h, const void *data, size_t n);
uint64_t art_cache_sampled_hash(const uint8_t *px, int size);
int      art_cache_thumb_key(const char *song_path, const char *album, int size,
                             const char *dir, char *out_path, size_t out_n);
int      art_cache_load(const char *thb_path, int size, uint8_t **out_px);
int      art_cache_save_raw(const char *thb_path, const uint8_t *px, int size);
int      art_cache_prune_dir(const char *dir, unsigned long long max_bytes,
                             unsigned long long trim_bytes);

#ifdef __cplusplus
}
#endif

#endif /* ART_CACHE_H */
