#!/bin/sh
# mpcrate-wrapper: installed as the SD card's root autorun.sh (firmware 1.4, Developer Mode).
# SampQOL's own root script is kept, unchanged, as autorun-sampqol.sh next to this file.
#
# With mpcrate/enabled present: set up 48 kHz USB audio first, then start SampQOL.
# Without it: start SampQOL exactly as before.
# Undo: delete mpcrate/enabled, or run `sh mpcrate/install-boot.sh uninstall`.
D="$(cd "$(dirname "$0")" && pwd)"
B="$D/mpcrate/boot.sh"

ON=0
[ -f "$D/mpcrate/enabled" ] && [ -f "$B" ] && ON=1
[ $ON = 1 ] && /bin/sh "$B" pre "$D"

/bin/sh "$D/autorun-sampqol.sh"
RC=$?

[ $ON = 1 ] && /bin/sh "$B" post "$D" "$RC"
exit $RC
