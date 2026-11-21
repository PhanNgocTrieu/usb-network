/**
 * @file LinkController.hpp
 * @brief Decides when to ask net-manager to bring the interface up or down.
 *
 * With a real phone the USB device appears first; the network interface (usb0)
 * is created later by the USB network driver (cdc_ncm, rndis_host, ...), and may
 * disappear and come back when the phone switches USB configuration. The link
 * is therefore requested only when BOTH conditions hold:
 *
 *  - at least one allowed USB device is plugged in, and
 *  - the network interface exists.
 *
 * The class holds no I/O: the caller feeds it events and executes the returned Action.
 */
#pragma once

namespace automotive::usb {

/**
 * @brief State machine combining "allowed device present" and "interface exists".
 *
 * | Event                         | Result                                           |
 * | :---------------------------- | :----------------------------------------------- |
 * | devices become present        | BringUp if the interface exists, else wait       |
 * | interface appears             | BringUp if devices are present                   |
 * | interface disappears          | Forget the up state (its configuration is gone)  |
 * | devices become absent         | BringDown (always, so DISCONNECTED is emitted)   |
 * | net-manager (re)appears       | BringUp again if both conditions hold            |
 */
class LinkController {
public:
    /// @brief What the caller must do after an event.
    enum class Action {
        None,      ///< Nothing to do.
        BringUp,   ///< Call BringUpInterface.
        BringDown  ///< Call BringDownInterface.
    };

    /**
     * @brief Creates the controller.
     * @param interfacePresent Whether the interface exists at start-up.
     */
    explicit LinkController(bool interfacePresent) : interfacePresent_(interfacePresent) {}

    /**
     * @brief Reports that allowed devices became present or absent.
     *
     * Call it only on DeviceTracker transitions (BecameActive / BecameInactive).
     *
     * @param present true when the first allowed device arrived, false when the last one left.
     * @return BringUp (present and the interface exists), BringDown (absent), otherwise None.
     */
    Action devicesChanged(bool present) {
        devicesPresent_ = present;
        if (!present) {
            upRequested_ = false;
            return Action::BringDown;
        }
        return requestUpIfReady();
    }

    /**
     * @brief Reports the current existence of the interface.
     *
     * Can be called repeatedly with the same value; only changes have an effect.
     *
     * @param present true if the interface exists now.
     * @return BringUp if it just appeared while devices are present, otherwise None.
     */
    Action interfaceChanged(bool present) {
        if (present == interfacePresent_) return Action::None;
        interfacePresent_ = present;
        if (!present) {
            // The kernel dropped the interface together with its addresses.
            upRequested_ = false;
            return Action::None;
        }
        return requestUpIfReady();
    }

    /**
     * @brief Reports that net-manager (re)appeared on the bus.
     * @return BringUp if devices are present and the interface exists, otherwise None.
     */
    Action serviceAppeared() {
        upRequested_ = false;
        return requestUpIfReady();
    }

    /// @brief Returns true while devices are present but the interface does not exist yet.
    bool waitingForInterface() const { return devicesPresent_ && !interfacePresent_; }
    /// @brief Returns true if at least one allowed device is present.
    bool devicesPresent() const { return devicesPresent_; }
    /// @brief Returns true if the interface is known to exist.
    bool interfacePresent() const { return interfacePresent_; }
    /// @brief Returns true if BringUp was requested for the current interface instance.
    bool upRequested() const { return upRequested_; }

private:
    /// @brief Returns BringUp once per interface instance when both conditions hold.
    Action requestUpIfReady() {
        if (devicesPresent_ && interfacePresent_ && !upRequested_) {
            upRequested_ = true;
            return Action::BringUp;
        }
        return Action::None;
    }

    bool devicesPresent_ = false;  ///< At least one allowed device is plugged in.
    bool interfacePresent_;        ///< The network interface exists.
    bool upRequested_ = false;     ///< BringUp already sent for this interface instance.
};

}  // namespace automotive::usb
