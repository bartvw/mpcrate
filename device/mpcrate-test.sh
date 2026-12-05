#!/bin/sh
# mpcrate-test.sh: RUNTIME-ONLY tests of the mpcrate ALSA plugin.
#
# What it changes (all in RAM, undone by a reboot):
#   /run/mpcrate/                         plugin .so, generated alsa.conf, quality, log
#   bind mount over /usr/share/alsa/alsa.conf   (stock file on the read-only rootfs is untouched)
#   apply48 only: UAC2 gadget rates in configfs (c_srate/p_srate = 48000); SSH over USB drops
#                 for a few seconds while the gadget re-binds
# Files on the SD card: /media/MPCSAMPLE/mpcrate/ (this script, binaries, copied logs).
# SampQOL's files and autorun are not modified.
#
# Usage on the MPC (long-running modes detached, since SSH may drop):
#   sh mpcrate-test.sh dryrun      # app untouched, no bind mount: probe loads the plugin
#   sh mpcrate-test.sh bench       # CPU cost of the resampler on this CPU (normal priority)
#   setsid sh mpcrate-test.sh apply   </dev/null >/dev/null 2>&1 &   # plugin, gadget at 44.1k
#   setsid sh mpcrate-test.sh apply48 </dev/null >/dev/null 2>&1 &   # plugin + gadget 48k only
#   setsid sh mpcrate-test.sh stock48 </dev/null >/dev/null 2>&1 &   # same, with the STOCK app (no SampQOL)
#   sh mpcrate-test.sh status
#   setsid sh mpcrate-test.sh revert  </dev/null >/dev/null 2>&1 &   # or just reboot
#   QUALITY="5 3" ... apply48      # resampler quality capture/playback (0-10, default 5 3)
#
# Watchdog: after apply/apply48, if the app is not running for 20 s in a row within the
# first 3 minutes, everything is reverted (bind mount removed, gadget back to 44100).

set -u
SRC=/media/MPCSAMPLE/mpcrate
RUN=/run/mpcrate
CONF=/usr/share/alsa/alsa.conf
SO=libasound_module_pcm_mpcrate.so
USB16=/media/MPCSAMPLE/autorun/usb16-gadget.sh
QOLRUN=/media/MPCSAMPLE/autorun/qol-run.sh
STOCK_MD5=927db57a87d51f27f49b7777ca322144
G=/sys/kernel/config/usb_gadget/ac50
FN=$G/functions/uac2.audio
C=$G/configs/c.1
LINKS="uac2.audio ncm.network midi.midi"   # scheme order, keeps interface numbers
UDCNAME=fcc00000.usb
L=$SRC/events.log

log() { echo "$(cut -d' ' -f1 /proc/uptime) $*" >> "$L"; sync; }
app_pid() { pidof "MPC Sample"; }
mounted() { grep -q " $CONF " /proc/mounts; }
bound() { [ -n "$(cat $G/UDC 2>/dev/null)" ] && [ -e /proc/asound/UAC2Gadget ]; }

stop_app() {
    sh "$USB16" stopapp >> "$L" 2>&1
    i=0; while app_pid >/dev/null && [ $i -lt 10 ]; do sleep 1; i=$((i+1)); done
    app_pid >/dev/null && { log "app still running, abort"; exit 1; }
}

start_app() {
    # usb16-gadget.sh 'start' sees an 18-ch bound gadget and does not reload it,
    # so configfs rates set here stay in place.
    setsid sh "$QOLRUN" /media/MPCSAMPLE/autorun </dev/null >/run/qol-run.log 2>&1 &
    log "app relaunched via qol-run.sh"
}

unmount_conf() {
    while mounted; do umount "$CONF" || { log "umount failed"; break; }; done
    log "alsa.conf now md5 $(md5sum $CONF | cut -d' ' -f1)"
}

