/* user/bin/files.c - the Files explorer (docs/design/rail.md #8): a places sidebar,
 * breadcrumb path bar with back/forward/up and search, grid and list views with
 * sortable columns, file-type icons with coloured badges, image thumbnails, a
 * Trash, context menus and modal confirmation sheets. Built on libgui. */
#include <gui.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <image.h>
#include <monis.h>

#define MAX_ENTRIES 512
#define MAX_HIST    24
#define TRASH_DIR   "/home/.trash"

enum { K_FOLDER, K_IMAGE, K_VIDEO, K_AUDIO, K_DOC, K_ARCHIVE, K_CODE, K_EXEC, K_FILE };
enum { SORT_NAME, SORT_DATE, SORT_TYPE, SORT_SIZE };
enum { M_OPEN = 1, M_RENAME, M_DELETE, M_COPYPATH, M_PROPS, M_NEWFOLDER, M_REFRESH, M_SELALL, M_EMPTY };
enum { DLG_NONE, DLG_DELETE, DLG_EMPTY, DLG_ERROR, DLG_PROPS };
enum { ID_BACK = 1, ID_FWD, ID_UP, ID_PATH, ID_SEARCH, ID_LIST, ID_GRID, ID_PLACE = 100, ID_HDR = 200,
       ID_SCROLL = 300, ID_RENAME = 400 };

struct entry {
    char name[NAME_MAX + 1];
    uint64_t size, mtime;
    bool dir;
    int kind;
    bool sel;
};

static char cwd[PATH_MAX] = "/home";
static char path_buf[PATH_MAX];
static bool path_edit;
static struct entry entries[MAX_ENTRIES];
static int nentries;
static int vis[MAX_ENTRIES], nvis;           /* entries passing the search filter, in order */
static char search[48];
static int view_grid = 1;
static int sort_key = SORT_NAME;
static bool sort_asc = true;
static int scroll;
static int anchor = -1;                      /* entry index of the last plain/ctrl click */
static int last_click_idx = -1;
static char hist_back[MAX_HIST][PATH_MAX], hist_fwd[MAX_HIST][PATH_MAX];
static int nback, nfwd;
static int grid_cols = 1;
static int rename_idx = -1;
static char rename_buf[NAME_MAX + 1];
static struct ui_menu menu;
static struct ui_dialog dlg;
static int dlg_kind;
static struct bitmap thumbs[MAX_ENTRIES];
static uint8_t thumb_state[MAX_ENTRIES];     /* 0 not tried, 1 ready, 2 failed */
static bool thumb_pending;
static bool want_visible;                    /* scroll the keyboard focus into view */
static int status_flash;                     /* frames to show the transient status */
static char flash_msg[96];

/* ---- helpers ------------------------------------------------------------ */

static void join_path(char *out, size_t cap, const char *dir, const char *name)
{
    size_t len = strlen(dir);
    if (len > 0 && dir[len - 1] == '/')
        snprintf(out, cap, "%s%s", dir, name);
    else
        snprintf(out, cap, "%s/%s", dir, name);
}

static const char *ext_of(const char *name)
{
    const char *d = strrchr(name, '.');
    return (d && d != name && d[1]) ? d + 1 : "";
}

static bool ext_in(const char *e, const char *list)     /* list: "png jpg gif" */
{
    size_t n = strlen(e);
    if (!n)
        return false;
    for (const char *p = list; *p;) {
        const char *sp = strchr(p, ' ');
        size_t l = sp ? (size_t)(sp - p) : strlen(p);
        if (l == n && strncasecmp(p, e, n) == 0)
            return true;
        p += l + (sp ? 1 : 0);
    }
    return false;
}

static int classify(const char *name, bool dir, const char *dirpath)
{
    if (dir)
        return K_FOLDER;
    const char *e = ext_of(name);
    if (ext_in(e, "png jpg jpeg gif bmp svg"))
        return K_IMAGE;
    if (ext_in(e, "mp4 mkv avi webm mov"))
        return K_VIDEO;
    if (ext_in(e, "mp3 wav ogg flac m4a"))
        return K_AUDIO;
    if (ext_in(e, "txt md rtf pdf cfg ini log csv conf"))
        return K_DOC;
    if (ext_in(e, "zip tar gz tgz xz bz2 7z cpio"))
        return K_ARCHIVE;
    if (ext_in(e, "c h cpp py sh js html css json asm"))
        return K_CODE;
    if (strncmp(dirpath, "/bin", 4) == 0 || strncmp(dirpath, "/linux/bin", 10) == 0)
        return K_EXEC;
    return K_FILE;
}

static uint32_t kind_color(int k)
{
    switch (k) {
    case K_FOLDER:  return THEME_ACCENT;
    case K_IMAGE:   return 0x60A5FA;
    case K_VIDEO:   return 0xA78BFA;
    case K_AUDIO:   return 0xF472B6;
    case K_DOC:     return 0x94A3B8;
    case K_ARCHIVE: return 0xFB923C;
    case K_CODE:    return 0x34D399;
    case K_EXEC:    return 0xA3E635;
    default:        return 0x8C8F97;
    }
}

static const char *kind_badge(const struct entry *e)
{
    static char b[8];
    switch (e->kind) {
    case K_IMAGE: case K_VIDEO: case K_AUDIO: case K_DOC: case K_ARCHIVE: case K_CODE: {
        const char *x = ext_of(e->name);
        if (!x[0])
            break;
        size_t i = 0;
        for (; x[i] && i < 4; i++)
            b[i] = (x[i] >= 'a' && x[i] <= 'z') ? (char)(x[i] - 32) : x[i];
        b[i] = 0;
        return b;
    }
    case K_EXEC: return "APP";
    default: break;
    }
    return "";
}

static const char *kind_label(const struct entry *e)
{
    switch (e->kind) {
    case K_FOLDER:  return "Folder";
    case K_IMAGE:   return "Image";
    case K_VIDEO:   return "Video";
    case K_AUDIO:   return "Audio";
    case K_DOC:     return "Document";
    case K_ARCHIVE: return "Archive";
    case K_CODE:    return "Source code";
    case K_EXEC:    return "Program";
    default:        return "File";
    }
}

static void human_size(uint64_t sz, char *out, size_t cap)
{
    if (sz < 1024) {
        snprintf(out, cap, "%llu B", (unsigned long long)sz);
    } else if (sz < 1024ULL * 1024) {
        uint64_t k10 = sz * 10 / 1024;
        snprintf(out, cap, "%llu.%llu KB", (unsigned long long)(k10 / 10), (unsigned long long)(k10 % 10));
    } else {
        uint64_t m10 = sz * 10 / (1024 * 1024);
        snprintf(out, cap, "%llu.%llu MB", (unsigned long long)(m10 / 10), (unsigned long long)(m10 % 10));
    }
}

static void fmt_time(uint64_t t, char *out, size_t cap)
{
    if (!t) {
        snprintf(out, cap, "-");
        return;
    }
    int64_t days = (int64_t)(t / 86400);
    int secs = (int)(t % 86400);
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (m <= 2)
        y++;
    snprintf(out, cap, "%d-%02d-%02d %02d:%02d", (int)y, m, d, secs / 3600, secs % 3600 / 60);
}

