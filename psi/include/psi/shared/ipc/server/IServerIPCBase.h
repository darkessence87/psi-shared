#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "psi/shared/ipc/protocol/Serializer.h"

#include "psi/shared/ipc_config.h"

namespace psi::ipc::server {

/**
 * @brief Server side of an IPC service (transport; see IServerIPC for the method dispatch).
 *
 * A server takes one of the service's MAX_SERVERS slots for as long as it lives. Several
 * server processes may serve one service at the same time, each in a slot of its own: the
 * clients find them, also the ones started later, and spread their calls over them. A call
 * is executed and answered by the server that received it; an event reaches the clients from
 * the server that raised it.
 *
 * Each client has a channel of its own in the slot's shared memory (see ChannelSpace), so
 * neither the clients nor the servers of a service wait for each other.
 */
class IServerIPCBase
{
public:
    /// @param configId leave it out: it tells the library which configuration the program was built for.
    IServerIPCBase(const std::string &serviceName, uint64_t configId = detail::configId());
    virtual ~IServerIPCBase();

    /**
     * @brief Start the server thread.
     *
     * The thread sleeps until a client signals that it wrote a call, so calls are picked up
     * at once and an idle server costs no CPU.  @p pollInterval is only a fallback: the longest
     * the thread sleeps without a signal.
     */
    void run(std::chrono::microseconds pollInterval = std::chrono::milliseconds(100));

    /**
     * @brief How long the server thread stays awake after the last call before it sleeps.
     *
     * Default: 50 microseconds. While calls keep coming at least that often, they are taken
     * without the system calls of sleeping and waking, at the price of a busy core for that long
     * after each of them. The time grows by itself, up to 20 times @p spin, while the thread is
     * woken right after falling asleep, and shrinks back when calls get rare.
     * 0 = sleep at once. An idle server sleeps in either case.
     */
    void setIdleSpin(std::chrono::microseconds spin);

    /// @return the slot this server serves, or nullopt if all slots were taken by live servers
    ///         (the server then does nothing).
    std::optional<uint16_t> slot() const;

    /// @return events this server could not deliver because a client's events ring was full.
    uint64_t droppedEvents() const;

protected:
    /// @brief Calls of one client, one serialized IPCCall after another.
    virtual void onReadCallMemory(uint8_t *, uint32_t) = 0;

    /**
     * @brief Send the result of call @p callId back to client @p clientId.
     *
     * May be called from any thread. A result is not lost when the client's ring is full: it is
     * kept and written once the client has read. It is dropped only if the client is gone.
     *
     * @param cbIndex what the call carried in its callback field (the client's generation).
     */
    void onCallback(uint16_t clientId,
                    uint64_t callId,
                    std::optional<uint16_t> cbIndex,
                    const uint8_t *cbData,
                    uint16_t cbLen);

    /// @return false if the event was not sent: it is bigger than IPCConfig::User_EventSpace::EVENT_SZ
    ///         (logged), or this server has no slot.
    template <typename... Args>
    bool notifyEvent(uint16_t event_id, const Args &...args)
    {
        constexpr size_t EVENT_SZ = IPCConfig::User_EventSpace::EVENT_SZ;
        const size_t needed = (size_t(0) + ... + serializer::serializedSize(args));
        if (needed > EVENT_SZ) {
            reportEventTooBig(event_id, needed);
            return false;
        }

        uint8_t data[EVENT_SZ]; // only the first n bytes are sent
        const auto n = serializer::serializeType(data, args...);
        return pushEvent(event_id, data, n);
    }

private:
    /**
     * @brief Write the event to every client that listens to it.
     *
     * May be called from any thread. A client that does not read fast enough loses the event:
     * the server never waits for a client (see droppedEvents()).
     */
    bool pushEvent(uint16_t eventId, const uint8_t *data, uint16_t sz);
    void reportEventTooBig(uint16_t eventId, size_t sz) const;

    void serve(std::chrono::milliseconds timeout);

private:
    /// Shared memory, lease, signals and the server thread (ServerIPCBase.cpp).
    struct Impl;
    std::unique_ptr<Impl> m_impl;

private:
    template <uint16_t EventId, typename... Args>
    friend class IEventServerIPC;
};

} // namespace psi::ipc::server
