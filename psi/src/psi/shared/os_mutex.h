#pragma once

#ifdef _WIN32
#include <Windows.h>
#endif

#include <string>

namespace psi {

/**
 * @brief Named cross-process mutex.
 *
 * It must never stay locked after its holder is gone: a process that is killed, crashes or calls
 * exit() while one of its threads holds the lock would otherwise block every later process that
 * uses the same name, for good (the name outlives the process).
 *
 * - Linux: a process-shared robust pthread mutex in a small shared memory object
 *   (/dev/shm/psi.mtx.<name>). When its holder dies, the next lock() gets it and recovers it.
 * - Windows: a named mutex; the system marks it abandoned when its holder dies and the next
 *   wait gets it.
 */
class Mutex
{
public:
    Mutex(const std::string &name = "_Unnamed");
    ~Mutex();

    void lock();
    void unlock();

    /// @brief How often lock() took over this mutex from a holder that had died (this instance).
    unsigned recoveredCount() const
    {
        return m_recovered;
    }

#ifdef __linux__
    struct Shared; ///< Layout of the shared object (os_mutex.cpp).
#endif

private:
#ifdef __linux__
    Shared *m_shared = nullptr;
#elif _WIN32
    HANDLE m_handle = nullptr;
#endif
    const std::string m_name;
    unsigned m_recovered = 0;

    Mutex(const Mutex &other) = delete;
    Mutex &operator=(const Mutex &other) = delete;
};

} // namespace psi
