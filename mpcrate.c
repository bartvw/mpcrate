/*
 * mpcrate: ALSA PCM plugin for the MPC Sample's USB audio gadget.
 *
 * The app always opens hw:UAC2Gadget at 44100 Hz. This plugin sits in between:
 *   - gadget offers 44100   -> PASS-THROUGH (stage 1, verified on the device)
 *   - gadget offers 48000 only -> RESAMPLE: the app sees a 44.1 kHz device, the gadget
 *     runs at 48 kHz; speexdsp converts both directions (rate_engine.c).
 *
 * How it is wired (see device/mpcrate-test.sh):
 *   alsa.conf (bind-mounted copy) has `pcm.hw { ... type mpcrate ... }` and
 *   `pcm_type.mpcrate { lib "/run/mpcrate/libasound_module_pcm_mpcrate.so" }`.
 *   So EVERY hw:X open comes here.
 *     - card != UAC2Gadget  -> handed straight to libasound's own hw plugin
 *                              (_snd_pcm_hw_open, same config): zero overhead.
 *     - card == UAC2Gadget  -> ioplug wrapper around a real hw slave.
 *   If anything in the wrapper path fails at open, it falls back to the plain hw open.
 *
 * Resample-mode bookkeeping (the "pointer" the app sees, in 44.1 kHz frames):
 *   capture:  hw = frames handed to the app + frames waiting in the FIFO.
 *             Each pointer/transfer call first pulls everything the slave has.
 *   playback: hw = frames taken from the app - frames not yet played
 *             (FIFO + slave queue, converted back to 44.1 kHz).
 *   The value never goes backwards and never passes the app's own position.
 *
 * Optional: /run/mpcrate/quality = "<capture q> <playback q>" (0-10, default 5 3).
 * Log: /run/mpcrate/mpcrate.log (only if the directory exists).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <alsa/asoundlib.h>
#include <alsa/pcm_external.h>
#include "rate_engine.h"

/* libasound's built-in hw plugin open function (exported, used for pass-through). */
extern int _snd_pcm_hw_open(snd_pcm_t **pcmp, const char *name,
                            snd_config_t *root, snd_config_t *conf,
                            snd_pcm_stream_t stream, int mode);

#define TARGET_CARD "UAC2Gadget"
#define LOG_PATH "/run/mpcrate/mpcrate.log"
#define QUALITY_PATH "/run/mpcrate/quality"
#define APP_RATE 44100u
#define STATS_EVERY_S 10

static void logf_(const char *fmt, ...)
{
    FILE *f = fopen(LOG_PATH, "a");
    if (!f)
        return;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    fprintf(f, "%ld.%03ld ", (long)ts.tv_sec, ts.tv_nsec / 1000000);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

typedef struct {
    snd_pcm_ioplug_t io;
    snd_pcm_t *slave;
    int resample;                  /* 0 = pass-through, 1 = resample */
    unsigned slave_rate;
    snd_pcm_uframes_t slave_period, slave_buffer;
    unsigned frame_bytes;
    /* pass-through */
    unsigned long long done;       /* frames moved to/from the slave since prepare */
    /* resample */
    re_t *re;
    int32_t *tmp;                  /* capture: slave read buffer */
    snd_pcm_uframes_t tmp_frames;
    unsigned long long app_done;   /* app frames transferred since prepare */
    unsigned long long hw_abs;     /* last pointer reported, absolute */
    unsigned long long slave_written, silence; /* playback, slave frames */
    /* stats */
    unsigned long xruns, transfers, short_transfers, dropped, fifo_min, fifo_max;
    unsigned long long total_frames;
    struct timespec last_xrun_log, last_stats;
} mpcrate_t;

static const char *dir(const mpcrate_t *m)
{
    return m->io.stream == SND_PCM_STREAM_PLAYBACK ? "play" : "capt";
}

static void note_xrun(mpcrate_t *m, const char *where, int err)
{
    m->xruns++;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    /* rate-limit logging to once per second; we may be on the app's RT thread */
    if (now.tv_sec != m->last_xrun_log.tv_sec) {
        m->last_xrun_log = now;
        logf_("%s xrun #%lu in %s: %s", dir(m), m->xruns, where, snd_strerror(err));
    }
}

static void stats_tick(mpcrate_t *m)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (m->last_stats.tv_sec == 0) {
        m->last_stats = now;
        return;
    }
    if (now.tv_sec - m->last_stats.tv_sec < STATS_EVERY_S)
        return;
    m->last_stats = now;
    logf_("%s stats: %llu frames, xruns %lu, dropped %lu, short %lu, fifo %lu..%lu",
          dir(m), m->total_frames, m->xruns, m->dropped, m->short_transfers,
          m->fifo_min, m->fifo_max);
    m->fifo_min = ~0ul;
    m->fifo_max = 0;
}

