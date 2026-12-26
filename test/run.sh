#!/bin/sh
# Builds and runs the timing tests on a PC. Needs only a C compiler and Python 3.
set -e
cd "$(dirname "$0")"
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
src="../main/smpte_timecode.c ../main/clock_sync.c ../main/civil_time.c"
${CC:-cc} -std=gnu17 -Wall -Wextra -O2 -I../main test_timing.c $src -lm -o "$out/test_timing"
"$out/test_timing"
${CC:-cc} -std=gnu17 -Wall -Wextra -O2 -I../main make_ltc.c $src -lm -o "$out/make_ltc"
python3 test_ltc_compare.py "$out/make_ltc" "$out"
