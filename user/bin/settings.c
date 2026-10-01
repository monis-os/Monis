/* Settings: graphical control panel for Appearance, Keyboard, Storage, About. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <gui.h>
#include <monis.h>

#define SETTINGS_PATH "/home/.settings"
#define WIFI_SAVED_PATH "/home/.wifi"

enum { PAGE_APPEARANCE, PAGE_KEYBOARD, PAGE_STORAGE, PAGE_WIFI, PAGE_ABOUT, PAGE_COUNT };

static const char *const page_names[PAGE_COUNT] = {
    "Appearance", "Keyboard", "Storage", "Wi-Fi", "About"
};

static int page_icons[PAGE_COUNT] = {
    ICON_MONITOR, ICON_SETTINGS, ICON_FOLDER, ICON_NETWORK, ICON_INFO
};

/* docs/design/rail.md #6: "Graphite Glow" (default), "Ember", "Slate", "Night" */
#define NUM_WALLPAPERS 4
static const char *const wallpaper_names[NUM_WALLPAPERS] = {
    "Graphite Glow", "Ember", "Slate", "Night"
};
static const uint32_t wallpaper_base_a[NUM_WALLPAPERS] = {
    0x0E0F11, 0x0E0F11, 0x0E0F11, 0x0E0F11
};
static const uint32_t wallpaper_base_b[NUM_WALLPAPERS] = {
    0x0E0F11, 0x0E0F11, 0x0E0F11, 0x090A0B
};
static const uint32_t wallpaper_glow[NUM_WALLPAPERS] = {
    0xF5A524, 0xE8833A, 0x2A2C32, 0xF5A524
};

static int cur_page = PAGE_APPEARANCE;
static int cur_wallpaper = 0;              /* 0 = Graphite Glow, the default */
static int cur_keymap = KEYMAP_US;
static int show_icons = 0;                 /* Settings > Appearance > "Show desktop icons" (off by default) */
static int dirty_seen = 0;

/* Wi-Fi page state */
static struct wifi_bss wifi_bsses[32];
static int wifi_nbss;
static char wifi_sel_ssid[33];                    /* network clicked in the list, "" = none */
static char wifi_password[64];

/* Load /home/.settings: lines "wallpaper=N" and "keymap=us|tr". */
static void load_settings(void)
{
    FILE *f = fopen(SETTINGS_PATH, "r");
    if (!f)
        return;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "wallpaper=", 10) == 0) {
            cur_wallpaper = atoi(line + 10);
            if (cur_wallpaper < 0 || cur_wallpaper >= NUM_WALLPAPERS)
                cur_wallpaper = 0;
        } else if (strncmp(line, "keymap=", 7) == 0) {
            const char *v = line + 7;
            if (strncmp(v, "tr", 2) == 0)
                cur_keymap = KEYMAP_TR;
            else
                cur_keymap = KEYMAP_US;
        } else if (strncmp(line, "show_icons=", 11) == 0) {
            show_icons = atoi(line + 11) != 0;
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
    fprintf(f, "keymap=%s\n", cur_keymap == KEYMAP_TR ? "tr" : "us");
    fprintf(f, "show_icons=%d\n", show_icons);
    fclose(f);
}

/* Load /home/.wifi: line 1 is the SSID, line 2 the passphrase (empty for open networks). */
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
    FILE *f = fopen(SETTINGS_PATH, "r");
    int wallpaper = -1, keymap = -1, icons_on = -1;
    if (f) {
        char line[64];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "wallpaper=", 10) == 0) {
                wallpaper = atoi(line + 10);
            } else if (strncmp(line, "keymap=", 7) == 0) {
                keymap = (strncmp(line + 7, "tr", 2) == 0) ? KEYMAP_TR : KEYMAP_US;
            } else if (strncmp(line, "show_icons=", 11) == 0) {
                icons_on = atoi(line + 11) != 0;
            }
        }
        fclose(f);
    }
    if (wallpaper >= 0 && wallpaper < NUM_WALLPAPERS)
        sys_win_ctl(0, WINCTL_WALLPAPER, (unsigned long)wallpaper);
    if (keymap >= 0)
        ioctl(0, TIOCSKEYMAP, (unsigned long)keymap);
    sys_win_ctl(0, WINCTL_SHOW_ICONS, (unsigned long)(icons_on > 0));

    /* auto-connect to the last known network, if a card is present: fire-and-forget */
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