static void fifo_stat(mpcrate_t *m)
{
    unsigned long f = re_fill(m->re);
    if (f < m->fifo_min) m->fifo_min = f;
    if (f > m->fifo_max) m->fifo_max = f;
}

/* ---- resample-mode helpers ---- */

/* capture: move everything the slave has into the FIFO (as 44.1 kHz frames) */
static int pump_capture(mpcrate_t *m)
{
    for (;;) {
        snd_pcm_sframes_t avail = snd_pcm_avail(m->slave);
        if (avail < 0)
            return (int)avail;
        if (avail == 0)
            return 0;
        snd_pcm_uframes_t n = (snd_pcm_uframes_t)avail < m->tmp_frames
                              ? (snd_pcm_uframes_t)avail : m->tmp_frames;
        snd_pcm_sframes_t r = snd_pcm_readi(m->slave, m->tmp, n);
        if (r == -EAGAIN || r == 0)
            return 0;
        if (r < 0)
            return (int)r;
        re_push(m->re, m->tmp, (unsigned)r, 1, &m->dropped);
        if ((snd_pcm_uframes_t)r < n)
            return 0;
    }
}

/* playback: write as much of the FIFO (48 kHz frames) into the slave as it takes */
static int pump_playback(mpcrate_t *m)
{
    for (;;) {
        const int32_t *p;
        unsigned span = re_peek(m->re, &p);
        if (!span)
            return 0;
        snd_pcm_sframes_t w = snd_pcm_writei(m->slave, p, span);
        if (w == -EAGAIN || w == 0)
            return 0;
        if (w < 0)
            return (int)w;
        re_consume(m->re, (unsigned)w);
        m->slave_written += (unsigned long long)w;
        if ((unsigned)w < span)
            return 0;
    }
}

/* ---- ioplug callbacks ---- */

static int cb_start(snd_pcm_ioplug_t *io)
{
    mpcrate_t *m = io->private_data;
    if (m->resample && io->stream == SND_PCM_STREAM_PLAYBACK) {
        /* An empty playback stream cannot start (EPIPE). Make sure at least one slave
         * period is queued, padding with silence if the app hasn't given enough yet. */
        pump_playback(m);
        snd_pcm_sframes_t avail = snd_pcm_avail(m->slave);
        snd_pcm_uframes_t queued = avail >= 0 && (snd_pcm_uframes_t)avail < m->slave_buffer
                                   ? m->slave_buffer - (snd_pcm_uframes_t)avail : 0;
        if (queued < m->slave_period) {
            /* silence goes to the slave directly, ahead of nothing (FIFO is empty or
             * the slave was full, in which case queued >= period anyway) */
            snd_pcm_uframes_t need = m->slave_period - queued;
            int32_t *z = calloc(need, m->frame_bytes);
            if (z) {
                snd_pcm_sframes_t w = snd_pcm_writei(m->slave, z, need);
                if (w > 0) {
                    m->slave_written += (unsigned long long)w;
                    m->silence += (unsigned long long)w;
                }
                free(z);
            }
            pump_playback(m);
        }
    }
    int err = snd_pcm_start(m->slave);
    if (err < 0)
        logf_("%s start: %s (state %s)", dir(m), snd_strerror(err),
              snd_pcm_state_name(snd_pcm_state(m->slave)));
    return err;
}

