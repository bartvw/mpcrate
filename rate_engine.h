/* rate_engine: fixed-ratio sample-rate conversion plus a FIFO, for interleaved S32 audio.
 *
 *   capture  (slave -> app):  re_push(slave frames) resamples into the FIFO (app rate);
 *                             the app reads from the FIFO with re_peek/re_consume.
 *   playback (app -> slave):  re_push(app frames) resamples into the FIFO (slave rate);
 *                             the plugin writes FIFO contents to the slave with re_peek/re_consume.
 *
 * No ALSA dependency, so it can be tested on its own. */
#ifndef RATE_ENGINE_H
#define RATE_ENGINE_H
#include <stdint.h>

typedef struct rate_engine re_t;

/* in_rate -> out_rate; fifo_frames = FIFO capacity in OUTPUT-rate frames. */
re_t *re_new(unsigned channels, unsigned in_rate, unsigned out_rate, int quality,
             unsigned fifo_frames);
void re_free(re_t *re);
void re_reset(re_t *re);                /* empty FIFO, clear filter history */

/* Resample `frames` input frames into the FIFO.
 * drop_oldest=1 (capture): if the FIFO would overflow, the oldest output is discarded and
 *   counted in *dropped (output frames). All input is always consumed; returns frames.
 * drop_oldest=0 (playback): only as much input is consumed as fits; returns frames consumed. */
unsigned re_push(re_t *re, const int32_t *in, unsigned frames, int drop_oldest,
                 unsigned long *dropped);

unsigned re_fill(const re_t *re);       /* output frames waiting in the FIFO */
unsigned re_space(const re_t *re);      /* free output frames in the FIFO */
/* Contiguous readable span at the FIFO head (may be shorter than re_fill at wrap-around). */
unsigned re_peek(const re_t *re, const int32_t **ptr);
void re_consume(re_t *re, unsigned frames);
/* Append silence directly to the FIFO (output domain); returns frames added. */
unsigned re_push_silence(re_t *re, unsigned frames);

/* Output frames that the given number of input frames corresponds to (rounded down). */
unsigned long long re_in_to_out(const re_t *re, unsigned long long in_frames);
unsigned long long re_out_to_in(const re_t *re, unsigned long long out_frames);
int re_latency_in(const re_t *re);      /* filter delay, in input frames */

#endif
