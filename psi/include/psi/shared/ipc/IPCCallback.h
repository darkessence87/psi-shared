
#pragma once

#include <cstring>
#include <functional>

#include "IPCError.h"

#include "psi/shared/ipc/TemplateHelpers.h"
#include "psi/shared/ipc/protocol/Deserializer.h"
#include "psi/shared/ipc/protocol/Serializer.h"

namespace psi::ipc {

template <typename... Args>
class IPCCallback final
{
public:
    using ArgsTuple = std::tuple<Args...>;
    using OnCallbackFn = std::function<void(uint16_t /*error_code*/, std::string /*error_msg*/, Args...)>;

    template <typename F>
        requires(!std::is_same_v<std::decay_t<F>, IPCCallback>)
    IPCCallback(F &&fn)
        : m_cb(std::forward<F>(fn))
    {
    }

    void success(Args... args) const
    {
        if (m_cb) {
            m_cb(IPCError::None, std::string {}, args...);
        }
    }

    void fail(uint16_t error_code, const std::string &error_msg = std::string {}) const
    {
        if (m_cb) {
            m_cb(error_code, error_msg, Args {}...);
        }
    }

    /// What a result takes besides its values: the error code (2 bytes) and the size of the values (4).
    static constexpr size_t RESULT_HEAD = sizeof(uint16_t) + sizeof(uint32_t);

    /// @return bytes that serialize() writes for this result (it does not check the size itself).
    static inline size_t serializedSize(uint16_t error_code, const std::string &error_msg, const Args &...args)
    {
        if (error_code != IPCError::None) {
            return sizeof(uint16_t) + serializer::serializedSize(error_msg);
        }
        return RESULT_HEAD + (size_t(0) + ... + serializer::serializedSize(args));
    }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    static inline uint32_t serialize(uint8_t *buffer, uint16_t error_code, const std::string &error_msg, const Args &...args)
    {
        uint32_t offset = 0;

        std::memcpy(buffer + offset, &error_code, sizeof(uint16_t));
        offset += sizeof(uint16_t);

        if (error_code != IPCError::None) {
            offset += serializer::serializeType(buffer + offset, error_msg);
            return offset;
        }

        uint32_t payload_sz = 0;
        const uint32_t payload_offset = offset + sizeof(uint32_t);
        if constexpr (sizeof...(Args) > 0) {
            uint32_t inner_sz = 0;
            fnPerTuple(
                [&](const auto &arg) -> int {
                    serializer::serializeTuple(buffer + payload_offset, arg, inner_sz);
                    return 1;
                },
                std::tuple<Args...>(args...));
            payload_sz = inner_sz;
        }
        std::memcpy(buffer + offset, &payload_sz, sizeof(uint32_t));
        offset += sizeof(uint32_t) + payload_sz;

        return offset;
    }

    /**
     * @brief Read a result of @p size bytes written by serialize().
     * @return false if the bytes are not such a result (they end too early, a length inside
     *         them points beyond their end, or something is left over); nothing can be trusted then.
     */
    static inline bool deserialize(const uint8_t *data,
                                   size_t size,
                                   uint16_t &error_code,
                                   std::string &error_msg,
                                   ArgsTuple &args)
    {
        deserializer::Reader reader(data, size);

        error_code = deserializer::read<uint16_t>(reader);
        if (!reader.ok) {
            return false;
        }
        if (error_code != IPCError::None) {
            error_msg = deserializer::read<std::string>(reader);
            return reader.finished();
        }

        const uint32_t payload_sz = deserializer::read<uint32_t>(reader);
        if (!reader.ok || payload_sz != reader.left()) {
            return false;
        }
        deserializer::readTuple(args, reader);
        return reader.finished();
    }
#pragma clang diagnostic pop

private:
    OnCallbackFn m_cb = nullptr;
};

template <typename T>
struct is_ipc_callback : std::false_type {
};

template <typename... Args>
struct is_ipc_callback<IPCCallback<Args...>> : std::true_type {
};

template <typename T>
inline constexpr bool is_ipc_callback_v = is_ipc_callback<std::decay_t<T>>::value;

} // namespace psi::ipc
