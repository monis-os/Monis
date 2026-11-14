/* Minimal read-only ACPI DSDT/SSDT AML evaluator for AC (_PSR) and Battery (_STA, _BIF/_BIX, _BST).
 * Resolves EmbeddedControl OperationRegions, Fields, Names, and Methods from the machine's own
 * ACPI tables instead of guessing vendor-specific EC RAM offsets. */
#include "acpi_bat.h"

#ifdef HOST_TEST
#include <string.h>
#else
#include "lib.h"
#endif

#define AML_MAX_REGIONS 256
#define AML_MAX_FIELDS  4096
#define AML_MAX_METHODS 2048
#define AML_MAX_NAMES   2048
#define AML_MAX_DEPTH   8
#define AML_MAX_STEPS   4096
#define AML_MAX_PKG     16

struct aml_region {
    char path[64];
    uint8_t space;        /* 0=SystemMemory, 1=SystemIO, 3=EmbeddedControl */
    uint64_t offset;
    uint64_t len;
};

struct aml_field {
    char path[64];
    int16_t region_idx;
    uint32_t bit_off;
    uint16_t bit_len;
};

struct aml_method {
    char path[64];
    const uint8_t *code;
    uint32_t len;
    uint8_t nargs;
};

enum aml_val_kind {
    VAL_NONE = 0,
    VAL_INT,
    VAL_STR,
    VAL_BUF,
    VAL_PKG,
};

struct aml_val {
    enum aml_val_kind kind;
    uint64_t i;
    char str[16];
    uint8_t buf[32];
    uint8_t buf_len;
    uint8_t pkg_cnt;
    uint64_t pkg_int[AML_MAX_PKG];
};

struct aml_name {
    char path[64];
    struct aml_val val;
};

static struct aml_region s_regions[AML_MAX_REGIONS];
static int s_nregions;
static struct aml_field s_fields[AML_MAX_FIELDS];
static int s_nfields;
static struct aml_method s_methods[AML_MAX_METHODS];
static int s_nmethods;
static struct aml_name s_names[AML_MAX_NAMES];
static int s_nnames;

static char s_ac_scope[64];
static char s_bat_scope[64];
static struct acpi_bat_ops s_ops;
static bool s_ready;

static bool is_lead_name_char(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') || c == '_';
}

/* Decode raw ACPI PkgLength integer at *pp without bounds-checking it as a byte span. */
static bool read_pkg_len_raw(const uint8_t **pp, const uint8_t *end, uint32_t *out_len, uint32_t *out_hdr)
{
    const uint8_t *p = *pp;
    if (p >= end)
        return false;
    uint8_t b0 = p[0];
    uint8_t n = (b0 >> 6) & 3;
    if (p + 1 + n > end)
        return false;
    uint32_t len;
    if (n == 0) {
        len = b0 & 0x3F;
    } else {
        len = b0 & 0x0F;
        for (uint8_t i = 0; i < n; i++)
            len |= (uint32_t)p[1 + i] << (4 + 8 * i);
    }
    *pp = p + 1 + n;
    if (out_len)
        *out_len = len;
    if (out_hdr)
        *out_hdr = 1 + n;
    return true;
}

/* Decode ACPI PkgLength at *pp (not exceeding end). Returns total package end pointer or NULL on error. */
static const uint8_t *read_pkg_len(const uint8_t **pp, const uint8_t *end, uint32_t *out_len)
{
    const uint8_t *orig = *pp;
    uint32_t len = 0, hdr = 0;
    if (!read_pkg_len_raw(pp, end, &len, &hdr))
        return NULL;
    const uint8_t *pkg_end = orig + len;
    if (pkg_end > end || len < hdr)
        return NULL;
    if (out_len)
        *out_len = len;
    return pkg_end;
}

/* Join a single 4-char NameSeg onto a scope path (dot-separated, starting with '\'). */
static void push_seg(char *scope, size_t sz, const char *seg4)
{
    size_t l = strlen(scope);
    if (l + 6 >= sz)
        return;
    if (l > 1)
        scope[l++] = '.';
    for (int i = 0; i < 4; i++)
        scope[l++] = seg4[i];
    scope[l] = 0;
}

static void pop_seg(char *scope)
{
    size_t l = strlen(scope);
    if (l <= 1)
        return;
    while (l > 1 && scope[l - 1] != '.')
        l--;
    if (l > 1 && scope[l - 1] == '.')
        l--;
    scope[l] = 0;
}

