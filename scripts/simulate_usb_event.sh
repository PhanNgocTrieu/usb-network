#!/usr/bin/env bash
# Simulates USB plug/unplug by asking the kernel to re-emit a uevent for a device
# that is actually present (e.g. the VMware/VirtualBox virtual mouse/tablet). The
# kernel sends a real "add"/"remove" uevent over NETLINK_KOBJECT_UEVENT, so
# usb-manager handles it exactly like a physical plug/unplug (the device is not
# actually disconnected).
#
#   ./scripts/simulate_usb_event.sh list
#   sudo ./scripts/simulate_usb_event.sh add|remove <BUS-PORT>     (e.g. 1-1)
set -euo pipefail

SYS=/sys/bus/usb/devices

list() {
    printf "%-10s %-10s %s\n" "BUS-PORT" "VID:PID" "DESCRIPTION"
    for d in "$SYS"/*; do
        [[ -f "$d/idVendor" ]] || continue
        local name vid pid desc
        name=$(basename "$d")
        vid=$(<"$d/idVendor"); pid=$(<"$d/idProduct")
        desc="$(cat "$d/manufacturer" 2>/dev/null || true) $(cat "$d/product" 2>/dev/null || true)"
        printf "%-10s %-10s %s\n" "$name" "$vid:$pid" "$desc"
    done
}

case "${1:-}" in
    list) list ;;
    add|remove)
        dev="${2:?Missing BUS-PORT, see: $0 list}"
        [[ -f "$SYS/$dev/idVendor" ]] || { echo "Device $dev not found" >&2; exit 1; }
        [[ $EUID -eq 0 ]] || { echo "Must be run as root" >&2; exit 1; }
        echo "$1" > "$SYS/$dev/uevent"
        echo "Emitted uevent '$1' for $dev ($(<"$SYS/$dev/idVendor"):$(<"$SYS/$dev/idProduct"))"
        ;;
    *)
        echo "Usage: $0 list | add <BUS-PORT> | remove <BUS-PORT>" >&2
        exit 1 ;;
esac
