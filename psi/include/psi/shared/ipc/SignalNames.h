#pragma once

#include <cstdint>
#include <string>

/// Names of the cross-process wake-up signals (psi::Signal) shared by an IPC client and server.
namespace psi::ipc::signal_name {

/// Clients -> server: "a call was pushed to CallSpace".
inline std::string call(const std::string &service)
{
    return "psi.ipc." + service + ".call";
}

/// Server -> one client: "a result was written to CallbackSpace for you" (per call client id).
inline std::string callback(const std::string &service, uint16_t clientId)
{
    return "psi.ipc." + service + ".cb." + std::to_string(clientId);
}

/// Server -> one client: "an event was pushed to your EventSpace ring" (per event client slot).
inline std::string event(const std::string &service, uint16_t eventClientId)
{
    return "psi.ipc." + service + ".ev." + std::to_string(eventClientId);
}

} // namespace psi::ipc::signal_name