/* Parse an AML NameString and resolve it relative to `cur_scope` into `out_path`. */
static bool parse_namestring(const uint8_t **pp, const uint8_t *end, const char *cur_scope,
                             char *out_path, size_t out_sz, bool *out_single_seg)
{
    const uint8_t *p = *pp;
    if (p >= end)
        return false;

    char tmp[64];
    bool rooted = false;
    int parents = 0;
    if (*p == '\\') {
        rooted = true;
        p++;
    } else {
        while (p < end && *p == '^') {
            parents++;
            p++;
        }
    }
    if (p >= end)
        return false;

    if (rooted) {
        tmp[0] = '\\';
        tmp[1] = 0;
    } else {
        strlcpy(tmp, cur_scope, sizeof tmp);
        for (int i = 0; i < parents; i++)
            pop_seg(tmp);
    }

    uint8_t nseg = 0;
    if (*p == 0x00) {
        p++;
        nseg = 0;
    } else if (*p == 0x2E) {
        p++;
        nseg = 2;
    } else if (*p == 0x2F) {
        p++;
        if (p >= end)
            return false;
        nseg = *p++;
    } else if (is_lead_name_char(*p)) {
        nseg = 1;
    } else {
        return false;
    }

    if (p + (size_t)nseg * 4 > end)
        return false;
    for (uint8_t i = 0; i < nseg; i++) {
        push_seg(tmp, sizeof tmp, (const char *)(p + i * 4));
    }
    p += (size_t)nseg * 4;
    *pp = p;
    strlcpy(out_path, tmp, out_sz);
    if (out_single_seg)
        *out_single_seg = (!rooted && parents == 0 && nseg == 1);
    return true;
}

static int find_region(const char *path)
{
    for (int i = 0; i < s_nregions; i++)
        if (strcmp(s_regions[i].path, path) == 0)
            return i;
    return -1;
}

static int find_field_exact(const char *path)
{
    for (int i = 0; i < s_nfields; i++)
        if (strcmp(s_fields[i].path, path) == 0)
            return i;
    return -1;
}

static int find_method_exact(const char *path)
{
    for (int i = 0; i < s_nmethods; i++)
        if (strcmp(s_methods[i].path, path) == 0)
            return i;
    return -1;
}

static int find_name_exact(const char *path)
{
    for (int i = 0; i < s_nnames; i++)
        if (strcmp(s_names[i].path, path) == 0)
            return i;
    return -1;
}

/* Search exact path, or if `single_seg`, walk up parent scopes per ACPI rules. */
static int lookup_any(const char *cur_scope, const char *path, bool single_seg,
                      int (*finder)(const char *))
{
    int idx = finder(path);
    if (idx >= 0 || !single_seg)
        return idx;
    /* Extract the 4-char seg at the end of `path` */
    size_t plen = strlen(path);
    if (plen < 4)
        return -1;
    const char *seg = path + plen - 4;
    char probe[64];
    strlcpy(probe, cur_scope, sizeof probe);
    for (;;) {
        pop_seg(probe);
        char cand[64];
        strlcpy(cand, probe, sizeof cand);
        push_seg(cand, sizeof cand, seg);
        idx = finder(cand);
        if (idx >= 0)
            return idx;
        if (strlen(probe) <= 1)
            break;
    }
    return -1;
}

/* Parse a simple constant integer / DataObject without side effects (for scanning pass). */
static bool parse_simple_data(const uint8_t **pp, const uint8_t *end, struct aml_val *out)
{
    const uint8_t *p = *pp;
    if (p >= end)
        return false;
    memset(out, 0, sizeof *out);
    uint8_t op = *p++;
    if (op == 0x00) { out->kind = VAL_INT; out->i = 0; *pp = p; return true; }
    if (op == 0x01) { out->kind = VAL_INT; out->i = 1; *pp = p; return true; }
    if (op == 0xFF) { out->kind = VAL_INT; out->i = 0xFFFFFFFFFFFFFFFFULL; *pp = p; return true; }
    if (op == 0x0A && p + 1 <= end) { out->kind = VAL_INT; out->i = p[0]; *pp = p + 1; return true; }
    if (op == 0x0B && p + 2 <= end) {
        out->kind = VAL_INT;
        out->i = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
        *pp = p + 2;
        return true;
    }
    if (op == 0x0C && p + 4 <= end) {
        out->kind = VAL_INT;
        out->i = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        *pp = p + 4;
        return true;
    }
    if (op == 0x0E && p + 8 <= end) {
        uint64_t v = 0;
        for (int i = 0; i < 8; i++)
            v |= (uint64_t)p[i] << (8 * i);
        out->kind = VAL_INT;
        out->i = v;
        *pp = p + 8;
        return true;
    }
    if (op == 0x0D) {
        const uint8_t *s = p;
        while (p < end && *p != 0)
            p++;
        if (p >= end)
            return false;
        size_t sl = (size_t)(p - s);
        if (sl >= sizeof out->str)
            sl = sizeof out->str - 1;
        memcpy(out->str, s, sl);
        out->str[sl] = 0;
        out->kind = VAL_STR;
        *pp = p + 1;
        return true;
    }
    if (op == 0x11) { /* BufferOp */
        const uint8_t *bend = read_pkg_len(&p, end, NULL);
        if (!bend)
            return false;
        out->kind = VAL_BUF;
        *pp = bend;
        return true;
    }
    if (op == 0x12 || op == 0x13) { /* PackageOp / VarPackageOp */
        const uint8_t *pend = read_pkg_len(&p, end, NULL);
        if (!pend || p >= pend)
            return false;
        uint8_t cnt = *p++;
        out->kind = VAL_PKG;
        out->pkg_cnt = cnt > AML_MAX_PKG ? AML_MAX_PKG : cnt;
        for (uint8_t i = 0; i < cnt && p < pend; i++) {
            struct aml_val elem;
            if (!parse_simple_data(&p, pend, &elem))
                break;
            if (i < AML_MAX_PKG && elem.kind == VAL_INT)
                out->pkg_int[i] = elem.i;
        }
        *pp = pend;
        return true;
    }
    return false;
}

