/* WP-231: PulseAudio client smoke test for the libpulse shim (apulse over ALSA). Plays a 1 s tone and
 * reports every step, so a hang shows where it stops.  build: gcc -O2 -o patest patest.c -ldl -lm */
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

typedef void *P;
static void *lib;
#define F(name) static P (*name)()
F(pa_threaded_mainloop_new); F(pa_threaded_mainloop_start); F(pa_threaded_mainloop_lock);
F(pa_threaded_mainloop_unlock); F(pa_threaded_mainloop_wait); F(pa_threaded_mainloop_signal);
F(pa_threaded_mainloop_get_api); F(pa_context_new); F(pa_context_set_state_callback);
F(pa_context_connect); F(pa_context_get_state); F(pa_stream_new); F(pa_stream_connect_playback);
F(pa_stream_get_state); F(pa_stream_writable_size); F(pa_stream_write); F(pa_stream_set_state_callback);
F(pa_strerror); F(pa_context_errno);

static P ml;
static void say(const char *s) { fprintf(stderr, "patest: %s\n", s); fflush(stderr); }
static void state_cb(P c, void *u) { (void)c; (void)u; fprintf(stderr, "patest: state callback\n"); pa_threaded_mainloop_signal(ml, 0); }
#define L(n) do { n = dlsym(lib, #n); if (!n) { fprintf(stderr, "patest: missing %s\n", #n); return 1; } } while (0)

int main(void)
{
    lib = dlopen("libpulse.so.0", RTLD_NOW);
    if (!lib) { say("dlopen failed"); return 1; }
    say("dlopen ok");
    L(pa_threaded_mainloop_new); L(pa_threaded_mainloop_start); L(pa_threaded_mainloop_lock);
    L(pa_threaded_mainloop_unlock); L(pa_threaded_mainloop_wait); L(pa_threaded_mainloop_signal);
    L(pa_threaded_mainloop_get_api); L(pa_context_new); L(pa_context_set_state_callback);
    L(pa_context_connect); L(pa_context_get_state); L(pa_stream_new); L(pa_stream_connect_playback);
    L(pa_stream_get_state); L(pa_stream_writable_size); L(pa_stream_write); L(pa_stream_set_state_callback);
    L(pa_strerror); L(pa_context_errno);
    ml = pa_threaded_mainloop_new();
    say(ml ? "mainloop new ok" : "mainloop new FAILED");
    if (!ml) return 1;
    pa_threaded_mainloop_start(ml);
    say("mainloop started");
    pa_threaded_mainloop_lock(ml);
    P ctx = pa_context_new(pa_threaded_mainloop_get_api(ml), "patest");
    say(ctx ? "context new ok" : "context new FAILED");
    pa_context_set_state_callback(ctx, state_cb, 0);
    int r = (int)(long)pa_context_connect(ctx, 0, 0, 0);
    fprintf(stderr, "patest: context connect -> %d\n", r);
    for (int i = 0; i < 10; i++) {
        long st = (long)pa_context_get_state(ctx);
        fprintf(stderr, "patest: context state %ld\n", st);
        if (st == 4 || st == 5 || st == 6) break;
        pa_threaded_mainloop_wait(ml);
    }
    struct { int format; uint32_t rate; uint8_t channels; } ss = { 3, 48000, 2 };   /* S16LE */
    P st = pa_stream_new(ctx, "tone", &ss, 0);
    say(st ? "stream new ok" : "stream new FAILED");
    if (st) {
        pa_stream_set_state_callback(st, state_cb, 0);
        r = (int)(long)pa_stream_connect_playback(st, 0, 0, 0, 0, 0);
        fprintf(stderr, "patest: stream connect -> %d\n", r);
        for (int i = 0; i < 10; i++) {
            long s = (long)pa_stream_get_state(st);
            fprintf(stderr, "patest: stream state %ld\n", s);
            if (s == 2 || s == 3 || s == 4) break;
            pa_threaded_mainloop_wait(ml);
        }
        size_t w = (size_t)pa_stream_writable_size(st);
        fprintf(stderr, "patest: writable %zu\n", w);
        int16_t *buf = malloc(48000 * 4);
        for (int i = 0; i < 48000; i++) { int16_t v = (int16_t)(8000 * sin(i * 2 * 3.14159265 * 440 / 48000)); buf[2 * i] = buf[2 * i + 1] = v; }
        r = (int)(long)pa_stream_write(st, buf, 48000 * 4, 0, 0, 0);
        fprintf(stderr, "patest: write -> %d\n", r);
    }
    pa_threaded_mainloop_unlock(ml);
    sleep(3);
    say("done");
    return 0;
}