static void flash(const char *msg)
{
    snprintf(flash_msg, sizeof flash_msg, "%s", msg);
    status_flash = 90;
}

static bool in_trash(void) { return strcmp(cwd, TRASH_DIR) == 0; }

static void ensure_dirs(void)
{
    static const char *const d[] = { "/home", "/home/Desktop", "/home/Documents", "/home/Downloads",
                                     "/home/Pictures", "/home/Music", TRASH_DIR };
    for (size_t i = 0; i < sizeof d / sizeof d[0]; i++)
        mkdir(d[i], 0777);
}

/* ---- listing ------------------------------------------------------------ */

static int cmp_entry(const void *pa, const void *pb)
{
    const struct entry *a = pa, *b = pb;
    if (a->dir != b->dir)
        return a->dir ? -1 : 1;
    int r = 0;
    switch (sort_key) {
    case SORT_DATE: r = a->mtime < b->mtime ? -1 : a->mtime > b->mtime; break;
    case SORT_TYPE: r = a->kind - b->kind; break;
    case SORT_SIZE: r = a->size < b->size ? -1 : a->size > b->size; break;
    }
    if (!r)
        r = strcasecmp(a->name, b->name);
    else if (!sort_asc)
        r = -r;
    if (sort_key == SORT_NAME && !sort_asc)
        r = -r;
    return r;
}

static bool contains_ci(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    for (; *hay; hay++)
        if (strncasecmp(hay, needle, nl) == 0)
            return true;
    return nl == 0;
}

static void free_thumbs(void)
{
    for (int i = 0; i < MAX_ENTRIES; i++) {
        if (thumb_state[i] == 1)
            bitmap_free(&thumbs[i]);
        thumb_state[i] = 0;
    }
}

static void refilter(void)
{
    nvis = 0;
    for (int i = 0; i < nentries; i++)
        if (!search[0] || contains_ci(entries[i].name, search))
            vis[nvis++] = i;
}

static bool reload(void)
{
    DIR *d = opendir(cwd);
    if (!d)
        return false;
    free_thumbs();
    nentries = 0;
    struct dirent *ent;
    bool show_hidden = in_trash();
    while ((ent = readdir(d)) != NULL && nentries < MAX_ENTRIES) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if (ent->d_name[0] == '.' && !show_hidden)
            continue;
        struct entry *e = &entries[nentries];
        memset(e, 0, sizeof *e);
        strncpy(e->name, ent->d_name, sizeof e->name - 1);
        char full[PATH_MAX];
        join_path(full, sizeof full, cwd, ent->d_name);
        struct stat st;
        e->dir = ent->d_type == DT_DIR;
        if (stat(full, &st) == 0) {
            e->size = st.st_size;
            e->mtime = st.st_mtime;
            e->dir = S_ISDIR(st.st_mode);
        }
        e->kind = classify(e->name, e->dir, cwd);
        nentries++;
    }
    closedir(d);
    qsort(entries, (size_t)nentries, sizeof entries[0], cmp_entry);
    refilter();
    anchor = -1;
    return true;
}

static void update_title(struct window *w)
{
    const char *base = strrchr(cwd, '/');
    base = (base && base[1]) ? base + 1 : "Root";
    if (in_trash())
        base = "Trash";
    char title[96];
    snprintf(title, sizeof title, "Files - %s", base);
    win_set_title(w, title);
}

static void error_box(struct ui *ui, const char *title, const char *body)
{
    dlg_kind = DLG_ERROR;
    ui_dialog_show(ui, &dlg, title, body, "OK", NULL, NULL);
}

static void navigate(struct ui *ui, const char *dir, int hist_mode)   /* 0 push, 1 back, 2 forward */
{
    struct stat st;
    if (stat(dir, &st) < 0 || !S_ISDIR(st.st_mode)) {
        error_box(ui, "Can't open folder", "That folder doesn't exist or can't be opened.");
        return;
    }
    char target[PATH_MAX];
    snprintf(target, sizeof target, "%s", dir);
    if (hist_mode == 0 && strcmp(cwd, target) != 0) {
        if (nback == MAX_HIST) {
            memmove(hist_back[0], hist_back[1], (size_t)(MAX_HIST - 1) * PATH_MAX);
            nback--;
        }
        snprintf(hist_back[nback++], PATH_MAX, "%s", cwd);
        nfwd = 0;
    }
    snprintf(cwd, sizeof cwd, "%s", target);
    scroll = 0;
    rename_idx = -1;
    path_edit = false;
    search[0] = 0;
    last_click_idx = -1;
    if (!reload()) {
        error_box(ui, "Can't open folder", "That folder can't be read.");
        return;
    }
    snprintf(path_buf, sizeof path_buf, "%s", cwd);
    update_title(ui->win);
}

static void go_back(struct ui *ui)
{
    if (!nback)
        return;
    if (nfwd < MAX_HIST)
        snprintf(hist_fwd[nfwd++], PATH_MAX, "%s", cwd);
    char t[PATH_MAX];
    snprintf(t, sizeof t, "%s", hist_back[--nback]);
    navigate(ui, t, 1);
}

static void go_fwd(struct ui *ui)
{
    if (!nfwd)
        return;
    if (nback < MAX_HIST)
        snprintf(hist_back[nback++], PATH_MAX, "%s", cwd);
    char t[PATH_MAX];
    snprintf(t, sizeof t, "%s", hist_fwd[--nfwd]);
    navigate(ui, t, 2);
}

static void go_up(struct ui *ui)
{
    if (strcmp(cwd, "/") == 0)
        return;
    char parent[PATH_MAX];
    snprintf(parent, sizeof parent, "%s", cwd);
    size_t len = strlen(parent);
    while (len > 1 && parent[len - 1] == '/')
        parent[--len] = 0;
    char *slash = strrchr(parent, '/');
    if (slash == parent)
        slash[1] = 0;
    else if (slash)
        *slash = 0;
    navigate(ui, parent, 0);
}

/* ---- selection ---------------------------------------------------------- */

static int nselected(void)
{
    int n = 0;
    for (int i = 0; i < nentries; i++)
        n += entries[i].sel;
    return n;
}

static int first_selected(void)
{
    for (int p = 0; p < nvis; p++)
        if (entries[vis[p]].sel)
            return vis[p];
    return -1;
}

static void clear_sel(void)
{
    for (int i = 0; i < nentries; i++)
        entries[i].sel = false;
}

static int pos_of(int entry)
{
    for (int p = 0; p < nvis; p++)
        if (vis[p] == entry)
            return p;
    return -1;
}

static void select_click(int idx, uint32_t mods)
{
    if ((mods & MOD_SHIFT) && anchor >= 0) {
        int a = pos_of(anchor), b = pos_of(idx);
        if (a >= 0 && b >= 0) {
            if (a > b) { int t = a; a = b; b = t; }
            clear_sel();
            for (int p = a; p <= b; p++)
                entries[vis[p]].sel = true;
            return;
        }
    }
    if (mods & MOD_CTRL) {
        entries[idx].sel = !entries[idx].sel;
    } else {
        clear_sel();
        entries[idx].sel = true;
    }
    anchor = idx;
}

