/* SPDX-License-Identifier: MIT */
/*
 * p1i-gles: tests of the front end on the PC, with the software renderer or (P1I_HOST_MBX=1) with
 * the words for the core, checked and drawn by host/p1imem_host.c. From n72-gles.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <GLES/gl.h>
#include <p1iegl.h>
#include <p1imem.h>
#include "gl_context.h"

static int failures, checks;
static EGLDisplay dpy;
static EGLContext ctx;
static EGLSurface surf;
static int W = 64, H = 64;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t pixel(int x, int y)	/* GL window coords (y up), returns 0xAABBGGRR */
{
	uint8_t p[4];

	glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static int near_rgb(uint32_t v, int r, int g, int b, int tol)
{
	return abs((int)(v & 0xff) - r) <= tol && abs((int)(v >> 8 & 0xff) - g) <= tol &&
	       abs((int)(v >> 16 & 0xff) - b) <= tol;
}

static void setup(int depth)
{
	EGLint n, attribs[] = { EGL_RED_SIZE, 8, EGL_DEPTH_SIZE, depth ? 16 : 0, EGL_NONE };
	EGLint pb[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
	EGLConfig cfg;

	dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	eglInitialize(dpy, NULL, NULL);
	eglChooseConfig(dpy, attribs, &cfg, 1, &n);
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
	surf = eglCreatePbufferSurface(dpy, cfg, pb);
	eglMakeCurrent(dpy, surf, surf, ctx);
	glViewport(0, 0, W, H);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
}

static void teardown(void)
{
	eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroySurface(dpy, surf);
	eglDestroyContext(dpy, ctx);
	eglTerminate(dpy);
}

static void ortho_pixels(void)	/* 1 unit = 1 pixel, origin bottom-left */
{
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0, W, 0, H, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
}

static void draw_quad(float x0, float y0, float x1, float y1, float z)
{
	GLfloat v[] = { x0, y0, z, x1, y0, z, x1, y1, z, x0, y1, z };

	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(3, GL_FLOAT, 0, v);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
}

/* ------------------------------------------------------------- tests */

static void test_matrix(void)
{
	GLfloat m[16];

	printf("matrix\n");
	setup(1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glTranslatef(1, 2, 3);
	glScalef(2, 2, 2);
	glGetFloatv(GL_MODELVIEW_MATRIX, m);
	CHECK(m[0] == 2 && m[12] == 1 && m[13] == 2 && m[14] == 3, "translate*scale: %g %g %g %g", m[0], m[12], m[13], m[14]);
	glLoadIdentity();
	glRotatef(90, 0, 0, 1);
	glGetFloatv(GL_MODELVIEW_MATRIX, m);
	CHECK(fabsf(m[0]) < 1e-6f && fabsf(m[1] - 1) < 1e-6f && fabsf(m[4] + 1) < 1e-6f, "rotate 90 about z: %g %g %g", m[0], m[1], m[4]);
	glPushMatrix();
	glLoadIdentity();
	glPopMatrix();
	glGetFloatv(GL_MODELVIEW_MATRIX, m);
	CHECK(fabsf(m[1] - 1) < 1e-6f, "push/pop restores");
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glFrustumf(-1, 1, -1, 1, 1, 10);
	glGetFloatv(GL_PROJECTION_MATRIX, m);
	CHECK(m[0] == 1 && m[11] == -1 && fabsf(m[10] + 11.f / 9.f) < 1e-5f, "frustum: %g %g %g", m[0], m[10], m[11]);
	glPushMatrix(); glPushMatrix();
	CHECK(glGetError() == GL_STACK_OVERFLOW, "projection stack depth 2 overflows");
	glPopMatrix(); glPopMatrix();
	CHECK(glGetError() == GL_STACK_UNDERFLOW, "underflow");
	{
		GLint depth;

		glGetIntegerv(GL_MAX_MODELVIEW_STACK_DEPTH, &depth);
		CHECK(depth == 16, "mv stack %d", depth);
	}
	{
		/* glLoadMatrixx: every element x / 65536 exactly, whatever its sign and size */
		static const GLfixed x[16] = { 0x10000, -0x10000, 0x18000, -1, 1, 0x7fffffff, (GLfixed)0x80000000, 0x4cccc,
					       -0x4cccc, 0, 3, 0x123456, -0x654321, 0x8000, -0x8000, 0x10001 };
		GLfloat got[16];
		int k, same = 1;

		glMatrixMode(GL_MODELVIEW);
		glLoadMatrixx(x);
		glGetFloatv(GL_MODELVIEW_MATRIX, got);
		for (k = 0; k < 16; k++)
			if (got[k] != (float)x[k] * (1.0f / 65536.0f))
				same = 0;
		CHECK(same, "glLoadMatrixx: each element x / 65536");
	}
	teardown();
}

static void test_clear_and_triangle(void)
{
	printf("clear + Gouraud triangle\n");
	setup(1);
	ortho_pixels();
	glClearColor(0.125f, 0.125f, 0.125f, 1);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	CHECK(near_rgb(pixel(1, 1), 32, 32, 32, 1), "clear colour %08x", pixel(1, 1));
	{
		GLfloat v[] = { 32, 60, 4, 4, 60, 4 };
		GLubyte c[] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255 };

		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_COLOR_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, v);
		glColorPointer(4, GL_UNSIGNED_BYTE, 0, c);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		CHECK(near_rgb(pixel(32, 56), 230, 12, 12, 30), "near red vertex %08x", pixel(32, 56));
		CHECK(near_rgb(pixel(7, 6), 12, 230, 12, 30), "near green vertex %08x", pixel(7, 6));
		CHECK(near_rgb(pixel(57, 6), 12, 12, 230, 30), "near blue vertex %08x", pixel(57, 6));
		CHECK(near_rgb(pixel(32, 23), 85, 85, 85, 8), "centroid %08x", pixel(32, 23));
		CHECK(near_rgb(pixel(2, 62), 32, 32, 32, 1), "outside untouched %08x", pixel(2, 62));
		glDisableClientState(GL_COLOR_ARRAY);
	}
	CHECK(glGetError() == GL_NO_ERROR, "no GL error");
	teardown();
}

static void test_depth(void)
{
	printf("depth test\n");
	setup(1);
	ortho_pixels();		/* eye looks down -z: larger z is nearer; window z = (1 - z) / 2 */
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glEnable(GL_DEPTH_TEST);
	glColor4f(1, 0, 0, 1);
	draw_quad(8, 8, 40, 40, 0.6f);		/* window z 0.2: near */
	glColor4f(0, 0, 1, 1);
	draw_quad(24, 24, 56, 56, 0.2f);	/* window z 0.4: behind the red one */
	CHECK(near_rgb(pixel(30, 30), 255, 0, 0, 1), "LESS keeps the nearer red: %08x", pixel(30, 30));
	CHECK(near_rgb(pixel(50, 50), 0, 0, 255, 1), "blue where alone: %08x", pixel(50, 50));
	glDepthFunc(GL_ALWAYS);
	draw_quad(24, 24, 56, 56, 0.2f);
	CHECK(near_rgb(pixel(30, 30), 0, 0, 255, 1), "ALWAYS overwrites: %08x", pixel(30, 30));
	glDepthFunc(GL_LESS);
	glDepthMask(GL_FALSE);
	glClear(GL_DEPTH_BUFFER_BIT);		/* masked: no effect */
	glColor4f(0, 1, 0, 1);
	draw_quad(8, 8, 40, 40, -0.5f);		/* window z 0.75: behind everything */
	CHECK(near_rgb(pixel(30, 30), 0, 0, 255, 1), "depth clear honours the mask: %08x", pixel(30, 30));
	glDepthMask(GL_TRUE);
	glClear(GL_DEPTH_BUFFER_BIT);
	draw_quad(8, 8, 40, 40, -0.5f);
	CHECK(near_rgb(pixel(30, 30), 0, 255, 0, 1), "after a real depth clear: %08x", pixel(30, 30));
	glDepthFunc(GL_GREATER);
	glColor4f(1, 1, 0, 1);
	draw_quad(8, 8, 40, 40, -0.2f);		/* window z 0.6 < 0.75: fails GREATER */
	CHECK(near_rgb(pixel(30, 30), 0, 255, 0, 1), "GREATER rejects nearer: %08x", pixel(30, 30));
	teardown();
}

static void test_clipping(void)
{
	GLfloat big[] = { -200, -200, 200, -200, 0, 400 };	/* far outside the window */

	printf("clipping\n");
	setup(1);
	ortho_pixels();
	glClear(GL_COLOR_BUFFER_BIT);
	glColor4f(1, 1, 0, 1);
	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(2, GL_FLOAT, 0, big);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	CHECK(near_rgb(pixel(32, 32), 255, 255, 0, 1), "huge triangle fills the window (x/y clip): %08x", pixel(32, 32));
	CHECK(near_rgb(pixel(1, 62), 255, 255, 0, 1) && near_rgb(pixel(62, 62), 255, 255, 0, 1), "corners");
	/* near-plane clipping: a quad crossing z = -1 .. 1 of the ortho volume */
	glClear(GL_COLOR_BUFFER_BIT);
	{
		GLfloat v[] = { 8, 8, -3, 56, 8, -3, 56, 56, 3, 8, 56, 3 };	/* z from -3 to 3: only |z|<=1 visible */

		glColor4f(0, 1, 1, 1);
		glVertexPointer(3, GL_FLOAT, 0, v);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		/* z = -1 at y = 8 + 48 * (2/6) = 24, z = 1 at y = 40 */
		CHECK(near_rgb(pixel(32, 32), 0, 255, 255, 1), "inside the near/far band: %08x", pixel(32, 32));
		CHECK(near_rgb(pixel(32, 16), 0, 0, 0, 1), "clipped by near: %08x", pixel(32, 16));
		CHECK(near_rgb(pixel(32, 48), 0, 0, 0, 1), "clipped by far: %08x", pixel(32, 48));
		CHECK(near_rgb(pixel(32, 26), 0, 255, 255, 1) && near_rgb(pixel(32, 38), 0, 255, 255, 1), "band edges");
	}
	/* perspective: a triangle partly behind the eye must not blow up */
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glFrustumf(-1, 1, -1, 1, 1, 100);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glClear(GL_COLOR_BUFFER_BIT);
	{
		GLfloat v[] = { -1, -1, -2, 1, -1, -2, 0, 3, 2 };	/* apex behind the eye */

		glColor4f(1, 0, 1, 1);
		glVertexPointer(3, GL_FLOAT, 0, v);
		glDrawArrays(GL_TRIANGLES, 0, 3);
		/* base at z=-2 projects to y_ndc -0.5 (row 16); the near-plane cut at z=-1 to y_ndc 0 (row 32) */
		CHECK(near_rgb(pixel(32, 24), 255, 0, 255, 1), "visible part drawn: %08x", pixel(32, 24));
		CHECK(near_rgb(pixel(32, 40), 0, 0, 0, 1), "beyond the near plane cut: %08x", pixel(32, 40));
		CHECK(near_rgb(pixel(32, 12), 0, 0, 0, 1), "below the base: %08x", pixel(32, 12));
	}
	CHECK(glGetError() == GL_NO_ERROR, "no error");
	teardown();
}

static void test_scissor_and_viewport(void)
{
	printf("scissor and viewport\n");
	setup(0);
	ortho_pixels();
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_SCISSOR_TEST);
	glScissor(16, 16, 16, 16);
	glClearColor(1, 1, 1, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	CHECK(near_rgb(pixel(20, 20), 255, 255, 255, 0), "scissored clear inside: %08x", pixel(20, 20));
	CHECK(near_rgb(pixel(8, 8), 0, 0, 0, 0) && near_rgb(pixel(40, 40), 0, 0, 0, 0), "scissored clear outside");
	glColor4f(1, 0, 0, 1);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(20, 20), 255, 0, 0, 0), "scissored draw inside: %08x", pixel(20, 20));
	CHECK(near_rgb(pixel(15, 20), 0, 0, 0, 0) && near_rgb(pixel(32, 20), 0, 0, 0, 0), "scissored draw outside: %08x %08x", pixel(15, 20), pixel(32, 20));
	glDisable(GL_SCISSOR_TEST);
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glViewport(32, 0, 32, 32);	/* bottom-right quarter */
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glColor4f(0, 1, 0, 1);
	draw_quad(-2, -2, 2, 2, 0);	/* covers the whole clip volume: must be confined to the viewport */
	CHECK(near_rgb(pixel(40, 8), 0, 255, 0, 0), "inside the viewport: %08x", pixel(40, 8));
	CHECK(near_rgb(pixel(8, 8), 0, 0, 0, 0) && near_rgb(pixel(40, 40), 0, 0, 0, 0), "outside the viewport");
	CHECK(near_rgb(pixel(32, 0), 0, 255, 0, 0) && near_rgb(pixel(63, 31), 0, 255, 0, 0), "viewport corners");
	teardown();
}

