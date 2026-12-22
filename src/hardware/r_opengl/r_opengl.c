// SONIC ROBO BLAST 2
//-----------------------------------------------------------------------------
// Copyright (C) 1993-1996 by id Software, Inc.
// Copyright (C) 1998-2000 by DooM Legacy Team.
// Copyright (C) 1999-2019 by Sonic Team Junior.
//
// This program is free software distributed under the
// terms of the GNU General Public License, version 2.
// See the 'LICENSE' file for more details.
//-----------------------------------------------------------------------------
/// \file
/// \brief OpenGL API for Sonic Robo Blast 2

#if defined (_WIN32)
//#define WIN32_LEAN_AND_MEAN
#define RPC_NO_WINDOWS_H
#include <windows.h>
#endif
#undef GETTEXT
#ifdef __GNUC__
#include <unistd.h>
#endif

#include <stdarg.h>
#include <math.h>
#include "r_opengl.h"
#include "r_vbo.h"

#include "../../p_tick.h" // for leveltime (NOTE: THIS IS BAD, FIGURE OUT HOW TO PROPERLY IMPLEMENT gl_leveltime)
#ifdef _PS3
#include "../../ps3/ps3_ogl.h"
#include "../../ps3/ps3_mem.h"
#include "../../ps3/ps3_perf.h"
#include "../../ps3/ps3_spubatch.h"
/* Prototype from ps3gl.h; declared here so this file does not pull in that GL header. */
void ps3gl_DrawFans(const float *xyzst, uint32_t stride_bytes,
                    const uint32_t *fan_first, const uint32_t *fan_count,
                    uint32_t num_fans, uint32_t total_verts);
int ps3gl_DrawPrebuilt24(uint32_t vb_io_off, uint32_t ib_io_off, uint32_t index_count);
int ps3gl_cring_open(uint64_t *out_ea, uint32_t *out_io_off, uint32_t *out_cap);
void ps3gl_cring_commit(uint32_t bytes);
uint32_t ps3gl_BatchInitialColor(void);
uint32_t ps3gl_BatchTextureFlip(GLuint name);
extern uint32_t ps3gl_flip_gen;
void ps3gl_Set2DMode(int on);
uint32_t ps3gl_ModelUpload(const void *data, uint32_t bytes);
int ps3gl_DrawModelMesh(uint32_t pos0, uint32_t pos1, uint32_t uv, uint32_t idx,
                        uint32_t count, float weight);
#endif

#if defined (HWRENDER) && !defined (NOROPENGL)

struct GLRGBAFloat
{
	GLfloat red;
	GLfloat green;
	GLfloat blue;
	GLfloat alpha;
};
typedef struct GLRGBAFloat GLRGBAFloat;
static const GLubyte white[4] = { 255, 255, 255, 255 };

// ==========================================================================
//                                                                  CONSTANTS
// ==========================================================================

// With OpenGL 1.1+, the first texture should be 1
#define NOTEXTURE_NUM     0

#define      N_PI_DEMI               (M_PIl/2.0f) //(1.5707963268f)

#define      ASPECT_RATIO            (1.0f)  //(320.0f/200.0f)
#define      FAR_CLIPPING_PLANE      32768.0f // Draw further! Tails 01-21-2001
static float NEAR_CLIPPING_PLANE =   NZCLIP_PLANE;

// **************************************************************************
//                                                                    GLOBALS
// **************************************************************************


static  GLuint      tex_downloaded  = 0;
static  GLfloat     fov             = 90.0f;
static  FBITFIELD   CurrentPolyFlags;

static  FTextureInfo*  gr_cachetail = NULL;
static  FTextureInfo*  gr_cachehead = NULL;

RGBA_t  myPaletteData[256];
GLint   screen_width    = 0;               // used by Draw2DLine()
GLint   screen_height   = 0;
GLbyte  screen_depth    = 0;
GLint   textureformatGL = 0;
GLint maximumAnisotropy = 0;
static GLboolean MipMap = GL_FALSE;
static GLint min_filter = GL_LINEAR;
static GLint mag_filter = GL_LINEAR;
static GLint anisotropic_filter = 0;
static FTransform  md2_transform;

const GLubyte *gl_version = NULL;
const GLubyte *gl_renderer = NULL;
const GLubyte *gl_extensions = NULL;

//Hurdler: 04/10/2000: added for the kick ass coronas as Boris wanted;-)
static GLfloat modelMatrix[16];
static GLfloat projMatrix[16];
static GLint viewport[4];

#ifdef USE_PALETTED_TEXTURE
	PFNGLCOLORTABLEEXTPROC  glColorTableEXT = NULL;
	GLubyte                 palette_tex[256*3];
#endif

// Sryder:	NextTexAvail is broken for these because palette changes or changes to the texture filter or antialiasing
//			flush all of the stored textures, leaving them unavailable at times such as between levels
//			These need to start at 0 and be set to their number, and be reset to 0 when deleted so that Intel GPUs
//			can know when the textures aren't there, as textures are always considered resident in their virtual memory
static GLuint screentexture = 0;
static GLuint startScreenWipe = 0;
static GLuint endScreenWipe = 0;
static GLuint finalScreenTexture = 0;

#ifdef _PS3
// The RSX samples any texture size; a 2048x2048 copy of a 720p screen wastes 12.5 MB of VRAM.
#define SCREENTEX_W(texsize) ((void)(texsize), screen_width)
#define SCREENTEX_H(texsize) ((void)(texsize), screen_height)
#else
#define SCREENTEX_W(texsize) (texsize)
#define SCREENTEX_H(texsize) (texsize)
#endif

// shortcut for ((float)1/i)
static const GLfloat byte2float[256] = {
	0.000000f, 0.003922f, 0.007843f, 0.011765f, 0.015686f, 0.019608f, 0.023529f, 0.027451f,
	0.031373f, 0.035294f, 0.039216f, 0.043137f, 0.047059f, 0.050980f, 0.054902f, 0.058824f,
	0.062745f, 0.066667f, 0.070588f, 0.074510f, 0.078431f, 0.082353f, 0.086275f, 0.090196f,
	0.094118f, 0.098039f, 0.101961f, 0.105882f, 0.109804f, 0.113725f, 0.117647f, 0.121569f,
	0.125490f, 0.129412f, 0.133333f, 0.137255f, 0.141176f, 0.145098f, 0.149020f, 0.152941f,
	0.156863f, 0.160784f, 0.164706f, 0.168627f, 0.172549f, 0.176471f, 0.180392f, 0.184314f,
	0.188235f, 0.192157f, 0.196078f, 0.200000f, 0.203922f, 0.207843f, 0.211765f, 0.215686f,
	0.219608f, 0.223529f, 0.227451f, 0.231373f, 0.235294f, 0.239216f, 0.243137f, 0.247059f,
	0.250980f, 0.254902f, 0.258824f, 0.262745f, 0.266667f, 0.270588f, 0.274510f, 0.278431f,
	0.282353f, 0.286275f, 0.290196f, 0.294118f, 0.298039f, 0.301961f, 0.305882f, 0.309804f,
	0.313726f, 0.317647f, 0.321569f, 0.325490f, 0.329412f, 0.333333f, 0.337255f, 0.341176f,
	0.345098f, 0.349020f, 0.352941f, 0.356863f, 0.360784f, 0.364706f, 0.368627f, 0.372549f,
	0.376471f, 0.380392f, 0.384314f, 0.388235f, 0.392157f, 0.396078f, 0.400000f, 0.403922f,
	0.407843f, 0.411765f, 0.415686f, 0.419608f, 0.423529f, 0.427451f, 0.431373f, 0.435294f,
	0.439216f, 0.443137f, 0.447059f, 0.450980f, 0.454902f, 0.458824f, 0.462745f, 0.466667f,
	0.470588f, 0.474510f, 0.478431f, 0.482353f, 0.486275f, 0.490196f, 0.494118f, 0.498039f,
	0.501961f, 0.505882f, 0.509804f, 0.513726f, 0.517647f, 0.521569f, 0.525490f, 0.529412f,
	0.533333f, 0.537255f, 0.541177f, 0.545098f, 0.549020f, 0.552941f, 0.556863f, 0.560784f,
	0.564706f, 0.568627f, 0.572549f, 0.576471f, 0.580392f, 0.584314f, 0.588235f, 0.592157f,
	0.596078f, 0.600000f, 0.603922f, 0.607843f, 0.611765f, 0.615686f, 0.619608f, 0.623529f,
	0.627451f, 0.631373f, 0.635294f, 0.639216f, 0.643137f, 0.647059f, 0.650980f, 0.654902f,
	0.658824f, 0.662745f, 0.666667f, 0.670588f, 0.674510f, 0.678431f, 0.682353f, 0.686275f,
	0.690196f, 0.694118f, 0.698039f, 0.701961f, 0.705882f, 0.709804f, 0.713726f, 0.717647f,
	0.721569f, 0.725490f, 0.729412f, 0.733333f, 0.737255f, 0.741177f, 0.745098f, 0.749020f,
	0.752941f, 0.756863f, 0.760784f, 0.764706f, 0.768627f, 0.772549f, 0.776471f, 0.780392f,
	0.784314f, 0.788235f, 0.792157f, 0.796078f, 0.800000f, 0.803922f, 0.807843f, 0.811765f,
	0.815686f, 0.819608f, 0.823529f, 0.827451f, 0.831373f, 0.835294f, 0.839216f, 0.843137f,
	0.847059f, 0.850980f, 0.854902f, 0.858824f, 0.862745f, 0.866667f, 0.870588f, 0.874510f,
	0.878431f, 0.882353f, 0.886275f, 0.890196f, 0.894118f, 0.898039f, 0.901961f, 0.905882f,
	0.909804f, 0.913726f, 0.917647f, 0.921569f, 0.925490f, 0.929412f, 0.933333f, 0.937255f,
	0.941177f, 0.945098f, 0.949020f, 0.952941f, 0.956863f, 0.960784f, 0.964706f, 0.968628f,
	0.972549f, 0.976471f, 0.980392f, 0.984314f, 0.988235f, 0.992157f, 0.996078f, 1.000000f
};

// -----------------+
// GL_DBG_Printf    : Output debug messages to debug log if DEBUG_TO_FILE is defined,
//                  : else do nothing
// Returns          :
// -----------------+

#ifdef DEBUG_TO_FILE
FILE *gllogstream = NULL;
#endif

FUNCPRINTF void GL_DBG_Printf(const char *format, ...)
{
#ifdef DEBUG_TO_FILE
	char str[4096] = "";
	va_list arglist;

	if (gllogstream) 
	{	
		va_start(arglist, format);
		vsnprintf(str, 4096, format, arglist);
		va_end(arglist);

		fwrite(str, strlen(str), 1, gllogstream);
	}
#else
	(void)format;
#endif
}

#ifdef STATIC_OPENGL
/* 1.0 functions */
/* Miscellaneous */
#define pglClearColor glClearColor
//glClear
#define pglColorMask glColorMask
#define pglAlphaFunc glAlphaFunc
#define pglBlendFunc glBlendFunc
#define pglCullFace glCullFace
#define pglPolygonOffset glPolygonOffset
#define pglScissor glScissor
#define pglEnable glEnable
#define pglDisable glDisable
#define pglGetFloatv glGetFloatv

/* Depth Buffer */
#define pglClearDepth glClearDepth
#define pglDepthFunc glDepthFunc
#define pglDepthMask glDepthMask
#define pglDepthRange glDepthRange

/* Transformation */
#define pglMatrixMode glMatrixMode
#define pglViewport glViewport
#define pglPushMatrix glPushMatrix
#define pglPopMatrix glPopMatrix
#define pglLoadIdentity glLoadIdentity
#define pglMultMatrixd glMultMatrixd
#define pglRotatef glRotatef
#define pglScalef glScalef
#define pglTranslatef glTranslatef

/* Drawing Functions */
#define pglColor4ubv glColor4ubv
#define pglVertexPointer glVertexPointer
#define pglNormalPointer glNormalPointer
#define pglTexCoordPointer glTexCoordPointer
#define pglDrawArrays glDrawArrays
#define pglDrawElements glDrawElements
#define pglEnableClientState glEnableClientState
#define pglDisableClientState glDisableClientState
#define pglClientActiveTexture glClientActiveTexture
#define pglGenBuffers glGenBuffers
#define pglBindBuffer glBindBuffer
#define pglBufferData glBufferData
#define pglDeleteBuffers glDeleteBuffers

/* Lighting */
#define pglShadeModel glShadeModel
#define pglLightfv glLightfv
#define pglLightModelfv glLightModelfv
#define pglMaterialfv glMaterialfv
#define pglMateriali glMateriali

/* Raster functions */
#define pglPixelStorei glPixelStorei
#define pglReadPixels glReadPixels

/* Texture mapping */
#define pglTexEnvi glTexEnvi
#define pglTexParameteri glTexParameteri
#define pglTexImage2D glTexImage2D

/* Fog */
#define pglFogf glFogf
#define pglFogfv glFogfv

/* 1.1 functions */
/* texture objects */ //GL_EXT_texture_object
#define pglGenTextures glGenTextures
#define pglDeleteTextures glDeleteTextures
#define pglBindTexture glBindTexture
/* texture mapping */ //GL_EXT_copy_texture
#define pglCopyTexImage2D glCopyTexImage2D
#define pglCopyTexSubImage2D glCopyTexSubImage2D

#else //!STATIC_OPENGL

/* 1.0 functions */
/* Miscellaneous */
typedef void (APIENTRY * PFNglClearColor) (GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha);
static PFNglClearColor pglClearColor;
typedef void (APIENTRY * PFNglColorMask) (GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha);
static PFNglColorMask pglColorMask;
typedef void (APIENTRY * PFNglAlphaFunc) (GLenum func, GLclampf ref);
static PFNglAlphaFunc pglAlphaFunc;
typedef void (APIENTRY * PFNglBlendFunc) (GLenum sfactor, GLenum dfactor);
static PFNglBlendFunc pglBlendFunc;
typedef void (APIENTRY * PFNglCullFace) (GLenum mode);
static PFNglCullFace pglCullFace;
typedef void (APIENTRY * PFNglPolygonOffset) (GLfloat factor, GLfloat units);
static PFNglPolygonOffset pglPolygonOffset;
typedef void (APIENTRY * PFNglScissor) (GLint x, GLint y, GLsizei width, GLsizei height);
static PFNglScissor pglScissor;
typedef void (APIENTRY * PFNglEnable) (GLenum cap);
static PFNglEnable pglEnable;
typedef void (APIENTRY * PFNglDisable) (GLenum cap);
static PFNglDisable pglDisable;
typedef void (APIENTRY * PFNglGetFloatv) (GLenum pname, GLfloat *params);
static PFNglGetFloatv pglGetFloatv;

/* Depth Buffer */
typedef void (APIENTRY * PFNglClearDepth) (GLclampd depth);
static PFNglClearDepth pglClearDepth;
typedef void (APIENTRY * PFNglDepthFunc) (GLenum func);
static PFNglDepthFunc pglDepthFunc;
typedef void (APIENTRY * PFNglDepthMask) (GLboolean flag);
static PFNglDepthMask pglDepthMask;
typedef void (APIENTRY * PFNglDepthRange) (GLclampd near_val, GLclampd far_val);
static PFNglDepthRange pglDepthRange;

