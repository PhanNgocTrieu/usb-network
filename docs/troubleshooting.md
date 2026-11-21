# Troubleshooting

Problems are listed by the message you see. Run the daemons with `-v` for more
detail, and under systemd read the logs with
`journalctl -u auto-usb-manager -u auto-net-manager -b`.

## Build

### `Could NOT find PkgConfig` / `libsystemd development files not found` / `sdbus-c++ not found`

The development packages are missing. Install them, then reconfigure from scratch:

```bash
./scripts/install_deps.sh
rm -rf build && cmake -S . -B build
```

### apt: `Release file is not valid yet`

The system clock is behind (common in VMs after suspend). `timedatectl` shows
`System clock synchronized: no`.

```bash
sudo timedatectl set-ntp true && sudo systemctl restart systemd-timesyncd
timedatectl                      # wait for "System clock synchronized: yes"
# without NTP access:
sudo date -s "$(curl -sI https://ubuntu.com | sed -n 's/^[Dd]ate: //p')"
```

Enable guest time synchronisation in the VM settings so it does not happen again.

## net-manager

### `D-Bus error: org.freedesktop.DBus.Error.AccessDenied: ... not allowed to own the service "com.automotive.NetManager"`

Either the policy file is not installed, or net-manager is not running as root.

```bash
ls /etc/dbus-1/system.d/com.automotive.NetManager.conf /usr/share/dbus-1/system.d/com.automotive.NetManager.conf
sudo systemctl reload dbus
sudo ./build/net-manager/net-manager-daemon
```

### `Not running as root - rtnetlink operations will fail without CAP_NET_ADMIN`

The daemon started (e.g. with `--session`) but cannot change the network. Run it with
sudo or through the systemd unit; see [deployment.md](deployment.md#privileges).

### `Setting link usb0 UP failed: Operation not permitted`

Same cause as above: `CAP_NET_ADMIN` is missing.

### `Interface 'usb0' does not exist`

Someone called `BringUpInterface` for an interface that does not exist. usb-manager
itself waits for the interface before calling, so this usually comes from a manual
`busctl` call. In a VM create it with `sudo ./scripts/setup_virtual_env.sh`.

### `Refusing to control interface 'X' (not in the allowed list)`

The caller asked for an interface that is not in `--allow-iface` (default `usb0`).
Add it to net-manager's options, e.g. `--allow-iface usb0,usb1`.

### `Invalid IPv4/CIDR address`

The address must look like `192.168.10.1/24` (IPv4, prefix 1-32).

## usb-manager

### `Cannot open whitelist file: /etc/auto-usb-net/usb-whitelist.conf - using command line rules only`

The default whitelist is not installed. Install it (`sudo ./scripts/setup_virtual_env.sh`
or `sudo cmake --install build`), or pass rules with `--allow VID:PID` or a file with
`--config`.

### `Waiting for interface usb0 to appear` / `Interface usb0 has not appeared 10 s after the device was plugged in`

An allowed device is plugged in but the network interface does not exist.

- **VM:** create it with `sudo ./scripts/setup_virtual_env.sh`.
- **Real phone:** the USB network driver has not created the interface. Check
  `dmesg` and `ip link` after plugging the phone:
  - no new interface: the driver is missing (`cdc_ncm`, `cdc_ether`, `rndis_host`,
    `ipheth`) or the phone is not in a USB network mode (e.g. USB tethering off, or
    the CarPlay/AA stack has not switched it yet);
  - an interface with another name (e.g. `enx...`): pass that name with `--iface`
    and `--allow-iface`, or pin the name (see [configuration.md](configuration.md#usb-manager-daemon)).

usb-manager keeps waiting and brings the link up as soon as the interface appears.

### `Whitelist is empty - no device will activate the network`

No rule was loaded. Same fix as above.

### `USB plugged in: vvvv:pppp (...) - NOT in whitelist, ignored`

Working as intended. Add the device to the whitelist if it should be accepted.

### `BringUpInterface(usb0) failed: org.freedesktop.DBus.Error.ServiceUnknown ...`

net-manager is not running. Start it; usb-manager re-sends the request automatically
when net-manager appears on the bus.

### `BringUpInterface(usb0) failed: net-manager returned false`

net-manager rejected or could not apply the request. Its own log has the reason
(see the net-manager section above).

### `uevent receive buffer overflow (ENOBUFS) - some events were lost`

A burst of kernel events overflowed the socket buffer. usb-manager resynchronises
from sysfs automatically (`Resynchronised device list: ...`); no action needed unless
it happens repeatedly.

### Nothing happens when a device is plugged in

1. Check that the kernel sees it: `dmesg -w` and `lsusb`.
2. Run usb-manager with `-v`: every USB uevent is logged as `uevent add ...`.
3. In a VM, make sure the device is connected to the guest, not the host.
4. Check the VID:PID against the whitelist (`./scripts/simulate_usb_event.sh list`).

### `usb0` never goes down

Another allowed device is still present (`N allowed device(s) still present, keeping usb0 up`).
With `--allow-all` this includes the VM's virtual hubs; use explicit `--allow` rules.

## Useful commands

```bash
ip -br link show usb0; ip -br addr show usb0          # current interface state
busctl status com.automotive.NetManager               # is net-manager on the bus?
sudo dbus-monitor --system "interface='com.automotive.NetManager.Control'"
udevadm monitor --kernel --subsystem-match=usb        # raw kernel USB events
```
