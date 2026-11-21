# Development and testing

How to build the project, run the tests and exercise the full flow on a workstation
or a virtual machine without target hardware.

## Prerequisites

Ubuntu 22.04, 24.04 or newer (other Debian-based distributions should work).
Install the dependencies with:

```bash
./scripts/install_deps.sh            # build + runtime packages
./scripts/install_deps.sh --dev      # also gdb, valgrind, doxygen, dbus-x11
./scripts/install_deps.sh --dry-run  # list missing packages only
```

The script only installs missing packages: `build-essential`, `cmake`, `pkg-config`,
`libsystemd-dev`, `libsdbus-c++-dev` (build) and `iproute2`, `dbus`, `systemd`, `kmod`
(runtime).

sdbus-c++ 1.x (Ubuntu 22.04: 1.1, 24.04: 1.4) and 2.x are both supported; CMake
detects the version and defines `AUTO_SDBUS_V2`.

## Build

```bash
cmake -S . -B build
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure
```

Outputs: `build/usb-manager/usb-manager-daemon`, `build/net-manager/net-manager-daemon`,
`build/tests/unit_tests`.

Useful variants:

```bash
cmake -S . -B build-asan -DENABLE_ASAN=ON            # AddressSanitizer + UBSan
cmake -S . -B build-dbg  -DCMAKE_BUILD_TYPE=Debug
cmake --build build --target doc                     # API reference in build/docs/html (needs doxygen)
```

The code builds with `-Wall -Wextra -Wpedantic -Wshadow -Wconversion` and must stay
warning-free.

## Repository layout

```text
.
├── CMakeLists.txt              # top-level build, dependency detection, install rules
├── common/                     # header-only helpers shared by both daemons
├── usb-manager/                # usb-manager-daemon sources
├── net-manager/                # net-manager-daemon sources
├── tests/                      # unit tests (no root, no hardware)
├── dbus-interfaces/            # D-Bus interface XML and access policy
├── config/                     # default whitelist
├── systemd/                    # unit templates (paths filled in by CMake)
├── scripts/                    # dependency install, VM setup, simulation, tests
└── docs/                       # this documentation
```

