#include "psi/shared/os_lease.h"

#ifdef __linux__
#include <fcntl.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#elif _WIN32
#include <Windows.h>
#endif

namespace psi {

std::shared_ptr<ProcessLease> ProcessLease::tryAcquire(const std::string &name)
{
#ifdef __linux__
    // The file is never unlinked: a process that opened it a moment ago would otherwise lock a
    // removed file while the next one creates and locks a new one, and both would hold "the" lease.
    const int fd = shm_open(name.c_str(), O_CREAT | O_RDWR, S_IRUSR | S_IWUSR);
    if (fd == -1) {
        return nullptr;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return nullptr;
    }
    std::shared_ptr<ProcessLease> lease(new ProcessLease());
    lease->m_fd = fd;
    return lease;
#elif _WIN32
    HANDLE handle = CreateMutexA(nullptr, FALSE, name.c_str());
    if (handle == nullptr) {
        return nullptr;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(handle);
        return nullptr;
    }
    std::shared_ptr<ProcessLease> lease(new ProcessLease());
    lease->m_handle = handle;
    return lease;
#else
    (void)name;
    return nullptr;
#endif
}

ProcessLease::~ProcessLease()
{
#ifdef __linux__
    if (m_fd != -1) {
        close(m_fd);
    }
#elif _WIN32
    if (m_handle != nullptr) {
        CloseHandle(m_handle);
    }
#endif
}

} // namespace psi
