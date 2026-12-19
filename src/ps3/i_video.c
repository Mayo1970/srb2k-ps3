#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rsx/gcm_sys.h>
#include <sysutil/sysutil.h>

#include "../doomdef.h"
#include "../doomstat.h"
#include "../d_clisrv.h"
#include "../i_system.h"
#include "../i_video.h"
#include "../screen.h"
#include "../v_video.h"
#ifdef HAVE_DISCORDRPC
#include "../discord.h"
#endif
#include "ps3_rsx.h"
#include "ps3_platform.h"
#include "ps3_mem.h"
#include "gl/ps3gl.h"
#ifdef HWRENDER
#include "../d_main.h"
#ifdef PS3_DEBUG
#include "../g_state.h"
#include "../console.h"
#endif
#include "../hardware/hw_drv.h"
#include "../hardware/hw_main.h"
#include "ps3_ogl.h"
#include "ps3_spubatch.h"
#endif

static void Impl_SetVsync(void);

rendermode_t rendermode = render_soft;
boolean highcolor = false;
boolean allow_fullscreen = false;
consvar_t cv_vidwait = {"vid_wait", "On", CV_SAVE|CV_CALL|CV_NOINIT, CV_OnOff, Impl_SetVsync, 0, NULL, NULL, 0, 0, NULL};

static void PS3_AtlasChanged(void);
// Switches for A/B runs on hardware: 2D texture atlas, batched opaque sprites.
consvar_t cv_ps3atlas = {"ps3_atlas", "On", CV_CALL, CV_OnOff, PS3_AtlasChanged, 0, NULL, NULL, 0, 0, NULL};
// Kept walls and floors (hw_main.c). Check builds each one again and logs those that went stale.
static CV_PossibleValue_t keep_cons_t[] = {{0, "Off"}, {1, "On"}, {2, "Check"}, {0, NULL}};
consvar_t cv_ps3keep = {"ps3_keep", "On", 0, keep_cons_t, NULL, 0, NULL, NULL, 0, 0, NULL};
consvar_t cv_ps3zcull = {"ps3_zcull", "On", 0, CV_OnOff, NULL, 0, NULL, NULL, 0, 0, NULL};
consvar_t cv_ps3sprbatch = {"ps3_sprbatch", "On", 0, CV_OnOff, NULL, 0, NULL, NULL, 0, 0, NULL};

static void PS3_AtlasChanged(void)
{
	ps3gl_atlas_on = cv_ps3atlas.value;
}

extern UINT8 graphics_started;
extern UINT8 *screens[5];
extern consvar_t cv_showping;
extern UINT8 *ps3gl_TexturePixels(GLuint name, UINT32 *pitch);

static const INT32 video_modes[][2] = {
	{320, 200},
	{640, 400},
	{848, 480},
	{960, 600},
	{1280, 720}
};
static UINT32 palette[256];
static GLuint screen_textures[RSX_FB_COUNT];
static boolean textures_need_setup = true;
static boolean gl_frame_open = false;
static size_t vid_buffer_bytes = 0;

static void Impl_SetVsync(void)
{
	gcmSetFlipMode(GCM_FLIP_VSYNC);
}

static void PS3_CreateScreenTextures(void)
{
	INT32 i;
	#ifdef PS3_DEBUG
	char message[112];
	#endif
	if (screen_textures[0])
		ps3gl_DeleteTextures(RSX_FB_COUNT, screen_textures);
	ps3gl_GenTextures(RSX_FB_COUNT, screen_textures);
	for (i = 0; i < RSX_FB_COUNT; i++)
	{
#ifdef PS3_DEBUG
		snprintf(message, sizeof(message), "PS3 video allocation: screen texture %d bytes=%lu",
			i, (unsigned long)vid.width * (unsigned long)vid.height * 4UL);
		ps3_log(message);
#endif
		ps3gl_BindTexture(GL_TEXTURE_2D, screen_textures[i]);
		ps3gl_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		ps3gl_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		ps3gl_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		ps3gl_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		ps3gl_TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, vid.width, vid.height,
			0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	}
	textures_need_setup = false;
}

typedef UINT64 __attribute__((__may_alias__)) ps3_screen_word_t;

