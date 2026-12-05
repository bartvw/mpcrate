#!/bin/sh
# Offline test of device/boot.sh, autorun-wrapper.sh and install-boot.sh with mocks.
# Runs in BusyBox sh (like the MPC), e.g.:
#   docker run --rm --network none -v "$PWD":/src -v <refs>:/refs:ro alpine:3.16.3 \
#       sh /src/tests/boot_test.sh /refs/alsa.conf /refs/sampqol-autorun.sh
# Needs two reference files from a firmware 1.4.0.8 + SampQOL unit, which are not in the repo:
#   $1  the stock /usr/share/alsa/alsa.conf (md5 927db57a...)
#   $2  SampQOL's card-root autorun.sh      (sha256 0220e406...)
set -u
SRC=$(cd "$(dirname "$0")/.." && pwd)
REF_CONF="$1"; REF_ROOT="$2"
T=/tmp/bt; FAILS=0

check() { if eval "$2"; then echo "  ok   $1"; else echo "  FAIL $1"; FAILS=$((FAILS+1)); fi; }

setup() {   # $1 = scenario name; env SAMPQOL_OK=1|0
    rm -rf $T; mkdir -p $T/bin $T/card/autorun $T/card/mpcrate $T/run $T/alsa
    cp "$REF_CONF" $T/alsa/alsa.conf
    : > $T/mounts; : > $T/calls
    echo running > $T/app            # stock app runs when autorun starts
    # fake gadget
    G=$T/gadget; mkdir -p $G/functions/uac2.audio $G/functions/ncm.network $G/functions/midi.midi $G/configs/c.1
    echo 44100 > $G/functions/uac2.audio/c_srate; echo 44100 > $G/functions/uac2.audio/p_srate
    echo 262143 > $G/functions/uac2.audio/p_chmask; echo fcc00000.usb > $G/UDC
    for f in uac2.audio ncm.network midi.midi; do ln -s $G/functions/$f $G/configs/c.1/$f; done
    # mocks
    cat > $T/bin/systemctl <<'EOF'
#!/bin/sh
echo "systemctl $*" >> /tmp/bt/calls
case "$1 $2" in
"stop ac50.service") echo stopped > /tmp/bt/app ;;
"start ac50.service") echo running > /tmp/bt/app ;;
"is-active --quiet") [ -f /tmp/bt/qolrun ] ;;
esac
EOF
    cat > $T/bin/pidof <<'EOF'
#!/bin/sh
[ "$(cat /tmp/bt/app)" = running ] && echo 123
EOF
    cat > $T/bin/mount <<'EOF'
#!/bin/sh
echo "mount $*" >> /tmp/bt/calls
[ "$1" = --bind ] && echo "x $3 x bind" >> /tmp/bt/mounts
EOF
    cat > $T/bin/umount <<'EOF'
