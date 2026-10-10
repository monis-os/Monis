/* user/bin/solitaire.c - Klondike Solitaire in the Rail look.
 * Procedural cards (rounded rects, Inter ranks, vector suit shapes), draw 1 or draw 3,
 * drag and drop of cards and stacks, double-click / right-click to the foundations,
 * auto-complete, undo, a short win animation. Redraws only on events, on the one-second
 * timer tick while a game is running, and while an animation plays (0% CPU when idle). */
#include "games.h"

#define HDR_H 52
#define HMAX 200
#define NPILES 13

struct card { uint8_t id, up; };                /* id = suit * 13 + rank, rank 0 = ace */
struct pile { struct card c[52]; int n; };
struct game { struct pile p[NPILES]; int moves; };
enum { P_STOCK, P_WASTE, P_F0, P_F1, P_F2, P_F3, P_T0 };   /* P_T0..P_T0+6 are the tableau */
#define P_F(i) (P_F0 + (i))
#define P_T(i) (P_T0 + (i))
#define IS_F(p) ((p) >= P_F0 && (p) < P_F0 + 4)
#define IS_T(p) ((p) >= P_T0)

enum { PH_PLAY, PH_FLY, PH_WON };

static struct window win;
static struct game g;
static struct game hist[HMAX];
static int nhist;
static int draw_n = 1;
static int phase = PH_PLAY;
static int64_t t_start, t_end;                  /* t_start 0 = not started */
static int stats[4];                            /* wins, best draw-1 s, best draw-3 s, games started */
static bool new_best;
static int mx = -1, my = -1, cursor_cur = -1;

/* drag state */
static bool pend, dragging;
static int d_src, d_idx, d_n, d_ox, d_oy, d_x0, d_y0;
/* double click */
static int64_t lc_t;
static int lc_pile = -1, lc_idx = -1;
/* auto-complete */
static bool auto_on;
static int64_t next_auto;
/* win animation */
struct fly { float x, y, vx, vy; int id; bool on; };
static struct fly fly[52];
static int nlaunched, nfly_cards;
static int64_t fly_t0, next_launch, last_frame;
static bool fly_inited;

static struct { int cw, ch, gap, x0, ytop, ytab; } L;

/* ---- helpers ---- */
static int suit_of(int id) { return id / 13; }
static int rank_of(int id) { return id % 13; }
static bool red(int id) { int s = suit_of(id); return s == SUIT_HEART || s == SUIT_DIAMOND; }

static void relayout(void)
{
    int W = win.s.w, H = win.s.h;
    L.gap = g_clamp(W / 80, 6, 16);
    int cw = (W - 32 - 6 * L.gap) / 7;
    int chmax = (H - HDR_H - 24 - 2 * L.gap) * 10 / 32;
    cw = g_clamp(cw, 40, 130);
    if (cw * 14 / 10 > chmax)
        cw = chmax * 10 / 14;
    cw = g_max(cw, 36);
    L.cw = cw;
    L.ch = cw * 14 / 10;
    L.x0 = (W - (7 * cw + 6 * L.gap)) / 2;
    L.ytop = HDR_H + 12;
    L.ytab = L.ytop + L.ch + L.gap + 6;
}
static int colx(int i) { return L.x0 + i * (L.cw + L.gap); }

static int tab_ys(int col, int *ys)
{
    struct pile *p = &g.p[P_T(col)];
    int sd = L.ch * 15 / 100, su = L.ch * 29 / 100;
    int total = 0;
    for (int i = 0; i + 1 < p->n; i++)
        total += p->c[i].up ? su : sd;
    int avail = win.s.h - L.ytab - 10 - L.ch;
    int scale = 1000;
    if (total > avail && total > 0)
        scale = g_max(300, avail * 1000 / total);
    int y = L.ytab;
    for (int i = 0; i < p->n; i++) {
        ys[i] = y;
        y += g_max(6, (p->c[i].up ? su : sd) * scale / 1000);
    }
    return p->n;
}

