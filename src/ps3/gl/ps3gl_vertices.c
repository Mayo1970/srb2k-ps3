/* ps3gl_vertices.c -- GL-to-RSX: vertex accumulation and ring buffer. */

#include "ps3gl.h"
#include "../ps3_perf.h"
#include "../ps3_rsx.h"
#include <stdio.h>

/* Forward declaration from ps3gl_matrices.c */
extern const float *ps3gl_get_mvp(void);

/* Ring buffer management */

void ps3gl_vring_init(void)
{
    static const int seg_labels[PS3GL_VRING_SEGMENTS] = {
        PS3GL_LABEL_VRING_SEG0, PS3GL_LABEL_VRING_SEG1
    };

    ps3gl.vring.seg_capacity = PS3GL_VRING_SIZE / PS3GL_VRING_SEGMENTS;
    ps3gl.vring.base = (uint8_t *)rsxMemalign(128, PS3GL_VRING_SIZE);
    if (!ps3gl.vring.base) {
        printf("[ps3gl] FATAL: failed to allocate vertex ring buffer (%u bytes)\n",
               PS3GL_VRING_SIZE);
        return;
    }
    ps3gl_vram_fixed(PS3GL_VRING_SIZE);
    rsxAddressToOffset(ps3gl.vring.base, &ps3gl.vring.base_off);
    ps3gl.vring.head    = 0;
    ps3gl.vring.cur_seg = 0;

    /* One backend label per segment -- RSX only writes fence_val here once the pipeline
     * fully drains. begin_frame waits on it before reusing that segment's head. */
    for (int i = 0; i < PS3GL_VRING_SEGMENTS; i++) {
        ps3gl.vring.fence_label[i] = (volatile uint32_t *)gcmGetLabelAddress(seg_labels[i]);
        ps3gl.vring.fence_val[i]   = 0;
        if (ps3gl.vring.fence_label[i])
            *ps3gl.vring.fence_label[i] = 0;
    }

    printf("[ps3gl] Vertex ring buffer: %u bytes (%d x %u) at %p (offset 0x%08x)\n",
           PS3GL_VRING_SIZE, PS3GL_VRING_SEGMENTS, ps3gl.vring.seg_capacity,
           ps3gl.vring.base, ps3gl.vring.base_off);
}

void ps3gl_vring_shutdown(void)
{
    if (ps3gl.vring.base) {
        rsxFree(ps3gl.vring.base);
        ps3gl.vring.base = NULL;
    }
}

void *ps3gl_vring_alloc_bytes(uint32_t bytes, uint32_t align, uint32_t *out_offset)
{
    /* Every carve aligns its own start (16 B vertices, 128 B indices): a misaligned attribute
     * offset wedges RSX vertex fetch and freezes the whole console. */
    uint32_t head = (ps3gl.vring.head + align - 1u) & ~(align - 1u);

    if (!ps3gl.vring.base || head + bytes > ps3gl.vring.seg_capacity) {
        /* Segment full for this frame -- refuse to wrap rather than stomp data the GPU hasn't
         * fetched yet (submission runs ahead of GPU execution). Should never trip; if it does, drop the batch, don't silently corrupt the frame. */
        static int warned = 0;
        if (!warned) {
            printf("[ps3gl] WARNING: vertex ring segment exhausted this frame "
                   "(need %u, have %u of %u) -- dropping draw\n",
                   bytes, ps3gl.vring.seg_capacity - ps3gl.vring.head,
                   ps3gl.vring.seg_capacity);
            warned = 1;
        }
        return NULL;
    }

    uint32_t seg_base = (uint32_t)ps3gl.vring.cur_seg * ps3gl.vring.seg_capacity;
    void *ptr = ps3gl.vring.base + seg_base + head;
    *out_offset = ps3gl.vring.base_off + seg_base + head;
    ps3gl.vring.head = (head + bytes + 15u) & ~15u;
    return ptr;
}

