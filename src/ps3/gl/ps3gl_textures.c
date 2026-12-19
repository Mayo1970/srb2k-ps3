/* ps3gl_textures.c -- GL-to-RSX: texture allocation, format conversion, binding. */

#include "ps3gl.h"
#include "../ps3_platform.h"
#include "../ps3_perf.h"
#include <stdio.h>
#include <stdlib.h>

#define PS3GL_DUMMY_SIZE 16

static ps3gl_texture_t s_dummy_texture;

uint32_t ps3gl_flip_gen;
int ps3gl_mode2d;
int ps3gl_atlas_on = 1;
ps3gl_texture_t *ps3gl_tex0_override;

static void build_gcm_texture(ps3gl_texture_t *t);
static void texture_free(ps3gl_texture_t *t);
static void atlas_init(void);
static void atlas_shutdown(void);

/* Video memory use, for the log. */
static uint32_t s_tex_bytes, s_fixed_bytes;
static uint32_t s_fails, s_fail_bytes;

void ps3gl_vram_fixed(uint32_t bytes)
{
    s_fixed_bytes += bytes;
}

void ps3gl_vram_failed(uint32_t bytes)
{
    s_fails++;
    s_fail_bytes = bytes;
}

void ps3gl_VramStats(ps3gl_vram_stats_t *out)
{
    gcmConfiguration config;
    uint32_t used;

    gcmGetConfiguration(&config);
    out->textures = s_tex_bytes;
    out->models   = ps3gl_ModelBytes();
    used = out->textures + out->models + s_fixed_bytes;
    out->free       = used < config.localSize ? config.localSize - used : 0;
    out->fails      = s_fails;
    out->fail_bytes = s_fail_bytes;
}

/* Opaque black: what GLSL reads from a sampler with no texture bound. */
static void create_dummy_texture(void)
{
    ps3gl_texture_t *t = &s_dummy_texture;
    uint32_t *texels;

    memset(t, 0, sizeof(*t));
    t->glname = -2;
    t->data = (uint8_t *)rsxMemalign(64, PS3GL_DUMMY_SIZE * PS3GL_DUMMY_SIZE * 4);
    if (!t->data) {
        ps3gl.dummy_texture = NULL;
        return;
    }
    texels = (uint32_t *)t->data;
    for (int i = 0; i < PS3GL_DUMMY_SIZE * PS3GL_DUMMY_SIZE; i++)
        texels[i] = 0xFF000000u;
    rsxAddressToOffset(t->data, &t->offset);
    t->width      = PS3GL_DUMMY_SIZE;
    t->height     = PS3GL_DUMMY_SIZE;
    t->bpp        = 4;
    t->num_levels = 1;
    t->max_levels = 1;
    t->wrap_s     = GCM_TEXTURE_CLAMP_TO_EDGE;
    t->wrap_t     = GCM_TEXTURE_CLAMP_TO_EDGE;
    t->min_filter = GCM_TEXTURE_NEAREST;
    t->mag_filter = GCM_TEXTURE_NEAREST;
    t->remap      = PS3GL_TEX_REMAP_IDENTITY;
    build_gcm_texture(t);
    t->dirty = 1;
    ps3gl.dummy_texture = t;
}

/* Init / Shutdown */

void ps3gl_textures_init(void)
{
    ps3gl_flush_pending();
    for (int i = 0; i < PS3GL_MAX_TEXTURES; i++) {
        ps3gl.textures[i].glname = -1;
        ps3gl.textures[i].data   = NULL;
        ps3gl.textures[i].atlas_page = 0;
    }
    ps3gl.tex_next_name = 1;
    ps3gl.tex_search_hint = 0;
    create_dummy_texture();
    atlas_init();
}

void ps3gl_textures_shutdown(void)
{
    ps3gl_flush_pending();
    for (int i = 0; i < PS3GL_MAX_TEXTURES; i++) {
        texture_free(&ps3gl.textures[i]);
        ps3gl.textures[i].glname = -1;
    }
    if (s_dummy_texture.data) {
        rsxFree(s_dummy_texture.data);
        s_dummy_texture.data = NULL;
    }
    ps3gl.dummy_texture = NULL;
    atlas_shutdown();
}

/* Lookup / Allocate: a texture name is its slot index + 1, so lookups never scan. */

ps3gl_texture_t *ps3gl_texture_find(GLuint name)
{
    ps3gl_texture_t *t;
    if (name == 0 || name > PS3GL_MAX_TEXTURES) return NULL;
    t = &ps3gl.textures[name - 1];
    return t->glname == (int)name ? t : NULL;
}

static uint32_t mip_level_offset(uint32_t pitch, uint32_t h0, int level);

static void texture_free(ps3gl_texture_t *t)
{
    if (!t->data) return;
    s_tex_bytes -= mip_level_offset((uint32_t)t->width * 4, t->height, t->max_levels);
    rsxFree(t->data);
    t->data = NULL;
}

