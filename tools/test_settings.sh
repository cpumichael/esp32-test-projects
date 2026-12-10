#!/usr/bin/env bash
# Host tests for components/settings/settings_core.c (defaults, validation, write debouncing). No board needed.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
S="$ROOT/components/settings"
OUT="${TMPDIR:-/tmp}/test_settings"
mkdir -p "$OUT"
cc -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -I"$S/include" \
    "$S/settings_core.c" "$S/test/host/test_settings_core.c" -o "$OUT/test_settings_core"
"$OUT/test_settings_core"
