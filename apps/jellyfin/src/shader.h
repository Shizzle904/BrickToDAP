#ifndef SHADER_H
#define SHADER_H

#include <GLES2/gl2.h>
#include <SDL.h>
#include <stddef.h>
#include <stdint.h>

#define RA_MAX_SHADERS 64
#define RA_MAX_PASSES  12
#define RA_MAX_PARAMS  64
#define RA_MAX_LUTS    8

typedef struct {
    char name[96];  /* Display name (filename without .glslp/.glsl, or "关闭") */
    char file[128]; /* Filename inside shaders/ (empty for index 0 = OFF) */
    char path[320]; /* Relative path e.g. "./shaders/zfast-crt.glslp" */
} ShaderEntry;

/* Scans dir_path (non-recursively) for RetroArch .glslp and .glsl files.
 * Always writes index 0 as OFF ("关闭") when max_count > 0. Returns entry count. */
int shader_scan_dir(const char *dir_path, ShaderEntry *out, int max_count);

/* Loads a RetroArch .glslp preset or standalone .glsl shader (NULL/"" disables).
 * GL compilation happens lazily on the first render call if no GL context is current.
 * Returns 0 on parse success, -1 on file/parse error. */
int shader_load(const char *preset_path, char *err_out, size_t err_sz);
void shader_unload(void);
void shader_gl_reset(void);
int shader_is_active(void);

/* Returns 1 once and copies the error message if lazy GL compilation failed. */
int shader_take_error(char *out, size_t out_sz);

/* Renders YUV420p frame through the active RetroArch shader chain onto ren at dst_rect.
 * Returns 1 if rendered via GLES2, 0 if inactive / unsupported / fallback needed. */
int shader_render_yuv_to_target(SDL_Renderer *ren, const uint8_t *yuv, int yuv_w, int yuv_h,
                                uint64_t frame_gen, const SDL_Rect *src_crop,
                                const SDL_Rect *dst_rect, uint32_t frame_count);

/* Direct GLES2 entry point rendering into target_fbo (dst_w x dst_h). Returns 1 on success, 0 on error. */
int shader_render_yuv_gles(const uint8_t *yuv, int yuv_w, int yuv_h, uint64_t frame_gen,
                           int src_x, int src_y, int src_w, int src_h,
                           GLuint target_fbo, int dst_w, int dst_h, uint32_t frame_count);

#endif
