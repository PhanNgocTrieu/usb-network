/**
 * @file DeviceTracker.hpp
 * @brief Tracks the allowed devices that are currently plugged in.
 *
 * The head unit has a single usb0 network port, so the network is brought up
 * when the FIRST allowed device is plugged in and only brought down when the
 * LAST allowed device is removed.
 */
#pragma once

#include "UsbPolicy.hpp"

#include <map>
#include <string>
#include <vector>

namespace automotive::usb {

/**
 * @brief Set of allowed devices keyed by DEVPATH, reporting empty <-> non-empty transitions.
 *
 * The tracker only stores state; the caller reacts to the returned Transition
 * (BecameActive -> BringUpInterface, BecameInactive -> BringDownInterface).
 */
class DeviceTracker {
public:
    /// @brief What the caller has to do after a change.
    enum class Transition {
        None,           ///< Nothing to do.
        BecameActive,   ///< First device arrived: bring the network up.
        BecameInactive  ///< Last device left: bring the network down.
    };

    /**
     * @brief Records a plugged-in device.
     * @param devpath DEVPATH of the device (unique key).
     * @param id      VID:PID of the device.
     * @return BecameActive if the set was empty before, otherwise None
     *         (also None when @p devpath was already present).
     */
    Transition add(const std::string& devpath, const UsbId& id) {
        const bool wasEmpty = devices_.empty();
        devices_[devpath] = id;
        return wasEmpty ? Transition::BecameActive : Transition::None;
    }

    /**
     * @brief Records a removed device.
     * @param devpath DEVPATH of the device.
     * @return BecameInactive if it was the last tracked device, otherwise None
     *         (also None for untracked devices, e.g. ones not in the whitelist).
     */
    Transition remove(const std::string& devpath) {
        if (devices_.erase(devpath) == 0) return Transition::None;
        return devices_.empty() ? Transition::BecameInactive : Transition::None;
    }

    /**
     * @brief Replaces the whole set with the actual device list (after events were lost).
     * @param actual Allowed devices currently present, keyed by DEVPATH.
     * @return BecameActive / BecameInactive if the empty state changed, otherwise None.
     */
    Transition reconcile(const std::map<std::string, UsbId>& actual) {
        const bool wasActive = active();
        devices_ = actual;
        if (!wasActive && active()) return Transition::BecameActive;
        if (wasActive && !active()) return Transition::BecameInactive;
        return Transition::None;
    }

    /**
     * @brief Tells whether a device is tracked.
     * @param devpath DEVPATH to look up.
     * @return true if @p devpath was added and not yet removed.
     */
    bool contains(const std::string& devpath) const { return devices_.count(devpath) != 0; }
    /// @brief Returns true if at least one allowed device is plugged in (network should be up).
    bool active() const { return !devices_.empty(); }
    /// @brief Returns the number of tracked devices.
    size_t size() const { return devices_.size(); }
    /// @brief Returns all tracked devices (DEVPATH -> VID:PID).
    const std::map<std::string, UsbId>& devices() const { return devices_; }

private:
    std::map<std::string, UsbId> devices_;  ///< DEVPATH -> VID:PID
};

}  // namespace automotive::usb
