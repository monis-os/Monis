#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <monis/tz.h>
static uint8_t buf[65536];
static int load(const char *dir, const char *name, size_t *n)
{
    char p[512]; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb"); if (!f) return -1;
    *n = fread(buf, 1, sizeof buf, f); fclose(f); return 0;
}
static long bad, total;
static int check(const char *dir, const char *name, int verbose)
{
    size_t n; struct tzif z;
    if (load(dir, name, &n) || tzif_parse(&z, buf, n)) { printf("PARSE FAIL %s\n", name); return 1; }
    setenv("TZDIR", dir, 1);
    char tzv[128]; snprintf(tzv, sizeof tzv, ":%s", name); setenv("TZ", tzv, 1); tzset();
    long b0 = bad, t0 = total;
    static const long long ranges[][3] = { {1767225600LL, 1798761600LL, 1800}, /* 2026 */
        {2208988800LL, 2240611200LL, 1800}, /* 2040 */
        {-1000000000LL, 1767225600LL, 86400*3+1234}, {2240611200LL, 4000000000LL, 86400*2+777}, {-2000000000LL,-1000000000LL, 86400*5+11} };
    for (int r = 0; r < 5; r++)
        for (long long t = ranges[r][0]; t < ranges[r][1]; t += ranges[r][2]) {
            time_t tt = t; struct tm tm; localtime_r(&tt, &tm);
            int dst; int off = tzif_offset(&z, t, &dst);
            total++;
            if (off != tm.tm_gmtoff || (dst != 0) != (tm.tm_isdst > 0)) {
                if (bad++ < 5) printf("MISMATCH %s t=%lld ours=%d/%d glibc=%ld/%d\n", name, t, off, dst, tm.tm_gmtoff, tm.tm_isdst);
            }
        }
    if (verbose) printf("%-24s samples=%ld mismatches=%ld\n", name, total - t0, bad - b0);
    return 0;
}
int main(int argc, char **argv)
{
    const char *dir = argv[1];
    static const char *z[] = { "Europe/Istanbul","Europe/Berlin","America/New_York","America/Sao_Paulo","Australia/Lord_Howe","Asia/Kolkata","Asia/Kathmandu","Pacific/Chatham","America/St_Johns","UTC", NULL };
    for (int i = 0; z[i]; i++) check(dir, z[i], 1);
    /* edge instants: Berlin 2026 and 2040 */
    { size_t n; struct tzif t; load(dir, "Europe/Berlin", &n); tzif_parse(&t, buf, n); int d;
      long long e[] = { 1774749599LL, 1774749600LL, 1792889999LL, 1792890000LL, 2216250000LL, 2216253599LL };
      for (int i=0;i<6;i++){ int o=tzif_offset(&t,e[i],&d); printf("Berlin t=%lld off=%d dst=%d\n", e[i], o, d);} }
    /* the whole tree */
    FILE *l = popen(argc > 2 ? argv[2] : "true", "r"); char line[256]; int files = 0; long fb = bad;
    while (l && fgets(line, sizeof line, l)) { line[strcspn(line, "\n")] = 0; files++; check(dir, line, 0); }
    if (l) pclose(l);
    printf("tree: %d zone files, new mismatches %ld\n", files, bad - fb);
    /* malformed input must not crash */
    srand(1); size_t n; load(dir, "Europe/Berlin", &n); uint8_t orig[8192]; memcpy(orig, buf, n);
    int ok = 0;
    for (int i = 0; i < 20000; i++) { memcpy(buf, orig, n); int k = 1 + rand()%4; while (k--) buf[rand()%n] = rand(); size_t m = rand()%3 ? n : (size_t)rand()%n;
        struct tzif t; if (tzif_parse(&t, buf, m) == 0) { tzif_offset(&t, 1234567890, NULL); tzif_offset(&t, -9e15, NULL); tzif_offset(&t, 9e15, NULL); ok++; } }
    printf("fuzz: 20000 corrupt files, %d parsed, no crash\n", ok);
    printf("TOTAL samples=%ld mismatches=%ld\n", total, bad);
    return bad != 0;
}