static int fan_px(void) { return L.cw * 22 / 100; }
static int waste_vis(void) { int n = g.p[P_WASTE].n; return draw_n == 3 ? g_min(3, n) : g_min(1, n); }
static struct rect waste_card_rect(int k)       /* k-th visible card, 0 = lowest */
{
    return (struct rect){ colx(1) + k * fan_px(), L.ytop, L.cw, L.ch };
}
static struct rect slot_rect(int pile)
{
    if (pile == P_STOCK) return (struct rect){ colx(0), L.ytop, L.cw, L.ch };
    if (pile == P_WASTE) return (struct rect){ colx(1), L.ytop, L.cw, L.ch };
    if (IS_F(pile))      return (struct rect){ colx(3 + pile - P_F0), L.ytop, L.cw, L.ch };
    return (struct rect){ colx(pile - P_T0), L.ytab, L.cw, L.ch };
}
/* the rectangle where a card dropped on `pile` would land (the top card or the empty slot) */
static struct rect target_rect(int pile)
{
    if (IS_T(pile)) {
        int ys[52];
        int n = tab_ys(pile - P_T0, ys);
        struct rect r = slot_rect(pile);
        if (n)
            r.y = ys[n - 1];
        return r;
    }
    return slot_rect(pile);
}

static int found_total(void) { int t = 0; for (int i = 0; i < 4; i++) t += g.p[P_F(i)].n; return t; }

/* ---- rules ---- */
static bool can_place(const struct card *first, int count, int dst)
{
    if (IS_F(dst)) {
        if (count != 1)
            return false;
        const struct pile *p = &g.p[dst];
        if (!p->n)
            return rank_of(first->id) == 0;
        const struct card *t = &p->c[p->n - 1];
        return suit_of(t->id) == suit_of(first->id) && rank_of(first->id) == rank_of(t->id) + 1;
    }
    if (IS_T(dst)) {
        const struct pile *p = &g.p[dst];
        if (!p->n)
            return rank_of(first->id) == 12;
        const struct card *t = &p->c[p->n - 1];
        return t->up && red(t->id) != red(first->id) && rank_of(t->id) == rank_of(first->id) + 1;
    }
    return false;
}

static int found_target(const struct card *c)
{
    for (int f = 0; f < 4; f++)
        if (can_place(c, 1, P_F(f)))
            return P_F(f);
    return -1;
}

static bool auto_ready(void)
{
    if (g.p[P_STOCK].n || g.p[P_WASTE].n)
        return false;
    for (int c = 0; c < 7; c++)
        for (int i = 0; i < g.p[P_T(c)].n; i++)
            if (!g.p[P_T(c)].c[i].up)
                return false;
    return found_total() < 52;
}

static int seconds(void)
{
    if (!t_start)
        return 0;
    return (int)(((phase == PH_PLAY ? uptime_ms() : t_end) - t_start) / 1000);
}

static void push_hist(void)
{
    if (nhist == HMAX) {
        memmove(&hist[0], &hist[1], sizeof(hist[0]) * (HMAX - 1));
        nhist--;
    }
    hist[nhist++] = g;
}

static void save_stats(void) { games_save("solitaire", stats, 4); }

static void begin_win(void)
{
    phase = PH_FLY;
    auto_on = false;
    t_end = uptime_ms();
    int s = seconds();
    int slot = draw_n == 3 ? 2 : 1;
    stats[0]++;
    new_best = false;
    if (s > 0 && (!stats[slot] || s < stats[slot])) {
        stats[slot] = s;
        new_best = true;
    }
    save_stats();
    nlaunched = 0;
    fly_inited = false;
    memset(fly, 0, sizeof fly);
    game_sound(SND_WIN);
}

static void flip_top(int pile)
{
    struct pile *p = &g.p[pile];
    if (IS_T(pile) && p->n && !p->c[p->n - 1].up)
        p->c[p->n - 1].up = 1;
}

