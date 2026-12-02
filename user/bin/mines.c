/* user/bin/mines.c - Mines, a minesweeper-style puzzle in the Rail look.
 * Intermediate by default (1/2/3 pick another level, N starts over), a safe first click,
 * flags, chording, score = 10 per safe cell (+500 for a win), per level best time and high
 * score in /home/.games/mines (6 integers: 3 times, then 3 scores), keyboard play, a "?"
 * button with a How to play card. Redraws only on events (0% CPU when idle). */
#include "games.h"

#define MAXC 30
#define MAXR 16
#define MARGIN   24
#define HDR_H    32                       /* header row: score pill and the "?" button */
#define BOARD_Y  (MARGIN + HDR_H + 16)    /* 72 */
#define FOOT_H   60                       /* 16 gap + 20 text + 24 margin */
#define DESIGN_W 496                      /* 16 x 28 + 2 x 24 */
#define DESIGN_H 580                      /* 72 + 448 + 60 */
#define WIN_BONUS 500
#define PTS_CELL  10

static const struct { const char *name; int cols, rows, mines; } LEVELS[3] = {
    { "Beginner", 9, 9, 10 }, { "Intermediate", 16, 16, 40 }, { "Expert", 30, 16, 99 },
};

enum { ST_READY, ST_PLAY, ST_WON, ST_LOST };

static struct window win;
static int level, cols, rows, nmines;
static uint8_t mine[MAXC * MAXR], rev[MAXC * MAXR], flag[MAXC * MAXR], adj[MAXC * MAXR];
static int state, flags_n, revealed_n, boom = -1;
static int64_t t_start, t_end;
static int best[3];                       /* seconds, 0 = none yet */
static int hs[3];                         /* high scores per level */
static int hs_file[6];                    /* best[0..2], hs[0..2] as stored */
static bool help_open;
static bool new_best;
static int mx = -1, my = -1, cursor_cur = -1;
static int kx, ky;
static bool kb_mode;
static int r_flag_cell = -1;              /* the cell the last right press flagged (undone if it becomes a chord) */

/* ---- geometry ---- */
static int cell_px(void)
{
    int aw = win.s.w - 2 * MARGIN, ah = win.s.h - BOARD_Y - FOOT_H;
    return g_clamp(g_min(aw / cols, ah / rows), 14, 44);
}
static struct rect board_rect(void)
{
    int c = cell_px();
    int bw = c * cols, bh = c * rows;
    int ah = win.s.h - BOARD_Y - FOOT_H;
    return (struct rect){ (win.s.w - bw) / 2, BOARD_Y + (ah - bh) / 2, bw, bh };
}
static struct rect cell_rect(int cx, int cy)
{
    struct rect b = board_rect();
    int c = cell_px();
    return (struct rect){ b.x + cx * c, b.y + cy * c, c, c };
}
static int cell_at(int px, int py)           /* index or -1 */
{
    struct rect b = board_rect();
    int c = cell_px();
    if (px < b.x || py < b.y || px >= b.x + b.w || py >= b.y + b.h)
        return -1;
    return ((py - b.y) / c) * cols + (px - b.x) / c;
}
static struct rect help_btn(void)  { return (struct rect){ win.s.w - MARGIN - 28, MARGIN + (HDR_H - 28) / 2, 28, 28 }; }
static struct rect score_pill(void) { return (struct rect){ (win.s.w - 150) / 2, MARGIN, 150, HDR_H }; }
static struct rect help_card(void)
{
    int w = g_min(420, win.s.w - 2 * MARGIN), h = 316;
    return (struct rect){ (win.s.w - w) / 2, (win.s.h - h) / 2, w, h };
}

/* ---- game logic ---- */
static int seconds(void)
{
    if (state == ST_READY)
        return 0;
    int64_t e = state == ST_PLAY ? uptime_ms() : t_end;
    int sec = (int)((e - t_start) / 1000);
    return sec > 999 ? 999 : sec;
}

static int cur_score(void) { return revealed_n * PTS_CELL + (state == ST_WON ? WIN_BONUS : 0); }

static void save_best(void)
{
    for (int i = 0; i < 3; i++) { hs_file[i] = best[i]; hs_file[3 + i] = hs[i]; }
    games_save("mines", hs_file, 6);
}