/* Sidebar on the left, page content on the right. */
static void draw_sidebar(struct ui *ui)
{
    struct surface *s = &ui->win->s;
    ui_sidebar(s, (struct rect){ 0, 0, 200, s->h });
    int y = 16;
    for (int i = 0; i < PAGE_COUNT; i++) {
        struct rect r = { 10, y, 150, 36 };
        bool sel = cur_page == i;
        if (ui_row(ui, 100 + i, r, sel))
            cur_page = i;
        const struct image *ic = &icons[page_icons[i]][ICON_16];
        gfx_image(s, r.x + 12, r.y + (r.h - ic->h) / 2, ic, 255);
        text_draw(s, r.x + 36, r.y + (r.h - font_ui.line_h) / 2, &font_ui,
                  page_names[i], sel ? UI_TEXT : UI_DIM);
        y += 40;
    }
}

static void draw_wallpaper_card(struct ui *ui, int i, struct rect r)
{
    struct surface *s = &ui->win->s;
    bool fire = ui_hover(ui, r) && ui->pressed;
    gfx_vgradient(s, r.x, r.y, r.w, r.h, wallpaper_base_a[i], wallpaper_base_b[i]);
    gfx_circle_aa(s, r.x + r.w / 2, r.y + r.h / 2, 26, wallpaper_glow[i], 90);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, 8, UI_BORDER, 255);
    if (i == cur_wallpaper) {
        gfx_rrect_outline(s, r.x - 2, r.y - 2, r.w + 4, r.h + 4, 10, UI_ACCENT, 255);
        gfx_rrect_outline(s, r.x - 1, r.y - 1, r.w + 2, r.h + 2, 9, UI_ACCENT, 255);
    }
    struct rect label = { r.x, r.y + r.h + 6, r.w, 18 };
    text_draw_center(s, label, &font_ui, wallpaper_names[i], UI_TEXT);
    if (fire) {
        cur_wallpaper = i;
        sys_win_ctl(0, WINCTL_WALLPAPER, (unsigned long)i);
        save_settings();
    }
}

static void draw_appearance(struct ui *ui, struct rect area)
{
    struct surface *s = &ui->win->s;
    text_draw(s, area.x, area.y, &font_title, "Appearance", UI_TEXT);
    struct rect card = { area.x, area.y + 48, 520, 90 };
    ui_panel(s, card);
    int x = card.x + 16;
    int y = card.y + 16;
    for (int i = 0; i < NUM_WALLPAPERS; i++) {
        struct rect r = { x, y, 84, 70 };
        draw_wallpaper_card(ui, i, r);
        x += 96;
    }

    struct rect row = { area.x, card.y + card.h + 24, 420, 40 };
    ui_panel(s, row);
    struct rect box = { row.x + 12, row.y + row.h / 2 - 9, 18, 18 };
    bool fire = ui_hover(ui, box) && ui->pressed;
    gfx_rrect(s, box.x, box.y, box.w, box.h, 4, show_icons ? UI_ACCENT : UI_FIELD, 255);
    gfx_rrect_outline(s, box.x, box.y, box.w, box.h, 4, UI_BORDER, 255);
    if (show_icons) {
        gfx_line_aa(s, box.x + 4, box.y + 9, box.x + 7, box.y + 13, 0xFFFFFF, 255);
        gfx_line_aa(s, box.x + 7, box.y + 13, box.x + 14, box.y + 4, 0xFFFFFF, 255);
    }
    text_draw(s, box.x + 30, row.y + (row.h - font_ui.line_h) / 2, &font_ui, "Show desktop icons", UI_TEXT);
    if (fire) {
        show_icons = !show_icons;
        sys_win_ctl(0, WINCTL_SHOW_ICONS, (unsigned long)show_icons);
        save_settings();
    }
}

