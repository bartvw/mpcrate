/* mpcrate-probe: open a PCM by name and report what came back. Used for a dry run:
 *   ALSA_CONFIG_PATH=/run/mpcrate/alsa.conf ./mpcrate-probe hw:UAC2Gadget c
 * Opens non-blocking, prints the PCM type (HW vs IOPLUG), closes. Touches nothing else.
 * "Device or resource busy" is expected while the MPC app holds the device. */
#include <stdio.h>
#include <string.h>
#include <alsa/asoundlib.h>

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <pcm name> <p|c>\n", argv[0]);
        return 2;
    }
    snd_pcm_stream_t st = argv[2][0] == 'p' ? SND_PCM_STREAM_PLAYBACK : SND_PCM_STREAM_CAPTURE;
    snd_pcm_t *pcm;
    int err = snd_pcm_open(&pcm, argv[1], st, SND_PCM_NONBLOCK);
    printf("%s %s: ", argv[1], argv[2]);
    if (err < 0) {
        printf("open failed: %s\n", snd_strerror(err));
        return 1;
    }
    printf("opened, type %s\n", snd_pcm_type_name(snd_pcm_type(pcm)));
    snd_output_t *out;
    snd_output_stdio_attach(&out, stdout, 0);
    snd_pcm_dump(pcm, out);
    snd_pcm_close(pcm);
    return 0;
}