static void test_cull(void)
{
	printf("culling\n");
	setup(0);
	ortho_pixels();
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_CULL_FACE);
	glColor4f(1, 1, 1, 1);
	draw_quad(8, 8, 56, 56, 0);		/* CCW: front */
	CHECK(near_rgb(pixel(32, 32), 255, 255, 255, 0), "CCW front face drawn");
	glClear(GL_COLOR_BUFFER_BIT);
	draw_quad(56, 8, 8, 56, 0);		/* CW */
	CHECK(near_rgb(pixel(32, 32), 0, 0, 0, 0), "CW back face culled: %08x", pixel(32, 32));
	glFrontFace(GL_CW);
	draw_quad(56, 8, 8, 56, 0);
	CHECK(near_rgb(pixel(32, 32), 255, 255, 255, 0), "CW is front with glFrontFace(GL_CW)");
	glCullFace(GL_FRONT);
	glClear(GL_COLOR_BUFFER_BIT);
	draw_quad(56, 8, 8, 56, 0);
	CHECK(near_rgb(pixel(32, 32), 0, 0, 0, 0), "cull front");
	teardown();
}

static void test_lighting(void)
{
	static const GLfloat dir[] = { 0, 0, 1, 0 }, white[] = { 1, 1, 1, 1 }, black[] = { 0, 0, 0, 1 };
	float v[4];

	printf("lighting\n");
	setup(0);
	ortho_pixels();
	glEnable(GL_LIGHTING);
	glEnable(GL_LIGHT0);
	glLightfv(GL_LIGHT0, GL_POSITION, dir);
	glLightfv(GL_LIGHT0, GL_DIFFUSE, white);
	glLightfv(GL_LIGHT0, GL_AMBIENT, black);
	glLightModelfv(GL_LIGHT_MODEL_AMBIENT, black);
	glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, black);
	{
		static const GLfloat d[] = { 1, 0.5f, 0, 1 };

		glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, d);
	}
	glNormal3f(0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(32, 32), 255, 128, 0, 1), "diffuse, normal towards the light: %08x", pixel(32, 32));
	glNormal3f(0.f, 0.70710678f, 0.70710678f);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(32, 32), 180, 90, 0, 2), "diffuse at 45 degrees: %08x", pixel(32, 32));
	glNormal3f(0, 0, -1);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(32, 32), 0, 0, 0, 1), "facing away: black: %08x", pixel(32, 32));
	/* the modelview rotates normals: rotate 90 about x maps +y to +z */
	glMatrixMode(GL_MODELVIEW);
	glPushMatrix();
	glRotatef(90, 1, 0, 0);
	glNormal3f(0, 1, 0);
	{
		GLfloat q[] = { 0, 0, 0, 64, 0, 0, 64, 0, -64, 0, 0, -64 };	/* rotated into the xy plane */

		glVertexPointer(3, GL_FLOAT, 0, q);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
	}
	glPopMatrix();
	CHECK(near_rgb(pixel(32, 32), 255, 128, 0, 1), "normal transformed by the modelview: %08x", pixel(32, 32));
	/* GL_NORMALIZE with a scaled modelview */
	glPushMatrix();
	glScalef(0.1f, 0.1f, 0.1f);
	glNormal3f(0, 0, 1);
	glEnable(GL_NORMALIZE);
	draw_quad(0, 0, 640, 640, 0);
	glPopMatrix();
	CHECK(near_rgb(pixel(32, 32), 255, 128, 0, 1), "GL_NORMALIZE under scale: %08x", pixel(32, 32));
	glDisable(GL_NORMALIZE);
	/* specular highlight: light along +z, normal +z, shininess: white added */
	glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, white);
	glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 10.f);
	glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, black);
	glNormal3f(0, 0, 1);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(32, 32), 255, 255, 255, 1), "specular: %08x", pixel(32, 32));
	/* colour material */
	glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, black);
	glEnable(GL_COLOR_MATERIAL);
	glColor4f(0, 0, 1, 1);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(32, 32), 0, 0, 255, 1), "colour material diffuse: %08x", pixel(32, 32));
	glDisable(GL_COLOR_MATERIAL);
	/* a point light with attenuation: half as bright at distance 1 with linear att 1 */
	{
		static const GLfloat p[] = { 32, 32, 1, 1 };
		static const GLfloat d[] = { 1, 1, 1, 1 };

		glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, d);
		glLightfv(GL_LIGHT0, GL_POSITION, p);
		glLightf(GL_LIGHT0, GL_LINEAR_ATTENUATION, 1.f);
		glClear(GL_COLOR_BUFFER_BIT);
		{
			GLfloat q[] = { 32, 32, 0 };	/* a point exactly below the light */

			glVertexPointer(3, GL_FLOAT, 0, q);
			glPointSize(4);
			glDrawArrays(GL_POINTS, 0, 1);
		}
		CHECK(near_rgb(pixel(32, 32), 128, 128, 128, 2), "point light attenuation: %08x", pixel(32, 32));
	}
	glGetLightfv(GL_LIGHT0, GL_LINEAR_ATTENUATION, v);
	CHECK(v[0] == 1.f, "glGetLight");
	CHECK(glGetError() == GL_NO_ERROR, "no error");
	teardown();
}

/*
 * Object names: glGen* gives the lowest free names (a deleted name comes
 * back), takes them at once, and glIsTexture/glIsBuffer say no until the
 * first bind.
 */
static void test_names(void)
{
	GLuint t[4], u, b[3], f[2], r[2], x;

	printf("object names (lowest free, reused)\n");
	setup(0);
	glGenTextures(3, t);
	CHECK(t[0] && t[1] == t[0] + 1 && t[2] == t[0] + 2, "three textures in a row (%u %u %u)", t[0], t[1], t[2]);
	glGenTextures(1, &t[3]);
	CHECK(t[3] != t[0] && t[3] != t[1] && t[3] != t[2], "a generated name is taken before it is bound");
	CHECK(!glIsTexture(t[1]), "not a texture before the first bind");
	glBindTexture(GL_TEXTURE_2D, t[1]);
	CHECK(glIsTexture(t[1]), "a texture after it");
	glDeleteTextures(1, &t[1]);
	glGenTextures(1, &u);
	CHECK(u == t[1], "the deleted name comes back (%u, was %u)", u, t[1]);
	glDeleteTextures(1, &t[0]);	/* never bound */
	glDeleteTextures(1, &t[2]);
	glGenTextures(1, &x);
	CHECK(x == t[0], "the lowest of two free names (%u, wanted %u)", x, t[0]);
	glBindTexture(GL_TEXTURE_2D, t[2]);	/* a name of the application's own choosing */
	glGenTextures(1, &t[0]);
	CHECK(t[0] != t[2] && t[0] != x && t[0] != u && t[0] != t[3], "a name made by binding is not given out (%u)", t[0]);
	glBindTexture(GL_TEXTURE_2D, 0);
	glDeleteTextures(1, &t[0]); glDeleteTextures(1, &t[2]); glDeleteTextures(1, &t[3]);
	glDeleteTextures(1, &u); glDeleteTextures(1, &x);

	glGenBuffers(3, b);
	CHECK(b[1] == b[0] + 1 && b[2] == b[0] + 2 && !glIsBuffer(b[0]), "three buffers in a row, none bound yet");
	glBindBuffer(GL_ARRAY_BUFFER, b[0]);
	CHECK(glIsBuffer(b[0]), "a buffer after the bind");
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glDeleteBuffers(1, &b[0]);
	glGenBuffers(1, &x);
	CHECK(x == b[0], "the deleted buffer name comes back");
	glDeleteBuffers(1, &x); glDeleteBuffers(2, &b[1]);

	glGenFramebuffersOES(2, f);
	glGenRenderbuffersOES(2, r);
	glDeleteFramebuffersOES(1, &f[0]);
	glDeleteRenderbuffersOES(1, &r[0]);
	glGenFramebuffersOES(1, &x);
	CHECK(x == f[0], "the deleted framebuffer name comes back");
	glDeleteFramebuffersOES(1, &x);
	glGenRenderbuffersOES(1, &x);
	CHECK(x == r[0], "the deleted renderbuffer name comes back");
	glDeleteRenderbuffersOES(1, &x);
	glDeleteFramebuffersOES(1, &f[1]);
	glDeleteRenderbuffersOES(1, &r[1]);
	CHECK(glGetError() == GL_NO_ERROR, "no error");
}

static void test_texture(void)
{
	static const GLfloat uv01[] = { 0, 0, 1, 0, 1, 1, 0, 1 }, uv02[] = { 0, 0, 2, 0, 2, 1, 0, 1 };
	GLubyte img[4 * 4 * 4];
	GLushort img565[16 * 16];
	GLuint t[2];
	int i;

	printf("textures\n");
	setup(0);
	ortho_pixels();
	for (i = 0; i < 16; i++) {	/* left half red, right half blue; 4x4 (replicated to 8x8 storage) */
		int x = i % 4;

		img[i * 4] = x < 2 ? 255 : 0; img[i * 4 + 1] = 0; img[i * 4 + 2] = x < 2 ? 0 : 255; img[i * 4 + 3] = 255;
	}
	glGenTextures(2, t);
	glBindTexture(GL_TEXTURE_2D, t[0]);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glEnable(GL_TEXTURE_2D);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, 0, uv01);	/* (client arrays must outlive the draw calls) */
	glColor4f(1, 1, 1, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(16, 32), 255, 0, 0, 0), "REPLACE-like modulate by white, left: %08x", pixel(16, 32));
	CHECK(near_rgb(pixel(48, 32), 0, 0, 255, 0), "right: %08x", pixel(48, 32));
	glColor4f(0.5f, 0.5f, 0.5f, 1);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(16, 32), 128, 0, 0, 1), "MODULATE halves: %08x", pixel(16, 32));
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(16, 32), 255, 0, 0, 0), "REPLACE ignores the colour: %08x", pixel(16, 32));
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glColor4f(1, 1, 1, 1);
	/* repeat wrap: uv 0..2 tiles twice */
	{
		glTexCoordPointer(2, GL_FLOAT, 0, uv02);
		draw_quad(0, 0, 64, 64, 0);
		CHECK(near_rgb(pixel(8, 32), 255, 0, 0, 0) && near_rgb(pixel(24, 32), 0, 0, 255, 0) &&
		      near_rgb(pixel(40, 32), 255, 0, 0, 0) && near_rgb(pixel(56, 32), 0, 0, 255, 0), "GL_REPEAT tiles");
		/* clamp to edge: with an 8x8 image (a 4x4 one is replicated in its 8x8 storage, so clamping
		 * beyond u = 1 would show the replica: a documented limitation) */
		{
			GLubyte img8[8 * 8 * 4];
			int k;

			for (k = 0; k < 64; k++) {
				img8[k * 4] = (k % 8) < 4 ? 255 : 0; img8[k * 4 + 1] = 0;
				img8[k * 4 + 2] = (k % 8) < 4 ? 0 : 255; img8[k * 4 + 3] = 255;
			}
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, img8);
		}
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		draw_quad(0, 0, 64, 64, 0);
		CHECK(near_rgb(pixel(8, 32), 255, 0, 0, 0) && near_rgb(pixel(24, 32), 0, 0, 255, 0), "8x8 image");
		CHECK(near_rgb(pixel(40, 32), 0, 0, 255, 0) && near_rgb(pixel(56, 32), 0, 0, 255, 0), "CLAMP_TO_EDGE holds the edge: %08x %08x", pixel(40, 32), pixel(56, 32));
	}
	/* RGB565 upload */
	for (i = 0; i < 256; i++)
		img565[i] = (i % 16) < 8 ? 0x07e0 : 0xf800;	/* green | red */
	glBindTexture(GL_TEXTURE_2D, t[1]);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, img565);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexCoordPointer(2, GL_FLOAT, 0, uv01);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(16, 32), 0, 255, 0, 0) && near_rgb(pixel(48, 32), 255, 0, 0, 0), "RGB565: %08x %08x", pixel(16, 32), pixel(48, 32));
	/* sub image */
	{
		GLushort blue[4] = { 0x001f, 0x001f, 0x001f, 0x001f };

		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, blue);
		draw_quad(0, 0, 64, 64, 0);
		CHECK(near_rgb(pixel(2, 2), 0, 0, 255, 0) && near_rgb(pixel(16, 32), 0, 255, 0, 0), "TexSubImage: %08x", pixel(2, 2));
	}
	/* alpha texture + blending */
	{
		GLubyte a[64];
		GLuint ta;

		for (i = 0; i < 64; i++)
			a[i] = (i % 8) < 4 ? 0 : 255;
		glGenTextures(1, &ta);
		glBindTexture(GL_TEXTURE_2D, ta);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, 8, 8, 0, GL_ALPHA, GL_UNSIGNED_BYTE, a);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glColor4f(1, 1, 1, 1);
		draw_quad(0, 0, 64, 64, 0);
		CHECK(near_rgb(pixel(16, 32), 0, 0, 0, 1) && near_rgb(pixel(48, 32), 255, 255, 255, 1), "A8 texture modulates alpha: %08x %08x", pixel(16, 32), pixel(48, 32));
		glDisable(GL_BLEND);
	}
	CHECK(glGetError() == GL_NO_ERROR, "no error (%#x)", glGetError());
	glDeleteTextures(2, t);
	CHECK(!glIsTexture(t[0]), "deleted");
	teardown();
}

