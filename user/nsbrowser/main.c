#include <stdbool.h>
#include "utils/errors.h"
/* /bin/netsurf: startup, event loop. See FRONTEND_PLAN.md stage S2. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <monis.h>
#include <monis/abi.h>
#include "netsurf/netsurf.h"
#include "netsurf/browser_window.h"
#include "netsurf/window.h"
#include "netsurf/bitmap.h"
#include "netsurf/layout.h"
#include "netsurf/fetch.h"
#include "netsurf/misc.h"
#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "utils/messages.h"
#include "utils/errors.h"
#include "schedule.h"
#include "gui_shim.h"      /* struct win_event, win_wait/win_present, WEV_*; see gui_shim.h */
#include "fetch_monis.h"
#include "image_monis.h"

extern struct gui_bitmap_table ns_bitmap_table;
extern void ns_bitmap_init_format(void);
extern struct gui_layout_table ns_layout_table;
extern struct gui_fetch_table ns_fetch_table;
extern struct gui_window_table *ns_window_table;
extern struct gui_download_table ns_download_table;

struct gui_window;
extern bool ns_dispatch_event(const struct win_event *ev);
extern void ns_draw_frame(const struct win_event *ev);
extern void ns_tick(int elapsed_ms);
extern bool ns_should_quit(void);
extern int ns_tab_count(void);
extern void ns_tab_new(const char *url);
extern void ns_reformat_all(void);
extern struct gui_window *ns_current_window(void);
extern struct window *ns_current_os_window(void);

#define NEWTAB_URL "file:///usr/share/netsurf/newtab.html"

static nserror ns_misc_schedule(int t, void (*callback)(void *p), void *p)
{
    return ns_schedule(t, callback, p);
}

static void ns_misc_quit(void)
{
}

static struct gui_misc_table ns_misc_table_s = {
    .schedule = ns_misc_schedule,
    .quit = ns_misc_quit,
};

static nserror set_defaults(struct nsoption_s *defaults)
{
    /* Sensible defaults for a small embedded browser: no JS (not
     * implemented -- javascript/none is vendored), no image animation
     * (avoids scheduling churn we don't need for this stage), readable
     * default font size. */
    nsoption_set_int(font_size, 120);   /* 12.0pt * 96/72 = 16px body text */
    nsoption_set_int(font_min_size, 80);
    nsoption_set_bool(enable_javascript, false);
    nsoption_set_bool(animate_images, false);
    nsoption_set_bool(target_blank, false);
    nsoption_set_bool(core_select_menu, true);
    nsoption_set_charp(cookie_file, strdup("/tmp/netsurf-cookies"));
    nsoption_set_charp(cookie_jar, strdup("/tmp/netsurf-cookies"));
    (void)defaults;
    return NSERROR_OK;
}

int main(int argc, char **argv)
{
    monis_fetch_spawn_helpers();
    ns_bitmap_init_format();

    struct netsurf_table table = {
        .misc = &ns_misc_table_s,
        .window = ns_window_table,
        .fetch = &ns_fetch_table,
        .bitmap = &ns_bitmap_table,
        .layout = &ns_layout_table,
        .download = &ns_download_table,
    };

    if (netsurf_register(&table) != NSERROR_OK) {
        fprintf(stderr, "netsurf: table registration failed\n");
        return 1;
    }

    if (nsoption_init(set_defaults, &nsoptions, &nsoptions_default) != NSERROR_OK) {
        fprintf(stderr, "netsurf: option init failed\n");
        return 1;
    }

    if (messages_add_from_file("/usr/share/netsurf/Messages") != NSERROR_OK)
        fprintf(stderr, "netsurf: warning: Messages not loaded\n");

    if (netsurf_init(NULL) != NSERROR_OK) {
        fprintf(stderr, "netsurf: core init failed\n");
        return 1;
    }

    if (monis_fetch_register() != NSERROR_OK)
        fprintf(stderr, "netsurf: warning: no http/https\n");

    if (monis_image_init() != NSERROR_OK)
        fprintf(stderr, "netsurf: warning: image decoders not registered\n");

    const char *start = (argc > 1) ? argv[1] : NEWTAB_URL;
    nsurl *url;
    struct browser_window *bw;
    if (nsurl_create(start, &url) != NSERROR_OK) {
        fprintf(stderr, "netsurf: bad start url\n");
        return 1;
    }
    if (browser_window_create(BW_CREATE_HISTORY, url, NULL, NULL, &bw) != NSERROR_OK) {
        fprintf(stderr, "netsurf: could not open initial window\n");
        nsurl_unref(url);
        return 1;
    }
    nsurl_unref(url);

    struct window *os_win = ns_current_os_window();

    for (;;) {
        int timeout = schedule_run();
        /* A redraw is effectively always "pending" in this simple loop --
         * we repaint every iteration -- so keep the wait short whenever
         * there is no scheduled work either, to stay responsive to input.
         * Fetches for background tabs are driven by the same schedule
         * queue regardless of which tab is active, so they keep loading
         * even while another tab is on screen. */
        if (timeout < 0 || timeout > 20)
            timeout = 20;

        struct win_event ev;
        int got = win_wait(os_win, &ev, timeout);
        ns_tick(timeout);
        if (got) {
            if (ev.type == WEV_CLOSE)
                break;
            if (ev.type == WEV_RESIZE)
                ns_reformat_all();
            bool consumed = ns_dispatch_event(&ev);
            if (consumed) {
                struct win_event none = {0};
                ns_draw_frame(&none);
            } else {
                ns_draw_frame(&ev);
            }
        } else {
            struct win_event none = {0};
            ns_draw_frame(&none);
        }
        win_present(os_win);
        if (ns_should_quit())
            break;
    }

    netsurf_exit();
    nsoption_finalise(nsoptions, nsoptions_default);
    return 0;
}
