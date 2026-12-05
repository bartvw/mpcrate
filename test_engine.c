/* Offline test of rate_engine, no ALSA hardware needed.
 *
 * Simulates the MPC's two USB streams in real-time order (0.05 ms time steps):
 *   capture:  "phone" sends a 48 kHz sine in 27-frame slave periods; the app reads 24 frames
 *             at 44.1 kHz.
 *   playback: the app writes 32-frame periods at 44.1 kHz; the "gadget" takes 35-frame
 *             periods at 48 kHz.
 * Checks:
 *   - pitch: the output sine frequency stays 1000 Hz (best-fit search)
 *   - quality: SNR of the output against an ideal sine
 *   - continuity: no FIFO underflows or drops, and a bounded fill level
 * Plus a CPU benchmark per quality level. */
#include "rate_engine.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define AMP 0.5
static const double PI = 3.14159265358979323846;

/* least-squares fit of a*sin + b*cos at frequency f; returns residual-based SNR in dB */
static double fit_snr(const double *x, size_t n, double rate, double f, double *amp)
{
    double ss = 0, sc = 0, cc = 0, xs = 0, xc = 0;
    for (size_t i = 0; i < n; i++) {
        double s = sin(2 * PI * f * i / rate), c = cos(2 * PI * f * i / rate);
        ss += s * s; sc += s * c; cc += c * c; xs += x[i] * s; xc += x[i] * c;
    }
    double det = ss * cc - sc * sc;
    double a = (xs * cc - xc * sc) / det, b = (xc * ss - xs * sc) / det;
    double sig = 0, res = 0;
    for (size_t i = 0; i < n; i++) {
        double y = a * sin(2 * PI * f * i / rate) + b * cos(2 * PI * f * i / rate);
        sig += y * y;
        res += (x[i] - y) * (x[i] - y);
    }
    if (amp)
        *amp = sqrt(a * a + b * b);
    return 10 * log10(sig / (res > 1e-30 ? res : 1e-30));
}

/* frequency with the best fit, searched around 1000 Hz (catches pitch errors) */
static double best_freq(const double *x, size_t n, double rate)
{
    double best = 0, bf = 0;
    for (double f = 900; f <= 1100; f += 0.5) {
        double a;
        fit_snr(x, n, rate, f, &a);
        if (a > best) { best = a; bf = f; }
    }
    for (double f = bf - 0.5; f <= bf + 0.5; f += 0.01) {
        double a;
        fit_snr(x, n, rate, f, &a);
        if (a > best) { best = a; bf = f; }
    }
    return bf;
}

typedef struct {
    const char *name;
    unsigned ch, in_rate, out_rate, in_period, out_period, fifo;
    int drop_oldest; /* capture semantics */
} scen_t;

