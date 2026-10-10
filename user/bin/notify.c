/* notify: post a toast (docs/design/rail.md #5) via WINCTL_NOTIFY, for
 * testing the Rail toast UI from a shell without a GUI window of its own --
 * the kernel falls back to the Terminal accent (kernel/gui/gui.c
 * gui_app_ctl, WINCTL_NOTIFY case).
 *
 * usage: notify <title> [body]
 */
#include <stdio.h>
#include <gui.h>
#include <monis/i18n.h>

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "%s", T("usage: notify <title> [body]\n"));
        return 1;
    }
    win_notify(NULL, argv[1], argc > 2 ? argv[2] : "");
    return 0;
}
