#!/usr/bin/env bash
# Flash a firmware image into the BusAnalizerII board with a SEGGER J-Link,
# then reset and run it.
#
#   flash_jlink.sh <firmware.hex|.bin|.elf> [log-file]
#
# Environment (all optional):
#   JLINK_EXE     J-Link Commander; default: JLinkExe on PATH, then
#                 /opt/SEGGER/JLink*/(bin/)JLinkExe, then the CubeIDE plugin copy
#   JLINK_SERIAL  probe serial number (empty: find the probe that is wired to
#                 the board, see find_rig.py). Either way the chip behind the
#                 probe is checked before anything is written.
#   HIL_BOARD_UID unique ID of the board's chip, as in board_id.c; default is
#                 Rev B board #1. 'any' accepts any STM32H72x/H73x.
#   JLINK_DEVICE  default STM32H735ZG
#   JLINK_SPEED   SWD speed in kHz, default 4000
#   FLASH_ADDR    load address for .bin files, default 0x08000000
#   STOP_GDB_SERVER  1: stop scripts/jlink-remote.sh's GDB server first, if it
#                 is running, so it does not hold the probe. Default 0, which
#                 aborts instead when a server holds the board's probe.
set -euo pipefail

image="${1:?usage: flash_jlink.sh <firmware.hex|.bin|.elf> [log-file]}"
log="${2:-jlink-flash.log}"
here="$(cd "$(dirname "$0")" && pwd)"

JLINK_DEVICE="${JLINK_DEVICE:-STM32H735ZG}"
JLINK_SPEED="${JLINK_SPEED:-4000}"
JLINK_SERIAL="${JLINK_SERIAL:-}"
HIL_BOARD_UID="${HIL_BOARD_UID:-002B0007-31395113-39393533}"
FLASH_ADDR="${FLASH_ADDR:-0x08000000}"
STOP_GDB_SERVER="${STOP_GDB_SERVER:-0}"

find_jlink() {
  local c
  if [[ -n "${JLINK_EXE:-}" ]]; then echo "$JLINK_EXE"; return; fi
  if c="$(command -v JLinkExe 2>/dev/null)"; then echo "$c"; return; fi
  for c in /opt/SEGGER/JLink/JLinkExe /opt/SEGGER/JLink*/JLinkExe /opt/SEGGER/JLink*/bin/JLinkExe \
           "$HOME"/.eclipse/com.st.stm32cube.ide.mcu.rcp.product_*/plugins/com.st.stm32cube.ide.mcu.externaltools.jlink.linux64_*/tools/bin/JLinkExe \
           /opt/st/stm32cubeide_*/plugins/com.st.stm32cube.ide.mcu.externaltools.jlink.linux64_*/tools/bin/JLinkExe; do
    [[ -x "$c" ]] && { echo "$c"; return; }
  done
  return 1
}

jlink="$(find_jlink)" || { echo "ERROR: JLinkExe not found; set JLINK_EXE" >&2; exit 2; }
[[ -f "$image" ]] || { echo "ERROR: image not found: $image" >&2; exit 2; }

# A running JLinkGDBServer would fight over SWD. Stop the ones that
# scripts/jlink-remote.sh starts (GDB port 19020), whichever probe they use;
# find_rig.py skips a probe that is still held by a server.
if [[ "$STOP_GDB_SERVER" == "1" && -x "$here/../scripts/jlink-remote.sh" ]]; then
  for s in $(pgrep -af 'JLinkGDBServerCLExe.*-USB [0-9]+ .*-port 19020' \
             | sed -nE 's/.*-USB ([0-9]+) .*/\1/p' | sort -u); do
    echo "Stopping J-Link GDB server so probe $s is free..."
    JLINK_SERIAL="$s" "$here/../scripts/jlink-remote.sh" stop || true
  done
fi

case "${image,,}" in
  *.bin) load="loadbin \"$image\" $FLASH_ADDR" ;;
  *)     load="loadfile \"$image\"" ;;