See [architecture.md](architecture.md#source-modules) for the role of each module.

## Unit tests

`tests/test_main.cpp` covers everything that needs neither root nor hardware:
uevent parsing (USB and network events), PRODUCT parsing, whitelist rules and files,
`DeviceTracker` transitions, `LinkController` decisions, CIDR parsing and the sysfs
scan (on a fake directory tree).

```bash
ctest --test-dir build --output-on-failure
./build/tests/unit_tests            # prints PASS/FAIL per test group
```

## Test environment on a VM

### 1. Virtual machine

- Ubuntu Desktop or Server 22.04 / 24.04 LTS (or newer), 2 CPUs, 4 GB RAM.
- **USB controller:** USB 3.1 (xHCI), so phones and USB devices can be passed
  through from the host.
- **Time synchronisation:** enable "Synchronize guest time with host" (VMware) or
  install Guest Additions (VirtualBox). A skewed clock breaks `apt`
  (see [troubleshooting.md](troubleshooting.md#apt-release-file-is-not-valid-yet)).

### 2. Virtual `usb0` and system configuration

```bash
sudo ./scripts/setup_virtual_env.sh
```

This loads the `dummy` module, creates `usb0` (DOWN, no address), installs the D-Bus
policy into `/etc/dbus-1/system.d/` and reloads dbus, and installs the default
whitelist into `/etc/auto-usb-net/` if it is not there yet.

### 3. Test net-manager alone

```bash
sudo ./build/net-manager/net-manager-daemon          # terminal 1
sudo ./scripts/test_net_manager.sh                   # terminal 2
```

`test_net_manager.sh` checks, with `busctl` and `ip`: bring-up, UP state, assigned
address, idempotency, rejection of a bad CIDR and of a non-allowed interface,
bring-down, and DOWN state without addresses.

Manual calls are described in [dbus-api.md](dbus-api.md#examples).

### 4. End-to-end test

```bash
./scripts/simulate_usb_event.sh list                 # find BUS-PORT and VID:PID
sudo ./build/net-manager/net-manager-daemon          # terminal 1
./build/usb-manager/usb-manager-daemon --allow <VID:PID> -v   # terminal 2
```

Then either:

- **Real device:** plug a USB stick or phone into the host and connect it to the VM.
  `usb0` becomes UP with `192.168.10.1/24`; disconnecting it removes the address and
  sets `usb0` DOWN.
- **Simulated:** ask the kernel to re-emit events for a device that is already
  present (e.g. the VM's virtual mouse). The device itself stays connected.

  ```bash
  sudo ./scripts/simulate_usb_event.sh remove <BUS-PORT>   # -> BringDownInterface
  sudo ./scripts/simulate_usb_event.sh add <BUS-PORT>      # -> BringUpInterface
  ```

Check the result with `ip -br addr show usb0` and watch the bus with
`sudo dbus-monitor --system "interface='com.automotive.NetManager.Control'"`.

Avoid `--allow-all` here: the VM's virtual hubs are accepted too, so `usb0` would
never go down.

### 5. Automated end-to-end test

```bash
sudo ./scripts/e2e_test.sh --report e2e-report.md
```

Runs the whole Level 2 suite of the [test plan](test-plan.md): net-manager checks,
plug/unplug, non-whitelisted device, interface appearing after the device (real phone
behaviour), interface re-creation, several devices, daemon restarts and a plug/unplug
stress test with a file descriptor leak check. It starts and stops the daemons itself
and never touches real network interfaces.

### 6. Clean up

```bash
sudo ./scripts/cleanup_test.sh            # stop daemons, delete usb0
sudo ./scripts/cleanup_test.sh --purge    # also remove the D-Bus policy and whitelist
```

### Testing without root

Both daemons accept `--session`. On a private session bus the whole D-Bus flow can be
exercised as a normal user; network changes then fail with `Operation not permitted`
and the methods return `false`.

```bash
eval "$(dbus-launch --sh-syntax)"
./build/net-manager/net-manager-daemon --session &
./build/usb-manager/usb-manager-daemon --session --allow <VID:PID> -v
```

## Memory and resource checks

```bash
cmake -S . -B build-asan -DENABLE_ASAN=ON && cmake --build build-asan -j"$(nproc)"
sudo ./build-asan/net-manager/net-manager-daemon

sudo valgrind --leak-check=full --track-fds=yes ./build/usb-manager/usb-manager-daemon --allow <VID:PID>
```

Stop the daemon with Ctrl+C (SIGINT) so the exit path is checked too. Repeat
plug/unplug cycles (`simulate_usb_event.sh`) while it runs.

## Scripts

| Script | Root | Purpose |
| :--- | :--- | :--- |
| `scripts/install_deps.sh` | via sudo | Install missing build/runtime packages (`--dev`, `--dry-run`) |
| `scripts/setup_virtual_env.sh [IFACE]` | yes | Create dummy `usb0`, install D-Bus policy and whitelist |
| `scripts/test_net_manager.sh [IFACE] [CIDR]` | yes | busctl test suite for net-manager |
| `scripts/e2e_test.sh [--cycles N] [--report FILE]` | yes | Automated end-to-end suite (see [test-plan.md](test-plan.md)) |
| `scripts/simulate_usb_event.sh list\|add\|remove` | add/remove | Re-emit kernel uevents for an existing USB device |
| `scripts/cleanup_test.sh [IFACE] [--purge]` | yes | Stop daemons, remove test interface and configuration |

## Coding conventions

- C++17, no exceptions across C callbacks (sd-event / sd-bus trampolines catch them).
- RAII for every kernel resource (sockets, event sources, bus connection).
- Doxygen comments in English on every function, class and member; implementation
  files document only file-local helpers.
- Log messages and command line help in English.
- Keep `dbus-interfaces/com.automotive.NetManager.xml` in sync with
  `NetManagerService` (see [dbus-api.md](dbus-api.md#compatibility-rules)).