/* Transformation */
typedef void (APIENTRY * PFNglMatrixMode) (GLenum mode);
static PFNglMatrixMode pglMatrixMode;
typedef void (APIENTRY * PFNglViewport) (GLint x, GLint y, GLsizei width, GLsizei height);
static PFNglViewport pglViewport;
typedef void (APIENTRY * PFNglPushMatrix) (void);
static PFNglPushMatrix pglPushMatrix;
typedef void (APIENTRY * PFNglPopMatrix) (void);
static PFNglPopMatrix pglPopMatrix;
typedef void (APIENTRY * PFNglLoadIdentity) (void);
static PFNglLoadIdentity pglLoadIdentity;
typedef void (APIENTRY * PFNglMultMatrixf) (const GLfloat *m);
static PFNglMultMatrixf pglMultMatrixf;
typedef void (APIENTRY * PFNglRotatef) (GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
static PFNglRotatef pglRotatef;
typedef void (APIENTRY * PFNglScalef) (GLfloat x, GLfloat y, GLfloat z);
static PFNglScalef pglScalef;
typedef void (APIENTRY * PFNglTranslatef) (GLfloat x, GLfloat y, GLfloat z);
static PFNglTranslatef pglTranslatef;

/* Drawing Functions */
typedef void (APIENTRY * PFNglColor4ubv) (const GLubyte *v);
static PFNglColor4ubv pglColor4ubv;
typedef void (APIENTRY * PFNglVertexPointer) (GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
static PFNglVertexPointer pglVertexPointer;
typedef void (APIENTRY * PFNglNormalPointer) (GLenum type, GLsizei stride, const GLvoid *pointer);
static PFNglNormalPointer pglNormalPointer;
typedef void (APIENTRY * PFNglTexCoordPointer) (GLint size, GLenum type, GLsizei stride, const GLvoid *pointer);
static PFNglTexCoordPointer pglTexCoordPointer;
typedef void (APIENTRY * PFNglDrawArrays) (GLenum mode, GLint first, GLsizei count);
static PFNglDrawArrays pglDrawArrays;
typedef void (APIENTRY * PFNglDrawElements) (GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
static PFNglDrawElements pglDrawElements;
typedef void (APIENTRY * PFNglEnableClientState) (GLenum cap);
static PFNglEnableClientState pglEnableClientState;
typedef void (APIENTRY * PFNglDisableClientState) (GLenum cap);
static PFNglDisableClientState pglDisableClientState;
typedef void (APIENTRY * PFNglGenBuffers) (GLsizei n, GLuint *buffers);
static PFNglGenBuffers pglGenBuffers;
typedef void (APIENTRY * PFNglBindBuffer) (GLenum target, GLuint buffer);
static PFNglBindBuffer pglBindBuffer;
typedef void (APIENTRY * PFNglBufferData) (GLenum target, GLsizei size, const GLvoid *data, GLenum usage);
static PFNglBufferData pglBufferData;
typedef void (APIENTRY * PFNglDeleteBuffers) (GLsizei n, const GLuint *buffers);
static PFNglDeleteBuffers pglDeleteBuffers;

/* Lighting */
typedef void (APIENTRY * PFNglShadeModel) (GLenum mode);
static PFNglShadeModel pglShadeModel;
typedef void (APIENTRY * PFNglLightfv) (GLenum light, GLenum pname, GLfloat *params);
static PFNglLightfv pglLightfv;
typedef void (APIENTRY * PFNglLightModelfv) (GLenum pname, GLfloat *params);
static PFNglLightModelfv pglLightModelfv;
typedef void (APIENTRY * PFNglMaterialfv) (GLint face, GLenum pname, GLfloat *params);
static PFNglMaterialfv pglMaterialfv;
typedef void (APIENTRY * PFNglMateriali) (GLint face, GLenum pname, GLint param);
static PFNglMateriali pglMateriali;

/* Raster functions */
typedef void (APIENTRY * PFNglPixelStorei) (GLenum pname, GLint param);
static PFNglPixelStorei pglPixelStorei;
typedef void (APIENTRY  * PFNglReadPixels) (GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLvoid *pixels);
static PFNglReadPixels pglReadPixels;

/* Texture mapping */
typedef void (APIENTRY * PFNglTexEnvi) (GLenum target, GLenum pname, GLint param);
static PFNglTexEnvi pglTexEnvi;
typedef void (APIENTRY * PFNglTexParameteri) (GLenum target, GLenum pname, GLint param);
static PFNglTexParameteri pglTexParameteri;
typedef void (APIENTRY * PFNglTexImage2D) (GLenum target, GLint level, GLint internalFormat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels);
static PFNglTexImage2D pglTexImage2D;

/* Fog */
typedef void (APIENTRY * PFNglFogf) (GLenum pname, GLfloat param);
static PFNglFogf pglFogf;
typedef void (APIENTRY * PFNglFogfv) (GLenum pname, const GLfloat *params);
static PFNglFogfv pglFogfv;

/* 1.1 functions */
/* texture objects */ //GL_EXT_texture_object
typedef void (APIENTRY * PFNglGenTextures) (GLsizei n, const GLuint *textures);
static PFNglGenTextures pglGenTextures;
typedef void (APIENTRY * PFNglDeleteTextures) (GLsizei n, const GLuint *textures);
static PFNglDeleteTextures pglDeleteTextures;
typedef void (APIENTRY * PFNglBindTexture) (GLenum target, GLuint texture);
static PFNglBindTexture pglBindTexture;
/* texture mapping */ //GL_EXT_copy_texture
typedef void (APIENTRY * PFNglCopyTexImage2D) (GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height, GLint border);
static PFNglCopyTexImage2D pglCopyTexImage2D;
typedef void (APIENTRY * PFNglCopyTexSubImage2D) (GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height);
static PFNglCopyTexSubImage2D pglCopyTexSubImage2D;
#endif
/* GLU functions */
typedef GLint (APIENTRY * PFNgluBuild2DMipmaps) (GLenum target, GLint internalFormat, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *data);
static PFNgluBuild2DMipmaps pgluBuild2DMipmaps;

/* 1.3 functions for multitexturing */
typedef void (APIENTRY *PFNglActiveTexture) (GLenum);
static PFNglActiveTexture pglActiveTexture;
typedef void (APIENTRY *PFNglMultiTexCoord2f) (GLenum, GLfloat, GLfloat);
static PFNglMultiTexCoord2f pglMultiTexCoord2f;
typedef void (APIENTRY *PFNglMultiTexCoord2fv) (GLenum target, const GLfloat *v);
static PFNglMultiTexCoord2fv pglMultiTexCoord2fv;
typedef void (APIENTRY *PFNglClientActiveTexture) (GLenum);
static PFNglClientActiveTexture pglClientActiveTexture;

// sky dome needs this
typedef void    (APIENTRY *PFNglColorPointer)       (GLint, GLenum, GLsizei, const GLvoid*);
static PFNglColorPointer pglColorPointer;

/* 1.2 Parms */
/* GL_CLAMP_TO_EDGE_EXT */
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_TEXTURE_MIN_LOD
#define GL_TEXTURE_MIN_LOD 0x813A
#endif
#ifndef GL_TEXTURE_MAX_LOD
#define GL_TEXTURE_MAX_LOD 0x813B
#endif

/* 1.3 GL_TEXTUREi */
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_TEXTURE1
#define GL_TEXTURE1 0x84C1
#endif

boolean SetupGLfunc(void)
{
#ifndef STATIC_OPENGL
#define GETOPENGLFUNC(func, proc) \
	func = GetGLFunc(#proc); \
	if (!func) \
	{ \
		GL_DBG_Printf("failed to get OpenGL function: %s\n", #proc); \
	} \

	GETOPENGLFUNC(pglClearColor, glClearColor)

	GETOPENGLFUNC(pglClear, glClear)
	GETOPENGLFUNC(pglColorMask, glColorMask)
	GETOPENGLFUNC(pglAlphaFunc, glAlphaFunc)
	GETOPENGLFUNC(pglBlendFunc, glBlendFunc)
	GETOPENGLFUNC(pglCullFace, glCullFace)
	GETOPENGLFUNC(pglPolygonOffset, glPolygonOffset)
	GETOPENGLFUNC(pglScissor, glScissor)
	GETOPENGLFUNC(pglEnable, glEnable)
	GETOPENGLFUNC(pglDisable, glDisable)
	GETOPENGLFUNC(pglGetFloatv, glGetFloatv)
	GETOPENGLFUNC(pglGetIntegerv, glGetIntegerv)
	GETOPENGLFUNC(pglGetString, glGetString)

	GETOPENGLFUNC(pglClearDepth, glClearDepth)
	GETOPENGLFUNC(pglDepthFunc, glDepthFunc)
	GETOPENGLFUNC(pglDepthMask, glDepthMask)
	GETOPENGLFUNC(pglDepthRange, glDepthRange)

	GETOPENGLFUNC(pglMatrixMode, glMatrixMode)
	GETOPENGLFUNC(pglViewport, glViewport)
	GETOPENGLFUNC(pglPushMatrix, glPushMatrix)
	GETOPENGLFUNC(pglPopMatrix, glPopMatrix)
	GETOPENGLFUNC(pglLoadIdentity, glLoadIdentity)
	GETOPENGLFUNC(pglMultMatrixf, glMultMatrixf)
	GETOPENGLFUNC(pglRotatef, glRotatef)
	GETOPENGLFUNC(pglScalef, glScalef)
	GETOPENGLFUNC(pglTranslatef, glTranslatef)

	GETOPENGLFUNC(pglColor4ubv, glColor4ubv)

	GETOPENGLFUNC(pglVertexPointer, glVertexPointer)
	GETOPENGLFUNC(pglNormalPointer, glNormalPointer)
	GETOPENGLFUNC(pglTexCoordPointer, glTexCoordPointer)
	GETOPENGLFUNC(pglDrawArrays, glDrawArrays)
	GETOPENGLFUNC(pglDrawElements, glDrawElements)
	GETOPENGLFUNC(pglEnableClientState, glEnableClientState)
	GETOPENGLFUNC(pglDisableClientState, glDisableClientState)

	GETOPENGLFUNC(pglShadeModel, glShadeModel)
	GETOPENGLFUNC(pglLightfv, glLightfv)
	GETOPENGLFUNC(pglLightModelfv, glLightModelfv)
	GETOPENGLFUNC(pglMaterialfv, glMaterialfv)
	GETOPENGLFUNC(pglMateriali, glMateriali)

	GETOPENGLFUNC(pglPixelStorei, glPixelStorei)
	GETOPENGLFUNC(pglReadPixels, glReadPixels)

	GETOPENGLFUNC(pglTexEnvi, glTexEnvi)
	GETOPENGLFUNC(pglTexParameteri, glTexParameteri)
	GETOPENGLFUNC(pglTexImage2D, glTexImage2D)

	GETOPENGLFUNC(pglFogf, glFogf)
	GETOPENGLFUNC(pglFogfv, glFogfv)

	GETOPENGLFUNC(pglGenTextures, glGenTextures)
	GETOPENGLFUNC(pglDeleteTextures, glDeleteTextures)
	GETOPENGLFUNC(pglBindTexture, glBindTexture)

	GETOPENGLFUNC(pglCopyTexImage2D, glCopyTexImage2D)
	GETOPENGLFUNC(pglCopyTexSubImage2D, glCopyTexSubImage2D)

#undef GETOPENGLFUNC
#endif
	return true;
}

#ifdef GL_SHADERS
typedef GLuint 	(APIENTRY *PFNglCreateShader)		(GLenum);
typedef void 	(APIENTRY *PFNglShaderSource)		(GLuint, GLsizei, const GLchar**, GLint*);
typedef void 	(APIENTRY *PFNglCompileShader)		(GLuint);
typedef void 	(APIENTRY *PFNglGetShaderiv)		(GLuint, GLenum, GLint*);
typedef void 	(APIENTRY *PFNglGetShaderInfoLog)	(GLuint, GLsizei, GLsizei*, GLchar*);
typedef void 	(APIENTRY *PFNglDeleteShader)		(GLuint);
typedef GLuint 	(APIENTRY *PFNglCreateProgram)		(void);
typedef void 	(APIENTRY *PFNglAttachShader)		(GLuint, GLuint);
typedef void 	(APIENTRY *PFNglLinkProgram)		(GLuint);
typedef void 	(APIENTRY *PFNglGetProgramiv)		(GLuint, GLenum, GLint*);
typedef void 	(APIENTRY *PFNglUseProgram)			(GLuint);
typedef void 	(APIENTRY *PFNglUniform1i)			(GLint, GLint);
typedef void 	(APIENTRY *PFNglUniform1f)			(GLint, GLfloat);
typedef void 	(APIENTRY *PFNglUniform2f)			(GLint, GLfloat, GLfloat);
typedef void 	(APIENTRY *PFNglUniform3f)			(GLint, GLfloat, GLfloat, GLfloat);
typedef void 	(APIENTRY *PFNglUniform4f)			(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
typedef void 	(APIENTRY *PFNglUniform1fv)			(GLint, GLsizei, const GLfloat*);
typedef void 	(APIENTRY *PFNglUniform2fv)			(GLint, GLsizei, const GLfloat*);
typedef void 	(APIENTRY *PFNglUniform3fv)			(GLint, GLsizei, const GLfloat*);
typedef GLint 	(APIENTRY *PFNglGetUniformLocation)	(GLuint, const GLchar*);

static PFNglCreateShader pglCreateShader;
static PFNglShaderSource pglShaderSource;
static PFNglCompileShader pglCompileShader;
static PFNglGetShaderiv pglGetShaderiv;
static PFNglGetShaderInfoLog pglGetShaderInfoLog;
static PFNglDeleteShader pglDeleteShader;
static PFNglCreateProgram pglCreateProgram;
static PFNglAttachShader pglAttachShader;
static PFNglLinkProgram pglLinkProgram;
static PFNglGetProgramiv pglGetProgramiv;
static PFNglUseProgram pglUseProgram;
static PFNglUniform1i pglUniform1i;
static PFNglUniform1f pglUniform1f;
static PFNglUniform2f pglUniform2f;
static PFNglUniform3f pglUniform3f;
static PFNglUniform4f pglUniform4f;
static PFNglUniform1fv pglUniform1fv;
static PFNglUniform2fv pglUniform2fv;
static PFNglUniform3fv pglUniform3fv;
static PFNglGetUniformLocation pglGetUniformLocation;

#define MAXSHADERS 16
#define MAXSHADERPROGRAMS 16

// 18032019
static char *gl_customvertexshaders[MAXSHADERS];
static char *gl_customfragmentshaders[MAXSHADERS];

static boolean gl_allowshaders = false;
static boolean gl_shadersenabled = false;
static GLuint gl_currentshaderprogram = 0;
static boolean gl_shaderprogramchanged = true;

static boolean gl_batching = false;// are we currently collecting batches?

// 13062019
typedef enum
{
	// lighting
	gluniform_poly_color,
	gluniform_tint_color,
	gluniform_fade_color,
	gluniform_lighting,
	gluniform_fade_start,
	gluniform_fade_end,

	// misc. (custom shaders)
	gluniform_leveltime,

	gluniform_max,
} gluniform_t;

typedef struct gl_shaderprogram_s
{
	GLuint program;
	boolean custom;
	GLint uniforms[gluniform_max+1];
} gl_shaderprogram_t;
static gl_shaderprogram_t gl_shaderprograms[MAXSHADERPROGRAMS];

// ========================
//  Fragment shader macros
// ========================

//
// GLSL Software fragment shader
//

#define GLSL_DOOM_COLORMAP \
	"float R_DoomColormap(float light, float z)\n" \
	"{\n" \
		"float lightnum = clamp(light / 17.0, 0.0, 15.0);\n" \
		"float lightz = clamp(z / 16.0, 0.0, 127.0);\n" \
		"float startmap = (15.0 - lightnum) * 4.0;\n" \
		"float scale = 160.0 / (lightz + 1.0);\n" \
		"return startmap - scale * 0.5;\n" \
	"}\n"

#define GLSL_DOOM_LIGHT_EQUATION \
	"float R_DoomLightingEquation(float light)\n" \
	"{\n" \
		"float z = gl_FragCoord.z / gl_FragCoord.w;\n" \
		"float colormap = floor(R_DoomColormap(light, z)) + 0.5;\n" \
		"return clamp(colormap, 0.0, 31.0) / 32.0;\n" \
	"}\n"

#define GLSL_SOFTWARE_TINT_EQUATION \
	"if (tint_color.a > 0.0) {\n" \
		"float color_bright = sqrt((base_color.r * base_color.r) + (base_color.g * base_color.g) + (base_color.b * base_color.b));\n" \
		"float strength = sqrt(9.0 * tint_color.a);\n" \
		"final_color.r = clamp((color_bright * (tint_color.r * strength)) + (base_color.r * (1.0 - strength)), 0.0, 1.0);\n" \
		"final_color.g = clamp((color_bright * (tint_color.g * strength)) + (base_color.g * (1.0 - strength)), 0.0, 1.0);\n" \
		"final_color.b = clamp((color_bright * (tint_color.b * strength)) + (base_color.b * (1.0 - strength)), 0.0, 1.0);\n" \
	"}\n"

#define GLSL_SOFTWARE_FADE_EQUATION \
	"float darkness = R_DoomLightingEquation(lighting);\n" \
	"if (fade_start != 0.0 || fade_end != 31.0) {\n" \
		"float fs = fade_start / 31.0;\n" \
		"float fe = fade_end / 31.0;\n" \
		"float fd = fe - fs;\n" \
		"darkness = clamp((darkness - fs) * (1.0 / fd), 0.0, 1.0);\n" \
	"}\n" \
	"final_color = mix(final_color, fade_color, darkness);\n"

#define GLSL_SOFTWARE_FRAGMENT_SHADER \
	"uniform sampler2D tex;\n" \
	"uniform vec4 poly_color;\n" \
	"uniform vec4 tint_color;\n" \
	"uniform vec4 fade_color;\n" \
	"uniform float lighting;\n" \
	"uniform float fade_start;\n" \
	"uniform float fade_end;\n" \
	GLSL_DOOM_COLORMAP \
	GLSL_DOOM_LIGHT_EQUATION \
	"void main(void) {\n" \
		"vec4 texel = texture2D(tex, gl_TexCoord[0].st);\n" \
		"vec4 base_color = texel * poly_color;\n" \
		"vec4 final_color = base_color;\n" \
		GLSL_SOFTWARE_TINT_EQUATION \
		GLSL_SOFTWARE_FADE_EQUATION \
		"final_color.a = texel.a * poly_color.a;\n" \
		"gl_FragColor = final_color;\n" \
	"}\0"

//
// Water surface shader
//
// Mostly guesstimated, rather than the rest being built off Software science.
// Still needs to distort things underneath/around the water...
//

#define GLSL_WATER_FRAGMENT_SHADER \
	"uniform sampler2D tex;\n" \
	"uniform vec4 poly_color;\n" \
	"uniform vec4 tint_color;\n" \
	"uniform vec4 fade_color;\n" \
	"uniform float lighting;\n" \
	"uniform float fade_start;\n" \
	"uniform float fade_end;\n" \
	"uniform float leveltime;\n" \
	"const float freq = 0.025;\n" \
	"const float amp = 0.025;\n" \
	"const float speed = 2.0;\n" \
	"const float pi = 3.14159;\n" \
	GLSL_DOOM_COLORMAP \
	GLSL_DOOM_LIGHT_EQUATION \
	"void main(void) {\n" \
		"float z = (gl_FragCoord.z / gl_FragCoord.w) / 2.0;\n" \
		"float a = -pi * (z * freq) + (leveltime * speed);\n" \
		"float sdistort = sin(a) * amp;\n" \
		"float cdistort = cos(a) * amp;\n" \
		"vec4 texel = texture2D(tex, vec2(gl_TexCoord[0].s - sdistort, gl_TexCoord[0].t - cdistort));\n" \
		"vec4 base_color = texel * poly_color;\n" \
		"vec4 final_color = base_color;\n" \
		GLSL_SOFTWARE_TINT_EQUATION \
		GLSL_SOFTWARE_FADE_EQUATION \
		"final_color.a = texel.a * poly_color.a;\n" \
		"gl_FragColor = final_color;\n" \
	"}\0"

//
// Fog block shader
//
// Alpha of the planes themselves are still slightly off -- see HWR_FogBlockAlpha
//

#define GLSL_FOG_FRAGMENT_SHADER \
	"uniform vec4 tint_color;\n" \
	"uniform vec4 fade_color;\n" \
	"uniform float lighting;\n" \
	"uniform float fade_start;\n" \
	"uniform float fade_end;\n" \
	GLSL_DOOM_COLORMAP \
	GLSL_DOOM_LIGHT_EQUATION \
	"void main(void) {\n" \
		"vec4 base_color = gl_Color;\n" \
		"vec4 final_color = base_color;\n" \
		GLSL_SOFTWARE_TINT_EQUATION \
		GLSL_SOFTWARE_FADE_EQUATION \
		"gl_FragColor = final_color;\n" \
	"}\0"

//
// GLSL generic fragment shader
//

#define GLSL_DEFAULT_FRAGMENT_SHADER \
	"uniform sampler2D tex;\n" \
	"uniform vec4 poly_color;\n" \
	"void main(void) {\n" \
		"gl_FragColor = texture2D(tex, gl_TexCoord[0].st) * poly_color;\n" \
	"}\0"

static const char *fragment_shaders[] = {
	// Default fragment shader
	GLSL_DEFAULT_FRAGMENT_SHADER,

	// Floor fragment shader
	GLSL_SOFTWARE_FRAGMENT_SHADER,

	// Wall fragment shader
	GLSL_SOFTWARE_FRAGMENT_SHADER,

	// Sprite fragment shader
	GLSL_SOFTWARE_FRAGMENT_SHADER,

	// Model fragment shader
	GLSL_SOFTWARE_FRAGMENT_SHADER,

	// Water fragment shader
	GLSL_WATER_FRAGMENT_SHADER,

	// Fog fragment shader
	GLSL_FOG_FRAGMENT_SHADER,

	// Sky fragment shader
	"uniform sampler2D tex;\n"
	"void main(void) {\n"
		"gl_FragColor = texture2D(tex, gl_TexCoord[0].st);\n"
	"}\0",

	NULL,
};

// ======================
//  Vertex shader macros
// ======================

//
// GLSL generic vertex shader
//

#define GLSL_DEFAULT_VERTEX_SHADER \
	"void main()\n" \
	"{\n" \
		"gl_Position = gl_ProjectionMatrix * gl_ModelViewMatrix * gl_Vertex;\n" \
		"gl_FrontColor = gl_Color;\n" \
		"gl_TexCoord[0].xy = gl_MultiTexCoord0.xy;\n" \
		"gl_ClipVertex = gl_ModelViewMatrix * gl_Vertex;\n" \
	"}\0"

static const char *vertex_shaders[] = {
	// Default vertex shader
	GLSL_DEFAULT_VERTEX_SHADER,

	// Floor vertex shader
	GLSL_DEFAULT_VERTEX_SHADER,

	// Wall vertex shader
	GLSL_DEFAULT_VERTEX_SHADER,

	// Sprite vertex shader
	GLSL_DEFAULT_VERTEX_SHADER,

	// Model vertex shader
	GLSL_DEFAULT_VERTEX_SHADER,

	// Water vertex shader
	GLSL_DEFAULT_VERTEX_SHADER,

	// Fog vertex shader
	GLSL_DEFAULT_VERTEX_SHADER,

	// Sky vertex shader
	GLSL_DEFAULT_VERTEX_SHADER,

	NULL,
};

#endif	// GL_SHADERS

void SetupGLFunc4(void)
{
	pglActiveTexture = GetGLFunc("glActiveTexture");
	pglMultiTexCoord2f = GetGLFunc("glMultiTexCoord2f");
	pglClientActiveTexture = GetGLFunc("glClientActiveTexture");
	pglMultiTexCoord2fv = GetGLFunc("glMultiTexCoord2fv");
	pglGenBuffers = GetGLFunc("glGenBuffers");
	pglBindBuffer = GetGLFunc("glBindBuffer");
	pglBufferData = GetGLFunc("glBufferData");
	pglDeleteBuffers = GetGLFunc("glDeleteBuffers");
	pglColorPointer = GetGLFunc("glColorPointer");

#ifdef GL_SHADERS
	pglCreateShader = GetGLFunc("glCreateShader");
	pglShaderSource = GetGLFunc("glShaderSource");
	pglCompileShader = GetGLFunc("glCompileShader");
	pglGetShaderiv = GetGLFunc("glGetShaderiv");
	pglGetShaderInfoLog = GetGLFunc("glGetShaderInfoLog");
	pglDeleteShader = GetGLFunc("glDeleteShader");
	pglCreateProgram = GetGLFunc("glCreateProgram");
	pglAttachShader = GetGLFunc("glAttachShader");
	pglLinkProgram = GetGLFunc("glLinkProgram");
	pglGetProgramiv = GetGLFunc("glGetProgramiv");
	pglUseProgram = GetGLFunc("glUseProgram");
	pglUniform1i = GetGLFunc("glUniform1i");
	pglUniform1f = GetGLFunc("glUniform1f");
	pglUniform2f = GetGLFunc("glUniform2f");
	pglUniform3f = GetGLFunc("glUniform3f");
	pglUniform4f = GetGLFunc("glUniform4f");
	pglUniform1fv = GetGLFunc("glUniform1fv");
	pglUniform2fv = GetGLFunc("glUniform2fv");
	pglUniform3fv = GetGLFunc("glUniform3fv");
	pglGetUniformLocation = GetGLFunc("glGetUniformLocation");
#endif

	// GLU
	pgluBuild2DMipmaps = GetGLFunc("gluBuild2DMipmaps");
}

// jimita
EXPORT boolean HWRAPI(LoadShaders) (void)
{
#if defined(GL_SHADERS) && defined(_PS3)
	// No runtime GLSL compiler: the built-in shaders are prebuilt Cg ports and custom shader
	// lumps are ignored. The programs never change, so later calls keep the first set.
	GLint i;

	if (!pglUseProgram) return false;

	for (i = 0; vertex_shaders[i] && fragment_shaders[i] && i < MAXSHADERPROGRAMS; i++)
	{
		gl_shaderprogram_t *shader = &gl_shaderprograms[i];

		if (!shader->program)
			shader->program = ps3gl_CreateBuiltinProgram(i);
		if (!shader->program)
			return false;
		shader->custom = false;

#define GETUNI(uniform) pglGetUniformLocation(shader->program, uniform);
		shader->uniforms[gluniform_poly_color] = GETUNI("poly_color");
		shader->uniforms[gluniform_tint_color] = GETUNI("tint_color");
		shader->uniforms[gluniform_fade_color] = GETUNI("fade_color");
		shader->uniforms[gluniform_lighting] = GETUNI("lighting");
		shader->uniforms[gluniform_fade_start] = GETUNI("fade_start");
		shader->uniforms[gluniform_fade_end] = GETUNI("fade_end");
		shader->uniforms[gluniform_leveltime] = GETUNI("leveltime");
#undef GETUNI
	}
	return true;
#elif defined(GL_SHADERS)
	GLuint gl_vertShader, gl_fragShader;
	GLint i, result;

	if (!pglUseProgram) return false;

	gl_customvertexshaders[0] = NULL;
	gl_customfragmentshaders[0] = NULL;

	for (i = 0; vertex_shaders[i] && fragment_shaders[i]; i++)
	{
		gl_shaderprogram_t *shader;
		const GLchar* vert_shader = vertex_shaders[i];
		const GLchar* frag_shader = fragment_shaders[i];
		boolean custom = ((gl_customvertexshaders[i] || gl_customfragmentshaders[i]) && (i > 0));

		// 18032019
		if (gl_customvertexshaders[i])
			vert_shader = gl_customvertexshaders[i];
		if (gl_customfragmentshaders[i])
			frag_shader = gl_customfragmentshaders[i];

		if (i >= MAXSHADERS)
			break;
		if (i >= MAXSHADERPROGRAMS)
			break;

		//
		// Load and compile vertex shader
		//
		gl_vertShader = pglCreateShader(GL_VERTEX_SHADER);
		if (!gl_vertShader)
			I_Error("Hardware driver: Error creating vertex shader %d", i);

		pglShaderSource(gl_vertShader, 1, &vert_shader, NULL);
		pglCompileShader(gl_vertShader);

		// check for compile errors
		pglGetShaderiv(gl_vertShader, GL_COMPILE_STATUS, &result);
		if (result == GL_FALSE)
		{
			GLchar* infoLog;
			GLint logLength;

			pglGetShaderiv(gl_vertShader, GL_INFO_LOG_LENGTH, &logLength);

			infoLog = malloc(logLength);
			pglGetShaderInfoLog(gl_vertShader, logLength, NULL, infoLog);

			I_Error("Hardware driver: Error compiling vertex shader %d\n%s", i, infoLog);
		}

		//
		// Load and compile fragment shader
		//
		gl_fragShader = pglCreateShader(GL_FRAGMENT_SHADER);
		if (!gl_fragShader)
			I_Error("Hardware driver: Error creating fragment shader %d", i);

		pglShaderSource(gl_fragShader, 1, &frag_shader, NULL);
		pglCompileShader(gl_fragShader);

		// check for compile errors
		pglGetShaderiv(gl_fragShader, GL_COMPILE_STATUS, &result);
		if (result == GL_FALSE)
		{
			GLchar* infoLog;
			GLint logLength;

			pglGetShaderiv(gl_fragShader, GL_INFO_LOG_LENGTH, &logLength);

			infoLog = malloc(logLength);
			pglGetShaderInfoLog(gl_fragShader, logLength, NULL, infoLog);

			I_Error("Hardware driver: Error compiling fragment shader %d\n%s", i, infoLog);
		}

		shader = &gl_shaderprograms[i];
		shader->program = pglCreateProgram();
		shader->custom = custom;
		pglAttachShader(shader->program, gl_vertShader);
		pglAttachShader(shader->program, gl_fragShader);
		pglLinkProgram(shader->program);

		// check link status
		pglGetProgramiv(shader->program, GL_LINK_STATUS, &result);
		if (result != GL_TRUE)
			I_Error("Hardware driver: Error linking shader program %d", i);

		// delete the shader objects
		pglDeleteShader(gl_vertShader);
		pglDeleteShader(gl_fragShader);

		// 13062019
#define GETUNI(uniform) pglGetUniformLocation(shader->program, uniform);

		// lighting
		shader->uniforms[gluniform_poly_color] = GETUNI("poly_color");
		shader->uniforms[gluniform_tint_color] = GETUNI("tint_color");
		shader->uniforms[gluniform_fade_color] = GETUNI("fade_color");
		shader->uniforms[gluniform_lighting] = GETUNI("lighting");
		shader->uniforms[gluniform_fade_start] = GETUNI("fade_start");
		shader->uniforms[gluniform_fade_end] = GETUNI("fade_end");

		// misc. (custom shaders)
		shader->uniforms[gluniform_leveltime] = GETUNI("leveltime");

#undef GETUNI
	}
#endif
	return true;
}

//
// Custom shader loading
//
EXPORT void HWRAPI(LoadCustomShader) (int number, char *shader, size_t size, boolean fragment)
{
#ifdef GL_SHADERS
	if (!pglUseProgram) return;
	if (number < 1 || number > MAXSHADERS)
		I_Error("LoadCustomShader(): cannot load shader %d (max %d)", number, MAXSHADERS);

	if (fragment)
	{
		gl_customfragmentshaders[number] = malloc(size+1);
		strncpy(gl_customfragmentshaders[number], shader, size);
		gl_customfragmentshaders[number][size] = 0;
	}
	else
	{
		gl_customvertexshaders[number] = malloc(size+1);
		strncpy(gl_customvertexshaders[number], shader, size);
		gl_customvertexshaders[number][size] = 0;
	}
#endif
}

EXPORT void HWRAPI(InitCustomShaders) (void)
{
#ifdef GL_SHADERS
	KillShaders();
	LoadShaders();
#endif
}

EXPORT void HWRAPI(SetShader) (int shader)
{
#ifdef GL_SHADERS
	if (gl_allowshaders)
	{
		gl_shadersenabled = true;
		if ((GLuint)shader != gl_currentshaderprogram)
		{
			gl_currentshaderprogram = shader;
			gl_shaderprogramchanged = true;
		}
	}
	else
#endif
		gl_shadersenabled = false;
}

EXPORT void HWRAPI(UnSetShader) (void)
{
#ifdef GL_SHADERS
	gl_shadersenabled = false;
	gl_currentshaderprogram = 0;
	gl_shaderprogramchanged = true;// not sure if this is needed
	if (!pglUseProgram) return;
	pglUseProgram(0);
#endif
}

EXPORT void HWRAPI(KillShaders) (void)
{
	// unused.........................
}

// -----------------+
// SetNoTexture     : Disable texture
// -----------------+
static void SetNoTexture(void)
{
	// Disable texture.
	if (tex_downloaded != NOTEXTURE_NUM && !gl_batching)
	{
		pglBindTexture(GL_TEXTURE_2D, NOTEXTURE_NUM);
		tex_downloaded = NOTEXTURE_NUM;
	}
}

static void GLPerspective(GLfloat fovy, GLfloat aspect)
{
	GLfloat m[4][4] =
	{
		{ 1.0f, 0.0f, 0.0f, 0.0f},
		{ 0.0f, 1.0f, 0.0f, 0.0f},
		{ 0.0f, 0.0f, 1.0f,-1.0f},
		{ 0.0f, 0.0f, 0.0f, 0.0f},
	};
	const GLfloat zNear = NEAR_CLIPPING_PLANE;
	const GLfloat zFar = FAR_CLIPPING_PLANE;
	const GLfloat radians = (GLfloat)(fovy / 2.0f * M_PIl / 180.0f);
	const GLfloat sine = sin(radians);
	const GLfloat deltaZ = zFar - zNear;
	GLfloat cotangent;

	if ((fabsf((float)deltaZ) < 1.0E-36f) || fpclassify(sine) == FP_ZERO || fpclassify(aspect) == FP_ZERO)
	{
		return;
	}
	cotangent = cosf(radians) / sine;

	m[0][0] = cotangent / aspect;
	m[1][1] = cotangent;
	m[2][2] = -(zFar + zNear) / deltaZ;
	m[3][2] = -2.0f * zNear * zFar / deltaZ;
	pglMultMatrixf(&m[0][0]);
}

// -----------------+
// SetModelView     :
// -----------------+
void SetModelView(GLint w, GLint h)
{
	//GL_DBG_Printf("SetModelView(): %dx%d\n", (int)w, (int)h);

	// The screen textures need to be flushed if the width or height change so that they be remade for the correct size
	if (screen_width != w || screen_height != h)
		FlushScreenTextures();

	screen_width = w;
	screen_height = h;

	pglViewport(0, 0, w, h);
#ifdef GL_ACCUM_BUFFER_BIT
	pglClear(GL_ACCUM_BUFFER_BIT);
#endif

	pglMatrixMode(GL_PROJECTION);
	pglLoadIdentity();

	pglMatrixMode(GL_MODELVIEW);
	pglLoadIdentity();

	GLPerspective(fov, ASPECT_RATIO);

	// added for new coronas' code (without depth buffer)
	pglGetIntegerv(GL_VIEWPORT, viewport);
	pglGetFloatv(GL_PROJECTION_MATRIX, projMatrix);
}

// -----------------+
// SetStates        : Set permanent states
// -----------------+
void SetStates(void)
{
	pglEnable(GL_TEXTURE_2D);      // two-dimensional texturing
	pglTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	pglAlphaFunc(GL_NOTEQUAL, 0.0f);
	pglEnable(GL_BLEND);           // enable color blending

	pglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

	pglEnable(GL_DEPTH_TEST);    // check the depth buffer
	pglDepthMask(GL_TRUE);             // enable writing to depth buffer
	pglClearDepth(1.0f);
	pglDepthRange(0.0f, 1.0f);
	pglDepthFunc(GL_LEQUAL);

	// this set CurrentPolyFlags to the actual configuration
	CurrentPolyFlags = 0xffffffff;
	SetBlend(0);

	//tex_downloaded = (GLuint)-1;
	SetNoTexture();

	pglPolygonOffset(-1.0f, -1.0f);

	// bp : when no t&l :)
	pglLoadIdentity();
	pglScalef(1.0f, 1.0f, -1.0f);
	pglGetFloatv(GL_MODELVIEW_MATRIX, modelMatrix); // added for new coronas' code (without depth buffer)
}

// -----------------+
// Flush            : flush OpenGL textures
//                  : Clear list of downloaded mipmaps
// -----------------+
void Flush(void)
{
	//GL_DBG_Printf("HWR_Flush()\n");

	while (gr_cachehead)
	{
		// ceci n'est pas du tout necessaire vu que tu les a charger normalement et
		// donc il sont dans ta liste !
		if (gr_cachehead->downloaded)
			pglDeleteTextures(1, (GLuint *)&gr_cachehead->downloaded);
		gr_cachehead->downloaded = 0;
		gr_cachehead = gr_cachehead->nextmipmap;
	}
	gr_cachetail = gr_cachehead = NULL; //Hurdler: well, gr_cachehead is already NULL

	tex_downloaded = 0;
}


// -----------------+
// isExtAvailable   : Look if an OpenGL extension is available
// Returns          : true if extension available
// -----------------+
INT32 isExtAvailable(const char *extension, const GLubyte *start)
{
	GLubyte         *where, *terminator;

	if (!extension || !start) return 0;
	where = (GLubyte *) strchr(extension, ' ');
	if (where || *extension == '\0')
		return 0;

	for (;;)
	{
		where = (GLubyte *) strstr((const char *) start, extension);
		if (!where)
			break;
		terminator = where + strlen(extension);
		if (where == start || *(where - 1) == ' ')
			if (*terminator == ' ' || *terminator == '\0')
				return 1;
		start = terminator;
	}
	return 0;
}


// -----------------+
// Init             : Initialise the OpenGL interface API
// Returns          :
// -----------------+
EXPORT boolean HWRAPI(Init) (void)
{
	boolean result = LoadGL();
#ifdef _PS3
	if (result)
		PS3_SPUBatch_Init();
#endif
	return result;
}


// -----------------+
// ClearMipMapCache : Flush OpenGL textures from memory
// -----------------+
EXPORT void HWRAPI(ClearMipMapCache) (void)
{
	Flush();
}


// -----------------+
// ReadRect         : Read a rectangle region of the truecolor framebuffer
//                  : store pixels as 16bit 565 RGB
// Returns          : 16bit 565 RGB pixel array stored in dst_data
// -----------------+
EXPORT void HWRAPI(ReadRect) (INT32 x, INT32 y, INT32 width, INT32 height,
                                INT32 dst_stride, UINT16 * dst_data)
{
	INT32 i;
	//GL_DBG_Printf("ReadRect()\n");
	if (dst_stride == width*3)
	{
		GLubyte*top = (GLvoid*)dst_data, *bottom = top + dst_stride * (height - 1);
		GLubyte *row = malloc(dst_stride);
		if (!row) return;
		pglPixelStorei(GL_PACK_ALIGNMENT, 1);
		pglReadPixels(x, y, width, height, GL_RGB, GL_UNSIGNED_BYTE, dst_data);
		pglPixelStorei(GL_UNPACK_ALIGNMENT, 1);
		for(i = 0; i < height/2; i++)
		{
			memcpy(row, top, dst_stride);
			memcpy(top, bottom, dst_stride);
			memcpy(bottom, row, dst_stride);
			top += dst_stride;
			bottom -= dst_stride;
		}
		free(row);
	}
	else
	{
		INT32 j;
		GLubyte *image = malloc(width*height*3*sizeof (*image));
		if (!image) return;
		pglPixelStorei(GL_PACK_ALIGNMENT, 1);
		pglReadPixels(x, y, width, height, GL_RGB, GL_UNSIGNED_BYTE, image);
		pglPixelStorei(GL_UNPACK_ALIGNMENT, 1);
		for (i = height-1; i >= 0; i--)
		{
			for (j = 0; j < width; j++)
			{
				dst_data[(height-1-i)*width+j] =
				(UINT16)(
				                 ((image[(i*width+j)*3]>>3)<<11) |
				                 ((image[(i*width+j)*3+1]>>2)<<5) |
				                 ((image[(i*width+j)*3+2]>>3)));
			}
		}
		free(image);
	}
}


// -----------------+
// GClipRect        : Defines the 2D hardware clipping window
// -----------------+
EXPORT void HWRAPI(GClipRect) (INT32 minx, INT32 miny, INT32 maxx, INT32 maxy, float nearclip)
{
	//GL_DBG_Printf("GClipRect(%d, %d, %d, %d)\n", minx, miny, maxx, maxy);

	pglViewport(minx, screen_height-maxy, maxx-minx, maxy-miny);
	NEAR_CLIPPING_PLANE = nearclip;

	//pglScissor(minx, screen_height-maxy, maxx-minx, maxy-miny);
	pglMatrixMode(GL_PROJECTION);
	pglLoadIdentity();
	GLPerspective(fov, ASPECT_RATIO);
	pglMatrixMode(GL_MODELVIEW);

	// added for new coronas' code (without depth buffer)
	pglGetIntegerv(GL_VIEWPORT, viewport);
	pglGetFloatv(GL_PROJECTION_MATRIX, projMatrix);
}


// -----------------+
// ClearBuffer      : Clear the color/alpha/depth buffer(s)
// -----------------+
EXPORT void HWRAPI(ClearBuffer) (FBOOLEAN ColorMask,
                                    FBOOLEAN DepthMask,
                                    FRGBAFloat * ClearColor)
{
	//GL_DBG_Printf("ClearBuffer(%d)\n", alpha);
	GLbitfield ClearMask = 0;

	if (ColorMask)
	{
		if (ClearColor)
			pglClearColor(ClearColor->red,
			              ClearColor->green,
			              ClearColor->blue,
			              ClearColor->alpha);
		ClearMask |= GL_COLOR_BUFFER_BIT;
	}
	if (DepthMask)
	{
		pglClearDepth(1.0f);     //Hurdler: all that are permanen states
		pglDepthRange(0.0f, 1.0f);
		pglDepthFunc(GL_LEQUAL);
		ClearMask |= GL_DEPTH_BUFFER_BIT;
	}

	SetBlend(DepthMask ? PF_Occlude | CurrentPolyFlags : CurrentPolyFlags&~PF_Occlude);

	pglClear(ClearMask);
	pglEnableClientState(GL_VERTEX_ARRAY); // We always use this one
	pglEnableClientState(GL_TEXTURE_COORD_ARRAY); // And mostly this one, too
}


// -----------------+
// HWRAPI Draw2DLine: Render a 2D line
// -----------------+
EXPORT void HWRAPI(Draw2DLine) (F2DCoord * v1,
                                   F2DCoord * v2,
                                   RGBA_t Color)
{
	//GL_DBG_Printf("DrawLine(): %f %f, %f %f\n", v1->x, v1->y, v2->x, v2->y);
	GLfloat p[12];
	GLfloat dx, dy;
	GLfloat angle;

	// BP: we should reflect the new state in our variable
	//SetBlend(PF_Modulated|PF_NoTexture);

	pglDisable(GL_TEXTURE_2D);

	// This is the preferred, 'modern' way of rendering lines -- creating a polygon.
	if (fabsf(v2->x - v1->x) > FLT_EPSILON)
		angle = (float)atan((v2->y-v1->y)/(v2->x-v1->x));
	else
		angle = (float)N_PI_DEMI;
	dx = (float)sin(angle) / (float)screen_width;
	dy = (float)cos(angle) / (float)screen_height;

	p[0] = v1->x - dx;  p[1] = -(v1->y + dy); p[2] = 1;
	p[3] = v2->x - dx;  p[4] = -(v2->y + dy); p[5] = 1;
	p[6] = v2->x + dx;  p[7] = -(v2->y - dy); p[8] = 1;
	p[9] = v1->x + dx;  p[10] = -(v1->y - dy); p[11] = 1;

	pglDisableClientState(GL_TEXTURE_COORD_ARRAY);
	pglColor4ubv((GLubyte*)&Color.s);
	pglVertexPointer(3, GL_FLOAT, 0, p);
	pglDrawArrays(GL_TRIANGLE_FAN, 0, 4);

	pglEnableClientState(GL_TEXTURE_COORD_ARRAY);
	pglEnable(GL_TEXTURE_2D);
}

static void Clamp2D(GLenum pname)
{
	pglTexParameteri(GL_TEXTURE_2D, pname, GL_CLAMP); // fallback clamp
#ifdef GL_CLAMP_TO_EDGE
	pglTexParameteri(GL_TEXTURE_2D, pname, GL_CLAMP_TO_EDGE);
#endif
}


// -----------------+
// SetBlend         : Set render mode
// -----------------+
// PF_Masked - we could use an ALPHA_TEST of GL_EQUAL, and alpha ref of 0,
//             is it faster when pixels are discarded ?
EXPORT void HWRAPI(SetBlend) (FBITFIELD PolyFlags)
{
	FBITFIELD Xor;
	Xor = CurrentPolyFlags^PolyFlags;
	if (Xor & (PF_Blending|PF_RemoveYWrap|PF_ForceWrapX|PF_ForceWrapY|PF_Occlude|PF_NoTexture|PF_Modulated|PF_NoDepthTest|PF_Decal|PF_Invisible|PF_NoAlphaTest))
	{
		if (Xor&(PF_Blending)) // if blending mode must be changed
		{
			switch (PolyFlags & PF_Blending) {
				case PF_Translucent & PF_Blending:
					pglBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); // alpha = level of transparency
					pglAlphaFunc(GL_NOTEQUAL, 0.0f);
					break;
				case PF_Masked & PF_Blending:
					// Hurdler: does that mean lighting is only made by alpha src?
					// it sounds ok, but not for polygonsmooth
					pglBlendFunc(GL_SRC_ALPHA, GL_ZERO);                // 0 alpha = holes in texture
					pglAlphaFunc(GL_GREATER, 0.5f);
					break;
				case PF_Additive & PF_Blending:
					pglBlendFunc(GL_SRC_ALPHA, GL_ONE);                 // src * alpha + dest
					pglAlphaFunc(GL_NOTEQUAL, 0.0f);
					break;
				case PF_Environment & PF_Blending:
					pglBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
					pglAlphaFunc(GL_NOTEQUAL, 0.0f);
					break;
				case PF_Substractive & PF_Blending:
					// good for shadow
					// not really but what else ?
					pglBlendFunc(GL_ZERO, GL_ONE_MINUS_SRC_COLOR);
					pglAlphaFunc(GL_NOTEQUAL, 0.0f);
					break;
				case PF_Fog & PF_Fog:
					// Sryder: Fog
					// multiplies input colour by input alpha, and destination colour by input colour, then adds them
					pglBlendFunc(GL_SRC_ALPHA, GL_SRC_COLOR);
					pglAlphaFunc(GL_NOTEQUAL, 0.0f);
					break;
				default : // must be 0, otherwise it's an error
					// No blending
					pglBlendFunc(GL_ONE, GL_ZERO);   // the same as no blending
					pglAlphaFunc(GL_GREATER, 0.5f);
					break;
			}
		}
		if (Xor & PF_NoAlphaTest)
		{
			if (PolyFlags & PF_NoAlphaTest)
				pglDisable(GL_ALPHA_TEST);
			else
				pglEnable(GL_ALPHA_TEST);      // discard 0 alpha pixels (holes in texture)
		}

		if (Xor & PF_Decal)
		{
			if (PolyFlags & PF_Decal)
				pglEnable(GL_POLYGON_OFFSET_FILL);
			else
				pglDisable(GL_POLYGON_OFFSET_FILL);
		}
		if (Xor&PF_NoDepthTest)
		{
			if (PolyFlags & PF_NoDepthTest)
				pglDepthFunc(GL_ALWAYS); //pglDisable(GL_DEPTH_TEST);
			else
				pglDepthFunc(GL_LEQUAL); //pglEnable(GL_DEPTH_TEST);
		}

		if (Xor&PF_RemoveYWrap)
		{
			if (PolyFlags & PF_RemoveYWrap)
				Clamp2D(GL_TEXTURE_WRAP_T);
		}

		if (Xor&PF_ForceWrapX)
		{
			if (PolyFlags & PF_ForceWrapX)
				pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
		}

		if (Xor&PF_ForceWrapY)
		{
			if (PolyFlags & PF_ForceWrapY)
				pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
		}

		if (Xor&PF_Modulated)
		{
#if defined (__unix__) || defined (UNIXCOMMON)
			if (oglflags & GLF_NOTEXENV)
			{
				if (!(PolyFlags & PF_Modulated))
					pglColor4ubv(white);
			}
			else
#endif

			// mix texture colour with Surface->PolyColor
			if (PolyFlags & PF_Modulated)
				pglTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
			// colour from texture is unchanged before blending
			else
				pglTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		}

		if (Xor & PF_Occlude) // depth test but (no) depth write
		{
			if (PolyFlags&PF_Occlude)
				pglDepthMask(1);
			else
				pglDepthMask(0);
		}
		////Hurdler: not used if we don't define POLYSKY
		if (Xor & PF_Invisible)
		{
			if (PolyFlags&PF_Invisible)
				pglBlendFunc(GL_ZERO, GL_ONE);         // transparent blending
			else
			{   // big hack: (TODO: manage that better)
				// we test only for PF_Masked because PF_Invisible is only used
				// (for now) with it (yeah, that's crappy, sorry)
				if ((PolyFlags&PF_Blending)==PF_Masked)
					pglBlendFunc(GL_SRC_ALPHA, GL_ZERO);
			}
		}
		if (PolyFlags & PF_NoTexture)
			SetNoTexture();
	}
	CurrentPolyFlags = PolyFlags;
}


// -----------------+
// SetTexture       : The mipmap becomes the current texture source
// -----------------+
EXPORT void HWRAPI(SetTexture) (FTextureInfo *pTexInfo)
{
#ifdef _PS3
	PS3_Perf_Begin(PS3_PERF_GLTEX);
#endif
	if (!pTexInfo)
	{
		SetNoTexture();
#ifdef _PS3
		PS3_Perf_End(PS3_PERF_GLTEX);
#endif
		return;
	}
	else if (pTexInfo->downloaded)
	{
		if (pTexInfo->downloaded != tex_downloaded)
		{
			if (!gl_batching)
				pglBindTexture(GL_TEXTURE_2D, pTexInfo->downloaded);
			tex_downloaded = pTexInfo->downloaded;
		}
	}
	else
	{
		// Download a mipmap
#ifdef _PS3
		// A 16 MB static buffer would be loaded EBOOT memory for good; grow it on demand instead.
		static RGBA_t  *tex = NULL;
		static size_t   texcapacity = 0;
#else
		static RGBA_t   tex[2048*2048];
#endif
		const GLvoid   *ptex = tex;
		INT32             w, h;
		GLuint texnum = 0;

		pglGenTextures(1, &texnum);
		//GL_DBG_Printf("DownloadMipmap %d\n", (INT32)texnum, pTexInfo->grInfo.data);

		w = pTexInfo->width;
		h = pTexInfo->height;
#ifdef _PS3
		if ((size_t)w * (size_t)h > texcapacity)
		{
			RGBA_t *grown = realloc(tex, (size_t)w * (size_t)h * sizeof (*tex));
			if (!grown)
				I_Error("SetTexture: out of memory for a %dx%d texture", w, h);
			tex = grown;
			ps3_mem_charge_external((int64_t)(((size_t)w * (size_t)h - texcapacity) * sizeof (*tex)));
			texcapacity = (size_t)w * (size_t)h;
		}
		ptex = tex;
#endif

#ifdef USE_PALETTED_TEXTURE
		if (glColorTableEXT &&
			(pTexInfo->grInfo.format == GR_TEXFMT_P_8) &&
			!(pTexInfo->flags & TF_CHROMAKEYED))
		{
			// do nothing here.
			// Not a problem with MiniGL since we don't use paletted texture
		}
		else
#endif

		if ((pTexInfo->grInfo.format == GR_TEXFMT_P_8) ||
			(pTexInfo->grInfo.format == GR_TEXFMT_AP_88))
		{
			const GLubyte *pImgData = (const GLubyte *)pTexInfo->grInfo.data;
			INT32 i, j;

			for (j = 0; j < h; j++)
			{
				for (i = 0; i < w; i++)
				{
					if ((*pImgData == HWR_PATCHES_CHROMAKEY_COLORINDEX) &&
					    (pTexInfo->flags & TF_CHROMAKEYED))
					{
						tex[w*j+i].s.red   = 0;
						tex[w*j+i].s.green = 0;
						tex[w*j+i].s.blue  = 0;
						tex[w*j+i].s.alpha = 0;
						pTexInfo->flags |= TF_TRANSPARENT; // there is a hole in it
					}
					else
					{
						tex[w*j+i].s.red   = myPaletteData[*pImgData].s.red;
						tex[w*j+i].s.green = myPaletteData[*pImgData].s.green;
						tex[w*j+i].s.blue  = myPaletteData[*pImgData].s.blue;
						tex[w*j+i].s.alpha = myPaletteData[*pImgData].s.alpha;
					}

					pImgData++;

					if (pTexInfo->grInfo.format == GR_TEXFMT_AP_88)
					{
						if (!(pTexInfo->flags & TF_CHROMAKEYED))
							tex[w*j+i].s.alpha = *pImgData;
						pImgData++;
					}

				}
			}
		}
		else if (pTexInfo->grInfo.format == GR_RGBA)
		{
			// corona test : passed as ARGB 8888, which is not in glide formats
			// Hurdler: not used for coronas anymore, just for dynamic lighting
			ptex = pTexInfo->grInfo.data;
		}
		else if (pTexInfo->grInfo.format == GR_TEXFMT_ALPHA_INTENSITY_88)
		{
			const GLubyte *pImgData = (const GLubyte *)pTexInfo->grInfo.data;
			INT32 i, j;

			for (j = 0; j < h; j++)
			{
				for (i = 0; i < w; i++)
				{
					tex[w*j+i].s.red   = *pImgData;
					tex[w*j+i].s.green = *pImgData;
					tex[w*j+i].s.blue  = *pImgData;
					pImgData++;
					tex[w*j+i].s.alpha = *pImgData;
					pImgData++;
				}
			}
		}
		else if (pTexInfo->grInfo.format == GR_TEXFMT_ALPHA_8) // Used for fade masks
		{
			const GLubyte *pImgData = (const GLubyte *)pTexInfo->grInfo.data;
			INT32 i, j;

			for (j = 0; j < h; j++)
			{
				for (i = 0; i < w; i++)
				{
					tex[w*j+i].s.red   = 255; // 255 because the fade mask is modulated with the screen texture, so alpha affects it while the colours don't
					tex[w*j+i].s.green = 255;
					tex[w*j+i].s.blue  = 255;
					tex[w*j+i].s.alpha = *pImgData;
					pImgData++;
				}
			}
		}
		else
			GL_DBG_Printf("SetTexture(bad format) %ld\n", pTexInfo->grInfo.format);

		// the texture number was already generated by pglGenTextures
		pglBindTexture(GL_TEXTURE_2D, texnum);
		pTexInfo->downloaded = texnum;
		tex_downloaded = texnum;

		// disable texture filtering on any texture that has holes so there's no dumb borders or blending issues
		if (pTexInfo->flags & TF_TRANSPARENT)
		{
			pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
			pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		}
		else
		{
			pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag_filter);
			pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
		}

#ifdef USE_PALETTED_TEXTURE
			//Hurdler: not really supported and not tested recently
		if (glColorTableEXT &&
			(pTexInfo->grInfo.format == GR_TEXFMT_P_8) &&
			!(pTexInfo->flags & TF_CHROMAKEYED))
		{
			glColorTableEXT(GL_TEXTURE_2D, GL_RGB8, 256, GL_RGB, GL_UNSIGNED_BYTE, palette_tex);
			pglTexImage2D(GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, w, h, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, pTexInfo->grInfo.data);
		}
		else
#endif
		if (pTexInfo->grInfo.format == GR_TEXFMT_ALPHA_INTENSITY_88)
		{
			//pglTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, ptex);
			if (MipMap)
			{
				pgluBuild2DMipmaps(GL_TEXTURE_2D, GL_LUMINANCE_ALPHA, w, h, GL_RGBA, GL_UNSIGNED_BYTE, ptex);
#ifdef GL_TEXTURE_MIN_LOD
				pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD, 0);
#endif
#ifdef GL_TEXTURE_MAX_LOD
				if (pTexInfo->flags & TF_TRANSPARENT)
					pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, 0); // No mippmaps on transparent stuff
				else
					pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, 4);
#endif
				//pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_LINEAR_MIPMAP_LINEAR);
			}
			else
				pglTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, ptex);
		}
		else if (pTexInfo->grInfo.format == GR_TEXFMT_ALPHA_8)
		{
			//pglTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, ptex);
			if (MipMap)
			{
				pgluBuild2DMipmaps(GL_TEXTURE_2D, GL_ALPHA, w, h, GL_RGBA, GL_UNSIGNED_BYTE, ptex);
#ifdef GL_TEXTURE_MIN_LOD
				pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD, 0);
#endif
#ifdef GL_TEXTURE_MAX_LOD
				if (pTexInfo->flags & TF_TRANSPARENT)
					pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, 0); // No mippmaps on transparent stuff
				else
					pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, 4);
#endif
				//pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_LINEAR_MIPMAP_LINEAR);
			}
			else
				pglTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, ptex);
		}
		else
		{
			if (MipMap)
			{
				pgluBuild2DMipmaps(GL_TEXTURE_2D, textureformatGL, w, h, GL_RGBA, GL_UNSIGNED_BYTE, ptex);
				// Control the mipmap level of detail
#ifdef GL_TEXTURE_MIN_LOD
				pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD, 0); // the lower the number, the higer the detail
#endif
#ifdef GL_TEXTURE_MAX_LOD
				if (pTexInfo->flags & TF_TRANSPARENT)
					pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, 0); // No mippmaps on transparent stuff
				else
					pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, 5);
