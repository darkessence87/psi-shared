
#ifndef PSI_SHARED_IPC_CONFIG_H
#define PSI_SHARED_IPC_CONFIG_H

#include "psi/shared/i_sm_managers.h"
#include "psi/shared/ipc/space/CallSpace.h"
#include "psi/shared/ipc/space/CallbackSpace.h"
#include "psi/shared/ipc/space/ChannelSpace.h"
#include "psi/shared/ipc/space/EventSpace.h"

namespace psi::ipc {

/// Calls, results and events up to 512 bytes; 32 clients. Library: psi-shared.
struct IPCConfig_Default {
    using User_CallSpace = CallSpace_Default;
    using User_CallbackSpace = CallbackSpace_Default;
    using User_EventSpace = EventSpace_Default;
};

/**
 * @brief Calls, results and events up to 32 KB; 16 clients; 512 calls of a client in flight.
 *
 * Library: psi-shared-32k. Compile everything that includes psi-shared headers with
 * PSI_IPC_CONFIG_32K defined and link psi-shared-32k instead of psi-shared.
 */
struct IPCConfig_32K {
    using User_CallSpace = CallSpace<512, 32768>;
    using User_CallbackSpace = CallbackSpace<512, 32768>;
    using User_EventSpace = EventSpace<8, 32768, 256>;
};

/// The limits of a configuration with messages above 64 KB (the space types hold 16-bit sizes).
template <uint16_t MAX_QUEUE_SIZE, uint32_t MAX_DATA_LENGTH>
struct CallLimits {
    static constexpr uint16_t QUEUE_SIZE = MAX_QUEUE_SIZE;
    static constexpr uint32_t CALL_SZ = MAX_DATA_LENGTH;
};
template <uint16_t MAX_QUEUE_SIZE, uint32_t MAX_DATA_LENGTH>
struct ResultLimits {
    static constexpr uint16_t QUEUE_SIZE = MAX_QUEUE_SIZE;
    static constexpr uint32_t DATA_SIZE = MAX_DATA_LENGTH;
};
template <uint16_t MAX_CLIENTS_SIZE, uint32_t MAX_DATA_LENGTH, uint16_t MAX_QUEUE_SIZE>
struct EventLimits {
    static constexpr uint16_t CLIENTS_SIZE = MAX_CLIENTS_SIZE;
    static constexpr uint16_t QUEUE_SIZE = MAX_QUEUE_SIZE;
    static constexpr uint32_t EVENT_SZ = MAX_DATA_LENGTH;
};

/**
 * @brief Calls, results and events up to 1 MB; 8 clients; 512 calls of a client in flight.
 *
 * Library: psi-shared-1m. Compile everything that includes psi-shared headers with
 * PSI_IPC_CONFIG_1M defined and link psi-shared-1m instead of psi-shared.
 */
struct IPCConfig_1M {
    using User_CallSpace = CallLimits<512, 1048576>;
    using User_CallbackSpace = ResultLimits<512, 1048576>;
    using User_EventSpace = EventLimits<4, 1048576, 256>;
};

} // namespace psi::ipc

// The configuration is a compile-time choice that the psi-shared library is built with too:
// a program and the library it links must agree (checked when a client or server is created).
//   PSI_IPC_CONFIG_32K         use IPCConfig_32K (prebuilt as psi-shared-32k)
//   PSI_IPC_CONFIG_1M          use IPCConfig_1M (prebuilt as psi-shared-1m)
//   PSI_IPC_CONFIG=<type>      use a configuration of your own (the type must be visible here,
//                              e.g. from a force-included header; build the library yourself)
#ifndef PSI_IPC_CONFIG
#if defined(PSI_IPC_CONFIG_1M)
#define PSI_IPC_CONFIG psi::ipc::IPCConfig_1M
#elif defined(PSI_IPC_CONFIG_32K)
#define PSI_IPC_CONFIG psi::ipc::IPCConfig_32K
#else
#define PSI_IPC_CONFIG psi::ipc::IPCConfig_Default
#endif
#endif

