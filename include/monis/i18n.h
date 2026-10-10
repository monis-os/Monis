/* LumOS i18n (WP-291): the UI is written in English; T("English text") returns the text in the
 * current language.  The table is generated at build time from scripts/i18n/tr.tsv, so a
 * string that has no entry is shown as written (English).  T() takes a string literal (or any
 * string that is itself a key); it returns a pointer that stays valid forever, so it can be
 * passed straight to draw calls, snprintf formats and window titles.  printf-style keys are
 * translated as a whole ("%d files" -> "%d dosya"); the generator checks that the conversions
 * match.  Kernel and user programs share this header and shared/i18n.c. */
#ifndef MONIS_I18N_H
#define MONIS_I18N_H

enum { LANG_EN = 0, LANG_TR = 1 };

int i18n_current(void);                 /* the active language: kernel variable / user cache */
const char *i18n_tr(const char *en);    /* translation of en, or en itself */
const char *i18n_tr_lang(int lang, const char *en);   /* the same for an explicit language */
const char *i18n_code(int lang);        /* "en" / "tr" */
int i18n_from_code(const char *code);   /* "tr" -> LANG_TR, anything else LANG_EN */

#define T(s) i18n_tr(s)
#define N_(s) s                         /* marks a key in a static table; translate with T() at use */

void i18n_set(int lang);                /* kernel only: switch now (the GUI repaints and tells the apps) */
int i18n_refresh(void);                 /* user only: re-read the system language; 1 when it changed */

#endif
