/* ps3gl_shaders.c -- GL-to-RSX layer: texenv fragment programs on one shared vertex program, plus the
 * prebuilt Kart programs. If PS3GL_SHADERS_AVAILABLE==0 the shaders weren't compiled -- nothing renders. */

#include "ps3gl.h"
#include "ps3gl_shader_data.h"
#include "ps3gl_kart_shader_data.h"
#include <math.h>
#include <stdio.h>
#ifdef PS3_DEBUG
#include "../ps3_platform.h"
#endif

/* Forward declarations */
extern const float *ps3gl_get_mvp(void);
extern uint32_t ps3gl_get_mvp_generation(void);

#if PS3GL_SHADERS_AVAILABLE

/* Shader loading helpers */

static void load_vp(ps3gl_shader_t *s, const void *data, uint32_t size)
{
    (void)size;
    s->vp = (rsxVertexProgram *)data;
    rsxVertexProgramGetUCode(s->vp, &s->vp_ucode, &s->vp_ucode_size);
}

/* Ucode words are stored with their 16-bit halves swapped. */
static uint32_t fp_swap_halves(uint32_t v)
{
    return (v << 16) | (v >> 16);
}

/* cgcomp -a disables perspective correction on direct TEXCOORD reads; without it the value is divided by w.
 * Only sequential stores to dst: it is write-combined RSX memory. Returns the number of patched instructions. */
static uint32_t copy_fp_ucode(uint32_t *dst, const uint32_t *src, uint32_t size)
{
    uint32_t words = size / 4;
    uint32_t i = 0;
    uint32_t patched = 0;

    while (i + 4 <= words) {
        uint32_t l0 = fp_swap_halves(src[i]);
        uint32_t l1 = fp_swap_halves(src[i + 1]);
        uint32_t l2 = fp_swap_halves(src[i + 2]);
        uint32_t l3 = fp_swap_halves(src[i + 3]);
        uint32_t input = (l0 >> 13) & 0xF;
        int has_input = (l1 & 3) == 1 || (l2 & 3) == 1 || (l3 & 3) == 1;
        int has_const = (l1 & 3) == 2 || (l2 & 3) == 2 || (l3 & 3) == 2;
        int texcoord_read = has_input && input >= 4 && input <= 11;
        uint32_t k;

        for (k = 0; k < 4; k++)
            dst[i + k] = src[i + k];
        if (texcoord_read) {
            dst[i + 3] = src[i + 3] & ~0x00008000u;
#ifdef PS3_DEBUG
            patched++;
#endif
        }
        i += 4;
        if (l0 & 1)
            break;
        if (has_const && i + 4 <= words) {
            for (k = 0; k < 4; k++)
                dst[i + k] = src[i + k];
            i += 4;
        }
    }
    for (; i < words; i++)
        dst[i] = src[i];
    if (size & 3) {
        const uint8_t *s8 = (const uint8_t *)src;
        uint8_t *d8 = (uint8_t *)dst;
        for (uint32_t b = words * 4; b < size; b++)
            d8[b] = s8[b];
    }
    return patched;
}

static void load_fp(ps3gl_shader_t *s, const void *data, uint32_t size)
{
    (void)size;
    s->fp = (rsxFragmentProgram *)data;

    void *ucode;
    rsxFragmentProgramGetUCode(s->fp, &ucode, &s->fp_ucode_size);

    /* Fragment program ucode must reside in RSX-accessible memory */
    s->fp_ucode = rsxMemalign(64, s->fp_ucode_size);
    if (s->fp_ucode) {
        uint32_t patched = copy_fp_ucode(s->fp_ucode, ucode, s->fp_ucode_size);
        rsxAddressToOffset(s->fp_ucode, &s->fp_offset);
#ifdef PS3_DEBUG
        {
            char msg[128];
            snprintf(msg, sizeof(msg), "ps3gl: fp ucode %u bytes, %u texcoord reads made perspective-correct",
                     (unsigned)s->fp_ucode_size, (unsigned)patched);
            ps3_log(msg);
        }
#else
        (void)patched;
#endif
    }
}

