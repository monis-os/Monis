/* user/bin/files.c - graphical file manager built on libgui. */
#include <gui.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <monis.h>

#define MAX_ENTRIES 256
#define MAX_HIST    32

struct entry {
    char name[NAME_MAX + 1];
    uint64_t size;
    uint32_t type;   /* DT_DIR or DT_REG etc */
};

static char cwd[PATH_MAX] = "/";
static char path_buf[PATH_MAX];             /* toolbar path textbox */
static struct entry entries[MAX_ENTRIES];
static int nentries;
static int selected = -1;
static int scroll_off;
static char status[128] = "";

static char hist[MAX_HIST][PATH_MAX];
static int hist_n;

static bool confirm_delete;

/* --- helpers --------------------------------------------------------- */

static void set_status(const char *s)
{
    strncpy(status, s, sizeof(status) - 1);
    status[sizeof(status) - 1] = 0;
}

static void join_path(char *out, size_t cap, const char *dir, const char *name)
{
    size_t len = strlen(dir);
    if (len > 0 && dir[len - 1] == '/')
        snprintf(out, cap, "%s%s", dir, name);
    else
        snprintf(out, cap, "%s/%s", dir, name);
}

static bool has_suffix(const char *name, const char *suf)
{
    size_t nl = strlen(name), sl = strlen(suf);
    return nl >= sl && strcmp(name + nl - sl, suf) == 0;
}

static bool is_text_name(const char *name)
{
    return has_suffix(name, ".txt") || has_suffix(name, ".c") || has_suffix(name, ".h") ||
           has_suffix(name, ".md") || has_suffix(name, ".sh") || has_suffix(name, ".cfg");
}

static void human_size(uint64_t sz, char *out, size_t cap)
{
    if (sz < 1024) {
        snprintf(out, cap, "%llu B", (unsigned long long)sz);
    } else if (sz < 1024ULL * 1024) {
        uint64_t k10 = sz * 10 / 1024;
        snprintf(out, cap, "%llu.%llu KiB", (unsigned long long)(k10 / 10), (unsigned long long)(k10 % 10));
    } else {
        uint64_t m10 = sz * 10 / (1024 * 1024);
        snprintf(out, cap, "%llu.%llu MiB", (unsigned long long)(m10 / 10), (unsigned long long)(m10 % 10));
    }
}

static int cmp_entry(const void *pa, const void *pb)
{
    const struct entry *a = pa, *b = pb;
    bool ad = a->type == DT_DIR, bd = b->type == DT_DIR;
    if (ad != bd)
        return ad ? -1 : 1;
    return strcmp(a->name, b->name);
}

/* Reload the directory listing for cwd; on failure keeps the old listing. */
static bool reload(void)
{
    DIR *d = opendir(cwd);
    if (!d) {
        set_status("cannot open directory");
        return false;
    }
    nentries = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && nentries < MAX_ENTRIES) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        struct entry *e = &entries[nentries];
        strncpy(e->name, ent->d_name, sizeof(e->name) - 1);
        e->name[sizeof(e->name) - 1] = 0;
        e->type = ent->d_type;
        char full[PATH_MAX];
        join_path(full, sizeof(full), cwd, ent->d_name);
        struct stat st;
        if (stat(full, &st) == 0) {
            e->size = st.st_size;
            e->type = S_ISDIR(st.st_mode) ? DT_DIR : DT_REG;
        } else {
            e->size = 0;
        }
        nentries++;
    }
    closedir(d);
    qsort(entries, nentries, sizeof(struct entry), cmp_entry);
    if (selected >= nentries)
        selected = nentries ? nentries - 1 : -1;
    strncpy(path_buf, cwd, sizeof(path_buf) - 1);
    path_buf[sizeof(path_buf) - 1] = 0;
    char msg[64];
    snprintf(msg, sizeof(msg), "%d item%s", nentries, nentries == 1 ? "" : "s");
    set_status(msg);
    return true;
}

static void update_title(struct window *w)
{
    const char *base = strrchr(cwd, '/');
    base = (base && base[1]) ? base + 1 : cwd;
    char title[64];
    snprintf(title, sizeof(title), "Files - %s", base);
    win_set_title(w, title);
}

