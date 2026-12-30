/* SPDX-License-Identifier: MIT */
/*
 * p1i-gles: pictures of many scenes, for comparison. "scenes FILE" draws each one into a pbuffer of
 * 128 x 128 and writes "name\n" and the RGBA bytes. compare.py tells how much two files differ:
 * the software renderer against the simulated core on the PC, or against the P1i.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <GLES/gl.h>
#include <GLES/glext.h>

#define S 128

#define GRID 6
static GLfloat vg_pos[GRID * GRID * 3], vg_nrm[GRID * GRID * 3], vg_tex[GRID * GRID * 2], vg_colf[GRID * GRID * 4];
static GLfixed vg_posx[GRID * GRID * 3], vg_nrmx[GRID * GRID * 3], vg_texx[GRID * GRID * 2];
static GLshort vg_poss[GRID * GRID * 3], vg_texs[GRID * GRID * 2], vg_nrms[GRID * GRID * 3];
static GLubyte vg_col[GRID * GRID * 4];
static GLushort vg_idx[(GRID - 1) * (GRID - 1) * 6];
static GLubyte vg_idx8[(GRID - 1) * (GRID - 1) * 6];
static int vg_nidx;

static void vgp_mesh(void)	/* a bumpy patch around the origin, about 2 x 2 x 0.6 */
{
	int x, y, k = 0;

	for (y = 0; y < GRID; y++)
		for (x = 0; x < GRID; x++) {
			int i = y * GRID + x;
			float fx = x / (float)(GRID - 1), fy = y / (float)(GRID - 1);
			float nx = 0.4f * sinf(5.f * fx), ny = 0.3f * cosf(4.f * fy), nz = 1.f;
			float l = sqrtf(nx * nx + ny * ny + nz * nz);

			vg_pos[i * 3] = 2 * fx - 1; vg_pos[i * 3 + 1] = 2 * fy - 1; vg_pos[i * 3 + 2] = 0.3f * sinf(3 * fx + 2 * fy);
			vg_nrm[i * 3] = nx / l; vg_nrm[i * 3 + 1] = ny / l; vg_nrm[i * 3 + 2] = nz / l;
			vg_tex[i * 2] = fx * 1.5f; vg_tex[i * 2 + 1] = fy * 0.75f + 0.1f;
			vg_col[i * 4] = (GLubyte)(40 + 37 * x); vg_col[i * 4 + 1] = (GLubyte)(250 - 41 * y);
			vg_col[i * 4 + 2] = (GLubyte)(17 * (x + y)); vg_col[i * 4 + 3] = (GLubyte)(255 - 20 * x);
			for (l = 0; l < 4; l++)
				vg_colf[i * 4 + (int)l] = vg_col[i * 4 + (int)l] / 255.f;
			for (l = 0; l < 3; l++) {
				vg_posx[i * 3 + (int)l] = (GLfixed)(vg_pos[i * 3 + (int)l] * 65536.f);
				vg_nrmx[i * 3 + (int)l] = (GLfixed)(vg_nrm[i * 3 + (int)l] * 65536.f);
				vg_poss[i * 3 + (int)l] = (GLshort)(vg_pos[i * 3 + (int)l] * 100.f);
				vg_nrms[i * 3 + (int)l] = (GLshort)(vg_nrm[i * 3 + (int)l] * 32767.f);
			}
			vg_texx[i * 2] = (GLfixed)(vg_tex[i * 2] * 65536.f); vg_texx[i * 2 + 1] = (GLfixed)(vg_tex[i * 2 + 1] * 65536.f);
			vg_texs[i * 2] = (GLshort)(x * 51); vg_texs[i * 2 + 1] = (GLshort)(y * 40);
		}
	for (y = 0; y < GRID - 1; y++)
		for (x = 0; x < GRID - 1; x++) {
			int a = y * GRID + x, b = a + GRID;

			vg_idx[k++] = (GLushort)a; vg_idx[k++] = (GLushort)(a + 1); vg_idx[k++] = (GLushort)b;
			vg_idx[k++] = (GLushort)(a + 1); vg_idx[k++] = (GLushort)(b + 1); vg_idx[k++] = (GLushort)b;
		}
	vg_nidx = k;
	for (k = 0; k < vg_nidx; k++)
		vg_idx8[k] = (GLubyte)vg_idx[k];
}

static void vgp_camera(void)
{
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glFrustumf(-0.5f, 0.5f, -0.5f, 0.5f, 1.f, 20.f);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glTranslatef(0.1f, -0.05f, -4.f);
	glRotatef(33.f, 0.3f, 1.f, 0.2f);
	glDisable(GL_CULL_FACE);
	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(3, GL_FLOAT, 0, vg_pos);
}

