#define _POSIX_C_SOURCE 200809L
#include "shader.h"
#include "brick_ui.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef enum {
    RA_SCALE_SOURCE = 0,
    RA_SCALE_VIEWPORT,
    RA_SCALE_ABSOLUTE
} RaScaleType;

typedef enum {
    RA_WRAP_CLAMP = 0,
    RA_WRAP_REPEAT,
    RA_WRAP_MIRRORED
} RaWrapMode;

typedef struct {
    char name[64];
    float value;
} RaParam;

typedef struct {
    char   name[64];
    char   path[512];
    int    linear;
    int    wrap_mode;
    GLuint tex;
} RaLut;

typedef struct {
    char        glsl_path[512];
    char        alias[64];
    int         filter_linear; /* -1 = default (linear), 0 = nearest, 1 = linear */
    int         wrap_mode;
    int         scale_type_x;
    int         scale_type_y;
    float       scale_x;
    float       scale_y;
    int         frame_count_mod;
    char       *src_raw;
    GLuint      prog;
    GLuint      fbo;
    GLuint      tex;
    int         fbo_w;
    int         fbo_h;
    int         fbo_lin;
    int         fbo_wrap;
    GLint       u_mvp;
    GLint       u_fc;
    GLint       u_fd;
    GLint       u_isz;
    GLint       u_tsz;
    GLint       u_osz;
    GLint       u_oisz;
    GLint       u_otsz;
    GLint       u_tex;
    GLint       u_orig;
    GLint       u_param[RA_MAX_PARAMS];
    GLint       u_prev_tex[RA_MAX_PASSES];
    GLint       u_prev_isz[RA_MAX_PASSES];
    GLint       u_prev_tsz[RA_MAX_PASSES];
    GLint       u_alias_tex[RA_MAX_PASSES];
    GLint       u_alias_isz[RA_MAX_PASSES];
    GLint       u_alias_tsz[RA_MAX_PASSES];
    GLint       u_lut[RA_MAX_LUTS];
} RaPass;

typedef struct {
    char   key[64];
    float  val;
} RaOverride;

static int        g_preset_loaded = 0;
static int        g_gl_ready      = 0;
static int        g_failed        = 0;
static char       g_err_msg[192]  = "";
static int        g_has_pending_err = 0;
static char       g_shader_root[512] = "";

static RaPass     g_passes[RA_MAX_PASSES];
static int        g_pass_cnt = 0;
static RaParam    g_params[RA_MAX_PARAMS];
static int        g_param_cnt = 0;
static RaOverride g_overrides[RA_MAX_PARAMS];
static int        g_ovr_cnt = 0;
static RaLut      g_luts[RA_MAX_LUTS];
static int        g_lut_cnt = 0;

/* YUV420p -> RGB Pass 0 resources */
static GLuint     g_yuv_prog   = 0;
static GLint      g_yuv_u_y    = -1;
static GLint      g_yuv_u_u    = -1;
static GLint      g_yuv_u_v    = -1;
static GLuint     g_yuv_tex[3] = { 0, 0, 0 };
static int        g_yuv_w      = 0;
static int        g_yuv_h      = 0;
static uint64_t   g_yuv_gen    = 0;
static GLuint     g_orig_fbo   = 0;
static GLuint     g_orig_tex   = 0;
static int        g_orig_w     = 0;
static int        g_orig_h     = 0;
static int        g_orig_lin   = -1;
static int        g_orig_wrap  = -1;
static uint64_t   g_orig_gen   = 0;
static int        g_orig_sx    = 0;
static int        g_orig_sy    = 0;
static int        g_orig_sw    = 0;
static int        g_orig_sh    = 0;
static GLuint     g_quad_vbo   = 0;
static float      g_vbo_u0     = -1.0f;
static float      g_vbo_v0     = -1.0f;
static float      g_vbo_u1     = -1.0f;
static float      g_vbo_v1     = -1.0f;
static GLint      g_max_tex_units = 8;
static GLint      g_max_tex_size  = 2048;

static GLuint     g_stale_progs[64];
static int        g_stale_prog_cnt = 0;
static GLuint     g_stale_fbos[64];
static int        g_stale_fbo_cnt  = 0;
static GLuint     g_stale_texs[128];
static int        g_stale_tex_cnt  = 0;

/* Cached SDL target texture for SDL_Renderer bridge */
static SDL_Texture  *g_out_tex    = NULL;
static SDL_Renderer *g_out_ren    = NULL;
static int           g_out_w      = 0;
static int           g_out_h      = 0;
static uint64_t      g_out_frame_gen = 0;
static int           g_out_sx     = 0;
static int           g_out_sy     = 0;
static int           g_out_sw     = 0;
static int           g_out_sh     = 0;

/* ---------------- Small Utilities ---------------- */
static void set_err(char *out, size_t out_sz, const char *msg) {
    snprintf(g_err_msg, sizeof(g_err_msg), "%s", msg ? msg : "shader error");
    if (out && out_sz > 0) snprintf(out, out_sz, "%s", g_err_msg);
}

static int ends_with_ci(const char *s, const char *sfx) {
    size_t sl = strlen(s), xl = strlen(sfx);
    if (sl < xl) return 0;
    return strcasecmp(s + sl - xl, sfx) == 0;
}

static int cmp_entries(const void *a, const void *b) {
    const ShaderEntry *sa = (const ShaderEntry *)a;
    const ShaderEntry *sb = (const ShaderEntry *)b;
    return strcasecmp(sa->file, sb->file);
}

static char *trim_ws(char *s) {
    while (*s && (unsigned char)*s <= ' ') s++;
    size_t l = strlen(s);
    while (l > 0 && (unsigned char)s[l - 1] <= ' ') s[--l] = '\0';
    return s;
}

static void strip_quotes(char *s) {
    size_t l = strlen(s);
    if (l >= 2 && ((s[0] == '"' && s[l - 1] == '"') || (s[0] == '\'' && s[l - 1] == '\''))) {
        memmove(s, s + 1, l - 2);
        s[l - 2] = '\0';
    }
}

static void strip_unquoted_comment(char *s) {
    int in_q = 0;
    char q = 0;
    for (size_t i = 0; s[i]; i++) {
        if (!in_q && (s[i] == '"' || s[i] == '\'')) {
            in_q = 1;
            q = s[i];
        } else if (in_q && s[i] == q) {
            in_q = 0;
        } else if (!in_q && (s[i] == '#' || (s[i] == '/' && s[i + 1] == '/'))) {
            s[i] = '\0';
            break;
        }
    }
}

static void dir_of_path(const char *path, char *out, size_t out_sz) {
    const char *sl = strrchr(path, '/');
    const char *bs = strrchr(path, '\\');
    if (bs && (!sl || bs > sl)) sl = bs;
    if (!sl) {
        snprintf(out, out_sz, ".");
        return;
    }
    size_t len = (size_t)(sl - path);
    if (len == 0) { snprintf(out, out_sz, "/"); return; }
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, path, len);
    out[len] = '\0';
}

static int has_parent_traversal(const char *rel) {
    const char *p = rel;
    while (*p) {
        const char *sep = p;
        while (*sep && *sep != '/' && *sep != '\\') sep++;
        size_t seg_len = (size_t)(sep - p);
        if (seg_len == 2 && p[0] == '.' && p[1] == '.') return 1;
        if (!*sep) break;
        p = sep + 1;
    }
    return 0;
}

static int is_path_within_root(const char *cand, const char *root) {
    if (!cand || !cand[0] || !root || !root[0]) return 0;
    char *rc = realpath(cand, NULL);
    char *rr = realpath(root, NULL);
    int ok = 0;
    if (rc && rr) {
        size_t rl = strlen(rr);
        if (strncmp(rc, rr, rl) == 0 && (rc[rl] == '\0' || rc[rl] == '/')) {
            ok = 1;
        }
    }
    free(rc);
    free(rr);
    return ok;
}