static void after_move(void)
{
    if (!t_start)
        t_start = uptime_ms();
    if (found_total() == 52) {
        begin_win();
        return;
    }
    if (!auto_on && auto_ready()) {
        auto_on = true;
        next_auto = uptime_ms() + 300;
    }
}

static void move_cards(int src, int idx, int n, int dst)
{
    push_hist();
    struct pile *s = &g.p[src], *d = &g.p[dst];
    for (int i = 0; i < n; i++)
        d->c[d->n++] = s->c[idx + i];
    s->n = idx;
    flip_top(src);
    g.moves++;
    game_sound(SND_MOVE);
    after_move();
}

static void stock_click(void)
{
    struct pile *st = &g.p[P_STOCK], *w = &g.p[P_WASTE];
    if (!st->n && !w->n)
        return;
    push_hist();
    if (st->n) {
        for (int k = 0; k < draw_n && st->n; k++) {
            struct card c = st->c[--st->n];
            c.up = 1;
            w->c[w->n++] = c;
        }
    } else {
        while (w->n) {
            struct card c = w->c[--w->n];
            c.up = 0;
            st->c[st->n++] = c;
        }
    }
    g.moves++;
    game_sound(SND_MOVE);
    if (!t_start)
        t_start = uptime_ms();
}

static void new_game(void)
{
    memset(&g, 0, sizeof g);
    int deck[52];
    for (int i = 0; i < 52; i++)
        deck[i] = i;
    for (int i = 51; i > 0; i--) {
        int j = (int)(g_rand() % (uint32_t)(i + 1));
        int t = deck[i]; deck[i] = deck[j]; deck[j] = t;
    }
    int k = 0;
    for (int c = 0; c < 7; c++)
        for (int i = 0; i <= c; i++) {
            struct pile *p = &g.p[P_T(c)];
            p->c[p->n++] = (struct card){ (uint8_t)deck[k++], (uint8_t)(i == c) };
        }
    while (k < 52) {
        struct pile *p = &g.p[P_STOCK];
        p->c[p->n++] = (struct card){ (uint8_t)deck[k++], 0 };
    }
    nhist = 0;
    t_start = t_end = 0;
    phase = PH_PLAY;
    auto_on = pend = dragging = false;
    lc_pile = -1;
    stats[3]++;
    save_stats();
}

static void do_undo(void)
{
    if (!nhist || phase != PH_PLAY)
        return;
    g = hist[--nhist];
    auto_on = false;
    pend = dragging = false;
}

static bool try_foundation(int src, int idx)
{
    struct pile *p = &g.p[src];
    if (IS_F(src) || idx != p->n - 1 || !p->c[idx].up)
        return false;
    int dst = found_target(&p->c[idx]);
    if (dst < 0)
        return false;
    move_cards(src, idx, 1, dst);
    return true;
}

/* ---- hit testing ---- */
struct hit { int pile, idx; };
static struct hit hit_test(int x, int y)
{
    struct hit h = { -1, -1 };
    if (g_in(slot_rect(P_STOCK), x, y)) { h.pile = P_STOCK; return h; }
    int v = waste_vis();
    for (int k = v - 1; k >= 0; k--)
        if (g_in(waste_card_rect(k), x, y)) {
            if (k == v - 1) { h.pile = P_WASTE; h.idx = g.p[P_WASTE].n - 1; }
            return h;
        }
    for (int f = 0; f < 4; f++)
        if (g_in(slot_rect(P_F(f)), x, y)) { h.pile = P_F(f); h.idx = g.p[P_F(f)].n - 1; return h; }
    for (int c = 0; c < 7; c++) {
        int ys[52];
        int n = tab_ys(c, ys);
        for (int i = n - 1; i >= 0; i--)
            if (g_in((struct rect){ colx(c), ys[i], L.cw, L.ch }, x, y)) {
                h.pile = P_T(c); h.idx = i;
                return h;
            }
        if (!n && g_in(slot_rect(P_T(c)), x, y)) { h.pile = P_T(c); return h; }
    }
    return h;
}

