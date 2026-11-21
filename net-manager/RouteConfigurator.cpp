/**
 * @file RouteConfigurator.cpp
 * @brief Implementation of RouteConfigurator and Ipv4Cidr (see RouteConfigurator.hpp).
 */
#include "RouteConfigurator.hpp"

#include "Logger.hpp"

#include <arpa/inet.h>
#include <linux/if_addr.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <cerrno>
#include <cstring>
#include <vector>

#ifndef NETLINK_EXT_ACK
/// Socket option asking for extended ACK messages (missing from old kernel headers).
#define NETLINK_EXT_ACK 11
#endif
#ifndef NETLINK_CAP_ACK
/// Socket option omitting the request payload from ACKs (missing from old kernel headers).
#define NETLINK_CAP_ACK 10
#endif

namespace automotive::net {

namespace {

/**
 * @brief Netlink message builder: nlmsghdr + protocol family header + list of rtattr.
 *
 * Usage: construct, putHeader() once, addAttr() any number of times, then send
 * data() / size(). Pointers obtained from hdr() are invalidated by later appends.
 */
class NlMessage {
public:
    /**
     * @brief Starts a message with an empty nlmsghdr.
     * @param type  Message type, e.g. RTM_NEWADDR.
     * @param flags Extra NLM_F_* flags (NLM_F_REQUEST/ACK are added by transact()).
     */
    NlMessage(uint16_t type, uint16_t flags) : buf_(NLMSG_HDRLEN, 0) {
        hdr()->nlmsg_type = type;
        hdr()->nlmsg_flags = flags;
    }

    /**
     * @brief Appends the family-specific header (ifinfomsg, ifaddrmsg, ...), padded to NLMSG_ALIGNTO.
     * @tparam T     Header struct type.
     * @param value Header to copy.
     */
    template <typename T>
    void putHeader(const T& value) {
        const size_t off = buf_.size();
        buf_.resize(off + NLMSG_ALIGN(sizeof(T)), 0);
        std::memcpy(buf_.data() + off, &value, sizeof(T));
    }

    /**
     * @brief Appends one rtattr, padded to RTA_ALIGNTO.
     * @param type Attribute type, e.g. IFA_LOCAL.
     * @param data Attribute payload.
     * @param len  Payload size in bytes.
     */
    void addAttr(uint16_t type, const void* data, size_t len) {
        const size_t off = buf_.size();
        buf_.resize(off + RTA_SPACE(len), 0);
        auto* rta = reinterpret_cast<rtattr*>(buf_.data() + off);
        rta->rta_type = type;
        rta->rta_len = static_cast<unsigned short>(RTA_LENGTH(len));
        std::memcpy(RTA_DATA(rta), data, len);
    }

    /// @brief Returns the message header (invalidated by later appends).
    nlmsghdr* hdr() { return reinterpret_cast<nlmsghdr*>(buf_.data()); }

