/* Benchmark for the prototype convolver.
 *   irbench matrix [seconds-per-case]      cost table as CSV
 *   irbench play <backend> <seconds>       real-time cascade to stdout (S32_LE 44.1k stereo)
 * Both accept  --khz N --cores N  before the mode: a temporary request to
 * powertuner_daemon that it drops when this process exits (screen must be on). */
#define _GNU_SOURCE
#include "convolver.h"
#include <fcntl.h>
#include <math.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now(clockid_t id) {
    struct timespec t;
    clock_gettime(id, &t);
    return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec;
}

static int cur_khz(void) {
    FILE *f = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "r");
    int v = -1;
    if (f) { if (fscanf(f, "%d", &v) != 1) v = -1; fclose(f); }
    return v;
}

static void tune(int khz, int cores) {
    int fd = open("/tmp/powertuner.ctl", O_WRONLY | O_NONBLOCK);
    if (fd < 0) { fprintf(stderr, "no powertuner pipe\n"); return; }
    char cmd[64];
    int n = snprintf(cmd, sizeof(cmd), "app_tune %d %d 0 %d\n", khz, cores, (int)getpid());
    if (write(fd, cmd, (size_t)n) != n) fprintf(stderr, "powertuner write failed\n");
    close(fd);
}

static uint32_t g_seed = 7;
static float noise(void) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (float)((int32_t)g_seed) / 2147483648.0f;
}

static CvIr make_ir(int channels, int frames) {
    CvIr ir = { { 0 }, channels, frames, 44100, 0 };
    for (int c = 0; c < channels; c++) {
        ir.ch[c] = malloc((size_t)frames * sizeof(float));
        for (int i = 0; i < frames; i++) ir.ch[c][i] = noise() * expf(-5.0f * (float)i / (float)frames);
        float e = 0;
        for (int i = 0; i < frames; i++) e += ir.ch[c][i] * ir.ch[c][i];
        for (int i = 0; i < frames; i++) ir.ch[c][i] *= 0.5f / sqrtf(e);
    }
    return ir;
}
static void free_ir(CvIr *ir) { for (int c = 0; c < ir->channels; c++) free(ir->ch[c]); }

static void bench_case(CvBackend be, int block, int irlen, int channels, double seconds) {
    CvIr ir = make_ir(channels, irlen);
    Conv *c = cv_create(&ir, block, be, 1.0f);
    free_ir(&ir);
    if (!c) { fprintf(stderr, "create failed: %s\n", cv_backend_name(be)); return; }
    float *in = malloc((size_t)block * 8), *out = malloc((size_t)block * 8);
    for (int i = 0; i < block * 2; i++) in[i] = noise() * 0.5f;

    int warm = be == CV_DIRECT_F ? 2 : irlen / block + 2;
    for (int i = 0; i < warm; i++) cv_process(c, in, out);

    double cpu0 = now(CLOCK_THREAD_CPUTIME_ID), wall0 = now(CLOCK_MONOTONIC), worst = 0;
    long blocks = 0;
    volatile float sink = 0;
    int khz_before = cur_khz();
    do {
        double t = now(CLOCK_MONOTONIC);
        cv_process(c, in, out);
        t = now(CLOCK_MONOTONIC) - t;
        if (t > worst) worst = t;
        sink += out[0];
        blocks++;
    } while (now(CLOCK_MONOTONIC) - wall0 < seconds || blocks < 8);
    double cpu = now(CLOCK_THREAD_CPUTIME_ID) - cpu0;

    double avg = cpu / (double)blocks;
    printf("%s,%d,%d,%d,%.1f,%.1f,%.3f,%.1f,%d,%d\n", cv_backend_name(be), block, irlen, channels,
           avg * 1e6, worst * 1e6, 100.0 * avg / ((double)block / 44100.0),
           (double)cv_memory_bytes(c) / 1024.0, khz_before, cur_khz());
    fflush(stdout);
    free(in);
    free(out);
    cv_destroy(c);
}