# Set gadget rates. Returns 0 ok, 1 write refused but gadget up, 2 gadget down.
# (f_uac2 refuses attribute writes while linked into the config, hence unlink/relink.)
rebind_with() {
    echo "" > $G/UDC || { log "unbind failed"; return 1; }
    sleep 1
    for f in $LINKS; do [ -L $C/$f ] && { rm $C/$f || log "unlink $f failed"; }; done
    ok=1
    err=$( { echo "$1" > $FN/c_srate; } 2>&1 ) || { ok=0; log "c_srate write error: $err"; }
    err=$( { echo "$1" > $FN/p_srate; } 2>&1 ) || { ok=0; log "p_srate write error: $err"; }
    log "rates '$1' ok=$ok -> c=$(cat $FN/c_srate) p=$(cat $FN/p_srate)"
    for f in $LINKS; do [ -L $C/$f ] || ln -s $G/functions/$f $C/$f || log "relink $f failed"; done
    echo $UDCNAME > $G/UDC || log "rebind write failed"
    i=0; while [ $i -lt 15 ]; do bound && break; sleep 1; i=$((i+1)); done
    if bound; then
        log "gadget bound, chmask=$(cat $FN/p_chmask)"
        [ $ok = 1 ] && return 0
        return 1
    fi
    log "gadget NOT bound after 15 s"
    return 2
}

restore_rates() {
    [ "$(cat $FN/c_srate)" = 44100 ] && [ "$(cat $FN/p_srate)" = 44100 ] && return 0
    rebind_with 44100
    [ $? = 2 ] && { log "gadget still down -> reboot"; sync; reboot; }
    return 0
}

copy_logs() {
    cp $RUN/mpcrate.log "$SRC/mpcrate-$(date +%H%M%S).log" 2>/dev/null
    dmesg | tail -n 60 > "$SRC/dmesg-$(date +%H%M%S).log"
    cp /tmp/mpcqol.log "$SRC/mpcqol-$(date +%H%M%S).log" 2>/dev/null
    sync
}

prepare_run() {
    [ "$(md5sum $CONF | cut -d' ' -f1)" = "$STOCK_MD5" ] || { log "alsa.conf not stock (already mounted?), abort"; exit 1; }
    [ -f "$SRC/$SO" ] || { log "missing $SRC/$SO, abort"; exit 1; }
    mkdir -p $RUN
    # copy + rename: a running process that still maps the old .so keeps its own inode
    cp "$SRC/$SO" $RUN/$SO.new && chmod 644 $RUN/$SO.new && mv -f $RUN/$SO.new $RUN/$SO
    : > $RUN/mpcrate.log
    if [ -n "${QUALITY:-}" ]; then echo "$QUALITY" > $RUN/quality; else rm -f $RUN/quality; fi
    # Copy of the stock config with ONLY pcm.hw's "type hw" changed, plus the plugin location.
    sed '/^pcm\.hw {/,/^}/ s/^\ttype hw$/\ttype mpcrate/' $CONF > $RUN/alsa.conf
    printf '\npcm_type.mpcrate {\n\tlib "%s"\n}\n' "$RUN/$SO" >> $RUN/alsa.conf
    n=$(diff $CONF $RUN/alsa.conf | grep -c '^[-+][^-+]')
    log "generated alsa.conf: $n changed lines, quality '${QUALITY:-default}'"
}

full_revert() {
    copy_logs
    stop_app
    unmount_conf
    restore_rates
    start_app
}

start_stock() {
    systemctl start ac50.service
    log "stock app started (ac50.service, no SampQOL)"
}

watchdog() {   # $1 = revert function (default full_revert)
    down=0; t=0
    while [ $t -lt 180 ]; do
        sleep 2; t=$((t+2))
        if app_pid >/dev/null; then down=0; else down=$((down+2)); fi
        if [ $down -ge 20 ]; then
            log "WATCHDOG: app not running for 20 s -> revert"
            copy_logs; ${1:-full_revert}; exit 1
        fi
    done
    log "watchdog done, app pid $(app_pid)"
    copy_logs
}

case "${1:-}" in
dryrun)
    # No bind mount, app untouched: only a separate probe process uses the new config.
    log "=== dryrun"
    prepare_run
    for d in "hw:UAC2Gadget c" "hw:UAC2Gadget p" "hw:I2S c" "hw:I2S p" "hw:3,0 c"; do
        ALSA_CONFIG_PATH=$RUN/alsa.conf "$SRC/mpcrate-probe" $d 2>&1 | head -n 40
    done
    echo "--- plugin log"; cat $RUN/mpcrate.log
    ;;
