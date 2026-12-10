#!/usr/bin/env bash
# Host tests for components/sysstats/sysstats_core.c (utilization math, rollover, JSON). No board needed.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SS="$ROOT/components/sysstats"
OUT="${TMPDIR:-/tmp}/test_sysstats"
mkdir -p "$OUT"
cc -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -I"$SS/include" \
    "$SS/sysstats_core.c" "$SS/test/host/test_sysstats_core.c" -o "$OUT/test_sysstats_core"
"$OUT/test_sysstats_core"
