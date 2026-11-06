/* GL-to-RSX layer: vertex arrays, buffer objects, glDrawArrays / glDrawElements */

#include "ps3gl.h"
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
    ps3gl.va_locked     = 1;
    ps3gl.va_lock_first = first;
    ps3gl.va_lock_count = count;
}

void ps3gl_UnlockArraysEXT(void)
{
    ps3gl.va_locked = 0;
}

void ps3gl_ArrayElement(GLint i) { (void)i; }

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
    if (buffer > PS3GL_MAX_BUFFERS) buffer = 0;
    if (target == GL_ARRAY_BUFFER)
        ps3gl.bound_array_buffer = buffer;
    else if (target == GL_ELEMENT_ARRAY_BUFFER)
        ps3gl.bound_element_buffer = buffer;
}

void ps3gl_BufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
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

void ps3gl_DrawArrays(GLenum mode, GLint first, GLsizei count)
{
    gcmContextData *ctx;

    if (count <= 0 || first < 0) return;
    ctx = begin_draw();
    if (!ctx || !upload_vertices(ctx, first, count)) return;
    rsxDrawVertexArray(ctx, ps3gl_gl_to_gcm_prim(mode), 0, count);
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
    const uint8_t *idx = ps3gl_buffer_resolve(ps3gl.bound_element_buffer, indices);
    gcmContextData *ctx;
    uint32_t lo = UINT32_MAX, hi = 0, num, ioff;
    int use16;

    if (count <= 0 || !idx) return;
    if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT)
        return;

    for (GLsizei i = 0; i < count; i++) {
        uint32_t v = index_at(idx, type, i);
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    num = hi - lo + 1;
    if (num > (uint32_t)INT32_MAX) return;

    ctx = begin_draw();
    if (!ctx || !upload_vertices(ctx, (int)lo, (int)num)) return;

    use16 = num <= 65536;
    if (use16) {
        /* Two indices per 32-bit store: sequential full-word writes into write-combined VRAM. */
        uint32_t words = ((uint32_t)count + 1) / 2;
        uint32_t *out = (uint32_t *)ps3gl_vring_alloc_bytes(words * 4, 128, &ioff);
        if (!out) return;
        for (uint32_t w = 0; w < words; w++) {
            uint32_t a = index_at(idx, type, (GLsizei)(w * 2)) - lo;
            uint32_t b = (w * 2 + 1 < (uint32_t)count) ? index_at(idx, type, (GLsizei)(w * 2 + 1)) - lo : 0;
            out[w] = (a << 16) | b;
        }
    } else {
        uint32_t *out = (uint32_t *)ps3gl_vring_alloc_bytes((uint32_t)count * 4, 128, &ioff);
        if (!out) return;
        for (GLsizei i = 0; i < count; i++)
            out[i] = index_at(idx, type, i) - lo;
    }

    rsxDrawIndexArray(ctx, ps3gl_gl_to_gcm_prim(mode), ioff, (uint32_t)count,
                      use16 ? GCM_INDEX_TYPE_16B : GCM_INDEX_TYPE_32B,
                      GCM_LOCATION_RSX);
}
