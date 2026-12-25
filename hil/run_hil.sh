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
#   HIL_CANGEN_PORT    BA1 generator_CAN USART1
#                      [empty: found by find_rig.py]
#   HIL_CANGEN_CMDS    generator commands, one per line; empty = skip CAN
#                      generator. Example: $'can fd 1m 5m\n50'
#   HIL_CANGEN_STOP    command sent after the capture ['0' = pause traffic]
#   HIL_USB_SECONDS    combined profile: USB CDC echo length, run while the
#                      CAN capture is going on                  [15]
#                      (socketcan, usb_buffer, sd_log: length of the SocketCAN receive)
#   HIL_CAN_BITRATE    socketcan profile: nominal bit rate         [1000000]
#   HIL_CAN_DBITRATE   socketcan profile: data bit rate            [5000000]
#   HIL_CAN_SUITE      can_suite profile: scenarios to run, a name from
#                      hil/suites or a file. HIL_CANGEN_CMDS and HIL_SECONDS
#                      are not used                             [smoke]
#   HIL_CAN_CHANNELS   can_suite profile: both, j4 or j5        [both]
#   HIL_IP_CMD         socketcan profile: how to run ip link   [sudo -n ip]
#   HIL_LOCK_FILE                                   [/tmp/busanalizer-hil.lock]
#   HIL_LOCK_WAIT      seconds to wait for the lock            [900]
#   JLINK_*, HIL_BOARD_UID, STOP_GDB_SERVER: see flash_jlink.sh
set -euo pipefail

image="${1:?usage: run_hil.sh <firmware.hex|.elf> <out-dir>}"
out="${2:?usage: run_hil.sh <firmware.hex|.elf> <out-dir>}"
here="$(cd "$(dirname "$0")" && pwd)"

HIL_PROFILE="${HIL_PROFILE:-hyperram}"
HIL_SECONDS="${HIL_SECONDS:-30}"
HIL_CONSOLE_PORT="${HIL_CONSOLE_PORT:-/dev/hil-ba2-console}"
HIL_CONSOLE_BAUD="${HIL_CONSOLE_BAUD:-115200}"
HIL_CANGEN_PORT="${HIL_CANGEN_PORT:-}"
HIL_CANGEN_CMDS="${HIL_CANGEN_CMDS:-}"
HIL_CANGEN_STOP="${HIL_CANGEN_STOP:-0}"
HIL_LOCK_FILE="${HIL_LOCK_FILE:-/tmp/busanalizer-hil.lock}"
HIL_LOCK_WAIT="${HIL_LOCK_WAIT:-900}"
HIL_USB_SECONDS="${HIL_USB_SECONDS:-15}"
HIL_CAN_BITRATE="${HIL_CAN_BITRATE:-1000000}"
HIL_CAN_DBITRATE="${HIL_CAN_DBITRATE:-5000000}"
HIL_CAN_SUITE="${HIL_CAN_SUITE:-smoke}"
HIL_CAN_CHANNELS="${HIL_CAN_CHANNELS:-both}"
if [[ "$HIL_PROFILE" =~ ^(can_suite|trigger|can_tx)$ ]]; then
  HIL_CANGEN_CMDS=""      # the test configures the generator itself
  HIL_SECONDS=2700        # upper limit; the capture ends with the test
fi

rules="$here/expect/${HIL_PROFILE}.rules"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
image="$(cd "$(dirname "$image")" && pwd)/$(basename "$image")"
serial_tool=(python3 -I "$here/serial_tool.py")

# ---- lock ---------------------------------------------------------------
# flock only needs the file open, so open it read-only: a lock file left by
# another user (jenkins) then still works for a run by hand.
if [[ ! -e "$HIL_LOCK_FILE" ]]; then
  ( umask 000; : > "$HIL_LOCK_FILE" )
fi
exec 9<"$HIL_LOCK_FILE"
echo "Waiting for rig lock $HIL_LOCK_FILE (max ${HIL_LOCK_WAIT}s)..."
flock -w "$HIL_LOCK_WAIT" 9 || { echo "ERROR: rig is busy"; exit 4; }
echo "Rig lock acquired."

# ---- preflight ----------------------------------------------------------
fail=0
[[ -f "$rules" ]] || { echo "ERROR: no rule file $rules"; fail=1; }
[[ -f "$image" ]] || { echo "ERROR: no image $image"; fail=1; }
need_cangen="$HIL_CANGEN_CMDS"
[[ "$HIL_PROFILE" =~ ^(trigger|can_tx)$ ]] && need_cangen=1
if [[ "$HIL_PROFILE" == can_suite ]]; then
  need_cangen=1
  # A typing error in the suite should fail before the board is flashed.
  python3 -I "$here/can_suite.py" "$HIL_CAN_SUITE" --list || fail=1
