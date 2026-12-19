/* GL-to-RSX layer: vertex arrays, buffer objects, glDrawArrays / glDrawElements */

#include "ps3gl.h"
#include "../ps3_perf.h"
#include <stdio.h>
#include <stdlib.h>

extern void ps3gl_inc_draw_count(void);

/* GL vertex array functions */

static void set_array(ps3gl_array_ptr_t *a, GLint size, GLenum type,
                      GLsizei stride, const void *ptr)
{
    a->ptr    = ptr;
    a->size   = size;
    a->type   = type;
    a->stride = stride;
    a->buffer = ps3gl.bound_array_buffer;
}

void ps3gl_VertexPointer(GLint size, GLenum type, GLsizei stride,
                         const void *ptr)
{
    set_array(&ps3gl.va_vertex, size, type, stride, ptr);
}

void ps3gl_TexCoordPointer(GLint size, GLenum type, GLsizei stride,
                           const void *ptr)
{
    set_array(&ps3gl.va_texcoord[ps3gl.client_active_tmu], size, type, stride, ptr);
}

void ps3gl_ColorPointer(GLint size, GLenum type, GLsizei stride,
                        const void *ptr)
{
    set_array(&ps3gl.va_color, size, type, stride, ptr);
}

/* There is no lighting, so normals are never read. */
void ps3gl_NormalPointer(GLenum type, GLsizei stride, const void *ptr)
{
    (void)type; (void)stride; (void)ptr;
}

static ps3gl_array_ptr_t *client_array(GLenum cap)
{
    switch (cap) {
    case GL_VERTEX_ARRAY:        return &ps3gl.va_vertex;
    case GL_COLOR_ARRAY:         return &ps3gl.va_color;
    case GL_TEXTURE_COORD_ARRAY: return &ps3gl.va_texcoord[ps3gl.client_active_tmu];
    default:                     return NULL;
    }
}

void ps3gl_EnableClientState(GLenum cap)
{
    ps3gl_array_ptr_t *a = client_array(cap);
    if (a) a->enabled = 1;
}

void ps3gl_DisableClientState(GLenum cap)
{
    ps3gl_array_ptr_t *a = client_array(cap);
    if (a) a->enabled = 0;
}

void ps3gl_LockArraysEXT(GLint first, GLsizei count)
{
    ps3gl_flush_pending();
    ps3gl.va_locked     = 1;
    ps3gl.va_lock_first = first;
    ps3gl.va_lock_count = count;
}

void ps3gl_UnlockArraysEXT(void)
{
    ps3gl_flush_pending();
    ps3gl.va_locked = 0;
}

void ps3gl_ArrayElement(GLint i) { ps3gl_flush_pending(); (void)i; }

/* Buffer objects: main-memory storage, read like client arrays at draw time. */

void ps3gl_GenBuffers(GLsizei n, GLuint *buffers)
{
    if (!buffers) return;
    for (GLsizei i = 0; i < n; i++) {
        buffers[i] = 0;
        for (int j = 0; j < PS3GL_MAX_BUFFERS; j++) {
            ps3gl_buffer_t *b = &ps3gl.buffers[j];
            if (!b->used) {
                b->used = 1;
                b->data = NULL;
                b->size = 0;
                buffers[i] = (GLuint)j + 1;
                break;
            }
        }
        if (!buffers[i]) {
            static int warned = 0;
            if (!warned) {
                printf("[ps3gl] WARNING: buffer object pool exhausted\n");
                warned = 1;
            }
        }
    }
}

void ps3gl_DeleteBuffers(GLsizei n, const GLuint *buffers)
{
    ps3gl_flush_pending();
    if (!buffers) return;
    for (GLsizei i = 0; i < n; i++) {
        GLuint id = buffers[i];
        if (!id || id > PS3GL_MAX_BUFFERS) continue;
        free(ps3gl.buffers[id - 1].data);
        memset(&ps3gl.buffers[id - 1], 0, sizeof(ps3gl.buffers[id - 1]));
        if (ps3gl.bound_array_buffer == id)   ps3gl.bound_array_buffer = 0;
        if (ps3gl.bound_element_buffer == id) ps3gl.bound_element_buffer = 0;
    }
}

void ps3gl_BindBuffer(GLenum target, GLuint buffer)
{
    ps3gl_flush_pending();
    if (buffer > PS3GL_MAX_BUFFERS) buffer = 0;
    if (target == GL_ARRAY_BUFFER)
        ps3gl.bound_array_buffer = buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER)
        ps3gl.bound_element_buffer = buffer;
}

