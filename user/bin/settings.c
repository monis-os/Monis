/* Settings (docs/design/rail.md #8): the left navigation with glyphs, the content as
 * cards -- title and description on the left, the control on the right. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <gui.h>
#include <monis/utf8.h>
#include <monis/keymap.h>
#include <monis.h>
#include <monis/wallpaper.h>
#include <monis/tz.h>
#include <monis/i18n.h>
#include <errno.h>

#define SETTINGS_PATH "/home/.settings"
#define WIFI_SAVED_PATH "/home/.wifi"

enum { PG_SYSTEM, PG_DISPLAY, PG_SOUND, PG_NETWORK, PG_PERSONAL, PG_APPS, PG_TIME, PG_ACCESS, PG_ABOUT, PG_COUNT };

static const char *const page_names[PG_COUNT] = {
    N_("System"), N_("Display"), N_("Sound"), N_("Network & Wi-Fi"), N_("Personalisation"), N_("Apps"), N_("Time & language"), N_("Accessibility"), N_("About")
};
static const char *const page_keys[PG_COUNT] = {
    "system", "display", "sound", "network", "personalisation", "apps", "time", "accessibility", "about"
};
static const int page_icons[PG_COUNT] = {
    ICON_CHIP, ICON_DISPLAY, ICON_VOLUME, ICON_NETWORK, ICON_PALETTE, ICON_APPS, ICON_CLOCK, ICON_ACCESS, ICON_INFO
};

static int cur_page = PG_SYSTEM;
static int cur_wallpaper = 0;
static int cur_keymap = KEYMAP_TR;          /* default: Turkish Q */
static int cur_lang = LANG_TR;          /* lang= (WP-291): Turkish unless the file says "en" */
static int cur_date_format = DATE_FMT_MDY;  /* date_format= (WP-315) */
static int show_icons = 0;
static int show_clock = 1;
static int saved_brightness = 1000;
static int saved_mouse_sens = 65;
static int cur_night_light = 0;
static int saved_res_w = 0, saved_res_h = 0;            /* WP-305: optional saved screen resolution */
static char saved_tz[TZ_NAME_MAX] = "Europe/Istanbul";   /* tz= from the file (boot apply) */
static int snd_scheme, snd_sysvol = 100;                /* WP-293: sound scheme (SNDSCHEME_*) and system sound volume */
static int snd_volume = 70, snd_muted, snd_sys = 1;   /* Sound page (WP-228); live values come from the kernel */
static bool snd_have_cfg;            /* the settings file had volume/muted/sounds keys */
static int tz_auto = 1;              /* "Set time zone automatically" */
static int scroll;
static int content_h = 600;
static bool show_hw;                 /* About: the PCI device list is expanded */

/* Wi-Fi page state */
static struct wifi_bss wifi_bsses[32];
static int wifi_nbss;
static char wifi_sel_ssid[33];
static char wifi_password[64];

/* wallpaper thumbnails, rendered once with the same code the desktop uses */
#define TH_W 150
#define TH_H 94
static uint32_t *thumb_px[WALLPAPER_COUNT];
static struct surface thumb_surf[WALLPAPER_COUNT];

/* Old WP-223 values were file names of 9 zones ("Europe/Berlin"), those are IANA names already;
 * the short display ids ("Berlin", "Istanbul") map to their IANA names. Unknown names are ignored. */
static void tz_from_saved(const char *v)
{
    static const struct { const char *old, *iana; } map[] = {
        { "Istanbul", "Europe/Istanbul" }, { "London", "Europe/London" }, { "Berlin", "Europe/Berlin" },
        { "Moscow", "Europe/Moscow" }, { "Dubai", "Asia/Dubai" }, { "Tokyo", "Asia/Tokyo" },
        { "New York", "America/New_York" }, { "Los Angeles", "America/Los_Angeles" },
    };
    for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++)
        if (!strncmp(v, map[i].old, strlen(map[i].old)) && (v[strlen(map[i].old)] == 0 || v[strlen(map[i].old)] == ' ')) {
            v = map[i].iana;
            break;
        }
    if (tz_name_ok(v))
        snprintf(saved_tz, sizeof saved_tz, "%s", v);
}

static void load_settings(void)
{
    FILE *f = fopen(SETTINGS_PATH, "r");
    if (!f)
        return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "wallpaper=", 10) == 0) {
            cur_wallpaper = atoi(line + 10);
            if (cur_wallpaper < 0 || cur_wallpaper >= WALLPAPER_COUNT)
                cur_wallpaper = 0;
        } else if (strncmp(line, "keymap=", 7) == 0) {
            char kn[12];
            snprintf(kn, sizeof kn, "%s", line + 7);
            kn[strcspn(kn, "\r\n")] = 0;
            int kl = kbd_layout_parse(kn);
            if (kl >= 0)
                cur_keymap = kl;
        } else if (strncmp(line, "lang=", 5) == 0) {
            cur_lang = i18n_from_code(line + 5);
        } else if (strncmp(line, "show_icons=", 11) == 0) {
            show_icons = atoi(line + 11) != 0;
        } else if (strncmp(line, "clock=", 6) == 0) {
            show_clock = atoi(line + 6) != 0;
        } else if (strncmp(line, "date_format=", 12) == 0) {
            cur_date_format = atoi(line + 12);
            if (cur_date_format < 0 || cur_date_format > 2)
                cur_date_format = DATE_FMT_MDY;
        } else if (strncmp(line, "res_w=", 6) == 0) {
            saved_res_w = atoi(line + 6);
        } else if (strncmp(line, "res_h=", 6) == 0) {
            saved_res_h = atoi(line + 6);
        } else if (strncmp(line, "brightness=", 11) == 0) {
            int bv = atoi(line + 11);
            if (bv >= 200 && bv <= 1000) saved_brightness = bv;
        } else if (strncmp(line, "mouse_sens=", 11) == 0) {
            int mv = atoi(line + 11);
            if (mv >= 20 && mv <= 200) saved_mouse_sens = mv;
        } else if (strncmp(line, "night_light=", 12) == 0) {
            cur_night_light = atoi(line + 12) != 0;
        } else if (strncmp(line, "volume=", 7) == 0) {
            snd_volume = atoi(line + 7);
            snd_have_cfg = true;
        } else if (strncmp(line, "muted=", 6) == 0) {
            snd_muted = atoi(line + 6) != 0;
        } else if (strncmp(line, "sounds=", 7) == 0) {
            snd_sys = atoi(line + 7) != 0;
        } else if (strncmp(line, "sndscheme=", 10) == 0) {
            snd_scheme = atoi(line + 10);
        } else if (strncmp(line, "sndvol=", 7) == 0) {
            snd_sysvol = atoi(line + 7);
        } else if (strncmp(line, "tzauto=", 7) == 0) {
            tz_auto = atoi(line + 7) != 0;
        } else if (strncmp(line, "tz=", 3) == 0) {
            size_t l = strlen(line + 3);
            while (l && (line[3 + l - 1] == 0x0a || line[3 + l - 1] == 0x0d))
                line[3 + --l] = 0;
            tz_from_saved(line + 3);
        }
    }
    fclose(f);
}

static void save_settings(void)
{
    FILE *f = fopen(SETTINGS_PATH, "w");
    if (!f)
        return;
    fprintf(f, "wallpaper=%d\n", cur_wallpaper);
    fprintf(f, "keymap=%s\n", kbd_layout_name(cur_keymap));
    fprintf(f, "lang=%s\n", i18n_code(cur_lang));
    fprintf(f, "show_icons=%d\n", show_icons);
    fprintf(f, "clock=%d\n", show_clock);
    fprintf(f, "date_format=%d\n", cur_date_format);
    if (saved_res_w > 0 && saved_res_h > 0)
        fprintf(f, "res_w=%d\nres_h=%d\n", saved_res_w, saved_res_h);
    fprintf(f, "brightness=%d\nmouse_sens=%d\nnight_light=%d\n", saved_brightness, saved_mouse_sens, cur_night_light);
    char tzn[TZ_NAME_MAX];
    tz_get_name(tzn, sizeof tzn);
    fprintf(f, "tz=%s\n", tzn);
    fprintf(f, "tzauto=%d\n", tz_auto);
    struct audio_info ai;
    if (audio(AUDIO_INFO, (long)&ai, 0) == 0 && ai.state != AUDIO_S_NONE) {
        snd_volume = (int)ai.volume;
        snd_muted = (int)ai.muted;
        snd_sys = (int)ai.syssnd;
        snd_scheme = (int)ai.scheme;
        snd_sysvol = (int)ai.sysvol;
    }
    fprintf(f, "volume=%d\nmuted=%d\nsounds=%d\nsndscheme=%d\nsndvol=%d\n", snd_volume, snd_muted, snd_sys, snd_scheme, snd_sysvol);
    fclose(f);
}

static void wifi_load_saved(char *ssid, size_t ssid_cap, char *pass, size_t pass_cap)
{
    ssid[0] = pass[0] = 0;
    FILE *f = fopen(WIFI_SAVED_PATH, "r");
    if (!f)
        return;
    if (fgets(ssid, (int)ssid_cap, f)) {
        size_t l = strlen(ssid);
        if (l && ssid[l - 1] == '\n')
            ssid[l - 1] = 0;
    }
    if (fgets(pass, (int)pass_cap, f)) {
        size_t l = strlen(pass);
        if (l && pass[l - 1] == '\n')
            pass[l - 1] = 0;
    }
    fclose(f);
}

