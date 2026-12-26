#!/usr/bin/env bash
# Write the firmware switches of one build, and the git commit it is made from,
# to a header that main.h includes.
#
#   FIRMWARE_DEFINES=$'NAME=VALUE\n...' HIL_PROFILE=<profile> \
#     write_build_config.sh <header>
#
# Only NAME=VALUE with plain identifiers and numbers is accepted.
set -euo pipefail
header="${1:?usage: write_build_config.sh <header>}"

defines="$(printf '%s\n' "${FIRMWARE_DEFINES:-}" | tr -d '\r' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//; /^$/d')"
if [[ "${HIL_PROFILE:-}" == hyperram_full && "$defines" != *BA2_HYPERRAM_FULL_TEST=* ]]; then
  defines+="${defines:+$'\n'}BA2_HYPERRAM_FULL_TEST=1"
fi
if [[ "${HIL_PROFILE:-}" == can_tx && "$defines" != *BA2_ENABLE_CAN_TX=* ]]; then
  defines+="${defines:+$'\n'}BA2_ENABLE_CAN_TX=1"
fi

rm -f "$header"
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
commit="$(git -C "$root" rev-parse --short=12 HEAD 2>/dev/null || echo unknown)"
modified=0
if ! git -C "$root" diff --quiet HEAD -- firmBoard735 2>/dev/null; then modified=1; fi

{
  echo "/* Written by hil/write_build_config.sh for one build. */"
  echo "#define BA2_GIT_COMMIT \"$commit\""
  echo "#define BA2_GIT_MODIFIED $modified"
  while IFS= read -r line; do
    [[ -n "$line" ]] || continue
    if [[ ! "$line" =~ ^([A-Za-z_][A-Za-z0-9_]*)=([A-Za-z0-9_]+)$ ]]; then
      echo "ERROR: bad FIRMWARE_DEFINES line: $line (need NAME=VALUE)" >&2
      exit 2
    fi
    echo "#define ${BASH_REMATCH[1]} ${BASH_REMATCH[2]}"
  done <<< "$defines"
} > "$header.tmp"
mv "$header.tmp" "$header"
echo "Firmware switches for this build:"
cat "$header"
