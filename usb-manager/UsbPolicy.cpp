/**
 * @file UsbPolicy.cpp
 * @brief Implementation of UsbPolicy (see UsbPolicy.hpp).
 */
#include "UsbPolicy.hpp"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace automotive::usb {

namespace {

/// Vendor ID of the Linux Foundation, used by the kernel's virtual root hubs.
constexpr uint16_t kLinuxFoundationVid = 0x1d6b;

/**
 * @brief Removes leading and trailing whitespace.
 * @param s Input string.
 * @return Trimmed copy of @p s.
 */
std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

/**
 * @brief Parses a 1-4 digit hexadecimal number (no "0x" prefix).
 * @param s    Text to parse, e.g. "05ac".
 * @param line Whole whitelist line, only used in the error message.
 * @return Parsed value.
 * @throws std::invalid_argument if @p s is empty, too long or not hexadecimal.
 */
uint16_t parseHex16(const std::string& s, const std::string& line) {
    if (s.empty() || s.size() > 4) throw std::invalid_argument("Invalid VID/PID: '" + line + "'");
    for (char c : s)
        if (!std::isxdigit(static_cast<unsigned char>(c)))
            throw std::invalid_argument("Invalid VID/PID: '" + line + "'");
    return static_cast<uint16_t>(std::stoul(s, nullptr, 16));
}

}  // namespace

std::string toString(const UsbId& id) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04x:%04x", id.vid, id.pid);
    return buf;
}

std::optional<UsbPolicy::Rule> UsbPolicy::parseRule(const std::string& rawLine) {
    std::string line = rawLine;
    if (auto hash = line.find('#'); hash != std::string::npos) line.erase(hash);
    line = trim(line);
    if (line.empty()) return std::nullopt;

    std::istringstream iss(line);
    std::string idPart;
    iss >> idPart;
    std::string desc;
    std::getline(iss, desc);

    const auto colon = idPart.find(':');
    if (colon == std::string::npos) throw std::invalid_argument("Missing ':' in rule: '" + rawLine + "'");

    Rule rule;
    rule.vid = parseHex16(idPart.substr(0, colon), rawLine);
    const std::string pidStr = idPart.substr(colon + 1);
    if (pidStr != "*") rule.pid = parseHex16(pidStr, rawLine);
    rule.description = trim(desc);
    return rule;
}

size_t UsbPolicy::loadFile(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot open whitelist file: " + path);
    size_t count = 0, lineNo = 0;
    std::string line;
    while (std::getline(in, line)) {
        ++lineNo;
        try {
            if (auto rule = parseRule(line)) {
                rules_.push_back(std::move(*rule));
                ++count;
            }
        } catch (const std::invalid_argument& e) {
            throw std::runtime_error(path + ":" + std::to_string(lineNo) + ": " + e.what());
        }
    }
    return count;
}

const UsbPolicy::Rule* UsbPolicy::match(const UsbId& id) const {
    for (const auto& rule : rules_) {
        if (rule.vid == id.vid && (!rule.pid || *rule.pid == id.pid)) return &rule;
    }
    return nullptr;
}

bool UsbPolicy::isAllowed(const UsbId& id) const {
    if (match(id)) return true;
    return allowAll_ && id.vid != kLinuxFoundationVid;
}

}  // namespace automotive::usb