static int join_rel_path(const char *base_dir, const char *rel, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return -1;
    out[0] = '\0';
    if (!rel || !rel[0] || !base_dir || !base_dir[0]) return -1;
    if (rel[0] == '/' || rel[0] == '\\' ||
        (isalpha((unsigned char)rel[0]) && rel[1] == ':')) {
        return -1;
    }
    if (has_parent_traversal(rel)) return -1;
    while (rel[0] == '.' && (rel[1] == '/' || rel[1] == '\\')) rel += 2;
    if (!rel[0]) return -1;

    char joined[512];
    int n = snprintf(joined, sizeof(joined), "%s/%s", base_dir, rel);
    if (n < 0 || (size_t)n >= sizeof(joined) || (size_t)n >= out_sz) return -1;

    const char *root = g_shader_root[0] ? g_shader_root : base_dir;
    if (!is_path_within_root(joined, root)) return -1;

    snprintf(out, out_sz, "%s", joined);
    return 0;
}

static char *read_text_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || sz > 2 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rd] = '\0';
    if (out_len) *out_len = rd;
    return buf;
}

static int parse_bool_val(const char *v) {
    if (!v) return 0;
    return (strcasecmp(v, "true") == 0 || strcmp(v, "1") == 0 || strcasecmp(v, "yes") == 0);
}

static int parse_wrap_val(const char *v) {
    if (!v) return RA_WRAP_CLAMP;
    if (strcasecmp(v, "repeat") == 0) return RA_WRAP_REPEAT;
    if (strcasecmp(v, "mirrored_repeat") == 0) return RA_WRAP_MIRRORED;
    return RA_WRAP_CLAMP;
}

static int parse_scale_type(const char *v) {
    if (!v) return RA_SCALE_SOURCE;
    if (strcasecmp(v, "viewport") == 0) return RA_SCALE_VIEWPORT;
    if (strcasecmp(v, "absolute") == 0) return RA_SCALE_ABSOLUTE;
    return RA_SCALE_SOURCE;
}

static int is_pot(int v) {
    return v > 0 && (v & (v - 1)) == 0;
}

static GLenum wrap_to_gl(int w) {
    if (w == RA_WRAP_REPEAT) return GL_REPEAT;
    if (w == RA_WRAP_MIRRORED) return GL_MIRRORED_REPEAT;
    return GL_CLAMP_TO_EDGE;
}

static GLenum wrap_to_gl_safe(int w, int tw, int th) {
    if (!is_pot(tw) || !is_pot(th)) return GL_CLAMP_TO_EDGE;
    return wrap_to_gl(w);
}

static void queue_stale_prog(GLuint id) {
    if (id && g_stale_prog_cnt < (int)(sizeof(g_stale_progs) / sizeof(g_stale_progs[0]))) {
        g_stale_progs[g_stale_prog_cnt++] = id;
    }
}

static void queue_stale_fbo(GLuint id) {
    if (id && g_stale_fbo_cnt < (int)(sizeof(g_stale_fbos) / sizeof(g_stale_fbos[0]))) {
        g_stale_fbos[g_stale_fbo_cnt++] = id;
    }
}

static void queue_stale_tex(GLuint id) {
    if (id && g_stale_tex_cnt < (int)(sizeof(g_stale_texs) / sizeof(g_stale_texs[0]))) {
        g_stale_texs[g_stale_tex_cnt++] = id;
    }
}

static void flush_stale_gl(void) {
    if (!SDL_GL_GetCurrentContext()) return;
    for (int i = 0; i < g_stale_prog_cnt; i++) glDeleteProgram(g_stale_progs[i]);
    if (g_stale_fbo_cnt > 0) glDeleteFramebuffers(g_stale_fbo_cnt, g_stale_fbos);
    if (g_stale_tex_cnt > 0) glDeleteTextures(g_stale_tex_cnt, g_stale_texs);
    g_stale_prog_cnt = 0;
    g_stale_fbo_cnt = 0;
    g_stale_tex_cnt = 0;
}

/* ---------------- Directory Scanner ---------------- */
int shader_scan_dir(const char *dir_path, ShaderEntry *out, int max_count) {
    if (!out || max_count <= 0) return 0;
    int cnt = 0;
    memset(&out[cnt], 0, sizeof(ShaderEntry));
    snprintf(out[cnt].name, sizeof(out[cnt].name), "关闭");
    cnt++;

    if (!dir_path || !dir_path[0]) return cnt;
    snprintf(g_shader_root, sizeof(g_shader_root), "%s", dir_path);
    DIR *d = opendir(dir_path);
    if (!d) return cnt;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && cnt < max_count) {
        const char *fn = ent->d_name;
        if (fn[0] == '.') continue;
        int is_p = ends_with_ci(fn, ".glslp");
        int is_g = (!is_p && ends_with_ci(fn, ".glsl"));
        if (!is_p && !is_g) continue;

        size_t nl = strlen(fn);
        if (nl >= sizeof(out[cnt].file)) continue;
        ShaderEntry *e = &out[cnt];
        memset(e, 0, sizeof(*e));
        memcpy(e->file, fn, nl + 1);
        if (snprintf(e->path, sizeof(e->path), "%s/%s", dir_path, fn) >= (int)sizeof(e->path)) {
            continue;
        }
        size_t xl = is_p ? 6U : 5U;
        size_t stem = (nl > xl) ? (nl - xl) : nl;
        if (stem >= sizeof(e->name)) {
            stem = sizeof(e->name) - 1;
            while (stem > 0 && (((unsigned char)fn[stem]) & 0xC0) == 0x80) stem--;
        }
        memcpy(e->name, fn, stem);
        e->name[stem] = '\0';
        cnt++;
    }
    closedir(d);

    if (cnt > 2) {
        qsort(&out[1], (size_t)(cnt - 1), sizeof(ShaderEntry), cmp_entries);
    }
    return cnt;
}

/* ---------------- Parameter & Preset Parser ---------------- */
static void add_param(const char *name, float val) {
    for (int i = 0; i < g_param_cnt; i++) {
        if (strcmp(g_params[i].name, name) == 0) return;
    }
    if (g_param_cnt < RA_MAX_PARAMS) {
        snprintf(g_params[g_param_cnt].name, sizeof(g_params[g_param_cnt].name), "%s", name);
        g_params[g_param_cnt].value = val;
        g_param_cnt++;
    }
}

static void add_override(const char *name, float val) {
    for (int i = 0; i < g_ovr_cnt; i++) {
        if (strcmp(g_overrides[i].key, name) == 0) {
            g_overrides[i].val = val;
            return;
        }
    }
    if (g_ovr_cnt < RA_MAX_PARAMS) {
        snprintf(g_overrides[g_ovr_cnt].key, sizeof(g_overrides[g_ovr_cnt].key), "%s", name);
        g_overrides[g_ovr_cnt].val = val;
        g_ovr_cnt++;
    }
}

static void init_default_pass(RaPass *p) {
    memset(p, 0, sizeof(*p));
    p->filter_linear = -1;
    p->wrap_mode = RA_WRAP_CLAMP;
    p->scale_type_x = RA_SCALE_SOURCE;
    p->scale_type_y = RA_SCALE_SOURCE;
    p->scale_x = 1.0f;
    p->scale_y = 1.0f;
    p->fbo_lin = -1;
    p->fbo_wrap = -1;
    p->u_mvp = p->u_fc = p->u_fd = -1;
    p->u_isz = p->u_tsz = p->u_osz = -1;
    p->u_oisz = p->u_otsz = p->u_tex = p->u_orig = -1;
    for (int i = 0; i < RA_MAX_PARAMS; i++) p->u_param[i] = -1;
    for (int i = 0; i < RA_MAX_PASSES; i++) {
        p->u_prev_tex[i] = p->u_prev_isz[i] = p->u_prev_tsz[i] = -1;
        p->u_alias_tex[i] = p->u_alias_isz[i] = p->u_alias_tsz[i] = -1;
    }
    for (int i = 0; i < RA_MAX_LUTS; i++) p->u_lut[i] = -1;
}

