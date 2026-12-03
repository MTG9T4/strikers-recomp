/* SPDX-License-Identifier: GPL-3.0-or-later
 * macOS and Linux: <GL/gl.h> for the files that hold the OpenGL back end (nvn_gl.c, nvn_misc.c, nvn_front.h), without OpenGL.
 *
 * nvn_gl.c is also the NVN front end (command lists, the job queue, the render thread) that the Vulkan back end runs on, so
 * it is built everywhere; its OpenGL back end is Windows-only (it needs WGL and NVIDIA's NV_ extensions; macOS stopped at
 * OpenGL 4.1). On POSIX nvn_gl_start always takes Vulkan. This header gives the OpenGL 1.1 types and enums those files name,
 * and the 1.1 entry points and the WGL/GDI calls of the OpenGL path as stand-ins that do nothing: the code compiles unchanged
 * and is never reached (a forced OpenGL path fails at wglCreateContext and says so). Nothing links against an OpenGL library. */
#ifndef STRIKERS_GL_POSIX_H
#define STRIKERS_GL_POSIX_H
#ifdef _WIN32
#error "gl_posix.h is for macOS and Linux"
#endif
#include <stdint.h>
#include <stddef.h>
#include "plat.h"
#include "gfx_posix.h"

typedef unsigned int GLenum; typedef unsigned int GLbitfield; typedef unsigned int GLuint; typedef int GLint; typedef int GLsizei;
typedef unsigned char GLboolean; typedef signed char GLbyte; typedef short GLshort; typedef unsigned char GLubyte; typedef unsigned short GLushort;
typedef float GLfloat; typedef float GLclampf; typedef double GLdouble; typedef double GLclampd; typedef void GLvoid; typedef char GLchar;
typedef uint64_t GLuint64; typedef int64_t GLint64; typedef struct __GLsync *GLsync;

#define GL_FALSE 0
#define GL_TRUE 1
#define GL_ZERO 0
#define GL_ONE 1
#define GL_NONE 0
#define GL_POINTS 0x0000
#define GL_LINES 0x0001
#define GL_LINE_LOOP 0x0002
#define GL_LINE_STRIP 0x0003
#define GL_TRIANGLES 0x0004
#define GL_TRIANGLE_STRIP 0x0005
#define GL_TRIANGLE_FAN 0x0006
#define GL_QUADS 0x0007
#define GL_QUAD_STRIP 0x0008
#define GL_POLYGON 0x0009
#define GL_DEPTH_BUFFER_BIT 0x00000100
#define GL_STENCIL_BUFFER_BIT 0x00000400
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_NEVER 0x0200
#define GL_LESS 0x0201
#define GL_EQUAL 0x0202
#define GL_LEQUAL 0x0203
#define GL_GREATER 0x0204
#define GL_NOTEQUAL 0x0205
#define GL_GEQUAL 0x0206
#define GL_ALWAYS 0x0207
#define GL_FRONT 0x0404
#define GL_BACK 0x0405
#define GL_FRONT_AND_BACK 0x0408
#define GL_CW 0x0900
#define GL_CCW 0x0901
#define GL_POINT 0x1B00
#define GL_LINE 0x1B01
#define GL_FILL 0x1B02
#define GL_CULL_FACE 0x0B44
#define GL_DEPTH_TEST 0x0B71
#define GL_DEPTH_FUNC 0x0B74
#define GL_STENCIL_TEST 0x0B90
#define GL_VIEWPORT 0x0BA2
#define GL_ALPHA_TEST 0x0BC0
#define GL_ALPHA_TEST_FUNC 0x0BC1
#define GL_ALPHA_TEST_REF 0x0BC2
#define GL_BLEND 0x0BE2
#define GL_COLOR_LOGIC_OP 0x0BF2
#define GL_SCISSOR_BOX 0x0C10
#define GL_SCISSOR_TEST 0x0C11
#define GL_COLOR_WRITEMASK 0x0C23
#define GL_UNPACK_ALIGNMENT 0x0CF5
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_TEXTURE_1D 0x0DE0
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_WIDTH 0x1000
#define GL_TEXTURE_HEIGHT 0x1001
#define GL_TEXTURE_BORDER_COLOR 0x1004
#define GL_UNSIGNED_BYTE 0x1401
#define GL_UNSIGNED_SHORT 0x1403
#define GL_UNSIGNED_INT 0x1405
#define GL_FLOAT 0x1406
#define GL_CLEAR 0x1500
#define GL_INVERT 0x150A
#define GL_COLOR 0x1800
#define GL_RED 0x1903
#define GL_GREEN 0x1904
#define GL_BLUE 0x1905
#define GL_ALPHA 0x1906
#define GL_RGB 0x1907
#define GL_RGBA 0x1908
#define GL_KEEP 0x1E00
#define GL_REPLACE 0x1E01
#define GL_INCR 0x1E02
#define GL_DECR 0x1E03
#define GL_VENDOR 0x1F00
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_NEAREST_MIPMAP_NEAREST 0x2700
#define GL_LINEAR_MIPMAP_NEAREST 0x2701
#define GL_NEAREST_MIPMAP_LINEAR 0x2702
#define GL_LINEAR_MIPMAP_LINEAR 0x2703
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_CLAMP 0x2900
#define GL_REPEAT 0x2901
#define GL_POLYGON_OFFSET_POINT 0x2A01
#define GL_POLYGON_OFFSET_LINE 0x2A02
#define GL_POLYGON_OFFSET_FILL 0x8037
#define GL_UPPER_LEFT 0x8CA2

