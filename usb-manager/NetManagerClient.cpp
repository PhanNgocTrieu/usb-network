/**
 * @file NetManagerClient.cpp
 * @brief Implementation of NetManagerClient (see NetManagerClient.hpp).
 */
#include "NetManagerClient.hpp"

#include "Logger.hpp"

#include <chrono>

namespace automotive::usb {

namespace {
/// Maximum time to wait for a net-manager reply before the call fails.
constexpr auto kCallTimeout = std::chrono::seconds(5);
}

NetManagerClient::NetManagerClient(sdbus::IConnection& connection)
    : proxy_(sdbus::createProxy(connection, dbus::serviceName(dbus::kServiceName),
                                dbus::objectPath(dbus::kObjectPath))),
      busProxy_(sdbus::createProxy(connection, dbus::serviceName("org.freedesktop.DBus"),
                                   dbus::objectPath("/org/freedesktop/DBus"))) {
    proxy_->uponSignal(dbus::kSignalStateChanged)
        .onInterface(dbus::kInterface)
        .call([this](const std::string& iface, const std::string& state) {
            logInfo("[D-Bus] Signal ", dbus::kSignalStateChanged, "(\"", iface, "\", \"", state, "\")");
            if (stateHandler_) stateHandler_(iface, state);
        });

    busProxy_->uponSignal("NameOwnerChanged")
        .onInterface("org.freedesktop.DBus")
        .call([this](const std::string& name, const std::string& /*oldOwner*/, const std::string& newOwner) {
            if (name != dbus::kServiceName) return;
            if (newOwner.empty()) {
                logWarn("[D-Bus] ", dbus::kServiceName, " left the bus");
            } else {
                logInfo("[D-Bus] ", dbus::kServiceName, " appeared on the bus (", newOwner, ")");
                if (appearedHandler_) appearedHandler_();
            }
        });

#if !AUTO_SDBUS_V2
    proxy_->finishRegistration();
    busProxy_->finishRegistration();
#endif
}

void NetManagerClient::bringUpInterface(const std::string& iface, const std::string& ipCidr, ResultHandler done) {
    logInfo("[D-Bus] Calling ", dbus::kMethodBringUp, "(\"", iface, "\", \"", ipCidr, "\")");
    try {
        proxy_->callMethodAsync(dbus::kMethodBringUp)
            .onInterface(dbus::kInterface)
            .withTimeout(kCallTimeout)
            .withArguments(iface, ipCidr)
            .uponReplyInvoke([done = std::move(done)](dbus::AsyncError err, bool success) {
                if (dbus::hasError(err)) done(false, dbus::errorText(err));
                else done(success, success ? "" : "net-manager returned false");
            });
    } catch (const sdbus::Error& e) {
        done(false, e.getName() + ": " + e.getMessage());
    }
}

void NetManagerClient::bringDownInterface(const std::string& iface, ResultHandler done) {
    logInfo("[D-Bus] Calling ", dbus::kMethodBringDown, "(\"", iface, "\")");
    try {
        proxy_->callMethodAsync(dbus::kMethodBringDown)
            .onInterface(dbus::kInterface)
            .withTimeout(kCallTimeout)
            .withArguments(iface)
            .uponReplyInvoke([done = std::move(done)](dbus::AsyncError err, bool success) {
                if (dbus::hasError(err)) done(false, dbus::errorText(err));
                else done(success, success ? "" : "net-manager returned false");
            });
    } catch (const sdbus::Error& e) {
        done(false, e.getName() + ": " + e.getMessage());
    }
}

}  // namespace automotive::usb