static void load_kart_shaders(void)
{
    static const char *const uniform_names[PS3GL_UNIFORM_SLOTS] = {
        "poly_color", "tint_color", "fade_color", "light_params"
    };
    static const struct { const unsigned char *data; unsigned size; } fps[PS3GL_KART_FP_COUNT] = {
        { kart_fp_default_data,  sizeof(kart_fp_default_data) },
        { kart_fp_software_data, sizeof(kart_fp_software_data) },
        { kart_fp_water_data,    sizeof(kart_fp_water_data) },
        { kart_fp_fog_data,      sizeof(kart_fp_fog_data) },
        { kart_fp_sky_data,      sizeof(kart_fp_sky_data) },
        { kart_fp_software_tint_data, sizeof(kart_fp_software_tint_data) },
    };

    for (int i = 0; i < PS3GL_KART_FP_COUNT; i++) {
        ps3gl_shader_t *s = &ps3gl.kart[i];
        memset(s, 0, sizeof(*s));
        load_vp(s, kart_vp_data, kart_vp_data_size);
        s->mvp_const = rsxVertexProgramGetConst(s->vp, "mvp");
        load_fp(s, fps[i].data, fps[i].size);
    }
    for (int i = 0; i < PS3GL_UNIFORM_SLOTS; i++)
        ps3gl.kart_uniform_const[i] = rsxVertexProgramGetConst(ps3gl.kart[0].vp, uniform_names[i]);
}

/* Constants are looked up on this binary: its constant table differs from kart_vp's. */
static void load_kart_model_shader(void)
{
    static const char *const uniform_names[PS3GL_UNIFORM_SLOTS] = {
        "poly_color", "tint_color", "fade_color", "light_params"
    };
    ps3gl_shader_t *s = &ps3gl.kart_model;

    memset(s, 0, sizeof(*s));
    load_vp(s, kart_vp_model_data, kart_vp_model_data_size);
    s->mvp_const = rsxVertexProgramGetConst(s->vp, "mvp");
    for (int i = 0; i < PS3GL_UNIFORM_SLOTS; i++)
        ps3gl.kart_model_uniform_const[i] = rsxVertexProgramGetConst(s->vp, uniform_names[i]);
    ps3gl.kart_model_params_const = rsxVertexProgramGetConst(s->vp, "model_params");
    ps3gl.kart_model_color_const  = rsxVertexProgramGetConst(s->vp, "model_color");
}

void ps3gl_shaders_init(void)
{
    ps3gl_flush_pending();
    printf("[ps3gl] Loading compiled shaders...\n");

    /* All shader slots share the same vertex program */
    for (int i = 0; i < PS3GL_TENV_COUNT; i++) {
        memset(&ps3gl.shaders[i], 0, sizeof(ps3gl_shader_t));
        load_vp(&ps3gl.shaders[i], shader_vp_data, shader_vp_data_size);
        ps3gl.shaders[i].mvp_const = rsxVertexProgramGetConst(ps3gl.shaders[i].vp, "mvp");
    }

    /* Load per-mode fragment programs */
    load_fp(&ps3gl.shaders[PS3GL_TENV_DISABLED], shader_fp_coloronly_data, shader_fp_coloronly_data_size);
    load_fp(&ps3gl.shaders[PS3GL_TENV_MODULATE], shader_fp_modulate_data, shader_fp_modulate_data_size);
    load_fp(&ps3gl.shaders[PS3GL_TENV_REPLACE],  shader_fp_replace_data,  shader_fp_replace_data_size);
    load_fp(&ps3gl.shaders[PS3GL_TENV_DECAL],    shader_fp_decal_data,    shader_fp_decal_data_size);
    load_fp(&ps3gl.shaders[PS3GL_TENV_ADD],       shader_fp_add_data,      shader_fp_add_data_size);
    load_fp(&ps3gl.shaders[PS3GL_TENV_BLEND],     shader_fp_blend_data,    shader_fp_blend_data_size);
    load_fp(&ps3gl.shaders[PS3GL_TENV_MODULATE2], shader_fp_modulate2_data, shader_fp_modulate2_data_size);

    load_kart_shaders();
    load_kart_model_shader();

    ps3gl.active_shader = -1;
    ps3gl.active_vp = NULL;
    ps3gl.mvp_uploaded_gen = 0;
    ps3gl.current_program = 0;
    ps3gl.uniforms_uploaded_program = PS3GL_NO_PROGRAM;
    printf("[ps3gl] Shaders loaded: %d modes, %d Kart programs\n",
           PS3GL_TENV_COUNT, PS3GL_KART_FP_COUNT);
}