static int cb_stop(snd_pcm_ioplug_t *io)
{
    mpcrate_t *m = io->private_data;
    snd_pcm_drop(m->slave);
    return 0;
}

static int cb_prepare(snd_pcm_ioplug_t *io)
{
    mpcrate_t *m = io->private_data;
    m->done = 0;
    m->app_done = m->hw_abs = m->slave_written = m->silence = 0;
    if (m->re)
        re_reset(m->re);
    snd_pcm_drop(m->slave);
    return snd_pcm_prepare(m->slave);
}

static snd_pcm_sframes_t pointer_passthrough(mpcrate_t *m)
{
    snd_pcm_ioplug_t *io = &m->io;
    snd_pcm_sframes_t avail = snd_pcm_avail(m->slave);
    if (avail < 0) {
        note_xrun(m, "pointer", (int)avail);
        return avail; /* -EPIPE puts the ioplug into XRUN, the app re-prepares */
    }
    unsigned long long hw;
    if (io->stream == SND_PCM_STREAM_PLAYBACK) {
        snd_pcm_uframes_t queued = (snd_pcm_uframes_t)avail < m->slave_buffer
                                   ? m->slave_buffer - (snd_pcm_uframes_t)avail : 0;
        hw = m->done > queued ? m->done - queued : 0;
    } else {
        hw = m->done + (unsigned long long)avail;
    }
    return (snd_pcm_sframes_t)(hw % io->buffer_size);
}

static snd_pcm_sframes_t pointer_resample(mpcrate_t *m)
{
    snd_pcm_ioplug_t *io = &m->io;
    unsigned long long hw;
    stats_tick(m);
    if (io->stream == SND_PCM_STREAM_CAPTURE) {
        int err = pump_capture(m);
        if (err < 0) {
            note_xrun(m, "pointer", err);
            return err;
        }
        /* the app can't hold more than its buffer: drop the oldest, like an overrun */
        if (re_fill(m->re) > io->buffer_size) {
            unsigned over = re_fill(m->re) - (unsigned)io->buffer_size;
            re_consume(m->re, over);
            m->dropped += over;
        }
        fifo_stat(m);
        hw = m->app_done + re_fill(m->re);
    } else {
        int err = pump_playback(m);
        if (err < 0) {
            note_xrun(m, "pointer", err);
            return err;
        }
        snd_pcm_sframes_t avail = snd_pcm_avail(m->slave);
        if (avail < 0) {
            note_xrun(m, "pointer", (int)avail);
            return avail;
        }
        fifo_stat(m);
        unsigned long long queued = (snd_pcm_uframes_t)avail < m->slave_buffer
                                    ? m->slave_buffer - (snd_pcm_uframes_t)avail : 0;
        unsigned long long played = m->slave_written > queued ? m->slave_written - queued : 0;
        /* silence padding is played first and isn't app data */
        unsigned long long silence_left = m->silence > played ? m->silence - played : 0;
        unsigned long long pending48 = queued + re_fill(m->re);
        pending48 = pending48 > silence_left ? pending48 - silence_left : 0;
        unsigned long long pending = re_out_to_in(m->re, pending48);
        hw = m->app_done > pending ? m->app_done - pending : 0;
    }
    if (hw < m->hw_abs)
        hw = m->hw_abs;          /* never backwards */
    m->hw_abs = hw;
    return (snd_pcm_sframes_t)(hw % io->buffer_size);
}

static snd_pcm_sframes_t cb_pointer(snd_pcm_ioplug_t *io)
{
    mpcrate_t *m = io->private_data;
    return m->resample ? pointer_resample(m) : pointer_passthrough(m);
}