/* Navigate to a new directory, pushing the old one onto history. */
static void navigate(struct window *w, const char *dir, bool push_hist)
{
    struct stat st;
    if (stat(dir, &st) < 0 || !S_ISDIR(st.st_mode)) {
        set_status("not a directory");
        return;
    }
    if (push_hist && strcmp(cwd, dir) != 0 && hist_n < MAX_HIST) {
        strncpy(hist[hist_n], cwd, PATH_MAX - 1);
        hist[hist_n][PATH_MAX - 1] = 0;
        hist_n++;
    }
    strncpy(cwd, dir, sizeof(cwd) - 1);
    cwd[sizeof(cwd) - 1] = 0;
    selected = -1;
    scroll_off = 0;
    confirm_delete = false;
    reload();
    update_title(w);
}

static void go_up(struct window *w)
{
    if (strcmp(cwd, "/") == 0)
        return;
    char parent[PATH_MAX];
    strncpy(parent, cwd, sizeof(parent) - 1);
    parent[sizeof(parent) - 1] = 0;
    size_t len = strlen(parent);
    while (len > 1 && parent[len - 1] == '/')
        parent[--len] = 0;
    char *slash = strrchr(parent, '/');
    if (slash == parent)
        slash[1] = 0;
    else if (slash)
        *slash = 0;
    navigate(w, parent, true);
}

static void go_back(struct window *w)
{
    if (hist_n == 0)
        return;
    hist_n--;
    navigate(w, hist[hist_n], false);
}

static void launch_file(const char *full)
{
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[3] = { (char *)"/bin/notes", (char *)full, NULL };
        execv("/bin/notes", argv);
        _exit(1);
    }
}

static void open_selected(struct window *w)
{
    if (selected < 0 || selected >= nentries)
        return;
    char full[PATH_MAX];
    join_path(full, sizeof(full), cwd, entries[selected].name);
    if (entries[selected].type == DT_DIR)
        navigate(w, full, true);
    else
        launch_file(full);
}

static void delete_selected(void)
{
    if (selected < 0 || selected >= nentries)
        return;
    char full[PATH_MAX];
    join_path(full, sizeof(full), cwd, entries[selected].name);
    int rc;
    if (entries[selected].type == DT_DIR)
        rc = rmdir(full);
    else
        rc = unlink(full);
    if (rc < 0)
        set_status("delete failed");
    else
        set_status("deleted");
    confirm_delete = false;
    reload();
}

static bool name_taken(const char *name)
{
    for (int i = 0; i < nentries; i++)
        if (strcmp(entries[i].name, name) == 0)
            return true;
    return false;
}

static void new_folder(void)
{
    char name[NAME_MAX + 1];
    char full[PATH_MAX];
    strcpy(name, "New folder");
    int n = 2;
    while (name_taken(name)) {
        snprintf(name, sizeof(name), "New folder %d", n++);
        if (n > 999)
            return;
    }
    join_path(full, sizeof(full), cwd, name);
    if (mkdir(full, 0777) < 0) {
        set_status("cannot create folder");
        return;
    }
    reload();
    for (int i = 0; i < nentries; i++) {
        if (strcmp(entries[i].name, name) == 0) {
            selected = i;
            break;
        }
    }
    set_status("folder created");
}

/* --- drawing ----------------------------------------------------------- */

#define TOOLBAR_H 44
#define SIDEBAR_W 200   /* docs/design/rail.md #7: sidebars are 200px, surface.rail */
#define HEADER_H  26
#define ROW_H     28
#define STATUS_H  26
#define CONFIRM_H 40

struct place { const char *label; const char *path; int icon; };
static const struct place places[] = {
    { "Home",     "/home", ICON_USER },
    { "Root",     "/",     ICON_FOLDER },
    { "Programs", "/bin",  ICON_FOLDER },
    { "Devices",  "/dev",  ICON_FOLDER },
    { "System",   "/proc", ICON_FOLDER },
};
#define NPLACES (int)(sizeof(places) / sizeof(places[0]))

static int list_rows(int list_h)
{
    int rows = (list_h - HEADER_H) / ROW_H;
    return rows > 0 ? rows : 0;
}