static void test_blend_alpha_fog(void)
{
	printf("blending, alpha test, fog\n");
	setup(0);
	ortho_pixels();
	glClearColor(0, 0, 1, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(1, 0, 0, 0.5f);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(32, 32), 128, 0, 127, 2), "50%% red over blue: %08x", pixel(32, 32));
	glBlendFunc(GL_ONE, GL_ONE);
	glColor4f(0, 1, 0, 1);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(32, 32), 128, 255, 127, 2), "additive: %08x", pixel(32, 32));
	glDisable(GL_BLEND);
	glEnable(GL_ALPHA_TEST);
	glAlphaFunc(GL_GREATER, 0.6f);
	glColor4f(1, 1, 1, 0.5f);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(32, 32), 128, 255, 127, 2), "alpha test rejects 0.5: %08x", pixel(32, 32));
	glColor4f(1, 1, 1, 0.7f);
	draw_quad(0, 0, 64, 64, 0);
	CHECK(near_rgb(pixel(32, 32), 255, 255, 255, 0), "alpha test passes 0.7");
	glDisable(GL_ALPHA_TEST);
	/* linear fog folded into the vertex colour: z = 0 (ortho eye z 0) -> fully in fog at start 0? use start -1 end 1 */
	{
		static const GLfloat fc[] = { 0, 1, 0, 1 };

		glEnable(GL_FOG);
		glFogf(GL_FOG_MODE, GL_LINEAR);
		glFogf(GL_FOG_START, 0.f);
		glFogf(GL_FOG_END, 1.f);
		glFogfv(GL_FOG_COLOR, fc);
		glColor4f(1, 0, 0, 1);
		draw_quad(0, 0, 64, 64, -0.5f);	/* eye z = -0.5 -> f = 0.5 */
		CHECK(near_rgb(pixel(32, 32), 128, 128, 0, 2), "fog 50%%: %08x", pixel(32, 32));
		glDisable(GL_FOG);
	}
	teardown();
}

static void test_lines_points(void)
{
	printf("lines and points\n");
	setup(0);
	ortho_pixels();
	glClear(GL_COLOR_BUFFER_BIT);
	glColor4f(1, 1, 1, 1);
	{
		GLfloat v[] = { 8, 32, 56, 32 };

		glEnableClientState(GL_VERTEX_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, v);
		glLineWidth(4);
		glDrawArrays(GL_LINES, 0, 2);
		CHECK(near_rgb(pixel(32, 32), 255, 255, 255, 0) && near_rgb(pixel(32, 30), 255, 255, 255, 0), "4 px line: %08x", pixel(32, 32));
		CHECK(near_rgb(pixel(32, 36), 0, 0, 0, 0) && near_rgb(pixel(4, 32), 0, 0, 0, 0), "line extent");
	}
	{
		GLfloat p[] = { 48, 48 };

		glVertexPointer(2, GL_FLOAT, 0, p);
		glPointSize(6);
		glDrawArrays(GL_POINTS, 0, 1);
		CHECK(near_rgb(pixel(48, 48), 255, 255, 255, 0) && near_rgb(pixel(46, 46), 255, 255, 255, 0), "point");
		CHECK(near_rgb(pixel(52, 52), 0, 0, 0, 0), "point extent");
	}
	teardown();
}

static void test_vbo_elements(void)
{
	GLuint b[2];
	GLfloat v[] = { 8, 8, 56, 8, 56, 56, 8, 56 };
	GLushort idx[] = { 0, 1, 2, 0, 2, 3 };

	printf("VBOs and DrawElements\n");
	setup(0);
	ortho_pixels();
	glClear(GL_COLOR_BUFFER_BIT);
	glGenBuffers(2, b);
	glBindBuffer(GL_ARRAY_BUFFER, b[0]);
	glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);
	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(2, GL_FLOAT, 0, (void *)0);
	glColor4f(0, 1, 1, 1);
	glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (void *)0);
	CHECK(near_rgb(pixel(32, 32), 0, 255, 255, 0), "drawn from VBOs: %08x", pixel(32, 32));
	glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(float) * 2, (GLfloat[]){ 40, 40 });
	glClear(GL_COLOR_BUFFER_BIT);
	glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, (void *)0);
	CHECK(near_rgb(pixel(12, 12), 0, 0, 0, 0), "BufferSubData moved the corner: %08x", pixel(12, 12));
	{
		GLint sz;

		glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &sz);
		CHECK(sz == (GLint)sizeof(v), "buffer size %d", sz);
	}
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	glDeleteBuffers(2, b);
	CHECK(!glIsBuffer(b[0]), "deleted");
	/* byte indices from client memory, fixed-point vertices */
	{
		GLfixed fv[] = { 8 << 16, 8 << 16, 56 << 16, 8 << 16, 56 << 16, 56 << 16 };
		GLubyte bi[] = { 0, 1, 2 };

		glVertexPointer(2, GL_FIXED, 0, fv);
		glColor4x(1 << 16, 0, 0, 1 << 16);
		glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_BYTE, bi);
		CHECK(near_rgb(pixel(40, 20), 255, 0, 0, 0), "fixed point + byte indices: %08x", pixel(40, 20));
	}
	CHECK(glGetError() == GL_NO_ERROR, "no error");
	teardown();
}

static void test_errors_and_gets(void)
{
	GLint i[4];
	GLboolean b;
	GLfloat f[4];

	printf("errors and queries\n");
	setup(1);
	glEnable(0x1234);
	CHECK(glGetError() == GL_INVALID_ENUM, "bad enable");
	CHECK(glGetError() == GL_NO_ERROR, "error cleared");
	glDepthFunc(GL_LINEAR);
	CHECK(glGetError() == GL_INVALID_ENUM, "bad depth func");
	glBlendFunc(GL_SRC_COLOR, GL_ONE);
	CHECK(glGetError() == GL_INVALID_ENUM, "SRC_COLOR as src factor");
	glBlendFunc(GL_DST_COLOR, GL_SRC_COLOR);
	CHECK(glGetError() == GL_NO_ERROR, "valid factors");
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 3, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	CHECK(glGetError() == GL_NO_ERROR, "non power of two at level 0 (limited NPOT)");
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	CHECK(glGetError() == GL_INVALID_OPERATION, "internalformat != format");
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, i);
	CHECK(i[0] == 1024, "max texture size %d", i[0]);
	glGetIntegerv(GL_MAX_LIGHTS, i);
	CHECK(i[0] == 8, "max lights");
	glGetIntegerv(GL_VIEWPORT, i);
	CHECK(i[2] == W && i[3] == H, "initial viewport %d %d", i[2], i[3]);
	glGetIntegerv(GL_DEPTH_BITS, i);
	CHECK(i[0] == 24, "depth bits %d", i[0]);
	glGetBooleanv(GL_DEPTH_TEST, &b);
	CHECK(!b, "depth test off by default");
	glGetFloatv(GL_COLOR_CLEAR_VALUE, f);
	CHECK(f[0] == 0 && f[3] == 0, "clear colour default");
	CHECK(glIsEnabled(GL_DITHER), "dither on by default");
	CHECK(!glIsEnabled(GL_VERTEX_ARRAY), "vertex array off by default");
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glEnableClientState(GL_NORMAL_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	CHECK(glIsEnabled(GL_VERTEX_ARRAY) && glIsEnabled(GL_COLOR_ARRAY) &&
	      glIsEnabled(GL_NORMAL_ARRAY) && glIsEnabled(GL_TEXTURE_COORD_ARRAY),
	      "glIsEnabled reflects enabled client arrays");
	glClientActiveTexture(GL_TEXTURE1);
	CHECK(!glIsEnabled(GL_TEXTURE_COORD_ARRAY), "texcoord array on unit 1 off by default");
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	CHECK(glIsEnabled(GL_TEXTURE_COORD_ARRAY), "glIsEnabled reflects unit 1 texcoord array");
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glClientActiveTexture(GL_TEXTURE0);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_NORMAL_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	CHECK(!glIsEnabled(GL_VERTEX_ARRAY) && !glIsEnabled(GL_TEXTURE_COORD_ARRAY),
	      "glIsEnabled reflects disabled client arrays");
	CHECK(glGetError() == GL_NO_ERROR, "no error before invalid glEnable");
	glEnable(GL_VERTEX_ARRAY);
	CHECK(glGetError() == GL_INVALID_ENUM, "glEnable rejects client array");
	CHECK(!strcmp((const char *)glGetString(GL_VERSION), "OpenGL ES-CM 1.1"), "version string");
	glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT_OES, i);
	CHECK(i[0] == GL_RGBA, "read format");
	CHECK(glGetError() == GL_NO_ERROR, "no error");
	teardown();
}

/* ------------------------------------------------------ TA stream tests */

/* Build a frame through the real MBX backend (host stub) and inspect the words. */

/* ------------------------------------------------------ pixmap surfaces */

static void test_pixmap(void)
{
	EGLint n, attribs[] = { EGL_RED_SIZE, 8, EGL_DEPTH_SIZE, 0, EGL_NONE };
	EGLConfig cfg;
	struct p1i_buf b1, b2;
	uint32_t *buf = p1i_alloc(1000, 64 * 64 * 4 + 64 * 32 * 4, 0, &b1) ? NULL : b1.cpu;
	uint32_t *buf2 = p1i_alloc(1000, 32 * 32 * 4, 0, &b2) ? NULL : b2.cpu;
	struct p1i_native_pixmap pm = { .gpu_addr = b1.gpu, .cpu = buf, .width = 64, .height = 64, .stride = 256,
					.format = P1I_PIXMAP_XRGB8888 };
	struct p1i_native_pixmap bad = pm, pm2 = { .gpu_addr = b2.gpu, .cpu = buf2, .width = 32, .height = 32,
						  .stride = 128, .format = P1I_PIXMAP_ARGB8888 };
	EGLSurface ps;
	GLubyte a[8 * 8];
	GLuint t;
	int i;

	printf("pixmap surfaces\n");
	for (i = 0; i < 64 * 64; i++)	/* CPU pattern: rows alternate red / blue */
		buf[i] = (i / 64) & 1 ? 0xff0000ff : 0xffff0000;
	for (i = 0; i < 32 * 32; i++)
		buf2[i] = 0xff00ff00;
	dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	eglInitialize(dpy, NULL, NULL);
	eglChooseConfig(dpy, attribs, &cfg, 1, &n);
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
	bad.stride = 96;
	CHECK(eglCreatePixmapSurface(dpy, cfg, &bad, NULL) == EGL_NO_SURFACE && eglGetError() == EGL_BAD_NATIVE_PIXMAP,
	      "stride not a multiple of 64 rejected");
	ps = eglCreatePixmapSurface(dpy, cfg, &pm, NULL);
	CHECK(ps != EGL_NO_SURFACE, "pixmap surface created");
	CHECK(eglMakeCurrent(dpy, ps, ps, ctx), "current");
	eglQuerySurface(dpy, ps, EGL_WIDTH, &n);
	CHECK(n == 64, "width %d", n);
	/* the background is the CPU pattern: untouched where nothing is drawn */
	ortho_pixels();
	CHECK(near_rgb(pixel(5, 63), 255, 0, 0, 0) && near_rgb(pixel(5, 62), 0, 0, 255, 0), "existing pixels are the background: %08x %08x", pixel(5, 63), pixel(5, 62));
	/* a blended A8 quad: alpha 0 left half, 255 right half, white */
	for (i = 0; i < 64; i++)
		a[i] = (i % 8) < 4 ? 0 : 255;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, 8, 8, 0, GL_ALPHA, GL_UNSIGNED_BYTE, a);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glEnable(GL_TEXTURE_2D);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	{
		static const GLfloat uv[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glTexCoordPointer(2, GL_FLOAT, 0, uv);
	}
	glColor4f(1, 1, 1, 1);
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, 64, 32);		/* bottom half only */
	draw_quad(0, 0, 64, 64, 0);
	glFinish();
	CHECK(near_rgb(pixel(48, 10), 255, 255, 255, 0), "A8 alpha 255 half: white: %08x", pixel(48, 10));
	CHECK(near_rgb(pixel(16, 11), 255, 0, 0, 0) || near_rgb(pixel(16, 11), 0, 0, 255, 0), "alpha 0 half keeps the background: %08x", pixel(16, 11));
	CHECK(near_rgb(pixel(48, 50), 255, 0, 0, 0) || near_rgb(pixel(48, 50), 0, 0, 255, 0), "scissored out: %08x", pixel(48, 50));
	CHECK(buf[(63 - 10) * 64 + 48] == 0xffffffff, "written into the caller's memory: %08x", buf[(63 - 10) * 64 + 48]);
	/* retarget to another buffer */
	CHECK(p1i_egl_pixmap_retarget(ps, &pm2) == 0, "retarget");
	glDisable(GL_SCISSOR_TEST);
	glViewport(0, 0, 32, 32);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0, 32, 0, 32, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glColor4f(1, 0, 0, 0.5f);
	glDisable(GL_TEXTURE_2D);
	draw_quad(0, 0, 32, 32, 0);
	glFinish();
	CHECK(near_rgb(pixel(10, 10), 128, 127, 0, 2), "half red over green in the second target: %08x", pixel(10, 10));
	CHECK(buf[(63 - 10) * 64 + 48] == 0xffffffff, "first target untouched");
	CHECK(glGetError() == GL_NO_ERROR, "no GL error");
	eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglDestroySurface(dpy, ps);
	eglDestroyContext(dpy, ctx);
	eglTerminate(dpy);
	p1i_free(1000, &b1);
	p1i_free(1000, &b2);
}

