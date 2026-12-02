/* monitor: graphical System Monitor - memory, uptime, processes, kill. */
#include <gui.h>
#include <monis/i18n.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <monis.h>

#define MAXP     128
#define HIST     60
#define ROWH     24
#define TABLE_HDR 22

static struct procinfo procs[MAXP];
static int nprocs;
static int sel_pid = -1;          /* selected pid, -1 = none */
static int scroll;                /* first visible row index */
static unsigned char hist[HIST];  /* memory usage %, ring buffer */
static int hist_n;                /* samples collected so far, <= HIST */
static int hist_head;             /* next slot to write */
static int64_t last_sample;
static struct sysinfo si;
static int my_pid;
static char gpu_drv[48] = "GOP";
static char gpu_stats[48] = "0 flips";
static char cpu_temp_str[32] = "";

/* Take a memory/process snapshot; called once at start and every 1000ms. */
static void sample(void)
{
    sysinfo(&si);
    int n = proclist(procs, MAXP);
    nprocs = n < 0 ? 0 : n;

    unsigned pct = 0;
    if (si.total_ram)
        pct = (unsigned)((si.total_ram - si.free_ram) * 100 / si.total_ram);
    if (pct > 100)
        pct = 100;
    hist[hist_head] = (unsigned char)pct;
    hist_head = (hist_head + 1) % HIST;
    if (hist_n < HIST)
        hist_n++;

    FILE *df = fopen("/proc/dri", "r");
    if (df) {
        char line[160];
        while (fgets(line, sizeof line, df)) {
            line[strcspn(line, "\r\n")] = 0;
            if (strncmp(line, "Driver   :", 10) == 0) {
                char *p = line + 10; while (*p == ' ') p++;
                char *sp = strchr(p, ' ');
                if (sp) *sp = 0;
                snprintf(gpu_drv, sizeof gpu_drv, "%s", p);
            } else if (strncmp(line, "GEM Objs :", 10) == 0) {
                char *pf = strstr(line, "PageFlips:");
                if (pf) {
                    pf += 10; while (*pf == ' ') pf++;
                    snprintf(gpu_stats, sizeof gpu_stats, "%s flips", pf);
                }
            }
        }
        fclose(df);
    }

    FILE *nvf = fopen("/proc/nv", "r");
    if (nvf) {
        char nline[160];
        int nv_temp = 0;
        int nv_online = 0;
        int nv_vram_tot = 0, nv_vram_used = 0;
        while (fgets(nline, sizeof nline, nvf)) {
            nline[strcspn(nline, "\r\n")] = 0;
            if (strncmp(nline, "GPU      : ", 11) == 0) {
                char *par = strchr(nline + 11, '(');
                if (par && par > nline + 11) par[-1] = 0;
                snprintf(gpu_drv, sizeof gpu_drv, "%s", nline + 11);
            } else if (strncmp(nline, "VRAM     : ", 11) == 0) {
                nv_vram_tot = atoi(nline + 11);
                char *cm = strchr(nline + 11, ',');
                if (cm) nv_vram_used = atoi(cm + 1);
            } else if (strncmp(nline, "Thermal  : ", 11) == 0) {
                nv_temp = atoi(nline + 11);
            } else if (strncmp(nline, "Status   : ", 11) == 0) {
                if (strstr(nline + 11, "ONLINE"))
                    nv_online = 1;
            }
        }
        if (nv_online && nv_vram_tot > 0 && nv_temp > 0)
            snprintf(gpu_stats, sizeof gpu_stats, "GSP-RM | %d/%d MiB | %d C", nv_vram_used, nv_vram_tot, nv_temp);
        else if (nv_online && nv_temp > 0)
            snprintf(gpu_stats, sizeof gpu_stats, "GSP-RM Online | %d C", nv_temp);
        else if (nv_online)
            snprintf(gpu_stats, sizeof gpu_stats, "GSP-RM Online");
        else if (nv_temp > 0)
            snprintf(gpu_stats, sizeof gpu_stats, "%d C", nv_temp);
        fclose(nvf);
    }

    cpu_temp_str[0] = 0;
    FILE *tf = fopen("/proc/thermal", "r");
    if (tf) {
        char tline[64];
        if (fgets(tline, sizeof tline, tf) && strncmp(tline, "CPU Temp: ", 10) == 0) {
            tline[strcspn(tline, "\r\n")] = 0;
            if (strcmp(tline + 10, "N/A") != 0)
                snprintf(cpu_temp_str, sizeof cpu_temp_str, "CPU %s", tline + 10);
        }
        fclose(tf);
    }
}

