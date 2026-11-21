/**
 * @file UeventMonitor.hpp
 * @brief Reads & parses kernel uevent messages (NETLINK_KOBJECT_UEVENT).
 *
 * A kernel message is a header followed by NUL-separated KEY=VALUE pairs:
 * @verbatim
 add@/devices/.../1-1\0ACTION=add\0DEVPATH=/devices/.../1-1\0SUBSYSTEM=usb\0
 DEVTYPE=usb_device\0PRODUCT=5ac/12a8/1205\0...
 @endverbatim
 */
#pragma once

#include "NetlinkSocket.hpp"
#include "UsbPolicy.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace automotive::usb {

/// @brief One parsed kernel uevent.
struct UeventMessage {
    std::string action;     ///< add / remove / bind / unbind / change ...
    std::string devpath;    ///< Device path under /sys, e.g. /devices/pci0000:00/.../1-1
    std::string subsystem;  ///< usb, net, block ...
    std::string devtype;    ///< usb_device / usb_interface
    std::string product;    ///< "5ac/12a8/1205" (VID/PID/bcdDevice in hex, no leading zeros)
    std::map<std::string, std::string> env;  ///< Every KEY=VALUE pair of the message.

    /**
     * @brief Tells whether the event is about a whole USB device.
     * @return true for a physical USB device, false for one of its interfaces
     *         (e.g. "1-1:1.0") or for any other subsystem.
     */
    bool isUsbDevice() const { return subsystem == "usb" && devtype == "usb_device"; }

    /// @brief Tells whether the event is about a network interface (SUBSYSTEM=net).
    bool isNetInterface() const { return subsystem == "net"; }

    /**
     * @brief Name of the network interface of a SUBSYSTEM=net event.
     * @return Value of the INTERFACE key (the new name for "move"), or empty.
     */
    std::string interfaceName() const {
        auto it = env.find("INTERFACE");
        return it == env.end() ? std::string{} : it->second;
    }

    /**
     * @brief Previous name of a renamed interface (ACTION=move).
     * @return Last component of DEVPATH_OLD, e.g. "usb0", or empty if absent.
     */
    std::string oldInterfaceName() const {
        auto it = env.find("DEVPATH_OLD");
        if (it == env.end()) return {};
        const auto slash = it->second.rfind('/');
        return slash == std::string::npos ? it->second : it->second.substr(slash + 1);
    }

    /**
     * @brief Extracts VID:PID from the PRODUCT key.
     * @return The ID, or std::nullopt if PRODUCT is missing or malformed.
     */
    std::optional<UsbId> usbId() const;
};

/// @brief A currently plugged-in device found by scanning /sys (coldplug).
struct UsbDeviceInfo {
    std::string devpath;  ///< Same format as UeventMessage::devpath.
    UsbId id;             ///< idVendor / idProduct read from sysfs.
};

/**
 * @brief Receives hot-plug events from the kernel.
 *
 * The socket is non-blocking: register fd() with the event loop and call drain()
 * whenever it becomes readable.
 */
class UeventMonitor {
public:
    /// @brief Result of drain().
    enum class ReadStatus {
        Ok,       ///< All pending messages were read.
        Overflow  ///< The kernel dropped messages (ENOBUFS); the caller should resync.
    };

    /// @brief Called once for each parsed uevent.
    using Handler = std::function<void(const UeventMessage&)>;

    /**
     * @brief Opens the socket and joins multicast group 1 (raw kernel events).
     *
     * Also enlarges the receive buffer and enables SO_PASSCRED so the sender
     * of each message can be verified.
     *
     * @throws std::system_error if the socket cannot be opened or configured.
     */
    UeventMonitor();

    /// @brief Returns the socket descriptor to register with the event loop.
    int fd() const { return socket_.fd(); }

    /**
     * @brief Reads every pending message and calls @p handler for each valid one.
     *
     * Messages not sent by the kernel (port id != 0 or uid != 0), truncated
     * messages and udevd ("libudev") messages are silently dropped.
     *
     * @param handler Callback for each parsed event.
     * @return ReadStatus::Overflow if the kernel reported ENOBUFS (events were
     *         lost, resync needed), otherwise ReadStatus::Ok.
     */
    ReadStatus drain(const Handler& handler);

    /**
     * @brief Parses one raw uevent datagram.
     *
     * If ACTION or DEVPATH keys are missing they are taken from the
     * "action@devpath" header. A missing final NUL is tolerated.
     *
     * @param buf Datagram bytes (may be nullptr if @p len is 0).
     * @param len Number of bytes in @p buf.
     * @return The parsed message, or std::nullopt if it is not a valid kernel
     *         message (no header, no '@', or a udevd "libudev" message).
     */
    static std::optional<UeventMessage> parse(const char* buf, size_t len);

    /**
     * @brief Parses the PRODUCT value of a USB uevent.
     * @param product Value such as "5ac/12a8/1205" (the bcdDevice part is optional).
     * @return {0x05ac, 0x12a8}, or std::nullopt if malformed.
     */
    static std::optional<UsbId> parseProduct(const std::string& product);

    /**
     * @brief Lists the USB devices that are currently plugged in.
     *
     * Used at start-up (devices plugged in earlier produce no uevent) and after
     * an Overflow. Interfaces such as "1-1:1.0" are skipped.
     *
     * @param sysRoot Mount point of sysfs; tests pass a fake directory tree.
     * @return One entry per device having idVendor/idProduct. Unreadable entries are skipped.
     */
    static std::vector<UsbDeviceInfo> scanSysfs(const std::string& sysRoot = "/sys");

private:
    NetlinkSocket socket_;  ///< NETLINK_KOBJECT_UEVENT socket, group 1.
};

}  // namespace automotive::usb