namespace psi::ipc {
using IPCConfig = PSI_IPC_CONFIG;

namespace detail {
/// The power of two that is >= @p bytes (and >= 4 KB).
constexpr uint32_t ringBytes(uint64_t bytes)
{
    uint32_t size = 4096;
    while (size < bytes) {
        size <<= 1;
    }
    return size;
}

/**
 * @brief Size of a channel's ring: what the configuration asks for, but not more than 2 MB or
 *        four of the largest records, whichever is more.
 *
 * A ring is used round and round, so in time all of it is real memory: a ring far bigger than
 * its largest record would cost memory for nothing.
 */
constexpr uint32_t ringBytes(uint64_t wanted, uint64_t largestRecord)
{
    const uint64_t most = ringBytes(4 * largestRecord) > 2097152u ? ringBytes(4 * largestRecord) : 2097152u;
    return ringBytes(wanted < most ? wanted : most);
}

constexpr uint16_t channelCount(uint16_t eventClients)
{
    return eventClients >= 32 ? uint16_t(64) : static_cast<uint16_t>(eventClients * 2);
}
} // namespace detail

/**
 * @brief The shared memory layout that the configuration @p Config stands for.
 *
 * The three spaces of a configuration are no longer shared memory objects themselves; they
 * give the limits and the sizes of every client's channel:
 *
 *   User_CallSpace      CALL_SZ: largest call.     Calls ring:   QUEUE_SIZE * CALL_SZ / 8 bytes.
 *   User_CallbackSpace  DATA_SIZE: largest result. Results ring: QUEUE_SIZE * DATA_SIZE / 8 bytes.
 *                       QUEUE_SIZE: most calls of one client waiting for their result.
 *   User_EventSpace     EVENT_SZ: largest event.   Events ring:  QUEUE_SIZE * EVENT_SZ / 4 bytes.
 *                       CLIENTS_SIZE: half the number of live clients of a service (at most 64).
 *
 * Default: 32 clients, 64 KB + 64 KB + 128 KB per client, 8 MB per server slot. Records take
 * only their own size, so the rings hold thousands of typical calls. Memory of a channel is
 * touched (and so really allocated by the system) only once a client uses it.
 */
template <typename Config>
using ChannelSpaceOf = ChannelSpace<
    detail::channelCount(Config::User_EventSpace::CLIENTS_SIZE),
    detail::ringBytes(uint64_t(Config::User_CallSpace::QUEUE_SIZE) * Config::User_CallSpace::CALL_SZ / 8,
                      Config::User_CallSpace::CALL_SZ),
    detail::ringBytes(uint64_t(Config::User_CallbackSpace::QUEUE_SIZE) * Config::User_CallbackSpace::DATA_SIZE / 8,
                      Config::User_CallbackSpace::DATA_SIZE),
    detail::ringBytes(uint64_t(Config::User_EventSpace::QUEUE_SIZE) * Config::User_EventSpace::EVENT_SZ / 4,
                      Config::User_EventSpace::EVENT_SZ)>;

using IPCChannelSpace = ChannelSpaceOf<IPCConfig>;

// A ring holds a few of the largest records at least.
static_assert(IPCChannelSpace::CALL_RING_SZ >= 3u * IPCConfig::User_CallSpace::CALL_SZ);
static_assert(IPCChannelSpace::RESULT_RING_SZ >= 3u * (IPCConfig::User_CallbackSpace::DATA_SIZE + RESULT_HEAD_SZ));
static_assert(IPCChannelSpace::EVENT_RING_SZ >= 3u * (IPCConfig::User_EventSpace::EVENT_SZ + EVENT_HEAD_SZ));
// A message is copied a few times on its way: this is a transport for messages, not for files.
static_assert(IPCConfig::User_CallSpace::CALL_SZ <= 16u * 1048576u && IPCConfig::User_CallbackSpace::DATA_SIZE <= 16u * 1048576u
              && IPCConfig::User_EventSpace::EVENT_SZ <= 16u * 1048576u);
// A call holds at least its head, a result its error code and an error text.
static_assert(IPCConfig::User_CallSpace::CALL_SZ >= 64 && IPCConfig::User_CallbackSpace::DATA_SIZE >= 64);

namespace detail {
/**
 * @brief A number that differs between configurations.
 *
 * Headers pass it to the library when a client or server is created (as a default argument,
 * so it is the value of the program's own build): the library refuses to work with a program
 * built for another configuration instead of using memory of another layout.
 */
constexpr uint64_t configId()
{
    uint64_t id = 1469598103934665603ull;
    for (const uint64_t value : {uint64_t(sizeof(IPCChannelSpace)),
                                 uint64_t(IPCChannelSpace::CHANNELS_SIZE),
                                 uint64_t(IPCChannelSpace::CALL_RING_SZ),
                                 uint64_t(IPCChannelSpace::RESULT_RING_SZ),
                                 uint64_t(IPCChannelSpace::EVENT_RING_SZ),
                                 uint64_t(IPCConfig::User_CallSpace::CALL_SZ),
                                 uint64_t(IPCConfig::User_CallbackSpace::DATA_SIZE),
                                 uint64_t(IPCConfig::User_CallbackSpace::QUEUE_SIZE),
                                 uint64_t(IPCConfig::User_EventSpace::EVENT_SZ)}) {
        id = (id ^ value) * 1099511628211ull;
    }
    return id;
}

/// Short description of this build's configuration, for messages.
std::string configName();
/// The names of the system objects of a service are made of its name: it must be usable in them.
constexpr size_t MAX_SERVICE_NAME = 100;
/// @return true if @p service can be a service name (see MAX_SERVICE_NAME); logs the reason otherwise.
bool isValidServiceName(const std::string &service, const char *who);
/// @return true if @p programConfigId is the library's own configId(); logs the mismatch otherwise.
bool isLibraryConfig(uint64_t programConfigId, const char *who, const std::string &service);
} // namespace detail
} // namespace psi::ipc

namespace psi {
template <>
std::shared_ptr<i_sm_manager> i_sm_managers::create<ipc::IPCChannelSpace>(const std::string &);
} // namespace psi

#endif
