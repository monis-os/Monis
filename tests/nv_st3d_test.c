/* Host test for kernel/drivers/nv_st3d.h:
 *   gcc -fsanitize=address,undefined -g -o nv_st3d_test nv_st3d_test.c && ./nv_st3d_test [nvdiag.log]
 * With a log path it also replays the PBRAW gp4 lines from it. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../kernel/drivers/nv_st3d.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static int wr(const struct nv_st3d *t, uint32_t a) { uint32_t i = a >> 2; return (t->bm[i >> 5] >> (i & 31)) & 1; }
#define H(op, cnt, sc, m) (((uint32_t)(op) << 29) | ((uint32_t)(cnt) << 16) | ((uint32_t)(sc) << 13) | ((m) >> 2))

int main(int argc, char **argv)
{
    struct nv_st3d *t = calloc(1, sizeof(*t));
    /* guard pages around the struct are provided by ASan's redzones on the heap block */
    { uint32_t d[] = { H(1, 3, 0, 0x1000), 11, 22, 33 };
      nv_st3d_walk(t, 0, d, 4);
      CHECK(t->v[0x1000 >> 2] == 11 && t->v[0x1004 >> 2] == 22 && t->v[0x1008 >> 2] == 33); }
    { uint32_t d[] = { H(3, 3, 0, 0x2000), 5, 6, 7 };
      nv_st3d_walk(t, 0, d, 4);
      CHECK(t->v[0x2000 >> 2] == 7 && !wr(t, 0x2004)); }
    { uint32_t d[] = { H(5, 3, 0, 0x2100), 8, 9, 10 };
      nv_st3d_walk(t, 0, d, 4);
      CHECK(t->v[0x2100 >> 2] == 8 && t->v[0x2104 >> 2] == 10 && !wr(t, 0x2108)); }
    { uint32_t d[] = { H(4, 4, 0, 0x1618) };
      nv_st3d_walk(t, 0, d, 1);
      CHECK(wr(t, 0x1618) && t->v[0x1618 >> 2] == 4); }
    /* other subchannel ignored */
    { uint32_t d[] = { H(4, 7, 4, 0x1700) };
      nv_st3d_walk(t, 0, d, 1);
      CHECK(!wr(t, 0x1700)); }
    /* range limit: INC running off the end of the table (method 0x3FFC + 4*k) */
    { uint32_t d[] = { H(1, 4, 0, 0x3FF8), 1, 2, 3, 4 };
      nv_st3d_walk(t, 0, d, 5);
      CHECK(t->v[0x3FF8 >> 2] == 1 && t->v[0x3FFC >> 2] == 2); }
    { uint32_t d[] = { H(5, 3, 0, 0x3FFC), 1, 2, 3 };
      nv_st3d_walk(t, 0, d, 4);
      CHECK(t->v[0x3FFC >> 2] == 1); }
    nv_st3d_wr(t, 0x4000, 1);
    nv_st3d_wr(t, 0xFFFFFFFCu, 1);
    /* truncated pushes: header promises 10 data dwords, only 2 present */
    { struct nv_st3d *u = calloc(1, sizeof(*u));
      uint32_t d[] = { H(1, 10, 0, 0x100), 0xA, 0xB };
      nv_st3d_walk(u, 0, d, 3);
      CHECK(u->v[0x100 >> 2] == 0xA && u->v[0x104 >> 2] == 0xB && !wr(u, 0x108));
      uint32_t d2[] = { H(1, 2, 0, 0x200) };
      nv_st3d_walk(u, 0, d2, 1); /* header only */
      CHECK(!wr(u, 0x200));
      nv_st3d_seg(u, 0, NULL, 5); nv_st3d_seg(u, 0, d2, 0);
      free(u); }
    /* crafted: BEGIN imm 4, then draw INC 0x17dc = {0, 6} */
    { struct nv_st3d *u = calloc(1, sizeof(*u));
      uint32_t d[] = { 0x80040586u, 0x200205f7u, 0, 6 };
      nv_st3d_walk(u, 0, d, 4);
      CHECK(u->v[0x1618 >> 2] == 4 && u->v[0x17dc >> 2] == 0 && u->v[0x17e0 >> 2] == 6 && wr(u, 0x17dc));
      free(u); }
    /* PBRAW gp4 dwords from the Tulpar log (lines 120-127), embedded */
    if (argc > 1) {
        FILE *f = fopen(argv[1], "r");
        static uint32_t buf[4096]; uint32_t n = 0; char line[1024];
        while (f && fgets(line, sizeof line, f)) {
            if (strncmp(line, "PBRAW gp4 :", 11)) continue;
            char *p = line + 11, *e;
            for (;;) { unsigned long v = strtoul(p, &e, 16); if (e == p) break; if (n < 4096) buf[n++] = (uint32_t)v; p = e; }
        }
        if (f) fclose(f);
        printf("gp4 dwords read: %u\n", n);
        struct nv_st3d *u = calloc(1, sizeof(*u));
        /* the capture starts mid-push (first dword 200203fd is a header, verified by hand) */
        nv_st3d_walk(u, 0, buf, n);
        printf("0x1538=%x 0x121c=%x\n", u->v[0x1538 >> 2], u->v[0x121c >> 2]);
        CHECK(n > 0 && wr(u, 0x1538) && u->v[0x1538 >> 2] == 1);
        CHECK(wr(u, 0x121c) && u->v[0x121c >> 2] == 0x0fac6881u);
        free(u);
    }
    free(t);
    printf(fails ? "FAILED %d\n" : "ALL OK\n", fails);
    return fails != 0;
}