    /**
     * @brief Finalises nlmsg_len and returns the bytes to send.
     * @return Pointer to the message (valid until the next append).
     */
    void* data() {
        hdr()->nlmsg_len = static_cast<uint32_t>(buf_.size());
        return buf_.data();
    }
    /// @brief Returns the current message size in bytes.
    uint32_t size() const { return static_cast<uint32_t>(buf_.size()); }

private:
    std::vector<char> buf_;  ///< Message bytes.
};

/**
 * @brief Converts an interface index to its name for log messages.
 * @param ifindex Interface index.
 * @return The name, or the index as text if it no longer exists.
 */
std::string ifName(int ifindex) {
    char name[IF_NAMESIZE] = {};
    return if_indextoname(static_cast<unsigned>(ifindex), name) ? name : std::to_string(ifindex);
}

/**
 * @brief Extracts the extended error message (extack) the kernel attaches to NLMSG_ERROR.
 * @param nh An NLMSG_ERROR message.
 * @return Text of NLMSGERR_ATTR_MSG, e.g. "Unknown device type", or an empty string.
 */
std::string extAckMessage(const nlmsghdr* nh) {
    if (!(nh->nlmsg_flags & NLM_F_ACK_TLVS)) return {};
    const auto* err = static_cast<const nlmsgerr*>(NLMSG_DATA(nh));
    // With NETLINK_CAP_ACK the original request payload is omitted -> TLVs follow nlmsgerr directly.
    size_t offset = NLMSG_HDRLEN + sizeof(nlmsgerr);
    if (!(nh->nlmsg_flags & NLM_F_CAPPED)) offset += err->msg.nlmsg_len - NLMSG_HDRLEN;
    if (offset >= nh->nlmsg_len) return {};
    const char* base = reinterpret_cast<const char*>(nh);
    int remaining = static_cast<int>(nh->nlmsg_len - offset);
    for (auto* rta = reinterpret_cast<const rtattr*>(base + offset); RTA_OK(rta, remaining);
         rta = RTA_NEXT(rta, remaining)) {
        if (rta->rta_type == NLMSGERR_ATTR_MSG)
            return std::string(static_cast<const char*>(RTA_DATA(rta)), strnlen(static_cast<const char*>(RTA_DATA(rta)), RTA_PAYLOAD(rta)));
    }
    return {};
}

}  // namespace

// ---------------------------------------------------------------------------
// Ipv4Cidr
// ---------------------------------------------------------------------------
std::optional<Ipv4Cidr> Ipv4Cidr::parse(const std::string& text) {
    const auto slash = text.find('/');
    if (slash == std::string::npos) return std::nullopt;
    const std::string addr = text.substr(0, slash);
    const std::string prefix = text.substr(slash + 1);
    if (prefix.empty() || prefix.size() > 2) return std::nullopt;
    for (char c : prefix)
        if (c < '0' || c > '9') return std::nullopt;
    const int len = std::stoi(prefix);
    if (len < 1 || len > 32) return std::nullopt;

    Ipv4Cidr out;
    if (inet_pton(AF_INET, addr.c_str(), &out.address) != 1) return std::nullopt;
    out.prefixLen = static_cast<uint8_t>(len);
    return out;
}

std::string Ipv4Cidr::toString() const {
    char buf[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &address, buf, sizeof(buf));
    return std::string(buf) + "/" + std::to_string(prefixLen);
}

// ---------------------------------------------------------------------------
// RouteConfigurator
// ---------------------------------------------------------------------------
RouteConfigurator::RouteConfigurator() : socket_(NETLINK_ROUTE, 0, /*blocking=*/true) {
    portId_ = socket_.portId();
    // Never block forever waiting for the kernel.
    timeval tv{2, 0};
    setsockopt(socket_.fd(), SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    // Ask the kernel to include detailed error messages (Linux >= 4.12).
    int one = 1;
    setsockopt(socket_.fd(), SOL_NETLINK, NETLINK_CAP_ACK, &one, sizeof(one));
    setsockopt(socket_.fd(), SOL_NETLINK, NETLINK_EXT_ACK, &one, sizeof(one));
}

int RouteConfigurator::ifIndex(const std::string& iface) {
    if (iface.empty() || iface.size() >= IF_NAMESIZE) return 0;
    return static_cast<int>(if_nametoindex(iface.c_str()));
}

OpResult RouteConfigurator::transact(void* request, uint32_t len) {
    auto* req = static_cast<nlmsghdr*>(request);
    req->nlmsg_seq = nextSeq();
    req->nlmsg_pid = 0;
    req->nlmsg_flags |= NLM_F_REQUEST | NLM_F_ACK;

    sockaddr_nl kernel{};
    kernel.nl_family = AF_NETLINK;
    if (::sendto(socket_.fd(), request, len, 0, reinterpret_cast<sockaddr*>(&kernel), sizeof(kernel)) < 0)
        return OpResult::failure(std::string("sendto(NETLINK_ROUTE): ") + std::strerror(errno));

    alignas(nlmsghdr) char buf[16384];
    for (;;) {
        const ssize_t n = ::recv(socket_.fd(), buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return OpResult::failure(std::string("recv(NETLINK_ROUTE): ") + std::strerror(errno));
        }
        int remaining = static_cast<int>(n);
        for (auto* nh = reinterpret_cast<nlmsghdr*>(buf); NLMSG_OK(nh, remaining); nh = NLMSG_NEXT(nh, remaining)) {
            if (nh->nlmsg_seq != req->nlmsg_seq || nh->nlmsg_pid != portId_) continue;  // stale reply
            if (nh->nlmsg_type == NLMSG_ERROR) {
                const auto* err = static_cast<const nlmsgerr*>(NLMSG_DATA(nh));
                if (err->error == 0) return OpResult::success();
                std::string msg = std::strerror(-err->error);
                if (auto ext = extAckMessage(nh); !ext.empty()) msg += " (" + ext + ")";
                return OpResult::failure(msg, -err->error);
            }
        }
    }
}

OpResult RouteConfigurator::setLinkUp(int ifindex, bool up) {
    NlMessage msg(RTM_NEWLINK, 0);
    ifinfomsg ifi{};
    ifi.ifi_family = AF_UNSPEC;
    ifi.ifi_index = ifindex;
    ifi.ifi_flags = up ? IFF_UP : 0;
    ifi.ifi_change = IFF_UP;
    msg.putHeader(ifi);
    void* data = msg.data();
    auto r = transact(data, msg.size());
    if (!r) r.error = std::string("Setting link ") + ifName(ifindex) + (up ? " UP" : " DOWN") + " failed: " + r.error;
    return r;
}

OpResult RouteConfigurator::addAddress(int ifindex, const Ipv4Cidr& cidr) {
    // NLM_F_REPLACE: repeated calls still succeed (idempotent).
    NlMessage msg(RTM_NEWADDR, NLM_F_CREATE | NLM_F_REPLACE);
    ifaddrmsg ifa{};
    ifa.ifa_family = AF_INET;
    ifa.ifa_prefixlen = cidr.prefixLen;
    ifa.ifa_scope = RT_SCOPE_UNIVERSE;
    ifa.ifa_index = static_cast<uint32_t>(ifindex);
    msg.putHeader(ifa);
    msg.addAttr(IFA_LOCAL, &cidr.address, sizeof(cidr.address));
    msg.addAttr(IFA_ADDRESS, &cidr.address, sizeof(cidr.address));
    if (cidr.prefixLen < 31) {
        const uint32_t mask = cidr.prefixLen == 0 ? 0 : htonl(~((1u << (32 - cidr.prefixLen)) - 1));
        in_addr brd{};
        brd.s_addr = cidr.address.s_addr | ~mask;
        msg.addAttr(IFA_BROADCAST, &brd, sizeof(brd));
    }
    void* data = msg.data();
    auto r = transact(data, msg.size());
    if (!r) r.error = "Adding " + cidr.toString() + " to " + ifName(ifindex) + " failed: " + r.error;
    return r;
}

OpResult RouteConfigurator::deleteAddress(int ifindex, const Ipv4Cidr& cidr) {
    NlMessage msg(RTM_DELADDR, 0);
    ifaddrmsg ifa{};
    ifa.ifa_family = AF_INET;
    ifa.ifa_prefixlen = cidr.prefixLen;
    ifa.ifa_index = static_cast<uint32_t>(ifindex);
    msg.putHeader(ifa);
    msg.addAttr(IFA_LOCAL, &cidr.address, sizeof(cidr.address));
    void* data = msg.data();
    auto r = transact(data, msg.size());
    // Address already removed -> treat as success.
    if (!r && r.errnum == EADDRNOTAVAIL) return OpResult::success();
    if (!r) r.error = "Removing " + cidr.toString() + " from " + ifName(ifindex) + " failed: " + r.error;
    return r;
}

OpResult RouteConfigurator::listAddresses(int ifindex, std::vector<Ipv4Cidr>& out) {
    out.clear();
    NlMessage msg(RTM_GETADDR, NLM_F_REQUEST | NLM_F_DUMP);
    ifaddrmsg ifa{};
    ifa.ifa_family = AF_INET;
    msg.putHeader(ifa);
    auto* req = msg.hdr();
    req->nlmsg_seq = nextSeq();
    const uint32_t seq = req->nlmsg_seq;
    void* data = msg.data();

    sockaddr_nl kernel{};
    kernel.nl_family = AF_NETLINK;
    if (::sendto(socket_.fd(), data, msg.size(), 0, reinterpret_cast<sockaddr*>(&kernel), sizeof(kernel)) < 0)
        return OpResult::failure(std::string("sendto(RTM_GETADDR): ") + std::strerror(errno));

    alignas(nlmsghdr) char buf[32768];
    for (;;) {
        const ssize_t n = ::recv(socket_.fd(), buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return OpResult::failure(std::string("recv(RTM_GETADDR): ") + std::strerror(errno));
        }
        int remaining = static_cast<int>(n);
        for (auto* nh = reinterpret_cast<nlmsghdr*>(buf); NLMSG_OK(nh, remaining); nh = NLMSG_NEXT(nh, remaining)) {
            if (nh->nlmsg_seq != seq || nh->nlmsg_pid != portId_) continue;
            if (nh->nlmsg_type == NLMSG_DONE) return OpResult::success();
            if (nh->nlmsg_type == NLMSG_ERROR) {
                const auto* err = static_cast<const nlmsgerr*>(NLMSG_DATA(nh));
                if (err->error == 0) return OpResult::success();
                return OpResult::failure(std::string("RTM_GETADDR: ") + std::strerror(-err->error));
            }
            if (nh->nlmsg_type != RTM_NEWADDR) continue;

            const auto* a = static_cast<const ifaddrmsg*>(NLMSG_DATA(nh));
            if (a->ifa_family != AF_INET || static_cast<int>(a->ifa_index) != ifindex) continue;
            Ipv4Cidr entry;
            entry.prefixLen = a->ifa_prefixlen;
            bool found = false;
            int attrLen = static_cast<int>(IFA_PAYLOAD(nh));
            for (auto* rta = IFA_RTA(a); RTA_OK(rta, attrLen); rta = RTA_NEXT(rta, attrLen)) {
                if ((rta->rta_type == IFA_LOCAL || (rta->rta_type == IFA_ADDRESS && !found)) &&
                    RTA_PAYLOAD(rta) == sizeof(in_addr)) {
                    std::memcpy(&entry.address, RTA_DATA(rta), sizeof(in_addr));
                    found = true;
                }
            }
            if (found) out.push_back(entry);
        }
    }
}

OpResult RouteConfigurator::bringUp(const std::string& iface, const Ipv4Cidr& cidr) {
    const int idx = ifIndex(iface);
    if (idx == 0) return OpResult::failure("Interface '" + iface + "' does not exist");

    if (auto r = setLinkUp(idx, true); !r) return r;
    logInfo("[rtnetlink] ", iface, " -> UP");

    // Remove old IPv4 addresses that differ from the target so the state is always deterministic.
    std::vector<Ipv4Cidr> existing;
    if (auto r = listAddresses(idx, existing); r) {
        for (const auto& a : existing) {
            if (a.address.s_addr == cidr.address.s_addr && a.prefixLen == cidr.prefixLen) continue;
            if (auto d = deleteAddress(idx, a); d) logInfo("[rtnetlink] Removed old address ", a.toString(), " from ", iface);
            else logWarn(d.error);
        }
    } else {
        logWarn(r.error);
    }

    if (auto r = addAddress(idx, cidr); !r) return r;
    logInfo("[rtnetlink] ", iface, " <- ", cidr.toString(), " (RTM_NEWADDR)");
    return OpResult::success();
}

OpResult RouteConfigurator::bringDown(const std::string& iface) {
    const int idx = ifIndex(iface);
    if (idx == 0) return OpResult::failure("Interface '" + iface + "' does not exist");

    std::vector<Ipv4Cidr> existing;
    if (auto r = listAddresses(idx, existing); !r) return r;
    for (const auto& a : existing) {
        if (auto d = deleteAddress(idx, a); !d) return d;
        logInfo("[rtnetlink] Removed ", a.toString(), " from ", iface, " (RTM_DELADDR)");
    }

    if (auto r = setLinkUp(idx, false); !r) return r;
    logInfo("[rtnetlink] ", iface, " -> DOWN");
    return OpResult::success();
}

}  // namespace automotive::net