// Reads 8 indices per load and does the 8 palette loads before any store, so the PPE
// overlaps them. Volatile keeps the VRAM stores 32-bit and in address order (rule 20).
static void PS3_ExpandScreen(UINT8 *pixels, UINT32 pitch, const UINT8 *source)
{
	const UINT32 *pal = palette;
	UINT32 width = (UINT32)vid.width;
	UINT32 height = (UINT32)vid.height;
	UINT32 rowbytes = (UINT32)vid.rowbytes;
	UINT32 x, y;
	boolean wide = !(width & 7) && !(rowbytes & 7) && !(pitch & 7)
		&& !((uintptr_t)source & 7) && !((uintptr_t)pixels & 7);

	for (y = 0; y < height; y++)
	{
		const UINT8 *src = source + y * rowbytes;
		if (wide)
		{
			const ps3_screen_word_t *in = (const ps3_screen_word_t *)src;
			volatile UINT32 *out = (volatile UINT32 *)(pixels + y * pitch);
			for (x = 0; x < width / 8; x++)
			{
				UINT64 v = in[x];
				UINT32 p0 = pal[v >> 56], p1 = pal[(v >> 48) & 0xff];
				UINT32 p2 = pal[(v >> 40) & 0xff], p3 = pal[(v >> 32) & 0xff];
				UINT32 p4 = pal[(v >> 24) & 0xff], p5 = pal[(v >> 16) & 0xff];
				UINT32 p6 = pal[(v >> 8) & 0xff], p7 = pal[v & 0xff];
				out[0] = p0;
				out[1] = p1;
				out[2] = p2;
				out[3] = p3;
				out[4] = p4;
				out[5] = p5;
				out[6] = p6;
				out[7] = p7;
				out += 8;
			}
		}
		else
		{
			UINT32 *dst = (UINT32 *)(pixels + y * pitch);
			for (x = 0; x < width; x++)
				dst[x] = pal[src[x]];
		}
	}
}

static void PS3_DrawScreen(void)
{
	UINT32 display_width = PS3_RSX_GetDisplayWidth();
	UINT32 display_height = PS3_RSX_GetDisplayHeight();
	UINT32 fb = PS3_RSX_GetCurrentFramebuffer();
	UINT32 pitch = 0;
	UINT32 x, y, out_width, out_height;
	UINT8 *source = screens[0];
	UINT8 *pixels;
	gcmContextData *ctx;

	if (!source || fb >= RSX_FB_COUNT)
		return;
	pixels = ps3gl_TexturePixels(screen_textures[fb], &pitch);
	if (!pixels || pitch < (UINT32)vid.width * 4)
		return;

	PS3_ExpandScreen(pixels, pitch, source);
	ctx = PS3_RSX_GetContext();
	if (!ctx)
		return;
	rsxInvalidateTextureCache(ctx, GCM_INVALIDATE_TEXTURE);

	if (display_width * (UINT32)vid.height > display_height * (UINT32)vid.width)
	{
		out_height = display_height;
		out_width = display_height * (UINT32)vid.width / (UINT32)vid.height;
	}
	else
	{
		out_width = display_width;
		out_height = display_width * (UINT32)vid.height / (UINT32)vid.width;
	}
	x = (display_width - out_width) / 2;
	y = (display_height - out_height) / 2;

	ps3gl_Viewport(0, 0, display_width, display_height);
	ps3gl_ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	ps3gl_Clear(GL_COLOR_BUFFER_BIT);
	ps3gl_Disable(GL_DEPTH_TEST);
	ps3gl_Disable(GL_BLEND);
	ps3gl_Enable(GL_TEXTURE_2D);
	ps3gl_BindTexture(GL_TEXTURE_2D, screen_textures[fb]);
	ps3gl_TexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	ps3gl_MatrixMode(GL_PROJECTION);
	ps3gl_LoadIdentity();
	ps3gl_Ortho(0, display_width, display_height, 0, -1, 1);
	ps3gl_MatrixMode(GL_MODELVIEW);
	ps3gl_LoadIdentity();
	ps3gl_Color4f(1.0f, 1.0f, 1.0f, 1.0f);
	ps3gl_Begin(GL_QUADS);
	ps3gl_TexCoord2f(0.0f, 0.0f); ps3gl_Vertex2f((GLfloat)x, (GLfloat)y);
	ps3gl_TexCoord2f(1.0f, 0.0f); ps3gl_Vertex2f((GLfloat)(x + out_width), (GLfloat)y);
	ps3gl_TexCoord2f(1.0f, 1.0f); ps3gl_Vertex2f((GLfloat)(x + out_width), (GLfloat)(y + out_height));
	ps3gl_TexCoord2f(0.0f, 1.0f); ps3gl_Vertex2f((GLfloat)x, (GLfloat)(y + out_height));
	ps3gl_End();
}

