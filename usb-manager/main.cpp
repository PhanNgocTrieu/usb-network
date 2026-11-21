/**
 * @file usb-manager/main.cpp
 * @brief Entry point of usb-manager-daemon.
 *
 * Listens for USB plug/unplug events from the kernel (NETLINK_KOBJECT_UEVENT),
 * filters devices by a VID:PID whitelist and asks net-manager to bring usb0
 * up/down over D-Bus.
 */

#include "DbusCommon.hpp"
#include "DeviceTracker.hpp"
#include "LinkController.hpp"
#include "EventLoop.hpp"
#include "Logger.hpp"
#include "NetManagerClient.hpp"
#include "UeventMonitor.hpp"
#include "UsbPolicy.hpp"

#include <net/if.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#ifndef AUTO_DEFAULT_WHITELIST
/// Default whitelist path; CMake overrides it with ${AUTO_CONF_DIR}/usb-whitelist.conf.
#define AUTO_DEFAULT_WHITELIST "/etc/auto-usb-net/usb-whitelist.conf"
#endif

using namespace automotive;
using namespace automotive::usb;

/// @brief Command line handling and application class of usb-manager-daemon.
namespace automotive::usb::daemon {

/// @brief Command line options of usb-manager-daemon.
struct Options {
    std::string iface = "usb0";                          ///< --iface: interface to manage.
    std::string ipCidr = "192.168.10.1/24";              ///< --ip: address requested for the interface.
    std::string whitelistFile = AUTO_DEFAULT_WHITELIST;  ///< --config: whitelist file.
    bool whitelistExplicit = false;                      ///< true if --config was given (missing file is fatal).
    std::vector<std::string> extraRules;                 ///< --allow: extra "VID:PID" rules.
    bool allowAll = false;                               ///< --allow-all: accept every device.
    bool sessionBus = false;                             ///< --session: use the session bus.
    bool verbose = false;                                ///< --verbose: enable debug logs.
    unsigned ifaceTimeoutSec = 10;                       ///< --iface-timeout: warn if the interface is late.
};

/**
 * @brief Prints the command line help to stdout.
 * @param prog Program name (argv[0]).
 */
void usage(const char* prog) {
    std::cout << "Usage: " << prog << " [options]\n"
              << "  -i, --iface NAME        Network interface to manage (default: usb0)\n"
              << "  -a, --ip CIDR           IPv4 address assigned to the interface (default: 192.168.10.1/24)\n"
              << "  -c, --config FILE       VID:PID whitelist file (default: " AUTO_DEFAULT_WHITELIST ")\n"
              << "  -w, --allow VID:PID     Add a whitelist rule (PID may be *); can be repeated\n"
              << "      --allow-all         Accept every USB device (development/testing only)\n"
              << "  -t, --iface-timeout SEC Warn if the interface has not appeared SEC seconds after an\n"
              << "                          allowed device was plugged in (default: 10, 0 = never)\n"
              << "      --session           Use the D-Bus session bus instead of the system bus\n"
              << "  -v, --verbose           Enable debug logs\n"
              << "  -h, --help              Show this help\n";
}

/**
 * @brief Parses the command line into @p o.
 *
 * Prints the help and exits the process with status 0 on -h/--help.
 *
 * @param argc Argument count from main().
 * @param argv Argument vector from main().
 * @param o    Options to fill; fields not given on the command line keep their defaults.
 * @return Always true.
 * @throws std::invalid_argument on an unknown option or a missing option value.
 */
bool parseArgs(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument(std::string("Missing value for ") + name);
            return argv[++i];
        };
        if (a == "-i" || a == "--iface") o.iface = next("--iface");
        else if (a == "-a" || a == "--ip") o.ipCidr = next("--ip");
        else if (a == "-c" || a == "--config") { o.whitelistFile = next("--config"); o.whitelistExplicit = true; }
        else if (a == "-w" || a == "--allow") o.extraRules.push_back(next("--allow"));
        else if (a == "--allow-all") o.allowAll = true;
        else if (a == "-t" || a == "--iface-timeout") {
            const std::string v = next("--iface-timeout");
            if (v.empty() || v.find_first_not_of("0123456789") != std::string::npos || v.size() > 5)
                throw std::invalid_argument("Invalid value for --iface-timeout: " + v);
            o.ifaceTimeoutSec = static_cast<unsigned>(std::stoul(v));
        }
        else if (a == "--session") o.sessionBus = true;
        else if (a == "-v" || a == "--verbose") o.verbose = true;
        else if (a == "-h" || a == "--help") { usage(argv[0]); std::exit(0); }
        else throw std::invalid_argument("Invalid option: " + a);
    }
    return true;
}

