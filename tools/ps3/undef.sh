#!/bin/bash
set -euo pipefail

if [[ $# -ne 1 ]]; then
	printf 'Usage: %s <linker-output>\n' "$0" >&2
	exit 2
fi

python3 - "$1" <<'PY'
import re
import sys

symbols = set()
with open(sys.argv[1], encoding="utf-8", errors="replace") as log:
    for line in log:
        match = re.search(r"undefined reference to `([^']+)'", line)
        if match:
            symbols.add(match.group(1))

for symbol in sorted(symbols):
    print(symbol)
PY
