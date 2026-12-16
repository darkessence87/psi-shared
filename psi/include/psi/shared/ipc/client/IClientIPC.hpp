#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <list>
#include <memory>
#include <mutex>
#include <optional>

#include "psi/comm/Attribute.h"
#include "psi/comm/SafeCaller.h"
#include "psi/shared/ipc/IPCCall.h"
#include "psi/shared/ipc/IPCCallback.h"
#include "psi/shared/ipc/TemplateHelpers.h"
#include "psi/shared/ipc/protocol/Deserializer.h"
#include "psi/shared/ipc/protocol/Serializer.h"
#include "psi/thread/ILoop.h"

#include "psi/shared/ipc_config.h"

#include "Types.h"

namespace psi::ipc::client {

/**
 * @brief Client side of an IPC service.
 *
 * A client owns one channel of the service (see ChannelSpace): rings of its own for its calls,
 * their results and the events sent to it. Nothing on the way of a call is shared with other
 * clients, so clients do not slow each other down.
 *
 * A service may be served by several server processes at once. The client finds them by itself,
 * also the ones that start later, and spreads its calls over them in turn; each call is answered
 * by the server that got it. Calls made while no server is running wait for the first one.
 */
class IClientIPC
{
public:
    using IsServerAvailableAttribute = comm::Attribute<bool>;

    /// @param configId leave it out: it tells the library which configuration the program was built for.
    IClientIPC(const std::string &name,
               std::shared_ptr<psi::thread::ILoop> loop,
               uint64_t configId = detail::configId());

    virtual ~IClientIPC();

    /**
     * @brief Start the reader thread: results and events are taken from now on.
     *
     * A call with a callback or a returned value needs a connected client: made on a client that
     * is not connected it fails at once (TransportFailure). Calls without a result can be made
     * at any time.
     *
     * @return false if the service has no free channel (all are used by live clients).
     */
    bool connect();
    /**
     * @brief Stop the reader thread; calls that wait for a result fail (TransportFailure).
     *
     * Not to be called from a callback of this client that runs on its reader thread (a
     * result, a timeout, an event or the availability attribute of a client without a loop).
     */
    void disconnect();

    /// true while at least one server of the service is running.
    IsServerAvailableAttribute::Interface &isServerAvailableAttribute();

    /**
     * @brief How long the reader thread stays awake after the last result or event before it sleeps.
     *
     * Default: 50 microseconds. While results or events keep coming at least that often, they are
     * taken without the system calls of sleeping and waking, at the price of a busy core for that
     * long after each of them. The time grows by itself, up to 20 times @p spin, while the reader
     * is woken right after falling asleep, and shrinks back when messages get rare.
     * 0 = sleep at once (lowest CPU use, several microseconds more per result when they come one
     * at a time). An idle client sleeps in either case.
     */
    void setIdleSpin(std::chrono::microseconds spin);

    /**
     * @brief How long the client stays awake for the result of a call it has just sent.
     *
     * After a pause everything sleeps: the server thread, the client's reader thread and, in a call
     * that returns a value, the calling thread. Woken one after another they cost three wake-ups
     * of the system per call. So a call with a result wakes the reader at once, while the server is
     * still waking up, and the reader (and the caller of a call that returns a value) looks for
     * the result for up to @p spin before it sleeps: one wake-up, the server's, is left.
     *
     * Default: 200 microseconds. The price is a busy core for the time until the result comes, at
     * most @p spin per call; a client that makes no calls sleeps as before. 0 = off.
     */
    void setResultSpin(std::chrono::microseconds spin);

    /// What callServer() calls that could not be sent at once did (see setCallBacklogLimit()).
    struct CallBacklog final {
        /// Calls waiting in the client now, and the bytes of their arguments.
        size_t waiting = 0;
        size_t waitingBytes = 0;
        /// The most that waited at the same time since the client was created.
        size_t peakWaiting = 0;
        size_t peakBytes = 0;
        /// Calls that had to wait since the client was created.
        uint64_t delayed = 0;
    };

