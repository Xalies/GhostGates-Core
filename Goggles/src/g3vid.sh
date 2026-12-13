#!/system/bin/sh
# g3vid.sh on|off|status: dji_media_server with g3vidhook.so (the drone's live video on 127.0.0.1:43211).
# The hooked copy is started the way ghostgates.sh starts dji_glasses (init's service has no setenv): init's
# environment copied from the running stock copy, DJI's SELinux domain, its own session, oom -1000.
# Restarting the media server blanks the goggles' video for ~2 s, so it is done once, on the ground: ghostgates.sh
# runs "on" at AR start and nothing turns it off again (never mid-flight). "off" puts init's stock copy back,
# for use by hand on the bench; a goggles restart does the same.
D=/data/local/tmp/ghostgates
LOG=$D/g3vid.log
svc() { runcon u:r:init:s0 /system/bin/setprop ctl.$1 dji_media_server; }
hooked() { for p in $(pidof dji_media_server); do grep -q g3vidhook /proc/$p/maps 2>/dev/null && echo $p; done; }
main() {
echo "=== $(date +%T) g3vid.sh $* (selinux $(getenforce))"
case "$1" in
on)
  if [ -n "$(hooked)" ]; then echo "already hooked: pid $(hooked)"; return 0; fi
  # the hooked copy loads from /data/local/tmp: under enforcing SELinux it could fail and leave no video
  if [ "$(getenforce)" != Permissive ]; then echo "SELinux is enforcing: not touching the media server (start AR first)"; return 1; fi
  P=$(pidof dji_media_server)
  if [ -n "$P" ]; then tr '\0' '\n' < /proc/$P/environ | grep -v '^LD_PRELOAD=' > $D/media.env; fi
  if [ ! -s $D/media.env ]; then echo "no environment to copy (media server not running?)"; return 1; fi
  echo "stock pid $P, env $(wc -l < $D/media.env) lines"
  svc stop; sleep 1
  kill $(pidof dji_media_server) 2>/dev/null; sleep 1
  (cd / && exec env -i $(cat $D/media.env) LD_PRELOAD=$D/g3vidhook.so G3VID_DIR=$D \
    runcon u:r:dji_services:s0 setsid /system/bin/dji_media_server </dev/null >/dev/null 2>&1) &
  sleep 2
  for p in $(pidof dji_media_server); do echo -1000 > /proc/$p/oom_score_adj; done
  if [ -z "$(hooked)" ]; then echo "hooked copy did not start: restoring stock"; kill $(pidof dji_media_server) 2>/dev/null; svc start; sleep 2; fi
  # a bad pipeline in $D/pipe can crash it a moment after start (2026-12-12): make sure it is still there
  sleep 3
  if [ -z "$(hooked)" ] && [ -z "$(pidof dji_media_server)" ]; then
    echo "hooked copy died after start: restoring stock (check $D/pipe and hook.log)"; svc start; sleep 2
  fi
  P=$(pidof dji_media_server)
  echo "now pid $P, hooked $(hooked), domain $(cat /proc/$P/attr/current 2>/dev/null), oom $(cat /proc/$P/oom_score_adj 2>/dev/null)"
  # init does not look after our copy (its service is stopped), so if it ever dies, e.g. a DJI pipeline node
  # aborting (2026-12-12), the goggles would have no video until restarted. Watch it for as long as it runs
  # and start the stock service the moment no media server is left.
  if [ -n "$(hooked)" ]; then
    pkill -f "g3vid.sh watch" 2>/dev/null
    (setsid sh $D/g3vid.sh watch </dev/null >/dev/null 2>&1 &)
  fi
  ;;
watch)
  echo "watchdog started (pid $$)"
  while [ -n "$(hooked)" ]; do sleep 1; done
  sleep 1
  if [ -z "$(pidof dji_media_server)" ]; then
    echo "watchdog: the hooked media server died and none is running: starting stock"; svc start; sleep 2
    echo "watchdog: now pid $(pidof dji_media_server), svc $(getprop init.svc.dji_media_server)"
  else
    echo "watchdog: hooked copy gone, media server pid $(pidof dji_media_server) running: done"
  fi
  ;;
off)
  H=$(hooked)
  if [ -z "$H" ]; then
    if [ -z "$(pidof dji_media_server)" ]; then echo "not hooked, and no media server running: starting stock"; svc start; sleep 2; fi
    echo "not hooked: pid $(pidof dji_media_server), svc $(getprop init.svc.dji_media_server)"; return 0
  fi
  for p in $H; do echo "killing hooked $p"; kill $p; done
  sleep 1
  svc start; sleep 2
  echo "now pid $(pidof dji_media_server), hooked '$(hooked)', svc $(getprop init.svc.dji_media_server)"
  ;;
*)
  echo "pid $(pidof dji_media_server), hooked '$(hooked)', svc $(getprop init.svc.dji_media_server)"
  ;;
esac
}
main "$@" >> $LOG 2>&1
R=$?
tail -n 4 $LOG
exit $R