static void vgp_texture(void)
{
	static uint8_t img[16 * 8 * 4];
	GLuint tex;
	int i;

	for (i = 0; i < 16 * 8; i++) {
		img[i * 4] = (uint8_t)(i % 16 * 17);
		img[i * 4 + 1] = (uint8_t)(i / 16 * 36);
		img[i * 4 + 2] = (uint8_t)((i ^ i / 16) & 1 ? 255 : 40);
		img[i * 4 + 3] = 255;
	}
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
	glEnable(GL_TEXTURE_2D);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, 0, vg_tex);
}

static void vgp_light0(void)
{
	static const GLfloat dir[] = { 0.3f, 0.5f, 0.8f, 0 }, amb[] = { 0.1f, 0.15f, 0.05f, 1 }, dif[] = { 0.9f, 0.8f, 0.7f, 1 };
	static const GLfloat mamb[] = { 0.4f, 0.5f, 0.6f, 1 }, mdif[] = { 0.7f, 0.6f, 0.9f, 0.8f }, memi[] = { 0.05f, 0.02f, 0, 1 };

	glEnable(GL_LIGHTING);
	glEnable(GL_LIGHT0);
	glLightfv(GL_LIGHT0, GL_POSITION, dir);
	glLightfv(GL_LIGHT0, GL_AMBIENT, amb);
	glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
	glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, mamb);
	glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, mdif);
	glMaterialfv(GL_FRONT_AND_BACK, GL_EMISSION, memi);
	glEnableClientState(GL_NORMAL_ARRAY);
	glNormalPointer(GL_FLOAT, 0, vg_nrm);
}

static void vgp_light1_specular(void)
{
	static const GLfloat dir[] = { -0.6f, 0.2f, 0.5f, 0 }, dif[] = { 0.2f, 0.3f, 0.5f, 1 }, spec[] = { 0.9f, 0.9f, 0.6f, 1 };
	static const GLfloat mspec[] = { 0.8f, 0.7f, 0.9f, 1 };

	glEnable(GL_LIGHT1);
	glLightfv(GL_LIGHT1, GL_POSITION, dir);
	glLightfv(GL_LIGHT1, GL_DIFFUSE, dif);
	glLightfv(GL_LIGHT1, GL_SPECULAR, spec);
	glLightfv(GL_LIGHT0, GL_SPECULAR, spec);
	glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, mspec);
	glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 12.f);
}

