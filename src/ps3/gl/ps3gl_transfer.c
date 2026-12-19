/* ps3gl_transfer.c -- colour buffer reads through the RSX DMA engine (texture copies, glReadPixels). */

#include "ps3gl.h"
#include <stdio.h>
#include <unistd.h>

extern const void *ps3_rsx_io_base;
extern size_t      ps3_rsx_io_size;

/* Label 68: labels below 64 are system-reserved, 64 and 66 fence the vertex ring, 65 is reserved. */
#define PS3GL_LABEL_TRANSFER    68
#define PS3GL_READBACK_BYTES    (1024 * 1024)

static uint32_t s_rt_offset, s_rt_pitch, s_rt_width, s_rt_height;
static int      s_rt_valid;
static uint32_t s_front_offset;
static int      s_front_valid, s_read_front;
static uint32_t s_transfer_seq;
static int      s_transfer_label_ready;

void ps3gl_SetColorTarget(uint32_t offset, uint32_t pitch, uint32_t width, uint32_t height)
{
    ps3gl_flush_pending();
    s_rt_offset = offset;
    s_rt_pitch  = pitch;
    s_rt_width  = width;
    s_rt_height = height;
    s_rt_valid  = 1;
}

/* The buffer just queued for flip; all display buffers share the back buffer's pitch and size. */
void ps3gl_SetFrontTarget(uint32_t offset)
{
    ps3gl_flush_pending();
    s_front_offset = offset;
    s_front_valid  = 1;
}

void ps3gl_ReadBuffer(GLenum mode)
{
    ps3gl_flush_pending();
    s_read_front = (mode == GL_FRONT);
}

int ps3gl_GetColorTarget(uint32_t *offset, uint32_t *pitch, uint32_t *width, uint32_t *height)
{
    if (!s_rt_valid) return 0;
    if (offset) *offset = s_rt_offset;
    if (pitch)  *pitch  = s_rt_pitch;
    if (width)  *width  = s_rt_width;
    if (height) *height = s_rt_height;
    return 1;
}

static uint32_t read_offset(void)
{
    return (s_read_front && s_front_valid) ? s_front_offset : s_rt_offset;
}

/* GL rows count up from the bottom; the RSX colour buffer counts down from the top. */
static uint32_t rt_row(GLint gl_row)
{
    return s_rt_height - 1u - (uint32_t)gl_row;
}

/* librsx's rsxSetTransferData copies one line when a pitch differs from the line length,
 * so pitched multi-line copies use the split calls. */
void ps3gl_transfer_lines(gcmContextData *ctx, uint8_t mode, uint32_t dst, uint32_t dst_pitch,
                           uint32_t src, uint32_t src_pitch, uint32_t line_bytes, uint32_t lines)
{
    while (lines > 0) {
        uint32_t n = lines > 2047u ? 2047u : lines;
        rsxSetTransferDataMode(ctx, mode);
        rsxSetTransferDataFormat(ctx, (s32)src_pitch, (s32)dst_pitch, line_bytes, n, 1, 1);
        rsxSetTransferDataOffset(ctx, dst, src);
        dst += n * dst_pitch;
        src += n * src_pitch;
        lines -= n;
    }
}

/* glCopyTexSubImage2D. A copy over the whole texture marks it flipped and needs one DMA launch;
 * a partial copy into GL-order texels flips one line at a time. */
void ps3gl_copy_color_rows(ps3gl_texture_t *t, GLint xoff, GLint yoff,
                           GLint x, GLint y, GLsizei w, GLsizei h)
{
    ps3gl_flush_pending();
    gcmContextData *ctx = ps3gl_get_ctx();
    uint32_t tpitch, src_base;

    if (!ctx || !s_rt_valid || !t || !t->data || w <= 0 || h <= 0) return;
    ps3gl_atlas_evict(t);
    t->alpha_class = PS3GL_ALPHA_ANY;
    if (xoff <= 0 && yoff <= 0 && xoff + w >= (GLint)t->width && yoff + h >= (GLint)t->height) {
        t->flipped = 1;
        ps3gl_flip_gen++;
    }
    if (x < 0)    { xoff -= x; w += x; x = 0; }
    if (xoff < 0) { x -= xoff; w += xoff; xoff = 0; }
    if (x + w > (GLint)s_rt_width) w = (GLint)s_rt_width - x;
    if (xoff + w > (GLint)t->width) w = (GLint)t->width - xoff;
    if (w <= 0) return;
    if (y < 0)    { yoff -= y; h += y; y = 0; }
    if (yoff < 0) { y -= yoff; h += yoff; yoff = 0; }
    if (y + h > (GLint)s_rt_height) h = (GLint)s_rt_height - y;
    if (yoff + h > (GLint)t->height) h = (GLint)t->height - yoff;
    if (h <= 0) return;
    tpitch   = (uint32_t)t->width * 4u;
    src_base = read_offset() + (uint32_t)x * 4u;

    /* Earlier draws must reach the colour buffer before the DMA reads it, and the copy
     * must land before later draws sample the texture. */
    rsxSetWaitForIdle(ctx);
    if (t->flipped) {
        /* Texel row th-1-L holds GL row L, so both walks run top-down in step. */
        ps3gl_transfer_lines(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL,
                       t->offset + ((uint32_t)t->height - (uint32_t)(yoff + h)) * tpitch + (uint32_t)xoff * 4u, tpitch,
                       src_base + rt_row(y + h - 1) * s_rt_pitch, s_rt_pitch,
                       (uint32_t)w * 4u, (uint32_t)h);
    } else {
        for (GLint r = 0; r < h; r++)
            rsxSetTransferData(ctx, GCM_TRANSFER_LOCAL_TO_LOCAL,
                               t->offset + (uint32_t)(yoff + r) * tpitch + (uint32_t)xoff * 4u, tpitch,
                               src_base + rt_row(y + r) * s_rt_pitch, s_rt_pitch,
                               (uint32_t)w * 4u, 1);
    }
    rsxSetWaitForIdle(ctx);
    rsxInvalidateTextureCache(ctx, GCM_INVALIDATE_TEXTURE);
    t->dirty = 1;
}

