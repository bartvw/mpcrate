# 48 kHz USB audio on the MPC Sample: the first experiment

> **Background document.** This was written after the first experiment, before the mpcrate plugin existed. It explains why a converter is needed. The "Proposed change in SampQOL" section is what the plugin in this repository now does, outside SampQOL. For the current state, see the [README](../README.md).

Tested 2026-12-05 on an MPC Sample running SampQOL with 18-channel USB outputs on (`usb16outs=1`).

## Summary

The MPC Sample's USB audio gadget can offer 48 kHz alongside 44.1 kHz at runtime, and a Pixel phone switches to 48 kHz when it is offered. The MPC app only runs at 44.1 kHz, so it then overruns its USB input several times a second: audio plays about 1.5 semitones low and skips.

The missing piece is sample-rate conversion between the 48 kHz USB link and the app's 44.1 kHz. SampQOL already sits between the app and ALSA through its preloaded library, so it looks like the natural place for it.

**The ask:** would you consider an optional 48 kHz USB mode in SampQOL that:

1. offers 44100 and 48000 Hz on the UAC2 gadget, and
2. resamples the UAC2 streams in both directions when the host picks 48 kHz?

## Why 48 kHz

Pixel phones (and Android in general) mix at 48 kHz. When the USB device only offers 44.1 kHz, the phone resamples, and on Pixels that resampling is audibly poor: constant crackles when playing music into the MPC over USB.

The baseline test below shows the 44.1 kHz stream reaching the MPC complete and on time (no gaps or rate drift at 2-second resolution). So the crackles appear to be in the audio the phone sends, not caused by the MPC. If the phone can stay at its native 48 kHz, the MPC can do a clean conversion instead.

## Test environment