static void sc_unlit_color(void)
{
	vgp_camera();
	glEnableClientState(GL_COLOR_ARRAY);
	glColorPointer(4, GL_UNSIGNED_BYTE, 0, vg_col);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
/* the same mesh as a non-indexed list: six vertices a quad, as sprites and particles come */
static GLfloat vq_pos[(GRID - 1) * (GRID - 1) * 6 * 3];
static GLubyte vq_col[(GRID - 1) * (GRID - 1) * 6 * 4];

static void sc_unlit_color_arrays(void)
{
	int i;

	for (i = 0; i < vg_nidx; i++) {
		memcpy(&vq_pos[i * 3], &vg_pos[vg_idx[i] * 3], 3 * sizeof(GLfloat));
		memcpy(&vq_col[i * 4], &vg_col[vg_idx[i] * 4], 4);
	}
	vgp_camera();
	glVertexPointer(3, GL_FLOAT, 0, vq_pos);
	glEnableClientState(GL_COLOR_ARRAY);
	glColorPointer(4, GL_UNSIGNED_BYTE, 0, vq_col);
	glDrawArrays(GL_TRIANGLES, 0, vg_nidx);
	glVertexPointer(3, GL_FLOAT, 0, vg_pos);
}
static void sc_unlit_const_strip(void)
{
	vgp_camera();
	glColor4f(0.25f, 0.5f, 0.75f, 0.6f);
	glDrawArrays(GL_TRIANGLE_STRIP, 3, 2 * GRID);
}
static void sc_fan_colorf(void)
{
	vgp_camera();
	glEnableClientState(GL_COLOR_ARRAY);
	glColorPointer(4, GL_FLOAT, 0, vg_colf);
	glDrawElements(GL_TRIANGLE_FAN, 7, GL_UNSIGNED_BYTE, vg_idx8);
}
static void sc_textured(void)
{
	vgp_camera();
	vgp_texture();
	glColor4f(1, 0.9f, 0.8f, 1);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_BYTE, vg_idx8);
}
static void sc_texmatrix_fixed(void)
{
	vgp_camera();
	vgp_texture();
	glVertexPointer(3, GL_FIXED, 0, vg_posx);
	glTexCoordPointer(2, GL_FIXED, 0, vg_texx);
	glMatrixMode(GL_TEXTURE);
	glTranslatef(0.25f, 0.5f, 0);
	glScalef(0.5f, 2.f, 1);
	glRotatef(30, 0, 0, 1);
	glMatrixMode(GL_MODELVIEW);
	glEnableClientState(GL_COLOR_ARRAY);
	glColorPointer(4, GL_UNSIGNED_BYTE, 0, vg_col);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_shorts(void)
{
	vgp_camera();
	vgp_texture();
	glScalef(0.01f, 0.01f, 0.01f);
	glVertexPointer(3, GL_SHORT, 0, vg_poss);
	glTexCoordPointer(2, GL_SHORT, 0, vg_texs);
	glMatrixMode(GL_TEXTURE);
	glScalef(1 / 255.f, 1 / 200.f, 1);
	glMatrixMode(GL_MODELVIEW);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_lit(void)
{
	vgp_camera();
	vgp_light0();
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_lit_textured_strip(void)
{
	vgp_camera();
	vgp_light0();
	vgp_texture();
	glDrawArrays(GL_TRIANGLE_STRIP, 0, GRID * 2);
}
static void sc_lit_specular_2(void)
{
	vgp_camera();
	vgp_light0();
	vgp_light1_specular();
	glNormalPointer(GL_FIXED, 0, vg_nrmx);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_lit_long_direction(void)
{
	static const GLfloat far_off[] = { 5, 5, 10, 0 }, tiny[] = { -0.01f, 0.002f, 0.003f, 0 }, dif[] = { 0.2f, 0.3f, 0.5f, 1 };

	vgp_camera();
	vgp_light0();
	glLightfv(GL_LIGHT0, GL_POSITION, far_off);
	glEnable(GL_LIGHT1);
	glLightfv(GL_LIGHT1, GL_POSITION, tiny);
	glLightfv(GL_LIGHT1, GL_DIFFUSE, dif);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_lit_short_normals(void)
{
	vgp_camera();
	vgp_light0();
	glNormalPointer(GL_SHORT, 0, vg_nrms);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_lit_colormat_normalize(void)
{
	vgp_camera();
	glScalef(1.3f, 0.8f, 1.1f);
	vgp_light0();
	vgp_light1_specular();
	glEnable(GL_NORMALIZE);
	glEnable(GL_COLOR_MATERIAL);
	glEnableClientState(GL_COLOR_ARRAY);
	glColorPointer(4, GL_UNSIGNED_BYTE, 0, vg_col);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_lit_colormat_current_rescale(void)
{
	vgp_camera();
	glScalef(0.5f, 0.5f, 0.5f);
	vgp_light0();
	glEnable(GL_RESCALE_NORMAL);
	glEnable(GL_COLOR_MATERIAL);
	glColor4f(0.9f, 0.4f, 0.2f, 0.7f);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_two_draws(void)	/* a second draw with other matrices and state: new constants, the same program */
{
	sc_unlit_color();
	glTranslatef(0.3f, 0.2f, -1.f);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
	glDisableClientState(GL_COLOR_ARRAY);
	glColor4f(0.2f, 0.9f, 0.4f, 1);
	glDrawArrays(GL_TRIANGLES, 0, 6);
}
/*
 * Six kinds of draw in one scene, the first two alternating: a kind's
 * program is loaded once and stays in its section while others are drawn
 * (four sections); the fifth kind starts the sections over, after which the
 * first kind is loaded again.
 */
static void sc_program_kinds(void)
{
	int i;

	vgp_camera();
	glColor4f(0.3f, 0.6f, 0.9f, 1);
	glColorPointer(4, GL_UNSIGNED_BYTE, 0, vg_col);
	for (i = 0; i < 4; i++) {			/* constant colour, colour array, and again */
		if (i & 1)
			glEnableClientState(GL_COLOR_ARRAY);
		else
			glDisableClientState(GL_COLOR_ARRAY);
		glTranslatef(0.05f, 0.02f, -0.1f);
		glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
	}
	glDisableClientState(GL_COLOR_ARRAY);
	vgp_light0();					/* one light */
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
	glEnable(GL_NORMALIZE);				/* normalised normals */
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
	glDisable(GL_NORMALIZE);
	glDisable(GL_LIGHTING);
	vgp_texture();					/* textured: no section left */
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
	glDisable(GL_TEXTURE_2D);			/* constant colour again */
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glTranslatef(-0.3f, 0.1f, 0.f);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
/* a lot of corners: lists split by triangles, strips overlap by two vertices */
#define NLONG 12000
static GLfloat vg_long[NLONG * 3];
static GLushort vg_long_idx[3000];
static void sc_long(void)
{
	int i;

	for (i = 0; i < NLONG; i++) {
		vg_long[i * 3] = -0.9f + 1.8f * (float)(i / 2) / (NLONG / 2);
		vg_long[i * 3 + 1] = (i & 1 ? 0.3f : -0.3f) + 0.2f * sinf(i * 0.05f);
		vg_long[i * 3 + 2] = 0.1f * cosf(i * 0.03f);
	}
	for (i = 0; i < 3000; i++)
		vg_long_idx[i] = (GLushort)((i * 7 + (i % 3) * 211) % NLONG);
	vgp_camera();
	glVertexPointer(3, GL_FLOAT, 0, vg_long);
	glColor4f(0.3f, 0.6f, 0.9f, 1);
	glDrawElements(GL_TRIANGLES, 3000, GL_UNSIGNED_SHORT, vg_long_idx);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, NLONG);
	glDrawArrays(GL_TRIANGLES, 3, NLONG - 3);
}
static void sc_fog(void)
{
	static const GLfloat fc[] = { 0.5f, 0.5f, 0.5f, 1 };

	sc_unlit_color();
	glEnable(GL_FOG);
	glFogfv(GL_FOG_COLOR, fc);
	glTranslatef(0.4f, 0.3f, 0.5f);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_point_light(void)
{
	static const GLfloat pos[] = { 1, 2, 3, 1 };

	vgp_camera();
	vgp_light0();
	glLightfv(GL_LIGHT0, GL_POSITION, pos);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_lines(void)
{
	vgp_camera();
	glDrawArrays(GL_LINE_STRIP, 0, 8);
}
static void sc_flat(void)
{
	vgp_camera();
	glShadeModel(GL_FLAT);
	glEnableClientState(GL_COLOR_ARRAY);
	glColorPointer(4, GL_UNSIGNED_BYTE, 0, vg_col);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}
static void sc_small_viewport(void)
{
	vgp_camera();
	glViewport(8, 8, 32, 32);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
}

/*
 * A model as games send it: a non-indexed triangle list, its triangles in no
 * particular order, every vertex repeated in each triangle that uses it.
 * A grid of MG x MG points; @seed shuffles the triangles.
 */
#define MG 14
#define MG_VERTS ((MG - 1) * (MG - 1) * 6)
static GLfloat mg_pos[MG_VERTS * 3], mg_nrm[MG_VERTS * 3], mg_tex[MG_VERTS * 2];
static float mg_bump = 0.3f;

static void mg_build(unsigned seed)
{
	static int order[MG_VERTS / 3];
	int ntri = MG_VERTS / 3, i, k;

	for (i = 0; i < ntri; i++)
		order[i] = i;
	for (i = ntri - 1; i > 0; i--) {
		int j, t;

		seed = seed * 1664525u + 1013904223u;
		j = (int)((seed >> 8) % (unsigned)(i + 1));
		t = order[i]; order[i] = order[j]; order[j] = t;
	}
	for (i = 0; i < ntri; i++) {
		int q = order[i] / 2, x = q % (MG - 1), y = q / (MG - 1);
		/* the cell's corners, two triangles (a b c) (a c d), counter-clockwise */
		static const int cx[2][3] = { { 0, 1, 1 }, { 0, 1, 0 } }, cy[2][3] = { { 0, 0, 1 }, { 0, 1, 1 } };

		for (k = 0; k < 3; k++) {
			int gx = x + cx[order[i] & 1][k], gy = y + cy[order[i] & 1][k];
			float fx = gx / (float)(MG - 1), fy = gy / (float)(MG - 1);
			float nx = 0.4f * sinf(5.f * fx), ny = 0.3f * cosf(4.f * fy), nz = 1.f, l = sqrtf(nx * nx + ny * ny + nz * nz);
			GLfloat *p = &mg_pos[(i * 3 + k) * 3], *n = &mg_nrm[(i * 3 + k) * 3], *t = &mg_tex[(i * 3 + k) * 2];

			p[0] = 2 * fx - 1; p[1] = 2 * fy - 1; p[2] = mg_bump * sinf(3 * fx + 2 * fy);
			n[0] = nx / l; n[1] = ny / l; n[2] = nz / l;
			t[0] = fx * 1.5f; t[1] = fy * 0.75f + 0.1f;
		}
	}
}

static void sc_model(void)
{
	vgp_camera();
	vgp_light0();
	glVertexPointer(3, GL_FLOAT, 0, mg_pos);
	glEnableClientState(GL_NORMAL_ARRAY);
	glNormalPointer(GL_FLOAT, 0, mg_nrm);
	glDrawArrays(GL_TRIANGLES, 0, MG_VERTS);
	glDisableClientState(GL_NORMAL_ARRAY);
	glVertexPointer(3, GL_FLOAT, 0, vg_pos);
}

/* --------------------------------------------- the core's own functions */

static void ortho(void)
{
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrthof(0, S, 0, S, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glEnableClientState(GL_VERTEX_ARRAY);
}

static void quad(float x, float y, float w, float h, float z)
{
	const GLfloat v[12] = { x, y, z, x + w, y, z, x, y + h, z, x + w, y + h, z };
	static const GLfloat t[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };

	glVertexPointer(3, GL_FLOAT, 0, v);
	glClientActiveTexture(GL_TEXTURE1);
	glTexCoordPointer(2, GL_FLOAT, 0, t);
	glClientActiveTexture(GL_TEXTURE0);
	glTexCoordPointer(2, GL_FLOAT, 0, t);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static uint32_t texel(int x, int y, int n)	/* a pattern: ABGR */
{
	int a = (x * 255 / (n - 1)), b = y * 255 / (n - 1), on = (x >> 2 ^ y >> 2) & 1;

	return (uint32_t)(on ? 255 : 90) << 24 | (uint32_t)(on ? 220 : 30) << 16 | (uint32_t)b << 8 | (uint32_t)a;
}

static GLuint pattern(GLenum format, GLenum type, int n, GLenum min, GLenum mag, int level0)
{
	static uint32_t px[128 * 128];
	uint16_t *p16 = (uint16_t *)px;
	uint8_t *p8 = (uint8_t *)px;
	GLuint tex;
	int x, y, i, l;

	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)min);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)mag);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	for (l = 0; l == 0 || (level0 && n >= 1); l++, n /= 2) {
		static const uint32_t shade[8] = { 0, 0xff0000ff, 0xff00ff00, 0xffff0000, 0xff00ffff, 0xffff00ff, 0xffffff00, 0xffffffff };

		for (y = i = 0; y < n; y++)
			for (x = 0; x < n; x++, i++) {
				uint32_t c = l ? shade[l] : texel(x, y, n), r = c & 255, g = c >> 8 & 255, b = c >> 16 & 255, a = c >> 24;

				if (type == GL_UNSIGNED_SHORT_5_6_5) p16[i] = (uint16_t)(r >> 3 << 11 | g >> 2 << 5 | b >> 3);
				else if (type == GL_UNSIGNED_SHORT_4_4_4_4) p16[i] = (uint16_t)(r >> 4 << 12 | g >> 4 << 8 | b >> 4 << 4 | a >> 4);
				else if (type == GL_UNSIGNED_SHORT_5_5_5_1) p16[i] = (uint16_t)(r >> 3 << 11 | g >> 3 << 6 | b >> 3 << 1 | a >> 7);
				else if (format == GL_LUMINANCE || format == GL_ALPHA) p8[i] = (uint8_t)r;
				else if (format == GL_LUMINANCE_ALPHA) p16[i] = (uint16_t)(r | a << 8);
				else if (format == GL_RGB) { p8[i * 3] = (uint8_t)r; p8[i * 3 + 1] = (uint8_t)g; p8[i * 3 + 2] = (uint8_t)b; }
				else px[i] = c;
			}
		glTexImage2D(GL_TEXTURE_2D, l, (GLint)format, n, n, 0, format, type, px);
	}
	glEnable(GL_TEXTURE_2D);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	return tex;
}

static void sc_blend(void)		/* all factors, over a picture with colours and alpha */
{
	static const GLenum src[] = { GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA,
				      GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
	static const GLenum dst[] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
				      GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
	int i, k;

	ortho();
	for (i = 0; i < 4; i++) {
		glColor4f(i & 1 ? 0.8f : 0.2f, i & 2 ? 0.7f : 0.1f, 0.4f, i & 1 ? 0.75f : 0.25f);
		quad((float)(32 * i), 0, 32, S, 0);
	}
	glEnable(GL_BLEND);
	for (i = 0; i < 8; i++)
		for (k = 0; k < 8; k++) {
			glBlendFunc(src[i], dst[k]);
			glColor4f(0.9f, 0.3f, 0.5f, 0.4f);
			quad((float)(16 * i + 1), (float)(16 * k + 1), 14, 14, 0);
		}
}
static void sc_alpha_test(void)
{
	static const GLenum f[] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
	int i;

	ortho();
	pattern(GL_RGBA, GL_UNSIGNED_BYTE, 32, GL_NEAREST, GL_NEAREST, 0);
	glEnable(GL_ALPHA_TEST);
	for (i = 0; i < 8; i++) {
		glAlphaFunc(f[i], i == 2 || i == 5 ? 1.f : 0.6f);
		quad((float)(i % 4 * 32), (float)(i / 4 * 64), 32, 64, 0);
	}
}
static void sc_formats(void)
{
	static const struct { GLenum f, t; } k[8] = {
		{ GL_RGB, GL_UNSIGNED_SHORT_5_6_5 }, { GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4 }, { GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1 },
		{ GL_LUMINANCE, GL_UNSIGNED_BYTE }, { GL_ALPHA, GL_UNSIGNED_BYTE }, { GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE },
		{ GL_RGB, GL_UNSIGNED_BYTE }, { GL_RGBA, GL_UNSIGNED_BYTE } };
	int i;

	ortho();
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	for (i = 0; i < 8; i++) {
		pattern(k[i].f, k[i].t, 32, GL_NEAREST, GL_NEAREST, 0);
		glColor4f(1, 0.8f, 0.9f, 1);
		quad((float)(i % 4 * 32), (float)(i / 4 * 64), 32, 64, 0);
	}
}
static void sc_smooth_texture(void)
{
	ortho();
	pattern(GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 16, GL_LINEAR, GL_LINEAR, 0);
	quad(0, 0, 100, 128, 0);
	pattern(GL_RGBA, GL_UNSIGNED_BYTE, 8, GL_LINEAR, GL_LINEAR, 0);
	quad(100, 0, 28, 128, 0);
}
static void sc_wrap(void)
{
	static const GLfloat v[8] = { 0, 0, 128, 0, 0, 128, 128, 128 }, t[8] = { -1.5f, -0.5f, 2.5f, -0.5f, -1.5f, 1.5f, 2.5f, 1.5f };

	ortho();
	pattern(GL_RGBA, GL_UNSIGNED_BYTE, 32, GL_NEAREST, GL_NEAREST, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glVertexPointer(2, GL_FLOAT, 0, v);
	glTexCoordPointer(2, GL_FLOAT, 0, t);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static void floor_scene(GLenum min)		/* a plane into the distance */
{
	static const GLfloat v[12] = { -8, -1, 1, 8, -1, 1, -8, -1, -30, 8, -1, -30 }, t[8] = { 0, 0, 4, 0, 0, 8, 4, 8 };

	vgp_camera();
	glLoadIdentity();
	pattern(GL_RGBA, GL_UNSIGNED_BYTE, 64, min, min == GL_NEAREST_MIPMAP_NEAREST ? GL_NEAREST : GL_LINEAR, 1);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	glVertexPointer(3, GL_FLOAT, 0, v);
	glTexCoordPointer(2, GL_FLOAT, 0, t);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static void sc_mip_nearest(void) { floor_scene(GL_NEAREST_MIPMAP_NEAREST); }
static void sc_mip_linear(void) { floor_scene(GL_LINEAR_MIPMAP_NEAREST); }
static void sc_mip_trilinear(void) { floor_scene(GL_LINEAR_MIPMAP_LINEAR); }
static void sc_texenv(void)
{
	static const GLint env[4] = { GL_MODULATE, GL_DECAL, GL_BLEND, GL_ADD };
	static const GLfloat ec[4] = { 0.2f, 0.9f, 0.5f, 1 };
	int i;

	ortho();
	pattern(GL_RGBA, GL_UNSIGNED_BYTE, 32, GL_NEAREST, GL_NEAREST, 0);
	glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, ec);
	glColor4f(0.7f, 0.5f, 0.3f, 0.9f);
	for (i = 0; i < 4; i++) {
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, env[i]);
		quad((float)(i * 32), 0, 32, 64, 0);
	}
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	quad(0, 64, 64, 64, 0);
}
static void sc_two_textures(void)
{
	static const GLint env[4] = { GL_MODULATE, GL_ADD, GL_DECAL, GL_REPLACE };
	int i;

	ortho();
	pattern(GL_RGBA, GL_UNSIGNED_BYTE, 32, GL_NEAREST, GL_NEAREST, 0);
	glActiveTexture(GL_TEXTURE1);
	glClientActiveTexture(GL_TEXTURE1);
	pattern(GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 8, GL_LINEAR, GL_LINEAR, 0);
	glClientActiveTexture(GL_TEXTURE0);
	for (i = 0; i < 4; i++) {
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, env[i]);
		quad((float)(i % 2 * 64), (float)(i / 2 * 64), 64, 64, 0);
	}
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glDisable(GL_TEXTURE_2D);
	glActiveTexture(GL_TEXTURE0);
}
static void sc_offset(void)		/* a picture on a wall: depth offset */
{
	int i;

	vgp_camera();
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_LESS);
	glColor4f(0.2f, 0.4f, 0.8f, 1);
	quad(-1, -1, 2, 2, 0);
	glEnable(GL_POLYGON_OFFSET_FILL);
	for (i = 0; i < 4; i++) {
		glPolygonOffset(0, i & 1 ? 4.f : -4.f);
		glColor4f(1, i & 2 ? 1.f : 0.f, 0, 1);
		quad(-0.9f + 0.45f * (float)i, -0.5f, 0.4f, 1, 0);
	}
}
static void sc_depth_funcs(void)
{
	static const GLenum f[] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
	int i;

	ortho();
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_ALWAYS);
	glColor4f(0, 0, 1, 1);
	quad(0, 0, 128, 40, 0.5f);
	quad(0, 40, 128, 40, 0);
	quad(0, 80, 128, 48, -0.5f);
	for (i = 0; i < 8; i++) {
		glDepthFunc(f[i]);
		glColor4f(1, 1, 0, 1);
		quad((float)(i * 16 + 2), 4, 12, 120, 0);
	}
}
static void sc_offset_scale(void)	/* columns: 2^-8 ... 2^-23 behind the plane; rows: offset -1, -4 ... -16384 */
{
	int i, k;

	ortho();
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_ALWAYS);
	glColor4f(0, 0, 1, 1);
	quad(0, 0, S, S, 0);
	glDepthFunc(GL_LESS);
	glColor4f(1, 1, 0, 1);
	glEnable(GL_POLYGON_OFFSET_FILL);
	for (k = 0; k < 8; k++) {
		glPolygonOffset(0, -(float)(1 << 2 * k));
		for (i = 0; i < 16; i++)
			quad((float)(i * 8 + 1), (float)(k * 16 + 2), 6, 12, -ldexpf(1.f, -7 - i));
	}
}
static void sc_masks(void)
{
	int i;

	ortho();
	for (i = 0; i < 16; i++) {
		glColorMask((GLboolean)(i & 1), (GLboolean)(i >> 1 & 1), (GLboolean)(i >> 2 & 1), (GLboolean)(i >> 3));
		glColor4f(1, 1, 0.9f, 1);
		quad((float)(i % 4 * 32 + 2), (float)(i / 4 * 32 + 2), 28, 28, 0);
	}
	glColorMask(1, 1, 1, 1);
}
static void sc_near_plane(void)		/* triangles that reach behind the eye */
{
	static const GLfloat v[18] = { -3, -1, 2, 3, -1, 2, 0, -1, -10,  0.2f, -2, 1, 3, 2, 1, 0.5f, 0, -8 };
	static const GLubyte c[24] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255, 0, 255, 255, 255, 255, 0, 255, 255 };

	vgp_camera();
	glLoadIdentity();
	glVertexPointer(3, GL_FLOAT, 0, v);
	glEnableClientState(GL_COLOR_ARRAY);
	glColorPointer(4, GL_UNSIGNED_BYTE, 0, c);
	glDrawArrays(GL_TRIANGLES, 0, 6);
}
static void sc_inside(void)		/* the mesh all around the eye, back faces away */
{
	sc_textured();
	glLoadIdentity();
	glScalef(6, 6, 6);
	glTranslatef(0, 0, -0.2f);
	glRotatef(50, 1, 0.4f, 0.2f);
	glEnable(GL_CULL_FACE);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
	glCullFace(GL_FRONT);
	glTranslatef(0.3f, 0, 0.1f);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
	glDisable(GL_CULL_FACE);
}
static void sc_cull(void)		/* the front of the mesh, its back, both the other way round, strips */
{
	int i;

	for (i = 0; i < 8; i++) {
		vgp_camera();
		glViewport(i % 4 * 32, i / 4 * 64, 32, 64);
		glEnableClientState(GL_COLOR_ARRAY);
		glColorPointer(4, GL_UNSIGNED_BYTE, 0, vg_col);
		glRotatef(i < 4 ? 0.f : 200.f, 0, 1, 0);
		glEnable(GL_CULL_FACE);
		glCullFace(i & 1 ? GL_FRONT : GL_BACK);
		glFrontFace(i & 2 ? GL_CW : GL_CCW);
		glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
		glTranslatef(0, -2, 0);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, GRID * 2);
	}
	glDisable(GL_CULL_FACE);
}
static void sc_scissor(void)
{
	vgp_camera();
	glEnable(GL_SCISSOR_TEST);
	glScissor(20, 30, 70, 41);
	glClearColor(0.9f, 0.9f, 0.2f, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnableClientState(GL_COLOR_ARRAY);
	glColorPointer(4, GL_UNSIGNED_BYTE, 0, vg_col);
	glScalef(1.7f, 1.7f, 1.7f);
	glDrawElements(GL_TRIANGLES, vg_nidx, GL_UNSIGNED_SHORT, vg_idx);
	glDisable(GL_SCISSOR_TEST);
}
static void sc_points(void)
{
	vgp_camera();
	glEnable(GL_POINT_SMOOTH);
	glPointSize(5);
	glColor4f(1, 1, 0.3f, 1);
	glDrawArrays(GL_POINTS, 0, GRID * GRID);
}
static void sc_combine(void)
{
	ortho();
	pattern(GL_RGBA, GL_UNSIGNED_BYTE, 32, GL_NEAREST, GL_NEAREST, 0);
	glColor4f(0.7f, 0.5f, 0.3f, 0.9f);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
	glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 2);
	quad(0, 0, 64, 64, 0);
	glTexEnvi(GL_TEXTURE_ENV, GL_RGB_SCALE, 1);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_ADD_SIGNED);
	quad(64, 0, 64, 64, 0);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_SUBTRACT);
	quad(0, 64, 64, 64, 0);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_DOT3_RGB);
	quad(64, 64, 64, 64, 0);
}

static const struct { const char *name; void (*draw)(void); } scenes[] = {
#define SC(n) { #n, sc_##n }
	SC(unlit_color), SC(unlit_color_arrays), SC(unlit_const_strip), SC(fan_colorf), SC(textured), SC(texmatrix_fixed),
	SC(shorts), SC(lit), SC(lit_textured_strip), SC(lit_specular_2), SC(lit_short_normals), SC(lit_long_direction), SC(lit_colormat_normalize),
	SC(lit_colormat_current_rescale), SC(two_draws), SC(program_kinds), SC(long), SC(fog), SC(point_light), SC(lines),
	SC(flat), SC(small_viewport), SC(model), SC(blend), SC(alpha_test), SC(formats), SC(smooth_texture), SC(wrap),
	SC(mip_nearest), SC(mip_linear), SC(mip_trilinear), SC(texenv), SC(two_textures), SC(offset), SC(offset_scale), SC(depth_funcs),
	SC(masks), SC(near_plane), SC(inside), SC(cull), SC(scissor), SC(points), SC(combine),
};

int main(int argc, char **argv)
{
	static const EGLint want[] = { EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 16, EGL_NONE };
	static const EGLint size[] = { EGL_WIDTH, S, EGL_HEIGHT, S, EGL_NONE };
	static uint8_t px[S * S * 4];
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	FILE *f = argc > 1 ? fopen(argv[1], "wb") : NULL;
	EGLConfig cfg;
	EGLint n;
	unsigned i;
	int bad = 0;

	if (!f || !eglInitialize(d, NULL, NULL) || !eglChooseConfig(d, want, &cfg, 1, &n) || n < 1) {
		fprintf(stderr, "usage: scenes FILE [scene] (EGL error %#x)\n", eglGetError());
		return 1;
	}
	vgp_mesh();
	mg_build(7);
	for (i = 0; i < sizeof(scenes) / sizeof(scenes[0]); i++) {
		EGLContext c;
		EGLSurface s;
		GLenum e;

		if (argc > 2 && strcmp(argv[2], scenes[i].name))
			continue;
		c = eglCreateContext(d, cfg, EGL_NO_CONTEXT, NULL);	/* every scene from the default state */
		s = eglCreatePbufferSurface(d, cfg, size);
		if (!eglMakeCurrent(d, s, s, c)) {
			fprintf(stderr, "%s: no surface, EGL error %#x\n", scenes[i].name, eglGetError());
			return 1;
		}
		glViewport(0, 0, S, S);
		glClearColor(0.2f, 0.25f, 0.3f, 0.5f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		glEnable(GL_DEPTH_TEST);
		glDepthFunc(GL_LEQUAL);
		scenes[i].draw();
		glReadPixels(0, 0, S, S, GL_RGBA, GL_UNSIGNED_BYTE, px);
		e = glGetError();
		if (e) {
			printf("%s: GL error %#x\n", scenes[i].name, e);
			bad = 1;
		}
		fprintf(f, "%s\n", scenes[i].name);
		fwrite(px, 1, sizeof(px), f);
		eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		eglDestroySurface(d, s);
		eglDestroyContext(d, c);
	}
	eglTerminate(d);
	return fclose(f) || bad;
}
