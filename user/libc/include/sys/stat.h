#ifndef _SYS_STAT_H
#define _SYS_STAT_H

#include <sys/types.h>
#include <monis/abi.h>

/* Monis: POSIX mode-bit constants. Monis's own stat()/mkdir() do not
 * interpret permission bits, but third-party code (e.g. vendored NetSurf)
 * uses these constants as open()/mkdir() arguments. */
#define S_IRUSR  0000400
#define S_IWUSR  0000200
#define S_IXUSR  0000100
#define S_IRWXU  (S_IRUSR | S_IWUSR | S_IXUSR)
#define S_IRGRP  0000040
#define S_IWGRP  0000020
#define S_IXGRP  0000010
#define S_IRWXG  (S_IRGRP | S_IWGRP | S_IXGRP)
#define S_IROTH  0000004
#define S_IWOTH  0000002
#define S_IXOTH  0000001
#define S_IRWXO  (S_IROTH | S_IWOTH | S_IXOTH)

int stat(const char *path, struct stat *st);
int fstat(int fd, struct stat *st);
int mkdir(const char *path, mode_t mode);

#endif
