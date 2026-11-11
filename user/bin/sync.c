/* sync: save /home to the USB stick right now.  sync -v also shows details. */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <monis.h>
#include <monis/i18n.h>

int main(int argc, char **argv)
{
    int verbose = argc > 1 && !strcmp(argv[1], "-v");
    if (monis_sync() < 0) {
        if (errno == ENODEV)
            fprintf(stderr, "%s", T("sync: no Monis data partition; files are kept in memory only\n"));
        else
            fprintf(stderr, "sync: %s\n", strerror(errno));
        return 1;
    }
    struct storage_info si;
    if (storage_info(&si) < 0 || !si.state)
        return 0;
    printf(T("Saved /home: %u files, %lu KiB (snapshot #%lu)\n"), si.files,
           (unsigned long)(si.used_bytes >> 10), (unsigned long)si.generation);
    if (verbose)
        printf(T("Device: %s\nData partition: %lu MiB, snapshot space %lu MiB\n"), si.device,
               (unsigned long)(si.partition_bytes >> 20), (unsigned long)(si.capacity_bytes >> 20));
    return 0;
}