static void maybe_sample(void)
{
    int64_t now = uptime_ms();
    if (now - last_sample >= 1000) {
        last_sample = now;
        sample();
    }
}

static const char *state_name(uint32_t s)
{
    switch (s) {
    case PROC_RUNNING:  return T("running");
    case PROC_READY:    return T("ready");
    case PROC_SLEEPING: return T("sleeping");
    default:            return T("zombie");
    }
}

/* WP-274: friendly process names. Known names first, then Firefox helpers, then a
 * generic cleanup (strip "-bin" and trailing digits, capitalise). */
static const struct { const char *raw, *nice; } NICE[] = {
    { "firefox-bin", N_("Firefox") }, { "firefox", N_("Firefox") }, { "monis-wayland", N_("Display") },
    { "terminal", N_("Terminal") }, { "warmd", N_("Preloader") }, { "audiod", N_("Audio") },
    { "timesync", N_("Time sync") }, { "init", N_("System") }, { "selftest", N_("Self test") },
    { "settings", N_("Settings") }, { "files", N_("Files") }, { "notes", N_("Notes") }, { "calculator", N_("Calculator") },
    { "monitor", N_("System Monitor") }, { "mines", N_("Mines") }, { "solitaire", N_("Solitaire") },
    { "2048", N_("2048") }, { "snake", N_("Snake") }, { "sh", N_("Terminal") }, { "fetch", N_("System Info") },
    { "wclctl", N_("Windows Layer") }, { "btctl", N_("Bluetooth") },
    { "java", N_("Minecraft (Java)") }, { "Render thread", N_("Minecraft") }, { "minecraft", N_("Minecraft") },
};
static const char *FF_HELPERS[] = { "Web Content", "GPU", "Socket", "Privileged", "Isolated", "RDD", "Utility",
                                    "WebExtensions", "forkserver", "Data Decoder", "Isolated Servic" };

static void friendly_name(const char *raw, char *out, size_t cap)
{
    for (unsigned i = 0; i < sizeof NICE / sizeof NICE[0]; i++)
        if (strcmp(raw, NICE[i].raw) == 0) {
            snprintf(out, cap, "%s", T(NICE[i].nice));
            return;
        }
    for (unsigned i = 0; i < sizeof FF_HELPERS / sizeof FF_HELPERS[0]; i++)
        if (strncmp(raw, FF_HELPERS[i], strlen(FF_HELPERS[i])) == 0) {
            snprintf(out, cap, T("Firefox helper"));
            return;
        }
    snprintf(out, cap, "%s", raw);
    size_t n = strlen(out);
    if (n > 4 && strcmp(out + n - 4, "-bin") == 0)
        out[n -= 4] = 0;
    while (n > 1 && out[n - 1] >= '0' && out[n - 1] <= '9')
        out[--n] = 0;
    if (out[0] >= 'a' && out[0] <= 'z')
        out[0] = (char)(out[0] - 32);
}

/* Draw a rounded progress bar filled to pct (0..100). */
static void draw_bar(struct surface *s, struct rect r, unsigned pct)
{
    gfx_rrect(s, r.x, r.y, r.w, r.h, r.h / 2, UI_FIELD, 255);
    int fw = (int)((int64_t)r.w * pct / 100);
    if (fw < r.h)
        fw = pct ? r.h : 0;
    if (fw > r.w)
        fw = r.w;
    if (fw > 0)
        gfx_rrect(s, r.x, r.y, fw, r.h, r.h / 2, pct > 90 ? UI_DANGER : UI_ACCENT, 255);
}

