/**
 * @file NetManagerService.cpp
 * @brief Implementation of NetManagerService (see NetManagerService.hpp).
 */
#include "NetManagerService.hpp"

#include "Logger.hpp"

#include <net/if.h>

namespace automotive::net {

using namespace automotive::dbus;

NetManagerService::NetManagerService(sdbus::IConnection& connection, RouteConfigurator& route,
                                     std::set<std::string> allowedIfaces)
    : route_(route),
      allowedIfaces_(std::move(allowedIfaces)),
      object_(sdbus::createObject(connection, objectPath(kObjectPath))) {
    auto bringUp = [this](const std::string& iface, const std::string& cidr) { return BringUpInterface(iface, cidr); };
    auto bringDown = [this](const std::string& iface) { return BringDownInterface(iface); };

#if AUTO_SDBUS_V2
    object_
        ->addVTable(sdbus::registerMethod(kMethodBringUp)
                        .withInputParamNames("iface_name", "ip_cidr")
                        .withOutputParamNames("success")
                        .implementedAs(std::move(bringUp)),
                    sdbus::registerMethod(kMethodBringDown)
                        .withInputParamNames("iface_name")
                        .withOutputParamNames("success")
                        .implementedAs(std::move(bringDown)),
                    sdbus::registerSignal(kSignalStateChanged)
                        .withParameters<std::string, std::string>("iface_name", "state"))
        .forInterface(kInterface);
#else
    object_->registerMethod(kMethodBringUp)
        .onInterface(kInterface)
        .withInputParamNames("iface_name", "ip_cidr")
        .withOutputParamNames("success")
        .implementedAs(std::move(bringUp));
    object_->registerMethod(kMethodBringDown)
        .onInterface(kInterface)
        .withInputParamNames("iface_name")
        .withOutputParamNames("success")
        .implementedAs(std::move(bringDown));
    object_->registerSignal(kSignalStateChanged)
        .onInterface(kInterface)
        .withParameters<std::string, std::string>("iface_name", "state");
    object_->finishRegistration();
#endif
}

bool NetManagerService::checkInterface(const std::string& ifaceName) const {
    if (ifaceName.empty() || ifaceName.size() >= IF_NAMESIZE || ifaceName.find('/') != std::string::npos) {
        logWarn("Invalid interface name: '", ifaceName, "'");
        return false;
    }
    if (!allowedIfaces_.empty() && allowedIfaces_.count(ifaceName) == 0) {
        logWarn("Refusing to control interface '", ifaceName, "' (not in the allowed list)");
        return false;
    }
    return true;
}

bool NetManagerService::BringUpInterface(const std::string& ifaceName, const std::string& ipCidr) {
    logInfo("[D-Bus] ", kMethodBringUp, "(\"", ifaceName, "\", \"", ipCidr, "\")");
    if (!checkInterface(ifaceName)) return false;

    const auto cidr = Ipv4Cidr::parse(ipCidr);
    if (!cidr) {
        logWarn("Invalid IPv4/CIDR address: '", ipCidr, "'");
        return false;
    }

    if (auto r = route_.bringUp(ifaceName, *cidr); !r) {
        logError(r.error);
        return false;
    }
    emitNetworkStateChanged(ifaceName, kStateConnected);
    return true;
}

bool NetManagerService::BringDownInterface(const std::string& ifaceName) {
    logInfo("[D-Bus] ", kMethodBringDown, "(\"", ifaceName, "\")");
    if (!checkInterface(ifaceName)) return false;

    // Unplugging a phone makes the driver delete the interface, often before the
    // USB removal is processed. An interface that no longer exists is down.
    if (RouteConfigurator::ifIndex(ifaceName) == 0) {
        logInfo("Interface '", ifaceName, "' no longer exists - already down");
        emitNetworkStateChanged(ifaceName, kStateDisconnected);
        return true;
    }

    if (auto r = route_.bringDown(ifaceName); !r) {
        logError(r.error);
        return false;
    }
    emitNetworkStateChanged(ifaceName, kStateDisconnected);
    return true;
}

void NetManagerService::emitNetworkStateChanged(const std::string& ifaceName, const std::string& state) {
    states_[ifaceName] = state;
    try {
        object_->emitSignal(kSignalStateChanged).onInterface(kInterface).withArguments(ifaceName, state);
        logInfo("[D-Bus] Emit ", kSignalStateChanged, "(\"", ifaceName, "\", \"", state, "\")");
    } catch (const sdbus::Error& e) {
        logError("Failed to emit signal: ", e.getMessage());
    }
}

}  // namespace automotive::net