static void extract_params_from_glsl(const char *src) {
    const char *p = src;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > 17 && len < 512) {
            const char *s = p;
            size_t slen = len;
            while (slen > 0 && (*s == ' ' || *s == '\t')) { s++; slen--; }
            if (slen > 17 && strncmp(s, "#pragma", 7) == 0) {
                char line[512];
                memcpy(line, s, slen);
                line[slen] = '\0';
                char kw[32] = "", pname[64] = "";
                const char *q1 = strchr(line, '"');
                const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
                if (sscanf(line + 7, "%31s %63s", kw, pname) == 2 &&
                    strcmp(kw, "parameter") == 0 && q2 != NULL) {
                    float defv = 0.0f;
                    if (sscanf(q2 + 1, "%f", &defv) == 1) {
                        add_param(pname, defv);
                    }
                }
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
}

static int parse_preset_file(const char *preset_path, char *err_out, size_t err_sz) {
    if (ends_with_ci(preset_path, ".glsl")) {
        char *src = read_text_file(preset_path, NULL);
        if (!src) {
            set_err(err_out, err_sz, "无法读取着色器文件");
            return -1;
        }
        g_pass_cnt = 1;
        init_default_pass(&g_passes[0]);
        snprintf(g_passes[0].glsl_path, sizeof(g_passes[0].glsl_path), "%s", preset_path);
        g_passes[0].src_raw = src;
        extract_params_from_glsl(src);
        return 0;
    }

    char *txt = read_text_file(preset_path, NULL);
    if (!txt) {
        set_err(err_out, err_sz, "无法读取着色器预设");
        return -1;
    }

    char base_dir[512];
    dir_of_path(preset_path, base_dir, sizeof(base_dir));

    /* Two passes over the .glslp text: first find shaders=N & textures=..., then per-pass properties */
    typedef struct { char key[96]; char val[512]; } KvPair;
    size_t kv_cap = 64, kv_cnt = 0;
    KvPair *kvs = (KvPair *)malloc(kv_cap * sizeof(KvPair));
    if (!kvs) { free(txt); set_err(err_out, err_sz, "内存不足"); return -1; }

    char *p = txt;
    while (*p) {
        char *eol = strchr(p, '\n');
        if (eol) *eol = '\0';
        strip_unquoted_comment(p);
        char *eq = strchr(p, '=');
        if (eq) {
            *eq = '\0';
            char *k = trim_ws(p);
            char *v = trim_ws(eq + 1);
            strip_quotes(v);
            if (k[0]) {
                if (kv_cnt == kv_cap) {
                    size_t ncap = kv_cap * 2;
                    KvPair *nk = (KvPair *)realloc(kvs, ncap * sizeof(KvPair));
                    if (!nk) break;
                    kvs = nk;
                    kv_cap = ncap;
                }
                snprintf(kvs[kv_cnt].key, sizeof(kvs[kv_cnt].key), "%s", k);
                snprintf(kvs[kv_cnt].val, sizeof(kvs[kv_cnt].val), "%s", v);
                kv_cnt++;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    free(txt);

    int declared_n = 0;
    for (size_t i = 0; i < kv_cnt; i++) {
        if (strcmp(kvs[i].key, "shaders") == 0) {
            declared_n = atoi(kvs[i].val);
        } else if (strcmp(kvs[i].key, "textures") == 0) {
            char tmp[512];
            snprintf(tmp, sizeof(tmp), "%s", kvs[i].val);
            char *tok = tmp;
            while (*tok && g_lut_cnt < RA_MAX_LUTS) {
                while (*tok == ';' || *tok == ' ' || *tok == '\t') tok++;
                if (!*tok) break;
                char *end = tok;
                while (*end && *end != ';' && *end != ' ' && *end != '\t') end++;
                size_t tl = (size_t)(end - tok);
                if (tl > 0 && tl < sizeof(g_luts[0].name)) {
                    memset(&g_luts[g_lut_cnt], 0, sizeof(RaLut));
                    memcpy(g_luts[g_lut_cnt].name, tok, tl);
                    g_luts[g_lut_cnt].name[tl] = '\0';
                    g_luts[g_lut_cnt].linear = 1;
                    g_lut_cnt++;
                }
                tok = end;
            }
        }
    }

    if (declared_n <= 0 || declared_n > RA_MAX_PASSES) {
        free(kvs);
        set_err(err_out, err_sz, "预设 shaders 数量无效");
        return -1;
    }

    g_pass_cnt = declared_n;
    for (int i = 0; i < g_pass_cnt; i++) init_default_pass(&g_passes[i]);

    for (size_t i = 0; i < kv_cnt; i++) {
        const char *k = kvs[i].key;
        const char *v = kvs[i].val;
        if (strcmp(k, "shaders") == 0 || strcmp(k, "textures") == 0 || strcmp(k, "parameters") == 0) continue;

        /* LUT keys */
        int matched = 0;
        for (int li = 0; li < g_lut_cnt; li++) {
            const char *ln = g_luts[li].name;
            size_t lnl = strlen(ln);
            if (strcmp(k, ln) == 0) {
                if (join_rel_path(base_dir, v, g_luts[li].path, sizeof(g_luts[li].path)) < 0) {
                    free(kvs);
                    set_err(err_out, err_sz, "LUT 路径非法或越界");
                    return -1;
                }
                matched = 1;
                break;
            } else if (strncmp(k, ln, lnl) == 0 && strcmp(k + lnl, "_linear") == 0) {
                g_luts[li].linear = parse_bool_val(v);
                matched = 1;
                break;
            } else if (strncmp(k, ln, lnl) == 0 && strcmp(k + lnl, "_wrap_mode") == 0) {
                g_luts[li].wrap_mode = parse_wrap_val(v);
                matched = 1;
                break;
            }
        }
        if (matched) continue;

        /* Pass indexed keys */
        size_t kl = strlen(k);
        size_t num_pos = kl;
        while (num_pos > 0 && isdigit((unsigned char)k[num_pos - 1])) num_pos--;
        if (num_pos > 0 && num_pos < kl) {
            int idx = atoi(k + num_pos);
            char base_k[64];
            size_t bkl = num_pos < sizeof(base_k) - 1 ? num_pos : sizeof(base_k) - 1;
            memcpy(base_k, k, bkl);
            base_k[bkl] = '\0';
            if (idx >= 0 && idx < g_pass_cnt) {
                RaPass *ps = &g_passes[idx];
                if (strcmp(base_k, "shader") == 0) {
                    if (join_rel_path(base_dir, v, ps->glsl_path, sizeof(ps->glsl_path)) < 0) {
                        free(kvs);
                        set_err(err_out, err_sz, "着色器路径非法或越界");
                        return -1;
                    }
                    matched = 1;
                } else if (strcmp(base_k, "alias") == 0) {
                    snprintf(ps->alias, sizeof(ps->alias), "%s", v);
                    matched = 1;
                } else if (strcmp(base_k, "filter_linear") == 0) {
                    ps->filter_linear = parse_bool_val(v);
                    matched = 1;
                } else if (strcmp(base_k, "wrap_mode") == 0) {
                    ps->wrap_mode = parse_wrap_val(v);
                    matched = 1;
                } else if (strcmp(base_k, "scale_type") == 0) {
                    ps->scale_type_x = ps->scale_type_y = parse_scale_type(v);
                    matched = 1;
                } else if (strcmp(base_k, "scale_type_x") == 0) {
                    ps->scale_type_x = parse_scale_type(v);
                    matched = 1;
                } else if (strcmp(base_k, "scale_type_y") == 0) {
                    ps->scale_type_y = parse_scale_type(v);
                    matched = 1;
                } else if (strcmp(base_k, "scale") == 0) {
                    float f = (float)atof(v);
                    if (f > 0.01f) ps->scale_x = ps->scale_y = f;
                    matched = 1;
                } else if (strcmp(base_k, "scale_x") == 0) {
                    float f = (float)atof(v);
                    if (f > 0.01f) ps->scale_x = f;
                    matched = 1;
                } else if (strcmp(base_k, "scale_y") == 0) {
                    float f = (float)atof(v);
                    if (f > 0.01f) ps->scale_y = f;
                    matched = 1;
                } else if (strcmp(base_k, "frame_count_mod") == 0) {
                    ps->frame_count_mod = atoi(v);
                    matched = 1;
                } else if (strcmp(base_k, "float_framebuffer") == 0 ||
                           strcmp(base_k, "srgb_framebuffer") == 0 ||
                           strcmp(base_k, "mipmap_input") == 0) {
                    matched = 1;
                }
            }
        }
        if (matched) continue;

        /* Otherwise treat numeric keys as #pragma parameter value overrides */
        char *endp = NULL;
        float fv = strtof(v, &endp);
        if (endp && endp != v) {
            add_override(k, fv);
        }
    }
    free(kvs);

    for (int i = 0; i < g_pass_cnt; i++) {
        if (!g_passes[i].glsl_path[0]) {
            set_err(err_out, err_sz, "预设缺少 shader 路径");
            return -1;
        }
        g_passes[i].src_raw = read_text_file(g_passes[i].glsl_path, NULL);
        if (!g_passes[i].src_raw) {
            char msg[192];
            snprintf(msg, sizeof(msg), "找不到着色器: %s", g_passes[i].glsl_path);
            set_err(err_out, err_sz, msg);
            return -1;
        }
        extract_params_from_glsl(g_passes[i].src_raw);
    }

    for (int oi = 0; oi < g_ovr_cnt; oi++) {
        for (int pi = 0; pi < g_param_cnt; pi++) {
            if (strcmp(g_overrides[oi].key, g_params[pi].name) == 0) {
                g_params[pi].value = g_overrides[oi].val;
            }
        }
    }
    return 0;
}

/* ---------------- GLSL ES 1.00 Compilation ---------------- */
static char *build_gles_source(const char *raw, int is_frag) {
    const unsigned char *u = (const unsigned char *)raw;
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) raw += 3;

    size_t rlen = strlen(raw);
    char *clean = (char *)malloc(rlen + 512);
    if (!clean) return NULL;

    size_t out = 0;
    const char *preamble = is_frag
        ? "#version 100\n#define FRAGMENT\n#define PARAMETER_UNIFORM\n"
          "#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n"
          "#else\nprecision mediump float;\n#endif\n"
        : "#version 100\n#define VERTEX\n#define PARAMETER_UNIFORM\n";
    size_t plen = strlen(preamble);
    memcpy(clean + out, preamble, plen);
    out += plen;

    const char *p = raw;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && p[len - 1] == '\r') len--;

        const char *trim = p;
        size_t tlen = len;
        while (tlen > 0 && (*trim == ' ' || *trim == '\t')) { trim++; tlen--; }

        int drop_line = 0;
        if (tlen >= 8 && strncmp(trim, "#version", 8) == 0) drop_line = 1;
        else if (tlen >= 17 && strncmp(trim, "#pragma", 7) == 0) {
            const char *q = trim + 7;
            while (*q == ' ' || *q == '\t') q++;
            if (strncmp(q, "parameter", 9) == 0) drop_line = 1;
        }

        if (!drop_line && len > 0) {
            memcpy(clean + out, p, len);
            out += len;
        }
        clean[out++] = '\n';

        if (!eol) break;
        p = eol + 1;
    }
    clean[out] = '\0';
    return clean;
}

static GLuint compile_shader(GLenum type, const char *src, char *log_out, size_t log_sz) {
    GLuint sh = glCreateShader(type);
    if (!sh) return 0;
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        if (log_out && log_sz > 0) {
            glGetShaderInfoLog(sh, (GLsizei)log_sz, NULL, log_out);
        }
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static GLuint link_ra_program(const char *vs_src, const char *fs_src, char *err_out, size_t err_sz) {
    char log[256] = "";
    GLuint vs = compile_shader(GL_VERTEX_SHADER, vs_src, log, sizeof(log));
    if (!vs) {
        fprintf(stderr, "[shader] VS compile failed: %s\n", log);
        if (err_out && err_sz) snprintf(err_out, err_sz, "顶点着色器编译失败");
        return 0;
    }
    GLuint fs = compile_shader(GL_FRAGMENT_SHADER, fs_src, log, sizeof(log));
    if (!fs) {
        fprintf(stderr, "[shader] FS compile failed: %s\n", log);
        glDeleteShader(vs);
        if (err_out && err_sz) snprintf(err_out, err_sz, "片段着色器编译失败");
        return 0;
    }
    GLuint prog = glCreateProgram();
    if (!prog) {
        glDeleteShader(vs);
        glDeleteShader(fs);
        if (err_out && err_sz) snprintf(err_out, err_sz, "着色器程序创建失败");
        return 0;
    }
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glBindAttribLocation(prog, 0, "VertexCoord");
    glBindAttribLocation(prog, 1, "TexCoord");
    glBindAttribLocation(prog, 2, "COLOR");
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glGetProgramInfoLog(prog, sizeof(log), NULL, log);
        fprintf(stderr, "[shader] Program link failed: %s\n", log);
        glDeleteProgram(prog);
        if (err_out && err_sz) snprintf(err_out, err_sz, "着色器链接失败");
        return 0;
    }
    return prog;
}

static const char *YUV_VS =
    "#version 100\n"
    "attribute vec4 VertexCoord;\n"
    "attribute vec4 TexCoord;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "    gl_Position = VertexCoord;\n"
    "    v_uv = TexCoord.xy;\n"
    "}\n";

static const char *YUV_FS =
    "#version 100\n"
    "precision mediump float;\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D u_y;\n"
    "uniform sampler2D u_u;\n"
    "uniform sampler2D u_v;\n"
    "void main() {\n"
    "    float y = (texture2D(u_y, v_uv).r - 0.0627451) * 1.1643836;\n"
    "    float u = texture2D(u_u, v_uv).r - 0.5019608;\n"
    "    float v = texture2D(u_v, v_uv).r - 0.5019608;\n"
    "    vec3 rgb = vec3(\n"
    "        y + 1.7927411 * v,\n"
    "        y - 0.2132486 * u - 0.5329093 * v,\n"
    "        y + 2.1124018 * u\n"
    "    );\n"
    "    gl_FragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);\n"
    "}\n";

static void destroy_gl_resources(void) {
    if (SDL_GL_GetCurrentContext()) {
        flush_stale_gl();
        for (int i = 0; i < g_pass_cnt; i++) {
            if (g_passes[i].prog) glDeleteProgram(g_passes[i].prog);
            if (g_passes[i].fbo)  glDeleteFramebuffers(1, &g_passes[i].fbo);
            if (g_passes[i].tex)  glDeleteTextures(1, &g_passes[i].tex);
        }
        for (int i = 0; i < g_lut_cnt; i++) {
            if (g_luts[i].tex) glDeleteTextures(1, &g_luts[i].tex);
        }
        if (g_yuv_prog) glDeleteProgram(g_yuv_prog);
        for (int i = 0; i < 3; i++) {
            if (g_yuv_tex[i]) glDeleteTextures(1, &g_yuv_tex[i]);
        }
        if (g_orig_fbo) glDeleteFramebuffers(1, &g_orig_fbo);
        if (g_orig_tex) glDeleteTextures(1, &g_orig_tex);
        if (g_quad_vbo) glDeleteBuffers(1, &g_quad_vbo);
    }
    for (int i = 0; i < g_pass_cnt; i++) {
        g_passes[i].prog = g_passes[i].fbo = g_passes[i].tex = 0;
        g_passes[i].fbo_w = g_passes[i].fbo_h = 0;
        g_passes[i].fbo_lin = g_passes[i].fbo_wrap = -1;
    }
    for (int i = 0; i < g_lut_cnt; i++) g_luts[i].tex = 0;
    g_yuv_prog = 0;
    g_yuv_u_y = g_yuv_u_u = g_yuv_u_v = -1;
    g_yuv_tex[0] = g_yuv_tex[1] = g_yuv_tex[2] = 0;
    g_orig_fbo = 0;
    g_orig_tex = 0;
    g_quad_vbo = 0;
    g_vbo_u0 = g_vbo_v0 = g_vbo_u1 = g_vbo_v1 = -1.0f;
    g_yuv_w = g_yuv_h = 0;
    g_yuv_gen = 0;
    g_orig_w = g_orig_h = 0;
    g_orig_lin = g_orig_wrap = -1;
    g_orig_gen = 0;
    g_orig_sx = g_orig_sy = g_orig_sw = g_orig_sh = 0;
    g_gl_ready = 0;
}

static void free_preset_memory(void) {
    for (int i = 0; i < g_pass_cnt; i++) {
        free(g_passes[i].src_raw);
        g_passes[i].src_raw = NULL;
    }
    memset(g_passes, 0, sizeof(g_passes));
    memset(g_params, 0, sizeof(g_params));
    memset(g_overrides, 0, sizeof(g_overrides));
    memset(g_luts, 0, sizeof(g_luts));
    g_pass_cnt = 0;
    g_param_cnt = 0;
    g_ovr_cnt = 0;
    g_lut_cnt = 0;
    g_preset_loaded = 0;
}

void shader_gl_reset(void) {
    destroy_gl_resources();
    g_stale_prog_cnt = 0;
    g_stale_fbo_cnt  = 0;
    g_stale_tex_cnt  = 0;
    if (g_out_tex) {
        SDL_DestroyTexture(g_out_tex);
        g_out_tex = NULL;
    }
    g_out_ren = NULL;
    g_out_w = g_out_h = 0;
    g_out_frame_gen = 0;
}

void shader_unload(void) {
    if (g_gl_ready || g_yuv_prog || g_orig_fbo || g_quad_vbo || g_yuv_tex[0]) {
        destroy_gl_resources();
    }
    if (g_out_tex) {
        SDL_DestroyTexture(g_out_tex);
        g_out_tex = NULL;
        g_out_ren = NULL;
        g_out_w = g_out_h = 0;
    }
    g_out_frame_gen = 0;
    free_preset_memory();
    g_failed = 0;
    g_has_pending_err = 0;
    g_err_msg[0] = '\0';
}

int shader_load(const char *preset_path, char *err_out, size_t err_sz) {
    g_out_frame_gen = 0;
    if (err_out && err_sz > 0) err_out[0] = '\0';
    /* Preserve cached YUV & SDL target when only switching presets; destroy or defer pass GL objects */
    int has_ctx = (SDL_GL_GetCurrentContext() != NULL);
    for (int i = 0; i < g_pass_cnt; i++) {
        if (has_ctx) {
            if (g_passes[i].prog) glDeleteProgram(g_passes[i].prog);
            if (g_passes[i].fbo)  glDeleteFramebuffers(1, &g_passes[i].fbo);
            if (g_passes[i].tex)  glDeleteTextures(1, &g_passes[i].tex);
        } else {
            queue_stale_prog(g_passes[i].prog);
            queue_stale_fbo(g_passes[i].fbo);
            queue_stale_tex(g_passes[i].tex);
        }
    }
    for (int i = 0; i < g_lut_cnt; i++) {
        if (has_ctx) {
            if (g_luts[i].tex) glDeleteTextures(1, &g_luts[i].tex);
        } else {
            queue_stale_tex(g_luts[i].tex);
        }
    }
    free_preset_memory();
    g_orig_gen = 0;
    g_gl_ready = 0;
    g_failed = 0;
    g_has_pending_err = 0;
    g_err_msg[0] = '\0';

    if (!preset_path || !preset_path[0]) {
        return 0;
    }

    if (parse_preset_file(preset_path, err_out, err_sz) < 0) {
        free_preset_memory();
        g_failed = 1;
        return -1;
    }
    g_preset_loaded = 1;
    return 0;
}

int shader_is_active(void) {
    return g_preset_loaded && !g_failed && g_pass_cnt > 0;
}

int shader_take_error(char *out, size_t out_sz) {
    if (!g_has_pending_err) return 0;
    if (out && out_sz > 0) snprintf(out, out_sz, "%s", g_err_msg);
    g_has_pending_err = 0;
    return 1;
}

static void cache_pass_uniforms(int idx) {
    static const float IDENT[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    RaPass *ps = &g_passes[idx];
    GLuint p = ps->prog;
    ps->u_mvp  = glGetUniformLocation(p, "MVPMatrix");
    ps->u_fc   = glGetUniformLocation(p, "FrameCount");
    ps->u_fd   = glGetUniformLocation(p, "FrameDirection");
    ps->u_isz  = glGetUniformLocation(p, "InputSize");
    ps->u_tsz  = glGetUniformLocation(p, "TextureSize");
    ps->u_osz  = glGetUniformLocation(p, "OutputSize");
    ps->u_oisz = glGetUniformLocation(p, "OrigInputSize");
    ps->u_otsz = glGetUniformLocation(p, "OrigTextureSize");
    ps->u_tex  = glGetUniformLocation(p, "Texture");
    ps->u_orig = glGetUniformLocation(p, "OrigTexture");

    for (int pi = 0; pi < g_param_cnt; pi++) {
        ps->u_param[pi] = glGetUniformLocation(p, g_params[pi].name);
    }
    for (int j = 0; j < idx; j++) {
        char bname[80];
        snprintf(bname, sizeof(bname), "PassPrev%dTexture", idx - j);
        ps->u_prev_tex[j] = glGetUniformLocation(p, bname);
        snprintf(bname, sizeof(bname), "PassPrev%dInputSize", idx - j);
        ps->u_prev_isz[j] = glGetUniformLocation(p, bname);
        snprintf(bname, sizeof(bname), "PassPrev%dTextureSize", idx - j);
        ps->u_prev_tsz[j] = glGetUniformLocation(p, bname);
        if (g_passes[j].alias[0]) {
            snprintf(bname, sizeof(bname), "%sTexture", g_passes[j].alias);
            ps->u_alias_tex[j] = glGetUniformLocation(p, bname);
            snprintf(bname, sizeof(bname), "%sInputSize", g_passes[j].alias);
            ps->u_alias_isz[j] = glGetUniformLocation(p, bname);
            snprintf(bname, sizeof(bname), "%sTextureSize", g_passes[j].alias);
            ps->u_alias_tsz[j] = glGetUniformLocation(p, bname);
        }
    }
    for (int li = 0; li < g_lut_cnt; li++) {
        ps->u_lut[li] = glGetUniformLocation(p, g_luts[li].name);
    }

    glUseProgram(p);
    if (ps->u_mvp >= 0) glUniformMatrix4fv(ps->u_mvp, 1, GL_FALSE, IDENT);
    if (ps->u_fd >= 0)  glUniform1i(ps->u_fd, 1);
    for (int pi = 0; pi < g_param_cnt; pi++) {
        if (ps->u_param[pi] >= 0) glUniform1f(ps->u_param[pi], g_params[pi].value);
    }
}

static int ensure_gl_compiled(void) {
    if (g_gl_ready) return 1;
    if (!g_preset_loaded || g_failed || g_pass_cnt <= 0) return 0;
    if (!SDL_GL_GetCurrentContext()) return 0;

    flush_stale_gl();

    GLint mtu = 8, mts = 2048;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &mtu);
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &mts);
    g_max_tex_units = (mtu >= 4) ? mtu : 4;
    g_max_tex_size  = (mts >= 512) ? mts : 512;

    if (!g_quad_vbo) {
        const float init_verts[8 * 12] = {
            /* Vertices 0..3: fixed 0..1 UVs for passes 0..N-1 */
            -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, 0.0f, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
             1.0f, -1.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
            -1.0f,  1.0f, 0.0f, 1.0f,  0.0f, 1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
             1.0f,  1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
            /* Vertices 4..7: cropped UVs updated via glBufferSubData when src rect changes */
            -1.0f, -1.0f, 0.0f, 1.0f,  0.0f, 0.0f, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
             1.0f, -1.0f, 0.0f, 1.0f,  1.0f, 0.0f, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
            -1.0f,  1.0f, 0.0f, 1.0f,  0.0f, 1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
             1.0f,  1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f
        };
        glGenBuffers(1, &g_quad_vbo);
        glBindBuffer(GL_ARRAY_BUFFER, g_quad_vbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(init_verts), init_verts, GL_DYNAMIC_DRAW);
        g_vbo_u0 = 0.0f; g_vbo_v0 = 0.0f; g_vbo_u1 = 1.0f; g_vbo_v1 = 1.0f;
    }

    if (!g_yuv_prog) {
        g_yuv_prog = link_ra_program(YUV_VS, YUV_FS, g_err_msg, sizeof(g_err_msg));
        if (!g_yuv_prog) {
            g_failed = 1;
            g_has_pending_err = 1;
            return 0;
        }
        g_yuv_u_y = glGetUniformLocation(g_yuv_prog, "u_y");
        g_yuv_u_u = glGetUniformLocation(g_yuv_prog, "u_u");
        g_yuv_u_v = glGetUniformLocation(g_yuv_prog, "u_v");
        glUseProgram(g_yuv_prog);
        if (g_yuv_u_y >= 0) glUniform1i(g_yuv_u_y, 0);
        if (g_yuv_u_u >= 0) glUniform1i(g_yuv_u_u, 1);
        if (g_yuv_u_v >= 0) glUniform1i(g_yuv_u_v, 2);
    }

    for (int i = 0; i < g_pass_cnt; i++) {
        char *vs = build_gles_source(g_passes[i].src_raw, 0);
        char *fs = build_gles_source(g_passes[i].src_raw, 1);
        if (!vs || !fs) {
            free(vs); free(fs);
            for (int k = 0; k < i; k++) {
                if (g_passes[k].prog) { glDeleteProgram(g_passes[k].prog); g_passes[k].prog = 0; }
            }
            snprintf(g_err_msg, sizeof(g_err_msg), "内存不足");
            g_failed = 1;
            g_has_pending_err = 1;
            return 0;
        }
        g_passes[i].prog = link_ra_program(vs, fs, g_err_msg, sizeof(g_err_msg));
        free(vs);
        free(fs);
        if (!g_passes[i].prog) {
            for (int k = 0; k < i; k++) {
                if (g_passes[k].prog) { glDeleteProgram(g_passes[k].prog); g_passes[k].prog = 0; }
            }
            g_failed = 1;
            g_has_pending_err = 1;
            return 0;
        }
        cache_pass_uniforms(i);
    }

    for (int i = 0; i < g_lut_cnt; i++) {
        if (!g_luts[i].path[0]) continue;
        int lw = 0, lh = 0;
        uint8_t *rgba = NULL;
        FILE *lf = fopen(g_luts[i].path, "rb");
        if (lf) {
            if (fseek(lf, 0, SEEK_END) == 0) {
                long fsz = ftell(lf);
                if (fsz > 0 && fsz <= 16L * 1024L * 1024L && fseek(lf, 0, SEEK_SET) == 0) {
                    uint8_t *raw = (uint8_t *)malloc((size_t)fsz);
                    if (raw) {
                        if (fread(raw, 1, (size_t)fsz, lf) == (size_t)fsz) {
                            rgba = bu_decode_image_rgba(raw, (size_t)fsz, 0, 0, &lw, &lh, NULL);
                        }
                        free(raw);
                    }
                }
            }
            fclose(lf);
        }
        if (!rgba) continue;
        if (lw <= 0 || lh <= 0 || lw > g_max_tex_size || lh > g_max_tex_size) {
            free(rgba);
            continue;
        }
        GLuint tid = 0;
        glGenTextures(1, &tid);
        if (!tid) { free(rgba); continue; }
        glBindTexture(GL_TEXTURE_2D, tid);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        free(rgba);
        GLint filt = g_luts[i].linear ? GL_LINEAR : GL_NEAREST;
        GLenum wrap = wrap_to_gl_safe(g_luts[i].wrap_mode, lw, lh);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
        g_luts[i].tex = tid;
    }

    g_gl_ready = 1;
    return 1;
}

