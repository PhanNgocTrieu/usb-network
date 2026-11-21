/**
 * @file UsbPolicy.hpp
 * @brief Checks USB devices against the allowed VID/PID list (whitelist).
 *
 * Whitelist file format, one rule per line ('#' starts a comment):
 * @verbatim
 05ac:*      Apple iPhone (CarPlay)
 0781:5567   SanDisk Cruzer Blade
 @endverbatim
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace automotive::usb {

/// @brief USB vendor/product identifier pair.
struct UsbId {
    uint16_t vid = 0;  ///< Vendor ID (idVendor).
    uint16_t pid = 0;  ///< Product ID (idProduct).
};

/**
 * @brief Formats an ID the way lsusb does.
 * @param id ID to format.
 * @return Lower-case, zero-padded "vvvv:pppp", e.g. "05ac:12a8".
 */
std::string toString(const UsbId& id);

/**
 * @brief Decides which USB devices may activate the network.
 *
 * A device is allowed if it matches at least one Rule, or if allow-all mode is on
 * (development only).
 */
class UsbPolicy {
public:
    /// @brief One whitelist entry.
    struct Rule {
        uint16_t vid = 0;             ///< Vendor ID that must match.
        std::optional<uint16_t> pid;  ///< Product ID that must match; nullopt = any PID of the vendor.
        std::string description;      ///< Free text shown in logs (may be empty).
    };

    /**
     * @brief Parses one whitelist line.
     *
     * Accepted form: "VID:PID [description]", hex without "0x", 1-4 digits,
     * PID may be "*". Everything after '#' is ignored.
     *
     * @param line Raw line from the file or from --allow.
     * @return The rule, or std::nullopt if the line is empty or only a comment.
     * @throws std::invalid_argument if the line is not a valid rule.
     */
    static std::optional<Rule> parseRule(const std::string& line);

    /**
     * @brief Loads all rules from a whitelist file and appends them.
     * @param path Path of the file.
     * @return Number of rules loaded.
     * @throws std::runtime_error if the file cannot be opened or a line is invalid
     *         (the message contains "path:line").
     */
    size_t loadFile(const std::string& path);

    /**
     * @brief Appends one rule.
     * @param rule Rule to add.
     */
    void addRule(Rule rule) { rules_.push_back(std::move(rule)); }

    /**
     * @brief Enables or disables development mode.
     *
     * In this mode every device is accepted except Linux root hubs (VID 1d6b).
     * Note that other hubs, e.g. the virtual hub of a VM, are accepted too.
     *
     * @param allow true to accept every device.
     */
    void setAllowAll(bool allow) { allowAll_ = allow; }

    /**
     * @brief Finds the first rule matching a device.
     * @param id Device ID.
     * @return Pointer to the rule (valid while the policy is unchanged), or nullptr.
     *         Allow-all mode is not taken into account here.
     */
    const Rule* match(const UsbId& id) const;

    /**
     * @brief Decides whether a device may activate the network.
     * @param id Device ID.
     * @return true if a rule matches, or allow-all is on and @p id is not a root hub.
     */
    bool isAllowed(const UsbId& id) const;

    /// @brief Returns all loaded rules, in insertion order.
    const std::vector<Rule>& rules() const { return rules_; }
    /// @brief Returns true if allow-all (development) mode is on.
    bool allowAll() const { return allowAll_; }

private:
    std::vector<Rule> rules_;  ///< Whitelist entries.
    bool allowAll_ = false;    ///< Development mode flag.
};

}  // namespace automotive::usb
