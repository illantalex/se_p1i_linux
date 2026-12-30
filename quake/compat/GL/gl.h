/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * What TyrQuake's OpenGL renderer uses of desktop OpenGL, on top of OpenGL ES 1.1.
 * Found before the system's <GL/gl.h> (see ../../Makefile). The functions are in src/gl_compat.c.
 */
#ifndef P1I_QUAKE_GL_H
#define P1I_QUAKE_GL_H

#include <stddef.h>
#include <GLES/gl.h>
#include <GLES/glext.h>

typedef double GLdouble;
#ifndef APIENTRY
#define APIENTRY
#endif

/* names that OpenGL ES 1.1 does not have or spells differently */
#define GL_VERSION_1_2 1
#define GL_VERSION_1_3 1
#define GL_QUADS			0x0007
#define GL_POLYGON			0x0009
#define GL_FILL				0x1B02
#define GL_LINE				0x1B01
#define GL_BACK_LEFT			0x0402
#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL		0x813D
#endif
#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH		0x0CF2
#endif
#define GL_SOURCE0_RGB			GL_SRC0_RGB
#define GL_SOURCE1_RGB			GL_SRC1_RGB
#define GL_SOURCE2_RGB			GL_SRC2_RGB
#define GL_ELEMENT_ARRAY_BUFFER_ARB	GL_ELEMENT_ARRAY_BUFFER
#define GL_STREAM_DRAW			0x88E0
#define GL_WRITE_ONLY			0x88B9
#define GL_MAX_ELEMENTS_VERTICES	0x80E8
#define GL_MAX_ELEMENTS_INDICES		0x80E9
#define GL_PROXY_TEXTURE_2D		0x8064
#define GL_VERTEX_PROGRAM_ARB		0x8620
#define GL_FRAGMENT_PROGRAM_ARB		0x8804
#define GL_PROGRAM_FORMAT_ASCII_ARB	0x8875
#define GL_PROGRAM_ERROR_POSITION_ARB	0x864B
#define GL_PROGRAM_ERROR_STRING_ARB	0x8874
#define GL_FOG_COORDINATE_SOURCE	0x8450
#define GL_TEXTURE_RECTANGLE		0x84F5
#ifndef GL_BGRA
#define GL_BGRA				0x80E1
#endif

/* not in OpenGL ES */
void qc_Begin(GLenum mode);
void qc_End(void);
void qc_Vertex2f(GLfloat x, GLfloat y);
void qc_Vertex3f(GLfloat x, GLfloat y, GLfloat z);
void qc_Vertex3fv(const GLfloat *v);
void qc_TexCoord2f(GLfloat s, GLfloat t);
void qc_DepthRange(GLfloat n, GLfloat f);
void qc_Ortho(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f);

/* in OpenGL ES, but quads that wait have to be drawn first, or the values differ */
void qc_Color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void qc_Enable(GLenum cap);
void qc_Disable(GLenum cap);
void qc_BindTexture(GLenum target, GLuint texture);
void qc_BlendFunc(GLenum s, GLenum d);
void qc_AlphaFunc(GLenum f, GLfloat ref);
void qc_DepthMask(GLboolean on);
void qc_DepthFunc(GLenum f);
void qc_ShadeModel(GLenum m);
void qc_ColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
void qc_CullFace(GLenum m);
void qc_TexEnvf(GLenum t, GLenum p, GLfloat v);
void qc_TexParameterf(GLenum t, GLenum p, GLfloat v);
void qc_TexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border,
		   GLenum format, GLenum type, const void *data);
void qc_TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
		      GLenum type, const void *data);
