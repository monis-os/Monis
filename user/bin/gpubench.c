/* user/bin/gpubench.c - Monis native GPU & 3D software/hardware pipeline benchmark.
 * Uses integer fixed-point math and reads /proc/dri for live DRM/KMS driver info. */
#include <gui.h>
#include <monis.h>
#include <monis/i18n.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

/* Quarter-wave sin LUT (0..64 -> 0..256), extended to 256-step full circle. */
static const int16_t qsin[65] = {
      0,   6,  13,  19,  25,  31,  38,  44,  50,  56,  62,  68,  74,  80,  86,  92,
     98, 104, 109, 115, 121, 126, 132, 137, 142, 147, 152, 157, 162, 167, 172, 177,
    181, 185, 190, 194, 198, 202, 206, 209, 213, 216, 220, 223, 226, 229, 231, 234,
    237, 239, 241, 243, 245, 247, 248, 250, 251, 252, 253, 254, 255, 255, 256, 256, 256
};

static int isin(int a)
{
    a &= 255;
    if (a < 64) return qsin[a];
    if (a < 128) return qsin[128 - a];
    if (a < 192) return -qsin[a - 128];
    return -qsin[256 - a];
}

static int icos(int a)
{
    return isin(a + 64);
}

static void draw_line(struct surface *s, int x0, int y0, int x1, int y1, uint32_t col)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int sx = x0 < x1 ? 1 : -1;
    int dy = -(y1 > y0 ? y1 - y0 : y0 - y1);
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        if ((unsigned)x0 < (unsigned)s->w && (unsigned)y0 < (unsigned)s->h)
            s->px[y0 * s->stride + x0] = col;
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

static void read_dri_summary(char *drv, size_t dcap, char *mode, size_t mcap)
{
    snprintf(drv, dcap, "Monis Framebuffer");
    snprintf(mode, mcap, "GOP");
    FILE *f = fopen("/proc/dri", "r");
    if (!f)
        return;
    char line[160];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strncmp(line, "Driver   :", 10) == 0) {
            char *p = line + 10; while (*p == ' ') p++;
            snprintf(drv, dcap, "%s", p);
        } else if (strncmp(line, "Mode     :", 10) == 0) {
            char *p = line + 10; while (*p == ' ') p++;
            snprintf(mode, mcap, "%s", p);
        }
    }
    fclose(f);
}

int main(void)
{
    struct window w;
    if (win_open(&w, T("GPU Benchmark"), 520, 420, ICON_MONITOR, 0) < 0)
        return 0;
    struct ui ui = {0};
    ui.win = &w;

    char drv[80], mode[40];
    read_dri_summary(drv, sizeof drv, mode, sizeof mode);

    int ang = 0;
    uint32_t frames = 0, fps = 0;
    uint64_t t0 = uptime_ms();
    int drm_status = 0; /* 0=idle, 1=pass, -1=fail */

    static const int8_t verts[8][3] = {
        {-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
        {-1,-1, 1}, {1,-1, 1}, {1,1, 1}, {-1,1, 1},
    };
    static const uint8_t edges[12][2] = {
        {0,1},{1,2},{2,3},{3,0}, {4,5},{5,6},{6,7},{7,4},
        {0,4},{1,5},{2,6},{3,7},
    };

    for (;;) {
        struct win_event ev;
        int r = win_wait(&w, &ev, 16);
        if (r < 0)
            return 0;
        if (r > 0) {
            ui_feed(&ui, &ev);
            if (ev.type == WEV_CLOSE)
                return 0;
        }

        gfx_fill(&w.s, 0, 0, w.s.w, w.s.h, UI_BG);

        /* Header card */
        gfx_fill(&w.s, 14, 14, w.s.w - 28, 66, 0xFF1E222A);
        text_draw(&w.s, 26, 24, &font_ui_bold, drv, 0xFFE6EDF3);
        char info_line[96];
        snprintf(info_line, sizeof info_line, "Mode: %s   |   FPS: %u   |   Frames: %u",
                 mode, fps, frames);
        text_draw(&w.s, 26, 48, &font_ui, info_line, 0xFF8B949E);

        /* Viewport */
        int vx = 14, vy = 92, vw = w.s.w - 28, vh = w.s.h - 156;
        for (int y = 0; y < vh; y++) {
            uint32_t *row = w.s.px + (vy + y) * w.s.stride + vx;
            uint32_t base = (uint32_t)((y * 32) / vh);
            for (int x = 0; x < vw; x++) {
                uint32_t c = (uint32_t)(((x + ang) ^ (y + ang)) & 31);
                row[x] = 0xFF000000U | ((14 + base / 2) << 16) | ((18 + c / 2) << 8) | (32 + base);
            }
        }

        int cx = vx + vw / 2;
        int cy = vy + vh / 2;
        int sx = isin(ang), cx_a = icos(ang);
        int sy = isin(ang + 32), cy_a = icos(ang + 32);
        int px[8], py[8];
        for (int i = 0; i < 8; i++) {
            int x = verts[i][0] * 70;
            int y = verts[i][1] * 70;
            int z = verts[i][2] * 70;
            int x1 = (x * cx_a - z * sx) >> 8;
            int z1 = (x * sx + z * cx_a) >> 8;
            int y2 = (y * cy_a - z1 * sy) >> 8;
            int z2 = (y * sy + z1 * cy_a) >> 8;
            int dist = 280 + z2;
            if (dist < 64) dist = 64;
            px[i] = cx + (x1 * 240) / dist;
            py[i] = cy + (y2 * 240) / dist;
        }
        for (int e = 0; e < 12; e++) {
            uint32_t col = (e < 4) ? 0xFF58A6FF : (e < 8) ? 0xFF3FB950 : 0xFFF78166;
            draw_line(&w.s, px[edges[e][0]], py[edges[e][0]],
                      px[edges[e][1]], py[edges[e][1]], col);
        }

        /* Footer */
        struct rect btn = { 14, w.s.h - 48, 160, 34 };
        const char *blabel = drm_status == 1 ? T("DRM Test: PASS") :
                             drm_status == -1 ? T("DRM Test: FAIL") : T("Run DRM Test");
        if (ui_button(&ui, 1, btn, blabel, drm_status == 1)) {
            pid_t pid = fork();
            if (pid == 0) {
                char *argv[] = { "/linux/bin/drmtest", NULL };
                execv("/linux/bin/drmtest", argv);
                _exit(127);
            } else if (pid > 0) {
                int st = 0;
                waitpid(pid, &st, 0);
                drm_status = (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 1 : -1;
            }
        }
        ui_end(&ui);
        win_present(&w);

        ang = (ang + 2) & 255;
        frames++;
        uint64_t now = uptime_ms();
        if (now - t0 >= 1000) {
            fps = (uint32_t)((frames * 1000ULL) / (now - t0));
            frames = 0;
            t0 = now;
        }
    }
}
