#!/usr/bin/env bash
# Compatibility entry point; the main build script lives under scripts/.
#
# Usage: ./build.sh [device]
#   ./build.sh rg35xx-h      Anbernic RG35XX H
#   ./build.sh rg34xx-sp     Anbernic RG34XX-SP
#   ./build.sh tsp           TrimUI Smart Pro   (also: smart-pro)
#   ./build.sh brick         TrimUI Brick       (also: tsb)
#   ./build.sh tsps          TrimUI Smart Pro S (also: smart-pro-s)
# Any full device id (e.g. anbernic-rg35xx-h, trimui-brick) is passed through unchanged.
# Without an argument, the DEVICE environment variable is used (default: trimui-smart-pro).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ $# -gt 0 && "$1" != -* ]]; then
    case "$1" in
        rg35xx-h|rg35xxh)    DEVICE=anbernic-rg35xx-h ;;
        rg34xx-sp|rg34xxsp)  DEVICE=anbernic-rg34xx-sp ;;
        tsp|smart-pro)       DEVICE=trimui-smart-pro ;;
        tsps|smart-pro-s)    DEVICE=trimui-smart-pro-s ;;
        brick|tsb)           DEVICE=trimui-brick ;;
        *)                   DEVICE="$1" ;;
    esac
    export DEVICE
    shift
fi

exec bash "$ROOT/scripts/build.sh" "$@"
