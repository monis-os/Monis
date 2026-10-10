/* UTF-8 helpers shared by the kernel and programs (WP-290: real Turkish text).
 * Implemented in shared/utf8.c. */
#ifndef MONIS_UTF8_H
#define MONIS_UTF8_H

#include <stdint.h>
#include <stdbool.h>

#define UCP_REPLACEMENT 0xFFFD

/* one UTF-8 sequence from s (n >= 1 bytes available): returns the bytes consumed (>= 1);
 * an invalid, overlong or truncated sequence consumes 1 byte and yields U+FFFD
 * (defined in shared/gfx.c) */
int utf8_next(const char *s, int n, uint32_t *cp);
int utf8_encode(uint32_t cp, char *out);             /* 1..4 bytes, no NUL; invalid cp -> U+FFFD */
int utf8_prev(const char *s, int pos);               /* start offset of the character that ends at byte pos */
int utf8_count(const char *s, int n);                /* number of characters (n < 0: NUL terminated) */
int utf8_trunc(const char *s, int maxbytes);         /* longest prefix <= maxbytes that does not cut a character */
bool utf8_valid(const char *s, int n);

/* Turkish-aware case mapping (I <-> dotless i, dotted I <-> i), Latin-1 and Latin Extended-A */
uint32_t tr_lower(uint32_t cp);
uint32_t tr_upper(uint32_t cp);
/* lower case and without diacritics: dotted/dotless i both become i, s-cedilla s, ... */
uint32_t fold_cp(uint32_t cp);
/* does `hay` contain `needle`, ignoring case and diacritics? An empty needle matches. */
bool utf8_contains_fold(const char *hay, const char *needle);
/* alphabetical Turkish order (c < c-cedilla < d, g < g-breve < h, dotless i < i, ...), case-insensitive
 * first, upper case after lower case on a tie */
int utf8_cmp_tr(const char *a, const char *b);

/* The terminal grid keeps one byte per cell (a CP437 glyph index). The Turkish letters and a few
 * symbols that CP437 lacks live in reserved cell values 1..14 (their glyphs are in the fonts). */
uint8_t term_slot_for_cp(uint32_t cp);               /* 0: none */
uint32_t term_cp_for_slot(uint8_t cell);             /* 0: not a slot */

#endif