#endif
			}
			else
				pglTexImage2D(GL_TEXTURE_2D, 0, textureformatGL, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, ptex);
		}

		if (pTexInfo->flags & TF_WRAPX)
			pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
		else
			Clamp2D(GL_TEXTURE_WRAP_S);

		if (pTexInfo->flags & TF_WRAPY)
			pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
		else
			Clamp2D(GL_TEXTURE_WRAP_T);

		if (maximumAnisotropy)
			pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, anisotropic_filter);

		pTexInfo->nextmipmap = NULL;
		if (gr_cachetail)
		{ // insertion en fin de liste
			gr_cachetail->nextmipmap = pTexInfo;
			gr_cachetail = pTexInfo;
		}
		else // initialisation de la liste
			gr_cachetail = gr_cachehead =  pTexInfo;
	}
#ifdef _PS3
	PS3_Perf_End(PS3_PERF_GLTEX);
#endif
}

static void load_shaders(FSurfaceInfo *Surface, GLRGBAFloat *poly, GLRGBAFloat *tint, GLRGBAFloat *fade)
{
#ifdef GL_SHADERS
	if (gl_shadersenabled && pglUseProgram)
	{
		gl_shaderprogram_t *shader = &gl_shaderprograms[gl_currentshaderprogram];
		if (shader->program)
		{
			boolean custom = (gl_shaderprograms[gl_currentshaderprogram].custom);
			// 13062019
			// Check for fog
			//if (changed)
			{
				if (!custom)
				{
					if (gl_shaderprogramchanged)
					{
						pglUseProgram(gl_shaderprograms[gl_currentshaderprogram].program);
						gl_shaderprogramchanged = false;
					}
				}
				else	// always load custom shaders
				{
					if (gl_shaderprogramchanged)
					{
						pglUseProgram(gl_shaderprograms[gl_currentshaderprogram].program);
						gl_shaderprogramchanged = false;
					}
				}
			}

			// set uniforms
			{
				#define UNIFORM_1(uniform, a, function) \
					if (uniform != -1) \
						function (uniform, a);

				#define UNIFORM_2(uniform, a, b, function) \
					if (uniform != -1) \
						function (uniform, a, b);

				#define UNIFORM_3(uniform, a, b, c, function) \
					if (uniform != -1) \
						function (uniform, a, b, c);

				#define UNIFORM_4(uniform, a, b, c, d, function) \
					if (uniform != -1) \
						function (uniform, a, b, c, d);

				// polygon
				UNIFORM_4(shader->uniforms[gluniform_poly_color], poly->red, poly->green, poly->blue, poly->alpha, pglUniform4f);
				UNIFORM_4(shader->uniforms[gluniform_tint_color], tint->red, tint->green, tint->blue, tint->alpha, pglUniform4f);
				UNIFORM_4(shader->uniforms[gluniform_fade_color], fade->red, fade->green, fade->blue, fade->alpha, pglUniform4f);
				UNIFORM_1(shader->uniforms[gluniform_lighting], Surface->LightInfo.light_level, pglUniform1f);
				UNIFORM_1(shader->uniforms[gluniform_fade_start], Surface->LightInfo.fade_start, pglUniform1f);
				UNIFORM_1(shader->uniforms[gluniform_fade_end], Surface->LightInfo.fade_end, pglUniform1f);
				UNIFORM_1(shader->uniforms[gluniform_leveltime], ((float)leveltime) / TICRATE, pglUniform1f);

				#undef UNIFORM_1
				#undef UNIFORM_2
				#undef UNIFORM_3
				#undef UNIFORM_4
			}
		}
		else
			pglUseProgram(0);
	}
#endif
}

