/**
 * @file DbusCommon.hpp
 * @brief Shared D-Bus constants and an sdbus-c++ v1/v2 compatibility layer.
 *
 * Ubuntu 22.04/24.04 ship sdbus-c++ 1.x, newer releases ship 2.x.
 * The v2 API uses strong types (ServiceName, ObjectPath, ...) and error callbacks
 * taking std::optional<sdbus::Error>; v1 uses std::string and const sdbus::Error*.
 * CMake detects the version and defines @c AUTO_SDBUS_V2 (0 or 1).
 */
#pragma once

// <algorithm> must come first: the sdbus-c++ 1.4 headers use std::copy_n without
// including it, which fails to compile with GCC >= 13.
#include <algorithm>
#include <sdbus-c++/sdbus-c++.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#include <cstdint>
#include <cstring>
#include <ctime>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace automotive::dbus {

/// @name D-Bus names (see dbus-interfaces/com.automotive.NetManager.xml)
/// @{
inline constexpr const char* kServiceName = "com.automotive.NetManager";       ///< Well-known bus name.
inline constexpr const char* kObjectPath = "/com/automotive/NetManager";       ///< Object path.
inline constexpr const char* kInterface = "com.automotive.NetManager.Control";  ///< Interface name.

inline constexpr const char* kMethodBringUp = "BringUpInterface";          ///< Method (ss) -> b.
inline constexpr const char* kMethodBringDown = "BringDownInterface";      ///< Method (s) -> b.
inline constexpr const char* kSignalStateChanged = "NetworkStateChanged";  ///< Signal (ss).
/// @}

/// @name Values of the @c state argument of NetworkStateChanged
/// @{
inline constexpr const char* kStateConnected = "CONNECTED";        ///< Interface is UP with its IP.
inline constexpr const char* kStateDisconnected = "DISCONNECTED";  ///< Interface is DOWN, IPs removed.
/// @}

#if AUTO_SDBUS_V2
/// @brief Type of the error argument of async reply callbacks (empty = success).
using AsyncError = std::optional<sdbus::Error>;
/**
 * @brief Wraps a string into the type sdbus-c++ expects for a bus name.
 * @param s Bus name, e.g. kServiceName.
 * @return sdbus::ServiceName (v2) or the string itself (v1).
 */
inline sdbus::ServiceName serviceName(const std::string& s) { return sdbus::ServiceName{s}; }
/**
 * @brief Wraps a string into the type sdbus-c++ expects for an object path.
 * @param s Object path, e.g. kObjectPath.
 * @return sdbus::ObjectPath (v2) or the string itself (v1).
 */
inline sdbus::ObjectPath objectPath(const std::string& s) { return sdbus::ObjectPath{s}; }
#else
/// @brief Type of the error argument of async reply callbacks (nullptr = success).
using AsyncError = const sdbus::Error*;
/// @copydoc serviceName
inline std::string serviceName(const std::string& s) { return s; }
/// @copydoc objectPath
inline std::string objectPath(const std::string& s) { return s; }
#endif

/**
 * @brief Tells whether an async reply carried an error.
 * @param e Error argument received in an uponReplyInvoke() callback.
 * @return true if the call failed.
 */
inline bool hasError(const AsyncError& e) { return static_cast<bool>(e); }

/**
 * @brief Formats an async reply error for logging.
 * @param e Error argument received in an uponReplyInvoke() callback.
 * @return "org.freedesktop.DBus.Error.X: message", or an empty string if there is no error.
 */
inline std::string errorText(const AsyncError& e) {
    if (!e) return {};
    return e->getName() + ": " + e->getMessage();
}

/**
 * @brief A D-Bus connection attached to the daemon's sd-event loop.
 *
 *  - sdbus-c++ 2.x: create the sd_bus ourselves, call sd_bus_attach_event(), then
 *    hand it to sdbus-c++ via createBusConnection(sd_bus*).
 *  - sdbus-c++ 1.x (1.1 on Ubuntu 22.04 has neither attachSdEventLoop nor
 *    createBusConnection(sd_bus*)): use getEventLoopPollData() +
 *    processPendingRequest() to "bridge" into sd-event (1 io source + 1 timer).
 *
 * Use operator* / operator-> to reach the sdbus::IConnection.
 */
