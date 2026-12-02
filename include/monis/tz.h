/* Time zones (WP-224): one small TZif v2+ reader shared by the kernel (clock paths), libc
 * (localtime), Settings and the host-side unit test. Header only, no libc needed.
 *
 * It works on a caller-owned buffer holding the whole TZif file: 64-bit transitions, and the
 * POSIX TZ footer for every instant after the last transition. Anything malformed makes
 * tzif_parse() fail and tz_offset_utc() then answers 0 (UTC). */
#ifndef MONIS_TZ_H
#define MONIS_TZ_H

#include <stdint.h>
#include <stddef.h>

#define TZ_ZONEINFO_DIR "/linux/usr/share/zoneinfo"
#define TZ_NAME_MAX     48

struct tz_rule {            /* one POSIX rule date: Mm.w.d, Jn or n, plus the time of day */
    int kind;               /* 0 = Mm.w.d, 1 = Jn (1..365, no leap day), 2 = n (0..365) */
    int m, w, d;
    int n;
    int time;               /* seconds after local midnight, may be negative or > 24 h */
};

struct tz_posix {
    int ok;                 /* parsed */
    int has_dst;
    int std_off;            /* seconds east of UTC (POSIX sign already flipped) */
    int dst_off;
    struct tz_rule start, end;
};

struct tzif {
    int valid;
    const uint8_t *trans;   /* timecnt * 8, big endian */
    const uint8_t *idx;     /* timecnt */
    const uint8_t *types;   /* typecnt * 6: int32 utoff, uint8 isdst, uint8 abbrind */
    uint32_t timecnt, typecnt;
    struct tz_posix foot;
};

static inline uint32_t tz_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline int64_t tz_be64(const uint8_t *p)
{
    return (int64_t)((uint64_t)tz_be32(p) << 32 | tz_be32(p + 4));
}

