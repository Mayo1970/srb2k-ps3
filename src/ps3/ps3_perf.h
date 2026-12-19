#ifndef PS3_PERF_H
#define PS3_PERF_H

#include <stdint.h>

#include "../command.h"

enum {
    PS3_PERF_TIC,      // TryRunTics (game logic)
    PS3_PERF_DRAW,     // D_Display (whole draw + present; includes FLIP)
    PS3_PERF_BSP,      // HWR_RenderBSPNode (OpenGL world walk + polygon build)
    PS3_PERF_BATCH,    // pfnRenderBatches (sort + submit of batched polygons)
    PS3_PERF_SPRITES,  // sprite sort/draw + draw nodes (translucent/FOF)
    PS3_PERF_FLIP,     // waiting for a free framebuffer (GPU or vsync bound)
    PS3_PERF_SOUND,    // S_UpdateSounds
    PS3_PERF_LUA,      // LUA_Step
    PS3_PERF_SLEEP,    // frame cap sleep
    PS3_PERF_PLANES,   // floor/ceiling/FOF plane polygon build (inside BSP)
    PS3_PERF_WALLS,    // seg/wall processing (inside BSP)
    PS3_PERF_ADDSPR,   // HWR_AddSprites projection (inside BSP)
    PS3_PERF_SORTSPR,  // HWR_SortVisSprites
    PS3_PERF_DRAWSPR,  // HWR_DrawSprites
    PS3_PERF_NODES,    // HWR_RenderDrawNodes (FOF/translucent)
    PS3_PERF_TEXGEN,   // wall texture generation on a cache miss
    PS3_PERF_PATCHGEN, // patch conversion on a cache miss
    PS3_PERF_FLATGEN,  // flat conversion on a cache miss
    PS3_PERF_SFXLOAD,  // I_GetSfx lump read + decode
    PS3_PERF_SHADOW,   // HWR_DrawSpriteShadow (inside DRAWSPR)
    PS3_PERF_GLPOLY,   // r_opengl DrawPolygon (whole call, incl. batching)
    PS3_PERF_GLTEX,    // r_opengl SetTexture (whole call)
    PS3_PERF_GLSUBMIT, // ps3gl DrawArrays/DrawElements/DrawFans (state, upload, draw)
    PS3_PERF_SPR_PATCH,  // W_CachePatchNum in sprite drawers
    PS3_PERF_SPR_MAPPED, // HWR_GetMappedPatch in sprite drawers
    PS3_PERF_SPR_SPLIT,  // HWR_SplitSprite (whole call)
    PS3_PERF_SPR_LIGHT,  // HWR_Lighting in sprite drawers
    PS3_PERF_SPR_PRECIP, // HWR_DrawPrecipitationSprite (whole call)
    PS3_PERF_SPR_MD2,    // HWR_DrawMD2 (whole call)
    PS3_PERF_SPR_PLAIN,  // HWR_DrawSprite (whole call; includes SPLIT when split)
    PS3_PERF_SEG,      // HWR_ProcessSeg wall polygon build (inside WALLS)
    PS3_PERF_CLIP,     // angle clipper calls in HWR_AddLine (inside WALLS)
    PS3_PERF_BBOX,     // HWR_CheckBBox calls in HWR_RenderBSPNode (inside BSP)
    PS3_PERF_SUBSECTOR, // HWR_Subsector call (inside BSP)
    PS3_PERF_SUBSETUP,  // HWR_Subsector setup before floor planes (inside SUBSECTOR)
    PS3_PERF_FOFLOOP,   // FOF plane walk in HWR_Subsector (inside SUBSECTOR)
    PS3_PERF_POLYOBJ,   // polyobject segs/planes in HWR_Subsector (inside SUBSECTOR)
    PS3_PERF_BATCHSORT, // qsort of the batched polygons (inside BATCH)
    PS3_PERF_SPUWAIT,   // PPE wait for the SPU batch job (inside BATCH)
    PS3_PERF_HUD,       // ST_Drawer + HU_Drawer in a level
    PS3_PERF_COUNT
};