// unfinished draw call batching

// Note: could use realloc in the array reallocation code

typedef struct
{
	FSurfaceInfo surf;// surf also has its own polyflags for some reason, but it seems unused
	unsigned int vertsIndex;// location of verts in unsortedVertexArray
	FUINT numVerts;
	FBITFIELD polyFlags;
	GLuint texNum;
	GLuint shader;
} PolygonArrayEntry;

FOutVector* finalVertexArray = NULL;// contains subset of sorted vertices and texture coordinates to be sent to gpu
UINT32* finalVertexIndexArray = NULL;// contains indexes for glDrawElements, taking into account fan->triangles conversion
//     NOTE have this alloced as 3x finalVertexArray size
int finalVertexArrayAllocSize = 65536;
//GLubyte* colorArray = NULL;// contains color data to be sent to gpu, if needed
//int colorArrayAllocSize = 65536;
// not gonna use this for now, just sort by color and change state when it changes
// later maybe when using vertex attributes if it's needed

PolygonArrayEntry* polygonArray = NULL;// contains the polygon data from DrawPolygon, waiting to be processed
int polygonArraySize = 0;
unsigned int* polygonIndexArray = NULL;// contains sorting pointers for polygonArray
int polygonArrayAllocSize = 65536;

FOutVector* unsortedVertexArray = NULL;// contains unsorted vertices and texture coordinates from DrawPolygon
int unsortedVertexArraySize = 0;
int unsortedVertexArrayAllocSize = 65536;

#ifdef _PS3
// per-batch fan list for ps3gl_DrawFans, one entry per polygon
static uint32_t *ps3FanFirst = NULL;
static uint32_t *ps3FanCount = NULL;
static uint32_t ps3FanAlloc = 0;

// The batch arrays live outside the zone; keep the PS3 memory budget in step with their size.
static void PS3_ChargeBatchArrays(void)
{
	static size_t charged = 0;
	size_t size = (size_t)ps3FanAlloc * 2 * sizeof (uint32_t)
		+ (size_t)polygonArrayAllocSize * (sizeof (PolygonArrayEntry) + sizeof (unsigned int))
		+ (size_t)unsortedVertexArrayAllocSize * sizeof (FOutVector);

	ps3_mem_charge_external((int64_t)size - (int64_t)charged);
	charged = size;
}

// Polygons [0, ps3KeyOnlyCount) of this batch exist only as SPU key records.
static boolean ps3KeyOnly = false;
static int ps3KeyOnlyCount = 0;

// Polygons between two updates of the SPU, which converts them while the BSP walk goes on.
#define PS3_FEEDPOLYS 64
static boolean ps3Feed = false;
static uint32_t ps3FeedOutOff, ps3FeedOutCap;

static boolean PS3_StartFeed(void)
{
	uint64_t out_ea;

	return ps3gl_cring_open(&out_ea, &ps3FeedOutOff, &ps3FeedOutCap)
		&& PS3_SPUBatch_Begin((uint64_t)(uintptr_t)unsortedVertexArray, out_ea, ps3FeedOutCap,
			ps3FeedOutOff, ps3gl_BatchInitialColor(), PF_Modulated);
}

static void PS3_FeedBatch(void)
{
	ps3Feed = PS3_SPUBatch_Available((uint32_t)polygonArraySize)
		&& (PS3_SPUBatch_Streaming() || PS3_StartFeed());
	if (ps3Feed)
		PS3_SPUBatch_Feed((uint32_t)polygonArraySize, (uint32_t)unsortedVertexArraySize);
	else
		PS3_SPUBatch_Cancel();
}

static void PS3_PolyFromKey(const spubatch_key_t *key, PolygonArrayEntry *e)
{
	memset(&e->surf, 0, sizeof e->surf);
	e->surf.PolyColor.rgba = key->poly;
	e->surf.TintColor.rgba = key->tint;
	e->surf.FadeColor.rgba = key->fade;
	e->surf.LightInfo.light_level = key->light;
	e->surf.LightInfo.fade_start = key->fade_start;
	e->surf.LightInfo.fade_end = key->fade_end;
	e->vertsIndex = key->verts_index;
	e->numVerts = key->num_verts;
	e->polyFlags = key->flags;
	e->texNum = key->tex;
	e->shader = key->shader;
}

// The PPE batch path reads polygonArray; fill it from the keys before it runs.
static void PS3_RestoreKeyOnlyPolys(void)
{
	int i;
	for (i = 0; i < ps3KeyOnlyCount; i++)
		PS3_PolyFromKey(PS3_SPUBatch_Key((uint32_t)i), &polygonArray[i]);
	ps3KeyOnlyCount = 0;
}

// One-entry cache: polygons arrive in runs that share a texture.
static uint16_t PS3_TextureFlipBit(GLuint tex)
{
	static GLuint cached_tex = 0;
	static uint32_t cached_gen = 0xFFFFFFFFu;
	static uint16_t cached_bit = 0;
	if (tex != cached_tex || ps3gl_flip_gen != cached_gen)
	{
		cached_tex = tex;
		cached_gen = ps3gl_flip_gen;
		cached_bit = (uint16_t)(ps3gl_BatchTextureFlip(tex) ? 1u : 0u);
	}
	return cached_bit;
}
#endif

EXPORT void HWRAPI(StartBatching) (void)
{
	//CONS_Printf("StartBatching begin\n");
	// init arrays if that has not been done yet
#ifdef _PS3
	if (!unsortedVertexArray)
#else
	if (!finalVertexArray)
#endif
	{
#ifndef _PS3
		finalVertexArray = malloc(finalVertexArrayAllocSize * sizeof(FOutVector));
		finalVertexIndexArray = malloc(finalVertexArrayAllocSize * 3 * sizeof(UINT32));
#endif
		polygonArray = malloc(polygonArrayAllocSize * sizeof(PolygonArrayEntry));
		polygonIndexArray = malloc(polygonArrayAllocSize * sizeof(unsigned int));
		unsortedVertexArray = malloc(unsortedVertexArrayAllocSize * sizeof(FOutVector));
#ifdef _PS3
		ps3FanFirst = malloc(polygonArrayAllocSize * sizeof(uint32_t));
		ps3FanCount = malloc(polygonArrayAllocSize * sizeof(uint32_t));
		ps3FanAlloc = polygonArrayAllocSize;
		PS3_ChargeBatchArrays();
#endif
	}
#ifdef _PS3
	PS3_SPUBatch_Cancel();
	PS3_SPUBatch_Reserve((uint32_t)polygonArrayAllocSize);
	ps3KeyOnly = cv_ps3spubatch.value && gl_allowshaders && PS3_SPUBatch_Available(1);
	ps3KeyOnlyCount = 0;
	ps3Feed = ps3KeyOnly;
#endif
	// drawing functions will now collect the drawing data instead of passing it to opengl
	gl_batching = true;
	//CONS_Printf("StartBatching end\n");
}

static int comparePolygons(const void *p1, const void *p2)
{
	PolygonArrayEntry* poly1 = &polygonArray[*(const unsigned int*)p1];
	PolygonArrayEntry* poly2 = &polygonArray[*(const unsigned int*)p2];
	int diff;
	INT64 diff64;

	int shader1 = poly1->shader;
	int shader2 = poly2->shader;
	// make skywalls first in order
	if (poly1->polyFlags & PF_NoTexture)
		shader1 = -1;
	if (poly2->polyFlags & PF_NoTexture)
		shader2 = -1;
	diff = shader1 - shader2;
	if (diff != 0) return diff;

	diff = poly1->texNum - poly2->texNum;
	if (diff != 0) return diff;

	diff = poly1->polyFlags - poly2->polyFlags;
	if (diff != 0) return diff;

	diff64 = poly1->surf.PolyColor.rgba - poly2->surf.PolyColor.rgba;
	if (diff64 < 0) return -1; else if (diff64 > 0) return 1;
	diff64 = poly1->surf.TintColor.rgba - poly2->surf.TintColor.rgba;
	if (diff64 < 0) return -1; else if (diff64 > 0) return 1;
	diff64 = poly1->surf.FadeColor.rgba - poly2->surf.FadeColor.rgba;
	if (diff64 < 0) return -1; else if (diff64 > 0) return 1;

	diff = poly1->surf.LightInfo.light_level - poly2->surf.LightInfo.light_level;
	if (diff != 0) return diff;
	diff = poly1->surf.LightInfo.fade_start - poly2->surf.LightInfo.fade_start;
	if (diff != 0) return diff;
	diff = poly1->surf.LightInfo.fade_end - poly2->surf.LightInfo.fade_end;
	return diff;
}

static int comparePolygonsNoShaders(const void *p1, const void *p2)
{
	PolygonArrayEntry* poly1 = &polygonArray[*(const unsigned int*)p1];
	PolygonArrayEntry* poly2 = &polygonArray[*(const unsigned int*)p2];
	int diff;
	INT64 diff64;

	GLuint texNum1 = poly1->texNum;
	GLuint texNum2 = poly2->texNum;
	if (poly1->polyFlags & PF_NoTexture)
		texNum1 = 0;
	if (poly2->polyFlags & PF_NoTexture)
		texNum2 = 0;
	diff = texNum1 - texNum2;
	if (diff != 0) return diff;

	diff = poly1->polyFlags - poly2->polyFlags;
	if (diff != 0) return diff;

	diff64 = poly1->surf.PolyColor.rgba - poly2->surf.PolyColor.rgba;
	if (diff64 < 0) return -1; else if (diff64 > 0) return 1;

	return 0;
}

