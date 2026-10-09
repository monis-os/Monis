/* Intel Wi-Fi firmware file parser, see iwl_fw.h. Layout (from the Linux iwlwifi file format
 * description, fw/file.h): an 88 byte header (zero, magic "IWL\n", 64 byte text, ver, build,
 * 8 ignored bytes) followed by TLVs { le32 type, le32 length, data padded to 4 }. */
#include "iwl_fw.h"

#define TLV_MAGIC 0x0a4c5749u
#define HDR_SIZE  88u

enum {
    TLV_PROBE_MAX_LEN = 6, TLV_FLAGS = 18, TLV_SEC_RT = 19, TLV_SEC_INIT = 20,
    TLV_PHY_SKU = 23, TLV_NUM_OF_CPU = 27, TLV_API_CHANGES_SET = 29,
    TLV_ENABLED_CAPABILITIES = 30, TLV_N_SCAN_CHANNELS = 31, TLV_PAGING = 32,
    TLV_FW_VERSION = 36, TLV_CMD_VERSIONS = 48, TLV_IML = 52,
};

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* tiny string builders: the kernel build has no libc and the host build must behave the same */
static size_t put_str(char *d, size_t cap, size_t at, const char *s)
{
    while (*s && at + 1 < cap)
        d[at++] = *s++;
    d[at] = 0;
    return at;
}

static size_t put_num(char *d, size_t cap, size_t at, uint32_t v, int hex)
{
    char t[12];
    int n = 0;
    uint32_t base = hex ? 16 : 10;
    do {
        uint32_t digit = v % base;
        t[n++] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
        v /= base;
    } while (v && n < 11);
    while (n && at + 1 < cap)
        d[at++] = t[--n];
    d[at] = 0;
    return at;
}

static void fail(struct iwl_fw *fw, const char *why, uint32_t a)
{
    size_t at = put_str(fw->err, sizeof fw->err, 0, why);
    at = put_str(fw->err, sizeof fw->err, at, " ");
    put_num(fw->err, sizeof fw->err, at, a, 0);
}

static int add_sec(struct iwl_fw_img *img, const uint8_t *tlv, uint32_t tlv_len)
{
    if (tlv_len < 4 || img->nsec >= IWL_FW_MAX_SECS)
        return -1;
    struct iwl_fw_sec *s = &img->sec[img->nsec++];
    s->offset = rd32(tlv);
    s->data = tlv + 4;
    s->len = tlv_len - 4;
    if (s->offset == IWL_SEC_SEP_CPU || s->offset == IWL_SEC_SEP_PAGING) {
        img->separators++;
    } else {
        img->total_bytes += s->len;
        if (s->len > img->max_sec)
            img->max_sec = s->len;
    }
    return 0;
}

/* count the sections of each kind the way iwl_pcie_get_num_sections() does: lmac sections up to
 * the first separator, umac sections up to the second, paging sections after that */
static int classify(struct iwl_fw_img *img)
{
    int i = 0;
    int cnt[3] = { 0, 0, 0 };
    int part = 0;
    for (i = 0; i < img->nsec; i++) {
        uint32_t off = img->sec[i].offset;
        if (off == IWL_SEC_SEP_CPU || off == IWL_SEC_SEP_PAGING) {
            if (part < 2)
                part++;
            continue;
        }
        cnt[part]++;
    }
    img->lmac_cnt = cnt[0];
    img->umac_cnt = cnt[1];
    img->paging_cnt = cnt[2];
    return 0;
}

