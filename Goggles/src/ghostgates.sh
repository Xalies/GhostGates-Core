#!/system/bin/sh
# Run ghostgates over the live feed, then ALWAYS put DJI's services back as they were.
#   ghostgates.sh [seconds] [f_px_per_rad] [delay_ms]    seconds: 0 = no limit, until QUIT AR in the goggles menu
# 1. dji_glasses is restarted by hand with ghostgateshook.so (telemetry tap); the UI blinks once.
# 2. dji_arhome is stopped so plane 6 is free (the live video and DJI's UI keep running).
# 3. dji_media_server is restarted with g3vidhook.so (the drone's live video for the phone app, see g3vid.sh),
#    unless it already runs; the goggles' video blanks for ~2 s. It is left running afterwards: putting the
#    stock copy back would blank the video again, maybe in flight. A goggles restart returns it to stock.
#    GHOSTGATES_NOVIDEO=1 leaves the media server alone.
# 4. ghostgates draws until QUIT AR (or the time is up, or it is killed), then stock dji_glasses and dji_arhome
#    are restarted.
# Flown since 2026-12-04 (high, slow, line of sight). If ghostgates dies, the pilot keeps DJI's normal view.
#   GHOSTGATES_NOHOOK=1 ghostgates.sh ...  leave dji_glasses alone (no telemetry; with GHOSTGATES_TEST=1 for a test card)
#   ghostgates.sh drop [metres_ahead] | clear | place <file> | refresh | race   (talk to a running ghostgates)
#   ghostgates.sh mode <name> [laps, or a choice from the mode's list] | start | abort | resetbest
#   ghostgates.sh cmd <anything>   (any other command, as it is)
D=/data/local/tmp/ghostgates
LOG=$D/ghostgates.log
case "$1" in drop|clear|place|refresh|race|mode|start|abort|resetbest) exec $D/ghostgates cmd "$@" ;; cmd) shift; exec $D/ghostgates cmd "$@" ;; esac
SECS=${1:-120}
# The goggles' buzzer, as DJI's set_buzzer.sh drives it: test_buzzer -c 2500 30 <ms>.
# (event0 is only gpio_keys on the Goggles 3, so test_beeper.sh's sendevent does nothing.)
# How far this script is, for the phone app's Start AR button: "<phase> <pid>" in $D/phase. ghostgates itself only runs
# in "draw", ~25 s in. Gone (or its pid dead, after a kill or a goggles restart): no script running.
phase() { echo "$1 $$" > $D/phase.new; mv $D/phase.new $D/phase; } # in one go: a reader never finds it empty
beep() { test_buzzer -c 2500 30 $1 >/dev/null 2>&1; }
# The telemetry hook needs dji_glasses restarted with LD_PRELOAD. Init can't do that (its service has no
# setenv, and every bind mount, which could swap in a wrapper, fails with EINVAL on this kernel), so
# the hooked copy is started by hand, made to look like init's: init's own environment (copied from the
# running stock copy), DJI's SELinux domain (dji_services), stdio on /dev/null, its own session, and
# oom_score_adj -1000 so the low-memory killer leaves it alone (GHOSTGATES_HOOKMODE=old: the adb shell's way).
# OPEN: with the drone linked, a restarted dji_glasses sometimes clears DJI's HUD (plane 5 goes empty
# ~10 s in and stays empty until stock is back). Seen once in each mode on 2026-12-04 (Rob's flight;
# tools/hud_ab.sh 15:29), not in the other runs, and never without a restart. Both had dji_arhome
# stopped AFTER the restart; with it stopped first (now the default), 5 of 5 linked runs kept the HUD.
# tools/hud_check.sh measures the HUD from the PC.
initctl() { runcon u:r:init:s0 /system/bin/setprop ctl.$1 dji_glasses; }
hook_on() {
  P=$(pidof dji_glasses)
  if [ -n "$P" ] && ! grep -q ghostgateshook /proc/$P/maps 2>/dev/null; then
    tr '\0' '\n' < /proc/$P/environ | grep -v '^LD_PRELOAD=' > $D/glasses.env
  fi
  initctl stop; sleep 1
  kill $(pidof dji_glasses) 2>/dev/null; sleep 1
  if [ "$GHOSTGATES_HOOKMODE" = old ]; then
    LD_PRELOAD=$D/ghostgateshook.so setsid /system/bin/dji_glasses -g -f </dev/null >/dev/null 2>&1 &
  else
    (cd / && exec env -i $(cat $D/glasses.env) LD_PRELOAD=$D/ghostgateshook.so \
      runcon u:r:dji_services:s0 setsid /system/bin/dji_glasses -g -f </dev/null >/dev/null 2>&1) &
    sleep 1
    for p in $(pidof dji_glasses); do echo -1000 > /proc/$p/oom_score_adj; done
  fi
  sleep 2
}
hook_off() { # kill our copy (if any), then let init start stock (a no-op if init's copy still runs)
  for p in $(pidof dji_glasses); do grep -q ghostgateshook /proc/$p/maps 2>/dev/null && kill $p; done
  sleep 1
  initctl start
}
{
  echo "=== $(date +%T) ghostgates.sh $*"
  for p in g3view g3st3d g3ar ghostgates; do # g3ar: this program before 0.3.0
    if [ -n "$(pidof $p)" ]; then echo "refusing: $p is running (another display program)"; exit 1; fi
  done
  # Start AR tapped twice: a second countdown would restart the video and display again under the first one
  O=$(cat $D/phase 2>/dev/null); O=${O##* }
  if [ -n "$O" ] && [ "$O" != $$ ] && (tr '\0' ' ' < /proc/$O/cmdline) 2>/dev/null | grep -q ghostgates.sh; then
    echo "refusing: ghostgates.sh is already starting or stopping (pid $O)"; exit 1
  fi
  # Countdown for Rob: 9 short beeps, then a high long 10th; the test starts right after it.
  phase beeps
  i=1; while [ $i -le 9 ]; do beep 150; sleep 0.4; i=$((i+1)); done
  beep 700
  # dji_arhome goes first (GHOSTGATES_ORDER=late: after the restart), so the new dji_glasses never links to it
  if [ "$GHOSTGATES_ORDER" != late ]; then runcon u:r:init:s0 /system/bin/setprop ctl.stop dji_arhome; sleep 1; fi
  phase video
  if [ -z "$GHOSTGATES_NOVIDEO" ]; then sh $D/g3vid.sh on; fi
  phase display
  if [ -z "$GHOSTGATES_NOHOOK" ]; then hook_on; fi
  P=$(pidof dji_glasses)
  echo "dji_glasses pid $P, hooked: $(grep -c ghostgateshook /proc/$P/maps 2>/dev/null), mode: ${GHOSTGATES_HOOKMODE:-init-like}, order: ${GHOSTGATES_ORDER:-arhome-first}, domain: $(cat /proc/$P/attr/current 2>/dev/null), oom: $(cat /proc/$P/oom_score_adj 2>/dev/null)"
  if [ "$GHOSTGATES_ORDER" = late ]; then runcon u:r:init:s0 /system/bin/setprop ctl.stop dji_arhome; sleep 1; fi
  phase draw
  $D/ghostgates "$SECS" "$2" "$3"
  echo "ghostgates exit $?"
  phase restore
  # camera PiP only lives while the GhostGates menu can switch it off (ghostgates removes the file itself on a clean exit)
  if [ -e $D/pip ]; then rm -f $D/pip; echo "camera PiP switched off (ghostgates left it on)"; fi
  runcon u:r:init:s0 /system/bin/setprop ctl.start dji_arhome
  if [ -z "$GHOSTGATES_NOHOOK" ]; then hook_off; fi
  sleep 2
  echo "=== $(date +%T) restored: glasses=$(getprop init.svc.dji_glasses) arhome=$(getprop init.svc.dji_arhome) media=$(getprop init.svc.dji_media_server)"
  rm -f $D/phase
  # end of test: two low beeps
  beep 300; sleep 0.3; beep 300
} >> $LOG 2>&1