class Connection {
public:
    /**
     * @brief Connects to the bus and attaches the connection to @p event.
     * @param sessionBus true for the session (user) bus, false for the system bus.
     * @param event      Event loop that will dispatch D-Bus traffic; must outlive this object.
     * @throws std::runtime_error if the bus cannot be opened or attached.
     * @throws sdbus::Error on sdbus-c++ 1.x connection failures.
     */
    Connection(bool sessionBus, sd_event* event) {
#if AUTO_SDBUS_V2
        sd_bus* bus = nullptr;
        int r = sessionBus ? sd_bus_open_user(&bus) : sd_bus_open_system(&bus);
        if (r < 0) throwErr(std::string("Cannot connect to the ") + (sessionBus ? "session" : "system") + " bus", r);
        r = sd_bus_attach_event(bus, event, SD_EVENT_PRIORITY_NORMAL);
        if (r < 0) {
            sd_bus_unref(bus);
            throwErr("sd_bus_attach_event", r);
        }
        conn_ = sdbus::createBusConnection(bus);  // IConnection owns the sd_bus from here on
#else
        conn_ = sessionBus ? sdbus::createSessionBusConnection() : sdbus::createSystemBusConnection();
        const auto pd = conn_->getEventLoopPollData();
        int r = sd_event_add_io(event, &io_, pd.fd, static_cast<uint32_t>(pd.events), &Connection::onEvent, this);
        if (r < 0) throwErr("sd_event_add_io(dbus)", r);
        sd_event_source_set_prepare(io_, &Connection::onPrepare);
        r = sd_event_add_time(event, &timer_, CLOCK_MONOTONIC, UINT64_MAX, 0, &Connection::onTimer, this);
        if (r < 0) throwErr("sd_event_add_time(dbus)", r);
        sd_event_source_set_enabled(timer_, SD_EVENT_OFF);
#endif
    }

    /// @brief Detaches from the event loop and closes the connection.
    ~Connection() {
#if !AUTO_SDBUS_V2
        if (timer_) sd_event_source_disable_unref(timer_);
        if (io_) sd_event_source_disable_unref(io_);
#endif
    }

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    /// @brief Returns the underlying sdbus-c++ connection.
    sdbus::IConnection& operator*() const { return *conn_; }
    /// @brief Gives member access to the underlying sdbus-c++ connection.
    sdbus::IConnection* operator->() const { return conn_.get(); }

private:
    /**
     * @brief Throws std::runtime_error for a failed sd-bus/sd-event call.
     * @param what Description of the failed step.
     * @param r    Negative errno returned by the call.
     */
    [[noreturn]] static void throwErr(const std::string& what, int r) {
        throw std::runtime_error(what + ": " + std::strerror(-r));
    }

#if !AUTO_SDBUS_V2
    /// @brief Dispatches every pending D-Bus message (sdbus-c++ 1.x bridge only).
    void process() {
        try {
            while (conn_->processPendingRequest()) {
            }
        } catch (const sdbus::Error&) {
            // An error while processing one message must not stop the event loop.
        }
    }
    /**
     * @brief Prepare callback run before each epoll iteration (sdbus-c++ 1.x bridge only).
     *
     * Updates the awaited events (POLLIN/POLLOUT) and re-arms the timer with the
     * next sd-bus timeout, because both change as messages are queued.
     *
     * @param userdata Pointer to the owning Connection.
     * @return Always 0.
     */
    static int onPrepare(sd_event_source*, void* userdata) {
        auto* self = static_cast<Connection*>(userdata);
        const auto pd = self->conn_->getEventLoopPollData();
        sd_event_source_set_io_events(self->io_, static_cast<uint32_t>(pd.events));
        if (pd.timeout_usec == UINT64_MAX) {
            sd_event_source_set_enabled(self->timer_, SD_EVENT_OFF);
        } else {
            sd_event_source_set_time(self->timer_, pd.timeout_usec);  // absolute CLOCK_MONOTONIC
            sd_event_source_set_enabled(self->timer_, SD_EVENT_ONESHOT);
        }
        return 0;
    }
    /**
     * @brief I/O callback: the bus socket is ready (sdbus-c++ 1.x bridge only).
     * @param userdata Pointer to the owning Connection.
     * @return Always 0.
     */
    static int onEvent(sd_event_source*, int, uint32_t, void* userdata) {
        static_cast<Connection*>(userdata)->process();
        return 0;
    }
    /**
     * @brief Timer callback: an sd-bus timeout expired, e.g. a method call timed out
     *        (sdbus-c++ 1.x bridge only).
     * @param userdata Pointer to the owning Connection.
     * @return Always 0.
     */
    static int onTimer(sd_event_source*, uint64_t, void* userdata) {
        static_cast<Connection*>(userdata)->process();
        return 0;
    }

    sd_event_source* io_ = nullptr;     ///< Watches the bus socket.
    sd_event_source* timer_ = nullptr;  ///< Fires on sd-bus timeouts.
#endif
    std::unique_ptr<sdbus::IConnection> conn_;  ///< The sdbus-c++ connection.
};

}  // namespace automotive::dbus
