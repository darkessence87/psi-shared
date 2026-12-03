#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>

namespace psi::ipc {

template <uint16_t MAX_QUEUE_SIZE = 1024u, uint16_t MAX_DATA_LENGTH = 512u>
class CallbackSpace final
{
    static constexpr uint16_t STATUS_SLOT_SIZE = 1u;
    static constexpr uint16_t SIZE_SLOT_SIZE = sizeof(uint16_t);
    static constexpr uint16_t CALLBACK_SIZE = STATUS_SLOT_SIZE + SIZE_SLOT_SIZE + MAX_DATA_LENGTH;
    using CallbackData = std::array<std::array<uint8_t, CALLBACK_SIZE>, MAX_QUEUE_SIZE>;

    static constexpr uint16_t STATUS_INDEX = 0;
    static constexpr uint16_t SIZE_INDEX = 1;
    static constexpr uint16_t DATA_INDEX = 1 + SIZE_SLOT_SIZE;

    enum class DataState : uint8_t
    {
        NoData = 0b00,
        Pending = 0b01,
        Ready = 0b11,
    };

public:
    static constexpr uint16_t QUEUE_SIZE = MAX_QUEUE_SIZE;
    static constexpr uint16_t DATA_SIZE = MAX_DATA_LENGTH;

    struct CallbackView {
        uint8_t *data;
        uint16_t sz;
    };

    void setAvailable(bool value)
    {
        m_isAvailable = value;
    }

    bool isAvailable() const
    {
        return m_isAvailable;
    }

    bool isCallbackAvailable(uint16_t cbIndex) const
    {
        if (cbIndex >= MAX_QUEUE_SIZE) {
            return false;
        }

        return m_cbData[cbIndex][STATUS_INDEX] == uint8_t(DataState::Ready);
    }

    /**
     * @brief Reserve a free slot for the result of call @p callId of client @p clientId.
     *
     * The slot remembers its call: updateCallback() accepts only that call's result. Without it a
     * late result of a timed-out call landed in the slot already reused by the next call.
     */
    std::optional<uint16_t> pushCallback(uint16_t clientId, uint64_t callId) noexcept
    {
        for (uint16_t i = 0; i < MAX_QUEUE_SIZE; ++i) {
            if (m_cbData[i][STATUS_INDEX] == uint8_t(DataState::NoData)) {
                m_cbData[i][STATUS_INDEX] = uint8_t(DataState::Pending);
                m_owners[i] = SlotOwner {callId, clientId};
                return i;
            }
        }

        return std::nullopt;
    }

    /**
     * @brief Store the result of call @p callId of client @p clientId.
     * @return false if the slot does not wait for exactly this call (e.g. the call timed out and
     *         the slot was freed or reused) or the data does not fit; nothing is written then.
     */
    bool updateCallback(uint16_t cbIndex, uint16_t clientId, uint64_t callId, const uint8_t *data, const uint16_t sz) noexcept
    {
        if (cbIndex >= MAX_QUEUE_SIZE || sz > MAX_DATA_LENGTH) {
            return false;
        }

        auto &cb = m_cbData[cbIndex];
        if (cb[STATUS_INDEX] != uint8_t(DataState::Pending)) {
            return false;
        }

        const auto &owner = m_owners[cbIndex];
        if (owner.callId != callId || owner.clientId != clientId) {
            return false;
        }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
        std::memcpy(cb.data() + SIZE_INDEX, &sz, sizeof(sz));
        std::memcpy(cb.data() + DATA_INDEX, data, sz);
#pragma clang diagnostic pop

        cb[STATUS_INDEX] = uint8_t(DataState::Ready);
        return true;
    }

    std::optional<CallbackView> popCallback(uint16_t cbIndex) noexcept
    {
        if (cbIndex >= MAX_QUEUE_SIZE) {
            return std::nullopt;
        }

        auto &cb = m_cbData[cbIndex];

        if (cb[STATUS_INDEX] != uint8_t(DataState::Ready)) {
            return std::nullopt;
        }

        cb[STATUS_INDEX] = uint8_t(DataState::NoData);
        m_owners[cbIndex] = SlotOwner {};
        uint16_t cb_data_size;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
        std::memcpy(&cb_data_size, cb.data() + SIZE_INDEX, SIZE_SLOT_SIZE);

        return CallbackView {cb.data() + DATA_INDEX, cb_data_size};
#pragma clang diagnostic pop
    }

    void clearCallback(uint16_t cbIndex) noexcept
    {
        if (cbIndex >= MAX_QUEUE_SIZE) {
            return;
        }

        m_cbData[cbIndex].fill(0);
        m_owners[cbIndex] = SlotOwner {};
    }

private:
    struct SlotOwner {
        uint64_t callId = 0;
        uint16_t clientId = 0;
    };

    CallbackData m_cbData {};
    std::array<SlotOwner, MAX_QUEUE_SIZE> m_owners {};
    volatile bool m_isAvailable = false;
};

using CallbackSpace_Default = CallbackSpace<>;
using CallbackSpace_Q_1024_D_1024 = CallbackSpace<1024, 1024>;
using CallbackSpace_Q_1024_D_2048 = CallbackSpace<1024, 2048>;
using CallbackSpace_Q_2048_D_512 = CallbackSpace<2048, 512>;
using CallbackSpace_Q_2048_D_1024 = CallbackSpace<2048, 1024>;
using CallbackSpace_Q_2048_D_2048 = CallbackSpace<2048, 2048>;

} // namespace psi::ipc