static void texture_init_slot(ps3gl_texture_t *t, GLuint name)
{
    memset(t, 0, sizeof(*t));
    t->glname     = (int)name;
    t->wrap_s     = GCM_TEXTURE_CLAMP_TO_EDGE;
    t->wrap_t     = GCM_TEXTURE_CLAMP_TO_EDGE;
    t->min_filter = GCM_TEXTURE_LINEAR;
    t->mag_filter = GCM_TEXTURE_LINEAR;
    t->remap      = PS3GL_TEX_REMAP_IDENTITY;
    t->dirty      = 1;
    ps3gl_flip_gen++;
}

ps3gl_texture_t *ps3gl_texture_alloc(GLuint name)
{
    ps3gl_texture_t *t;
    if (name == 0 || name > PS3GL_MAX_TEXTURES) {
        static int warned = 0;
        if (!warned) {
            printf("[ps3gl] WARNING: texture name %u was not made by glGenTextures\n", name);
            warned = 1;
        }
        return NULL;
    }
    t = &ps3gl.textures[name - 1];
    texture_init_slot(t, name);
    return t;
}

/* GL functions */

void ps3gl_GenTextures(GLsizei n, GLuint *textures)
{
    if (!textures || n <= 0) return;
    for (int i = 0; i < n; i++) {
        textures[i] = 0;
        for (int k = 0; k < PS3GL_MAX_TEXTURES; k++) {
            GLuint slot = (ps3gl.tex_search_hint + (GLuint)k) % PS3GL_MAX_TEXTURES;
            if (ps3gl.textures[slot].glname == -1) {
                texture_init_slot(&ps3gl.textures[slot], slot + 1);
                textures[i] = slot + 1;
                ps3gl.tex_search_hint = slot + 1;
                break;
            }
        }
        if (!textures[i]) {
            static int warned = 0;
            if (!warned) {
                printf("[ps3gl] WARNING: texture pool exhausted\n");
                warned = 1;
            }
        }
    }
}

void ps3gl_DeleteTextures(GLsizei n, const GLuint *textures)
{
    ps3gl_flush_pending();
    if (!textures) return;
    for (int i = 0; i < n; i++) {
        ps3gl_texture_t *t = ps3gl_texture_find(textures[i]);
        if (t) {
            /* Unbind from any TMU */
            for (int j = 0; j < PS3GL_MAX_TMUS; j++) {
                if (ps3gl.tmu[j].bound == t) {
                    ps3gl.tmu[j].bound = NULL;
                    ps3gl.tmu[j].dirty = 1;
                }
                if (ps3gl.tmu[j].applied == t) {
                    ps3gl.tmu[j].applied = NULL;
                    ps3gl.tmu[j].dirty = 1;
                }
            }
            ps3gl_atlas_evict(t);
            texture_free(t);
            t->glname = -1;
        }
    }
}

void ps3gl_BindTexture(GLenum target, GLuint texture)
{
    ps3gl_tmu_t *tmu = &ps3gl.tmu[ps3gl.active_tmu];
    ps3gl_texture_t *t = NULL;
    (void)target; /* only GL_TEXTURE_2D supported */
    if (texture != 0) {
        t = ps3gl_texture_find(texture);
        if (!t) {
            t = ps3gl_texture_alloc(texture);
        }
    }
    if (tmu->bound == t) return;
    /* Pending atlas fans sample the page, not the bound texture: a texture in the same page keeps them merging. */
    if (!(ps3gl.active_tmu == 0 && t && t->data && t->atlas_page
          && t->atlas_page == ps3gl_pending_atlas_page()))
        ps3gl_flush_pending();
    tmu->dirty = 1;
    tmu->bound = t;
}

/* Pixel format helpers */

static int gl_format_bpp(GLenum format)
{
    switch (format) {
    case GL_ALPHA:
    case GL_LUMINANCE:
    case GL_RED:
        return 1;
    case GL_LUMINANCE_ALPHA:
        return 2;
    case GL_RGB:
    case GL_RGB8:
        return 3;
    case GL_RGBA:
    case GL_RGBA8:
    default:
        return 4;
    }
}

/* Internal formats without alpha sample alpha as one, as in GL. */
static uint32_t gl_format_remap(GLint internalformat)
{
    switch (internalformat) {
    case GL_RGB:
    case GL_RGB8:
    case GL_RGB5:
        return PS3GL_TEX_REMAP_OPAQUE;
    default:
        return PS3GL_TEX_REMAP_IDENTITY;
    }
}

/* Convert source pixels to ARGB8888 for RSX. src_bpp: 1=L/A, 2=LA, 3=RGB, 4=RGBA.
 * dst_stride can exceed width*4 -- RSX mip levels share the base level's pitch, so smaller levels get padded rows instead of tight packing. */
