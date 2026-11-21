#!/usr/bin/env bash
# Release build packaged for the target board (see docs/guide.md).
# Builds with prefix /usr, installs into a staging rootfs and packs it as a
# tarball to extract on the board with: tar -C / -xzf usb-net.tar.gz
#
#   ./scripts/build_release.sh                 # build + stage + pack
#   ./scripts/build_release.sh --clean         # delete build dir and rootfs first
#   ./scripts/build_release.sh -o out.tar.gz   # tarball name (default: usb-net.tar.gz)
#   ./scripts/build_release.sh --deploy root@192.168.1.50
#                                              # also scp the tarball to /tmp on the board
#
# Cross-compiling: source the board SDK first, the script uses its compiler:
#   source /opt/poky/<version>/environment-setup-<target>
#   ./scripts/build_release.sh
#
# Output: build-release/, rootfs/, usb-net.tar.gz (in the repository root)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build-release"
STAGE_DIR="$ROOT/rootfs"
OUTPUT="$ROOT/usb-net.tar.gz"
CLEAN=0
DEPLOY=""

usage() { sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --clean)     CLEAN=1 ;;
        -o|--output) [[ $# -ge 2 ]] || { echo "$1 needs a file name" >&2; exit 2; }
                     OUTPUT="$(realpath -m "$2")"; shift ;;
        --deploy)    [[ $# -ge 2 ]] || { echo "$1 needs user@host" >&2; exit 2; }
                     DEPLOY="$2"; shift ;;
        -h|--help)   usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
    shift
done

if [[ "$CLEAN" -eq 1 ]]; then
    echo "==> Removing $BUILD_DIR"
    rm -rf "$BUILD_DIR"
fi

if [[ -n "${OECORE_TARGET_SYSROOT:-}" ]]; then
    echo "==> Using SDK sysroot $OECORE_TARGET_SYSROOT"
fi

echo "==> Configure (Release, prefix /usr) -> $BUILD_DIR"
cmake -S "$ROOT" -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DBUILD_TESTING=OFF

echo "==> Build"
cmake --build "$BUILD_DIR" -j"$(nproc)"

# Always restage so files removed from the project do not linger in the tarball.
echo "==> Stage install -> $STAGE_DIR"
rm -rf "$STAGE_DIR"
DESTDIR="$STAGE_DIR" cmake --install "$BUILD_DIR" --strip >/dev/null

# Pack files only, no directory entries: extracting with "tar -C /" as root
# would otherwise overwrite the mode of /, /usr, /etc with the host's umask.
# Missing parent directories are created on the board with its own umask.
echo "==> Pack -> $OUTPUT"
(cd "$STAGE_DIR" && find . \( -type f -o -type l \) -print0 | sort -z \
    | tar --null --no-recursion -T - --owner=0 --group=0 --numeric-owner \
          --mode='go-w' -czf "$OUTPUT")

echo
echo "Contents:"
tar -tzf "$OUTPUT" | grep -v '/$' | sed 's|^\./|  /|'

echo
echo "Target requirements (check on the board, docs/guide.md step 1):"
if command -v file >/dev/null; then
    for bin in "$STAGE_DIR"/usr/sbin/*-daemon; do
        echo "  $(basename "$bin"): $(file -b "$bin" | cut -d, -f1-2)"
    done
fi
if command -v objdump >/dev/null; then
    syms="$(objdump -T "$STAGE_DIR"/usr/sbin/*-daemon 2>/dev/null || true)"
    glibc="$(grep -o 'GLIBC_[0-9.]*' <<<"$syms" | sort -uV | tail -1 || true)"
    glibcxx="$(grep -o 'GLIBCXX_[0-9.]*' <<<"$syms" | sort -uV | tail -1 || true)"
    echo "  needs ${glibc:-?}, ${glibcxx:-?}"
fi
if command -v readelf >/dev/null; then
    libs="$(readelf -d "$STAGE_DIR"/usr/sbin/*-daemon 2>/dev/null \
            | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p' | sort -u | tr '\n' ' ')"
    echo "  libs: $libs"
fi

if [[ -n "$DEPLOY" ]]; then
    echo
    echo "==> Copy to $DEPLOY:/tmp/"
    scp "$OUTPUT" "$DEPLOY:/tmp/"
fi

cat <<EOF

Install on the board:
  tar -C / -xzf /tmp/$(basename "$OUTPUT")
  systemctl reload dbus && systemctl daemon-reload
  systemctl enable --now auto-net-manager auto-usb-manager
EOF
