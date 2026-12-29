#ifndef KIKOERU_STREAM_POLICY_H
#define KIKOERU_STREAM_POLICY_H

/* Classifies an ffmpeg track decode exit (mirrors engine.c return codes):
 *   1  = normal end (exit_ok, or ended within 2 s of known duration)
 *  -1  = failed before producing any audio
 *  -2  = recoverable mid-stream HTTP drop (caller should retry from elapsed_sec) */
static inline int kikoeru_classify_stream_exit(int is_http, int got_audio, int exit_ok,
                                               double elapsed_sec, double duration_sec)
{
    if (exit_ok) return 1;
    if (!got_audio) return -1;
    if (is_http && (duration_sec <= 0.0 || elapsed_sec < duration_sec - 2.0)) {
        return -2;
    }
    return 1;
}

/* Exponential backoff delays (ms) for mid-stream reconnect attempts, -1 = give up. */
static inline int kikoeru_stream_retry_delay_ms(int attempt)
{
    static const int k_delays[] = { 1000, 2000, 4000 };
    if (attempt < 0 || attempt >= (int)(sizeof(k_delays) / sizeof(k_delays[0]))) return -1;
    return k_delays[attempt];
}

/* Builds prefetch candidate indices (repeat_mode: 0=none, 1=all, 2=one).
 * Keeps current track index in the pool (after next track) so replay/seekback
 * does not re-fetch from the server. */
static inline int kikoeru_prefetch_candidates(int cur_idx, int queue_count, int repeat_mode,
                                              int lookahead, int *out, int out_cap)
{
    if (!out || out_cap <= 0 || queue_count <= 0 || cur_idx < 0 || cur_idx >= queue_count) {
        return 0;
    }
    int nc = 0;
    if (repeat_mode == 2 /* REPEAT_ONE */) {
        out[nc++] = cur_idx;
        return nc;
    }
    /* Next track first for gapless transition */
    int next1 = cur_idx + 1;
    if (next1 >= queue_count) {
        next1 = (repeat_mode == 1 /* REPEAT_ALL */) ? 0 : -1;
    }
    if (next1 >= 0 && next1 != cur_idx && nc < out_cap) {
        out[nc++] = next1;
    }
    /* Retain current track index in cache pool (#31 S03) */
    if (nc < out_cap) {
        out[nc++] = cur_idx;
    }
    for (int k = 2; k <= lookahead && nc < out_cap; k++) {
        int ni = cur_idx + k;
        if (ni >= queue_count) {
            if (repeat_mode == 1 /* REPEAT_ALL */) ni %= queue_count;
            else break;
        }
        int dup = 0;
        for (int j = 0; j < nc; j++) {
            if (out[j] == ni) { dup = 1; break; }
        }
        if (!dup) out[nc++] = ni;
    }
    return nc;
}

#endif
