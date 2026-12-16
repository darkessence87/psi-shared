#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <thread>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#elif defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace psi::ipc::detail {

/// Shortest time a reader keeps looking at its rings after the last data (see IdleSpin).
inline constexpr auto DEFAULT_IDLE_SPIN = std::chrono::microseconds(50);

/**
 * @brief Decides how long a reader keeps looking at its rings after the last data before it sleeps.
 *
 * Going to sleep and being woken are system calls on both sides, several microseconds for each
 * message of a stream in which the reader is a little faster than the writer. A reader that
 * stays awake for a moment gets the next message without them. An idle reader still sleeps:
 * the time is counted from the last data.
 *
 * How long "a moment" has to be depends on the stream and the machine (a writer that wakes 16
 * sleeping readers one by one needs longer for a round than one that wakes a single reader).
 * So the time adapts between the configured base and 20 times the base: it doubles when the
 * reader is woken sooner after falling asleep than it had waited before (waiting a little
 * longer would have saved the sleep), and halves again after a long sleep.
 */
class IdleSpin final
{
    using Clock = std::chrono::steady_clock;
    static constexpr int64_t GROWTH_LIMIT = 20;

public:
    /// @return true if the reader should look again instead of sleeping.
    /// @param baseUs the configured time in microseconds; 0 = always sleep at once.
    bool stayAwake(Clock::time_point now, Clock::time_point lastData, int64_t baseUs) noexcept
    {
        if (baseUs <= 0) {
            m_windowUs = 0;
            return false;
        }
        m_windowUs = std::clamp(m_windowUs, baseUs, baseUs * GROWTH_LIMIT);
        return now - lastData < std::chrono::microseconds(m_windowUs);
    }

    /// The reader slept for @p duration and was woken by a writer (@p notified) or by the timeout.
    void slept(Clock::duration duration, bool notified) noexcept
    {
        const auto window = std::chrono::microseconds(m_windowUs);
        if (notified && duration < window) {
            m_windowUs *= 2; // clamped by the next stayAwake()
        } else if (duration > 8 * window) {
            m_windowUs /= 2;
        }
    }

    /// One step of staying awake: gives the core to another thread that is ready to run, if any.
    static void pause(unsigned step) noexcept
    {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86)) || defined(__x86_64__) || defined(__i386__)
        if (step < 64) {
            _mm_pause();
            return;
        }
#else
        (void)step;
#endif
        std::this_thread::yield();
    }

private:
    int64_t m_windowUs = 0;
};

} // namespace psi::ipc::detail