static bool is_hid_match(const struct aml_val *v, const char *str_id, uint32_t eisa_id)
{
    if (v->kind == VAL_STR && strcmp(v->str, str_id) == 0)
        return true;
    if (v->kind == VAL_INT && eisa_id != 0 && (uint32_t)v->i == eisa_id)
        return true;
    return false;
}

static void scan_aml_block(const uint8_t *p, const uint8_t *end, const char *scope)
{
    while (p < end) {
        uint8_t op = *p;
        if (op == 0x10) { /* ScopeOp */
            const uint8_t *save = p;
            p++;
            const uint8_t *bend = read_pkg_len(&p, end, NULL);
            if (!bend) { p = save + 1; continue; }
            char ns[64];
            if (parse_namestring(&p, bend, scope, ns, sizeof ns, NULL))
                scan_aml_block(p, bend, ns);
            p = bend;
        } else if (op == 0x14) { /* MethodOp */
            const uint8_t *save = p;
            p++;
            const uint8_t *bend = read_pkg_len(&p, end, NULL);
            if (!bend) { p = save + 1; continue; }
            char mp[64];
            if (parse_namestring(&p, bend, scope, mp, sizeof mp, NULL) && p < bend) {
                uint8_t flags = *p++;
                if (s_nmethods < AML_MAX_METHODS) {
                    struct aml_method *m = &s_methods[s_nmethods++];
                    strlcpy(m->path, mp, sizeof m->path);
                    m->code = p;
                    m->len = (uint32_t)(bend - p);
                    m->nargs = flags & 7;
                }
            }
            p = bend;
        } else if (op == 0x15) { /* ExternalOp */
            p++;
            char dummy[64];
            if (parse_namestring(&p, end, scope, dummy, sizeof dummy, NULL) && p + 2 <= end)
                p += 2;
        } else if (op == 0x11 || op == 0x12 || op == 0x13) { /* Buffer / Package / VarPackage */
            const uint8_t *save = p;
            p++;
            const uint8_t *bend = read_pkg_len(&p, end, NULL);
            p = bend ? bend : (save + 1);
        } else if (op == 0x08) { /* NameOp */
            p++;
            char np[64];
            if (!parse_namestring(&p, end, scope, np, sizeof np, NULL))
                continue;
            struct aml_val v;
            if (!parse_simple_data(&p, end, &v)) {
                if (p < end && (*p == 0x11 || *p == 0x12 || *p == 0x13)) {
                    p++;
                    const uint8_t *bend = read_pkg_len(&p, end, NULL);
                    if (bend)
                        p = bend;
                }
                continue;
            }
            if (s_nnames < AML_MAX_NAMES) {
                struct aml_name *nm = &s_names[s_nnames++];
                strlcpy(nm->path, np, sizeof nm->path);
                nm->val = v;
            }
            size_t nl = strlen(np);
            if (nl >= 5 && strcmp(np + nl - 5, "._HID") == 0) {
                if (is_hid_match(&v, "ACPI0003", 0) && !s_ac_scope[0])
                    strlcpy(s_ac_scope, scope, sizeof s_ac_scope);
                else if (is_hid_match(&v, "PNP0C0A", 0x0A0CD041U) && !s_bat_scope[0])
                    strlcpy(s_bat_scope, scope, sizeof s_bat_scope);
            }
        } else if (op == 0x5B && p + 1 < end) { /* ExtOpPrefix */
            uint8_t eop = p[1];
            if (eop == 0x82 || eop == 0x83 || eop == 0x84 || eop == 0x85) {
                /* DeviceOp, ProcessorOp, PowerResOp, ThermalZoneOp */
                const uint8_t *save = p;
                p += 2;
                const uint8_t *bend = read_pkg_len(&p, end, NULL);
                if (!bend) { p = save + 2; continue; }
                char ns[64];
                if (parse_namestring(&p, bend, scope, ns, sizeof ns, NULL)) {
                    if (eop == 0x83 && p + 6 <= bend)
                        p += 6;
                    else if (eop == 0x84 && p + 3 <= bend)
                        p += 3;
                    scan_aml_block(p, bend, ns);
                }
                p = bend;
            } else if (eop == 0x80) { /* OpRegionOp */
                p += 2;
                char rp[64];
                if (!parse_namestring(&p, end, scope, rp, sizeof rp, NULL) || p >= end)
                    continue;
                uint8_t space = *p++;
                struct aml_val off_v = {0}, len_v = {0};
                if (!parse_simple_data(&p, end, &off_v)) {
                    char dummy[64];
                    parse_namestring(&p, end, scope, dummy, sizeof dummy, NULL);
                }
                if (!parse_simple_data(&p, end, &len_v)) {
                    char dummy[64];
                    parse_namestring(&p, end, scope, dummy, sizeof dummy, NULL);
                }
                if (s_nregions < AML_MAX_REGIONS) {
                    struct aml_region *r = &s_regions[s_nregions++];
                    strlcpy(r->path, rp, sizeof r->path);
                    r->space = space;
                    r->offset = off_v.i;
                    r->len = len_v.i;
                }
            } else if (eop == 0x81) { /* FieldOp */
                const uint8_t *save = p;
                p += 2;
                const uint8_t *bend = read_pkg_len(&p, end, NULL);
                if (!bend) { p = save + 2; continue; }
                char rp[64];
                bool single = false;
                if (parse_namestring(&p, bend, scope, rp, sizeof rp, &single) && p < bend) {
                    p++; /* FieldFlags */
                    int ridx = lookup_any(scope, rp, single, find_region);
                    uint32_t bit_off = 0;
                    while (p < bend) {
                        uint8_t fb = *p;
                        if (fb == 0x00) {
                            p++;
                            uint32_t skip_bits = 0;
                            if (!read_pkg_len_raw(&p, bend, &skip_bits, NULL))
                                break;
                            bit_off += skip_bits;
                        } else if (fb == 0x01) {
                            p += (p + 3 <= bend) ? 3 : (size_t)(bend - p);
                        } else if (fb == 0x02) {
                            p++;
                            if (p < bend && (*p == 0x00 || *p == 0x11)) {
                                struct aml_val dummy;
                                if (!parse_simple_data(&p, bend, &dummy))
                                    break;
                            } else {
                                char dummy[64];
                                if (!parse_namestring(&p, bend, scope, dummy, sizeof dummy, NULL))
                                    break;
                            }
                        } else if (fb == 0x03) {
                            p += (p + 4 <= bend) ? 4 : (size_t)(bend - p);
                        } else if (is_lead_name_char(fb) && p + 4 <= bend) {
                            char fp[64];
                            strlcpy(fp, scope, sizeof fp);
                            push_seg(fp, sizeof fp, (const char *)p);
                            p += 4;
                            uint32_t blen = 0;
                            if (!read_pkg_len_raw(&p, bend, &blen, NULL))
                                break;
                            if (ridx >= 0 && s_nfields < AML_MAX_FIELDS) {
                                struct aml_field *f = &s_fields[s_nfields++];
                                strlcpy(f->path, fp, sizeof f->path);
                                f->region_idx = (int16_t)ridx;
                                f->bit_off = bit_off;
                                f->bit_len = (uint16_t)blen;
                            }
                            bit_off += blen;
                        } else {
                            break;
                        }
                    }
                }
                p = bend;
            } else if (eop == 0x86 || eop == 0x87) { /* IndexFieldOp / BankFieldOp */
                const uint8_t *save = p;
                p += 2;
                const uint8_t *bend = read_pkg_len(&p, end, NULL);
                p = bend ? bend : (save + 2);
            } else if (eop == 0x01 || eop == 0x02) { /* MutexOp / EventOp */
                p += 2;
                char dummy[64];
                if (!parse_namestring(&p, end, scope, dummy, sizeof dummy, NULL))
                    continue;
                if (eop == 0x01 && p < end)
                    p++;
            } else {
                p++;
            }
        } else if (op == 0x06) { /* AliasOp */
            p++;
            char a[64], b[64];
            if (!parse_namestring(&p, end, scope, a, sizeof a, NULL) ||
                !parse_namestring(&p, end, scope, b, sizeof b, NULL))
                continue;
        } else {
            /* Unknown top-level byte: advance 1 byte safely */
            p++;
        }
    }
}