static int best_drop(void)
{
    struct rect dr = { mx - d_ox, my - d_oy, L.cw, L.ch };
    const struct card *first = &g.p[d_src].c[d_idx];
    int best = -1, besta = L.cw * L.ch / 8;
    for (int p = P_F0; p < NPILES; p++) {
        if (p == d_src || !can_place(first, d_n, p))
            continue;
        struct rect ov = rect_intersect(dr, target_rect(p));
        int a = ov.w > 0 && ov.h > 0 ? ov.w * ov.h : 0;
        if (a > besta) { besta = a; best = p; }
    }
    return best;
}

/* ---- input ---- */
static struct rect btn_new(void)  { return (struct rect){ 16, 11, 92, 30 }; }
static struct rect btn_undo(void) { return (struct rect){ 116, 11, 64, 30 }; }
static struct rect chip_draw(int i)
{
    int w1 = text_width(&font_ui, T("Draw 1")) + 24, w3 = text_width(&font_ui, T("Draw 3")) + 24;
    return i == 0 ? (struct rect){ 196, 11, w1, 30 } : (struct rect){ 196 + w1 + 4, 11, w3, 30 };
}
static struct rect win_btn(void)
{
    return (struct rect){ win.s.w / 2 - 70, win.s.h / 2 + 34, 140, 36 };
}

static void on_key(int key, uint32_t mods)
{
    int k = (key >= 'A' && key <= 'Z') ? key + 32 : key;
    if ((mods & MOD_CTRL) && (k == 'z' || key == 26)) { do_undo(); return; }
    if (phase == PH_FLY) { phase = PH_WON; return; }
    if (key == WK_F2) { new_game(); return; }
    if (key == 27) { pend = dragging = false; return; }
    switch (k) {
    case 'n': new_game(); break;
    case 'u': do_undo(); break;
    case 'd': draw_n = draw_n == 1 ? 3 : 1; new_game(); break;
    case ' ': if (phase == PH_PLAY) stock_click(); break;
    case 'a':
        if (phase == PH_PLAY && auto_ready()) { auto_on = true; next_auto = uptime_ms(); }
        break;
#ifdef GAMES_DEBUG
    case 'x':   /* debug: complete the foundations and win */
        for (int f = 0; f < 4; f++) {
            g.p[P_F(f)].n = 13;
            for (int r = 0; r < 13; r++)
                g.p[P_F(f)].c[r] = (struct card){ (uint8_t)(f * 13 + r), 1 };
        }
        for (int i = 0; i < NPILES; i++) if (!IS_F(i)) g.p[i].n = 0;
        if (!t_start) t_start = uptime_ms() - 214000;
        g.moves = 118;
        begin_win();
        break;
#endif
    }
}

