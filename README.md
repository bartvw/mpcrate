# mpcrate: 48 kHz USB audio for the MPC Sample

mpcrate lets a USB host (phone or computer) run the MPC Sample's USB audio at **48 kHz**, while the MPC app keeps its fixed 44.1 kHz. It's a small ALSA plugin that converts between the two in both directions. It works alongside SampQOL and needs no changes to the firmware, the kernel or SampQOL.

**Why:** Android mixes at 48 kHz. When the MPC offers only 44.1 kHz, Pixel phones resample badly, and music played into the MPC over USB crackles constantly. If the phone can stay at 48 kHz, the MPC can do the conversion cleanly instead.

## Status

Tested on 2026-12-05 on firmware 1.4.0.8 (kernel 6.18.59-rt) with SampQOL and its 18-channel USB outputs on.

| Test | Result |
|---|---|
| Gadget at 48 kHz only, Mac host | Sounds normal. USB side 48,0xx frames/s; app side 44,097–44,108 frames/s in both directions. |
| Gadget at 48 kHz only, Pixel host | **Crackles gone.** The Pixel streams at 48 kHz. 0 xruns, 0 dropped frames. |
| Gadget at 44.1 kHz (plugin in pass-through) | Identical to stock: same period and buffer sizes, no xruns. |
| Offline conversion test (in Docker) | Exact pitch, 97–115 dB SNR, no gaps (`test_engine`). |
| Boot wrapper (`install-boot.sh`), real reboot | SampQOL started as usual with 48 kHz and the plugin in place. The setup added about 4 s to boot (`boot.log`). |
| Stock app (no SampQOL), stock 2-channel gadget at 48 kHz, Pixel host (`stock48`) | Sounds clean. App side 44,100 frames/s, 0 xruns, 0 drops. The plugin doesn't depend on SampQOL. |
| Long session, Pixel host | About 26 minutes of streaming over a 30-minute span: sounded fine throughout. App side averaged 44,099.9 frames/s (every 10-s interval between 44,094 and 44,109). 0 xruns, 0 drops, 0 short transfers. The input buffer stayed in the same 0–138 frame band from start to finish, so there was no drift creep: the app's pitch correction keeps working through the conversion. |

The output direction (18 ch, MPC → host) was exercised with the Mac for about 2 minutes, with 0 xruns. The Pixel didn't record from the MPC, so that direction got no long run.