static void draw_keyboard(struct ui *ui, struct rect area)
{
    struct surface *s = &ui->win->s;
    text_draw(s, area.x, area.y, &font_title, "Keyboard", UI_TEXT);
    struct rect card = { area.x, area.y + 48, 420, 110 };
    ui_panel(s, card);
    static const char *const labels[2] = { "English (US)", "Turkish (Q)" };
    static const int maps[2] = { KEYMAP_US, KEYMAP_TR };
    int y = card.y + 12;
    for (int i = 0; i < 2; i++) {
        struct rect r = { card.x + 12, y, card.w - 24, 40 };
        bool sel = cur_keymap == maps[i];
        if (ui_row(ui, 200 + i, r, sel)) {
            cur_keymap = maps[i];
            ioctl(0, TIOCSKEYMAP, (unsigned long)maps[i]);
            save_settings();
        }
        struct rect dot = { r.x + 10, r.y + r.h / 2 - 6, 12, 12 };
        gfx_circle_aa(s, dot.x + 6, dot.y + 6, 6, sel ? UI_ACCENT : UI_BORDER, 255);
        if (sel)
            gfx_circle_aa(s, dot.x + 6, dot.y + 6, 3, UI_TEXT, 255);
        text_draw(s, r.x + 32, r.y + (r.h - font_ui.line_h) / 2, &font_ui, labels[i], UI_TEXT);
        y += 46;
    }
}

static void draw_storage(struct ui *ui, struct rect area)
{
    struct surface *s = &ui->win->s;
    text_draw(s, area.x, area.y, &font_title, "Storage", UI_TEXT);
    struct storage_info si;
    int rc = storage_info(&si);
    struct rect card = { area.x, area.y + 48, 480, 220 };
    ui_panel(s, card);
    int x = card.x + 20, y = card.y + 16;
    if (rc < 0 || si.capacity_bytes == 0) {
        text_draw(s, x, y, &font_ui, "No USB storage found -- changes are kept in memory only.", UI_DIM);
        return;
    }
    char line[128];
    snprintf(line, sizeof(line), "Device: %s", si.device[0] ? si.device : "(unknown)");
    text_draw(s, x, y, &font_ui, line, UI_TEXT);
    y += 26;
    snprintf(line, sizeof(line), "State: %s", si.state ? "MonisFS partition present" : "No MonisFS partition");
    text_draw(s, x, y, &font_ui, line, si.state ? UI_GOOD : UI_DANGER);
    y += 30;
    uint64_t used_mib = si.used_bytes / (1024 * 1024);
    uint64_t part_mib = si.partition_bytes / (1024 * 1024);
    struct rect bar = { x, y, card.w - 40, 18 };
    gfx_rrect(s, bar.x, bar.y, bar.w, bar.h, 6, UI_FIELD, 255);
    if (si.partition_bytes) {
        int64_t fill = (int64_t)((uint64_t)bar.w * si.used_bytes / si.partition_bytes);
        if (fill > bar.w)
            fill = bar.w;
        if (fill > 0)
            gfx_rrect(s, bar.x, bar.y, (int)fill, bar.h, 6, UI_ACCENT, 255);
    }
    gfx_rrect_outline(s, bar.x, bar.y, bar.w, bar.h, 6, UI_BORDER, 255);
    y += 26;
    snprintf(line, sizeof(line), "%llu MiB used of %llu MiB",
             (unsigned long long)used_mib, (unsigned long long)part_mib);
    text_draw(s, x, y, &font_ui, line, UI_DIM);
    y += 26;
    snprintf(line, sizeof(line), "Files saved: %u", si.files);
    text_draw(s, x, y, &font_ui, line, UI_TEXT);
    y += 26;
    text_draw(s, x, y, &font_ui, si.dirty ? "Unsaved changes" : "All changes saved",
              si.dirty ? UI_DANGER : UI_GOOD);
    y += 34;
    struct rect btn = { x, y, 130, 34 };
    if (ui_button(ui, 300, btn, "Save now", true)) {
        monis_sync();
        dirty_seen = 1;
    }
    (void)dirty_seen;
}

