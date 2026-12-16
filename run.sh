#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 7 ]]; then
    echo "usage: $0 username password machinefile port nProc nThr graph-input.txt" >&2
    exit 1
fi

SCRIPT_DIR="$(cd -- "$(dirname -- "$0")" && pwd)"
export LD_LIBRARY_PATH="$SCRIPT_DIR/../..:$SCRIPT_DIR/../../ssh2/lib:${LD_LIBRARY_PATH:-}"

exec "$SCRIPT_DIR/main" "$@"