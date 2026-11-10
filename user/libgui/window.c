/* Windows for GUI programs, on top of the win_* system calls. */
#include <gui.h>
#include <stdlib.h>
#include <string.h>
#include <monis.h>
#include <monis/i18n.h>

static bool alloc_surface(struct window *w, int width, int height)
{
    uint32_t *px = malloc((size_t)width * height * 4);
    if (!px)
        return false;
    for (int i = 0; i < width * height; i++)
        px[i] = UI_BG;
    free(w->s.px);
    w->s = (struct surface){ px, width, height, width, { 0, 0, width, height } };
    return true;
}

int win_open(struct window *w, const char *title, int width, int height, int icon, uint32_t flags)
{
    memset(w, 0, sizeof *w);
    struct win_desc d;
    memset(&d, 0, sizeof d);
    d.w = width;
    d.h = height;
    d.flags = flags;
    d.icon = icon;
    strncpy(d.title, title, sizeof d.title - 1);
    int id = sys_win_create(&d);
    if (id < 0)
        return -1;
    int sw = width, sh = height;
    struct win_event ev;
    (void)ev;
    if (!alloc_surface(w, sw, sh)) {
        sys_win_ctl(id, WINCTL_CLOSE, 0);
        return -1;
    }
    w->id = id;
    w->open = true;
    return 0;
}

void win_present_rect(struct window *w, struct rect r)
{
    r = rect_intersect(r, (struct rect){ 0, 0, w->s.w, w->s.h });
    if (rect_empty(r) || !w->open)
        return;
    struct win_blit b = { w->s.px, w->s.stride, r.x, r.y, r.w, r.h };
    sys_win_present(w->id, &b);
}

void win_present(struct window *w)
{
    win_present_rect(w, (struct rect){ 0, 0, w->s.w, w->s.h });
}

int win_wait(struct window *w, struct win_event *ev, int timeout_ms)
{
    int r = sys_win_event(w->id, ev, timeout_ms);
    if (r > 0 && ev->type == WEV_RESIZE) {
        i18n_refresh();                     /* WP-291: a language switch arrives as a same-size resize */
        if (ev->w > 0 && ev->h > 0)
            alloc_surface(w, ev->w, ev->h);
    }
    if (r < 0)
        w->open = false;
    return r;
}

void win_set_title(struct window *w, const char *title)
{
    sys_win_ctl(w->id, WINCTL_SET_TITLE, (unsigned long)title);
}

void win_close(struct window *w)
{
    if (w->open)
        sys_win_ctl(w->id, WINCTL_CLOSE, 0);
    w->open = false;
    free(w->s.px);
    w->s.px = NULL;
}

/* A toast (docs/design/rail.md #5) tinted with the calling app's own accent.
 * `w` may be NULL (or unopened) for a plain CLI tool with no GUI window --
 * the kernel then falls back to the Terminal accent (kernel/gui/gui.c). */
void win_notify(struct window *w, const char *title, const char *body)
{
    win_notify_level(w, title, body, NOTIFY_PLAIN);
}

/* WP-293: the same toast with a level (NOTIFY_*) that picks its sound */
void win_notify_level(struct window *w, const char *title, const char *body, int level)
{
    struct win_notify n;
    memset(&n, 0, sizeof n);
    n.level = (uint8_t)level;
    if (title)
        strncpy(n.title, title, sizeof n.title - 1);
    if (body)
        strncpy(n.body, body, sizeof n.body - 1);
    sys_win_ctl(w && w->open ? w->id : 0, WINCTL_NOTIFY, (unsigned long)&n);
}