enum {
    PS3_PERF_CNT_DRAWS,    // GL draw calls
    PS3_PERF_CNT_TEXGEN,
    PS3_PERF_CNT_PATCHGEN,
    PS3_PERF_CNT_FLATGEN,
    PS3_PERF_CNT_SFXLOAD,
    PS3_PERF_CNT_SEGS,     // HWR_ProcessSeg calls
    PS3_PERF_CNT_BBOX,     // HWR_CheckBBox calls
    PS3_PERF_CNT_SUBSECTORS, // HWR_Subsector calls
    PS3_PERF_CNT_SPU_JOBS,
    PS3_PERF_CNT_SPU_FALLBACKS,
    PS3_PERF_CNT_DROPS,      // translucent weather drops drawn
    PS3_PERF_CNT_NODES,      // translucent floors and walls
    PS3_PERF_CNT_NODEPLANES, // the floors among them
    PS3_PERF_CNT_NODEKIND,   // neighbours in draw order that differ in kind or blend
    PS3_PERF_CNT_NODETEX,    // ... else in texture
    PS3_PERF_CNT_NODELIGHT,  // ... else in light, colormap or alpha
    PS3_PERF_CNT_SEGKEPT,    // segs drawn as kept
    PS3_PERF_CNT_SEGMADE,    // segs built and kept
    PS3_PERF_CNT_PLANEKEPT,
    PS3_PERF_CNT_PLANEMADE,
    PS3_PERF_CNT_KEPTKB,     // memory of the kept walls and floors
    PS3_PERF_CNT_KEPTSTALE,  // found wrong by ps3_keep Check
    PS3_PERF_CNT_COUNT
};

extern consvar_t cv_ps3perf;
extern consvar_t cv_ps3perffine;
extern consvar_t cv_ps3atlas;     // i_video.c
extern consvar_t cv_ps3sprbatch;  // i_video.c
extern consvar_t cv_ps3keep;      // i_video.c
extern consvar_t cv_ps3zcull;     // i_video.c
extern int ps3_perf_on;                 // mirrors cv_ps3perf.value; tested inline
extern int ps3_perf_fine;               // per-object buckets on this frame (ps3_perffine)
void PS3_Perf_BeginImpl(int bucket);
void PS3_Perf_EndImpl(int bucket);

// Buckets timed once per polygon, seg or sprite; Auto mode turns them off every other period.
#define PS3_PERF_IS_FINE(b) ((b) == PS3_PERF_PLANES || (b) == PS3_PERF_WALLS || (b) == PS3_PERF_ADDSPR \
    || (b) == PS3_PERF_SHADOW || ((b) >= PS3_PERF_GLPOLY && (b) <= PS3_PERF_POLYOBJ))

static inline void PS3_Perf_Begin(int bucket)
{
    if (ps3_perf_on && (!PS3_PERF_IS_FINE(bucket) || ps3_perf_fine))
        PS3_Perf_BeginImpl(bucket);
}

static inline void PS3_Perf_End(int bucket)
{
    if (ps3_perf_on && (!PS3_PERF_IS_FINE(bucket) || ps3_perf_fine))
        PS3_Perf_EndImpl(bucket);
}
void PS3_Perf_Count(int counter, unsigned n);  // adds to the current frame
// RSX time of one finished frame, and the pixels it drew as a multiple of the screen.
void PS3_Perf_Gpu(unsigned long long ns, double screens);
// Names slow loads during a race: start returns 0 (end does nothing) when the probe is off.
unsigned long long PS3_Perf_LoadStart(void);
void PS3_Perf_LoadEnd(unsigned long long start, const char *kind, const char *name);
void PS3_Perf_FrameEnd(void);           // once per main-loop iteration

// Video memory in bytes; the fixed blocks (frame buffers, vertex ring, atlas) are only taken off free.
typedef struct
{
    uint32_t textures, models, free;
    uint32_t fails, fail_bytes; // failed allocations since boot, size of the last one
} ps3gl_vram_stats_t;
void ps3gl_VramStats(ps3gl_vram_stats_t *out);

#endif
