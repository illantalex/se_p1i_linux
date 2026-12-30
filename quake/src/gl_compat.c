/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The desktop OpenGL calls of TyrQuake on OpenGL ES 1.1 (see compat/GL/gl.h).
 *
 * glBegin(GL_QUADS)..glEnd() is used for text, the status bar and other small pictures, one pair per
 * character. A draw call costs the P1i as much as some 25 triangles, so the quads wait here and are
 * drawn together as soon as something changes that concerns them.
 */
#define P1I_QUAKE_GL_IMPL
#include <GL/gl.h>
#include <stdint.h>
#include <string.h>

#define MAX_QUADS 256

struct vert {
	GLfloat x, y, z, s, t;
	GLubyte c[4];
};

static struct vert quads[MAX_QUADS * 4];
static GLushort quad_index[MAX_QUADS * 6];
static int nverts;
static GLfloat cur_s, cur_t;
static GLfloat cur_color[4] = { 1, 1, 1, 1 };
static GLubyte cur_ub[4] = { 255, 255, 255, 255 };
static int color_stale = 1;		/* the library's colour is not cur_color */
static int color_array;			/* GL_COLOR_ARRAY is on */
static int client_state;		/* bit 0 vertex, bit 1 colour, bits 2.. texture units */
static GLenum active_texture = GL_TEXTURE0;
static int client_unit;
static GLuint bound[2];
static int bound_known[2];
static const GLubyte *color3;		/* colours with three bytes, for the next draw */

/* what is switched on: 1 on, 2 off, 0 not known */
static uint8_t cap_known[2][8];
static const GLenum caps[8] = {
	GL_ALPHA_TEST, GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_TEXTURE_2D, GL_FOG, GL_POLYGON_OFFSET_FILL, GL_SCISSOR_TEST
};

/* the renderer asks for units 0..2; there are two */
static int max_unit(void)
{
	static GLint n;

	if (!n)
		glGetIntegerv(GL_MAX_TEXTURE_UNITS, &n);
	return n - 1;
}

static void send_color(void)
{
	if (color_stale) {
		glColor4f(cur_color[0], cur_color[1], cur_color[2], cur_color[3]);
		color_stale = 0;
	}
}

void qc_flush(void)
{
	int i, n = nverts, unit = client_unit;

	if (!n)
		return;
	nverts = 0;
	if (!quad_index[1])
		for (i = 0; i < MAX_QUADS; i++) {
			GLushort *x = quad_index + i * 6, v = (GLushort)(i * 4);

			x[0] = v; x[1] = v + 1; x[2] = v + 2;
			x[3] = v; x[4] = v + 2; x[5] = v + 3;
		}
	if (unit)
		glClientActiveTexture(GL_TEXTURE0);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glVertexPointer(3, GL_FLOAT, sizeof(quads[0]), &quads[0].x);
	glTexCoordPointer(2, GL_FLOAT, sizeof(quads[0]), &quads[0].s);
	glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(quads[0]), quads[0].c);
	glDrawElements(GL_TRIANGLES, n / 4 * 6, GL_UNSIGNED_SHORT, quad_index);
	color_stale = 1;
	if (!(client_state & 1))
		glDisableClientState(GL_VERTEX_ARRAY);
	if (!(client_state & 2))
		glDisableClientState(GL_COLOR_ARRAY);
	if (!(client_state & 4))
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	if (unit && unit <= max_unit())
		glClientActiveTexture(GL_TEXTURE0 + unit);
}

/* the renderer only uses GL_QUADS (common/gl_draw.c, common/gl_rmain.c) */
void qc_Begin(GLenum mode)
{
	(void)mode;
	if (nverts > MAX_QUADS * 4 - 64)
		qc_flush();
}

void qc_End(void)
{
	nverts &= ~3;
}

void qc_Vertex3f(GLfloat x, GLfloat y, GLfloat z)
{
	struct vert *v;

	if (nverts >= MAX_QUADS * 4)
		qc_flush();
	v = &quads[nverts++];
	v->x = x; v->y = y; v->z = z;
	v->s = cur_s; v->t = cur_t;
	memcpy(v->c, cur_ub, 4);
}

void qc_Vertex2f(GLfloat x, GLfloat y) { qc_Vertex3f(x, y, 0.0f); }
void qc_Vertex3fv(const GLfloat *v) { qc_Vertex3f(v[0], v[1], v[2]); }
void qc_TexCoord2f(GLfloat s, GLfloat t) { cur_s = s; cur_t = t; }