/* rssi is dB above the noise floor; four small bars, tallest lit first */
static void draw_signal_bars(struct surface *s, int x, int y, int rssi)
{
    int bars = rssi >= 40 ? 4 : rssi >= 30 ? 3 : rssi >= 20 ? 2 : rssi >= 10 ? 1 : 0;
    for (int i = 0; i < 4; i++) {
        int h = 4 + i * 3;
        gfx_fill(s, x + i * 6, y + 14 - h, 4, h, i < bars ? UI_ACCENT : UI_BORDER);
    }
}

/* a small padlock: a shackle outline over a filled body */
static void draw_lock_icon(struct surface *s, int x, int y)
{
    gfx_rrect_outline(s, x + 2, y, 7, 6, 3, UI_DIM, 255);
    gfx_rrect(s, x, y + 4, 11, 8, 2, UI_DIM, 255);
}

static int wifi_security_of(const char *ssid)
{
    for (int i = 0; i < wifi_nbss; i++)
        if (!strcmp(wifi_bsses[i].ssid, ssid))
            return wifi_bsses[i].security;
    return -1;
}

static void wifi_refresh_results(void)
{
    int n = wifi(WIFI_RESULTS, wifi_bsses, 32);
    wifi_nbss = n > 0 ? n : 0;
    for (int i = 1; i < wifi_nbss; i++) {          /* insertion sort, strongest signal first */
        struct wifi_bss key = wifi_bsses[i];
        int j = i - 1;
        while (j >= 0 && wifi_bsses[j].rssi < key.rssi) {
            wifi_bsses[j + 1] = wifi_bsses[j];
            j--;
        }
        wifi_bsses[j + 1] = key;
    }
}

/* like ui_textbox, but draws asterisks in place of the real characters */
static bool password_field(struct ui *ui, int id, struct rect r, char *buf, int cap)
{
    struct surface *s = &ui->win->s;
    bool enter = ui_textbox(ui, id, r, buf, cap, "Password");
    gfx_rrect(s, r.x, r.y, r.w, r.h, 6, UI_FIELD, 255);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, 6, ui->focus == id ? UI_ACCENT : UI_BORDER, 255);
    int ty = r.y + (r.h - font_ui.line_h) / 2;
    if (buf[0]) {
        char mask[64];
        int len = (int)strlen(buf);
        if (len > (int)sizeof(mask) - 1)
            len = (int)sizeof(mask) - 1;
        memset(mask, '*', (size_t)len);
        mask[len] = 0;
        text_draw(s, r.x + 10, ty, &font_ui, mask, UI_TEXT);
    } else if (ui->focus != id) {
        text_draw(s, r.x + 10, ty, &font_ui, "Password", UI_DIM);
    }
    return enter;
}