    /**
     * @brief How many calls may wait in the client when they cannot be sent at once.
     *
     * A call cannot be sent at once when the server has not read the client's earlier calls yet
     * (the call queue is full) or when too many calls of this client wait for their result
     * (IPCConfig::User_CallbackSpace::QUEUE_SIZE). Such a call is kept in the client and sent as
     * soon as there is room, after the calls that waited before it: the order of the calls of a
     * client stays the order in which they were made. The time limit of a call counts from the
     * moment it was made, so a call that waits too long fails with IPCError::Timeout like any other.
     *
     * Only above the limit a call fails at once ("Not enough space for callback processing",
     * "Call queue is full"). Default: 100 000 calls and 64 MB. 0 for either = no call waits.
     * Calls wait only in a connected client (its reader thread sends them).
     */
    void setCallBacklogLimit(size_t calls, size_t bytes);
    CallBacklog callBacklog() const;
    /// Calls that could not be sent at once and had to wait in the client (a sign of overload).
    uint64_t delayedCalls() const;

    /**
     * @brief Be told when events did not reach this client.
     *
     * A server never waits for a client: an event that does not fit into the client's events
     * queue (the client reads too slowly) is not delivered to it. @p handler is then called with
     * the number of events lost since the last time it was called, after the events that did
     * arrive before them. A client that mirrors the server's state asks for the state again.
     *
     * The number counts the events the client has a listener for; the lost events themselves
     * are not told apart. The handler runs where the listeners of events run (the client's loop,
     * or its reader thread). Events lost before the handler was set are reported to it too.
     * An empty function removes the handler.
     */
    void setDroppedEventsHandler(std::function<void(uint64_t dropped)> handler);
    /// Events that did not reach this client since it was created.
    uint64_t droppedEvents() const;

    /// What the client did since it was created, and what waits now.
    struct Stats final {
        /// Calls made and taken (sent, or kept in the client to be sent), and calls refused.
        uint64_t calls = 0;
        uint64_t callsRefused = 0;
        /// Results received (errors answered by a server included), and calls that ended with a timeout.
        uint64_t results = 0;
        uint64_t timeouts = 0;
        /// Calls that wait for their result now (those that wait in the client to be sent included).
        size_t waitingForResult = 0;
        /// Calls that wait in the client to be sent (see setCallBacklogLimit()).
        CallBacklog backlog;
        /// Events received, and events lost because the client did not read fast enough.
        uint64_t events = 0;
        uint64_t eventsDropped = 0;
        /// Servers of the service that run now.
        uint16_t liveServers = 0;
        /// Bytes of this client's calls that the servers have not read yet (the fullest of its call
        /// queues, one per server), and what one such queue holds.
        uint32_t callQueueBytesUsed = 0;
        uint32_t callQueueBytes = 0;
    };
    /// Everything in one call, for a metrics endpoint. May be called from any thread.
    Stats stats() const;

    template <typename... A>
    void INVOKE_SERVER_FN(uint16_t methodId, A &&...args)
    {
        callServer(CallStruct<std::decay_t<A>...>(methodId, std::forward<A>(args)...));
    }

    template <typename R, typename... A>
    R INVOKE_SERVER_FN_RETURN(uint16_t methodId, A &&...args)
    {
        return callServerWithReturn<R>(CallStruct<std::decay_t<A>...>(methodId, std::forward<A>(args)...));
    }

protected:
    template <typename... A>
    void callServer(CallStruct<A...> args, int timeout = 10000)
    {
        const uint64_t callId = ++m_callId;

        using ArgsTuple = decltype(args.args);
        constexpr size_t N = std::tuple_size_v<ArgsTuple>;

        // case 1: no args, no callback = empty call
        if constexpr (N == 0) {
            if (isRefused(pushCall(std::tuple<> {}, args.methodId, callId, false, false))) {
                reportNotSent(args.methodId, callId);
            }
        } else {
            using Last = std::tuple_element_t<N - 1, ArgsTuple>;
            constexpr bool has_cb = is_ipc_callback_v<Last>;

            // case 2: args, no callback
            if constexpr (!has_cb) {
                size_t args_sz = 0;
                if (!validateCall(args.args, args_sz)) {
                    std::cerr << tooBigMessage(args.methodId, callId, args_sz) << std::endl;
                    return;
                }
                if (isRefused(pushCall(args.args, args.methodId, callId, false, false))) {
                    reportNotSent(args.methodId, callId);
                }
            } else {
                using CallbackT = std::decay_t<std::tuple_element_t<N - 1, ArgsTuple>>;
                CallbackT cb = std::get<N - 1>(args.args);

                // case 3: no args, callback
                if constexpr (N == 1) {
                    const auto reserved = pushCb(args.methodId, callId, CallbackT(cb), timeout);
                    if (!reserved.has_value()) {
                        cb.fail(IPCError::TransportFailure, reportNotConnected(args.methodId, callId));
                        return;
                    }
                    const auto sent = pushCall(std::tuple<> {}, args.methodId, callId, true, reserved.value());
                    if (isRefused(sent) && cancelPending(callId)) {
                        cb.fail(IPCError::TransportFailure, reportRefused(sent, args.methodId, callId));
                    }
                } else {
                    // case 4: args, callback
                    auto argsWithoutCb = tuple_pop_back(args.args);

                    size_t args_sz = 0;
                    if (!validateCall(argsWithoutCb, args_sz)) {
                        const auto error = tooBigMessage(args.methodId, callId, args_sz);
                        std::cout << error << std::endl;
                        cb.fail(IPCError::InvalidPayload, error);
                        return;
                    }

                    const auto reserved = pushCb(args.methodId, callId, CallbackT(cb), timeout);
                    if (!reserved.has_value()) {
                        cb.fail(IPCError::TransportFailure, reportNotConnected(args.methodId, callId));
                        return;
                    }
                    const auto sent = pushCall(argsWithoutCb, args.methodId, callId, true, reserved.value());
                    if (isRefused(sent) && cancelPending(callId)) {
                        cb.fail(IPCError::TransportFailure, reportRefused(sent, args.methodId, callId));
                    }
                }
            }
        }
    }

