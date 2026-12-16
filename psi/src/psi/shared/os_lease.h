#pragma once

#include <memory>
#include <string>

namespace psi {

/**
 * @brief A named claim held by one live process.
 *
 * Shared memory outlives processes, so a record in it ("slot N is taken") stays after its owner
 * is killed. A lease tells whether the owner is still alive: the system drops it when the owning
 * process ends, however it ends.
 *
 * - Linux: an exclusive lock on /dev/shm/<name>, released by the kernel with the descriptor.
 * - Windows: a named mutex object, which exists while some process has a handle to it.
 */
class ProcessLease
{
public:
    /// @return the lease, or nullptr if a live process (this one included) holds it.
    static std::shared_ptr<ProcessLease> tryAcquire(const std::string &name);

    /// @return false only if it is certain that no live process holds the lease; true if a live
    ///         process (this one included) holds it, and also if that could not be found out.
    ///         Takes nothing itself.
    static bool isHeld(const std::string &name);

    ~ProcessLease();

    ProcessLease(const ProcessLease &) = delete;
    ProcessLease &operator=(const ProcessLease &) = delete;

private:
    ProcessLease() = default;

#ifdef _WIN32
    void *m_handle = nullptr;
#else
    int m_fd = -1;
#endif
};

} // namespace psi