/* ---- actions ------------------------------------------------------------ */

static void spawn(const char *prog, const char *arg)
{
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[3] = { (char *)prog, (char *)arg, NULL };
        execv(prog, argv);
        _exit(1);
    }
}

static void open_entry(struct ui *ui, int idx)
{
    struct entry *e = &entries[idx];
    char full[PATH_MAX];
    join_path(full, sizeof full, cwd, e->name);
    if (e->dir) {
        navigate(ui, full, 0);
    } else if (e->kind == K_IMAGE) {
        spawn("/bin/imgview", full);
    } else if (e->kind == K_DOC || e->kind == K_CODE || e->kind == K_FILE) {
        spawn("/bin/notes", full);
    } else if (e->kind == K_EXEC) {
        spawn(full, NULL);
    } else {
        error_box(ui, "Can't open file", "No app on this computer can open this kind of file yet.");
    }
}

static void unique_name(char *out, size_t cap, const char *dir, const char *name)
{
    join_path(out, cap, dir, name);
    struct stat st;
    for (int n = 2; stat(out, &st) == 0 && n < 100; n++) {
        char nm[NAME_MAX + 16];
        snprintf(nm, sizeof nm, "%s (%d)", name, n);
        join_path(out, cap, dir, nm);
    }
}

static int delete_one(const struct entry *e, bool permanent)
{
    char full[PATH_MAX];
    join_path(full, sizeof full, cwd, e->name);
    if (!permanent) {
        char dst[PATH_MAX];
        unique_name(dst, sizeof dst, TRASH_DIR, e->name);
        return rename(full, dst);
    }
    return e->dir ? rmdir(full) : unlink(full);
}

static void request_delete(struct ui *ui)
{
    int n = nselected();
    if (!n)
        return;
    char body[200], title[64];
    bool perm = in_trash();
    int fi = first_selected();
    if (n == 1) {
        snprintf(title, sizeof title, perm ? "Delete permanently?" : "Move to Trash?");
        snprintf(body, sizeof body, perm ? "\"%s\" will be deleted for good. This can't be undone."
                                         : "\"%s\" will be moved to the Trash. You can get it back from there.",
                 entries[fi].name);
    } else {
        snprintf(title, sizeof title, perm ? "Delete %d items permanently?" : "Move %d items to Trash?", n);
        snprintf(body, sizeof body, perm ? "These items will be deleted for good. This can't be undone."
                                         : "They will be moved to the Trash. You can get them back from there.");
    }
    dlg_kind = DLG_DELETE;
    ui_dialog_show(ui, &dlg, title, body, perm ? "Delete" : "Move to Trash", "Cancel", NULL);
}

static void do_delete(struct ui *ui)
{
    bool perm = in_trash();
    int fails = 0, done = 0;
    for (int i = 0; i < nentries; i++)
        if (entries[i].sel) {
            if (delete_one(&entries[i], perm) < 0)
                fails++;
            else
                done++;
        }
    reload();
    if (fails)
        error_box(ui, perm ? "Couldn't delete" : "Couldn't move to Trash",
                  perm ? "Some items couldn't be deleted. A folder must be empty before it can be deleted."
                       : "Some items couldn't be moved to the Trash.");
    else {
        char m[64];
        snprintf(m, sizeof m, perm ? "Deleted %d item%s" : "Moved %d item%s to Trash", done, done == 1 ? "" : "s");
        flash(m);
    }
}

static void do_empty_trash(struct ui *ui)
{
    for (int i = 0; i < nentries; i++) {
        entries[i].sel = true;
        delete_one(&entries[i], true);
    }
    reload();
    (void)ui;
    sound_play("trash");
    flash("Trash emptied");
}

static void new_folder(struct ui *ui)
{
    char full[PATH_MAX], name[NAME_MAX + 1] = "New folder";
    join_path(full, sizeof full, cwd, name);
    struct stat st;
    for (int n = 2; stat(full, &st) == 0 && n < 100; n++) {
        snprintf(name, sizeof name, "New folder %d", n);
        join_path(full, sizeof full, cwd, name);
    }
    if (mkdir(full, 0777) < 0) {
        error_box(ui, "Couldn't create folder", "A new folder couldn't be created here.");
        return;
    }
    search[0] = 0;
    reload();
    clear_sel();
    for (int i = 0; i < nentries; i++)
        if (!strcmp(entries[i].name, name)) {
            entries[i].sel = true;
            anchor = i;
            rename_idx = i;
            snprintf(rename_buf, sizeof rename_buf, "%s", name);
            ui->focus = ID_RENAME;
            want_visible = true;
        }
}

static void start_rename(struct ui *ui)
{
    if (nselected() != 1 || in_trash())
        return;
    int i = first_selected();
    rename_idx = i;
    snprintf(rename_buf, sizeof rename_buf, "%s", entries[i].name);
    ui->focus = ID_RENAME;
    want_visible = true;
}

static void commit_rename(struct ui *ui)
{
    int i = rename_idx;
    rename_idx = -1;
    ui->focus = 0;
    if (i < 0 || !rename_buf[0] || !strcmp(rename_buf, entries[i].name))
        return;
    if (strchr(rename_buf, '/')) {
        error_box(ui, "Invalid name", "A name can't contain the / character.");
        return;
    }
    char from[PATH_MAX], to[PATH_MAX];
    join_path(from, sizeof from, cwd, entries[i].name);
    join_path(to, sizeof to, cwd, rename_buf);
    struct stat st;
    if (stat(to, &st) == 0) {
        error_box(ui, "Name already in use", "Something with that name already exists in this folder.");
        return;
    }
    char keep[NAME_MAX + 1];
    snprintf(keep, sizeof keep, "%s", rename_buf);
    if (rename(from, to) < 0) {
        error_box(ui, "Couldn't rename", "The item couldn't be renamed.");
        return;
    }
    reload();
    clear_sel();
    for (int k = 0; k < nentries; k++)
        if (!strcmp(entries[k].name, keep)) {
            entries[k].sel = true;
            anchor = k;
        }
}

static void copy_path(struct ui *ui)
{
    int i = first_selected();
    char full[PATH_MAX];
    if (i >= 0)
        join_path(full, sizeof full, cwd, entries[i].name);
    else
        snprintf(full, sizeof full, "%s", cwd);
    ui_clip_set(full);
    win_notify(ui->win, "Path copied", full);
}

static void show_props(struct ui *ui)
{
    int i = first_selected();
    char body[300], sz[32], tm[32], loc[PATH_MAX];
    if (i < 0) {
        snprintf(body, sizeof body, "Location: %s\nItems: %d", cwd, nentries);
        dlg_kind = DLG_PROPS;
        ui_dialog_show(ui, &dlg, "Properties", body, "OK", NULL, NULL);
        return;
    }
    const struct entry *e = &entries[i];
    human_size(e->size, sz, sizeof sz);
    fmt_time(e->mtime, tm, sizeof tm);
    join_path(loc, sizeof loc, cwd, e->name);
    snprintf(body, sizeof body, "%s\n\nType: %s\nSize: %s\nModified: %s\nPath: %s", e->name, kind_label(e),
             e->dir ? "-" : sz, tm, loc);
    dlg_kind = DLG_PROPS;
    ui_dialog_show(ui, &dlg, "Properties", body, "OK", NULL, NULL);
}