void acpi_bat_init(const void *dsdt, uint32_t dsdt_len,
                   const void *const *ssdts, const uint32_t *ssdt_lens, int nssdt,
                   const struct acpi_bat_ops *ops)
{
    s_nregions = 0;
    s_nfields = 0;
    s_nmethods = 0;
    s_nnames = 0;
    s_ac_scope[0] = 0;
    s_bat_scope[0] = 0;
    s_ready = false;
    if (ops)
        s_ops = *ops;
    else
        memset(&s_ops, 0, sizeof s_ops);

    if (dsdt && dsdt_len > 36) {
        const uint8_t *b = (const uint8_t *)dsdt;
        scan_aml_block(b + 36, b + dsdt_len, "\\");
    }
    for (int i = 0; i < nssdt; i++) {
        if (ssdts && ssdts[i] && ssdt_lens && ssdt_lens[i] > 36) {
            const uint8_t *b = (const uint8_t *)ssdts[i];
            scan_aml_block(b + 36, b + ssdt_lens[i], "\\");
        }
    }
    for (int i = 0; i < s_nnames; i++) {
        const char *p = s_names[i].path;
        size_t l = strlen(p);
        if ((l == 5 && strcmp(p, "\\ECON") == 0) || (l >= 5 && strcmp(p + l - 5, ".ECON") == 0)) {
            s_names[i].val.kind = VAL_INT;
            s_names[i].val.i = 1;
        }
    }
    s_ready = (s_ac_scope[0] != 0 || s_bat_scope[0] != 0);
}

