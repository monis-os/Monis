/* glfw_monis_shim.c - Tiny Wayland compatibility wrapper over libglfw_wayland.so
 * for Minecraft 1.18+ (LWJGL 3.2.2) on Monis OS.
 *
 * Upstream GLFW 3.3 Wayland emits GLFW_PLATFORM_ERROR (65544) on X11-only calls
 * that Minecraft 1.18 makes during startup (glfwFocusWindow, glfwSetWindowIcon,
 * glfwSetWindowPos, glfwGetWindowPos), and Minecraft's boot error callback treats
 * any GLFW error as a fatal driver crash. This shim intercepts those four no-op
 * calls and filters benign Wayland platform warnings in glfwSetErrorCallback while
 * forwarding every other GLFW symbol directly to DT_NEEDED libglfw_wayland.so.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

typedef void (*GLFWerrorfun)(int error_code, const char *description);

static GLFWerrorfun user_error_cb = NULL;
static GLFWerrorfun (*real_glfwSetErrorCallback)(GLFWerrorfun) = NULL;

static void filtered_error_cb(int code, const char *desc)
{
    /* 65544 = GLFW_PLATFORM_ERROR, 65548 = GLFW_FEATURE_UNAVAILABLE */
    if ((code == 65544 || code == 65548) && desc && strncmp(desc, "Wayland:", 8) == 0) {
        fprintf(stderr, "[glfw-monis] non-fatal %d: %s\n", code, desc);
        return;
    }
    if (user_error_cb)
        user_error_cb(code, desc);
}

GLFWerrorfun glfwSetErrorCallback(GLFWerrorfun cb)
{
    if (!real_glfwSetErrorCallback)
        real_glfwSetErrorCallback = (GLFWerrorfun (*)(GLFWerrorfun))dlsym(RTLD_NEXT, "glfwSetErrorCallback");
    GLFWerrorfun prev = user_error_cb;
    user_error_cb = cb;
    if (real_glfwSetErrorCallback)
        real_glfwSetErrorCallback(cb ? filtered_error_cb : NULL);
    return prev;
}

void glfwFocusWindow(void *window)
{
    (void)window;
}

void glfwSetWindowIcon(void *window, int count, const void *images)
{
    (void)window;
    (void)count;
    (void)images;
}

void glfwSetWindowPos(void *window, int xpos, int ypos)
{
    (void)window;
    (void)xpos;
    (void)ypos;
}

void glfwGetWindowPos(void *window, int *xpos, int *ypos)
{
    (void)window;
    if (xpos) *xpos = 0;
    if (ypos) *ypos = 0;
}
