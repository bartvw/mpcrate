#!/bin/sh
# mpcrate boot steps, called by the card-root autorun.sh wrapper (see autorun-wrapper.sh).
#
#   boot.sh pre  <card dir>        before SampQOL: stop stock app, gadget -> 48 kHz, plugin
#   boot.sh post <card dir> <rc>   after SampQOL's script: if SampQOL did not come up,
#                                  undo everything and start the stock app
#
# Rules: never reboot, never touch SampQOL's files, everything it changes is in RAM
# (configfs, /run, a bind mount). Any failure -> leave the MPC as SampQOL/stock expect it.
# Paths can be overridden by environment variables (used by the offline tests).

set -u
D="${2:-/media/MPCSAMPLE}"
M="$D/mpcrate"
RUN="${MPCRATE_RUN:-/run/mpcrate}"
CONF="${MPCRATE_CONF:-/usr/share/alsa/alsa.conf}"
G="${MPCRATE_GADGET:-/sys/kernel/config/usb_gadget/ac50}"
FN=$G/functions/uac2.audio
C=$G/configs/c.1
LINKS="uac2.audio ncm.network midi.midi"   # scheme order
UDCNAME=fcc00000.usb
SO=libasound_module_pcm_mpcrate.so
STOCK_MD5=927db57a87d51f27f49b7777ca322144   # alsa.conf of firmware 1.4.0.8
L="$M/boot.log"
MARK="$RUN/boot-active"

log() {
    echo "$(date '+%F %T') $*" >> "$L"
    tail -n 300 "$L" > "$L.tmp" 2>/dev/null && mv -f "$L.tmp" "$L"
} 2>/dev/null

app_running() { pidof "MPC Sample" >/dev/null 2>&1; }
mounted() { grep -q " $CONF " "${MPCRATE_MOUNTS:-/proc/mounts}" 2>/dev/null; }
bound() { [ -n "$(cat $G/UDC 2>/dev/null)" ]; }

# 0 = rates set and gadget up, 1 = refused but gadget up, 2 = gadget down
set_rates() {
    echo "" > $G/UDC || { log "unbind failed"; return 1; }
    sleep 1
    for f in $LINKS; do [ -L $C/$f ] && { rm $C/$f || log "unlink $f failed"; }; done
    ok=1
    { echo "$1" > $FN/c_srate; } 2>/dev/null || ok=0
    { echo "$1" > $FN/p_srate; } 2>/dev/null || ok=0
    for f in $LINKS; do [ -L $C/$f ] || ln -s $G/functions/$f $C/$f || log "relink $f failed"; done
    echo $UDCNAME > $G/UDC 2>/dev/null || log "rebind write failed"
    i=0; while [ $i -lt 15 ]; do bound && break; sleep 1; i=$((i+1)); done
    log "rates '$1' ok=$ok -> c=$(cat $FN/c_srate) p=$(cat $FN/p_srate) bound=$(bound && echo yes || echo no)"
    bound || return 2
    [ $ok = 1 ] && return 0
    return 1
}

undo() {
    while mounted; do umount "$CONF" || { log "umount failed"; break; }; done
    if [ "$(cat $FN/c_srate 2>/dev/null)" != 44100 ] || [ "$(cat $FN/p_srate 2>/dev/null)" != 44100 ]; then
        set_rates 44100
    fi
    rm -f "$MARK"
    log "undone: alsa.conf stock, rates c=$(cat $FN/c_srate) p=$(cat $FN/p_srate)"
}

pre() {
    log "=== pre"
    [ -f "$M/$SO" ] || { log "no $SO: skip"; return 0; }
    [ "$(md5sum "$CONF" | cut -d' ' -f1)" = "$STOCK_MD5" ] || { log "alsa.conf not the known stock file (firmware changed?): skip"; return 0; }
    [ -d "$FN" ] || { log "no UAC2 gadget function: skip"; return 0; }

    # Stop the stock app (SampQOL's qol-run.sh does the same a moment later).
    systemctl stop ac50.service 2>/dev/null
    i=0; while app_running && [ $i -lt 10 ]; do sleep 1; i=$((i+1)); done
    if app_running; then
        log "stock app did not stop: skip"
        systemctl start ac50.service 2>/dev/null
        return 0
    fi
    mkdir -p "$RUN"
    touch "$MARK"   # from here on, post() undoes and restarts stock if SampQOL fails

    # Gadget as SampQOL wants it (18 outs on/off), so its own check leaves it alone later.
    [ -f "$D/autorun/usb16-gadget.sh" ] && sh "$D/autorun/usb16-gadget.sh" start "$D/mpcqol.conf" >> "$L" 2>&1

    set_rates 48000
    rc=$?
    if [ $rc != 0 ]; then
        log "rate change failed (rc=$rc): undo"
        undo; touch "$MARK"   # keep the mark: post() must still restart stock if needed
        return 0
    fi

    cp "$M/$SO" "$RUN/$SO.new" && chmod 644 "$RUN/$SO.new" && mv -f "$RUN/$SO.new" "$RUN/$SO" &&
    sed '/^pcm\.hw {/,/^}/ s/^\ttype hw$/\ttype mpcrate/' "$CONF" > "$RUN/alsa.conf" &&
    printf '\npcm_type.mpcrate {\n\tlib "%s"\n}\n' "$RUN/$SO" >> "$RUN/alsa.conf" &&
    [ "$(grep -c 'type mpcrate' "$RUN/alsa.conf")" = 1 ] &&
    mount --bind "$RUN/alsa.conf" "$CONF" || {
        log "plugin setup failed: undo"
        undo; touch "$MARK"
        return 0
    }
    [ -f "$RUN/quality" ] || { [ -f "$M/quality" ] && cp "$M/quality" "$RUN/quality"; }
    log "48 kHz ready: gadget c=$(cat $FN/c_srate) p=$(cat $FN/p_srate) chmask=$(cat $FN/p_chmask), plugin mounted"
}

post() {
    rc="${3:-0}"
    [ -f "$MARK" ] || return 0
    # SampQOL starts qol-run.sh as a transient unit (--no-block). Give it time to appear.
    i=0
    while [ $i -lt 20 ]; do
        systemctl is-active --quiet qol-run 2>/dev/null && { log "post: SampQOL running (script rc=$rc)"; return 0; }
        app_running && { log "post: an app is running (script rc=$rc)"; return 0; }
        sleep 1; i=$((i+1))
    done
    log "post: SampQOL did not start (script rc=$rc): undo, start stock app"
    undo
    systemctl start ac50.service 2>/dev/null
}

case "${1:-}" in
pre) pre ;;
post) post "$@" ;;
*) echo "usage: boot.sh pre|post <card dir> [rc]"; exit 1 ;;
esac
exit 0