void ps3gl_BufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    ps3gl_flush_pending();
    GLuint id = 0;
    ps3gl_buffer_t *b;
    (void)usage;

    if (target == GL_ARRAY_BUFFER)
        id = ps3gl.bound_array_buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER)
        id = ps3gl.bound_element_buffer;
    if (!id || size < 0) return;

    b = &ps3gl.buffers[id - 1];
    if (!b->used) return;
    if (b->size != (size_t)size) {
        free(b->data);
        b->data = size ? (uint8_t *)malloc((size_t)size) : NULL;
        b->size = b->data ? (size_t)size : 0;
    }
    if (b->data && data)
        memcpy(b->data, data, b->size);
}

const uint8_t *ps3gl_buffer_resolve(GLuint buffer, const void *ptr)
{
    const ps3gl_buffer_t *b;
    uintptr_t offset = (uintptr_t)ptr;

    if (!buffer) return (const uint8_t *)ptr;
    if (buffer > PS3GL_MAX_BUFFERS) return NULL;
    b = &ps3gl.buffers[buffer - 1];
    if (!b->used || !b->data || offset >= b->size) return NULL;
    return b->data + offset;
}

/* Vertex fetch */

typedef struct {
    const uint8_t *p;
    int            stride;
    GLenum         type;
    int            size;
} ps3gl_src_t;

static int type_bytes(GLenum type)
{
    switch (type) {
    case GL_BYTE:
    case GL_UNSIGNED_BYTE:  return 1;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT: return 2;
    case GL_DOUBLE:         return 8;
    default:                return 4;
    }
}

static int resolve_src(const ps3gl_array_ptr_t *a, ps3gl_src_t *s)
{
    if (!a->enabled) return 0;
    s->p = ps3gl_buffer_resolve(a->buffer, a->ptr);
    if (!s->p) return 0;
    s->type   = a->type;
    s->size   = a->size;
    s->stride = a->stride ? a->stride : a->size * type_bytes(a->type);
    return 1;
}

static inline float read_comp(const uint8_t *p, GLenum type, int i)
{
    switch (type) {
    case GL_FLOAT:          return ((const float *)p)[i];
    case GL_SHORT:          return (float)((const int16_t *)p)[i];
    case GL_UNSIGNED_SHORT: return (float)((const uint16_t *)p)[i];
    case GL_INT:            return (float)((const int32_t *)p)[i];
    case GL_BYTE:           return (float)((const int8_t *)p)[i];
    case GL_UNSIGNED_BYTE:  return (float)p[i];
    case GL_DOUBLE:         return (float)((const double *)p)[i];
    default:                return 0.0f;
    }
}

static inline uint32_t read_color(const ps3gl_src_t *s, const uint8_t *p)
{
    if (s->type == GL_UNSIGNED_BYTE)
        return ps3gl_pack_color_ub(p[0], p[1], p[2], s->size >= 4 ? p[3] : 255);
    return ps3gl_pack_color(read_comp(p, s->type, 0), read_comp(p, s->type, 1),
                            read_comp(p, s->type, 2),
                            s->size >= 4 ? read_comp(p, s->type, 3) : 1.0f);
}

/* A texture filled by a colour buffer copy holds its rows top-down, so t maps to 1 - t. */
static void tmu_t_map(int tmu, float *bias, float *scale)
{
    const ps3gl_texture_t *t = ps3gl.tmu[tmu].bound;
    int flip = t && t->flipped;
    *bias  = flip ? 1.0f : 0.0f;
    *scale = flip ? -1.0f : 1.0f;
}

/* Attribute layout of ps3gl_vertex_t, shared by every draw that reads the vertex ring. */
static void bind_vertex_attribs(gcmContextData *ctx, uint32_t vb_offset)
{
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_POS, 0,
                             vb_offset + PS3GL_VATTR_POS_OFF,
                             PS3GL_VERTEX_SIZE, 4,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX0, 0,
                             vb_offset + PS3GL_VATTR_TC0_OFF,
                             PS3GL_VERTEX_SIZE, 2,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX1, 0,
                             vb_offset + PS3GL_VATTR_TC1_OFF,
                             PS3GL_VERTEX_SIZE, 2,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_COLOR0, 0,
                             vb_offset + PS3GL_VATTR_COLOR_OFF,
                             PS3GL_VERTEX_SIZE, 4,
                             GCM_VERTEX_DATA_TYPE_U8,
                             GCM_LOCATION_RSX);
}

