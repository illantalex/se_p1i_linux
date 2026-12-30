/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Moving water, lava and teleporters, in place of R_UpdateWarpTextures() in common/gl_warp.c,
 * which the Makefile gives another name.
 *
 * TyrQuake draws the waves into the back buffer and copies them into a texture. On the P1i's core that
 * would mean finishing the picture twice per frame, so the processor calculates the 64x64 texels, and
 * not more often than 15 times per second.
 */
#include "client.h"
#include "console.h"
#include "glquake.h"
#include "model.h"
#include "qpic.h"
#include "quakedef.h"
#include "vid.h"

#ifdef NQ_HACK
#include "host.h"
#endif

#define TURBSCALE (256.0 / (2 * M_PI))
static const float turbsin[256] = {
#include "gl_warp_sin.h"
};

#define SIZE 64

void
R_UpdateWarpTextures(void)
{
    static double next;
    static uint32_t out[SIZE * SIZE];
    int i, x, y, shift[SIZE];

    if (cl.paused || r_drawflat.value || r_lightmap.value)
	return;
    if (realtime < next && next - realtime < 1.0)
	return;			/* the marks stay, so nothing is missed */
    next = realtime + 1.0 / 15.0;

    /* turbsin is in 1/128 of the picture, one wave over its whole size */
    for (i = 0; i < SIZE; i++) {
	float turb = turbsin[(int)(i * (256.0f / SIZE) + realtime * TURBSCALE) & 255];

	shift[i] = (int)floorf(turb * (SIZE / 128.0f) + 0.5f);
    }

    for (i = 0; i < cl.worldmodel->numtextures; i++) {
	texture_t *texture = cl.worldmodel->textures[i];
	const byte *src;
	int wmask, hmask, xstep, ystep;

	if (!texture || !texture->mark || texture->name[0] != '*')
	    continue;
	texture->mark = 0;
	/* sizes are powers of two in practice; others stay still */
	if ((texture->width & (texture->width - 1)) || (texture->height & (texture->height - 1)))
	    continue;
	src = (const byte *)(texture + 1);
	wmask = texture->width - 1;
	hmask = texture->height - 1;
	xstep = texture->width * 256 / SIZE;
	ystep = texture->height * 256 / SIZE;
	for (y = 0; y < SIZE; y++) {
	    uint32_t *d = out + y * SIZE;

	    for (x = 0; x < SIZE; x++) {
		int u = (((x + shift[y]) * xstep) >> 8) & wmask;
		int v = (((y + shift[x]) * ystep) >> 8) & hmask;

		d[x] = qpal_standard.colors[src[v * texture->width + u]].rgba;
	    }
	}
	GL_Bind(texture->gl_warpimage);
	if (texture->gl_warpimagesize != SIZE) {
	    texture->gl_warpimagesize = SIZE;
	    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, SIZE, SIZE, 0, GL_RGBA, GL_UNSIGNED_BYTE, out);
	} else {
	    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, SIZE, SIZE, GL_RGBA, GL_UNSIGNED_BYTE, out);
	}
    }
}
