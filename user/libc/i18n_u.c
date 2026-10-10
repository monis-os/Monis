/* User side of i18n (WP-291): the language comes from the kernel (sysinfo.lang), read once and
 * cached.  GUI programs call i18n_refresh() whenever a WEV_RESIZE arrives (the kernel sends one
 * to every window when the language is switched), so they follow a switch without a restart. */
#include <string.h>
#include <monis.h>
#include <monis/abi.h>
#include <monis/i18n.h>

static int cur_lang = -1;

int i18n_refresh(void)
{
    struct sysinfo si;
    int old = cur_lang;
    cur_lang = LANG_TR;                         /* the default: LumOS is a Turkish OS */
    if (sysinfo(&si) == 0)
        cur_lang = si.lang[0] == 'e' ? LANG_EN : LANG_TR;
    return old != cur_lang;
}

int i18n_current(void)
{
    if (cur_lang < 0)
        i18n_refresh();
    return cur_lang;
}
