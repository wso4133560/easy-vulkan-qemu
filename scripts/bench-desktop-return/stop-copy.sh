#!/bin/bash
set -euo pipefail
project=$(cd "$(dirname "$0")/../.." && pwd)
state=$(realpath "${1:?private measurement VM directory}")
[[ "$state" == "$project/vm/windows-test/"* ]]
test -f "$state/backup.log" && test -f "$state/primary.bar"
qmp="$project/scripts/bench-desktop-return/qmp_client.py"
if [[ -S "$state/control.sock" ]]; then
  name=$(python3 "$qmp" "$state/control.sock" query-name)
  [[ "$name" == *EVQ-Desktop-Measurement* ]]
  python3 "$qmp" "$state/control.sock" system_powerdown
  for _ in {1..40}; do test -S "$state/control.sock" || break; sleep 1; done
  if [[ -S "$state/control.sock" ]]; then python3 "$qmp" "$state/control.sock" quit || true; fi
fi
if [[ -e "$state/broker.pid" ]]; then
  broker=$(cat "$state/broker.pid")
  if test -r "/proc/$broker/cmdline" && tr '\0' '\n' <"/proc/$broker/cmdline" | grep -Fxq "$(cat "$state/broker-path")"; then
    kill -TERM "$broker"
  fi
fi