static void draw(struct ui *ui)
{
    struct surface *s = &ui->win->s;
    int w = s->w, h = s->h;
    gfx_fill(s, 0, 0, w, h, UI_BG);

    bool show_confirm = confirm_delete;
    int status_y = h - STATUS_H;
    int confirm_y = status_y - (show_confirm ? CONFIRM_H : 0);

    /* toolbar */
    struct rect tb = { 0, 0, w, TOOLBAR_H };
    gfx_fill(s, tb.x, tb.y, tb.w, tb.h, UI_PANEL);
    int tx = 6;
    struct rect back_r = { tx, 6, 32, 32 };
    if (ui_tool_button(ui, 1, back_r, NULL, "<"))
        go_back(ui->win);
    tx += 36;
    struct rect up_r = { tx, 6, 32, 32 };
    if (ui_tool_button(ui, 2, up_r, NULL, "^"))
        go_up(ui->win);
    tx += 36;
    struct rect home_r = { tx, 6, 60, 32 };
    if (ui_tool_button(ui, 3, home_r, &icons[ICON_USER][ICON_16], "Home"))
        navigate(ui->win, "/home", true);
    tx += 64;

    int newfolder_w = 90, delete_w = 70;
    int path_w = w - tx - newfolder_w - delete_w - 24;
    if (path_w < 60) path_w = 60;
    struct rect path_r = { tx, 6, path_w, 32 };
    if (ui_textbox(ui, 4, path_r, path_buf, sizeof(path_buf), "/path"))
        navigate(ui->win, path_buf, true);
    tx += path_w + 8;

    struct rect newf_r = { tx, 6, newfolder_w, 32 };
    if (ui_button(ui, 5, newf_r, "New folder", false))
        new_folder();
    tx += newfolder_w + 8;

    struct rect del_r = { tx, 6, delete_w, 32 };
    bool have_sel = selected >= 0 && selected < nentries;
    if (have_sel && ui_button(ui, 6, del_r, "Delete", false))
        confirm_delete = true;

    /* sidebar */
    struct rect sb = { 0, TOOLBAR_H, SIDEBAR_W, h - TOOLBAR_H };
    ui_sidebar(s, sb);
    int py = sb.y + 8;
    for (int i = 0; i < NPLACES; i++) {
        struct rect pr = { sb.x + 4, py, sb.w - 8, ROW_H };
        bool sel = strcmp(cwd, places[i].path) == 0;
        if (ui_row(ui, 100 + i, pr, sel))
            navigate(ui->win, places[i].path, true);
        gfx_image(s, pr.x + 8, pr.y + (pr.h - 16) / 2, &icons[places[i].icon][ICON_16], 255);
        text_draw(s, pr.x + 32, pr.y + (pr.h - font_ui.line_h) / 2, &font_ui,
                  places[i].label, sel ? UI_TEXT : UI_DIM);
        py += ROW_H;
    }

    /* main list area */
    int list_x = SIDEBAR_W, list_y = TOOLBAR_H;
    int list_w = w - SIDEBAR_W, list_h = confirm_y - TOOLBAR_H;
    if (list_h < HEADER_H) list_h = HEADER_H;

    struct rect hdr = { list_x, list_y, list_w, HEADER_H };
    gfx_fill(s, hdr.x, hdr.y, hdr.w, hdr.h, UI_PANEL);
    int name_w = list_w - 220;
    if (name_w < 80) name_w = 80;
    text_draw(s, hdr.x + 40, hdr.y + (HEADER_H - font_ui.line_h) / 2, &font_ui, "Name", UI_DIM);
    text_draw(s, hdr.x + 40 + name_w, hdr.y + (HEADER_H - font_ui.line_h) / 2, &font_ui, "Size", UI_DIM);
    text_draw(s, hdr.x + 40 + name_w + 100, hdr.y + (HEADER_H - font_ui.line_h) / 2, &font_ui, "Type", UI_DIM);

    struct rect list_r = { list_x, list_y + HEADER_H, list_w, list_h - HEADER_H };
    struct surface clip = *s;
    clip.clip = rect_intersect(s->clip, list_r);

    int rows_visible = list_rows(list_h);
    if (ui_hover(ui, list_r) && ui->wheel)
        scroll_off -= ui->wheel;
    if (selected >= 0) {
        if (selected < scroll_off) scroll_off = selected;
        if (selected >= scroll_off + rows_visible) scroll_off = selected - rows_visible + 1;
    }
    int max_off = nentries - rows_visible;
    if (max_off < 0) max_off = 0;
    if (scroll_off > max_off) scroll_off = max_off;
    if (scroll_off < 0) scroll_off = 0;

    for (int row = 0; row < rows_visible; row++) {
        int i = scroll_off + row;
        if (i >= nentries) break;
        struct entry *e = &entries[i];
        struct rect rr = { list_x + 2, list_r.y + row * ROW_H, list_w - 4, ROW_H };
        bool sel = (i == selected);
        bool clicked = ui_row(ui, 300 + i, rr, sel);
        bool dbl = clicked && ui->dbl;
        if (clicked) {
            selected = i;
            confirm_delete = false;
        }
        int icon = ICON_FILE;
        if (e->type == DT_DIR)
            icon = ICON_FOLDER;
        else if (strncmp(cwd, "/bin", 4) == 0)
            icon = ICON_APP;
        else if (is_text_name(e->name))
            icon = ICON_FILE_TEXT;
        gfx_image(&clip, rr.x + 10, rr.y + (ROW_H - 16) / 2, &icons[icon][ICON_16], 255);
        text_draw_fit(&clip, rr.x + 40, rr.y + (ROW_H - font_ui.line_h) / 2, name_w - 8, &font_ui, e->name, UI_TEXT);
        if (e->type != DT_DIR) {
            char sz[32];
            human_size(e->size, sz, sizeof(sz));
            text_draw(&clip, rr.x + 40 + name_w, rr.y + (ROW_H - font_ui.line_h) / 2, &font_ui, sz, UI_DIM);
        }
        const char *kind;
        if (e->type == DT_DIR) kind = "Folder";
        else if (strncmp(cwd, "/bin", 4) == 0) kind = "Program";
        else if (is_text_name(e->name)) kind = "Text file";
        else kind = "File";
        text_draw(&clip, rr.x + 40 + name_w + 100, rr.y + (ROW_H - font_ui.line_h) / 2, &font_ui, kind, UI_DIM);
        if (dbl)
            open_selected(ui->win);
    }

    /* confirmation bar */
    if (show_confirm) {
        struct rect cb = { SIDEBAR_W, confirm_y, w - SIDEBAR_W, CONFIRM_H };
        gfx_fill(s, cb.x, cb.y, cb.w, cb.h, UI_PANEL);
        const char *msg = "Delete selected item?";
        text_draw(s, cb.x + 12, cb.y + (CONFIRM_H - font_ui.line_h) / 2, &font_ui, msg, UI_TEXT);
        struct rect ok_r = { cb.x + cb.w - 170, cb.y + 5, 80, CONFIRM_H - 10 };
        struct rect cancel_r = { cb.x + cb.w - 84, cb.y + 5, 76, CONFIRM_H - 10 };
        if (ui_button(ui, 7, ok_r, "Delete", true))
            delete_selected();
        if (ui_button(ui, 8, cancel_r, "Cancel", false))
            confirm_delete = false;
    }

    /* status bar */
    struct rect stb = { 0, status_y, w, STATUS_H };
    gfx_fill(s, stb.x, stb.y, stb.w, stb.h, UI_PANEL);
    text_draw(s, stb.x + 10, stb.y + (STATUS_H - font_ui.line_h) / 2, &font_ui, status, UI_DIM);
}