/* Kart programs read no tc1, so that attribute is disabled rather than fetched. */
static void bind_vertex_attribs24(gcmContextData *ctx, uint32_t vb_offset)
{
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_POS, 0,
                             vb_offset, PS3GL_VERTEX24_SIZE, 3,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX0, 0,
                             vb_offset + 12, PS3GL_VERTEX24_SIZE, 2,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX1, 0, 0, 0, 0,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_COLOR0, 0,
                             vb_offset + 20, PS3GL_VERTEX24_SIZE, 4,
                             GCM_VERTEX_DATA_TYPE_U8,
                             GCM_LOCATION_RSX);
}

static void bind_vertex_attribs24_cell(gcmContextData *ctx, uint32_t vb_offset)
{
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_POS, 0,
                             vb_offset, PS3GL_VERTEX24_SIZE, 3,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_CELL);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX0, 0,
                             vb_offset + 12, PS3GL_VERTEX24_SIZE, 2,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_CELL);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX1, 0, 0, 0, 0,
                             GCM_VERTEX_DATA_TYPE_F32,
                             GCM_LOCATION_CELL);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_COLOR0, 0,
                             vb_offset + 20, PS3GL_VERTEX24_SIZE, 4,
                             GCM_VERTEX_DATA_TYPE_U8,
                             GCM_LOCATION_CELL);
}

/* Copies vertices [first, first + count) into the vertex ring in one sequential pass and binds them. */
static int upload_vertices(gcmContextData *ctx, int first, int count)
{
    ps3gl_src_t pos, tc0, tc1, col;
    int has_tc0, has_tc1, has_col;
    uint32_t vb_offset;
    ps3gl_vertex_t *dst;
    const uint8_t *pp, *tp0, *tp1, *cp;
    const uint32_t imm_c = ps3gl.imm.color;
    float tb0, ts0, tb1, ts1;

    if (!resolve_src(&ps3gl.va_vertex, &pos)) return 0;
    has_tc0 = resolve_src(&ps3gl.va_texcoord[0], &tc0);
    has_tc1 = resolve_src(&ps3gl.va_texcoord[1], &tc1);
    has_col = resolve_src(&ps3gl.va_color, &col);

    dst = ps3gl_vring_alloc(count, &vb_offset);
    if (!dst) return 0;

    pp  = pos.p + (size_t)first * pos.stride;
    tp0 = has_tc0 ? tc0.p + (size_t)first * tc0.stride : NULL;
    tp1 = has_tc1 ? tc1.p + (size_t)first * tc1.stride : NULL;
    cp  = has_col ? col.p + (size_t)first * col.stride : NULL;
    tmu_t_map(0, &tb0, &ts0);
    tmu_t_map(1, &tb1, &ts1);

    if (pos.type == GL_FLOAT && pos.size == 3 && has_tc0 && tc0.type == GL_FLOAT
        && !has_tc1 && !has_col) {
        /* The renderer's FOutVector polygons: xyz + st, colour from glColor. */
        for (int i = 0; i < count; i++) {
            const float *v = (const float *)pp;
            const float *t = (const float *)tp0;
            ps3gl_vertex_t *o = &dst[i];
            o->x = v[0]; o->y = v[1]; o->z = v[2]; o->w = 1.0f;
            o->u0 = t[0]; o->v0 = tb0 + ts0 * t[1];
            o->u1 = 0.0f; o->v1 = 0.0f;
            o->color = imm_c;
            pp  += pos.stride;
            tp0 += tc0.stride;
        }
    } else {
        for (int i = 0; i < count; i++) {
            ps3gl_vertex_t *o = &dst[i];
            o->x = read_comp(pp, pos.type, 0);
            o->y = pos.size >= 2 ? read_comp(pp, pos.type, 1) : 0.0f;
            o->z = pos.size >= 3 ? read_comp(pp, pos.type, 2) : 0.0f;
            o->w = pos.size >= 4 ? read_comp(pp, pos.type, 3) : 1.0f;
            if (tp0) { o->u0 = read_comp(tp0, tc0.type, 0); o->v0 = tb0 + ts0 * read_comp(tp0, tc0.type, 1); tp0 += tc0.stride; }
            else     { o->u0 = 0.0f; o->v0 = tb0; }
            if (tp1) { o->u1 = read_comp(tp1, tc1.type, 0); o->v1 = tb1 + ts1 * read_comp(tp1, tc1.type, 1); tp1 += tc1.stride; }
            else     { o->u1 = 0.0f; o->v1 = tb1; }
            if (cp)  { o->color = read_color(&col, cp); cp += col.stride; }
            else     { o->color = imm_c; }
            pp += pos.stride;
        }
    }

    bind_vertex_attribs(ctx, vb_offset);
    return 1;
}