#ifdef _PS3
static boolean PS3_RenderBatchesSPU(int *sNumVerts, int *sNumCalls, int *sNumShaders,
	int *sNumTextures, int *sNumPolyFlags, int *sNumColors)
{
	uint32_t output_bound, out_io_off;
	const spubatch_status_t *status;
	const spubatch_record_t *records;
	const uint32_t *order;
	uint32_t record_count, r, expected_first = 0, index_base;
	int ok;
	GLuint currentShader, currentTexture;
	FBITFIELD currentPolyFlags;
	FSurfaceInfo currentSurfaceInfo;
	GLRGBAFloat firstPoly = {0,0,0,0};
	GLRGBAFloat firstTint = {0,0,0,0};
	GLRGBAFloat firstFade = {0,0,0,0};

	if (!PS3_SPUBatch_Available((uint32_t)polygonArraySize)
		|| unsortedVertexArraySize < 0)
		return false;
	if (ps3FanAlloc < (uint32_t)polygonArraySize)
	{
		uint32_t *first = malloc((size_t)polygonArraySize * sizeof(*first));
		uint32_t *count = malloc((size_t)polygonArraySize * sizeof(*count));
		if (!first || !count)
		{
			free(first);
			free(count);
			return false;
		}
		free(ps3FanFirst);
		free(ps3FanCount);
		ps3FanFirst = first;
		ps3FanCount = count;
		ps3FanAlloc = polygonArraySize;
		PS3_ChargeBatchArrays();
	}
	PS3_Perf_Begin(PS3_PERF_SPUWAIT);
	ok = (PS3_SPUBatch_Streaming() || PS3_StartFeed())
		&& PS3_SPUBatch_Finish((uint32_t)polygonArraySize, (uint32_t)unsortedVertexArraySize);
	PS3_Perf_End(PS3_PERF_SPUWAIT);
	if (!ok)
		return false;
	PS3_Perf_Count(PS3_PERF_CNT_SPU_JOBS, 1);
	status = PS3_SPUBatch_Status();
	records = PS3_SPUBatch_Records();
	order = PS3_SPUBatch_Order();
	record_count = status->num_records;
	output_bound = ps3FeedOutCap;
	out_io_off = ps3FeedOutOff;
	index_base = (status->vert_bytes_used + 127u) & ~127u;
	if (!records || !order || record_count > (uint32_t)polygonArraySize
		|| status->out_io_off != out_io_off || index_base > output_bound
		|| status->index_bytes_used > output_bound - index_base)
		return false;
	for (r = 0; r < record_count; r++)
	{
		const spubatch_record_t *record = &records[r];
		uint32_t i;
		if (!record->count || record->first != expected_first
			|| record->first > (uint32_t)polygonArraySize
			|| record->count > (uint32_t)polygonArraySize - record->first
			|| record->vert_count > 65535u
			|| (record->vb_off & 15u) || (record->ib_off & 127u)
			|| record->vb_off > status->vert_bytes_used
			|| (uint64_t)record->vb_off + (uint64_t)record->vert_count * 24u > status->vert_bytes_used
			|| record->ib_off < index_base
			|| (uint64_t)record->ib_off + (uint64_t)record->index_count * 2u
				> (uint64_t)index_base + status->index_bytes_used
			|| (uint64_t)out_io_off + record->vb_off > UINT32_MAX
			|| (uint64_t)out_io_off + record->ib_off > UINT32_MAX)
			return false;
		for (i = 0; i < record->count; i++)
			if (order[record->first + i] >= (uint32_t)polygonArraySize)
				return false;
		expected_first += record->count;
	}
	if (expected_first != (uint32_t)polygonArraySize)
		return false;
	ps3gl_cring_commit(index_base + status->index_bytes_used);

	for (r = 0; r < record_count; r++)
	{
		const spubatch_record_t *record = &records[r];
		uint32_t index = order[record->first];
		PolygonArrayEntry entry;
		GLuint nextShader;
		GLuint nextTexture;
		FBITFIELD nextPolyFlags;
		FSurfaceInfo nextSurfaceInfo;
		boolean changeShader = false;
		boolean changeTexture = false;
		boolean changePolyFlags = false;
		boolean changeSurfaceInfo = false;

		// Every polygon of an SPU batch has a key; polygonArray may not be filled.
		PS3_PolyFromKey(PS3_SPUBatch_Key(index), &entry);
		nextShader = entry.shader;
		nextTexture = entry.texNum;
		nextPolyFlags = entry.polyFlags;
		nextSurfaceInfo = entry.surf;
		if (nextPolyFlags & PF_NoTexture)
			nextTexture = 0;
		if (!r)
		{
			currentShader = nextShader;
			currentTexture = entry.texNum;
			currentPolyFlags = nextPolyFlags;
			currentSurfaceInfo = nextSurfaceInfo;
			gl_currentshaderprogram = currentShader;
			gl_shaderprogramchanged = true;
			if (currentPolyFlags & PF_Modulated)
			{
				firstPoly.red = byte2float[currentSurfaceInfo.PolyColor.s.red];
				firstPoly.green = byte2float[currentSurfaceInfo.PolyColor.s.green];
				firstPoly.blue = byte2float[currentSurfaceInfo.PolyColor.s.blue];
				firstPoly.alpha = byte2float[currentSurfaceInfo.PolyColor.s.alpha];
				pglColor4ubv((GLubyte*)&currentSurfaceInfo.PolyColor.s);
			}
			firstTint.red = byte2float[currentSurfaceInfo.TintColor.s.red];
			firstTint.green = byte2float[currentSurfaceInfo.TintColor.s.green];
			firstTint.blue = byte2float[currentSurfaceInfo.TintColor.s.blue];
			firstTint.alpha = byte2float[currentSurfaceInfo.TintColor.s.alpha];
			firstFade.red = byte2float[currentSurfaceInfo.FadeColor.s.red];
			firstFade.green = byte2float[currentSurfaceInfo.FadeColor.s.green];
			firstFade.blue = byte2float[currentSurfaceInfo.FadeColor.s.blue];
			firstFade.alpha = byte2float[currentSurfaceInfo.FadeColor.s.alpha];
			load_shaders(&currentSurfaceInfo, &firstPoly, &firstTint, &firstFade);
			if (currentPolyFlags & PF_NoTexture)
				currentTexture = 0;
			pglBindTexture(GL_TEXTURE_2D, currentTexture);
			tex_downloaded = currentTexture;
			SetBlend(currentPolyFlags);
		}
		else
		{
			if (currentShader != nextShader)
				changeShader = true;
			if (currentTexture != nextTexture)
				changeTexture = true;
			if (currentPolyFlags != nextPolyFlags)
				changePolyFlags = true;
			if (currentSurfaceInfo.PolyColor.rgba != nextSurfaceInfo.PolyColor.rgba
				|| currentSurfaceInfo.TintColor.rgba != nextSurfaceInfo.TintColor.rgba
				|| currentSurfaceInfo.FadeColor.rgba != nextSurfaceInfo.FadeColor.rgba
				|| currentSurfaceInfo.LightInfo.light_level != nextSurfaceInfo.LightInfo.light_level
				|| currentSurfaceInfo.LightInfo.fade_start != nextSurfaceInfo.LightInfo.fade_start
				|| currentSurfaceInfo.LightInfo.fade_end != nextSurfaceInfo.LightInfo.fade_end)
				changeSurfaceInfo = true;

			if (changeShader)
			{
				GLRGBAFloat poly = {0,0,0,0};
				GLRGBAFloat tint = {0,0,0,0};
				GLRGBAFloat fade = {0,0,0,0};
				gl_currentshaderprogram = nextShader;
				gl_shaderprogramchanged = true;
				if (nextPolyFlags & PF_Modulated)
				{
					poly.red = byte2float[nextSurfaceInfo.PolyColor.s.red];
					poly.green = byte2float[nextSurfaceInfo.PolyColor.s.green];
					poly.blue = byte2float[nextSurfaceInfo.PolyColor.s.blue];
					poly.alpha = byte2float[nextSurfaceInfo.PolyColor.s.alpha];
				}
				tint.red = byte2float[nextSurfaceInfo.TintColor.s.red];
				tint.green = byte2float[nextSurfaceInfo.TintColor.s.green];
				tint.blue = byte2float[nextSurfaceInfo.TintColor.s.blue];
				tint.alpha = byte2float[nextSurfaceInfo.TintColor.s.alpha];
				fade.red = byte2float[nextSurfaceInfo.FadeColor.s.red];
				fade.green = byte2float[nextSurfaceInfo.FadeColor.s.green];
				fade.blue = byte2float[nextSurfaceInfo.FadeColor.s.blue];
				fade.alpha = byte2float[nextSurfaceInfo.FadeColor.s.alpha];
				load_shaders(&nextSurfaceInfo, &poly, &tint, &fade);
				currentShader = nextShader;
				(*sNumShaders)++;
			}
			if (changeTexture)
			{
				pglBindTexture(GL_TEXTURE_2D, nextTexture);
				tex_downloaded = nextTexture;
				currentTexture = nextTexture;
				(*sNumTextures)++;
			}
			if (changePolyFlags)
			{
				SetBlend(nextPolyFlags);
				currentPolyFlags = nextPolyFlags;
				(*sNumPolyFlags)++;
			}
			if (changeSurfaceInfo)
			{
				GLRGBAFloat poly = {0,0,0,0};
				GLRGBAFloat tint = {0,0,0,0};
				GLRGBAFloat fade = {0,0,0,0};
				gl_shaderprogramchanged = false;
				if (nextPolyFlags & PF_Modulated)
				{
					poly.red = byte2float[nextSurfaceInfo.PolyColor.s.red];
					poly.green = byte2float[nextSurfaceInfo.PolyColor.s.green];
					poly.blue = byte2float[nextSurfaceInfo.PolyColor.s.blue];
					poly.alpha = byte2float[nextSurfaceInfo.PolyColor.s.alpha];
					pglColor4ubv((GLubyte*)&nextSurfaceInfo.PolyColor.s);
				}
				tint.red = byte2float[nextSurfaceInfo.TintColor.s.red];
				tint.green = byte2float[nextSurfaceInfo.TintColor.s.green];
				tint.blue = byte2float[nextSurfaceInfo.TintColor.s.blue];
				tint.alpha = byte2float[nextSurfaceInfo.TintColor.s.alpha];
				fade.red = byte2float[nextSurfaceInfo.FadeColor.s.red];
				fade.green = byte2float[nextSurfaceInfo.FadeColor.s.green];
				fade.blue = byte2float[nextSurfaceInfo.FadeColor.s.blue];
				fade.alpha = byte2float[nextSurfaceInfo.FadeColor.s.alpha];
				load_shaders(&nextSurfaceInfo, &poly, &tint, &fade);
				currentSurfaceInfo = nextSurfaceInfo;
				(*sNumColors)++;
			}
		}

		if (!ps3gl_DrawPrebuilt24(out_io_off + record->vb_off,
			out_io_off + record->ib_off, record->index_count))
		{
			uint32_t i, fan_verts = 0;
			for (i = 0; i < record->count; i++)
			{
				const spubatch_key_t *key = PS3_SPUBatch_Key(order[record->first + i]);
				ps3FanFirst[i] = key->verts_index;
				ps3FanCount[i] = key->num_verts;
				fan_verts += key->num_verts;
			}
			ps3gl_DrawFans(&unsortedVertexArray[0].x, sizeof(FOutVector), ps3FanFirst,
				ps3FanCount, record->count, fan_verts);
			PS3_Perf_Count(PS3_PERF_CNT_SPU_FALLBACKS, 1);
		}
		(*sNumCalls)++;
		*sNumVerts += record->index_count;
	}
	polygonArraySize = 0;
	unsortedVertexArraySize = 0;
	ps3KeyOnlyCount = 0;
	PS3_ChargeBatchArrays();
	return true;
}
#endif

// the parameters for this functions (numPolys etc.) are used to return rendering stats
EXPORT void HWRAPI(RenderBatches) (int *sNumPolys, int *sNumVerts, int *sNumCalls, int *sNumShaders, int *sNumTextures, int *sNumPolyFlags, int *sNumColors)
{
#ifndef _PS3
	int finalVertexWritePos = 0;// position in finalVertexArray
#endif
	int finalIndexWritePos = 0;// position in finalVertexIndexArray
#ifdef _PS3
	uint32_t numFans = 0;// fans collected for ps3gl_DrawFans
	uint32_t fanVerts = 0;// vertices covered by those fans
#endif

	int polygonReadPos = 0;// position in polygonIndexArray

	GLuint currentShader;
	GLuint currentTexture;
	FBITFIELD currentPolyFlags;
	FSurfaceInfo currentSurfaceInfo;

	GLRGBAFloat firstPoly = {0,0,0,0}; // may be misleading but this means first PolyColor
	GLRGBAFloat firstTint = {0,0,0,0};
	GLRGBAFloat firstFade = {0,0,0,0};

#ifndef _PS3
	boolean needRebind = false;
#endif

	int i;

	//CONS_Printf("RenderBatches\n");
	gl_batching = false;// no longer collecting batches
#ifdef _PS3
	ps3KeyOnly = false;
#endif
	if (!polygonArraySize)
	{
#ifdef _PS3
		ps3KeyOnlyCount = 0;
		PS3_SPUBatch_Cancel();
#endif
		*sNumPolys = *sNumCalls = *sNumShaders = *sNumTextures = *sNumPolyFlags = *sNumColors = 0;
		return;// nothing to draw
	}
	// init stats vars
	*sNumPolys = polygonArraySize;
	*sNumCalls = *sNumVerts = 0;
	*sNumShaders = *sNumTextures = *sNumPolyFlags = *sNumColors = 1;
#ifdef _PS3
	if (cv_ps3spubatch.value && gl_allowshaders)
	{
		if (PS3_SPUBatch_Available((uint32_t)polygonArraySize)
			&& PS3_RenderBatchesSPU(sNumVerts, sNumCalls, sNumShaders,
				sNumTextures, sNumPolyFlags, sNumColors))
			return;
		PS3_Perf_Count(PS3_PERF_CNT_SPU_FALLBACKS, 1);
	}
	PS3_SPUBatch_Cancel();
	PS3_RestoreKeyOnlyPolys();
#endif
	// init polygonIndexArray
	for (i = 0; i < polygonArraySize; i++)
	{
		polygonIndexArray[i] = i;
	}

	// sort polygons
	//CONS_Printf("qsort polys\n");
	//*sSortTime = I_GetTimeMicros();
#ifdef _PS3
	PS3_Perf_Begin(PS3_PERF_BATCHSORT);
#endif
	if (gl_allowshaders)
		qsort(polygonIndexArray, polygonArraySize, sizeof(unsigned int), comparePolygons);
	else
		qsort(polygonIndexArray, polygonArraySize, sizeof(unsigned int), comparePolygonsNoShaders);
#ifdef _PS3
	PS3_Perf_End(PS3_PERF_BATCHSORT);
#endif
	//*sSortTime = I_GetTimeMicros() - *sSortTime;
	//CONS_Printf("sort done\n");
	// sort order
	// 1. shader
	// 2. texture
	// 3. polyflags
	// 4. colors + light level
	// not sure about order of last 2, or if it even matters

	//*sDrawTime = I_GetTimeMicros();

	currentShader = polygonArray[polygonIndexArray[0]].shader;
	currentTexture = polygonArray[polygonIndexArray[0]].texNum;
	currentPolyFlags = polygonArray[polygonIndexArray[0]].polyFlags;
	currentSurfaceInfo = polygonArray[polygonIndexArray[0]].surf;
	// For now, will sort and track the colors. Vertex attributes could be used instead of uniforms
	// and a color array could replace the color calls.

	// set state for first batch
	//CONS_Printf("set first state\n");
	gl_currentshaderprogram = currentShader;
	gl_shaderprogramchanged = true;
	if (currentPolyFlags & PF_Modulated)
	{
		// Poly color
		firstPoly.red    = byte2float[currentSurfaceInfo.PolyColor.s.red];
		firstPoly.green  = byte2float[currentSurfaceInfo.PolyColor.s.green];
		firstPoly.blue   = byte2float[currentSurfaceInfo.PolyColor.s.blue];
		firstPoly.alpha  = byte2float[currentSurfaceInfo.PolyColor.s.alpha];
		pglColor4ubv((GLubyte*)&currentSurfaceInfo.PolyColor.s);
	}
	// Tint color
	firstTint.red   = byte2float[currentSurfaceInfo.TintColor.s.red];
	firstTint.green = byte2float[currentSurfaceInfo.TintColor.s.green];
	firstTint.blue  = byte2float[currentSurfaceInfo.TintColor.s.blue];
	firstTint.alpha = byte2float[currentSurfaceInfo.TintColor.s.alpha];
	// Fade color
	firstFade.red   = byte2float[currentSurfaceInfo.FadeColor.s.red];
	firstFade.green = byte2float[currentSurfaceInfo.FadeColor.s.green];
	firstFade.blue  = byte2float[currentSurfaceInfo.FadeColor.s.blue];
	firstFade.alpha = byte2float[currentSurfaceInfo.FadeColor.s.alpha];

	if (gl_allowshaders)
		load_shaders(&currentSurfaceInfo, &firstPoly, &firstTint, &firstFade);

	if (currentPolyFlags & PF_NoTexture)
		currentTexture = 0;
	pglBindTexture(GL_TEXTURE_2D, currentTexture);
	tex_downloaded = currentTexture;

	SetBlend(currentPolyFlags);

	//CONS_Printf("first pointers to ogl\n");
#ifndef _PS3
	pglVertexPointer(3, GL_FLOAT, sizeof(FOutVector), &finalVertexArray[0].x);
	pglTexCoordPointer(2, GL_FLOAT, sizeof(FOutVector), &finalVertexArray[0].s);
#endif

	while (1)// note: remember handling notexture polyflag as having texture number 0 (also in comparePolygons)
	{
#ifndef _PS3
		int firstIndex;
		int lastIndex;
#endif

		boolean stopFlag = false;
		boolean changeState = false;
		boolean changeShader = false;
		GLuint nextShader = 0U;
		boolean changeTexture = false;
		GLuint nextTexture = 0U;
		boolean changePolyFlags = false;
		FBITFIELD nextPolyFlags = 0U;
		boolean changeSurfaceInfo = false;
		FSurfaceInfo nextSurfaceInfo;

		//CONS_Printf("loop iter start\n");
		// new try:
		// write vertices
		// check for changes or end, otherwise go back to writing
			// changes will affect the next vars and the change bools
			// end could set flag for stopping
		// execute draw call
		// could check ending flag here
		// change states according to next vars and change bools, updating the current vars and reseting the bools
		// reset write pos
		// repeat loop

		int index = polygonIndexArray[polygonReadPos++];
		int numVerts = polygonArray[index].numVerts;
#ifdef _PS3
		// 16-bit indices in ps3gl_DrawFans: flush before the batch would pass 65535 vertices
		if (numFans && fanVerts + numVerts > 65535)
		{
			ps3gl_DrawFans(&unsortedVertexArray[0].x, sizeof(FOutVector), ps3FanFirst, ps3FanCount, numFans, fanVerts);
			(*sNumCalls)++;
			*sNumVerts += finalIndexWritePos;
			numFans = 0;
			fanVerts = 0;
			finalIndexWritePos = 0;
		}
		if (numFans == ps3FanAlloc)
		{
			uint32_t *new_first, *new_count;
			ps3FanAlloc *= 2;
			new_first = malloc(ps3FanAlloc * sizeof(uint32_t));
			new_count = malloc(ps3FanAlloc * sizeof(uint32_t));
			memcpy(new_first, ps3FanFirst, numFans * sizeof(uint32_t));
			memcpy(new_count, ps3FanCount, numFans * sizeof(uint32_t));
			free(ps3FanFirst);
			free(ps3FanCount);
			ps3FanFirst = new_first;
			ps3FanCount = new_count;
		}
		ps3FanFirst[numFans] = polygonArray[index].vertsIndex;
		ps3FanCount[numFans++] = numVerts;
		fanVerts += numVerts;
		finalIndexWritePos += numVerts >= 3 ? 3 * (numVerts - 2) : 0;
#else
		// before writing, check if there is enough room
		// using 'while' instead of 'if' here makes sure that there will *always* be enough room.
		// probably never will this loop run more than once though
		while (finalVertexWritePos + numVerts > finalVertexArrayAllocSize)
		{
			FOutVector* new_array;
			unsigned int* new_index_array;
			//CONS_Printf("final vert realloc\n");
			finalVertexArrayAllocSize *= 2;
			new_array = malloc(finalVertexArrayAllocSize * sizeof(FOutVector));
			memcpy(new_array, finalVertexArray, finalVertexWritePos * sizeof(FOutVector));
			free(finalVertexArray);
			finalVertexArray = new_array;
			// also increase size of index array, 3x of vertex array since
			// going from fans to triangles increases vertex count to 3x
			new_index_array = malloc(finalVertexArrayAllocSize * 3 * sizeof(UINT32));
			memcpy(new_index_array, finalVertexIndexArray, finalIndexWritePos * sizeof(UINT32));
			free(finalVertexIndexArray);
			finalVertexIndexArray = new_index_array;
			// if vertex buffers are reallocated then opengl needs to know too
			needRebind = true;
		}
		//CONS_Printf("write verts to final\n");
		// write the vertices of the polygon
		memcpy(&finalVertexArray[finalVertexWritePos], &unsortedVertexArray[polygonArray[index].vertsIndex],
			numVerts * sizeof(FOutVector));
		// write the indexes, pointing to the fan vertexes but in triangles format
		firstIndex = finalVertexWritePos;
		lastIndex = finalVertexWritePos + numVerts;
		finalVertexWritePos += 2;
		//CONS_Printf("write final vert indices\n");
		while (finalVertexWritePos < lastIndex)
		{
			finalVertexIndexArray[finalIndexWritePos++] = firstIndex;
			finalVertexIndexArray[finalIndexWritePos++] = finalVertexWritePos - 1;
			finalVertexIndexArray[finalIndexWritePos++] = finalVertexWritePos++;
		}
#endif

		if (polygonReadPos >= polygonArraySize)
		{
			stopFlag = true;
		}
		else
		{
			//CONS_Printf("state change check\n");
			// check if a state change is required, set the change bools and next vars
			int nextIndex = polygonIndexArray[polygonReadPos];
			nextShader = polygonArray[nextIndex].shader;
			nextTexture = polygonArray[nextIndex].texNum;
			nextPolyFlags = polygonArray[nextIndex].polyFlags;
			nextSurfaceInfo = polygonArray[nextIndex].surf;
			if (nextPolyFlags & PF_NoTexture)
				nextTexture = 0;
			if (currentShader != nextShader)
			{
				changeState = true;
				changeShader = true;
			}
			if (currentTexture != nextTexture)
			{
				changeState = true;
				changeTexture = true;
			}
			if (currentPolyFlags != nextPolyFlags)
			{
				changeState = true;
				changePolyFlags = true;
			}
			if (gl_allowshaders)
			{
				if (currentSurfaceInfo.PolyColor.rgba != nextSurfaceInfo.PolyColor.rgba ||
					currentSurfaceInfo.TintColor.rgba != nextSurfaceInfo.TintColor.rgba ||
					currentSurfaceInfo.FadeColor.rgba != nextSurfaceInfo.FadeColor.rgba ||
					currentSurfaceInfo.LightInfo.light_level != nextSurfaceInfo.LightInfo.light_level ||
					currentSurfaceInfo.LightInfo.fade_start != nextSurfaceInfo.LightInfo.fade_start ||
					currentSurfaceInfo.LightInfo.fade_end != nextSurfaceInfo.LightInfo.fade_end)
				{
					changeState = true;
					changeSurfaceInfo = true;
				}
			}
			else
			{
				if (currentSurfaceInfo.PolyColor.rgba != nextSurfaceInfo.PolyColor.rgba)
				{
					changeState = true;
					changeSurfaceInfo = true;
				}
			}
		}

		if (changeState || stopFlag)
		{
#ifndef _PS3
			if (needRebind)
			{
				//CONS_Printf("rebind\n");
				pglVertexPointer(3, GL_FLOAT, sizeof(FOutVector), &finalVertexArray[0].x);
				pglTexCoordPointer(2, GL_FLOAT, sizeof(FOutVector), &finalVertexArray[0].s);
				needRebind = false;
			}
#endif
			//CONS_Printf("exec draw call\n");
			// execute draw call
#ifdef _PS3
			ps3gl_DrawFans(&unsortedVertexArray[0].x, sizeof(FOutVector), ps3FanFirst, ps3FanCount, numFans, fanVerts);
			numFans = 0;
			fanVerts = 0;
#else
			pglDrawElements(GL_TRIANGLES, finalIndexWritePos, GL_UNSIGNED_INT, finalVertexIndexArray);
#endif
			//CONS_Printf("draw call done\n");
			// update stats
			(*sNumCalls)++;
			*sNumVerts += finalIndexWritePos;
			// reset write positions
#ifndef _PS3
			finalVertexWritePos = 0;
#endif
			finalIndexWritePos = 0;
		}
		else continue;

		// if we're here then either its time to stop or time to change state
		if (stopFlag) break;

		//CONS_Printf("state change\n");

		// change state according to change bools and next vars, update current vars and reset bools
		if (changeShader)
		{
			GLRGBAFloat poly = {0,0,0,0};
			GLRGBAFloat tint = {0,0,0,0};
			GLRGBAFloat fade = {0,0,0,0};
			gl_currentshaderprogram = nextShader;
			gl_shaderprogramchanged = true;
			if (nextPolyFlags & PF_Modulated)
			{
				// Poly color
				poly.red    = byte2float[nextSurfaceInfo.PolyColor.s.red];
				poly.green  = byte2float[nextSurfaceInfo.PolyColor.s.green];
				poly.blue   = byte2float[nextSurfaceInfo.PolyColor.s.blue];
				poly.alpha  = byte2float[nextSurfaceInfo.PolyColor.s.alpha];
			}
			// Tint color
			tint.red   = byte2float[nextSurfaceInfo.TintColor.s.red];
			tint.green = byte2float[nextSurfaceInfo.TintColor.s.green];
			tint.blue  = byte2float[nextSurfaceInfo.TintColor.s.blue];
			tint.alpha = byte2float[nextSurfaceInfo.TintColor.s.alpha];
			// Fade color
			fade.red   = byte2float[nextSurfaceInfo.FadeColor.s.red];
			fade.green = byte2float[nextSurfaceInfo.FadeColor.s.green];
			fade.blue  = byte2float[nextSurfaceInfo.FadeColor.s.blue];
			fade.alpha = byte2float[nextSurfaceInfo.FadeColor.s.alpha];

			load_shaders(&nextSurfaceInfo, &poly, &tint, &fade);
			currentShader = nextShader;
			changeShader = false;

			(*sNumShaders)++;
		}
		if (changeTexture)
		{
			// texture should be already ready for use from calls to SetTexture during batch collection
			pglBindTexture(GL_TEXTURE_2D, nextTexture);
			tex_downloaded = nextTexture;
			currentTexture = nextTexture;
			changeTexture = false;

			(*sNumTextures)++;
		}
		if (changePolyFlags)
		{
			SetBlend(nextPolyFlags);
			currentPolyFlags = nextPolyFlags;
			changePolyFlags = false;

			(*sNumPolyFlags)++;
		}
		if (changeSurfaceInfo)
		{
			GLRGBAFloat poly = {0,0,0,0};
			GLRGBAFloat tint = {0,0,0,0};
			GLRGBAFloat fade = {0,0,0,0};
			gl_shaderprogramchanged = false;
			if (nextPolyFlags & PF_Modulated)
			{
				// Poly color
				poly.red    = byte2float[nextSurfaceInfo.PolyColor.s.red];
				poly.green  = byte2float[nextSurfaceInfo.PolyColor.s.green];
				poly.blue   = byte2float[nextSurfaceInfo.PolyColor.s.blue];
				poly.alpha  = byte2float[nextSurfaceInfo.PolyColor.s.alpha];
				pglColor4ubv((GLubyte*)&nextSurfaceInfo.PolyColor.s);
			}
			if (gl_allowshaders)
			{
				// Tint color
				tint.red   = byte2float[nextSurfaceInfo.TintColor.s.red];
				tint.green = byte2float[nextSurfaceInfo.TintColor.s.green];
				tint.blue  = byte2float[nextSurfaceInfo.TintColor.s.blue];
				tint.alpha = byte2float[nextSurfaceInfo.TintColor.s.alpha];
				// Fade color
				fade.red   = byte2float[nextSurfaceInfo.FadeColor.s.red];
				fade.green = byte2float[nextSurfaceInfo.FadeColor.s.green];
				fade.blue  = byte2float[nextSurfaceInfo.FadeColor.s.blue];
				fade.alpha = byte2float[nextSurfaceInfo.FadeColor.s.alpha];

				load_shaders(&nextSurfaceInfo, &poly, &tint, &fade);
			}
			currentSurfaceInfo = nextSurfaceInfo;
			changeSurfaceInfo = false;

			(*sNumColors)++;
		}
		// and that should be it?
	}
	// reset the arrays (set sizes to 0)
	polygonArraySize = 0;
	unsortedVertexArraySize = 0;
#ifdef _PS3
	PS3_ChargeBatchArrays(); // the arrays may have grown during this batch
#endif

	//*sDrawTime = I_GetTimeMicros() - *sDrawTime;
}

