/**
 * @file test_main.cpp
 * @brief Unit tests for components that need neither root nor hardware:
 *        uevent parser, VID:PID whitelist, DeviceTracker, LinkController, CIDR parser
 *        and sysfs scan.
 */

#include "DeviceTracker.hpp"
#include "LinkController.hpp"
#include "RouteConfigurator.hpp"
#include "UeventMonitor.hpp"
#include "UsbPolicy.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

using namespace automotive;

namespace {

int g_failures = 0;  ///< Number of failed CHECKs.
int g_checks = 0;    ///< Number of executed CHECKs.

/// @brief Counts a check and prints file:line and the expression if @p cond is false.
#define CHECK(cond)                                                                          \
    do {                                                                                     \
        ++g_checks;                                                                          \
        if (!(cond)) {                                                                       \
            ++g_failures;                                                                    \
            std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: " #cond << "\n"; \
        }                                                                                    \
    } while (0)

/**
 * @brief Builds a raw uevent datagram.
 * @param parts Header and KEY=VALUE entries.
 * @return The parts joined with (and terminated by) NUL bytes.
 */
std::string raw(std::initializer_list<const char*> parts) {
    std::string s;
    for (const char* p : parts) {
        s += p;
        s.push_back('\0');
    }
    return s;
}

/// @brief A complete "add" event of a USB device is parsed field by field.
void testParseUsbAdd() {
    const std::string msg = raw({"add@/devices/pci0000:00/0000:00:14.0/usb1/1-1", "ACTION=add",
                                 "DEVPATH=/devices/pci0000:00/0000:00:14.0/usb1/1-1", "SUBSYSTEM=usb",
                                 "MAJOR=189", "MINOR=1", "DEVTYPE=usb_device", "PRODUCT=5ac/12a8/1205",
                                 "TYPE=0/0/0", "BUSNUM=001", "DEVNUM=002", "SEQNUM=4242"});
    auto ev = usb::UeventMonitor::parse(msg.data(), msg.size());
    CHECK(ev.has_value());
    CHECK(ev->action == "add");
    CHECK(ev->devpath == "/devices/pci0000:00/0000:00:14.0/usb1/1-1");
    CHECK(ev->isUsbDevice());
    CHECK(ev->env.at("SEQNUM") == "4242");
    auto id = ev->usbId();
    CHECK(id.has_value());
    CHECK(id->vid == 0x05ac);
    CHECK(id->pid == 0x12a8);
    CHECK(usb::toString(*id) == "05ac:12a8");
}

/// @brief Interfaces, udevd messages, malformed input and missing keys are handled.
void testParseInterfaceAndOthers() {
    const std::string iface = raw({"add@/devices/x/usb1/1-1/1-1:1.0", "ACTION=add", "DEVPATH=/devices/x/usb1/1-1/1-1:1.0",
                                   "SUBSYSTEM=usb", "DEVTYPE=usb_interface", "PRODUCT=5ac/12a8/1205"});
    auto ev = usb::UeventMonitor::parse(iface.data(), iface.size());
    CHECK(ev && !ev->isUsbDevice());

    // udevd messages ("libudev" format) must be ignored.
    const std::string udev = std::string("libudev\0\xfe\xed\xca\xfe", 12);
    CHECK(!usb::UeventMonitor::parse(udev.data(), udev.size()));

    // No '@' in the header -> invalid.
    const std::string bad = raw({"garbage", "ACTION=add"});
    CHECK(!usb::UeventMonitor::parse(bad.data(), bad.size()));
    CHECK(!usb::UeventMonitor::parse(nullptr, 0));

    // Missing ACTION key -> taken from the header. A message not ending in '\0' is still parsed.
    std::string noAction = raw({"remove@/devices/y/1-2", "SUBSYSTEM=usb"}) + "DEVTYPE=usb_device";
    auto ev2 = usb::UeventMonitor::parse(noAction.data(), noAction.size());
    CHECK(ev2 && ev2->action == "remove" && ev2->devpath == "/devices/y/1-2" && ev2->isUsbDevice());
}

/// @brief PRODUCT values with/without bcdDevice and malformed values.
void testParseProduct() {
    CHECK(usb::UeventMonitor::parseProduct("18d1/4ee1/0").has_value());
    CHECK(usb::UeventMonitor::parseProduct("18d1/4ee1/0")->pid == 0x4ee1);
    CHECK(usb::UeventMonitor::parseProduct("1d6b/2").has_value());
    CHECK(!usb::UeventMonitor::parseProduct(""));
    CHECK(!usb::UeventMonitor::parseProduct("zz/1/0"));
    CHECK(!usb::UeventMonitor::parseProduct("12345/1/0"));
}

/// @brief Rule parsing, matching, allow-all mode and loading from a file.
void testPolicy() {
    using usb::UsbPolicy;
    CHECK(!UsbPolicy::parseRule("   # comment"));
    CHECK(!UsbPolicy::parseRule(""));
    auto r = UsbPolicy::parseRule("05ac:*   Apple iPhone (CarPlay)");
    CHECK(r && r->vid == 0x05ac && !r->pid && r->description == "Apple iPhone (CarPlay)");
    auto r2 = UsbPolicy::parseRule("0781:5567");
    CHECK(r2 && r2->pid && *r2->pid == 0x5567);

    bool threw = false;
    try { UsbPolicy::parseRule("not-a-rule"); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { UsbPolicy::parseRule("12345:1"); } catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);

    UsbPolicy policy;
    policy.addRule(*r);
    policy.addRule(*r2);
    CHECK(policy.isAllowed({0x05ac, 0x12a8}));
    CHECK(policy.isAllowed({0x0781, 0x5567}));
    CHECK(!policy.isAllowed({0x0781, 0x5568}));
    CHECK(!policy.isAllowed({0x1234, 0x0001}));

    policy.setAllowAll(true);
    CHECK(policy.isAllowed({0x1234, 0x0001}));
    CHECK(!policy.isAllowed({0x1d6b, 0x0002}));  // root hubs are always rejected

    // Load from a file.
    const auto path = std::filesystem::temp_directory_path() / "auto_usb_whitelist_test.conf";
    { std::ofstream(path) << "# test\n18d1:*  Google\n\n04e8:6860 Samsung\n"; }
    UsbPolicy fromFile;
    CHECK(fromFile.loadFile(path.string()) == 2);
    CHECK(fromFile.isAllowed({0x18d1, 0x2d00}));
    CHECK(fromFile.match({0x04e8, 0x6860})->description == "Samsung");
    { std::ofstream(path) << "18d1:*\nbroken line\n"; }
    threw = false;
    try { UsbPolicy().loadFile(path.string()); } catch (const std::runtime_error&) { threw = true; }
    CHECK(threw);
    std::filesystem::remove(path);
}

/// @brief Network state transitions with several devices and after a resync.
void testTracker() {
    using T = usb::DeviceTracker::Transition;
    usb::DeviceTracker t;
    CHECK(t.add("/d/1-1", {1, 1}) == T::BecameActive);
    CHECK(t.add("/d/1-2", {1, 2}) == T::None);
    CHECK(t.remove("/d/9-9") == T::None);  // not tracked
    CHECK(t.remove("/d/1-1") == T::None);  // 1-2 is still present
    CHECK(t.remove("/d/1-2") == T::BecameInactive);
    CHECK(!t.active());

    CHECK(t.reconcile({{"/d/1-3", {2, 2}}}) == T::BecameActive);
    CHECK(t.reconcile({{"/d/1-4", {2, 3}}}) == T::None);
    CHECK(t.reconcile({}) == T::BecameInactive);
}

/// @brief SUBSYSTEM=net uevents: add/remove and rename ("move").
void testParseNetUevent() {
    const std::string add = raw({"add@/devices/x/1-1/1-1:1.0/net/usb0", "ACTION=add",
                                 "DEVPATH=/devices/x/1-1/1-1:1.0/net/usb0", "SUBSYSTEM=net", "INTERFACE=usb0",
                                 "IFINDEX=5"});
    auto ev = usb::UeventMonitor::parse(add.data(), add.size());
    CHECK(ev && ev->isNetInterface() && !ev->isUsbDevice());
    CHECK(ev && ev->interfaceName() == "usb0" && ev->oldInterfaceName().empty());

    // udev renaming usb0 to a predictable name.
    const std::string move = raw({"move@/devices/x/1-1/1-1:1.0/net/enx0a1b2c3d4e5f", "ACTION=move",
                                  "DEVPATH=/devices/x/1-1/1-1:1.0/net/enx0a1b2c3d4e5f",
                                  "DEVPATH_OLD=/devices/x/1-1/1-1:1.0/net/usb0", "SUBSYSTEM=net",
                                  "INTERFACE=enx0a1b2c3d4e5f"});
    auto mv = usb::UeventMonitor::parse(move.data(), move.size());
    CHECK(mv && mv->action == "move");
    CHECK(mv && mv->interfaceName() == "enx0a1b2c3d4e5f" && mv->oldInterfaceName() == "usb0");
}

/// @brief Up/down decisions for phones (interface appears later), mode switches and unplug.
void testLinkController() {
    using A = usb::LinkController::Action;

    // Real phone: the USB device appears first, the driver creates usb0 later.
    usb::LinkController phone(/*interfacePresent=*/false);
    CHECK(phone.devicesChanged(true) == A::None);
    CHECK(phone.waitingForInterface());
    CHECK(phone.interfaceChanged(true) == A::BringUp);
    CHECK(!phone.waitingForInterface());
    CHECK(phone.interfaceChanged(true) == A::None);  // repeated report: no duplicate request

    // iPhone switching USB configuration: usb0 disappears and comes back.
    CHECK(phone.interfaceChanged(false) == A::None);
    CHECK(phone.waitingForInterface() && !phone.upRequested());
    CHECK(phone.interfaceChanged(true) == A::BringUp);

    // Unplug: the driver removes usb0 first, then the USB device goes away.
    CHECK(phone.interfaceChanged(false) == A::None);
    CHECK(phone.devicesChanged(false) == A::BringDown);  // still sent so DISCONNECTED is emitted
    CHECK(!phone.waitingForInterface());

    // Interface appearing without an allowed device does nothing.
    CHECK(phone.interfaceChanged(true) == A::None);
    CHECK(phone.devicesChanged(true) == A::BringUp);

    // Interface already present (dummy usb0 in a VM).
    usb::LinkController dummy(/*interfacePresent=*/true);
    CHECK(dummy.serviceAppeared() == A::None);  // no device yet
    CHECK(dummy.devicesChanged(true) == A::BringUp);
    CHECK(dummy.serviceAppeared() == A::BringUp);  // net-manager restarted: request again
    CHECK(dummy.serviceAppeared() == A::BringUp);
    CHECK(dummy.devicesChanged(false) == A::BringDown);
    CHECK(dummy.serviceAppeared() == A::None);
}

/// @brief CIDR parsing/formatting and interface index lookup.
void testCidr() {
    using net::Ipv4Cidr;
    auto c = Ipv4Cidr::parse("192.168.10.1/24");
    CHECK(c && c->prefixLen == 24 && c->toString() == "192.168.10.1/24");
    CHECK(Ipv4Cidr::parse("10.0.0.1/32"));
    CHECK(!Ipv4Cidr::parse("192.168.10.1"));
    CHECK(!Ipv4Cidr::parse("192.168.10.1/"));
    CHECK(!Ipv4Cidr::parse("192.168.10.1/33"));
    CHECK(!Ipv4Cidr::parse("192.168.10.1/0"));
    CHECK(!Ipv4Cidr::parse("192.168.10.1/2a"));
    CHECK(!Ipv4Cidr::parse("192.168.10.256/24"));
    CHECK(!Ipv4Cidr::parse("fe80::1/64"));
    CHECK(net::RouteConfigurator::ifIndex("lo") > 0);
    CHECK(net::RouteConfigurator::ifIndex("khong-ton-tai0") == 0);
    CHECK(net::RouteConfigurator::ifIndex("ten-qua-dai-vuot-IFNAMSIZ") == 0);
}

/// @brief scanSysfs() on a fake /sys tree: devices are found, interfaces skipped.
void testSysfsScan() {
    // Build a fake /sys tree.
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "auto_usb_fake_sys";
    fs::remove_all(root);
    const fs::path dev = root / "devices/pci0000:00/usb1/1-1";
    fs::create_directories(dev);
    fs::create_directories(dev / "1-1:1.0");
    std::ofstream(dev / "idVendor") << "05ac\n";
    std::ofstream(dev / "idProduct") << "12a8\n";
    fs::create_directories(root / "bus/usb/devices");
    fs::create_directory_symlink(dev, root / "bus/usb/devices/1-1");
    fs::create_directory_symlink(dev / "1-1:1.0", root / "bus/usb/devices/1-1:1.0");

    auto list = usb::UeventMonitor::scanSysfs(root.string());
    CHECK(list.size() == 1);
    if (!list.empty()) {
        CHECK(list[0].devpath == "/devices/pci0000:00/usb1/1-1");
        CHECK(list[0].id.vid == 0x05ac && list[0].id.pid == 0x12a8);
    }
    fs::remove_all(root);
}

}  // namespace

/**
 * @brief Runs every test and prints a PASS/FAIL line for each.
 * @return EXIT_SUCCESS if all checks passed (used by ctest).
 */
int main() {
    const std::vector<std::pair<const char*, std::function<void()>>> tests = {
        {"parse uevent usb add", testParseUsbAdd},
        {"parse uevent interface/libudev/errors", testParseInterfaceAndOthers},
        {"parse PRODUCT", testParseProduct},
        {"UsbPolicy whitelist", testPolicy},
        {"DeviceTracker", testTracker},
        {"parse uevent net (add/move)", testParseNetUevent},
        {"LinkController", testLinkController},
        {"Ipv4Cidr", testCidr},
        {"scan sysfs (coldplug)", testSysfsScan},
    };
    for (const auto& [name, fn] : tests) {
        const int before = g_failures;
        fn();
        std::cout << (g_failures == before ? "[PASS] " : "[FAIL] ") << name << "\n";
    }
    std::cout << g_checks - g_failures << "/" << g_checks << " checks passed\n";
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
