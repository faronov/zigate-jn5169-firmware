#!/bin/sh
###############################################################################
# A variant switch without `clean` must give the same image as a clean build
# of that variant (the Makefile's configuration stamp): builds variant A,
# then B over it, then B clean, and compares the two B images.
#
#   sh scripts/check-incremental.sh [A_RF_MODULE] [B_RF_MODULE]
#
# Both with HUB_NCP=1; defaults JN5169_M00_ETSI then ZHWG11LM_SKY66112.
###############################################################################
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
A=${1:-JN5169_M00_ETSI}
B=${2:-ZHWG11LM_SKY66112}
BIN="$ROOT/app/Build/ZigbeeNodeControlBridge/ZigbeeNodeControlBridge_JN5169_GP_Proxy_COORDINATOR_115200.bin"

build() {
    HUB_NCP=1 RF_MODULE="$1" sh "$ROOT/scripts/build.sh" all > /dev/null 2>&1 || {
        echo "ERROR: build of $1 failed" >&2
        exit 1
    }
    sha256sum "$BIN" | cut -d' ' -f1
}

sh "$ROOT/scripts/build.sh" clean > /dev/null 2>&1
build "$A" > /dev/null
over=$(build "$B")
sh "$ROOT/scripts/build.sh" clean > /dev/null 2>&1
clean=$(build "$B")
echo "$B over $A: $over"
echo "$B clean:   $clean"
if [ "$over" != "$clean" ]; then
    echo "ERROR: switching RF_MODULE without clean gave another image" >&2
    exit 1
fi
