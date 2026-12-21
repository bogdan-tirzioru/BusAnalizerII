#!/usr/bin/env bash
# Flash a firmware image into the BusAnalizerII board with a SEGGER J-Link,
# then reset and run it.
#
#   flash_jlink.sh <firmware.hex|.bin|.elf> [log-file]
#
# Environment (all optional):
#   JLINK_EXE     J-Link Commander; default: JLinkExe on PATH, then
#                 /opt/SEGGER/JLink*/(bin/)JLinkExe, then the CubeIDE plugin copy
#   JLINK_SERIAL  probe serial number (empty: the only probe connected)
#   JLINK_DEVICE  default STM32H735ZG
#   JLINK_SPEED   SWD speed in kHz, default 4000
#   FLASH_ADDR    load address for .bin files, default 0x08000000
#   STOP_GDB_SERVER  1: stop scripts/jlink-remote.sh's GDB server first, if it
#                 is running, so it does not hold the probe. Default 0, which
#                 aborts instead when the server is found running.
set -euo pipefail

image="${1:?usage: flash_jlink.sh <firmware.hex|.bin|.elf> [log-file]}"
log="${2:-jlink-flash.log}"
here="$(cd "$(dirname "$0")" && pwd)"

JLINK_DEVICE="${JLINK_DEVICE:-STM32H735ZG}"
JLINK_SPEED="${JLINK_SPEED:-4000}"
JLINK_SERIAL="${JLINK_SERIAL:-}"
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

# A running JLinkGDBServer on the same probe would fight over SWD.
if pgrep -f "JLinkGDBServerCLExe.*-USB ${JLINK_SERIAL}" >/dev/null 2>&1; then
  if [[ "$STOP_GDB_SERVER" == "1" && -x "$here/../scripts/jlink-remote.sh" ]]; then
    echo "Stopping J-Link GDB server so the probe is free..."
    "$here/../scripts/jlink-remote.sh" stop || true
  else
    echo "ERROR: a J-Link GDB server is running on the probe." >&2
    echo "       Stop it (scripts/jlink-remote.sh stop) or set STOP_GDB_SERVER=1." >&2
    exit 3
  fi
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
kill_leftovers() {  # $1: regex; $2: 'orphans' = only those whose parent is init
  local pid
  for pid in $(jlink_leftovers "$1"); do
    [[ "$pid" == "$$" ]] && continue
    if [[ "${2:-}" == orphans ]]; then
      [[ "$(ps -o ppid= -p "$pid" 2>/dev/null | tr -d ' ')" == 1 ]] || continue
    fi
    kill "$pid" 2>/dev/null || true
  done
}
# Old leftovers of earlier flashes (any run of this script, orphaned only, so
# a flash still running elsewhere is not touched).
stale=$(for p in $(jlink_leftovers '/tmp/tmp\.[A-Za-z0-9]+\.jlink'); do
          [[ "$(ps -o ppid= -p "$p" 2>/dev/null | tr -d ' ')" == 1 ]] && echo "$p"; done | wc -l)
if (( stale > 0 )); then
  echo "Stopping $stale leftover JLinkExe process(es) from earlier flashes"
  kill_leftovers '/tmp/tmp\.[A-Za-z0-9]+\.jlink' orphans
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

args=(-device "$JLINK_DEVICE" -if SWD -speed "$JLINK_SPEED" -autoconnect 1
      -NoGui 1 -ExitOnError 1 -CommandFile "$script")
[[ -n "$JLINK_SERIAL" ]] && args=(-USB "$JLINK_SERIAL" "${args[@]}")

echo "J-Link : $jlink"
echo "Probe  : ${JLINK_SERIAL:-<any>}  device $JLINK_DEVICE  SWD ${JLINK_SPEED} kHz"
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