void ps3gl_shaders_shutdown(void)
{
    ps3gl_flush_pending();
    for (int i = 0; i < PS3GL_TENV_COUNT; i++) {
        if (ps3gl.shaders[i].fp_ucode) {
            rsxFree(ps3gl.shaders[i].fp_ucode);
            ps3gl.shaders[i].fp_ucode = NULL;
        }
    }
    for (int i = 0; i < PS3GL_KART_FP_COUNT; i++) {
        if (ps3gl.kart[i].fp_ucode) {
            rsxFree(ps3gl.kart[i].fp_ucode);
            ps3gl.kart[i].fp_ucode = NULL;
        }
    }
}

int ps3gl_shader_key(void)
{
    int tmu0 = ps3gl.tmu[0].enabled && ps3gl.tmu[0].bound && ps3gl.tmu[0].bound->data;
    int tmu1 = ps3gl.tmu[1].enabled && ps3gl.tmu[1].bound && ps3gl.tmu[1].bound->data;

    /* Both TMUs active: use dual-texture modulate (diffuse * lightmap). */
    if (tmu0 && tmu1)
        return PS3GL_TENV_MODULATE2;
    if (tmu0)
        return ps3gl.tmu[0].texenv;
    return PS3GL_TENV_DISABLED;
}

/* Loads the vertex program if needed; a reload invalidates every vertex constant we track. */
static void bind_vp(gcmContextData *ctx, ps3gl_shader_t *s)
{
    if (s->vp != ps3gl.active_vp) {
        rsxLoadVertexProgram(ctx, s->vp, s->vp_ucode);
        ps3gl.active_vp = s->vp;
        ps3gl.mvp_uploaded_gen = 0;
        ps3gl.uniforms_uploaded_program = PS3GL_NO_PROGRAM;
    }
}

static void bind_fp(gcmContextData *ctx, ps3gl_shader_t *s, int key)
{
    if (key != ps3gl.active_shader) {
        if (s->fp_ucode) {
            rsxLoadFragmentProgramLocation(ctx, s->fp, s->fp_offset,
                                           GCM_LOCATION_RSX);
        }
        ps3gl.active_shader = key;
    }
}

/* MVP constant is independent of which FP is bound -- only re-patch it when it changed. */
static void upload_mvp(gcmContextData *ctx, ps3gl_shader_t *s)
{
    uint32_t mvp_gen = ps3gl_get_mvp_generation();
    if (s->mvp_const && mvp_gen != ps3gl.mvp_uploaded_gen) {
        rsxSetVertexProgramParameter(ctx, s->vp, s->mvp_const, ps3gl_get_mvp());
        ps3gl.mvp_uploaded_gen = mvp_gen;
    }
}

/* An empty tint changes nothing, so those draws use the shorter program. */
static int kart_fp(const ps3gl_program_t *p)
{
    return p->fp_index == PS3GL_KART_FP_SOFTWARE && p->uniforms[1][3] > 0.0f
        ? PS3GL_KART_FP_SOFTWARE_TINT : p->fp_index;
}

/* The uniform part of the lighting equation, once for each batch and not for each pixel.
 * kart_common.cgh gives the layout of out[1] and out[3]. */
