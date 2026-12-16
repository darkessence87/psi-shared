#include "psi/shared/ipc/Maintenance.h"

#ifdef __linux__
#include "psi/shared/os_lease.h"
#include "psi/shared/os_mutex.h"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <mutex>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace psi::ipc {

#ifdef __linux__
namespace {
const char *const SHM_DIR = "/dev/shm";

enum class Kind
{
    Lease,
    Signal,
    Mutex,
    Segment
};

struct Object {
    std::string file;
    Kind kind = Kind::Segment;
    /// A segment: the name its shared memory manager has (its mutex is named after it).
    std::string segment;
};

bool startsWith(const std::string &text, const std::string &prefix)
{
    return text.compare(0, prefix.size(), prefix) == 0;
}

/// Removes "<marker><digits>" from the end of @p text. @return false if it does not end like that.
bool stripNumbered(std::string &text, const std::string &marker)
{
    const auto at = text.rfind(marker);
    if (at == std::string::npos || at + marker.size() >= text.size()) {
        return false;
    }
    const bool digits = std::all_of(text.begin() + static_cast<std::ptrdiff_t>(at + marker.size()), text.end(), [](char c) {
        return c >= '0' && c <= '9';
    });
    if (!digits) {
        return false;
    }
    text.erase(at);
    return true;
}

/**
 * @brief Tell whether @p file is an object of IPC and of which service.
 *
 * The names are those of object_name (SignalNames.h), of the shared memory manager
 * ("shmap.<type of the segment>_<name>") and of psi::Mutex ("psi.mtx.<name>").
 */
bool classify(const std::string &file, std::string &service, Kind &kind, std::string &segment)
{
    if (startsWith(file, "sem.psi.ipc.")) {
        service = file.substr(12);
        kind = Kind::Signal;
        return stripNumbered(service, ".call.") || stripNumbered(service, ".wake.");
    }
    if (startsWith(file, "psi.ipc.")) {
        service = file.substr(8);
        kind = Kind::Lease;
        return stripNumbered(service, ".srv.") || stripNumbered(service, ".cl.");
    }
    // The mutex of a mapped segment: "psi.mtx.mutex_" and the file name of the segment.
    if (startsWith(file, "psi.mtx.mutex_shmap.N3psi3ipc")) {
        const auto separator = file.find('_', 14);
        if (separator == std::string::npos || separator + 1 >= file.size()) {
            return false;
        }
        service = file.substr(separator + 1);
        kind = Kind::Mutex;
        stripNumbered(service, "#");
        return !service.empty();
    }
    if (startsWith(file, "psi.mtx.") && file.size() > 11 && file.compare(file.size() - 3, 3, "SMM") == 0) {
        service = file.substr(8, file.size() - 11);
        kind = Kind::Mutex;
        stripNumbered(service, "#");
        return !service.empty();
    }
    // "shmap.", the mangled name of a type of psi::ipc (no '_' in it), '_', the name of the segment.
    if (startsWith(file, "shmap.N3psi3ipc")) {
        const auto separator = file.find('_');
        if (separator == std::string::npos || separator + 1 >= file.size()) {
            return false;
        }
        service = file.substr(separator + 1);
        segment = service;
        kind = Kind::Segment;
        stripNumbered(service, "#");
        return !service.empty();
    }
    return false;
}

std::string pathOf(const std::string &file)
{
    return std::string(SHM_DIR) + "/" + file;
}

/**
 * @brief Test whether a process is attached to the segment (it then holds a shared lock on it),
 *        and remove the segment if @p remove is set and nobody is.
 *
 * Under the mutex of the segment, like attaching and the removal at the exit of a process:
 * a process cannot attach between the test and the removal.
 *
 * @return true if a process is attached.
 */
bool isAttached(const Object &object, bool remove = false)
{
    Mutex mutex(object.segment + "SMM");
    std::lock_guard<Mutex> lock(mutex);

    const int fd = open(pathOf(object.file).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd == -1) {
        return errno != ENOENT;
    }
    const bool attached = flock(fd, LOCK_EX | LOCK_NB) != 0;
    if (!attached && remove) {
        unlink(pathOf(object.file).c_str());
    }
    close(fd); // gives the lock back
    return attached;
}

uint64_t bytesOf(const std::string &file)
{
    struct stat st {};
    if (stat(pathOf(file).c_str(), &st) != 0) {
        return 0;
    }
    return static_cast<uint64_t>(st.st_blocks) * 512u;
}

std::map<std::string, std::vector<Object>> scan()
{
    std::map<std::string, std::vector<Object>> services;
    std::error_code error;
    for (std::filesystem::directory_iterator itr(SHM_DIR, error), end; !error && itr != end; itr.increment(error)) {
        const std::string file = itr->path().filename().string();
        std::string service;
        std::string segment;
        Kind kind = Kind::Segment;
        if (classify(file, service, kind, segment)) {
            services[service].push_back(Object {file, kind, segment});
        }
    }
    return services;
}

bool isInUse(const std::vector<Object> &objects)
{
    // A client or a server holds a lease while it lives.
    for (const auto &object : objects) {
        if (object.kind == Kind::Lease && ProcessLease::isHeld(object.file)) {
            return true;
        }
    }
    // A process that has neither now may get one later, and it keeps the segments it has mapped.
    for (const auto &object : objects) {
        if (object.kind == Kind::Segment && isAttached(object)) {
            return true;
        }
    }
    return false;
}
} // namespace

