#!/bin/bash
set -euo pipefail

if [[ $# -ne 1 || ! -f $1 ]]; then
	printf 'Usage: %s <ELF>\n' "$0" >&2
	exit 2
fi

elf=$1
readelf=${PS3DEV:?PS3DEV must name the PS3 toolchain root}/ppu/bin/ppu-readelf
nm=${PS3DEV:?PS3DEV must name the PS3 toolchain root}/ppu/bin/ppu-nm

got_hex=$("$readelf" -SW "$elf" | awk '
	{ for (i = 1; i <= NF; i++) if ($i == ".got") { print $(i + 4); exit } }
')
if [[ -z $got_hex ]]; then
	printf 'No .got section found in %s\n' "$elf" >&2
	exit 1
fi
got_hex=${got_hex#0x}
got_bytes=$((16#$got_hex))

r2off_count=$("$nm" "$elf" | grep -c 'r2off' || true)
load_bytes=0
while IFS= read -r memsz; do
	[[ -n $memsz ]] || continue
	memsz=${memsz#0x}
	load_bytes=$((load_bytes + 16#$memsz))
done < <("$readelf" -lW "$elf" | awk '$1 == "LOAD" { print $6 }')

printf '.got=0x%s (%u bytes)\n' "$got_hex" "$got_bytes"
printf 'r2off=%u\n' "$r2off_count"
awk -v n="$load_bytes" 'BEGIN { printf "LOAD memsz total=%u bytes (%.2f MB)\n", n, n / 1048576 }'

if (( got_bytes >= 65536 )); then
	printf '.got must be smaller than 0x10000\n' >&2
	exit 1
fi
if (( r2off_count > 0 )); then
	printf 'r2off stubs must be absent\n' >&2
	exit 1
fi
