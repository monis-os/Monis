/* Minimal gui_download_table implementation (WP-174).
 *
 * Without a download handler registered, netsurf's core content dispatch
 * has nowhere to send a content whose type no handler claims (e.g. a
 * .zip) -- the fetch just sits there and the frontend shows "Loading"
 * forever. This gives it somewhere to go: save the bytes under
 * /home/Downloads/<leaf name> and report progress on the status line,
 * the same status line window.c's ns_set_status() already draws.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>

#include "utils/errors.h"
#include "netsurf/window.h"
#include "netsurf/download.h"
#include "desktop/download.h"
#include "utils/nsurl.h"
#include <gui.h>

extern struct gui_window_table *ns_window_table;
extern struct window *ns_current_os_window(void);

#define DOWNLOAD_DIR "/home/Downloads"

struct gui_download_window {
    FILE *fp;
    struct gui_window *parent;
    char name[128];
    char path[256];
};

/* Pull a plausible filename off the download context: prefer the
 * Content-Disposition-derived filename NetSurf's core already parsed;
 * fall back to the last path segment of the URL; fall back to a fixed
 * name if even that comes up empty (e.g. a bare query-string URL). */
static void download_leaf_name(struct download_context *ctx, char *out, size_t outlen)
{
    const char *fn = download_context_get_filename(ctx);
    if (fn != NULL && fn[0] != '\0') {
        snprintf(out, outlen, "%s", fn);
        return;
    }

    struct nsurl *url = download_context_get_url(ctx);
    const char *path = url ? nsurl_access(url) : NULL;
    const char *leaf = path ? strrchr(path, '/') : NULL;
    if (leaf != NULL && leaf[1] != '\0') {
        snprintf(out, outlen, "%s", leaf + 1);
        return;
    }

    snprintf(out, outlen, "download");
}

static struct gui_download_window *ns_download_create(struct download_context *ctx,
        struct gui_window *parent)
{
    struct gui_download_window *dw = calloc(1, sizeof(*dw));
    if (dw == NULL)
        return NULL;

    dw->parent = parent;
    download_leaf_name(ctx, dw->name, sizeof(dw->name));
    snprintf(dw->path, sizeof(dw->path), "%s/%s", DOWNLOAD_DIR, dw->name);

    if (mkdir(DOWNLOAD_DIR, 0777) < 0 && errno != EEXIST) {
        if (ns_window_table && ns_window_table->set_status)
            ns_window_table->set_status(parent, "Download failed: could not create /home/Downloads");
        free(dw);
        return NULL;
    }

    dw->fp = fopen(dw->path, "wb");
    if (dw->fp == NULL) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Download failed: could not open %s", dw->path);
        if (ns_window_table && ns_window_table->set_status)
            ns_window_table->set_status(parent, msg);
        free(dw);
        return NULL;
    }

    if (ns_window_table && ns_window_table->set_status) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Downloading %s...", dw->name);
        ns_window_table->set_status(parent, msg);
    }

    return dw;
}

static nserror ns_download_data(struct gui_download_window *dw, const char *data,
        unsigned int size)
{
    if (dw == NULL || dw->fp == NULL)
        return NSERROR_SAVE_FAILED;

    if (size > 0 && fwrite(data, 1, size, dw->fp) != size)
        return NSERROR_SAVE_FAILED;

    return NSERROR_OK;
}

static void ns_download_error(struct gui_download_window *dw, const char *error_msg)
{
    if (dw == NULL)
        return;

    if (ns_window_table && ns_window_table->set_status) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Download of %s failed: %s", dw->name,
                error_msg ? error_msg : "error");
        ns_window_table->set_status(dw->parent, msg);
    }

    if (dw->fp != NULL)
        fclose(dw->fp);
    free(dw);
}

static void ns_download_done(struct gui_download_window *dw)
{
    if (dw == NULL)
        return;

    if (dw->fp != NULL)
        fclose(dw->fp);

    if (ns_window_table && ns_window_table->set_status) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Downloaded %s to %s", dw->name, DOWNLOAD_DIR);
        ns_window_table->set_status(dw->parent, msg);
    }

    /* docs/design/rail.md #5: a toast for a finished download ("Downloaded
     * <file>"), via the kernel's WINCTL_NOTIFY (libgui/window.c's
     * win_notify helper). */
    {
        char title[128], body[128];
        snprintf(title, sizeof(title), "Downloaded %s", dw->name);
        snprintf(body, sizeof(body), "Saved to %s", DOWNLOAD_DIR);
        win_notify_level(ns_current_os_window(), title, body, NOTIFY_COMPLETE);   /* WP-293: task complete sound */
    }

    free(dw);
}

struct gui_download_table ns_download_table = {
    .create = ns_download_create,
    .data = ns_download_data,
    .error = ns_download_error,
    .done = ns_download_done,
};
