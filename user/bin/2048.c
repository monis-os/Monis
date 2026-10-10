/* user/bin/2048.c - 2048, the sliding-tile puzzle, in the Rail look.
 * Arrow keys / WASD or a mouse swipe; slide, merge and pop animations (~60 fps while
 * something moves, no wakeups otherwise); score, best score (/home/.games/2048), undo on Ctrl+Z / U (no button). */
#include "games.h"

#define N 4
#define MARGIN 24                         /* every outer margin */
#define HDR_Y  MARGIN                     /* header row y = 24..74 */
#define HDR_H  50
#define BOARD_Y (HDR_Y + HDR_H + 24)      /* 98 */
#define DESIGN_W 480
#define DESIGN_H 554                      /* 98 + 432 + 24 */
#define SLIDE_MS 110
#define POP_MS 110

static struct window win;
static int bd[N][N];                      /* exponent, 0 = empty */
static int prev_bd[N][N], prev_score;
static bool can_undo;
static int score, best;
static bool won, keep_going, over;

/* animation (purely visual; the model above is already final when a move starts) */
struct slide { int fr, fc, tr, tc, e; };
static struct slide slides[N * N];
static int nslides;
static uint8_t merged[N][N], spawned[N][N];
static int64_t anim_t0;
static bool anim_on;

static int mx = -1, my = -1, cursor_cur = -1;
static bool drag;
static int drag_x, drag_y;
static int saved_best = -1;

/* ---- geometry ---- */
static struct rect board_rect(void)
{
    int side = g_clamp(g_min(win.s.w - 2 * MARGIN, win.s.h - BOARD_Y - MARGIN), 160, 720);
    return (struct rect){ (win.s.w - side) / 2, BOARD_Y, side, side };
}
static int gap_px(struct rect b) { return g_clamp(b.w / 40, 5, 14); }
static int tile_px(struct rect b) { return (b.w - 5 * gap_px(b)) / N; }
static void tile_xy(struct rect b, int r, int c, int *x, int *y)
{
    int g = gap_px(b), t = tile_px(b);
    *x = b.x + g + c * (t + g);
    *y = b.y + g + r * (t + g);
}
/* header row: title, "New game" 14 px after it (78x39, centred in the row), SCORE and BEST pills at the right */
static struct rect new_rect(void)
{
    int x = MARGIN + text_width(&font_huge, "2048") + 14;
    return (struct rect){ x, HDR_Y + (HDR_H - 39) / 2, 78, 39 };
}
static struct rect best_rect(void)  { return (struct rect){ win.s.w - MARGIN - 100, HDR_Y, 100, HDR_H }; }
static struct rect score_rect(void) { return (struct rect){ win.s.w - MARGIN - 210, HDR_Y, 100, HDR_H }; }

/* ---- game logic ---- */
static void spawn(void)
{
    int fr[N * N], n = 0;
    for (int i = 0; i < N * N; i++)
        if (!bd[i / N][i % N])
            fr[n++] = i;
    if (!n)
        return;
    int i = fr[g_rand() % (uint32_t)n];
    bd[i / N][i % N] = (g_rand() % 10) ? 1 : 2;
    spawned[i / N][i % N] = 1;
}

static bool moves_left(void)
{
    for (int r = 0; r < N; r++)
        for (int c = 0; c < N; c++) {
            if (!bd[r][c])
                return true;
            if (c + 1 < N && bd[r][c] == bd[r][c + 1])
                return true;
            if (r + 1 < N && bd[r][c] == bd[r + 1][c])
                return true;
        }
    return false;
}

static void save_best(void)
{
    if (best != saved_best) {
        saved_best = best;
        games_save("2048", &best, 1);
    }
}

static void new_game(void)
{
    memset(bd, 0, sizeof bd);
    memset(merged, 0, sizeof merged);
    memset(spawned, 0, sizeof spawned);
    nslides = 0;
    score = 0; won = keep_going = over = false; can_undo = false; anim_on = false;
    spawn();
    spawn();
    anim_t0 = uptime_ms();
    anim_on = true;                      /* the two start tiles pop in */
}

