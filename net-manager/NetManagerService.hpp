/**
 * @file NetManagerService.hpp
 * @brief Implements the com.automotive.NetManager.Control D-Bus interface.
 */
#pragma once

#include "DbusCommon.hpp"
#include "RouteConfigurator.hpp"

#include <map>
#include <memory>
#include <set>
#include <string>

namespace automotive::net {

/**
 * @brief D-Bus object /com/automotive/NetManager.
 *
 * Validates each request, applies it with RouteConfigurator and emits
 * NetworkStateChanged on success. Methods never throw to the caller: every
 * failure is logged and reported as @c false.
 */
class NetManagerService {
public:
    /**
     * @brief Registers the object, its two methods and its signal on @p connection.
     *
     * The bus name is NOT requested here; do that afterwards so no call arrives
     * before the object exists.
     *
     * @param connection    Bus connection; must outlive this object.
     * @param route         Kernel configurator used by the methods; must outlive this object.
     * @param allowedIfaces Interfaces that may be controlled over D-Bus.
     *                      Empty = allow any interface (not recommended).
     * @throws sdbus::Error if the object cannot be registered.
     */
    NetManagerService(sdbus::IConnection& connection, RouteConfigurator& route,
                      std::set<std::string> allowedIfaces);

    /// @name D-Bus methods
    /// @{

    /**
     * @brief D-Bus method BringUpInterface(s iface_name, s ip_cidr) -> b success.
     *
     * Sets the interface UP with @p ipCidr as its only IPv4 address, then emits
     * NetworkStateChanged(iface, "CONNECTED") before the reply is sent.
     *
     * @param ifaceName Interface name; must be in the allowed list.
     * @param ipCidr    IPv4 address with prefix, e.g. "192.168.10.1/24".
     * @return true on success; false if the name/CIDR is invalid, the interface
     *         is not allowed or does not exist, or the kernel refused.
     */
    bool BringUpInterface(const std::string& ifaceName, const std::string& ipCidr);

    /**
     * @brief D-Bus method BringDownInterface(s iface_name) -> b success.
     *
     * Removes all IPv4 addresses, sets the interface DOWN, then emits
     * NetworkStateChanged(iface, "DISCONNECTED"). If the interface no longer
     * exists (the driver removed it on unplug) it is already down: the signal is
     * emitted and true is returned.
     *
     * @param ifaceName Interface name; must be in the allowed list.
     * @return true on success or if the interface does not exist, false otherwise
     *         (see BringUpInterface()).
     */
    bool BringDownInterface(const std::string& ifaceName);
    /// @}

    /**
     * @brief Returns the last state emitted for each interface.
     * @return Map iface -> "CONNECTED" / "DISCONNECTED".
     */
    const std::map<std::string, std::string>& states() const { return states_; }

private:
    /**
     * @brief Validates an interface name received over D-Bus.
     * @param ifaceName Name to check.
     * @return true if the name is well-formed (non-empty, < IFNAMSIZ, no '/')
     *         and allowed; false otherwise (the reason is logged).
     */
    bool checkInterface(const std::string& ifaceName) const;

    /**
     * @brief Records the new state and emits the NetworkStateChanged signal.
     *
     * Emission errors are logged, not thrown.
     *
     * @param ifaceName Interface name.
     * @param state     dbus::kStateConnected or dbus::kStateDisconnected.
     */
    void emitNetworkStateChanged(const std::string& ifaceName, const std::string& state);

    RouteConfigurator& route_;                   ///< Applies changes to the kernel.
    std::set<std::string> allowedIfaces_;        ///< Empty = any interface.
    std::map<std::string, std::string> states_;  ///< Last emitted state per interface.
    std::unique_ptr<sdbus::IObject> object_;     ///< The registered D-Bus object.
};

}  // namespace automotive::net