bench)
    # lowest priority (BusyBox has no nice): renice this shell, then exec the benchmark
    sh -c 'renice -n 19 -p $$ >/dev/null || exit 1
           echo "benchmark running at nice $(cut -d")" -f2 /proc/$$/stat | awk "{print \$17}")"
           exec "$0" benchonly' "$SRC/test_engine"
    ;;
apply|apply48)
    log "=== $1"
    stop_app
    unmount_conf                 # in case an earlier test is still mounted
    prepare_run
    if [ "$1" = apply48 ]; then
        # First let SampQOL's own script bring the gadget in line with mpcqol.conf
        # (18 outs on or off), exactly as qol-run.sh does at launch. Otherwise, if the
        # setting was just changed, the relaunch would rebuild the gadget at 44.1 kHz.
        sh "$USB16" start /media/MPCSAMPLE/mpcqol.conf >> "$L" 2>&1
        log "gadget per mpcqol.conf ($(grep '^usb16outs=' /media/MPCSAMPLE/mpcqol.conf)): chmask=$(cat $FN/p_chmask)"
        rebind_with 48000
        rc=$?
        if [ $rc != 0 ]; then
            log "rate change failed (rc=$rc): restoring"
            restore_rates; start_app; exit 1
        fi
    fi
    mount --bind $RUN/alsa.conf $CONF || { log "bind mount failed"; restore_rates; start_app; exit 1; }
    log "bind-mounted; starting app"
    start_app
    sleep 10
    log "after launch: rates c=$(cat $FN/c_srate) p=$(cat $FN/p_srate), chmask=$(cat $FN/p_chmask)"
    watchdog
    ;;
stock48)
    # The STOCK app (no SampQOL) with the gadget at 48 kHz and the plugin.
    # Undo: reboot (the boot wrapper or SampQOL take over again as usual).
    log "=== stock48"
    stop_app                     # stops SampQOL's qol-run and the app
    unmount_conf
    prepare_run
    sh "$USB16" off >> "$L" 2>&1 # SampQOL's own script: back to the stock gadget (2 outputs)
    log "stock gadget: chmask=$(cat $FN/p_chmask)"
    rebind_with 48000
    rc=$?
    if [ $rc != 0 ]; then
        log "rate change failed (rc=$rc): restoring"
        restore_rates; start_stock; exit 1
    fi
    mount --bind $RUN/alsa.conf $CONF || { log "bind mount failed"; restore_rates; start_stock; exit 1; }
    start_stock
    sleep 10
    p=$(app_pid)
    log "after launch: rates c=$(cat $FN/c_srate) p=$(cat $FN/p_srate), chmask=$(cat $FN/p_chmask), app $p, preload: $(tr '\0' '\n' < /proc/$p/environ 2>/dev/null | grep -c LD_PRELOAD)"
    stock_revert() { unmount_conf; restore_rates; start_stock; }
    watchdog stock_revert
    ;;
status)
    mounted && echo "bind mount: ACTIVE" || echo "bind mount: none (stock)"
    echo "gadget rates: c=$(cat $FN/c_srate) p=$(cat $FN/p_srate)"
    echo "app pid: $(app_pid)"
    p=$(app_pid); [ -n "$p" ] && grep -c mpcrate /proc/$p/maps | sed 's/^/plugin mappings in app: /'
    [ -n "$p" ] && top -b -n 1 | grep -E "MPC Sample|CPU:" | head -n 3
    echo "--- $RUN/mpcrate.log"; tail -n 30 $RUN/mpcrate.log 2>/dev/null
    for s in pcm0c pcm0p; do echo "--- $s"; grep -E "^(rate|period_size|buffer_size|state|hw_ptr|avail|delay)" /proc/asound/card3/$s/sub0/hw_params /proc/asound/card3/$s/sub0/status 2>/dev/null; done
    ;;
revert)
    log "=== revert"
    full_revert
    ;;
*) sed -n '2,25p' "$0"; exit 1 ;;
esac