static void wifi_save_saved(const char *ssid, const char *pass)
{
    FILE *f = fopen(WIFI_SAVED_PATH, "w");
    if (!f)
        return;
    fprintf(f, "%s\n%s\n", ssid, pass);
    fclose(f);
}

/* --apply mode: apply saved settings and exit without opening a window. */
static int apply_only(void)
{
    load_settings();
    sys_win_ctl(0, WINCTL_DATE_FORMAT, (unsigned long)cur_date_format);
    tz_apply(saved_tz, TZ_BY_BOOT);
    sys_win_ctl(0, WINCTL_WALLPAPER, (unsigned long)cur_wallpaper);
    sys_win_ctl(0, WINCTL_LANG, (unsigned long)cur_lang);
    FILE *f = fopen(SETTINGS_PATH, "r");
    if (f) {
        fclose(f);
        ioctl(0, TIOCSKEYMAP, (unsigned long)cur_keymap | KEYMAP_SAVED);
    }
    sys_win_ctl(0, WINCTL_SHOW_ICONS, (unsigned long)show_icons);
    sys_win_ctl(0, WINCTL_SHOW_CLOCK, (unsigned long)show_clock);
    sys_win_ctl(0, WINCTL_DATE_FORMAT, (unsigned long)cur_date_format);
    if (saved_res_w >= 800 && saved_res_h >= 600)
        sys_win_ctl(0, WINCTL_SET_RESOLUTION, ((unsigned long)saved_res_w << 16) | (unsigned long)saved_res_h);
    sys_win_ctl(0, WINCTL_BRIGHTNESS, (unsigned long)saved_brightness);
    sys_win_ctl(0, WINCTL_MOUSE_SENS, (unsigned long)saved_mouse_sens);
    sys_win_ctl(0, WINCTL_NIGHT_LIGHT, (unsigned long)cur_night_light);
    if (snd_have_cfg) {
        audio(AUDIO_VOLUME, snd_volume < 0 ? 0 : snd_volume > 100 ? 100 : snd_volume, 0);
        audio(AUDIO_MUTE, snd_muted, 0);
        audio(AUDIO_SYSSND, snd_sys, 0);
        audio(AUDIO_SNDSCHEME, snd_scheme < 0 || snd_scheme > 2 ? 0 : snd_scheme, 0);
        audio(AUDIO_SNDVOL, snd_sysvol < 0 ? 0 : snd_sysvol > 100 ? 100 : snd_sysvol, 0);
    }
    audio(AUDIO_CFGDONE, 0, 0);                    /* the startup sound waits for this */

    struct wifi_status wst;
    if (wifi(WIFI_STATUS, &wst, 1) == 0 && wst.state != WIFI_S_NONE) {
        char ssid[33], pass[64];
        wifi_load_saved(ssid, sizeof ssid, pass, sizeof pass);
        if (ssid[0]) {
            struct wifi_connect c;
            memset(&c, 0, sizeof c);
            snprintf(c.ssid, sizeof c.ssid, "%s", ssid);
            snprintf(c.passphrase, sizeof c.passphrase, "%s", pass);
            wifi(WIFI_CONNECT, &c, 0);
        }
    }
    return 0;
}

/* ---- card toolkit -------------------------------------------------------- */

struct cc {                      /* card cursor */
    struct ui *ui;
    struct surface *s;
    struct rect area;            /* visible content area */
    int x, w;                    /* card column */
    int y;                       /* running y (already scrolled) */
};

static struct rect card_box(struct cc *c, int h)
{
    struct rect r = { c->x, c->y, c->w, h };
    gfx_rrect(c->s, r.x, r.y, r.w, r.h, THEME_RADIUS_WINDOW, THEME_SURFACE_RAISED, 255);
    gfx_rrect_outline(c->s, r.x, r.y, r.w, r.h, THEME_RADIUS_WINDOW, THEME_LINE, 255);
    c->y += h + 10;
    return r;
}

/* title + description on the left; returns the card rect. */
static struct rect card(struct cc *c, int h, const char *title, const char *desc, int right_reserve)
{
    struct rect r = card_box(c, h);
    int tw = r.w - 40 - right_reserve;
    if (desc && desc[0]) {
        text_draw_fit(c->s, r.x + 20, r.y + (h > 64 ? 14 : (r.h - 38) / 2), tw, &font_ui_bold, title, THEME_TEXT_HI);
        text_draw_fit(c->s, r.x + 20, r.y + (h > 64 ? 14 : (r.h - 38) / 2) + 20, tw, &font_ui, desc, THEME_TEXT_DIM);
    } else {
        text_draw_fit(c->s, r.x + 20, r.y + (r.h - font_ui_bold.line_h) / 2, tw, &font_ui_bold, title, THEME_TEXT_HI);
    }
    return r;
}

static struct rect ctrl(struct rect card, int w, int h)
{
    return (struct rect){ card.x + card.w - 20 - w, card.y + (card.h - h) / 2, w, h };
}

static void value_text(struct cc *c, struct rect card, const char *v, uint32_t col)
{
    int w = text_width(&font_ui, v);
    text_draw_fit(c->s, card.x + card.w - 20 - w, card.y + (card.h - font_ui.line_h) / 2, card.w / 2, &font_ui, v, col);
}

static bool card_toggle(struct cc *c, int id, const char *title, const char *desc, int *value)
{
    struct rect r = card(c, 68, title, desc, 70);
    bool v = *value != 0;
    struct rect t = ctrl(r, 44, 24);
    bool fire = ui_toggle(c->ui, id, t, &v);
    *value = v;
    return fire;
}

static void bar(struct cc *c, struct rect r, int num, int den)
{
    gfx_rrect(c->s, r.x, r.y, r.w, r.h, r.h / 2, THEME_BG_BASE, 255);
    if (den > 0 && num > 0) {
        int w = (int)((int64_t)r.w * num / den);
        if (w < r.h) w = r.h;
        if (w > r.w) w = r.w;
        gfx_rrect(c->s, r.x, r.y, w, r.h, r.h / 2, THEME_ACCENT, 255);
    }
}

static void spawn(const char *prog)
{
    if (!strcmp(prog, "/linux/usr/bin/firefox") && access("/linux/opt/firefox/firefox-bin", 0) < 0) {
        win_notify(NULL, T("Firefox"), T("Firefox files not found on this boot medium"));
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[2] = { (char *)prog, NULL };
        execv(prog, argv);
        _exit(1);
    }
}

/* ---- pages --------------------------------------------------------------- */

