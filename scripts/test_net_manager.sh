#!/usr/bin/env bash
# Standalone net-manager test using busctl (net-manager must be running on the system bus).
#
#   sudo ./scripts/test_net_manager.sh [IFACE] [IP/CIDR]
set -uo pipefail

IFACE="${1:-usb0}"
CIDR="${2:-192.168.10.1/24}"
DEST=com.automotive.NetManager
OBJ=/com/automotive/NetManager
IFC=com.automotive.NetManager.Control
PASS=0; FAIL=0

check() {  # check "description" <expected value> <command...>
    local desc="$1" expect="$2"; shift 2
    local out; out=$("$@" 2>&1)
    if [[ "$out" == "$expect" ]]; then echo "[PASS] $desc"; PASS=$((PASS+1))
    else echo "[FAIL] $desc -> got '$out', expected '$expect'"; FAIL=$((FAIL+1)); fi
}

call() { busctl call "$DEST" "$OBJ" "$IFC" "$@"; }

busctl introspect "$DEST" "$OBJ" "$IFC" || { echo "Is net-manager running?"; exit 1; }

check "BringUpInterface($IFACE, $CIDR)" "b true" call BringUpInterface ss "$IFACE" "$CIDR"
check "$IFACE is UP" "yes" bash -c "ip -o link show $IFACE | grep -Eq '[<,]UP[,>]' && echo yes"
check "$IFACE has address $CIDR" "yes" bash -c "ip -o -4 addr show $IFACE | grep -q ' ${CIDR} ' && echo yes"
check "BringUpInterface again (idempotent)" "b true" call BringUpInterface ss "$IFACE" "$CIDR"
check "Invalid CIDR is rejected" "b false" call BringUpInterface ss "$IFACE" "192.168.10.1"
check "Interface outside the allowed list is rejected" "b false" call BringUpInterface ss "lo" "$CIDR"
check "BringDownInterface($IFACE)" "b true" call BringDownInterface s "$IFACE"
check "$IFACE has no IPv4 address left" "" bash -c "ip -o -4 addr show $IFACE"
check "$IFACE is DOWN" "yes" bash -c "ip -o link show $IFACE | grep -Eq '[<,]UP[,>]' || echo yes"

echo "Result: $PASS passed, $FAIL failed"
[[ $FAIL -eq 0 ]]