// The OpenGL renderer draws between presents, so a frame is always open once its mode is set.
static void PS3_GL_OpenFrame(void)
{
	if (!gl_frame_open && PS3_RSX_GetContext())
	{
		PS3_RSX_BeginFrame();
		gl_frame_open = true;
	}
}

static void PS3_Present(void)
{
	if (rendermode == render_none)
		return;
	SCR_CalculateFPS();
	if (cv_ticrate.value)
		SCR_DisplayTicRate();
	if (cv_showping.value && netgame && consoleplayer != serverplayer)
		SCR_DisplayLocalPing();
#ifdef HAVE_DISCORDRPC
	if (discordRequestList != NULL)
		ST_AskToJoinEnvelope();
#endif
#ifdef HWRENDER
	if (rendermode == render_opengl)
	{
		if (!gl_frame_open)
			return;
		PS3_RSX_EndFrame();
		gl_frame_open = false;
		PS3_GL_OpenFrame();
		return;
	}
#endif
	if (rendermode != render_soft || !screens[0])
		return;
	if (textures_need_setup)
		PS3_RSX_WaitIdle();
	PS3_RSX_BeginFrame();
	if (!PS3_RSX_GetContext())
		return;
	if (textures_need_setup)
		PS3_CreateScreenTextures();
	PS3_DrawScreen();
	PS3_RSX_EndFrame();
}

#ifdef HWRENDER
// <srb2home>/renderer.txt says "software" or "opengl" as on PC; without it the PS3 uses OpenGL.
static rendermode_t PS3_ChooseRenderer(void)
{
	char line[16];
	rendermode_t mode = render_opengl;
	FILE *file = fopen(va(pandf, srb2home, "renderer.txt"), "r");

	if (file)
	{
		if (fgets(line, sizeof line, file) && !strncasecmp(line, "software", 8))
			mode = render_soft;
		fclose(file);
	}
	return mode;
}

