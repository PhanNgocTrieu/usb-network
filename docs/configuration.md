# Configuration

Both daemons are configured with command line options. usb-manager also reads a
VID:PID whitelist file. In production the options are set in the systemd units
(see [deployment.md](deployment.md)).

## usb-manager-daemon

| Option | Default | Description |
| :--- | :--- | :--- |
| `-i`, `--iface NAME` | `usb0` | Interface net-manager is asked to bring up/down |
| `-a`, `--ip CIDR` | `192.168.10.1/24` | IPv4 address requested for the interface |
| `-c`, `--config FILE` | `/etc/auto-usb-net/usb-whitelist.conf` | Whitelist file. If given explicitly, a missing or invalid file is fatal; the default file may be missing (warning only) |
| `-w`, `--allow VID:PID` | – | Extra whitelist rule, may be repeated. `PID` may be `*` |
| `--allow-all` | off | Accept every USB device except Linux root hubs. **Development only**; other hubs (e.g. a VM's virtual hub) are accepted too |
| `-t`, `--iface-timeout SEC` | `10` | Log a warning if the interface has not appeared SEC seconds after an allowed device was plugged in (`0` = never). Waiting continues after the warning |
| `--session` | off | Use the session bus instead of the system bus |
| `-v`, `--verbose` | off | Enable debug logs (every USB uevent, dropped messages) |
| `-h`, `--help` | – | Print the help and exit |

The interface given with `--iface` is matched by name in `SUBSYSTEM=net` uevents
(`add`, `remove`, and `move` for renames). Make sure the name is stable on the target:
udev on desktop distributions renames USB network interfaces to `enx<MAC>`. Check with
`ip link` after plugging the device, and pin the name with a systemd `.link` file or
the `net.ifnames=0` kernel parameter if needed.

usb-manager needs no special privileges: receiving kernel uevents and reading sysfs
are allowed for every user, and the D-Bus policy allows any local user to call
net-manager.

## net-manager-daemon

| Option | Default | Description |
| :--- | :--- | :--- |
| `-I`, `--allow-iface LIST` | `usb0` | Comma-separated interfaces D-Bus clients may control. The first occurrence replaces the default; later ones add to the list |
| `--allow-any-iface` | off | Disable the interface check. **Not recommended**: any local user could then reconfigure any interface |
| `--session` | off | Use the session bus instead of the system bus |
| `-v`, `--verbose` | off | Enable debug logs |
| `-h`, `--help` | – | Print the help and exit |

net-manager requires:

- `CAP_NET_ADMIN` to change link state and addresses (run as root or grant the capability);
- on the system bus, the D-Bus policy file and running as `root` (only root may own the name).

See [deployment.md](deployment.md#privileges) for the options.

## Whitelist file

Default location: `/etc/auto-usb-net/usb-whitelist.conf`
(installed from [`config/usb-whitelist.conf`](../config/usb-whitelist.conf)).
CMake option `-DAUTO_CONF_DIR=...` changes the directory compiled into usb-manager.

Format: one rule per line, `VID:PID [description]`.

- VID and PID are hexadecimal without `0x`, 1-4 digits, case-insensitive.
- `PID` may be `*` to accept every product of a vendor.
- The description is free text shown in the logs.
- Everything after `#` is a comment; blank lines are ignored.
- A malformed line makes the whole file invalid (`path:line: Invalid VID/PID: ...`).

```text
# Vendor-wide rules
05ac:*      Apple iPhone (CarPlay)
18d1:*      Google / Android Auto (AOA)

# Single product
0781:5567   SanDisk Cruzer Blade
```

Rules from `--allow` are added to the rules from the file. The file is read once at
start-up; restart the daemon (`systemctl restart auto-usb-manager`) after editing it.

Find the VID:PID of a device with `lsusb` or `./scripts/simulate_usb_event.sh list`.

## Logging

Logs go to stderr.

- **Terminal:** `HH:MM:SS.mmm [LEVEL] tag: message`.
- **systemd:** when `JOURNAL_STREAM` is set, each line carries a syslog priority prefix
  so `journalctl -p warning` works as expected.

| Level | Content |
| :--- | :--- |
| `ERROR` | A request failed (kernel error, D-Bus error, fatal start-up error) |
| `WARN` | Recoverable problems: rejected request, missing default whitelist, uevent overflow |
| `INFO` | Device plugged/removed, D-Bus calls and signals, rtnetlink changes, start/stop |
| `DEBUG` | Every USB uevent and every dropped uevent (`--verbose`) |

## Build-time options

| CMake option | Default | Description |
| :--- | :--- | :--- |
| `CMAKE_BUILD_TYPE` | `RelWithDebInfo` | Standard CMake build type |
| `CMAKE_INSTALL_PREFIX` | `/usr/local` | Install prefix; use `/usr` for packaged installs |
| `AUTO_CONF_DIR` | `/etc/auto-usb-net` | Whitelist directory compiled into usb-manager |
| `SYSTEMD_UNIT_DIR` | `lib/systemd/system` | Unit install directory, relative to the prefix |
| `ENABLE_ASAN` | `OFF` | Build with AddressSanitizer and UBSan |
| `BUILD_TESTING` | `ON` | Build the unit tests |
