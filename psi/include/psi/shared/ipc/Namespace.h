#pragma once

#include <string>

namespace psi::ipc {

/**
 * @brief The namespace of this process: a prefix in the name of every system object of IPC
 *        (shared memory, semaphores, leases, mutexes).
 *
 * Processes in different namespaces do not see each other's services, even when the services
 * have the same name: two sets of processes on one machine (two test runs, two installations)
 * are kept apart by giving each a namespace of its own.
 *
 * It is taken from the environment variable PSI_IPC_NAMESPACE the first time it is needed,
 * unless setIpcNamespace() was called before. Empty (the default) = no prefix, the names of
 * older versions. A namespace is up to 32 characters, each a letter, a digit, '_', '-' or '.'.
 * With a value of PSI_IPC_NAMESPACE that is not such a name no client or server works (logged):
 * silently sharing objects with other processes is what the variable was set to avoid.
 *
 * A client or server keeps the namespace it was created in.
 */
std::string ipcNamespace();

/**
 * @brief Set the namespace for the clients and servers created from now on in this process
 *        (instead of PSI_IPC_NAMESPACE).
 * @return false if @p name is not usable as a namespace; nothing changes then.
 */
bool setIpcNamespace(const std::string &name);

namespace detail {
/// Longest namespace.
inline constexpr size_t MAX_NAMESPACE = 32;
/// What the names of a service's system objects are made of: "<namespace>@<service>", or the
/// service name alone without a namespace.
std::string serviceKey(const std::string &service);
} // namespace detail

} // namespace psi::ipc