static void on_event(const struct win_event *ev)
{
    relayout();
    switch (ev->type) {
    case WEV_MOUSE_MOVE:
        mx = ev->x; my = ev->y;
        if (pend && (ev->buttons & 1) && (abs(mx - d_x0) > 4 || abs(my - d_y0) > 4)) {
            pend = false;
            dragging = true;
        }
        break;
    case WEV_MOUSE_DOWN: {
        mx = ev->x; my = ev->y;
        if (my < HDR_H) {
            if (g_in(btn_new(), mx, my)) new_game();
            else if (g_in(btn_undo(), mx, my)) do_undo();
            else for (int i = 0; i < 2; i++)
                if (g_in(chip_draw(i), mx, my) && draw_n != (i ? 3 : 1)) { draw_n = i ? 3 : 1; new_game(); }
            break;
        }
        if (phase == PH_FLY) { phase = PH_WON; break; }
        if (phase == PH_WON) {
            if (g_in(win_btn(), mx, my)) new_game();
            break;
        }
        auto_on = false;
        struct hit h = hit_test(mx, my);
        if (h.pile == P_STOCK) { stock_click(); break; }
        if (h.pile < 0 || h.idx < 0 || !g.p[h.pile].c[h.idx].up)
            break;
        int64_t now = uptime_ms();
        if (lc_pile == h.pile && lc_idx == h.idx && now - lc_t < 450) {
            lc_pile = -1;
            if (try_foundation(h.pile, h.idx))
                break;
        }
        lc_pile = h.pile; lc_idx = h.idx; lc_t = now;
        struct rect cr;
        if (h.pile == P_WASTE) cr = waste_card_rect(waste_vis() - 1);
        else if (IS_T(h.pile)) { int ys[52]; tab_ys(h.pile - P_T0, ys); cr = (struct rect){ colx(h.pile - P_T0), ys[h.idx], L.cw, L.ch }; }
        else cr = slot_rect(h.pile);
        pend = true;
        d_src = h.pile; d_idx = h.idx; d_n = g.p[h.pile].n - h.idx;
        d_ox = mx - cr.x; d_oy = my - cr.y; d_x0 = mx; d_y0 = my;
        break;
    }
    case WEV_MOUSE_UP:
        mx = ev->x; my = ev->y;
        if (dragging) {
            int dst = best_drop();
            if (dst >= 0)
                move_cards(d_src, d_idx, d_n, dst);
        }
        pend = dragging = false;
        break;
    case WEV_CONTEXT: {
        mx = ev->x; my = ev->y;
        if (phase != PH_PLAY)
            break;
        struct hit h = hit_test(mx, my);
        if (h.pile >= 0 && h.idx >= 0 && !(h.pile == P_STOCK))
            try_foundation(h.pile, h.idx);
        break;
    }
    case WEV_KEY:
        on_key(ev->key, ev->mods);
        break;
    }
}

/* ---- drawing ---- */
static const char *RANKS[13] = { "A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K" };
#define COL_RED   0xD8454B
#define COL_BLACK 0x1E2026

static void draw_card(struct surface *s, int x, int y, int cw, int ch, int id, bool up, bool full, bool shadow)
{
    int r = g_clamp(cw / 10, 4, 10);
    if (shadow)
        gfx_rrect(s, x, y + 1, cw, ch, r, 0x000000, 70);
    if (!up) {
        gfx_rrect(s, x, y, cw, ch, r, 0x2B2E36, 255);
        gfx_rrect_outline(s, x, y, cw, ch, r, 0x3A3D46, 255);
        int in = g_max(4, cw / 9);
        gfx_rrect_outline(s, x + in, y + in, cw - 2 * in, ch - 2 * in, g_max(2, r - 2), G_ACCENT, 70);
        int cx = x + cw / 2, cy = y + ch / 2, orr = g_max(4, cw / 7);
        gfx_circle_aa(s, cx, cy, orr, G_ACCENT, 150);
        gfx_circle_aa(s, cx, cy, orr - 2, 0x2B2E36, 255);
        gfx_circle_aa(s, cx + orr * 7 / 10, cy - orr * 7 / 10, g_max(1, orr / 4), G_ACCENT, 230);
        return;
    }
    uint32_t ink = red(id) ? COL_RED : COL_BLACK;
    gfx_rrect(s, x, y, cw, ch, r, 0xF1F2F5, 255);
    gfx_rrect_outline(s, x, y, cw, ch, r, 0xD0D2D8, 255);
    const struct font *f = cw >= 76 ? &font_title : &font_ui_bold;
    const char *rk = RANKS[rank_of(id)];
    int tx = x + 6, ty = y + 4;
    int rw = text_width(f, rk);
    text_draw(s, tx, ty, f, rk, ink);
    int sr = g_max(4, f->line_h * 40 / 100);
    g_suit(s, suit_of(id), tx + rw + 4 + sr, ty + f->line_h / 2 + 1, sr, ink);
    if (full) {
        int br = cw * 26 / 100;
        g_suit(s, suit_of(id), x + cw / 2, y + ch * 62 / 100, br, ink);
    }
}