static GLubyte ub(GLfloat f) { return f <= 0.0f ? 0 : f >= 1.0f ? 255 : (GLubyte)(f * 255.0f + 0.5f); }

void qc_Color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
	if (cur_color[0] == r && cur_color[1] == g && cur_color[2] == b && cur_color[3] == a)
		return;
	cur_color[0] = r; cur_color[1] = g; cur_color[2] = b; cur_color[3] = a;
	cur_ub[0] = ub(r); cur_ub[1] = ub(g); cur_ub[2] = ub(b); cur_ub[3] = ub(a);
	color_stale = 1;
}

static uint8_t *cap_slot(GLenum cap)
{
	int i, unit = cap == GL_TEXTURE_2D && active_texture != GL_TEXTURE0;

	for (i = 0; i < 8; i++)
		if (caps[i] == cap)
			return &cap_known[unit][i];
	return NULL;
}

void qc_Enable(GLenum cap)
{
	uint8_t *k = cap_slot(cap);

	if (k && *k == 1)
		return;
	qc_flush();
	if (k)
		*k = 1;
	glEnable(cap);
}

void qc_Disable(GLenum cap)
{
	uint8_t *k = cap_slot(cap);

	if (k && *k == 2)
		return;
	qc_flush();
	if (k)
		*k = 2;
	glDisable(cap);
}

void qc_BindTexture(GLenum target, GLuint texture)
{
	int u = active_texture != GL_TEXTURE0;

	if (bound_known[u] && bound[u] == texture)
		return;
	qc_flush();
	bound[u] = texture;
	bound_known[u] = 1;
	glBindTexture(target, texture);
}

/* state with one value: nothing to do when it stays the same */
#define ONCE1(a)		do { static GLenum k_; static int s_; if (s_ && k_ == (GLenum)(a)) return; \
					qc_flush(); s_ = 1; k_ = (GLenum)(a); } while (0)

void qc_BlendFunc(GLenum s, GLenum d) { ONCE1(s << 16 | (d & 0xffff)); glBlendFunc(s, d); }
void qc_DepthMask(GLboolean on) { ONCE1(on); glDepthMask(on); }
void qc_DepthFunc(GLenum f) { ONCE1(f); glDepthFunc(f); }
void qc_ShadeModel(GLenum m) { ONCE1(m); glShadeModel(m); }
void qc_CullFace(GLenum m) { ONCE1(m); glCullFace(m); }

void qc_AlphaFunc(GLenum f, GLfloat ref) { qc_flush(); glAlphaFunc(f, ref); }
void qc_ColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) { qc_flush(); glColorMask(r, g, b, a); }
void qc_TexEnvf(GLenum t, GLenum p, GLfloat v) { qc_flush(); glTexEnvf(t, p, v); }

void qc_TexParameterf(GLenum t, GLenum p, GLfloat v)
{
	/* no such limit here, all levels are there */
	if (p == GL_TEXTURE_MAX_LEVEL)
		return;
	qc_flush();
	glTexParameterf(t, p, v);
}

void qc_TexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border,
		   GLenum format, GLenum type, const void *data)
{
	(void)internal;
	qc_flush();
	glTexImage2D(target, level, (GLint)format, w, h, border, format, type, data);
}

void qc_TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format,
		      GLenum type, const void *data)
{
	qc_flush();
	glTexSubImage2D(target, level, x, y, w, h, format, type, data);
}


void qc_DeleteTextures(GLsizei n, const GLuint *t)
{
	qc_flush();
	bound_known[0] = bound_known[1] = 0;
	glDeleteTextures(n, t);
}

