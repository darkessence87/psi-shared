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

    /// @return false if the service has no free channel (all are used by live clients).
    bool connect();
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
            if (!pushCall(std::tuple<> {}, args.methodId, callId)) {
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
                if (!pushCall(args.args, args.methodId, callId)) {
                    reportNotSent(args.methodId, callId);
                }
            } else {
                using CallbackT = std::decay_t<std::tuple_element_t<N - 1, ArgsTuple>>;
                CallbackT cb = std::get<N - 1>(args.args);

                // case 3: no args, callback
                if constexpr (N == 1) {
                    if (!pushCb(args.methodId, callId, CallbackT(cb), timeout)) {
                        cb.fail(IPCError::TransportFailure, reportNoCallbackSpace(callId));
                        return;
                    }
                    if (!pushCall(std::tuple<> {}, args.methodId, callId)) {
                        cancelPending(callId);
                        cb.fail(IPCError::TransportFailure, reportNotSent(args.methodId, callId));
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

                    if (!pushCb(args.methodId, callId, CallbackT(cb), timeout)) {
                        cb.fail(IPCError::TransportFailure, reportNoCallbackSpace(callId));
                        return;
                    }
                    if (!pushCall(argsWithoutCb, args.methodId, callId)) {
                        cancelPending(callId);
                        cb.fail(IPCError::TransportFailure, reportNotSent(args.methodId, callId));
                    }
                }
            }
        }
    }

    template <typename R, typename... A>
    R callServerWithReturn(CallStruct<A...> args)
    {
        auto promise = std::make_shared<std::promise<R>>();
        auto future = promise->get_future();

        auto resultCb = [promise](uint16_t error_code, std::string error_msg, R result) {
            if (error_code != 0) {
                promise->set_exception(std::make_exception_ptr(std::runtime_error(std::move(error_msg))));
                return;
            }
            promise->set_value(std::move(result));
        };

        using ReturnFn = ipc::IPCCallback<R>;
        auto fullArgs = std::tuple_cat(std::move(args.args), std::make_tuple(ReturnFn(std::move(resultCb))));
        callServer(CallStruct<A..., ReturnFn>(args.methodId, std::move(fullArgs)));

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
        event_info->event_fn = [onNotify](const uint8_t *data, uint16_t) {
            if constexpr (sizeof...(Args) == 0) {
                onNotify();
                return;
            } else {
                auto argsTuple = exportFunctionArgTypes(onNotify);

                uint16_t offset = 0;
                fnPerTuple(
                    [&](auto &arg) -> int {
                        deserializer::deserializeTuple(arg, data, offset);
                        return 1;
                    },
                    argsTuple);

                std::apply(onNotify, argsTuple);
            }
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
        std::chrono::steady_clock::time_point deadline;
        /// The result arrived (it may still carry an error from the server).
        std::function<void(uint8_t *)> onData;
        /// No result: the call timed out or the client disconnected.
        std::function<void(uint16_t, const std::string &)> onFail;
    };

    /// Serializes the call and hands it to a server.
    /// @return false if it could not be queued (the server does not keep up, or no channel).
    template <typename... T>
    bool pushCall(const std::tuple<T...> &call_args, uint16_t methodId, uint64_t callId)
    {
        uint8_t serialized[MAX_CALL_SZ]; // only the bytes written below are sent
        IPCCallT<MAX_CALL_SZ> callInfo {callId, methodId, m_clientId, m_generation, 0u};
        uint32_t sz = 0;
        if constexpr (sizeof...(T) == 0) {
            sz = callInfo.serialize(serialized);
        } else {
            sz = callInfo.serialize_with_args(serialized, call_args);
        }
        return sendCall(serialized, sz);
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
    /// @return false if too many calls of this client already wait for their result.
    template <typename CallbackT>
    bool pushCb(uint16_t methodId, uint64_t callId, CallbackT &&cb, int timeout)
        requires is_ipc_callback_v<std::decay_t<CallbackT>>
    {
        using CallbackType = std::decay_t<CallbackT>;

        PendingCall call;
        call.methodId = methodId;
        call.timeoutMs = timeout;
        call.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
        // Neither function refers to the client: they may run on the loop after it is gone.
        call.onFail = [cb_ = cb](uint16_t error_code, const std::string &error_msg) { cb_.fail(error_code, error_msg); };
        call.onData = [cb_ = std::move(cb)](uint8_t *data) {
            uint16_t error_code = 0;
            std::string error_msg;
            typename CallbackType::ArgsTuple args;
            CallbackType::deserialize(data, error_code, error_msg, args);

            if (error_code != IPCError::None) {
                cb_.fail(error_code, error_msg);
                return;
            }

            std::apply([&](auto &&...args_) { cb_.success(args_...); }, args);
        };

        return addPending(callId, std::move(call));
    }

    bool sendCall(const uint8_t *call, uint32_t sz);
    bool addPending(uint64_t callId, PendingCall &&call);
    /// Withdraws a callback registered by pushCb() whose call could not be sent.
    void cancelPending(uint64_t callId);

    /// Each logs why a call was not made and returns the message.
    std::string reportNotSent(uint16_t methodId, uint64_t callId) const;
    std::string reportNoCallbackSpace(uint64_t callId) const;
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

    static constexpr uint16_t MAX_CALL_SZ = IPCConfig::User_CallSpace::CALL_SZ;

    IsServerAvailableAttribute m_isServerAvailableAttribute;

    struct EventInfo final {
        using EventFn = std::function<void(const uint8_t *, uint16_t)>;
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
