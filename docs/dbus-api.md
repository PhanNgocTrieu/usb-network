# D-Bus API

`net-manager-daemon` exposes one object on the **system bus**. The interface is
specified in [`dbus-interfaces/com.automotive.NetManager.xml`](../dbus-interfaces/com.automotive.NetManager.xml),
which is the source of truth for clients and tooling.

| Item | Value |
| :--- | :--- |
| Bus name | `com.automotive.NetManager` |
| Object path | `/com/automotive/NetManager` |
| Interface | `com.automotive.NetManager.Control` |

## Methods

### `BringUpInterface(s iface_name, s ip_cidr) -> (b success)`

Sets the interface UP and makes `ip_cidr` its only IPv4 address.

1. `RTM_NEWLINK` with `IFF_UP`.
2. Every other IPv4 address on the interface is removed (`RTM_DELADDR`).
3. `RTM_NEWADDR` with `NLM_F_CREATE | NLM_F_REPLACE` (broadcast derived from the prefix,
   except for /31 and /32).
4. `NetworkStateChanged(iface_name, "CONNECTED")` is emitted.

The call is idempotent: repeating it with the same arguments returns `true` and changes nothing.

### `BringDownInterface(s iface_name) -> (b success)`

Removes every IPv4 address of the interface, sets it DOWN, then emits
`NetworkStateChanged(iface_name, "DISCONNECTED")`. Addresses that are already gone
are not an error.

If the interface no longer exists (USB network drivers delete it when the phone is
unplugged), it is already down: the method emits `DISCONNECTED` and returns `true`.

### Return value and errors

Both methods report failures as `success = false`; they do **not** return D-Bus
errors for invalid requests. The reason is written to net-manager's log:

| Reason | Log message (net-manager) |
| :--- | :--- |
| Interface not in `--allow-iface` | `Refusing to control interface 'eth0' (not in the allowed list)` |
| Malformed name (empty, ≥ 16 chars, contains `/`) | `Invalid interface name: '...'` |
| Malformed address (not IPv4, no prefix, prefix outside 1-32) | `Invalid IPv4/CIDR address: '...'` |
| Interface does not exist (`BringUpInterface` only) | `Interface 'usb0' does not exist` |
| Missing privileges | `Setting link usb0 UP failed: Operation not permitted` |
| Kernel rejects the request | Kernel error text, plus the extended ACK message when the kernel provides one |

D-Bus level errors (`org.freedesktop.DBus.Error.ServiceUnknown`, `...NoReply`,
`...AccessDenied`) still occur when net-manager is not running, does not reply
within the caller's timeout, or the bus policy denies the call.

## Signals

### `NetworkStateChanged(s iface_name, s state)`

| `state` | Meaning |
| :--- | :--- |
| `CONNECTED` | The interface is UP with the requested IPv4 address |
| `DISCONNECTED` | The interface is DOWN and has no IPv4 address |

The signal is emitted only after a successful method call, and before that call's
reply is sent. It is not emitted when the interface changes for other reasons
(e.g. `ip link set usb0 down` by an administrator).

## Access policy

[`dbus-interfaces/com.automotive.NetManager.conf`](../dbus-interfaces/com.automotive.NetManager.conf)
must be installed in `/etc/dbus-1/system.d/` or `/usr/share/dbus-1/system.d/`:

- only `root` may own `com.automotive.NetManager`;
- any local client may send to it.

Because sending is open to every local user, net-manager enforces its own interface
allow-list (see [architecture.md](architecture.md#security-model)). To restrict callers
further, replace the `context="default"` policy with a `group=` or `user=` policy.

## Examples

Introspect:

```bash
busctl introspect com.automotive.NetManager /com/automotive/NetManager \
    com.automotive.NetManager.Control
```

Call the methods (sudo is not required by the default policy):

```bash
busctl call com.automotive.NetManager /com/automotive/NetManager \
    com.automotive.NetManager.Control BringUpInterface ss usb0 192.168.10.1/24
# b true

busctl call com.automotive.NetManager /com/automotive/NetManager \
    com.automotive.NetManager.Control BringDownInterface s usb0
# b true
```

Watch the traffic:

```bash
sudo dbus-monitor --system "interface='com.automotive.NetManager.Control'"
sudo busctl monitor com.automotive.NetManager
```

Subscribe to the signal from C++ (sdbus-c++ 2.x):

```cpp
auto proxy = sdbus::createProxy(*connection,
                                sdbus::ServiceName{"com.automotive.NetManager"},
                                sdbus::ObjectPath{"/com/automotive/NetManager"});
proxy->uponSignal("NetworkStateChanged")
     .onInterface("com.automotive.NetManager.Control")
     .call([](const std::string& iface, const std::string& state) {
         // react to CONNECTED / DISCONNECTED
     });
```

`usb-manager/NetManagerClient.cpp` is a complete client example that works with
both sdbus-c++ 1.x and 2.x.

## Compatibility rules

The interface is part of the system contract with other head-unit services:

- Do not change the signature of existing methods or signals.
- Add new functionality as new methods or signals (or a new interface version, e.g.
  `com.automotive.NetManager.Control2`).
- Update the XML file together with the implementation, and keep `busctl introspect`
  output and the XML in sync.