**Not done yet:**
- **A long run of the output direction**, with a host recording the MPC's outputs.
- **CPU optimisation.** See [CPU](#cpu).

## How it works

```
Phone ──48k──▶ UAC2 gadget ──▶ mpcrate: 48k → 44.1k (2 ch) ──▶ app reads hw:UAC2Gadget at 44.1k
Phone ◀──48k── UAC2 gadget ◀── mpcrate: 44.1k → 48k (18 ch) ◀── app writes hw:UAC2Gadget at 44.1k
```

### 1. Gadget at 48 kHz

f_uac2 refuses attribute writes with `EBUSY` while the function is linked into a config, even with the UDC unbound. This configfs sequence works, run with the app stopped:

```sh
G=/sys/kernel/config/usb_gadget/ac50; C=$G/configs/c.1
echo "" > $G/UDC
rm $C/uac2.audio $C/ncm.network $C/midi.midi
echo 48000 > $G/functions/uac2.audio/c_srate
echo 48000 > $G/functions/uac2.audio/p_srate
for f in uac2.audio ncm.network midi.midi; do ln -s $G/functions/$f $C/$f; done  # scheme order
echo fcc00000.usb > $G/UDC
```

- **48000 only:** I use 48000 rather than a list like `44100,48000`. With a list, the host picks the rate *after* the app has opened the device, so the plugin can't know which rate to use. Because of `shared_clock=1`, both directions then run at 48 kHz.
- **SampQOL stays intact:** `p_chmask` (18 channels) survives the sequence, and `usb16-gadget.sh start` leaves the gadget alone afterwards. It reports either "already 18 ch" or "already stock".

### 2. The app reaches the plugin through ALSA's config

The app opens `hw:UAC2Gadget` directly. A copy of `/usr/share/alsa/alsa.conf` is bind-mounted from `/run`. It differs from the original in one line, plus the plugin location:

```
pcm.hw { ... type mpcrate ... }          # was: type hw
pcm_type.mpcrate { lib "/run/mpcrate/libasound_module_pcm_mpcrate.so" }
```

Every `hw:X` open now goes through the plugin:
- **Other cards** (I2S, MIDI) go straight to libasound's own hw plugin (`_snd_pcm_hw_open`), with no overhead.
- **`UAC2Gadget`** gets an ioplug wrapper around the real hw device. The wrapper picks its mode when the device is opened:
  - **Gadget offers 44.1 kHz:** pass-through.
  - **Gadget offers 48 kHz only:** the app sees a 44.1 kHz device with the same channels and format, and its usual 24- and 32-frame periods.
- **Fallback:** if the wrapper fails, the plugin opens the plain hw device, so the app always gets USB audio.

### 3. Conversion

- **Resampler:** speexdsp's resampler, compiled in and statically prefixed. It runs with float processing and NEON on aarch64, at a fixed 160:147 ratio.
- **Defaults:** quality 5 for audio coming in (2 channels) and 3 for audio going out (18 channels). They can be changed with `/run/mpcrate/quality`.
- **What the app sees:** a small FIFO on each side. The "hardware pointer" the app sees is derived from the real device's position plus the FIFO level, converted to 44.1 kHz frames. That value never goes backwards.
- **Clock drift:** the app's own drift correction, through the `Capture Pitch`/`Playback Pitch` controls, still sees fill levels that follow the real USB buffers, so it keeps working through the conversion. The 26-minute Pixel session confirmed this: the buffer level stayed in the same band throughout.
- **Startup:** before starting the output, the plugin pads it with one period of silence, because an empty stream can't start (`EPIPE`).

### CPU

Measured on the MPC's Cortex-A55 cores (`test_engine benchonly`), as % of one core, resampler only:

| Quality | 2 ch, 48 → 44.1 kHz | 18 ch, 44.1 → 48 kHz |
|---|---|---|
| 2 | 2.5% | 21% |
| 3 | 3.2% | 28% |
| 5 | 4.6% | 43% |

- **With 18 outputs:** the 18-channel output dominates. While audio played, the app's share of total CPU went from 4% to 17%, and the MPC stayed about 78% idle.
- **With 18 outputs off:** the gadget has 2 outputs, and the total cost is about 8% of one core.
- **Possible optimisation:** skip the conversion for silent output channels.

## Try it

**Build** (needs Docker; produces aarch64 binaries in `out/`):

```sh
docker build --platform linux/arm64 -t mpcrate-build:noble build/   # once
sh build.sh
```

The toolchain image is Ubuntu 24.04, pinned by digest, because it has the same glibc (2.39) and alsa-lib (1.2.11) as the MPC.

**Run on the MPC** (developer mode, SSH over USB). Copy `out/*` and `device/mpcrate-test.sh` to `/media/MPCSAMPLE/mpcrate/`, then:

```sh
cd /media/MPCSAMPLE/mpcrate
sh mpcrate-test.sh dryrun                                      # app untouched: plugin loads, routing is right
setsid sh mpcrate-test.sh apply48 </dev/null >/dev/null 2>&1 &   # gadget 48k + plugin, app relaunched
setsid sh mpcrate-test.sh stock48 </dev/null >/dev/null 2>&1 &   # same with the STOCK app and gadget (undo: reboot)
sh mpcrate-test.sh status                                      # rates, plugin log, stream state
setsid sh mpcrate-test.sh revert  </dev/null >/dev/null 2>&1 &   # or reboot
```

- **Runtime-only:** everything is in configfs and `/run`, and a reboot restores stock. SampQOL's files and `mpcqol.conf` aren't modified.
- **SSH drops:** while the gadget reconnects, SSH over USB drops for a few seconds.
- **Watchdog:** it reverts everything if the app stays down for 20 seconds.
- **`stock48`:** the stock app runs the card-root `autorun.sh` when it starts. Answer **No** to the autorun prompt, or SampQOL takes over again (at 44.1 kHz).
- **Logs:** the plugin logs to `/run/mpcrate/mpcrate.log`, with statistics every 10 seconds. The test script copies the log to the SD card.

## Make it permanent (firmware 1.4)

In Developer Mode, firmware 1.4 runs the card-root `autorun.sh` after its prompt, without checking it. `device/install-boot.sh install` uses that:
1. It renames SampQOL's root `autorun.sh` to `autorun-sampqol.sh`, with its content unchanged and hash-checked.
2. It installs a small wrapper in its place.
3. At every boot, the wrapper stops the stock app, sets the gadget to 48 kHz, wires in the plugin and then starts SampQOL as usual (`device/boot.sh`).
4. If SampQOL doesn't come up, the wrapper undoes everything and starts the stock app.

```sh
cd /media/MPCSAMPLE/mpcrate      # with boot.sh, autorun-wrapper.sh, install-boot.sh and the .so here
sh install-boot.sh install       # disable | enable | uninstall | status
```

- **Turn it off:** `disable` (or delete `mpcrate/enabled`) to boot without 48 kHz.
- **Remove it:** `uninstall` puts SampQOL's original back.
- **Stock:** removing the card always gives a stock boot.
- **Boot log:** `mpcrate/boot.log` on the card.
- **Offline test:** `tests/boot_test.sh` checks the boot logic with mocks, using BusyBox. See [docs/boot-persistence.md](docs/boot-persistence.md) for the options that were considered.

## Bringing it into SampQOL

Two ways, both small:

1. **Ship the plugin and add an option** such as `usb48k=1`. Before launching the app, `qol-run.sh` would:
   1. run the configfs sequence above, after `usb16-gadget.sh start`;
   2. bind-mount the generated `alsa.conf`;
   3. copy the `.so` to `/run`.

   That's what `device/mpcrate-test.sh apply48` does now. The stock fallback in `qol-run.sh` already rebuilds the gadget at 44.1 kHz.
2. **Skip the `alsa.conf` bind mount.** In `mpcqol.so`'s `snd_pcm_open` hook, open the plugin directly for `hw:UAC2Gadget`. For example, `snd_pcm_open_lconf` with a small config `{ type mpcrate ... }`, or link `mpcrate.c` and `rate_engine.c` into `mpcqol.so` and call the open function. That keeps all other ALSA users on the stock config.

## Files

| Path | What |
|---|---|
| `mpcrate.c` | The ALSA ioplug plugin: routing, pass-through and resample modes |
| `rate_engine.c/.h` | Fixed-ratio converter plus FIFO, with no ALSA dependency |
| `test_engine.c` | Offline simulation and CPU benchmark (`benchonly`) |
| `mpcrate-probe.c` | Opens a PCM by name and reports which plugin handled it (used by `dryrun`) |
| `mpcrate.map` | Linker version script: only the plugin entry points are exported |
| `device/mpcrate-test.sh` | On-device test harness: `dryrun`, `bench`, `apply`, `apply48`, `stock48`, `status`, `revert` |
| `device/autorun-wrapper.sh`, `boot.sh`, `install-boot.sh` | Boot persistence on firmware 1.4 (card-root wrapper) |
| `tests/boot_test.sh` | Offline test of the boot scripts (BusyBox, mocks) |
| `docs/boot-persistence.md` | Where a boot hook can live, and why this one |
| `build.sh`, `build/Dockerfile` | Reproducible build |
| `third_party/speexdsp-1.2.1/` | Resampler source only, unmodified; see its [PROVENANCE.md](third_party/speexdsp-1.2.1/PROVENANCE.md) |
| `docs/findings-48k-experiment.md` | The first experiment: gadget at 48 kHz without conversion, and why the app skips |

## License

MIT for this project; see [LICENSE](LICENSE). speexdsp keeps its own BSD-style license ([COPYING](third_party/speexdsp-1.2.1/COPYING)).

**If you distribute the built plugin** (`libasound_module_pcm_mpcrate.so`): it contains speexdsp, so include the text of [third_party/speexdsp-1.2.1/COPYING](third_party/speexdsp-1.2.1/COPYING) with it, for example in a licences file or the release notes. Also include this project's [LICENSE](LICENSE). The plugin links to alsa-lib (LGPL-2.1) only dynamically, so that adds no obligations.