void qc_DeleteTextures(GLsizei n, const GLuint *t);
void qc_MatrixMode(GLenum m);
void qc_LoadIdentity(void);
void qc_LoadMatrixf(const GLfloat *m);
void qc_PushMatrix(void);
void qc_PopMatrix(void);
void qc_Translatef(GLfloat x, GLfloat y, GLfloat z);
void qc_Rotatef(GLfloat a, GLfloat x, GLfloat y, GLfloat z);
void qc_Scalef(GLfloat x, GLfloat y, GLfloat z);
void qc_Viewport(GLint x, GLint y, GLsizei w, GLsizei h);
void qc_Clear(GLbitfield mask);
void qc_DrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices);
void qc_ColorPointer(GLint size, GLenum type, GLsizei stride, const void *p);
void qc_VertexPointer(GLint size, GLenum type, GLsizei stride, const void *p);
void qc_TexCoordPointer(GLint size, GLenum type, GLsizei stride, const void *p);
void qc_EnableClientState(GLenum a);
void qc_DisableClientState(GLenum a);
void qc_ActiveTexture(GLenum t);
void qc_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *data);
void qc_Finish(void);
void qc_Flush(void);
const GLubyte *qc_GetString(GLenum name);

void qc_flush(void);		/* draw the quads that wait */
void *qc_proc(const char *name);

#ifndef P1I_QUAKE_GL_IMPL
#define glBegin			qc_Begin
#define glEnd			qc_End
#define glVertex2f		qc_Vertex2f
#define glVertex3f		qc_Vertex3f
#define glVertex3fv		qc_Vertex3fv
#define glTexCoord2f		qc_TexCoord2f
#define glDepthRange		qc_DepthRange
#define glOrtho			qc_Ortho
#define glPolygonMode(f, m)	((void)0)
#define glDrawBuffer(b)		((void)0)
#define glReadBuffer(b)		((void)0)
#define glFogi(p, v)		glFogx(p, v)

#define glColor4f		qc_Color4f
#define glColor3f(r, g, b)	qc_Color4f(r, g, b, 1.0f)
#define glColor3fv(v)		qc_Color4f((v)[0], (v)[1], (v)[2], 1.0f)
#define glColor4fv(v)		qc_Color4f((v)[0], (v)[1], (v)[2], (v)[3])
#define glColor4ubv(v)		qc_Color4f((v)[0] / 255.0f, (v)[1] / 255.0f, (v)[2] / 255.0f, (v)[3] / 255.0f)
#define glEnable		qc_Enable
#define glDisable		qc_Disable
#define glBindTexture		qc_BindTexture
#define glBlendFunc		qc_BlendFunc
#define glAlphaFunc		qc_AlphaFunc
#define glDepthMask		qc_DepthMask
#define glDepthFunc		qc_DepthFunc
#define glShadeModel		qc_ShadeModel
#define glColorMask		qc_ColorMask
#define glCullFace		qc_CullFace
#define glTexEnvf		qc_TexEnvf
#define glTexEnvi(t, p, v)	qc_TexEnvf(t, p, (GLfloat)(v))
#define glTexParameterf		qc_TexParameterf
#define glTexParameteri(t, p, v) qc_TexParameterf(t, p, (GLfloat)(v))
#define glTexImage2D		qc_TexImage2D
#define glTexSubImage2D		qc_TexSubImage2D
#define glDeleteTextures	qc_DeleteTextures
#define glMatrixMode		qc_MatrixMode
#define glLoadIdentity		qc_LoadIdentity
#define glLoadMatrixf		qc_LoadMatrixf
#define glPushMatrix		qc_PushMatrix
#define glPopMatrix		qc_PopMatrix
#define glTranslatef		qc_Translatef
#define glRotatef		qc_Rotatef
#define glScalef		qc_Scalef
#define glViewport		qc_Viewport
#define glClear			qc_Clear
#define glDrawElements		qc_DrawElements
#define glColorPointer		qc_ColorPointer
#define glVertexPointer		qc_VertexPointer
#define glTexCoordPointer	qc_TexCoordPointer
#define glEnableClientState	qc_EnableClientState
#define glDisableClientState	qc_DisableClientState
#define glReadPixels		qc_ReadPixels
#define glFinish		qc_Finish
#define glFlush			qc_Flush
#define glGetString		qc_GetString
#endif

#endif
