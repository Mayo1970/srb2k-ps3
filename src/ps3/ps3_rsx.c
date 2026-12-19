#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <unistd.h>

#include <ppu-types.h>
#include <rsx/rsx.h>
#include <rsx/gcm_sys.h>
#include <sysutil/video.h>

#include "ps3_rsx.h"
#include "ps3_platform.h"
#include "ps3_perf.h"
#include "gl/ps3gl.h"

static gcmContextData *ps3_gcm_context;
static gcmContextData *ps3_gcm_context_backup = (gcmContextData *)0xDEAD;
static uint32_t ps3_display_width = 1280;
static uint32_t ps3_display_height = 720;
static uint32_t ps3_color_pitch;
static uint32_t ps3_color_offset[RSX_FB_COUNT];
static uint32_t *ps3_color_buffer[RSX_FB_COUNT];
static uint32_t ps3_depth_offset;
static uint32_t *ps3_depth_buffer;
static uint32_t ps3_current_fb;
static int ps3_current_rt = -1;
static int ps3_rsx_ready;

const void *ps3_rsx_io_base;
size_t ps3_rsx_io_size;

static volatile uint32_t ps3_flip_queued;
static volatile uint32_t ps3_flip_completed;

static void ps3_flip_handler(const uint32_t head)
{
	(void)head;
	ps3_flip_completed++;
}

#define RSX_TILE_ALIGN 0x10000u
#define RSX_ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))
static int ps3_tiles_bound, ps3_zcull_bound;

// Tiled surfaces need fewer memory page changes; Z-cull rejects hidden pixels in blocks.
// Tile i covers colour buffer i, the next tile covers depth. Without them all still draws, slower.
static void PS3_RSX_BindTiles(uint32_t size)
{
	char message[96];
	s32 ret = -1;
	int i;

	if (gcmGetTiledPitchSize(ps3_color_pitch) == ps3_color_pitch)
		for (i = 0; i <= RSX_FB_COUNT; i++)
		{
			const int depth = i == RSX_FB_COUNT;
			ret = gcmSetTileInfo(i, GCM_LOCATION_RSX, depth ? ps3_depth_offset : ps3_color_offset[i],
				size, ps3_color_pitch, depth ? GCM_COMPMODE_Z32_SEPSTENCIL : GCM_COMPMODE_DISABLED, 0, depth ? 2 : 0);
			if (ret == 0)
				ret = gcmBindTile(i);
			if (ret != 0)
				break;
			ps3_tiles_bound++;
		}
	if (ps3_tiles_bound == RSX_FB_COUNT + 1)
	{
		ret = gcmBindZcull(0, ps3_depth_offset, RSX_ALIGN(ps3_display_width, 64), RSX_ALIGN(ps3_display_height, 64), 0,
			GCM_ZCULL_Z24S8, GCM_SURFACE_CENTER_1, GCM_ZCULL_LESS, GCM_ZCULL_LONES,
			GCM_SCULL_SFUNC_LESS, 0x80, 0xff);
		ps3_zcull_bound = ret == 0;
	}
	snprintf(message, sizeof(message), "PS3_RSX: %d tiles, zcull %d, result 0x%x",
		ps3_tiles_bound, ps3_zcull_bound, (unsigned)ret);
	ps3_log(message);
}

static void PS3_RSX_UnbindTiles(void)
{
	if (ps3_zcull_bound)
		gcmUnbindZcull(0);
	ps3_zcull_bound = 0;
	while (ps3_tiles_bound > 0)
		gcmUnbindTile(--ps3_tiles_bound);
}