static gcmContextData *begin_draw(void)
{
    gcmContextData *ctx = ps3gl_get_ctx();
    if (!ctx) return NULL;
    ps3gl_inc_draw_count();
    ps3gl_apply_states();
    ps3gl_apply_matrices();
    ps3gl_apply_textures();
    ps3gl_apply_shader();
    return ctx;
}

/* Consecutive triangle fans with identical state merge into one indexed draw. Vertices are
 * copied at record time, so each fan keeps the colour and source data it was issued with. */
#define PEND_MAX_VERTS 8192
#define PEND_MAX_FANS  2048

static ps3gl_vertex_t pend_verts[PEND_MAX_VERTS];
static uint16_t pend_fan[PEND_MAX_FANS];
static uint32_t pend_nverts, pend_nfans;
static uint32_t merged_draws;
static int pend_page; /* atlas page the pending fans sample, 0 = the bound texture */

int ps3gl_pending_atlas_page(void)
{
    return pend_nfans ? pend_page : 0;
}

/* Atlas page for a 2D fan whose texcoords stay in [0,1], so a clamped slot samples like the texture. */
static int fan_atlas_page(const ps3gl_src_t *tc0, GLint first, GLsizei count,
                          float *au, float *av, float *su, float *sv)
{
    const ps3gl_tmu_t *t1 = &ps3gl.tmu[1];
    const uint8_t *tp;

    if (!ps3gl_atlas_on || !ps3gl_mode2d || ps3gl.current_program || !ps3gl.tmu[0].enabled
        || (t1->enabled && t1->bound && t1->bound->data))
        return 0;
    tp = tc0->p + (size_t)first * tc0->stride;
    for (GLsizei i = 0; i < count; i++, tp += tc0->stride) {
        const float *t = (const float *)tp;
        if (!(t[0] >= 0.0f && t[0] <= 1.0f && t[1] >= 0.0f && t[1] <= 1.0f))
            return 0;
    }
    return ps3gl_atlas_slot(ps3gl.tmu[0].bound, au, av, su, sv);
}

static void record_fan_atlas(const ps3gl_src_t *pos, const ps3gl_src_t *tc0, GLint first, GLsizei count,
                             float au, float av, float su, float sv)
{
    const uint8_t *pp = pos->p + (size_t)first * pos->stride;
    const uint8_t *tp = tc0->p + (size_t)first * tc0->stride;
    const uint32_t imm_c = ps3gl.imm.color;
    ps3gl_vertex_t *o = &pend_verts[pend_nverts];

    for (GLsizei i = 0; i < count; i++, o++) {
        const float *v = (const float *)pp;
        const float *t = (const float *)tp;
        o->x = v[0]; o->y = v[1]; o->z = v[2]; o->w = 1.0f;
        o->u0 = au + t[0] * su; o->v0 = av + t[1] * sv;
        o->u1 = 0.0f; o->v1 = 0.0f;
        o->color = imm_c;
        pp += pos->stride;
        tp += tc0->stride;
    }
    pend_fan[pend_nfans++] = (uint16_t)count;
    pend_nverts += (uint32_t)count;
}

/* Same sources as the upload_vertices fast path: float xyz, float st, no tc1, no colour array. */
static int fan_sources(ps3gl_src_t *pos, ps3gl_src_t *tc0)
{
    ps3gl_src_t extra;
    if (!resolve_src(&ps3gl.va_vertex, pos)) return 0;
    if (!resolve_src(&ps3gl.va_texcoord[0], tc0)) return 0;
    if (resolve_src(&ps3gl.va_texcoord[1], &extra)) return 0;
    if (resolve_src(&ps3gl.va_color, &extra)) return 0;
    return pos->type == GL_FLOAT && pos->size == 3 && tc0->type == GL_FLOAT;
}

