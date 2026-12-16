
#pragma once

#include <assert.h>
#include <cstdlib>
#include <map>
#include <mutex>

#ifdef __linux__
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#endif

#include "psi/shared/i_sm_manager.h"

#include "sm_object_impl.h"

namespace psi {

template <typename C>
class sm_manager_impl final : public i_typed_sm_manager<C>
{
public:
    sm_manager_impl(const std::string &name)
        : m_mutex(name + "SMM")
    {
        const std::string fName = typeid(C).name();
        auto separator = fName.find_last_of(':');
        if (separator == std::string::npos) {
            separator = fName.find_last_of(' ');
        }

        m_fileName = fName.substr(separator + 1) + "_" + name;
    }

    ~sm_manager_impl() override
    {
        freeMemory();
    }

    static std::shared_ptr<sm_manager_impl> create(const std::string &name = std::string{})
    {
        auto &reg = registry();

        std::lock_guard<std::mutex> guard(reg.mtx);
        auto itr = reg.managers.find(name);
        if (itr != reg.managers.end()) {
            return itr->second;
        }

#ifdef __linux__
        // Managers are never destroyed (see registry()), so the segments are released at exit.
        static std::once_flag s_atExit;
        std::call_once(s_atExit, [] { std::atexit(&sm_manager_impl::releaseAllAtExit); });
#endif

        auto mgr = std::make_shared<sm_manager_impl<C>>(name);
        auto [it, _] = reg.managers.emplace(name, mgr);
        return it->second;
    }

    bool isShared() override
    {
        std::lock_guard<Mutex> lock(m_mutex);

        // open existing shared object
#ifdef __linux__
        int objectId = shm_open(mapFileName().c_str(), O_EXCL | O_RDWR, 0);
        if (objectId != -1) {
            close(objectId);
            return true;
        }
#endif

#ifdef _WIN32
        // OpenFileMapping only opens an existing mapping, so success alone means "shared".
        // (GetLastError() is not set on success: checking it read whatever an earlier call left.)
        const auto objectId = OpenFileMapping(FILE_MAP_ALL_ACCESS,    // read/write access
                                              FALSE,                  // do not inherit the name
                                              mapFileName().c_str()); // name of mapping object
        if (objectId != nullptr) {
            CloseHandle(objectId);
            return true;
        }
#endif

        return false;
    }

    void loadToShared(const void *object, size_t object_sz) override
    {
        static_assert(std::is_trivially_copyable_v<C>, "Shared memory object must be trivially copyable");

        if (!object || object_sz != sizeof(C)) {
            assert(false && "Shared memory write: invalid object or size");
            return;
        }

        std::lock_guard<Mutex> lock(m_mutex);

        createImpl();
        if (object && m_sharedObject) {
            m_sharedObject->lock();
            m_sharedObject->write(static_cast<const C *>(object));
            m_sharedObject->unlock();
        }
    }

    void *loadFromShared() override
    {
        std::lock_guard<Mutex> lock(m_mutex);

        createImpl();
        return m_sharedObject ? m_sharedObject->read() : nullptr;
    }

    std::shared_ptr<i_sm_object<C>> getSharedMemory() override
    {
        return m_sharedObject;
    }

    std::string name() const override
    {
        return m_fileName;
    }

private:
    struct Registry {
        std::mutex mtx;
        std::map<std::string, std::shared_ptr<sm_manager_impl<C>>> managers;
    };

    /// Never destroyed: managers are used until the very end of the process (no exit-time destructors).
    static Registry &registry()
    {
        static auto *reg = new Registry();
        return *reg;
    }

#ifdef __linux__
    /**
     * @brief Remove the segments no other process is attached to.
     *
     * A POSIX shared memory object lives until shm_unlink(), and nothing called it: every
     * service left its segments in /dev/shm for good (~10 MB each with the default spaces).
     * Windows drops a mapping with its last handle; this gives Linux the same lifetime.
     *
     * Each attached process holds a shared flock() on the segment (released by the kernel even
     * if the process dies). At exit, an exclusive flock that succeeds means nobody else is
     * attached: the name is removed. The mapping itself stays valid until the process ends, so
     * threads still running are not affected. The segment's mutex keeps a process that is just
     * attaching from racing with the removal.
     *
     * A forked child inherits the descriptor (and its lock) and the atexit handler: only the
     * process that attached releases, so a child leaving with exit() does not remove its
     * parent's segment. (A parent that exits while a forked child goes on using the segment
     * does remove the name; the child keeps its mapping but new processes get a new segment.)
     */
    static void releaseAllAtExit()
    {
        auto &reg = registry();
        std::lock_guard<std::mutex> guard(reg.mtx);
        for (auto &[name, mgr] : reg.managers) {
            mgr->releaseIfUnused();
        }
    }

    static bool hasExpectedSize(int fd)
    {
        struct stat st {};
        return fstat(fd, &st) == 0 && st.st_size == static_cast<off_t>(MAX_OBJECT_SIZE);
    }

    void releaseIfUnused()
    {
        std::lock_guard<Mutex> lock(m_mutex);
        if (m_fd == -1 || m_attachedPid != getpid()) {
            return;
        }
        if (flock(m_fd, LOCK_EX | LOCK_NB) == 0) {
            shm_unlink(mapFileName().c_str());
        }
    }
#endif