/* OpenGL 1.1, never called on POSIX (see above) */
#define GL_STUB static inline
GL_STUB void glAlphaFunc(GLenum f, GLclampf r) { (void)f; (void)r; }
GL_STUB void glBindTexture(GLenum t, GLuint x) { (void)t; (void)x; }
GL_STUB void glClear(GLbitfield m) { (void)m; }
GL_STUB void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) { (void)r; (void)g; (void)b; (void)a; }
GL_STUB void glClearDepth(GLclampd d) { (void)d; }
GL_STUB void glClearStencil(GLint s) { (void)s; }
GL_STUB void glCullFace(GLenum m) { (void)m; }
GL_STUB void glDeleteTextures(GLsizei n, const GLuint *t) { (void)n; (void)t; }
GL_STUB void glDepthFunc(GLenum f) { (void)f; }
GL_STUB void glDepthMask(GLboolean f) { (void)f; }
GL_STUB void glDisable(GLenum c) { (void)c; }
GL_STUB void glDrawArrays(GLenum m, GLint f, GLsizei n) { (void)m; (void)f; (void)n; }
GL_STUB void glEnable(GLenum c) { (void)c; }
GL_STUB void glFinish(void) {}
GL_STUB void glFlush(void) {}
GL_STUB void glFrontFace(GLenum m) { (void)m; }
GL_STUB void glGenTextures(GLsizei n, GLuint *t) { for (GLsizei i = 0; i < n; i++) t[i] = 0; }
GL_STUB void glGetBooleanv(GLenum p, GLboolean *v) { (void)p; if (v) *v = 0; }
GL_STUB GLenum glGetError(void) { return 0; }
GL_STUB void glGetFloatv(GLenum p, GLfloat *v) { (void)p; if (v) *v = 0; }
GL_STUB void glGetIntegerv(GLenum p, GLint *v) { (void)p; if (v) *v = 0; }
GL_STUB const GLubyte *glGetString(GLenum n) { (void)n; return (const GLubyte *)"none"; }
GL_STUB void glGetTexImage(GLenum t, GLint l, GLenum f, GLenum y, void *p) { (void)t; (void)l; (void)f; (void)y; (void)p; }
GL_STUB void glGetTexLevelParameteriv(GLenum t, GLint l, GLenum p, GLint *v) { (void)t; (void)l; (void)p; if (v) *v = 0; }
GL_STUB GLboolean glIsEnabled(GLenum c) { (void)c; return 0; }
GL_STUB void glLineWidth(GLfloat w) { (void)w; }
GL_STUB void glLogicOp(GLenum o) { (void)o; }
GL_STUB void glPixelStorei(GLenum p, GLint v) { (void)p; (void)v; }
GL_STUB void glPointSize(GLfloat s) { (void)s; }
GL_STUB void glPolygonMode(GLenum f, GLenum m) { (void)f; (void)m; }
GL_STUB void glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *p) { (void)x; (void)y; (void)w; (void)h; (void)f; (void)t; (void)p; }
GL_STUB void glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { (void)x; (void)y; (void)w; (void)h; }
GL_STUB void glStencilFunc(GLenum f, GLint r, GLuint m) { (void)f; (void)r; (void)m; }
GL_STUB void glTexParameteri(GLenum t, GLenum p, GLint v) { (void)t; (void)p; (void)v; }
GL_STUB void glTexParameteriv(GLenum t, GLenum p, const GLint *v) { (void)t; (void)p; (void)v; }
GL_STUB void glTexSubImage1D(GLenum t, GLint l, GLint x, GLsizei w, GLenum f, GLenum y, const void *p) { (void)t; (void)l; (void)x; (void)w; (void)f; (void)y; (void)p; }
GL_STUB void glTexSubImage2D(GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum ty, const void *p) { (void)t; (void)l; (void)x; (void)y; (void)w; (void)h; (void)f; (void)ty; (void)p; }
GL_STUB void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { (void)x; (void)y; (void)w; (void)h; }

/* WGL and the GDI device context of the OpenGL path: no context can be made, so that path stops at its first step */
typedef void *HDC, *HGLRC;
typedef struct { WORD nSize, nVersion; DWORD dwFlags; BYTE iPixelType, cColorBits, rest[30]; } PIXELFORMATDESCRIPTOR;
#define PFD_DRAW_TO_WINDOW 0x4u
#define PFD_SUPPORT_OPENGL 0x20u
#define PFD_DOUBLEBUFFER 0x1u
#define PFD_TYPE_RGBA 0
#define WS_POPUP 0x80000000u
GL_STUB HDC GetDC(HWND w) { (void)w; return NULL; }
GL_STUB int ChoosePixelFormat(HDC dc, const PIXELFORMATDESCRIPTOR *p) { (void)dc; (void)p; return 0; }
GL_STUB BOOL SetPixelFormat(HDC dc, int f, const PIXELFORMATDESCRIPTOR *p) { (void)dc; (void)f; (void)p; return FALSE; }
GL_STUB BOOL SwapBuffers(HDC dc) { (void)dc; return FALSE; }
GL_STUB HGLRC wglCreateContext(HDC dc) { (void)dc; return NULL; }
GL_STUB BOOL wglMakeCurrent(HDC dc, HGLRC rc) { (void)dc; (void)rc; return FALSE; }
GL_STUB void *wglGetProcAddress(const char *name) { (void)name; return NULL; }
GL_STUB HWND CreateWindowExA(DWORD ex, const char *cls, const char *title, DWORD style, int x, int y, int w, int h, HWND parent, void *menu, void *inst, void *param) {
    (void)ex; (void)cls; (void)title; (void)style; (void)x; (void)y; (void)w; (void)h; (void)parent; (void)menu; (void)inst; (void)param; return NULL;
}
#undef GL_STUB
#endif
