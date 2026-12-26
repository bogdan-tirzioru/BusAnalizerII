#!/usr/bin/env bash
# Build and run the PC test of the HyperRAM buffers (needs gcc).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
core="$here/../../firmBoard735/Core"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
# The stub main.h must win over the real one, so the sources are copied.
cp "$core"/Src/can_buffers.c "$core"/Src/can_capture_buffer.c "$out"
cp "$core"/Inc/{can_buffers,can_play,can_capture_buffer,can_sniffer,hyperram_dma,sd_logger,gs_usb_app,console,health,fault_log,cpu_load}.h "$out"
cp "$here"/../../firmBoard735/USB_DEVICE/App/usbd_gs_usb.h "$out"
echo 'typedef struct USBD_Class USBD_ClassTypeDef; typedef struct USBD_Handle USBD_HandleTypeDef;' > "$out/usbd_def.h"
cp "$here"/stubs/main.h "$here"/test_can_buffers.c "$out"
sed -i '/UART_HandleTypeDef/d' "$out/console.h"
gcc -std=gnu11 -Wall -Wextra -g -fsanitize=address,undefined \
  -Dsection\(x\)=unused -I"$out" "$out"/*.c -o "$out/test"
"$out/test"
