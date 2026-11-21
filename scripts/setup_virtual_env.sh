#!/usr/bin/env bash
# Creates the virtual usb0 interface (dummy module) and installs the D-Bus policy
# so usb-manager / net-manager can be tested in a VM without a real board.
#
#   sudo ./scripts/setup_virtual_env.sh [IFACE]
set -euo pipefail

IFACE="${1:-usb0}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
DBUS_CONF_SRC="$PROJECT_DIR/dbus-interfaces/com.automotive.NetManager.conf"
DBUS_CONF_DST="/etc/dbus-1/system.d/com.automotive.NetManager.conf"
WHITELIST_SRC="$PROJECT_DIR/config/usb-whitelist.conf"
WHITELIST_DST="/etc/auto-usb-net/usb-whitelist.conf"

if [[ $EUID -ne 0 ]]; then
    echo "Must be run as root: sudo $0 $*" >&2
    exit 1
fi

echo "==> Loading the dummy module"
modprobe dummy

if ip link show "$IFACE" &>/dev/null; then
    echo "==> Interface $IFACE already exists, keeping it"
else
    echo "==> Creating virtual interface $IFACE (type dummy)"
    ip link add "$IFACE" type dummy
fi
ip link set "$IFACE" down
ip -4 addr flush dev "$IFACE"

echo "==> Installing D-Bus policy: $DBUS_CONF_DST"
install -D -m 0644 "$DBUS_CONF_SRC" "$DBUS_CONF_DST"
if systemctl is-active --quiet dbus; then
    systemctl reload dbus
else
    echo "    (dbus is not managed by systemd - reload dbus-daemon manually)"
fi

if [[ ! -f "$WHITELIST_DST" ]]; then
    echo "==> Installing default whitelist: $WHITELIST_DST"
    install -D -m 0644 "$WHITELIST_SRC" "$WHITELIST_DST"
fi

echo
ip link show "$IFACE"
echo
echo "Done. Try:"
echo "  sudo ./build/net-manager/net-manager-daemon"
echo "  sudo ./build/usb-manager/usb-manager-daemon --allow VID:PID   # or --allow-all"
