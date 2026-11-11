/* gtk-hello: a minimal GTK3 program (WP-204 client 3): menu bar, label, entry, button.
 * Build: see build.sh (pkg-config gtk+-3.0). */
#include <gtk/gtk.h>

static int clicks;

static void on_click(GtkWidget *w, gpointer label)
{
    char buf[64];
    (void)w;
    clicks++;
    snprintf(buf, sizeof buf, "Button clicked %d time%s", clicks, clicks == 1 ? "" : "s");
    gtk_label_set_text(GTK_LABEL(label), buf);
}

static void on_changed(GtkEditable *e, gpointer label)
{
    char buf[256];
    snprintf(buf, sizeof buf, "Typed: %s", gtk_entry_get_text(GTK_ENTRY(e)));
    gtk_label_set_text(GTK_LABEL(label), buf);
}

static void on_quit(GtkWidget *w, gpointer data) { (void)w; (void)data; gtk_main_quit(); }

int main(int argc, char **argv)
{
    gtk_init(&argc, &argv);
    GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(win), "GTK3 hello");
    gtk_window_set_default_size(GTK_WINDOW(win), 420, 240);
    g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), 10);
    gtk_container_add(GTK_CONTAINER(win), vbox);

    GtkWidget *bar = gtk_menu_bar_new();
    GtkWidget *file = gtk_menu_item_new_with_label("File");
    GtkWidget *menu = gtk_menu_new();
    GtkWidget *quit = gtk_menu_item_new_with_label("Quit");
    g_signal_connect(quit, "activate", G_CALLBACK(on_quit), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_menu_item_new_with_label("About"));
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), quit);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(file), menu);
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), file);
    gtk_box_pack_start(GTK_BOX(vbox), bar, FALSE, FALSE, 0);

    GtkWidget *label = gtk_label_new("Hello from GTK3 on Monis");
    gtk_box_pack_start(GTK_BOX(vbox), label, TRUE, TRUE, 0);
    GtkWidget *entry = gtk_entry_new();
    g_signal_connect(entry, "changed", G_CALLBACK(on_changed), label);
    gtk_box_pack_start(GTK_BOX(vbox), entry, FALSE, FALSE, 0);
    GtkWidget *button = gtk_button_new_with_label("Click me");
    g_signal_connect(button, "clicked", G_CALLBACK(on_click), label);
    gtk_box_pack_start(GTK_BOX(vbox), button, FALSE, FALSE, 0);

    gtk_widget_show_all(win);
    gtk_main();
    return 0;
}