/* GL_OES_framebuffer_object: renderbuffers, render-to-texture, orientation. */
static void test_fbo(void)
{
	GLuint fb, rb[2], tex, tex2;
	GLint v;
	uint8_t px[4];

	printf("framebuffer objects\n");
	setup(1);
	CHECK(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_OES_framebuffer_object") != NULL,
	      "extension advertised");
	/* the window: grey */
	glClearColor(0.25f, 0.25f, 0.25f, 1);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	/* colour + depth renderbuffers, 32 x 16 */
	glGenFramebuffersOES(1, &fb);
	glGenRenderbuffersOES(2, rb);
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
	CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT_OES,
	      "empty FBO is incomplete");
	glBindRenderbufferOES(GL_RENDERBUFFER_OES, rb[0]);
	glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_RGBA8_OES, 32, 16);
	glGetRenderbufferParameterivOES(GL_RENDERBUFFER_OES, GL_RENDERBUFFER_WIDTH_OES, &v);
	CHECK(v == 32, "renderbuffer width %d", v);
	glFramebufferRenderbufferOES(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_RENDERBUFFER_OES, rb[0]);
	glBindRenderbufferOES(GL_RENDERBUFFER_OES, rb[1]);
	glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_DEPTH_COMPONENT16_OES, 32, 8);
	glFramebufferRenderbufferOES(GL_FRAMEBUFFER_OES, GL_DEPTH_ATTACHMENT_OES, GL_RENDERBUFFER_OES, rb[1]);
	CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS_OES,
	      "depth of another size: incomplete dimensions");
	glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_DEPTH_COMPONENT16_OES, 32, 16);
	CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_COMPLETE_OES, "complete");
	glGetIntegerv(GL_FRAMEBUFFER_BINDING_OES, &v);
	CHECK(v == (GLint)fb, "framebuffer binding %d", v);
	glGetFramebufferAttachmentParameterivOES(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES,
						 GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_OES, &v);
	CHECK(v == GL_RENDERBUFFER_OES, "colour attachment type %#x", v);
	glGetIntegerv(GL_DEPTH_BITS, &v);
	CHECK(v > 0, "FBO has depth bits");

	glViewport(0, 0, 32, 16);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0, 32, 0, 16, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glClearColor(1, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glColor4f(0, 1, 0, 1);
	draw_quad(0, 0, 8, 4, 0);		/* bottom-left in GL terms */
	CHECK(near_rgb(pixel(2, 1), 0, 255, 0, 1), "FBO: drawn quad at the bottom-left %08x", pixel(2, 1));
	CHECK(near_rgb(pixel(20, 12), 255, 0, 0, 1), "FBO: clear colour elsewhere %08x", pixel(20, 12));
	/* row order: glReadPixels row 0 is the bottom */
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	CHECK(px[1] == 255 && px[0] == 0, "FBO bottom row is GL row 0");
	/* depth works in the FBO: nearer red, farther blue drawn after */
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LESS);
	glColor4f(1, 0, 1, 1);
	draw_quad(16, 0, 32, 16, 0.5f);		/* glOrthof(.., -1, 1): eye z +0.5 is nearer */
	glColor4f(0, 0, 1, 1);
	draw_quad(16, 0, 32, 16, -0.5f);
	CHECK(near_rgb(pixel(24, 8), 255, 0, 255, 1), "FBO depth test keeps the nearer %08x", pixel(24, 8));
	glDisable(GL_DEPTH_TEST);
	/* culling: CCW in GL is front; cull back keeps it */
	glEnable(GL_CULL_FACE);
	glCullFace(GL_BACK);
	glColor4f(1, 1, 0, 1);
	draw_quad(8, 8, 16, 16, 0);		/* CCW */
	CHECK(near_rgb(pixel(12, 12), 255, 255, 0, 1), "FBO: a front face survives back culling %08x",
	      pixel(12, 12));
	glDisable(GL_CULL_FACE);
	/* scissored clear lands on GL rows */
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 12, 4, 4);
	glClearColor(0, 1, 1, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glDisable(GL_SCISSOR_TEST);
	CHECK(near_rgb(pixel(1, 14), 0, 255, 255, 1) && near_rgb(pixel(1, 2), 0, 255, 0, 1),
	      "FBO: scissored clear at the top-left only %08x %08x", pixel(1, 14), pixel(1, 2));

	/* touchHLE's present: copy the FBO into a texture, draw it in the window */
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 32, 16, 0);
	CHECK(glGetError() == GL_NO_ERROR, "copy from the FBO");

	/* back to the window: its contents are untouched */
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);
	glViewport(0, 0, W, H);
	ortho_pixels();
	CHECK(near_rgb(pixel(40, 40), 64, 64, 64, 1), "window untouched by FBO drawing %08x", pixel(40, 40));
	{
		GLfloat vtx[] = { 0, 0, 64, 0, 64, 32, 0, 32 };
		GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glEnable(GL_TEXTURE_2D);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, vtx);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisable(GL_TEXTURE_2D);
	}
	CHECK(near_rgb(pixel(4, 2), 0, 255, 0, 1), "copied FBO image upright: green bottom-left %08x", pixel(4, 2));
	CHECK(near_rgb(pixel(2, 29), 0, 255, 255, 1), "copied FBO image upright: cyan top-left %08x", pixel(2, 29));
	CHECK(near_rgb(pixel(40, 8), 255, 0, 0, 1) || near_rgb(pixel(40, 8), 255, 0, 255, 1),
	      "copied FBO image: right half %08x", pixel(40, 8));

	/* render to texture */
	glGenTextures(1, &tex2);
	glBindTexture(GL_TEXTURE_2D, tex2);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, NULL);
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
	glFramebufferTexture2DOES(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_TEXTURE_2D, tex2, 0);
	glFramebufferRenderbufferOES(GL_FRAMEBUFFER_OES, GL_DEPTH_ATTACHMENT_OES, GL_RENDERBUFFER_OES, 0);
	CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_COMPLETE_OES,
	      "texture attachment complete (565 texture re-laid-out)");
	glViewport(0, 0, 16, 16);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0, 16, 0, 16, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glClearColor(0, 0, 1, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glColor4f(1, 1, 1, 1);
	draw_quad(0, 0, 8, 8, 0);		/* white bottom-left quarter */
	{
		/* what the backend is told about where draws land (small frames) */
		struct backend *be = gl_cur->be;
		struct be_extent *e = gl_cur->target->ext;
		uint8_t texel[4] = { 255, 255, 255, 255 };

		CHECK(e != NULL, "a texture target carries its extent record");
		CHECK(be->ext_w == 16 && be->ext_h == 16, "draw extent: the viewport (%u x %u)", be->ext_w, be->ext_h);
		glViewport(0, 0, 8, 4);
		draw_quad(0, 0, 2, 2, 0);
		CHECK(be->ext_w == 8 && be->ext_h == 4, "draw extent: a smaller viewport, rows as stored (%u x %u)", be->ext_w, be->ext_h);
		glEnable(GL_SCISSOR_TEST);
		glScissor(2, 1, 3, 2);
		draw_quad(0, 0, 2, 2, 0);
		CHECK(be->ext_w == 5 && be->ext_h == 3, "draw extent: the scissor box inside it (%u x %u)", be->ext_w, be->ext_h);
		glDisable(GL_SCISSOR_TEST);
		glViewport(-4, -4, 100, 100);
		draw_quad(0, 0, 0.1f, 0.1f, 0);
		CHECK(be->ext_w == 16 && be->ext_h == 16, "draw extent: never past the target (%u x %u)", be->ext_w, be->ext_h);
		glViewport(0, 0, 16, 16);
		if (e) {
			e->valid = 1;
			glBindTexture(GL_TEXTURE_2D, tex2);
			glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
			CHECK(!e->valid, "an upload into the texture ends what is known about its contents");
			glBindTexture(GL_TEXTURE_2D, 0);
		}
	}
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);
	glViewport(0, 0, 16, 16);
	draw_quad(0, 0, 0.5f, 0.5f, 0);		/* (grey on grey? no: the window's corner, drawn over below) */
	CHECK(gl_cur->target && !gl_cur->target->ext, "the window has no extent record");
	CHECK(gl_cur->be->ext_w == 16 && gl_cur->be->ext_h == (uint32_t)H, "draw extent in a window: rows from the top (%u x %u)",
	      gl_cur->be->ext_w, gl_cur->be->ext_h);
	glViewport(0, 0, W, H);
	ortho_pixels();
	glBindTexture(GL_TEXTURE_2D, tex2);
	draw_quad(0, 0, 0, 0, 0);		/* (nothing) */
	{
		GLfloat vtx[] = { 0, 32, 64, 32, 64, 64, 0, 64 };
		GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glEnable(GL_TEXTURE_2D);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, vtx);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisable(GL_TEXTURE_2D);
	}
	CHECK(near_rgb(pixel(8, 36), 255, 255, 255, 1), "render-to-texture: white at bottom-left %08x", pixel(8, 36));
	CHECK(near_rgb(pixel(56, 60), 0, 0, 255, 1), "render-to-texture: blue at top-right %08x", pixel(56, 60));

	/* deleting the attached texture detaches it */
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
	glDeleteTextures(1, &tex2);
	glGetFramebufferAttachmentParameterivOES(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES,
						 GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE_OES, &v);
	CHECK(v == GL_NONE_OES && glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) != GL_FRAMEBUFFER_COMPLETE_OES,
	      "deleted texture detached (type %#x)", v);
	glClear(GL_COLOR_BUFFER_BIT);		/* incomplete: ignored, no crash */
	draw_quad(0, 0, 4, 4, 0);
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);
	glDeleteFramebuffersOES(1, &fb);
	glDeleteRenderbuffersOES(2, rb);
	glDeleteTextures(1, &tex);
	CHECK(!glIsFramebufferOES(fb) && !glIsRenderbufferOES(rb[0]), "deleted names are gone");
	CHECK(glGetError() == GL_NO_ERROR, "no GL error (%#x)", glGetError());
	teardown();
}

/* EXT_texture_format_BGRA8888: B, G, R, A bytes sample as the right colour. */
static void test_bgra(void)
{
	GLuint tex;
	uint8_t img[8 * 8 * 4];
	int i;

	printf("BGRA textures\n");
	setup(0);
	for (i = 0; i < 64; i++) {
		img[i * 4 + 0] = 200;	/* B */
		img[i * 4 + 1] = 100;	/* G */
		img[i * 4 + 2] = 10;	/* R */
		img[i * 4 + 3] = 255;
	}
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_BGRA_EXT, 8, 8, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, img);
	CHECK(glGetError() == GL_NO_ERROR, "BGRA upload accepted");
	ortho_pixels();
	{
		GLfloat vtx[] = { 0, 0, 64, 0, 64, 64, 0, 64 };
		GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glEnable(GL_TEXTURE_2D);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, vtx);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisable(GL_TEXTURE_2D);
	}
	CHECK(near_rgb(pixel(32, 32), 10, 100, 200, 1), "BGRA texel colour %08x", pixel(32, 32));
	glDeleteTextures(1, &tex);
	teardown();
}