static void PS3_BindHardwareDriver(void)
{
	HWD.pfnInit             = PS3_GL_Symbol("Init");
	HWD.pfnFinishUpdate     = NULL;
	HWD.pfnDraw2DLine       = PS3_GL_Symbol("Draw2DLine");
	HWD.pfnDrawPolygon      = PS3_GL_Symbol("DrawPolygon");
	HWD.pfnSetBlend         = PS3_GL_Symbol("SetBlend");
	HWD.pfnClearBuffer      = PS3_GL_Symbol("ClearBuffer");
	HWD.pfnSetTexture       = PS3_GL_Symbol("SetTexture");
	HWD.pfnReadRect         = PS3_GL_Symbol("ReadRect");
	HWD.pfnGClipRect        = PS3_GL_Symbol("GClipRect");
	HWD.pfnClearMipMapCache = PS3_GL_Symbol("ClearMipMapCache");
	HWD.pfnSetSpecialState  = PS3_GL_Symbol("SetSpecialState");
	HWD.pfnSetPalette       = PS3_GL_Symbol("SetPalette");
	HWD.pfnGetTextureUsed   = PS3_GL_Symbol("GetTextureUsed");
	HWD.pfnDrawModel        = PS3_GL_Symbol("DrawModel");
	HWD.pfnCreateModelVBOs  = PS3_GL_Symbol("CreateModelVBOs");
	HWD.pfnSetTransform     = PS3_GL_Symbol("SetTransform");
	HWD.pfnPostImgRedraw    = PS3_GL_Symbol("PostImgRedraw");
	HWD.pfnFlushScreenTextures = PS3_GL_Symbol("FlushScreenTextures");
	HWD.pfnStartScreenWipe  = PS3_GL_Symbol("StartScreenWipe");
	HWD.pfnEndScreenWipe    = PS3_GL_Symbol("EndScreenWipe");
	HWD.pfnDoScreenWipe     = PS3_GL_Symbol("DoScreenWipe");
	HWD.pfnDrawIntermissionBG = PS3_GL_Symbol("DrawIntermissionBG");
	HWD.pfnMakeScreenTexture = PS3_GL_Symbol("MakeScreenTexture");
	HWD.pfnMakeScreenFinalTexture = PS3_GL_Symbol("MakeScreenFinalTexture");
	HWD.pfnDrawScreenFinalTexture = PS3_GL_Symbol("DrawScreenFinalTexture");
	HWD.pfnRenderSkyDome    = PS3_GL_Symbol("RenderSkyDome");
	HWD.pfnLoadShaders      = PS3_GL_Symbol("LoadShaders");
	HWD.pfnKillShaders      = PS3_GL_Symbol("KillShaders");
	HWD.pfnSetShader        = PS3_GL_Symbol("SetShader");
	HWD.pfnUnSetShader      = PS3_GL_Symbol("UnSetShader");
	HWD.pfnLoadCustomShader = PS3_GL_Symbol("LoadCustomShader");
	HWD.pfnInitCustomShaders = PS3_GL_Symbol("InitCustomShaders");
	HWD.pfnStartBatching    = PS3_GL_Symbol("StartBatching");
	HWD.pfnRenderBatches    = PS3_GL_Symbol("RenderBatches");
}
#endif

void I_StartupGraphics(void)
{
	if (dedicated)
	{
		rendermode = render_none;
		return;
	}
	if (graphics_started)
		return;
	if (!PS3_RSX_GetContext())
		I_Error("RSX was not initialized before video startup\n");
	CV_RegisterVar(&cv_vidwait);
#ifdef HWRENDER
	rendermode = PS3_ChooseRenderer();
	if (rendermode == render_opengl)
	{
		PS3_BindHardwareDriver();
		if (!HWD.pfnInit())
			rendermode = render_soft;
	}
	CONS_Printf("Using the %s renderer.\n", rendermode == render_opengl ? "OpenGL" : "software");
#endif
	VID_PrepareModeList();
	VID_SetMode(rendermode == render_opengl ? 0 : VID_GetModeForSize(640, 400));
	graphics_started = true;
}

static void PS3_FreeScreenBuffer(void)
{
	free(vid.buffer);
	vid.buffer = NULL;
	ps3_mem_charge_external(-(int64_t)vid_buffer_bytes);
	vid_buffer_bytes = 0;
}

void I_ShutdownGraphics(void)
{
	PS3_FreeScreenBuffer();
	graphics_started = false;
	gl_frame_open = false;
	#ifdef HWRENDER
	PS3_SPUBatch_Shutdown();
	#endif
	PS3_RSX_Shutdown();
}

void I_SetPalette(RGBA_t *colors)
{
	INT32 i;
	for (i = 0; i < 256; i++)
		palette[i] = 0xFF000000U | ((UINT32)colors[i].s.red << 16)
			| ((UINT32)colors[i].s.green << 8) | colors[i].s.blue;
}

void I_FinishUpdate(void)
{
#ifdef _PS3
#ifdef PS3_DEBUG
	{
		static UINT32 calls = 0;
		char buf[160];

		calls++;
		if (calls <= 5 || calls % 120 == 0)
		{
			snprintf(buf, sizeof buf, "trace: I_FinishUpdate n=%u mode=%d open=%d gs=%d cons=%d",
				calls, (int)rendermode, (int)gl_frame_open, (int)gamestate, (int)con_startup);
			ps3_log(buf);
		}
	}
#endif
#endif
	// ps3gl and the RSX flip are single-threaded; worker threads must not present.
	if (!PS3_OnMainThread())
		return;
	PS3_Present();
	PS3_ProcessSysutil();
}

