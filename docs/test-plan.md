# Test plan and release checklist

This plan defines what must pass before a version is released to production. Tests
are grouped in four levels; run them in order, a level is only meaningful once the
previous one passes.

| Level | Where | How | Automated |
| :--- | :--- | :--- | :--- |
| 1. Unit | Build machine | `ctest --test-dir build` | Yes |
| 2. Component + end-to-end | Test PC / VM, root | `sudo ./scripts/e2e_test.sh` | Yes |
| 3. Robustness | Test PC / VM, root | `e2e_test.sh --cycles N`, ASan build, valgrind | Partly |
| 4. Target | Head unit with real phones | Manual procedure below | No |

## Level 1 - Unit tests

```bash
cmake -S . -B build && cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

Covers uevent parsing (USB and network events, renames), whitelist rules and files,
`DeviceTracker`, `LinkController` (phone, mode switch, unplug and restart scenarios),
CIDR parsing and the sysfs scan. **Pass:** all checks pass.

## Level 2 - Component and end-to-end tests

Preparation (once per machine):

```bash
sudo ./scripts/setup_virtual_env.sh                  # D-Bus policy, dummy usb0, whitelist
sudo systemctl stop auto-usb-manager auto-net-manager 2>/dev/null   # if installed
```

Run:

```bash
sudo ./scripts/e2e_test.sh --report e2e-report.md
```

The script starts both daemons itself, simulates plug/unplug by asking the kernel to
re-emit uevents for a USB device that is present (a HID device is chosen
automatically; mass storage is never chosen automatically), and simulates the USB
network driver by creating/deleting a dummy interface. It needs at least one non-hub
USB device; a second device with another VID:PID enables F3 and, if no two devices
share an ID, F4.

| ID | Test | Expected result |
| :--- | :--- | :--- |
| C1 | `scripts/test_net_manager.sh`: bring-up, idempotency, invalid CIDR, non-allowed interface, bring-down | All 9 checks pass |
| S1 | Unprivileged user calls `BringDownInterface("lo")` | `false`, `lo` stays UP |
| S2 | Interface name longer than 15 characters | `false` |
| S3 | net-manager after invalid requests | Still running |
| F5 | Device present when usb-manager starts (coldplug) | `usb0` UP with the address |
| F2 | Unplug | `usb0` DOWN, no IPv4, `DISCONNECTED` signal |
| F1 | Plug | `usb0` UP with the address, `CONNECTED` signal |
| F3 | Plug a device that is not in the whitelist | Ignored, no D-Bus call |
| P1 | Device plugged, interface missing | "Waiting for interface", warning after `--iface-timeout` |
| P2 | Interface created after the device | Brought up |
| P3 | Interface deleted and re-created while plugged (phone mode switch) | Brought up again |
| P4 | Interface deleted before the USB removal (driver order on unplug) | `BringDownInterface` succeeds, `DISCONNECTED` emitted |
| F4 | Several allowed devices, unplug one then the rest | Up after the first unplug, down after the last |
| F6 | net-manager started after the plug | Link brought up automatically |
| F7 | net-manager restarted while plugged (address flushed meanwhile) | Configuration restored |
| F8 | usb-manager restarted while plugged | Coldplug brings the link up |
| R1 | `--cycles` plug/unplug cycles (default 50) | Final state UP with the address |
| R2 | File descriptors before/after R1 | No growth |
| R3 | Daemons after R1 | Both alive |
| R4 | SIGTERM | Both exit with code 0 |

**Pass:** no FAIL. A SKIP is acceptable only for F3/F4 when the machine lacks a second
device; run those on another machine before a release.

Logs of each run are kept in `/tmp/auto-usb-net-e2e.*` (daemon logs, D-Bus monitor,
`test_net_manager.sh` output).

## Level 3 - Robustness

| ID | Procedure | Pass criterion |
| :--- | :--- | :--- |
| R5 | `sudo ./scripts/e2e_test.sh --cycles 1000` | No FAIL; fd count stable |
| R6 | Build with `-DENABLE_ASAN=ON`, run `e2e_test.sh --build-dir build-asan --cycles 200` | No FAIL, and no `AddressSanitizer`/`LeakSanitizer`/`runtime error` in the daemon logs |
| R7 | `sudo valgrind --leak-check=full --track-fds=yes ./build/usb-manager/usb-manager-daemon --allow <VID:PID>` during 100 simulated cycles, stop with Ctrl+C | "definitely lost: 0 bytes", no open fds besides stdio |
| R8 | uevent storm: `for i in $(seq 20); do sudo udevadm trigger --subsystem-match=usb --action=change; done` while running | Daemons alive; state still correct (`ENOBUFS` resync allowed) |
| R9 | Installed services: `sudo kill -9 $(pidof net-manager-daemon)` and the same for usb-manager | systemd restarts them within ~1 s; link restored |
| R10 | `systemd-analyze security auto-net-manager.service` and `auto-usb-manager.service` | Exposure level reviewed and recorded |

## Level 4 - Target board with real phones

Prerequisites: release build installed on the target image, services enabled,
whitelist containing only the supported vendors, interface name verified and pinned
(see [configuration.md](configuration.md#usb-manager-daemon)).

For **each supported phone model** (record model, OS version, cable):

| ID | Procedure | Pass criterion |
| :--- | :--- | :--- |
| T1 | Plug the phone with the projection stack in its normal flow | `usb0` UP with the address; `ping` to the phone's address works |
| T2 | Measure time from the USB `add` to `NetworkStateChanged CONNECTED` (`journalctl -o short-precise`) | Below the agreed limit (e.g. 500 ms after the interface appears) |
| T3 | Unplug | `DISCONNECTED` within 1 s; no address left |
| T4 | 50 plug/unplug cycles by hand or with a USB switch | Every cycle correct |
| T5 | Unplug in the middle of the bring-up (within 1 s of plugging) | Final state DOWN; next plug works |
| T6 | Cold boot with the phone already plugged in | Link up after boot without replugging |
| T7 | Restart each service while the phone is connected | Link restored |
| T8 | Plug an unsupported device (USB stick, other phone vendor) | Ignored |
| T9 | 24-72 h soak with periodic plug/unplug | No restart, stable memory (`ps -o rss`) and fd count |

## Release checklist

- [ ] Version/tag chosen; `CMakeLists.txt` project version updated
- [ ] Clean build without warnings (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion`) on every supported sdbus-c++ major version (1.x, 2.x)
- [ ] Level 1: all unit tests pass
- [ ] Level 2: `e2e_test.sh` report with no FAIL attached to the release
- [ ] Level 3: R5-R10 done, results recorded
- [ ] Level 4: T1-T9 done for every supported phone model, results recorded
- [ ] D-Bus XML unchanged, or changes reviewed against the [compatibility rules](dbus-api.md#compatibility-rules)
- [ ] Whitelist reviewed (only supported vendors, no test entries)
- [ ] systemd units reviewed (options, `--allow-iface` matches `--iface`)
- [ ] Documentation updated (README, docs/)
- [ ] Known limitations reviewed and accepted by the integration team

## Test report template

```text
Version:            <tag / commit>
Date / tester:      <date> / <name>
Target:             <board, image version, kernel>
sdbus-c++ / systemd: <versions>

Level 1:  <N>/<N> checks passed
Level 2:  <attach e2e-report.md>
Level 3:  R5 <ok/nok>  R6 <ok/nok>  R7 <ok/nok>  R8 <ok/nok>  R9 <ok/nok>  R10 <score>
Level 4:  <phone model, OS> : T1..T9 <ok/nok, measured T2 time>
Open issues:        <list>
Decision:           <release / no release>
```
