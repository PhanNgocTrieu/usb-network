/**
 * @file NetManagerClient.hpp
 * @brief D-Bus client for com.automotive.NetManager.
 *
 * All calls are asynchronous (callMethodAsync) so the usb-manager event
 * loop is never blocked when net-manager is slow to reply.
 */
#pragma once

#include "DbusCommon.hpp"

#include <functional>
#include <memory>
#include <string>

namespace automotive::usb {

/**
 * @brief Proxy for the com.automotive.NetManager.Control interface.
 *
 * Also watches org.freedesktop.DBus NameOwnerChanged so the owner can re-send
 * its desired state when net-manager restarts.
 */
class NetManagerClient {
public:
    /**
     * @brief Completion callback of an async call.
     * @param success true if the call succeeded and net-manager returned true.
     * @param error   Reason of the failure (D-Bus error or "returned false"); empty on success.
     */
    using ResultHandler = std::function<void(bool success, const std::string& error)>;

    /**
     * @brief Handler for the NetworkStateChanged signal.
     * @param iface Interface name, e.g. "usb0".
     * @param state dbus::kStateConnected or dbus::kStateDisconnected.
     */
    using StateHandler = std::function<void(const std::string& iface, const std::string& state)>;

    /// @brief Handler called when net-manager takes its bus name.
    using AppearedHandler = std::function<void()>;

    /**
     * @brief Creates the proxies and subscribes to the signals.
     * @param connection Bus connection; must outlive this object and be dispatched
     *                   by an event loop for replies and signals to arrive.
     * @throws sdbus::Error if a proxy or a signal subscription cannot be created.
     */
    explicit NetManagerClient(sdbus::IConnection& connection);

    /**
     * @brief Calls BringUpInterface(iface, ipCidr) asynchronously (timeout 5 s).
     * @param iface  Interface to bring up, e.g. "usb0".
     * @param ipCidr IPv4 address with prefix, e.g. "192.168.10.1/24".
     * @param done   Called exactly once with the result, from the event loop
     *               (or synchronously if the call cannot even be sent).
     */
    void bringUpInterface(const std::string& iface, const std::string& ipCidr, ResultHandler done);

    /**
     * @brief Calls BringDownInterface(iface) asynchronously (timeout 5 s).
     * @param iface Interface to bring down.
     * @param done  Called exactly once with the result (see bringUpInterface()).
     */
    void bringDownInterface(const std::string& iface, ResultHandler done);

    /**
     * @brief Sets the handler for the NetworkStateChanged signal.
     * @param h Handler (replaces the previous one).
     */
    void setStateHandler(StateHandler h) { stateHandler_ = std::move(h); }

    /**
     * @brief Sets the handler called when net-manager (re)appears on the bus.
     * @param h Handler (replaces the previous one).
     */
    void setAppearedHandler(AppearedHandler h) { appearedHandler_ = std::move(h); }

private:
    std::unique_ptr<sdbus::IProxy> proxy_;     ///< com.automotive.NetManager object.
    std::unique_ptr<sdbus::IProxy> busProxy_;  ///< org.freedesktop.DBus (NameOwnerChanged).
    StateHandler stateHandler_;                ///< See setStateHandler().
    AppearedHandler appearedHandler_;          ///< See setAppearedHandler().
};

}  // namespace automotive::usb
