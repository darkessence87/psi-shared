#include "psi/shared/os_signal.h"
#include "psi/shared/ipc/SignalPtr.h"

#include <iostream>
#include <thread>

#ifdef _WIN32
#include <Windows.h>
#else
#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <semaphore.h>
#include <sys/stat.h>
#endif

namespace psi {

Signal::Signal(const std::string &name, bool unlinkOnDestroy)
    : m_name(name)
    , m_unlinkOnDestroy(unlinkOnDestroy)
{
#ifdef _WIN32
    // Auto-reset: a successful wait clears it; notifications while it is already set collapse.
    m_handle = CreateEventA(nullptr, FALSE, FALSE, m_name.c_str());
    if (m_handle == nullptr) {
        std::cerr << "[psi::Signal] CreateEvent failed for '" << m_name << "' error=" << GetLastError() << "\n";
    }
#else
    sem_t *sem = sem_open(m_name.c_str(), O_CREAT, S_IRUSR | S_IWUSR, 0);
    if (sem == SEM_FAILED) {
        std::cerr << "[psi::Signal] sem_open failed for '" << m_name << "' errno=" << errno << "\n";
    } else {
        m_handle = sem;
    }
#endif
}

Signal::~Signal()
{
    if (m_handle == nullptr) {
        return;
    }
#ifdef _WIN32
    CloseHandle(m_handle);
#else
    sem_close(static_cast<sem_t *>(m_handle));
    if (m_unlinkOnDestroy) {
        sem_unlink(m_name.c_str());
    }
#endif
}

bool Signal::isValid() const
{
    return m_handle != nullptr;
}

void Signal::notify()
{
    if (m_handle == nullptr) {
        return;
    }
#ifdef _WIN32
    SetEvent(m_handle);
#else
    sem_post(static_cast<sem_t *>(m_handle));
#endif
}

bool Signal::wait(std::chrono::milliseconds timeout)
{
    if (m_handle == nullptr) {
        // No kernel object: degrade to a timed pause so callers never spin.
        std::this_thread::sleep_for(timeout);
        return false;
    }

#ifdef _WIN32
    return WaitForSingleObject(m_handle, static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0;
#else
    auto *sem = static_cast<sem_t *>(m_handle);

    // The monotonic clock where the system has sem_clockwait() (glibc 2.30): a wall clock that is
    // set back while a reader sleeps would stretch its sleep by as much, and with it the time
    // limits of the calls the reader watches.
#if defined(__GLIBC__) && defined(__GLIBC_PREREQ) && __GLIBC_PREREQ(2, 30)
    constexpr clockid_t WAIT_CLOCK = CLOCK_MONOTONIC;
#else
    constexpr clockid_t WAIT_CLOCK = CLOCK_REALTIME;
#endif
    timespec deadline {};
    clock_gettime(WAIT_CLOCK, &deadline);
    const auto ns = deadline.tv_nsec + static_cast<long>(timeout.count() % 1000) * 1000000L;
    deadline.tv_sec += static_cast<time_t>(timeout.count() / 1000) + ns / 1000000000L;
    deadline.tv_nsec = ns % 1000000000L;

    int rc = 0;
    do {
#if defined(__GLIBC__) && defined(__GLIBC_PREREQ) && __GLIBC_PREREQ(2, 30)
        rc = sem_clockwait(sem, WAIT_CLOCK, &deadline);
#else
        rc = sem_timedwait(sem, &deadline);
#endif
    } while (rc == -1 && errno == EINTR);

    if (rc != 0) {
        return false;
    }

    // A semaphore counts every post; collapse them so one pass serves them all (like the auto-reset event).
    while (sem_trywait(sem) == 0) {
    }
    return true;
#endif
}

} // namespace psi

namespace psi::ipc {

void SignalDeleter::operator()(Signal *signal) const noexcept
{
    delete signal;
}

SignalPtr makeSignal(const std::string &name, bool unlinkOnDestroy)
{
    return SignalPtr(new Signal(name, unlinkOnDestroy));
}

void notifySignal(Signal *signal) noexcept
{
    if (signal) {
        signal->notify();
    }
}

} // namespace psi::ipc