/* ---- Minimal AML method evaluator ---- */
struct eval_ctx {
    const char *scope;
    struct aml_val locals[8];
    struct aml_val args[7];
    struct aml_val ret;
    bool returned;
    int steps;
    int depth;
};

static uint64_t read_field(int fidx)
{
    if (fidx < 0 || fidx >= s_nfields)
        return 0;
    const struct aml_field *f = &s_fields[fidx];
    const struct aml_region *r = &s_regions[f->region_idx];
    uint32_t start_byte = (uint32_t)(r->offset + (f->bit_off / 8));
    uint32_t bit_in_byte = f->bit_off & 7;
    uint32_t total_bits = bit_in_byte + f->bit_len;
    uint32_t nbytes = (total_bits + 7) / 8;
    if (nbytes > 8)
        nbytes = 8;

    uint64_t raw = 0;
    if (r->space == 0) {
        size_t fl = strlen(f->path);
        const char *seg = (fl >= 5) ? f->path + fl - 5 : "";
        if (strcmp(seg, ".ECON") == 0 || strcmp(f->path, "\\ECON") == 0 ||
            strcmp(seg, ".ECFL") == 0 || strcmp(f->path, "\\ECFL") == 0 ||
            strcmp(seg, ".BAEX") == 0 || strcmp(f->path, "\\BAEX") == 0)
            return 1;
        return 0;
    }
    if (r->space == 3 && s_ops.ec_read) { /* EmbeddedControl */
        for (uint32_t i = 0; i < nbytes; i++) {
            int v = s_ops.ec_read((uint8_t)(start_byte + i));
            if (v < 0)
                return 0;
            raw |= (uint64_t)(uint8_t)v << (8 * i);
        }
    } else if (r->space == 1 && s_ops.io_read) { /* SystemIO */
        for (uint32_t i = 0; i < nbytes; i++) {
            uint32_t v = s_ops.io_read((uint16_t)(start_byte + i), 1);
            raw |= (uint64_t)(uint8_t)v << (8 * i);
        }
    }
    raw >>= bit_in_byte;
    if (f->bit_len < 64)
        raw &= ((1ULL << f->bit_len) - 1ULL);
    return raw;
}

static bool eval_term(struct eval_ctx *ctx, const uint8_t **pp, const uint8_t *end, struct aml_val *out);
static void eval_block(struct eval_ctx *ctx, const uint8_t *p, const uint8_t *end);

static struct eval_ctx s_ctx_pool[AML_MAX_DEPTH];
static struct aml_val s_margs_pool[AML_MAX_DEPTH][7];

static bool eval_method(int midx, const struct aml_val *args, int nargs, int depth, struct aml_val *out)
{
    if (midx < 0 || midx >= s_nmethods || depth < 0 || depth >= AML_MAX_DEPTH)
        return false;
    const struct aml_method *m = &s_methods[midx];
    struct eval_ctx *ctx = &s_ctx_pool[depth];
    memset(ctx, 0, sizeof *ctx);
    ctx->scope = m->path;
    ctx->depth = depth;
    for (int i = 0; i < nargs && i < 7; i++)
        ctx->args[i] = args[i];

    eval_block(ctx, m->code, m->code + m->len);
    if (out)
        *out = ctx->ret;
    return ctx->returned;
}

static uint64_t val_int(const struct aml_val *v)
{
    return v->kind == VAL_INT ? v->i : 0;
}

static void store_target(struct eval_ctx *ctx, const uint8_t **pp, const uint8_t *end, const struct aml_val *v)
{
    const uint8_t *p = *pp;
    if (p >= end)
        return;
    uint8_t op = *p;
    if (op == 0x00) { *pp = p + 1; return; } /* NullName */
    if (op >= 0x60 && op <= 0x67) {
        ctx->locals[op - 0x60] = *v;
        *pp = p + 1;
        return;
    }
    if (op >= 0x68 && op <= 0x6E) {
        ctx->args[op - 0x68] = *v;
        *pp = p + 1;
        return;
    }
    if (op == 0x5B && p + 1 < end && p[1] == 0x31) { /* DebugObj */
        *pp = p + 2;
        return;
    }
    if (op == 0x88 && p + 1 < end) { /* IndexOp(target, idx, dest) */
        p++;
        const uint8_t *tp = p;
        char tnp[64];
        bool tsingle = false;
        int nidx = -1;
        if (parse_namestring(&tp, end, ctx->scope, tnp, sizeof tnp, &tsingle))
            nidx = lookup_any(ctx->scope, tnp, tsingle, find_name_exact);
        struct aml_val target, idx, dummy;
        memset(&dummy, 0, sizeof dummy);
        if (eval_term(ctx, &p, end, &target) && eval_term(ctx, &p, end, &idx)) {
            if (nidx >= 0 && s_names[nidx].val.kind == VAL_PKG && idx.i < AML_MAX_PKG)
                s_names[nidx].val.pkg_int[idx.i] = val_int(v);
            store_target(ctx, &p, end, &dummy);
        }
        *pp = p;
        return;
    }
    /* NameString destination (e.g. Store(x, Local0) already handled; named obj update) */
    char np[64];
    bool single = false;
    if (parse_namestring(&p, end, ctx->scope, np, sizeof np, &single)) {
        int nidx = lookup_any(ctx->scope, np, single, find_name_exact);
        if (nidx >= 0)
            s_names[nidx].val = *v;
        *pp = p;
    }
}