static void menu_for_item(struct ui *ui, int x, int y)
{
    const struct ui_menu_item perm_items[] = {
        { "Open", "Enter", ICON_FOLDER, M_OPEN, false, false },
        { "Rename", "F2", ICON_EDITOR, M_RENAME, false, in_trash() },
        { "Delete", "Del", ICON_TRASH, M_DELETE, false, false },
        { NULL, NULL, -1, 0, true, false },
        { "Copy path", "Ctrl+C", ICON_FILE, M_COPYPATH, false, false },
        { "Properties", NULL, ICON_INFO, M_PROPS, false, false },
    };
    ui_menu_show(ui, &menu, x, y, perm_items, 6);
}

static void menu_for_background(struct ui *ui, int x, int y)
{
    struct ui_menu_item it[4];
    int n = 0;
    if (in_trash()) {
        it[n++] = (struct ui_menu_item){ "Empty Trash", NULL, ICON_TRASH, M_EMPTY, false, nentries == 0 };
    } else {
        it[n++] = (struct ui_menu_item){ "New folder", "Ctrl+Shift+N", ICON_PLUS, M_NEWFOLDER, false, false };
    }
    it[n++] = (struct ui_menu_item){ "Select all", "Ctrl+A", ICON_CHECK, M_SELALL, false, false };
    it[n++] = (struct ui_menu_item){ "Refresh", "F5", ICON_RELOAD, M_REFRESH, false, false };
    ui_menu_show(ui, &menu, x, y, it, n);
}

static void run_menu_action(struct ui *ui, int id)
{
    switch (id) {
    case M_OPEN: {
        int i = first_selected();
        if (i >= 0)
            open_entry(ui, i);
        break;
    }
    case M_RENAME:     start_rename(ui); break;
    case M_DELETE:     request_delete(ui); break;
    case M_COPYPATH:   copy_path(ui); break;
    case M_PROPS:      show_props(ui); break;
    case M_NEWFOLDER:  new_folder(ui); break;
    case M_REFRESH:    reload(); break;
    case M_SELALL:
        for (int p = 0; p < nvis; p++)
            entries[vis[p]].sel = true;
        break;
    case M_EMPTY:
        dlg_kind = DLG_EMPTY;
        ui_dialog_show(ui, &dlg, "Empty Trash?", "Everything in the Trash will be deleted for good. This can't be undone.",
                       "Empty Trash", "Cancel", NULL);
        break;
    }
}

/* ---- file icons --------------------------------------------------------- */

/* Procedural file-type glyphs in the Rail style: a dark page with a coloured
 * type badge, or an amber folder. size is the icon box (square). */
static void draw_file_icon(struct surface *s, int x, int y, int size, const struct entry *e)
{
    uint32_t col = kind_color(e->kind);
    if (e->kind == K_FOLDER) {
        int w = size * 92 / 100, h = size * 70 / 100;
        int fx = x + (size - w) / 2, fy = y + (size - h) / 2 + size / 12;
        int r = size / 9 + 1;
        gfx_rrect(s, fx, fy - size / 9, w * 42 / 100, size / 4, r, rgb_mix(col, 0x000000, 70), 255);   /* tab */
        gfx_rrect(s, fx, fy, w, h, r, rgb_mix(col, 0x000000, 70), 255);                                /* back */
        gfx_rrect(s, fx, fy + h / 5, w, h - h / 5, r, col, 255);                                       /* front */
        return;
    }
    int pw = size * 76 / 100, ph = size * 92 / 100;
    int px = x + (size - pw) / 2, py = y + (size - ph) / 2;
    int r = size / 12 + 1;
    gfx_rrect(s, px, py, pw, ph, r, 0x2C2E34, 255);
    gfx_rrect_outline(s, px, py, pw, ph, r, rgb_mix(0x2C2E34, 0xFFFFFF, 40), 255);
    int fold = size * 24 / 100;
    gfx_rrect(s, px + pw - fold, py, fold, fold, r, rgb_mix(0x2C2E34, col, 90), 255);
    gfx_fill(s, px + pw - fold, py + fold - 1, fold - r, 1, rgb_mix(0x2C2E34, 0xFFFFFF, 40));
    if (size >= 40) {
        const char *b = kind_badge(e);
        int bh = size * 26 / 100, bw = pw - 8;
        int bx = px + 4, by = py + ph - bh - 5;
        gfx_rrect(s, bx, by, bw, bh, 4, col, 255);
        if (b[0])
            text_draw_center(s, (struct rect){ bx, by, bw, bh }, &font_caps, b, 0x101114);
        /* little text lines above the badge */
        for (int k = 0; k < 2; k++)
            gfx_fill(s, px + 8, py + size * 26 / 100 + k * 6 + 6, pw - 16 - (k ? 10 : 0), 2, rgb_mix(0x2C2E34, 0xFFFFFF, 55));
    } else {
        int bh = size * 28 / 100;
        gfx_rrect(s, px + 3, py + ph - bh - 3, pw - 6, bh, 3, col, 255);
    }
}

static void blit_thumb(struct surface *s, struct rect box, const struct bitmap *bm)
{
    int x0 = box.x + (box.w - bm->w) / 2, y0 = box.y + (box.h - bm->h) / 2;
    struct rect cl = rect_intersect(s->clip, (struct rect){ x0, y0, bm->w, bm->h });
    for (int y = cl.y; y < cl.y + cl.h; y++)
        for (int x = cl.x; x < cl.x + cl.w; x++) {
            uint32_t p = bm->px[(y - y0) * bm->w + (x - x0)];
            s->px[y * s->stride + x] = p & 0xFFFFFF;
        }
    gfx_rrect_outline(s, x0, y0, bm->w, bm->h, 4, THEME_LINE, 255);
}

static void load_thumb(int idx)
{
    thumb_state[idx] = 2;
    char full[PATH_MAX];
    join_path(full, sizeof full, cwd, entries[idx].name);
    if (entries[idx].size == 0 || entries[idx].size > 3 * 1024 * 1024)
        return;
    FILE *f = fopen(full, "r");
    if (!f)
        return;
    uint8_t *data = malloc((size_t)entries[idx].size);
    if (!data) {
        fclose(f);
        return;
    }
    size_t n = fread(data, 1, (size_t)entries[idx].size, f);
    fclose(f);
    struct bitmap bm = { 0, 0, NULL }, small = { 0, 0, NULL };
    if (image_decode(data, n, &bm, 4000000) == 0 && bm.w > 0 && bm.h > 0) {
        int tw = 104, th = 78;
        int dw = tw, dh = bm.h * tw / bm.w;
        if (dh > th) {
            dh = th;
            dw = bm.w * th / bm.h;
        }
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        if (bitmap_scale(&bm, &small, dw, dh) == 0) {
            thumbs[idx] = small;
            thumb_state[idx] = 1;
        }
        bitmap_free(&bm);
    }
    free(data);
}

