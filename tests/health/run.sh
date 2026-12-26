#!/usr/bin/env bash
# Build and run the PC test of the error log and the clock (needs gcc).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
core="$here/../../firmBoard735/Core"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT
# The stub main.h must win over the real one, so the sources are copied.
cp "$core"/Src/{fault_log,ba2_clock}.c "$out"
cp "$core"/Inc/{fault_log,ba2_clock,irq_lock,health,cpu_load,console,can_sniffer}.h "$out"
cp "$core"/Inc/can_c*.h "$core"/Inc/can_buffers.h "$out"
cp "$here"/stubs/main.h "$here"/test_health.c "$out"
sed -i '/UART_HandleTypeDef/d' "$out/console.h"
for production in 0 1; do
  gcc -std=gnu11 -Wall -Wextra -g -fsanitize=address,undefined \
    -Dsection\(x\)=unused -DTEST_PRODUCTION=$production \
    -I"$out" "$out"/*.c -o "$out/test$production"
  "$out/test$production"
done