static bool eval_term(struct eval_ctx *ctx, const uint8_t **pp, const uint8_t *end, struct aml_val *out)
{
    const uint8_t *p = *pp;
    if (p >= end || ++ctx->steps > AML_MAX_STEPS)
        return false;
    memset(out, 0, sizeof *out);
    uint8_t op = *p;

    if (op == 0x00 || op == 0x01 || op == 0xFF || op == 0x0A || op == 0x0B ||
        op == 0x0C || op == 0x0E || op == 0x0D) {
        return parse_simple_data(pp, end, out);
    }
    if (op >= 0x60 && op <= 0x67) { *out = ctx->locals[op - 0x60]; *pp = p + 1; return true; }
    if (op >= 0x68 && op <= 0x6E) { *out = ctx->args[op - 0x68]; *pp = p + 1; return true; }

    if (op == 0x12 || op == 0x13) { /* PackageOp / VarPackageOp */
        p++;
        const uint8_t *pend = read_pkg_len(&p, end, NULL);
        if (!pend || p >= pend)
            return false;
        struct aml_val cnt_v;
        uint8_t cnt = 0;
        if (op == 0x12) {
            cnt = *p++;
        } else {
            if (!eval_term(ctx, &p, pend, &cnt_v)) {
                *pp = pend;
                return false;
            }
            cnt = (uint8_t)val_int(&cnt_v);
        }
        out->kind = VAL_PKG;
        out->pkg_cnt = cnt > AML_MAX_PKG ? AML_MAX_PKG : cnt;
        for (uint8_t i = 0; i < cnt && p < pend; i++) {
            struct aml_val elem;
            if (!eval_term(ctx, &p, pend, &elem))
                break;
            if (i < AML_MAX_PKG && elem.kind == VAL_INT)
                out->pkg_int[i] = elem.i;
        }
        *pp = pend;
        return true;
    }

    if (op == 0x11) { /* BufferOp */
        p++;
        const uint8_t *bend = read_pkg_len(&p, end, NULL);
        if (!bend)
            return false;
        out->kind = VAL_BUF;
        *pp = bend;
        return true;
    }

    if (op == 0x70) { /* StoreOp(src, dst) */
        p++;
        struct aml_val v;
        if (!eval_term(ctx, &p, end, &v))
            return false;
        store_target(ctx, &p, end, &v);
        *out = v;
        *pp = p;
        return true;
    }

    /* Binary arithmetic/logic ops with optional target: Add(72), Sub(74), Mul(77), Shl(79), Shr(7A), And(7B), Nand(7C), Or(7D), Xor(7F) */
    if (op == 0x72 || op == 0x74 || op == 0x77 || op == 0x79 || op == 0x7A ||
        op == 0x7B || op == 0x7C || op == 0x7D || op == 0x7F) {
        p++;
        struct aml_val a, b;
        if (!eval_term(ctx, &p, end, &a) || !eval_term(ctx, &p, end, &b))
            return false;
        uint64_t x = val_int(&a), y = val_int(&b), r = 0;
        if (op == 0x72) r = x + y;
        else if (op == 0x74) r = x - y;
        else if (op == 0x77) r = x * y;
        else if (op == 0x79) r = (y < 64) ? (x << y) : 0;
        else if (op == 0x7A) r = (y < 64) ? (x >> y) : 0;
        else if (op == 0x7B) r = x & y;
        else if (op == 0x7C) r = ~(x & y);
        else if (op == 0x7D) r = x | y;
        else if (op == 0x7F) r = x ^ y;
        out->kind = VAL_INT;
        out->i = r;
        store_target(ctx, &p, end, out);
        *pp = p;
        return true;
    }

    if (op == 0x78) { /* DivideOp(dividend, divisor, rem_target, quot_target) */
        p++;
        struct aml_val a, b, rem_v, quot_v;
        if (!eval_term(ctx, &p, end, &a) || !eval_term(ctx, &p, end, &b))
            return false;
        uint64_t x = val_int(&a), y = val_int(&b);
        memset(&rem_v, 0, sizeof rem_v);
        memset(&quot_v, 0, sizeof quot_v);
        rem_v.kind = VAL_INT;
        quot_v.kind = VAL_INT;
        if (y != 0) {
            quot_v.i = x / y;
            rem_v.i = x % y;
        }
        store_target(ctx, &p, end, &rem_v);
        store_target(ctx, &p, end, &quot_v);
        *out = quot_v;
        *pp = p;
        return true;
    }

    if (op == 0x80) { /* NotOp(src, target) */
        p++;
        struct aml_val a;
        if (!eval_term(ctx, &p, end, &a))
            return false;
        out->kind = VAL_INT;
        out->i = ~val_int(&a);
        store_target(ctx, &p, end, out);
        *pp = p;
        return true;
    }

    if (op == 0x90 || op == 0x91 || op == 0x93 || op == 0x94 || op == 0x95) { /* LAnd, LOr, LEqual, LGreater, LLess */
        p++;
        struct aml_val a, b;
        if (!eval_term(ctx, &p, end, &a) || !eval_term(ctx, &p, end, &b))
            return false;
        uint64_t x = val_int(&a), y = val_int(&b);
        out->kind = VAL_INT;
        if (op == 0x90) out->i = (x && y) ? 1 : 0;
        else if (op == 0x91) out->i = (x || y) ? 1 : 0;
        else if (op == 0x93) out->i = (x == y) ? 1 : 0;
        else if (op == 0x94) out->i = (x > y) ? 1 : 0;
        else if (op == 0x95) out->i = (x < y) ? 1 : 0;
        *pp = p;
        return true;
    }

    if (op == 0x92) { /* LNotOp */
        p++;
        struct aml_val a;
        if (!eval_term(ctx, &p, end, &a))
            return false;
        out->kind = VAL_INT;
        out->i = val_int(&a) ? 0 : 1;
        *pp = p;
        return true;
    }

    if (op == 0x83) { /* DerefOfOp */
        p++;
        if (!eval_term(ctx, &p, end, out))
            return false;
        *pp = p;
        return true;
    }

    if (op == 0x88) { /* IndexOp */
        p++;
        struct aml_val target, idx;
        if (!eval_term(ctx, &p, end, &target) || !eval_term(ctx, &p, end, &idx))
            return false;
        out->kind = VAL_INT;
        if (target.kind == VAL_PKG && idx.i < target.pkg_cnt)
            out->i = target.pkg_int[idx.i];
        store_target(ctx, &p, end, out);
        *pp = p;
        return true;
    }

    if (op == 0x5B && p + 1 < end) {
        uint8_t eop = p[1];
        if (eop == 0x23) { /* AcquireOp(mutex, timeout) -> return 0 (acquired) */
            p += 2;
            char dummy[64];
            if (!parse_namestring(&p, end, ctx->scope, dummy, sizeof dummy, NULL) || p + 2 > end)
                return false;
            p += 2;
            out->kind = VAL_INT;
            out->i = 0;
            *pp = p;
            return true;
        }
        if (eop == 0x27) { /* ReleaseOp(mutex) */
            p += 2;
            char dummy[64];
            if (!parse_namestring(&p, end, ctx->scope, dummy, sizeof dummy, NULL))
                return false;
            *pp = p;
            return true;
        }
        if (eop == 0x21 || eop == 0x22) { /* StallOp / SleepOp */
            p += 2;
            struct aml_val d;
            if (!eval_term(ctx, &p, end, &d))
                return false;
            *pp = p;
            return true;
        }
        if (eop == 0x12) { /* CondRefOfOp */
            p += 2;
            char dummy[64];
            if (!parse_namestring(&p, end, ctx->scope, dummy, sizeof dummy, NULL))
                return false;
            struct aml_val dummy_v;
            memset(&dummy_v, 0, sizeof dummy_v);
            store_target(ctx, &p, end, &dummy_v);
            out->kind = VAL_INT;
            out->i = 0;
            *pp = p;
            return true;
        }
    }

    /* NameString reference (field read, name lookup, or method invocation) */
    if (op == '\\' || op == '^' || op == 0x2E || op == 0x2F || is_lead_name_char(op)) {
        char np[64];
        bool single = false;
        if (!parse_namestring(&p, end, ctx->scope, np, sizeof np, &single))
            return false;
        int midx = lookup_any(ctx->scope, np, single, find_method_exact);
        if (midx >= 0) {
            struct aml_val *margs = s_margs_pool[ctx->depth];
            uint8_t nargs = s_methods[midx].nargs;
            for (uint8_t i = 0; i < nargs; i++) {
                if (!eval_term(ctx, &p, end, &margs[i]))
                    return false;
            }
            eval_method(midx, margs, nargs, ctx->depth + 1, out);
            *pp = p;
            return true;
        }
        int fidx = lookup_any(ctx->scope, np, single, find_field_exact);
        if (fidx >= 0) {
            out->kind = VAL_INT;
            out->i = read_field(fidx);
            *pp = p;
            return true;
        }
        int nidx = lookup_any(ctx->scope, np, single, find_name_exact);
        if (nidx >= 0) {
            *out = s_names[nidx].val;
            *pp = p;
            return true;
        }
        *pp = p;
        return true;
    }

    return false;
}

