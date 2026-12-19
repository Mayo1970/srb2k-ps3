/* ps3gl_model.c -- model meshes read from VRAM-resident animation frames; the RSX lerps pos0 -> pos1. */

#include "ps3gl.h"
#include "../ps3_perf.h"

extern void ps3gl_inc_draw_count(void);
extern const float *ps3gl_get_mvp(void);

#define PS3GL_MODEL_MAX_ENTRIES 8192
#define PS3GL_MODEL_VRAM_CAP    (48u * 1024u * 1024u)

typedef struct {
    void    *ptr;
    uint32_t offset;
    uint32_t size;
} ps3gl_model_entry_t;

static ps3gl_model_entry_t s_models[PS3GL_MODEL_MAX_ENTRIES];
static uint32_t s_model_count;
static uint32_t s_model_bytes;  /* 128-byte aligned total, never above PS3GL_MODEL_VRAM_CAP */

uint32_t ps3gl_ModelBytes(void)
{
    return s_model_bytes;
}

uint32_t ps3gl_ModelUpload(const void *data, uint32_t bytes)
{
    ps3gl_flush_pending();
    uint64_t aligned;
    uint32_t offset;
    void *ptr;

    if (!data || !bytes || s_model_count >= PS3GL_MODEL_MAX_ENTRIES) return 0;
    aligned = ((uint64_t)bytes + 127u) & ~(uint64_t)127u;
    if (aligned > PS3GL_MODEL_VRAM_CAP - s_model_bytes) return 0;

    ptr = rsxMemalign(128, (uint32_t)aligned);
    if (!ptr) {
        ps3gl_vram_failed((uint32_t)aligned);
        return 0;
    }
    memcpy(ptr, data, bytes);
    if (rsxAddressToOffset(ptr, &offset)) {
        rsxFree(ptr);
        return 0;
    }

    s_models[s_model_count].ptr    = ptr;
    s_models[s_model_count].offset = offset;
    s_models[s_model_count].size   = bytes;
    s_model_bytes += (uint32_t)aligned;
    return ++s_model_count;
}

static int model_offset(uint32_t handle, uint32_t *offset)
{
    if (!handle || handle > s_model_count) return 0;
    *offset = s_models[handle - 1].offset;
    return 1;
}

static int draw_model_mesh(uint32_t pos0, uint32_t pos1, uint32_t uv, uint32_t idx,
                           uint32_t count, float weight)
{
    uint32_t pos0_off, pos1_off, uv_off, idx_off = 0;
    ps3gl_shader_t *m = &ps3gl.kart_model;
    ps3gl_program_t *p;
    gcmContextData *ctx;
    float params[4];
    float color[4];
    float consts[PS3GL_UNIFORM_SLOTS][4];
    uint32_t c;

    if (!ps3gl.current_program || count == 0) return 0;
    if (!model_offset(pos0, &pos0_off) || !model_offset(pos1, &pos1_off)
        || !model_offset(uv, &uv_off))
        return 0;
    if (idx && !model_offset(idx, &idx_off)) return 0;

    ctx = ps3gl_get_ctx();
    if (!ctx) return 0;
    ps3gl_inc_draw_count();
    ps3gl_apply_states();
    ps3gl_apply_matrices();
    ps3gl_apply_textures();

    if (ps3gl.active_vp != m->vp) {
        rsxLoadVertexProgram(ctx, m->vp, m->vp_ucode);
        ps3gl.active_vp = m->vp;
    }
    /* The model VP overwrites the constant file, so the next Kart draw must re-upload everything. */
    ps3gl.mvp_uploaded_gen = 0;
    ps3gl.uniforms_uploaded_program = PS3GL_NO_PROGRAM;
    ps3gl_bind_program_fp();

    p = &ps3gl.programs[ps3gl.current_program - 1];
    ps3gl_kart_constants(p, consts);
    if (m->mvp_const)
        rsxSetVertexProgramParameter(ctx, m->vp, m->mvp_const, ps3gl_get_mvp());
    for (int i = 0; i < PS3GL_UNIFORM_SLOTS; i++) {
        if (ps3gl.kart_model_uniform_const[i])
            rsxSetVertexProgramParameter(ctx, m->vp, ps3gl.kart_model_uniform_const[i], consts[i]);
    }
    params[0] = weight;
    params[1] = 0.0f;
    params[2] = 0.0f;
    params[3] = 0.0f;
    if (ps3gl.kart_model_params_const)
        rsxSetVertexProgramParameter(ctx, m->vp, ps3gl.kart_model_params_const, params);
    c = ps3gl.imm.color;
    color[0] = (float)(c >> 24) / 255.0f;
    color[1] = (float)((c >> 16) & 0xFFu) / 255.0f;
    color[2] = (float)((c >> 8) & 0xFFu) / 255.0f;
    color[3] = (float)(c & 0xFFu) / 255.0f;
    if (ps3gl.kart_model_color_const)
        rsxSetVertexProgramParameter(ctx, m->vp, ps3gl.kart_model_color_const, color);

    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_POS, 0, pos0_off, 16, 4,
                             GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_WEIGHT, 0, pos1_off, 16, 4,
                             GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX0, 0, uv_off, 8, 2,
                             GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    /* Size 0 disables the array; the model VP never reads these. */
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_COLOR0, 0, 0, 0, 0,
                             GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_TEX1, 0, 0, 0, 0,
                             GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);

    if (idx)
        rsxDrawIndexArray(ctx, GCM_TYPE_TRIANGLES, idx_off, count,
                          GCM_INDEX_TYPE_16B, GCM_LOCATION_RSX);
    else
        rsxDrawVertexArray(ctx, GCM_TYPE_TRIANGLES, 0, count);

    /* Kart draws never read pos1, so leave it disabled. */
    rsxBindVertexArrayAttrib(ctx, GCM_VERTEX_ATTRIB_WEIGHT, 0, 0, 0, 0,
                             GCM_VERTEX_DATA_TYPE_F32, GCM_LOCATION_RSX);
    return 1;
}

int ps3gl_DrawModelMesh(uint32_t pos0, uint32_t pos1, uint32_t uv, uint32_t idx,
                        uint32_t count, float weight)
{
    ps3gl_flush_pending();
    int drawn;

    PS3_Perf_Begin(PS3_PERF_GLSUBMIT);
    drawn = draw_model_mesh(pos0, pos1, uv, idx, count, weight);
    PS3_Perf_End(PS3_PERF_GLSUBMIT);
    return drawn;
}
