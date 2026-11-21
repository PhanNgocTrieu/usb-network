# Deployment

How to install and run the daemons as system services, on an Ubuntu machine or on a
target board.

## Requirements on the target

| Component | Version | Notes |
| :--- | :--- | :--- |
| Linux kernel | ≥ 4.12 | Extended netlink ACKs; older kernels work but report less detail on errors |
| systemd / libsystemd | ≥ 243 | `sd-event`, `sd-bus`, `sd_event_source_disable_unref()` |
| D-Bus system bus | dbus-daemon or dbus-broker | |
| sdbus-c++ | 1.1 – 2.x | Runtime library `libsdbus-c++.so.1` or `.so.2` |
| USB network driver | – | e.g. `cdc_ncm`, `cdc_ether`, `rndis_host`, `ipheth`, providing the interface (`usb0`) |

## Install

Build in release mode and install under `/usr` so that D-Bus and systemd find the
files without copying:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DBUILD_TESTING=OFF
cmake --build build -j"$(nproc)"
sudo cmake --install build
```

Installed files:

| Path (prefix `/usr`) | Content |
| :--- | :--- |
| `/usr/sbin/usb-manager-daemon` | USB daemon |
| `/usr/sbin/net-manager-daemon` | Network daemon |
| `/usr/share/dbus-1/system.d/com.automotive.NetManager.conf` | D-Bus access policy |
| `/usr/share/dbus-1/interfaces/com.automotive.NetManager.xml` | Interface description |
| `/usr/lib/systemd/system/auto-net-manager.service` | Unit for net-manager |
| `/usr/lib/systemd/system/auto-usb-manager.service` | Unit for usb-manager |
| `/etc/auto-usb-net/usb-whitelist.conf` | Whitelist (always under `/etc`) |

With the default prefix `/usr/local`, systemd still finds the units
(`/usr/local/lib/systemd/system` is in its search path) but dbus-daemon does **not**
read `/usr/local/share/dbus-1/system.d`. In that case copy the policy:

```bash
sudo cp /usr/local/share/dbus-1/system.d/com.automotive.NetManager.conf /etc/dbus-1/system.d/
```

Then load the policy and start the services:

```bash
sudo systemctl reload dbus
sudo systemctl daemon-reload
sudo systemctl enable --now auto-net-manager.service auto-usb-manager.service
```

Uninstall: `sudo systemctl disable --now auto-usb-manager auto-net-manager`, then
delete the files listed above (CMake writes the list to `build/install_manifest.txt`):

```bash
xargs -a build/install_manifest.txt sudo rm -v
```

## systemd units

| Unit | Type | Start condition | Restart |
| :--- | :--- | :--- | :--- |
| `auto-net-manager.service` | `dbus` (ready when `com.automotive.NetManager` is owned) | After `dbus.service` | `on-failure`, 1 s |
| `auto-usb-manager.service` | `notify` (ready after `READY=1`) | After/Wants `auto-net-manager.service` | `on-failure`, 1 s |

Both units apply sandboxing: `NoNewPrivileges`, `ProtectSystem=strict`, `ProtectHome`,
`PrivateTmp`, `ProtectKernelModules`, `ProtectControlGroups`,
`RestrictAddressFamilies=AF_UNIX AF_NETLINK`, `RestrictNamespaces`,
`MemoryDenyWriteExecute`, `LockPersonality`. net-manager keeps only `CAP_NET_ADMIN`;
usb-manager keeps no capability at all.

Customise options with a drop-in instead of editing the installed unit:

```bash
sudo systemctl edit auto-usb-manager.service
```

```ini
[Service]
ExecStart=
ExecStart=/usr/sbin/usb-manager-daemon --config /etc/auto-usb-net/usb-whitelist.conf --iface usb1 --ip 10.0.0.1/30
```

If you change `--iface`, update net-manager's `--allow-iface` the same way.

Check the security exposure of the units with `systemd-analyze security auto-net-manager.service`.

## Privileges

net-manager needs `CAP_NET_ADMIN` and, on the system bus, must run as root to own
its name. Options:

| Method | How | Use case |
| :--- | :--- | :--- |
| systemd unit (recommended) | Runs as root with the bounding set reduced to `CAP_NET_ADMIN` | Production |
| sudo | `sudo net-manager-daemon` | Manual testing |
| File capability + dedicated user | `sudo setcap cap_net_admin+ep /usr/sbin/net-manager-daemon` and change the policy to `<policy user="netmgr">` | Running without root. Re-apply `setcap` after each reinstall |
| Session bus | `--session` on both daemons | Testing the D-Bus flow only; network changes still need `CAP_NET_ADMIN` |

usb-manager needs no privilege; the unit runs it as root only for simplicity and
removes every capability.

## Operations

```bash
systemctl status auto-net-manager auto-usb-manager
journalctl -u auto-usb-manager -u auto-net-manager -f      # live logs
journalctl -u auto-net-manager -p warning -b               # warnings and errors since boot
sudo systemctl restart auto-usb-manager                    # reload the whitelist
```

Health check:

```bash
busctl status com.automotive.NetManager >/dev/null && echo "net-manager is on the bus"
ip -br addr show usb0
```

## Target board (embedded Linux)

The code depends only on standard Linux interfaces (netlink, D-Bus, sd-event) and
builds for any architecture. To deploy on an IVI board (Yocto/AGL, i.MX8, R-Car, ...):

1. **Cross-compile** with the board SDK. With a Yocto SDK:

   ```bash
   source /opt/poky/<version>/environment-setup-<target>
   cmake -S . -B build-target -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr -DBUILD_TESTING=OFF
   cmake --build build-target
   DESTDIR=$PWD/rootfs cmake --install build-target
   ```

   The SDK environment sets the compiler and sysroot; `libsystemd` and `sdbus-c++`
   must be in the SDK sysroot.
   For a permanent integration write a recipe that inherits `cmake systemd` and
   depends on `systemd sdbus-c++`. This repository does not ship one yet.
2. **Image content:** `libsystemd`, `libsdbus-c++`, the USB network driver for the
   phones you support, and the files listed in the install table above.
3. **Interface name:** check the name the driver creates (`ip link` after plugging the
   phone) and pass it with `--iface` / `--allow-iface`.
4. **Whitelist:** keep only the vendors you support.
5. Read the [known limitations](architecture.md#known-limitations), in particular the
   need to wait for the network interface to appear.