/* ---- drawing ------------------------------------------------------------ */

#define TOP_H     52
#define SIDEBAR_W 208
#define STATUS_H  30
#define HDR_H     30
#define ROW_H     34
#define TILE_W    124
#define TILE_H    124

struct place { const char *label, *path; int icon; };
static const struct place places[] = {
    { "Home",        "/home",           ICON_HOME },
    { "Desktop",     "/home/Desktop",   ICON_DISPLAY },
    { "Documents",   "/home/Documents", ICON_FILE_TEXT },
    { "Downloads",   "/home/Downloads", ICON_DOWNLOAD },
    { "Pictures",    "/home/Pictures",  ICON_IMAGE },
    { "Music",       "/home/Music",     ICON_MUSIC },
    { NULL, NULL, 0 },
    { "Linux files", "/linux",          ICON_TERMINAL },
    { "Trash",       TRASH_DIR,         ICON_TRASH },
};
#define NPLACES ((int)(sizeof places / sizeof places[0]))

struct crumb { char label[NAME_MAX + 1]; char path[PATH_MAX]; };

static int build_crumbs(struct crumb *cr)
{
    int n = 0;
    const char *rest = cwd;
    char acc[PATH_MAX];
    if (!strncmp(cwd, TRASH_DIR, strlen(TRASH_DIR)) && (cwd[strlen(TRASH_DIR)] == 0 || cwd[strlen(TRASH_DIR)] == '/')) {
        snprintf(cr[n].label, sizeof cr[n].label, "Trash");
        snprintf(cr[n].path, sizeof cr[n].path, "%s", TRASH_DIR);
        n++;
        rest = cwd + strlen(TRASH_DIR);
        snprintf(acc, sizeof acc, "%s", TRASH_DIR);
    } else if (!strncmp(cwd, "/home", 5) && (cwd[5] == 0 || cwd[5] == '/')) {
        snprintf(cr[n].label, sizeof cr[n].label, "Home");
        snprintf(cr[n].path, sizeof cr[n].path, "/home");
        n++;
        rest = cwd + 5;
        snprintf(acc, sizeof acc, "/home");
    } else if (!strncmp(cwd, "/linux", 6) && (cwd[6] == 0 || cwd[6] == '/')) {
        snprintf(cr[n].label, sizeof cr[n].label, "Linux files");
        snprintf(cr[n].path, sizeof cr[n].path, "/linux");
        n++;
        rest = cwd + 6;
        snprintf(acc, sizeof acc, "/linux");
    } else {
        snprintf(cr[n].label, sizeof cr[n].label, "Root");
        snprintf(cr[n].path, sizeof cr[n].path, "/");
        n++;
        acc[0] = 0;
    }
    while (*rest == '/') rest++;
    while (*rest && n < 14) {
        const char *sl = strchr(rest, '/');
        size_t l = sl ? (size_t)(sl - rest) : strlen(rest);
        if (l > NAME_MAX) l = NAME_MAX;
        size_t al = strlen(acc);
        snprintf(acc + al, sizeof acc - al, "/%.*s", (int)l, rest);
        snprintf(cr[n].label, sizeof cr[n].label, "%.*s", (int)l, rest);
        snprintf(cr[n].path, sizeof cr[n].path, "%s", acc);
        n++;
        rest += l;
        while (*rest == '/') rest++;
    }
    return n;
}

static void draw_chevron(struct surface *s, int x, int cy, uint32_t c)
{
    gfx_line_aa(s, x, cy - 4, x + 4, cy, c, 255);
    gfx_line_aa(s, x + 4, cy, x, cy + 4, c, 255);
}

static void draw_toolbar(struct ui *ui)
{
    struct surface *s = &ui->win->s;
    int w = s->w;
    int x = 12, y = 10;
    /* back / forward / up */
    struct rect b = { x, y, 32, 32 };
    if (nback) {
        if (ui_tool_button(ui, ID_BACK, b, &icons[ICON_BACK][ICON_16], NULL))
            go_back(ui);
    } else {
        gfx_image_tint(s, b.x + 8, b.y + 8, &icons[ICON_BACK][ICON_16], THEME_TEXT_FAINT, 255);
    }
    b.x += 34;
    if (nfwd) {
        if (ui_tool_button(ui, ID_FWD, b, &icons[ICON_FORWARD][ICON_16], NULL))
            go_fwd(ui);
    } else {
        gfx_image_tint(s, b.x + 8, b.y + 8, &icons[ICON_FORWARD][ICON_16], THEME_TEXT_FAINT, 255);
    }
    b.x += 34;
    if (strcmp(cwd, "/") != 0) {
        if (ui_tool_button(ui, ID_UP, b, &icons[ICON_UP][ICON_16], NULL))
            go_up(ui);
    } else {
        gfx_image_tint(s, b.x + 8, b.y + 8, &icons[ICON_UP][ICON_16], THEME_TEXT_FAINT, 255);
    }
    /* right side: view switcher + search */
    int vx = w - 12 - 32 * 2 - 2;
    struct rect lv = { vx, y, 32, 32 }, gv = { vx + 34, y, 32, 32 };
    if (!view_grid)
        gfx_rrect(s, lv.x, lv.y, lv.w, lv.h, 8, THEME_ACCENT, THEME_ACCENT_SOFT_A);
    else
        gfx_rrect(s, gv.x, gv.y, gv.w, gv.h, 8, THEME_ACCENT, THEME_ACCENT_SOFT_A);
    if (ui_tool_button(ui, ID_LIST, lv, &icons[ICON_LIST][ICON_16], NULL))
        view_grid = 0;
    if (ui_tool_button(ui, ID_GRID, gv, &icons[ICON_TILES][ICON_16], NULL))
        view_grid = 1;
    int sw = w > 760 ? 210 : 150;
    struct rect sr = { vx - 12 - sw, y, sw, 32 };
    ui_textbox(ui, ID_SEARCH, sr, search, sizeof search, "Search");
    refilter();
    if (!search[0] && ui->focus != ID_SEARCH)
        gfx_image_tint(s, sr.x + sr.w - 26, sr.y + 8, &icons[ICON_SEARCH][ICON_16], THEME_TEXT_FAINT, 255);
    /* breadcrumb / editable path */
    struct rect pr = { 12 + 34 * 3 + 6, y, sr.x - 12 - (12 + 34 * 3 + 6), 32 };
    if (path_edit) {
        if (ui_textbox(ui, ID_PATH, pr, path_buf, sizeof path_buf, "/path"))
            navigate(ui, path_buf, 0);
        if (ui->focus != ID_PATH)
            path_edit = false;
        return;
    }
    gfx_rrect(s, pr.x, pr.y, pr.w, pr.h, 8, THEME_SURFACE_RAISED, 255);
    gfx_rrect_outline(s, pr.x, pr.y, pr.w, pr.h, 8, THEME_LINE, 255);
    struct crumb cr[16];
    int n = build_crumbs(cr);
    int widths[16], total = 0;
    for (int i = 0; i < n; i++) {
        widths[i] = text_width(&font_ui, cr[i].label) + 18;
        total += widths[i] + 12;
    }
    int first = 0;
    while (first < n - 1 && total > pr.w - 24) {
        total -= widths[first] + 12;
        first++;
    }
    int cx = pr.x + 8;
    bool hit_seg = false;
    if (first > 0) {
        text_draw(s, cx, pr.y + (pr.h - font_ui.line_h) / 2, &font_ui, "...", THEME_TEXT_DIM);
        cx += text_width(&font_ui, "...") + 6;
    }
    for (int i = first; i < n; i++) {
        struct rect sg = { cx, pr.y + 4, widths[i], pr.h - 8 };
        bool hv = ui_hover(ui, sg);
        if (hv) {
            gfx_rrect(s, sg.x, sg.y, sg.w, sg.h, 6, 0xFFFFFF, 22);
            ui_cursor(ui, CURSOR_HAND);
            hit_seg = true;
            if (ui->pressed) {
                char tgt[PATH_MAX];
                snprintf(tgt, sizeof tgt, "%s", cr[i].path);
                navigate(ui, tgt, 0);
                return;
            }
        }
        text_draw_fit(s, sg.x + 9, pr.y + (pr.h - font_ui.line_h) / 2, sg.w - 12, &font_ui, cr[i].label,
                      i == n - 1 ? THEME_TEXT_HI : THEME_TEXT_DIM);
        cx += widths[i];
        if (i < n - 1) {
            draw_chevron(s, cx + 3, pr.y + pr.h / 2, THEME_TEXT_FAINT);
            cx += 12;
        }
    }
    if (!hit_seg && ui_hover(ui, pr) && ui->pressed) {
        path_edit = true;
        snprintf(path_buf, sizeof path_buf, "%s", cwd);
        ui->focus = ID_PATH;
    }
}

