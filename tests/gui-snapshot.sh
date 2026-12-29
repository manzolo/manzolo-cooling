#!/bin/sh
# Opens the real window on a Broadway display (GTK's own, drawn in memory:
# nothing appears on screen), with the real regulator on a machine made of
# files, drives it as a person would and saves a picture of every step.
#
#   tests/gui-snapshot.sh [OUTPUT_DIR]      default: build/snapshots
#
# Needs broadwayd (Debian/Ubuntu: libgtk-3-bin). Exits non-zero if one of
# the checks made along the way fails.
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/build/snapshots}
display=${GUI_DISPLAY:-:97}

command -v broadwayd >/dev/null 2>&1 || {
  echo "broadwayd is missing: the window test is skipped" >&2
  exit 77
}
build=${GUI_SNAPSHOT_BUILD:-$root/build}
if [ -z "${GUI_SNAPSHOT_BUILD:-}" ] &&
   ! log=$(meson compile -C "$build" gui-snapshot manzolo-coolingd 2>&1); then
  printf '%s\n' "$log" >&2
  exit 1
fi
mkdir -p "$out"

config=$(mktemp -d)
broadwayd "$display" >/dev/null 2>&1 &
server=$!
trap 'kill $server 2>/dev/null || true; rm -rf "$config"' EXIT
sleep 1

status=0
G_DEBUG=fatal-criticals GDK_BACKEND=broadway BROADWAY_DISPLAY=$display \
  XDG_CONFIG_HOME=$config MANZOLO_COOLING_NVML= \
  GUI_DAEMON=$build/manzolo-coolingd "$build/gui-snapshot" "$out" || status=1
# and once more on a computer with temperatures only, and no regulator
G_DEBUG=fatal-criticals GDK_BACKEND=broadway BROADWAY_DISPLAY=$display \
  XDG_CONFIG_HOME=$config MANZOLO_COOLING_NVML= GUI_BARE=1 \
  GUI_DAEMON=$build/manzolo-coolingd "$build/gui-snapshot" "$out" || status=1

for picture in 01-fans.png 02-by-hand.png 03-refused.png 04-temperatures.png 06-only-looking.png 07-curve-changed.png 08-other-hardware.png 09-taken.png 10-no-fans.png; do
  test -s "$out/$picture" || {
    echo "FAILED: missing picture $picture" >&2
    status=1
  }
done
exit $status
