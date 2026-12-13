#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test_wifi"; rmdir "$tmp"' EXIT
src=components/wifi
cc -std=c11 -Wall -Wextra -Werror -I"$src" -I"$src/include" "$src/setup_core.c" \
    "$src/test/host/test_setup.c" -o "$tmp/test_wifi"
"$tmp/test_wifi"