static void draw_sidebar(struct ui *ui, int h)
{
    struct surface *s = &ui->win->s;
    ui_sidebar(s, (struct rect){ 0, TOP_H, SIDEBAR_W, h - TOP_H });
    int y = TOP_H + 12;
    for (int i = 0; i < NPLACES; i++) {
        if (!places[i].label) {
            gfx_fill(s, 16, y + 4, SIDEBAR_W - 32, 1, THEME_LINE);
            y += 10;
            continue;
        }
        struct rect r = { 8, y, SIDEBAR_W - 16, 34 };
        bool sel = !strcmp(cwd, places[i].path);
        if (ui_row(ui, ID_PLACE + i, r, sel))
            navigate(ui, places[i].path, 0);
        gfx_image_tint(s, r.x + 12, r.y + (r.h - 16) / 2, &icons[places[i].icon][ICON_16],
                       sel ? THEME_ACCENT : THEME_TEXT_DIM, 255);
        text_draw_fit(s, r.x + 40, r.y + (r.h - font_ui.line_h) / 2, r.w - 48, &font_ui, places[i].label,
                      sel ? THEME_TEXT_HI : THEME_TEXT);
        y += 36;
    }
}

static void draw_empty(struct surface *s, struct rect area)
{
    int cx = area.x + area.w / 2, cy = area.y + area.h / 2 - 30;
    struct entry fe = { "", 0, 0, true, K_FOLDER, false };
    draw_file_icon(s, cx - 36, cy - 48, 72, &fe);
    gfx_blend(s, cx - 36, cy - 48, 72, 72, THEME_SURFACE_WINDOW, 150);
    const char *msg = search[0] ? "No results" : in_trash() ? "Trash is empty" : "This folder is empty";
    text_draw_center(s, (struct rect){ area.x, cy + 34, area.w, 24 }, &font_title, msg, THEME_TEXT_HI);
    const char *hint = search[0] ? "Try a different search." : in_trash() ? "Deleted files will show up here."
                                                                           : "Right-click to create a folder.";
    text_draw_center(s, (struct rect){ area.x, cy + 60, area.w, 20 }, &font_ui, hint, THEME_TEXT_DIM);
}

static void begin_item_click(struct ui *ui, int idx, int pos)
{
    (void)pos;
    if (ui->pressed) {
        bool already = entries[idx].sel && !(ui->mmods & (MOD_CTRL | MOD_SHIFT));
        if (!already || nselected() > 1)
            select_click(idx, ui->mmods);
        if (ui->dbl && last_click_idx == idx)
            open_entry(ui, idx);
        last_click_idx = idx;
        if (rename_idx >= 0 && rename_idx != idx)
            rename_idx = -1;
    }
    if (ui->rpressed) {
        if (!entries[idx].sel) {
            clear_sel();
            entries[idx].sel = true;
            anchor = idx;
        }
        menu_for_item(ui, ui->mx, ui->my);
    }
}