static void record_fan(const ps3gl_src_t *pos, const ps3gl_src_t *tc0, GLint first, GLsizei count)
{
    const uint8_t *pp = pos->p + (size_t)first * pos->stride;
    const uint8_t *tp = tc0->p + (size_t)first * tc0->stride;
    const uint32_t imm_c = ps3gl.imm.color;
    ps3gl_vertex_t *o = &pend_verts[pend_nverts];
    float tb0, ts0;

    tmu_t_map(0, &tb0, &ts0);
    for (GLsizei i = 0; i < count; i++, o++) {
        const float *v = (const float *)pp;
        const float *t = (const float *)tp;
        o->x = v[0]; o->y = v[1]; o->z = v[2]; o->w = 1.0f;
        o->u0 = t[0]; o->v0 = tb0 + ts0 * t[1];
        o->u1 = 0.0f; o->v1 = 0.0f;
        o->color = imm_c;
        pp += pos->stride;
        tp += tc0->stride;
    }
    pend_fan[pend_nfans++] = (uint16_t)count;
    pend_nverts += (uint32_t)count;
}

void ps3gl_DrawArrays(GLenum mode, GLint first, GLsizei count)
{
    gcmContextData *ctx;
    ps3gl_src_t pos, tc0;

    if (mode == GL_TRIANGLE_FAN && count >= 3 && count <= PEND_MAX_VERTS && first >= 0
        && fan_sources(&pos, &tc0)) {
        float au = 0.0f, av = 0.0f, su = 1.0f, sv = 1.0f;
        int page = fan_atlas_page(&tc0, first, count, &au, &av, &su, &sv);
        /* Flushed before the timer starts so the flush is not counted inside GLSUBMIT twice. */
        if (pend_nfans && page != pend_page)
            ps3gl_flush_pending();
        if (pend_nverts + (uint32_t)count > PEND_MAX_VERTS || pend_nfans == PEND_MAX_FANS)
            ps3gl_flush_pending();
        PS3_Perf_Begin(PS3_PERF_GLSUBMIT);
        if (page)
            record_fan_atlas(&pos, &tc0, first, count, au, av, su, sv);
        else
            record_fan(&pos, &tc0, first, count);
        pend_page = page;
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }

    ps3gl_flush_pending();
    PS3_Perf_Begin(PS3_PERF_GLSUBMIT);
    if (count <= 0 || first < 0) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }
    ctx = begin_draw();
    if (!ctx || !upload_vertices(ctx, first, count)) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }
    rsxDrawVertexArray(ctx, ps3gl_gl_to_gcm_prim(mode), 0, count);
    PS3_Perf_End(PS3_PERF_GLSUBMIT);
}

static inline uint32_t index_at(const uint8_t *idx, GLenum type, GLsizei i)
{
    switch (type) {
    case GL_UNSIGNED_BYTE:  return idx[i];
    case GL_UNSIGNED_SHORT: return ((const uint16_t *)idx)[i];
    default:                return ((const uint32_t *)idx)[i];
    }
}

/* Uploads only the referenced vertex range and puts the rebased indices in the ring, so any index type
 * or count works (inline 16-bit indices cap a draw at 65536 and fill the command buffer). */
void ps3gl_DrawElements(GLenum mode, GLsizei count, GLenum type,
                        const void *indices)
{
    ps3gl_flush_pending();
    PS3_Perf_Begin(PS3_PERF_GLSUBMIT);
    const uint8_t *idx = ps3gl_buffer_resolve(ps3gl.bound_element_buffer, indices);
    gcmContextData *ctx;
    uint32_t lo = UINT32_MAX, hi = 0, num, ioff;
    int use16;

    if (count <= 0 || !idx) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }
    if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }

    for (GLsizei i = 0; i < count; i++) {
        uint32_t v = index_at(idx, type, i);
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    num = hi - lo + 1;
    if (num > (uint32_t)INT32_MAX) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }

    ctx = begin_draw();
    if (!ctx || !upload_vertices(ctx, (int)lo, (int)num)) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }

    use16 = num <= 65536;
    if (use16) {
        /* Two indices per 32-bit store: sequential full-word writes into write-combined VRAM. */
        uint32_t words = ((uint32_t)count + 1) / 2;
        uint32_t *out = (uint32_t *)ps3gl_vring_alloc_bytes(words * 4, 128, &ioff);
        if (!out) {
            PS3_Perf_End(PS3_PERF_GLSUBMIT);
            return;
        }
        for (uint32_t w = 0; w < words; w++) {
            uint32_t a = index_at(idx, type, (GLsizei)(w * 2)) - lo;
            uint32_t b = (w * 2 + 1 < (uint32_t)count) ? index_at(idx, type, (GLsizei)(w * 2 + 1)) - lo : 0;
            out[w] = (a << 16) | b;
        }
    } else {
        uint32_t *out = (uint32_t *)ps3gl_vring_alloc_bytes((uint32_t)count * 4, 128, &ioff);
        if (!out) {
            PS3_Perf_End(PS3_PERF_GLSUBMIT);
            return;
        }
        for (GLsizei i = 0; i < count; i++)
            out[i] = index_at(idx, type, i) - lo;
    }

    rsxDrawIndexArray(ctx, ps3gl_gl_to_gcm_prim(mode), ioff, (uint32_t)count,
                      use16 ? GCM_INDEX_TYPE_16B : GCM_INDEX_TYPE_32B,
                      GCM_LOCATION_RSX);
    PS3_Perf_End(PS3_PERF_GLSUBMIT);
}