    template <typename R, typename... A>
    R callServerWithReturn(CallStruct<A...> args)
    {
        struct Waiter final {
            std::promise<R> promise;
            /// Set once the promise has its value: the caller looks at it before it sleeps on the future.
            std::atomic<bool> ready = false;
        };
        auto waiter = std::make_shared<Waiter>();
        auto future = waiter->promise.get_future();

        auto resultCb = [waiter](uint16_t error_code, std::string error_msg, R result) {
            if (error_code != 0) {
                waiter->promise.set_exception(std::make_exception_ptr(std::runtime_error(std::move(error_msg))));
            } else {
                waiter->promise.set_value(std::move(result));
            }
            waiter->ready.store(true, std::memory_order_release);
        };

        using ReturnFn = ipc::IPCCallback<R>;
        auto fullArgs = std::tuple_cat(std::move(args.args), std::make_tuple(ReturnFn(std::move(resultCb))));
        callServer(CallStruct<A..., ReturnFn>(args.methodId, std::move(fullArgs)));
        awaitResult(waiter->ready);

        return future.get();
    }

    /**
     * @brief Add a listener for @p event_id.
     * @return Listener id for removeEventListener(), or nullopt if the client has no channel.
     */
    template <typename... Args>
    std::optional<uint64_t> subscribeToEventUpdates(uint16_t event_id, std::function<void(Args...)> onNotify)
    {
        if (!m_hasChannel) {
            return std::nullopt;
        }

        auto event_info = std::make_shared<EventInfo>();
        event_info->event_id = event_id;
        event_info->event_fn = [onNotify, event_id](const uint8_t *data, uint32_t size) {
            auto argsTuple = exportFunctionArgTypes(onNotify);
            deserializer::Reader reader(data, size);
            deserializer::readTuple(argsTuple, reader);
            if (!reader.finished()) {
                std::cerr << "[IClientIPC] event " << event_id << " is ignored: its " << size
                          << " bytes are not what the listener takes (the client and the server do not agree "
                             "about the event)"
                          << std::endl;
                return;
            }
            std::apply(onNotify, argsTuple);
        };

        std::unique_lock<std::mutex> lock(m_evListeners->mtx);
        const uint64_t listenerId = ++m_evListeners->lastId;
        event_info->listener_id = listenerId;
        m_evListeners->items.emplace_back(std::move(event_info));
        // Before this returns the servers know that the client wants the event.
        publishEventMask();

        return listenerId;
    }

    /// @brief Remove one listener; the client's other listeners stay.
    void removeEventListener(uint64_t listenerId);

private:
    /// A call that waits for its result.
    struct PendingCall final {
        uint16_t methodId = 0;
        int timeoutMs = 0;
        /// Counts from the moment the call was made, also while it waits in the client.
        std::chrono::steady_clock::time_point deadline;
        /// Handed to a server (and so one of the calls of this client that wait for a result).
        bool sent = false;
        /// The result arrived (it may still carry an error from the server).
        std::function<void(const uint8_t *, uint32_t)> onData;
        /// No result: the call timed out or the client disconnected.
        std::function<void(uint16_t, const std::string &)> onFail;
    };