static void draw_list(struct ui *ui, struct rect area)
{
    struct surface *s = &ui->win->s;
    int namew = area.w - 150 - 120 - 100 - 16;
    if (namew < 160)
        namew = 160;
    int cx_date = area.x + 16 + namew, cx_type = cx_date + 150, cx_size = cx_type + 120;
    /* header */
    struct rect hdr = { area.x, area.y, area.w, HDR_H };
    static const char *const cols[4] = { "Name", "Modified", "Type", "Size" };
    int colx[4] = { area.x + 16 + 34, cx_date, cx_type, cx_size };
    int colw[4] = { namew - 34, 150, 120, 90 };
    for (int c = 0; c < 4; c++) {
        struct rect hr = { colx[c] - 6, hdr.y, colw[c], HDR_H };
        bool hv = ui_hover(ui, hr);
        if (hv) {
            gfx_rrect(s, hr.x, hr.y + 3, hr.w, hr.h - 6, 6, 0xFFFFFF, 14);
            ui_cursor(ui, CURSOR_HAND);
            if (ui->pressed) {
                if (sort_key == c)
                    sort_asc = !sort_asc;
                else {
                    sort_key = c;
                    sort_asc = true;
                }
                qsort(entries, (size_t)nentries, sizeof entries[0], cmp_entry);
                free_thumbs();
                refilter();
            }
        }
        int tw = text_draw(s, colx[c], hdr.y + (HDR_H - font_caps.line_h) / 2, &font_caps, cols[c],
                           sort_key == c ? THEME_TEXT_HI : THEME_TEXT_DIM);
        if (sort_key == c) {
            int ax = colx[c] + tw + 8, ay = hdr.y + HDR_H / 2;
            gfx_line_aa(s, ax, ay + (sort_asc ? 2 : -2), ax + 3, ay + (sort_asc ? -1 : 1), THEME_ACCENT, 255);
            gfx_line_aa(s, ax + 3, ay + (sort_asc ? -1 : 1), ax + 6, ay + (sort_asc ? 2 : -2), THEME_ACCENT, 255);
        }
    }
    gfx_fill(s, area.x, area.y + HDR_H - 1, area.w, 1, THEME_LINE);
    struct rect body = { area.x, area.y + HDR_H, area.w, area.h - HDR_H };
    int content_h = nvis * ROW_H + 8;
    if (want_visible) {
        int p = pos_of(first_selected());
        if (p >= 0) {
            if (p * ROW_H < scroll) scroll = p * ROW_H;
            if ((p + 1) * ROW_H + 8 > scroll + body.h) scroll = (p + 1) * ROW_H + 8 - body.h;
        }
        want_visible = false;
    }
    ui_scroll_area(ui, ID_SCROLL, body, content_h, &scroll);
    struct surface clip = *s;
    clip.clip = rect_intersect(s->clip, body);
    bool in_body = ui_hover(ui, body);
    int p0 = scroll / ROW_H;
    int hover_pos = -1;
    for (int p = p0; p < nvis; p++) {
        int ry = body.y + 4 + p * ROW_H - scroll;
        if (ry >= body.y + body.h)
            break;
        struct entry *e = &entries[vis[p]];
        struct rect rr = { body.x + 8, ry, body.w - 24, ROW_H - 2 };
        bool hv = in_body && ui_hover(ui, rr);
        if (hv)
            hover_pos = p;
        if (e->sel)
            gfx_rrect(&clip, rr.x, rr.y, rr.w, rr.h, 8, THEME_ACCENT, THEME_ACCENT_SOFT_A);
        else if (hv)
            gfx_rrect(&clip, rr.x, rr.y, rr.w, rr.h, 8, THEME_SURFACE_RAISED, 255);
        draw_file_icon(&clip, rr.x + 8, rr.y + (rr.h - 22) / 2, 22, e);
        int ty = rr.y + (rr.h - font_ui.line_h) / 2;
        if (rename_idx == vis[p]) {
            struct rect tb = { colx[0] - 6, rr.y + 2, namew - 34, rr.h - 4 };
            if (ui_textbox(ui, ID_RENAME, tb, rename_buf, sizeof rename_buf, NULL))
                commit_rename(ui);
            else if (ui->focus != ID_RENAME)
                rename_idx = -1;
        } else {
            text_draw_fit(&clip, colx[0], ty, namew - 40, &font_ui, e->name, THEME_TEXT_HI);
        }
        char tmp[40];
        fmt_time(e->mtime, tmp, sizeof tmp);
        text_draw_fit(&clip, colx[1], ty, 140, &font_ui, tmp, THEME_TEXT_DIM);
        text_draw_fit(&clip, colx[2], ty, 110, &font_ui, kind_label(e), THEME_TEXT_DIM);
        if (!e->dir) {
            human_size(e->size, tmp, sizeof tmp);
            text_draw_fit(&clip, colx[3], ty, 84, &font_ui, tmp, THEME_TEXT_DIM);
        }
    }
    if (hover_pos >= 0)
        begin_item_click(ui, vis[hover_pos], hover_pos);
    else if (in_body && ui->pressed && !ui_hover(ui, (struct rect){ body.x + body.w - 16, body.y, 16, body.h })) {
        clear_sel();
        rename_idx = -1;
    } else if (in_body && ui->rpressed) {
        clear_sel();
        menu_for_background(ui, ui->mx, ui->my);
    }
    if (!nvis)
        draw_empty(s, body);
}

static void draw_grid(struct ui *ui, struct rect area)
{
    struct surface *s = &ui->win->s;
    int cols = (area.w - 16) / TILE_W;
    if (cols < 1)
        cols = 1;
    grid_cols = cols;
    int rows = (nvis + cols - 1) / cols;
    int ox = area.x + 8 + (area.w - 16 - cols * TILE_W) / 2;
    int content_h = rows * TILE_H + 16;
    if (want_visible) {
        int p = pos_of(first_selected());
        if (p >= 0) {
            int ty = (p / cols) * TILE_H;
            if (ty < scroll) scroll = ty;
            if (ty + TILE_H + 16 > scroll + area.h) scroll = ty + TILE_H + 16 - area.h;
        }
        want_visible = false;
    }
    ui_scroll_area(ui, ID_SCROLL, area, content_h, &scroll);
    struct surface clip = *s;
    clip.clip = rect_intersect(s->clip, area);
    bool in_area = ui_hover(ui, area);
    int hover_pos = -1;
    int loads = 0;
    thumb_pending = false;
    for (int p = 0; p < nvis; p++) {
        int ty = area.y + 8 + (p / cols) * TILE_H - scroll;
        if (ty + TILE_H < area.y || ty > area.y + area.h)
            continue;
        int tx = ox + (p % cols) * TILE_W;
        struct entry *e = &entries[vis[p]];
        struct rect tr = { tx + 4, ty, TILE_W - 8, TILE_H - 6 };
        bool hv = in_area && ui_hover(ui, tr);
        if (hv)
            hover_pos = p;
        if (e->sel)
            gfx_rrect(&clip, tr.x, tr.y, tr.w, tr.h, 10, THEME_ACCENT, THEME_ACCENT_SOFT_A);
        else if (hv)
            gfx_rrect(&clip, tr.x, tr.y, tr.w, tr.h, 10, THEME_SURFACE_RAISED, 255);
        struct rect ib = { tr.x + (tr.w - 104) / 2, ty + 8, 104, 78 };
        if (e->kind == K_IMAGE) {
            if (thumb_state[vis[p]] == 0) {
                if (loads < 1) {
                    load_thumb(vis[p]);
                    loads++;
                } else {
                    thumb_pending = true;
                }
            }
            if (thumb_state[vis[p]] == 1)
                blit_thumb(&clip, ib, &thumbs[vis[p]]);
            else
                draw_file_icon(&clip, tr.x + (tr.w - 64) / 2, ty + 14, 64, e);
        } else {
            draw_file_icon(&clip, tr.x + (tr.w - 64) / 2, ty + 14, 64, e);
        }
        int ly = ty + 92;
        if (rename_idx == vis[p]) {
            struct rect tb = { tr.x + 2, ly - 2, tr.w - 4, 26 };
            if (ui_textbox(ui, ID_RENAME, tb, rename_buf, sizeof rename_buf, NULL))
                commit_rename(ui);
            else if (ui->focus != ID_RENAME)
                rename_idx = -1;
        } else {
            int nw = text_width(&font_ui, e->name);
            int maxw = tr.w - 8;
            int lx = tr.x + 4 + (nw < maxw ? (maxw - nw) / 2 : 0);
            text_draw_fit(&clip, lx, ly, maxw, &font_ui, e->name, THEME_TEXT_HI);
        }
    }
    if (hover_pos >= 0)
        begin_item_click(ui, vis[hover_pos], hover_pos);
    else if (in_area && ui->pressed && !ui_hover(ui, (struct rect){ area.x + area.w - 16, area.y, 16, area.h })) {
        clear_sel();
        rename_idx = -1;
    } else if (in_area && ui->rpressed) {
        clear_sel();
        menu_for_background(ui, ui->mx, ui->my);
    }
    if (!nvis)
        draw_empty(s, area);
}