static void line_pos(int dir, int i, int k, int *r, int *c)
{
    switch (dir) {
    case 0: *r = i; *c = k; break;               /* left  */
    case 1: *r = i; *c = N - 1 - k; break;       /* right */
    case 2: *r = k; *c = i; break;               /* up    */
    default: *r = N - 1 - k; *c = i; break;      /* down  */
    }
}

static bool do_move(int dir)
{
    if (over || (won && !keep_going))
        return false;
    int nb[N][N];
    memset(nb, 0, sizeof nb);
    struct slide sl[N * N];
    int ns = 0, gained = 0;
    uint8_t mg[N][N];
    memset(mg, 0, sizeof mg);
    for (int i = 0; i < N; i++) {
        int t = 0;                                   /* next free target index in this line */
        int last_e = 0, last_t = -1;
        bool last_merged = false;
        for (int k = 0; k < N; k++) {
            int r, c;
            line_pos(dir, i, k, &r, &c);
            int e = bd[r][c];
            if (!e)
                continue;
            int tr, tc;
            if (last_t >= 0 && last_e == e && !last_merged) {
                line_pos(dir, i, last_t, &tr, &tc);
                nb[tr][tc] = e + 1;
                mg[tr][tc] = 1;
                gained += 1 << (e + 1);
                last_merged = true;
                last_e = e + 1;
            } else {
                line_pos(dir, i, t, &tr, &tc);
                nb[tr][tc] = e;
                last_e = e; last_t = t; last_merged = false;
                t++;
            }
            sl[ns++] = (struct slide){ r, c, tr, tc, e };
        }
    }
    if (!memcmp(nb, bd, sizeof nb))
        return false;
    memcpy(prev_bd, bd, sizeof bd);
    prev_score = score;
    can_undo = true;
    memcpy(bd, nb, sizeof bd);
    memcpy(slides, sl, sizeof sl);
    nslides = ns;
    memcpy(merged, mg, sizeof merged);
    memset(spawned, 0, sizeof spawned);
    score += gained;
    if (score > best)
        best = score;
    spawn();
    if (!won)
        for (int r = 0; r < N; r++)
            for (int c = 0; c < N; c++)
                if (bd[r][c] >= 11)
                    won = true, keep_going = false;
    if (!moves_left())
        over = true;
    game_sound(gained ? SND_MERGE : SND_MOVE);
    anim_t0 = uptime_ms();
    anim_on = true;
    save_best();
    return true;
}

static void do_undo(void)
{
    if (!can_undo)
        return;
    memcpy(bd, prev_bd, sizeof bd);
    score = prev_score;
    can_undo = false;
    over = false;
    anim_on = false;
    nslides = 0;
    memset(merged, 0, sizeof merged);
    memset(spawned, 0, sizeof spawned);
}

/* ---- input ---- */
static void on_key(int key, uint32_t mods)
{
    int k = (key >= 'A' && key <= 'Z') ? key + 32 : key;
    if ((mods & MOD_CTRL) && (k == 'z' || key == 26)) { do_undo(); return; }
    switch (key) {
    case WK_LEFT:  do_move(0); return;
    case WK_RIGHT: do_move(1); return;
    case WK_UP:    do_move(2); return;
    case WK_DOWN:  do_move(3); return;
    case WK_F2:    new_game(); return;
    case '\n': case '\r':
        if (over) new_game(); else if (won && !keep_going) keep_going = true;
        return;
    }
    switch (k) {
    case 'a': do_move(0); break;
    case 'd': do_move(1); break;
    case 'w': do_move(2); break;
    case 's': do_move(3); break;
    case 'u': do_undo(); break;
    case 'n': new_game(); break;
#ifdef GAMES_DEBUG
    case 'x':   /* debug: reach 2048 */
        memset(bd, 0, sizeof bd);
        bd[0][0] = 11; bd[0][1] = 10; bd[1][1] = 9; bd[1][0] = 8; bd[2][0] = 7; bd[2][1] = 6; bd[3][0] = 5; bd[3][1] = 4;
        bd[0][2] = 3; bd[3][3] = 2; score = 21540; if (score > best) best = score;
        won = true; keep_going = false; anim_on = false; save_best();
        break;
#endif
    }
}

