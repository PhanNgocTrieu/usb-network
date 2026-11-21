#!/usr/bin/env bash
# Debug build for development on the host: debug info, no optimisation,
# unit tests built and run.
#
#   ./scripts/build_debug.sh            # configure + build + run unit tests
#   ./scripts/build_debug.sh --asan     # same, with AddressSanitizer + UBSan
#   ./scripts/build_debug.sh --clean    # delete the build directory first
#   ./scripts/build_debug.sh --no-test  # build only, skip ctest
#
# Output: build-debug/ (build-debug-asan/ with --asan)
#   build-debug/usb-manager/usb-manager-daemon
#   build-debug/net-manager/net-manager-daemon
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ASAN=OFF
CLEAN=0
RUN_TESTS=1

usage() { sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --asan)    ASAN=ON ;;
        --clean)   CLEAN=1 ;;
        --no-test) RUN_TESTS=0 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

BUILD_DIR="$ROOT/build-debug"
[[ "$ASAN" == ON ]] && BUILD_DIR="$ROOT/build-debug-asan"

if [[ "$CLEAN" -eq 1 ]]; then
    echo "==> Removing $BUILD_DIR"
    rm -rf "$BUILD_DIR"
fi

echo "==> Configure (Debug, ASAN=$ASAN) -> $BUILD_DIR"
cmake -S "$ROOT" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DBUILD_TESTING=ON \
    -DENABLE_ASAN="$ASAN" \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON

echo "==> Build"
cmake --build "$BUILD_DIR" -j"$(nproc)"

if [[ "$RUN_TESTS" -eq 1 ]]; then
    echo "==> Unit tests"
    ctest --test-dir "$BUILD_DIR" --output-on-failure
fi

cat <<EOF

Done. Binaries:
  $BUILD_DIR/net-manager/net-manager-daemon
  $BUILD_DIR/usb-manager/usb-manager-daemon

Run manually (see README "Quick start"):
  sudo $BUILD_DIR/net-manager/net-manager-daemon
  $BUILD_DIR/usb-manager/usb-manager-daemon --allow <VID:PID> -v
EOF
