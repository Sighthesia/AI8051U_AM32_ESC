#!/usr/bin/env bash
# Transactionally build a named profile, preserve its HEX, then rebuild production.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
PROFILE_H="$REPO/app/Inc/esc_image_profile.h"
DEFAULT_A="$REPO/app/Objects/AM32_AI8051U.hex"
DEFAULT_B="$REPO/app/Objects/AM32_AI8051U_b.hex"
cd "$REPO"

profile_const() {
    case "$1" in
        production) echo PRODUCTION ;;
        service) echo SERVICE ;;
        bench) echo BENCH ;;
        full-bringup) echo FULL_BRINGUP ;;
        p17-bringup) echo P17_BRINGUP ;;
        power-bringup) echo POWER_BRINGUP ;;
        *) return 1 ;;
    esac
}

ALL_PROFILES="production service bench full-bringup p17-bringup power-bringup"
case "${1:-}" in
    --list|-l)
        for p in $ALL_PROFILES; do
            printf '  %-16s ESC_IMAGE_PROFILE_%s\n' "$p" "$(profile_const "$p")"
        done
        echo "  bench/full-bringup are console-only aliases; motor-test commands are unavailable; beacon/timing probes are unavailable."
        echo "  p17-bringup is an isolated P1.7/UART1 idle-level diagnostic; it cannot run the ESC."
        echo "  power-bringup is a UART-addressed, manually gated power-stage diagnostic; it cannot fly."
        exit 0 ;;
    -h|--help|help)
        echo "Usage: tools/build-profile.sh <profile> | --list"
        exit 0 ;;
esac

PROFILE="${1:-}"
if [ -z "$PROFILE" ]; then
    echo "Usage: tools/build-profile.sh <profile>" >&2
    exit 2
fi
CONST="$(profile_const "$PROFILE")" || {
    echo "Unknown profile '$PROFILE'; available: $ALL_PROFILES" >&2
    exit 2
}
SELECTOR_LINE="#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_$CONST"

python3 tools/verify-image-profile.py --quiet
if [ "$(grep -c '^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_[A-Z0-9_]*$' "$PROFILE_H")" != 1 ]; then
    echo "Expected exactly one profile selector line" >&2
    exit 2
fi

BACKUP="$(mktemp /tmp/opencode/am32-image-profile.XXXXXX)"
cp "$PROFILE_H" "$BACKUP"
DIRTY=0
PRODUCTION_VALID=0
PHASE=PREPARE
cleanup() {
    status=$?
    trap - EXIT INT TERM HUP
    if [ "$PRODUCTION_VALID" != 1 ]; then
        echo "Profile build interrupted/failed in phase $PHASE; removing default HEX files." >&2
    fi
    if [ "$PRODUCTION_VALID" != 1 ]; then
        rm -f "$DEFAULT_A" "$DEFAULT_B"
    fi
    if [ "$DIRTY" = 1 ] && [ "$PRODUCTION_VALID" != 1 ]; then
        cp "$BACKUP" "$PROFILE_H"
    fi
    rm -f "$BACKUP"
    exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP

set_selector() {
    local line="$1"
    sed -i "s|^#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_[A-Z0-9_]*\$|$line|" "$PROFILE_H"
    grep -qxF "$line" "$PROFILE_H"
}

run_build_app() {
    if [ -n "${AM32_PROFILE_TEST_BUILD_APP:-}" ]; then
        AM32_PROFILE_BUILD=1 "$AM32_PROFILE_TEST_BUILD_APP" "${BUILD_TARGETS:-all}"
    else
        AM32_PROFILE_BUILD=1 tools/build-app.sh "${BUILD_TARGETS:-all}"
    fi
}

# Once the selector is switched, default-path images are untrusted until the
# production rebuild completes; never leave a profile HEX available to bare flash.
rm -f "$DEFAULT_A" "$DEFAULT_B"
DIRTY=1
PHASE=PROFILE_BUILD
set_selector "$SELECTOR_LINE"
echo "==> Building profile $PROFILE"
run_build_app

OUT_DIR="$REPO/app/Objects/$PROFILE"
mkdir -p "$OUT_DIR"
if [ "$PROFILE" = production ]; then
    ARCHIVE_A="$OUT_DIR/AM32_AI8051U.hex"
    ARCHIVE_B="$OUT_DIR/AM32_AI8051U_b.hex"
else
    ARCHIVE_A="$OUT_DIR/AM32_AI8051U_$PROFILE.hex"
    ARCHIVE_B="$OUT_DIR/AM32_AI8051U_b_$PROFILE.hex"
fi
cp "$DEFAULT_A" "$ARCHIVE_A"
cp "$DEFAULT_B" "$ARCHIVE_B"
rm -f "$DEFAULT_A" "$DEFAULT_B"
PHASE=RESTORE_PRODUCTION
echo "==> Profile HEX copied to $OUT_DIR; default HEX removed"

set_selector '#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_PRODUCTION'
PHASE=PRODUCTION_BUILD
echo "==> Rebuilding production images"
run_build_app
PHASE=PRODUCTION_VALIDATE
test -f "$DEFAULT_A" && test -f "$DEFAULT_B"
python3 tools/verify-image-profile.py --quiet
PRODUCTION_VALID=1
DIRTY=0
PHASE=COMPLETE
rm -f "$BACKUP"

echo "Profile $PROFILE saved under app/Objects/$PROFILE/; production restored."
echo "Archive A: $ARCHIVE_A"
echo "Archive B: $ARCHIVE_B"
case "$PROFILE" in
    bench) echo "NOTE: bench is a console-only alias; motor-test commands are unavailable." ;;
    full-bringup) echo "NOTE: full-bringup is a console-only alias; LED beacon and timing probe are unavailable." ;;
esac
if [ "$PROFILE" != production ]; then
    echo "Diagnostic archive; flash explicitly with APP_HEX=<archive path>."
fi
