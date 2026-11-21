/**
 * @file EventLoop.hpp
 * @brief Thin RAII wrapper around sd-event (libsystemd).
 *
 * Each daemon is single-threaded: the Netlink socket, the D-Bus connection and
 * POSIX signals (SIGINT/SIGTERM) are all multiplexed on one sd-event loop.
 */
#pragma once

#include <systemd/sd-daemon.h>
#include <systemd/sd-event.h>
#include <sys/epoll.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <ctime>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>

namespace automotive {

/**
 * @brief Owns the default sd-event loop of the thread and its signal handling.
 *
 * Creating an EventLoop blocks SIGINT/SIGTERM and registers them so that
 * run() returns cleanly when the daemon is asked to stop.
 */
class EventLoop {
public:
    /**
     * @brief Callback invoked when a registered file descriptor becomes readable.
     * @param fd      The ready file descriptor.
     * @param revents epoll event mask (EPOLLIN, EPOLLERR, ...).
     */
    using IoCallback = std::function<void(int fd, uint32_t revents)>;

    /**
     * @brief Acquires the default sd-event loop and installs signal handling.
     *
     * Blocks SIGINT/SIGTERM (required by sd-event's signalfd) and makes the loop
     * exit when either arrives. SIGPIPE is ignored.
     *
     * @throws std::runtime_error if sd_event_default() fails.
     */
    EventLoop() {
        int r = sd_event_default(&event_);
        if (r < 0) throw std::runtime_error(std::string("sd_event_default: ") + std::strerror(-r));

        // sd-event requires the signals to be blocked before registering the signalfd.
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGINT);
        sigaddset(&mask, SIGTERM);
        sigprocmask(SIG_BLOCK, &mask, nullptr);
        // handler = NULL -> sd-event calls sd_event_exit() itself when the signal arrives.
        sd_event_add_signal(event_, nullptr, SIGINT, nullptr, nullptr);
        sd_event_add_signal(event_, nullptr, SIGTERM, nullptr, nullptr);
        // Do not die from SIGPIPE when the bus connection drops.
        std::signal(SIGPIPE, SIG_IGN);
    }

    /// @brief Releases the I/O source and the event loop reference.
    ~EventLoop() {
        if (ioSource_) sd_event_source_unref(ioSource_);
        sd_event_unref(event_);
    }

    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;

    /**
     * @brief Gives access to the raw sd-event object.
     * @return The underlying sd_event (still owned by this EventLoop).
     */
    sd_event* get() const noexcept { return event_; }

    /**
     * @brief Registers a file descriptor (e.g. a Netlink socket) with the loop.
     *
     * Only one descriptor is supported; calling this again replaces the previous
     * registration.
     *
     * @param fd File descriptor to watch for EPOLLIN. Must stay open while the loop runs.
     * @param cb Callback invoked on every readiness event. Exceptions it throws are swallowed.
     * @throws std::runtime_error if sd_event_add_io() fails.
     */
    void addIo(int fd, IoCallback cb) {
        if (ioSource_) ioSource_ = sd_event_source_disable_unref(ioSource_);
        ioCallback_ = std::move(cb);
        int r = sd_event_add_io(event_, &ioSource_, fd, EPOLLIN, &EventLoop::onIo, this);
        if (r < 0) throw std::runtime_error(std::string("sd_event_add_io: ") + std::strerror(-r));
    }

    /**
     * @brief Runs the loop until SIGINT/SIGTERM is received or exit() is called.
     *
     * Notifies systemd with READY=1 before entering the loop and STOPPING=1 after
     * leaving it (no-op when not started by systemd).
     *
     * @return The exit code passed to exit() (0 on signal), or a negative errno on failure.
     */
    int run() {
        sd_notify(0, "READY=1");
        int r = sd_event_loop(event_);
        sd_notify(0, "STOPPING=1");
        return r;
    }

    /**
     * @brief Asks the loop to stop after the current iteration.
     * @param code Value that run() will return.
     */
    void exit(int code = 0) { sd_event_exit(event_, code); }

private:
    /**
     * @brief sd-event trampoline that forwards I/O events to the stored IoCallback.
     * @param fd       Ready file descriptor.
     * @param revents  epoll event mask.
     * @param userdata Pointer to the owning EventLoop.
     * @return Always 0 so the source stays enabled.
     */
    static int onIo(sd_event_source*, int fd, uint32_t revents, void* userdata) {
        auto* self = static_cast<EventLoop*>(userdata);
        try {
            self->ioCallback_(fd, revents);
        } catch (...) {
            // Never let an exception propagate through sd-event C code.
        }
        return 0;
    }

    sd_event* event_ = nullptr;            ///< The default event loop of this thread.
    sd_event_source* ioSource_ = nullptr;  ///< Source registered by addIo().
    IoCallback ioCallback_;                ///< Callback registered by addIo().
};

/**
 * @brief Restartable one-shot timer on an EventLoop (CLOCK_MONOTONIC).
 */
class OneShotTimer {
public:
    /**
     * @brief Creates an idle timer bound to @p loop.
     * @param loop Event loop that will run the callback; must outlive the timer.
     */
    explicit OneShotTimer(EventLoop& loop) : event_(loop.get()) {}

    /// @brief Cancels a pending expiry.
    ~OneShotTimer() { cancel(); }

    OneShotTimer(const OneShotTimer&) = delete;
    OneShotTimer& operator=(const OneShotTimer&) = delete;

    /**
     * @brief (Re)starts the timer; a pending expiry is cancelled first.
     * @param delay Time from now until @p cb runs.
     * @param cb    Callback run once from the event loop. Exceptions it throws are swallowed.
     * @throws std::runtime_error if the timer source cannot be created.
     */
    void start(std::chrono::milliseconds delay, std::function<void()> cb) {
        cancel();
        uint64_t now = 0;
        sd_event_now(event_, CLOCK_MONOTONIC, &now);
        const auto usec = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(delay).count());
        callback_ = std::move(cb);
        int r = sd_event_add_time(event_, &source_, CLOCK_MONOTONIC, now + usec, 0, &OneShotTimer::onTimer, this);
        if (r < 0) throw std::runtime_error(std::string("sd_event_add_time: ") + std::strerror(-r));
    }

    /// @brief Cancels a pending expiry (no-op if the timer is idle).
    void cancel() {
        if (source_) source_ = sd_event_source_disable_unref(source_);
        callback_ = nullptr;
    }

    /// @brief Returns true while an expiry is pending.
    bool pending() const { return source_ != nullptr; }

private:
    /**
     * @brief sd-event trampoline: releases the source, then runs the callback.
     * @param userdata Pointer to the owning OneShotTimer.
     * @return Always 0.
     */
    static int onTimer(sd_event_source*, uint64_t, void* userdata) {
        auto* self = static_cast<OneShotTimer*>(userdata);
        auto cb = std::move(self->callback_);
        self->cancel();  // the callback may start the timer again
        try {
            if (cb) cb();
        } catch (...) {
            // Never let an exception propagate through sd-event C code.
        }
        return 0;
    }

    sd_event* event_;                   ///< Loop the timer belongs to.
    sd_event_source* source_ = nullptr; ///< Pending time source, nullptr when idle.
    std::function<void()> callback_;    ///< Callback of the pending expiry.
};

}  // namespace automotive
