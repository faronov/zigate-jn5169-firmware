#!/bin/sh
###############################################################################
# Host tests of the Hub NCP ABI: compiles the firmware's hub_ncp.c unchanged
# with the host C compiler, against the same SDK headers, defines and
# generated zps_gen.h/pdum_gen.h as the HUB_NCP=1 firmware build, and links
# it with tests/host/hub_ncp_host_test.c (fakes of the stack calls it makes).
#
# Needs the generated headers: run `HUB_NCP=1 sh scripts/build.sh all` first
# (CI does). The include/define flags are taken from `make -n` so they cannot
# drift from the firmware build.
###############################################################################
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
BUILD_DIR="$ROOT/app/Build/ZigbeeNodeControlBridge"
SRC_DIR="$ROOT/app/Source/ZigbeeNodeControlBridge"
CC=${CC:-cc}
OUT=${TMPDIR:-/tmp}/hub_ncp_host_test.$$

if [ ! -f "$SRC_DIR/zps_gen.h" ] || [ ! -f "$SRC_DIR/pdum_gen.h" ]; then
    echo "ERROR: generated zps_gen.h/pdum_gen.h missing; build HUB_NCP=1 first" >&2
    exit 2
fi

FLAGS=$(cd "$BUILD_DIR" && make -n -B hub_ncp.o \
    SDK_BASE_DIR="$ROOT" \
    TOOL_COMMON_BASE_DIR="${TOOLCHAIN_ROOT:-$HOME/toolchains}" \
    TOOLCHAIN_PATH="${TOOLCHAIN_PATH:-ba-elf-ba2}" \
    JENNIC_CHIP=JN5169 JENNIC_CHIP_FAMILY=JN516x NODE=COORDINATOR BAUD=115200 \
    GP_SUPPORT=1 LEGACY=1 R23_UPDATES=0 WWAH=0 OTA=0 TRACE=0 DEBUG=NONE \
    DISABLE_LTO=1 INSECURE_DEV_RAW_PDM=0 OCB_TYPED_SUPPORT=1 \
    OCB_KEY_EXPORT_RESTORE_EXPERIMENTAL=1 HUB_NCP=1 2>/dev/null \
    | grep -- '-c -o hub_ncp.o' \
    | tr ' ' '\n' | grep -E '^-[ID]' | tr '\n' ' ')

if [ -z "$FLAGS" ]; then
    echo "ERROR: could not extract the hub_ncp.o compile flags" >&2
    exit 2
fi

# The SDK's INLINE (jendefs.h) is `extern inline` when __GNUC__ < 5 (BA2 GCC
# 4.7, and clang, which reports 4) and plain `inline` for GCC >= 5. Either
# way the SDK's wrappers must stay inline-only, with no external definition
# per translation unit: GNU89 semantics for the first, the C99 default for
# the second. -fshort-enums: the firmware's enum ABI.
GNUC_MAJOR=$(echo __GNUC__ | "$CC" -E -P -x c - 2>/dev/null | tr -d ' \n')
if [ "${GNUC_MAJOR:-0}" -lt 5 ]; then
    INLINE_FLAG=-fgnu89-inline
else
    INLINE_FLAG=
fi

# shellcheck disable=SC2086
"$CC" -std=gnu99 $INLINE_FLAG -fshort-enums -O1 -g \
    -fno-stack-protector -D_FORTIFY_SOURCE=0 -w \
    $FLAGS -I"$SRC_DIR" \
    "$SRC_DIR/hub_ncp.c" "$ROOT/tests/host/hub_ncp_host_test.c" \
    -o "$OUT"
"$OUT"
status=$?
rm -f "$OUT"
[ $status -eq 0 ] || exit $status

# The serial link's receive state machine (SerialLink.c, HUB_NCP).
# shellcheck disable=SC2086
"$CC" -std=gnu99 $INLINE_FLAG -fshort-enums -O1 -g \
    -fno-stack-protector -D_FORTIFY_SOURCE=0 -w \
    $FLAGS -I"$SRC_DIR" \
    "$SRC_DIR/SerialLink.c" "$ROOT/tests/host/serial_link_host_test.c" \
    -o "$OUT"
"$OUT" || status=1
rm -f "$OUT"
[ $status -eq 0 ] || exit $status

# RF module variants: rf_module.c with NXP's own AHI_ModuleConfiguration.c,
# once per variant (docs/RF_MODULE_VARIANTS.md).
for variant in JN5169_M00_ETSI JN5169_M03_ETSI JN5169_M00_FCC JN5169_M03_FCC \
               JN5169_M06_FCC EBYTE_E75_ETSI EBYTE_E75_FCC ZHWG11LM_SKY66112; do
    # shellcheck disable=SC2086
    "$CC" -std=gnu99 $INLINE_FLAG -fshort-enums -O1 -g \
        -fno-stack-protector -D_FORTIFY_SOURCE=0 -w \
        $FLAGS -DRF_MODULE_$variant -I"$SRC_DIR" \
        "$SRC_DIR/rf_module.c" \
        "$ROOT/Components/HardwareAPI/Source/AHI_ModuleConfiguration.c" \
        "$ROOT/tests/host/rf_module_host_test.c" \
        -o "$OUT"
    "$OUT" || status=1
    rm -f "$OUT"
done
exit $status
