#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
"${CC:-cc}" -O3 -std=c11 benchmarks/levenshtein.c -o "$out/control"
./bin/veloc build examples/levenshtein_bench.velo --target cli -o "$out"
"$out/control"
result=$("$out/levenshtein_bench")
echo "$result"
grep -q 'ops=256000 checksum=2384000 parity=true' <<<"$result"