/* Non-power-of-two textures (limited, like APPLE_texture_2D_limited_npot). */
static void test_npot(void)
{
	GLuint tex;
	static uint8_t img[40 * 24 * 4];
	int x, y;

	printf("NPOT textures\n");
	setup(0);
	for (y = 0; y < 24; y++)
		for (x = 0; x < 40; x++) {
			uint8_t *p = img + (y * 40 + x) * 4;

			p[0] = x < 20 ? 255 : 0;	/* left half red, right half green */
			p[1] = x < 20 ? 0 : 255;
			p[2] = y < 12 ? 0 : 255;	/* top half (higher t) gets blue */
			p[3] = 255;
		}
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 40, 24, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
	CHECK(glGetError() == GL_NO_ERROR, "40x24 texture accepted");
	ortho_pixels();
	{
		GLfloat vtx[] = { 0, 0, 64, 0, 64, 64, 0, 64 };
		GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glEnable(GL_TEXTURE_2D);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, vtx);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisable(GL_TEXTURE_2D);
	}
	CHECK(near_rgb(pixel(8, 8), 255, 0, 0, 1), "NPOT: red at the bottom-left %08x", pixel(8, 8));
	CHECK(near_rgb(pixel(56, 8), 0, 255, 0, 1), "NPOT: green at the bottom-right %08x", pixel(56, 8));
	CHECK(near_rgb(pixel(56, 56), 0, 255, 255, 1), "NPOT: whole image spans the quad %08x", pixel(56, 56));
	glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA, 20, 12, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
	CHECK(glGetError() == GL_INVALID_VALUE, "NPOT mip levels refused");
	glDeleteTextures(1, &tex);
	teardown();
}

/* Two contexts taking turns on one surface (SDL: two GL contexts, one window). */
static void test_two_contexts(void)
{
	EGLint n, attribs[] = { EGL_RED_SIZE, 8, EGL_NONE };
	EGLConfig cfg;
	EGLContext c2;

	printf("two contexts on one surface\n");
	setup(0);
	eglGetConfigs(dpy, &cfg, 1, &n);
	eglChooseConfig(dpy, attribs, &cfg, 1, &n);
	c2 = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
	glClearColor(1, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	CHECK(eglMakeCurrent(dpy, surf, surf, c2) == EGL_TRUE, "second context made current on the same surface (%#x)",
	      eglGetError());
	CHECK(near_rgb(pixel(5, 5), 255, 0, 0, 1), "the second context sees the surface %08x", pixel(5, 5));
	glClearColor(0, 1, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	CHECK(eglMakeCurrent(dpy, surf, surf, ctx) == EGL_TRUE, "and back to the first");
	CHECK(near_rgb(pixel(5, 5), 0, 255, 0, 1), "the first context sees the second's drawing %08x", pixel(5, 5));
	eglDestroyContext(dpy, c2);
	teardown();
}

/* A texture re-uploaded at one size (a stream of frames) goes linear after a
 * few uploads; every upload must still sample right. */
static void test_streamed_texture(void)
{
	GLuint tex;
	static uint8_t img[64 * 64 * 4];
	int i, k;

	printf("streamed texture\n");
	setup(0);
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	ortho_pixels();
	for (k = 0; k < 6; k++) {
		uint8_t r = (uint8_t)(40 * k), g = (uint8_t)(250 - 40 * k), b = (uint8_t)(10 + 20 * k);
		GLfloat vtx[] = { 0, 0, 64, 0, 64, 64, 0, 64 };
		GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		for (i = 0; i < 64 * 64; i++) {
			img[i * 4] = r; img[i * 4 + 1] = g; img[i * 4 + 2] = b; img[i * 4 + 3] = 255;
		}
		img[0] = 255; img[1] = 255; img[2] = 255;	/* white texel (0, 0) */
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
		glEnable(GL_TEXTURE_2D);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, vtx);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisable(GL_TEXTURE_2D);
		CHECK(near_rgb(pixel(32, 32), r, g, b, 1), "upload %d samples its own colour %08x", k, pixel(32, 32));
		CHECK(near_rgb(pixel(0, 0), 255, 255, 255, 1), "upload %d keeps texel (0,0) at the bottom-left %08x", k,
		      pixel(0, 0));
	}
	glDeleteTextures(1, &tex);
	teardown();
}

/*
 * Uploads on the MBX backend (host stub: stores in malloc memory, twiddled
 * as on the device). The word-copy paths must leave exactly the bytes the
 * texel-by-texel path leaves, for every format and for rectangles that are
 * not whole 4x4 blocks.
 */
static const struct up_fmt {
	const char *name;
	GLenum format, type;
	int ps;
} up_fmts[] = {
	{ "RGB565", GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2 },
	{ "RGBA4444", GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, 2 },
	{ "RGBA5551", GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, 2 },
	{ "LA88", GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, 2 },
	{ "RGBA8888", GL_RGBA, GL_UNSIGNED_BYTE, 4 },
	{ "BGRA8888", GL_BGRA_EXT, GL_UNSIGNED_BYTE, 4 },
	{ "RGB888", GL_RGB, GL_UNSIGNED_BYTE, 3 },
	{ "A8", GL_ALPHA, GL_UNSIGNED_BYTE, 1 },
};

static uint32_t up_rand(void)
{
	static uint32_t x = 0x1234567;

	x ^= x << 13; x ^= x >> 17; x ^= x << 5;
	return x;
}

static void up_fill(uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		p[i] = (uint8_t)(up_rand() >> 8);
}

/* the same uploads into two textures, one by each path (client rows at img + off); 1 if the stores are equal */
static int up_same(const struct up_fmt *f, int tw, int th, const int (*rects)[4], int nrects, int off, int *twiddled)
{
	static uint32_t img32[512 * 512 + 2];
	uint8_t *img = (uint8_t *)img32 + off;
	GLuint tex[2];
	struct gl_texture *t[2];
	uint32_t seed = up_rand() | 1;
	int k, r, same;

	glGenTextures(2, tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, f->ps == 3 ? 1 : f->ps);
	for (k = 0; k < 2; k++) {
		gl_opt_fast_upload = k;		/* 0: texel by texel (the reference) */
		glBindTexture(GL_TEXTURE_2D, tex[k]);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		for (r = -1; r < nrects; r++) {
			int w = r < 0 ? tw : rects[r][2], h = r < 0 ? th : rects[r][3], i;
			uint32_t x = seed + (uint32_t)r * 977;

			for (i = 0; i < w * h * f->ps; i++) {	/* the same bytes for both textures */
				x ^= x << 13; x ^= x >> 17; x ^= x << 5;
				img[i] = (uint8_t)(x >> 8);
			}
			if (r < 0)
				glTexImage2D(GL_TEXTURE_2D, 0, f->format, tw, th, 0, f->format, f->type, img);
			else
				glTexSubImage2D(GL_TEXTURE_2D, 0, rects[r][0], rects[r][1], w, h, f->format, f->type, img);
		}
		t[k] = gl_tex_lookup(gl_cur, tex[k]);
	}
	gl_opt_fast_upload = 1;
	glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
	same = t[0]->store && t[1]->store && t[0]->store_size == t[1]->store_size &&
	       t[0]->twiddled == t[1]->twiddled && t[0]->fmt == t[1]->fmt &&
	       !memcmp(t[0]->store, t[1]->store, t[0]->store_size) && t[0]->has_alpha == t[1]->has_alpha;
	*twiddled = t[1]->twiddled;
	glDeleteTextures(2, tex);
	return same;
}

static void test_uploads_mbx(void)
{
	static const int rects[][4] = {
		{ 0, 0, 256, 224 }, { 3, 5, 121, 67 }, { 4, 8, 64, 32 }, { 1, 1, 2, 2 }, { 0, 17, 256, 239 },
		{ 250, 0, 6, 256 }, { 0, 0, 256, 256 }, { 7, 7, 9, 9 },
	};
	static const int small[][4] = { { 0, 0, 64, 16 }, { 5, 3, 40, 11 }, { 60, 0, 4, 16 }, { 0, 12, 64, 4 } };
	static const int tall[][4] = { { 0, 0, 16, 64 }, { 3, 5, 11, 40 }, { 0, 60, 16, 4 }, { 12, 0, 4, 64 } };
	static const int npot[][4] = { { 0, 0, 320, 480 }, { 13, 21, 300, 401 } };
	static uint16_t frame[256 * 224];
	GLuint tex;
	struct gl_texture *t;
	unsigned i;
	int tw, x, y, bad;

	printf("uploads into MBX stores (word copies, streams, waits)\n");
	int was = getenv("P1I_HOST_MBX") != NULL;

	setenv("P1I_HOST_MBX", "1", 1);
	setup(0);
	for (i = 0; i < sizeof(up_fmts) / sizeof(up_fmts[0]); i++) {
		const struct up_fmt *f = &up_fmts[i];

		CHECK(up_same(f, 256, 256, rects, 8, 0, &tw) && tw, "%s 256x256 twiddled: word copies = texel path", f->name);
		CHECK(up_same(f, 64, 16, small, 4, 0, &tw) && tw, "%s 64x16 (x bits left over)", f->name);
		CHECK(up_same(f, 16, 64, tall, 4, 0, &tw) && tw, "%s 16x64 (y bits left over)", f->name);
		CHECK(up_same(f, 320, 480, npot, 2, 0, &tw) && tw, "%s 320x480 in 512x512", f->name);
		CHECK(up_same(f, 4, 4, NULL, 0, 0, &tw), "%s 4x4 (replicated into 8x8)", f->name);
		CHECK(up_same(f, 256, 256, rects, 8, f->ps == 2 && f->type != GL_UNSIGNED_BYTE ? 2 : 1, &tw) && tw,
		      "%s rows that are not word aligned", f->name);
	}
	/* and against the layout itself: RGB565 texel (x, y) is the client's, at its Morton index */
	up_fill((uint8_t *)frame, sizeof(frame));
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 256, 256, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, NULL);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 224, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, frame);
	t = gl_tex_lookup(gl_cur, tex);
	for (bad = 0, y = 0; y < 256; y++)
		for (x = 0; x < 256; x++) {
			uint32_t idx = 0;
			int b;

			for (b = 0; b < 8; b++)
				idx |= (uint32_t)(y >> b & 1) << (2 * b) | (uint32_t)(x >> b & 1) << (2 * b + 1);
			if (((const uint16_t *)t->store)[idx] != (y < 224 ? frame[y * 256 + x] : 0))
				bad++;
		}
	CHECK(t->twiddled && bad == 0, "RGB565 256x224 frame: every texel at its twiddled place (%d wrong)", bad);

	/* GL_EXT_unpack_subimage: the same frame read in place from a buffer with a longer pitch, and a part of it */
	{
		static uint16_t wide[1024 * 226];
		GLuint tx[3];
		struct gl_texture *tt[3];
		GLint v[3];
		int k;

		CHECK(strstr((const char *)glGetString(GL_EXTENSIONS), "GL_EXT_unpack_subimage") != NULL, "GL_EXT_unpack_subimage advertised");
		memset(wide, 0xa5, sizeof(wide));
		for (y = 0; y < 224; y++)
			memcpy(&wide[(y + 2) * 1024 + 6], &frame[y * 256], 256 * sizeof(uint16_t));
		glGenTextures(3, tx);
		for (k = 0; k < 3; k++) {
			glBindTexture(GL_TEXTURE_2D, tx[k]);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 256, 256, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, NULL);
			tt[k] = gl_tex_lookup(gl_cur, tx[k]);
		}
		/* 0: a pitch of 1024 texels (2048 bytes, a libretro frame buffer), two rows and six texels skipped */
		glBindTexture(GL_TEXTURE_2D, tx[0]);
		glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, 1024);
		glPixelStorei(GL_UNPACK_SKIP_ROWS_EXT, 2);
		glPixelStorei(GL_UNPACK_SKIP_PIXELS_EXT, 6);
		glGetIntegerv(GL_UNPACK_ROW_LENGTH_EXT, &v[0]);
		glGetIntegerv(GL_UNPACK_SKIP_ROWS_EXT, &v[1]);
		glGetIntegerv(GL_UNPACK_SKIP_PIXELS_EXT, &v[2]);
		CHECK(v[0] == 1024 && v[1] == 2 && v[2] == 6, "unpack row length and skips are kept (%d %d %d)", v[0], v[1], v[2]);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 224, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, wide);
		CHECK(tt[0]->store_size == t->store_size && !memcmp(tt[0]->store, t->store, t->store_size),
		      "a frame read from a 1024-texel pitch, rows and texels skipped: the same store as from tight rows");
		/* 1 and 2: a 100 x 50 part at (8, 16), once through the skips, once through the pointer */
		glBindTexture(GL_TEXTURE_2D, tx[1]);
		glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, 256);
		glPixelStorei(GL_UNPACK_SKIP_ROWS_EXT, 16);
		glPixelStorei(GL_UNPACK_SKIP_PIXELS_EXT, 8);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 8, 16, 100, 50, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, frame);
		glBindTexture(GL_TEXTURE_2D, tx[2]);
		glPixelStorei(GL_UNPACK_SKIP_ROWS_EXT, 0);
		glPixelStorei(GL_UNPACK_SKIP_PIXELS_EXT, 0);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 8, 16, 100, 50, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, &frame[16 * 256 + 8]);
		CHECK(!memcmp(tt[1]->store, tt[2]->store, tt[1]->store_size), "a part of an image: skips give what the pointer gives");
		glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, 0);
		glPixelStorei(GL_UNPACK_ROW_LENGTH_EXT, -1);
		CHECK(glGetError() == GL_INVALID_VALUE, "a negative row length is refused");
		glDeleteTextures(3, tx);
		glBindTexture(GL_TEXTURE_2D, tex);
	}

	/* a streamed texture stays twiddled (fast layout for GPU sampling) */
	for (i = 0; i < 5; i++)
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 224, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, frame);
	CHECK(t->twiddled && t->fmt == BE_TEX_RGB565, "a streamed RGB565 texture stays twiddled");
	{
		static const GLfloat vtx[] = { -1, -1, 1, -1, 1, 1, -1, 1 };
		static const GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glEnable(GL_TEXTURE_2D);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, vtx);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		eglSwapBuffers(dpy, surf);
	}

	glDeleteTextures(1, &tex);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisable(GL_TEXTURE_2D);
	teardown();
	if (!was)
		unsetenv("P1I_HOST_MBX");
}