static void record_score(void)
{
    if (cur_score() > hs[level]) {
        hs[level] = cur_score();
        save_best();
    }
}

static void new_game(int lv)
{
    level = lv;
    cols = LEVELS[lv].cols; rows = LEVELS[lv].rows; nmines = LEVELS[lv].mines;
    memset(mine, 0, sizeof mine); memset(rev, 0, sizeof rev);
    memset(flag, 0, sizeof flag); memset(adj, 0, sizeof adj);
    state = ST_READY; flags_n = 0; revealed_n = 0; boom = -1; new_best = false;
    r_flag_cell = -1;
    kx = g_min(kx, cols - 1); ky = g_min(ky, rows - 1);
}

static void place_mines(int safe)
{
    int sx = safe % cols, sy = safe / cols;
    int placed = 0;
    while (placed < nmines) {
        int i = (int)(g_rand() % (uint32_t)(cols * rows));
        int ix = i % cols, iy = i / cols;
        if (mine[i] || (abs(ix - sx) <= 1 && abs(iy - sy) <= 1))
            continue;
        mine[i] = 1;
        placed++;
    }
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++) {
            int n = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    int nx = x + dx, ny = y + dy;
                    if ((dx || dy) && nx >= 0 && ny >= 0 && nx < cols && ny < rows)
                        n += mine[ny * cols + nx];
                }
            adj[y * cols + x] = (uint8_t)n;
        }
}

static void lose(int hit)
{
    state = ST_LOST;
    t_end = uptime_ms();
    boom = hit;
    record_score();
    game_sound(SND_LOSE);
}

static void win_game(void)
{
    state = ST_WON;
    t_end = uptime_ms();
    for (int i = 0; i < cols * rows; i++)
        if (mine[i] && !flag[i]) { flag[i] = 1; flags_n++; }
    int sec = seconds();
    if (sec < 1) sec = 1;
    if (!best[level] || sec < best[level]) {
        best[level] = sec;
        new_best = true;
        save_best();
    }
    record_score();
    game_sound(SND_WIN);
}

/* reveal one cell and flood-fill zeros; returns false when a mine was hit */
static bool reveal_cell(int start)
{
    if (flag[start] || rev[start])
        return true;
    if (mine[start]) {
        rev[start] = 1;
        lose(start);
        return false;
    }
    static int stack[MAXC * MAXR];
    int sp = 0;
    stack[sp++] = start;
    rev[start] = 1;
    revealed_n++;
    while (sp) {
        int i = stack[--sp];
        if (adj[i])
            continue;
        int x = i % cols, y = i / cols;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                int nx = x + dx, ny = y + dy;
                if (nx < 0 || ny < 0 || nx >= cols || ny >= rows)
                    continue;
                int j = ny * cols + nx;
                if (rev[j] || flag[j] || mine[j])
                    continue;
                rev[j] = 1;
                revealed_n++;
                stack[sp++] = j;
            }
    }
    return true;
}

static void do_reveal(int i)
{
    if (state == ST_WON || state == ST_LOST || i < 0 || flag[i] || rev[i])
        return;
    if (state == ST_READY) {
        place_mines(i);
        state = ST_PLAY;
        t_start = uptime_ms();
    }
    game_sound(SND_REVEAL);
    if (reveal_cell(i) && revealed_n == cols * rows - nmines)
        win_game();
}

static void do_flag(int i)
{
    if (state == ST_WON || state == ST_LOST || i < 0 || rev[i])
        return;
    flag[i] ^= 1;
    flags_n += flag[i] ? 1 : -1;
    game_sound(SND_FLAG);
}

static void do_chord(int i)
{
    if (state != ST_PLAY || i < 0 || !rev[i] || !adj[i])
        return;
    int x = i % cols, y = i / cols, f = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int nx = x + dx, ny = y + dy;
            if ((dx || dy) && nx >= 0 && ny >= 0 && nx < cols && ny < rows)
                f += flag[ny * cols + nx];
        }
    if (f != adj[i])
        return;
    game_sound(SND_REVEAL);
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++) {
            int nx = x + dx, ny = y + dy;
            if ((dx || dy) && nx >= 0 && ny >= 0 && nx < cols && ny < rows)
                if (!reveal_cell(ny * cols + nx))
                    return;
        }
    if (state == ST_PLAY && revealed_n == cols * rows - nmines)
        win_game();
}

