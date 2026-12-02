/* pixtest: gdk-pixbuf PNG loading diagnosis (WP-204): from memory, from a file, from libgtk's GResource. */
#include <gtk/gtk.h>
#include <stdio.h>
#include <string.h>

static void try_bytes(const char *what, const guint8 *d, gsize n)
{
    printf("%s: %zu bytes, head %02x %02x %02x %02x\n", what, (size_t)n, n > 0 ? d[0] : 0, n > 1 ? d[1] : 0, n > 2 ? d[2] : 0, n > 3 ? d[3] : 0);
    GError *err = NULL;
    GdkPixbufLoader *l = gdk_pixbuf_loader_new();
    gboolean ok = gdk_pixbuf_loader_write(l, d, n, &err);
    if (ok) ok = gdk_pixbuf_loader_close(l, &err);
    else gdk_pixbuf_loader_close(l, NULL);
    GdkPixbuf *p = ok ? gdk_pixbuf_loader_get_pixbuf(l) : NULL;
    if (p) printf("  -> pixbuf %dx%d\n", gdk_pixbuf_get_width(p), gdk_pixbuf_get_height(p));
    else printf("  -> FAILED: %s\n", err ? err->message : "no pixbuf");
    g_object_unref(l);
}

int main(int argc, char **argv)
{
    GSList *f = gdk_pixbuf_get_formats();
    for (GSList *i = f; i; i = i->next) {
        gchar **mt = gdk_pixbuf_format_get_mime_types(i->data);
        printf("  fmt %s disabled=%d mime=%s\n", gdk_pixbuf_format_get_name(i->data),
               gdk_pixbuf_format_is_disabled(i->data), mt && mt[0] ? mt[0] : "-");
        g_strfreev(mt);
    }
    {
        static const guint8 pnm[] = { 'P', '6', ' ', '1', ' ', '1', ' ', '2', '5', '5', '\n', 0xff, 0, 0 };
        try_bytes("pnm (module loader)", pnm, sizeof pnm);
        static const guint8 sig[8] = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a };
        static const guint8 ref[8] = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a };
        volatile int e = memcmp(sig, ref, 8);
        printf("memcmp(png sig)=%d avx2=%d sse4_2=%d\n", e, __builtin_cpu_supports("avx2"), __builtin_cpu_supports("sse4.2"));
    }
    {
        static const char *xpm[] = { "2 2 2 1", "a c #ff0000", "b c #0000ff", "ab", "ba" };
        GdkPixbuf *xp = gdk_pixbuf_new_from_xpm_data(xpm);
        printf("xpm_data (module, no sniffing): %s\n", xp ? "ok" : "FAILED");
        guint8 raw[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
        GdkPixbuf *rp = gdk_pixbuf_new_from_data(raw, GDK_COLORSPACE_RGB, FALSE, 8, 2, 2, 6, NULL, NULL);
        gchar *out = NULL; gsize outlen = 0; GError *e2 = NULL;
        gboolean sv = gdk_pixbuf_save_to_buffer(rp, &out, &outlen, "png", &e2, NULL);
        printf("save png to buffer: %s (%zu bytes) %s\n", sv ? "ok" : "FAILED", (size_t)outlen, e2 ? e2->message : "");
        if (sv) try_bytes("roundtrip of the saved png", (guint8 *)out, outlen);
        gint w, h;
        GdkPixbufFormat *fm = gdk_pixbuf_get_file_info(argc > 1 ? argv[1] : "/nonexistent", &w, &h);
        printf("get_file_info: %s\n", fm ? gdk_pixbuf_format_get_name(fm) : "NULL");
    }
    {   /* look at the loaders' signature tables directly (GdkPixbufModuleInfo layout from gdk-pixbuf-io.h) */
        typedef struct { char *prefix; char *mask; int relevance; } Pat;
        typedef struct { char *name; Pat *signature; } Info;
        static const guint8 pngbuf[8] = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a };
        static const guint8 pnmbuf[8] = { 'P', '6', ' ', '1', ' ', '1', 0, 0 };
        for (GSList *i = f; i; i = i->next) {
            Info *in = i->data;
            if (strcmp(in->name, "png") && strcmp(in->name, "pnm") && strcmp(in->name, "xpm")) continue;
            printf("sig %s: table=%p\n", in->name, (void *)in->signature);
            for (Pat *p = in->signature; p && p->prefix; p++) {
                printf("  prefix=%p mask=%p rel=%d bytes:", (void *)p->prefix, (void *)p->mask, p->relevance);
                for (int j = 0; j < 8 && p->prefix[j]; j++) printf(" %02x", (unsigned char)p->prefix[j]);
                const guint8 *buf = !strcmp(in->name, "png") ? pngbuf : pnmbuf;
                int j = 0;
                for (; j < 8 && p->prefix[j]; j++) if (buf[j] != (guint8)p->prefix[j]) break;
                printf("  local-match=%d\n", p->prefix[j] == 0);
            }
        }
    }
    printf("formats:");
    for (GSList *i = f; i; i = i->next) printf(" %s", gdk_pixbuf_format_get_name(i->data));
    printf("\n");
    if (argc > 1) {
        GError *err = NULL;
        GdkPixbuf *p = gdk_pixbuf_new_from_file(argv[1], &err);
        if (p) printf("file %s -> pixbuf %dx%d\n", argv[1], gdk_pixbuf_get_width(p), gdk_pixbuf_get_height(p));
        else printf("file %s -> FAILED: %s\n", argv[1], err->message);
        gchar *buf; gsize len;
        if (g_file_get_contents(argv[1], &buf, &len, NULL)) try_bytes("memory copy of the file", (guint8 *)buf, len);
    }
    /* libgtk's compiled-in resource */
    GError *err = NULL;
    GBytes *b = g_resources_lookup_data("/org/gtk/libgtk/icons/16x16/status/image-missing.png", 0, &err);
    /* the resource is registered when GTK initialises; force it */
    if (!b) { g_clear_error(&err); gtk_get_major_version(); b = g_resources_lookup_data("/org/gtk/libgtk/icons/16x16/status/image-missing.png", 0, &err); }
    if (b) { gsize n; const guint8 *d = g_bytes_get_data(b, &n); try_bytes("libgtk resource image-missing.png", d, n); }
    else printf("resource lookup failed: %s\n", err ? err->message : "?");
    return 0;
}
