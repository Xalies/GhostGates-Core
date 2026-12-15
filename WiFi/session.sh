#!/system/bin/sh
# Temporary UI extension. Nothing is written to DJI partitions or startup files.
cd /data/local/tmp/goggles-wifi || exit 1
umask 077
D=$PWD
idle() { head -n 3 /proc/display/plane | grep -q 'actually disabled'; }
ours() { [ -n "$1" ] && grep -q "$D/wifi-row.so" /proc/"$1"/maps 2>/dev/null; }
ui() { runcon u:r:init:s0 /system/bin/setprop "ctl.$1" dji_glasses; }
case "$1" in
  stop) touch stop; exit ;;
  run) ;;
  *) exit 1 ;;
esac
[ "$(getprop ro.product.device)" = e3t_zv902 ] && [ "$(getprop ro.build.version.incremental)" = 38460 ] || exit 2
[ "$(getprop init.svc.dji_glasses)" = running ] && [ "$(getprop init.svc.dji_arhome)" = running ] || exit 3
idle && ! pidof ghostgates g3display wifi-panel >/dev/null || exit 4
P=$(pidof dji_glasses)
[ -n "$P" ] && [ -r /proc/"$P"/environ ] && ! ours "$P" || exit 5
# Carry through DJI's own session environment in memory only, as the AR launcher does.
STOCK=$(tr '\0' '\n' < /proc/"$P"/environ | grep -v '^LD_PRELOAD=')
[ -n "$STOCK" ] || exit 6
rm -f events stop
mkfifo -m 600 events || exit 7
./wifi-panel listen </dev/null >panel.log 2>&1 &
panel=$!
stopping=0
restore() {
    result=$?
    trap - EXIT TERM INT HUP
    if [ "$result" -ne 0 ]; then echo "Menu session stopped at step $result"; fi
    if kill -0 "$panel" 2>/dev/null; then kill "$panel"; fi
    wait "$panel" 2>/dev/null
    if [ -f paused ]; then
        runcon u:r:init:s0 /system/bin/setprop ctl.start dji_arhome
        rm -f paused
    fi
    for p in $(pidof dji_glasses); do
        if ours "$p"; then
            kill "$p"
            # On the goggles the UI can still be exiting a second after SIGTERM.
            # Wait for our process to go away before deciding whether init is needed.
            i=0
            while kill -0 "$p" 2>/dev/null && [ "$i" -lt 80 ]; do
                busybox usleep 100000
                i=$((i+1))
            done
        fi
    done
    # ctl.stop is asynchronous. The outgoing process may still exist when
    # startup fails. Let init queue a stock restart even in that case.
    if [ "$stopping" -eq 1 ] && ! pidof ghostgates >/dev/null; then
        ui start
        i=0
        while [ "$i" -lt 8 ]; do
            if [ "$(getprop init.svc.dji_glasses)" = running ] && pidof dji_glasses >/dev/null; then break; fi
            sleep 1
            i=$((i+1))
            if [ "$i" -eq 4 ]; then ui start; fi
        done
    fi
    rm -f events stop
}
trap restore EXIT
trap 'exit 0' TERM INT HUP
sleep 1
kill -0 "$panel" && idle || exit 8
stopping=1
ui stop || exit 9
i=0
while pidof dji_glasses >/dev/null || [ "$(getprop init.svc.dji_glasses)" != stopped ]; do
    [ "$i" -lt 80 ] || exit 10
    busybox usleep 100000
    i=$((i+1))
done
(cd / && set -f && exec env -i $STOCK LD_PRELOAD="$D/wifi-row.so" runcon u:r:dji_services:s0 setsid /system/bin/dji_glasses -g -f </dev/null >/dev/null 2>&1) &
i=0
while :; do
    U=$(pidof dji_glasses)
    if ours "$U"; then break; fi
    [ "$i" -lt 40 ] || exit 11
    busybox usleep 100000
    i=$((i+1))
done
sleep 2
ours "$U" || exit 12
echo "Wi-Fi menu running"
while [ ! -f stop ] && kill -0 "$U" 2>/dev/null && kill -0 "$panel" 2>/dev/null; do sleep 1; done
