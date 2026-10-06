#!/usr/bin/env bash
# Legacy wrapper. The current bench profile is only a service-console alias;
# runtime configuration and motor-test commands are not implemented.
set -euo pipefail

REPO="$(cd "$(dirname "$0")/.." && pwd)"
"$REPO/tools/build-profile.sh" bench
echo "NOTE: this alias does not provide runtime configuration or motor-test commands."