/* Share groups: a texture made in one context is drawn from another. */
static void test_share_group(void)
{
	EGLint n, attribs[] = { EGL_RED_SIZE, 8, EGL_NONE };
	EGLConfig cfg;
	EGLContext c2;
	GLuint tex;
	GLint bound = -1;
	static uint8_t img[8 * 8 * 4];
	int i;

	printf("share groups\n");
	setup(0);
	eglChooseConfig(dpy, attribs, &cfg, 1, &n);
	c2 = eglCreateContext(dpy, cfg, ctx, NULL);
	CHECK(c2 != EGL_NO_CONTEXT, "context sharing with the first (%#x)", eglGetError());
	for (i = 0; i < 64; i++) {
		img[i * 4] = 30; img[i * 4 + 1] = 160; img[i * 4 + 2] = 220; img[i * 4 + 3] = 255;
	}
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
	eglMakeCurrent(dpy, surf, surf, c2);
	CHECK(glIsTexture(tex), "the second context sees the texture name");
	ortho_pixels();
	glBindTexture(GL_TEXTURE_2D, tex);
	{
		GLfloat vtx[] = { 0, 0, 64, 0, 64, 64, 0, 64 };
		GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glEnable(GL_TEXTURE_2D);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, vtx);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisable(GL_TEXTURE_2D);
	}
	CHECK(near_rgb(pixel(32, 32), 30, 160, 220, 1), "drawn from the shared texture %08x", pixel(32, 32));
	glDeleteTextures(1, &tex);
	eglMakeCurrent(dpy, surf, surf, ctx);
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
	CHECK(!glIsTexture(tex) && bound == 0, "deleted in one: gone and unbound in the other (binding %d)", bound);
	eglDestroyContext(dpy, c2);
	glGenTextures(1, &tex);
	CHECK(glGetError() == GL_NO_ERROR, "first context fine after the second is destroyed");
	glDeleteTextures(1, &tex);
	teardown();
}

static void test_window_backed(void)
{
	GLuint fb, rb;
	const GLenum color = GL_COLOR_ATTACHMENT0_OES;

	printf("window-backed renderbuffers\n");
	setup(0);
	glClearColor(0, 0, 1, 1);
	glClear(GL_COLOR_BUFFER_BIT);		/* the surface: blue */
	glGenFramebuffersOES(1, &fb);
	glGenRenderbuffersOES(1, &rb);
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
	glBindRenderbufferOES(GL_RENDERBUFFER_OES, rb);
	glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_RGBA8_OES, W / 2, H);
	glFramebufferRenderbufferOES(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_RENDERBUFFER_OES, rb);
	glRenderbufferWindowBackedN72(rb, GL_TRUE);
	CHECK(glGetError() == GL_INVALID_OPERATION, "size must match the surface");
	glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_RGBA8_OES, W, H);
	glRenderbufferWindowBackedN72(rb, GL_TRUE);
	CHECK(glGetError() == GL_NO_ERROR, "enabled");
	CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_COMPLETE_OES, "complete");
	ortho_pixels();
	glViewport(0, 0, W, H);
	glClearColor(1, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glColor4f(0, 1, 0, 1);
	draw_quad(0, 0, 8, 4, 0);		/* bottom-left in GL terms */
	CHECK(near_rgb(pixel(2, 1), 0, 255, 0, 1), "through the FBO: quad at the bottom-left %08x", pixel(2, 1));
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);
	CHECK(near_rgb(pixel(2, 1), 0, 255, 0, 1), "the surface has the quad, same place %08x", pixel(2, 1));
	CHECK(near_rgb(pixel(W - 3, H - 3), 255, 0, 0, 1), "and the FBO's clear %08x", pixel(W - 3, H - 3));
	/* a new window buffer: the FBO recomposes on its next frame */
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
	gl_window_gen += 2;
	glClearColor(1, 1, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);
	CHECK(near_rgb(pixel(2, 1), 255, 255, 0, 1), "followed the window buffer %08x", pixel(2, 1));
	/* off: own storage again, the surface is left alone */
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
	glRenderbufferWindowBackedN72(rb, GL_FALSE);
	glClearColor(1, 0, 1, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	CHECK(near_rgb(pixel(2, 1), 255, 0, 255, 1), "own storage %08x", pixel(2, 1));
	glDiscardFramebufferEXT(GL_FRAMEBUFFER_OES, 1, &color);
	CHECK(glGetError() == GL_NO_ERROR, "discard accepted");
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);
	CHECK(near_rgb(pixel(2, 1), 255, 255, 0, 1), "surface untouched %08x", pixel(2, 1));
	glDeleteFramebuffersOES(1, &fb);
	glDeleteRenderbuffersOES(1, &rb);
	teardown();
}

static void test_stencil(void)
{
	GLuint fb, crb, srb;
	GLint v = -1;
	uint8_t px[4];

	printf("stencil buffer (API & software)\n");
	setup(1);
	glGetIntegerv(GL_STENCIL_BITS, &v);
	CHECK(v == 0, "default window has 0 stencil bits (got %d)", v);
	glGenFramebuffersOES(1, &fb);
	glGenRenderbuffersOES(1, &crb);
	glGenRenderbuffersOES(1, &srb);
	glBindRenderbufferOES(GL_RENDERBUFFER_OES, crb);
	glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_RGBA8_OES, 32, 32);
	glBindRenderbufferOES(GL_RENDERBUFFER_OES, srb);
	glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_STENCIL_INDEX8_OES, 32, 32);
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
	glFramebufferRenderbufferOES(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_RENDERBUFFER_OES, crb);
	glFramebufferRenderbufferOES(GL_FRAMEBUFFER_OES, GL_STENCIL_ATTACHMENT_OES, GL_RENDERBUFFER_OES, srb);
	CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_COMPLETE_OES, "FBO with stencil complete");
	glGetIntegerv(GL_STENCIL_BITS, &v);
	CHECK(v == 8, "stencil FBO has 8 stencil bits (got %d)", v);

	glViewport(0, 0, 32, 32);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0, 32, 0, 32, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();

	glClearColor(0, 0, 0, 1);
	glClearStencil(0);
	glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

	glEnable(GL_STENCIL_TEST);
	glStencilFunc(GL_ALWAYS, 5, 0xff);
	glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
	glGetIntegerv(GL_STENCIL_FUNC, &v);
	CHECK(v == GL_ALWAYS, "GL_STENCIL_FUNC query");
	glGetIntegerv(GL_STENCIL_REF, &v);
	CHECK(v == 5, "GL_STENCIL_REF query");
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	draw_quad(8, 8, 24, 24, 0);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

	glStencilFunc(GL_EQUAL, 5, 0xff);
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
	glColor4f(0, 1, 0, 1);
	draw_quad(0, 0, 32, 32, 0);
	glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	CHECK(px[1] == 255 && px[0] == 0, "inside stencil mask is green (%02x %02x)", px[0], px[1]);
	glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	CHECK(px[1] == 0 && px[0] == 0, "outside stencil mask stays black (%02x %02x)", px[0], px[1]);

	/* GL_OES_stencil_wrap: DECR_WRAP from 0 wraps to 255 */
	glClearStencil(0);
	glClear(GL_STENCIL_BUFFER_BIT);
	glStencilFunc(GL_ALWAYS, 0, 0xff);
	glStencilOp(GL_KEEP, GL_KEEP, GL_DECR_WRAP_OES);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	draw_quad(0, 0, 8, 8, 0);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glStencilFunc(GL_EQUAL, 255, 0xff);
	glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
	glColor4f(1, 0, 1, 1);
	draw_quad(0, 0, 8, 8, 0);
	glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	CHECK(px[0] == 255 && px[2] == 255, "DECR_WRAP_OES wrapped 0->255");

	glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);
	glDeleteFramebuffersOES(1, &fb);
	glDeleteRenderbuffersOES(1, &crb);
	glDeleteRenderbuffersOES(1, &srb);
	teardown();
}

static void test_dst_alpha(void)
{
	EGLint attr[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
	EGLint pbat[] = { EGL_WIDTH, 32, EGL_HEIGHT, 32, EGL_NONE };
	EGLConfig cfg;
	EGLContext c;
	EGLSurface s;
	EGLint nc = 0, a = -1;
	GLint abits = -1;
	uint8_t px[4];

	printf("destination alpha (EGL_ALPHA_SIZE)\n");
	setup(0);
	CHECK(eglChooseConfig(dpy, attr, &cfg, 1, &nc) && nc == 1, "AR24 config chosen");
	eglGetConfigAttrib(dpy, cfg, EGL_ALPHA_SIZE, &a);
	CHECK(a == 8, "AR24 config EGL_ALPHA_SIZE == 8 (got %d)", a);
	s = eglCreatePbufferSurface(dpy, cfg, pbat);
	c = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
	eglMakeCurrent(dpy, s, s, c);
	glGetIntegerv(GL_ALPHA_BITS, &abits);
	CHECK(abits == 8, "AR24 surface GL_ALPHA_BITS == 8 (got %d)", abits);

	glViewport(0, 0, 32, 32);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0, 32, 0, 32, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glClearColor(0.f, 0.f, 0.f, 0.5f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_BLEND);
	glBlendFunc(GL_DST_ALPHA, GL_ZERO);
	glColor4f(1.f, 0.f, 0.f, 1.f);
	draw_quad(0, 0, 32, 32, 0);
	glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	CHECK(abs((int)px[0] - 128) <= 3, "GL_DST_ALPHA blended red with 0.5 dst alpha (r=%d)", px[0]);

	eglMakeCurrent(dpy, surf, surf, ctx);
	eglDestroySurface(dpy, s);
	eglDestroyContext(dpy, c);
	teardown();
}

static void test_paletted(void)
{
	GLuint tex;
	/* 2x2 PALETTE4_R5_G6_B5 + level -1 (1x1): 16 palette entries (32 bytes) + 2 bytes L0 + 1 byte L1 */
	uint8_t p4[32 + 2 + 1];
	/* 4x4 PALETTE8_RGBA8: 256*4=1024 palette + 16 pixels */
	static uint8_t p8[1024 + 16];
	uint16_t *pal16 = (uint16_t *)p4;
	uint8_t px[4];

	printf("paletted textures\n");
	setup(0);
	ortho_pixels();
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	memset(p4, 0, sizeof(p4));
	pal16[0] = (uint16_t)(31u << 11);		/* red */
	pal16[1] = (uint16_t)(63u << 5);		/* green */
	pal16[2] = (uint16_t)31u;			/* blue */
	pal16[3] = 0xffffu;				/* white */
	p4[32] = 0x01;	/* px(0,0)=0 red, px(1,0)=1 green */
	p4[33] = 0x23;	/* px(0,1)=2 blue, px(1,1)=3 white */
	p4[34] = 0x30;	/* mip L1: px=3 white */
	glCompressedTexImage2D(GL_TEXTURE_2D, -1, GL_PALETTE4_R5_G6_B5_OES, 2, 2, 0, sizeof(p4), p4);
	CHECK(glGetError() == GL_NO_ERROR, "PALETTE4_R5_G6_B5 negative level uploaded");
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	{
		GLfloat v[] = { 0, 0, 16, 0, 16, 16, 0, 16 };
		GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, v);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisableClientState(GL_VERTEX_ARRAY);
	}
	glReadPixels(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	CHECK(px[0] > 240 && px[1] == 0 && px[2] == 0, "PALETTE4 top-left red");
	glReadPixels(12, 12, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	CHECK(px[0] > 240 && px[1] > 240 && px[2] > 240, "PALETTE4 bottom-right white");

	/* CompressedTexSubImage2D rejects paletted formats */
	glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_PALETTE4_R5_G6_B5_OES, 2, p4);
	CHECK(glGetError() == GL_INVALID_OPERATION, "glCompressedTexSubImage2D rejects paletted format");

	memset(p8, 0, sizeof(p8));
	p8[7 * 4 + 0] = 40; p8[7 * 4 + 1] = 180; p8[7 * 4 + 2] = 220; p8[7 * 4 + 3] = 255;
	memset(p8 + 1024, 7, 16);
	glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_PALETTE8_RGBA8_OES, 4, 4, 0, sizeof(p8), p8);
	{
		GLfloat v[] = { 20, 20, 36, 20, 36, 36, 20, 36 };
		GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, v);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisableClientState(GL_VERTEX_ARRAY);
	}
	glReadPixels(28, 28, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	CHECK(px[0] == 40 && px[1] == 180 && px[2] == 220, "PALETTE8_RGBA8 color matches (%d %d %d)", px[0], px[1], px[2]);
	glDeleteTextures(1, &tex);
	teardown();
}