static void handle_key(struct ui *ui)
{
    if (ui->focus == 4)  /* path textbox has its own key handling */
        return;
    switch (ui->key) {
    case WK_UP:
        if (selected > 0) selected--;
        else if (nentries > 0) selected = 0;
        break;
    case WK_DOWN:
        if (selected < nentries - 1) selected++;
        break;
    case '\n': case '\r':
        open_selected(ui->win);
        break;
    case '\b': case 127:
        go_up(ui->win);
        break;
    case WK_DELETE:
        if (selected >= 0 && selected < nentries)
            confirm_delete = true;
        break;
    }
}

static void reap_children(void)
{
    int status_code;
    while (waitpid(-1, &status_code, WNOHANG) > 0)
        ;
}

int main(void)
{
    struct window w;
    struct ui ui = { 0 };
    if (win_open(&w, "Files", 680, 460, ICON_FILES, WIN_RESIZABLE) < 0)
        return 1;
    ui.win = &w;

    if (!getcwd(cwd, sizeof(cwd)) || !cwd[0])
        strcpy(cwd, "/");
    reload();
    update_title(&w);

    draw(&ui);
    ui_end(&ui);
    win_present(&w);

    for (;;) {
        struct win_event ev;
        int r = win_wait(&w, &ev, 2000);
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
    win_close(&w);
    return 0;
}