esac

# JLinkExe leaves a forked copy of itself behind (orphaned, sleeping) after
# every run; on ghita-desktop dozens piled up. Each copy carries its command
# file's mktemp name, so it can be found and stopped.
jlink_leftovers() {  # $1: regex for the -CommandFile path
  pgrep -u "$(id -u)" -f -- "JLinkExe .*-CommandFile $1" 2>/dev/null || true
}
is_orphan() { [[ "$(ps -o ppid= -p "$1" 2>/dev/null | tr -d ' ')" == 1 ]]; }
pick_leftovers() {  # $1: regex; $2: 'orphans' = only those whose parent is init
  local pid
  for pid in $(jlink_leftovers "$1"); do
    if [[ "${2:-}" == orphans ]] && ! is_orphan "$pid"; then continue; fi
    echo "$pid"
  done
}
# The leftovers catch SIGTERM and keep running, so TERM, wait, then KILL.
kill_leftovers() {  # same arguments as pick_leftovers
  local pids pid
  pids=$(pick_leftovers "$@")
  [[ -n "$pids" ]] || return 0
  kill $pids 2>/dev/null || true
  for _ in 1 2 3 4 5 6 7 8 9 10; do
    pids=$(for pid in $pids; do if kill -0 "$pid" 2>/dev/null; then echo "$pid"; fi; done)
    [[ -n "$pids" ]] || return 0
    sleep 0.1
  done
  kill -KILL $pids 2>/dev/null || true
}
# Old leftovers of earlier flashes (any run of this script, orphaned only, so
# a flash still running elsewhere is not touched).
stale_re='/tmp/tmp\.[A-Za-z0-9]+\.jlink'
stale=$(pick_leftovers "$stale_re" orphans | wc -l)
if (( stale > 0 )); then
  kill_leftovers "$stale_re" orphans
  echo "Stopped leftover JLinkExe processes from earlier flashes: $stale found," \
       "$(pick_leftovers "$stale_re" orphans | wc -l) still running"
fi

script="$(mktemp --suffix=.jlink)"
cleanup() {
  kill_leftovers "$(printf '%s' "$script" | sed 's/[.]/\\./g')"
  rm -f "$script"
}
trap cleanup EXIT
cat >"$script" <<EOF
r
h
$load
r
g
qc
EOF

find_args=(--jlink-exe "$jlink" --board-uid "$HIL_BOARD_UID" --speed "$JLINK_SPEED")
[[ -n "$JLINK_SERIAL" ]] && find_args+=(--serial "$JLINK_SERIAL")
JLINK_SERIAL="$(python3 -I "$here/find_rig.py" jlink "${find_args[@]}")" || {
  echo "FLASH: FAIL (no usable J-Link on the board, nothing written)"
  exit 3
}

args=(-USB "$JLINK_SERIAL" -device "$JLINK_DEVICE" -if SWD -speed "$JLINK_SPEED" -autoconnect 1
      -NoGui 1 -ExitOnError 1 -CommandFile "$script")

echo "J-Link : $jlink"
echo "Probe  : $JLINK_SERIAL  device $JLINK_DEVICE  SWD ${JLINK_SPEED} kHz"
echo "Image  : $image"

set +e
timeout 120 "$jlink" "${args[@]}" 2>&1 | tee "$log"
rc=${PIPESTATUS[0]}
set -e

# JLinkExe has returned 0 on some failures in older versions; check the text too.
if (( rc != 0 )) || grep -qiE 'Cannot connect|Failed to|ERROR:|Could not|Verify failed|No J-Link found' "$log"; then
  echo "FLASH: FAIL (rc=$rc)"
  exit 1
fi
if ! grep -qE '^O\.K\.|Flash download: .*(Program|Verify|bytes)|Skipped\. Contents already match' "$log"; then
  echo "FLASH: FAIL (no download confirmation in J-Link output)"
  exit 1
fi
echo "FLASH: PASS"