static void test_draw_tex(void)
{
	GLuint tex;
	uint8_t img[4 * 4 * 4];
	GLint crop[4] = { 1, 1, 2, 2 };
	GLint qcrop[4] = { 0 };
	GLint coords[5] = { 10, 10, 0, 20, 20 };

	printf("glDrawTexOES\n");
	setup(0);
	CHECK(eglGetProcAddress("glDrawTexfOES") != NULL, "eglGetProcAddress finds glDrawTexfOES");
	memset(img, 0, sizeof(img));
	for (int y = 1; y < 3; y++)
		for (int x = 1; x < 3; x++) {
			uint8_t *p = &img[(y * 4 + x) * 4];
			p[0] = 200; p[1] = 100; p[2] = 50; p[3] = 255;
		}
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
	glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_CROP_RECT_OES, crop);
	glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_CROP_RECT_OES, qcrop);
	CHECK(memcmp(crop, qcrop, sizeof(crop)) == 0, "crop rect query matches");

	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glDrawTexivOES(coords);
	CHECK(near_rgb(pixel(20, 20), 200, 100, 50, 2), "glDrawTexivOES center matches crop texel (%08x)", pixel(20, 20));
	CHECK(near_rgb(pixel(2, 2), 0, 0, 0, 2), "outside DrawTex remains black");
	glDeleteTextures(1, &tex);
	teardown();
}

static void test_two_sided_lighting(void)
{
	static const GLfloat pos_pos[] = { 0, 0, 1, 0 }, pos_neg[] = { 0, 0, -1, 0 };
	static const GLfloat dif[] = { 1, 1, 1, 1 }, zamb[] = { 0, 0, 0, 1 };
	static const GLfloat mat[] = { 1, 0, 0, 1 };
	static const GLfloat tri_ccw[] = { 10, 10, 0,  30, 10, 0,  20, 30, 0 };
	static const GLfloat tri_cw[]  = { 35, 10, 0,  45, 30, 0,  55, 10, 0 };
	static const GLfloat nrm[] = { 0, 0, 1,  0, 0, 1,  0, 0, 1 };

	printf("two-sided lighting\n");
	setup(0);
	ortho_pixels();
	glEnable(GL_LIGHTING);
	glEnable(GL_LIGHT0);
	glLightModelfv(GL_LIGHT_MODEL_AMBIENT, zamb);
	glLightfv(GL_LIGHT0, GL_AMBIENT, zamb);
	glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
	glLightModelf(GL_LIGHT_MODEL_TWO_SIDE, 1.f);
	glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, zamb);
	glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, mat);

	glLightfv(GL_LIGHT0, GL_POSITION, pos_pos);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_NORMAL_ARRAY);
	glNormalPointer(GL_FLOAT, 0, nrm);
	glVertexPointer(3, GL_FLOAT, 0, tri_ccw);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glVertexPointer(3, GL_FLOAT, 0, tri_cw);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	CHECK(near_rgb(pixel(20, 18), 255, 0, 0, 5), "front CCW lit by +Z light (%08x)", pixel(20, 18));
	CHECK(near_rgb(pixel(45, 18), 0, 0, 0, 5), "back CW unlit by +Z light with TWO_SIDE (%08x)", pixel(45, 18));

	glLightfv(GL_LIGHT0, GL_POSITION, pos_neg);
	glVertexPointer(3, GL_FLOAT, 0, tri_ccw);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glVertexPointer(3, GL_FLOAT, 0, tri_cw);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	CHECK(near_rgb(pixel(20, 18), 0, 0, 0, 5), "front CCW unlit by -Z light (%08x)", pixel(20, 18));
	CHECK(near_rgb(pixel(45, 18), 255, 0, 0, 5), "back CW lit by -Z light with TWO_SIDE (%08x)", pixel(45, 18));
	glDisableClientState(GL_NORMAL_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);
	teardown();
}

static void test_multitex_combine(void)
{
	GLuint tex[2];
	uint8_t img0[4 * 4 * 4], img1[4 * 4 * 4];
	static const GLfloat qv[] = { 0, 0, 32, 0, 32, 32, 0, 32 };
	static const GLfloat qtc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

	printf("multitexturing & GL_COMBINE + DOT3\n");
	setup(0);
	ortho_pixels();
	for (int i = 0; i < 16; i++) {
		img0[i * 4 + 0] = 200; img0[i * 4 + 1] = 100; img0[i * 4 + 2] = 50;  img0[i * 4 + 3] = 255;
		img1[i * 4 + 0] = 20;  img1[i * 4 + 1] = 50;  img1[i * 4 + 2] = 100; img1[i * 4 + 3] = 255;
	}
	glGenTextures(2, tex);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, tex[0]);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img0);
	glActiveTexture(GL_TEXTURE1);
	glBindTexture(GL_TEXTURE_2D, tex[1]);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img1);

	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(2, GL_FLOAT, 0, qv);
	glClientActiveTexture(GL_TEXTURE0);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, 0, qtc);
	glClientActiveTexture(GL_TEXTURE1);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, 0, qtc);

	/* ADD combine on stage 1: (200+20, 100+50, 50+100) = (220, 150, 150) */
	glActiveTexture(GL_TEXTURE0);
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glActiveTexture(GL_TEXTURE1);
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_ADD);
	glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_RGB, GL_PREVIOUS);
	glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_RGB, GL_TEXTURE);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
	CHECK(near_rgb(pixel(16, 16), 220, 150, 150, 2), "2-unit ADD combine matches (%08x)", pixel(16, 16));

	/* Unit 1 enabled alone (unit 0 disabled) */
	glActiveTexture(GL_TEXTURE0);
	glDisable(GL_TEXTURE_2D);
	glActiveTexture(GL_TEXTURE1);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
	CHECK(near_rgb(pixel(16, 16), 20, 50, 100, 2), "unit 1 alone remapped (%08x)", pixel(16, 16));

	/* DOT3_RGBA bump test on unit 0: (0.5, 0.5, 1.0) . (0.5, 0.5, 1.0) -> 4*(0+0+0.25) = 1.0 */
	for (int i = 0; i < 16; i++) {
		img0[i * 4 + 0] = 128; img0[i * 4 + 1] = 128; img0[i * 4 + 2] = 255; img0[i * 4 + 3] = 255;
	}
	glActiveTexture(GL_TEXTURE1);
	glDisable(GL_TEXTURE_2D);
	glActiveTexture(GL_TEXTURE0);
	glEnable(GL_TEXTURE_2D);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, img0);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_DOT3_RGBA);
	glTexEnvi(GL_TEXTURE_ENV, GL_SRC0_RGB, GL_TEXTURE);
	glTexEnvi(GL_TEXTURE_ENV, GL_SRC1_RGB, GL_PRIMARY_COLOR);
	glColor4f(0.5f, 0.5f, 1.f, 1.f);
	glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
	CHECK(near_rgb(pixel(16, 16), 255, 255, 255, 4), "DOT3_RGBA straight normal dot -> white (%08x)", pixel(16, 16));
	glDisable(GL_TEXTURE_2D);

	glClientActiveTexture(GL_TEXTURE1);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glClientActiveTexture(GL_TEXTURE0);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDeleteTextures(2, tex);
	teardown();
}

static void test_egl_preserved(void)
{
	EGLint attr[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_NONE }, n = 0;
	struct p1i_native_window nw = { .width = (uint32_t)W, .height = (uint32_t)H };
	EGLConfig cfg;
	EGLSurface win;
	EGLContext c;
	EGLint st = 0, sb = 0;

	printf("EGL_BUFFER_PRESERVED\n");
	setup(0);
	eglChooseConfig(dpy, attr, &cfg, 1, &n);
	eglGetConfigAttrib(dpy, cfg, EGL_SURFACE_TYPE, &st);
	CHECK((st & EGL_SWAP_BEHAVIOR_PRESERVED_BIT) != 0, "EGL_SURFACE_TYPE includes EGL_SWAP_BEHAVIOR_PRESERVED_BIT");
	win = eglCreateWindowSurface(dpy, cfg, &nw, NULL);
	c = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, NULL);
	eglMakeCurrent(dpy, win, win, c);
	eglQuerySurface(dpy, win, EGL_SWAP_BEHAVIOR, &sb);
	CHECK(sb == EGL_BUFFER_DESTROYED, "default EGL_SWAP_BEHAVIOR is EGL_BUFFER_DESTROYED");
	CHECK(eglSurfaceAttrib(dpy, win, EGL_SWAP_BEHAVIOR, EGL_BUFFER_PRESERVED), "eglSurfaceAttrib EGL_BUFFER_PRESERVED ok");
	eglQuerySurface(dpy, win, EGL_SWAP_BEHAVIOR, &sb);
	CHECK(sb == EGL_BUFFER_PRESERVED, "EGL_SWAP_BEHAVIOR now EGL_BUFFER_PRESERVED");

	ortho_pixels();
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glColor4f(1, 0, 0, 1);
	draw_quad(0, 0, W / 2.f, (float)H, 0);
	eglSwapBuffers(dpy, win);

	glColor4f(0, 1, 0, 1);
	draw_quad(W / 2.f, 0, (float)W, (float)H, 0);
	CHECK(near_rgb(pixel(8, 8), 255, 0, 0, 1), "left half preserved across swap (%08x)", pixel(8, 8));
	CHECK(near_rgb(pixel(W - 8, 8), 0, 255, 0, 1), "right half drawn on new backbuffer (%08x)", pixel(W - 8, 8));

	eglMakeCurrent(dpy, surf, surf, ctx);
	eglDestroySurface(dpy, win);
	eglDestroyContext(dpy, c);
	teardown();
}

struct mt_arg {
	EGLConfig cfg;
	EGLContext shared;
	GLuint tex;
	int idx;
	int ok;
};