#!/bin/sh
echo "umount $*" >> /tmp/bt/calls
grep -v " $1 " /tmp/bt/mounts > /tmp/bt/m2; mv /tmp/bt/m2 /tmp/bt/mounts
EOF
    printf '#!/bin/sh\nexit 0\n' > $T/bin/sleep
    printf '#!/bin/sh\necho "sync" >> /tmp/bt/calls\n' > $T/bin/sync
    chmod +x $T/bin/*
    # SampQOL stand-ins
    printf '#!/bin/sh\necho "usb16 $*" >> /tmp/bt/calls\n' > $T/card/autorun/usb16-gadget.sh
    if [ "${SAMPQOL_OK:-1}" = 1 ]; then
        printf '#!/bin/sh\necho sampqol >> /tmp/bt/calls\ntouch /tmp/bt/qolrun\nexit 0\n' > $T/card/autorun-sampqol.sh
    else
        printf '#!/bin/sh\necho sampqol-pinfail >> /tmp/bt/calls\nexit 1\n' > $T/card/autorun-sampqol.sh
    fi
    cp "$SRC/device/boot.sh" "$SRC/device/autorun-wrapper.sh" $T/card/mpcrate/
    echo fake-so > $T/card/mpcrate/libasound_module_pcm_mpcrate.so
    cp "$SRC/device/autorun-wrapper.sh" $T/card/autorun.sh
    echo "== $1"
}

boot() {
    PATH=$T/bin:$PATH MPCRATE_RUN=$T/run MPCRATE_CONF=$T/alsa/alsa.conf \
    MPCRATE_GADGET=$T/gadget MPCRATE_MOUNTS=$T/mounts sh $T/card/autorun.sh
}
rate() { cat $T/gadget/functions/uac2.audio/c_srate; }
links() { ls $T/gadget/configs/c.1 | tr '\n' ' '; }

setup "enabled, SampQOL starts"
touch $T/card/mpcrate/enabled; boot; RC=$?
check "exit code 0" "[ $RC = 0 ]"
check "gadget at 48000" "[ \$(rate) = 48000 ]"
check "functions relinked in order" "[ \"\$(links)\" = 'midi.midi ncm.network uac2.audio ' ]"
check "gadget rebound" "[ \$(cat $T/gadget/UDC) = fcc00000.usb ]"
check "alsa.conf bind-mounted" "grep -q alsa.conf $T/mounts"
check "generated conf has exactly one change" "[ \$(diff $T/alsa/alsa.conf $T/run/alsa.conf | grep -c '^[-+][^-+]') = 5 ]"
check "plugin copied to run dir" "[ -f $T/run/libasound_module_pcm_mpcrate.so ]"
check "usb16 start called with mpcqol.conf" "grep -q 'usb16 start $T/card/mpcqol.conf' $T/calls"
check "stock app not restarted" "! grep -q 'start ac50' $T/calls"
check "SampQOL started after setup" "[ \$(grep -n sampqol $T/calls | cut -d: -f1) -gt \$(grep -n 'mount --bind' $T/calls | cut -d: -f1) ]"

SAMPQOL_OK=0 setup "enabled, SampQOL fails (pin check)"
touch $T/card/mpcrate/enabled; boot; RC=$?
check "exit code passed through (1)" "[ $RC = 1 ]"
check "gadget back at 44100" "[ \$(rate) = 44100 ]"
check "alsa.conf unmounted" "! grep -q alsa.conf $T/mounts"
check "stock app started again" "grep -q 'start ac50' $T/calls && [ \$(cat $T/app) = running ]"

setup "not enabled"
boot; RC=$?
check "exit code 0" "[ $RC = 0 ]"
check "gadget untouched" "[ \$(rate) = 44100 ]"
check "no mount, no app stop" "! grep -qE 'mount|stop ac50' $T/calls"
check "SampQOL started" "grep -q sampqol $T/calls"

setup "enabled, alsa.conf not stock (firmware changed)"
touch $T/card/mpcrate/enabled; echo "# changed" >> $T/alsa/alsa.conf; boot
check "skipped: gadget untouched" "[ \$(rate) = 44100 ]"
check "skipped: app not stopped" "! grep -q 'stop ac50' $T/calls"
check "SampQOL started" "grep -q sampqol $T/calls"

setup "enabled, rate write refused"
touch $T/card/mpcrate/enabled
rm $T/gadget/functions/uac2.audio/c_srate; mkdir $T/gadget/functions/uac2.audio/c_srate   # write fails
boot
check "no bind mount" "! grep -q alsa.conf $T/mounts"
check "gadget rebound" "[ \$(cat $T/gadget/UDC) = fcc00000.usb ]"
check "SampQOL started" "grep -q sampqol $T/calls"

setup "enabled, stock app won't stop"
touch $T/card/mpcrate/enabled
printf '#!/bin/sh\necho "systemctl $*" >> /tmp/bt/calls\n[ "$1 $2" = "is-active --quiet" ] && [ -f /tmp/bt/qolrun ]\n' > $T/bin/systemctl
boot
check "skipped: gadget untouched" "[ \$(rate) = 44100 ]"
check "SampQOL started" "grep -q sampqol $T/calls"

echo "== install-boot.sh"
rm -rf $T; mkdir -p $T/card/mpcrate
cp "$REF_ROOT" $T/card/autorun.sh
cp "$SRC/device/boot.sh" "$SRC/device/autorun-wrapper.sh" $T/card/mpcrate/
echo fake-so > $T/card/mpcrate/libasound_module_pcm_mpcrate.so
I="env MPCRATE_CARD=$T/card sh $SRC/device/install-boot.sh"
ORIG=$(sha256sum $T/card/autorun.sh | cut -d' ' -f1)
$I install >/dev/null; RC=$?
check "install ok" "[ $RC = 0 ]"
check "original kept unchanged as autorun-sampqol.sh" "[ \$(sha256sum $T/card/autorun-sampqol.sh | cut -d' ' -f1) = $ORIG ]"
check "wrapper is autorun.sh" "grep -q mpcrate-wrapper $T/card/autorun.sh"
check "enabled" "[ -f $T/card/mpcrate/enabled ]"
$I install >/dev/null 2>&1; RC=$?
check "second install refused" "[ $RC = 1 ]"
$I uninstall >/dev/null; RC=$?
check "uninstall ok" "[ $RC = 0 ]"
check "original restored as autorun.sh" "[ \$(sha256sum $T/card/autorun.sh | cut -d' ' -f1) = $ORIG ]"
check "no leftovers" "[ ! -e $T/card/autorun-sampqol.sh ] && [ ! -e $T/card/mpcrate/enabled ]"
echo "# not sampqol" >> $T/card/autorun.sh
$I install >/dev/null 2>&1; RC=$?
check "refuses an unknown autorun.sh" "[ $RC = 1 ] && [ ! -e $T/card/autorun-sampqol.sh ]"

echo
[ $FAILS = 0 ] && echo "ALL PASS" || echo "$FAILS FAILED"
exit $FAILS
