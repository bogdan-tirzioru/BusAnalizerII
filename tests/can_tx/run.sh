#!/usr/bin/env bash
# Build and run the PC test of sending CAN frames (needs g++).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
fw="$here/../../firmBoard735"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
# The stub main.h must win over the real one, so the sources are copied.
for f in can_play can_tx can_sniffer can_capture_buffer can_buffers gs_usb_app; do
  cp "$fw/Core/Src/$f.c" "$fw/Core/Inc/$f.h" "$out"
done
cp "$fw"/Core/Inc/{hyperram_dma,sd_logger,console,health,fault_log,cpu_load,ba2_clock,irq_lock}.h "$out"
cp "$fw"/USB_DEVICE/App/{usbd_gs_usb.c,usbd_gs_usb.h,usbd_gs_winusb.h,gs_usb_stats.h} "$out"
cp "$here/stubs/main.h" "$here"/test_can_tx.cpp "$here"/test_play.h "$out"
sed -i '/UART_HandleTypeDef/d' "$out/console.h"
for h in usbd_def usbd_core usbd_ctlreq usbd_ioreq usb_device stm32h7xx_hal; do
  echo '#include "main.h"' > "$out/$h.h"
done

# Arguments: name, sending, HyperRAM. The C sources are built as C++ for the
# simulated registers; warnings about that are of no interest.
build_and_run() {
  local dir="$out/$1" src
  local flags=(-std=gnu++17 -g -O1 -fsanitize=address,undefined -I"$out"
               -D_Static_assert=static_assert -DTEST_CAN_TX="$2" -DTEST_HYPERRAM="$3")
  mkdir "$dir"
  for src in can_play can_tx can_sniffer can_capture_buffer can_buffers gs_usb_app usbd_gs_usb; do
    [[ $src == can_buffers && $3 == 0 ]] && continue
    g++ -x c++ -fpermissive -w "${flags[@]}" -c "$out/$src.c" -o "$dir/$src.o"
  done
  g++ -Wall -Wextra "${flags[@]}" "$out/test_can_tx.cpp" "$dir"/*.o -o "$dir/test"
  "$dir/test" > "$dir/log" 2>&1 && rc=0 || rc=$?
  sed "s/^/[$1] /" "$dir/log"
  return "$rc"
}
build_and_run hyperram 1 1 & a=$!
build_and_run sram-only 1 0 & b=$!
build_and_run receive-only 0 1 & c=$!
fail=0
for p in $a $b $c; do wait "$p" || fail=1; done
exit $fail
