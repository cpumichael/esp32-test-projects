#!/usr/bin/env bash
# Build/flash an app for a board profile with a per-board build dir and sdkconfig.
#
#   ./idf.sh <board> <app> <idf.py args...>   e.g. ./idf.sh xiao_esp32c6 hello_world build flash monitor -p /dev/cu.usbmodem1101
#   ./idf.sh all build [board...]             build every app for every (or the given) board, print a matrix
#   ./idf.sh list                             list boards and apps
#   LCD_FRAMEBUFFER=1 ./idf.sh fnk0104b lcd_demo build   enable the PSRAM framebuffer demo
#
# Runs: idf.py -C <app> -B <app>/build-<board> -DBOARD=<board> -DIDF_TARGET=<board target> -DSDKCONFIG=<app>/sdkconfig.<board>
#
# Boards are directories under boards/; apps are directories whose CMakeLists.txt includes cmake/app.cmake.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"

boards() { (cd boards && ls -d */ | tr -d /); }

# idf.py picks the chip before CMake runs (from <app>/sdkconfig or the default esp32),
# so the board's target and per-board sdkconfig must be passed explicitly.
board_target() { sed -n 's/^CONFIG_IDF_TARGET="\(.*\)"$/\1/p' "boards/$1/board.defaults"; }
idf_for() {  # idf_for <board> <app> <idf.py args...>
    local b="$1" a="$2"; shift 2
    local suffix= outputs= feature
    local options=()
    if [ "$a" = pir ]; then
        local requested="${PIR_OUTPUTS-led,httpd,oled}"
        local valid='^(none|(led|httpd|oled|zigbee)(,(led|httpd|oled|zigbee))*)$'
        if [[ ! $requested =~ $valid ]]; then
            echo "Invalid PIR_OUTPUTS '$requested'. Use a comma-separated list of led,httpd,oled,zigbee or none." >&2
            return 2
        fi
        for feature in led httpd oled zigbee; do
            if [[ ",$requested," == *",$feature,"* ]]; then
                outputs="${outputs:+$outputs,}$feature"
            fi
        done
        outputs="${outputs:-none}"
        if [ "$outputs" != led,httpd,oled ]; then
            suffix="-${outputs//,/-}"
        fi
    elif [ "$a" = lcd_demo ] && [ "${LCD_FRAMEBUFFER:-0}" = 1 ]; then
        if [ "$b" != fnk0104b ]; then
            echo "LCD_FRAMEBUFFER=1 requires the fnk0104b board profile." >&2
            return 2
        fi
        suffix=-framebuffer
        options+=(-DLCD_DEMO_FRAMEBUFFER=ON)
    fi
    PIR_OUTPUTS="$outputs" idf.py -C "$a" -B "$a/build-$b$suffix" -DBOARD="$b" -DIDF_TARGET="$(board_target "$b")" \
        -DSDKCONFIG="$ROOT/$a/sdkconfig.$b$suffix" ${options[@]+"${options[@]}"} "$@"
}
apps() { grep -l 'cmake/app.cmake' */CMakeLists.txt 2>/dev/null | xargs -n1 dirname; }

usage() {
    sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
    echo; echo "Boards: $(boards | tr '\n' ' ')"; echo "Apps:   $(apps | tr '\n' ' ')"
    exit "${1:-1}"
}

command -v idf.py >/dev/null || { echo "idf.py not found: load the ESP-IDF environment first" >&2; exit 1; }

[ $# -ge 1 ] || usage
case "$1" in
    -h|--help|help) usage 0 ;;
    list) echo "Boards: $(boards | tr '\n' ' ')"; echo "Apps:   $(apps | tr '\n' ' ')"; exit 0 ;;
    all)
        [ "${2:-}" = build ] || { echo "usage: ./idf.sh all build [board...]" >&2; exit 1; }
        shift 2
        sel_boards="${*:-$(boards)}"
        logdir="${TMPDIR:-/tmp}/idf-sh-logs"; mkdir -p "$logdir"
        failed=0
        printf '%-14s' app; for b in $sel_boards; do printf '%-10s' "$b"; done; echo
        for a in $(apps); do
            printf '%-14s' "$a"
            for b in $sel_boards; do
                log="$logdir/$a-$b.log"
                if idf_for "$b" "$a" build >"$log" 2>&1; then
                    printf '%-10s' ok
                else
                    printf '%-10s' FAIL; failed=1
                fi
            done
            echo
        done
        [ $failed = 0 ] || echo "Some builds failed; logs in $logdir/<app>-<board>.log"
        exit $failed ;;
esac

[ $# -ge 3 ] || usage
board="$1"; app="$2"; shift 2
[ -f "boards/$board/board.defaults" ] || { echo "Unknown board '$board'. Boards: $(boards | tr '\n' ' ')" >&2; exit 1; }
[ -f "$app/CMakeLists.txt" ] || { echo "Unknown app '$app'. Apps: $(apps | tr '\n' ' ')" >&2; exit 1; }
idf_for "$board" "$app" "$@"
