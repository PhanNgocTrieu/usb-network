#!/usr/bin/env bash
# End-to-end test of usb-manager + net-manager on a test machine or VM.
#
#   sudo ./scripts/e2e_test.sh [options]
#
# Options:
#   --build-dir DIR    Directory with the built daemons (default: ./build)
#   --device BUS-PORT  USB device used for plug/unplug simulation (default: auto)
#   --iface NAME       Test interface, a dummy interface is created (default: usb0)
#   --cidr CIDR        Address requested by usb-manager (default: 192.168.10.1/24)
#   --cycles N         Plug/unplug cycles in the stress test (default: 50)
#   --report FILE      Also write the results to FILE
#
# Plug/unplug is simulated by asking the kernel to re-emit "add"/"remove" uevents
# for a USB device that is present (the device stays connected). The USB network
# driver is simulated by creating/deleting a dummy interface. The machine's real
# network interfaces are not touched.
#
# Requirements: root, built daemons, D-Bus policy installed
# (sudo ./scripts/setup_virtual_env.sh), auto-*.service stopped.
set -uo pipefail

BUILD_DIR="./build"
DEVICE=""
IFACE="usb0"
CIDR="192.168.10.1/24"
CYCLES=50
REPORT=""

usage() { sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --device) DEVICE="$2"; shift 2 ;;
        --iface) IFACE="$2"; shift 2 ;;
        --cidr) CIDR="$2"; shift 2 ;;
        --cycles) CYCLES="$2"; shift 2 ;;
        --report) REPORT="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

NET_BIN="$BUILD_DIR/net-manager/net-manager-daemon"
USB_BIN="$BUILD_DIR/usb-manager/usb-manager-daemon"
SYS=/sys/bus/usb/devices
DEST=com.automotive.NetManager
OBJ=/com/automotive/NetManager
IFC=com.automotive.NetManager.Control
LOG_DIR="$(mktemp -d /tmp/auto-usb-net-e2e.XXXXXX)"
NET_LOG="$LOG_DIR/net-manager.log"
USB_LOG="$LOG_DIR/usb-manager.log"
MON_LOG="$LOG_DIR/dbus-monitor.log"
NET_PID=""; USB_PID=""; MON_PID=""
PASS=0; FAIL=0; SKIP=0
GROUP=(); OTHER_GROUP=()  # USB devices that may be unplugged virtually
STARTED=0                 # set once preflight checks passed; cleanup touches nothing before
RESULTS=()

# ----------------------------------------------------------------------------- helpers
die() { echo "ERROR: $*" >&2; exit 2; }

record() {  # record PASS|FAIL|SKIP ID "description" ["detail"]
    local status="$1" id="$2" desc="$3" detail="${4:-}"
    case "$status" in
        PASS) PASS=$((PASS + 1)) ;;
        FAIL) FAIL=$((FAIL + 1)) ;;
        SKIP) SKIP=$((SKIP + 1)) ;;
    esac
    local line
    line=$(printf "[%s] %-4s %s%s" "$status" "$id" "$desc" "${detail:+ - $detail}")
    echo "$line"
    RESULTS+=("$line")
}

# wait_for TIMEOUT_SEC command...  -> 0 as soon as the command succeeds
wait_for() {
    local timeout="$1"; shift
    local end=$((SECONDS + timeout))
    while (( SECONDS < end )); do
        "$@" && return 0
        sleep 0.1
    done
    "$@"
}

iface_exists() { ip link show "$IFACE" &>/dev/null; }
iface_up() { ip -o link show "$IFACE" 2>/dev/null | grep -Eq '[<,]UP[,>]'; }
iface_down() { iface_exists && ! iface_up; }
has_ip() { ip -o -4 addr show "$IFACE" 2>/dev/null | grep -q " ${CIDR} "; }
no_ipv4() { [[ -z "$(ip -o -4 addr show "$IFACE" 2>/dev/null)" ]]; }
link_ready() { iface_up && has_ip; }
link_cleared() { ! iface_exists || { iface_down && no_ipv4; }; }

mark() { wc -l < "$1"; }                       # current line count of a log
log_since() { tail -n +"$(( $2 + 1 ))" "$1"; } # log lines after a mark
log_has() { log_since "$1" "$2" | grep -qF -- "$3"; }  # log_has FILE MARK FIXED-STRING
wait_log() { wait_for "$1" log_has "$2" "$3" "$4"; }  # wait_log TIMEOUT FILE MARK PATTERN