static int run(const scen_t *s, int quality, double seconds)
{
    re_t *re = re_new(s->ch, s->in_rate, s->out_rate, quality, s->fifo);
    if (!re) { printf("re_new failed\n"); return 1; }

    size_t n_out_total = (size_t)(seconds * s->out_rate) + 1024;
    double *out = calloc(n_out_total, sizeof(double)); /* channel 0 */
    double *outN = calloc(n_out_total, sizeof(double)); /* last channel */
    int32_t *buf = calloc((size_t)4096 * s->ch, sizeof(int32_t));
    size_t n_out = 0;
    unsigned long long produced = 0;   /* input frames generated */
    unsigned long dropped = 0, underflows = 0, short_pushes = 0;
    unsigned fill_min = ~0u, fill_max = 0;
    double t = 0, dt = 0.00005;
    double in_due = 0, out_due = 0;
    int started = 0;

    while (t < seconds) {
        t += dt;
        in_due += dt * s->in_rate;
        if (started)
            out_due += dt * s->out_rate; /* the consumer's clock runs from its start */
        /* producer side: one period of input at a time */
        while (in_due >= s->in_period) {
            for (unsigned f = 0; f < s->in_period; f++) {
                double v = AMP * sin(2 * PI * 1000.0 * (double)(produced + f) / s->in_rate);
                for (unsigned c = 0; c < s->ch; c++)
                    buf[f * s->ch + c] = (int32_t)lrint(v * (c == s->ch - 1 ? -1 : 1) * 2147483647.0);
            }
            unsigned took = re_push(re, buf, s->in_period, s->drop_oldest, &dropped);
            if (took < s->in_period)
                short_pushes++;
            produced += took;
            in_due -= s->in_period;
        }
        /* consumer side: one period of output at a time, after a 3-period prefill (the app keeps a fill level) */
        if (!started && re_fill(re) >= 3 * s->out_period)
            started = 1;
        while (started && out_due >= s->out_period) {
            unsigned want = s->out_period;
            if (re_fill(re) < want)
                underflows++;
            while (want && re_fill(re)) {
                const int32_t *p;
                unsigned span = re_peek(re, &p);
                if (span > want) span = want;
                for (unsigned f = 0; f < span && n_out < n_out_total; f++, n_out++) {
                    out[n_out] = p[f * s->ch] / 2147483647.0;
                    outN[n_out] = p[f * s->ch + s->ch - 1] / 2147483647.0;
                }
                re_consume(re, span);
                want -= span;
            }
            out_due -= s->out_period;
            unsigned fl = re_fill(re);
            if (fl < fill_min) fill_min = fl;
            if (fl > fill_max) fill_max = fl;
        }
    }

    /* analyse the second half (steady state) */
    size_t skip = n_out / 2, n = n_out - skip;
    double f0 = best_freq(out + skip, n, s->out_rate);
    double amp;
    double snr = fit_snr(out + skip, n, s->out_rate, 1000.0, &amp);
    double ampN;
    fit_snr(outN + skip, n, s->out_rate, 1000.0, &ampN);
    int ok = fabs(f0 - 1000.0) < 0.05 && snr > 60 && underflows == 0 && dropped == 0 &&
             fabs(amp - AMP) < 0.01;
    printf("%-9s q%d: %uch %u->%u  freq %.2f Hz  SNR %.1f dB  amp %.4f (last ch %.4f)  "
           "underflows %lu  dropped %lu  short pushes %lu  fifo %u..%u  latency %d in-frames  %s\n",
           s->name, quality, s->ch, s->in_rate, s->out_rate, f0, snr, amp, ampN,
           underflows, dropped, short_pushes, fill_min, fill_max, re_latency_in(re),
           ok ? "PASS" : "FAIL");
    free(out); free(outN); free(buf);
    re_free(re);
    return ok ? 0 : 1;
}

static void bench(unsigned ch, unsigned in_rate, unsigned out_rate, int q)
{
    re_t *re = re_new(ch, in_rate, out_rate, q, 1 << 16);
    int32_t *buf = calloc((size_t)256 * ch, sizeof(int32_t));
    for (unsigned i = 0; i < 256 * ch; i++) buf[i] = (int32_t)(rand() - RAND_MAX / 2);
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    unsigned long long frames = 0;
    for (int sec = 0; sec < 5; sec++)
        for (unsigned k = 0; k < in_rate / 256; k++) {
            re_push(re, buf, 256, 1, NULL);
            frames += 256;
            re_consume(re, re_fill(re));
        }
    clock_gettime(CLOCK_MONOTONIC, &b);
    double el = (b.tv_sec - a.tv_sec) + (b.tv_nsec - a.tv_nsec) / 1e9;
    printf("bench q%d %2uch %u->%u: %.2f%% of one core (this machine)\n", q, ch, in_rate,
           out_rate, 100.0 * el / (frames / (double)in_rate));
    free(buf);
    re_free(re);
}

int main(int argc, char **argv)
{
    int fails = 0;
    if (argc > 1 && strcmp(argv[1], "benchonly") == 0) {
        int qb[] = { 2, 3, 4, 5 };
        for (unsigned i = 0; i < 4; i++) {
            bench(2, 48000, 44100, qb[i]);
            bench(18, 44100, 48000, qb[i]);
        }
        return 0;
    }
    scen_t cap = { "capture", 2, 48000, 44100, 27, 24, 2048, 1 };
    scen_t play = { "playback", 18, 44100, 48000, 32, 35, 2048, 0 };
    int qs[] = { 3, 4, 5 };
    for (unsigned i = 0; i < 3; i++) {
        fails += run(&cap, qs[i], 6.0);
        fails += run(&play, qs[i], 6.0);
    }
    if (argc > 1 && strcmp(argv[1], "bench") == 0)
        for (unsigned i = 0; i < 3; i++) {
            bench(2, 48000, 44100, qs[i]);
            bench(18, 44100, 48000, qs[i]);
        }
    printf("%s\n", fails ? "SOME TESTS FAILED" : "ALL PASS");
    return fails != 0;
}
