#!/usr/bin/env bash
# One hardware-in-the-loop run on the BusAnalizerII rig:
#   preflight -> (optional) configure CAN generator -> start console capture
#   -> flash + reset with J-Link -> capture N seconds -> check log -> report.
#
#   run_hil.sh <firmware.hex|.elf> <out-dir>
#
# Runs entirely under an flock on $HIL_LOCK_FILE so two runs (Jenkins or by
# hand) never flash or talk to the board at the same time.
#
# Environment (defaults in brackets):
#   HIL_PROFILE        rule file in hil/expect without .rules  [hyperram]
#   HIL_SECONDS        console capture length                  [30]
#   HIL_CONSOLE_PORT   BA2 USART1 console (SV1)        [/dev/hil-ba2-console]
#   HIL_CONSOLE_BAUD                                           [115200]
#   HIL_CANGEN_PORT    BA1 generator_CAN USART1            [/dev/hil-cangen]
#   HIL_CANGEN_CMDS    generator commands, one per line; empty = skip CAN
#                      generator. Example: $'can fd 1m 5m\n50'
#   HIL_CANGEN_STOP    command sent after the capture ['0' = pause traffic]
#   HIL_LOCK_FILE                                   [/tmp/busanalizer-hil.lock]
#   HIL_LOCK_WAIT      seconds to wait for the lock            [900]
#   JLINK_*, STOP_GDB_SERVER: see flash_jlink.sh
set -euo pipefail

image="${1:?usage: run_hil.sh <firmware.hex|.elf> <out-dir>}"
out="${2:?usage: run_hil.sh <firmware.hex|.elf> <out-dir>}"
here="$(cd "$(dirname "$0")" && pwd)"

HIL_PROFILE="${HIL_PROFILE:-hyperram}"
HIL_SECONDS="${HIL_SECONDS:-30}"
HIL_CONSOLE_PORT="${HIL_CONSOLE_PORT:-/dev/hil-ba2-console}"
HIL_CONSOLE_BAUD="${HIL_CONSOLE_BAUD:-115200}"
HIL_CANGEN_PORT="${HIL_CANGEN_PORT:-/dev/hil-cangen}"
HIL_CANGEN_CMDS="${HIL_CANGEN_CMDS:-}"
HIL_CANGEN_STOP="${HIL_CANGEN_STOP:-0}"
HIL_LOCK_FILE="${HIL_LOCK_FILE:-/tmp/busanalizer-hil.lock}"
HIL_LOCK_WAIT="${HIL_LOCK_WAIT:-900}"

rules="$here/expect/${HIL_PROFILE}.rules"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
image="$(cd "$(dirname "$image")" && pwd)/$(basename "$image")"
serial_tool=(python3 -I "$here/serial_tool.py")

# ---- lock ---------------------------------------------------------------
exec 9>"$HIL_LOCK_FILE"
echo "Waiting for rig lock $HIL_LOCK_FILE (max ${HIL_LOCK_WAIT}s)..."
flock -w "$HIL_LOCK_WAIT" 9 || { echo "ERROR: rig is busy"; exit 4; }
echo "Rig lock acquired."

# ---- preflight ----------------------------------------------------------
fail=0
[[ -f "$rules" ]] || { echo "ERROR: no rule file $rules"; fail=1; }
[[ -f "$image" ]] || { echo "ERROR: no image $image"; fail=1; }
for port in "$HIL_CONSOLE_PORT" ${HIL_CANGEN_CMDS:+"$HIL_CANGEN_PORT"}; do
  if [[ ! -e "$port" ]]; then
    echo "ERROR: serial port $port is missing (see hil/README.md, udev rules)"; fail=1
  elif [[ ! -r "$port" || ! -w "$port" ]]; then
    echo "ERROR: no read/write access to $port (add $(id -un) to group dialout)"; fail=1
  else
    echo "Port OK: $port -> $(readlink -f "$port")"
  fi
