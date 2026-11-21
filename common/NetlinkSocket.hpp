/**
 * @file NetlinkSocket.hpp
 * @brief RAII wrapper owning a Netlink socket file descriptor.
 *
 * The socket is opened with SOCK_CLOEXEC | SOCK_NONBLOCK (suited to an event loop)
 * and closed automatically when the object is destroyed, so no fd can leak.
 */
#pragma once

#include <linux/netlink.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace automotive {

/**
 * @brief Move-only owner of an AF_NETLINK socket.
 */
class NetlinkSocket {
public:
    /// @brief Creates an empty (invalid) socket object.
    NetlinkSocket() = default;

    /**
     * @brief Opens and binds a Netlink socket.
     * @param protocol Netlink family: NETLINK_KOBJECT_UEVENT, NETLINK_ROUTE, ...
     * @param groups   Bitmask of multicast groups to join (0 = none).
     * @param blocking true for a blocking socket (synchronous request/ack),
     *                 false for a non-blocking one (event loop).
     * @throws std::system_error if socket() or bind() fails.
     */
    NetlinkSocket(int protocol, unsigned groups, bool blocking = false) {
        int type = SOCK_RAW | SOCK_CLOEXEC;
        if (!blocking) type |= SOCK_NONBLOCK;
        fd_ = ::socket(AF_NETLINK, type, protocol);
        if (fd_ < 0) throwErrno("socket(AF_NETLINK)");

        sockaddr_nl addr{};
        addr.nl_family = AF_NETLINK;
        addr.nl_pid = 0;  // let the kernel assign the port id
        addr.nl_groups = groups;
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            const int err = errno;
            ::close(fd_);
            fd_ = -1;
            throw std::system_error(err, std::generic_category(), "bind(AF_NETLINK)");
        }
    }

    /// @brief Closes the socket.
    ~NetlinkSocket() { reset(); }

    NetlinkSocket(const NetlinkSocket&) = delete;
    NetlinkSocket& operator=(const NetlinkSocket&) = delete;

    /// @brief Takes ownership of @p other's descriptor; @p other becomes invalid.
    NetlinkSocket(NetlinkSocket&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    /**
     * @brief Closes the current descriptor and takes ownership of @p other's.
     * @return *this
     */
    NetlinkSocket& operator=(NetlinkSocket&& other) noexcept {
        if (this != &other) {
            reset();
            fd_ = std::exchange(other.fd_, -1);
        }
        return *this;
    }

    /// @brief Returns the raw file descriptor (-1 if invalid). Ownership is kept.
    int fd() const noexcept { return fd_; }
    /// @brief Returns true if the socket is open.
    bool valid() const noexcept { return fd_ >= 0; }
    /// @brief Same as valid().
    explicit operator bool() const noexcept { return valid(); }

    /**
     * @brief Returns the port id the kernel assigned at bind() time.
     *
     * Kernel replies carry this value in nlmsg_pid, so it is used to match them.
     *
     * @return The Netlink port id.
     * @throws std::system_error if getsockname() fails.
     */
    unsigned portId() const {
        sockaddr_nl addr{};
        socklen_t len = sizeof(addr);
        if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len) < 0)
            throwErrno("getsockname(AF_NETLINK)");
        return addr.nl_pid;
    }

    /**
     * @brief Enlarges the receive buffer to reduce the risk of ENOBUFS during event storms.
     *
     * Tries SO_RCVBUFFORCE first (needs CAP_NET_ADMIN, can exceed net.core.rmem_max),
     * then falls back to SO_RCVBUF. Failures are ignored.
     *
     * @param bytes Requested buffer size in bytes.
     */
    void setReceiveBuffer(int bytes) const {
        if (::setsockopt(fd_, SOL_SOCKET, SO_RCVBUFFORCE, &bytes, sizeof(bytes)) < 0)
            (void)::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
    }

    /**
     * @brief Sets an integer socket option.
     * @param level Option level, e.g. SOL_SOCKET or SOL_NETLINK.
     * @param name  Option name, e.g. SO_PASSCRED.
     * @param value Option value.
     * @throws std::system_error if setsockopt() fails.
     */
    void setOption(int level, int name, int value) const {
        if (::setsockopt(fd_, level, name, &value, sizeof(value)) < 0)
            throwErrno("setsockopt");
    }

    /// @brief Closes the socket now (safe to call on an invalid socket).
    void reset() noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    /**
     * @brief Throws std::system_error built from the current errno.
     * @param what Name of the failed call, used in the exception message.
     */
    [[noreturn]] static void throwErrno(const char* what) {
        throw std::system_error(errno, std::generic_category(), what);
    }

    int fd_ = -1;  ///< Owned descriptor, -1 when invalid.
};

}  // namespace automotive