static void matrix(double seconds) {
    static const int blocks[] = { 512, 1024, 2048, 4096 };
    static const int lens[] = { 2048, 16384, 65536 };
    printf("backend,block,ir_frames,ir_channels,us_per_block,us_worst,core_pct_44k1,mem_kB,khz_start,khz_end\n");
    for (int be = 0; be < CV_DIRECT_F; be++) {
        if (!cv_backend_available((CvBackend)be)) continue;
        for (int l = 0; l < 3; l++)
            for (int b = 0; b < 4; b++)
                for (int ch = 2; ch <= 4; ch += 2) bench_case((CvBackend)be, blocks[b], lens[l], ch, seconds);
    }
    static const int fir[] = { 128, 256, 512, 1024, 2048, 4096 };
    for (int i = 0; i < 6; i++) bench_case(CV_DIRECT_F, 1024, fir[i], 2, seconds);
}

/* Acceptance case from the issue: a short headphone EQ IR followed by a long
 * stereo space IR, paced by whatever reads stdout (aplay). */
static int play(CvBackend be, int seconds) {
    enum { BLOCK = 2048, CHUNK = 1024, RATE = 44100 };
    CvIr eq = make_ir(2, 4096), space = make_ir(2, CV_MAX_IR_FRAMES);
    CvStream *a = cvs_create(cv_create(&eq, BLOCK, be, 1.0f), BLOCK, RATE);
    CvStream *b = cvs_create(cv_create(&space, BLOCK, be, 1.0f), BLOCK, RATE);
    free_ir(&eq);
    free_ir(&space);
    if (!a || !b) return 1;
    cvs_set_mix(b, 0.3f);
    float in[CHUNK * 2], mid[CHUNK * 2], out[CHUNK * 2];
    int32_t pcm[CHUNK * 2];
    double cpu0 = now(CLOCK_PROCESS_CPUTIME_ID), wall0 = now(CLOCK_MONOTONIC), worst = 0;
    double khz_sum = 0;
    long chunks = (long)seconds * RATE / CHUNK;
    for (long n = 0; n < chunks; n++) {
        for (int i = 0; i < CHUNK * 2; i++) in[i] = noise() * 0.01f;    /* about -40 dBFS */
        double t = now(CLOCK_MONOTONIC);
        cvs_process(a, in, mid, CHUNK);
        cvs_process(b, mid, out, CHUNK);
        t = now(CLOCK_MONOTONIC) - t;
        if (t > worst) worst = t;
        for (int i = 0; i < CHUNK * 2; i++) {
            float v = out[i] > 1 ? 1 : (out[i] < -1 ? -1 : out[i]);
            pcm[i] = (int32_t)((double)v * 2147483000.0);
        }
        if (fwrite(pcm, sizeof(int32_t), CHUNK * 2, stdout) != CHUNK * 2) break;
        khz_sum += cur_khz();
    }
    double cpu = now(CLOCK_PROCESS_CPUTIME_ID) - cpu0, wall = now(CLOCK_MONOTONIC) - wall0;
    fprintf(stderr, "play %s: audio %ds wall %.1fs cpu %.2fs = %.2f%% of one core, worst chunk %.1f ms, mean %.0f kHz\n",
            cv_backend_name(be), seconds, wall, cpu, 100.0 * cpu / seconds, worst * 1e3, khz_sum / (double)chunks);
    cvs_destroy(a);
    cvs_destroy(b);
    return 0;
}

int main(int argc, char **argv) {
    int khz = 0, cores = 4, i = 1;
    for (; i + 1 < argc && argv[i][0] == '-'; i += 2) {
        if (!strcmp(argv[i], "--khz")) khz = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--cores")) cores = atoi(argv[i + 1]);
    }
    if (khz > 0) { tune(khz, cores); usleep(2000000); fprintf(stderr, "cpu0 now %d kHz\n", cur_khz()); }
    const char *mode = i < argc ? argv[i] : "matrix";
    int rc = 0;
    if (!strcmp(mode, "play") && i + 2 < argc) {
        rc = play((CvBackend)atoi(argv[i + 1]), atoi(argv[i + 2]));
    } else {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(0, &set);
        sched_setaffinity(0, sizeof(set), &set);
        matrix(i + 1 < argc ? atof(argv[i + 1]) : 0.4);
    }
    if (khz > 0) tune(0, 0);
    return rc;
}