static void *mt_worker(void *arg)
{
	struct mt_arg *m = arg;
	EGLint pattr[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
	EGLSurface s = eglCreatePbufferSurface(dpy, m->cfg, pattr);
	EGLContext c = eglCreateContext(dpy, m->cfg, m->shared, NULL);
	uint8_t px[4];
	int iter;

	m->ok = 0;
	if (!s || !c)
		return NULL;
	if (eglMakeCurrent(dpy, s, s, m->shared) || eglGetError() != EGL_BAD_ACCESS)
		return NULL;
	if (!eglMakeCurrent(dpy, s, s, c))
		return NULL;
	glViewport(0, 0, 16, 16);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0, 16, 0, 16, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glBindTexture(GL_TEXTURE_2D, m->tex);
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	for (iter = 0; iter < 15; iter++) {
		static const GLfloat q[] = { 0, 0, 16, 0, 16, 16, 0, 16 };
		static const GLfloat tc[] = { 0, 0, 1, 0, 1, 1, 0, 1 };

		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, q);
		glTexCoordPointer(2, GL_FLOAT, 0, tc);
		glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
		glDisableClientState(GL_TEXTURE_COORD_ARRAY);
		glDisableClientState(GL_VERTEX_ARRAY);
		glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
		if (px[0] != 25 || px[1] != 210 || px[2] != 90)
			goto out;
	}
	m->ok = 1;
out:
	eglReleaseThread();
	eglDestroySurface(dpy, s);
	eglDestroyContext(dpy, c);
	return NULL;
}

static void test_multithread(void)
{
	EGLint attr[] = { EGL_RED_SIZE, 8, EGL_NONE }, n = 0;
	EGLConfig cfg;
	GLuint tex;
	uint8_t img[8 * 8 * 4];
	struct mt_arg a[2];
	pthread_t th[2];

	printf("multi-threaded contexts\n");
	setup(0);
	eglChooseConfig(dpy, attr, &cfg, 1, &n);
	for (int i = 0; i < 64; i++) {
		img[i * 4 + 0] = 25; img[i * 4 + 1] = 210; img[i * 4 + 2] = 90; img[i * 4 + 3] = 255;
	}
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
	glFinish();

	for (int k = 0; k < 2; k++) {
		a[k].cfg = cfg; a[k].shared = ctx; a[k].tex = tex; a[k].idx = k; a[k].ok = 0;
		pthread_create(&th[k], NULL, mt_worker, &a[k]);
	}
	pthread_join(th[0], NULL);
	pthread_join(th[1], NULL);
	CHECK(a[0].ok && a[1].ok, "two threads rendered concurrently with shared texture (%d %d)", a[0].ok, a[1].ok);
	glDeleteTextures(1, &tex);
	teardown();
}

static void test_rotated_window_backed(void)
{
	const int pw = 48, ph = 64;	/* physical portrait surface; app uses logical 64x48 */
	const int lw = 64, lh = 48;
	const EGLint pattr[] = { EGL_WIDTH, pw, EGL_HEIGHT, ph, EGL_NONE };
	const EGLint cattr[] = { EGL_RED_SIZE, 8, EGL_DEPTH_SIZE, 0, EGL_NONE };
	EGLConfig cfg;
	EGLint nc = 0;
	GLuint fb, rb, drb, tex;
	GLint rw, rh;
	static const uint32_t tex_px[4] = {
		0xff0000ffu, 0xff00ff00u,	/* row 0 (y=0): red, green */
		0xffff0000u, 0xffffffffu,	/* row 1 (y=1): blue, white */
	};
	GLboolean b1 = 0x55, guard[4] = { 0x55, 0x55, 0x55, 0x55 };

	printf("rotated window-backed + clip plane query\n");
	setup(0);
	eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	eglChooseConfig(dpy, cattr, &cfg, 1, &nc);
	eglDestroySurface(dpy, surf);
	surf = eglCreatePbufferSurface(dpy, cfg, pattr);
	eglMakeCurrent(dpy, surf, surf, ctx);

	/* GL_CLIP_PLANE0 query returns 1 boolean, never overflowing caller buffer */
	glEnable(GL_CLIP_PLANE0);
	glGetBooleanv(GL_CLIP_PLANE0, &b1);
	CHECK(b1 == GL_TRUE, "GL_CLIP_PLANE0 enabled query returns GL_TRUE");
	glDisable(GL_CLIP_PLANE0);
	glGetBooleanv(GL_CLIP_PLANE0, guard);
	CHECK(guard[0] == GL_FALSE && guard[1] == 0x55 && guard[2] == 0x55 && guard[3] == 0x55,
	      "glGetBooleanv(GL_CLIP_PLANE0) writes only 1 byte (%02x %02x)", guard[0], guard[1]);

	glGenFramebuffersOES(1, &fb);
	glGenRenderbuffersOES(1, &rb);
	glGenRenderbuffersOES(1, &drb);
	glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
	glBindRenderbufferOES(GL_RENDERBUFFER_OES, rb);
	glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_RGBA8_OES, lw, lh);
	glFramebufferRenderbufferOES(GL_FRAMEBUFFER_OES, GL_COLOR_ATTACHMENT0_OES, GL_RENDERBUFFER_OES, rb);
	glBindRenderbufferOES(GL_RENDERBUFFER_OES, drb);
	glRenderbufferStorageOES(GL_RENDERBUFFER_OES, GL_DEPTH_COMPONENT16_OES, lw, lh);
	glFramebufferRenderbufferOES(GL_FRAMEBUFFER_OES, GL_DEPTH_ATTACHMENT_OES, GL_RENDERBUFFER_OES, drb);

	glRenderbufferWindowBackedRotatedN72(rb, 0);
	CHECK(glGetError() == GL_INVALID_OPERATION, "rot 0 rejected when win size != rb size");
	CHECK(glGetRenderbufferWindowBackedRotatedN72(rb) == -1 && glGetError() == GL_NO_ERROR,
	      "get window-backed rotation returns -1 before enable without setting GL error");
	glRenderbufferWindowBackedRotatedN72(rb, 1);	/* 90 CW: win 48x64 matches rb 64x48 */
	CHECK(glGetError() == GL_NO_ERROR, "rotated 90 CW enabled");
	CHECK(glGetRenderbufferWindowBackedRotatedN72(rb) == 1 && glGetError() == GL_NO_ERROR,
	      "get window-backed rotation returns 1 when enabled");
	CHECK(glCheckFramebufferStatusOES(GL_FRAMEBUFFER_OES) == GL_FRAMEBUFFER_COMPLETE_OES, "rotated FBO complete");

	/* Logical viewport 64x48: draw logical top-left quadrant red via ortho */
	glViewport(0, 0, lw, lh);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0.f, (float)lw, 0.f, (float)lh, -1.f, 1.f);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glClearColor(0, 0, 1, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glColor4f(1, 0, 0, 1);
	draw_quad(0, lh - 8, 8, lh, 0);	/* logical GL top-left */
	CHECK(near_rgb(pixel(4, lh - 4), 255, 0, 0, 1), "logical top-left red via rotated ReadPixels %08x", pixel(4, lh - 4));

	glBindFramebufferOES(GL_FRAMEBUFFER_OES, 0);
	/* On physical 48x64 (y up in read_target): logical top-left (lx=4, ly=lh-4) -> px=lh-4=44, py_down=4 -> py_up=ph-1-4=59 */
	CHECK(near_rgb(pixel(lh - 4, ph - 5), 255, 0, 0, 1), "surface rotated 90 CW at expected physical pixel %08x", pixel(lh - 4, ph - 5));

	glBindFramebufferOES(GL_FRAMEBUFFER_OES, fb);
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex_px);
	{
		static const GLint crop[4] = { 0, 0, 2, 2 };
		glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_CROP_RECT_OES, crop);
	}
	glEnable(GL_TEXTURE_2D);
	glColor4f(1, 1, 1, 1);
	glDrawTexfOES(0.f, 0.f, 0.f, 8.f, 8.f);	/* logical bottom-left: (0,0) -> (u=0, v=0) red texel */
	CHECK(near_rgb(pixel(1, 1), 255, 0, 0, 1), "DrawTex rotated 90 CW texel %08x", pixel(1, 1));
	glDisable(GL_TEXTURE_2D);

	glGetRenderbufferParameterivOES(GL_RENDERBUFFER_OES, GL_RENDERBUFFER_WIDTH_OES, &rw);
	glGetRenderbufferParameterivOES(GL_RENDERBUFFER_OES, GL_RENDERBUFFER_HEIGHT_OES, &rh);
	CHECK(rw == lw && rh == lh, "renderbuffer reports logical dims (%d %d)", rw, rh);

	glRenderbufferWindowBackedRotatedN72(rb, -1);
	CHECK(glGetRenderbufferWindowBackedRotatedN72(rb) == -1 &&
	      glGetRenderbufferWindowBackedRotatedN72(9999) == -1 && glGetError() == GL_NO_ERROR,
	      "get window-backed rotation returns -1 after disable and for unknown rb");
	glDeleteTextures(1, &tex);
	glDeleteFramebuffersOES(1, &fb);
	glDeleteRenderbuffersOES(1, &rb);
	glDeleteRenderbuffersOES(1, &drb);
	teardown();
}

static void test_color_mask_and_logic_op(void)
{
	uint32_t p;
	int mbx = getenv("P1I_HOST_MBX") != NULL;

	printf("partial glColorMask & glLogicOp\n");
	setup(1);
	glViewport(0, 0, W, H);
	ortho_pixels();

	/* Software partial glColorMask: untextured draw + masked clear + textured draw */
	glClearColor(10.f / 255.f, 20.f / 255.f, 30.f / 255.f, 40.f / 255.f);
	glClear(GL_COLOR_BUFFER_BIT);
	glColorMask(GL_TRUE, GL_FALSE, GL_TRUE, GL_FALSE);
	glColor4f(200.f / 255.f, 210.f / 255.f, 220.f / 255.f, 230.f / 255.f);
	draw_quad(0, 0, W, H, 0);
	p = pixel(8, 8);
	CHECK(mbx || /* the core has no masks */ ((p & 0xffu) == 200 && (p >> 8 & 0xffu) == 20 && (p >> 16 & 0xffu) == 220 && (p >> 24 & 0xffu) == 40),
	      "SW partial glColorMask untextured preserves G/A (%08x)", p);

	glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);
	glClearColor(110.f / 255.f, 120.f / 255.f, 130.f / 255.f, 140.f / 255.f);
	glClear(GL_COLOR_BUFFER_BIT);
	p = pixel(8, 8);
	CHECK(mbx || ((p & 0xffu) == 200 && (p >> 8 & 0xffu) == 120 && (p >> 16 & 0xffu) == 220 && (p >> 24 & 0xffu) == 140),
	      "SW masked glClear preserves R/B (%08x)", p);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

	/* Software glLogicOp overrides GL_BLEND */
	glClearColor(0xaa / 255.f, 0x55 / 255.f, 0xf0 / 255.f, 1.f);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_BLEND);
	glBlendFunc(GL_ZERO, GL_ZERO);
	glEnable(GL_COLOR_LOGIC_OP);
	glLogicOp(GL_XOR);
	glColor4f(0xcc / 255.f, 0x33 / 255.f, 0x0f / 255.f, 0.f);
	draw_quad(0, 0, W, H, 0);
	p = pixel(8, 8);
	CHECK((p & 0xffu) == (0xaa ^ 0xcc) && (p >> 8 & 0xffu) == (0x55 ^ 0x33) && (p >> 16 & 0xffu) == (0xf0 ^ 0x0f),
	      "SW GL_XOR overrides GL_BLEND (%08x)", p);
	glLogicOp(GL_INVERT);
	draw_quad(0, 0, W, H, 0);
	p = pixel(8, 8);
	CHECK((p & 0xffu) == ((~(0xaa ^ 0xcc)) & 0xff) && (p >> 8 & 0xffu) == ((~(0x55 ^ 0x33)) & 0xff) &&
	      (p >> 16 & 0xffu) == ((~(0xf0 ^ 0x0f)) & 0xff),
	      "SW GL_INVERT (%08x)", p);
	glDisable(GL_COLOR_LOGIC_OP);
	glDisable(GL_BLEND);
	glLogicOp(GL_COPY);
	teardown();
}

int main(void)
{
	int mbx = getenv("P1I_HOST_MBX") != NULL;

	test_matrix();
	test_clear_and_triangle();
	test_depth();
	test_clipping();
	test_scissor_and_viewport();
	test_cull();
	test_lighting();
	test_names();
	test_texture();
	test_blend_alpha_fog();
	test_lines_points();
	test_vbo_elements();
	test_errors_and_gets();
	test_pixmap();
	test_fbo();
	test_bgra();
	test_npot();
	test_two_contexts();
	test_streamed_texture();
	test_uploads_mbx();
	test_share_group();
	test_window_backed();
	if (!mbx)	/* the core has no stencil buffer we know how to use */
		test_stencil();
	test_dst_alpha();
	test_paletted();
	test_draw_tex();
	test_two_sided_lighting();
	test_multitex_combine();
	test_egl_preserved();
	test_multithread();
	test_rotated_window_backed();
	test_color_mask_and_logic_op();
	printf("%d checks, %d failures\n", checks, failures);
	return failures != 0;
}