static void draw_slot(struct surface *s, struct rect r, int kind /* 0 plain, 1 ace, 2 king, 3 recycle */)
{
    int rad = g_clamp(r.w / 10, 4, 10);
    gfx_rrect(s, r.x, r.y, r.w, r.h, rad, G_RAIL, 255);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, rad, G_LINE, 255);
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (kind == 1)
        text_draw_center(s, r, r.w >= 76 ? &font_section : &font_title, "A", G_FAINT);
    else if (kind == 2)
        text_draw_center(s, r, r.w >= 76 ? &font_section : &font_title, "K", G_FAINT);
    else if (kind == 3) {
        int rr = g_max(6, r.w / 6);
        gfx_circle_aa(s, cx, cy, rr, G_FAINT, 255);
        gfx_circle_aa(s, cx, cy, rr - 2, G_RAIL, 255);
        gfx_fill(s, cx, cy - rr - 1, rr + 2, rr / 2 + 2, G_RAIL);
    }
}

static void draw_foundation(struct surface *s, int f)
{
    struct rect r = slot_rect(P_F(f));
    gfx_fill(s, r.x - 2, r.y - 2, r.w + 4, r.h + 6, G_BG);
    struct pile *p = &g.p[P_F(f)];
    if (!p->n)
        draw_slot(s, r, 1);
    else
        draw_card(s, r.x, r.y, r.w, r.h, p->c[p->n - 1].id, true, true, true);
}

static void fmt_time(char *buf, int n, int sec)
{
    snprintf(buf, (size_t)n, "%d:%02d", sec / 60, sec % 60);
}