static int ensure_fbo_tex(GLuint *fbo, GLuint *tex, int *cur_w, int *cur_h,
                          int *cur_lin, int *cur_wrap,
                          int w, int h, int linear, int wrap_mode) {
    if (w <= 0 || h <= 0 || w > g_max_tex_size || h > g_max_tex_size) return 0;
    GLint filt = linear ? GL_LINEAR : GL_NEAREST;
    GLenum wrap = wrap_to_gl_safe(wrap_mode, w, h);

    if (*fbo && *tex && *cur_w == w && *cur_h == h) {
        if (*cur_lin != linear || *cur_wrap != (int)wrap) {
            glBindTexture(GL_TEXTURE_2D, *tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
            *cur_lin = linear;
            *cur_wrap = (int)wrap;
        }
        return 1;
    }
    if (*fbo) { glDeleteFramebuffers(1, fbo); *fbo = 0; }
    if (*tex) { glDeleteTextures(1, tex); *tex = 0; }
    *cur_w = 0; *cur_h = 0;
    *cur_lin = -1; *cur_wrap = -1;

    glGenTextures(1, tex);
    glGenFramebuffers(1, fbo);
    if (!*tex || !*fbo) {
        if (*fbo) { glDeleteFramebuffers(1, fbo); *fbo = 0; }
        if (*tex) { glDeleteTextures(1, tex); *tex = 0; }
        return 0;
    }

    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filt);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filt);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);

    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glDeleteFramebuffers(1, fbo); *fbo = 0;
        glDeleteTextures(1, tex); *tex = 0;
        return 0;
    }
    *cur_w = w;
    *cur_h = h;
    *cur_lin = linear;
    *cur_wrap = (int)wrap;
    return 1;
}

