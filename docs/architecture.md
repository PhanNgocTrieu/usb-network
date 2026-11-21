# Architecture

This document describes how the USB & Network Daemon is structured, how a plug/unplug
event flows through the system, and the design decisions behind it.

## Context

In an automotive infotainment system (IVI / head unit), wired smartphone projection
(Apple CarPlay, Android Auto) needs the head unit to detect the phone on USB and bring
up a local IP link over the cable. This project implements that control path on Linux
as two independent user-space daemons:

| Daemon | Responsibility | Kernel interface | Privileges |
| :--- | :--- | :--- | :--- |
| `usb-manager-daemon` | Watches USB hot-plug events, filters devices by VID:PID, asks for the network to go up/down | `NETLINK_KOBJECT_UEVENT`, `/sys/bus/usb/devices` | None |
| `net-manager-daemon` | Owns `com.automotive.NetManager` on D-Bus, configures link state and IPv4 addresses | `NETLINK_ROUTE` | `CAP_NET_ADMIN` |

Splitting the work keeps faults isolated (a crash in one daemon does not take the other
down) and keeps the privileged code small: only `net-manager` can change network
configuration, and it accepts requests only for an explicit list of interfaces.

## Component diagram

```text
+-----------------------------------------------------------------------+
|                         USER SPACE (C++17)                            |
|                                                                       |
|  +-----------------------+                 +-----------------------+  |
|  |   usb-manager-daemon  |                 |   net-manager-daemon  |  |
|  |                       |                 |                       |  |
|  |  UeventMonitor        |                 |  NetManagerService    |  |
|  |  UsbPolicy            |                 |  RouteConfigurator    |  |
|  |  DeviceTracker        |                 |                       |  |
|  |  NetManagerClient     |                 |                       |  |
|  +-----------+-----------+                 +-----------+-----------+  |
|              |                                         ^              |
|              |   1. method calls / 6. signal           |              |
|              +---------------> [ D-Bus ] --------------+              |
|                     (com.automotive.NetManager)                       |
+--------------|-----------------------------------------|--------------+
               | 0. hot-plug events                      | 2. link / IPv4
               |    (NETLINK_KOBJECT_UEVENT)             |    (NETLINK_ROUTE)
               v                                         v
+-----------------------------------------------------------------------+
|                            LINUX KERNEL                               |
|        [ USB subsystem ]                      [ network stack: usb0 ] |
+-----------------------------------------------------------------------+
```

### Source modules

| Module | File(s) | Role |
| :--- | :--- | :--- |
| `Logger` | `common/Logger.hpp` | Console logging with timestamps; journald priority prefixes under systemd |
| `NetlinkSocket` | `common/NetlinkSocket.hpp` | RAII owner of an `AF_NETLINK` socket |
| `EventLoop` | `common/EventLoop.hpp` | RAII wrapper of the `sd-event` loop; SIGINT/SIGTERM handling; `sd_notify` |
| `dbus::Connection` | `common/DbusCommon.hpp` | D-Bus connection attached to `sd-event`; sdbus-c++ 1.x/2.x compatibility |
| `UeventMonitor` | `usb-manager/UeventMonitor.*` | Receives and parses uevents; scans sysfs (coldplug) |
| `UsbPolicy` | `usb-manager/UsbPolicy.*` | VID:PID whitelist |
| `DeviceTracker` | `usb-manager/DeviceTracker.hpp` | Set of allowed devices; reports first-in / last-out transitions |
| `LinkController` | `usb-manager/LinkController.hpp` | Combines "allowed device present" and "interface exists" into up/down requests |
| `OneShotTimer` | `common/EventLoop.hpp` | Restartable timer (used to warn when the interface is late) |
| `NetManagerClient` | `usb-manager/NetManagerClient.*` | Asynchronous D-Bus proxy; watches `NameOwnerChanged` |
| `NetManagerService` | `net-manager/NetManagerService.*` | D-Bus object: validation, methods, signal |
| `RouteConfigurator` | `net-manager/RouteConfigurator.*` | Synchronous rtnetlink client (link up/down, add/delete/list IPv4) |

Generated API reference: `cmake --build build --target doc` (see [development.md](development.md)).

## Sequence flow

```text
Kernel (uevent)      usb-manager              D-Bus            net-manager         Kernel (rtnetlink)
      |                   |                     |                    |                      |
      |-- 1. add usb ---->|                     |                    |                      |
      |   (DEVPATH,       |-- 2. whitelist      |                    |                      |
      |    PRODUCT)       |      check          |                    |                      |
      |-- 2b. add net --->|   (driver created   |                    |                      |
      |   (INTERFACE=usb0)|    usb0; skipped if |                    |                      |
      |                   |    it already exists)                    |                      |
      |                   |-- 3. BringUpInterface ------------------>|                      |
      |                   |      ("usb0", "192.168.10.1/24")         |                      |
      |                   |                     |                    |-- 4. RTM_NEWLINK --->|
      |                   |                     |                    |      IFF_UP          |
      |                   |                     |                    |-- RTM_NEWADDR ------>|
      |                   |                     |                    |<-- 5. ACK -----------|
      |                   |                     |<-- 6. NetworkStateChanged("usb0","CONNECTED")
      |                   |<-- 7. reply: true --|                    |                      |
      |                   |                     |                    |                      |
      |-- 8. remove ----->|                     |                    |                      |
      |                   |-- 9. BringDownInterface("usb0") -------->|                      |
      |                   |                     |                    |-- 10. RTM_DELADDR -->|
      |                   |                     |                    |       IFF_UP cleared |
      |                   |                     |<-- NetworkStateChanged("usb0","DISCONNECTED")
```

