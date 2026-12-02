#include <stdbool.h>
#include "utils/errors.h"
/* gui_fetch_table: local filetype-by-extension and resource: URL mapping.
 * No network fetcher yet (S3) -- only file:/, about:/, data:/ and resource:/
 * schemes work in this stage, all handled by the NetSurf core's own
 * fetchers. */
#include <string.h>
#include <stdio.h>
#include "netsurf/fetch.h"
#include "utils/nsurl.h"

static const char *ext_of(const char *path)
{
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    if (!dot || (slash && dot < slash))
        return "";
    return dot + 1;
}

static bool ext_is(const char *ext, const char *want)
{
    if (strlen(ext) != strlen(want))
        return false;
    for (size_t i = 0; ext[i]; i++) {
        char a = ext[i], b = want[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (a != b)
            return false;
    }
    return true;
}

static const char *ns_filetype(const char *unix_path)
{
    const char *ext = ext_of(unix_path);
    if (ext_is(ext, "html") || ext_is(ext, "htm")) return "text/html";
    if (ext_is(ext, "css")) return "text/css";
    if (ext_is(ext, "png")) return "image/png";
    if (ext_is(ext, "jpg") || ext_is(ext, "jpeg")) return "image/jpeg";
    if (ext_is(ext, "gif")) return "image/gif";
    if (ext_is(ext, "bmp")) return "image/bmp";
    if (ext_is(ext, "ico")) return "image/x-ico";
    if (ext_is(ext, "svg")) return "image/svg";
    if (ext_is(ext, "txt")) return "text/plain";
    if (ext_is(ext, "js")) return "application/javascript";
    return "text/plain";
}

static struct nsurl *ns_get_resource_url(const char *path)
{
    char buf[512];
    snprintf(buf, sizeof(buf), "file:///usr/share/netsurf/%s", path);
    nsurl *url;
    if (nsurl_create(buf, &url) != NSERROR_OK)
        return NULL;
    return url;
}

struct gui_fetch_table ns_fetch_table = {
    .filetype = ns_filetype,
    .get_resource_url = ns_get_resource_url,
};