fi
if [[ -n "$need_cangen" && -z "$HIL_CANGEN_PORT" ]]; then
  HIL_CANGEN_PORT="$(python3 -I "$here/find_rig.py" cangen)" || exit 2
  echo "CAN generator found: $HIL_CANGEN_PORT"
fi
for port in "$HIL_CONSOLE_PORT" ${need_cangen:+"$HIL_CANGEN_PORT"}; do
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
  if [[ "$HIL_PROFILE" == can_suite ]]; then
    echo "can_suite=$HIL_CAN_SUITE channels=$HIL_CAN_CHANNELS"
  fi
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
usb_pid=""
cleanup() {
  [[ -n "$cap_pid" ]] && kill "$cap_pid" 2>/dev/null || true
  [[ -n "$usb_pid" ]] && kill "$usb_pid" 2>/dev/null || true
  stop_cangen
}
trap cleanup EXIT

if [[ -n "$HIL_CANGEN_CMDS" ]]; then
  mapfile -t cmds < <(printf '%s\n' "$HIL_CANGEN_CMDS" | sed 's/\r$//' | grep -v '^[[:space:]]*$')
  line_args=()
  for c in "${cmds[@]}" "can status"; do line_args+=(--line "$c"); done
  echo "Configuring CAN generator on $HIL_CANGEN_PORT: ${cmds[*]}"
  cangen_used=1
  # A bare CR first: the generator keeps typed bytes in its line buffer until
  # a CR, so stray bytes (after a replug, say) would be glued onto the first
  # real command and rejected. Its reply to this CR is not checked.
  "${serial_tool[@]}" send --port "$HIL_CANGEN_PORT" --line "" \
    --reply-seconds 0.3 --out "$out/cangen-flush.log"
  "${serial_tool[@]}" send --port "$HIL_CANGEN_PORT" "${line_args[@]}" \
    --reply-seconds 1 --out "$out/cangen.log" --echo
  check_args=()
  for c in "${cmds[@]}"; do check_args+=(--cmd "$c"); done
  if ! python3 -I "$here/check_cangen.py" --log "$out/cangen.log" "${check_args[@]}" \
       | tee "$out/cangen-check.txt"; then
    { echo "HIL RESULT: FAIL (CAN generator setup)"; cat "$out/cangen-check.txt"; } \
      | tee "$out/hil-summary.txt"
    exit 1
  fi
fi

# ---- capture + flash ----------------------------------------------------
stop_regex="$(sed -n 's/^stop[[:space:]]\+//p' "$rules" | head -n 1)"
ready="$out/.capture-ready"
rm -f "$ready"
cap_args=(capture --port "$HIL_CONSOLE_PORT" --baud "$HIL_CONSOLE_BAUD"
          --seconds "$HIL_SECONDS" --out "$out/console.log" --ready-file "$ready")
[[ -n "$stop_regex" ]] && cap_args+=(--stop-regex "$stop_regex"
                                 --stop-after "BusAnalyzerII console ready")
"${serial_tool[@]}" "${cap_args[@]}" &
cap_pid=$!
for _ in $(seq 50); do [[ -f "$ready" ]] && break; sleep 0.1; done
[[ -f "$ready" ]] || { echo "ERROR: console capture did not start"; exit 2; }

if ! "$here/flash_jlink.sh" "$image" "$out/jlink-flash.log"; then
  echo "HIL RESULT: FAIL (flash)" | tee "$out/hil-summary.txt"
  exit 1
fi

if [[ "$HIL_PROFILE" == combined ]]; then
  # USB CDC echo while the CAN capture runs. The echo waits for the board to
  # enumerate (up to 20 s) and then runs for HIL_USB_SECONDS.
  echo "Starting host-side USB CDC echo (${HIL_USB_SECONDS}s) during the capture..."
  python3 -I "$here/usb_cdc_check.py" --wait 20 --seconds "$HIL_USB_SECONDS" \
    --out "$out/usb-cdc.txt" > "$out/usb-cdc.stdout" 2>&1 &
  usb_pid=$!
