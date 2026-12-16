#pragma once

#include <memory>
#include <string>

#include "psi/shared/i_sm_managers.h"
#include "psi/shared/ipc/Namespace.h"
#include "psi/shared/ipc/SignalNames.h"
#include "psi/shared/ipc_config.h"

namespace psi::ipc::detail {

/// The mapped shared memory of one server slot of a service.
struct Segment {
    std::shared_ptr<i_sm_object<IPCChannelSpace>> memory;
    IPCChannelSpace *space = nullptr;
};

/**
 * @brief Map (and create, if it does not exist yet) the segment of server slot @p slot.
 *
 * A new segment is zero-filled by the system, which is the valid initial state of a
 * ChannelSpace: nothing is written here. One mapping per process and segment.
 *
 * @param serviceKey see detail::serviceKey().
 */
Segment openSegment(const std::string &serviceKey, uint16_t slot);

} // namespace psi::ipc::detail