void I_UpdateNoVsync(void)
{
#ifdef _PS3
#ifdef PS3_DEBUG
	{
		static UINT32 calls = 0;
		char buf[160];

		calls++;
		if (calls <= 5 || calls % 120 == 0)
		{
			snprintf(buf, sizeof buf, "trace: I_UpdateNoVsync n=%u mode=%d open=%d gs=%d cons=%d",
				calls, (int)rendermode, (int)gl_frame_open, (int)gamestate, (int)con_startup);
			ps3_log(buf);
		}
	}
#endif
#endif
	if (!PS3_OnMainThread())
		return;
	PS3_Present();
	PS3_ProcessSysutil();
}

void I_UpdateNoBlit(void) { }

void I_ReadScreen(UINT8 *scr)
{
	if (rendermode != render_soft)
		I_Error("I_ReadScreen: called while in non-software mode");
	if (vid.buffer)
		VID_BlitLinearScreen(vid.buffer, scr, vid.width * vid.bpp, vid.height,
			vid.rowbytes, vid.rowbytes);
}

void I_BeginRead(void) { }
void I_EndRead(void) { }
void I_WaitVBL(INT32 count) { (void)count; I_Sleep(1); }

// OpenGL draws straight into the RSX framebuffer, so its only mode is the display size.
static void PS3_ModeSize(INT32 mode, INT32 *width, INT32 *height)
{
	if (rendermode == render_opengl)
	{
		*width = (INT32)PS3_RSX_GetDisplayWidth();
		*height = (INT32)PS3_RSX_GetDisplayHeight();
		return;
	}
	*width = video_modes[mode][0];
	*height = video_modes[mode][1];
}

INT32 VID_NumModes(void)
{
	if (rendermode == render_opengl)
		return 1;
	return (INT32)(sizeof(video_modes) / sizeof(video_modes[0]));
}

INT32 VID_GetModeForSize(INT32 width, INT32 height)
{
	INT32 i, w, h;
	for (i = 0; i < VID_NumModes(); i++)
	{
		PS3_ModeSize(i, &w, &h);
		if (w == width && h == height)
			return i;
	}
	return -1;
}

INT32 VID_SetMode(INT32 mode)
{
	INT32 width, height;
	#ifdef PS3_DEBUG
	char message[96];
	#endif
	if (mode < 0 || mode >= VID_NumModes())
		mode = rendermode == render_opengl ? 0 : VID_GetModeForSize(640, 400);
	PS3_ModeSize(mode, &width, &height);
	vid.recalc = 1;
	vid.modenum = mode;
	vid.width = width;
	vid.height = height;
	vid.bpp = 1;
	vid.rowbytes = vid.width * vid.bpp;
	vid.direct = NULL;
	PS3_FreeScreenBuffer();
#ifdef PS3_DEBUG
	snprintf(message, sizeof(message), "PS3 video allocation: software screen buffer bytes=%lu",
		(unsigned long)NUMSCREENS * (unsigned long)vid.rowbytes * (unsigned long)vid.height);
	ps3_log(message);
#endif
	vid.buffer = (UINT8 *)calloc((size_t)NUMSCREENS,
		(size_t)vid.rowbytes * (size_t)vid.height);
	if (!vid.buffer)
		I_Error("Not enough system memory for video buffer\n");
	// V_Init uses it in OpenGL mode too; at 1080p it is 10 MB.
	vid_buffer_bytes = (size_t)NUMSCREENS * (size_t)vid.rowbytes * (size_t)vid.height;
	ps3_mem_charge_external((int64_t)vid_buffer_bytes);
#ifdef HWRENDER
	if (rendermode == render_opengl)
	{
		PS3_GL_OpenFrame();
		PS3_GL_Surface(vid.width, vid.height);
		return 1;
	}
#endif
	textures_need_setup = true;
	return 1;
}

const char *VID_GetModeName(INT32 mode)
{
	static char name[32];
	INT32 width, height;
	if (mode < 0 || mode >= VID_NumModes())
		return NULL;
	PS3_ModeSize(mode, &width, &height);
	snprintf(name, sizeof(name), "%dx%d", width, height);
	return name;
}

void VID_PrepareModeList(void) { allow_fullscreen = true; }
UINT32 I_GetRefreshRate(void) { return PS3_RSX_GetRefreshRate(); }
