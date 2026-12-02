/* WP-201: dynamically linked glibc hello: printf + dlopen("libm.so.6") + dlsym cos. */
#include <stdio.h>
#include <dlfcn.h>
int main(int argc, char **argv)
{
    printf("dyn-hello: argc=%d argv0=%s\n", argc, argv[0]);
    void *h = dlopen("libm.so.6", RTLD_NOW);
    if (!h) { printf("dlopen failed: %s\n", dlerror()); return 1; }
    double (*c)(double) = (double (*)(double))dlsym(h, "cos");
    if (!c) { printf("dlsym failed\n"); return 2; }
    printf("dyn-hello: cos(0)=%.1f dlopen ok\n", c(0.0));
    return 0;
}