/**
 * @brief Returns whether a network interface currently exists.
 * @param iface Interface name.
 * @return true if the kernel knows an interface with this name.
 */
bool interfaceExists(const std::string& iface) {
    return !iface.empty() && iface.size() < IF_NAMESIZE && if_nametoindex(iface.c_str()) != 0;
}

/**
 * @brief The usb-manager daemon: glues UeventMonitor, UsbPolicy, DeviceTracker,
 *        LinkController and NetManagerClient together on one EventLoop.
 *
 * DeviceTracker answers "is an allowed device plugged in?", the kernel answers
 * "does the interface exist?" (SUBSYSTEM=net uevents), and LinkController turns
 * both into BringUpInterface / BringDownInterface requests.
 */
class UsbManagerApp {
public:
    /**
     * @brief Opens the uevent socket and the D-Bus connection and wires the callbacks.
     * @param opts   Parsed command line options.
     * @param policy Whitelist to apply to every device.
     * @throws std::system_error if the uevent socket cannot be opened.
     * @throws std::runtime_error / sdbus::Error if the bus connection fails.
     */
    UsbManagerApp(Options opts, UsbPolicy policy)
        : opts_(std::move(opts)),
          policy_(std::move(policy)),
          connection_(opts_.sessionBus, loop_.get()),
          client_(*connection_),
          link_(interfaceExists(opts_.iface)),
          ifaceTimer_(loop_) {

        client_.setAppearedHandler([this] {
            // net-manager just (re)started: push the desired state again.
            apply(link_.serviceAppeared());
        });
        client_.setStateHandler([this](const std::string& iface, const std::string& state) {
            if (iface == opts_.iface) logInfo("Network state of ", iface, " -> ", state);
        });

        loop_.addIo(monitor_.fd(), [this](int, uint32_t) { onUeventReadable(); });
    }

    /**
     * @brief Handles already plugged-in devices, then runs until SIGINT/SIGTERM.
     * @return EXIT_SUCCESS on a clean stop, EXIT_FAILURE if the event loop failed.
     */
    int run() {
        logInfo("Interface ", opts_.iface, link_.interfacePresent() ? " exists" : " does not exist yet");
        coldplug();
        logInfo("usb-manager ready, listening for uevents (iface=", opts_.iface, ", ip=", opts_.ipCidr, ")");
        const int r = loop_.run();
        logInfo("usb-manager stopped");
        return r < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    }

private:
    /// @brief Event loop callback: the uevent socket is readable; process every message.
    void onUeventReadable() {
        const auto status = monitor_.drain([this](const UeventMessage& ev) { handleUevent(ev); });
        if (status == UeventMonitor::ReadStatus::Overflow) resync();
    }

    /**
     * @brief Dispatches one uevent to the USB or network handler.
     * @param ev Parsed uevent.
     */
    void handleUevent(const UeventMessage& ev) {
        if (ev.isNetInterface()) {
            handleNetUevent(ev);
            return;
        }
        if (!ev.isUsbDevice()) return;
        logDebug("uevent ", ev.action, " ", ev.devpath, " PRODUCT=", ev.product);

        if (ev.action == "add") {
            const auto id = ev.usbId();
            if (!id) {
                logWarn("uevent add without a valid PRODUCT: ", ev.devpath);
                return;
            }
            onDeviceAdded(ev.devpath, *id);
        } else if (ev.action == "remove") {
            onDeviceRemoved(ev.devpath);
        }
    }

