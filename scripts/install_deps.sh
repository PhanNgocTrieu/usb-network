#!/usr/bin/env bash
# Installs the packages needed to build, run and debug usb-manager / net-manager
# on Ubuntu/Debian (22.04, 24.04 and newer).
#
#   ./scripts/install_deps.sh            # build + runtime packages
#   ./scripts/install_deps.sh --dev      # also debug/test tools (valgrind, gdb, doxygen, ...)
#   ./scripts/install_deps.sh --dry-run  # only show what would be installed
#
# Packages that are already installed are skipped. The script uses sudo when
# it is not run as root.
set -euo pipefail

# Needed to build the project (see docs/development.md).
BUILD_PKGS=(
    build-essential    # g++ (C++17), make
    cmake              # build system (>= 3.16)
    pkg-config         # locates libsystemd
    libsystemd-dev     # sd-event, sd-bus, sd-daemon headers
    libsdbus-c++-dev   # sdbus-c++ D-Bus library
)

# Needed to run and test the daemons.
RUNTIME_PKGS=(
    iproute2           # ip link / ip addr (setup + test scripts)
    dbus               # D-Bus daemon and policy directory
    systemd            # busctl, systemctl
    kmod               # modprobe dummy
)

# Optional debug / documentation tools (--dev).
DEV_PKGS=(
    gdb
    valgrind
    doxygen            # cmake --build build --target doc
    dbus-x11           # dbus-launch for session-bus tests
    libmnl-dev         # netlink helper library; not required by the code
)

usage() {
    sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'
}

WITH_DEV=0
DRY_RUN=0
for arg in "$@"; do
    case "$arg" in
        --dev) WITH_DEV=1 ;;
        --dry-run|-n) DRY_RUN=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $arg" >&2; usage >&2; exit 1 ;;
    esac
done

if ! command -v apt-get >/dev/null 2>&1; then
    echo "This script supports Debian/Ubuntu (apt-get) only." >&2
    echo "Install the equivalent of: ${BUILD_PKGS[*]}" >&2
    exit 1
fi

if [[ -r /etc/os-release ]]; then
    # shellcheck disable=SC1091
    . /etc/os-release
    echo "==> Detected: ${PRETTY_NAME:-unknown}"
fi

wanted=("${BUILD_PKGS[@]}" "${RUNTIME_PKGS[@]}")
[[ $WITH_DEV -eq 1 ]] && wanted+=("${DEV_PKGS[@]}")

is_installed() {
    [[ "$(dpkg-query -W -f='${Status}' "$1" 2>/dev/null)" == "install ok installed" ]]
}

missing=()
for pkg in "${wanted[@]}"; do
    if is_installed "$pkg"; then
        printf "    %-18s already installed\n" "$pkg"
    else
        printf "    %-18s MISSING\n" "$pkg"
        missing+=("$pkg")
    fi
done

if [[ ${#missing[@]} -eq 0 ]]; then
    echo "==> All required packages are installed."
    exit 0
fi

SUDO=()
if [[ $EUID -ne 0 ]]; then
    if ! command -v sudo >/dev/null 2>&1; then
        echo "Not root and sudo is not available; run this script as root." >&2
        exit 1
    fi
    SUDO=(sudo)
fi

echo "==> Will install: ${missing[*]}"
if [[ $DRY_RUN -eq 1 ]]; then
    echo "    (dry run) ${SUDO[*]} apt-get install -y ${missing[*]}"
    exit 0
fi

print_clock_hint() {
    cat >&2 <<'EOF'

    The system clock looks wrong (apt says the repository metadata is "not valid yet").
    Fix the time, then run this script again:
      sudo timedatectl set-ntp true && sudo systemctl restart systemd-timesyncd
      timedatectl                       # wait for "System clock synchronized: yes"
    Without NTP access, set it from an HTTPS server:
      sudo date -s "$(curl -sI https://ubuntu.com | sed -n 's/^[Dd]ate: //p')"
    In VMware/VirtualBox also enable "Synchronize guest time with host".

EOF
}

# A failed update (e.g. clock skew, one unreachable mirror) is not fatal: the
# packages may still be installable from the lists that did update.
update_log=$(mktemp)
trap 'rm -f "$update_log"' EXIT
if ! "${SUDO[@]}" apt-get update 2>&1 | tee "$update_log" || grep -q '^E:' "$update_log"; then
    echo "==> WARNING: apt-get update reported errors; trying to install anyway." >&2
    grep -q 'not valid yet' "$update_log" && print_clock_hint
fi

if ! "${SUDO[@]}" apt-get install -y "${missing[@]}"; then
    echo "==> apt-get install failed." >&2
    grep -q 'not valid yet' "$update_log" && print_clock_hint
    exit 1
fi

# Final check: make sure the libraries CMake needs are really there.
fail=0
for pkg in "${BUILD_PKGS[@]}"; do
    is_installed "$pkg" || { echo "Failed to install $pkg" >&2; fail=1; }
done
[[ $fail -eq 0 ]] || exit 1

echo
echo "==> Done. Build the project with:"
echo "    cmake -S . -B build && cmake --build build -j\$(nproc)"
