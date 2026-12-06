#!/usr/bin/env bash
# Host tests for components/homeassistant (no board needed).
#
#   tools/test_ha.sh                          unit tests of ha_core.c (parsing, requests)
#   tools/test_ha.sh --live                   read every entity in ha_entities.json from the real HA
#   tools/test_ha.sh --live --toggle <id>     also toggle one entity, check it changed, restore it
#
# --live reads CONFIG_HA_URL / CONFIG_HA_TOKEN from secrets.defaults; the token is never printed.
# cJSON comes from the managed component that any lcd_demo build downloads.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
HA="$ROOT/components/homeassistant"
CJSON="$(ls -d "$ROOT"/*/managed_components/espressif__cjson/cJSON 2>/dev/null | head -1 || true)"
if [ -z "$CJSON" ]; then
    echo "cJSON not found: build lcd_demo once (./idf.sh fnk0104b lcd_demo build) to download it" >&2
    exit 2
fi
OUT="${TMPDIR:-/tmp}/test_ha"
mkdir -p "$OUT"
cc -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -O1 -g \
    -I"$HA" -I"$HA/include" -I"$CJSON" \
    "$HA/ha_core.c" "$CJSON/cJSON.c" "$HA/test/host/test_ha_core.c" "$HA/test/host/ha_live.c" \
    -lcurl -o "$OUT/test_ha_core"
if [ "${1:-}" = --live ]; then
    shift
    exec "$OUT/test_ha_core" --live "$ROOT" "$@"
fi
exec "$OUT/test_ha_core" "$ROOT/ha_entities.example.json"