static void convert_pixels(uint8_t *dst, uint32_t dst_stride, const uint8_t *src,
                           int width, int height, int src_bpp,
                           GLenum src_format)
{
    if (src_bpp == 4) {
        /* Fast path: Upload32() is always GL_RGBA/GL_UNSIGNED_BYTE, so one packed
         * 32-bit store matches PS3's big-endian byte order for free (see below). */
        for (int row = 0; row < height; row++) {
            uint32_t *drow = (uint32_t *)(dst + (uint32_t)row * dst_stride);
            const uint8_t *srow = src + (size_t)row * width * 4;
            for (int col = 0; col < width; col++) {
                uint8_t r = srow[col * 4 + 0];
                uint8_t g = srow[col * 4 + 1];
                uint8_t b = srow[col * 4 + 2];
                uint8_t a = srow[col * 4 + 3];
                drow[col] = ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
            }
        }
        return;
    }

    for (int row = 0; row < height; row++) {
        uint8_t *drow = dst + (uint32_t)row * dst_stride;
        const uint8_t *srow = src + (size_t)row * width * src_bpp;
        for (int col = 0; col < width; col++) {
            uint8_t r, g, b, a;
            switch (src_bpp) {
            case 1:
                if (src_format == GL_ALPHA) {
                    r = g = b = 255;
                    a = srow[col];
                } else {
                    /* Luminance */
                    r = g = b = srow[col];
                    a = 255;
                }
                break;
            case 2:
                r = g = b = srow[col * 2];
                a = srow[col * 2 + 1];
                break;
            case 3:
                r = srow[col * 3 + 0];
                g = srow[col * 3 + 1];
                b = srow[col * 3 + 2];
                a = 255;
                break;
            case 4:
            default:
                r = srow[col * 4 + 0];
                g = srow[col * 4 + 1];
                b = srow[col * 4 + 2];
                a = srow[col * 4 + 3];
                break;
            }
            /* RSX A8R8G8B8 in big-endian memory: byte order A R G B */
            drow[col * 4 + 0] = a;
            drow[col * 4 + 1] = r;
            drow[col * 4 + 2] = g;
            drow[col * 4 + 3] = b;
        }
    }
}

static uint8_t alpha_class(const uint8_t *rgba, size_t texels)
{
    uint8_t c = PS3GL_ALPHA_OPAQUE;
    for (size_t i = 0; i < texels; i++) {
        uint8_t a = rgba[i * 4 + 3];
        if (a == 255) continue;
        if (a) return PS3GL_ALPHA_ANY;
        c = PS3GL_ALPHA_BINARY;
    }
    return c;
}

/* Mip chain helpers. RSX linear textures describe the whole chain from ONE width/height/
 * pitch/offset -- every level uses the BASE level's pitch, only row count shrinks. NOT tightly packed, don't "fix" it into being so. */

static uint32_t mip_level_dim(uint32_t base, int level)
{
    uint32_t d = base >> level;
    return d ? d : 1;
}

static int mip_num_levels(uint32_t w0, uint32_t h0)
{
    uint32_t maxdim = (w0 > h0) ? w0 : h0;
    int levels = 1;
    while (maxdim > 1) { maxdim >>= 1; levels++; }
    return levels;
}

/* Byte offset of `level`'s data within the packed mip buffer, given the
 * base level's row pitch (shared by every level) and height. */
static uint32_t mip_level_offset(uint32_t pitch, uint32_t h0, int level)
{
    uint32_t off = 0;
    for (int i = 0; i < level; i++)
        off += pitch * mip_level_dim(h0, i);
    return off;
}

/* Build gcmTexture descriptor */
static void build_gcm_texture(ps3gl_texture_t *t)
{
    memset(&t->gcm_tex, 0, sizeof(t->gcm_tex));
    t->gcm_tex.format    = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
    t->gcm_tex.mipmap    = t->num_levels ? t->num_levels : 1;
    t->gcm_tex.dimension = GCM_TEXTURE_DIMS_2D;
    t->gcm_tex.cubemap   = GCM_FALSE;
    t->gcm_tex.remap     = t->remap ? t->remap : PS3GL_TEX_REMAP_IDENTITY;
    t->gcm_tex.width     = t->width;
    t->gcm_tex.height    = t->height;
    t->gcm_tex.depth     = 1;
    t->gcm_tex.location  = GCM_LOCATION_RSX;
    t->gcm_tex.pitch     = t->width * 4;
    t->gcm_tex.offset    = t->offset;
}

/* Level 0 storage. Only gluBuild2DMipmaps asks for a chain: most textures never get mips,
 * and allocating every pyramid costs a third more VRAM. */
static int texture_storage(ps3gl_texture_t *t, GLsizei width, GLsizei height, int levels)
{
    if (t->data && (t->width != (uint16_t)width || t->height != (uint16_t)height
                    || t->max_levels < levels))
        texture_free(t);

    t->width  = (uint16_t)width;
    t->height = (uint16_t)height;
    t->bpp    = 4; /* always store as ARGB8888 */

    if (!t->data) {
        uint32_t pitch = (uint32_t)width * 4;
        uint32_t size  = mip_level_offset(pitch, (uint32_t)height, levels);
        t->data = (uint8_t *)rsxMemalign(64, size);
        if (!t->data) {
            printf("[ps3gl] WARNING: failed to allocate %u bytes for texture %d\n",
                   size, t->glname);
            ps3gl_vram_failed(size);
            t->max_levels = 0;
            return 0;
        }
        rsxAddressToOffset(t->data, &t->offset);
        t->max_levels = (uint8_t)levels;
        s_tex_bytes += size;
    }
    return 1;
}

