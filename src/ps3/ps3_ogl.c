#include <string.h>

#include "../hardware/r_opengl/r_opengl.h"
#include "../hardware/hw_main.h"
#include "gl/ps3gl.h"
#include "ps3_ogl.h"

PFNglClear pglClear;
PFNglGetIntegerv pglGetIntegerv;
PFNglGetString pglGetString;
INT32 oglflags = 0;

typedef struct
{
	const char *name;
	void *proc;
} ps3_gl_proc_t;

// r_opengl.c loads every entry point by name; names missing here stay NULL (GLSL compile calls).
static const ps3_gl_proc_t gl_procs[] =
{
	{"glClearColor", (void *)ps3gl_ClearColor},
	{"glClear", (void *)ps3gl_Clear},
	{"glColorMask", (void *)ps3gl_ColorMask},
	{"glAlphaFunc", (void *)ps3gl_AlphaFunc},
	{"glBlendFunc", (void *)ps3gl_BlendFunc},
	{"glCullFace", (void *)ps3gl_CullFace},
	{"glPolygonOffset", (void *)ps3gl_PolygonOffset},
	{"glScissor", (void *)ps3gl_Scissor},
	{"glEnable", (void *)ps3gl_Enable},
	{"glDisable", (void *)ps3gl_Disable},
	{"glGetFloatv", (void *)ps3gl_GetFloatv},
	{"glGetIntegerv", (void *)ps3gl_GetIntegerv},
	{"glGetString", (void *)ps3gl_GetString},
	{"glClearDepth", (void *)ps3gl_ClearDepth},
	{"glDepthFunc", (void *)ps3gl_DepthFunc},
	{"glDepthMask", (void *)ps3gl_DepthMask},
	{"glDepthRange", (void *)ps3gl_DepthRange},
	{"glMatrixMode", (void *)ps3gl_MatrixMode},
	{"glViewport", (void *)ps3gl_Viewport},
	{"glPushMatrix", (void *)ps3gl_PushMatrix},
	{"glPopMatrix", (void *)ps3gl_PopMatrix},
	{"glLoadIdentity", (void *)ps3gl_LoadIdentity},
	{"glMultMatrixf", (void *)ps3gl_MultMatrixf},
	{"glMultMatrixd", (void *)ps3gl_MultMatrixd},
	{"glRotatef", (void *)ps3gl_Rotatef},
	{"glScalef", (void *)ps3gl_Scalef},
	{"glTranslatef", (void *)ps3gl_Translatef},
	{"glColor4ubv", (void *)ps3gl_Color4ubv},
	{"glVertexPointer", (void *)ps3gl_VertexPointer},
	{"glNormalPointer", (void *)ps3gl_NormalPointer},
	{"glTexCoordPointer", (void *)ps3gl_TexCoordPointer},
	{"glColorPointer", (void *)ps3gl_ColorPointer},
	{"glDrawArrays", (void *)ps3gl_DrawArrays},
	{"glDrawElements", (void *)ps3gl_DrawElements},
	{"glEnableClientState", (void *)ps3gl_EnableClientState},
	{"glDisableClientState", (void *)ps3gl_DisableClientState},
	{"glShadeModel", (void *)ps3gl_ShadeModel},
	{"glLightfv", (void *)ps3gl_Lightfv},
	{"glLightModelfv", (void *)ps3gl_LightModelfv},
	{"glMaterialfv", (void *)ps3gl_Materialfv},
	{"glMateriali", (void *)ps3gl_Materiali},
	{"glPixelStorei", (void *)ps3gl_PixelStorei},
	{"glReadPixels", (void *)ps3gl_ReadPixels},
	{"glTexEnvi", (void *)ps3gl_TexEnvi},
	{"glTexParameteri", (void *)ps3gl_TexParameteri},
	{"glTexImage2D", (void *)ps3gl_TexImage2D},
	{"glFogf", (void *)ps3gl_Fogf},
	{"glFogfv", (void *)ps3gl_Fogfv},
	{"glGenTextures", (void *)ps3gl_GenTextures},
	{"glDeleteTextures", (void *)ps3gl_DeleteTextures},
	{"glBindTexture", (void *)ps3gl_BindTexture},
	{"glCopyTexImage2D", (void *)ps3gl_CopyTexImage2D},
	{"glCopyTexSubImage2D", (void *)ps3gl_CopyTexSubImage2D},
	{"glActiveTexture", (void *)ps3gl_ActiveTextureARB},
	{"glClientActiveTexture", (void *)ps3gl_ClientActiveTextureARB},
	{"glMultiTexCoord2f", (void *)ps3gl_MultiTexCoord2fARB},
	{"glMultiTexCoord2fv", (void *)ps3gl_MultiTexCoord2fv},
	{"glGenBuffers", (void *)ps3gl_GenBuffers},
	{"glBindBuffer", (void *)ps3gl_BindBuffer},
	{"glBufferData", (void *)ps3gl_BufferData},
	{"glDeleteBuffers", (void *)ps3gl_DeleteBuffers},
	{"glUseProgram", (void *)ps3gl_UseProgram},
	{"glGetUniformLocation", (void *)ps3gl_GetUniformLocation},
	{"glUniform1f", (void *)ps3gl_Uniform1f},
	{"glUniform4f", (void *)ps3gl_Uniform4f},
	{"gluBuild2DMipmaps", (void *)ps3gl_gluBuild2DMipmaps},
};

