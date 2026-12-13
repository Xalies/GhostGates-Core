#!/usr/bin/env bash
# A/B the hooked dji_glasses start against DJI's HUD: runs ghostgates.sh (test card) once per mode and samples
# the HUD (tools/hud_check.sh) every few seconds during and after each run.
#   tools/hud_ab.sh [seconds_per_run] [modes...]     default: 60 old init
# A goggles test: ghostgates.sh beeps 10x first. Ask Rob before running it.
set -e
cd "$(dirname "$0")"
A="${ADB:-/d/DJI Goggles 3/platform-tools/adb.exe}"; S=987654321ABCDEF; export MSYS_NO_PATHCONV=1
SECS=${1:-60}; shift || true
MODES=${*:-old init}
sh_() { "$A" -s $S shell "$1" | tr -d '\r'; }
mkdir -p out; "$A" -s $S logcat -c; "$A" -s $S logcat -v time > out/ab.logcat 2>&1 &  # full log of the runs, on the PC
LOGPID=$!; trap 'kill $LOGPID 2>/dev/null' EXIT
for m in $MODES; do
  for i in $(seq 90); do [ -z "$(sh_ 'pidof ghostgates' || true)" ] && break; sleep 1; done
  busy=$(sh_ 'pidof ghostgates g3view g3st3d' || true)
  [ -z "$busy" ] || { echo "goggles busy ($busy), stop"; exit 1; }
  # modes: old | init (start style, arhome stopped first; 5/5 runs kept the HUD) | late (init style, arhome stopped after, the 2026-12-04 order)
  hm=$([ "$m" = old ] && echo old || echo init); ord=$([ "$m" = late ] && echo late || echo first)
  echo "== mode $m: before $(bash hud_check.sh ${m}_before | grep -o 'hud_pixels=[0-9]*')"
  sh_ "cd /data/local/tmp/ghostgates; GHOSTGATES_TEST=1 GHOSTGATES_BEEPS=0 GHOSTGATES_HOOKMODE=$hm GHOSTGATES_ORDER=$ord setsid sh ghostgates.sh $SECS </dev/null >/dev/null 2>&1 &"
  for i in $(seq 40); do [ -n "$(sh_ 'pidof ghostgates' || true)" ] && break; sleep 1; done  # beeps + restart
  sleep 2
  sh_ "grep 'dji_glasses pid' /data/local/tmp/ghostgates/ghostgates.log | tail -1"
  t=0
  while [ -n "$(sh_ 'pidof ghostgates' || true)" ]; do
    echo "  t+$t $(bash hud_check.sh ${m}_$t | grep -o 'hud_pixels=[0-9]*')"
    sleep 5; t=$((t + 7))
  done
  sh_ "grep -E 'ghostgates: .*fps' /data/local/tmp/ghostgates/ghostgates.log | tail -1"
  sleep 6
  echo "  after: $(bash hud_check.sh ${m}_after | grep -o 'hud_pixels=[0-9]*')  $(sh_ "grep '===' /data/local/tmp/ghostgates/ghostgates.log | tail -1")"
  sleep 10
  echo "  after+10: $(bash hud_check.sh ${m}_after2 | grep -o 'hud_pixels=[0-9]*')"
done