plug() { local d; for d in "$@"; do echo add > "$SYS/$d/uevent"; done; }
unplug() { local d; for d in "$@"; do echo remove > "$SYS/$d/uevent"; done; }
dev_id() { echo "$(<"$SYS/$1/idVendor"):$(<"$SYS/$1/idProduct")"; }
devices_with_id() {  # devices_with_id VID:PID -> BUS-PORT list
    local d
    for d in "$SYS"/*; do
        [[ -f "$d/idVendor" ]] && [[ "$(dev_id "$(basename "$d")")" == "$1" ]] && basename "$d"
    done
}
# 0 = HID (preferred), 1 = other, 2 = mass storage (never picked automatically)
device_rank() {
    local classes; classes=$(cat "$SYS/$1"/*/bInterfaceClass 2>/dev/null | sort -u | tr '\n' ' ')
    if [[ "$classes" == *"08"* ]]; then echo 2; elif [[ "$classes" == *"03"* ]]; then echo 0; else echo 1; fi
}

create_iface() { iface_exists || ip link add "$IFACE" type dummy; }
delete_iface() { ! iface_exists || ip link del "$IFACE"; }
reset_iface() { create_iface; ip link set "$IFACE" down; ip -4 addr flush dev "$IFACE"; }

start_net() {
    "$NET_BIN" --allow-iface "$IFACE" >>"$NET_LOG" 2>&1 &
    NET_PID=$!
    wait_for 5 busctl status "$DEST" &>/dev/null
}
stop_net() {
    local rc=0
    if [[ -n "$NET_PID" ]]; then kill -TERM "$NET_PID" 2>/dev/null; wait "$NET_PID" 2>/dev/null; rc=$?; fi
    NET_PID=""
    return $rc
}
start_usb() {  # start_usb VID:PID...
    local args=()
    for id in "$@"; do args+=(--allow "$id"); done
    local m; m=$(mark "$USB_LOG")
    "$USB_BIN" --config /dev/null --iface "$IFACE" --ip "$CIDR" --iface-timeout 2 -v "${args[@]}" >>"$USB_LOG" 2>&1 &
    USB_PID=$!
    wait_log 5 "$USB_LOG" "$m" "usb-manager ready"
}
stop_usb() {
    local rc=0
    if [[ -n "$USB_PID" ]]; then kill -TERM "$USB_PID" 2>/dev/null; wait "$USB_PID" 2>/dev/null; rc=$?; fi
    USB_PID=""
    return $rc
}

fd_count() { ls "/proc/$1/fd" 2>/dev/null | wc -l; }
rss_kb() { awk '/VmRSS/ {print $2}' "/proc/$1/status" 2>/dev/null; }