static snd_pcm_sframes_t cb_transfer(snd_pcm_ioplug_t *io,
                                     const snd_pcm_channel_area_t *areas,
                                     snd_pcm_uframes_t offset,
                                     snd_pcm_uframes_t size)
{
    mpcrate_t *m = io->private_data;
    /* RW_INTERLEAVED only: one contiguous block */
    char *buf = (char *)areas[0].addr + (areas[0].first / 8) + offset * m->frame_bytes;
    snd_pcm_sframes_t r;
    m->transfers++;

    if (!m->resample) {
        if (io->stream == SND_PCM_STREAM_PLAYBACK)
            r = snd_pcm_writei(m->slave, buf, size);
        else
            r = snd_pcm_readi(m->slave, buf, size);
        if (r == -EAGAIN)
            r = 0;
        if (r < 0) {
            note_xrun(m, "transfer", (int)r);
            return r;
        }
        m->done += (unsigned long long)r;
    } else if (io->stream == SND_PCM_STREAM_PLAYBACK) {
        r = re_push(m->re, (const int32_t *)buf, (unsigned)size, 0, NULL);
        int err = pump_playback(m);
        if (err < 0 && err != -EAGAIN) {
            note_xrun(m, "transfer", err);
            return err;
        }
        m->app_done += (unsigned long long)r;
    } else {
        int err = pump_capture(m);
        if (err < 0) {
            note_xrun(m, "transfer", err);
            return err;
        }
        snd_pcm_uframes_t want = size;
        r = 0;
        while (want) {
            const int32_t *p;
            unsigned span = re_peek(m->re, &p);
            if (!span)
                break;
            if (span > want)
                span = (unsigned)want;
            memcpy(buf + (size_t)r * m->frame_bytes, p, (size_t)span * m->frame_bytes);
            re_consume(m->re, span);
            r += span;
            want -= span;
        }
        m->app_done += (unsigned long long)r;
    }
    if ((snd_pcm_uframes_t)r < size)
        m->short_transfers++;
    m->total_frames += (unsigned long long)r;
    return r;
}

static void read_quality(int *qc, int *qp)
{
    *qc = 5;
    *qp = 3;
    FILE *f = fopen(QUALITY_PATH, "r");
    if (!f)
        return;
    int a, b;
    if (fscanf(f, "%d %d", &a, &b) == 2 && a >= 0 && a <= 10 && b >= 0 && b <= 10) {
        *qc = a;
        *qp = b;
    }
    fclose(f);
}