static void draw_quad_vbo(int use_crop, float u0, float v0, float u1, float v1) {
    glBindBuffer(GL_ARRAY_BUFFER, g_quad_vbo);
    if (use_crop && (u0 != g_vbo_u0 || v0 != g_vbo_v0 || u1 != g_vbo_u1 || v1 != g_vbo_v1)) {
        const float crop_verts[4 * 12] = {
            -1.0f, -1.0f, 0.0f, 1.0f,  u0, v0, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
             1.0f, -1.0f, 0.0f, 1.0f,  u1, v0, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
            -1.0f,  1.0f, 0.0f, 1.0f,  u0, v1, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f,
             1.0f,  1.0f, 0.0f, 1.0f,  u1, v1, 0.0f, 1.0f,  1.0f, 1.0f, 1.0f, 1.0f
        };
        glBufferSubData(GL_ARRAY_BUFFER,
                        (GLintptr)(4 * 12 * sizeof(float)),
                        (GLsizeiptr)sizeof(crop_verts), crop_verts);
        g_vbo_u0 = u0; g_vbo_v0 = v0; g_vbo_u1 = u1; g_vbo_v1 = v1;
    }
    const GLsizei stride = (GLsizei)(12 * sizeof(float));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, (const void *)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride, (const void *)(4 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, (const void *)(8 * sizeof(float)));
    glDrawArrays(GL_TRIANGLE_STRIP, use_crop ? 4 : 0, 4);
}

