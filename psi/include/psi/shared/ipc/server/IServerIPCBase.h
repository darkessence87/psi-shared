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
     * @brief Start the server thread. From now on clients see the server as available.
     *
     * The thread sleeps until a client signals that it wrote a call, so calls are picked up
     * at once and an idle server costs no CPU.  @p pollInterval is only a fallback: the longest
     * the thread sleeps without a signal.
     */
    void run(std::chrono::microseconds pollInterval = std::chrono::milliseconds(100));

    /**
     * @brief Stop the server. **After stop() returns no handler of the server is running and none
     * starts again**, whether the server calls its handlers itself or gives them to a loop
     * (thread::ILoop).
     *
     * - The server thread is stopped and joined: it has left the handler it may have been in.
     * - With a loop: the calls that the loop has not started are answered with
     *   IPCError::TransportFailure at once, so their callers do not wait for a timeout, and do
     *   nothing when the loop gets to them later; the calls that run on loop threads are waited
     *   for. The loop itself is not touched: it may be shared, and it may be interrupted and
     *   destroyed before or after the server.
     * - Clients see the server as unavailable from here on; calls it has not read are left for
     *   the next server of its slot.
     *
     * The handlers belong to the most derived class, so they must not run while that class is
     * being destroyed: **a class with handlers calls stop() first thing in its destructor**. The
     * destructors of IServerIPC and of this class call it too, but by then the members of the
     * classes derived from them are already gone.
     *
     * What a handler started on its own (a thread, a timer, a task it posted elsewhere) is not
     * known to the server and is not waited for; a result given by it later is still sent as long
     * as the server object lives.
     *
     * Not to be called from a handler that runs on the server thread (a server without a loop):
     * the thread would wait for itself. A handler that runs on a loop thread may call it; that one
     * handler is then not waited for. It waits as long as a handler takes: a handler that never
     * returns blocks it. Calling it twice is harmless. run() starts the server again.
     */
    void stop();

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

    /// What the server did since it was created, and what waits now.
    struct Stats final {
        /// Calls taken from the clients (answered with an error or not, they count).
        uint64_t callsServed = 0;
        /// Results written for the clients, and results dropped because their client was gone or
        /// did not read at all.
        uint64_t resultsSent = 0;
        uint64_t resultsDropped = 0;
        /// Results that wait in the server now: their client's results queue is full.
        size_t resultsWaiting = 0;
        /// Events written for the clients (an event that three clients listen to counts three
        /// times), and events not written because a client's events queue was full.
        uint64_t eventsSent = 0;
        uint64_t eventsDropped = 0;
        /// Clients of the service that are alive now.
        uint16_t liveClients = 0;
        /// Bytes of calls that the clients wrote and this server has not read yet; the fullest
        /// call queue of a client, and what one such queue holds.
        uint64_t callBytesWaiting = 0;
        uint32_t fullestCallQueueBytes = 0;
        uint32_t callQueueBytes = 0;
    };
    /**
     * @brief Everything in one call, for a metrics endpoint.
     *
     * May be called from any thread. It asks the system once per client whether the client is
     * alive, so it is meant to be called now and then, not per call.
     */
    Stats stats() const;

protected:
    /// @brief Calls read from the ring of client @p clientId, one serialized IPCCall after another.
    virtual void onReadCallMemory(uint16_t clientId, uint8_t *, uint32_t) = 0;

    /// @return true between run() and stop().
    bool isRunning() const;

    /// @brief Called by stop() when the server thread is gone, before stop() returns: the place
    ///        to finish the calls that were handed to other threads (see IServerIPC).
    virtual void onServerThreadStopped()
    {
    }

    /// @brief Counts @p calls as served (see Stats::callsServed).
    void countCalls(uint64_t calls);

    /**
     * @brief Send the result of call @p callId back to client @p clientId.
     *
     * May be called from any thread. A result is not lost when the client's ring is full: it is
     * kept and written once the client has read. It is dropped if the client is gone, or if the
     * client does not read at all and four times as many results are kept for it as it may
     * have calls waiting for a result (logged).
     *
     * @param cbIndex what the call carried in its callback field (the client's generation).
     */
    void onCallback(uint16_t clientId,
                    uint64_t callId,
                    std::optional<uint16_t> cbIndex,
                    const uint8_t *cbData,
                    uint32_t cbLen);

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

        detail::Scratch data(needed);
        const auto n = serializer::serializeType(data.data(), args...);
        return pushEvent(event_id, data.data(), n);
    }

private:
    /**
     * @brief Write the event to every client that listens to it.
     *
     * May be called from any thread. A client that does not read fast enough loses the event:
     * the server never waits for a client (see droppedEvents()).
     */
    bool pushEvent(uint16_t eventId, const uint8_t *data, uint32_t sz);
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
