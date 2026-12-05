# CLAUDE.md

Guidance for Claude Code when working in this repository.

## What this is

mpcrate is an ALSA ioplug plugin that lets the MPC Sample's USB audio gadget run at 48 kHz, while the MPC app keeps 44.1 kHz. It converts in both directions with speexdsp. [README.md](README.md) covers how it works, the test results and how it could be integrated.

## Build and test

```sh
docker build --platform linux/arm64 -t mpcrate-build:noble build/   # once; toolchain image
sh build.sh          # offline engine test + aarch64 plugin, probe and test_engine into out/
```

- `build.sh` runs with `--network none` and must stay offline.
- The engine test (`test_engine`, no arguments) must print `ALL PASS` before anything goes to a device.
- Target: glibc **≤ 2.39** and alsa-lib **1.2.11**, which is what the MPC has. Don't use a newer build image; Debian 13's glibc 2.41, for example, is too new for the device.
- Check exported symbols after changes. Only `_snd_pcm_mpcrate_open` and `__snd_pcm_mpcrate_open_dlsym_pcm_001` should be exported (`mpcrate.map`).

## Working with the device

The MPC is reached over SSH on the USB network: `root@192.168.155.1` in developer mode, with SampQOL installed.

- **Ask the user before any write or state change on the device.** That includes copying files, stopping or starting the app, configfs writes and mounts. Read-only inspection is fine. The user's main concern is not bricking the unit.
- **Runtime-only changes.** Use configfs, `/run` and bind mounts. Never write under `/usr`, `/etc` or `/var/lib`: `/var/lib` is the persistent `/data` partition, so `/var/lib/alsa/conf.d` would survive a reboot. Never use `az0x-usb-gadget switch --persist`.
- **Don't modify SampQOL's files** (`/media/MPCSAMPLE/autorun/*`, `mpcqol.so`, `mpcqol.conf`). Calling its scripts the way `qol-run.sh` does is fine, for example `usb16-gadget.sh stopapp` or `start <conf>`.
- **Gadget changes drop SSH.** Run anything that rebinds the gadget detached (`setsid ... &`) and have it log to the SD card (`/media/MPCSAMPLE/mpcrate/`). With a phone plugged in there is no SSH at all.
- **BusyBox userland:** there's no `nice` (use `renice`), no `timeout`, no `head -N` (use `head -n N`), and `diff` prints unified output.
- **Replacing the plugin `.so` while the app has it mapped:** copy it to a temporary name and `mv` it over the old file. Never `cp` over it directly: overwriting a mapped library can crash the app.

## Boot persistence

`device/autorun-wrapper.sh` becomes the card-root `autorun.sh`. Firmware 1.4 runs that file in Developer Mode without checking it. SampQOL's original is kept, unchanged, as `autorun-sampqol.sh`.

`device/boot.sh` must never reboot, and any failure must leave the MPC as SampQOL or stock expects it. Run `tests/boot_test.sh` in `alpine:3.16.3` after every change. It needs the stock `alsa.conf` and SampQOL's root `autorun.sh` as reference files; these are not in the repo.

## Code notes

- `cb_pointer`/`cb_transfer` run in the app's real-time audio thread. Avoid allocation, blocking and unthrottled logging there. Logging is rate-limited (`note_xrun`) or periodic (`stats_tick`).
- The ioplug pointer is returned modulo `buffer_size` and must never go backwards; `pointer_resample` clamps it. For playback it must not pass the app's own position either.
- The slave is opened `SND_PCM_NONBLOCK` with `start_threshold = boundary`. ioplug decides when to start, and `cb_start` pads the output with silence because an empty playback stream returns `EPIPE` on start.
- The plugin picks pass-through or resample mode once, at open, from the slave's rate range. That's why the gadget is set to 48000 only and not a rate list.
- `rate_engine.c` includes speexdsp's `resample.c` directly, with `RANDOM_PREFIX=mpcrate_spx` and `OUTSIDE_SPEEX`.

## third_party

`third_party/speexdsp-1.2.1/` holds unmodified upstream files; see [PROVENANCE.md](third_party/speexdsp-1.2.1/PROVENANCE.md). Don't edit them. To update:
1. Fetch the new release through a verifiable channel, such as Debian's signed source archive or the upstream GPG signature.
2. Cross-check it against a second, independent source.
3. Record the hashes in PROVENANCE.md.

Ask the user before downloading anything or installing software on their Mac.