#ifdef PS3_DEBUG
static int ps3gl_teximg_diag_count = 0;
#endif

static void tex_image(ps3gl_texture_t *t, GLint level, GLint internalformat,
                      GLsizei width, GLsizei height, GLenum format,
                      const void *pixels, int alloc_levels)
{
    ps3gl_atlas_evict(t);
    if (level == 0) {
        if (!texture_storage(t, width, height, alloc_levels)) return;
        t->num_levels = 0; /* becomes 1 once this level's data lands below */
        t->remap = gl_format_remap(internalformat);
        t->flipped = 0;
        ps3gl_flip_gen++;
    }

    if (!t->data) return; /* level>0 arrived before level 0 -- ignore */
    if (level >= t->max_levels) return; /* beyond the allocated pyramid */

    uint32_t pitch   = (uint32_t)t->width * 4;
    uint32_t lvl_off = mip_level_offset(pitch, t->height, level);

    if (pixels) {
        int src_bpp = gl_format_bpp(format);
        convert_pixels(t->data + lvl_off, pitch, (const uint8_t *)pixels,
                       width, height, src_bpp, format);
        uint8_t c = src_bpp == 4 ? alpha_class((const uint8_t *)pixels, (size_t)width * height)
                                 : PS3GL_ALPHA_ANY;
        if (level == 0 || c < t->alpha_class) t->alpha_class = c;
    } else {
        t->alpha_class = PS3GL_ALPHA_ANY;
        memset(t->data + lvl_off, 0, pitch * mip_level_dim(t->height, level));
    }

    if ((uint8_t)(level + 1) > t->num_levels)
        t->num_levels = (uint8_t)(level + 1);

    build_gcm_texture(t);
    t->dirty = 1;
}

void ps3gl_TexImage2D(GLenum target, GLint level, GLint internalformat,
                      GLsizei width, GLsizei height, GLint border,
                      GLenum format, GLenum type, const void *pixels)
{
    ps3gl_flush_pending();
    (void)target; (void)border; (void)type;

    if (level < 0 || width <= 0 || height <= 0) return;

    ps3gl_texture_t *t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t) return;

#ifdef PS3_DEBUG
    /* Log first 30 texture uploads for diagnostics */
    if (ps3gl_teximg_diag_count < 30) {
        char dbg[128];
        snprintf(dbg, sizeof(dbg),
                 "PS3GL_TEXIMG: tex=%d level=%d %dx%d intfmt=0x%x fmt=0x%x type=0x%x px=%p",
                 t->glname, (int)level, (int)width, (int)height,
                 (unsigned)internalformat, (unsigned)format,
                 (unsigned)type, pixels);
        ps3_log(dbg);
        ps3gl_teximg_diag_count++;
    }
#endif

    tex_image(t, level, internalformat, width, height, format, pixels, 1);
}

/* Box-filters an RGBA8 chain on the CPU and uploads every level; the default filter mode never asks for it. */
GLint ps3gl_gluBuild2DMipmaps(GLenum target, GLint internalformat, GLsizei width, GLsizei height,
                              GLenum format, GLenum type, const void *data)
{
    ps3gl_flush_pending();
    ps3gl_texture_t *t = ps3gl.tmu[ps3gl.active_tmu].bound;
    const uint8_t *src = (const uint8_t *)data;
    uint8_t *prev = NULL;
    int levels, sw = width, sh = height;
    (void)target;

    if (!t || !data || width <= 0 || height <= 0) return 1;
    levels = (format == GL_RGBA && type == GL_UNSIGNED_BYTE)
        ? mip_num_levels((uint32_t)width, (uint32_t)height) : 1;

    tex_image(t, 0, internalformat, width, height, format, data, levels);
    for (int level = 1; level < levels && t->data; level++) {
        int dw = sw > 1 ? sw / 2 : 1;
        int dh = sh > 1 ? sh / 2 : 1;
        uint8_t *dst = (uint8_t *)malloc((size_t)dw * (size_t)dh * 4);
        if (!dst) break;
        for (int y = 0; y < dh; y++) {
            int y0 = sh > 1 ? y * 2 : 0, y1 = sh > 1 ? y0 + 1 : 0;
            for (int x = 0; x < dw; x++) {
                int x0 = sw > 1 ? x * 2 : 0, x1 = sw > 1 ? x0 + 1 : 0;
                for (int c = 0; c < 4; c++) {
                    unsigned sum = src[((size_t)y0 * sw + x0) * 4 + c] + src[((size_t)y0 * sw + x1) * 4 + c]
                                 + src[((size_t)y1 * sw + x0) * 4 + c] + src[((size_t)y1 * sw + x1) * 4 + c];
                    dst[((size_t)y * dw + x) * 4 + c] = (uint8_t)((sum + 2) / 4);
                }
            }
        }
        tex_image(t, level, internalformat, dw, dh, GL_RGBA, dst, levels);
        free(prev);
        prev = dst;
        src = dst;
        sw = dw;
        sh = dh;
    }
    free(prev);
    return 0;
}

