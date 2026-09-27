/* Monis: scandir/alphasort built on opendir/readdir/closedir -- Monis has
 * no native scandir syscall. Needed by vendored third-party code (NetSurf
 * directory-listing fetcher). */
#include <dirent.h>
#include <stdlib.h>
#include <string.h>

int alphasort(const struct dirent **a, const struct dirent **b)
{
    return strcmp((*a)->d_name, (*b)->d_name);
}

int scandir(const char *path, struct dirent ***namelist,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **))
{
    DIR *d = opendir(path);
    if (!d)
        return -1;

    struct dirent **list = NULL;
    size_t n = 0, cap = 0;
    struct dirent *ent;

    while ((ent = readdir(d)) != NULL) {
        if (filter && !filter(ent))
            continue;

        if (n == cap) {
            size_t newcap = cap ? cap * 2 : 16;
            struct dirent **nl = realloc(list, newcap * sizeof(*nl));
            if (!nl) {
                for (size_t i = 0; i < n; i++)
                    free(list[i]);
                free(list);
                closedir(d);
                return -1;
            }
            list = nl;
            cap = newcap;
        }

        struct dirent *copy = malloc(sizeof(*copy));
        if (!copy) {
            for (size_t i = 0; i < n; i++)
                free(list[i]);
            free(list);
            closedir(d);
            return -1;
        }
        memcpy(copy, ent, sizeof(*copy));
        list[n++] = copy;
    }

    closedir(d);

    if (compar && n > 1) {
        qsort(list, n, sizeof(*list), (int (*)(const void *, const void *))compar);
    }

    *namelist = list;
    return (int)n;
}