/* Copies colour buffer rows into the last megabyte of the RSX IO window (the command buffer
 * sits at its start), waits for a label, then converts from main memory. */
void ps3gl_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h,
                      GLenum format, GLenum type, void *pixels)
{
    ps3gl_flush_pending();
    gcmContextData *ctx = ps3gl_get_ctx();
    volatile uint32_t *label;
    uint8_t *bounce, *out = (uint8_t *)pixels;
    uint32_t bounce_off;
    GLint src_x, copy_w, rows_per_pass;
    int bpp;

    if (!ctx || !pixels || !s_rt_valid || w <= 0 || h <= 0 || type != GL_UNSIGNED_BYTE) return;
    if (format == GL_RGB)
        bpp = 3;
    else if (format == GL_RGBA)
        bpp = 4;
    else
        return;
    if (!ps3_rsx_io_base || ps3_rsx_io_size < 2u * PS3GL_READBACK_BYTES) return;
    if ((uint32_t)w * 4u > PS3GL_READBACK_BYTES) return;

    bounce = (uint8_t *)ps3_rsx_io_base + ps3_rsx_io_size - PS3GL_READBACK_BYTES;
    if (rsxAddressToOffset(bounce, &bounce_off) != 0) return;
    label = (volatile uint32_t *)gcmGetLabelAddress(PS3GL_LABEL_TRANSFER);
    if (!label) return;
    if (!s_transfer_label_ready) {
        *label = 0;
        s_transfer_seq = 0;
        s_transfer_label_ready = 1;
    }

    memset(pixels, 0, (size_t)w * (size_t)h * (size_t)bpp);
    src_x  = x < 0 ? 0 : x;
    copy_w = (x + w > (GLint)s_rt_width ? (GLint)s_rt_width : x + w) - src_x;
    if (copy_w <= 0) return;
    rows_per_pass = (GLint)(PS3GL_READBACK_BYTES / ((uint32_t)w * 4u));

    for (GLint first = 0; first < h; first += rows_per_pass) {
        GLint rows = h - first < rows_per_pass ? h - first : rows_per_pass;
        uint32_t seq;
        int waited = 0;

        rsxSetWaitForIdle(ctx);
        for (GLint r = 0; r < rows; r++) {
            GLint gl_row = y + first + r;
            if (gl_row < 0 || gl_row >= (GLint)s_rt_height) continue;
            rsxSetTransferData(ctx, GCM_TRANSFER_LOCAL_TO_MAIN,
                               bounce_off + (uint32_t)r * (uint32_t)w * 4u + (uint32_t)(src_x - x) * 4u,
                               (uint32_t)w * 4u,
                               read_offset() + rt_row(gl_row) * s_rt_pitch + (uint32_t)src_x * 4u,
                               s_rt_pitch, (uint32_t)copy_w * 4u, 1);
        }
        rsxSetWaitForIdle(ctx);
        seq = ++s_transfer_seq;
        rsxSetWriteBackendLabel(ctx, PS3GL_LABEL_TRANSFER, seq);
        rsxFlushBuffer(ctx);
        while (*label != seq && waited < 20000) {
            usleep(100);
            waited++;
        }
        if (*label != seq) {
            printf("[ps3gl] WARNING: glReadPixels transfer timed out\n");
            return;
        }
        __sync_synchronize();

        for (GLint r = 0; r < rows; r++) {
            GLint gl_row = y + first + r;
            const uint8_t *src;
            uint8_t *dst;
            if (gl_row < 0 || gl_row >= (GLint)s_rt_height) continue;
            src = bounce + (size_t)r * (size_t)w * 4u + (size_t)(src_x - x) * 4u;
            dst = out + ((size_t)(first + r) * (size_t)w + (size_t)(src_x - x)) * (size_t)bpp;
            for (GLint c = 0; c < copy_w; c++, src += 4, dst += bpp) {
                /* A8R8G8B8 in memory is A, R, G, B */
                dst[0] = src[1];
                dst[1] = src[2];
                dst[2] = src[3];
                if (bpp == 4) dst[3] = src[0];
            }
        }
    }
}