void ps3gl_TexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                         GLsizei w, GLsizei h, GLenum format, GLenum type,
                         const void *pixels)
{
    ps3gl_flush_pending();
    (void)target; (void)type;
    if (level != 0 || !pixels) return;

    ps3gl_texture_t *t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t || !t->data) return;
    ps3gl_atlas_evict(t);
    t->alpha_class = PS3GL_ALPHA_ANY;

    int src_bpp = gl_format_bpp(format);
    const uint8_t *src = (const uint8_t *)pixels;

    for (int row = 0; row < h; row++) {
        int dy = yoff + row;
        if (dy < 0 || dy >= t->height) continue;
        volatile uint32_t *drow = (volatile uint32_t *)(t->data
            + (size_t)(t->flipped ? t->height - 1 - dy : dy) * t->width * 4);
        for (int col = 0; col < w; col++) {
            int dx = xoff + col;
            if (dx < 0 || dx >= t->width) continue;

            uint32_t r, g, b, a;
            int si = (row * w + col) * src_bpp;
            switch (src_bpp) {
            case 1:
                if (format == GL_ALPHA) { r = g = b = 255; a = src[si]; }
                else { r = g = b = src[si]; a = 255; }
                break;
            case 3:
                r = src[si]; g = src[si+1]; b = src[si+2]; a = 255;
                break;
            case 4:
            default:
                r = src[si]; g = src[si+1]; b = src[si+2]; a = src[si+3];
                break;
            }

            /* One ordered 32-bit store per texel into write-combined VRAM. */
            drow[dx] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }

    t->dirty = 1;
}

uint8_t *ps3gl_TexturePixels(GLuint name, uint32_t *pitch)
{
    ps3gl_flush_pending();
    ps3gl_texture_t *t = ps3gl_texture_find(name);
    if (t) t->alpha_class = PS3GL_ALPHA_ANY; /* the caller writes the texels */
    if (pitch) *pitch = t ? (uint32_t)t->width * 4 : 0;
    return t ? t->data : NULL;
}

void ps3gl_CopyTexImage2D(GLenum target, GLint level, GLenum internalformat,
                          GLint x, GLint y, GLsizei w, GLsizei h, GLint border)
{
    ps3gl_flush_pending();
    ps3gl_texture_t *t = ps3gl.tmu[ps3gl.active_tmu].bound;
    (void)target; (void)border;

    if (!t || level != 0 || w <= 0 || h <= 0) return;
    ps3gl_atlas_evict(t);
    if (!texture_storage(t, w, h, 1)) return;
    t->num_levels = 1;
    t->alpha_class = PS3GL_ALPHA_ANY;
    t->remap = gl_format_remap((GLint)internalformat);
    t->flipped = 0;
    ps3gl_flip_gen++;
    build_gcm_texture(t);
    t->dirty = 1;
    ps3gl_copy_color_rows(t, 0, 0, x, y, w, h);
}

void ps3gl_CopyTexSubImage2D(GLenum target, GLint level, GLint xoff,
                              GLint yoff, GLint x, GLint y,
                              GLsizei w, GLsizei h)
{
    ps3gl_flush_pending();
    ps3gl_texture_t *t = ps3gl.tmu[ps3gl.active_tmu].bound;
    (void)target;

    if (!t || !t->data || level != 0) return;
    ps3gl_copy_color_rows(t, xoff, yoff, x, y, w, h);
}

/* Texture parameters */

static uint8_t gl_to_gcm_wrap(GLint param)
{
    switch (param) {
    case GL_REPEAT:        return GCM_TEXTURE_REPEAT;
    case GL_CLAMP:         return GCM_TEXTURE_CLAMP;
    case GL_CLAMP_TO_EDGE: return GCM_TEXTURE_CLAMP_TO_EDGE;
    default:               return GCM_TEXTURE_REPEAT;
    }
}

static uint8_t gl_to_gcm_filter(GLint param)
{
    switch (param) {
    case GL_NEAREST:                return GCM_TEXTURE_NEAREST;
    case GL_LINEAR:                 return GCM_TEXTURE_LINEAR;
    case GL_NEAREST_MIPMAP_NEAREST: return GCM_TEXTURE_NEAREST_MIPMAP_NEAREST;
    case GL_LINEAR_MIPMAP_NEAREST:  return GCM_TEXTURE_LINEAR_MIPMAP_NEAREST;
    case GL_NEAREST_MIPMAP_LINEAR:  return GCM_TEXTURE_NEAREST_MIPMAP_LINEAR;
    case GL_LINEAR_MIPMAP_LINEAR:   return GCM_TEXTURE_LINEAR_MIPMAP_LINEAR;
    default:                        return GCM_TEXTURE_LINEAR;
    }
}