// -----------------+
// DrawPolygon      : Render a polygon, set the texture, set render mode
// -----------------+
EXPORT void HWRAPI(DrawPolygon) (FSurfaceInfo *pSurf, FOutVector *pOutVerts, FUINT iNumPts, FBITFIELD PolyFlags)
{
#ifdef _PS3
	PS3_Perf_Begin(PS3_PERF_GLPOLY);
#endif
	if (gl_batching)
	{
		//CONS_Printf("Batched DrawPolygon\n");
		if (!pSurf)
			I_Error("Got a null FSurfaceInfo in batching");// nulls should only come in sky background pic drawing
		if (polygonArraySize == polygonArrayAllocSize)
		{
			PolygonArrayEntry* new_array;
			// ran out of space, make new array double the size
			polygonArrayAllocSize *= 2;
			new_array = malloc(polygonArrayAllocSize * sizeof(PolygonArrayEntry));
			memcpy(new_array, polygonArray, polygonArraySize * sizeof(PolygonArrayEntry));
			free(polygonArray);
			polygonArray = new_array;
			// also need to redo the index array, dont need to copy it though
			free(polygonIndexArray);
			polygonIndexArray = malloc(polygonArrayAllocSize * sizeof(unsigned int));
#ifdef _PS3
			PS3_SPUBatch_Reserve((uint32_t)polygonArrayAllocSize);
#endif
		}

		while (unsortedVertexArraySize + (int)iNumPts > unsortedVertexArrayAllocSize)
		{
			FOutVector* new_array;
			// need more space for vertices in unsortedVertexArray
#ifdef _PS3
			PS3_SPUBatch_Cancel(); // the SPU reads the old array; the next feed starts over
#endif
			unsortedVertexArrayAllocSize *= 2;
			new_array = malloc(unsortedVertexArrayAllocSize * sizeof(FOutVector));
			memcpy(new_array, unsortedVertexArray, unsortedVertexArraySize * sizeof(FOutVector));
			free(unsortedVertexArray);
			unsortedVertexArray = new_array;
		}

		// add the polygon data to the arrays
#ifdef _PS3
		{
			spubatch_key_t *key = PS3_SPUBatch_Key((uint32_t)polygonArraySize);
			// A key-only polygon must extend the key-only prefix; anything else also goes to polygonArray.
			if (!(key && ps3KeyOnly && ps3KeyOnlyCount == polygonArraySize && iNumPts <= 65535u))
			{
				polygonArray[polygonArraySize].surf = *pSurf;
				polygonArray[polygonArraySize].vertsIndex = unsortedVertexArraySize;
				polygonArray[polygonArraySize].numVerts = iNumPts;
				polygonArray[polygonArraySize].polyFlags = PolyFlags;
				polygonArray[polygonArraySize].texNum = tex_downloaded;
				polygonArray[polygonArraySize].shader = gl_currentshaderprogram;
			}
			else
				ps3KeyOnlyCount++;
			if (key)
			{
				key->shader_key = (PolyFlags & PF_NoTexture) ? -1 : (int32_t)gl_currentshaderprogram;
				key->shader = gl_currentshaderprogram;
				key->tex = (PolyFlags & PF_NoTexture) ? 0 : tex_downloaded;
				key->flags = PolyFlags;
				key->poly = pSurf->PolyColor.rgba;
				key->tint = pSurf->TintColor.rgba;
				key->fade = pSurf->FadeColor.rgba;
				key->light = (uint32_t)pSurf->LightInfo.light_level;
				key->fade_start = (uint32_t)pSurf->LightInfo.fade_start;
				key->fade_end = (uint32_t)pSurf->LightInfo.fade_end;
				key->verts_index = (uint32_t)unsortedVertexArraySize;
				key->num_verts = (uint16_t)iNumPts;
				key->bits = PS3_TextureFlipBit(key->tex);
				if (iNumPts > 65535u)
					key->bits |= SPUBATCH_KEY_INVALID_VERTS;
			}
		}
#else
		polygonArray[polygonArraySize].surf = *pSurf;
		polygonArray[polygonArraySize].vertsIndex = unsortedVertexArraySize;
		polygonArray[polygonArraySize].numVerts = iNumPts;
		polygonArray[polygonArraySize].polyFlags = PolyFlags;
		polygonArray[polygonArraySize].texNum = tex_downloaded;
		polygonArray[polygonArraySize].shader = gl_currentshaderprogram;
#endif
		polygonArraySize++;

		memcpy(&unsortedVertexArray[unsortedVertexArraySize], pOutVerts, iNumPts * sizeof(FOutVector));
		unsortedVertexArraySize += iNumPts;
#ifdef _PS3
		if (ps3Feed && polygonArraySize % PS3_FEEDPOLYS == 0)
			PS3_FeedBatch();
#endif
	}
	else
	{
		static GLRGBAFloat poly = {0,0,0,0};
		static GLRGBAFloat tint = {0,0,0,0};
		static GLRGBAFloat fade = {0,0,0,0};

		SetBlend(PolyFlags);    //TODO: inline (#pragma..)

		// PolyColor
		if (pSurf)
		{
			// If Modulated, mix the surface colour to the texture
			if (CurrentPolyFlags & PF_Modulated)
			{
				// Poly color
				poly.red    = byte2float[pSurf->PolyColor.s.red];
				poly.green  = byte2float[pSurf->PolyColor.s.green];
				poly.blue   = byte2float[pSurf->PolyColor.s.blue];
				poly.alpha  = byte2float[pSurf->PolyColor.s.alpha];

				pglColor4ubv((GLubyte*)&pSurf->PolyColor.s);
			}

			// Tint color
			tint.red   = byte2float[pSurf->TintColor.s.red];
			tint.green = byte2float[pSurf->TintColor.s.green];
			tint.blue  = byte2float[pSurf->TintColor.s.blue];
			tint.alpha = byte2float[pSurf->TintColor.s.alpha];

			// Fade color
			fade.red   = byte2float[pSurf->FadeColor.s.red];
			fade.green = byte2float[pSurf->FadeColor.s.green];
			fade.blue  = byte2float[pSurf->FadeColor.s.blue];
			fade.alpha = byte2float[pSurf->FadeColor.s.alpha];
		}

		load_shaders(pSurf, &poly, &tint, &fade);

		pglVertexPointer(3, GL_FLOAT, sizeof(FOutVector), &pOutVerts[0].x);
		pglTexCoordPointer(2, GL_FLOAT, sizeof(FOutVector), &pOutVerts[0].s);
		pglDrawArrays(GL_TRIANGLE_FAN, 0, iNumPts);

		if (PolyFlags & PF_RemoveYWrap)
			pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

		if (PolyFlags & PF_ForceWrapX)
			Clamp2D(GL_TEXTURE_WRAP_S);

		if (PolyFlags & PF_ForceWrapY)
			Clamp2D(GL_TEXTURE_WRAP_T);
	}
#ifdef _PS3
	PS3_Perf_End(PS3_PERF_GLPOLY);
#endif
}

#ifdef _PS3
// Quads with one surface as one draw, with the texture and shader already set. Not while batching.
void PS3_DrawQuads(FSurfaceInfo *pSurf, const FOutVector *verts, UINT32 numquads, FBITFIELD PolyFlags)
{
	static uint32_t first[512], count[512];
	GLRGBAFloat poly, tint, fade;
	UINT32 i;

	if (!numquads || numquads > 512)
		return;
	if (!count[0])
		for (i = 0; i < 512; i++)
		{
			first[i] = i * 4;
			count[i] = 4;
		}

	PS3_Perf_Begin(PS3_PERF_GLPOLY);
	SetBlend(PolyFlags);
	pglColor4ubv((GLubyte*)&pSurf->PolyColor.s);
	poly.red    = byte2float[pSurf->PolyColor.s.red];
	poly.green  = byte2float[pSurf->PolyColor.s.green];
	poly.blue   = byte2float[pSurf->PolyColor.s.blue];
	poly.alpha  = byte2float[pSurf->PolyColor.s.alpha];
	tint.red    = byte2float[pSurf->TintColor.s.red];
	tint.green  = byte2float[pSurf->TintColor.s.green];
	tint.blue   = byte2float[pSurf->TintColor.s.blue];
	tint.alpha  = byte2float[pSurf->TintColor.s.alpha];
	fade.red    = byte2float[pSurf->FadeColor.s.red];
	fade.green  = byte2float[pSurf->FadeColor.s.green];
	fade.blue   = byte2float[pSurf->FadeColor.s.blue];
	fade.alpha  = byte2float[pSurf->FadeColor.s.alpha];
	load_shaders(pSurf, &poly, &tint, &fade);
	ps3gl_DrawFans(&verts[0].x, sizeof(FOutVector), first, count, numquads, numquads * 4);
	PS3_Perf_End(PS3_PERF_GLPOLY);
}
#endif

// Sky dome code, taken/backported from SRB2

typedef struct vbo_vertex_s
{
	float x, y, z;
	float u, v;
	unsigned char r, g, b, a;
} vbo_vertex_t;

typedef struct
{
	int mode;
	int vertexcount;
	int vertexindex;
	int use_texture;
} GLSkyLoopDef;

typedef struct
{
	unsigned int id;
	int rows, columns;
	int loopcount;
	GLSkyLoopDef *loops;
	vbo_vertex_t *data;
} GLSkyVBO;

static const boolean gl_ext_arb_vertex_buffer_object = true;

#define NULL_VBO_VERTEX ((vbo_vertex_t*)NULL)
#define sky_vbo_x (gl_ext_arb_vertex_buffer_object ? &NULL_VBO_VERTEX->x : &vbo->data[0].x)
#define sky_vbo_u (gl_ext_arb_vertex_buffer_object ? &NULL_VBO_VERTEX->u : &vbo->data[0].u)
#define sky_vbo_r (gl_ext_arb_vertex_buffer_object ? &NULL_VBO_VERTEX->r : &vbo->data[0].r)

// The texture offset to be applied to the texture coordinates in SkyVertex().
static int rows, columns;
static signed char yflip;
static int texw, texh;
static boolean foglayer;
static float delta = 0.0f;

static int gl_sky_detail = 16;

static INT32 lasttex = -1;

#define MAP_COEFF 128.0f

static void SkyVertex(vbo_vertex_t *vbo, int r, int c)
{
	const float radians = (float)(M_PIl / 180.0f);
	const float scale = 10000.0f;
	const float maxSideAngle = 60.0f;

	float topAngle = (c / (float)columns * 360.0f);
	float sideAngle = (maxSideAngle * (rows - r) / rows);
	float height = (float)(sin(sideAngle * radians));
	float realRadius = (float)(scale * cos(sideAngle * radians));
	float x = (float)(realRadius * cos(topAngle * radians));
	float y = (!yflip) ? scale * height : -scale * height;
	float z = (float)(realRadius * sin(topAngle * radians));
	float timesRepeat = (4 * (256.0f / texw));
	if (fpclassify(timesRepeat) == FP_ZERO)
		timesRepeat = 1.0f;

	if (!foglayer)
	{
		vbo->r = 255;
		vbo->g = 255;
		vbo->b = 255;
		vbo->a = (r == 0 ? 0 : 255);

		// And the texture coordinates.
		//vbo->u = (-timesRepeat * c / (float)columns);
		vbo->u = (timesRepeat * c / (float)columns);// TEST
		if (!yflip)	// Flipped Y is for the lower hemisphere.
			vbo->v = (r / (float)rows) + 0.5f;
		else
			vbo->v = 1.0f + ((rows - r) / (float)rows) + 0.5f;
	}

	if (r != 4)
	{
		y += 300.0f;
	}

	// And finally the vertex.
	vbo->x = x;
	vbo->y = y + delta;
	vbo->z = z;
}

static GLSkyVBO sky_vbo;

static void gld_BuildSky(int row_count, int col_count)
{
	int c, r;
	vbo_vertex_t *vertex_p;
	int vertex_count = 2 * row_count * (col_count * 2 + 2) + col_count * 2;

	GLSkyVBO *vbo = &sky_vbo;

	if ((vbo->columns != col_count) || (vbo->rows != row_count))
	{
		free(vbo->loops);
		free(vbo->data);
		memset(vbo, 0, sizeof(&vbo));
	}

	if (!vbo->data)
	{
		memset(vbo, 0, sizeof(&vbo));
		vbo->loops = malloc((row_count * 2 + 2) * sizeof(vbo->loops[0]));
		// create vertex array
		vbo->data = malloc(vertex_count * sizeof(vbo->data[0]));
	}

	vbo->columns = col_count;
	vbo->rows = row_count;

	vertex_p = &vbo->data[0];
	vbo->loopcount = 0;

	for (yflip = 0; yflip < 2; yflip++)
	{
		vbo->loops[vbo->loopcount].mode = GL_TRIANGLE_FAN;
		vbo->loops[vbo->loopcount].vertexindex = vertex_p - &vbo->data[0];
		vbo->loops[vbo->loopcount].vertexcount = col_count;
		vbo->loops[vbo->loopcount].use_texture = false;
		vbo->loopcount++;

		delta = 0.0f;
		foglayer = true;
		for (c = 0; c < col_count; c++)
		{
			SkyVertex(vertex_p, 1, c);
			vertex_p->r = 255;
			vertex_p->g = 255;
			vertex_p->b = 255;
			vertex_p->a = 255;
			vertex_p++;
		}
		foglayer = false;

		delta = (yflip ? 5.0f : -5.0f) / MAP_COEFF;

		for (r = 0; r < row_count; r++)
		{
			vbo->loops[vbo->loopcount].mode = GL_TRIANGLE_STRIP;
			vbo->loops[vbo->loopcount].vertexindex = vertex_p - &vbo->data[0];
			vbo->loops[vbo->loopcount].vertexcount = 2 * col_count + 2;
			vbo->loops[vbo->loopcount].use_texture = true;
			vbo->loopcount++;

			for (c = 0; c <= col_count; c++)
			{
				SkyVertex(vertex_p++, r + (yflip ? 1 : 0), (c ? c : 0));
				SkyVertex(vertex_p++, r + (yflip ? 0 : 1), (c ? c : 0));
			}
		}
	}
}

