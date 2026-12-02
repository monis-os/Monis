/* notify: post a toast (docs/design/rail.md #5) via WINCTL_NOTIFY, for
 * testing the Rail toast UI from a shell without a GUI window of its own --
 * the kernel falls back to the Terminal accent (kernel/gui/gui.c
 * gui_app_ctl, WINCTL_NOTIFY case).
 *
 * usage: notify [-l info|warning|error|complete] <title> [body]
 * The level (WP-293) picks the toast's system sound; without it the toast plays the notification sound.
 */
#include <stdio.h>
#include <string.h>
#include <gui.h>
#include <monis/abi.h>
#include <monis/i18n.h>

int main(int argc, char **argv)
{
    int level = NOTIFY_PLAIN;
    if (argc > 2 && !strcmp(argv[1], "-l")) {
        level = !strcmp(argv[2], "info") ? NOTIFY_INFO : !strcmp(argv[2], "warning") ? NOTIFY_WARNING :
                !strcmp(argv[2], "error") ? NOTIFY_ERROR : !strcmp(argv[2], "complete") ? NOTIFY_COMPLETE : NOTIFY_PLAIN;
        argc -= 2;
        argv += 2;
    }
    if (argc < 2) {
        fprintf(stderr, "%s", T("usage: notify <title> [body]\n"));
        return 1;
    }
    win_notify_level(NULL, argv[1], argc > 2 ? argv[2] : "", level);
    return 0;
}