elif [[ "$HIL_PROFILE" =~ ^(socketcan|usb_buffer|sd_log)$ ]]; then
  # Linux brings the BA2 gs_usb interfaces up (listen-only) and counts the
  # generator frames on them while the console capture runs.
  echo "Starting host-side SocketCAN receive (${HIL_USB_SECONDS}s) during the capture..."
  python3 -I "$here/socketcan_check.py" --wait 20 --seconds "$HIL_USB_SECONDS" \
    --bitrate "$HIL_CAN_BITRATE" --dbitrate "$HIL_CAN_DBITRATE" \
    --out "$out/socketcan.txt" > "$out/socketcan.stdout" 2>&1 &
  usb_pid=$!
fi

usb_rc=0
if [[ "$HIL_PROFILE" == can_suite ]]; then
  echo "Running CAN suite '$HIL_CAN_SUITE' on ${HIL_CAN_CHANNELS}..."
  python3 -I "$here/can_suite.py" "$HIL_CAN_SUITE" --port "$HIL_CANGEN_PORT" \
    --channels "$HIL_CAN_CHANNELS" --out "$out/can-suite.txt" \
    --generator-log "$out/cangen.log" || usb_rc=$?
  sleep 1.5   # one more status line from the board
  kill "$cap_pid" 2>/dev/null || true
elif [[ "$HIL_PROFILE" == trigger ]]; then
  echo "Running the trigger recording test..."
  python3 -I "$here/trigger_check.py" --port "$HIL_CANGEN_PORT" \
    --out "$out/trigger.txt" --generator-log "$out/cangen.log" || usb_rc=$?
  sleep 1.5
  kill "$cap_pid" 2>/dev/null || true
elif [[ "$HIL_PROFILE" == can_tx ]]; then
  echo "Running the send test on J4 and J5..."
  python3 -I "$here/can_tx_check.py" --port "$HIL_CANGEN_PORT" \
    --out "$out/can-tx.txt" --generator-log "$out/cangen.log" || usb_rc=$?
  sleep 1.5
  kill "$cap_pid" 2>/dev/null || true
else
  echo "Capturing console for up to ${HIL_SECONDS}s..."
fi
wait "$cap_pid" || true
cap_pid=""
if [[ -n "$usb_pid" ]]; then
  wait "$usb_pid" || usb_rc=$?
  usb_pid=""
fi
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
elif [[ "$HIL_PROFILE" == combined ]]; then
  echo "----- usb-cdc (during capture) -----"
  cat "$out/usb-cdc.stdout" 2>/dev/null
  (( rc == 0 )) && rc=$usb_rc
  if [[ -s "$out/usb-cdc.txt" ]]; then
    tail -n 2 "$out/usb-cdc.txt" >> "$out/hil-summary.txt"
  else
    echo "USB CDC RESULT: FAIL (no result file)" >> "$out/hil-summary.txt"
    (( rc == 0 )) && rc=1
  fi
elif [[ "$HIL_PROFILE" =~ ^(socketcan|usb_buffer|sd_log)$ ]]; then
  echo "----- socketcan (during capture) -----"
  cat "$out/socketcan.stdout" 2>/dev/null
  (( rc == 0 )) && rc=$usb_rc
  if [[ -s "$out/socketcan.txt" ]]; then
    grep -E '^can|RESULT' "$out/socketcan.txt" >> "$out/hil-summary.txt"
  else
    echo "SOCKETCAN RESULT: FAIL (no result file)" >> "$out/hil-summary.txt"
    (( rc == 0 )) && rc=1
  fi
elif [[ "$HIL_PROFILE" == can_suite ]]; then
  (( rc == 0 )) && rc=$usb_rc
  if [[ -s "$out/can-suite.txt" ]]; then
    cat "$out/can-suite.txt" >> "$out/hil-summary.txt"
  else
    echo "CAN SUITE RESULT: FAIL (no result file)" >> "$out/hil-summary.txt"
    (( rc == 0 )) && rc=1
  fi
elif [[ "$HIL_PROFILE" == trigger ]]; then
  (( rc == 0 )) && rc=$usb_rc
  if [[ -s "$out/trigger.txt" ]]; then
    cat "$out/trigger.txt" >> "$out/hil-summary.txt"
  else
    echo "TRIGGER RESULT: FAIL (no result file)" >> "$out/hil-summary.txt"
    (( rc == 0 )) && rc=1
  fi
elif [[ "$HIL_PROFILE" == can_tx ]]; then
  (( rc == 0 )) && rc=$usb_rc
  if [[ -s "$out/can-tx.txt" ]]; then
    cat "$out/can-tx.txt" >> "$out/hil-summary.txt"
  else
    echo "CAN TX RESULT: FAIL (no result file)" >> "$out/hil-summary.txt"
    (( rc == 0 )) && rc=1
  fi
fi
set -e
exit $rc