static void page_system(struct cc *c)
{
    struct storage_info si;
    int rc = storage_info(&si);
    if (rc < 0 || si.capacity_bytes == 0) {
        struct rect r = card(c, 68, T("Storage"), T("No USB storage found. Changes are kept in memory only."), 0);
        (void)r;
    } else {
        struct rect r = card_box(c, 136);
        text_draw(c->s, r.x + 20, r.y + 14, &font_ui_bold, T("Storage"), THEME_TEXT_HI);
        char line[128];
        snprintf(line, sizeof line, "%s   |   %s", si.device[0] ? si.device : T("USB drive"),
                 si.state ? T("Monis partition ready") : T("No Monis partition"));
        text_draw_fit(c->s, r.x + 20, r.y + 34, r.w - 200, &font_ui, line, THEME_TEXT_DIM);
        struct rect b = { r.x + 20, r.y + 62, r.w - 40, 10 };
        bar(c, b, (int)(si.used_bytes / 1024), (int)(si.partition_bytes / 1024));
        snprintf(line, sizeof line, T("%llu MB used of %llu MB   |   %u files saved"),
                 (unsigned long long)(si.used_bytes / (1024 * 1024)),
                 (unsigned long long)(si.partition_bytes / (1024 * 1024)), si.files);
        text_draw(c->s, r.x + 20, r.y + 82, &font_ui, line, THEME_TEXT);
        /* WP-292: saving is automatic; only a real failure uses the warning colour */
        const char *sv = si.save_state == 2 ? T("Could not save to the USB drive, retrying")
                       : si.dirty           ? T("Saving...") : T("All changes are saved");
        text_draw(c->s, r.x + 20, r.y + 108, &font_ui, sv,
                  si.save_state == 2 ? THEME_DANGER : si.dirty ? THEME_TEXT_DIM : THEME_OK);
    }
    /* Show detected PCIe NVMe SSDs from /proc/nvme */
    {
        FILE *nf = fopen("/proc/nvme", "r");
        if (nf) {
            char nline[128], nmodel[64] = "", ncap[64] = "";
            while (fgets(nline, sizeof nline, nf)) {
                char *nl = strchr(nline, '\n');
                if (nl) *nl = 0;
                if (strstr(nline, "Model    : "))
                    snprintf(nmodel, sizeof nmodel, "%s", strstr(nline, "Model    : ") + 11);
                else if (strstr(nline, "Capacity : "))
                    snprintf(ncap, sizeof ncap, "%s", strstr(nline, "Capacity : ") + 11);
            }
            fclose(nf);
            if (nmodel[0]) {
                struct rect nr = card(c, 64, T("NVMe SSD"), nmodel, 220);
                if (ncap[0]) {
                    char *sp = strchr(ncap, '(');
                    if (sp) *sp = 0;
                    value_text(c, nr, ncap, THEME_OK);
                }
            }
        }
    }
    /* Show detected NVIDIA GPU & GSP-RM acceleration status from /proc/nv */
    {
        FILE *gf = fopen("/proc/nv", "r");
        if (gf) {
            char gline[160], gname[64] = "", gstat[64] = "", gval[48] = "";
            bool online = false;
            int gtemp = 0, gvram = 0;
            while (fgets(gline, sizeof gline, gf)) {
                char *nl = strchr(gline, '\n');
                if (nl) *nl = 0;
                if (strncmp(gline, "GPU      : ", 11) == 0)
                    snprintf(gname, sizeof gname, "%s", gline + 11);
                else if (strncmp(gline, "VRAM     : ", 11) == 0)
                    gvram = atoi(gline + 11);
                else if (strncmp(gline, "Thermal  : ", 11) == 0)
                    gtemp = atoi(gline + 11);
                else if (strncmp(gline, "Status   : ", 11) == 0) {
                    snprintf(gstat, sizeof gstat, "%s", gline + 11);
                    if (strstr(gstat, "ONLINE"))
                        online = true;
                }
            }
            fclose(gf);
            if (gname[0]) {
                struct rect gr = card(c, 64, "NVIDIA GPU", gname, 220);
                if (online && gvram > 0 && gtemp > 0)
                    snprintf(gval, sizeof gval, "GSP-RM | %d MiB | %d C", gvram, gtemp);
                else if (online && gtemp > 0)
                    snprintf(gval, sizeof gval, "GSP-RM Online | %d C", gtemp);
                else if (online)
                    snprintf(gval, sizeof gval, "GSP-RM Online");
                else if (gtemp > 0)
                    snprintf(gval, sizeof gval, "Detected | %d C", gtemp);
                else
                    snprintf(gval, sizeof gval, "Detected");
                value_text(c, gr, gval, online ? THEME_OK : THEME_ACCENT);
            }
        }
    }
    struct sysinfo info;
    if (sysinfo(&info) >= 0) {
        struct rect r = card_box(c, 92);
        text_draw(c->s, r.x + 20, r.y + 14, &font_ui_bold, T("Memory"), THEME_TEXT_HI);
        uint64_t total = info.total_ram / (1024 * 1024), freem = info.free_ram / (1024 * 1024);
        char line[96];
        snprintf(line, sizeof line, T("%llu MB in use of %llu MB"), (unsigned long long)(total - freem), (unsigned long long)total);
        int lw = text_width(&font_ui, line);
        text_draw(c->s, r.x + r.w - 20 - lw, r.y + 14, &font_ui, line, THEME_TEXT_DIM);
        bar(c, (struct rect){ r.x + 20, r.y + 46, r.w - 40, 10 }, (int)(total - freem), (int)total);
        struct rect r2 = card(c, 56, T("Processor"), NULL, 0);
        snprintf(line, sizeof line, info.ncpus > 1 ? T("%s  (%u CPUs)") : T("%s  (%u CPU)"),
                 info.cpu_brand[0] ? info.cpu_brand : info.cpu_vendor, info.ncpus ? info.ncpus : 1u);
        value_text(c, r2, line, THEME_TEXT);
        struct rect r3 = card(c, 56, T("Uptime"), NULL, 0);
        uint64_t sec = info.uptime_ms / 1000;
        snprintf(line, sizeof line, T("%llu min %llu s"), (unsigned long long)(sec / 60), (unsigned long long)(sec % 60));
        value_text(c, r3, line, THEME_TEXT);
    }
}