/* Gives the free rest of this frame's segment; ps3gl_cring_commit then keeps the bytes in use. */
int ps3gl_cring_open(uint64_t *out_ea, uint32_t *out_io_off, uint32_t *out_cap)
{
    uint32_t head, segment, relative, offset, bytes;
    uintptr_t io_begin, address;
    uint8_t *ptr;

    if (!out_ea || !out_io_off || !out_cap || !ps3_rsx_io_base
        || ps3_rsx_io_size < PS3GL_CRING_END)
        return 0;
    head = (ps3gl.vring.cring_head + 127u) & ~127u;
    if (head >= PS3GL_CRING_SEGMENT)
        return 0;
    bytes = PS3GL_CRING_SEGMENT - head;
    segment = (uint32_t)ps3gl.vring.cur_seg * PS3GL_CRING_SEGMENT;
    relative = PS3GL_CRING_FIRST + segment + head;
    if (relative < PS3GL_CRING_FIRST || relative > PS3GL_CRING_END
        || bytes > PS3GL_CRING_END - relative || bytes > ps3_rsx_io_size - relative)
        return 0;
    ptr = (uint8_t *)ps3_rsx_io_base + relative;
    io_begin = (uintptr_t)ps3_rsx_io_base;
    address = (uintptr_t)ptr;
    if (address < io_begin || address - io_begin != relative
        || bytes > ps3_rsx_io_size - (size_t)(address - io_begin)
        || rsxAddressToOffset(ptr, &offset) != 0 || bytes > UINT32_MAX - offset)
        return 0;
    *out_ea = (uint64_t)address;
    *out_io_off = offset;
    *out_cap = bytes;
    return 1;
}

void ps3gl_cring_commit(uint32_t bytes)
{
    ps3gl.vring.cring_head = ((ps3gl.vring.cring_head + 127u) & ~127u) + bytes;
}

ps3gl_vertex_t *ps3gl_vring_alloc(int count, uint32_t *out_offset)
{
    return (ps3gl_vertex_t *)ps3gl_vring_alloc_bytes((uint32_t)(count * PS3GL_VERTEX_SIZE),
                                                     16u, out_offset);
}

/* GL primitive type -> GCM primitive type */

uint32_t ps3gl_gl_to_gcm_prim(GLenum mode)
{
    ps3gl_flush_pending();
    switch (mode) {
    case GL_POINTS:         return GCM_TYPE_POINTS;
    case GL_LINES:          return GCM_TYPE_LINES;
    case GL_LINE_LOOP:      return GCM_TYPE_LINE_LOOP;
    case GL_LINE_STRIP:     return GCM_TYPE_LINE_STRIP;
    case GL_TRIANGLES:      return GCM_TYPE_TRIANGLES;
    case GL_TRIANGLE_STRIP: return GCM_TYPE_TRIANGLE_STRIP;
    case GL_TRIANGLE_FAN:   return GCM_TYPE_TRIANGLE_FAN;
    case GL_QUADS:          return GCM_TYPE_QUADS;
    case GL_QUAD_STRIP:     return GCM_TYPE_QUAD_STRIP;
    case GL_POLYGON:        return GCM_TYPE_TRIANGLE_FAN;
    default:                return GCM_TYPE_TRIANGLES;
    }
}

/* Submit accumulated vertices to RSX */

static void flush_immediate(void)
{
    int count = ps3gl.imm.count;
    if (count == 0) return;

    /* Apply all deferred state */
    ps3gl_apply_states();
    ps3gl_apply_matrices();
    ps3gl_apply_textures();
    ps3gl_apply_shader();

    /* Copy vertices into ring buffer */
    uint32_t vb_offset;
    ps3gl_vertex_t *dst = ps3gl_vring_alloc(count, &vb_offset);
    if (!dst) return;
    memcpy(dst, ps3gl.imm.buf, count * PS3GL_VERTEX_SIZE);

    gcmContextData *ctx = ps3gl_get_ctx();
    if (!ctx) return;

    /* Bind vertex attributes from ring buffer */
    /* Position: attr 0, 4 floats */
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_POS, 0,
                             vb_offset + PS3GL_VATTR_POS_OFF,
                             PS3GL_VERTEX_SIZE, 4,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_RSX);
    /* Texcoord 0: attr 8, 2 floats */
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX0, 0,
                             vb_offset + PS3GL_VATTR_TC0_OFF,
                             PS3GL_VERTEX_SIZE, 2,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_RSX);
    /* Texcoord 1: attr 9, 2 floats */
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX1, 0,
                             vb_offset + PS3GL_VATTR_TC1_OFF,
                             PS3GL_VERTEX_SIZE, 2,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_RSX);
    /* Color: attr 3, 4 unsigned bytes */
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_COLOR0, 0,
                             vb_offset + PS3GL_VATTR_COLOR_OFF,
                             PS3GL_VERTEX_SIZE, 4,
                             GCM_VERTEX_DATA_TYPE_U8,
                             GCM_LOCATION_RSX);

    /* Draw */
    rsxDrawVertexArray(ctx, ps3gl_gl_to_gcm_prim(ps3gl.imm.prim), 0, count);
}