//-----------------------------------------------------------------------------
//
//
//
//-----------------------------------------------------------------------------

static void RenderDome(INT32 skytexture)
{
	int i, j;
	int vbosize;
	GLSkyVBO *vbo = &sky_vbo;

	rows = 4;
	columns = 4 * gl_sky_detail;

	vbosize = 2 * rows * (columns * 2 + 2) + columns * 2;

	// Build the sky dome! Yes!
	if (lasttex != skytexture)
	{
		// delete VBO when already exists
		if (gl_ext_arb_vertex_buffer_object)
		{
			if (vbo->id)
				pglDeleteBuffers(1, &vbo->id);
		}

		lasttex = skytexture;
		gld_BuildSky(rows, columns);

		if (gl_ext_arb_vertex_buffer_object)
		{
			// generate a new VBO and get the associated ID
			pglGenBuffers(1, &vbo->id);

			// bind VBO in order to use
			pglBindBuffer(GL_ARRAY_BUFFER, vbo->id);

			// upload data to VBO
			pglBufferData(GL_ARRAY_BUFFER, vbosize * sizeof(vbo->data[0]), vbo->data, GL_STATIC_DRAW);
		}
	}

	// bind VBO in order to use
	if (gl_ext_arb_vertex_buffer_object)
		pglBindBuffer(GL_ARRAY_BUFFER, vbo->id);

	// activate and specify pointers to arrays
	pglVertexPointer(3, GL_FLOAT, sizeof(vbo->data[0]), sky_vbo_x);
	pglTexCoordPointer(2, GL_FLOAT, sizeof(vbo->data[0]), sky_vbo_u);
	pglColorPointer(4, GL_UNSIGNED_BYTE, sizeof(vbo->data[0]), sky_vbo_r);

	// activate color arrays
	pglEnableClientState(GL_COLOR_ARRAY);

	// set transforms
	pglScalef(1.0f, (float)texh / 230.0f, 1.0f);
	pglRotatef(270.0f, 0.0f, 1.0f, 0.0f);

	for (j = 0; j < 2; j++)
	{
		for (i = 0; i < vbo->loopcount; i++)
		{
			GLSkyLoopDef *loop = &vbo->loops[i];

			if (j == 0 ? loop->use_texture : !loop->use_texture)
				continue;

			pglDrawArrays(loop->mode, loop->vertexindex, loop->vertexcount);
		}
	}

	pglScalef(1.0f, 1.0f, 1.0f);
	pglColor4ubv(white);

	// bind with 0, so, switch back to normal pointer operation
	if (gl_ext_arb_vertex_buffer_object)
		pglBindBuffer(GL_ARRAY_BUFFER, 0);

	// deactivate color array
	pglDisableClientState(GL_COLOR_ARRAY);
}

EXPORT void HWRAPI(RenderSkyDome) (INT32 tex, INT32 texture_width, INT32 texture_height, FTransform transform)
{
	SetBlend(PF_Translucent|PF_NoDepthTest|PF_Modulated);
	SetTransform(&transform);
	texw = texture_width;
	texh = texture_height;
	RenderDome(tex);
	SetBlend(0);
}

// ==========================================================================
//
// ==========================================================================
EXPORT void HWRAPI(SetSpecialState) (hwdspecialstate_t IdState, INT32 Value)
{
	switch (IdState)
	{
		case HWD_SET_SHADERS:
			switch (Value)
			{
				case 1:
					gl_allowshaders = true;
					break;
				default:
					gl_allowshaders = false;
					break;
			}
			break;

		case HWD_SET_TEXTUREFILTERMODE:
			switch (Value)
			{
				case HWD_SET_TEXTUREFILTER_TRILINEAR:
					min_filter = GL_LINEAR_MIPMAP_LINEAR;
					mag_filter = GL_LINEAR;
					MipMap = GL_TRUE;
					break;
				case HWD_SET_TEXTUREFILTER_BILINEAR:
					min_filter = mag_filter = GL_LINEAR;
					MipMap = GL_FALSE;
					break;
				case HWD_SET_TEXTUREFILTER_POINTSAMPLED:
					min_filter = mag_filter = GL_NEAREST;
					MipMap = GL_FALSE;
					break;
				case HWD_SET_TEXTUREFILTER_MIXED1:
					min_filter = GL_NEAREST;
					mag_filter = GL_LINEAR;
					MipMap = GL_FALSE;
					break;
				case HWD_SET_TEXTUREFILTER_MIXED2:
					min_filter = GL_LINEAR;
					mag_filter = GL_NEAREST;
					MipMap = GL_FALSE;
					break;
				case HWD_SET_TEXTUREFILTER_MIXED3:
					min_filter = GL_LINEAR_MIPMAP_LINEAR;
					mag_filter = GL_NEAREST;
					MipMap = GL_TRUE;
					break;
				default:
					mag_filter = GL_LINEAR;
					min_filter = GL_NEAREST;
			}
			if (!pgluBuild2DMipmaps)
			{
				MipMap = GL_FALSE;
				min_filter = GL_LINEAR;
			}
			Flush(); //??? if we want to change filter mode by texture, remove this
			break;

		case HWD_SET_TEXTUREANISOTROPICMODE:
			anisotropic_filter = min(Value,maximumAnisotropy);
			if (maximumAnisotropy)
				Flush(); //??? if we want to change filter mode by texture, remove this
			break;

		default:
			break;
	}
}

static float *vertBuffer = NULL;
static float *normBuffer = NULL;
static size_t lerpBufferSize = 0;
static short *vertTinyBuffer = NULL;
static char *normTinyBuffer = NULL;
static size_t lerpTinyBufferSize = 0;

// Static temporary buffer for doing frame interpolation
// 'size' is the vertex size
static void AllocLerpBuffer(size_t size)
{
	if (lerpBufferSize >= size)
		return;

	if (vertBuffer != NULL)
		free(vertBuffer);

	if (normBuffer != NULL)
		free(normBuffer);

	lerpBufferSize = size;
	vertBuffer = malloc(lerpBufferSize);
	normBuffer = malloc(lerpBufferSize);
}

// Static temporary buffer for doing frame interpolation
// 'size' is the vertex size
static void AllocLerpTinyBuffer(size_t size)
{
	if (lerpTinyBufferSize >= size)
		return;

	if (vertTinyBuffer != NULL)
		free(vertTinyBuffer);

	if (normTinyBuffer != NULL)
		free(normTinyBuffer);

	lerpTinyBufferSize = size;
	vertTinyBuffer = malloc(lerpTinyBufferSize);
	normTinyBuffer = malloc(lerpTinyBufferSize / 2);
}

#ifndef GL_STATIC_DRAW
#define GL_STATIC_DRAW 0x88E4
#endif

#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER 0x8892
#endif

static void CreateModelVBO(mesh_t *mesh, mdlframe_t *frame)
{
	int bufferSize = sizeof(vbo64_t)*mesh->numTriangles * 3;
	vbo64_t *buffer = (vbo64_t*)malloc(bufferSize);
	vbo64_t *bufPtr = buffer;

	float *vertPtr = frame->vertices;
	float *normPtr = frame->normals;
	float *tanPtr = frame->tangents;
	float *uvPtr = mesh->uvs;
	float *lightPtr = mesh->lightuvs;
	char *colorPtr = frame->colors;

	int i;
	for (i = 0; i < mesh->numTriangles * 3; i++)
	{
		bufPtr->x = *vertPtr++;
		bufPtr->y = *vertPtr++;
		bufPtr->z = *vertPtr++;

		bufPtr->nx = *normPtr++;
		bufPtr->ny = *normPtr++;
		bufPtr->nz = *normPtr++;

		bufPtr->s0 = *uvPtr++;
		bufPtr->t0 = *uvPtr++;

		if (tanPtr != NULL)
		{
			bufPtr->tan0 = *tanPtr++;
			bufPtr->tan1 = *tanPtr++;
			bufPtr->tan2 = *tanPtr++;
		}

		if (lightPtr != NULL)
		{
			bufPtr->s1 = *lightPtr++;
			bufPtr->t1 = *lightPtr++;
		}

		if (colorPtr)
		{
			bufPtr->r = *colorPtr++;
			bufPtr->g = *colorPtr++;
			bufPtr->b = *colorPtr++;
			bufPtr->a = *colorPtr++;
		}
		else
		{
			bufPtr->r = 255;
			bufPtr->g = 255;
			bufPtr->b = 255;
			bufPtr->a = 255;
		}

		bufPtr++;
	}

	pglGenBuffers(1, &frame->vboID);
	pglBindBuffer(GL_ARRAY_BUFFER, frame->vboID);
	pglBufferData(GL_ARRAY_BUFFER, bufferSize, buffer, GL_STATIC_DRAW);
	free(buffer);

	// Don't leave the array buffer bound to the model,
	// since this is called mid-frame
	pglBindBuffer(GL_ARRAY_BUFFER, 0);
}

static void CreateModelVBOTiny(mesh_t *mesh, tinyframe_t *frame)
{
	int bufferSize = sizeof(vbotiny_t)*mesh->numTriangles * 3;
	vbotiny_t *buffer = (vbotiny_t*)malloc(bufferSize);
	vbotiny_t *bufPtr = buffer;

	short *vertPtr = frame->vertices;
	char *normPtr = frame->normals;
	float *uvPtr = mesh->uvs;
	char *tanPtr = frame->tangents;

	int i;
	for (i = 0; i < mesh->numVertices; i++)
	{
		bufPtr->x = *vertPtr++;
		bufPtr->y = *vertPtr++;
		bufPtr->z = *vertPtr++;

		bufPtr->nx = *normPtr++;
		bufPtr->ny = *normPtr++;
		bufPtr->nz = *normPtr++;

		bufPtr->s0 = *uvPtr++;
		bufPtr->t0 = *uvPtr++;

		if (tanPtr)
		{
			bufPtr->tanx = *tanPtr++;
			bufPtr->tany = *tanPtr++;
			bufPtr->tanz = *tanPtr++;
		}

		bufPtr++;
	}

	pglGenBuffers(1, &frame->vboID);
	pglBindBuffer(GL_ARRAY_BUFFER, frame->vboID);
	pglBufferData(GL_ARRAY_BUFFER, bufferSize, buffer, GL_STATIC_DRAW);
	free(buffer);

	// Don't leave the array buffer bound to the model,
	// since this is called mid-frame
	pglBindBuffer(GL_ARRAY_BUFFER, 0);
}

#ifdef _PS3
// ps3gl VRAM handles per mesh; uv and index buffers are shared by all frames of the mesh.
typedef struct
{
	const mesh_t *mesh;
	uint32_t uv;
	uint32_t idx;
} ps3ModelMesh_t;

#define PS3_MODEL_MESH_MAX 2048
static ps3ModelMesh_t ps3ModelMeshes[PS3_MODEL_MESH_MAX];
static uint32_t ps3NumModelMeshes = 0;

static ps3ModelMesh_t *PS3FindModelMesh(const mesh_t *mesh)
{
	uint32_t k;
	for (k = 0; k < ps3NumModelMeshes; k++)
	{
		if (ps3ModelMeshes[k].mesh == mesh)
			return &ps3ModelMeshes[k];
	}
	return NULL;
}

static void PS3ClearModelMesh(const mesh_t *mesh)
{
	ps3ModelMesh_t *entry = PS3FindModelMesh(mesh);
	if (entry)
		*entry = ps3ModelMeshes[--ps3NumModelMeshes];
}

static void PS3ClearFrameHandles(mesh_t *mesh)
{
	int j;
	for (j = 0; j < mesh->numFrames; j++)
	{
		if (mesh->frames)
			mesh->frames[j].vboID = 0;
		if (mesh->tinyframes)
			mesh->tinyframes[j].vboID = 0;
	}
}

// Any failed upload leaves the mesh unmapped with vboIDs 0, so DrawModelEx uses the CPU path.
static void CreateModelMeshVBOsPS3(mesh_t *mesh)
{
	boolean tiny = (mesh->tinyframes != NULL);
	int nverts = tiny ? mesh->numVertices : mesh->numTriangles * 3;
	int j, k;
	uint32_t uv, idx = 0;
	float *tmp;

	PS3ClearModelMesh(mesh);
	PS3ClearFrameHandles(mesh);

	if (ps3NumModelMeshes >= PS3_MODEL_MESH_MAX || !mesh->uvs)
		return;
	if (tiny ? !mesh->indices : !mesh->frames)
		return;
	// Non-indexed draw reads numTriangles * 3 vertices, which the frame arrays must cover
	if (!tiny && mesh->numVertices < mesh->numTriangles * 3)
		return;

	uv = ps3gl_ModelUpload(mesh->uvs, nverts * 2 * sizeof(float));
	if (uv == 0)
		return;
	if (tiny)
	{
		idx = ps3gl_ModelUpload(mesh->indices, mesh->numTriangles * 3 * sizeof(unsigned short));
		if (idx == 0)
			return;
	}

	tmp = (float*)malloc(nverts * 4 * sizeof(float));
	if (!tmp)
		return;

	for (j = 0; j < mesh->numFrames; j++)
	{
		uint32_t handle;

		for (k = 0; k < nverts; k++)
		{
			float *dst = &tmp[k * 4];
			if (tiny)
			{
				short *src = &mesh->tinyframes[j].vertices[k * 3];
				dst[0] = (float)src[0];
				dst[1] = (float)src[1];
				dst[2] = (float)src[2];
			}
			else
			{
				float *src = &mesh->frames[j].vertices[k * 3];
				dst[0] = src[0];
				dst[1] = src[1];
				dst[2] = src[2];
			}
			dst[3] = 1.0f;
		}

		handle = ps3gl_ModelUpload(tmp, nverts * 4 * sizeof(float));
		if (handle == 0)
			break;

		if (tiny)
			mesh->tinyframes[j].vboID = handle;
		else
			mesh->frames[j].vboID = handle;
	}

	free(tmp);

	if (j < mesh->numFrames)
	{
		PS3ClearFrameHandles(mesh);
		return;
	}

	ps3ModelMeshes[ps3NumModelMeshes].mesh = mesh;
	ps3ModelMeshes[ps3NumModelMeshes].uv = uv;
	ps3ModelMeshes[ps3NumModelMeshes].idx = idx;
	ps3NumModelMeshes++;
}

// Returns false when the mesh is not in VRAM, so the caller runs the CPU path.
static boolean DrawModelMeshPS3(mesh_t *mesh, boolean tiny, INT32 frameIndex, INT32 nextFrameIndex, float pol)
{
	const ps3ModelMesh_t *entry = PS3FindModelMesh(mesh);
	uint32_t pos0, pos1;

	if (!entry)
		return false;

	if (tiny)
	{
		tinyframe_t *frame = &mesh->tinyframes[frameIndex % mesh->numFrames];
		tinyframe_t *nextframe = NULL;

		if (nextFrameIndex != -1)
			nextframe = &mesh->tinyframes[nextFrameIndex % mesh->numFrames];

		if (!frame->vboID || (nextframe && !nextframe->vboID))
			return false;

		pos0 = frame->vboID;
		pos1 = (nextframe && fpclassify(pol) != FP_ZERO) ? nextframe->vboID : pos0;
	}
	else
	{
		mdlframe_t *frame = &mesh->frames[frameIndex % mesh->numFrames];
		mdlframe_t *nextframe = NULL;

		if (nextFrameIndex != -1)
			nextframe = &mesh->frames[nextFrameIndex % mesh->numFrames];

		if (!frame->vboID || (nextframe && !nextframe->vboID))
			return false;

		pos0 = frame->vboID;
		pos1 = (nextframe && fpclassify(pol) != FP_ZERO) ? nextframe->vboID : pos0;
	}

	return ps3gl_DrawModelMesh(pos0, pos1, entry->uv, entry->idx, mesh->numTriangles * 3,
		(pos1 != pos0) ? pol : 0.0f) != 0;
}
#endif

EXPORT void HWRAPI(CreateModelVBOs) (model_t *model)
{
	int i;
#ifdef _PS3
	for (i = 0; i < model->numMeshes; i++)
		CreateModelMeshVBOsPS3(&model->meshes[i]);
	return;
#endif
	for (i = 0; i < model->numMeshes; i++)
	{
		mesh_t *mesh = &model->meshes[i];

		if (mesh->frames)
		{
			int j;
			for (j = 0; j < model->meshes[i].numFrames; j++)
			{
				mdlframe_t *frame = &mesh->frames[j];
				if (frame->vboID)
					pglDeleteBuffers(1, &frame->vboID);
				frame->vboID = 0;
				CreateModelVBO(mesh, frame);
			}
		}
		else if (mesh->tinyframes)
		{
			int j;
			for (j = 0; j < model->meshes[i].numFrames; j++)
			{
				tinyframe_t *frame = &mesh->tinyframes[j];
				if (frame->vboID)
					pglDeleteBuffers(1, &frame->vboID);
				frame->vboID = 0;
				CreateModelVBOTiny(mesh, frame);
			}
		}
	}
}

#define BUFFER_OFFSET(i) ((char*)(i))

static void DrawModelEx(model_t *model, INT32 frameIndex, float duration, float tics, INT32 nextFrameIndex, FTransform *pos, float scale, UINT8 flipped, FSurfaceInfo *Surface)
{
	static GLRGBAFloat poly = {0,0,0,0};
	static GLRGBAFloat tint = {0,0,0,0};
	static GLRGBAFloat fade = {0,0,0,0};

	float pol = 0.0f;
	float scalex, scaley, scalez;

	boolean useTinyFrames;

	int i;

	// Affect input model scaling
	scale *= 0.5f;
	scalex = scale;
	scaley = scale;
	scalez = scale;

	if (duration > 0.0 && tics >= 0.0) // don't interpolate if instantaneous or infinite in length
	{
		float newtime = (duration - tics); // + 1;

		pol = newtime / duration;

		if (pol > 1.0f)
			pol = 1.0f;

		if (pol < 0.0f)
			pol = 0.0f;
	}

	poly.red    = byte2float[Surface->PolyColor.s.red];
	poly.green  = byte2float[Surface->PolyColor.s.green];
	poly.blue   = byte2float[Surface->PolyColor.s.blue];
	poly.alpha  = byte2float[Surface->PolyColor.s.alpha];

	if (poly.alpha < 1)
		SetBlend(PF_Translucent|PF_Modulated);
	else
		SetBlend(PF_Masked|PF_Modulated|PF_Occlude);

	pglColor4ubv((GLubyte*)&Surface->PolyColor.s);

	tint.red    = byte2float[Surface->TintColor.s.red];
	tint.green  = byte2float[Surface->TintColor.s.green];
	tint.blue   = byte2float[Surface->TintColor.s.blue];
	tint.alpha  = byte2float[Surface->TintColor.s.alpha];

	fade.red   = byte2float[Surface->FadeColor.s.red];
	fade.green = byte2float[Surface->FadeColor.s.green];
	fade.blue  = byte2float[Surface->FadeColor.s.blue];
	fade.alpha = byte2float[Surface->FadeColor.s.alpha];

	load_shaders(Surface, &poly, &tint, &fade);

	pglEnable(GL_CULL_FACE);
	pglEnable(GL_NORMALIZE);

#ifdef USE_FTRANSFORM_MIRROR
	// flipped is if the object is flipped
	// pos->flip is if the screen is flipped vertically
	// pos->mirror is if the screen is flipped horizontally
	// XOR all the flips together to figure out what culling to use!
	{
		boolean reversecull = (flipped ^ pos->flip ^ pos->mirror);
		if (reversecull)
			pglCullFace(GL_FRONT);
		else
			pglCullFace(GL_BACK);
	}
#else
	// pos->flip is if the screen is flipped too
	if (flipped != pos->flip) // If either are active, but not both, invert the model's culling
		pglCullFace(GL_FRONT);
	else
		pglCullFace(GL_BACK);
#endif

	pglPushMatrix(); // should be the same as glLoadIdentity
	pglTranslatef(pos->x, pos->z, pos->y);
	if (flipped)
		scaley = -scaley;
#ifdef USE_FTRANSFORM_ANGLEZ
	pglRotatef(pos->anglez, 0.0f, 0.0f, -1.0f); // rotate by slope from Kart
#endif
	pglRotatef(pos->anglex, -1.0f, 0.0f, 0.0f);
	pglRotatef(pos->angley, 0.0f, -1.0f, 0.0f);

	pglScalef(scalex, scaley, scalez);

	useTinyFrames = model->meshes[0].tinyframes != NULL;

	if (useTinyFrames)
		pglScalef(1 / 64.0f, 1 / 64.0f, 1 / 64.0f);

	pglEnableClientState(GL_NORMAL_ARRAY);

	for (i = 0; i < model->numMeshes; i++)
	{
		mesh_t *mesh = &model->meshes[i];

#ifdef _PS3
		if (DrawModelMeshPS3(mesh, useTinyFrames, frameIndex, nextFrameIndex, pol))
			continue;
#endif

		if (useTinyFrames)
		{
			tinyframe_t *frame = &mesh->tinyframes[frameIndex % mesh->numFrames];
			tinyframe_t *nextframe = NULL;

			if (nextFrameIndex != -1)
				nextframe = &mesh->tinyframes[nextFrameIndex % mesh->numFrames];

			if (!nextframe || fpclassify(pol) == FP_ZERO)
			{
#ifdef _PS3
				pglVertexPointer(3, GL_SHORT, 0, frame->vertices);
				pglNormalPointer(GL_BYTE, 0, frame->normals);
				pglTexCoordPointer(2, GL_FLOAT, 0, mesh->uvs);
				pglDrawElements(GL_TRIANGLES, mesh->numTriangles * 3, GL_UNSIGNED_SHORT, mesh->indices);
#else
				pglBindBuffer(GL_ARRAY_BUFFER, frame->vboID);
				pglVertexPointer(3, GL_SHORT, sizeof(vbotiny_t), BUFFER_OFFSET(0));
				pglNormalPointer(GL_BYTE, sizeof(vbotiny_t), BUFFER_OFFSET(sizeof(short)*3));
				pglTexCoordPointer(2, GL_FLOAT, sizeof(vbotiny_t), BUFFER_OFFSET(sizeof(short) * 3 + sizeof(char) * 6));
				pglDrawElements(GL_TRIANGLES, mesh->numTriangles * 3, GL_UNSIGNED_SHORT, mesh->indices);
				pglBindBuffer(GL_ARRAY_BUFFER, 0);
#endif
			}
			else
			{
				short *vertPtr;
				char *normPtr;
				int j = 0;

				// Dangit, I soooo want to do this in a GLSL shader...
				AllocLerpTinyBuffer(mesh->numVertices * sizeof(short) * 3);
				vertPtr = vertTinyBuffer;
				normPtr = normTinyBuffer;

				for (j = 0; j < mesh->numVertices * 3; j++)
				{
					// Interpolate
					*vertPtr++ = (short)(frame->vertices[j] + (pol * (nextframe->vertices[j] - frame->vertices[j])));
					*normPtr++ = (char)(frame->normals[j] + (pol * (nextframe->normals[j] - frame->normals[j])));
				}

				pglVertexPointer(3, GL_SHORT, 0, vertTinyBuffer);
				pglNormalPointer(GL_BYTE, 0, normTinyBuffer);
				pglTexCoordPointer(2, GL_FLOAT, 0, mesh->uvs);
				pglDrawElements(GL_TRIANGLES, mesh->numTriangles * 3, GL_UNSIGNED_SHORT, mesh->indices);
			}
		}
		else
		{
			mdlframe_t *frame = &mesh->frames[frameIndex % mesh->numFrames];
			mdlframe_t *nextframe = NULL;

			if (nextFrameIndex != -1)
				nextframe = &mesh->frames[nextFrameIndex % mesh->numFrames];

			if (!nextframe || fpclassify(pol) == FP_ZERO)
			{
#ifdef _PS3
				pglVertexPointer(3, GL_FLOAT, 0, frame->vertices);
				pglNormalPointer(GL_FLOAT, 0, frame->normals);
				pglTexCoordPointer(2, GL_FLOAT, 0, mesh->uvs);
				pglDrawArrays(GL_TRIANGLES, 0, mesh->numTriangles * 3);
#else
				// Zoom! Take advantage of just shoving the entire arrays to the GPU.
				pglBindBuffer(GL_ARRAY_BUFFER, frame->vboID);
				pglVertexPointer(3, GL_FLOAT, sizeof(vbo64_t), BUFFER_OFFSET(0));
				pglNormalPointer(GL_FLOAT, sizeof(vbo64_t), BUFFER_OFFSET(sizeof(float) * 3));
				pglTexCoordPointer(2, GL_FLOAT, sizeof(vbo64_t), BUFFER_OFFSET(sizeof(float) * 6));

				pglDrawArrays(GL_TRIANGLES, 0, mesh->numTriangles * 3);
				pglBindBuffer(GL_ARRAY_BUFFER, 0);
#endif
			}
			else
			{
				float *vertPtr;
				float *normPtr;
				int j = 0;

				// Dangit, I soooo want to do this in a GLSL shader...
				AllocLerpBuffer(mesh->numVertices * sizeof(float) * 3);
				vertPtr = vertBuffer;
				normPtr = normBuffer;

				for (j = 0; j < mesh->numVertices * 3; j++)
				{
					// Interpolate
					*vertPtr++ = frame->vertices[j] + (pol * (nextframe->vertices[j] - frame->vertices[j]));
					*normPtr++ = frame->normals[j] + (pol * (nextframe->normals[j] - frame->normals[j]));
				}

				pglVertexPointer(3, GL_FLOAT, 0, vertBuffer);
				pglNormalPointer(GL_FLOAT, 0, normBuffer);
				pglTexCoordPointer(2, GL_FLOAT, 0, mesh->uvs);
				pglDrawArrays(GL_TRIANGLES, 0, mesh->numVertices);
			}
		}
	}

	pglDisableClientState(GL_NORMAL_ARRAY);

	pglPopMatrix(); // should be the same as glLoadIdentity
	pglDisable(GL_CULL_FACE);
	pglDisable(GL_NORMALIZE);
}