    /**
     * @brief Tracks creation, removal and renaming of the managed interface.
     *
     * A "remove" (or a rename away from the managed name) is always reported
     * before the current existence is re-checked, so an interface that vanished
     * and came back between two events is still brought up again.
     *
     * @param ev A SUBSYSTEM=net uevent.
     */
    void handleNetUevent(const UeventMessage& ev) {
        const std::string name = ev.interfaceName();
        const bool renamedAway = ev.action == "move" && ev.oldInterfaceName() == opts_.iface;
        if (name != opts_.iface && !renamedAway) return;
        logDebug("uevent ", ev.action, " net ", name, renamedAway ? " (renamed from " + opts_.iface + ")" : "");

        if (ev.action == "remove" || renamedAway) {
            if (link_.interfacePresent()) logInfo("Interface ", opts_.iface, " disappeared");
            apply(link_.interfaceChanged(false));
        }
        const bool present = interfaceExists(opts_.iface);
        if (present && !link_.interfacePresent()) logInfo("Interface ", opts_.iface, " appeared");
        apply(link_.interfaceChanged(present));
    }

    /**
     * @brief Handles a plugged-in device: checks the whitelist and reports the
     *        first allowed device to the LinkController.
     * @param devpath DEVPATH of the device.
     * @param id      VID:PID of the device.
     */
    void onDeviceAdded(const std::string& devpath, const UsbId& id) {
        if (!policy_.isAllowed(id)) {
            logInfo("USB plugged in: ", toString(id), " (", devpath, ") - NOT in whitelist, ignored");
            return;
        }
        const auto* rule = policy_.match(id);
        logInfo("USB plugged in: ", toString(id), " (", devpath, ") - allowed",
                rule && !rule->description.empty() ? " [" + rule->description + "]" : std::string{});
        if (tracker_.add(devpath, id) == DeviceTracker::Transition::BecameActive) apply(link_.devicesChanged(true));
    }

    /**
     * @brief Handles a removed device: reports the last allowed device leaving.
     *        Untracked devices are ignored.
     * @param devpath DEVPATH of the device.
     */
    void onDeviceRemoved(const std::string& devpath) {
        if (!tracker_.contains(devpath)) return;
        logInfo("USB removed: ", devpath);
        if (tracker_.remove(devpath) == DeviceTracker::Transition::BecameInactive) apply(link_.devicesChanged(false));
        else logInfo(tracker_.size(), " allowed device(s) still present, keeping ", opts_.iface, " up");
    }

    /**
     * @brief Registers devices that were plugged in before the daemon started.
     *
     * Such devices produce no uevent, so /sys is scanned instead.
     */
    void coldplug() {
        for (const auto& dev : UeventMonitor::scanSysfs()) {
            if (policy_.isAllowed(dev.id)) {
                logInfo("USB already present: ", toString(dev.id), " (", dev.devpath, ")");
                tracker_.add(dev.devpath, dev.id);
            }
        }
        if (tracker_.active()) apply(link_.devicesChanged(true));
    }

    /**
     * @brief Rebuilds the device set from /sys and re-checks the interface after
     *        uevents were lost (ENOBUFS).
     */
    void resync() {
        std::map<std::string, UsbId> actual;
        for (const auto& dev : UeventMonitor::scanSysfs())
            if (policy_.isAllowed(dev.id)) actual.emplace(dev.devpath, dev.id);
        logInfo("Resynchronised device list: ", actual.size(), " allowed device(s)");
        switch (tracker_.reconcile(actual)) {
            case DeviceTracker::Transition::BecameActive: apply(link_.devicesChanged(true)); break;
            case DeviceTracker::Transition::BecameInactive: apply(link_.devicesChanged(false)); break;
            case DeviceTracker::Transition::None: break;
        }
        // A remove+add of the interface may have been lost: force a fresh BringUp.
        apply(link_.interfaceChanged(false));
        apply(link_.interfaceChanged(interfaceExists(opts_.iface)));
    }

    /**
     * @brief Executes a LinkController decision and manages the wait timer.
     * @param action Decision returned by the controller.
     */
    void apply(LinkController::Action action) {
        switch (action) {
            case LinkController::Action::BringUp: requestUp(); break;
            case LinkController::Action::BringDown: requestDown(); break;
            case LinkController::Action::None: break;
        }
        updateWaitTimer();
    }

