#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/**
 * @brief Looking after the system objects that IPC leaves behind.
 *
 * Linux keeps shared memory, semaphores and lock files (all in /dev/shm) until somebody removes
 * them. A process that ends in an orderly way removes the shared memory nobody else uses; one
 * that is killed removes nothing. What is left does no harm to the next start (it is reused),
 * but it keeps its memory, and after a change of version or configuration nobody reuses it.
 *
 * Windows removes an object with the last process that uses it: there is nothing to list or
 * to remove, and both functions do nothing.
 */
namespace psi::ipc {

/// The system objects of one service.
struct ServiceObjects final {
    /// The service name, with its namespace in front ("<namespace>@<service>") if it has one.
    std::string service;
    /// true while a live process is a client or a server of the service.
    bool inUse = false;
    /// The names of the objects (files in /dev/shm).
    std::vector<std::string> objects;
    /// Memory they really take now.
    uint64_t bytes = 0;
};

/// @return the objects of every service found on this machine, of all namespaces and of older
///         psi versions too. Empty on Windows.
std::vector<ServiceObjects> listSystemObjects();

struct RemovedObjects final {
    size_t services = 0;
    size_t objects = 0;
    uint64_t bytes = 0;
};

/**
 * @brief Remove the objects of every service that no live process uses.
 *
 * Meant for the moment before the processes start (a container's entry point, the beginning of a
 * test run): **do not call it while a process of a service that is not in use yet may be
 * starting** - that process could be left with objects whose names are gone, apart from the
 * processes that start after it. A service is in use while a live process has a client or a
 * server of it, or had one before and may make one again; such services are never touched.
 */
RemovedObjects removeStaleObjects();

/// @brief The same for the services of one namespace only (see Namespace.h; "" = the services
///        without a namespace).
RemovedObjects removeStaleObjects(const std::string &ipcNamespace);

} // namespace psi::ipc
