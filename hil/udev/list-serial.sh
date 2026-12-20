#!/usr/bin/env bash
# List USB serial adapters with the properties the udev rules match on.
for d in /dev/ttyUSB* /dev/ttyACM*; do
  [[ -e "$d" ]] || continue
  echo "== $d"
  udevadm info -q property -n "$d" | grep -E '^(ID_VENDOR_ID|ID_MODEL_ID|ID_SERIAL_SHORT|ID_SERIAL|ID_PATH|ID_USB_DRIVER)=' | sed 's/^/   /'
done
ls -l /dev/hil-* 2>/dev/null || echo "(no /dev/hil-* links yet)"