static struct rect over_btn(int n, int i)       /* i-th of n buttons in the overlay */
{
    struct rect b = board_rect();
    int w = 120, gapb = 12, total = n * w + (n - 1) * gapb;
    return (struct rect){ b.x + (b.w - total) / 2 + i * (w + gapb), b.y + b.h / 2 + 18, w, 34 };
}

static void on_event(const struct win_event *ev)
{
    switch (ev->type) {
    case WEV_MOUSE_MOVE:
        mx = ev->x; my = ev->y;
        if (drag && (ev->buttons & 1)) {
            int dx = mx - drag_x, dy = my - drag_y;
            int ax = abs(dx), ay = abs(dy);
            if (g_max(ax, ay) >= 28) {
                do_move(ax > ay ? (dx < 0 ? 0 : 1) : (dy < 0 ? 2 : 3));
                drag = false;
            }
        }
        break;
    case WEV_MOUSE_DOWN:
        mx = ev->x; my = ev->y;
        if (g_in(new_rect(), mx, my)) { new_game(); break; }
        if (over && g_in(over_btn(1, 0), mx, my)) { new_game(); break; }
        if (won && !keep_going) {
            if (g_in(over_btn(2, 0), mx, my)) { keep_going = true; break; }
            if (g_in(over_btn(2, 1), mx, my)) { new_game(); break; }
        }
        if (g_in(board_rect(), mx, my)) { drag = true; drag_x = mx; drag_y = my; }
        break;
    case WEV_MOUSE_UP:
        drag = false;
        break;
    case WEV_KEY:
        on_key(ev->key, ev->mods);
        break;
    }
}

/* ---- drawing ---- */
static uint32_t tile_col(int e)
{
    if (e > 11)
        return rgb_mix(THEME_ACCENT_HOVER, 0xFFFFFF, g_min(120, (e - 11) * 28));
    return rgb_mix(0x31333B, G_ACCENT, e * 23);
}

static void draw_tile(struct surface *s, struct rect b, int x, int y, int e, int scale /* permille */)
{
    int t = tile_px(b);
    int sz = t * scale / 1000;
    if (sz < 4)
        return;
    int ox = x + (t - sz) / 2, oy = y + (t - sz) / 2;
    uint32_t col = tile_col(e);
    if (e >= 11)
        gfx_shadow(s, ox, oy, sz, sz, 10, 14, 90);
    gfx_rrect(s, ox, oy, sz, sz, g_max(4, sz / 12), col, 255);
    char txt[16];
    snprintf(txt, sizeof txt, "%d", 1 << e);
    int digits = (int)strlen(txt);
    bool big = t >= 64;
    const struct font *f = digits <= 2 ? (big ? &font_large : &font_section)
                         : digits == 3 ? (big ? &font_section : &font_title)
                                       : (big ? &font_title : &font_ui_bold);
    text_draw_center(s, (struct rect){ ox, oy, sz, sz }, f, txt, e >= 7 ? THEME_ACCENT_INK : G_TEXT_HI);
}

static void draw_stat(struct surface *s, struct rect r, const char *label, int v)
{
    gfx_rrect(s, r.x, r.y, r.w, r.h, THEME_RADIUS_CONTROL, G_RAISED, 255);
    text_draw_center(s, (struct rect){ r.x, r.y + 7, r.w, 14 }, &font_caps, label, G_DIM);
    char buf[16];
    snprintf(buf, sizeof buf, "%d", v);
    text_draw_center(s, (struct rect){ r.x, r.y + 23, r.w, 22 }, &font_jbm15, buf, G_TEXT_HI);
}

