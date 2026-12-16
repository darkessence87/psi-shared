#pragma once

#include <cstddef>
#include <cstdint>

#include "psi/shared/ipc/IPCCall.h"
#include "psi/shared/ipc/IPCCallback.h"
#include "psi/shared/ipc/protocol/Serializer.h"
#include "psi/shared/ipc_config.h"

/**
 * @brief The limits of the configuration this program is built for, and the size a message takes.
 *
 * All sizes are bytes of serialized values: a number takes its own size, a string 8 bytes and
 * its characters, a vector 8 bytes and its elements.
 */
namespace psi::ipc::limits {

/// Most bytes the arguments of one call may take (the callback, if any, takes none).
inline constexpr size_t MAX_CALL_ARGS = IPCCallT<IPCConfig::User_CallSpace::CALL_SZ>::MAX_ARGS_SZ;
/// Most bytes the values of one result may take: the arguments of IPCCallback::success(), or the
/// value a method returns.
inline constexpr size_t MAX_RESULT = IPCConfig::User_CallbackSpace::DATA_SIZE - IPCCallback<>::RESULT_HEAD;
/// Most bytes the arguments of one event may take.
inline constexpr size_t MAX_EVENT = IPCConfig::User_EventSpace::EVENT_SZ;

/// Most live clients of one service (a client object is one client).
inline constexpr size_t MAX_CLIENTS = IPCChannelSpace::CHANNELS_SIZE;
/// Most calls of one client that are sent and wait for their result; more wait in the client
/// (see IClientIPC::setCallBacklogLimit()).
inline constexpr size_t MAX_CALLS_IN_FLIGHT = IPCConfig::User_CallbackSpace::QUEUE_SIZE;
/// Most server processes of one service at the same time.
inline constexpr size_t MAX_SERVER_PROCESSES = MAX_SERVERS;
/// Shared memory reserved per server process of a service (the system gives real memory only
/// to the parts that are used).
inline constexpr size_t SEGMENT_BYTES = sizeof(IPCChannelSpace);

/// @return the bytes that @p values take when they are sent together as the arguments of a
///         call, the values of a result or the arguments of an event.
template <typename... T>
size_t serializedSize(const T &...values)
{
    return (size_t(0) + ... + serializer::serializedSize(values));
}

/// @return true if @p values can be the arguments of one call.
template <typename... T>
bool fitsCall(const T &...values)
{
    return serializedSize(values...) <= MAX_CALL_ARGS;
}

/// @return true if @p values can be the values of one result.
template <typename... T>
bool fitsResult(const T &...values)
{
    return serializedSize(values...) <= MAX_RESULT;
}

/// @return true if @p values can be the arguments of one event.
template <typename... T>
bool fitsEvent(const T &...values)
{
    return serializedSize(values...) <= MAX_EVENT;
}

} // namespace psi::ipc::limits
