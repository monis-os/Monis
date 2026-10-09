/* Host unit test for kernel/net/iwlwifi/iwl_fw.c: parses real iwlwifi-*.ucode files, prints the
 * section table, then runs a fuzz loop over corrupted copies (must never crash; build with
 * ASan/UBSan, see scripts/iwltest.sh or the line below).
 *
 *   gcc -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Ikernel/net/iwlwifi \
 *       scripts/iwltest.c kernel/net/iwlwifi/iwl_fw.c -o build/iwltest
 *   build/iwltest third_party/iwlwifi-fw/iwlwifi-QuZ-a0-hr-b0-77.ucode [more files] [-n ITER]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "iwl_fw.h"

static uint8_t *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(b);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return b;
}

static void table(const char *name, const struct iwl_fw_img *img)
{
    printf("  %s: %d entries (%d lmac, %d umac, %d paging, %d separators), %u bytes, biggest %u\n", name,
           img->nsec, img->lmac_cnt, img->umac_cnt, img->paging_cnt, img->separators, img->total_bytes,
           img->max_sec);
    for (int i = 0; i < img->nsec; i++) {
        const struct iwl_fw_sec *s = &img->sec[i];
        if (s->offset == IWL_SEC_SEP_CPU)
            printf("    [%2d] ---- CPU1/CPU2 separator ----\n", i);
        else if (s->offset == IWL_SEC_SEP_PAGING)
            printf("    [%2d] ---- paging separator ----\n", i);
        else
            printf("    [%2d] addr %08x  len %7u\n", i, s->offset, s->len);
    }
}

static uint64_t rng = 0x243F6A8885A308D3ull;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

static int fuzz(const uint8_t *orig, size_t len, int iters)
{
    uint8_t *b = malloc(len);
    int ok = 0, bad = 0;
    for (int it = 0; it < iters; it++) {
        size_t n = len;
        memcpy(b, orig, len);
        int mode = (int)(rnd() % 4);
        if (mode == 0) {                              /* flip a few bytes anywhere */
            for (int k = 0; k < 8; k++)
                b[rnd() % n] ^= (uint8_t)(1u << (rnd() % 8));
        } else if (mode == 1) {                       /* truncate */
            n = rnd() % len;
        } else if (mode == 2) {                       /* smash a TLV length near the start */
            size_t at = 88 + (rnd() % 4096);
            if (at + 4 < len)
                for (int k = 0; k < 4; k++)
                    b[at + (size_t)k] = (uint8_t)rnd();
        } else {                                      /* random bytes in the header and first TLVs */
            for (size_t k = 0; k < 200 && k < len; k++)
                if (rnd() % 8 == 0)
                    b[k] = (uint8_t)rnd();
        }
        struct iwl_fw *fw = malloc(sizeof *fw);
        /* exact-size heap copy so ASan sees any read past `n` */
        uint8_t *exact = malloc(n ? n : 1);
        memcpy(exact, b, n);
        if (iwl_fw_parse(exact, n, fw) == 0) {
            ok++;
            for (int i = 0; i < fw->rt.nsec; i++)     /* touch every section byte range */
                if (fw->rt.sec[i].len) {
                    volatile uint8_t x = fw->rt.sec[i].data[0];
                    x = fw->rt.sec[i].data[fw->rt.sec[i].len - 1];
                    (void)x;
                }
        } else {
            bad++;
        }
        free(exact);
        free(fw);
    }
    free(b);
    printf("  fuzz: %d iterations, %d parsed, %d rejected, no crash\n", iters, ok, bad);
    return 0;
}

int main(int argc, char **argv)
{
    int iters = 3000;
    int rc = 0;
    for (int a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "-n") && a + 1 < argc) {
            iters = atoi(argv[++a]);
            continue;
        }
        size_t len;
        uint8_t *buf = slurp(argv[a], &len);
        if (!buf) {
            printf("cannot read %s\n", argv[a]);
            rc = 1;
            continue;
        }
        struct iwl_fw *fw = malloc(sizeof *fw);
        printf("%s (%zu bytes)\n", argv[a], len);
        if (iwl_fw_parse(buf, len, fw)) {
            printf("  PARSE FAILED: %s\n", fw->err);
            rc = 1;
        } else {
            printf("  human: \"%s\"\n", fw->human);
            printf("  ver %08x (major %u minor %u api %u serial %u) build %u\n", fw->ver, fw->ver >> 24,
                   (fw->ver >> 16) & 0xff, (fw->ver >> 8) & 0xff, fw->ver & 0xff, fw->build);
            printf("  fw version TLV: %s%s\n", fw->have_fw_version ? fw->version : "(none)",
                   fw->have_fw_version ? "" : "");
            printf("  flags %08x  phy_sku %08x  num_cpu %u  paging_mem %u  scan_channels %u\n", fw->flags,
                   fw->phy_sku, fw->num_cpu, fw->paging_mem_size, fw->n_scan_channels);
            printf("  api words %08x %08x %08x %08x\n", fw->api[0], fw->api[1], fw->api[2], fw->api[3]);
            printf("  capa words %08x %08x %08x %08x %08x %08x %08x %08x\n", fw->capa[0], fw->capa[1],
                   fw->capa[2], fw->capa[3], fw->capa[4], fw->capa[5], fw->capa[6], fw->capa[7]);
            printf("  %d TLVs (%d of ignored types), %d command versions, IML %u bytes\n", fw->ntlv,
                   fw->nunknown, fw->ncmdver, fw->iml_len);
            printf("  UCODE_ALIVE_NTFY version %d, INIT_EXTENDED_CFG_CMD v%d, NVM_ACCESS_COMPLETE v%d, "
                   "NVM_GET_INFO v%d\n", iwl_fw_notif_ver(fw, 0, 1), iwl_fw_cmd_ver(fw, 2, 3),
                   iwl_fw_cmd_ver(fw, 0xc, 0), iwl_fw_cmd_ver(fw, 0xc, 2));
            table("runtime", &fw->rt);
            if (fw->init.nsec)
                table("init", &fw->init);
            fuzz(buf, len, iters);
        }
        free(fw);
        free(buf);
    }
    printf(rc ? "iwltest: FAIL\n" : "iwltest: PASS\n");
    return rc;
}