/* Triangle fans as GL_TRIANGLES: each source vertex is written once into the ring. Callers keep
 * total_verts <= 65535 so the 16-bit indices stay valid. */
typedef struct {
    uint32_t *out;
    uint32_t  n;
    uint32_t  hold;
} idx_writer_t;

/* Two indices per word, high half first; the odd tail's low half stays 0. */
static inline void idx_put(idx_writer_t *w, uint32_t v)
{
    if (w->n & 1) w->out[w->n >> 1] = w->hold | v;
    else          w->hold = v << 16;
    w->n++;
}

void ps3gl_DrawFans(const float *xyzst, uint32_t stride_bytes,
                    const uint32_t *fan_first, const uint32_t *fan_count,
                    uint32_t num_fans, uint32_t total_verts)
{
    ps3gl_flush_pending();
    const uint8_t *src = (const uint8_t *)xyzst;
    const uint32_t imm_c = ps3gl.imm.color;
    gcmContextData *ctx;
    ps3gl_vertex_t *dst = NULL;
    ps3gl_vertex24_t *dst24 = NULL;
    idx_writer_t w;
    uint32_t vb_offset, ioff, index_count = 0, base = 0, words;
    float tb0, ts0;
    int kart;

    PS3_Perf_Begin(PS3_PERF_GLSUBMIT);
    if (num_fans == 0 || total_verts < 3 || total_verts > 65535) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }
    for (uint32_t f = 0; f < num_fans; f++)
        if (fan_count[f] >= 3) index_count += 3 * (fan_count[f] - 2);
    if (index_count == 0) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }

    ctx = begin_draw();
    if (!ctx) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }
    kart = ps3gl.current_program != 0;
    if (kart) {
        dst24 = (ps3gl_vertex24_t *)ps3gl_vring_alloc_bytes(total_verts * PS3GL_VERTEX24_SIZE, 16, &vb_offset);
        if (!dst24) {
            PS3_Perf_End(PS3_PERF_GLSUBMIT);
            return;
        }
    } else {
        dst = ps3gl_vring_alloc((int)total_verts, &vb_offset);
        if (!dst) {
            PS3_Perf_End(PS3_PERF_GLSUBMIT);
            return;
        }
    }
    words = (index_count + 1) / 2;
    w.out = (uint32_t *)ps3gl_vring_alloc_bytes(words * 4, 128, &ioff);
    if (!w.out) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }

    tmu_t_map(0, &tb0, &ts0);
    if (kart) {
        for (uint32_t f = 0; f < num_fans; f++) {
            const uint8_t *sp = src + (size_t)fan_first[f] * stride_bytes;
            for (uint32_t k = 0; k < fan_count[f]; k++) {
                const float *v = (const float *)sp;
                ps3gl_vertex24_t *o = dst24++;
                o->x = v[0]; o->y = v[1]; o->z = v[2];
                o->u0 = v[3]; o->v0 = tb0 + ts0 * v[4];
                o->color = imm_c;
                sp += stride_bytes;
            }
        }
    } else {
        for (uint32_t f = 0; f < num_fans; f++) {
            const uint8_t *sp = src + (size_t)fan_first[f] * stride_bytes;
            for (uint32_t k = 0; k < fan_count[f]; k++) {
                const float *v = (const float *)sp;
                ps3gl_vertex_t *o = dst++;
                o->x = v[0]; o->y = v[1]; o->z = v[2]; o->w = 1.0f;
                o->u0 = v[3]; o->v0 = tb0 + ts0 * v[4];
                o->u1 = 0.0f; o->v1 = 0.0f;
                o->color = imm_c;
                sp += stride_bytes;
            }
        }
    }

    w.n = 0;
    w.hold = 0;
    for (uint32_t f = 0; f < num_fans; f++) {
        uint32_t n = fan_count[f];
        for (uint32_t i = 2; i < n; i++) {
            idx_put(&w, base);
            idx_put(&w, base + i - 1);
            idx_put(&w, base + i);
        }
        base += n;
    }
    if (w.n & 1) w.out[w.n >> 1] = w.hold;

    if (kart) bind_vertex_attribs24(ctx, vb_offset);
    else      bind_vertex_attribs(ctx, vb_offset);
    rsxDrawIndexArray(ctx, GCM_TYPE_TRIANGLES, ioff, index_count,
                      GCM_INDEX_TYPE_16B, GCM_LOCATION_RSX);
    PS3_Perf_End(PS3_PERF_GLSUBMIT);
}