int iwl_fw_parse(const uint8_t *buf, size_t len, struct iwl_fw *fw)
{
    size_t i;
    uint8_t *z = (uint8_t *)fw;
    for (i = 0; i < sizeof *fw; i++)
        z[i] = 0;
    if (!buf || len < HDR_SIZE) {
        fail(fw, "file shorter than the header, size", (uint32_t)len);
        return -1;
    }
    if (rd32(buf) != 0) {
        fail(fw, "old non-TLV firmware format, first word", rd32(buf));
        return -1;
    }
    if (rd32(buf + 4) != TLV_MAGIC) {
        fail(fw, "bad magic", rd32(buf + 4));
        return -1;
    }
    for (i = 0; i < 64; i++) {
        uint8_t c = buf[8 + i];
        fw->human[i] = (c >= 32 && c < 127) ? (char)c : (c ? '?' : 0);
        if (!c)
            break;
    }
    fw->human[64] = 0;
    fw->ver = rd32(buf + 72);
    fw->build = rd32(buf + 76);

    size_t pos = HDR_SIZE;
    while (pos < len) {
        if (len - pos < 8) {
            fail(fw, "truncated TLV header at", (uint32_t)pos);
            return -1;
        }
        uint32_t type = rd32(buf + pos);
        uint32_t tlen = rd32(buf + pos + 4);
        pos += 8;
        if (tlen > len - pos) {
            fail(fw, "TLV overruns the file, type", type);
            return -1;
        }
        const uint8_t *d = buf + pos;
        uint32_t padded = (tlen + 3u) & ~3u;
        fw->ntlv++;
        switch (type) {
        case TLV_FLAGS:
            if (tlen < 4 || tlen % 4) {
                fail(fw, "bad FLAGS length", tlen);
                return -1;
            }
            fw->flags = rd32(d);
            break;
        case TLV_SEC_RT:
            if (add_sec(&fw->rt, d, tlen)) {
                fail(fw, "bad or too many runtime sections at TLV", (uint32_t)fw->ntlv);
                return -1;
            }
            break;
        case TLV_SEC_INIT:
            if (add_sec(&fw->init, d, tlen)) {
                fail(fw, "bad or too many init sections at TLV", (uint32_t)fw->ntlv);
                return -1;
            }
            break;
        case TLV_PHY_SKU:
            if (tlen != 4) {
                fail(fw, "bad PHY_SKU length", tlen);
                return -1;
            }
            fw->phy_sku = rd32(d);
            break;
        case TLV_NUM_OF_CPU:
            if (tlen != 4) {
                fail(fw, "bad NUM_OF_CPU length", tlen);
                return -1;
            }
            fw->num_cpu = rd32(d);
            break;
        case TLV_N_SCAN_CHANNELS:
            if (tlen != 4) {
                fail(fw, "bad N_SCAN_CHANNELS length", tlen);
                return -1;
            }
            fw->n_scan_channels = rd32(d);
            break;
        case TLV_PAGING:
            if (tlen != 4) {
                fail(fw, "bad PAGING length", tlen);
                return -1;
            }
            fw->paging_mem_size = rd32(d);
            break;
        case TLV_API_CHANGES_SET:
        case TLV_ENABLED_CAPABILITIES: {
            if (tlen != 8) {
                fail(fw, "bad API/CAPA length", tlen);
                return -1;
            }
            uint32_t idx = rd32(d), bits = rd32(d + 4);
            if (type == TLV_API_CHANGES_SET) {
                if (idx < IWL_FW_API_WORDS)
                    fw->api[idx] |= bits;
            } else {
                if (idx < IWL_FW_CAPA_WORDS)
                    fw->capa[idx] |= bits;
            }
            break;
        }
        case TLV_FW_VERSION: {
            if (tlen != 12) {
                fail(fw, "bad FW_VERSION length", tlen);
                return -1;
            }
            fw->fw_major = rd32(d);
            fw->fw_minor = rd32(d + 4);
            fw->fw_local = rd32(d + 8) & 0xff;
            fw->have_fw_version = 1;
            size_t at = put_num(fw->version, sizeof fw->version, 0, fw->fw_major, 0);
            at = put_str(fw->version, sizeof fw->version, at, ".");
            at = put_num(fw->version, sizeof fw->version, at, fw->fw_minor, 1);
            at = put_str(fw->version, sizeof fw->version, at, ".");
            put_num(fw->version, sizeof fw->version, at, fw->fw_local, 0);
            break;
        }
        case TLV_CMD_VERSIONS: {
            if (tlen % 4) {
                fail(fw, "bad CMD_VERSIONS length", tlen);
                return -1;
            }
            uint32_t n = tlen / 4;
            for (uint32_t k = 0; k < n && fw->ncmdver < IWL_FW_MAX_CMDVER; k++) {
                struct iwl_fw_cmdver *c = &fw->cmdver[fw->ncmdver++];
                c->cmd = d[k * 4];
                c->group = d[k * 4 + 1];
                c->cmd_ver = d[k * 4 + 2];
                c->notif_ver = d[k * 4 + 3];
            }
            break;
        }
        case TLV_IML:
            fw->iml = d;
            fw->iml_len = tlen;
            break;
        default:
            fw->nunknown++;
            break;
        }
        pos += padded > len - pos ? len - pos : padded;     /* the last TLV may lack its padding */
    }
    if (!fw->rt.nsec) {
        fail(fw, "no runtime sections in the file, TLVs", (uint32_t)fw->ntlv);
        return -1;
    }
    classify(&fw->rt);
    classify(&fw->init);
    if (fw->rt.lmac_cnt == 0) {
        fail(fw, "runtime image has no lmac section, sections", (uint32_t)fw->rt.nsec);
        return -1;
    }
    return 0;
}

int iwl_fw_has_api(const struct iwl_fw *fw, unsigned bit)
{
    return bit / 32 < IWL_FW_API_WORDS && (fw->api[bit / 32] >> (bit % 32) & 1);
}

int iwl_fw_has_capa(const struct iwl_fw *fw, unsigned bit)
{
    return bit / 32 < IWL_FW_CAPA_WORDS && (fw->capa[bit / 32] >> (bit % 32) & 1);
}

int iwl_fw_cmd_ver(const struct iwl_fw *fw, unsigned group, unsigned cmd)
{
    for (int i = 0; i < fw->ncmdver; i++)
        if (fw->cmdver[i].group == group && fw->cmdver[i].cmd == cmd)
            return fw->cmdver[i].cmd_ver;
    return -1;
}

int iwl_fw_notif_ver(const struct iwl_fw *fw, unsigned group, unsigned cmd)
{
    for (int i = 0; i < fw->ncmdver; i++)
        if (fw->cmdver[i].group == group && fw->cmdver[i].cmd == cmd)
            return fw->cmdver[i].notif_ver;
    return -1;
}