std::vector<ServiceObjects> listSystemObjects()
{
    std::vector<ServiceObjects> result;
    for (const auto &[service, objects] : scan()) {
        auto &entry = result.emplace_back();
        entry.service = service;
        entry.inUse = isInUse(objects);
        for (const auto &object : objects) {
            entry.objects.push_back(object.file);
            entry.bytes += bytesOf(object.file);
        }
        std::sort(entry.objects.begin(), entry.objects.end());
    }
    return result;
}

namespace {
RemovedObjects removeStale(const std::string *onlyNamespace)
{
    RemovedObjects removed;
    for (const auto &[service, objects] : scan()) {
        if (onlyNamespace != nullptr) {
            const auto at = service.find('@');
            const std::string ns = at == std::string::npos ? std::string {} : service.substr(0, at);
            if (ns != *onlyNamespace) {
                continue;
            }
        }
        if (isInUse(objects)) {
            continue;
        }

        // The segments first: a process may have attached since the look above.
        bool attached = false;
        for (const auto &object : objects) {
            if (object.kind == Kind::Segment && !attached) {
                const uint64_t bytes = bytesOf(object.file);
                attached = isAttached(object, true);
                if (!attached) {
                    ++removed.objects;
                    removed.bytes += bytes;
                }
            }
        }
        if (attached) {
            continue;
        }
        // And the leases once more, right before their files go: a process that took one since
        // the look above keeps the service.
        bool held = false;
        for (const auto &object : objects) {
            held = held || (object.kind == Kind::Lease && ProcessLease::isHeld(object.file));
        }
        if (held) {
            continue;
        }

        ++removed.services;
        for (const auto &object : objects) {
            if (object.kind == Kind::Segment) {
                continue;
            }
            const uint64_t bytes = bytesOf(object.file);
            if (unlink(pathOf(object.file).c_str()) == 0) {
                ++removed.objects;
                removed.bytes += bytes;
            }
        }
    }
    return removed;
}
} // namespace

RemovedObjects removeStaleObjects()
{
    return removeStale(nullptr);
}

RemovedObjects removeStaleObjects(const std::string &ipcNamespace)
{
    return removeStale(&ipcNamespace);
}

#else

std::vector<ServiceObjects> listSystemObjects()
{
    return {};
}

RemovedObjects removeStaleObjects()
{
    return {};
}

RemovedObjects removeStaleObjects(const std::string &)
{
    return {};
}

#endif

} // namespace psi::ipc
