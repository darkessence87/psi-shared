
#pragma once

#include <stdint.h>

namespace psi::ipc {

enum IPCError : uint16_t
{
    None = 0,
    Timeout = 1,
    TransportFailure = 2,
    InvalidPayload = 3,
    /// The server could not handle the call: its handler threw an exception.
    ServerError = 4
};

} // namespace psi::ipc
