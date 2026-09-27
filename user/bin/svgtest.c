#include <stdio.h>
#include <stdlib.h>
#include <svgtiny.h>

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: svgtest file.svg\n");
        return 1;
    }
    fprintf(stderr, "[svgtest] opening %s\n", argv[1]);
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        fprintf(stderr, "[svgtest] fopen failed\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    fprintf(stderr, "[svgtest] size=%ld\n", sz);
    char *buf = malloc(sz);
    if (!buf) {
        fprintf(stderr, "[svgtest] malloc failed\n");
        return 1;
    }
    size_t got = fread(buf, 1, sz, f);
    fclose(f);
    fprintf(stderr, "[svgtest] read=%zu bytes\n", got);

    fprintf(stderr, "[svgtest] svgtiny_create\n");
    struct svgtiny_diagram *diagram = svgtiny_create();
    if (!diagram) {
        fprintf(stderr, "[svgtest] svgtiny_create failed\n");
        return 1;
    }

    fprintf(stderr, "[svgtest] svgtiny_parse start\n");
    svgtiny_code code = svgtiny_parse(diagram, buf, (size_t)sz, argv[1], 500, 500);
    fprintf(stderr, "[svgtest] svgtiny_parse done code=%d\n", (int)code);

    printf("file: %s\n", argv[1]);
    printf("code: %d\n", (int)code);
    printf("diagram width=%d height=%d shape_count=%u\n",
           diagram->width, diagram->height, diagram->shape_count);
    if (code != svgtiny_OK) {
        printf("error_line=%u error_message=%s\n",
               diagram->error_line, diagram->error_message ? diagram->error_message : "(null)");
    }

    unsigned int n = diagram->shape_count < 5 ? diagram->shape_count : 5;
    for (unsigned int i = 0; i < n; i++) {
        struct svgtiny_shape *s = &diagram->shape[i];
        printf("shape[%u]: path_length=%u fill=0x%x stroke=0x%x stroke_width=%d text=%s\n",
               i, s->path_length, (unsigned)s->fill, (unsigned)s->stroke, s->stroke_width,
               s->text ? s->text : "(null)");
        unsigned int m = s->path_length < 8 ? s->path_length : 8;
        printf("  first coords:");
        for (unsigned int j = 0; j < m; j++) printf(" %g", s->path[j]);
        printf("\n");
    }

    svgtiny_free(diagram);
    fprintf(stderr, "[svgtest] done\n");
    return 0;
}
