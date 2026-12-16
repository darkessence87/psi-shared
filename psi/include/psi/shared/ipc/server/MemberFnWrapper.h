#pragma once

#include <functional>
#include <iostream>
#include <string>
#include <type_traits>

#include "psi/shared/ipc/TemplateHelpers.h"
#include "psi/shared/ipc/protocol/Deserializer.h"
#include "psi/shared/ipc/protocol/Serializer.h"

namespace psi::ipc {

/**
 * @brief Type-erased call of a server member function from serialized IPC arguments.
 *
 * Built once per method (see FnServiceMap) and called for every incoming call, possibly from
 * several loop threads at once: the stored function keeps no per-call state, everything a call
 * needs (deserialized arguments, its result callback) lives on that call's stack.
 */
template <typename T>
struct MemberFnWrapper {
    using OnCallbackResult = std::function<void(const uint8_t *, uint16_t)>;
    using Func = std::function<void(T &, const uint8_t *, OnCallbackResult)>;

    template <typename... A>
    MemberFnWrapper(void (T::*memberFn)(A...))
    {
        using ArgsTuple = std::tuple<A...>;
        constexpr size_t N = sizeof...(A);

        // case 1: no args, no callback = empty call
        if constexpr (N == 0) {
            m_fn = [memberFn](T &caller, const uint8_t *, OnCallbackResult) { (caller.*memberFn)(); };
        } else {
            using Last = std::tuple_element_t<N - 1, ArgsTuple>;
            constexpr bool has_cb = is_ipc_callback_v<Last>;

            if constexpr (!has_cb) {
                // case 2: args, no callback
                m_fn = [memberFn](T &caller, const uint8_t *args, OnCallbackResult) {
                    ArgsTuple params;
                    deserializeArgs(params, args);
                    std::apply([&](auto &...unpacked) { (caller.*memberFn)(std::move(unpacked)...); }, params);
                };
            } else if constexpr (N == 1) {
                // case 3: no args, callback
                m_fn = [memberFn](T &caller, const uint8_t *, OnCallbackResult cb) {
                    (caller.*memberFn)(makeCallback<std::decay_t<Last>>(std::move(cb)));
                };
            } else {
                // case 4: args, callback
                m_fn = [memberFn](T &caller, const uint8_t *args, OnCallbackResult cb) {
                    using ArgTupleNoCb = decltype(tuple_pop_back(std::declval<ArgsTuple>()));
                    ArgTupleNoCb params;
                    deserializeArgs(params, args);
                    std::apply(
                        [&](auto &...unpacked) {
                            (caller.*memberFn)(std::move(unpacked)..., makeCallback<std::decay_t<Last>>(std::move(cb)));
                        },
                        params);
                };
            }
        }
    }

    template <typename R, typename... A>
    MemberFnWrapper(R (T::*memberFn)(A...))
    {
        auto callArgs = std::apply(
            [](auto... ts) {
                return std::tuple_cat(std::conditional_t<(std::is_trivially_copyable<decltype(ts)>::value
                                                          || std::is_same<std::string, decltype(ts)>::value),
                                                         std::tuple<decltype(ts)>,
                                                         std::tuple<>> {}...);
            },
            std::tuple<A...>());
        auto cbType = std::apply(
            [](auto... ts) {
                return std::tuple_cat(std::conditional_t<(!std::is_trivially_copyable<decltype(ts)>::value
                                                          && !std::is_same<std::string, decltype(ts)>::value),
                                                         std::tuple<decltype(ts)>,
                                                         std::tuple<>> {}...);
            },
            std::tuple<A...>());
        using CallArgs = decltype(callArgs);
        using CallbackT = IPCCallback<R>;

        // case 1: no args = empty call
        if constexpr (std::tuple_size_v<CallArgs> == 0 && std::tuple_size_v<decltype(cbType)> == 0) {
            m_fn = [memberFn](T &caller, const uint8_t *, OnCallbackResult cb) {
                R r = (caller.*memberFn)();
                makeCallback<CallbackT>(std::move(cb)).success(std::move(r));
            };
        }
        // case 2: args
        else if constexpr (std::tuple_size_v<decltype(cbType)> == 0) {
            m_fn = [memberFn](T &caller, const uint8_t *args, OnCallbackResult cb) {
                // Per call: this used to be a capture of the stored lambda, shared by every call.
                CallArgs params;
                deserializeArgs(params, args);
                R r = std::apply([&](auto &...unpacked) { return (caller.*memberFn)(std::move(unpacked)...); },
                                 params);
                makeCallback<CallbackT>(std::move(cb)).success(std::move(r));
            };
        }
    }

    void operator()(T &caller, const uint8_t *args, OnCallbackResult cb) const
    {
        m_fn(caller, args, std::move(cb));
    }

    Func m_fn;

private:
    template <typename Tuple>
    static void deserializeArgs(Tuple &params, const uint8_t *args)
    {
        uint16_t offset = 0;
        fnPerTuple(
            [&](auto &arg) -> int {
                deserializer::deserializeTuple(arg, args, offset);
                return 1;
            },
            params);
    }

    /// @brief The IPCCallback handed to the member function: serializes its result and passes it on.
    template <typename CallbackT>
    static CallbackT makeCallback(OnCallbackResult cb)
    {
        return CallbackT {[onResult = std::move(cb)](uint16_t error_code, const std::string &error_msg, auto... args_) {
            constexpr size_t DATA_SIZE = psi::ipc::IPCConfig::User_CallbackSpace::DATA_SIZE;
            uint8_t data[DATA_SIZE]; // only the first n bytes are written and sent

            // A result that does not fit fails the call instead of overflowing the buffer.
            const size_t needed = CallbackT::serializedSize(error_code, error_msg, args_...);
            if (needed > DATA_SIZE) {
                const std::string tooBig = "Result is too big: " + std::to_string(needed) + " bytes, the limit is "
                                           + std::to_string(DATA_SIZE) + " bytes";
                std::cerr << "[IServerIPC] " << tooBig << "; the call is failed" << std::endl;
                const auto n = CallbackT::serialize(data, IPCError::InvalidPayload, tooBig, args_...);
                onResult(data, n);
                return;
            }

            const auto n = CallbackT::serialize(data, error_code, error_msg, args_...);
            onResult(data, n);
        }};
    }
};

} // namespace psi::ipc