// -----------------+
// HWRAPI DrawModel : Draw a model
// -----------------+
EXPORT void HWRAPI(DrawModel) (model_t *model, INT32 frameIndex, float duration, float tics, INT32 nextFrameIndex, FTransform *pos, float scale, UINT8 flipped, FSurfaceInfo *Surface)
{
	DrawModelEx(model, frameIndex, duration, tics, nextFrameIndex, pos, scale, flipped, Surface);
}

// -----------------+
// SetTransform     :
// -----------------+
EXPORT void HWRAPI(SetTransform) (FTransform *stransform)
{
	static boolean special_splitscreen;
	GLdouble used_fov;
	boolean shearing = false;
	pglLoadIdentity();
	if (stransform)
	{
		used_fov = stransform->fovxangle;
		shearing = stransform->shearing;
		// keep a trace of the transformation for md2
		memcpy(&md2_transform, stransform, sizeof (md2_transform));

#ifdef USE_FTRANSFORM_MIRROR
		// mirroring from Kart
		if (stransform->mirror)
			pglScalef(-stransform->scalex, stransform->scaley, -stransform->scalez);
		else
#endif
		if (stransform->flip)
			pglScalef(stransform->scalex, -stransform->scaley, -stransform->scalez);
		else
			pglScalef(stransform->scalex, stransform->scaley, -stransform->scalez);

		pglMatrixMode(GL_MODELVIEW);
		pglRotatef(stransform->anglex, 1.0f, 0.0f, 0.0f);
		pglRotatef(stransform->angley+270.0f, 0.0f, 1.0f, 0.0f);
		pglTranslatef(-stransform->x, -stransform->z, -stransform->y);

		special_splitscreen = (stransform->splitscreen == 1);
	}
	else
	{
		//Hurdler: is "fov" correct?
		used_fov = fov;
		pglScalef(1.0f, 1.0f, -1.0f);
	}

	pglMatrixMode(GL_PROJECTION);
	pglLoadIdentity();

	// jimita 14042019
	// Simulate Software's y-shearing
	// https://zdoom.org/wiki/Y-shearing
	if (shearing)
	{
		float dy = FIXED_TO_FLOAT(AIMINGTODY(stransform->viewaiming)) * 2; //screen_width/BASEVIDWIDTH;
		pglTranslatef(0.0f, -dy/BASEVIDHEIGHT, 0.0f);
	}

	if (special_splitscreen)
	{
		used_fov = atan(tan(used_fov*M_PIl/360)*0.8)*360/M_PIl;
		GLPerspective((GLfloat)used_fov, 2*ASPECT_RATIO);
	}
	else
		GLPerspective((GLfloat)used_fov, ASPECT_RATIO);
	pglGetFloatv(GL_PROJECTION_MATRIX, projMatrix); // added for new coronas' code (without depth buffer)
	pglMatrixMode(GL_MODELVIEW);

	pglGetFloatv(GL_MODELVIEW_MATRIX, modelMatrix); // added for new coronas' code (without depth buffer)
#ifdef _PS3
	ps3gl_Set2DMode(stransform == NULL);
#endif
}

EXPORT INT32  HWRAPI(GetTextureUsed) (void)
{
	FTextureInfo*   tmp = gr_cachehead;
	INT32             res = 0;

	while (tmp)
	{
		res += tmp->height*tmp->width*(screen_depth/8);
		tmp = tmp->nextmipmap;
	}
	return res;
}

EXPORT void HWRAPI(PostImgRedraw) (float points[SCREENVERTS][SCREENVERTS][2])
{
	INT32 x, y;
	float float_x, float_y, float_nextx, float_nexty;
	float xfix, yfix;
	INT32 texsize = 2048;

	const float blackBack[16] =
	{
		-16.0f, -16.0f, 6.0f,
		-16.0f, 16.0f, 6.0f,
		16.0f, 16.0f, 6.0f,
		16.0f, -16.0f, 6.0f
	};

	// Use a power of two texture
	if(screen_width <= 1024)
		texsize = 1024;
	if(screen_width <= 512)
		texsize = 512;

	// X/Y stretch fix for all resolutions(!)
	xfix = (float)(SCREENTEX_W(texsize))/((float)((screen_width)/(float)(SCREENVERTS-1)));
	yfix = (float)(SCREENTEX_H(texsize))/((float)((screen_height)/(float)(SCREENVERTS-1)));

	pglDisable(GL_DEPTH_TEST);
	pglDisable(GL_BLEND);

	// Draw a black square behind the screen texture,
	// so nothing shows through the edges
	pglColor4ubv(white);

	pglVertexPointer(3, GL_FLOAT, 0, blackBack);
	pglDrawArrays(GL_TRIANGLE_FAN, 0, 4);

	pglEnableClientState(GL_TEXTURE_COORD_ARRAY);
	for(x=0;x<SCREENVERTS-1;x++)
	{
		for(y=0;y<SCREENVERTS-1;y++)
		{
			float stCoords[8];
			float vertCoords[12];

			// Used for texture coordinates
			// Annoying magic numbers to scale the square texture to
			// a non-square screen..
			float_x = (float)(x/(xfix));
			float_y = (float)(y/(yfix));
			float_nextx = (float)(x+1)/(xfix);
			float_nexty = (float)(y+1)/(yfix);

			stCoords[0] = float_x;
			stCoords[1] = float_y;
			stCoords[2] = float_x;
			stCoords[3] = float_nexty;
			stCoords[4] = float_nextx;
			stCoords[5] = float_nexty;
			stCoords[6] = float_nextx;
			stCoords[7] = float_y;

			pglTexCoordPointer(2, GL_FLOAT, 0, stCoords);

			vertCoords[0] = points[x][y][0];
			vertCoords[1] = points[x][y][1];
			vertCoords[2] = 4.4f;
			vertCoords[3] = points[x][y + 1][0];
			vertCoords[4] = points[x][y + 1][1];
			vertCoords[5] = 4.4f;
			vertCoords[6] = points[x + 1][y + 1][0];
			vertCoords[7] = points[x + 1][y + 1][1];
			vertCoords[8] = 4.4f;
			vertCoords[9] = points[x + 1][y][0];
			vertCoords[10] = points[x + 1][y][1];
			vertCoords[11] = 4.4f;

			pglVertexPointer(3, GL_FLOAT, 0, vertCoords);

			pglDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		}
	}

	pglEnable(GL_DEPTH_TEST);
	pglEnable(GL_BLEND);
}

// Sryder:	This needs to be called whenever the screen changes resolution in order to reset the screen textures to use
//			a new size
EXPORT void HWRAPI(FlushScreenTextures) (void)
{
	pglDeleteTextures(1, &screentexture);
	pglDeleteTextures(1, &startScreenWipe);
	pglDeleteTextures(1, &endScreenWipe);
	pglDeleteTextures(1, &finalScreenTexture);

	screentexture = 0;
	startScreenWipe = 0;
	endScreenWipe = 0;
	finalScreenTexture = 0;
}

// Create Screen to fade from
EXPORT void HWRAPI(StartScreenWipe) (void)
{
	INT32 texsize = 2048;
	boolean firstTime = (startScreenWipe == 0);

	// Use a power of two texture, dammit
	if(screen_width <= 512)
		texsize = 512;
	else if(screen_width <= 1024)
		texsize = 1024;

	// Create screen texture
	if (firstTime)
		pglGenTextures(1, &startScreenWipe);
	pglBindTexture(GL_TEXTURE_2D, startScreenWipe);
#ifdef _PS3
	// The new back buffer holds an old frame; SDL redraws the last one into it after each swap.
	ps3gl_ReadBuffer(GL_FRONT);
#endif

	if (firstTime)
	{
		pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		Clamp2D(GL_TEXTURE_WRAP_S);
		Clamp2D(GL_TEXTURE_WRAP_T);
		pglCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 0, 0, SCREENTEX_W(texsize), SCREENTEX_H(texsize), 0);
	}
	else
		pglCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, SCREENTEX_W(texsize), SCREENTEX_H(texsize));
#ifdef _PS3
	ps3gl_ReadBuffer(GL_BACK);
#endif

	tex_downloaded = startScreenWipe;
}

// Create Screen to fade to
EXPORT void HWRAPI(EndScreenWipe)(void)
{
	INT32 texsize = 2048;
	boolean firstTime = (endScreenWipe == 0);

	// Use a power of two texture, dammit
	if(screen_width <= 512)
		texsize = 512;
	else if(screen_width <= 1024)
		texsize = 1024;

	// Create screen texture
	if (firstTime)
		pglGenTextures(1, &endScreenWipe);
	pglBindTexture(GL_TEXTURE_2D, endScreenWipe);

	if (firstTime)
	{
		pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		Clamp2D(GL_TEXTURE_WRAP_S);
		Clamp2D(GL_TEXTURE_WRAP_T);
		pglCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 0, 0, SCREENTEX_W(texsize), SCREENTEX_H(texsize), 0);
	}
	else
		pglCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, SCREENTEX_W(texsize), SCREENTEX_H(texsize));

	tex_downloaded = endScreenWipe;
}

// Draw the last scene under the intermission
EXPORT void HWRAPI(DrawIntermissionBG)(void)
{
	float xfix, yfix;
	INT32 texsize = 2048;

	const float screenVerts[12] =
	{
		-1.0f, -1.0f, 1.0f,
		-1.0f, 1.0f, 1.0f,
		1.0f, 1.0f, 1.0f,
		1.0f, -1.0f, 1.0f
	};

	float fix[8];

	if(screen_width <= 1024)
		texsize = 1024;
	if(screen_width <= 512)
		texsize = 512;

	xfix = 1/((float)(SCREENTEX_W(texsize))/((float)((screen_width))));
	yfix = 1/((float)(SCREENTEX_H(texsize))/((float)((screen_height))));

	fix[0] = 0.0f;
	fix[1] = 0.0f;
	fix[2] = 0.0f;
	fix[3] = yfix;
	fix[4] = xfix;
	fix[5] = yfix;
	fix[6] = xfix;
	fix[7] = 0.0f;

	pglClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
	pglBindTexture(GL_TEXTURE_2D, screentexture);
	pglColor4ubv(white);
	pglTexCoordPointer(2, GL_FLOAT, 0, fix);
	pglVertexPointer(3, GL_FLOAT, 0, screenVerts);
	pglDrawArrays(GL_TRIANGLE_FAN, 0, 4);

	tex_downloaded = screentexture;
}

// Do screen fades!
EXPORT void HWRAPI(DoScreenWipe)(void)
{
	INT32 texsize = 2048;
	float xfix, yfix;

	INT32 fademaskdownloaded = tex_downloaded; // the fade mask that has been set

	const float screenVerts[12] =
	{
		-1.0f, -1.0f, 1.0f,
		-1.0f, 1.0f, 1.0f,
		1.0f, 1.0f, 1.0f,
		1.0f, -1.0f, 1.0f
	};

	float fix[8];

	const float defaultST[8] =
	{
		0.0f, 1.0f,
		0.0f, 0.0f,
		1.0f, 0.0f,
		1.0f, 1.0f
	};

	// Use a power of two texture, dammit
	if(screen_width <= 1024)
		texsize = 1024;
	if(screen_width <= 512)
		texsize = 512;

	xfix = 1/((float)(SCREENTEX_W(texsize))/((float)((screen_width))));
	yfix = 1/((float)(SCREENTEX_H(texsize))/((float)((screen_height))));

	fix[0] = 0.0f;
	fix[1] = 0.0f;
	fix[2] = 0.0f;
	fix[3] = yfix;
	fix[4] = xfix;
	fix[5] = yfix;
	fix[6] = xfix;
	fix[7] = 0.0f;

	pglClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);

	SetBlend(PF_Modulated|PF_NoDepthTest);
	pglEnable(GL_TEXTURE_2D);

	// Draw the original screen
	pglBindTexture(GL_TEXTURE_2D, startScreenWipe);
	pglColor4ubv(white);
	pglTexCoordPointer(2, GL_FLOAT, 0, fix);
	pglVertexPointer(3, GL_FLOAT, 0, screenVerts);
	pglDrawArrays(GL_TRIANGLE_FAN, 0, 4);

	SetBlend(PF_Modulated|PF_Translucent|PF_NoDepthTest);

	// Draw the end screen that fades in
	pglActiveTexture(GL_TEXTURE0);
	pglEnable(GL_TEXTURE_2D);
	pglBindTexture(GL_TEXTURE_2D, endScreenWipe);
	pglTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);

	pglActiveTexture(GL_TEXTURE1);
	pglEnable(GL_TEXTURE_2D);
	pglBindTexture(GL_TEXTURE_2D, fademaskdownloaded);

	pglTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	pglClientActiveTexture(GL_TEXTURE0);
	pglTexCoordPointer(2, GL_FLOAT, 0, fix);
	pglVertexPointer(3, GL_FLOAT, 0, screenVerts);
	pglClientActiveTexture(GL_TEXTURE1);
	pglEnableClientState(GL_TEXTURE_COORD_ARRAY);
	pglTexCoordPointer(2, GL_FLOAT, 0, defaultST);
	pglDrawArrays(GL_TRIANGLE_FAN, 0, 4);

	pglDisable(GL_TEXTURE_2D); // disable the texture in the 2nd texture unit
	pglDisableClientState(GL_TEXTURE_COORD_ARRAY);

	pglActiveTexture(GL_TEXTURE0);
	pglClientActiveTexture(GL_TEXTURE0);
	tex_downloaded = endScreenWipe;
}

// Create a texture from the screen.
EXPORT void HWRAPI(MakeScreenTexture) (void)
{
	INT32 texsize = 2048;
	boolean firstTime = (screentexture == 0);

	// Use a power of two texture, dammit
	if(screen_width <= 512)
		texsize = 512;
	else if(screen_width <= 1024)
		texsize = 1024;

	// Create screen texture
	if (firstTime)
		pglGenTextures(1, &screentexture);
	pglBindTexture(GL_TEXTURE_2D, screentexture);

	if (firstTime)
	{
		pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		Clamp2D(GL_TEXTURE_WRAP_S);
		Clamp2D(GL_TEXTURE_WRAP_T);
		pglCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 0, 0, SCREENTEX_W(texsize), SCREENTEX_H(texsize), 0);
	}
	else
		pglCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, SCREENTEX_W(texsize), SCREENTEX_H(texsize));

	tex_downloaded = screentexture;
}

EXPORT void HWRAPI(MakeScreenFinalTexture) (void)
{
	INT32 texsize = 2048;
	boolean firstTime = (finalScreenTexture == 0);

	// Use a power of two texture, dammit
	if(screen_width <= 512)
		texsize = 512;
	else if(screen_width <= 1024)
		texsize = 1024;

	// Create screen texture
	if (firstTime)
		pglGenTextures(1, &finalScreenTexture);
	pglBindTexture(GL_TEXTURE_2D, finalScreenTexture);

	if (firstTime)
	{
		pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		pglTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		Clamp2D(GL_TEXTURE_WRAP_S);
		Clamp2D(GL_TEXTURE_WRAP_T);
		pglCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 0, 0, SCREENTEX_W(texsize), SCREENTEX_H(texsize), 0);
	}
	else
		pglCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, SCREENTEX_W(texsize), SCREENTEX_H(texsize));

	tex_downloaded = finalScreenTexture;
}

EXPORT void HWRAPI(DrawScreenFinalTexture)(int width, int height)
{
	float xfix, yfix;
	float origaspect, newaspect;
	float xoff = 1, yoff = 1; // xoffset and yoffset for the polygon to have black bars around the screen
	FRGBAFloat clearColour;
	INT32 texsize = 2048;

	float off[12];
	float fix[8];

	if(screen_width <= 1024)
		texsize = 1024;
	if(screen_width <= 512)
		texsize = 512;

	xfix = 1/((float)(SCREENTEX_W(texsize))/((float)((screen_width))));
	yfix = 1/((float)(SCREENTEX_H(texsize))/((float)((screen_height))));

	origaspect = (float)screen_width / screen_height;
	newaspect = (float)width / height;
	if (origaspect < newaspect)
	{
		xoff = origaspect / newaspect;
		yoff = 1;
	}
	else if (origaspect > newaspect)
	{
		xoff = 1;
		yoff = newaspect / origaspect;
	}

	off[0] = -xoff;
	off[1] = -yoff;
	off[2] = 1.0f;
	off[3] = -xoff;
	off[4] = yoff;
	off[5] = 1.0f;
	off[6] = xoff;
	off[7] = yoff;
	off[8] = 1.0f;
	off[9] = xoff;
	off[10] = -yoff;
	off[11] = 1.0f;


	fix[0] = 0.0f;
	fix[1] = 0.0f;
	fix[2] = 0.0f;
	fix[3] = yfix;
	fix[4] = xfix;
	fix[5] = yfix;
	fix[6] = xfix;
	fix[7] = 0.0f;

	pglViewport(0, 0, width, height);

	clearColour.red = clearColour.green = clearColour.blue = 0;
	clearColour.alpha = 1;
	ClearBuffer(true, false, &clearColour);
	pglBindTexture(GL_TEXTURE_2D, finalScreenTexture);

	pglColor4ubv(white);
	pglTexCoordPointer(2, GL_FLOAT, 0, fix);
	pglVertexPointer(3, GL_FLOAT, 0, off);

	pglDrawArrays(GL_TRIANGLE_FAN, 0, 4);

	tex_downloaded = finalScreenTexture;
}

#endif //HWRENDER
