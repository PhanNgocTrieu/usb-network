/**
 * @file UeventMonitor.cpp
 * @brief Implementation of UeventMonitor (see UeventMonitor.hpp).
 */
#include "UeventMonitor.hpp"

#include "Logger.hpp"

#include <sys/socket.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace automotive::usb {

namespace fs = std::filesystem;

namespace {
/// Multicast group of raw kernel events (group 2 carries messages already processed by udevd).
constexpr unsigned kKernelUeventGroup = 1;
/// Receive buffer size per datagram (the kernel UEVENT_BUFFER_SIZE is 2048).
constexpr size_t kMaxUeventSize = 8192;

/**
 * @brief Parses a 1-4 digit hexadecimal number without throwing.
 * @param s Text to parse, e.g. "5ac".
 * @return Parsed value, or std::nullopt if @p s is empty, too long or not hexadecimal.
 */
std::optional<uint16_t> hex16(const std::string& s) {
    if (s.empty() || s.size() > 4) return std::nullopt;
    try {
        size_t pos = 0;
        const unsigned long v = std::stoul(s, &pos, 16);
        if (pos != s.size()) return std::nullopt;
        return static_cast<uint16_t>(v);
    } catch (...) {
        return std::nullopt;
    }
}

/**
 * @brief Reads the first line of a (sysfs) text file.
 * @param p File path.
 * @return First line without the newline, or an empty string if the file cannot be read.
 */
std::string readFirstLine(const fs::path& p) {
    std::ifstream in(p);
    std::string s;
    std::getline(in, s);
    return s;
}
}  // namespace

std::optional<UsbId> UeventMessage::usbId() const { return UeventMonitor::parseProduct(product); }

UeventMonitor::UeventMonitor() : socket_(NETLINK_KOBJECT_UEVENT, kKernelUeventGroup) {
    socket_.setReceiveBuffer(1024 * 1024);
    // Receive sender credentials (SCM_CREDENTIALS) so spoofed messages can be dropped.
    socket_.setOption(SOL_SOCKET, SO_PASSCRED, 1);
}

UeventMonitor::ReadStatus UeventMonitor::drain(const Handler& handler) {
    ReadStatus status = ReadStatus::Ok;
    char buf[kMaxUeventSize];
    char control[CMSG_SPACE(sizeof(ucred))];

    for (;;) {
        sockaddr_nl sender{};
        iovec iov{buf, sizeof(buf)};
        msghdr msg{};
        msg.msg_name = &sender;
        msg.msg_namelen = sizeof(sender);
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof(control);

        const ssize_t n = ::recvmsg(fd(), &msg, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == ENOBUFS) {
                logWarn("uevent receive buffer overflow (ENOBUFS) - some events were lost");
                status = ReadStatus::Overflow;
                continue;
            }
            logError("recvmsg(uevent) failed: ", std::strerror(errno));
            break;
        }
        if (msg.msg_flags & MSG_TRUNC) {
            logWarn("Dropping truncated uevent");
            continue;
        }

        // Only trust messages sent by the kernel (port id 0, uid 0).
        if (sender.nl_pid != 0) {
            logDebug("Dropping uevent from user space (pid ", sender.nl_pid, ")");
            continue;
        }
        const cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        if (cmsg && cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_CREDENTIALS) {
            ucred cred{};
            std::memcpy(&cred, CMSG_DATA(cmsg), sizeof(cred));
            if (cred.uid != 0) {
                logDebug("Dropping uevent from uid ", cred.uid);
                continue;
            }
        }

        if (auto ev = parse(buf, static_cast<size_t>(n))) handler(*ev);
    }
    return status;
}

std::optional<UeventMessage> UeventMonitor::parse(const char* buf, size_t len) {
    if (!buf || len == 0) return std::nullopt;

    // The "action@devpath" header is terminated by '\0'.
    const char* end = buf + len;
    const char* headerEnd = static_cast<const char*>(std::memchr(buf, '\0', len));
    if (!headerEnd) return std::nullopt;
    const std::string header(buf, headerEnd);
    // udevd messages start with "libudev" (binary format) -> ignore them.
    if (header.compare(0, 7, "libudev") == 0) return std::nullopt;
    const auto at = header.find('@');
    if (at == std::string::npos || at == 0) return std::nullopt;

    UeventMessage ev;
    for (const char* p = headerEnd + 1; p < end;) {
        const char* z = static_cast<const char*>(std::memchr(p, '\0', static_cast<size_t>(end - p)));
        const char* entryEnd = z ? z : end;
        const std::string entry(p, entryEnd);
        if (const auto eq = entry.find('='); eq != std::string::npos && eq > 0)
            ev.env.emplace(entry.substr(0, eq), entry.substr(eq + 1));
        p = entryEnd + 1;
    }

    auto get = [&ev](const char* key) {
        auto it = ev.env.find(key);
        return it == ev.env.end() ? std::string{} : it->second;
    };
    ev.action = get("ACTION");
    ev.devpath = get("DEVPATH");
    ev.subsystem = get("SUBSYSTEM");
    ev.devtype = get("DEVTYPE");
    ev.product = get("PRODUCT");
    if (ev.action.empty()) ev.action = header.substr(0, at);
    if (ev.devpath.empty()) ev.devpath = header.substr(at + 1);
    return ev;
}

std::optional<UsbId> UeventMonitor::parseProduct(const std::string& product) {
    const auto s1 = product.find('/');
    if (s1 == std::string::npos) return std::nullopt;
    const auto s2 = product.find('/', s1 + 1);
    auto vid = hex16(product.substr(0, s1));
    auto pid = hex16(product.substr(s1 + 1, s2 == std::string::npos ? std::string::npos : s2 - s1 - 1));
    if (!vid || !pid) return std::nullopt;
    return UsbId{*vid, *pid};
}

std::vector<UsbDeviceInfo> UeventMonitor::scanSysfs(const std::string& sysRoot) {
    std::vector<UsbDeviceInfo> result;
    const fs::path base = fs::path(sysRoot) / "bus/usb/devices";
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(base, ec)) {
        const fs::path dir = entry.path();
        // Devices only (they have idVendor); skip interfaces such as "1-1:1.0".
        if (!fs::exists(dir / "idVendor", ec)) continue;
        auto vid = hex16(readFirstLine(dir / "idVendor"));
        auto pid = hex16(readFirstLine(dir / "idProduct"));
        if (!vid || !pid) continue;

        // The uevent DEVPATH is the real path under /sys (without the "/sys" prefix).
        const fs::path real = fs::canonical(dir, ec);
        if (ec) continue;
        const std::string realStr = real.string();
        const std::string rootStr = fs::canonical(sysRoot, ec).string();
        std::string devpath = realStr.compare(0, rootStr.size(), rootStr) == 0 ? realStr.substr(rootStr.size())
                                                                               : realStr;
        result.push_back({std::move(devpath), UsbId{*vid, *pid}});
    }
    return result;
}

}  // namespace automotive::usb
