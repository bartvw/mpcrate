#!/bin/sh
# Install / remove the mpcrate boot wrapper on the SD card (firmware 1.4, Developer Mode).
#
#   sh install-boot.sh install     SampQOL's autorun.sh -> autorun-sampqol.sh (unchanged),
#                                  wrapper -> autorun.sh, 48 kHz enabled
#   sh install-boot.sh disable     keep the wrapper, boot without 48 kHz (deletes mpcrate/enabled)
#   sh install-boot.sh enable      48 kHz at the next boot again
#   sh install-boot.sh uninstall   restore SampQOL's original autorun.sh (hash-checked)
#   sh install-boot.sh status
#
# Nothing here takes effect until the next boot. Files live in <card>/mpcrate/.
set -u
D="${MPCRATE_CARD:-/media/MPCSAMPLE}"
M="$D/mpcrate"
# SHA-256 of SampQOL's card-root autorun.sh, as pinned in its own autorun/autorun.sh
SAMPQOL_ROOT=0220e40609017e26cfb5c87767624def7349002f0796c446f7798a0d6324c285
MARKER="mpcrate-wrapper"

sha() { sha256sum "$1" 2>/dev/null | cut -d' ' -f1; }
is_wrapper() { grep -q "$MARKER" "$D/autorun.sh" 2>/dev/null; }
fail() { echo "ERROR: $*"; exit 1; }

case "${1:-}" in
install)
    is_wrapper && fail "wrapper already installed"
    [ -f "$D/autorun.sh" ] || fail "no autorun.sh on the card"
    [ "$(sha "$D/autorun.sh")" = "$SAMPQOL_ROOT" ] ||
        fail "autorun.sh is not the SampQOL version this was made for (hash differs): not touching it"
    [ -e "$D/autorun-sampqol.sh" ] && fail "autorun-sampqol.sh already exists"
    for f in autorun-wrapper.sh boot.sh libasound_module_pcm_mpcrate.so; do
        [ -f "$M/$f" ] || fail "missing $M/$f"
    done
    sh -n "$M/autorun-wrapper.sh" && sh -n "$M/boot.sh" || fail "script syntax check failed"
    mv "$D/autorun.sh" "$D/autorun-sampqol.sh" || fail "rename failed"
    [ "$(sha "$D/autorun-sampqol.sh")" = "$SAMPQOL_ROOT" ] || fail "renamed file hash changed?!"
    cp "$M/autorun-wrapper.sh" "$D/autorun.sh.new" && mv "$D/autorun.sh.new" "$D/autorun.sh" || {
        mv "$D/autorun-sampqol.sh" "$D/autorun.sh"; fail "copying the wrapper failed: original restored"; }
    touch "$M/enabled"
    sync
    echo "installed: 48 kHz USB audio from the next boot (answer Yes to the autorun prompt as usual)"
    ;;
uninstall)
    is_wrapper || fail "wrapper not installed (autorun.sh is not the wrapper)"
    [ "$(sha "$D/autorun-sampqol.sh")" = "$SAMPQOL_ROOT" ] ||
        fail "autorun-sampqol.sh missing or changed: restore SampQOL's autorun.sh by hand"
    mv "$D/autorun-sampqol.sh" "$D/autorun.sh" || fail "restore failed"
    rm -f "$M/enabled"
    sync
    echo "uninstalled: SampQOL's original autorun.sh is back ($(sha "$D/autorun.sh" | cut -c1-12)...)"
    ;;
enable)  touch "$M/enabled" && sync && echo "48 kHz enabled from the next boot" ;;
disable) rm -f "$M/enabled" && sync && echo "48 kHz disabled from the next boot (SampQOL starts as usual)" ;;
status)
    if is_wrapper; then echo "wrapper: installed"; else echo "wrapper: not installed"; fi
    echo "autorun.sh:         $(sha "$D/autorun.sh" | cut -c1-16)..."
    echo "autorun-sampqol.sh: $(sha "$D/autorun-sampqol.sh" | cut -c1-16)...  (SampQOL: ${SAMPQOL_ROOT%${SAMPQOL_ROOT#????????????????}}...)"
    [ -f "$M/enabled" ] && echo "48 kHz: enabled" || echo "48 kHz: disabled"
    echo "--- boot.log"; tail -n 12 "$M/boot.log" 2>/dev/null
    ;;
*) sed -n '2,12p' "$0"; exit 1 ;;
esac
