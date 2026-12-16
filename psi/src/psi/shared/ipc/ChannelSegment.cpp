#include "psi/shared/ipc/ChannelSegment.h"

#include "psi/shared/ipc/Namespace.h"

#include <cstdlib>
#include <iostream>
#include <mutex>

namespace psi::ipc::detail {

Segment openSegment(const std::string &serviceKey, uint16_t slot)
{
    static std::mutex s_mtx;
    std::lock_guard<std::mutex> lock(s_mtx);

    Segment segment;
    auto manager = std::dynamic_pointer_cast<i_typed_sm_manager<IPCChannelSpace>>(
        i_sm_managers::create<IPCChannelSpace>(object_name::segment(serviceKey, slot)));
    if (!manager) {
        return segment;
    }

    segment.memory = manager->getSharedMemory();
    if (!segment.memory) {
        manager->loadFromShared();
        segment.memory = manager->getSharedMemory();
    }
    if (segment.memory) {
        segment.space = segment.memory->read();
    }
    return segment;
}

} // namespace psi::ipc::detail

namespace psi::ipc::detail {

std::string configName()
{
    return "calls up to " + std::to_string(IPCConfig::User_CallSpace::CALL_SZ) + " B, results up to "
           + std::to_string(IPCConfig::User_CallbackSpace::DATA_SIZE) + " B, events up to "
           + std::to_string(IPCConfig::User_EventSpace::EVENT_SZ) + " B, "
           + std::to_string(IPCChannelSpace::CHANNELS_SIZE) + " clients";
}

namespace {
bool isName(const std::string &name, size_t longest)
{
    bool valid = name.size() <= longest;
    for (const char c : name) {
        const bool allowed = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'
                             || c == '-' || c == '.';
        valid = valid && allowed;
    }
    return valid;
}

struct NamespaceState {
    std::mutex mtx;
    bool known = false;
    bool valid = true;
    std::string name;
};

NamespaceState &namespaceState()
{
    static auto *state = new NamespaceState(); // never destroyed: used until the very end of the process
    return *state;
}

/// Reads PSI_IPC_NAMESPACE once. Call with the state's mutex held.
void loadNamespace(NamespaceState &state)
{
    if (state.known) {
        return;
    }
    state.known = true;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    const char *value = std::getenv("PSI_IPC_NAMESPACE");
#pragma clang diagnostic pop
    if (value != nullptr) {
        state.name = value;
        state.valid = isName(state.name, MAX_NAMESPACE);
    }
}

bool hasValidNamespace()
{
    auto &state = namespaceState();
    std::lock_guard<std::mutex> lock(state.mtx);
    loadNamespace(state);
    return state.valid;
}
} // namespace

std::string serviceKey(const std::string &service)
{
    auto &state = namespaceState();
    std::lock_guard<std::mutex> lock(state.mtx);
    loadNamespace(state);
    return state.name.empty() || !state.valid ? service : state.name + "@" + service;
}

bool isValidServiceName(const std::string &service, const char *who)
{
    if (service.empty() || !isName(service, MAX_SERVICE_NAME)) {
        std::cerr << "[" << who << "] [" << service << "] is not usable as a service name: a name is 1 to "
                  << MAX_SERVICE_NAME << " characters, each a letter, a digit, '_', '-' or '.'" << std::endl;
        return false;
    }
    if (!hasValidNamespace()) {
        std::cerr << "[" << who << "] [" << service
                  << "] is not usable: the environment variable PSI_IPC_NAMESPACE is not usable as a namespace (up to "
                  << MAX_NAMESPACE << " characters, each a letter, a digit, '_', '-' or '.')" << std::endl;
        return false;
    }
    return true;
}

bool isLibraryConfig(uint64_t programConfigId, const char *who, const std::string &service)
{
    if (programConfigId == configId()) {
        return true;
    }
    std::cerr << "[" << who << "] [" << service
              << "] is not usable: this program was compiled for another IPC configuration than the psi-shared "
                 "library it is linked with (library: "
              << configName()
              << "). Compile the program with the library's configuration (PSI_IPC_CONFIG_32K for psi-shared-32k, PSI_IPC_CONFIG_1M for psi-shared-1m, "
                 "nothing for psi-shared)"
              << std::endl;
    return false;
}

} // namespace psi::ipc::detail

namespace psi::ipc {

std::string ipcNamespace()
{
    auto &state = detail::namespaceState();
    std::lock_guard<std::mutex> lock(state.mtx);
    detail::loadNamespace(state);
    return state.valid ? state.name : std::string {};
}

bool setIpcNamespace(const std::string &name)
{
    if (!detail::isName(name, detail::MAX_NAMESPACE)) {
        return false;
    }
    auto &state = detail::namespaceState();
    std::lock_guard<std::mutex> lock(state.mtx);
    state.known = true;
    state.valid = true;
    state.name = name;
    return true;
}

} // namespace psi::ipc