static int PS3_RSX_AllocFramebuffers(void)
{
	int i;
	uint32_t color_size, depth_size;
	#ifdef PS3_DEBUG
	char message[96];
	#endif

	ps3_color_pitch = ps3_display_width * 4;
	// A tile region covers whole 64 KB blocks, and a Z-cull region whole 64-line rows.
	color_size = RSX_ALIGN(ps3_color_pitch * RSX_ALIGN(ps3_display_height, 64), RSX_TILE_ALIGN);
	depth_size = color_size;

	for (i = 0; i < RSX_FB_COUNT; i++)
	{
#ifdef PS3_DEBUG
		snprintf(message, sizeof(message), "PS3_RSX allocation: framebuffer %d color bytes=%u", i, color_size);
		ps3_log(message);
#endif
		ps3_color_buffer[i] = (uint32_t *)rsxMemalign(RSX_TILE_ALIGN, color_size);
		if (!ps3_color_buffer[i] || rsxAddressToOffset(ps3_color_buffer[i], &ps3_color_offset[i]) != 0)
		{
			ps3_log("PS3_RSX_Init: framebuffer allocation failed");
			return 0;
		}
		gcmSetDisplayBuffer(i, ps3_color_offset[i], ps3_color_pitch,
			ps3_display_width, ps3_display_height);
	}

#ifdef PS3_DEBUG
	snprintf(message, sizeof(message), "PS3_RSX allocation: depth buffer bytes=%u", depth_size);
	ps3_log(message);
#endif
	ps3_depth_buffer = (uint32_t *)rsxMemalign(RSX_TILE_ALIGN, depth_size);
	if (!ps3_depth_buffer || rsxAddressToOffset(ps3_depth_buffer, &ps3_depth_offset) != 0)
	{
		ps3_log("PS3_RSX_Init: depth buffer allocation failed");
		return 0;
	}
	ps3gl_vram_fixed(RSX_FB_COUNT * color_size + depth_size);
	PS3_RSX_BindTiles(color_size);
	return 1;
}

static void PS3_RSX_SetRenderTarget(uint32_t index)
{
	gcmSurface surface;
	int i;

	if ((int)index == ps3_current_rt)
		return;
	ps3_current_rt = (int)index;
	memset(&surface, 0, sizeof(surface));
	surface.colorFormat = GCM_SURFACE_A8R8G8B8;
	surface.colorTarget = GCM_SURFACE_TARGET_0;
	surface.colorLocation[0] = GCM_LOCATION_RSX;
	surface.colorOffset[0] = ps3_color_offset[index];
	surface.colorPitch[0] = ps3_color_pitch;
	for (i = 1; i < 4; i++)
	{
		surface.colorLocation[i] = GCM_LOCATION_RSX;
		surface.colorOffset[i] = ps3_color_offset[index];
		surface.colorPitch[i] = 64;
	}
	surface.depthFormat = GCM_SURFACE_ZETA_Z24S8;
	surface.depthLocation = GCM_LOCATION_RSX;
	surface.depthOffset = ps3_depth_offset;
	surface.depthPitch = ps3_display_width * 4;
	surface.type = GCM_SURFACE_TYPE_LINEAR;
	surface.antiAlias = GCM_SURFACE_CENTER_1;
	surface.width = ps3_display_width;
	surface.height = ps3_display_height;
	rsxSetSurface(ps3_gcm_context, &surface);
	ps3gl_SetColorTarget(ps3_color_offset[index], ps3_color_pitch,
		ps3_display_width, ps3_display_height);
}

#define RSX_CB_SIZE   (1 * 1024 * 1024)
#define RSX_HOST_SIZE (8 * 1024 * 1024)