    /**
     * @brief Starts the "interface is late" timer while waiting for the interface,
     *        and stops it otherwise.
     */
    void updateWaitTimer() {
        if (!link_.waitingForInterface()) {
            waiting_ = false;
            ifaceTimer_.cancel();
            return;
        }
        if (waiting_) return;
        waiting_ = true;
        logInfo("Waiting for interface ", opts_.iface, " to appear");
        if (opts_.ifaceTimeoutSec == 0) return;
        ifaceTimer_.start(std::chrono::seconds(opts_.ifaceTimeoutSec), [this] {
            logWarn("Interface ", opts_.iface, " has not appeared ", opts_.ifaceTimeoutSec,
                    " s after the device was plugged in - check the USB network driver (dmesg) and --iface; still waiting");
        });
    }

    /// @brief Asks net-manager to bring the interface up; the result is only logged.
    void requestUp() {
        client_.bringUpInterface(opts_.iface, opts_.ipCidr, [this](bool ok, const std::string& err) {
            if (ok) logInfo("BringUpInterface(", opts_.iface, ") succeeded");
            else logError("BringUpInterface(", opts_.iface, ") failed: ", err);
        });
    }

    /// @brief Asks net-manager to bring the interface down; the result is only logged.
    void requestDown() {
        client_.bringDownInterface(opts_.iface, [this](bool ok, const std::string& err) {
            if (ok) logInfo("BringDownInterface(", opts_.iface, ") succeeded");
            else logError("BringDownInterface(", opts_.iface, ") failed: ", err);
        });
    }

    Options opts_;                 ///< Command line options.
    UsbPolicy policy_;             ///< Whitelist.
    EventLoop loop_;               ///< Must be created before the connection so signals are blocked early.
    dbus::Connection connection_;  ///< Bus connection attached to loop_.
    NetManagerClient client_;      ///< Proxy to net-manager.
    UeventMonitor monitor_;        ///< Kernel uevent socket (USB and net events).
    DeviceTracker tracker_;        ///< Allowed devices currently plugged in.
    LinkController link_;          ///< Up/down decisions.
    OneShotTimer ifaceTimer_;      ///< Warns when the interface is late.
    bool waiting_ = false;         ///< "Waiting for interface" already logged.
};

}  // namespace automotive::usb::daemon

using namespace automotive::usb::daemon;

/**
 * @brief Parses options, loads the whitelist and runs the daemon.
 *
 * A missing default whitelist file is only a warning; a missing file given with
 * --config is fatal.
 *
 * @param argc Argument count.
 * @param argv Arguments (see usage()).
 * @return EXIT_SUCCESS on a clean stop, EXIT_FAILURE on bad options or fatal errors.
 */
int main(int argc, char** argv) {
    Logger::instance().setTag("usb-manager");
    Options opts;
    try {
        parseArgs(argc, argv, opts);
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        usage(argv[0]);
        return EXIT_FAILURE;
    }
    if (opts.verbose) Logger::instance().setMinLevel(LogLevel::Debug);

    try {
        UsbPolicy policy;
        try {
            const size_t n = policy.loadFile(opts.whitelistFile);
            logInfo("Loaded ", n, " whitelist rule(s) from ", opts.whitelistFile);
        } catch (const std::exception& e) {
            if (opts.whitelistExplicit) throw;
            logWarn(e.what(), " - using command line rules only");
        }
        for (const auto& r : opts.extraRules) {
            if (auto rule = UsbPolicy::parseRule(r)) policy.addRule(std::move(*rule));
        }
        policy.setAllowAll(opts.allowAll);
        if (opts.allowAll) logWarn("--allow-all: accepting EVERY USB device (test mode)");
        if (policy.rules().empty() && !opts.allowAll) logWarn("Whitelist is empty - no device will activate the network (use --allow VID:PID or --config FILE)");

        UsbManagerApp app(std::move(opts), std::move(policy));
        return app.run();
    } catch (const std::exception& e) {
        logError("Fatal error: ", e.what());
        return EXIT_FAILURE;
    }
}
