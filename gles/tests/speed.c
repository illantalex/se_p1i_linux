/* SPDX-License-Identifier: MIT */
/*
 * p1i-gles: how fast things are, into a pbuffer of 240 x 320 (nothing on the display).
 * Each line: the time of a frame, and of it the program's own processor time.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <EGL/egl.h>
#include <GLES/gl.h>

#define W 240
#define H 320
#define N 33		/* corners along the mesh: 2048 triangles */

static GLfloat pos[N * N * 3], nrm[N * N * 3], uv[N * N * 2];
static GLubyte col[N * N * 4];
static GLushort idx[(N - 1) * (N - 1) * 6];
static uint16_t image[256 * 256];

static double now(clockid_t c)
{
	struct timespec t;

	clock_gettime(c, &t);
	return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void camera(void)
{
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glFrustumf(-0.75f, 0.75f, -1, 1, 1, 50);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
}

static void mesh(int light, int tris)
{
	camera();
	glTranslatef(0, 0, -2.2f);
	glRotatef(20, 0.3f, 1, 0);
	if (light) {
		glEnable(GL_LIGHTING);
		glEnable(GL_LIGHT0);
	}
	glDrawElements(GL_TRIANGLES, tris * 3, GL_UNSIGNED_SHORT, idx);
	glDisable(GL_LIGHTING);
}

static void screens(int n)	/* the whole target, n times */
{
	static const GLfloat v[12] = { -1, -1, 0, 1, -1, 0, -1, 1, 0, 1, 1, 0 }, t[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };

	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_NORMAL_ARRAY);
	glVertexPointer(3, GL_FLOAT, 0, v);
	glTexCoordPointer(2, GL_FLOAT, 0, t);
	while (n--)
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glEnableClientState(GL_COLOR_ARRAY);
	glEnableClientState(GL_NORMAL_ARRAY);
	glVertexPointer(3, GL_FLOAT, 0, pos);
	glTexCoordPointer(2, GL_FLOAT, 0, uv);
}

static void empty(void) { }
static void plain(void) { mesh(0, 2048); }
static void lit(void) { mesh(1, 2048); }
static void textured(void) { glEnable(GL_TEXTURE_2D); mesh(0, 2048); }
static void textured_500(void) { glEnable(GL_TEXTURE_2D); mesh(0, 500); }
static void many_small(void)	/* 200 draws of 10 triangles, as a game's walls */
{
	int i;

	glEnable(GL_TEXTURE_2D);
	camera();
	glTranslatef(0, 0, -2.2f);
	for (i = 0; i < 200; i++)
		glDrawElements(GL_TRIANGLES, 30, GL_UNSIGNED_SHORT, idx + i * 30);
}
static void fill_plain(void) { screens(10); }
static void fill_tex(void) { glEnable(GL_TEXTURE_2D); screens(10); }
static void fill_smooth(void)
{
	glEnable(GL_TEXTURE_2D);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	screens(10);
}
static void fill_blend(void) { fill_smooth(); glDisable(GL_DEPTH_TEST); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); screens(10); }
static void upload(void)	/* a new picture for every frame: an emulator, a video */
{
	glEnable(GL_TEXTURE_2D);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 256, 224, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, image);
	screens(1);
}

static const struct { const char *name; void (*draw)(void); } tests[] = {
	{ "clear only", empty },
	{ "2048 triangles, coloured", plain },
	{ "2048 triangles, one light", lit },
	{ "2048 triangles, textured", textured },
	{ "500 triangles, textured", textured_500 },
	{ "200 draws of 10 textured triangles", many_small },
	{ "10 x whole screen, coloured", fill_plain },
	{ "10 x whole screen, textured", fill_tex },
	{ "10 x whole screen, smooth", fill_smooth },
	{ "10 x smooth + 10 x blended", fill_blend },
	{ "256 x 224 upload and draw", upload },
};

int main(int argc, char **argv)
{
	static const EGLint want[] = { EGL_RED_SIZE, 8, EGL_DEPTH_SIZE, 16, EGL_NONE };
	static const EGLint size[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	EGLConfig cfg;
	EGLint n;
	unsigned i;
	int x, y, k = 0;

	if (!eglInitialize(d, NULL, NULL) || !eglChooseConfig(d, want, &cfg, 1, &n) || n < 1)
		return 1;
	for (y = 0; y < N; y++)
		for (x = 0; x < N; x++) {
			int v = y * N + x;

			pos[v * 3] = (float)x / (N - 1) * 2 - 1;
			pos[v * 3 + 1] = (float)y / (N - 1) * 2 - 1;
			pos[v * 3 + 2] = 0.2f * sinf((float)x * 0.4f) * cosf((float)y * 0.3f);
			nrm[v * 3 + 2] = 1;
			uv[v * 2] = (float)x / (N - 1);
			uv[v * 2 + 1] = (float)y / (N - 1);
			col[v * 4] = (GLubyte)(x * 7); col[v * 4 + 1] = (GLubyte)(y * 7); col[v * 4 + 2] = 128; col[v * 4 + 3] = 255;
		}
	for (y = 0; y < N - 1; y++)
		for (x = 0; x < N - 1; x++) {
			int a = y * N + x, b = a + N;

			idx[k++] = (GLushort)a; idx[k++] = (GLushort)(a + 1); idx[k++] = (GLushort)b;
			idx[k++] = (GLushort)(a + 1); idx[k++] = (GLushort)(b + 1); idx[k++] = (GLushort)b;
		}
	for (k = 0; k < 256 * 256; k++)
		image[k] = (uint16_t)((k >> 8 ^ k) * 0x841);
	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		EGLContext c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, NULL);
		EGLSurface s = eglCreatePbufferSurface(d, cfg, size);
		double t0 = 0, c0 = 0, t;
		GLuint tex;
		int f;

		if (argc > 1 && atoi(argv[1]) != (int)i)
			continue;
		if (!eglMakeCurrent(d, s, s, c))
			return 1;
		glViewport(0, 0, W, H);
		glGenTextures(1, &tex);
		glBindTexture(GL_TEXTURE_2D, tex);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 256, 256, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, image);
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_COLOR_ARRAY);
		glEnableClientState(GL_NORMAL_ARRAY);
		glEnableClientState(GL_TEXTURE_COORD_ARRAY);
		glVertexPointer(3, GL_FLOAT, 0, pos);
		glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
		glNormalPointer(GL_FLOAT, 0, nrm);
		glTexCoordPointer(2, GL_FLOAT, 0, uv);
		glEnable(GL_DEPTH_TEST);
		glDepthFunc(GL_LEQUAL);
		for (f = -3; ; f++) {
			if (f == 0) {
				glFinish();
				t0 = now(CLOCK_MONOTONIC);
				c0 = now(CLOCK_PROCESS_CPUTIME_ID);
			}
			if (f > 0 && (t = now(CLOCK_MONOTONIC)) - t0 > 1500)
				break;
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
			tests[i].draw();
			glFlush();
		}
		glFinish();
		t = now(CLOCK_MONOTONIC) - t0;
		printf("%-36s %6.1f ms = %5.1f a second, processor %5.1f ms%s\n", tests[i].name, t / f, 1000 * f / t,
		       (now(CLOCK_PROCESS_CPUTIME_ID) - c0) / f, glGetError() ? " (GL error)" : "");
		eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		eglDestroySurface(d, s);
		eglDestroyContext(d, c);
	}
	return 0;
}
