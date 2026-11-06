#ifndef SRB2_PS3_OGL_H
#define SRB2_PS3_OGL_H

#include "../doomtype.h"

// Hardware renderer glue (ps3_ogl.c): the PS3 side of sdl/ogl_sdl.c and sdl/hwsym_sdl.c.
void *PS3_GL_Symbol(const char *name);
boolean PS3_GL_Surface(INT32 width, INT32 height);

// No runtime shader compiler: r_opengl.c gets the prebuilt Cg programs from ps3gl.
unsigned int ps3gl_CreateBuiltinProgram(int shader_index);
// glReadBuffer(GL_FRONT) reads the buffer last queued for flip.
void ps3gl_ReadBuffer(unsigned int mode);

#endif
