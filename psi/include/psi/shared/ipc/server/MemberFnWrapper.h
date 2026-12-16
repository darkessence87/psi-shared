#pragma once

#include <algorithm>
#include <functional>
#include <iostream>
#include <string>
#include <type_traits>

#include "psi/shared/ipc/IPCCallback.h"
#include "psi/shared/ipc/TemplateHelpers.h"
#include "psi/shared/ipc/protocol/Deserializer.h"
#include "psi/shared/ipc/protocol/Serializer.h"
#include "psi/shared/ipc_config.h"

namespace psi::ipc {

namespace detail {
/// Takes a serialized result (see IPCCallback::serialize) to the client that made the call.
using OnCallbackResult = std::function<void(const uint8_t *, uint32_t)>;

/// Answers a call with an error instead of a result. The message is cut to what always fits.
inline void sendError(const OnCallbackResult &onResult, uint16_t error_code, std::string error_msg)
{
    constexpr size_t HEAD = sizeof(uint16_t) + STRING_HEADER_SIZE;
    constexpr size_t MAX_MSG = std::min<size_t>(IPCConfig::User_CallbackSpace::DATA_SIZE - HEAD, 400);
    if (error_msg.size() > MAX_MSG) {
        error_msg.resize(MAX_MSG);
    }
    uint8_t data[HEAD + MAX_MSG];
    const auto n = IPCCallback<>::serialize(data, error_code, error_msg);
    onResult(data, n);
}
} // namespace detail

/**
 * @brief Type-erased call of a server member function from serialized IPC arguments.
 *
 * Built once per method (see FnServiceMap) and called for every incoming call, possibly from
 * several loop threads at once: the stored function keeps no per-call state, everything a call
 * needs (deserialized arguments, its result callback) lives on that call's stack.
 */
template <typename T>
struct MemberFnWrapper {
    using OnCallbackResult = detail::OnCallbackResult;
    /// @return false if the bytes are not the arguments of the method; it was not called then.
    using Func = std::function<bool(T &, const uint8_t *, uint32_t, const OnCallbackResult &)>;

    template <typename... A>
    MemberFnWrapper(void (T::*memberFn)(A...))
    {
        using ArgsTuple = std::tuple<std::decay_t<A>...>;
        constexpr size_t N = sizeof...(A);

        // case 1: no args, no callback = empty call
        if constexpr (N == 0) {
            m_fn = [memberFn](T &caller, const uint8_t *, uint32_t argsSz, const OnCallbackResult &) {
                if (argsSz != 0) {
                    return false;
                }
                (caller.*memberFn)();
                return true;
            };
        } else {
            using Last = std::tuple_element_t<N - 1, ArgsTuple>;
            constexpr bool has_cb = is_ipc_callback_v<Last>;

            if constexpr (!has_cb) {
                // case 2: args, no callback
                m_fn = [memberFn](T &caller, const uint8_t *args, uint32_t argsSz, const OnCallbackResult &) {
                    ArgsTuple params;
                    if (!readArgs(params, args, argsSz)) {
                        return false;
                    }
                    std::apply([&](auto &...unpacked) { (caller.*memberFn)(std::move(unpacked)...); }, params);
                    return true;
                };
            } else if constexpr (N == 1) {
                // case 3: no args, callback
                m_fn = [memberFn](T &caller, const uint8_t *, uint32_t argsSz, const OnCallbackResult &cb) {
                    if (argsSz != 0) {
                        return false;
                    }
                    (caller.*memberFn)(makeCallback<Last>(cb));
                    return true;
                };
            } else {
                // case 4: args, callback
                m_fn = [memberFn](T &caller, const uint8_t *args, uint32_t argsSz, const OnCallbackResult &cb) {
                    using ArgTupleNoCb = decltype(tuple_pop_back(std::declval<ArgsTuple>()));
                    ArgTupleNoCb params;
                    if (!readArgs(params, args, argsSz)) {
                        return false;
                    }
                    std::apply(
                        [&](auto &...unpacked) { (caller.*memberFn)(std::move(unpacked)..., makeCallback<Last>(cb)); },
                        params);
                    return true;
                };
            }
        }
    }

    /// A method that returns its result: every parameter is an argument of the call.
    template <typename R, typename... A>
    MemberFnWrapper(R (T::*memberFn)(A...))
    {
        using ArgsTuple = std::tuple<std::decay_t<A>...>;
        using CallbackT = IPCCallback<R>;

        m_fn = [memberFn](T &caller, const uint8_t *args, uint32_t argsSz, const OnCallbackResult &cb) {
            ArgsTuple params;
            if (!readArgs(params, args, argsSz)) {
                return false;
            }
            R r = std::apply([&](auto &...unpacked) { return (caller.*memberFn)(std::move(unpacked)...); }, params);
            makeCallback<CallbackT>(cb).success(std::move(r));
            return true;
        };
    }

    bool operator()(T &caller, const uint8_t *args, uint32_t argsSz, const OnCallbackResult &cb) const
    {
        return m_fn(caller, args, argsSz, cb);
    }

    Func m_fn;

private:
    /// @return false unless the @p argsSz bytes are exactly the values of @p params.
    template <typename Tuple>
    static bool readArgs(Tuple &params, const uint8_t *args, uint32_t argsSz)
    {
        deserializer::Reader reader(args, argsSz);
        deserializer::readTuple(params, reader);
        return reader.finished();
    }

    /// @brief The IPCCallback handed to the member function: serializes its result and passes it on.
    template <typename CallbackT>
    static CallbackT makeCallback(OnCallbackResult cb)
    {
        return CallbackT {[onResult = std::move(cb)](uint16_t error_code, const std::string &error_msg, auto... args_) {
            constexpr size_t DATA_SIZE = psi::ipc::IPCConfig::User_CallbackSpace::DATA_SIZE;

            // A result that does not fit fails the call instead of overflowing the buffer.
            const size_t needed = CallbackT::serializedSize(error_code, error_msg, args_...);
            if (needed > DATA_SIZE) {
                const std::string tooBig = "Result is too big: " + std::to_string(needed) + " bytes, the limit is "
                                           + std::to_string(DATA_SIZE) + " bytes";
                std::cerr << "[IServerIPC] " << tooBig << "; the call is failed" << std::endl;
                detail::sendError(onResult, IPCError::InvalidPayload, tooBig);
                return;
            }

            detail::Scratch data(needed);
            const auto n = CallbackT::serialize(data.data(), error_code, error_msg, args_...);
            onResult(data.data(), n);
        }};
    }
};

} // namespace psi::ipc
