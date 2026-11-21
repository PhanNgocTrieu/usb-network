/**
 * @file RouteConfigurator.hpp
 * @brief Configures link/IP directly with the kernel via NETLINK_ROUTE.
 *
 * Fully replaces calling "ip link set ... up" / "ip addr add ..." through system().
 * All operations need CAP_NET_ADMIN.
 */
#pragma once

#include "NetlinkSocket.hpp"

#include <netinet/in.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace automotive::net {

/// @brief IPv4 address with prefix length, e.g. 192.168.10.1/24.
struct Ipv4Cidr {
    in_addr address{};      ///< Address in network byte order.
    uint8_t prefixLen = 0;  ///< Prefix length, 1-32.

    /**
     * @brief Parses "a.b.c.d/len".
     * @param text Text such as "192.168.10.1/24".
     * @return The parsed value, or std::nullopt if the address is not IPv4,
     *         the prefix is missing, or it is outside 1-32.
     */
    static std::optional<Ipv4Cidr> parse(const std::string& text);

    /**
     * @brief Formats back to text.
     * @return "a.b.c.d/len".
     */
    std::string toString() const;
};

/// @brief Result of a RouteConfigurator operation: ok, or an error message.
struct OpResult {
    bool ok = true;     ///< true on success.
    std::string error;  ///< Human readable reason when @c ok is false.
    int errnum = 0;     ///< errno reported by the kernel (0 if none).

    /// @brief Creates a successful result.
    static OpResult success() { return {}; }

    /**
     * @brief Creates a failed result.
     * @param msg    Error message.
     * @param errnum errno value, if known.
     */
    static OpResult failure(std::string msg, int errnum = 0) { return {false, std::move(msg), errnum}; }

    /// @brief Returns true on success, so results can be tested with if (r).
    explicit operator bool() const { return ok; }
};

/**
 * @brief Synchronous rtnetlink client: every call sends one request and waits for the kernel reply.
 *
 * Replies are waited for at most 2 seconds (SO_RCVTIMEO).
 */
class RouteConfigurator {
public:
    /**
     * @brief Opens a blocking NETLINK_ROUTE socket and enables extended error messages.
     * @throws std::system_error if the socket cannot be opened.
     */
    RouteConfigurator();

    /**
     * @brief Brings an interface up with exactly one IPv4 address.
     *
     * Steps: set IFF_UP, remove other IPv4 addresses, then add @p cidr
     * (RTM_NEWADDR with NLM_F_REPLACE). Calling it again with the same
     * arguments succeeds without changes (idempotent).
     *
     * @param iface Interface name, e.g. "usb0".
     * @param cidr  Address to assign.
     * @return Success, or the first error (e.g. interface missing, EPERM).
     */
    OpResult bringUp(const std::string& iface, const Ipv4Cidr& cidr);

    /**
     * @brief Removes every IPv4 address (RTM_DELADDR), then sets the interface DOWN.
     * @param iface Interface name.
     * @return Success, or the first error.
     */
    OpResult bringDown(const std::string& iface);

    /// @name Basic operations (public so they can be tested independently)
    /// @{

    /**
     * @brief Sets or clears IFF_UP (RTM_NEWLINK).
     * @param ifindex Interface index (see ifIndex()).
     * @param up      true for UP, false for DOWN.
     * @return Success or the kernel error.
     */
    OpResult setLinkUp(int ifindex, bool up);

    /**
     * @brief Adds or replaces an IPv4 address (RTM_NEWADDR, NLM_F_CREATE | NLM_F_REPLACE).
     *
     * The broadcast address is derived from the prefix (not for /31 and /32).
     *
     * @param ifindex Interface index.
     * @param cidr    Address to add.
     * @return Success or the kernel error.
     */
    OpResult addAddress(int ifindex, const Ipv4Cidr& cidr);

    /**
     * @brief Removes an IPv4 address (RTM_DELADDR).
     * @param ifindex Interface index.
     * @param cidr    Address to remove.
     * @return Success (also when the address did not exist) or the kernel error.
     */
    OpResult deleteAddress(int ifindex, const Ipv4Cidr& cidr);

    /**
     * @brief Lists the IPv4 addresses of an interface (RTM_GETADDR dump).
     * @param ifindex Interface index.
     * @param out     Cleared, then filled with the addresses found.
     * @return Success or the kernel error.
     */
    OpResult listAddresses(int ifindex, std::vector<Ipv4Cidr>& out);
    /// @}

    /**
     * @brief Looks up an interface index by name.
     * @param iface Interface name.
     * @return The index, or 0 if the interface does not exist or the name is
     *         empty / longer than IFNAMSIZ-1.
     */
    static int ifIndex(const std::string& iface);

private:
    /**
     * @brief Sends one request and waits for its ACK.
     *
     * Sets sequence number, NLM_F_REQUEST and NLM_F_ACK on the request, then
     * reads replies until the matching NLMSG_ERROR arrives (error = 0 means ACK).
     *
     * @param request Complete Netlink message (starts with nlmsghdr); modified in place.
     * @param len     Size of the message in bytes.
     * @return Success, or the kernel error (with extack text when available).
     */
    OpResult transact(void* request, uint32_t len);

    /// @brief Returns a new sequence number for the next request.
    uint32_t nextSeq() { return ++seq_; }

    NetlinkSocket socket_;  ///< Blocking NETLINK_ROUTE socket.
    uint32_t portId_ = 0;   ///< Our port id, used to match replies.
    uint32_t seq_ = 0;      ///< Last sequence number used.
};

}  // namespace automotive::net