static void draw(void)
{
    struct surface *s = &win.s;
    gfx_fill(s, 0, 0, s->w, s->h, G_BG);
    text_draw(s, MARGIN, HDR_Y + (HDR_H - font_huge.line_h) / 2, &font_huge, "2048", G_ACCENT);
    draw_stat(s, score_rect(), T("SCORE"), score);
    draw_stat(s, best_rect(), T("BEST"), best);
    g_button(s, new_rect(), T("New game"), g_in(new_rect(), mx, my), true, true);

    struct rect b = board_rect();
    gfx_rrect(s, b.x, b.y, b.w, b.h, 12, G_RAIL, 255);
    int t = tile_px(b);
    for (int r = 0; r < N; r++)
        for (int c = 0; c < N; c++) {
            int x, y;
            tile_xy(b, r, c, &x, &y);
            gfx_rrect(s, x, y, t, t, g_max(4, t / 12), G_RAISED, 255);
        }

    int64_t el = anim_on ? uptime_ms() - anim_t0 : 1 << 30;
    if (el >= SLIDE_MS + POP_MS)
        anim_on = false;
    if (anim_on && el < SLIDE_MS && nslides) {
        int p = g_ease((int)(el * 1000 / SLIDE_MS));
        for (int i = 0; i < nslides; i++) {
            int x0, y0, x1, y1;
            tile_xy(b, slides[i].fr, slides[i].fc, &x0, &y0);
            tile_xy(b, slides[i].tr, slides[i].tc, &x1, &y1);
            draw_tile(s, b, x0 + (x1 - x0) * p / 1000, y0 + (y1 - y0) * p / 1000, slides[i].e, 1000);
        }
    } else {
        int pe = anim_on ? (int)((el - SLIDE_MS > 0 ? el - SLIDE_MS : 0) * 1000 / POP_MS) : 1000;
        if (!nslides && anim_on)
            pe = (int)(el * 1000 / POP_MS);
        for (int r = 0; r < N; r++)
            for (int c = 0; c < N; c++) {
                if (!bd[r][c])
                    continue;
                int x, y, sc = 1000;
                tile_xy(b, r, c, &x, &y);
                if (anim_on && pe < 1000) {
                    if (spawned[r][c])
                        sc = 200 + 800 * g_ease(pe) / 1000;
                    else if (merged[r][c])
                        sc = 1000 + 140 * (pe < 500 ? pe : 1000 - pe) / 500;
                }
                draw_tile(s, b, x, y, bd[r][c], sc);
            }
    }

    if (over || (won && !keep_going)) {
        gfx_rrect(s, b.x, b.y, b.w, b.h, 12, G_BG, 200);
        const char *msg = over ? T("No moves left") : T("You made 2048");
        text_draw_center(s, (struct rect){ b.x, b.y + b.h / 2 - 50, b.w, 36 }, &font_large, msg,
                         over ? G_TEXT_HI : G_ACCENT);
        char buf[48];
        snprintf(buf, sizeof buf, T("Score %d"), score);
        text_draw_center(s, (struct rect){ b.x, b.y + b.h / 2 - 14, b.w, 20 }, &font_ui, buf, G_DIM);
        if (over) {
            g_button(s, over_btn(1, 0), T("Try again"), g_in(over_btn(1, 0), mx, my), true, true);
        } else {
            g_button(s, over_btn(2, 0), T("Keep going"), g_in(over_btn(2, 0), mx, my), true, true);
            g_button(s, over_btn(2, 1), T("New game"), g_in(over_btn(2, 1), mx, my), false, true);
        }
    }

    int shape = CURSOR_ARROW;
    if (g_in(new_rect(), mx, my))
        shape = CURSOR_HAND;
    g_cursor(&win, &cursor_cur, shape);
}

int main(void)
{
    if (win_open(&win, "2048", DESIGN_W, DESIGN_H, ICON_TILES2048, WIN_RESIZABLE) < 0)
        return 0;
    g_min_size(&win, 440, 520);
    g_seed();
    games_load("2048", &best, 1);
    saved_best = best;
    new_game();
    for (;;) {
        draw();
        win_present(&win);
        if (!g_pump(&win, anim_on ? 16 : -1, on_event))
            return 0;
    }
}