/* ---- input ---- */
static void on_key(int key, uint32_t mods)
{
    int k = (key >= 'A' && key <= 'Z') ? key + 32 : key;
    int i = ky * cols + kx;
    kb_mode = true;
    if (help_open) {                               /* the card swallows input; Esc (or any click) closes it */
        if (key == 27)
            help_open = false;
        return;
    }
    switch (key) {
    case WK_LEFT:  kx = g_max(0, kx - 1); return;
    case WK_RIGHT: kx = g_min(cols - 1, kx + 1); return;
    case WK_UP:    ky = g_max(0, ky - 1); return;
    case WK_DOWN:  ky = g_min(rows - 1, ky + 1); return;
    case ' ': case '\n': case '\r':
        if (rev[i]) do_chord(i); else do_reveal(i);
        return;
    case WK_F2: new_game(level); return;
    case 27: return;
    case '?': help_open = true; return;
    }
    switch (k) {
    case 'f': do_flag(i); break;
    case 'c': do_chord(i); break;
    case 'r': case 'n': new_game(level); break;     /* silent shortcuts, listed in the help card */
    case '1': new_game(0); break;
    case '2': new_game(1); break;
    case '3': new_game(2); break;
#ifdef GAMES_DEBUG
    case 'x':   /* debug: force a win */
        if (state == ST_READY) { place_mines(0); state = ST_PLAY; t_start = uptime_ms() - 41000; }
        for (int j = 0; j < cols * rows; j++) if (!mine[j] && !rev[j]) { rev[j] = 1; revealed_n++; }
        win_game();
        break;
    case 'b':   /* debug: force a loss */
        if (state == ST_READY) { place_mines(0); state = ST_PLAY; t_start = uptime_ms() - 17000; }
        for (int j = 0; j < cols * rows; j++) if (mine[j]) { lose(j); break; }
        break;
#endif
    }
    (void)mods;
}

static void on_event(const struct win_event *ev)
{
    switch (ev->type) {
    case WEV_MOUSE_MOVE:
        mx = ev->x; my = ev->y;
        kb_mode = false;
        break;
    case WEV_MOUSE_DOWN: {
        mx = ev->x; my = ev->y;
        kb_mode = false;
        if (help_open) {
            help_open = false;
            break;
        }
        if (g_in(help_btn(), mx, my)) {
            help_open = true;
            break;
        }
        int c = cell_at(mx, my);
        if (c < 0)
            break;
        if (state == ST_WON || state == ST_LOST) {     /* a click after the game ends starts a fresh one */
            new_game(level);
            break;
        }
        kx = c % cols; ky = c / cols;
        if (ev->buttons & 2) {                 /* both buttons: chord */
            if (r_flag_cell == c) { do_flag(c); r_flag_cell = -1; }
            do_chord(c);
        } else if (rev[c]) {
            /* a plain click on a number does nothing; chord with both buttons or middle click */
        } else {
            do_reveal(c);
        }
        break;
    }
    case WEV_CONTEXT: {
        mx = ev->x; my = ev->y;
        kb_mode = false;
        if (help_open) { help_open = false; break; }
        int c = cell_at(mx, my);
        if (c < 0)
            break;
        kx = c % cols; ky = c / cols;
        if (ev->buttons & 1) {                 /* left already held: chord */
            do_chord(c);
        } else {
            r_flag_cell = rev[c] ? -1 : c;
            do_flag(c);
        }
        break;
    }
    case WEV_MIDDLE:
        mx = ev->x; my = ev->y;
        kb_mode = false;
        if (help_open) { help_open = false; break; }
        do_chord(cell_at(mx, my));
        break;
    case WEV_KEY:
        on_key(ev->key, ev->mods);
        break;
    }
}

/* ---- drawing ---- */
static const uint32_t NUMCOL[9] = {
    0, 0x60A5FA, 0x4ADE80, 0xF2706B, 0xA78BFA, 0xF5A524, 0x34D399, 0xC9CBD0, 0x8C8F97,
};