static void draw(void)
{
    struct surface *s = &win.s;
    relayout();
    gfx_fill(s, 0, 0, s->w, s->h, G_BG);

    g_button(s, btn_new(), T("New game"), g_in(btn_new(), mx, my), false, true);
    g_button(s, btn_undo(), T("Undo"), g_in(btn_undo(), mx, my), false, nhist > 0 && phase == PH_PLAY);
    for (int i = 0; i < 2; i++)
        g_chip(s, chip_draw(i), i ? T("Draw 3") : T("Draw 1"), draw_n == (i ? 3 : 1), g_in(chip_draw(i), mx, my));
    char buf[40];
    fmt_time(buf, sizeof buf, seconds());
    int tw = text_width(&font_jbm13, buf);
    text_draw(s, s->w - 16 - tw, 19, &font_jbm13, buf, G_TEXT_HI);
    text_draw(s, s->w - 16 - tw - 8 - text_width(&font_caps, T("TIME")), 21, &font_caps, T("TIME"), G_DIM);
    int tx = s->w - 16 - tw - 8 - text_width(&font_caps, T("TIME")) - 28;
    snprintf(buf, sizeof buf, "%d", g.moves);
    int mw = text_width(&font_jbm13, buf);
    text_draw(s, tx - mw, 19, &font_jbm13, buf, G_TEXT_HI);
    text_draw(s, tx - mw - 8 - text_width(&font_caps, T("MOVES")), 21, &font_caps, T("MOVES"), G_DIM);

    /* stock and waste */
    struct pile *st = &g.p[P_STOCK], *w = &g.p[P_WASTE];
    if (st->n)
        draw_card(s, colx(0), L.ytop, L.cw, L.ch, st->c[st->n - 1].id, false, false, true);
    else
        draw_slot(s, slot_rect(P_STOCK), w->n ? 3 : 0);
    int skipw = (dragging && d_src == P_WASTE) ? 1 : 0;
    int v = waste_vis();
    if (!v)
        draw_slot(s, slot_rect(P_WASTE), 0);
    for (int k = 0; k < v - skipw; k++) {
        struct rect r = waste_card_rect(k);
        draw_card(s, r.x, r.y, L.cw, L.ch, w->c[w->n - v + k].id, true, k == v - 1 - skipw, true);
    }
    if (skipw && v == 1) {
        if (draw_n == 1 && w->n > 1)
            draw_card(s, colx(1), L.ytop, L.cw, L.ch, w->c[w->n - 2].id, true, true, true);
        else
            draw_slot(s, slot_rect(P_WASTE), 0);
    }
    for (int f = 0; f < 4; f++) {
        if (dragging && d_src == P_F(f)) {
            struct pile *p = &g.p[P_F(f)];
            struct rect r = slot_rect(P_F(f));
            if (p->n > 1) draw_card(s, r.x, r.y, r.w, r.h, p->c[p->n - 2].id, true, true, true);
            else draw_slot(s, r, 1);
        } else {
            draw_foundation(s, f);
        }
    }

    /* tableau */
    for (int c = 0; c < 7; c++) {
        struct pile *p = &g.p[P_T(c)];
        int ys[52];
        int n = tab_ys(c, ys);
        int lim = (dragging && d_src == P_T(c)) ? d_idx : n;
        if (!n || lim == 0)
            draw_slot(s, slot_rect(P_T(c)), 2);
        for (int i = 0; i < lim; i++)
            draw_card(s, colx(c), ys[i], L.cw, L.ch, p->c[i].id, p->c[i].up, i == n - 1, true);
    }

    int target = -1;
    if (dragging) {
        target = best_drop();
        if (target >= 0) {
            struct rect r = target_rect(target);
            int rad = g_clamp(L.cw / 10, 4, 10);
            gfx_rrect_outline(s, r.x - 1, r.y - 1, r.w + 2, r.h + 2, rad + 1, G_ACCENT, 255);
            gfx_rrect_outline(s, r.x, r.y, r.w, r.h, rad, G_ACCENT, 255);
        }
        int su = L.ch * 29 / 100;
        for (int k = 0; k < d_n; k++) {
            struct card *c = &g.p[d_src].c[d_idx + k];
            draw_card(s, mx - d_ox, my - d_oy + k * su, L.cw, L.ch, c->id, true, k == d_n - 1, true);
        }
    }

    if (phase == PH_WON) {
        gfx_blend(s, 0, HDR_H, s->w, s->h - HDR_H, G_BG, 190);
        struct rect pr = { s->w / 2 - 190, s->h / 2 - 96, 380, 196 };
        gfx_shadow(s, pr.x, pr.y, pr.w, pr.h, 12, THEME_SHADOW_SIZE_POPOVER, THEME_SHADOW_ALPHA_POPOVER);
        gfx_rrect(s, pr.x, pr.y, pr.w, pr.h, 12, THEME_SURFACE_OVERLAY, 255);
        gfx_rrect_outline(s, pr.x, pr.y, pr.w, pr.h, 12, G_LINE, 255);
        text_draw_center(s, (struct rect){ pr.x, pr.y + 18, pr.w, 36 }, &font_large, T("You won"), G_TEXT_HI);
        char t[16];
        fmt_time(t, sizeof t, seconds());
        snprintf(buf, sizeof buf, T("%d moves in %s"), g.moves, t);
        text_draw_center(s, (struct rect){ pr.x, pr.y + 62, pr.w, 20 }, &font_ui, buf, G_DIM);
        int bs = stats[draw_n == 3 ? 2 : 1];
        fmt_time(t, sizeof t, bs);
        snprintf(buf, sizeof buf, new_best ? T("New best time %s") : T("Best time %s"), t);
        text_draw_center(s, (struct rect){ pr.x, pr.y + 84, pr.w, 20 }, &font_ui_bold, buf, new_best ? G_ACCENT : G_DIM);
        g_button(s, win_btn(), T("New game"), g_in(win_btn(), mx, my), true, true);
    }

    int shape = CURSOR_ARROW;
    if (dragging) shape = CURSOR_MOVE;
    else if (g_in(btn_new(), mx, my) || (nhist && g_in(btn_undo(), mx, my)) ||
             g_in(chip_draw(0), mx, my) || g_in(chip_draw(1), mx, my) ||
             (phase == PH_WON && g_in(win_btn(), mx, my)))
        shape = CURSOR_HAND;
    else if (phase == PH_PLAY) {
        struct hit h = hit_test(mx, my);
        if (h.pile == P_STOCK || (h.pile >= 0 && h.idx >= 0 && g.p[h.pile].c[h.idx].up))
            shape = CURSOR_HAND;
    }
    g_cursor(&win, &cursor_cur, shape);
}