void qc_MatrixMode(GLenum m) { qc_flush(); glMatrixMode(m); }
void qc_LoadIdentity(void) { qc_flush(); glLoadIdentity(); }
void qc_LoadMatrixf(const GLfloat *m) { qc_flush(); glLoadMatrixf(m); }
void qc_PushMatrix(void) { qc_flush(); glPushMatrix(); }
void qc_PopMatrix(void) { qc_flush(); glPopMatrix(); }
void qc_Translatef(GLfloat x, GLfloat y, GLfloat z) { qc_flush(); glTranslatef(x, y, z); }
void qc_Rotatef(GLfloat a, GLfloat x, GLfloat y, GLfloat z) { qc_flush(); glRotatef(a, x, y, z); }
void qc_Scalef(GLfloat x, GLfloat y, GLfloat z) { qc_flush(); glScalef(x, y, z); }
void qc_Viewport(GLint x, GLint y, GLsizei w, GLsizei h) { qc_flush(); glViewport(x, y, w, h); }
void qc_DepthRange(GLfloat n, GLfloat f) { qc_flush(); glDepthRangef(n, f); }
void qc_Ortho(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) { qc_flush(); glOrthof(l, r, b, t, n, f); }
void qc_Clear(GLbitfield mask) { qc_flush(); glClear(mask); }
void qc_Finish(void) { qc_flush(); glFinish(); }
void qc_Flush(void) { qc_flush(); }

void qc_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *data)
{
	qc_flush();
	glReadPixels(x, y, w, h, format, type, data);
}

void qc_ColorPointer(GLint size, GLenum type, GLsizei stride, const void *p)
{
	qc_flush();
	color3 = NULL;
	if (size == 3)		/* bytes without gaps (common/gl_rsurf.c); OpenGL ES only knows four */
		color3 = p;
	else
		glColorPointer(size, type, stride, p);
}

void qc_VertexPointer(GLint size, GLenum type, GLsizei stride, const void *p)
{
	qc_flush();
	glVertexPointer(size, type, stride, p);
}

void qc_TexCoordPointer(GLint size, GLenum type, GLsizei stride, const void *p)
{
	qc_flush();
	if (client_unit <= max_unit())
		glTexCoordPointer(size, type, stride, p);
}

static int client_bit(GLenum a)
{
	switch (a) {
	case GL_VERTEX_ARRAY: return 1;
	case GL_COLOR_ARRAY: return 2;
	case GL_TEXTURE_COORD_ARRAY: return 4 << client_unit;
	default: return 0;
	}
}

void qc_EnableClientState(GLenum a)
{
	int b = client_bit(a);

	qc_flush();
	if (b && (client_state & b))
		return;
	client_state |= b;
	if (a == GL_COLOR_ARRAY)
		color_array = 1;
	if (a != GL_TEXTURE_COORD_ARRAY || client_unit <= max_unit())
		glEnableClientState(a);
}

void qc_DisableClientState(GLenum a)
{
	int b = client_bit(a);

	qc_flush();
	if (b && !(client_state & b))
		return;
	client_state &= ~b;
	if (a == GL_COLOR_ARRAY) {
		color_array = 0;
		color_stale = 1;	/* undefined after drawing with an array */
	}
	if (a != GL_TEXTURE_COORD_ARRAY || client_unit <= max_unit())
		glDisableClientState(a);
}

void qc_DrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
	static GLubyte wide[65536][4];

	qc_flush();
	if (!color_array) {
		send_color();
	} else if (color3) {
		const GLushort *x = indices;
		GLsizei i;

		for (i = 0; i < count; i++) {
			const GLubyte *c = color3 + x[i] * 3;

			wide[x[i]][0] = c[0]; wide[x[i]][1] = c[1]; wide[x[i]][2] = c[2]; wide[x[i]][3] = 255;
		}
		glColorPointer(4, GL_UNSIGNED_BYTE, 0, wide);
	}
	glDrawElements(mode, count, type, indices);
}

void qc_ActiveTexture(GLenum t)
{
	if (t == active_texture)
		return;
	qc_flush();
	active_texture = t;
	glActiveTexture(t);
}

static void qc_ClientActiveTexture(GLenum t)
{
	int u = (int)(t - GL_TEXTURE0);

	if (u == client_unit)
		return;
	qc_flush();
	client_unit = u;
	if (u <= max_unit())
		glClientActiveTexture(t);
}

const GLubyte *qc_GetString(GLenum name)
{
	if (name == GL_EXTENSIONS)
		return (const GLubyte *)"GL_ARB_multitexture GL_ARB_texture_env_combine";
	return glGetString(name);
}

void *qc_proc(const char *name)
{
	if (!strcmp(name, "glActiveTextureARB"))
		return (void *)qc_ActiveTexture;
	if (!strcmp(name, "glClientActiveTexture"))
		return (void *)qc_ClientActiveTexture;
	return NULL;
}