void ps3gl_kart_constants(const ps3gl_program_t *p, float out[PS3GL_UNIFORM_SLOTS][4])
{
    const float *tint = p->uniforms[1], *light = p->uniforms[3];
    const float strength = tint[3] > 0.0f ? 3.0f * sqrtf(tint[3]) : 0.0f;
    const float range = light[2] - light[1];
    float lightnum = light[0] / 17.0f;

    if (lightnum < 0.0f) lightnum = 0.0f;
    if (lightnum > 15.0f) lightnum = 15.0f;
    memcpy(out[0], p->uniforms[0], sizeof(out[0]));
    out[1][0] = tint[0] * strength;
    out[1][1] = tint[1] * strength;
    out[1][2] = tint[2] * strength;
    out[1][3] = 1.0f - strength;
    memcpy(out[2], p->uniforms[2], sizeof(out[2]));
    out[3][0] = (15.0f - lightnum) * 4.0f;
    /* GLSL divides by zero on an empty range and clamps: a large scale gives the same steps. */
    out[3][1] = range != 0.0f ? 31.0f / range : 1000000.0f;
    out[3][2] = -light[1] / 31.0f * out[3][1];
    out[3][3] = light[3];
}

void ps3gl_apply_shader(void)
{
    gcmContextData *ctx = ps3gl_get_ctx();
    if (!ctx) return;

    if (ps3gl.current_program) {
        ps3gl_program_t *p = &ps3gl.programs[ps3gl.current_program - 1];
        const int fp = kart_fp(p);
        ps3gl_shader_t *s = &ps3gl.kart[fp];

        bind_vp(ctx, s);
        bind_fp(ctx, s, PS3GL_TENV_COUNT + fp);
        upload_mvp(ctx, s);
        if (ps3gl.uniforms_uploaded_program != ps3gl.current_program || p->uniforms_dirty) {
            float consts[PS3GL_UNIFORM_SLOTS][4];
            ps3gl_kart_constants(p, consts);
            for (int i = 0; i < PS3GL_UNIFORM_SLOTS; i++) {
                if (ps3gl.kart_uniform_const[i])
                    rsxSetVertexProgramParameter(ctx, s->vp, ps3gl.kart_uniform_const[i],
                                                 consts[i]);
            }
            p->uniforms_dirty = 0;
            ps3gl.uniforms_uploaded_program = ps3gl.current_program;
        }
        return;
    }

    int key = ps3gl_shader_key();
    if (key < 0 || key >= PS3GL_TENV_COUNT) key = PS3GL_TENV_DISABLED;

    ps3gl_shader_t *s = &ps3gl.shaders[key];
    bind_vp(ctx, s);
    bind_fp(ctx, s, key);
    upload_mvp(ctx, s);

    /* Upload the world-space clip plane only if this shader binary was recompiled to support
     * it (clip_plane_const is NULL on the old pre-clip-plane binary -- software clip in ps3gl_draw.c covers that case). */
    if (s->clip_plane_const) {
        rsxSetVertexProgramParameter(ctx, s->vp, s->clip_plane_const,
                                     ps3gl.clip_plane);
    }
}

/* Same FP key as ps3gl_apply_shader, so bind_fp's cache stays valid. */
void ps3gl_bind_program_fp(void)
{
    if (!ps3gl.current_program) return;
    const ps3gl_program_t *p = &ps3gl.programs[ps3gl.current_program - 1];
    bind_fp(ps3gl_get_ctx(), &ps3gl.kart[kart_fp(p)], PS3GL_TENV_COUNT + kart_fp(p));
}

/* Programs: r_opengl.c shader index -> Kart fragment program.
 * 0 default, 1 floor, 2 wall, 3 sprite, 4 model, 5 water, 6 fog, 7 sky. */

static const int builtin_fp[] = {
    PS3GL_KART_FP_DEFAULT,
    PS3GL_KART_FP_SOFTWARE, PS3GL_KART_FP_SOFTWARE, PS3GL_KART_FP_SOFTWARE, PS3GL_KART_FP_SOFTWARE,
    PS3GL_KART_FP_WATER,
    PS3GL_KART_FP_FOG,
    PS3GL_KART_FP_SKY,
};