void *GetGLFunc(const char *proc)
{
	size_t i;
	for (i = 0; i < sizeof gl_procs / sizeof gl_procs[0]; i++)
		if (!strcmp(gl_procs[i].name, proc))
			return gl_procs[i].proc;
	return NULL;
}

boolean LoadGL(void)
{
	return SetupGLfunc();
}

// Same order as OglSdlSurface: GL entry points, view, states, then the renderer.
boolean PS3_GL_Surface(INT32 width, INT32 height)
{
	static boolean first_init = false;

	oglflags = 0;
	if (!first_init)
	{
		gl_version = pglGetString(GL_VERSION);
		gl_renderer = pglGetString(GL_RENDERER);
		gl_extensions = pglGetString(GL_EXTENSIONS);
		GL_DBG_Printf("OpenGL %s\n", gl_version);
		GL_DBG_Printf("GPU: %s\n", gl_renderer);
		first_init = true;
	}

	maximumAnisotropy = 1;
	SetupGLFunc4();
	granisotropicmode_cons_t[1].value = maximumAnisotropy;

	SetModelView(width, height);
	SetStates();
	pglClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);

	HWR_Startup();
	textureformatGL = GL_RGBA;
	return true;
}

static void PS3_GL_SetPalette(RGBA_t *palette, RGBA_t *pgamma)
{
	INT32 i;
	UINT32 redgamma = pgamma->s.red, greengamma = pgamma->s.green,
		bluegamma = pgamma->s.blue;

	for (i = 0; i < 256; i++)
	{
		myPaletteData[i].s.red   = (UINT8)MIN((palette[i].s.red   * redgamma)  /127, 255);
		myPaletteData[i].s.green = (UINT8)MIN((palette[i].s.green * greengamma)/127, 255);
		myPaletteData[i].s.blue  = (UINT8)MIN((palette[i].s.blue  * bluegamma) /127, 255);
		myPaletteData[i].s.alpha = palette[i].s.alpha;
	}
	Flush();
}

#define GETFUNC(func) \
	if (!strcmp(#func, name)) \
		return (void *)&func

void *PS3_GL_Symbol(const char *name)
{
	if (!strcmp("SetPalette", name))
		return (void *)&PS3_GL_SetPalette;
	GETFUNC(Init);
	GETFUNC(Draw2DLine);
	GETFUNC(DrawPolygon);
	GETFUNC(SetBlend);
	GETFUNC(ClearBuffer);
	GETFUNC(SetTexture);
	GETFUNC(ReadRect);
	GETFUNC(GClipRect);
	GETFUNC(ClearMipMapCache);
	GETFUNC(SetSpecialState);
	GETFUNC(GetTextureUsed);
	GETFUNC(DrawModel);
	GETFUNC(CreateModelVBOs);
	GETFUNC(SetTransform);
	GETFUNC(PostImgRedraw);
	GETFUNC(FlushScreenTextures);
	GETFUNC(StartScreenWipe);
	GETFUNC(EndScreenWipe);
	GETFUNC(DoScreenWipe);
	GETFUNC(DrawIntermissionBG);
	GETFUNC(MakeScreenTexture);
	GETFUNC(MakeScreenFinalTexture);
	GETFUNC(DrawScreenFinalTexture);
	GETFUNC(RenderSkyDome);
	GETFUNC(LoadShaders);
	GETFUNC(KillShaders);
	GETFUNC(SetShader);
	GETFUNC(UnSetShader);
	GETFUNC(LoadCustomShader);
	GETFUNC(InitCustomShaders);
	GETFUNC(StartBatching);
	GETFUNC(RenderBatches);
	return NULL;
}