static void draw_wifi(struct ui *ui, struct rect area)
{
    struct surface *s = &ui->win->s;
    text_draw(s, area.x, area.y, &font_title, "Wi-Fi", UI_TEXT);

    struct wifi_status st;
    memset(&st, 0, sizeof st);
    wifi(WIFI_STATUS, &st, 1);
    int y = area.y + 36;

#ifdef WIFI_FAKE
    st.state = WIFI_S_IDLE;
    strcpy(st.message, "idle");
    static const struct wifi_bss fake[] = {
        { "HomeNet",   {0}, 6,  -35, WIFI_WPA2 },
        { "CafeGuest", {0}, 11, -60, WIFI_OPEN },
        { "Neighbor5G",{0}, 40, -78, WIFI_UNSUPPORTED },
        { "LongNameOfANetworkThatIsPrettyLongIndeed", {0}, 1, -50, WIFI_WPA2 },
    };
    memcpy(wifi_bsses, fake, sizeof fake);
    wifi_nbss = (int)(sizeof fake / sizeof fake[0]);
#endif

    if (st.state == WIFI_S_NONE) {
        struct rect card = { area.x, y, 480, 50 };
        ui_panel(s, card);
        text_draw(s, card.x + 16, card.y + (card.h - font_ui.line_h) / 2, &font_ui,
                  "No Wi-Fi card found (Atheros AR9285 only)", UI_DIM);
        return;
    }

    char line[128];
    if (st.state == WIFI_S_CONNECTED)
        snprintf(line, sizeof(line), "Connected to %s (channel %u, %u Mbit/s)",
                 st.ssid, st.channel, st.rate_kbps / 1000);
    else if (st.state == WIFI_S_SCANNING)
        snprintf(line, sizeof(line), "Scanning...");
    else
        snprintf(line, sizeof(line), "%s", st.message[0] ? st.message : "Not connected");
    text_draw(s, area.x, y, &font_ui, line, st.state == WIFI_S_CONNECTED ? UI_GOOD : UI_TEXT);
    y += 30;

    bool scanning = st.state == WIFI_S_SCANNING;
    bool connecting = st.state == WIFI_S_CONNECTING;
    struct rect scan_btn = { area.x, y, 110, 32 };
    if (ui_button(ui, 500, scan_btn, scanning ? "Scanning..." : "Scan", true) && !scanning)
        wifi(WIFI_SCAN, NULL, 0);
    if (st.state == WIFI_S_CONNECTED) {
        struct rect disc_btn = { scan_btn.x + scan_btn.w + 10, y, 120, 32 };
        if (ui_button(ui, 501, disc_btn, "Disconnect", false)) {
            wifi(WIFI_DISCONNECT, NULL, 0);
            wifi_sel_ssid[0] = 0;
        }
    }
    y += 44;

#ifndef WIFI_FAKE
    if (!scanning)
        wifi_refresh_results();
#endif

    int list_top = y;
    int rows_shown = 0;
    for (int i = 0; i < wifi_nbss && y + 34 <= area.y + area.h - 90; i++, rows_shown++) {
        struct wifi_bss *b = &wifi_bsses[i];
        struct rect r = { area.x, y, 460, 32 };
        bool sel = !strcmp(wifi_sel_ssid, b->ssid);
        bool is_current = st.state == WIFI_S_CONNECTED && !strcmp(st.ssid, b->ssid);
        if (ui_row(ui, 600 + i, r, sel)) {
            if (strcmp(wifi_sel_ssid, b->ssid) != 0) {
                snprintf(wifi_sel_ssid, sizeof(wifi_sel_ssid), "%s", b->ssid);
                wifi_password[0] = 0;
            } else {
                wifi_sel_ssid[0] = 0;
            }
        }
        draw_signal_bars(s, r.x + 6, r.y + 9, b->rssi);
        if (b->security != WIFI_OPEN)
            draw_lock_icon(s, r.x + 34, r.y + 9);
        text_draw(s, r.x + 56, r.y + (r.h - font_ui.line_h) / 2, &font_ui, b->ssid, UI_TEXT);
        if (is_current)
            text_draw(s, r.x + r.w - 90, r.y + (r.h - font_ui.line_h) / 2, &font_ui, "Connected", UI_GOOD);
        y += 36;
    }
    if (wifi_nbss == 0 && !scanning) {
        text_draw(s, area.x, list_top + 8, &font_ui, "No networks found -- press Scan.", UI_DIM);
        y = list_top + 32;
    }

    if (wifi_sel_ssid[0]) {
        int sec = wifi_security_of(wifi_sel_ssid);
        bool is_current = st.state == WIFI_S_CONNECTED && !strcmp(st.ssid, wifi_sel_ssid);
        if (sec >= 0 && !is_current) {
            struct rect card = { area.x, y + 4, 460, sec == WIFI_OPEN ? 50 : 96 };
            ui_panel(s, card);
            text_draw(s, card.x + 16, card.y + 14, &font_ui, wifi_sel_ssid, UI_TEXT);
            struct rect connect_btn;
            if (sec != WIFI_OPEN) {
                struct rect pw = { card.x + 16, card.y + 40, 260, 32 };
                password_field(ui, 700, pw, wifi_password, sizeof(wifi_password));
                connect_btn = (struct rect){ pw.x, pw.y + 44, 120, 32 };
            } else {
                connect_btn = (struct rect){ card.x + 16, card.y + 40, 120, 32 };
            }
            if (!connecting && ui_button(ui, 701, connect_btn, "Connect", true)) {
                struct wifi_connect c;
                memset(&c, 0, sizeof(c));
                snprintf(c.ssid, sizeof(c.ssid), "%s", wifi_sel_ssid);
                if (sec != WIFI_OPEN)
                    snprintf(c.passphrase, sizeof(c.passphrase), "%s", wifi_password);
                if (wifi(WIFI_CONNECT, &c, 0) == 0)
                    wifi_save_saved(c.ssid, c.passphrase);
            }
        }
    }
    (void)rows_shown;
}

