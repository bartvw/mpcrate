# Making 48 kHz mode survive a reboot

Today `apply48` is runtime-only. This note looks at where a boot-time hook could live, based on a read-only inspection of firmware 1.4.0.8 with SampQOL on 2026-12-05.

## What has to happen at every boot

These steps must run before the app opens `hw:UAC2Gadget`:
1. Set the gadget to 48 kHz, using the configfs sequence with unlink and relink. This needs the app stopped, because the gadget is rebound.
2. Make the app's `hw:` opens reach the plugin, through the `alsa.conf` bind mount or a SampQOL hook.
3. Put the plugin `.so` somewhere the app can load it.

## How the MPC boots a mod

On firmware 1.4 with Developer Mode on, **the MPC app itself runs the card-root `autorun.sh`** after an on-screen prompt. The boot log says `About to run unprotected script: /media/MPCSAMPLE/autorun.sh`, and the script runs as the transient unit `autorun-sh.service`.

```
MPC app (stock, running) ── prompt ── /media/MPCSAMPLE/autorun.sh   (unprotected on 1.4)
   └─ SampQOL's root autorun.sh   pins every SampQOL file in autorun/ by SHA-256
        └─ systemd-run qol-run.sh → stops the stock app → usb16-gadget.sh start → app with mpcqol.so
```

- **The hash-checked path is firmware 1.3's.** There, the firmware checks `autorun/autorun.json` against `autorun/autorun.check`, and `autorun/autorun.sh` pins the card-root `autorun.sh`. On 1.4 that chain isn't used: nothing verifies the card-root script.
- **SampQOL's files in `autorun/` stay pinned** by the root script. Editing any of them makes SampQOL refuse to start, by design.
- **Everything else writable at boot** is either in RAM (`/run`, configfs) or the persistent `/data` partition (`/var/lib`).
  - systemd doesn't load units from `/data`, and `/etc` is read-only.
  - `az0x-usb-gadget` variants only choose between scheme files in read-only `/usr/lib`.
  - `mpcqol.conf` has no option for running a command.

## Options

### A. Built into SampQOL (recommended)

The author adds an option such as `usb48k=1` inside his pinned scripts, for example in `usb16-gadget.sh start`, which already runs with the app stopped at every launch:
1. set the gadget rates to 48000;
2. copy the `.so` to `/run`;
3. bind-mount the `alsa.conf` with the one-line change, or redirect `hw:UAC2Gadget` in `mpcqol.so`'s `snd_pcm_open` hook.

- **Persistence:** fully persistent, through his own signed chain.
- **Fallback:** his crash fallback (`recover_stock` → `usb16-gadget.sh off`) already rebuilds the gadget at 44.1 kHz. The plugin then switches to pass-through by itself.
- **Effort for him:** small. The repo has a working reference in `device/mpcrate-test.sh apply48`.
- **Risk:** none beyond what was tested.

### B. One command after each boot (interim, no persistence)

Keep everything runtime-only, but make re-applying it trivial. After the MPC has booted and the Mac is connected, run a single command:

```sh
ssh root@192.168.155.1 'setsid sh /media/MPCSAMPLE/mpcrate/mpcrate.sh on </dev/null >/dev/null 2>&1 &'
```

Then swap the cable to the phone. `mpcrate.sh` would be a slimmed-down `mpcrate-test.sh` with `on`, `off` and `status`, no test modes.

- **Risk:** none; a reboot is still a full reset.
- **Cost:** about 20 seconds and a Mac (or any SSH client on the USB network) after each boot.

### C. Persistent ALSA config in `/var/lib/alsa/conf.d` (not recommended)

`alsa.conf` loads `/var/lib/alsa/conf.d` at every start, and that's on persistent `/data`. A file there could redirect `pcm.hw` to the plugin with no bind mount. ALSA config hooks can even load a library at config load time, which could also do the gadget change.

Why not:
- It **survives reboots, SampQOL's stock fallback and removing the SD card**. A broken or missing `.so` would break *every* `hw:` open, including the built-in I2S audio, until the file is deleted over SSH.
- Doing the gadget rebind from inside the app's ALSA config load means racing the app's own device setup.
- A firmware update might or might not clear it.

### E. Card-root wrapper `autorun.sh` (firmware 1.4, Developer Mode)

Rename SampQOL's root `autorun.sh` to `autorun-sampqol.sh`, with its content unchanged, and put a small wrapper in its place. The firmware runs the wrapper, which:

1. **Checks it's enabled.** If `/media/MPCSAMPLE/mpcrate/enabled` is missing, it skips straight to step 6.
2. **Stops the stock app,** with `systemctl stop ac50.service`, exactly as `qol-run.sh` would a moment later.
3. **Aligns the gadget with SampQOL's setting,** with `autorun/usb16-gadget.sh start mpcqol.conf`. The file is executed, not modified.
4. **Sets the gadget to 48 kHz,** with the configfs unlink/relink sequence.
5. **Wires in the plugin:** copies the `.so` to `/run/mpcrate` and bind-mounts the one-line `alsa.conf`.
6. **Runs `autorun-sampqol.sh`.** SampQOL starts as usual: its gadget check finds the gadget already set up and leaves it alone.
7. **Safety net:** if SampQOL's script fails, for example on its pin check, or neither `qol-run` nor the stock app is running about 10 s later, it undoes steps 4–5 and starts the stock app again.

**Undo:**
- **Turn 48 kHz off but keep SampQOL:** delete `mpcrate/enabled`.
- **Fully revert:** rename `autorun-sampqol.sh` back to `autorun.sh`.
- **Start stock:** take the card out.

**Fallback behaviour:** SampQOL's crash fallback still resets the gadget to 44.1 kHz, and the plugin then passes audio straight through.

**Caveats:**
- A SampQOL update that copies a new `autorun.sh` replaces the wrapper. 48 kHz then simply stops, which is harmless, and the wrapper has to be put back.
- It's 1.4-specific. Firmware 1.3 still uses the hash-checked folder path.

### D. Adding our own entry to `autorun.json` (rejected)

On 1.3 this would mean producing a valid `autorun.check` for a changed `autorun.json`, which requires working around the firmware's validation. Not needed on 1.4 (see E).

## Recommendation

1. **Now:** E (below). A card-root wrapper gives real persistence on 1.4, needs no edits to SampQOL's files, and can be undone by renaming one file.
2. **Lasting:** A, through the SampQOL author, so it survives SampQOL updates and needs no wrapper.