cleanup() {
    stop_usb; stop_net
    [[ -n "$MON_PID" ]] && kill "$MON_PID" 2>/dev/null
    (( STARTED )) || return 0
    # Re-announce every device that was unplugged virtually.
    [[ ${#GROUP[@]} -gt 0 ]] && plug "${GROUP[@]}" 2>/dev/null
    [[ ${#OTHER_GROUP[@]} -gt 0 ]] && plug "${OTHER_GROUP[@]}" 2>/dev/null
    reset_iface 2>/dev/null
}
trap cleanup EXIT

# ----------------------------------------------------------------------------- preflight
[[ $EUID -eq 0 ]] || die "must be run as root: sudo $0"
[[ -x "$NET_BIN" && -x "$USB_BIN" ]] || die "daemons not found in $BUILD_DIR (build first, or use --build-dir)"
command -v busctl >/dev/null || die "busctl not found"
[[ "$CYCLES" =~ ^[0-9]+$ ]] || die "--cycles must be a number"
busctl status "$DEST" &>/dev/null && die "$DEST is already on the bus; stop it first (sudo systemctl stop auto-usb-manager auto-net-manager)"
pgrep -x usb-manager-dae >/dev/null && die "a usb-manager-daemon is already running; stop it first"
[[ -f /etc/dbus-1/system.d/com.automotive.NetManager.conf || -f /usr/share/dbus-1/system.d/com.automotive.NetManager.conf ]] \
    || die "D-Bus policy not installed (run: sudo ./scripts/setup_virtual_env.sh)"
if iface_exists && ! ip -d link show "$IFACE" | grep -q dummy; then
    die "$IFACE exists and is not a dummy interface; use --iface with a free name"
fi
modprobe dummy || die "cannot load the dummy module"

# Candidate devices: not a root hub (1d6b), not a hub (class 09), not mass storage.
candidates=()
for rank in 0 1; do
    for d in "$SYS"/*; do
        [[ -f "$d/idVendor" ]] || continue
        b=$(basename "$d")
        [[ "$(<"$d/idVendor")" == "1d6b" ]] && continue
        [[ "$(cat "$d/bDeviceClass" 2>/dev/null)" == "09" ]] && continue
        [[ "$(device_rank "$b")" == "$rank" ]] && candidates+=("$b")
    done
done
if [[ -z "$DEVICE" ]]; then
    [[ ${#candidates[@]} -gt 0 ]] || die "no usable USB device found (HID preferred, storage never auto-selected); connect one or pass --device"
    DEVICE="${candidates[0]}"
fi
[[ -f "$SYS/$DEVICE/idVendor" ]] || die "device $DEVICE not found"
DEV_ID=$(dev_id "$DEVICE")
# The whitelist matches VID:PID, so every device with that ID counts as "the device".
mapfile -t GROUP < <(devices_with_id "$DEV_ID")

# Optional devices with another VID:PID (non-whitelisted and multi-device tests).
OTHER=""
for c in "${candidates[@]}"; do
    if [[ "$(dev_id "$c")" != "$DEV_ID" ]]; then OTHER="$c"; break; fi
done
[[ -n "$OTHER" ]] && mapfile -t OTHER_GROUP < <(devices_with_id "$(dev_id "$OTHER")")
SIG_UP='string "CONNECTED"'
SIG_DOWN='string "DISCONNECTED"'

echo "==> Kernel $(uname -r), $(. /etc/os-release; echo "$PRETTY_NAME")"
echo "==> Test device(s) $DEV_ID: ${GROUP[*]}${OTHER:+; other device(s) $(dev_id "$OTHER"): ${OTHER_GROUP[*]}}"
echo "==> Interface: $IFACE, address: $CIDR, logs: $LOG_DIR"
echo

STARTED=1
reset_iface
: >"$NET_LOG"; : >"$USB_LOG"
dbus-monitor --system "type='signal',interface='$IFC'" >"$MON_LOG" 2>&1 &
MON_PID=$!
sleep 0.5

# ----------------------------------------------------------------------------- C: net-manager alone
start_net || die "net-manager did not start (see $NET_LOG)"
if "$(dirname "$0")/test_net_manager.sh" "$IFACE" "$CIDR" >"$LOG_DIR/test_net_manager.log" 2>&1; then
    record PASS C1 "net-manager busctl suite (scripts/test_net_manager.sh)"
else
    record FAIL C1 "net-manager busctl suite" "see $LOG_DIR/test_net_manager.log"
fi

out=$(setpriv --reuid=nobody --regid=nogroup --clear-groups busctl call "$DEST" "$OBJ" "$IFC" BringDownInterface s lo 2>&1)
if [[ "$out" == "b false" ]] && ip -o link show lo | grep -Eq '[<,]UP[,>]'; then
    record PASS S1 "unprivileged caller cannot bring down a non-allowed interface (lo)"
else
    record FAIL S1 "unprivileged caller cannot bring down a non-allowed interface" "got '$out'"
fi

out=$(busctl call "$DEST" "$OBJ" "$IFC" BringUpInterface ss "an-interface-name-too-long" "$CIDR" 2>&1)
[[ "$out" == "b false" ]] && record PASS S2 "over-long interface name rejected" || record FAIL S2 "over-long interface name rejected" "got '$out'"
kill -0 "$NET_PID" 2>/dev/null && record PASS S3 "net-manager still running after invalid requests" || record FAIL S3 "net-manager still running after invalid requests"
reset_iface

# ----------------------------------------------------------------------------- F: functional
m=$(mark "$MON_LOG")
start_usb "$DEV_ID" || die "usb-manager did not start (see $USB_LOG)"
wait_for 5 link_ready && record PASS F5 "coldplug: device present at start-up -> $IFACE UP with $CIDR" \
                      || record FAIL F5 "coldplug: device present at start-up" "$IFACE not configured"

m=$(mark "$MON_LOG")
unplug "${GROUP[@]}"
if wait_for 5 link_cleared && wait_log 3 "$MON_LOG" "$m" "$SIG_DOWN"; then
    record PASS F2 "unplug -> $IFACE DOWN, no IPv4, DISCONNECTED signal"
else
    record FAIL F2 "unplug -> DOWN + DISCONNECTED" "$(ip -br addr show "$IFACE" 2>&1)"
fi

m=$(mark "$MON_LOG")
plug "${GROUP[@]}"
if wait_for 5 link_ready && wait_log 3 "$MON_LOG" "$m" "$SIG_UP"; then
    record PASS F1 "plug -> $IFACE UP with $CIDR, CONNECTED signal"
else
    record FAIL F1 "plug -> UP + CONNECTED" "$(ip -br addr show "$IFACE" 2>&1)"
fi

if [[ -n "$OTHER" ]]; then
    um=$(mark "$USB_LOG"); nm=$(mark "$NET_LOG")
    unplug "${OTHER_GROUP[@]}"; plug "${OTHER_GROUP[@]}"
    if wait_log 3 "$USB_LOG" "$um" "NOT in whitelist" && sleep 0.5 && ! log_has "$NET_LOG" "$nm" "D-Bus" && link_ready; then
        record PASS F3 "non-whitelisted device $(dev_id "$OTHER") ignored, no D-Bus call"
    else
        record FAIL F3 "non-whitelisted device ignored" "see $USB_LOG"
    fi
else
    record SKIP F3 "non-whitelisted device ignored" "needs a second device with another VID:PID"
fi

# Real phone: the driver creates the interface after the USB device appears.
unplug "${GROUP[@]}"; wait_for 5 link_cleared
delete_iface
um=$(mark "$USB_LOG")
plug "${GROUP[@]}"
if wait_log 3 "$USB_LOG" "$um" "Waiting for interface $IFACE" && ! iface_exists; then
    if wait_log 4 "$USB_LOG" "$um" "has not appeared"; then
        record PASS P1 "device without interface -> waits, warns after --iface-timeout"
    else
        record FAIL P1 "device without interface -> timeout warning" "no warning in $USB_LOG"
    fi
    create_iface
    wait_for 5 link_ready && record PASS P2 "interface created after the device -> brought up" \
                          || record FAIL P2 "interface created after the device -> brought up" "$(ip -br addr show "$IFACE" 2>&1)"
else
    record FAIL P1 "device without interface -> waits" "see $USB_LOG"
    record SKIP P2 "interface created after the device" "P1 failed"
    create_iface
fi

# Phone switching USB configuration: interface deleted and re-created.
delete_iface; sleep 0.3; create_iface
wait_for 5 link_ready && record PASS P3 "interface re-created while plugged in -> brought up again" \
                      || record FAIL P3 "interface re-created while plugged in" "$(ip -br addr show "$IFACE" 2>&1)"

# Unplug where the driver deletes the interface first.
m=$(mark "$MON_LOG"); um=$(mark "$USB_LOG")
delete_iface; unplug "${GROUP[@]}"
if wait_log 5 "$USB_LOG" "$um" "BringDownInterface($IFACE) succeeded" && wait_log 3 "$MON_LOG" "$m" "$SIG_DOWN"; then
    record PASS P4 "interface deleted before USB removal -> BringDown succeeds, DISCONNECTED"
else
    record FAIL P4 "interface deleted before USB removal" "see $USB_LOG"
fi
create_iface; plug "${GROUP[@]}"; wait_for 5 link_ready

# Several allowed devices: the link stays up until the last one is removed.
FIRST=(); REST=(); RESTARTED=0
if [[ ${#GROUP[@]} -ge 2 ]]; then
    FIRST=("${GROUP[0]}"); REST=("${GROUP[@]:1}")
elif [[ -n "$OTHER" ]]; then
    stop_usb; start_usb "$DEV_ID" "$(dev_id "$OTHER")"; RESTARTED=1
    wait_for 5 link_ready
    FIRST=("${GROUP[@]}"); REST=("${OTHER_GROUP[@]}")
fi
if [[ ${#FIRST[@]} -gt 0 ]]; then
    unplug "${FIRST[@]}"; sleep 1
    if link_ready; then
        unplug "${REST[@]}"
        wait_for 5 link_cleared && record PASS F4 "several allowed devices: up after first unplug, down after last" \
                                || record FAIL F4 "several allowed devices: down after last unplug"
    else
        record FAIL F4 "several allowed devices: stays up after first unplug"
    fi
    plug "${FIRST[@]}" "${REST[@]}"; wait_for 5 link_ready
    if (( RESTARTED )); then stop_usb; start_usb "$DEV_ID"; wait_for 5 link_ready; fi
else
    record SKIP F4 "several allowed devices" "needs a second USB device"
fi

# net-manager not running when the device is plugged in.
unplug "${GROUP[@]}"; wait_for 5 link_cleared
stop_net
um=$(mark "$USB_LOG")
plug "${GROUP[@]}"
wait_log 5 "$USB_LOG" "$um" "BringUpInterface($IFACE) failed"
start_net
wait_for 5 link_ready && record PASS F6 "net-manager started after the plug -> link brought up automatically" \
                      || record FAIL F6 "net-manager started after the plug" "$(ip -br addr show "$IFACE" 2>&1)"

# net-manager restart while plugged in (address flushed meanwhile).
stop_net
ip -4 addr flush dev "$IFACE"
start_net
wait_for 5 link_ready && record PASS F7 "net-manager restarted while plugged in -> configuration restored" \
                      || record FAIL F7 "net-manager restarted while plugged in"

# usb-manager restart while plugged in.
stop_usb; reset_iface
start_usb "$DEV_ID"
wait_for 5 link_ready && record PASS F8 "usb-manager restarted while plugged in -> coldplug brings link up" \
                      || record FAIL F8 "usb-manager restarted while plugged in"

# ----------------------------------------------------------------------------- R: robustness
if (( CYCLES > 0 )); then
    fd_usb0=$(fd_count "$USB_PID"); fd_net0=$(fd_count "$NET_PID")
    rss_usb0=$(rss_kb "$USB_PID"); rss_net0=$(rss_kb "$NET_PID")
    for ((i = 1; i <= CYCLES; i++)); do
        unplug "${GROUP[@]}"; sleep 0.2
        plug "${GROUP[@]}"; sleep 0.2
    done
    if wait_for 10 link_ready; then
        record PASS R1 "$CYCLES plug/unplug cycles -> final state UP with $CIDR"
    else
        record FAIL R1 "$CYCLES plug/unplug cycles -> final state" "$(ip -br addr show "$IFACE" 2>&1)"
    fi
    fd_usb1=$(fd_count "$USB_PID"); fd_net1=$(fd_count "$NET_PID")
    rss_usb1=$(rss_kb "$USB_PID"); rss_net1=$(rss_kb "$NET_PID")
    detail="fds usb $fd_usb0->$fd_usb1, net $fd_net0->$fd_net1; RSS usb ${rss_usb0}->${rss_usb1} kB, net ${rss_net0}->${rss_net1} kB"
    if (( fd_usb1 <= fd_usb0 && fd_net1 <= fd_net0 )); then
        record PASS R2 "no file descriptor leak" "$detail"
    else
        record FAIL R2 "no file descriptor leak" "$detail"
    fi
    kill -0 "$USB_PID" 2>/dev/null && kill -0 "$NET_PID" 2>/dev/null \
        && record PASS R3 "both daemons alive after the stress test" \
        || record FAIL R3 "both daemons alive after the stress test"
else
    record SKIP R1 "plug/unplug stress test" "--cycles 0"
fi

# Clean shutdown.
stop_usb; rc_usb=$?
kill -TERM "$NET_PID" 2>/dev/null; wait "$NET_PID"; rc_net=$?; NET_PID=""
(( rc_usb == 0 && rc_net == 0 )) && record PASS R4 "clean exit on SIGTERM (exit code 0)" \
                                  || record FAIL R4 "clean exit on SIGTERM" "usb=$rc_usb net=$rc_net"

# ----------------------------------------------------------------------------- summary
echo
echo "Result: $PASS passed, $FAIL failed, $SKIP skipped (logs: $LOG_DIR)"
if [[ -n "$REPORT" ]]; then
    {
        echo "# E2E test report"
        echo
        echo "- Date: $(date -Iseconds)"
        echo "- Host: $(uname -n), kernel $(uname -r), $(. /etc/os-release; echo "$PRETTY_NAME")"
        echo "- Binaries: $NET_BIN, $USB_BIN"
        echo "- Test device: $DEVICE ($DEV_ID), interface $IFACE, address $CIDR, cycles $CYCLES"
        echo "- Result: **$PASS passed, $FAIL failed, $SKIP skipped**"
        echo
        echo '```text'
        printf '%s\n' "${RESULTS[@]}"
        echo '```'
    } >"$REPORT"
    echo "Report written to $REPORT"
fi
(( FAIL == 0 ))