done
if fuser "$HIL_CONSOLE_PORT" >/dev/null 2>&1; then
  echo "ERROR: $HIL_CONSOLE_PORT is open in another program (minicom/screen?):"
  fuser -v "$HIL_CONSOLE_PORT" 2>&1 || true
  fail=1
fi
(( fail == 0 )) || exit 2

{
  echo "profile=$HIL_PROFILE"
  echo "seconds=$HIL_SECONDS"
  echo "image=$image"
  echo "image_sha256=$(sha256sum "$image" | cut -d' ' -f1)"
  echo "console=$HIL_CONSOLE_PORT ($(readlink -f "$HIL_CONSOLE_PORT"))"
  echo "cangen_cmds=$(printf '%s' "$HIL_CANGEN_CMDS" | tr '\n' ';')"
  echo "host=$(hostname) date=$(date -Is)"
} | tee "$out/hil-run.txt"

# ---- CAN generator ------------------------------------------------------
cangen_used=0
stop_cangen() {
  if (( cangen_used )) && [[ -n "$HIL_CANGEN_STOP" ]]; then
    "${serial_tool[@]}" send --port "$HIL_CANGEN_PORT" --line "$HIL_CANGEN_STOP" \
      --reply-seconds 0.5 --out "$out/cangen-stop.log" || true
  fi
}
cap_pid=""
cleanup() {
  [[ -n "$cap_pid" ]] && kill "$cap_pid" 2>/dev/null || true
  stop_cangen
}
trap cleanup EXIT

if [[ -n "$HIL_CANGEN_CMDS" ]]; then
  mapfile -t cmds < <(printf '%s\n' "$HIL_CANGEN_CMDS" | sed 's/\r$//' | grep -v '^[[:space:]]*$')
  line_args=()
  for c in "${cmds[@]}" "can status"; do line_args+=(--line "$c"); done
  echo "Configuring CAN generator on $HIL_CANGEN_PORT: ${cmds[*]}"
  cangen_used=1
  "${serial_tool[@]}" send --port "$HIL_CANGEN_PORT" "${line_args[@]}" \
    --reply-seconds 1 --out "$out/cangen.log" --echo
fi

# ---- capture + flash ----------------------------------------------------
stop_regex="$(sed -n 's/^stop[[:space:]]\+//p' "$rules" | head -n 1)"
ready="$out/.capture-ready"
rm -f "$ready"
cap_args=(capture --port "$HIL_CONSOLE_PORT" --baud "$HIL_CONSOLE_BAUD"
          --seconds "$HIL_SECONDS" --out "$out/console.log" --ready-file "$ready")
[[ -n "$stop_regex" ]] && cap_args+=(--stop-regex "$stop_regex")
"${serial_tool[@]}" "${cap_args[@]}" &
cap_pid=$!
for _ in $(seq 50); do [[ -f "$ready" ]] && break; sleep 0.1; done
[[ -f "$ready" ]] || { echo "ERROR: console capture did not start"; exit 2; }

if ! "$here/flash_jlink.sh" "$image" "$out/jlink-flash.log"; then
  echo "HIL RESULT: FAIL (flash)" | tee "$out/hil-summary.txt"
  exit 1
fi

echo "Capturing console for up to ${HIL_SECONDS}s..."
wait "$cap_pid" || true
cap_pid=""
rm -f "$ready"
stop_cangen
cangen_used=0

echo "----- console.log -----"
cat "$out/console.log"
echo "-----------------------"

# ---- verdict ------------------------------------------------------------
set +e
python3 -I "$here/check_log.py" --rules "$rules" --log "$out/console.log" \
  --summary "$out/hil-summary.txt"
rc=$?
if [[ "$HIL_PROFILE" == usb ]]; then
  echo "Running host-side USB CDC echo test..."
  python3 -I "$here/usb_cdc_check.py" --out "$out/usb-cdc.txt"
  usb_rc=$?
  (( rc == 0 )) && rc=$usb_rc
  tail -n 1 "$out/usb-cdc.txt" >> "$out/hil-summary.txt" 2>/dev/null
fi
set -e
exit $rc
