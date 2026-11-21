/**
 * @file net-manager/main.cpp
 * @brief Entry point of net-manager-daemon.
 *
 * Provides the com.automotive.NetManager D-Bus service, receives requests to
 * bring network interfaces up/down and configures them directly with the
 * kernel via NETLINK_ROUTE.
 */

#include "DbusCommon.hpp"
#include "EventLoop.hpp"
#include "Logger.hpp"
#include "NetManagerService.hpp"
#include "RouteConfigurator.hpp"

#include <unistd.h>

#include <cstdlib>
#include <iostream>
#include <set>
#include <sstream>
#include <string>

using namespace automotive;
using namespace automotive::net;

/// @brief Command line handling of net-manager-daemon.
namespace automotive::net::daemon {

/// @brief Command line options of net-manager-daemon.
struct Options {
    std::set<std::string> allowedIfaces{"usb0"};  ///< --allow-iface: interfaces D-Bus clients may control.
    bool allowAnyIface = false;                   ///< --allow-any-iface: disable the interface check.
    bool sessionBus = false;                      ///< --session: use the session bus.
    bool verbose = false;                         ///< --verbose: enable debug logs.
};

/**
 * @brief Prints the command line help to stdout.
 * @param prog Program name (argv[0]).
 */
void usage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "  -I, --allow-iface LIST  Comma-separated interfaces that D-Bus clients may control\n"
              << "                          (default: usb0)\n"
              << "      --allow-any-iface   Allow controlling any interface (NOT recommended)\n"
              << "      --session           Use the D-Bus session bus instead of the system bus\n"
              << "  -v, --verbose           Enable debug logs\n"
              << "  -h, --help              Show this help\n"
              << "\n"
              << "Needs CAP_NET_ADMIN (e.g. run with sudo) and, on the system bus, the policy file\n"
              << "/etc/dbus-1/system.d/com.automotive.NetManager.conf.\n";
}

/**
 * @brief Parses the command line into @p o.
 *
 * The first --allow-iface replaces the default list; later ones add to it.
 * Prints the help and exits the process with status 0 on -h/--help.
 *
 * @param argc Argument count from main().
 * @param argv Argument vector from main().
 * @param o    Options to fill.
 * @throws std::invalid_argument on an unknown option or a missing option value.
 */
void parseArgs(int argc, char** argv, Options& o) {
    bool customList = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "-I" || a == "--allow-iface") {
            if (i + 1 >= argc) throw std::invalid_argument("Missing value for --allow-iface");
            if (!customList) {
                o.allowedIfaces.clear();
                customList = true;
            }
            std::stringstream ss(argv[++i]);
            for (std::string item; std::getline(ss, item, ',');)
                if (!item.empty()) o.allowedIfaces.insert(item);
        } else if (a == "--allow-any-iface") o.allowAnyIface = true;
        else if (a == "--session") o.sessionBus = true;
        else if (a == "-v" || a == "--verbose") o.verbose = true;
        else if (a == "-h" || a == "--help") { usage(argv[0]); std::exit(0); }
        else throw std::invalid_argument("Invalid option: " + a);
    }
}

}  // namespace automotive::net::daemon

using namespace automotive::net::daemon;

/**
 * @brief Parses options, registers the D-Bus object, takes the bus name and runs.
 * @param argc Argument count.
 * @param argv Arguments (see usage()).
 * @return EXIT_SUCCESS on a clean stop, EXIT_FAILURE on bad options, D-Bus errors
 *         (e.g. missing policy file) or other fatal errors.
 */
int main(int argc, char** argv) {
    Logger::instance().setTag("net-manager");
    Options opts;
    try {
        parseArgs(argc, argv, opts);
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        usage(argv[0]);
        return EXIT_FAILURE;
    }
    if (opts.verbose) Logger::instance().setMinLevel(LogLevel::Debug);
    if (opts.allowAnyIface) opts.allowedIfaces.clear();

    try {
        if (geteuid() != 0) logWarn("Not running as root - rtnetlink operations will fail without CAP_NET_ADMIN (run with sudo)");

        EventLoop loop;
        RouteConfigurator route;
        dbus::Connection connection(opts.sessionBus, loop.get());
        NetManagerService service(*connection, route, opts.allowedIfaces);
        // Only take the bus name AFTER the object is registered -> no client call is missed.
        connection->requestName(dbus::serviceName(dbus::kServiceName));

        std::string ifaces;
        for (const auto& i : opts.allowedIfaces) ifaces += (ifaces.empty() ? "" : ",") + i;
        logInfo("net-manager ready on the ", opts.sessionBus ? "session" : "system", " bus: ", dbus::kServiceName,
                " ", dbus::kObjectPath, " (allowed interfaces: ", ifaces.empty() ? "*" : ifaces, ")");

        const int r = loop.run();
        logInfo("net-manager stopped");
        return r < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    } catch (const sdbus::Error& e) {
        logError("D-Bus error: ", e.getName(), ": ", e.getMessage());
        if (!opts.sessionBus)
            logError("Hint: is /etc/dbus-1/system.d/com.automotive.NetManager.conf installed, and are you running as root (sudo)?");
        return EXIT_FAILURE;
    } catch (const std::exception& e) {
        logError("Fatal error: ", e.what());
        return EXIT_FAILURE;
    }
}
