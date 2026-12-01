#pragma once

#include <chrono>
#include <string>

namespace psi {

/**
 * @brief Named cross-process wake-up signal.
 *
 * Every process that constructs a `Signal` with the same name gets the same
 * kernel object (an auto-reset event on Windows, a named semaphore on Linux).
 * `notify()` wakes one waiter; if nobody is waiting, the signal stays set and
 * the next `wait()` returns at once, so a notification sent between "found
 * nothing" and "start waiting" is never lost.  Several notifications before a
 * wait collapse into one wake-up.
 *
 * Used by the IPC layer to wake a reader when data is put into shared memory,
 * instead of polling the memory on a timer.
 */
class Signal
{
public:
    /**
     * @param name           System-wide name of the signal.
     * @param unlinkOnDestroy Linux only: remove the name when this object is destroyed.
     *                        Set it for per-instance names, so they do not pile up in /dev/shm.
     */
    explicit Signal(const std::string &name, bool unlinkOnDestroy = false);
    ~Signal();

    /// @brief Wake one waiter, or leave the signal set for the next wait().
    void notify();

    /**
     * @brief Wait until notified or until @p timeout elapses.
     * @return @c true if notified, @c false on timeout or error.
     */
    bool wait(std::chrono::milliseconds timeout);

    /// @brief @c true if the underlying kernel object could be created/opened.
    bool isValid() const;

private:
    void *m_handle = nullptr;
    const std::string m_name;
    [[maybe_unused]] const bool m_unlinkOnDestroy; // Linux only

    Signal(const Signal &) = delete;
    Signal &operator=(const Signal &) = delete;
};

} // namespace psi
