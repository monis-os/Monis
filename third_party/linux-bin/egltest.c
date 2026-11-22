#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <wayland-client.h>
#include <wayland-egl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef EGL_PLATFORM_SURFACELESS_MESA
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#endif
#ifndef EGL_PLATFORM_WAYLAND_KHR
#define EGL_PLATFORM_WAYLAND_KHR 0x31D8
#endif

static struct wl_compositor *g_comp = NULL;

static void reg_global(void *data, struct wl_registry *reg, uint32_t id, const char *iface, uint32_t ver)
{
    (void)data; (void)ver;
    if (strcmp(iface, wl_compositor_interface.name) == 0)
        g_comp = wl_registry_bind(reg, id, &wl_compositor_interface, 1);
}
static void reg_remove(void *data, struct wl_registry *reg, uint32_t id) { (void)data; (void)reg; (void)id; }
static const struct wl_registry_listener reg_listener = { reg_global, reg_remove };

static int run_wayland_egl(void)
{
    struct wl_display *wdpy = wl_display_connect(NULL);
    if (!wdpy) { fprintf(stderr, "egltest-wl: wl_display_connect failed\n"); return 10; }
    struct wl_registry *reg = wl_display_get_registry(wdpy);
    wl_registry_add_listener(reg, &reg_listener, NULL);
    wl_display_roundtrip(wdpy);
    if (!g_comp) { fprintf(stderr, "egltest-wl: no wl_compositor\n"); return 11; }

    EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, wdpy, NULL);
    if (dpy == EGL_NO_DISPLAY) { fprintf(stderr, "egltest-wl: eglGetPlatformDisplay failed\n"); return 12; }
    EGLint maj = 0, min = 0;
    if (!eglInitialize(dpy, &maj, &min)) { fprintf(stderr, "egltest-wl: eglInitialize failed (0x%x)\n", eglGetError()); return 13; }
    printf("egltest-wl: EGL %d.%d vendor=%s\n", maj, min, eglQueryString(dpy, EGL_VENDOR));

    const EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg; EGLint ncfg = 0;
    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
        fprintf(stderr, "egltest-wl: eglChooseConfig failed (0x%x)\n", eglGetError()); return 14;
    }
    struct wl_surface *wsurf = wl_compositor_create_surface(g_comp);
    struct wl_egl_window *ewin = wl_egl_window_create(wsurf, 256, 256);
    EGLSurface surf = eglCreateWindowSurface(dpy, cfg, (EGLNativeWindowType)ewin, NULL);
    if (surf == EGL_NO_SURFACE) { fprintf(stderr, "egltest-wl: eglCreateWindowSurface failed (0x%x)\n", eglGetError()); return 15; }

    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, surf, surf, ctx)) {
        fprintf(stderr, "egltest-wl: context/makeCurrent failed (0x%x)\n", eglGetError()); return 16;
    }
    printf("egltest-wl: GL_RENDERER=%s\n", glGetString(GL_RENDERER));
    glViewport(0, 0, 256, 256);
    glClearColor(0.25f, 0.50f, 0.75f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!eglSwapBuffers(dpy, surf)) {
        fprintf(stderr, "egltest-wl: eglSwapBuffers failed (0x%x)\n", eglGetError()); return 17;
    }
    wl_display_roundtrip(wdpy);
    printf("egltest-wl: WAYLAND_DMABUF_SWAP_OK\n");

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    wl_egl_window_destroy(ewin);
    wl_surface_destroy(wsurf);
    eglTerminate(dpy);
    wl_display_disconnect(wdpy);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--wayland") == 0)
        return run_wayland_egl();
    EGLDisplay dpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (dpy == EGL_NO_DISPLAY)
        dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (dpy == EGL_NO_DISPLAY) {
        fprintf(stderr, "egltest: eglGetDisplay failed (0x%x)\n", eglGetError());
        return 1;
    }

    EGLint maj = 0, min = 0;
    if (!eglInitialize(dpy, &maj, &min)) {
        fprintf(stderr, "egltest: eglInitialize failed (0x%x)\n", eglGetError());
        return 2;
    }
    printf("egltest: EGL %d.%d vendor=%s\n", maj, min, eglQueryString(dpy, EGL_VENDOR));

    const EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg;
    EGLint ncfg = 0;
    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
        fprintf(stderr, "egltest: eglChooseConfig failed (0x%x)\n", eglGetError());
        return 3;
    }

    const EGLint pb_attr[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
    EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
    if (surf == EGL_NO_SURFACE) {
        fprintf(stderr, "egltest: eglCreatePbufferSurface failed (0x%x)\n", eglGetError());
        return 4;
    }

    eglBindAPI(EGL_OPENGL_ES_API);
    const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (ctx == EGL_NO_CONTEXT) {
        fprintf(stderr, "egltest: eglCreateContext failed (0x%x)\n", eglGetError());
        return 5;
    }

    if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
        fprintf(stderr, "egltest: eglMakeCurrent failed (0x%x)\n", eglGetError());
        return 6;
    }

    printf("egltest: GL_RENDERER=%s\n", glGetString(GL_RENDERER));
    glViewport(0, 0, 64, 64);
    glClearColor(0.25f, 0.50f, 0.75f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();

    uint8_t px[4] = {0};
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    printf("egltest: pixel=(%u,%u,%u,%u)\n", px[0], px[1], px[2], px[3]);
    if (px[0] < 50 || px[1] < 110 || px[2] < 170) {
        fprintf(stderr, "egltest: unexpected pixel color\n");
        return 7;
    }

    eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(dpy, ctx);
    eglDestroySurface(dpy, surf);
    eglTerminate(dpy);
    printf("egltest: ALL PASSED\n");
    return 0;
}
