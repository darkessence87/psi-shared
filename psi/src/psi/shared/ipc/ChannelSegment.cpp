#include "psi/shared/ipc/ChannelSegment.h"

#include <iostream>
#include <mutex>

namespace psi::ipc::detail {

Segment openSegment(const std::string &service, uint16_t slot)
{
    static std::mutex s_mtx;
    std::lock_guard<std::mutex> lock(s_mtx);

    Segment segment;
    auto manager = std::dynamic_pointer_cast<i_typed_sm_manager<IPCChannelSpace>>(
        i_sm_managers::create<IPCChannelSpace>(object_name::segment(service, slot)));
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

bool isLibraryConfig(uint64_t programConfigId, const char *who, const std::string &service)
{
    if (programConfigId == configId()) {
        return true;
    }
    std::cerr << "[" << who << "] [" << service
              << "] is not usable: this program was compiled for another IPC configuration than the psi-shared "
                 "library it is linked with (library: "
              << configName()
              << "). Compile the program with the library's configuration (PSI_IPC_CONFIG_32K for psi-shared-32k, "
                 "nothing for psi-shared)"
              << std::endl;
    return false;
}

} // namespace psi::ipc::detail