/* ---- win animation: cards bounce out of the foundations, leaving a short trail ---- */
static void launch_card(void)
{
    for (int tries = 0; tries < 4; tries++) {
        int f = (nlaunched + tries) % 4;
        struct pile *p = &g.p[P_F(f)];
        if (!p->n)
            continue;
        struct rect r = slot_rect(P_F(f));
        struct fly *c = &fly[nfly_cards++ % 52];
        c->id = p->c[--p->n].id;
        c->x = (float)r.x; c->y = (float)r.y;
        c->vx = ((g_rand() & 1) ? 1.0f : -1.0f) * (2.0f + (float)(g_rand() % 40) / 10.0f);
        c->vy = -2.0f - (float)(g_rand() % 40) / 10.0f;
        c->on = true;
        draw_foundation(&win.s, f);
        nlaunched++;
        return;
    }
    nlaunched = 52;
}

static void fly_frame(void)
{
    struct surface *s = &win.s;
    int64_t now = uptime_ms();
    if (!fly_inited) {
        draw();
        fly_inited = true;
        fly_t0 = next_launch = last_frame = now;
        nfly_cards = 0;
    }
    float dt = (float)(now - last_frame) / 16.0f;
    if (dt > 4.0f) dt = 4.0f;
    last_frame = now;
    while (nlaunched < 52 && now >= next_launch) {
        launch_card();
        next_launch += 60;
    }
    bool any = false;
    struct rect saved = s->clip;
    s->clip = (struct rect){ 0, HDR_H, s->w, s->h - HDR_H };
    float floor_y = (float)(s->h - L.ch);
    for (int i = 0; i < 52; i++) {
        struct fly *c = &fly[i];
        if (!c->on)
            continue;
        c->vy += 0.42f * dt;
        c->x += c->vx * dt;
        c->y += c->vy * dt;
        if (c->y > floor_y) {
            c->y = floor_y;
            c->vy = -c->vy * 0.72f;
            if (c->vy > -1.0f) c->vy = -1.0f;
        }
        if (c->x < -(float)L.cw || c->x > (float)s->w) {
            c->on = false;
            continue;
        }
        any = true;
        draw_card(s, (int)c->x, (int)c->y, L.cw, L.ch, c->id, true, true, false);
    }
    s->clip = saved;
    if ((nlaunched >= 52 && !any) || now - fly_t0 > 5000)
        phase = PH_WON;
}

int main(void)
{
    if (win_open(&win, T("Solitaire"), 900, 700, ICON_CARDS, WIN_RESIZABLE) < 0)
        return 0;
    g_min_size(&win, 600, 500);
    g_seed();
    games_load("solitaire", stats, 4);
    new_game();
    for (;;) {
        int timeout = -1;
        if (phase == PH_FLY) {
            fly_frame();
            timeout = 16;
        } else {
            draw();
            if (phase == PH_PLAY && t_start) {
                int64_t ms = (uptime_ms() - t_start) % 1000;
                timeout = (int)(1000 - ms) + 2;
            }
            if (auto_on) {
                int64_t d = next_auto - uptime_ms();
                timeout = d < 1 ? 1 : (timeout < 0 || d < timeout ? (int)d : timeout);
            }
        }
        win_present(&win);
        if (!g_pump(&win, timeout, on_event))
            return 0;
        if (auto_on && phase == PH_PLAY && uptime_ms() >= next_auto) {
            bool moved = false;
            for (int c = 0; c < 7 && !moved; c++) {
                struct pile *p = &g.p[P_T(c)];
                if (p->n && try_foundation(P_T(c), p->n - 1))
                    moved = true;
            }
            if (!moved)
                auto_on = false;
            else
                next_auto = uptime_ms() + 80;
        }
    }
}