static int clamp_dim(int v) {
    int hi = (g_max_tex_size < 2048) ? g_max_tex_size : 2048;
    if (v < 16) return 16;
    if (v > hi) return hi;
    return v;
}

static void bind_tex_loc(GLint loc, GLuint tex, int *unit_io) {
    if (loc < 0 || !tex || *unit_io >= g_max_tex_units) return;
    glActiveTexture((GLenum)(GL_TEXTURE0 + *unit_io));
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1i(loc, *unit_io);
    (*unit_io)++;
}

int shader_render_yuv_gles(const uint8_t *yuv, int yuv_w, int yuv_h, uint64_t frame_gen,
                           int src_x, int src_y, int src_w, int src_h,
                           GLuint target_fbo, int dst_w, int dst_h, uint32_t frame_count) {
    if (!yuv || yuv_w < 2 || yuv_h < 2 || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
        return 0;
    }
    if (!ensure_gl_compiled()) return 0;
    if (yuv_w > g_max_tex_size || yuv_h > g_max_tex_size) return 0;

    /* Upload Y/U/V planes if size or frame generation changed */
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (!g_yuv_tex[0] || g_yuv_w != yuv_w || g_yuv_h != yuv_h) {
        if (!g_yuv_tex[0]) glGenTextures(3, g_yuv_tex);
        int pw[3] = { yuv_w, yuv_w / 2, yuv_w / 2 };
        int ph[3] = { yuv_h, yuv_h / 2, yuv_h / 2 };
        for (int i = 0; i < 3; i++) {
            glBindTexture(GL_TEXTURE_2D, g_yuv_tex[i]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, pw[i], ph[i], 0,
                         GL_LUMINANCE, GL_UNSIGNED_BYTE, NULL);
        }
        g_yuv_w = yuv_w;
        g_yuv_h = yuv_h;
        g_yuv_gen = 0;
        g_orig_gen = 0;
    }
    if (g_yuv_gen != frame_gen || frame_gen == 0) {
        const uint8_t *y_ptr = yuv;
        const uint8_t *u_ptr = y_ptr + (size_t)yuv_w * (size_t)yuv_h;
        const uint8_t *v_ptr = u_ptr + ((size_t)yuv_w * (size_t)yuv_h) / 4U;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g_yuv_tex[0]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, yuv_w, yuv_h, GL_LUMINANCE, GL_UNSIGNED_BYTE, y_ptr);
        glBindTexture(GL_TEXTURE_2D, g_yuv_tex[1]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, yuv_w / 2, yuv_h / 2, GL_LUMINANCE, GL_UNSIGNED_BYTE, u_ptr);
        glBindTexture(GL_TEXTURE_2D, g_yuv_tex[2]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, yuv_w / 2, yuv_h / 2, GL_LUMINANCE, GL_UNSIGNED_BYTE, v_ptr);
        g_yuv_gen = frame_gen;
        g_orig_gen = 0;
    }

    /* Compute resolution-independent virtual retro grid (~3 screen px per cell) for shader aesthetics */
    float virt_w = (float)src_w;
    float virt_h = (float)src_h;
    if (dst_w >= 480 && dst_h >= 270) {
        float vw = (float)dst_w / 3.0f;
        float vh = (float)dst_h / 3.0f;
        if (vw < 160.0f) vw = 160.0f;
        if (vh < 120.0f) vh = 120.0f;
        if (virt_w > vw) virt_w = vw;
        if (virt_h > vh) virt_h = vh;
    }

    /* Pass 0: convert YUV420p (cropped to src rect) -> g_orig_tex at full src_w x src_h */
    int first_lin = (g_passes[0].filter_linear < 0) ? 1 : g_passes[0].filter_linear;
    if (virt_w < (float)src_w || virt_h < (float)src_h) first_lin = 1;
    if (!ensure_fbo_tex(&g_orig_fbo, &g_orig_tex, &g_orig_w, &g_orig_h,
                        &g_orig_lin, &g_orig_wrap,
                        src_w, src_h, first_lin, g_passes[0].wrap_mode)) {
        return 0;
    }
    if (g_orig_gen != frame_gen || frame_gen == 0 ||
        g_orig_sx != src_x || g_orig_sy != src_y ||
        g_orig_sw != src_w || g_orig_sh != src_h) {
        glBindFramebuffer(GL_FRAMEBUFFER, g_orig_fbo);
        glViewport(0, 0, src_w, src_h);
        glUseProgram(g_yuv_prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, g_yuv_tex[0]);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, g_yuv_tex[1]);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, g_yuv_tex[2]);

        float u0 = (float)src_x / (float)yuv_w;
        float v0 = (float)src_y / (float)yuv_h;
        float u1 = (float)(src_x + src_w) / (float)yuv_w;
        float v1 = (float)(src_y + src_h) / (float)yuv_h;
        draw_quad_vbo(1, u0, v0, u1, v1);

        g_orig_gen = frame_gen;
        g_orig_sx = src_x; g_orig_sy = src_y;
        g_orig_sw = src_w; g_orig_sh = src_h;
    }

    /* Execute RetroArch shader passes 0 .. g_pass_cnt - 1 */
    GLuint prev_tex = g_orig_tex;
    float prev_w = virt_w;
    float prev_h = virt_h;

    for (int i = 0; i < g_pass_cnt; i++) {
        RaPass *ps = &g_passes[i];
        int is_last = (i == g_pass_cnt - 1);
        int ow = dst_w, oh = dst_h;
        if (!is_last) {
            if (ps->scale_type_x == RA_SCALE_VIEWPORT) ow = (int)((float)dst_w * ps->scale_x + 0.5f);
            else if (ps->scale_type_x == RA_SCALE_ABSOLUTE) ow = (int)(ps->scale_x + 0.5f);
            else ow = (int)(prev_w * ps->scale_x + 0.5f);

            if (ps->scale_type_y == RA_SCALE_VIEWPORT) oh = (int)((float)dst_h * ps->scale_y + 0.5f);
            else if (ps->scale_type_y == RA_SCALE_ABSOLUTE) oh = (int)(ps->scale_y + 0.5f);
            else oh = (int)(prev_h * ps->scale_y + 0.5f);

            ow = clamp_dim(ow);
            oh = clamp_dim(oh);
            int next_lin = (g_passes[i + 1].filter_linear < 0) ? 1 : g_passes[i + 1].filter_linear;
            if (!ensure_fbo_tex(&ps->fbo, &ps->tex, &ps->fbo_w, &ps->fbo_h,
                                &ps->fbo_lin, &ps->fbo_wrap,
                                ow, oh, next_lin, g_passes[i + 1].wrap_mode)) {
                return 0;
            }
            glBindFramebuffer(GL_FRAMEBUFFER, ps->fbo);
        } else {
            glBindFramebuffer(GL_FRAMEBUFFER, target_fbo);
        }

        glViewport(0, 0, ow, oh);
        glUseProgram(ps->prog);

        int fc = (int)frame_count;
        if (ps->frame_count_mod > 0) fc %= ps->frame_count_mod;
        if (ps->u_fc >= 0)   glUniform1i(ps->u_fc, fc);
        if (ps->u_isz >= 0)  glUniform2f(ps->u_isz, prev_w, prev_h);
        if (ps->u_tsz >= 0)  glUniform2f(ps->u_tsz, prev_w, prev_h);
        if (ps->u_osz >= 0)  glUniform2f(ps->u_osz, (float)ow, (float)oh);
        if (ps->u_oisz >= 0) glUniform2f(ps->u_oisz, virt_w, virt_h);
        if (ps->u_otsz >= 0) glUniform2f(ps->u_otsz, virt_w, virt_h);

        int unit = 0;
        bind_tex_loc(ps->u_tex, prev_tex, &unit);
        bind_tex_loc(ps->u_orig, g_orig_tex, &unit);

        for (int j = 0; j < i; j++) {
            bind_tex_loc(ps->u_prev_tex[j], g_passes[j].tex, &unit);
            if (ps->u_prev_isz[j] >= 0) glUniform2f(ps->u_prev_isz[j], (float)g_passes[j].fbo_w, (float)g_passes[j].fbo_h);
            if (ps->u_prev_tsz[j] >= 0) glUniform2f(ps->u_prev_tsz[j], (float)g_passes[j].fbo_w, (float)g_passes[j].fbo_h);

            if (g_passes[j].alias[0]) {
                bind_tex_loc(ps->u_alias_tex[j], g_passes[j].tex, &unit);
                if (ps->u_alias_isz[j] >= 0) glUniform2f(ps->u_alias_isz[j], (float)g_passes[j].fbo_w, (float)g_passes[j].fbo_h);
                if (ps->u_alias_tsz[j] >= 0) glUniform2f(ps->u_alias_tsz[j], (float)g_passes[j].fbo_w, (float)g_passes[j].fbo_h);
            }
        }

        for (int li = 0; li < g_lut_cnt; li++) {
            if (g_luts[li].tex) bind_tex_loc(ps->u_lut[li], g_luts[li].tex, &unit);
        }

        draw_quad_vbo(0, 0.0f, 0.0f, 1.0f, 1.0f);
        prev_tex = ps->tex;
        prev_w = (float)ow;
        prev_h = (float)oh;
    }

    glActiveTexture(GL_TEXTURE0);
    return 1;
}

