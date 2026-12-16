#include "psi/shared/os_lease.h"

#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#elif _WIN32
#include <Windows.h>
#endif

namespace psi {

#ifdef __linux__
namespace {
/// A write lock on the whole file, for the open-file-description lock commands.
struct flock wholeFileLock()
{
    struct flock lock {};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    return lock;
}
} // namespace
#endif

std::shared_ptr<ProcessLease> ProcessLease::tryAcquire(const std::string &name)
{
#ifdef __linux__
    // The file is never unlinked: a process that opened it a moment ago would otherwise lock a
    // removed file while the next one creates and locks a new one, and both would hold "the" lease.
    const int fd = shm_open(name.c_str(), O_CREAT | O_RDWR, S_IRUSR | S_IWUSR);
    if (fd == -1) {
        return nullptr;
    }
    // An open-file-description lock: it belongs to this descriptor (so a second attempt in the
    // same process fails too) and, unlike flock(), it can be tested without taking it (isHeld()).
    auto lock = wholeFileLock();
    if (fcntl(fd, F_OFD_SETLK, &lock) != 0) {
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

bool ProcessLease::isHeld(const std::string &name)
{
#ifdef __linux__
    const int fd = shm_open(name.c_str(), O_RDWR, 0);
    if (fd == -1) {
        // No such file: nobody ever took the lease. Any other failure (no free descriptor, no
        // permission) tells nothing about the holder, and "not held" would be acted upon.
        return errno != ENOENT;
    }
    auto lock = wholeFileLock();
    const bool held = fcntl(fd, F_OFD_GETLK, &lock) != 0 || lock.l_type != F_UNLCK;
    close(fd);
    return held;
#elif _WIN32
    // Opening never creates the object. (For the moment the handle is open the object exists even
    // if its owner has just ended: a tryAcquire() in that moment fails and is tried again later.)
    HANDLE handle = OpenMutexA(SYNCHRONIZE, FALSE, name.c_str());
    if (handle == nullptr) {
        // No such object: nobody holds the lease. Any other failure tells nothing about the holder.
        return GetLastError() != ERROR_FILE_NOT_FOUND;
    }
    CloseHandle(handle);
    return true;
#else
    (void)name;
    return false;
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