static void page_display(struct cc *c)
{
    struct sysinfo info;
    memset(&info, 0, sizeof info);
    sysinfo(&info);
    char v[48];
    struct rect r = card_box(c, 112);
    text_draw(c->s, r.x + 20, r.y + 14, &font_ui_bold, T("Screen resolution"), THEME_TEXT_HI);
    text_draw_fit(c->s, r.x + 20, r.y + 34, r.w - 180, &font_ui, T("Set by the display the system started with"), THEME_TEXT_DIM);
    snprintf(v, sizeof v, "%u x %u", info.screen_w, info.screen_h);
    int vw = text_width(&font_ui, v);
    text_draw(c->s, r.x + r.w - 20 - vw, r.y + 14, &font_ui, v, THEME_TEXT);
    static const struct { int w, h; const char *label; } modes[5] = {
        { 1024, 768,  "1024x768"  },
        { 1280, 720,  "1280x720"  },
        { 1366, 768,  "1366x768"  },
        { 1600, 900,  "1600x900"  },
        { 1920, 1080, "1920x1080" },
    };
    for (int i = 0; i < 5; i++) {
        struct rect b = { r.x + 20 + i * 102, r.y + 64, 96, 32 };
        bool active_mode = ((int)info.screen_w == modes[i].w && (int)info.screen_h == modes[i].h);
        if (ui_button(c->ui, 1600 + i, b, modes[i].label, active_mode) && !active_mode) {
            if (sys_win_ctl(0, WINCTL_SET_RESOLUTION, ((unsigned long)modes[i].w << 16) | (unsigned long)modes[i].h) == 0) {
                saved_res_w = modes[i].w;
                saved_res_h = modes[i].h;
                save_settings();
            }
        }
    }
    char gpu_desc[96] = "VESA / UEFI GOP Framebuffer";
    FILE *gf = fopen("/proc/gpu", "r");
    if (gf) {
        char gline[128];
        while (fgets(gline, sizeof gline, gf)) {
            if (strncmp(gline, "gpu0:", 5) == 0) {
                char *p = gline + 5;
                while (*p == ' ') p++;
                p[strcspn(p, "\r\n")] = 0;
                snprintf(gpu_desc, sizeof gpu_desc, "%s", p);
                break;
            }
        }
        fclose(gf);
    }
    r = card(c, 68, T("Graphics adapter"), gpu_desc, 0);

    static int drm_test_state = 0; /* 0=idle, 1=pass, -1=fail */
    char dri_drv[64] = "Unavailable", dri_mode[32] = "-", dri_feat[64] = "";
    FILE *df = fopen("/proc/dri", "r");
    if (df) {
        char dline[160];
        while (fgets(dline, sizeof dline, df)) {
            dline[strcspn(dline, "\r\n")] = 0;
            if (strncmp(dline, "Driver   :", 10) == 0) {
                char *p = dline + 10; while (*p == ' ') p++;
                snprintf(dri_drv, sizeof dri_drv, "%s", p);
            } else if (strncmp(dline, "Mode     :", 10) == 0) {
                char *p = dline + 10; while (*p == ' ') p++;
                snprintf(dri_mode, sizeof dri_mode, "%s", p);
            } else if (strncmp(dline, "Features :", 10) == 0) {
                char *p = dline + 10; while (*p == ' ') p++;
                snprintf(dri_feat, sizeof dri_feat, "%s", p);
            }
        }
        fclose(df);
    }
    char dri_sub[160];
    if (drm_test_state == 1)
        snprintf(dri_sub, sizeof dri_sub, "%s (%s) — DRM/GEM/PageFlip PASS", dri_drv, dri_mode);
    else if (drm_test_state == -1)
        snprintf(dri_sub, sizeof dri_sub, "%s (%s) — DRM Test FAILED", dri_drv, dri_mode);
    else
        snprintf(dri_sub, sizeof dri_sub, "%s | %s", dri_drv, dri_feat[0] ? dri_feat : dri_mode);
    r = card(c, 68, T("GPU Acceleration (DRM/KMS)"), dri_sub, 124);
    if (ui_button(c->ui, 1610, ctrl(r, 108, 30), T("Test GPU"), drm_test_state == 1)) {
        pid_t pid = fork();
        if (pid == 0) {
            char *argv[] = { "/linux/bin/drmtest", NULL };
            execv("/linux/bin/drmtest", argv);
            _exit(127);
        } else if (pid > 0) {
            int st = 0;
            waitpid(pid, &st, 0);
            drm_test_state = (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 1 : -1;
        }
    }
    r = card(c, 68, T("Colour depth"), T("How many colours each pixel can show"), 200);
    value_text(c, r, T("32-bit"), THEME_TEXT);
    long br_cur = sys_win_ctl(0, WINCTL_BRIGHTNESS, 0);
    if (br_cur < 200 || br_cur > 1000) br_cur = 1000;
    r = card(c, 68, T("Brightness"), T("Adjust screen brightness"), 260);
    float bf = (float)(br_cur - 200) / 800.0f;
    struct rect bsl = ctrl(r, 180, 20);
    if (ui_slider(c->ui, 1620, bsl, &bf, true)) {
        int nb = 200 + (int)(bf * 800.0f + 0.5f);
        saved_brightness = nb;
        sys_win_ctl(0, WINCTL_BRIGHTNESS, (unsigned long)nb);
        save_settings();
    }
    long ms_cur = sys_win_ctl(0, WINCTL_MOUSE_SENS, 0);
    if (ms_cur < 20 || ms_cur > 200) ms_cur = 65;
    char ms_sub[64];
    snprintf(ms_sub, sizeof ms_sub, "Pointer & mouse-look speed (%ld%%)", ms_cur);
    r = card(c, 68, T("Cursor sensitivity"), ms_sub, 260);
    float msf = (float)(ms_cur - 20) / 180.0f;
    struct rect msl = ctrl(r, 180, 20);
    if (ui_slider(c->ui, 1621, msl, &msf, true)) {
        int ns = 20 + (int)(msf * 180.0f + 0.5f);
        saved_mouse_sens = ns;
        sys_win_ctl(0, WINCTL_MOUSE_SENS, (unsigned long)ns);
        save_settings();
    }
    r = card(c, 68, T("Scale"), T("Size of text and apps"), 200);
    value_text(c, r, "100%", THEME_TEXT);
    long nl_cur = sys_win_ctl(0, WINCTL_NIGHT_LIGHT, 2);
    if (nl_cur == 0 || nl_cur == 1) cur_night_light = (int)nl_cur;
    if (card_toggle(c, 1622, T("Night light"), T("Warmer amber colours for comfortable evening viewing"), &cur_night_light)) {
        sys_win_ctl(0, WINCTL_NIGHT_LIGHT, (unsigned long)cur_night_light);
        save_settings();
    }
}

static void page_sound(struct cc *c)
{
    struct audio_info ai;
    memset(&ai, 0, sizeof ai);
    audio(AUDIO_INFO, (long)&ai, 0);
    bool have = ai.state != AUDIO_S_NONE;
    static bool dragged;
    struct rect r = card(c, 68, T("Output device"), have ? ai.codec : T("No audio device was found"), 0);
    (void)r;
    r = card(c, 68, T("Volume"), T("Master volume for everything Monis plays"), 330);
    float v = (float)ai.volume / 100.0f;
    struct rect sl = ctrl(r, 220, 20);
    sl.x -= 50;
    bool changed = ui_slider(c->ui, 1700, sl, &v, have);
    if (changed) {
        audio(AUDIO_VOLUME, (long)(v * 100.0f + 0.5f), 0);
        if (ai.muted && v > 0)
            audio(AUDIO_MUTE, 0, 0);
        dragged = true;
    } else if (dragged && !c->ui->down) {
        dragged = false;
        audio(AUDIO_PLAY, SND_TICK, 0);
    }
    char vt[16];
    snprintf(vt, sizeof vt, "%d%%", (int)(v * 100.0f + 0.5f));
    value_text(c, r, vt, THEME_TEXT);
    int muted = (int)ai.muted;
    if (card_toggle(c, 1701, T("Mute"), T("Silence all sound output"), &muted))
        audio(AUDIO_MUTE, muted, 0);
    int sys = ai.syssnd && ai.scheme != SNDSCHEME_OFF;
    if (card_toggle(c, 1702, T("System sounds"), T("Short sounds for the lock screen, notifications, errors and more"), &sys)) {
        audio(AUDIO_SYSSND, sys, 0);
        if (sys && ai.scheme == SNDSCHEME_OFF)
            audio(AUDIO_SNDSCHEME, SNDSCHEME_STANDARD, 0);
    }
    /* WP-293: system sound volume (relative to the master volume) and the sound scheme */
    r = card(c, 68, T("System sound volume"), T("Level of the system sounds compared with the master volume"), 330);
    float sv = (float)ai.sysvol / 100.0f;
    struct rect ssl = ctrl(r, 220, 20);
    ssl.x -= 50;
    static bool sdragged;
    if (ui_slider(c->ui, 1703, ssl, &sv, have)) {
        audio(AUDIO_SNDVOL, (long)(sv * 100.0f + 0.5f), 0);
        sdragged = true;
    } else if (sdragged && !c->ui->down) {
        sdragged = false;
        audio(AUDIO_PLAY, SND_INFO, 0);
    }
    char svt[16];
    snprintf(svt, sizeof svt, "%d%%", (int)(sv * 100.0f + 0.5f));
    value_text(c, r, svt, THEME_TEXT);
    r = card(c, 68, T("Sound scheme"), T("Standard plays every system sound. Quiet keeps only the important ones, softer."), 330);
    static const char *const scheme_names[3] = { N_("Standard"), N_("Quiet"), N_("Off") };
    int cur_scheme = ai.syssnd ? (int)ai.scheme : SNDSCHEME_OFF;
    for (int i = 0; i < 3; i++) {
        struct rect b = { r.x + r.w - 20 - (3 - i) * 100 + 6, r.y + (r.h - 34) / 2, 94, 34 };
        if (ui_button(c->ui, 1710 + i, b, T(scheme_names[i]), cur_scheme == i)) {
            audio(AUDIO_SNDSCHEME, i, 0);
            if (i != SNDSCHEME_OFF)
                audio(AUDIO_SYSSND, 1, 0);
            audio(AUDIO_PLAY, SND_INFO, 0);
        }
    }
    if (have) {
        r = card_box(c, 112);
        text_draw(c->s, r.x + 20, r.y + 14, &font_ui_bold, T("Details"), THEME_TEXT_HI);
        char line[96];
        snprintf(line, sizeof line, "%s", ai.name);
        text_draw_fit(c->s, r.x + 20, r.y + 36, r.w - 40, &font_ui, line, THEME_TEXT_DIM);
        snprintf(line, sizeof line, T("%u Hz, %u channels, %u bit. %u of %u mixer streams in use"), ai.rate, ai.channels,
                 ai.bits, ai.nstreams, ai.nslots);
        text_draw_fit(c->s, r.x + 20, r.y + 58, r.w - 40, &font_ui, line, THEME_TEXT_DIM);
        text_draw_fit(c->s, r.x + 20, r.y + 80, r.w - 40, &font_ui, ai.detail, THEME_TEXT_FAINT);
    }
}

static void wifi_refresh_results(void)
{
    int n = wifi(WIFI_RESULTS, wifi_bsses, 32);
    wifi_nbss = n > 0 ? n : 0;
    for (int i = 1; i < wifi_nbss; i++) {
        struct wifi_bss key = wifi_bsses[i];
        int j = i - 1;
        while (j >= 0 && wifi_bsses[j].rssi < key.rssi) {
            wifi_bsses[j + 1] = wifi_bsses[j];
            j--;
        }
        wifi_bsses[j + 1] = key;
    }
}

static int wifi_security_of(const char *ssid)
{
    for (int i = 0; i < wifi_nbss; i++)
        if (!strcmp(wifi_bsses[i].ssid, ssid))
            return wifi_bsses[i].security;
    return -1;
}

static void draw_signal_bars(struct surface *s, int x, int y, int rssi)
{
    int bars = rssi >= 40 ? 4 : rssi >= 30 ? 3 : rssi >= 20 ? 2 : rssi >= 10 ? 1 : 0;
    for (int i = 0; i < 4; i++) {
        int h = 4 + i * 3;
        gfx_fill(s, x + i * 6, y + 14 - h, 4, h, i < bars ? THEME_ACCENT : THEME_LINE);
    }
}

static void page_network(struct cc *c)
{
    static uint64_t last_auto_scan_ms = 0;
    struct ui *ui = c->ui;
    struct wifi_status st;
    memset(&st, 0, sizeof st);
    wifi(WIFI_STATUS, &st, 1);
    if (st.state == WIFI_S_NONE) {
        card(c, 68, T("Wi-Fi"), st.message[0] ? st.message : T("No Wi-Fi card was found on this computer."), 0);
        return;
    }
    char line[128];
    if (st.state == WIFI_S_CONNECTED)
        snprintf(line, sizeof line, T("Connected"));     /* WP-274: just the state, the network name is the card title */
    else if (st.state == WIFI_S_SCANNING)
        snprintf(line, sizeof line, T("Scanning for networks..."));
    else
        snprintf(line, sizeof line, "%s", st.message[0] ? st.message : T("Not connected"));
    bool scanning = st.state == WIFI_S_SCANNING, connecting = st.state == WIFI_S_CONNECTING;
    bool connected = st.state == WIFI_S_CONNECTED;
    char wtitle[48] = "Wi-Fi";
    if (!strncmp(st.chip, "Intel", 5))
        snprintf(wtitle, sizeof wtitle, T("Wi-Fi (%s)"), st.chip);
    if (st.state == WIFI_S_CONNECTED && st.ssid[0])
        snprintf(wtitle, sizeof wtitle, "%s", st.ssid);
    struct rect r = card(c, 68, wtitle, line, connected ? 140 : 0);
    if (connected) {
        struct rect d = ctrl(r, 120, 34);
        d.y = r.y + (r.h - 34) / 2;
        if (ui_button(ui, 501, d, T("Disconnect"), false)) {
            wifi(WIFI_DISCONNECT, NULL, 0);
            wifi_sel_ssid[0] = 0;
        }
    }
    if (!scanning)
        wifi_refresh_results();
    /* Automatic background scanning — no manual Scan button */
    if (st.state == WIFI_S_IDLE) {
        struct sysinfo si;
        memset(&si, 0, sizeof si);
        sysinfo(&si);
        uint64_t now = si.uptime_ms;
        if (last_auto_scan_ms == 0 || (wifi_nbss == 0 && now - last_auto_scan_ms >= 4000) ||
            now - last_auto_scan_ms >= 15000) {
            last_auto_scan_ms = now ? now : 1;
            wifi(WIFI_SCAN, NULL, 0);
        }
    }

    int rows = wifi_nbss ? wifi_nbss : 1;
    if (rows > 8)
        rows = 8;
    struct rect list = card_box(c, 16 + rows * 38 + 8);
    if (!wifi_nbss) {
        text_draw(c->s, list.x + 20, list.y + 24, &font_ui, T("Searching for Wi-Fi networks..."), THEME_TEXT_DIM);
    }
    for (int i = 0; i < wifi_nbss && i < rows; i++) {
        struct wifi_bss *bs = &wifi_bsses[i];
        struct rect rr = { list.x + 8, list.y + 12 + i * 38, list.w - 16, 36 };
        bool sel = !strcmp(wifi_sel_ssid, bs->ssid);
        bool is_cur = connected && !strcmp(st.ssid, bs->ssid);
        if (ui_row(ui, 600 + i, rr, sel)) {
            if (strcmp(wifi_sel_ssid, bs->ssid) != 0) {
                snprintf(wifi_sel_ssid, sizeof wifi_sel_ssid, "%s", bs->ssid);
                wifi_password[0] = 0;
            } else {
                wifi_sel_ssid[0] = 0;
            }
        }
        draw_signal_bars(c->s, rr.x + 12, rr.y + 10, bs->rssi);
        if (bs->security != WIFI_OPEN)
            gfx_rrect(c->s, rr.x + 42, rr.y + 15, 10, 8, 2, THEME_TEXT_DIM, 255);
        text_draw_fit(c->s, rr.x + 62, rr.y + (rr.h - font_ui.line_h) / 2, rr.w - 170, &font_ui, bs->ssid, THEME_TEXT_HI);
        if (is_cur)
            text_draw(c->s, rr.x + rr.w - 90, rr.y + (rr.h - font_ui.line_h) / 2, &font_ui, T("Connected"), THEME_OK);
    }
    if (wifi_sel_ssid[0]) {
        int sec = wifi_security_of(wifi_sel_ssid);
        bool is_cur = connected && !strcmp(st.ssid, wifi_sel_ssid);
        if (sec >= 0 && !is_cur) {
            struct rect cr = card_box(c, sec == WIFI_OPEN ? 76 : 76);
            text_draw_fit(c->s, cr.x + 20, cr.y + (cr.h - font_ui_bold.line_h) / 2, 180, &font_ui_bold, wifi_sel_ssid, THEME_TEXT_HI);
            int bx = cr.x + cr.w - 20 - 110;
            if (sec != WIFI_OPEN) {
                struct rect pw = { bx - 12 - 220, cr.y + (cr.h - 34) / 2, 220, 34 };
                ui_textbox(ui, 700, pw, wifi_password, sizeof wifi_password, T("Password"));
            }
            if (!connecting && ui_button(ui, 701, (struct rect){ bx, cr.y + (cr.h - 34) / 2, 110, 34 }, T("Connect"), true)) {
                struct wifi_connect cn;
                memset(&cn, 0, sizeof cn);
                snprintf(cn.ssid, sizeof cn.ssid, "%s", wifi_sel_ssid);
                if (sec != WIFI_OPEN)
                    snprintf(cn.passphrase, sizeof cn.passphrase, "%s", wifi_password);
                if (wifi(WIFI_CONNECT, &cn, 0) == 0)
                    wifi_save_saved(cn.ssid, cn.passphrase);
            }
        }
    }
}

static void page_personal(struct cc *c)
{
    struct ui *ui = c->ui;
    /* wallpaper card */
    int cols = (c->w - 40 + 14) / (TH_W + 14);
    if (cols < 1)
        cols = 1;
    int rows = (WALLPAPER_COUNT + cols - 1) / cols;
    int h = 66 + rows * (TH_H + 36) + 4;
    struct rect r = card(c, h, T("Wallpaper"), T("Choose the picture behind your windows"), 0);
    r.h = h;
    for (int i = 0; i < WALLPAPER_COUNT; i++) {
        int col = i % cols, row = i / cols;
        struct rect t = { r.x + 20 + col * (TH_W + 14), r.y + 62 + row * (TH_H + 36), TH_W, TH_H };
        gfx_copy_rounded(c->s, t.x, t.y, &thumb_surf[i], 10, CORNER_ALL);
        bool hv = ui_hover(ui, t);
        if (hv)
            ui_cursor(ui, CURSOR_HAND);
        if (i == cur_wallpaper) {
            gfx_rrect_outline(c->s, t.x - 3, t.y - 3, t.w + 6, t.h + 6, 12, THEME_ACCENT, 255);
            gfx_rrect_outline(c->s, t.x - 2, t.y - 2, t.w + 4, t.h + 4, 11, THEME_ACCENT, 255);
            gfx_circle_aa(c->s, t.x + t.w - 14, t.y + 14, 9, THEME_ACCENT, 255);
            gfx_line_aa(c->s, t.x + t.w - 18, t.y + 14, t.x + t.w - 15, t.y + 17, THEME_ACCENT_INK, 255);
            gfx_line_aa(c->s, t.x + t.w - 15, t.y + 17, t.x + t.w - 10, t.y + 11, THEME_ACCENT_INK, 255);
        } else {
            gfx_rrect_outline(c->s, t.x, t.y, t.w, t.h, 10, hv ? THEME_TEXT_DIM : THEME_LINE, 255);
        }
        text_draw_center(c->s, (struct rect){ t.x, t.y + t.h + 6, t.w, 20 }, &font_ui, T(wallpaper_names[i]),
                         i == cur_wallpaper ? THEME_TEXT_HI : THEME_TEXT_DIM);
        if (hv && ui->pressed) {
            cur_wallpaper = i;
            sys_win_ctl(0, WINCTL_WALLPAPER, (unsigned long)i);
            save_settings();
        }
    }
    if (card_toggle(c, 310, T("Desktop clock"), T("Show a large clock and the date in the top right corner"), &show_clock)) {
        sys_win_ctl(0, WINCTL_SHOW_CLOCK, (unsigned long)show_clock);
        save_settings();
    }
    if (card_toggle(c, 311, T("Desktop icons"), T("Show your apps as icons on the desktop"), &show_icons)) {
        sys_win_ctl(0, WINCTL_SHOW_ICONS, (unsigned long)show_icons);
        save_settings();
    }
}

static void page_apps(struct cc *c)
{
    static const struct { const char *name, *desc, *path; int icon; } list[] = {
        { N_("Files"), N_("Browse, open and organise your files"), "/bin/files", ICON_FILES },
        { N_("Notes"), N_("Write and edit text files"), "/bin/notes", ICON_EDITOR },
        { N_("Firefox"), N_("Browse the web"), "/linux/usr/bin/firefox", ICON_BROWSER },
        { N_("Calculator"), N_("Quick calculations"), "/bin/calculator", ICON_CALC },
        { N_("System Monitor"), N_("Processes, memory and network"), "/bin/monitor", ICON_MONITOR },
        { N_("GPU Benchmark"), N_("Live 3D wireframe & DRM/KMS benchmark"), "/bin/gpubench", ICON_MONITOR },
        { N_("Minecraft 1.18"), N_("Minecraft Java 1.18 (Fabric + Sodium)"), "/bin/minecraft", ICON_TILES2048 },
        { N_("Snake"), N_("A small game for a short break"), "/bin/snake", ICON_SNAKE },
        { N_("Monis Setup"), N_("Live Desktop or Install Monis setup wizard"), "/bin/setup", ICON_SETTINGS },
    };
    int n = (int)(sizeof list / sizeof list[0]);
    struct rect r = card_box(c, 16 + n * 56);
    for (int i = 0; i < n; i++) {
        struct rect row = { r.x + 8, r.y + 8 + i * 56, r.w - 16, 56 };
        gfx_image_tint(c->s, row.x + 14, row.y + (row.h - 20) / 2, &icons[list[i].icon][ICON_32], THEME_TEXT_DIM, 255);
        text_draw_fit(c->s, row.x + 52, row.y + 9, row.w - 190, &font_ui_bold, T(list[i].name), THEME_TEXT_HI);
        text_draw_fit(c->s, row.x + 52, row.y + 29, row.w - 190, &font_ui, T(list[i].desc), THEME_TEXT_DIM);
        if (ui_button(c->ui, 800 + i, (struct rect){ row.x + row.w - 12 - 80, row.y + 11, 80, 34 }, T("Open"), false))
            spawn(list[i].path);
        if (i < n - 1)
            gfx_fill(c->s, row.x + 52, row.y + row.h - 1, row.w - 64, 1, THEME_LINE);
    }
}

/* ---- time zone picker (WP-224): every zone of zone.tab, grouped by region ---- */

struct zrow {
    char name[TZ_NAME_MAX];     /* Region/City */
    char city[36];              /* shown: City with spaces */
    char country[32];
    int region;                 /* index into zregions */
    int off;                    /* seconds east of UTC now */
};
#define ZMAX 640
static struct zrow zones[ZMAX];
static int nzones;
static char zregions[16][16];
static int nzregions;
static int64_t z_built_at;
static char tz_query[40], tz_query_prev[40];
static int tz_scroll;
static struct rect tz_hit;          /* the list's rectangle in window coordinates, for the wheel */
static uint8_t zbuf[16384];

static int zcmp(const void *a, const void *b)
{
    const struct zrow *x = a, *y = b;
    int r = strcmp(zregions[x->region], zregions[y->region]);
    return r ? r : strcmp(x->name, y->name);
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    char *b = malloc(65536);
    size_t n = b ? fread(b, 1, 65535, f) : 0;
    fclose(f);
    if (!b)
        return NULL;
    b[n] = 0;
    return b;
}

static int zone_offset(const char *name, int64_t utc)
{
    char path[96];
    snprintf(path, sizeof path, "%s/%s", TZ_ZONEINFO_DIR, name);
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    size_t n = fread(zbuf, 1, sizeof zbuf, f);
    fclose(f);
    struct tzif z;
    if (tzif_parse(&z, zbuf, n) < 0)
        return 0;
    return tzif_offset(&z, utc, NULL);
}

static void zones_build(void)
{
    char *tab = slurp(TZ_ZONEINFO_DIR "/zone.tab"), *iso = slurp(TZ_ZONEINFO_DIR "/iso3166.tab");
    nzones = nzregions = 0;
    if (tab) {
        for (char *line = tab; *line && nzones < ZMAX;) {
            char *nl = strchr(line, '\n');
            if (nl)
                *nl = 0;
            if (line[0] != '#' && line[0]) {
                char *cc = line, *t1 = strchr(line, '\t');
                char *tzn = t1 ? strchr(t1 + 1, '\t') : NULL;
                if (tzn) {
                    *tzn++ = 0;
                    char *t3 = strchr(tzn, '\t');
                    if (t3)
                        *t3 = 0;
                    char *slash = strchr(tzn, '/');
                    if (slash && tz_name_ok(tzn)) {
                        struct zrow *z = &zones[nzones];
                        snprintf(z->name, sizeof z->name, "%s", tzn);
                        const char *city = strrchr(tzn, '/') + 1;
                        snprintf(z->city, sizeof z->city, "%s", city);
                        for (char *p = z->city; *p; p++)
                            if (*p == '_')
                                *p = ' ';
                        z->country[0] = 0;
                        if (iso)
                            for (char *l2 = iso; *l2;) {
                                char *e2 = strchr(l2, '\n');
                                if (l2[0] == cc[0] && l2[1] == cc[1] && l2[2] == '\t') {
                                    size_t k = e2 ? (size_t)(e2 - l2 - 3) : strlen(l2 + 3);
                                    if (k >= sizeof z->country)
                                        k = sizeof z->country - 1;
                                    memcpy(z->country, l2 + 3, k);
                                    z->country[k] = 0;
                                    /* UTF-8 -> ASCII: the UI font has no accents (C3 xx = U+00C0..U+00FF) */
                                    {
                                        static const char lat[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
                                        size_t o2 = 0;
                                        for (size_t q = 0; q < k && o2 < sizeof z->country - 1; q++) {
                                            unsigned char ch = (unsigned char)z->country[q];
                                            if (ch == 0xC3 && q + 1 < k)
                                                z->country[o2++] = lat[(unsigned char)z->country[++q] - 0x80];
                                            else if (ch < 0x80)
                                                z->country[o2++] = (char)ch;
                                        }
                                        z->country[o2] = 0;
                                    }
                                    break;
                                }
                                if (!e2)
                                    break;
                                l2 = e2 + 1;
                            }
                        char rn[16];
                        size_t rl = (size_t)(slash - tzn);
                        if (rl >= sizeof rn)
                            rl = sizeof rn - 1;
                        memcpy(rn, tzn, rl);
                        rn[rl] = 0;
                        int ri = 0;
                        while (ri < nzregions && strcmp(zregions[ri], rn))
                            ri++;
                        if (ri == nzregions && nzregions < 16)
                            snprintf(zregions[nzregions++], sizeof zregions[0], "%s", rn);
                        z->region = ri;
                        nzones++;
                    }
                }
            }
            if (!nl)
                break;
            line = nl + 1;
        }
    }
    free(tab);
    free(iso);
    if (nzones < ZMAX) {                 /* UTC itself, under "Other" */
        struct zrow *z = &zones[nzones++];
        snprintf(z->name, sizeof z->name, "UTC");
        snprintf(z->city, sizeof z->city, "UTC");
        snprintf(z->country, sizeof z->country, "Coordinated Universal Time");
        int ri = 0;
        while (ri < nzregions && strcmp(zregions[ri], "Other"))
            ri++;
        if (ri == nzregions && nzregions < 16)
            snprintf(zregions[nzregions++], sizeof zregions[0], "Other");
        z->region = ri;
    }
    qsort(zones, (size_t)nzones, sizeof zones[0], zcmp);
    struct rtc_time tm;
    int64_t now = gettime(&tm);
    for (int i = 0; i < nzones; i++)
        zones[i].off = zone_offset(zones[i].name, now);
    z_built_at = now;
}

static void fmt_offset(char *out, size_t n, int off)
{
    int a = off < 0 ? -off : off;
    if (a % 3600 == 0)
        snprintf(out, n, "UTC%c%d", off < 0 ? '-' : '+', a / 3600);
    else
        snprintf(out, n, "UTC%c%d:%02d", off < 0 ? '-' : '+', a / 3600, a / 60 % 60);
}

static bool ci_has(const char *hay, const char *needle)
{
    return utf8_contains_fold(hay, needle);        /* WP-290 */
}

#define ZROW_H 40
#define ZHEAD_H 30
#define ZLIST_H 360

static void radio(struct cc *c, int cx, int cy, bool sel)
{
    gfx_circle_aa(c->s, cx, cy, 10, sel ? THEME_ACCENT : THEME_TEXT_FAINT, 255);
    gfx_circle_aa(c->s, cx, cy, 8, THEME_SURFACE_RAISED, 255);
    if (sel)
        gfx_circle_aa(c->s, cx, cy, 5, THEME_ACCENT, 255);
}

static void zone_picker(struct cc *c, const char *cur)
{
    struct rtc_time tm;
    int64_t now = gettime(&tm);
    if (!nzones || now - z_built_at > 60)
        zones_build();
    struct rect box = card_box(c, 12 + 34 + 10 + ZLIST_H + 12);
    struct rect sb = { box.x + 16, box.y + 12, box.w - 32, 34 };
    ui_textbox(c->ui, 1500, sb, tz_query, (int)sizeof tz_query, T("Search for a city, region or country"));
    if (strcmp(tz_query, tz_query_prev)) {
        snprintf(tz_query_prev, sizeof tz_query_prev, "%s", tz_query);
        tz_scroll = 0;
    }
    struct rect lr = { box.x + 8, box.y + 12 + 34 + 10, box.w - 16, ZLIST_H };
    tz_hit = lr;
    static short vis[ZMAX + 20];
    int nvis = 0, total = 0, lastreg = -1;
    for (int i = 0; i < nzones; i++) {
        struct zrow *z = &zones[i];
        if (tz_query[0] && !ci_has(z->city, tz_query) && !ci_has(z->name, tz_query) &&
            !ci_has(z->country, tz_query) && !ci_has(zregions[z->region], tz_query))
            continue;
        if (z->region != lastreg) {
            lastreg = z->region;
            vis[nvis++] = (short)(-(z->region + 1));
            total += ZHEAD_H;
        }
        vis[nvis++] = (short)i;
        total += ZROW_H;
    }
    int max = total > lr.h ? total - lr.h : 0;
    /* drag on the scrollbar strip */
    if (max > 0 && c->ui->down && c->ui->mx >= lr.x + lr.w - 18 && c->ui->mx < lr.x + lr.w &&
        c->ui->my >= lr.y && c->ui->my < lr.y + lr.h && ui_hover(c->ui, lr))
        tz_scroll = (c->ui->my - lr.y) * max / lr.h;
    if (tz_scroll > max)
        tz_scroll = max;
    if (tz_scroll < 0)
        tz_scroll = 0;
    struct surface lc = *c->s;
    lc.clip = rect_intersect(c->s->clip, lr);
    if (!nvis)
        text_draw(&lc, lr.x + 14, lr.y + 14, &font_ui, T("No time zones match."), THEME_TEXT_DIM);
    int y = lr.y - tz_scroll;
    struct rect lvis = rect_intersect(c->s->clip, lr);
    for (int k = 0; k < nvis; k++) {
        if (vis[k] < 0) {
            if (y + ZHEAD_H > lr.y && y < lr.y + lr.h) {
                char up[48];
                const char *rn = T(zregions[-vis[k] - 1]);
                int uo = 0;
                for (int ui = 0; rn[ui] && uo < (int)sizeof up - 5;) {      /* Turkish-aware upper case */
                    uint32_t cp;
                    ui += utf8_next(rn + ui, (int)strlen(rn + ui), &cp);
                    uo += utf8_encode(tr_upper(cp), up + uo);
                }
                up[uo] = 0;
                text_draw(&lc, lr.x + 14, y + 12, &font_caps, up, THEME_TEXT_DIM);
            }
            y += ZHEAD_H;
            continue;
        }
        if (y + ZROW_H > lr.y && y < lr.y + lr.h) {
            struct zrow *z = &zones[vis[k]];
            struct rect row = { lr.x, y, lr.w, ZROW_H };
            bool sel = !strcmp(cur, z->name);
            bool hv = ui_hover(c->ui, rect_intersect(row, lvis));
            if (hv)
                gfx_rrect(&lc, row.x + 2, row.y + 2, row.w - 4, row.h - 4, 8, THEME_LINE, 255);
            int ty = row.y + (row.h - font_ui.line_h) / 2;
            text_draw_fit(&lc, row.x + 14, ty, row.w - 250, &font_ui, z->city, sel ? THEME_TEXT_HI : THEME_TEXT);
            int cw = text_width(&font_ui, z->city);
            if (z->country[0] && cw < row.w - 330)
                text_draw_fit(&lc, row.x + 14 + cw + 12, ty, row.w - 250 - cw - 12, &font_ui, T(z->country), THEME_TEXT_DIM);
            char ob[24];
            fmt_offset(ob, sizeof ob, z->off);
            int ow = text_width(&font_ui, ob);
            text_draw(&lc, row.x + row.w - 34 - 20 - ow, ty, &font_ui, ob, THEME_TEXT_DIM);
            radio(c, row.x + row.w - 14 - 11 - 8, row.y + row.h / 2, sel);
            if (hv) {
                ui_cursor(c->ui, CURSOR_HAND);
                if (c->ui->pressed && !sel && c->ui->mx < lr.x + lr.w - 18) {
                    if (tz_apply(z->name, TZ_BY_USER) == 0) {
                        tz_auto = 0;
                        save_settings();
                    }
                }
            }
        }
        y += ZROW_H;
    }
    if (max > 0 && ui_hover(c->ui, lr)) {
        int th = lr.h * lr.h / total;
        if (th < 28)
            th = 28;
        int ty = lr.y + (lr.h - th) * tz_scroll / max;
        gfx_rrect(&lc, lr.x + lr.w - 9, ty, 6, th, 3, THEME_TEXT_FAINT, 210);
    }
}

/* WP-291: the Language card: pick the UI language; everything switches now, no restart */
static void language_cards(struct cc *c)
{
    static const char *const names[2] = { "English", "T\xc3\xbcrk\xc3\xa7" "e" };     /* the language's own name */
    static const int langs[2] = { LANG_EN, LANG_TR };
    text_draw(c->s, c->x + 4, c->y + 8, &font_caps, T("LANGUAGE"), THEME_TEXT_DIM);
    c->y += 34;
    for (int i = 0; i < 2; i++) {
        struct rect row = card(c, 68, names[i], langs[i] == LANG_EN ? T("Menus, apps and messages in English")
                                                                      : T("Menus, apps and messages in Turkish"), 60);
        bool sel = cur_lang == langs[i];
        struct rect dot = { row.x + row.w - 20 - 22, row.y + (row.h - 22) / 2, 22, 22 };
        gfx_circle_aa(c->s, dot.x + 11, dot.y + 11, 10, sel ? THEME_ACCENT : THEME_TEXT_FAINT, 255);
        gfx_circle_aa(c->s, dot.x + 11, dot.y + 11, 8, THEME_SURFACE_RAISED, 255);
        if (sel)
            gfx_circle_aa(c->s, dot.x + 11, dot.y + 11, 5, THEME_ACCENT, 255);
        if (ui_hover(c->ui, row)) {
            ui_cursor(c->ui, CURSOR_HAND);
            if (c->ui->pressed && !sel) {
                cur_lang = langs[i];
                save_settings();
                sys_win_ctl(0, WINCTL_LANG, (unsigned long)cur_lang);      /* the desktop and every app follow now */
            }
        }
    }
    c->y += 12;
}

static void page_time(struct cc *c)
{
    struct rtc_time tm;
    memset(&tm, 0, sizeof tm);
    int64_t now = gettime(&tm);
    char cur[TZ_NAME_MAX];
    tz_get_name(cur, sizeof cur);
    char off[24], d[96], v[64], sy[48];
    language_cards(c);
    fmt_offset(off, sizeof off, tz_local_offset(now));
    int64_t last = tz_call(TZ_LAST_SYNC, 0, 0);
    if (last > 0) {
        int64_t loc = last + tz_local_offset(last);
        snprintf(sy, sizeof sy, T("Last synced %02d:%02d"), (int)(loc / 3600 % 24), (int)(loc / 60 % 60));
    } else {
        snprintf(sy, sizeof sy, T("Not synced yet"));
    }
    snprintf(d, sizeof d, "%s, %s. %s", cur, off, sy);
    struct rect r = card(c, 68, T("Date and time"), d, 200);
    if (cur_date_format == DATE_FMT_DMY)
        snprintf(v, sizeof v, "%02u:%02u   %02u/%02u/%04u", tm.hour, tm.minute, tm.day, tm.month, tm.year);
    else if (cur_date_format == DATE_FMT_YMD)
        snprintf(v, sizeof v, "%02u:%02u   %04u-%02u-%02u", tm.hour, tm.minute, tm.year, tm.month, tm.day);
    else
        snprintf(v, sizeof v, "%02u:%02u   %02u/%02u/%04u", tm.hour, tm.minute, tm.month, tm.day, tm.year);
    value_text(c, r, v, THEME_TEXT);
    if (card_toggle(c, 1501, T("Set time zone automatically"), T("Finds your time zone from the network when you connect"),
                    &tz_auto)) {
        save_settings();
        if (tz_auto)
            settings_set("tzauto", "1");
    }
    text_draw(c->s, c->x + 4, c->y + 8, &font_caps, T("DATE FORMAT"), THEME_TEXT_DIM);
    c->y += 30;
    static const char *const df_labels[3] = { "MM/DD/YYYY", "DD/MM/YYYY", "YYYY-MM-DD" };
    static const char *const df_descs[3] = {
        N_("Month / Day / Year (US)"),
        N_("Day / Month / Year (Europe, World)"),
        N_("Year - Month - Day (ISO 8601)")
    };
    for (int i = 0; i < 3; i++) {
        struct rect row = card(c, 68, df_labels[i], T(df_descs[i]), 60);
        bool sel = cur_date_format == i;
        struct rect dot = { row.x + row.w - 20 - 22, row.y + (row.h - 22) / 2, 22, 22 };
        gfx_circle_aa(c->s, dot.x + 11, dot.y + 11, 10, sel ? THEME_ACCENT : THEME_TEXT_FAINT, 255);
        gfx_circle_aa(c->s, dot.x + 11, dot.y + 11, 8, THEME_SURFACE_RAISED, 255);
        if (sel)
            gfx_circle_aa(c->s, dot.x + 11, dot.y + 11, 5, THEME_ACCENT, 255);
        if (ui_hover(c->ui, row)) {
            ui_cursor(c->ui, CURSOR_HAND);
            if (c->ui->pressed && !sel) {
                cur_date_format = i;
                sys_win_ctl(0, WINCTL_DATE_FORMAT, (unsigned long)cur_date_format);
                save_settings();
            }
        }
    }
    text_draw(c->s, c->x + 4, c->y + 8, &font_caps, T("TIME ZONE"), THEME_TEXT_DIM);
    c->y += 30;
    text_draw(c->s, c->x + 4, c->y, &font_ui, T("Choosing a zone yourself turns automatic time zone off."), THEME_TEXT_DIM);
    c->y += 26;
    zone_picker(c, cur);
    text_draw(c->s, c->x + 4, c->y + 8, &font_caps, T("KEYBOARD LAYOUT"), THEME_TEXT_DIM);
    c->y += 34;
    static const char *const labels[3] = { N_("English (US)"), N_("Turkish Q"), N_("Turkish F") };
    static const char *const descs[3] = { N_("QWERTY, the standard US layout"), N_("The standard Turkish layout with AltGr characters"),
                                          N_("The Turkish F layout") };
    static const int maps[3] = { KEYMAP_US, KEYMAP_TR, KEYMAP_TRF };
    for (int i = 0; i < 3; i++) {
        struct rect row = card(c, 68, T(labels[i]), T(descs[i]), 60);
        bool sel = cur_keymap == maps[i];
        struct rect dot = { row.x + row.w - 20 - 22, row.y + (row.h - 22) / 2, 22, 22 };
        gfx_circle_aa(c->s, dot.x + 11, dot.y + 11, 10, sel ? THEME_ACCENT : THEME_TEXT_FAINT, 255);
        gfx_circle_aa(c->s, dot.x + 11, dot.y + 11, 8, THEME_SURFACE_RAISED, 255);
        if (sel)
            gfx_circle_aa(c->s, dot.x + 11, dot.y + 11, 5, THEME_ACCENT, 255);
        if (ui_hover(c->ui, row)) {
            ui_cursor(c->ui, CURSOR_HAND);
            if (c->ui->pressed && !sel) {
                cur_keymap = maps[i];
                ioctl(0, TIOCSKEYMAP, (unsigned long)maps[i]);
                save_settings();
            }
        }
    }
}

static void page_access(struct cc *c)
{
    static const struct { const char *keys, *what; } sc[] = {
        { "Alt + Tab", N_("Switch between windows") },
        { "Alt + F4", N_("Close the current window") },
        { "Win", N_("Open the command bar") },
        { "Win + D", N_("Show the desktop") },
        { "Win + E", N_("Open Files") },
        { "Win + arrows", N_("Snap, maximise or restore a window") },
        { "Ctrl + Alt + Left / Right", N_("Switch workspace") },
        { N_("Right-click"), N_("Open a context menu") },
    };
    int n = (int)(sizeof sc / sizeof sc[0]);
    struct rect r = card_box(c, 56 + n * 40 + 8);
    text_draw(c->s, r.x + 20, r.y + 14, &font_ui_bold, T("Keyboard shortcuts"), THEME_TEXT_HI);
    text_draw(c->s, r.x + 20, r.y + 34, &font_ui, T("Everything is reachable without a mouse"), THEME_TEXT_DIM);
    for (int i = 0; i < n; i++) {
        int y = r.y + 62 + i * 40;
        gfx_fill(c->s, r.x + 20, y, r.w - 40, 1, THEME_LINE);
        text_draw_fit(c->s, r.x + 20, y + 11, r.w / 2 - 20, &font_ui, T(sc[i].what), THEME_TEXT);
        int kw = text_width(&font_ui, T(sc[i].keys)) + 18;
        struct rect k = { r.x + r.w - 20 - kw, y + 7, kw, 26 };
        gfx_rrect(c->s, k.x, k.y, k.w, k.h, 6, THEME_SURFACE_WINDOW, 255);
        gfx_rrect_outline(c->s, k.x, k.y, k.w, k.h, 6, THEME_LINE, 255);
        text_draw_center(c->s, k, &font_ui, T(sc[i].keys), THEME_TEXT_HI);
    }
}

static void page_about(struct cc *c)
{
    struct rect r = card_box(c, 110);
    /* WP-232: the full LumOS logo (core + 12 dots) */
    int dots[12];
    for (int i = 0; i < 12; i++)
        dots[i] = 256;
    gfx_lumos_logo(c->s, (r.x + 28 + 36) * 8, (r.y + r.h / 2) * 8, 72 * 8, 256, dots, 255, 255);
    text_draw(c->s, r.x + 116, r.y + 26, &font_large, T("Monis"), THEME_TEXT_HI);
    struct utsname u;
    char line[160];
    if (uname(&u) >= 0) {
        snprintf(line, sizeof line, T("Version %s"), u.release);
        text_draw(c->s, r.x + 116, r.y + 66, &font_ui, line, THEME_TEXT_DIM);
    }
    struct sysinfo info;
    memset(&info, 0, sizeof info);
    sysinfo(&info);
    struct { const char *k; char v[128]; } rows[6];
    int n = 0;
    rows[n].k = T("Monis version");
    snprintf(rows[n++].v, sizeof rows[0].v, "%s", uname(&u) >= 0 ? u.release : "-");
    rows[n].k = T("Kernel build");
    snprintf(rows[n++].v, sizeof rows[0].v, "%s %s", uname(&u) >= 0 ? u.sysname : "-", uname(&u) >= 0 ? u.version : "");
    rows[n].k = T("Processor");
    snprintf(rows[n++].v, sizeof rows[0].v, "%s", info.cpu_brand[0] ? info.cpu_brand : info.cpu_vendor);
    rows[n].k = T("Processors");
    snprintf(rows[n++].v, sizeof rows[0].v, T("%u online"), info.ncpus ? info.ncpus : 1u);
    rows[n].k = T("Memory");
    snprintf(rows[n++].v, sizeof rows[0].v, T("%llu MB"), (unsigned long long)(info.total_ram / (1024 * 1024)));
    rows[n].k = T("Display");
    snprintf(rows[n++].v, sizeof rows[0].v, "%u x %u", info.screen_w, info.screen_h);
    struct rect t = card_box(c, 8 + n * 46);
    for (int i = 0; i < n; i++) {
        int y = t.y + 4 + i * 46;
        if (i)
            gfx_fill(c->s, t.x + 20, y, t.w - 40, 1, THEME_LINE);
        text_draw(c->s, t.x + 20, y + (46 - font_ui.line_h) / 2, &font_ui, rows[i].k, THEME_TEXT_DIM);
        int kw = text_width(&font_ui, rows[i].k) + 40;
        int vw = text_width(&font_ui, rows[i].v);
        int maxw = t.w - 40 - kw;
        text_draw_fit(c->s, t.x + t.w - 20 - (vw < maxw ? vw : maxw), y + (46 - font_ui.line_h) / 2, maxw, &font_ui,
                      rows[i].v, THEME_TEXT);
    }

    /* Hardware: the PCI devices found at boot (/proc/pci, WP-212) */
    struct rect hc = card(c, 68, T("Hardware"), show_hw ? T("Devices found on the PCI bus") : T("See the devices Monis found at boot"), 130);
    if (ui_button(c->ui, 7001, ctrl(hc, 110, 34), show_hw ? T("Hide") : T("Show devices"), false))
        show_hw = !show_hw;
    if (!show_hw)
        return;
    char buf[1536];
    int n2 = 0;
    int fd = open("/proc/pci", O_RDONLY);
    if (fd >= 0) {
        int got = read(fd, buf, sizeof buf - 1);
        n2 = got > 0 ? got : 0;
        close(fd);
    }
    buf[n2] = 0;
    char *lines[24];
    int rows_n = 0;
    for (char *p = buf; *p && rows_n < 24;) {
        lines[rows_n++] = p;
        char *nl = strchr(p, '\n');
        if (!nl)
            break;
        *nl = 0;
        p = nl + 1;
    }
    if (rows_n == 0) {
        struct rect e = card_box(c, 56);
        text_draw(c->s, e.x + 20, e.y + (e.h - font_ui.line_h) / 2, &font_ui, T("No device list available."), THEME_TEXT_DIM);
        return;
    }
    struct rect hb = card_box(c, 8 + rows_n * 34);
    for (int i = 0; i < rows_n; i++) {
        char *tok[6] = { 0 };
        int nt = 0;
        for (char *p = strtok(lines[i], " "); p && nt < 6; p = strtok(NULL, " "))
            tok[nt++] = p;
        int y = hb.y + 4 + i * 34;
        if (i)
            gfx_fill(c->s, hb.x + 20, y, hb.w - 40, 1, THEME_LINE);
        if (nt < 6)
            continue;
        int ty = y + (34 - font_ui.line_h) / 2;
        text_draw(c->s, hb.x + 20, ty, &font_ui, tok[0], THEME_TEXT_DIM);
        text_draw(c->s, hb.x + 100, ty, &font_ui, tok[1], THEME_TEXT);
        text_draw_fit(c->s, hb.x + 190, ty, hb.w - 190 - 150, &font_ui, tok[4], THEME_TEXT);
        int dw = text_width(&font_ui, tok[5]);
        text_draw_fit(c->s, hb.x + hb.w - 20 - (dw < 130 ? dw : 130), ty, 130, &font_ui, tok[5],
                      strcmp(tok[5], "-") ? THEME_ACCENT : THEME_TEXT_FAINT);
    }
}

/* ---- window -------------------------------------------------------------- */

#define SIDE_W 236

static void draw(struct ui *ui)
{
    struct surface *s = &ui->win->s;
    gfx_fill(s, 0, 0, s->w, s->h, UI_BG);
    ui_sidebar(s, (struct rect){ 0, 0, SIDE_W, s->h });
    text_draw(s, 24, 22, &font_title, T("Settings"), THEME_TEXT_HI);
    int y = 62;
    for (int i = 0; i < PG_COUNT; i++) {
        struct rect r = { 10, y, SIDE_W - 20, 38 };
        bool sel = cur_page == i;
        if (ui_row(ui, 100 + i, r, sel) && cur_page != i) {
            cur_page = i;
            scroll = 0;
        }
        gfx_image_tint(s, r.x + 14, r.y + (r.h - 16) / 2, &icons[page_icons[i]][ICON_16], sel ? THEME_ACCENT : THEME_TEXT_DIM, 255);
        text_draw_fit(s, r.x + 44, r.y + (r.h - font_ui.line_h) / 2, r.w - 52, &font_ui, T(page_names[i]),
                      sel ? THEME_TEXT_HI : THEME_TEXT);
        y += 42;
    }
    struct rect area = { SIDE_W, 0, s->w - SIDE_W, s->h };
    if (cur_page == PG_TIME && ui->wheel && ui_hover(ui, tz_hit)) {     /* the zone list scrolls itself */
        tz_scroll -= ui->wheel * 48;
        ui->wheel = 0;
    }
    ui_scroll_area(ui, 9000, area, content_h, &scroll);
    struct surface clip = *s;
    clip.clip = rect_intersect(s->clip, area);
    int colw = area.w - 56;
    if (colw > 760)
        colw = 760;
    struct cc c = { ui, &clip, area, SIDE_W + 28, colw, 24 - scroll };
    int top = c.y;
    text_draw(&clip, c.x, c.y, &font_section, T(page_names[cur_page]), THEME_TEXT_HI);
    c.y += font_section.line_h + 18;
    switch (cur_page) {
    case PG_SYSTEM:   page_system(&c); break;
    case PG_DISPLAY:  page_display(&c); break;
    case PG_SOUND:    page_sound(&c); break;
    case PG_NETWORK:  page_network(&c); break;
    case PG_PERSONAL: page_personal(&c); break;
    case PG_APPS:     page_apps(&c); break;
    case PG_TIME:     page_time(&c); break;
    case PG_ACCESS:   page_access(&c); break;
    case PG_ABOUT:    page_about(&c); break;
    }
    content_h = c.y - top + 48;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--apply") == 0)
        return apply_only();

    load_settings();
    sys_win_ctl(0, WINCTL_DATE_FORMAT, (unsigned long)cur_date_format);
    if (argc > 1) {
        for (int i = 0; i < PG_COUNT; i++)
            if (!strcmp(argv[1], page_keys[i]))
                cur_page = i;
        if (!strcmp(argv[1], "wifi")) cur_page = PG_NETWORK;
        if (!strcmp(argv[1], "wallpaper") || !strcmp(argv[1], "appearance")) cur_page = PG_PERSONAL;
    }
    for (int i = 0; i < WALLPAPER_COUNT; i++) {
        thumb_px[i] = malloc((size_t)TH_W * TH_H * 4);
        if (thumb_px[i])
            wallpaper_render(thumb_px[i], TH_W, TH_H, i);
        thumb_surf[i] = (struct surface){ thumb_px[i], TH_W, TH_H, TH_W, { 0, 0, TH_W, TH_H } };
    }

    struct window w;
    struct ui ui = { 0 };
    if (win_open(&w, T("Settings"), 900, 600, ICON_SETTINGS, WIN_RESIZABLE) < 0)
        return 1;
    sys_win_ctl(w.id, WINCTL_SET_MIN, (unsigned long)((680 << 16) | 440));
    ui.win = &w;
    draw(&ui);
    ui_end(&ui);
    win_present(&w);

    for (;;) {
        struct win_event ev;
        int tmo = ui_timeout(&ui, cur_page == PG_NETWORK ? 500 : cur_page == PG_SOUND ? 250 : 1000);
        int r = win_wait(&w, &ev, tmo);
        if (r < 0)
            break;
        if (r > 0) {
            if (ev.type == WEV_CLOSE)
                break;
            ui_feed(&ui, &ev);
        }
        int st;
        while (waitpid(-1, &st, WNOHANG) > 0)
            ;
        draw(&ui);
        ui_end(&ui);
        win_present(&w);
    }
    win_close(&w);
    return 0;
}