| Item | Value |
|---|---|
| Kernel | `6.18.59-imb-2026-10-26-rt9`, PREEMPT_RT, aarch64 |
| Gadget | configfs gadget `ac50`, built by `az0x-usb-gadget` → `gt load` (libusbgx) from `/usr/lib/az0x-usb-gadget/ac50.scheme` |
| Functions in config `c.1` | `uac2.audio`, `ncm.network`, `midi.midi` (in that order in the scheme) |
| UAC2 settings | `c_chmask=3`, `p_chmask=0x3ffff` (18 ch, via SampQOL's `usb16-gadget.sh` bind-mount), `c_ssize=p_ssize=4`, `c_sync=async`, `shared_clock=1`, `req_number=8`, `c_srate=p_srate=44100` |
| Link speed | high-speed |
| ALSA | card 3 `UAC2Gadget`; the app opens `pcm0c` (2 ch) and `pcm0p` (18 ch) directly, `S32_LE`, 44100 Hz, `RW_INTERLEAVED`, period 24 / buffer 384 frames (capture), period 32 / buffer 512 frames (playback) |
| App's USB clock handling | The app binary references the u_audio `Capture Pitch` / `Playback Pitch` controls; there's no sign it watches `Capture Rate` / `Playback Rate` |

Note: `c_*` is the gadget's capture side, which is audio **from** the host (phone → MPC).

## How the rate list was enabled at runtime

The kernel's f_uac2 accepts a comma-separated rate list (`44100,48000`) in `c_srate`/`p_srate`. But it refuses any attribute write with `EBUSY` while the function is linked into a configuration, even with the UDC unbound. Unbinding alone is not enough.

The sequence that worked (app stopped first, all in configfs, so a reboot reverts it):

```sh
G=/sys/kernel/config/usb_gadget/ac50
C=$G/configs/c.1
F=$G/functions/uac2.audio
echo "" > $G/UDC                                   # unbind
rm $C/uac2.audio $C/ncm.network $C/midi.midi       # unlink all, so they can be relinked in order
echo 44100,48000 > $F/c_srate
echo 44100,48000 > $F/p_srate
for f in uac2.audio ncm.network midi.midi; do      # relink in the scheme's order to keep interface numbers
    ln -s $G/functions/$f $C/$f
done
echo fcc00000.usb > $G/UDC                         # rebind
```

Result: `c_srate=p_srate=44100,48000`, the gadget bound with `p_chmask=0x3ffff` intact, and NCM and MIDI came back. dmesg showed the full-speed descriptor size grow from 3240 to 3528 bytes (18 ch × 4 B × 45 → 49 frames), confirming that 48 kHz was advertised.

Because `shared_clock=1`, host-to-device and device-to-host share one clock, so both directions run at whatever rate the host picks.

A scheme-file route (adding the list to `ac50.scheme`, as `usb16-gadget.sh` does for `p_chmask`) was not tried. It's unknown whether the bundled libusbgx/`gt` passes a rate list through.

## Results

Measured by sampling `/proc/asound/card3/pcm0c/sub0/status` every 2 s while the app ran, and computing frames/s from `hw_ptr`.

| | Baseline (stock, 44.1 kHz only) | 44.1 + 48 kHz offered |
|---|---|---|
| Rate the Pixel used | 44.1 kHz | 48 kHz (lower pitch heard; larger descriptor) |
| Incoming frames/s | 44,104 average over 71 s (2-s readings 43,942–44,265) | Not measurable: `hw_ptr` kept resetting |
| `hw_ptr` behaviour | Climbs steadily | Sawtooth, never above about 7,500, then back near 0 |
| What was heard | Usual Pixel crackles | About 1.5 semitones low, "skippy", not smooth |
| App | Fine | Kept running, no crash; SampQOL didn't fall back to stock |

## Why it skips at 48 kHz

The app opens the capture PCM at 44100 Hz and reads at that rate, clocked by the I2S codec. At 48 kHz the gadget delivers about 3,900 more frames per second than the app reads. With a 384-frame buffer, that fills in about 0.1 s; the stream overruns, and the app re-prepares it (`hw_ptr` back to 0). The sawtooth in the log fits a restart roughly every 0.1–0.2 s. That's inferred from 2-second samples, not timed directly.

The lower pitch is 48 kHz samples played at 44.1 kHz: a ratio of 0.919, about −1.47 semitones.

## Proposed change in SampQOL

The idea is to hide the USB rate from the app entirely:

```
Phone ──48k──▶ UAC2 gadget (card 3 capture) ──▶ [mpcqol.so: read 48k, resample → 44.1k] ──▶ app reads 44.1k
Phone ◀──48k── UAC2 gadget (card 3 playback) ◀── [mpcqol.so: resample 44.1k → 48k, 18 ch] ◀── app writes 44.1k
```

1. **Gadget:** when the option is on, set `c_srate`/`p_srate` to `44100,48000` (or `48000,44100`) during the existing usb16 gadget setup, while the app isn't running. The unlink/relink sequence above works; a scheme edit might too.
2. **Opening the PCMs:** the app always gets a 44.1 kHz view of card 3. Since the active gadget rate is only known after the host picks one, the hook would read it from the `Capture Rate` / `Playback Rate` ALSA controls, and follow changes through their events. Then it reopens the real PCM at that rate.
3. **Capture (phone → MPC, 2 ch):** wrap `snd_pcm_readi` (or whatever the app uses) on the UAC2 capture handle. Read at the real rate and run an asynchronous resampler to 44.1 kHz. Use the fill level for drift correction, since the gadget runs async with feedback.
4. **Playback (MPC → phone, 18 ch):** wrap `snd_pcm_writei` the same way, from 44.1 kHz to the real rate.
5. **Clock correction:** the app currently adjusts `Capture Pitch` / `Playback Pitch` to lock USB to the codec clock. With a resampler in between, either its pitch values have to be scaled for 48 kHz, or the resampler takes over drift correction and the pitch controls stay at nominal.
6. **44.1 kHz host:** pass straight through, as today.

The CPU cost should be small: 2 ch in and 18 ch out on aarch64. libasound's built-in linear `rate` plugin would be low quality; a small polyphase or speexdsp-style resampler compiled into `mpcqol.so` would be better.

## Open questions and risks

- Does the bundled libusbgx/`gt` accept a rate list in the scheme, or does it have to be set through configfs as above?
- Latency: the resampler adds a few ms on top of the app's 24/32-frame periods. How much is acceptable?
- Which rate should be listed first? The app opens at boot before any host is attached, at the first listed rate. With a resampler in place that matters less.
- macOS, Windows and iOS hosts may also choose 48 kHz once it's offered, which would change their behaviour too (probably for the better, but untested).
- Not checked: whether the app's xrun recovery or `Capture Pitch` logic misbehaves when the rate changes mid-stream, beyond what's described above.

## Reproducing the test

This experiment was run with a one-off script that has since been removed. [`device/mpcrate-test.sh`](../device/mpcrate-test.sh) `apply48` makes the same gadget change, using the same unlink/relink sequence, and also loads the converter plugin. To see the failure without conversion, as described above, the gadget change alone is enough. Run the configfs sequence from "How the rate list was enabled at runtime" with the app stopped, then relaunch the app through `qol-run.sh`. A reboot undoes it.