static void eval_block(struct eval_ctx *ctx, const uint8_t *p, const uint8_t *end)
{
    while (p < end && !ctx->returned && ctx->steps < AML_MAX_STEPS) {
        uint8_t op = *p;
        if (op == 0xA4) { /* ReturnOp */
            p++;
            eval_term(ctx, &p, end, &ctx->ret);
            ctx->returned = true;
            return;
        }
        if (op == 0xA0) { /* IfOp */
            p++;
            const uint8_t *ifend = read_pkg_len(&p, end, NULL);
            if (!ifend)
                return;
            struct aml_val pred;
            bool ok = eval_term(ctx, &p, ifend, &pred);
            bool taken = ok && val_int(&pred) != 0;
            if (taken)
                eval_block(ctx, p, ifend);
            p = ifend;
            if (p < end && *p == 0xA1) { /* ElseOp */
                p++;
                const uint8_t *elend = read_pkg_len(&p, end, NULL);
                if (!elend)
                    return;
                if (!taken && !ctx->returned)
                    eval_block(ctx, p, elend);
                p = elend;
            }
            continue;
        }
        if (op == 0xA2) { /* WhileOp */
            p++;
            const uint8_t *wend = read_pkg_len(&p, end, NULL);
            if (!wend)
                return;
            const uint8_t *wstart = p;
            for (int iter = 0; iter < 64 && !ctx->returned && ctx->steps < AML_MAX_STEPS; iter++) {
                const uint8_t *wp = wstart;
                struct aml_val pred;
                if (!eval_term(ctx, &wp, wend, &pred) || val_int(&pred) == 0)
                    break;
                eval_block(ctx, wp, wend);
            }
            p = wend;
            continue;
        }
        if (op == 0xA3) { /* NoopOp */
            p++;
            continue;
        }
        if (op == 0x08) { /* Local NameOp inside method */
            p++;
            char np[64];
            if (!parse_namestring(&p, end, ctx->scope, np, sizeof np, NULL))
                return;
            struct aml_val v;
            if (!eval_term(ctx, &p, end, &v))
                return;
            if (s_nnames < AML_MAX_NAMES) {
                struct aml_name *nm = &s_names[s_nnames++];
                strlcpy(nm->path, np, sizeof nm->path);
                nm->val = v;
            }
            continue;
        }
        struct aml_val tmp;
        if (!eval_term(ctx, &p, end, &tmp))
            return;
    }
}