/* Top summary cards: memory, process count, uptime. */
static void draw_cards(struct surface *s, struct rect r)
{
    int gap = 12;
    int cw = (r.w - gap * 3) / 4;
    struct rect c0 = { r.x, r.y, cw, r.h };
    struct rect c1 = { r.x + cw + gap, r.y, cw, r.h };
    struct rect c2 = { r.x + (cw + gap) * 2, r.y, cw, r.h };
    struct rect c3 = { r.x + (cw + gap) * 3, r.y, r.w - (cw + gap) * 3, r.h };

    ui_panel(s, c0);
    text_draw(s, c0.x + 12, c0.y + 10, &font_ui_bold, T("Memory"), UI_TEXT);
    uint64_t used_mb = (si.total_ram - si.free_ram) >> 20;
    uint64_t total_mb = si.total_ram >> 20;
    char mb[48];
    snprintf(mb, sizeof(mb), "%lu / %lu MiB", (unsigned long)used_mb, (unsigned long)total_mb);
    text_draw(s, c0.x + 12, c0.y + 32, &font_ui, mb, UI_DIM);
    unsigned pct = si.total_ram ? (unsigned)((si.total_ram - si.free_ram) * 100 / si.total_ram) : 0;
    struct rect bar = { c0.x + 12, c0.y + c0.h - 20, c0.w - 24, 10 };
    draw_bar(s, bar, pct);

    ui_panel(s, c1);
    text_draw(s, c1.x + 12, c1.y + 10, &font_ui_bold, T("Processes"), UI_TEXT);
    char pn[16];
    snprintf(pn, sizeof(pn), "%d", nprocs);
    text_draw(s, c1.x + 12, c1.y + 32, &font_large, pn, UI_TEXT);

    ui_panel(s, c2);
    text_draw(s, c2.x + 12, c2.y + 10, &font_ui_bold, T("Uptime"), UI_TEXT);
    uint64_t up = si.uptime_ms / 1000;
    char ub[32];
    snprintf(ub, sizeof(ub), "%lu:%02lu:%02lu",
             (unsigned long)(up / 3600), (unsigned long)(up / 60 % 60), (unsigned long)(up % 60));
    text_draw(s, c2.x + 12, c2.y + 32, &font_large, ub, UI_TEXT);

    ui_panel(s, c3);
    text_draw(s, c3.x + 12, c3.y + 10, &font_ui_bold, cpu_temp_str[0] ? T("GPU / Temp") : T("GPU / DRM"), UI_TEXT);
    text_draw_fit(s, c3.x + 12, c3.y + 32, c3.w - 24, &font_ui_bold, gpu_drv, UI_ACCENT);
    text_draw_fit(s, c3.x + 12, c3.y + 52, c3.w - 24, &font_ui, cpu_temp_str[0] ? cpu_temp_str : gpu_stats, UI_DIM);
}

/* Memory history graph with grid lines. */
static void draw_graph(struct surface *s, struct rect r)
{
    ui_panel(s, r);
    text_draw(s, r.x + 12, r.y + 8, &font_ui_bold, T("Memory history"), UI_TEXT);
    struct rect g = { r.x + 12, r.y + 30, r.w - 24, r.h - 42 };
    if (g.h < 10 || g.w < 10)
        return;
    for (int i = 1; i < 4; i++) {
        int gy = g.y + g.h - g.h * i / 4;
        gfx_fill(s, g.x, gy, g.w, 1, UI_BORDER);
    }
    if (hist_n < 2)
        return;
    int prevx = 0, prevy = 0;
    bool have_prev = false;
    for (int i = 0; i < hist_n; i++) {
        int idx = (hist_head - hist_n + i + HIST * 2) % HIST;
        int x = g.x + (hist_n > 1 ? g.w * i / (hist_n - 1) : 0);
        int y = g.y + g.h - g.h * hist[idx] / 100;
        if (have_prev)
            gfx_line_aa(s, prevx, prevy, x, y, UI_ACCENT, 255);
        prevx = x; prevy = y; have_prev = true;
    }
}

/* Process table; returns the rect of the row area for hit testing. */
static struct rect draw_table(struct ui *ui, struct rect r)
{
    struct surface *s = &ui->win->s;
    ui_panel(s, r);
    struct rect hdr = { r.x, r.y, r.w, TABLE_HDR };
    int pidw = 60, statew = 90, memw = 90;
    int namex = hdr.x + pidw;
    int statex = hdr.x + r.w - statew - memw;
    int memx = hdr.x + r.w - memw;
    text_draw(s, hdr.x + 12, hdr.y + 4, &font_ui_bold, T("PID"), UI_DIM);
    text_draw(s, namex, hdr.y + 4, &font_ui_bold, T("Name"), UI_DIM);
    text_draw(s, statex, hdr.y + 4, &font_ui_bold, T("State"), UI_DIM);
    text_draw(s, memx, hdr.y + 4, &font_ui_bold, T("Memory"), UI_DIM);
    gfx_fill(s, r.x, r.y + TABLE_HDR, r.w, 1, UI_BORDER);

    struct rect area = { r.x, r.y + TABLE_HDR + 1, r.w, r.h - TABLE_HDR - 1 };
    int visible = area.h / ROWH;
    if (visible < 1)
        visible = 1;
    if (scroll > nprocs - visible)
        scroll = nprocs - visible;
    if (scroll < 0)
        scroll = 0;

