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
        *) return 1 ;;
    esac
}

ALL_PROFILES="production service bench full-bringup"
case "${1:-}" in
    --list|-l)
        for p in $ALL_PROFILES; do
            printf '  %-16s ESC_IMAGE_PROFILE_%s\n' "$p" "$(profile_const "$p")"
        done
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
RESTORED=0
cleanup() {
    status=$?
    trap - EXIT INT TERM HUP
    if [ "$DIRTY" = 1 ]; then
        rm -f "$DEFAULT_A" "$DEFAULT_B"
    fi
    if [ "$RESTORED" = 0 ]; then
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

# Once the selector is switched, default-path images are untrusted until the
# production rebuild completes; never leave a profile HEX available to bare flash.
rm -f "$DEFAULT_A" "$DEFAULT_B"
DIRTY=1
set_selector "$SELECTOR_LINE"
echo "==> Building profile $PROFILE"
AM32_PROFILE_BUILD=1 tools/build-app.sh

OUT_DIR="$REPO/app/Objects/$PROFILE"
mkdir -p "$OUT_DIR"
cp "$DEFAULT_A" "$OUT_DIR/AM32_AI8051U_$PROFILE.hex"
cp "$DEFAULT_B" "$OUT_DIR/AM32_AI8051U_b_$PROFILE.hex"
rm -f "$DEFAULT_A" "$DEFAULT_B"
echo "==> Profile HEX copied to $OUT_DIR; default HEX removed"

set_selector '#define ESC_IMAGE_PROFILE  ESC_IMAGE_PROFILE_PRODUCTION'
RESTORED=1
rm -f "$BACKUP"
echo "==> Rebuilding production images"
tools/build-app.sh
test -f "$DEFAULT_A" && test -f "$DEFAULT_B"
python3 tools/verify-image-profile.py --quiet
DIRTY=0

echo "Profile $PROFILE saved under app/Objects/$PROFILE/; production restored."
if [ "$PROFILE" != production ]; then
    echo "Flash explicitly with APP_HEX=app/Objects/$PROFILE/AM32_AI8051U_$PROFILE.hex"
fi