static void draw_flag(struct surface *s, struct rect r)
{
    int c = r.w;
    float px = r.x + c * 0.42f, top = r.y + c * 0.2f;
    float tri[6] = { px, top, px + c * 0.34f, top + c * 0.15f, px, top + c * 0.3f };
    g_fill_poly(s, tri, 3, THEME_DANGER);
    gfx_line_aa(s, (int)px, (int)top, (int)px, r.y + c * 75 / 100, G_TEXT_HI, 255);
    gfx_fill(s, r.x + c * 32 / 100, r.y + c * 75 / 100, c * 28 / 100 + 1, 2, G_TEXT_HI);
}

static void draw_mine(struct surface *s, struct rect r, uint32_t col)
{
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2, rad = g_max(3, r.w * 24 / 100);
    gfx_circle_aa(s, cx, cy, rad, col, 255);
    for (int a = 0; a < 8; a++) {
        static const int ox[8] = { 100, 71, 0, -71, -100, -71, 0, 71 };
        static const int oy[8] = { 0, 71, 100, 71, 0, -71, -100, -71 };
        int r1 = rad + 1, r2 = rad + g_max(2, r.w / 9);
        gfx_line_aa(s, cx + ox[a] * r1 / 100, cy + oy[a] * r1 / 100, cx + ox[a] * r2 / 100, cy + oy[a] * r2 / 100, col, 255);
    }
    gfx_circle_aa(s, cx - rad / 3, cy - rad / 3, g_max(1, rad / 4), 0xFFFFFF, 160);
}

static void draw_help_btn(struct surface *s, struct rect r, bool hover)
{
    uint32_t bg = hover || help_open ? rgb_mix(G_RAISED, 0xFFFFFF, 16) : G_RAISED;
    gfx_rrect(s, r.x, r.y, r.w, r.h, r.h / 2, bg, 255);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, r.h / 2, help_open ? G_ACCENT : G_LINE, 255);
    text_draw_center(s, r, &font_ui_bold, "?", help_open ? G_ACCENT : G_TEXT);
}

static void draw_help(struct surface *s)
{
    gfx_blend(s, 0, 0, s->w, s->h, G_BG, 190);
    struct rect c = help_card();
    gfx_rrect(s, c.x, c.y, c.w, c.h, 12, G_RAISED, 255);
    gfx_rrect_outline(s, c.x, c.y, c.w, c.h, 12, G_LINE, 255);
    text_draw(s, c.x + 24, c.y + 20, &font_title, T("How to play"), G_TEXT_HI);
    text_draw_fit(s, c.x + 24, c.y + 50, c.w - 48, &font_ui, T("Open every safe cell without hitting a mine."), G_DIM);
    static const char *const rows_t[][2] = {
        { N_("Left click"), N_("Open a cell") },
        { N_("Right click"), N_("Place or remove a flag") },
        { N_("Middle click"), N_("Open around a satisfied number") },
        { N_("Both buttons"), N_("Same as middle click") },
        { "N", N_("New game") },
        { "1  2  3", N_("Beginner, Intermediate, Expert") },
        { N_("Esc or click"), N_("Close this card") },
    };
    int y = c.y + 84;
    for (int i = 0; i < 7; i++, y += 24) {
        text_draw(s, c.x + 24, y, &font_ui_bold, T(rows_t[i][0]), G_ACCENT);
        text_draw_fit(s, c.x + 24 + 112, y, c.w - 48 - 112, &font_ui, T(rows_t[i][1]), G_TEXT);
    }
    text_draw_fit(s, c.x + 24, c.y + c.h - 34, c.w - 48, &font_ui, T("10 points per safe cell, 500 for a win."), G_FAINT);
}