void PS3_RSX_Init(void)
{
	void *host_addr;
	s32 result;
	s32 resolution = VIDEO_RESOLUTION_720;
	u8 aspect = VIDEO_ASPECT_16_9;
	videoResolution mode;
	videoConfiguration config;

	ps3_log("PS3_RSX_Init: entered");
	ps3_log("PS3_RSX allocation: 8 MB RSX IO buffer");
	host_addr = memalign(1024 * 1024, RSX_HOST_SIZE);
	if (!host_addr)
	{
		ps3_log("PS3_RSX_Init: IO buffer allocation failed");
		return;
	}
	ps3_rsx_io_base = host_addr;
	ps3_rsx_io_size = RSX_HOST_SIZE;
	result = rsxInit(&ps3_gcm_context, RSX_CB_SIZE, RSX_HOST_SIZE, host_addr);
	if (result != 0 || !ps3_gcm_context)
	{
		rsxSetDefaultCommandBuffer(&ps3_gcm_context);
		if (!ps3_gcm_context)
		{
			result = gcmInitBody(&ps3_gcm_context, RSX_CB_SIZE, RSX_HOST_SIZE, host_addr);
			if (result != 0 || !ps3_gcm_context)
			{
				ps3_log("PS3_RSX_Init: GCM initialization failed");
				return;
			}
			rsxHeapInit();
		}
	}

	if (!videoGetResolutionAvailability(VIDEO_PRIMARY, VIDEO_RESOLUTION_720,
		VIDEO_ASPECT_16_9, 0))
	{
		videoState state;
		if (videoGetState(VIDEO_PRIMARY, 0, &state) == 0)
		{
			resolution = state.displayMode.resolution;
			aspect = state.displayMode.aspect;
		}
		ps3_log("PS3_RSX_Init: using TV default resolution");
	}
	videoGetResolution(resolution, &mode);
	ps3_display_width = mode.width;
	ps3_display_height = mode.height;
	memset(&config, 0, sizeof(config));
	config.resolution = resolution;
	config.format = VIDEO_BUFFER_FORMAT_XRGB;
	config.pitch = ps3_display_width * 4;
	config.aspect = aspect;
	videoConfigure(VIDEO_PRIMARY, &config, NULL, 0);
	gcmSetFlipMode(GCM_FLIP_VSYNC);

	if (!PS3_RSX_AllocFramebuffers())
		return;
	ps3_current_fb = 0;
	ps3_flip_queued = 0;
	ps3_flip_completed = 0;
	gcmSetFlipHandler(ps3_flip_handler);
	PS3_RSX_SetRenderTarget(ps3_current_fb);
	ps3_log("PS3_RSX allocation: ps3gl state, shader data, and 2 MB vertex ring");
	ps3gl_init(ps3_gcm_context, ps3_display_width, ps3_display_height);
	if (!ps3gl_ptr || (uintptr_t)ps3gl_ptr <= 0x1000)
	{
		ps3_log("PS3_RSX_Init: ps3gl initialization failed");
		return;
	}
	ps3_gcm_context_backup = ps3_gcm_context;
	ps3_rsx_ready = 1;
}

static void PS3_RSX_WaitFlips(int require_all)
{
	int waited = 0;
	int warned = 0;

	PS3_Perf_Begin(PS3_PERF_FLIP);
	while ((int)(ps3_flip_queued - ps3_flip_completed) > (require_all ? 0 : RSX_FB_COUNT - 2))
	{
		usleep(100);
		if (++waited > 20000)
		{
			if (!warned)
			{
				ps3_log("PS3_RSX: flip fence delayed; waiting before reusing VRAM");
				warned = 1;
			}
			waited = 0;
		}
	}
	PS3_Perf_End(PS3_PERF_FLIP);
}

void PS3_RSX_WaitIdle(void)
{
	if (ps3_rsx_ready)
		PS3_RSX_WaitFlips(1);
}

// Two reports per framebuffer; each report also stores the RSX time.
// Do not use rsxSetTimeStamp: it misplaces its argument, and the RSX hangs.
#define RSX_STAMP_FIRST 64
static int ps3_stamped[RSX_FB_COUNT];

