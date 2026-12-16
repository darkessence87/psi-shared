#pragma once

#include <cstdint>
#include <string>

/// Names of the system-wide objects shared by the processes of an IPC service.
namespace psi::ipc::object_name {

/// Shared memory of server slot @p slot (the name given to the shared memory manager).
/// A service name has no '#', so the segments of two services never share a name.
inline std::string segment(const std::string &service, uint16_t slot)
{
    return slot == 0 ? service : service + "#" + std::to_string(slot);
}

/// Lease held by the server process of slot @p slot while it lives.
inline std::string serverLease(const std::string &service, uint16_t slot)
{
    return "psi.ipc." + service + ".srv." + std::to_string(slot);
}

/// Lease held by the client process that owns channel @p channel while it lives.
inline std::string clientLease(const std::string &service, uint16_t channel)
{
    return "psi.ipc." + service + ".cl." + std::to_string(channel);
}

/// Signal: clients -> the server of slot @p slot, "a call was written" (or results were read).
inline std::string serverSignal(const std::string &service, uint16_t slot)
{
    return "psi.ipc." + service + ".call." + std::to_string(slot);
}

/// Signal: servers -> the client of channel @p channel, "a result or an event was written"
/// (or a server started or stopped).
inline std::string clientSignal(const std::string &service, uint16_t channel)
{
    return "psi.ipc." + service + ".wake." + std::to_string(channel);
}

} // namespace psi::ipc::object_name
