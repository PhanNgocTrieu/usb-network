# USB & Network Daemon

Two Linux daemons that bring up a USB network link when an approved device is
plugged in, the control path an automotive head unit needs for wired Apple CarPlay
and Android Auto.

- **`usb-manager-daemon`** listens for USB hot-plug events from the kernel
  (`NETLINK_KOBJECT_UEVENT`), checks the device's VID:PID against a whitelist and
  asks for the network to go up or down over D-Bus.
- **`net-manager-daemon`** provides the `com.automotive.NetManager` D-Bus service and
  configures the interface (link state and IPv4 address) directly through
  `NETLINK_ROUTE`, without shelling out to `ip`.

```text
 USB device ──uevent──> usb-manager ──D-Bus──> net-manager ──rtnetlink──> usb0 UP 192.168.10.1/24
```

## Features

- Single-threaded, non-blocking daemons on `sd-event`; asynchronous D-Bus calls.
- Waits for the USB network interface created by the driver (it appears after the USB
  device on real phones) and handles it being re-created or removed on unplug.
- First-in / last-out handling of several allowed devices sharing one interface.
- Coldplug of devices present at start-up, resync after uevent overflow, automatic
  re-request when net-manager restarts.
- Idempotent `BringUpInterface`; the interface always ends up with exactly the requested address.
- Hardened: kernel-only uevents, interface allow-list in net-manager, systemd units
  limited to `CAP_NET_ADMIN` (net-manager) or no capability at all (usb-manager).
- Works with sdbus-c++ 1.x (Ubuntu 22.04/24.04) and 2.x.

## Requirements

- Linux with systemd (libsystemd ≥ 243) and a D-Bus system bus
- C++17 compiler (GCC ≥ 9 or Clang ≥ 10), CMake ≥ 3.16, pkg-config
- [sdbus-c++](https://github.com/Kistler-Group/sdbus-cpp) 1.1 or newer

On Ubuntu/Debian: `./scripts/install_deps.sh`.

## Quick start

```bash
./scripts/install_deps.sh                         # install missing build packages
cmake -S . -B build && cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure

sudo ./scripts/setup_virtual_env.sh               # test setup: dummy usb0, D-Bus policy, whitelist
sudo ./build/net-manager/net-manager-daemon       # terminal 1
./build/usb-manager/usb-manager-daemon --allow <VID:PID> -v   # terminal 2
```

Plug in the device (or simulate it with `scripts/simulate_usb_event.sh`) and check
`ip -br addr show usb0`. Run the automated end-to-end suite with
`sudo ./scripts/e2e_test.sh`; see [docs/test-plan.md](docs/test-plan.md) for the full
test plan and release checklist.

## Install as system services

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DBUILD_TESTING=OFF
cmake --build build -j"$(nproc)"
sudo cmake --install build
sudo systemctl reload dbus && sudo systemctl daemon-reload
sudo systemctl enable --now auto-net-manager.service auto-usb-manager.service
journalctl -u auto-usb-manager -u auto-net-manager -f
```

Edit the whitelist in `/etc/auto-usb-net/usb-whitelist.conf`, then
`sudo systemctl restart auto-usb-manager`. Details, privileges and cross-compiling
for a target board: [docs/deployment.md](docs/deployment.md).

## D-Bus interface

`com.automotive.NetManager` at `/com/automotive/NetManager`,
interface `com.automotive.NetManager.Control`:

| Member | Signature | Description |
| :--- | :--- | :--- |
| `BringUpInterface` | `(s iface_name, s ip_cidr) -> b` | Set the interface UP with this IPv4 address |
| `BringDownInterface` | `(s iface_name) -> b` | Remove IPv4 addresses and set the interface DOWN |
| `NetworkStateChanged` (signal) | `(s iface_name, s state)` | `CONNECTED` / `DISCONNECTED` after a successful call |

```bash
busctl call com.automotive.NetManager /com/automotive/NetManager \
    com.automotive.NetManager.Control BringUpInterface ss usb0 192.168.10.1/24
```

Full specification: [docs/dbus-api.md](docs/dbus-api.md).

## Documentation

| Document | Content |
| :--- | :--- |
| [docs/architecture.md](docs/architecture.md) | Components, sequence flow, reliability, security model, known limitations |
| [docs/dbus-api.md](docs/dbus-api.md) | D-Bus methods, signal, error semantics, access policy, examples |
| [docs/configuration.md](docs/configuration.md) | Command line options, whitelist format, logging, CMake options |
| [docs/deployment.md](docs/deployment.md) | Installation, systemd units, privileges, operations, target boards |
| [docs/development.md](docs/development.md) | Building, tests, VM test environment, scripts, conventions |
| [docs/test-plan.md](docs/test-plan.md) | Test levels, automated end-to-end suite, target tests with phones, release checklist |
| [docs/troubleshooting.md](docs/troubleshooting.md) | Common error messages and fixes |

API reference generated from the source code: `cmake --build build --target doc`
(requires Doxygen), then open `build/docs/html/index.html`.

## Repository layout

```text
common/            shared helpers (logging, netlink socket, event loop, D-Bus connection)
usb-manager/       usb-manager-daemon
net-manager/       net-manager-daemon
tests/             unit tests
dbus-interfaces/   D-Bus interface XML and access policy
config/            default USB whitelist
systemd/           service unit templates
scripts/           dependency install, VM setup, event simulation, end-to-end tests
docs/              documentation
```

## Status and limitations

The D-Bus flow, uevent handling and unit tests are verified on Ubuntu; the rtnetlink
path requires `CAP_NET_ADMIN` and must be validated with `scripts/test_net_manager.sh`
and on the target with real phones. The managed interface is matched by name, so its
name must be stable on the target. See
[known limitations](docs/architecture.md#known-limitations).