static int cb_hw_params(snd_pcm_ioplug_t *io, snd_pcm_hw_params_t *params)
{
    mpcrate_t *m = io->private_data;
    (void)params;
    snd_pcm_hw_params_t *hp;
    snd_pcm_sw_params_t *sp;
    snd_pcm_hw_params_alloca(&hp);
    snd_pcm_sw_params_alloca(&sp);
    unsigned rate = m->resample ? m->slave_rate : io->rate;
    snd_pcm_uframes_t period = io->period_size, buffer = io->buffer_size;
    if (m->resample) {
        /* same duration at the slave's rate, rounded up */
        period = (io->period_size * m->slave_rate + io->rate - 1) / io->rate;
        buffer = (io->buffer_size * m->slave_rate + io->rate - 1) / io->rate;
    }
    int err;

    if ((err = snd_pcm_hw_params_any(m->slave, hp)) < 0 ||
        (err = snd_pcm_hw_params_set_access(m->slave, hp, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0 ||
        (err = snd_pcm_hw_params_set_format(m->slave, hp, io->format)) < 0 ||
        (err = snd_pcm_hw_params_set_channels(m->slave, hp, io->channels)) < 0 ||
        (err = snd_pcm_hw_params_set_rate(m->slave, hp, rate, 0)) < 0 ||
        (err = snd_pcm_hw_params_set_period_size_near(m->slave, hp, &period, NULL)) < 0 ||
        (err = snd_pcm_hw_params_set_buffer_size_near(m->slave, hp, &buffer)) < 0 ||
        (err = snd_pcm_hw_params(m->slave, hp)) < 0) {
        logf_("%s slave hw_params failed: %s", dir(m), snd_strerror(err));
        return err;
    }
    m->slave_period = period;
    m->slave_buffer = buffer;
    m->frame_bytes = snd_pcm_format_physical_width(io->format) / 8 * io->channels;

    if (m->resample) {
        re_free(m->re);
        free(m->tmp);
        m->re = NULL;
        m->tmp = NULL;
        int qc, qp;
        read_quality(&qc, &qp);
        if (io->stream == SND_PCM_STREAM_CAPTURE) {
            m->re = re_new(io->channels, m->slave_rate, io->rate, qc,
                           (unsigned)(io->buffer_size + 2 * period + 64));
            m->tmp_frames = buffer;
            m->tmp = malloc((size_t)buffer * m->frame_bytes);
        } else {
            m->re = re_new(io->channels, io->rate, m->slave_rate, qp,
                           (unsigned)(buffer + 2 * period + 64));
        }
        if (!m->re || (io->stream == SND_PCM_STREAM_CAPTURE && !m->tmp)) {
            logf_("%s engine alloc failed", dir(m));
            return -ENOMEM;
        }
        m->fifo_min = ~0ul;
        logf_("%s resampler quality %d, latency %d frames",
              dir(m), io->stream == SND_PCM_STREAM_CAPTURE ? qc : qp, re_latency_in(m->re));
    }

    logf_("%s hw_params: %s %uch app %uHz period %lu buffer %lu | slave %uHz period %lu buffer %lu",
          dir(m), snd_pcm_format_name(io->format), io->channels, io->rate,
          (unsigned long)io->period_size, (unsigned long)io->buffer_size,
          rate, (unsigned long)period, (unsigned long)buffer);

    /* slave never auto-starts: ioplug decides when, and calls cb_start */
    snd_pcm_uframes_t boundary;
    if ((err = snd_pcm_sw_params_current(m->slave, sp)) < 0 ||
        (err = snd_pcm_sw_params_get_boundary(sp, &boundary)) < 0 ||
        (err = snd_pcm_sw_params_set_start_threshold(m->slave, sp, boundary)) < 0 ||
        (err = snd_pcm_sw_params_set_stop_threshold(m->slave, sp, buffer)) < 0 ||
        (err = snd_pcm_sw_params_set_avail_min(m->slave, sp, period)) < 0 ||
        (err = snd_pcm_sw_params(m->slave, sp)) < 0) {
        logf_("%s slave sw_params failed: %s", dir(m), snd_strerror(err));
        return err;
    }
    return 0;
}

static int cb_hw_free(snd_pcm_ioplug_t *io)
{
    mpcrate_t *m = io->private_data;
    return snd_pcm_hw_free(m->slave);
}

static int cb_poll_descriptors_count(snd_pcm_ioplug_t *io)
{
    mpcrate_t *m = io->private_data;
    return snd_pcm_poll_descriptors_count(m->slave);
}

static int cb_poll_descriptors(snd_pcm_ioplug_t *io, struct pollfd *pfd, unsigned int space)
{
    mpcrate_t *m = io->private_data;
    return snd_pcm_poll_descriptors(m->slave, pfd, space);
}

static int cb_poll_revents(snd_pcm_ioplug_t *io, struct pollfd *pfd, unsigned int nfds,
                           unsigned short *revents)
{
    mpcrate_t *m = io->private_data;
    return snd_pcm_poll_descriptors_revents(m->slave, pfd, nfds, revents);
}

static int cb_close(snd_pcm_ioplug_t *io)
{
    mpcrate_t *m = io->private_data;
    logf_("%s close: %llu frames, %lu transfers (%lu short), %lu xruns, %lu dropped",
          dir(m), m->total_frames, m->transfers, m->short_transfers, m->xruns, m->dropped);
    snd_pcm_close(m->slave);
    re_free(m->re);
    free(m->tmp);
    free(m);
    return 0;
}

static const snd_pcm_ioplug_callback_t callbacks = {
    .start = cb_start,
    .stop = cb_stop,
    .prepare = cb_prepare,
    .pointer = cb_pointer,
    .transfer = cb_transfer,
    .hw_params = cb_hw_params,
    .hw_free = cb_hw_free,
    .poll_descriptors_count = cb_poll_descriptors_count,
    .poll_descriptors = cb_poll_descriptors,
    .poll_revents = cb_poll_revents,
    .close = cb_close,
};

/* Copy the slave's capabilities into ioplug constraints, so the app negotiates what the
 * real device would accept. In resample mode the app is offered 44.1 kHz instead, with
 * S32_LE only (what the engine handles) and generous period/buffer ranges. */
static int set_constraints(mpcrate_t *m)
{
    snd_pcm_ioplug_t *io = &m->io;
    snd_pcm_hw_params_t *hp;
    snd_pcm_hw_params_alloca(&hp);
    int err = snd_pcm_hw_params_any(m->slave, hp);
    if (err < 0)
        return err;

    unsigned int access[] = { SND_PCM_ACCESS_RW_INTERLEAVED };
    unsigned int formats[SND_PCM_FORMAT_LAST + 1], nfmt = 0;
    for (int f = 0; f <= SND_PCM_FORMAT_LAST; f++)
        if (snd_pcm_hw_params_test_format(m->slave, hp, (snd_pcm_format_t)f) == 0)
            formats[nfmt++] = (unsigned int)f;
    if (!nfmt)
        return -EINVAL;

    unsigned int cmin, cmax, rmin, rmax, pmin, pmax;
    snd_pcm_uframes_t psmin, psmax, bsmin, bsmax;
    int dir_ = 0;
    snd_pcm_hw_params_get_channels_min(hp, &cmin);
    snd_pcm_hw_params_get_channels_max(hp, &cmax);
    snd_pcm_hw_params_get_rate_min(hp, &rmin, &dir_);
    snd_pcm_hw_params_get_rate_max(hp, &rmax, &dir_);
    snd_pcm_hw_params_get_periods_min(hp, &pmin, &dir_);
    snd_pcm_hw_params_get_periods_max(hp, &pmax, &dir_);
    snd_pcm_hw_params_get_period_size_min(hp, &psmin, &dir_);
    snd_pcm_hw_params_get_period_size_max(hp, &psmax, &dir_);
    snd_pcm_hw_params_get_buffer_size_min(hp, &bsmin);
    snd_pcm_hw_params_get_buffer_size_max(hp, &bsmax);

    m->resample = !(rmin <= APP_RATE && APP_RATE <= rmax);
    m->slave_rate = (rmin <= 48000 && 48000 <= rmax) ? 48000 : rmin;
    if (m->resample) {
        int has_s32 = 0;
        for (unsigned i = 0; i < nfmt; i++)
            has_s32 |= formats[i] == SND_PCM_FORMAT_S32_LE;
        if (!has_s32) {
            logf_("%s slave has no S32_LE, cannot resample", dir(m));
            return -EINVAL;
        }
        formats[0] = SND_PCM_FORMAT_S32_LE;
        nfmt = 1;
    }

    unsigned int wmin = 64, wmax = 0;
    for (unsigned int i = 0; i < nfmt; i++) {
        int w = snd_pcm_format_physical_width((snd_pcm_format_t)formats[i]);
        if (w > 0 && (unsigned)w < wmin) wmin = (unsigned)w;
        if (w > 0 && (unsigned)w > wmax) wmax = (unsigned)w;
    }
    unsigned int fbmin = wmin / 8 * cmin, fbmax = wmax / 8 * cmax;

    logf_("%s slave caps: %u formats, ch %u-%u, rate %u-%u, periods %u-%u, "
          "period %lu-%lu, buffer %lu-%lu frames -> %s",
          dir(m), nfmt, cmin, cmax, rmin, rmax, pmin, pmax,
          (unsigned long)psmin, (unsigned long)psmax,
          (unsigned long)bsmin, (unsigned long)bsmax,
          m->resample ? "RESAMPLE" : "pass-through");

    unsigned int rlo = rmin, rhi = rmax;
    if (m->resample) {
        rlo = rhi = APP_RATE;
        /* durations scale by 44.1/48; keep the slave's limits, slightly widened */
        psmin = psmin * APP_RATE / m->slave_rate;
        psmax = psmax * APP_RATE / m->slave_rate;
        bsmin = bsmin * APP_RATE / m->slave_rate;
        bsmax = bsmax * APP_RATE / m->slave_rate;
        if (psmin < 1) psmin = 1;
        if (bsmin < 2) bsmin = 2;
    }

    if ((err = snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_ACCESS, 1, access)) < 0 ||
        (err = snd_pcm_ioplug_set_param_list(io, SND_PCM_IOPLUG_HW_FORMAT, nfmt, formats)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_CHANNELS, cmin, cmax)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_RATE, rlo, rhi)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_PERIODS, pmin, pmax)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_PERIOD_BYTES,
                                               (unsigned)psmin * fbmin, (unsigned)psmax * fbmax)) < 0 ||
        (err = snd_pcm_ioplug_set_param_minmax(io, SND_PCM_IOPLUG_HW_BUFFER_BYTES,
                                               (unsigned)bsmin * fbmin, (unsigned)bsmax * fbmax)) < 0)
        return err;
    return 0;
}