static void draw_status(struct ui *ui, int w, int h)
{
    struct surface *s = &ui->win->s;
    gfx_fill(s, SIDEBAR_W, h - STATUS_H, w - SIDEBAR_W, STATUS_H, THEME_SURFACE_WINDOW);
    gfx_fill(s, SIDEBAR_W, h - STATUS_H, w - SIDEBAR_W, 1, THEME_LINE);
    char line[160];
    int n = nselected();
    if (status_flash > 0) {
        snprintf(line, sizeof line, "%s", flash_msg);
        status_flash--;
    } else if (n == 1) {
        int i = first_selected();
        char sz[32];
        human_size(entries[i].size, sz, sizeof sz);
        if (entries[i].dir)
            snprintf(line, sizeof line, "%d items   |   1 selected", nvis);
        else
            snprintf(line, sizeof line, "%d items   |   1 selected, %s", nvis, sz);
    } else if (n > 1) {
        uint64_t tot = 0;
        for (int i = 0; i < nentries; i++)
            if (entries[i].sel && !entries[i].dir)
                tot += entries[i].size;
        char sz[32];
        human_size(tot, sz, sizeof sz);
        snprintf(line, sizeof line, "%d items   |   %d selected, %s", nvis, n, sz);
    } else {
        snprintf(line, sizeof line, "%d item%s", nvis, nvis == 1 ? "" : "s");
    }
    text_draw_fit(s, SIDEBAR_W + 16, h - STATUS_H + (STATUS_H - font_ui.line_h) / 2, w - SIDEBAR_W - 32, &font_ui, line,
                  THEME_TEXT_DIM);
}

static void draw(struct ui *ui)
{
    struct surface *s = &ui->win->s;
    int w = s->w, h = s->h;
    gfx_fill(s, 0, 0, w, h, UI_BG);
    draw_toolbar(ui);
    draw_sidebar(ui, h);
    struct rect area = { SIDEBAR_W, TOP_H, w - SIDEBAR_W, h - TOP_H - STATUS_H };
    gfx_fill(s, SIDEBAR_W, TOP_H, w - SIDEBAR_W, 1, THEME_LINE);
    area.y += 1;
    area.h -= 1;
    if (view_grid)
        draw_grid(ui, area);
    else
        draw_list(ui, area);
    draw_status(ui, w, h);
    /* popups last */
    int m = ui_menu_run(ui, &menu);
    if (m)
        run_menu_action(ui, m);
    int d = ui_dialog_run(ui, &dlg);
    if (d) {
        if (dlg_kind == DLG_DELETE && d == 1)
            do_delete(ui);
        else if (dlg_kind == DLG_EMPTY && d == 1)
            do_empty_trash(ui);
        if (!dlg.open)
            dlg_kind = DLG_NONE;
    }
}

static void handle_key(struct ui *ui)
{
    if (ui->modal || !ui->key)
        return;
    int k = ui->key;
    bool typing = ui->focus == ID_SEARCH || ui->focus == ID_PATH || ui->focus == ID_RENAME;
    if (k == 27) {
        if (rename_idx >= 0) { rename_idx = -1; ui->focus = 0; }
        else if (path_edit) { path_edit = false; ui->focus = 0; }
        else if (search[0]) { search[0] = 0; ui->focus = 0; refilter(); }
        else clear_sel();
        return;
    }
    if (typing && !(ui->mods & MOD_ALT))
        return;
    if ((ui->mods & MOD_ALT) && k == WK_LEFT) { go_back(ui); return; }
    if ((ui->mods & MOD_ALT) && k == WK_RIGHT) { go_fwd(ui); return; }
    if ((ui->mods & MOD_ALT) && k == WK_UP) { go_up(ui); return; }
    if ((ui->mods & MOD_CTRL) && (k == 1 || k == 'a')) { run_menu_action(ui, M_SELALL); return; }
    if ((ui->mods & MOD_CTRL) && (k == 3 || k == 'c')) { copy_path(ui); return; }
    if (k == 12) { path_edit = true; snprintf(path_buf, sizeof path_buf, "%s", cwd); ui->focus = ID_PATH; return; }   /* Ctrl+L */
    if (k == 14 && !in_trash()) { new_folder(ui); return; }                                                        /* Ctrl+N */
    int cur = pos_of(first_selected());
    int step = 0;
    switch (k) {
    case WK_F2: start_rename(ui); return;
    case WK_F5: reload(); return;
    case WK_DELETE: request_delete(ui); return;
    case '\n': case '\r':
        if (first_selected() >= 0)
            open_entry(ui, first_selected());
        return;
    case '\b': case 127: go_up(ui); return;
    case WK_UP:    step = view_grid ? -grid_cols : -1; break;
    case WK_DOWN:  step = view_grid ? grid_cols : 1; break;
    case WK_LEFT:  step = view_grid ? -1 : 0; break;
    case WK_RIGHT: step = view_grid ? 1 : 0; break;
    case WK_HOME:  cur = -1; step = 1; break;
    case WK_END:   cur = nvis; step = -1; break;
    case WK_PGUP:  step = -8; break;
    case WK_PGDN:  step = 8; break;
    default: return;
    }
    if (!nvis || !step)
        return;
    int np = cur < 0 && step < 0 ? 0 : cur + step;
    if (cur < 0 && step > 0)
        np = step == 1 && k == WK_HOME ? 0 : 0;
    if (np < 0) np = 0;
    if (np >= nvis) np = nvis - 1;
    clear_sel();
    entries[vis[np]].sel = true;
    anchor = vis[np];
    want_visible = true;
}

static void reap_children(void)
{
    int status_code;
    while (waitpid(-1, &status_code, WNOHANG) > 0)
        ;
}

int main(int argc, char **argv)
{
    struct window w;
    struct ui ui = { 0 };
    ensure_dirs();
    if (win_open(&w, "Files", 900, 580, ICON_FILES, WIN_RESIZABLE) < 0)
        return 1;
    sys_win_ctl(w.id, WINCTL_SET_MIN, (unsigned long)((620 << 16) | 380));
    ui.win = &w;

    struct stat st;
    const char *start = argc > 1 ? argv[1] : "/home";
    if (stat(start, &st) < 0 || !S_ISDIR(st.st_mode))
        start = "/home";
    snprintf(cwd, sizeof cwd, "%s", start);
    reload();
    snprintf(path_buf, sizeof path_buf, "%s", cwd);
    update_title(&w);

    draw(&ui);
    ui_end(&ui);
    win_present(&w);

    for (;;) {
        struct win_event ev;
        int tmo = thumb_pending ? 5 : status_flash > 0 ? 100 : 2000;
        tmo = ui_timeout(&ui, tmo);
        int r = win_wait(&w, &ev, tmo);
        if (r < 0)
            break;
        if (r > 0) {
            if (ev.type == WEV_CLOSE)
                break;
            ui_feed(&ui, &ev);
            if (ev.type == WEV_KEY)
                handle_key(&ui);
        }
        reap_children();
        draw(&ui);
        ui_end(&ui);
        win_present(&w);
    }
    free_thumbs();
    win_close(&w);
    return 0;
}