GLuint ps3gl_CreateBuiltinProgram(GLint shader_index)
{
    ps3gl_flush_pending();
    if (shader_index < 0 || shader_index >= (GLint)(sizeof(builtin_fp) / sizeof(builtin_fp[0])))
        return 0;
    for (int i = 0; i < PS3GL_MAX_PROGRAMS; i++) {
        ps3gl_program_t *p = &ps3gl.programs[i];
        if (!p->used) {
            memset(p, 0, sizeof(*p));
            p->used = 1;
            p->fp_index = builtin_fp[shader_index];
            p->uniforms_dirty = 1;
            return (GLuint)i + 1;
        }
    }
    return 0;
}

void ps3gl_UseProgram(GLuint program)
{
    if (program > PS3GL_MAX_PROGRAMS || (program && !ps3gl.programs[program - 1].used))
        program = 0;
    if (program == ps3gl.current_program) return;
    ps3gl_flush_pending();
    /* Programs sample differently from texenv (see ps3gl_apply_textures). */
    if (!program != !ps3gl.current_program) {
        for (int i = 0; i < PS3GL_MAX_TMUS; i++)
            ps3gl.tmu[i].dirty = 1;
    }
    ps3gl.current_program = program;
}

GLint ps3gl_GetUniformLocation(GLuint program, const GLchar *name)
{
    static const struct { const char *name; GLint location; } uniforms[] = {
        { "poly_color", 0 }, { "tint_color", 4 }, { "fade_color", 8 },
        { "lighting", 12 }, { "fade_start", 13 }, { "fade_end", 14 }, { "leveltime", 15 },
    };
    (void)program;
    if (!name) return -1;
    for (size_t i = 0; i < sizeof(uniforms) / sizeof(uniforms[0]); i++)
        if (!strcmp(uniforms[i].name, name))
            return uniforms[i].location;
    return -1;
}

static void set_uniform(GLint location, const GLfloat *v, int n)
{
    ps3gl_program_t *p;
    int slot, comp;

    if (location < 0 || !ps3gl.current_program) return;
    slot = location / 4;
    comp = location % 4;
    if (slot >= PS3GL_UNIFORM_SLOTS) return;
    p = &ps3gl.programs[ps3gl.current_program - 1];
    for (int i = 0; i < n && comp + i < 4; i++) {
        if (p->uniforms[slot][comp + i] != v[i]) {
            /* Pending draws keep the old constant: flush before storing the new one. */
            ps3gl_flush_pending();
            p->uniforms[slot][comp + i] = v[i];
            p->uniforms_dirty = 1;
        }
    }
}

void ps3gl_Uniform1f(GLint location, GLfloat v0)
{
    set_uniform(location, &v0, 1);
}

void ps3gl_Uniform4f(GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3)
{
    const GLfloat v[4] = { v0, v1, v2, v3 };
    set_uniform(location, v, 4);
}

#else /* PS3GL_SHADERS_AVAILABLE == 0 */

/* Stub implementations when shaders are not compiled */

void ps3gl_shaders_init(void)
{
    ps3gl_flush_pending();
    ps3gl.active_shader = -1;
}

void ps3gl_shaders_shutdown(void) { ps3gl_flush_pending(); }
void ps3gl_bind_program_fp(void) {}
void ps3gl_kart_constants(const ps3gl_program_t *p, float out[PS3GL_UNIFORM_SLOTS][4]) { (void)p; (void)out; }

int ps3gl_shader_key(void) { return PS3GL_TENV_DISABLED; }

void ps3gl_apply_shader(void)
{
    /* No shaders to apply -- draws will produce no visible output */
}

GLuint ps3gl_CreateBuiltinProgram(GLint shader_index) { ps3gl_flush_pending(); (void)shader_index; return 0; }
void ps3gl_UseProgram(GLuint program) { (void)program; }
GLint ps3gl_GetUniformLocation(GLuint program, const GLchar *name) { (void)program; (void)name; return -1; }
void ps3gl_Uniform1f(GLint location, GLfloat v0) { (void)location; (void)v0; }
void ps3gl_Uniform4f(GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3)
{
    (void)location; (void)v0; (void)v1; (void)v2; (void)v3;
}

#endif /* PS3GL_SHADERS_AVAILABLE */
