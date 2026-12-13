#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test_ui"; rmdir "$tmp"' EXIT
cc -std=c11 -Wall -Wextra -Werror -Ilcd_demo/main -Icomponents/widgets/include lcd_demo/test/test_ui.c -o "$tmp/test_ui"
"$tmp/test_ui"