int ps3gl_DrawPrebuilt24(uint32_t vb_io_off, uint32_t ib_io_off, uint32_t index_count)
{
    gcmContextData *ctx;
    if (!ps3gl.current_program)
        return 0;
    ps3gl_flush_pending();
    PS3_Perf_Begin(PS3_PERF_GLSUBMIT);
    if (!index_count) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return 1;
    }
    ctx = begin_draw();
    if (!ctx) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return 0;
    }
    bind_vertex_attribs24_cell(ctx, vb_io_off);
    rsxDrawIndexArray(ctx, GCM_TYPE_TRIANGLES, ib_io_off, index_count,
                      GCM_INDEX_TYPE_16B, GCM_LOCATION_CELL);
    PS3_Perf_End(PS3_PERF_GLSUBMIT);
    return 1;
}

/* Each pending fan is a run of GL_TRIANGLE_FAN vertices; the flush emits them as one GL_TRIANGLES draw. */
void ps3gl_flush_pending(void)
{
    gcmContextData *ctx;
    ps3gl_vertex_t *dst;
    idx_writer_t w;
    uint32_t nverts = pend_nverts, nfans = pend_nfans;
    uint32_t vb_offset, ioff, index_count = 0, base = 0, words;

    if (nfans == 0) return;
    /* Cleared first: begin_draw re-enters through ps3gl_get_ctx -> ps3gl_restore_if_needed. */
    pend_nverts = 0;
    pend_nfans = 0;
    ps3gl_tex0_override = ps3gl_atlas_page_texture(pend_page);
    pend_page = 0;

    PS3_Perf_Begin(PS3_PERF_GLSUBMIT);
    for (uint32_t f = 0; f < nfans; f++) {
        uint32_t n = pend_fan[f];
        index_count += 3u * (n - 2u);
    }

    ctx = begin_draw();
    ps3gl_tex0_override = NULL;
    dst = ctx ? ps3gl_vring_alloc((int)nverts, &vb_offset) : NULL;
    if (!dst) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }
    memcpy(dst, pend_verts, nverts * PS3GL_VERTEX_SIZE);

    words = (index_count + 1) / 2;
    w.out = (uint32_t *)ps3gl_vring_alloc_bytes(words * 4, 128, &ioff);
    if (!w.out) {
        PS3_Perf_End(PS3_PERF_GLSUBMIT);
        return;
    }
    w.n = 0;
    w.hold = 0;
    for (uint32_t f = 0; f < nfans; f++) {
        uint32_t n = pend_fan[f];
        for (uint32_t i = 2; i < n; i++) {
            idx_put(&w, base);
            idx_put(&w, base + i - 1);
            idx_put(&w, base + i);
        }
        base += n;
    }
    if (w.n & 1) w.out[w.n >> 1] = w.hold;

    bind_vertex_attribs(ctx, vb_offset);
    rsxDrawIndexArray(ctx, GCM_TYPE_TRIANGLES, ioff, index_count,
                      GCM_INDEX_TYPE_16B, GCM_LOCATION_RSX);
    merged_draws += nfans - 1;
    PS3_Perf_End(PS3_PERF_GLSUBMIT);
}

uint32_t ps3gl_TakeMergedDraws(void)
{
    uint32_t n = merged_draws;
    merged_draws = 0;
    return n;
}
