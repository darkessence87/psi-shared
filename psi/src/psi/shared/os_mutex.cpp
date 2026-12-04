#include "psi/shared/os_mutex.h"

#ifdef __linux__
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#endif

#include <iostream>

namespace psi {

#ifdef __linux__

// Layout of /dev/shm/psi.mtx.<name>. A named semaphore was used before: it stayed at 0 for good
// when a process died (or exited) while holding it, and every later process blocked in lock().
struct Mutex::Shared {
    static constexpr uint32_t MAGIC = 0x5053'4d58; // "PSMX", set once the mutex is initialized
    std::atomic<uint32_t> magic;
    pthread_mutex_t mutex;
};

namespace {

std::string shmName(const std::string &name)
{
    return "psi.mtx." + name;
}

// Open (creating if needed) and map the mutex object. The first process initializes it; the
// initialization runs under flock(), which the kernel releases if that process dies midway, so
// a half-initialized object is finished by the next process instead of being used.
Mutex::Shared *openShared(const std::string &name)
{
    const auto objName = shmName(name);
    const int fd = shm_open(objName.c_str(), O_CREAT | O_RDWR, S_IRUSR | S_IWUSR);
    if (fd == -1) {
        std::cerr << "[psi::Mutex] shm_open failed for '" << objName << "' errno=" << errno << "\n";
        return nullptr;
    }

    while (flock(fd, LOCK_EX) == -1 && errno == EINTR) {
    }

    Mutex::Shared *shared = nullptr;
    struct stat st {};
    if (fstat(fd, &st) == 0
        && (st.st_size >= static_cast<off_t>(sizeof(Mutex::Shared))
            || ftruncate(fd, sizeof(Mutex::Shared)) == 0)) {
        void *addr = mmap(nullptr, sizeof(Mutex::Shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (addr != MAP_FAILED) {
            shared = static_cast<Mutex::Shared *>(addr);
        }
    }

    if (!shared) {
        std::cerr << "[psi::Mutex] could not map '" << objName << "' errno=" << errno << "\n";
    } else if (shared->magic.load(std::memory_order_acquire) != Mutex::Shared::MAGIC) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
        pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
        pthread_mutex_init(&shared->mutex, &attr);
        pthread_mutexattr_destroy(&attr);
        shared->magic.store(Mutex::Shared::MAGIC, std::memory_order_release);
    }

    flock(fd, LOCK_UN);
    close(fd); // the mapping stays valid
    return shared;
}

} // namespace

Mutex::Mutex(const std::string &name)
    : m_shared(openShared(name))
    , m_name(name)
{
}

Mutex::~Mutex()
{
    // The object is not unlinked: other processes may use it, and a process that opened it a
    // moment ago would otherwise lock a different object than the ones that open it later.
    if (m_shared) {
        munmap(m_shared, sizeof(Shared));
    }
}

void Mutex::lock()
{
    if (!m_shared) {
        return;
    }

    const int rc = pthread_mutex_lock(&m_shared->mutex);
    if (rc == EOWNERDEAD) {
        // The holder died inside its critical section. The data it guarded may be half updated,
        // but blocking every process for good is worse: take the mutex over.
        pthread_mutex_consistent(&m_shared->mutex);
        ++m_recovered;
        std::cerr << "[psi::Mutex] '" << m_name
                  << "': its previous holder died while holding it (killed, crashed or exited); recovered"
                  << std::endl;
    } else if (rc != 0) {
        std::cerr << "[psi::Mutex] lock failed for '" << m_name << "' error=" << rc << std::endl;
    }
}

void Mutex::unlock()
{
    if (!m_shared) {
        return;
    }
    pthread_mutex_unlock(&m_shared->mutex);
}

#elif _WIN32

Mutex::Mutex(const std::string &name)
    : m_name(name)
{
    m_handle = CreateMutex(nullptr, 0, m_name.c_str());
    if (m_handle == nullptr) {
        std::cerr << "[psi::Mutex] CreateMutex failed for '" << m_name << "' error=" << GetLastError() << "\n";
    }
}

Mutex::~Mutex()
{
    if (m_handle != nullptr) {
        CloseHandle(m_handle);
    }
}

void Mutex::lock()
{
    if (m_handle == nullptr) {
        return;
    }
    if (WaitForSingleObject(m_handle, INFINITE) == WAIT_ABANDONED) {
        // The holder died without releasing it; the wait got the mutex all the same.
        ++m_recovered;
        std::cerr << "[psi::Mutex] '" << m_name
                  << "': its previous holder died while holding it (killed, crashed or exited); recovered"
                  << std::endl;
    }
}

void Mutex::unlock()
{
    if (m_handle == nullptr) {
        return;
    }
    ReleaseMutex(m_handle);
}

#endif

} // namespace psi