static void tex_param(GLenum pname, GLint param)
{
    ps3gl_texture_t *t = ps3gl.tmu[ps3gl.active_tmu].bound;
    if (!t) return;

    switch (pname) {
    case GL_TEXTURE_WRAP_S:     t->wrap_s     = gl_to_gcm_wrap(param); break;
    case GL_TEXTURE_WRAP_T:     t->wrap_t     = gl_to_gcm_wrap(param); break;
    case GL_TEXTURE_MIN_FILTER: t->min_filter = gl_to_gcm_filter(param); break;
    case GL_TEXTURE_MAG_FILTER: t->mag_filter = gl_to_gcm_filter(param); break;
    case GL_TEXTURE_MAX_ANISOTROPY_EXT:
    case GL_GENERATE_MIPMAP:
        break;
    default: break;
    }
    t->dirty = 1;
}

void ps3gl_TexParameterf(GLenum target, GLenum pname, GLfloat param)
{
    ps3gl_flush_pending();
    (void)target;
    tex_param(pname, (GLint)param);
}

void ps3gl_TexParameteri(GLenum target, GLenum pname, GLint param)
{
    ps3gl_flush_pending();
    (void)target;
    tex_param(pname, param);
}

/* TexEnv */

void ps3gl_TexEnvf(GLenum target, GLenum pname, GLfloat param)
{
    ps3gl_flush_pending();
    (void)target;
    if (pname != GL_TEXTURE_ENV_MODE) return;

    int mode;
    GLenum p = (GLenum)(int)param;
    switch (p) {
    case GL_MODULATE:       mode = PS3GL_TENV_MODULATE; break;
    case GL_REPLACE:        mode = PS3GL_TENV_REPLACE; break;
    case GL_DECAL:          mode = PS3GL_TENV_DECAL; break;
    case GL_ADD:            mode = PS3GL_TENV_ADD; break;
    default:                mode = PS3GL_TENV_MODULATE; break;
    }
    if (ps3gl.tmu[ps3gl.active_tmu].texenv != mode)
        ps3gl.tmu[ps3gl.active_tmu].dirty = 1;
    ps3gl.tmu[ps3gl.active_tmu].texenv = mode;
}

void ps3gl_TexEnvi(GLenum target, GLenum pname, GLint param)
{
    ps3gl_flush_pending();
    ps3gl_TexEnvf(target, pname, (GLfloat)param);
}

/* Multitexture */

void ps3gl_ActiveTextureARB(GLenum texture)
{
    ps3gl_flush_pending();
    int tmu = (int)(texture - GL_TEXTURE0_ARB);
    if (tmu >= 0 && tmu < PS3GL_MAX_TMUS)
        ps3gl.active_tmu = tmu;
}

void ps3gl_ClientActiveTextureARB(GLenum texture)
{
    int tmu = (int)(texture - GL_TEXTURE0_ARB);
    if (tmu >= 0 && tmu < PS3GL_MAX_TMUS)
        ps3gl.client_active_tmu = tmu;
}

void ps3gl_PixelStorei(GLenum pname, GLint param)
{
    ps3gl_flush_pending();
    (void)pname; (void)param;
}

/* Apply textures to RSX before draw */

void ps3gl_apply_textures(void)
{
    gcmContextData *ctx = ps3gl_get_ctx();
    if (!ctx) return;

    /* GLSL samples a bound texture whatever GL_TEXTURE_2D says, and an empty unit reads opaque black. */
    const int program = ps3gl.current_program != 0;

    for (int i = 0; i < PS3GL_MAX_TMUS; i++) {
        ps3gl_tmu_t *tmu = &ps3gl.tmu[i];
        ps3gl_texture_t *t = (i == 0 && ps3gl_tex0_override) ? ps3gl_tex0_override : tmu->bound;
        int usable = t && t->data && (program || tmu->enabled);

        if (!usable && program && i == 0 && ps3gl.dummy_texture) {
            t = ps3gl.dummy_texture;
            usable = 1;
        }
        if (!usable) {
            if (tmu->dirty || tmu->applied) {
                rsxTextureControl(ctx, i, GCM_FALSE, 0, 0, 0);
                tmu->dirty = 0;
                tmu->applied = NULL;
            }
            continue;
        }

        /* Skip re-bind if nothing changed on this TMU */
        if (!tmu->dirty && !t->dirty && tmu->applied == t) continue;

        rsxLoadTexture(ctx, i, &t->gcm_tex);
        /* maxlod is 4.8 fixed point, NOT an integer level count -- get this wrong and the
         * texture binds but renders nothing. maxlod = (num_levels-1)<<8 so the sampler can reach every uploaded mip. */
        {
            uint16_t maxlod = (uint16_t)(((t->num_levels ? t->num_levels : 1) - 1) << 8);
            rsxTextureControl(ctx, i, GCM_TRUE, 0, maxlod, GCM_TEXTURE_MAX_ANISO_1);
        }
        rsxTextureFilter(ctx, i, 0, t->min_filter, t->mag_filter,
                         GCM_TEXTURE_CONVOLUTION_QUINCUNX);
        rsxTextureWrapMode(ctx, i, t->wrap_s, t->wrap_t,
                           GCM_TEXTURE_CLAMP_TO_EDGE,
                           GCM_TEXTURE_UNSIGNED_REMAP_NORMAL,
                           GCM_TEXTURE_ZFUNC_NEVER, 0);

        tmu->dirty = 0;
        t->dirty = 0;
        tmu->applied = t;
    }
}