    struct surface clip = *s;
    clip.clip = rect_intersect(s->clip, area);
    for (int i = 0; i < visible && scroll + i < nprocs; i++) {
        struct procinfo *p = &procs[scroll + i];
        struct rect rr = { area.x + 2, area.y + i * ROWH, area.w - 4, ROWH - 2 };
        bool selected = p->pid == sel_pid;
        if (ui_row(ui, 1000 + p->pid, rr, selected))
            sel_pid = p->pid;
        char pidb[16];
        snprintf(pidb, sizeof(pidb), "%d", p->pid);
        int ty = rr.y + (ROWH - 2 - font_ui.line_h) / 2;
        text_draw(&clip, hdr.x + 12, ty, &font_ui, pidb, UI_TEXT);
        char nice[64];
        friendly_name(p->name, nice, sizeof nice);
        text_draw_fit(&clip, namex, ty, statex - namex - 8, &font_ui, nice, UI_TEXT);
        uint32_t sc = p->state == PROC_RUNNING ? UI_GOOD : p->state == PROC_ZOMBIE ? UI_DANGER : UI_DIM;
        text_draw(&clip, statex, ty, &font_ui, state_name(p->state), sc);
        char memb[24];
        snprintf(memb, sizeof(memb), "%lu K", (unsigned long)(p->mem >> 10));
        text_draw(&clip, memx, ty, &font_ui, memb, UI_DIM);
    }
    return area;
}

static void draw(struct ui *ui)
{
    struct surface *s = &ui->win->s;
    gfx_fill(s, 0, 0, s->w, s->h, UI_BG);
    if (s->w < 200 || s->h < 150)
        return;

    int m = 12;
    struct rect cards = { m, m, s->w - 2 * m, 76 };
    draw_cards(s, cards);

    int graph_h = 110;
    struct rect graph = { m, cards.y + cards.h + m, s->w - 2 * m, graph_h };
    draw_graph(s, graph);

    int btn_h = 34;
    struct rect table = { m, graph.y + graph.h + m, s->w - 2 * m,
                           s->h - (graph.y + graph.h + m) - m - btn_h - m };
    if (table.h < TABLE_HDR + ROWH)
        table.h = TABLE_HDR + ROWH;
    draw_table(ui, table);

    /* scroll / arrow-key handling for the table */
    if (ui_hover(ui, table) && ui->wheel)
        scroll -= ui->wheel;
    if (ui->key == WK_DOWN || ui->key == WK_UP) {
        int idx = -1;
        for (int i = 0; i < nprocs; i++)
            if (procs[i].pid == sel_pid) { idx = i; break; }
        if (ui->key == WK_DOWN && idx + 1 < nprocs)
            sel_pid = procs[idx < 0 ? 0 : idx + 1].pid;
        else if (ui->key == WK_UP && idx > 0)
            sel_pid = procs[idx - 1].pid;
        else if (idx < 0 && nprocs)
            sel_pid = procs[0].pid;
    }

    bool disabled = sel_pid < 0 || sel_pid == 1 || sel_pid == my_pid;
    struct rect btn = { s->w - m - 120, s->h - m - btn_h, 120, btn_h };
    if (disabled) {
        gfx_rrect(s, btn.x, btn.y, btn.w, btn.h, 6, UI_PANEL, 140);
        gfx_rrect_outline(s, btn.x, btn.y, btn.w, btn.h, 6, UI_BORDER, 140);
        text_draw_center(s, btn, &font_ui, T("End task"), UI_DIM);
    } else if (ui_button(ui, 1, btn, T("End task"), false)) {
        kill(sel_pid, SIGTERM);
        sample();
    }
}

int main(void)
{
    struct window w;
    struct ui ui = {0};
    if (win_open(&w, T("System Monitor"), 620, 460, ICON_MONITOR, WIN_RESIZABLE) < 0)
        return 1;
    my_pid = getpid();
    ui.win = &w;
    sample();
    draw(&ui); ui_end(&ui); win_present(&w);

    for (;;) {
        struct win_event ev;
        int r = win_wait(&w, &ev, 250);
        if (r < 0 || (r > 0 && ev.type == WEV_CLOSE))
            break;
        if (r > 0)
            ui_feed(&ui, &ev);
        else
            maybe_sample();
        draw(&ui); ui_end(&ui); win_present(&w);
    }
    win_close(&w);
    return 0;
}