    enum class SendResult : uint8_t
    {
        Sent,
        /// Kept in the client; it is sent when there is room.
        Queued,
        /// Refused: too many calls wait for their result and too many wait in the client.
        NoCallbackSpace,
        /// Refused: the server does not keep up and too many calls wait in the client, or no channel.
        QueueFull
    };
    static bool isRefused(SendResult result)
    {
        return result == SendResult::NoCallbackSpace || result == SendResult::QueueFull;
    }

    /// Serializes the call and hands it to a server, or keeps it until that is possible.
    /// @param reserved what pushCb() returned for this call.
    template <typename... T>
    SendResult pushCall(const std::tuple<T...> &call_args, uint16_t methodId, uint64_t callId, bool hasCallback,
                        bool reserved)
    {
        const size_t argsSz =
            std::apply([](const auto &...arg) { return (size_t(0) + ... + serializer::serializedSize(arg)); }, call_args);
        detail::Scratch serialized(IPCCallT<MAX_CALL_SZ>::RECORD_HEAD_SZ + argsSz);
        IPCCallT<MAX_CALL_SZ> callInfo {callId, methodId, m_clientId, m_generation, 0u};
        uint32_t sz = 0;
        if constexpr (sizeof...(T) == 0) {
            sz = callInfo.serialize(serialized.data());
        } else {
            sz = callInfo.serialize_with_args(serialized.data(), call_args);
        }
        return submitCall(serialized.data(), sz, callId, hasCallback, reserved);
    }

    /// @return false if the serialized arguments do not fit into one call; @p args_sz is their size.
    template <typename... A>
    bool validateCall(const std::tuple<A...> &call_args, size_t &args_sz)
    {
        args_sz = 0;
        fnPerTuple(
            [&](const auto &arg) -> int {
                args_sz += serializer::serializedSize(arg);
                return 1;
            },
            call_args);

        return args_sz <= IPCCallT<MAX_CALL_SZ>::MAX_ARGS_SZ;
    }

    /// Registers the callback of call @p callId.
    /// @return true if the call may be sent at once: it was counted as one that waits for a result;
    ///         nullopt if the client is not connected: nobody would take the result or end the
    ///         call when its time is up, so it is not registered.
    template <typename CallbackT>
    std::optional<bool> pushCb(uint16_t methodId, uint64_t callId, CallbackT &&cb, int timeout)
        requires is_ipc_callback_v<std::decay_t<CallbackT>>
    {
        using CallbackType = std::decay_t<CallbackT>;

        PendingCall call;
        call.methodId = methodId;
        call.timeoutMs = timeout;
        call.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
        // Neither function refers to the client: they may run on the loop after it is gone.
        call.onFail = [cb_ = cb](uint16_t error_code, const std::string &error_msg) { cb_.fail(error_code, error_msg); };
        call.onData = [cb_ = std::move(cb)](const uint8_t *data, uint32_t size) {
            uint16_t error_code = 0;
            std::string error_msg;
            typename CallbackType::ArgsTuple args;
            if (!CallbackType::deserialize(data, size, error_code, error_msg, args)) {
                cb_.fail(IPCError::InvalidPayload,
                         "The result could not be read: the client and the server do not agree about the method");
                return;
            }

            if (error_code != IPCError::None) {
                cb_.fail(error_code, error_msg);
                return;
            }

            std::apply([&](auto &&...args_) { cb_.success(args_...); }, args);
        };

        return addPending(callId, std::move(call));
    }

    /// Sends the call, or keeps it in the client if that is not possible now.
    SendResult submitCall(const uint8_t *call, uint32_t sz, uint64_t callId, bool hasCallback, bool reserved);
    SendResult routeCall(const uint8_t *call, uint32_t sz, uint64_t callId, bool hasCallback, bool reserved);
    /// Counts the call as one that waits for a result and writes it to a server's ring.
    /// @return false if there is no room for it now; true also if nobody waits for it any more.
    bool trySend(const uint8_t *call, uint32_t sz, uint64_t callId, bool hasCallback);
    /// Sends the calls kept in the client, oldest first, while there is room. Call with backlogMtx held.
    void flushBacklog();
    bool sendCall(const uint8_t *call, uint32_t sz);
    /// A call with a result was sent: the reader thread stays awake for it (see setResultSpin()).
    void expectResult();
    /// Looks at @p ready for as long as setResultSpin() says, so the caller need not be woken.
    void awaitResult(const std::atomic<bool> &ready) const;
    /// @return see pushCb().
    std::optional<bool> addPending(uint64_t callId, PendingCall &&call);
    /// Withdraws a callback registered by pushCb() whose call could not be sent.
    /// @return false if it is gone already (it was failed elsewhere).
    bool cancelPending(uint64_t callId);
    std::string reportRefused(SendResult result, uint16_t methodId, uint64_t callId) const;