/* days since 1970-01-01 of a civil date */
static inline int64_t tz_days(int64_t y, int64_t m, int64_t d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static inline int tz_is_leap(int64_t y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

/* civil year of a day count */
static inline int64_t tz_year_of(int64_t days)
{
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t m = mp < 10 ? mp + 3 : mp - 9;
    return y + (m <= 2);
}

/* ---- POSIX TZ string (the TZif footer) ----------------------------------- */

static inline int tz_p_name(const char **s)
{
    const char *p = *s;
    if (*p == '<') {
        p++;
        while (*p && *p != '>')
            p++;
        if (*p != '>')
            return -1;
        p++;
    } else {
        int n = 0;
        while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) {
            p++;
            n++;
        }
        if (n < 3)
            return -1;
    }
    *s = p;
    return 0;
}

static inline int tz_p_num(const char **s, int *v, int maxv)
{
    const char *p = *s;
    int n = 0, x = 0;
    while (*p >= '0' && *p <= '9') {
        x = x * 10 + (*p - '0');
        if (x > 100000)
            return -1;
        p++;
        n++;
    }
    if (!n || x > maxv)
        return -1;
    *v = x;
    *s = p;
    return 0;
}

/* [+-]hh[:mm[:ss]] -> seconds (sign kept) */
static inline int tz_p_hms(const char **s, int *out, int maxh)
{
    const char *p = *s;
    int sign = 1, h, m = 0, sec = 0;
    if (*p == '+' || *p == '-') {
        sign = *p == '-' ? -1 : 1;
        p++;
    }
    if (tz_p_num(&p, &h, maxh) < 0)
        return -1;
    if (*p == ':') {
        p++;
        if (tz_p_num(&p, &m, 59) < 0)
            return -1;
        if (*p == ':') {
            p++;
            if (tz_p_num(&p, &sec, 59) < 0)
                return -1;
        }
    }
    *out = sign * (h * 3600 + m * 60 + sec);
    *s = p;
    return 0;
}

static inline int tz_p_rule(const char **s, struct tz_rule *r)
{
    const char *p = *s;
    r->time = 7200;
    if (*p == 'M') {
        p++;
        r->kind = 0;
        if (tz_p_num(&p, &r->m, 12) < 0 || r->m < 1 || *p++ != '.')
            return -1;
        if (tz_p_num(&p, &r->w, 5) < 0 || r->w < 1 || *p++ != '.')
            return -1;
        if (tz_p_num(&p, &r->d, 6) < 0)
            return -1;
    } else if (*p == 'J') {
        p++;
        r->kind = 1;
        if (tz_p_num(&p, &r->n, 365) < 0 || r->n < 1)
            return -1;
    } else {
        r->kind = 2;
        if (tz_p_num(&p, &r->n, 365) < 0)
            return -1;
    }
    if (*p == '/') {
        p++;
        if (tz_p_hms(&p, &r->time, 167) < 0)
            return -1;
    }
    *s = p;
    return 0;
}

static inline int tz_posix_parse(struct tz_posix *z, const char *s)
{
    z->ok = 0;
    z->has_dst = 0;
    if (!s || !*s)
        return -1;
    if (*s == ':')
        return -1;
    if (tz_p_name(&s) < 0)
        return -1;
    int off;
    if (tz_p_hms(&s, &off, 24) < 0)
        return -1;
    z->std_off = -off;
    z->dst_off = z->std_off;
    if (*s) {
        if (tz_p_name(&s) < 0)
            return -1;
        z->has_dst = 1;
        z->dst_off = z->std_off + 3600;
        if (*s && *s != ',') {
            if (tz_p_hms(&s, &off, 24) < 0)
                return -1;
            z->dst_off = -off;
        }
        if (*s != ',')
            return -1;                  /* DST without rules: not used by TZif footers */
        s++;
        if (tz_p_rule(&s, &z->start) < 0 || *s++ != ',' || tz_p_rule(&s, &z->end) < 0 || *s)
            return -1;
    }
    z->ok = 1;
    return 0;
}

/* local day number (days since epoch) the rule falls on in year y */
static inline int64_t tz_rule_day(const struct tz_rule *r, int64_t y)
{
    if (r->kind == 0) {
        int64_t first = tz_days(y, r->m, 1);
        int wd = (int)((first % 7 + 11) % 7);          /* 1970-01-01 = Thursday = 4 */
        int64_t day = first + ((r->d - wd + 7) % 7) + (int64_t)(r->w - 1) * 7;
        int64_t next = tz_days(r->m == 12 ? y + 1 : y, r->m == 12 ? 1 : r->m + 1, 1);
        while (day >= next)
            day -= 7;
        return day;
    }
    int64_t jan1 = tz_days(y, 1, 1);
    if (r->kind == 1)
        return jan1 + r->n - 1 + (tz_is_leap(y) && r->n >= 60 ? 1 : 0);
    return jan1 + r->n;
}

static inline int tz_posix_offset(const struct tz_posix *z, int64_t t, int *isdst)
{
    if (isdst)
        *isdst = 0;
    if (!z->has_dst)
        return z->std_off;
    int64_t lt = t + z->std_off;
    int64_t y = tz_year_of(lt / 86400 - (lt % 86400 < 0));
    int64_t s = tz_rule_day(&z->start, y) * 86400 + z->start.time - z->std_off;
    int64_t e = tz_rule_day(&z->end, y) * 86400 + z->end.time - z->dst_off;
    int dst = s < e ? (t >= s && t < e) : !(t >= e && t < s);
    if (isdst)
        *isdst = dst;
    return dst ? z->dst_off : z->std_off;
}

/* ---- TZif ------------------------------------------------------------------ */

/* Parses the v2+ block of a TZif file in buf. Returns 0 on success. buf must stay alive. */
static inline int tzif_parse(struct tzif *z, const uint8_t *b, size_t len)
{
    z->valid = 0;
    z->timecnt = z->typecnt = 0;
    z->foot.ok = 0;
    if (len < 44 || b[0] != 'T' || b[1] != 'Z' || b[2] != 'i' || b[3] != 'f' || b[4] < '2')
        return -1;
    /* v1 block: skip it */
    uint32_t isut = tz_be32(b + 20), isstd = tz_be32(b + 24), leap = tz_be32(b + 28);
    uint32_t tc = tz_be32(b + 32), ty = tz_be32(b + 36), cc = tz_be32(b + 40);
    if (tc > 100000 || ty > 1000 || cc > 100000 || leap > 100000 || isut > 1000 || isstd > 1000)
        return -1;
    size_t v1 = (size_t)tc * 5 + (size_t)ty * 6 + cc + (size_t)leap * 8 + isstd + isut;
    size_t pos = 44 + v1;
    if (pos + 44 > len || b[pos] != 'T' || b[pos + 1] != 'Z' || b[pos + 2] != 'i' || b[pos + 3] != 'f')
        return -1;
    const uint8_t *h = b + pos;
    isut = tz_be32(h + 20), isstd = tz_be32(h + 24), leap = tz_be32(h + 28);
    tc = tz_be32(h + 32), ty = tz_be32(h + 36), cc = tz_be32(h + 40);
    if (tc > 100000 || ty > 1000 || cc > 100000 || leap > 100000 || isut > 1000 || isstd > 1000 || ty == 0)
        return -1;
    size_t body = (size_t)tc * 9 + (size_t)ty * 6 + cc + (size_t)leap * 12 + isstd + isut;
    pos += 44;
    if (pos + body > len)
        return -1;
    z->trans = b + pos;
    z->idx = b + pos + (size_t)tc * 8;
    z->types = z->idx + tc;
    z->timecnt = tc;
    z->typecnt = ty;
    for (uint32_t i = 0; i < tc; i++)
        if (z->idx[i] >= ty)
            return -1;
    pos += body;
    /* footer: "\n<posix>\n" */
    if (pos < len && b[pos] == '\n') {
        char f[72];
        size_t n = 0;
        for (size_t i = pos + 1; i < len && b[i] != '\n' && n < sizeof f - 1; i++)
            f[n++] = (char)b[i];
        f[n] = 0;
        tz_posix_parse(&z->foot, f);
    }
    z->valid = 1;
    return 0;
}

/* UTC offset in seconds (east positive) at UTC instant t. UTC when the zone is not valid. */
static inline int tzif_offset(const struct tzif *z, int64_t t, int *isdst)
{
    if (isdst)
        *isdst = 0;
    if (!z || !z->valid)
        return 0;
    uint32_t tc = z->timecnt;
    int type;
    if (tc && t >= tz_be64(z->trans + (size_t)(tc - 1) * 8) && z->foot.ok)
        return tz_posix_offset(&z->foot, t, isdst);
    if (tc == 0 || t < tz_be64(z->trans)) {
        type = 0;
        if (tc == 0 && z->foot.ok)
            return tz_posix_offset(&z->foot, t, isdst);
    } else {
        uint32_t lo = 0, hi = tc;                  /* last transition <= t */
        while (hi - lo > 1) {
            uint32_t mid = (lo + hi) / 2;
            if (tz_be64(z->trans + (size_t)mid * 8) <= t)
                lo = mid;
            else
                hi = mid;
        }
        type = z->idx[lo];
    }
    const uint8_t *ty = z->types + (size_t)type * 6;
    if (isdst)
        *isdst = ty[4] != 0;
    return (int32_t)tz_be32(ty);
}

/* Valid zone names are relative paths of [A-Za-z0-9_+-/]; no "..", no leading '/' or '.'. */
static inline int tz_name_ok(const char *n)
{
    size_t l = 0;
    if (!n || !*n || *n == '/' || *n == '.')
        return 0;
    for (; n[l]; l++) {
        char c = n[l];
        if (l >= TZ_NAME_MAX - 1)
            return 0;
        if (c == '.' && n[l + 1] == '.')
            return 0;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
              c == '+' || c == '-' || c == '/'))
            return 0;
    }
    return 1;
}

#endif
