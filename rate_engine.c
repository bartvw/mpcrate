#include "rate_engine.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define RANDOM_PREFIX mpcrate_spx
#define OUTSIDE_SPEEX
#define FLOATING_POINT
#include "speex/speex_resampler.h"

#define CHUNK 256  /* input frames converted per resampler call */

struct rate_engine {
    SpeexResamplerState *st;
    unsigned ch, in_rate, out_rate;
    /* FIFO of output frames (interleaved int32) */
    int32_t *fifo;
    unsigned cap, head, fill;
    float *fin, *fout;          /* scratch, CHUNK frames in, enough out */
    unsigned fout_frames;
};

re_t *re_new(unsigned ch, unsigned in_rate, unsigned out_rate, int quality,
             unsigned fifo_frames)
{
    re_t *re = calloc(1, sizeof(*re));
    if (!re)
        return NULL;
    int err = 0;
    re->st = mpcrate_spx_resampler_init(ch, in_rate, out_rate, quality, &err);
    re->ch = ch;
    re->in_rate = in_rate;
    re->out_rate = out_rate;
    re->cap = fifo_frames;
    re->fout_frames = (unsigned)((unsigned long long)CHUNK * out_rate / in_rate) + 8;
    re->fifo = calloc((size_t)fifo_frames * ch, sizeof(int32_t));
    re->fin = calloc((size_t)CHUNK * ch, sizeof(float));
    re->fout = calloc((size_t)re->fout_frames * ch, sizeof(float));
    if (!re->st || err || !re->fifo || !re->fin || !re->fout) {
        re_free(re);
        return NULL;
    }
    mpcrate_spx_resampler_skip_zeros(re->st);
    return re;
}

void re_free(re_t *re)
{
    if (!re)
        return;
    if (re->st)
        mpcrate_spx_resampler_destroy(re->st);
    free(re->fifo);
    free(re->fin);
    free(re->fout);
    free(re);
}

void re_reset(re_t *re)
{
    re->head = re->fill = 0;
    mpcrate_spx_resampler_reset_mem(re->st);
    mpcrate_spx_resampler_skip_zeros(re->st);
}

unsigned re_fill(const re_t *re) { return re->fill; }
unsigned re_space(const re_t *re) { return re->cap - re->fill; }

unsigned re_peek(const re_t *re, const int32_t **ptr)
{
    *ptr = re->fifo + (size_t)re->head * re->ch;
    unsigned to_end = re->cap - re->head;
    return re->fill < to_end ? re->fill : to_end;
}

void re_consume(re_t *re, unsigned frames)
{
    if (frames > re->fill)
        frames = re->fill;
    re->head = (re->head + frames) % re->cap;
    re->fill -= frames;
}

/* append output frames (float) to the FIFO, converting to int32 with saturation */
static void fifo_put(re_t *re, const float *src, unsigned frames)
{
    unsigned tail = (re->head + re->fill) % re->cap;
    for (unsigned f = 0; f < frames; f++) {
        int32_t *d = re->fifo + (size_t)tail * re->ch;
        const float *s = src + (size_t)f * re->ch;
        for (unsigned c = 0; c < re->ch; c++) {
            double v = (double)s[c] * 2147483648.0;
            if (v >= 2147483647.0)
                d[c] = INT32_MAX;
            else if (v <= -2147483648.0)
                d[c] = INT32_MIN;
            else
                d[c] = (int32_t)lrint(v);
        }
        tail = (tail + 1) % re->cap;
    }
    re->fill += frames;
}

unsigned re_push_silence(re_t *re, unsigned frames)
{
    if (frames > re_space(re))
        frames = re_space(re);
    unsigned tail = (re->head + re->fill) % re->cap;
    for (unsigned f = 0; f < frames; f++) {
        memset(re->fifo + (size_t)tail * re->ch, 0, re->ch * sizeof(int32_t));
        tail = (tail + 1) % re->cap;
    }
    re->fill += frames;
    return frames;
}

unsigned re_push(re_t *re, const int32_t *in, unsigned frames, int drop_oldest,
                 unsigned long *dropped)
{
    unsigned done = 0;
    while (done < frames) {
        unsigned n = frames - done;
        if (n > CHUNK)
            n = CHUNK;
        if (!drop_oldest) {
            /* only take as much input as is sure to fit (+1 for the resampler's rounding) */
            unsigned space = re_space(re);
            unsigned long long max_in = space > 1
                ? (unsigned long long)(space - 1) * re->in_rate / re->out_rate : 0;
            if (max_in == 0)
                break;
            if (n > max_in)
                n = (unsigned)max_in;
        }
        const int32_t *s = in + (size_t)done * re->ch;
        for (unsigned i = 0; i < n * re->ch; i++)
            re->fin[i] = (float)((double)s[i] * (1.0 / 2147483648.0));
        spx_uint32_t in_len = n, out_len = re->fout_frames;
        mpcrate_spx_resampler_process_interleaved_float(re->st, re->fin, &in_len,
                                                        re->fout, &out_len);
        if (drop_oldest && out_len > re_space(re)) {
            unsigned over = out_len - re_space(re);
            re_consume(re, over);
            if (dropped)
                *dropped += over;
        }
        fifo_put(re, re->fout, out_len);
        done += in_len;
        if (in_len == 0)
            break; /* should not happen; avoid spinning */
    }
    return done;
}

unsigned long long re_in_to_out(const re_t *re, unsigned long long in_frames)
{
    return in_frames * re->out_rate / re->in_rate;
}

unsigned long long re_out_to_in(const re_t *re, unsigned long long out_frames)
{
    return out_frames * re->in_rate / re->out_rate;
}

int re_latency_in(const re_t *re)
{
    return mpcrate_spx_resampler_get_input_latency(re->st);
}

/* the resampler itself, compiled into this unit with the prefix above */
#include "third_party/speexdsp-1.2.1/libspeexdsp/resample.c"
