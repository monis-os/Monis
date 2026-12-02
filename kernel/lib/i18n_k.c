/* Kernel side of i18n (WP-291): the active language.  LumOS is a Turkish OS, so Turkish is the
 * default until Settings (--apply at boot) sets the saved "lang=" value. */
#include "lib.h"
#include "gui.h"
#include <monis/i18n.h>

static volatile int cur_lang = LANG_EN;

int i18n_current(void)
{
    return cur_lang;
}

void i18n_set(int lang)
{
    lang = lang == LANG_TR ? LANG_TR : LANG_EN;
    if (lang == cur_lang)
        return;
    cur_lang = lang;
    gui_lang_changed();
}