/* ---- 2D atlas ----
 * A copy of each small texture sits in a page with a one-texel border copied from its edges,
 * so clamped sampling matches the original. The original storage stays the one that 3D draws use. */

#define ATLAS_SIZE       1024
#define ATLAS_PITCH      (ATLAS_SIZE * 4)
#define ATLAS_MAX_PAGES  2
#define ATLAS_MAX_DIM    64
#define ATLAS_MAX_SHELVES 96
#define ATLAS_MAX_FREE   512

typedef struct {
    uint16_t y, h, x;
} atlas_shelf_t;

typedef struct {
    ps3gl_texture_t tex;
    atlas_shelf_t   shelves[ATLAS_MAX_SHELVES];
    int             num_shelves;
    uint16_t        top;
} atlas_page_t;

typedef struct {
    uint8_t  page;
    uint16_t x, y, w, h;
} atlas_free_t;

static atlas_page_t *s_pages[ATLAS_MAX_PAGES];
static atlas_free_t s_free[ATLAS_MAX_FREE];
static int s_num_free;

static void atlas_shutdown(void)
{
    for (int i = 0; i < ATLAS_MAX_PAGES; i++) {
        if (!s_pages[i]) continue;
        if (s_pages[i]->tex.data) rsxFree(s_pages[i]->tex.data);
        free(s_pages[i]);
        s_pages[i] = NULL;
    }
    s_num_free = 0;
    for (int i = 0; i < PS3GL_MAX_TEXTURES; i++)
        ps3gl.textures[i].atlas_page = 0;
}

static atlas_page_t *atlas_new_page(void)
{
    atlas_page_t *p = (atlas_page_t *)calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->tex.data = (uint8_t *)rsxMemalign(128, ATLAS_PITCH * ATLAS_SIZE);
    if (!p->tex.data) {
        ps3gl_vram_failed(ATLAS_PITCH * ATLAS_SIZE);
        free(p);
        return NULL;
    }
    ps3gl_vram_fixed(ATLAS_PITCH * ATLAS_SIZE);
    rsxAddressToOffset(p->tex.data, &p->tex.offset);
    p->tex.glname     = -3;
    p->tex.width      = ATLAS_SIZE;
    p->tex.height     = ATLAS_SIZE;
    p->tex.bpp        = 4;
    p->tex.num_levels = 1;
    p->tex.max_levels = 1;
    p->tex.wrap_s     = GCM_TEXTURE_CLAMP_TO_EDGE;
    p->tex.wrap_t     = GCM_TEXTURE_CLAMP_TO_EDGE;
    p->tex.min_filter = GCM_TEXTURE_NEAREST;
    p->tex.mag_filter = GCM_TEXTURE_NEAREST;
    p->tex.remap      = PS3GL_TEX_REMAP_IDENTITY;
    build_gcm_texture(&p->tex);
    p->tex.dirty = 1;
    return p;
}

/* Taken once, before the textures fill the VRAM. A draw must never allocate a page:
 * with the VRAM full, each 2D draw would search the whole heap again. */
static void atlas_init(void)
{
    for (int i = 0; i < ATLAS_MAX_PAGES; i++)
        s_pages[i] = atlas_new_page();
}

void ps3gl_atlas_evict(ps3gl_texture_t *t)
{
    if (!t || !t->atlas_page) return;
    if (s_num_free < ATLAS_MAX_FREE) {
        atlas_free_t *f = &s_free[s_num_free++];
        f->page = t->atlas_page;
        f->x = t->atlas_x;
        f->y = t->atlas_y;
        f->w = (uint16_t)(t->width + 2);
        f->h = (uint16_t)(t->height + 2);
    }
    t->atlas_page = 0;
}

/* Finds room for a pw x ph slot in page index pi; returns 1 and the origin on success. */
static int atlas_alloc_in(int pi, uint16_t pw, uint16_t ph, uint16_t *x, uint16_t *y)
{
    atlas_page_t *p = s_pages[pi];
    for (int i = 0; i < s_num_free; i++) {
        if (s_free[i].page == pi + 1 && s_free[i].w == pw && s_free[i].h == ph) {
            *x = s_free[i].x;
            *y = s_free[i].y;
            s_free[i] = s_free[--s_num_free];
            return 1;
        }
    }
    for (int i = 0; i < p->num_shelves; i++) {
        atlas_shelf_t *sh = &p->shelves[i];
        if (sh->h == ph && sh->x + pw <= ATLAS_SIZE) {
            *x = sh->x;
            *y = sh->y;
            sh->x = (uint16_t)(sh->x + pw);
            return 1;
        }
    }
    if (p->num_shelves < ATLAS_MAX_SHELVES && p->top + ph <= ATLAS_SIZE) {
        atlas_shelf_t *sh = &p->shelves[p->num_shelves++];
        sh->y = p->top;
        sh->h = ph;
        sh->x = pw;
        p->top = (uint16_t)(p->top + ph);
        *x = 0;
        *y = sh->y;
        return 1;
    }
    return 0;
}