    void freeMemory()
    {
        std::lock_guard<Mutex> lock(m_mutex);
        m_sharedObject.reset();
    }

    const MappedFile tryOpenMap(const char *mapName)
    {
        MappedFile mapFile;
        mapFile.name = mapName;

        // open existing shared object
#ifdef __linux__
        mapFile.id = shm_open(mapName, O_EXCL | O_RDWR, 0);
        if (mapFile.id != -1 && !hasExpectedSize(mapFile.id)) {
            // Left by a build with another layout of C (e.g. an older psi), or by a process that
            // died between creating and sizing it. Mapping it would fault (SIGBUS) on the first
            // access past its end; the processes still using it cannot talk to this one anyway.
            // Runs under m_mutex, so nobody is creating or attaching to it right now.
            close(mapFile.id);
            mapFile.id = -1;
            shm_unlink(mapName);
            std::cerr << "[psi::shared] replaced shared memory object [" << mapName
                      << "]: its size does not match this build's layout (" << sizeof(C)
                      << " bytes; left by a different psi version or a crashed process)" << std::endl;
        }
        if (mapFile.id != -1) {
            flock(mapFile.id, LOCK_SH | LOCK_NB); // attached (see releaseIfUnused())
            // load shared object into memory space
            mapFile.handle = mmap(NULL, MAX_OBJECT_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, mapFile.id, 0);
            if (mapFile.handle == MAP_FAILED) {
                mapFile.handle = nullptr; // reported by the caller
            }
            return mapFile;
        }
#endif

#ifdef _WIN32
        mapFile.id = OpenFileMapping(FILE_MAP_ALL_ACCESS, // read/write access
                                     FALSE,               // do not inherit the name
                                     mapName);            // name of mapping object
        if (mapFile.id != nullptr) {
            // load shared object into memory space
            mapFile.handle = MapViewOfFile(mapFile.id,          // handle to map object
                                           FILE_MAP_ALL_ACCESS, // read/write permission
                                           0,
                                           0,
                                           MAX_OBJECT_SIZE);
            return mapFile;
        }
#endif

        // create shared object
#ifdef __linux__
        mapFile.id = shm_open(mapName, O_CREAT | O_RDWR, S_IRUSR | S_IWUSR);
        if (mapFile.id == -1) {
            std::cerr << "Could not create/open shared object: " << m_fileName << std::endl;
            return mapFile;
        }
        flock(mapFile.id, LOCK_SH | LOCK_NB); // attached (see releaseIfUnused())

        // init shared object
        if (ftruncate(mapFile.id, MAX_OBJECT_SIZE) == -1) {
            std::cerr << "Could not init shared object: " << m_fileName << std::endl;
            return mapFile;
        }
#endif

#ifdef _WIN32
        mapFile.id = CreateFileMapping(INVALID_HANDLE_VALUE, // use paging file
                                       nullptr,              // default security
                                       PAGE_READWRITE,       // read/write access
                                       0,                    // maximum object size (high-order DWORD)
                                       MAX_OBJECT_SIZE,      // maximum object size (low-order DWORD)
                                       mapName);             // name of mapping object
        if (mapFile.id == nullptr) {
            std::cerr << "Could not create/open shared object: " << m_fileName << std::endl;
            return mapFile;
        }
#endif

        // load shared object into memory space
#ifdef __linux__
        mapFile.handle = mmap(NULL, MAX_OBJECT_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, mapFile.id, 0);
        if (mapFile.handle == MAP_FAILED) {
            mapFile.handle = nullptr; // reported by the caller
        }
#endif

#ifdef _WIN32
        mapFile.handle = MapViewOfFile(mapFile.id,          // handle to map object
                                       FILE_MAP_ALL_ACCESS, // read/write permission
                                       0,
                                       0,
                                       MAX_OBJECT_SIZE);
#endif

        return mapFile;
    }

    void createImpl()
    {
        // create/open shared memory
        const auto &mapFile = tryOpenMap(mapFileName().c_str());
        if (!mapFile.handle) {
            std::cerr << "Could not create/open mapping file: " << m_fileName << std::endl;
            return;
        }

        // std::cout << "size: " << sizeof(C) << ", max_size: " << MAX_OBJECT_SIZE << std::endl;
        m_sharedObject = std::make_shared<sm_object_impl<C>>(MAX_OBJECT_SIZE, mapFile);
#ifdef __linux__
        m_fd = mapFile.id;
        m_attachedPid = getpid();
#endif
    }

    std::string mapFileName() const
    {
        return std::string("shmap.") + m_fileName;
    }

private:
    static constexpr size_t MAX_OBJECT_SIZE = sizeof(C);
    std::string m_fileName;
    Mutex m_mutex;
    std::shared_ptr<sm_object_impl<C>> m_sharedObject;
#ifdef __linux__
    /// The current segment's descriptor (owned by m_sharedObject), holding this process's flock.
    int m_fd = -1;
    pid_t m_attachedPid = 0;
#endif

private:
    sm_manager_impl(const sm_manager_impl &) = delete;
    sm_manager_impl &operator=(const sm_manager_impl &) = delete;
};

} // namespace psi
