/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * TyrQuake's display on the P1i: EGL and OpenGL ES 1.1 of ../gles, drawing into the framebuffer.
 *
 * The phone lies on its side by default (320x240, keypad on the right). -portrait: standing, 240x320;
 * -flip: lying the other way round. -size WxH takes a smaller picture.
 */
#include <stdio.h>
#include <stdlib.h>
#include <EGL/egl.h>
#include <GL/gl.h>
#include <p1iegl.h>

#include "cmd.h"
#include "common.h"
#include "console.h"
#include "glquake.h"
#include "input.h"
#include "quakedef.h"
#include "host.h"
#include "sbar.h"
#include "screen.h"
#include "sound.h"
#include "sys.h"
#include "vid.h"

#include "p1i.h"

viddef_t vid;
float gldepthmin, gldepthmax;
void (*VID_SetGammaRamp)(unsigned short ramp[3][256]) = NULL;
int p1i_rotate = 1;

static EGLDisplay dpy = EGL_NO_DISPLAY;
static EGLSurface surface = EGL_NO_SURFACE;
static EGLContext context = EGL_NO_CONTEXT;
static qvidmode_t mode;

qboolean VID_CheckAdequateMem(int width, int height) { return true; }
void VID_LockBuffer(void) {}
void VID_UnlockBuffer(void) {}
void VID_Update(vrect_t *rects) {}
void D_BeginDirectRect(int x, int y, const byte *pbitmap, int width, int height) {}
void D_EndDirectRect(int x, int y, int width, int height) {}
void VID_RegisterVariables(void) {}
void VID_AddCommands(void) {}

void *GL_GetProcAddress(const char *name) { return qc_proc(name); }

void
VID_GetDesktopRect(vrect_t *rect)
{
    rect->x = rect->y = 0;
    rect->width = mode.width;
    rect->height = mode.height;
}

void
VID_InitColormap(const byte *palette)
{
    vid.colormap = host_colormap;
    vid.fullbright = 256 - LittleLong(*((int *)vid.colormap + 2048));
}

void VID_SetPalette(const byte *palette) { QPic32_InitPalettes(palette); }
void VID_ShiftPalette(const byte *palette) {}	/* gl_polyblend does it */

qboolean
VID_SetMode(const qvidmode_t *newmode, const byte *palette)
{
    /* there is one mode; only the first call opens the display */
    static struct p1i_native_window win;
    static const EGLint want[] = {
	EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 16, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_NONE
    };
    EGLConfig config;
    EGLint n = 0;

    if (context != EGL_NO_CONTEXT)
	return true;

    dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(dpy, NULL, NULL))
	Sys_Error("%s: no display: is /dev/dri/renderD128 there, and are you root?", __func__);
    if (!eglChooseConfig(dpy, want, &config, 1, &n) || n < 1)
	Sys_Error("%s: eglChooseConfig: 0x%x", __func__, eglGetError());
    win.width = newmode->width;
    win.height = newmode->height;
    surface = eglCreateWindowSurface(dpy, config, &win, NULL);
    context = eglCreateContext(dpy, config, EGL_NO_CONTEXT, NULL);
    if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, surface, surface, context))
	Sys_Error("%s: EGL error 0x%x", __func__, eglGetError());
    eglSwapInterval(dpy, 0);

    VID_SetPalette(palette);
    VID_InitColormap(palette);
    GL_Init();

    vsync_available = adaptive_vsync_available = false;
    vid.numpages = 0;
    vid.width = vid.conwidth = newmode->width;
    vid.height = vid.conheight = newmode->height;
    vid.aspect = 1;
    vid_currentmode = newmode;
    vid.recalc_refdef = 1;
    SCR_CheckResize();
    Con_CheckResize();
    return true;
}

void
VID_Init(const byte *palette)
{
    int i;

    mode.width = 320;
    mode.height = 240;
    if (COM_CheckParm("-portrait")) {
	p1i_rotate = 0;
	mode.width = 240;
	mode.height = 320;
    } else if (COM_CheckParm("-flip")) {
	p1i_rotate = 3;
    }
    i = COM_CheckParm("-size");
    if (i && i < com_argc - 1)
	sscanf(com_argv[i + 1], "%dx%d", &mode.width, &mode.height);
    setenv("P1I_GLES_ROTATE", p1i_rotate == 0 ? "0" : p1i_rotate == 1 ? "1" : "3", 1);

    mode.bpp = 32;
    mode.refresh = 0;
    mode.min_scale = 1;
    mode.resolution.scale = 1;
    vid_modelist = &mode;
    vid_nummodes = 1;
    VID_LoadConfig();
    VID_SetMode(&mode, palette);
    vid_menudrawfn = VID_MenuDraw;
    vid_menukeyfn = VID_MenuKey;
}

void
VID_Shutdown(void)
{
    if (dpy == EGL_NO_DISPLAY)
	return;
    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglTerminate(dpy);
    dpy = EGL_NO_DISPLAY;
}

void
GL_BeginRendering(int *x, int *y, int *width, int *height)
{
    *x = *y = 0;
    *width = vid.width;
    *height = vid.height;
}

void
GL_EndRendering(void)
{
    qc_flush();
    eglSwapBuffers(dpy, surface);
}

void VID_ProcessEvents(void) { IN_P1i_Events(); }
void Sys_SendKeyEvents(void) { VID_ProcessEvents(); }