static void PS3_RSX_StampBegin(void)
{
	const u32 index = RSX_STAMP_FIRST + 2 * ps3_current_fb;

	// The flip wait has passed, so the last frame in this buffer is finished.
	if (ps3_stamped[ps3_current_fb])
	{
		const u64 start = gcmGetTimeStamp(index), end = gcmGetTimeStamp(index + 1);
		if (end > start)
			PS3_Perf_Gpu(end - start, (double)gcmGetReport(GCM_ZPASS_PIXEL_CNT, index + 1)
				/ (double)(ps3_display_width * ps3_display_height));
	}
	ps3_stamped[ps3_current_fb] = ps3_perf_on;
	if (ps3_perf_on)
	{
		rsxSetReport(ps3_gcm_context, GCM_ZPASS_PIXEL_CNT, index);
		rsxSetClearReport(ps3_gcm_context, GCM_ZPASS_PIXEL_CNT);
		// ZPASS_PIXEL_COUNT_ENABLE: librsx has no call for it.
		if (ps3_gcm_context->current + 2 <= ps3_gcm_context->end)
		{
			ps3_gcm_context->current[0] = (1 << 18) | 0x17cc;
			ps3_gcm_context->current[1] = 1;
			ps3_gcm_context->current += 2;
		}
	}
}

void PS3_RSX_BeginFrame(void)
{
	if (!ps3_rsx_ready)
		return;
	if ((uintptr_t)ps3_gcm_context <= 0x1000 && (uintptr_t)ps3_gcm_context_backup > 0x1000)
		ps3_gcm_context = ps3_gcm_context_backup;
	PS3_RSX_WaitFlips(0);
	PS3_RSX_StampBegin();
	PS3_RSX_SetRenderTarget(ps3_current_fb);
	if (ps3_zcull_bound)
	{
		rsxSetZCullControl(ps3_gcm_context, GCM_ZCULL_LESS, GCM_ZCULL_LONES);
		rsxSetZCullEnable(ps3_gcm_context, cv_ps3zcull.value != 0, 0);
	}
	ps3gl_begin_frame();
}

void PS3_RSX_EndFrame(void)
{
	if (!ps3_rsx_ready)
		return;
	if ((uintptr_t)ps3_gcm_context <= 0x1000 && (uintptr_t)ps3_gcm_context_backup > 0x1000)
		ps3_gcm_context = ps3_gcm_context_backup;
	ps3gl_end_frame();
	if (ps3_stamped[ps3_current_fb])
		rsxSetReport(ps3_gcm_context, GCM_ZPASS_PIXEL_CNT, RSX_STAMP_FIRST + 2 * ps3_current_fb + 1);
	gcmSetWaitFlip(ps3_gcm_context);
	gcmSetFlip(ps3_gcm_context, ps3_current_fb);
	rsxFlushBuffer(ps3_gcm_context);
	ps3_flip_queued++;
	ps3gl_SetFrontTarget(ps3_color_offset[ps3_current_fb]);
	ps3_current_fb = (ps3_current_fb + 1) % RSX_FB_COUNT;
}

void PS3_RSX_Shutdown(void)
{
	int i;
	if (ps3_rsx_ready)
	{
		PS3_RSX_WaitIdle();
		ps3_current_rt = -1;
		ps3gl_shutdown();
	}
	if (ps3_gcm_context)
		rsxFinish(ps3_gcm_context, 1);
	PS3_RSX_UnbindTiles();
	for (i = 0; i < RSX_FB_COUNT; i++)
	{
		if (ps3_color_buffer[i])
			rsxFree(ps3_color_buffer[i]);
		ps3_color_buffer[i] = NULL;
	}
	if (ps3_depth_buffer)
		rsxFree(ps3_depth_buffer);
	ps3_depth_buffer = NULL;
	free((void *)ps3_rsx_io_base);
	ps3_rsx_io_base = NULL;
	ps3_rsx_io_size = 0;
	ps3_gcm_context = NULL;
	ps3_gcm_context_backup = NULL;
	ps3_rsx_ready = 0;
}

uint32_t PS3_RSX_GetDisplayWidth(void) { return ps3_display_width; }
uint32_t PS3_RSX_GetDisplayHeight(void) { return ps3_display_height; }
uint32_t PS3_RSX_GetCurrentFramebuffer(void) { return ps3_current_fb; }
uint32_t PS3_RSX_GetRefreshRate(void) { return ps3_display_height == 576 ? 50 : 60; }
gcmContextData *PS3_RSX_GetContext(void) { return ps3_rsx_ready ? ps3_gcm_context : NULL; }