/* GPU copy of the texture and its edge texels into the slot; the CPU never reads VRAM. */
static void atlas_blit(atlas_page_t *p, const ps3gl_texture_t *t, uint16_t x, uint16_t y)
{
    gcmContextData *ctx = ps3gl_get_ctx();
    const uint32_t w = t->width, h = t->height, tp = w * 4u;
    const uint32_t src = t->offset, last_row = src + (h - 1u) * tp;
    const uint32_t dst = p->tex.offset + (uint32_t)y * ATLAS_PITCH + (uint32_t)x * 4u;
    const uint32_t inner = dst + ATLAS_PITCH + 4u;
    const uint32_t bottom = dst + (h + 1u) * ATLAS_PITCH;

    if (!ctx) return;
    /* Earlier draws may still sample a reused slot; later draws must see the copy. */
    rsxSetWaitForIdle(ctx);
    ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, inner, ATLAS_PITCH, src, tp, tp, h);
    ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, inner - 4u, ATLAS_PITCH, src, tp, 4u, h);
    ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, inner + tp, ATLAS_PITCH, src + tp - 4u, tp, 4u, h);
    ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, dst + 4u, ATLAS_PITCH, src, tp, tp, 1u);
    ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, bottom + 4u, ATLAS_PITCH, last_row, tp, tp, 1u);
    ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, dst, ATLAS_PITCH, src, tp, 4u, 1u);
    ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, dst + (w + 1u) * 4u, ATLAS_PITCH, src + tp - 4u, tp, 4u, 1u);
    ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, bottom, ATLAS_PITCH, last_row, tp, 4u, 1u);
    ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL, bottom + (w + 1u) * 4u, ATLAS_PITCH, last_row + tp - 4u, tp, 4u, 1u);
    rsxSetWaitForIdle(ctx);
    rsxInvalidateTextureCache(ctx, GCM_INVALIDATE_TEXTURE);
}

static int atlas_filter_ok(uint8_t f)
{
    return f == GCM_TEXTURE_NEAREST || f == GCM_TEXTURE_LINEAR;
}

/* Page (1-based) holding t, with st -> page st as (au + s*su, av + t*sv); 0 if t cannot use the atlas. */
int ps3gl_atlas_slot(ps3gl_texture_t *t, float *au, float *av, float *su, float *sv)
{
    uint16_t x = 0, y = 0, pw, ph;
    int pi;

    if (!t || !t->data || t->flipped || t->num_levels != 1 || t->width > ATLAS_MAX_DIM
        || t->height > ATLAS_MAX_DIM || t->remap != PS3GL_TEX_REMAP_IDENTITY
        || !atlas_filter_ok(t->min_filter) || !atlas_filter_ok(t->mag_filter))
        return 0;

    if (t->atlas_page) {
        atlas_page_t *p = s_pages[t->atlas_page - 1];
        if (p && p->tex.min_filter == t->min_filter && p->tex.mag_filter == t->mag_filter)
            goto found;
        ps3gl_flush_pending();
        ps3gl_atlas_evict(t);
    }

    pw = (uint16_t)(t->width + 2);
    ph = (uint16_t)(t->height + 2);
    for (pi = 0; pi < ATLAS_MAX_PAGES; pi++) {
        atlas_page_t *p = s_pages[pi];
        if (!p) continue;
        if (p->num_shelves == 0) { /* still empty: takes the filter of its first texture */
            p->tex.min_filter = t->min_filter;
            p->tex.mag_filter = t->mag_filter;
            p->tex.dirty = 1;
        }
        if (p->tex.min_filter != t->min_filter || p->tex.mag_filter != t->mag_filter)
            continue;
        if (atlas_alloc_in(pi, pw, ph, &x, &y))
            break;
    }
    if (pi == ATLAS_MAX_PAGES)
        return 0;
    /* The copy goes into the command stream ahead of any fan that samples it. */
    ps3gl_flush_pending();
    atlas_blit(s_pages[pi], t, x, y);
    t->atlas_page = (uint8_t)(pi + 1);
    t->atlas_x = x;
    t->atlas_y = y;

found:
    *au = (float)(t->atlas_x + 1) / (float)ATLAS_SIZE;
    *av = (float)(t->atlas_y + 1) / (float)ATLAS_SIZE;
    *su = (float)t->width / (float)ATLAS_SIZE;
    *sv = (float)t->height / (float)ATLAS_SIZE;
    return t->atlas_page;
}

ps3gl_texture_t *ps3gl_atlas_page_texture(int page)
{
    return (page > 0 && page <= ATLAS_MAX_PAGES && s_pages[page - 1]) ? &s_pages[page - 1]->tex : NULL;
}

void ps3gl_Set2DMode(int on)
{
    ps3gl_mode2d = on;
}
