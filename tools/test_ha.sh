#!/usr/bin/env bash
# Host tests for components/homeassistant (no board needed).
#
#   tools/test_ha.sh                          host tests for parsing, WebSocket messages and reconnect
#   tools/test_ha.sh --live                   connect to the real HA over its WebSocket API,
#                                             authenticate and read every entity in ha_entities.json
#   tools/test_ha.sh --live --toggle <id>     also toggle one entity, wait for the pushed change, restore it
#
# --live reads CONFIG_HA_URL / CONFIG_HA_TOKEN from secrets.defaults; the token is never printed.
# It needs a libcurl with WebSocket support: macOS's own libcurl has none, Homebrew's
# (`brew install curl`, 8.11 or later) does. cJSON comes from the managed component that any
# lcd_demo build downloads.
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
CFLAGS=(-std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -O1 -g -I"$HA" -I"$HA/include" -I"$CJSON")
SRCS=("$HA/ha_core.c" "$CJSON/cJSON.c" "$HA/test/host/test_ha_core.c")

if [ "${1:-}" = --live ]; then
    shift
    CURL_CONFIG=""
    for c in "$(brew --prefix curl 2>/dev/null || true)/bin/curl-config" /opt/homebrew/opt/curl/bin/curl-config \
             /usr/local/opt/curl/bin/curl-config "$(command -v curl-config || true)"; do
        if [ -x "$c" ] && "$c" --protocols | grep -qx WS; then CURL_CONFIG="$c"; break; fi
    done
    if [ -z "$CURL_CONFIG" ]; then
        echo "No libcurl with WebSocket support found: brew install curl (8.11 or later)" >&2
        exit 2
    fi
    LIBDIR="$("$CURL_CONFIG" --prefix)/lib"
    cc "${CFLAGS[@]}" -DHA_LIVE $("$CURL_CONFIG" --cflags) "${SRCS[@]}" "$HA/test/host/ha_live.c" \
        $("$CURL_CONFIG" --libs) -Wl,-rpath,"$LIBDIR" -o "$OUT/test_ha_live"
    exec "$OUT/test_ha_live" --live "$ROOT" "$@"
fi
cc "${CFLAGS[@]}" "${SRCS[@]}" -o "$OUT/test_ha_core"
"$OUT/test_ha_core" "$ROOT/ha_entities.example.json"

WS="$ROOT/lcd_demo/managed_components/espressif__esp_websocket_client/include"
if [ ! -f "$WS/esp_websocket_client.h" ]; then
    echo "WebSocket client header not found: build lcd_demo once to download it" >&2
    exit 2
fi
cc "${CFLAGS[@]}" -std=gnu11 -I"$HA/test/host/stubs" -I"$ROOT/components/wifi/include" -I"$WS" \
    -DHA_ENTITIES_EXAMPLE=1 '-DCONFIG_HA_URL="http://ha.test"' '-DCONFIG_HA_TOKEN="test-token"' \
    "$HA/homeassistant.c" "$HA/ha_core.c" "$CJSON/cJSON.c" "$HA/test/host/test_ha_reconnect.c" \
    -o "$OUT/test_ha_reconnect"
"$OUT/test_ha_reconnect" transport-loss
"$OUT/test_ha_reconnect" clean-close
