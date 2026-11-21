#!/usr/bin/env bash
# Cleans up the test environment: stops the daemons, removes the virtual interface
# and (optionally) the D-Bus configuration.
#
#   sudo ./scripts/cleanup_test.sh [IFACE] [--purge]
#     --purge   Also remove the installed D-Bus policy and whitelist files.
set -uo pipefail

IFACE="usb0"
PURGE=0
for arg in "$@"; do
    case "$arg" in
        --purge) PURGE=1 ;;
        *) IFACE="$arg" ;;
    esac
done

if [[ $EUID -ne 0 ]]; then
    echo "Must be run as root: sudo $0 $*" >&2
    exit 1
fi

echo "==> Stopping daemons (if running)"
systemctl stop auto-usb-manager.service auto-net-manager.service 2>/dev/null || true
pkill -TERM -x usb-manager-dae 2>/dev/null || true   # process names are truncated to 15 characters
pkill -TERM -x net-manager-dae 2>/dev/null || true

if ip link show "$IFACE" &>/dev/null; then
    if [[ "$(ip -d link show "$IFACE")" == *"dummy"* ]]; then
        echo "==> Deleting virtual interface $IFACE"
        ip link del "$IFACE"
    else
        echo "==> $IFACE is not a dummy interface - only flushing IPs and setting it DOWN"
        ip -4 addr flush dev "$IFACE"
        ip link set "$IFACE" down
    fi
else
    echo "==> Interface $IFACE does not exist"
fi

if [[ $PURGE -eq 1 ]]; then
    echo "==> Removing installed configuration"
    rm -f /etc/dbus-1/system.d/com.automotive.NetManager.conf
    rm -rf /etc/auto-usb-net
    systemctl reload dbus 2>/dev/null || true
fi

echo "Done."