static void draw(void)
{
    struct surface *s = &win.s;
    gfx_fill(s, 0, 0, s->w, s->h, G_BG);

    /* score, styled like a button but not clickable */
    char buf[96];
    struct rect sp = score_pill();
    gfx_rrect(s, sp.x, sp.y, sp.w, sp.h, THEME_RADIUS_CONTROL, G_RAISED, 255);
    gfx_rrect_outline(s, sp.x, sp.y, sp.w, sp.h, THEME_RADIUS_CONTROL,
                      state == ST_WON ? THEME_OK : state == ST_LOST ? THEME_DANGER : G_LINE, 255);
    snprintf(buf, sizeof buf, T("Score: %d"), cur_score());
    text_draw_center(s, sp, &font_ui_bold, buf, G_TEXT_HI);
    draw_help_btn(s, help_btn(), g_in(help_btn(), mx, my));

    /* bottom text */
    snprintf(buf, sizeof buf, T("Your High Score: %d"), g_max(hs[level], cur_score()));
    text_draw_center(s, (struct rect){ 0, s->h - MARGIN - 20, s->w, 20 }, &font_ui, buf, G_DIM);

    /* board */
    struct rect b = board_rect();
    int c = cell_px();
    int hover = help_open ? -1 : cell_at(mx, my);
    int rad = g_max(2, c / 8);
    const struct font *nf = c >= 38 ? &font_section : c >= 24 ? &font_title : &font_ui_bold;
    gfx_rrect(s, b.x - 6, b.y - 6, b.w + 12, b.h + 12, 10, G_RAIL, 255);
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < cols; x++) {
            int i = y * cols + x;
            struct rect r = cell_rect(x, y);
            struct rect in = rect_inset(r, 1);
            bool over = state == ST_LOST || state == ST_WON;
            if (rev[i] || (over && mine[i] && !flag[i])) {
                uint32_t bg = (i == boom) ? rgb_mix(G_BG, THEME_DANGER, 130) : 0x131417;
                gfx_rrect(s, in.x, in.y, in.w, in.h, rad, bg, 255);
                if (mine[i]) {
                    draw_mine(s, in, i == boom ? THEME_TEXT_HI : G_DIM);
                } else if (adj[i]) {
                    char t[2] = { (char)('0' + adj[i]), 0 };
                    text_draw_center(s, in, nf, t, NUMCOL[adj[i]]);
                }
            } else {
                uint32_t top = 0x2F3138, bot = 0x25272D;
                if (i == hover && !over) { top = rgb_mix(top, 0xFFFFFF, 14); bot = rgb_mix(bot, 0xFFFFFF, 14); }
                gfx_rrect_ex(s, in.x, in.y, in.w, in.h, rad, top, bot, 255, CORNER_ALL);
                if (flag[i]) {
                    draw_flag(s, in);
                    if (state == ST_LOST && !mine[i]) {      /* wrong flag */
                        gfx_line_aa(s, in.x + 3, in.y + 3, in.x + in.w - 4, in.y + in.h - 4, THEME_DANGER, 255);
                        gfx_line_aa(s, in.x + in.w - 4, in.y + 3, in.x + 3, in.y + in.h - 4, THEME_DANGER, 255);
                    }
                }
            }
        }
    if (kb_mode && state != ST_WON && state != ST_LOST) {
        struct rect r = rect_inset(cell_rect(kx, ky), 0);
        gfx_rrect_outline(s, r.x, r.y, r.w, r.h, rad + 1, G_ACCENT, 255);
        gfx_rrect_outline(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, rad, G_ACCENT, 255);
    }

    if (help_open)
        draw_help(s);

    int shape = CURSOR_ARROW;
    if (g_in(help_btn(), mx, my) || (hover >= 0 && state != ST_WON && state != ST_LOST) || help_open)
        shape = CURSOR_HAND;
    g_cursor(&win, &cursor_cur, shape);
}

int main(void)
{
    if (win_open(&win, T("Mines"), DESIGN_W, DESIGN_H, ICON_MINES, WIN_RESIZABLE) < 0)
        return 0;
    g_min_size(&win, 480, 480);
    g_seed();
    games_load("mines", hs_file, 6);                /* old files hold only the 3 best times */
    for (int i = 0; i < 3; i++) { best[i] = hs_file[i]; hs[i] = hs_file[3 + i]; }
    new_game(1);                                    /* intermediate, always */
    for (;;) {
        draw();
        win_present(&win);
        if (!g_pump(&win, -1, on_event))
            return 0;
    }
}
