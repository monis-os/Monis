#ifndef _DIRENT_H
#define _DIRENT_H

#include <monis/abi.h>

typedef struct {
    int fd;
    struct dirent ent;
} DIR;

DIR *opendir(const char *path);
struct dirent *readdir(DIR *d);
int closedir(DIR *d);

/* Monis: scandir/alphasort built on top of opendir/readdir (there is no
 * native scandir syscall). */
int scandir(const char *path, struct dirent ***namelist,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **));
int alphasort(const struct dirent **a, const struct dirent **b);

#endif
