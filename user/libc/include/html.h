/* A forgiving HTML parser: turns real-world (often broken) HTML into a tree of
 * elements and text nodes for the browser. No scripts, no CSS. */
#ifndef _HTML_H
#define _HTML_H

#include <stddef.h>

enum { HN_DOCUMENT, HN_ELEMENT, HN_TEXT };

struct html_attr {
    char *name;                    /* lower case */
    char *value;                   /* entities decoded, UTF-8; "" for bare attributes */
};

struct html_node {
    int type;
    char tag[16];                  /* HN_ELEMENT: lower-case name, truncated to 15 chars */
    struct html_attr *attrs;
    int nattrs;
    char *text;                    /* HN_TEXT: UTF-8, entities decoded, whitespace as in the source */
    struct html_node *parent, *first, *last, *next;
};

/* Parses len bytes of UTF-8 (or Windows-1252 when the input is not valid
 * UTF-8). Returns the HN_DOCUMENT root, or NULL when out of memory. */
struct html_node *html_parse(const char *src, size_t len);
void html_free(struct html_node *root);
const char *html_attr(const struct html_node *n, const char *name);   /* NULL if absent */
/* The document title (text of the first <title>), whitespace collapsed; "" if none. */
const char *html_title(const struct html_node *root, char *buf, size_t n);

#endif