static void draw_about(struct ui *ui, struct rect area)
{
    struct surface *s = &ui->win->s;
    text_draw(s, area.x, area.y, &font_title, "About", UI_TEXT);
    struct rect card = { area.x, area.y + 48, 480, 230 };
    ui_panel(s, card);
    int x = card.x + 20, y = card.y + 16;
    const struct image *logo = &icons[ICON_LOGO][ICON_48];
    gfx_image(s, x, y, logo, 255);
    text_draw(s, x + logo->w + 14, y + (logo->h - font_large.line_h) / 2, &font_large, "Monis", UI_TEXT);
    y += logo->h + 18;

    struct utsname u;
    char line[128];
    if (uname(&u) >= 0) {
        snprintf(line, sizeof(line), "System: %s %s", u.sysname, u.release);
        text_draw(s, x, y, &font_ui, line, UI_TEXT);
        y += 22;
        snprintf(line, sizeof(line), "Version: %s", u.version);
        text_draw(s, x, y, &font_ui, line, UI_DIM);
        y += 22;
        snprintf(line, sizeof(line), "Machine: %s", u.machine);
        text_draw(s, x, y, &font_ui, line, UI_DIM);
        y += 26;
    }

    struct sysinfo info;
    if (sysinfo(&info) >= 0) {
        snprintf(line, sizeof(line), "Memory: %llu MiB free of %llu MiB",
                 (unsigned long long)(info.free_ram / (1024 * 1024)),
                 (unsigned long long)(info.total_ram / (1024 * 1024)));
        text_draw(s, x, y, &font_ui, line, UI_TEXT);
        y += 22;
        snprintf(line, sizeof(line), "Screen: %u x %u", info.screen_w, info.screen_h);
        text_draw(s, x, y, &font_ui, line, UI_TEXT);
        y += 22;
    }
}

static void draw(struct ui *ui)
{
    struct surface *s = &ui->win->s;
    gfx_fill(s, 0, 0, s->w, s->h, UI_BG);
    draw_sidebar(ui);
    struct rect area = { 200 + 16, 16, s->w - 200 - 32, s->h - 32 };
    switch (cur_page) {
    case PAGE_APPEARANCE: draw_appearance(ui, area); break;
    case PAGE_KEYBOARD:   draw_keyboard(ui, area); break;
    case PAGE_STORAGE:    draw_storage(ui, area); break;
    case PAGE_WIFI:       draw_wifi(ui, area); break;
    case PAGE_ABOUT:      draw_about(ui, area); break;
    }
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--apply") == 0)
        return apply_only();

    load_settings();

    struct window w;
    struct ui ui = { 0 };
    if (win_open(&w, "Settings", 720, 440, ICON_SETTINGS, 0) < 0)
        return 1;
    ui.win = &w;
    draw(&ui);
    ui_end(&ui);
    win_present(&w);

    for (;;) {
        struct win_event ev;
        int r = win_wait(&w, &ev, cur_page == PAGE_WIFI ? 500 : 1000);
        if (r < 0)
            break;
        if (r > 0) {
            if (ev.type == WEV_CLOSE)
                break;
            ui_feed(&ui, &ev);
        }
        draw(&ui);
        ui_end(&ui);
        win_present(&w);
    }
    win_close(&w);
    return 0;
}
