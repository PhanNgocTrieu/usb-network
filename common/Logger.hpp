/**
 * @file Logger.hpp
 * @brief Logging wrapper for the console or systemd-journald.
 *
 * When the process runs under systemd, stdout/stderr are connected to journald
 * and the @c JOURNAL_STREAM environment variable is set. We then add a "<N>"
 * prefix (see sd-daemon(3)) so journald assigns the right priority to each line.
 * When run manually in a terminal, lines are printed with a timestamp and level.
 *
 * Typical use:
 * @code
 * Logger::instance().setTag("usb-manager");
 * logInfo("Device ", vid, ":", pid, " plugged in");
 * @endcode
 */
#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

namespace automotive {

/**
 * @brief Log severity.
 *
 * The numeric values are the syslog priorities journald expects in the "<N>" prefix.
 */
enum class LogLevel {
    Debug = 7,    ///< Verbose diagnostics, hidden unless --verbose is given.
    Info = 6,     ///< Normal operational messages.
    Warning = 4,  ///< Something unexpected that the daemon can recover from.
    Error = 3     ///< An operation failed.
};

/**
 * @brief Process-wide, thread-safe logger (singleton).
 *
 * Use the free helpers logDebug(), logInfo(), logWarn() and logError() instead of
 * calling write() directly.
 */
class Logger {
public:
    /**
     * @brief Returns the single Logger instance of the process.
     * @return Reference to the logger (created on first use).
     */
    static Logger& instance() {
        static Logger logger;
        return logger;
    }

    /**
     * @brief Sets the name printed in front of each console line.
     * @param tag Daemon name, e.g. "usb-manager".
     */
    void setTag(std::string tag) { tag_ = std::move(tag); }

    /**
     * @brief Sets the least severe level that is still printed.
     * @param level Messages less severe than this are dropped (default: Info).
     */
    void setMinLevel(LogLevel level) { minLevel_ = level; }

    /**
     * @brief Checks whether a message of the given level would be printed.
     * @param level Level to test.
     * @return true if @p level is at least as severe as the minimum level.
     */
    bool enabled(LogLevel level) const {
        return static_cast<int>(level) <= static_cast<int>(minLevel_);
    }

    /**
     * @brief Writes one log line to stderr.
     *
     * Uses the journald "<N>message" format when running under systemd, otherwise
     * "HH:MM:SS.mmm [LEVEL] tag: message".
     *
     * @param level Severity of the message.
     * @param msg   Already formatted message text (without trailing newline).
     */
    void write(LogLevel level, const std::string& msg) {
        if (!enabled(level)) return;
        std::lock_guard<std::mutex> lock(mutex_);
        if (journal_) {
            std::fprintf(stderr, "<%d>%s\n", static_cast<int>(level), msg.c_str());
        } else {
            std::fprintf(stderr, "%s [%s] %s: %s\n", timestamp().c_str(), name(level),
                         tag_.c_str(), msg.c_str());
        }
        std::fflush(stderr);
    }

private:
    /// @brief Detects whether stderr is connected to journald (JOURNAL_STREAM set).
    Logger() : journal_(std::getenv("JOURNAL_STREAM") != nullptr) {}

    /**
     * @brief Converts a level to its fixed-width display name.
     * @param level Level to convert.
     * @return "DEBUG", "INFO ", "WARN " or "ERROR".
     */
    static const char* name(LogLevel level) {
        switch (level) {
            case LogLevel::Debug: return "DEBUG";
            case LogLevel::Info: return "INFO ";
            case LogLevel::Warning: return "WARN ";
            case LogLevel::Error: return "ERROR";
        }
        return "?";
    }

    /**
     * @brief Formats the current local time for console output.
     * @return Time as "HH:MM:SS.mmm".
     */
    static std::string timestamp() {
        using namespace std::chrono;
        const auto now = system_clock::now();
        const std::time_t t = system_clock::to_time_t(now);
        const auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count() % 1000;
        std::tm tm{};
        localtime_r(&t, &tm);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec,
                      static_cast<int>(ms));
        return buf;
    }

    std::mutex mutex_;                    ///< Serialises writes from multiple threads.
    std::string tag_ = "daemon";          ///< Name printed on console lines.
    LogLevel minLevel_ = LogLevel::Info;  ///< Least severe level that is printed.
    bool journal_;                        ///< true when running under systemd-journald.
};

namespace detail {
/**
 * @brief Formats all arguments with operator<< and writes them as one line.
 *
 * Formatting is skipped entirely when @p level is disabled, so debug logging
 * costs almost nothing in normal operation.
 *
 * @tparam Args Any types printable to a std::ostream.
 * @param level Severity of the message.
 * @param args  Message parts, concatenated without separators.
 */
template <typename... Args>
void log(LogLevel level, Args&&... args) {
    auto& logger = Logger::instance();
    if (!logger.enabled(level)) return;
    std::ostringstream oss;
    (oss << ... << std::forward<Args>(args));
    logger.write(level, oss.str());
}
}  // namespace detail

/**
 * @brief Logs a debug message (only printed with --verbose).
 * @param a Message parts, concatenated with operator<<.
 */
template <typename... Args> void logDebug(Args&&... a) { detail::log(LogLevel::Debug, std::forward<Args>(a)...); }
/**
 * @brief Logs an informational message.
 * @param a Message parts, concatenated with operator<<.
 */
template <typename... Args> void logInfo(Args&&... a) { detail::log(LogLevel::Info, std::forward<Args>(a)...); }
/**
 * @brief Logs a warning.
 * @param a Message parts, concatenated with operator<<.
 */
template <typename... Args> void logWarn(Args&&... a) { detail::log(LogLevel::Warning, std::forward<Args>(a)...); }
/**
 * @brief Logs an error.
 * @param a Message parts, concatenated with operator<<.
 */
template <typename... Args> void logError(Args&&... a) { detail::log(LogLevel::Error, std::forward<Args>(a)...); }

}  // namespace automotive
