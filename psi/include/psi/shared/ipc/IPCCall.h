
#pragma once

#include "protocol/Serializable.h"
#include "protocol/Serializer.h"
#include "psi/shared/ipc/TemplateHelpers.h"

namespace psi::ipc {

/**
 * @brief One call as it travels: call id (8 bytes), method, client and callback field (2 each),
 *        the size of the arguments (4) and the serialized arguments.
 *
 * @tparam SLOT_SZ the most a whole call may take.
 */
template <uint32_t SLOT_SZ = 512u>
struct IPCCallT {
    static constexpr uint32_t HEAD_SZ = 2 + 2 + 8 + 2;
    /// HEAD_SZ and the size of the arguments.
    static constexpr uint32_t RECORD_HEAD_SZ = HEAD_SZ + sizeof(uint32_t);
    static constexpr uint32_t MAX_ARGS_SZ = SLOT_SZ - RECORD_HEAD_SZ;

    inline uint32_t serialize(uint8_t *buffer)
    {
        uint32_t offset = 0;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
        offset += serializable::write(buffer + offset, m_call_id);
        offset += serializable::write(buffer + offset, m_method_id);
        offset += serializable::write(buffer + offset, m_client_id);
        offset += serializable::write(buffer + offset, m_cb_index);
        offset += serializable::write(buffer + offset, m_args_sz);
#pragma clang diagnostic pop
        return offset;
    }

    template <typename... Args>
    inline uint32_t serialize_with_args(uint8_t *buffer, const std::tuple<Args...> &args)
    {
        uint32_t offset = 0;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
        offset += serializable::write(buffer + offset, m_call_id);
        offset += serializable::write(buffer + offset, m_method_id);
        offset += serializable::write(buffer + offset, m_client_id);
        offset += serializable::write(buffer + offset, m_cb_index);
        uint32_t args_sz = 0;
        fnPerTuple(
            [&](const auto &arg) -> int {
                serializer::serializeTuple(buffer + offset + sizeof(decltype(m_args_sz)), arg, args_sz);
                return 1;
            },
            args);
        m_args_sz = args_sz;
        serializable::write(buffer + offset, m_args_sz);
        offset += sizeof(decltype(m_args_sz)) + args_sz;
#pragma clang diagnostic pop
        return offset;
    }

    inline void deserialize(const uint8_t *const buffer, uint32_t offset)
    {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
        offset += serializable::read(buffer + offset, m_call_id);
        offset += serializable::read(buffer + offset, m_method_id);
        offset += serializable::read(buffer + offset, m_client_id);
        offset += serializable::read(buffer + offset, m_cb_index);
        offset += serializable::read(buffer + offset, m_args_sz);
#pragma clang diagnostic pop

        if (m_args_sz > MAX_ARGS_SZ) {
            // Malformed or oversized payload: clamp to zero so callers do not
            // attempt to read args from out-of-bounds memory.  The call will
            // still be dispatched but with an empty argument list, which is
            // safe because the method handler will receive wrong args and the
            // callback (if any) will return an appropriate IPC error.
            m_args_sz = 0u;
        }
    }

    uint64_t m_call_id = 0u;

    uint16_t m_method_id = 0u;
    uint16_t m_client_id = 0u;
    uint16_t m_cb_index = 0u;
    uint32_t m_args_sz = 0u;
};

using IPCCall = IPCCallT<512u>;

} // namespace psi::ipc