    /// Each logs why a call was not made and returns the message.
    std::string reportNotSent(uint16_t methodId, uint64_t callId) const;
    std::string reportNoCallbackSpace(uint64_t callId) const;
    std::string reportNotConnected(uint16_t methodId, uint64_t callId) const;
    std::string tooBigMessage(uint16_t methodId, uint64_t callId, size_t argsSz) const;

    /// Tells the servers which events this client listens to. Call with m_evListeners->mtx held.
    void publishEventMask();

    bool claimChannel();
    bool attachServer(uint16_t slot);
    /// Looks which server slots are alive, attaches to new ones, updates the availability.
    void refreshServers();

    void readData();
    void takeResults(uint8_t *data, uint32_t sz);
    void takeEvents(const uint8_t *data, uint32_t sz);
    /// Counts @p lost events and passes what is not reported yet to the handler, if there is one.
    void reportDroppedEvents(uint64_t lost);
    /// Fails the calls whose time is up. @return how long the reader may sleep now.
    std::chrono::milliseconds failTimedOutCalls();
    /// Fails every call still waiting for its result (the client is disconnecting).
    void failPendingCalls();
    void run(std::function<void()> &&task);

    void readConnectionData();

private:
    std::shared_ptr<psi::thread::ILoop> m_loop;
    comm::SafeCaller m_guard;
    std::atomic<bool> m_isActive = false;
    std::atomic<bool> m_isTrackingConnection = false;
    /// The client's channel number (meaningless while m_hasChannel is false).
    uint16_t m_clientId = 0;
    /// Low bits of the channel's generation: tells this client's results from its predecessor's.
    uint16_t m_generation = 0;
    bool m_hasChannel = false;
    std::atomic<uint64_t> m_callId = 0;
    const std::string m_serviceName;

    static constexpr uint32_t MAX_CALL_SZ = IPCConfig::User_CallSpace::CALL_SZ;

    IsServerAvailableAttribute m_isServerAvailableAttribute;

    struct EventInfo final {
        using EventFn = std::function<void(const uint8_t *, uint32_t)>;
        uint64_t listener_id = 0;
        uint16_t event_id = 0;
        EventFn event_fn;
        /// @brief Cleared on removal: a delivery already queued for this listener is skipped.
        std::atomic<bool> active = true;
    };
    /**
     * @brief The client's event listeners, owned through a shared_ptr.
     *
     * A subscription (IEventClientIPC::Listener) keeps only a weak_ptr to it, the same way
     * comm::Event listeners keep a weak_ptr to their list: a subscription that outlives its
     * client finds it gone and touches nothing, instead of using the destroyed client.
     */
    struct EventListeners final {
        /// @brief Guards items and lastId.
        std::mutex mtx;
        /// @brief Shared with queued deliveries, so removing a listener never frees one in use.
        std::list<std::shared_ptr<EventInfo>> items;
        uint64_t lastId = 0;
        /// @brief Counts removals: the client's reader then publishes the smaller event mask.
        std::atomic<uint64_t> removals = 0;

        void remove(uint64_t listenerId)
        {
            std::lock_guard<std::mutex> lock(mtx);
            for (auto itr = items.begin(); itr != items.end(); ++itr) {
                if ((*itr)->listener_id == listenerId) {
                    (*itr)->active = false;
                    items.erase(itr);
                    ++removals;
                    return;
                }
            }
        }

        /// @brief Bit (event id % 64) for every listener. Call with mtx held.
        uint64_t mask() const
        {
            uint64_t result = 0;
            for (const auto &item : items) {
                result |= uint64_t(1) << (item->event_id % 64);
            }
            return result;
        }
    };
    std::shared_ptr<EventListeners> m_evListeners = std::make_shared<EventListeners>();

    /// Shared memory, leases, signals, threads and the calls in flight (ClientIPC.cpp).
    struct Transport;
    std::unique_ptr<Transport> m_transport;

    template <uint16_t EventId, typename... Args>
    friend class IEventClientIPC;

    friend struct EventInfo;
};

} // namespace psi::ipc::client