/* GL immediate mode functions */

void ps3gl_Begin(GLenum mode)
{
    ps3gl_flush_pending();
    ps3gl.imm.count = 0;
    ps3gl.imm.prim  = mode;
}

void ps3gl_End(void)
{
    ps3gl_flush_pending();
    flush_immediate();
    ps3gl.imm.count = 0;
}

void ps3gl_Vertex2f(GLfloat x, GLfloat y)
{
    ps3gl_flush_pending();
    if (ps3gl.imm.count >= PS3GL_MAX_VERTS) return;
    ps3gl_vertex_t *v = &ps3gl.imm.buf[ps3gl.imm.count++];
    v->x  = x;  v->y  = y;  v->z = 0.0f; v->w = 1.0f;
    v->u0 = ps3gl.imm.u0; v->v0 = ps3gl.imm.v0;
    v->u1 = ps3gl.imm.u1; v->v1 = ps3gl.imm.v1;
    v->color = ps3gl.imm.color;
}

void ps3gl_Vertex3f(GLfloat x, GLfloat y, GLfloat z)
{
    ps3gl_flush_pending();
    if (ps3gl.imm.count >= PS3GL_MAX_VERTS) return;
    ps3gl_vertex_t *v = &ps3gl.imm.buf[ps3gl.imm.count++];
    v->x  = x;  v->y  = y;  v->z = z; v->w = 1.0f;
    v->u0 = ps3gl.imm.u0; v->v0 = ps3gl.imm.v0;
    v->u1 = ps3gl.imm.u1; v->v1 = ps3gl.imm.v1;
    v->color = ps3gl.imm.color;
}

void ps3gl_Vertex3fv(const GLfloat *vv)
{
    ps3gl_flush_pending();
    ps3gl_Vertex3f(vv[0], vv[1], vv[2]);
}

void ps3gl_TexCoord2f(GLfloat s, GLfloat t)
{
    ps3gl_flush_pending();
    ps3gl.imm.u0 = s;
    ps3gl.imm.v0 = t;
}

void ps3gl_TexCoord2fv(const GLfloat *v)
{
    ps3gl_flush_pending();
    ps3gl.imm.u0 = v[0];
    ps3gl.imm.v0 = v[1];
}

void ps3gl_MultiTexCoord2fARB(GLenum target, GLfloat s, GLfloat t)
{
    ps3gl_flush_pending();
    int tmu = (int)(target - GL_TEXTURE0_ARB);
    if (tmu == 0) {
        ps3gl.imm.u0 = s;
        ps3gl.imm.v0 = t;
    } else if (tmu == 1) {
        ps3gl.imm.u1 = s;
        ps3gl.imm.v1 = t;
    }
}

void ps3gl_MultiTexCoord2fv(GLenum target, const GLfloat *v)
{
    ps3gl_flush_pending();
    ps3gl_MultiTexCoord2fARB(target, v[0], v[1]);
}

/* Frame draw count tracking */
static int ps3gl_frame_draw_count = 0;

void ps3gl_Finish(void) { ps3gl_flush_pending(); ps3gl_frame_draw_count = 0; }
void ps3gl_inc_draw_count(void)
{
    ps3gl_frame_draw_count++;
    PS3_Perf_Count(PS3_PERF_CNT_DRAWS, 1);
}
void ps3gl_Flush(void) { ps3gl_flush_pending(); }
void ps3gl_DrawBuffer(GLenum mode) { ps3gl_flush_pending(); (void)mode; }