static int is_target_card(snd_config_t *conf)
{
    static int target = -2;
    if (target == -2)
        target = snd_card_get_index(TARGET_CARD);
    snd_config_iterator_t i, next;
    snd_config_for_each(i, next, conf) {
        snd_config_t *n = snd_config_iterator_entry(i);
        const char *id;
        if (snd_config_get_id(n, &id) < 0 || strcmp(id, "card") != 0)
            continue;
        long l;
        const char *s;
        int card = -1;
        if (snd_config_get_integer(n, &l) >= 0)
            card = (int)l;
        else if (snd_config_get_string(n, &s) >= 0)
            card = snd_card_get_index(s); /* accepts "UAC2Gadget" or "3" */
        return card >= 0 && card == target;
    }
    return 0;
}

static int open_wrapper(snd_pcm_t **pcmp, const char *name, snd_config_t *root,
                        snd_config_t *conf, snd_pcm_stream_t stream, int mode)
{
    mpcrate_t *m = calloc(1, sizeof(*m));
    if (!m)
        return -ENOMEM;
    /* slave non-blocking: the ioplug layer does the waiting via our poll fds */
    int err = _snd_pcm_hw_open(&m->slave, name, root, conf, stream, mode | SND_PCM_NONBLOCK);
    if (err < 0) {
        free(m);
        return err;
    }
    m->io.version = SND_PCM_IOPLUG_VERSION;
    m->io.name = "mpcrate (" TARGET_CARD ")";
    m->io.callback = &callbacks;
    m->io.private_data = m;
    m->io.poll_fd = -1;
    m->io.mmap_rw = 0;

    err = snd_pcm_ioplug_create(&m->io, name, stream, mode);
    if (err < 0) {
        logf_("ioplug_create failed: %s", snd_strerror(err));
        snd_pcm_close(m->slave);
        free(m);
        return err;
    }
    err = set_constraints(m);
    if (err < 0) {
        logf_("constraints failed: %s", snd_strerror(err));
        snd_pcm_ioplug_delete(&m->io); /* calls cb_close -> frees m */
        return err;
    }
    *pcmp = m->io.pcm;
    return 0;
}

__attribute__((visibility("default")))
SND_PCM_PLUGIN_DEFINE_FUNC(mpcrate)
{
    if (!is_target_card(conf))
        return _snd_pcm_hw_open(pcmp, name, root, conf, stream, mode);

    logf_("open %s %s mode=0x%x", name ? name : "?",
          stream == SND_PCM_STREAM_PLAYBACK ? "playback" : "capture", mode);
    int err = open_wrapper(pcmp, name, root, conf, stream, mode);
    if (err >= 0)
        return err;
    /* never leave the app without its USB device */
    logf_("wrapper failed (%s), falling back to plain hw", snd_strerror(err));
    return _snd_pcm_hw_open(pcmp, name, root, conf, stream, mode);
}

SND_PCM_PLUGIN_SYMBOL(mpcrate);