`BringUpInterface` is sent only when an allowed device is present **and** the
interface exists (step 2b). The two events can arrive in either order.

The signal (step 6) is emitted from inside the method handler, so subscribers always
receive it before the caller receives the method reply (step 7).

## Event processing in usb-manager

1. **Receive.** The uevent socket is non-blocking and registered with `sd-event`.
   On readiness, every pending datagram is read.
2. **Authenticate.** Only messages with netlink port id 0 and `SCM_CREDENTIALS`
   uid 0 (i.e. sent by the kernel) are accepted. udevd re-broadcasts (`libudev`
   header, multicast group 2) are never joined or parsed.
3. **Filter.** Two kinds of events are used:
   - `SUBSYSTEM=usb`, `DEVTYPE=usb_device`, `ACTION=add|remove` (USB interfaces such as
     `1-1:1.0` and `bind`/`unbind`/`change` are ignored);
   - `SUBSYSTEM=net` events (`add`, `remove`, `move` = rename) of the managed interface.
4. **Policy.** On USB `add`, `PRODUCT=vid/pid/bcd` is matched against the whitelist.
5. **Track devices.** Allowed devices are stored by `DEVPATH` (`DeviceTracker`).
   Removal events are matched by `DEVPATH`, so devices that were not allowed are
   ignored on removal too.
6. **Decide.** `LinkController` requests `BringUpInterface` when the first allowed
   device is present and the interface exists, whichever happens last. It requests
   it again whenever the interface is re-created (e.g. an iPhone switching USB
   configuration) or net-manager restarts. `BringDownInterface` is sent when the last
   allowed device leaves, even if the driver already deleted the interface, so the
   `DISCONNECTED` signal is always emitted.
7. **Wait.** While a device is present but the interface is missing, a timer warns
   after `--iface-timeout` seconds (default 10). Waiting continues.
8. **Request.** The D-Bus call is asynchronous with a 5 s timeout; the result is logged.

## Reliability

| Situation | Behaviour |
| :--- | :--- |
| Device already plugged in when usb-manager starts | `/sys/bus/usb/devices` is scanned at start-up (coldplug) and the interface existence checked |
| Interface created after the USB device (real phones) | Waits for the `SUBSYSTEM=net` add event, then requests bring-up; warns after `--iface-timeout` |
| Interface deleted and re-created while plugged in | Bring-up is requested again for the new interface |
| Interface deleted by the driver before the USB removal | `BringDownInterface` still succeeds (a missing interface is down) and emits `DISCONNECTED` |
| uevent burst overflows the socket buffer (`ENOBUFS`) | The device set is rebuilt from sysfs, the interface is re-checked and bring-up re-requested if needed |
| net-manager not running when a device is plugged in | The call fails and is logged; when net-manager takes its bus name (`NameOwnerChanged`), usb-manager re-sends `BringUpInterface` if devices are present |
| net-manager restarts while devices are plugged in | Same as above |
| `BringUpInterface` called repeatedly | Idempotent: `NLM_F_REPLACE`, other IPv4 addresses removed, returns `true` |
| `BringDownInterface` on an address that is already gone | `EADDRNOTAVAIL` is treated as success |
| Kernel does not answer | rtnetlink receive timeout of 2 s, then the method returns `false` |
| SIGINT / SIGTERM | The event loop exits; all sockets and the bus connection are closed (RAII) |

## Threading and event loop

Each daemon is single-threaded. The netlink socket, the D-Bus connection and the
termination signals are multiplexed on one `sd-event` loop:

- **sdbus-c++ 2.x:** the `sd_bus` is created by the daemon, attached with
  `sd_bus_attach_event()`, then handed to sdbus-c++ (`createBusConnection(sd_bus*)`).
- **sdbus-c++ 1.x:** (1.1 on Ubuntu 22.04 has neither `attachSdEventLoop()` nor
  `createBusConnection(sd_bus*)`): an `sd-event` I/O source and timer are driven from
  `getEventLoopPollData()` and `processPendingRequest()`.

`net-manager` performs rtnetlink requests synchronously inside the method handler.
Each request is a single local kernel round-trip, so the loop is blocked only for
microseconds (at most the 2 s timeout if the kernel misbehaves).

## Security model

- **Least privilege.** Only net-manager holds `CAP_NET_ADMIN`; the systemd units drop
  every other capability and restrict address families to `AF_UNIX` and `AF_NETLINK`.
- **Interface allow-list.** The D-Bus policy lets any local client call net-manager,
  so net-manager itself refuses interfaces outside `--allow-iface` (default `usb0`).
  A client therefore cannot call `BringDownInterface("eth0")`.
- **Input validation.** Interface names must be non-empty, shorter than `IFNAMSIZ` and
  contain no `/`; addresses must be IPv4 CIDR with a 1-32 prefix.
- **Bus name ownership.** Only root may own `com.automotive.NetManager`.
- **uevent authentication.** See step 2 above.

## Known limitations

- **Fixed interface name.** The managed interface is matched by name. On desktop
  distributions udev renames USB network interfaces to predictable names
  (`enx<MAC>`), which differ per phone. On the target, keep the kernel name (`usb0`)
  stable, e.g. with a systemd `.link` file or `net.ifnames=0`, and configure that name.
- **Device and interface are not correlated.** Any allowed USB device plus the
  existence of the interface triggers bring-up; the daemon does not check that the
  interface belongs to that device.
- **One interface.** All allowed devices share one interface and one address.
- **IPv4 only.** No IPv6 addresses and no DHCP server; the peer (phone) side
  configuration is out of scope.
- **`--allow-all` accepts hubs.** Only Linux root hubs (VID `1d6b`) are excluded, so
  virtual hubs in a VM keep the network up. Use explicit `--allow` rules for testing.
