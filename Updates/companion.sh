#!/system/bin/sh
# Shared by the signed Core companions. Update tools have a separate lifetime
# from the seven AR files and never replace the user's saved Wi-Fi settings.
umask 077
D=/data/local/tmp/goggles-wifi
AR=/data/local/tmp/ghostgates
fail() { echo "$1"; exit 1; }
cd "$D" && chmod 700 . || fail "Cannot open the Wi-Fi folder."
[ "$(getprop ro.product.device)" = e3t_zv902 ] && [ "$(getprop ro.build.version.incremental)" = 38460 ] ||
    fail "Software Updates requires the tested Goggles 3 firmware."
idle() {
    head -n 3 /proc/display/plane | grep -q 'actually disabled' &&
        ! pidof ghostgates g3display core-updater >/dev/null
}
stock() {
    ! pidof wifi-panel >/dev/null &&
        [ "$(getprop init.svc.dji_glasses)" = running ] &&
        [ "$(getprop init.svc.dji_arhome)" = running ]
}
valid() {
    [ "$1" != 0.0.0 ] && echo "$1" | grep -Eq '^(0|[1-9][0-9]{0,8})(\.(0|[1-9][0-9]?)){2}$'
}
newer() {
    # Numeric rather than lexical, e.g. 0.3.10 > 0.3.9.
    saved=$1
    incoming=$2
    IFS=. read -r a b c <<EOF
$saved
EOF
    IFS=. read -r x y z <<EOF
$incoming
EOF
    [ "$a" -gt "$x" ] || { [ "$a" -eq "$x" ] && {
        [ "$b" -gt "$y" ] || { [ "$b" -eq "$y" ] && [ "$c" -gt "$z" ]; }
    }; }
}
idle || fail "Stop AR and disconnect the aircraft first."
if [ -s "$AR/phase" ]; then
    phase=$(cat "$AR/phase")
    owner=$(echo "$phase" | busybox awk '{print $NF}')
    case "$owner" in
      ''|*[!0-9]*) fail "Cannot verify AR is idle." ;;
      *) if kill -0 "$owner" 2>/dev/null; then fail "Wait for AR to stop."; fi ;;
    esac
fi
case "$1" in
  prepare)
    if pidof wifi-panel >/dev/null; then
        [ ! -e paused ] || fail "Close Wi-Fi or Software Updates first."
        sh session.sh stop || fail "Cannot stop the previous Wi-Fi session."
        i=0
        while ! stock && [ "$i" -lt 16 ]; do sleep 1; i=$((i+1)); done
    fi
    stock && idle || fail "Wait for the goggles menu to return."
    tools='wifi-panel wifi-row.so session.sh core-updater companion.sh core.version'
    for file in $tools; do
        [ -s "incoming/$file" ] && [ ! -L "incoming/$file" ] || fail "Incomplete Core companion."
    done
    v=$(cat incoming/core.version)
    valid "$v" || fail "Invalid companion version."
    old=$(cat core.version 2>/dev/null)
    if valid "$old" && newer "$old" "$v"; then
        for file in $tools; do
            [ -s "$file" ] || fail "Open a newer Core companion to repair Software Updates."
            rm -f "incoming/$file"
        done
    else
        for file in $tools; do
            chmod 700 "incoming/$file" && mv -f "incoming/$file" "$file" ||
                fail "Could not prepare the update tools."
        done
    fi
    # A previous power loss can leave a stale panel marker. Both stock
    # services are running and the panel is gone at this point.
    rm -f paused events
    if [ -e "$AR/core.installing" ]; then echo RECOVER; else echo READY; fi
    ;;
  start)
    stock && idle || fail "The goggles display is busy."
    nohup sh session.sh run </dev/null >session.log 2>&1 &
    pid=$!
    i=0
    while [ "$i" -lt 15 ] && kill -0 "$pid" 2>/dev/null; do
        if [ -S requests.sock ] && pidof wifi-panel >/dev/null && grep -q 'Wi-Fi menu running' session.log; then
            echo OK
            exit 0
        fi
        sleep 1
        i=$((i+1))
    done
    sh session.sh stop
    fail "Could not open Software Updates."
    ;;
  *) fail "Unknown companion command." ;;
esac