/* ---------------- SDL2 SDL_Renderer Target Bridge ---------------- */
int shader_render_yuv_to_target(SDL_Renderer *ren, const uint8_t *yuv, int yuv_w, int yuv_h,
                                uint64_t frame_gen, const SDL_Rect *src_crop,
                                const SDL_Rect *dst_rect, uint32_t frame_count) {
    if (!ren || !yuv || !dst_rect || dst_rect->w <= 0 || dst_rect->h <= 0) return 0;
    if (!shader_is_active()) return 0;

    SDL_RendererInfo ri;
    if (SDL_GetRendererInfo(ren, &ri) != 0 || !ri.name ||
        (!strstr(ri.name, "opengles") && !strstr(ri.name, "opengl"))) {
        return 0;
    }

    int sx = src_crop ? src_crop->x : 0;
    int sy = src_crop ? src_crop->y : 0;
    int sw = src_crop ? src_crop->w : yuv_w;
    int sh = src_crop ? src_crop->h : yuv_h;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx + sw > yuv_w) sw = yuv_w - sx;
    if (sy + sh > yuv_h) sh = yuv_h - sy;
    if (sw <= 0 || sh <= 0) return 0;

    if (g_out_ren == ren && g_out_tex && g_out_w == dst_rect->w && g_out_h == dst_rect->h &&
        frame_gen != 0 && g_out_frame_gen == frame_gen &&
        g_out_sx == sx && g_out_sy == sy && g_out_sw == sw && g_out_sh == sh) {
        SDL_RenderCopy(ren, g_out_tex, NULL, dst_rect);
        return 1;
    }

    if (g_out_ren != ren || !g_out_tex || g_out_w != dst_rect->w || g_out_h != dst_rect->h) {
        if (g_out_tex) SDL_DestroyTexture(g_out_tex);
        g_out_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888,
                                      SDL_TEXTUREACCESS_TARGET, dst_rect->w, dst_rect->h);
        if (!g_out_tex) return 0;
        g_out_ren = ren;
        g_out_w = dst_rect->w;
        g_out_h = dst_rect->h;
        g_out_frame_gen = 0;
    }

    SDL_Texture *prev_target = SDL_GetRenderTarget(ren);
    if (SDL_SetRenderTarget(ren, g_out_tex) != 0) return 0;
    SDL_RenderFlush(ren);

    /* Save GLES2 state before touching GL directly */
    GLint prev_fbo = 0, prev_prog = 0, prev_vbo = 0, prev_act_tex = GL_TEXTURE0;
    GLint prev_tex2d = 0, prev_unpack = 4;
    GLint prev_unit_tex[16] = { 0 };
    GLint mtu = 8;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &mtu);
    int save_units = (mtu > 16) ? 16 : (mtu < 3 ? 3 : mtu);
    GLint prev_vp[4] = { 0, 0, 0, 0 };
    GLint prev_sc[4] = { 0, 0, 0, 0 };
    GLint prev_attr_en[3] = { 0, 0, 0 };
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prev_prog);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &prev_vbo);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prev_act_tex);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex2d);
    for (int i = 0; i < save_units; i++) {
        glActiveTexture((GLenum)(GL_TEXTURE0 + i));
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_unit_tex[i]);
    }
    glActiveTexture((GLenum)prev_act_tex);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &prev_unpack);
    glGetIntegerv(GL_VIEWPORT, prev_vp);
    glGetIntegerv(GL_SCISSOR_BOX, prev_sc);
    for (int i = 0; i < 3; i++) glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &prev_attr_en[i]);
    GLboolean was_blend = glIsEnabled(GL_BLEND);
    GLboolean was_scis  = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean was_depth = glIsEnabled(GL_DEPTH_TEST);
    GLboolean was_cull  = glIsEnabled(GL_CULL_FACE);

    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);

    int ok = shader_render_yuv_gles(yuv, yuv_w, yuv_h, frame_gen,
                                    sx, sy, sw, sh, (GLuint)prev_fbo,
                                    dst_rect->w, dst_rect->h, frame_count);

    /* Restore saved GLES2 state cleanly for SDL2 */
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prev_fbo);
    glUseProgram((GLuint)prev_prog);
    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)prev_vbo);
    for (int i = 0; i < save_units; i++) {
        glActiveTexture((GLenum)(GL_TEXTURE0 + i));
        glBindTexture(GL_TEXTURE_2D, (GLuint)prev_unit_tex[i]);
    }
    glActiveTexture((GLenum)prev_act_tex);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex2d);
    glPixelStorei(GL_UNPACK_ALIGNMENT, prev_unpack);
    glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
    glScissor(prev_sc[0], prev_sc[1], prev_sc[2], prev_sc[3]);
    for (int i = 0; i < 3; i++) {
        if (!prev_attr_en[i]) glDisableVertexAttribArray((GLuint)i);
    }
    if (was_blend) glEnable(GL_BLEND);
    if (was_scis)  glEnable(GL_SCISSOR_TEST);
    if (was_depth) glEnable(GL_DEPTH_TEST);
    if (was_cull)  glEnable(GL_CULL_FACE);

    SDL_SetRenderTarget(ren, prev_target);
    if (!ok) { g_out_frame_gen = 0; return 0; }

    g_out_frame_gen = frame_gen;
    g_out_sx = sx;
    g_out_sy = sy;
    g_out_sw = sw;
    g_out_sh = sh;
    SDL_RenderCopy(ren, g_out_tex, NULL, dst_rect);
    return 1;
}