static bool eval_obj(const char *scope, const char *seg, struct aml_val *out)
{
    char path[64];
    strlcpy(path, scope, sizeof path);
    push_seg(path, sizeof path, seg);
    int midx = find_method_exact(path);
    if (midx >= 0)
        return eval_method(midx, NULL, 0, 0, out);
    int nidx = find_name_exact(path);
    if (nidx >= 0) {
        *out = s_names[nidx].val;
        return true;
    }
    return false;
}

bool acpi_bat_poll(struct acpi_bat_result *out)
{
    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    out->percent = -1;
    if (!s_ready)
        return false;

    if (s_ac_scope[0]) {
        struct aml_val psr;
        if (eval_obj(s_ac_scope, "_PSR", &psr) && psr.kind == VAL_INT) {
            out->ac_known = true;
            out->ac_online = (psr.i != 0);
            out->valid = true;
        }
    }

    if (s_bat_scope[0]) {
        struct aml_val sta;
        bool present = true;
        if (eval_obj(s_bat_scope, "_STA", &sta) && sta.kind == VAL_INT)
            present = (sta.i & 0x10) != 0;
        out->bat_present = present;

        if (present) {
            uint32_t full = 0;
            struct aml_val bif;
            if (eval_obj(s_bat_scope, "_BIF", &bif) && bif.kind == VAL_PKG && bif.pkg_cnt >= 3) {
                full = (uint32_t)bif.pkg_int[2];
                if (full == 0 || full == 0xFFFFFFFFU)
                    full = (uint32_t)bif.pkg_int[1];
            } else if (eval_obj(s_bat_scope, "_BIX", &bif) && bif.kind == VAL_PKG && bif.pkg_cnt >= 4) {
                full = (uint32_t)bif.pkg_int[3];
                if (full == 0 || full == 0xFFFFFFFFU)
                    full = (uint32_t)bif.pkg_int[2];
            }
            struct aml_val bst;
            if (eval_obj(s_bat_scope, "_BST", &bst) && bst.kind == VAL_PKG && bst.pkg_cnt >= 3) {
                uint32_t st = (uint32_t)bst.pkg_int[0];
                uint32_t rem = (uint32_t)bst.pkg_int[2];
                out->bst_state = st;
                out->rem_cap = rem;
                out->full_cap = full;
                out->discharging = (st & 1) != 0;
                out->charging = (st & 2) != 0 || (out->ac_known && out->ac_online && !out->discharging);
                if (full > 0 && full != 0xFFFFFFFFU && rem != 0xFFFFFFFFU) {
                    int pct = (int)((rem * 100ULL) / full);
                    if (pct > 100) pct = 100;
                    if (pct < 0) pct = 0;
                    out->percent = pct;
                    out->valid = true;
                }
            }
        }
    }
    return out->valid;
}
