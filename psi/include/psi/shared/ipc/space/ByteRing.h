#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace psi::ipc {

/// Atomic access to a plain field that lives in shared memory (the field's type stays trivially
/// copyable, which a shared memory object has to be).
template <typename T>
inline std::atomic_ref<T> sharedAtomic(T &value) noexcept
{
    return std::atomic_ref<T>(value);
}

/**
 * @brief Byte queue in shared memory for one writer and one reader, without locks.
 *
 * The writer appends whole records and only then publishes the new end, so the reader never
 * sees a part of a record, and a writer that dies in the middle of one leaves nothing behind.
 * The reader takes everything published so far in one go. Neither side ever waits for the
 * other: there is no lock a dead process could keep.
 *
 * A zero-filled object is a valid empty ring, so new shared memory needs no initialization.
 * "One writer" and "one reader" mean one at a time: several threads of the writing process
 * take turns under a lock of their own.
 */
template <uint32_t CAPACITY>
class ByteRing final
{
    static_assert(CAPACITY >= 64 && (CAPACITY & (CAPACITY - 1)) == 0, "Capacity must be a power of two");
    static constexpr uint64_t MASK = CAPACITY - 1;

public:
    static constexpr uint32_t SIZE = CAPACITY;

    /**
     * @brief Writer: append one record made of two parts (the second may be empty).
     * @return false if the record does not fit now; nothing is written then.
     */
    bool write(const uint8_t *head, uint32_t headSz, const uint8_t *body = nullptr, uint32_t bodySz = 0) noexcept
    {
        const uint64_t total = static_cast<uint64_t>(headSz) + bodySz;
        if (total == 0 || total > CAPACITY) {
            return false;
        }

        const uint64_t tail = sharedAtomic(m_tail).load(std::memory_order_relaxed);
        const uint64_t used = tail - sharedAtomic(m_head).load(std::memory_order_acquire);
        if (used > CAPACITY || total > CAPACITY - used) {
            return false;
        }

        copyIn(tail, head, headSz);
        copyIn(tail + headSz, body, bodySz);
        // Sequentially consistent: the writer then looks at the reader's "sleeping" flag, and the
        // reader sets that flag before it looks at the ring once more. One of them sees the other.
        sharedAtomic(m_tail).store(tail + total);
        return true;
    }

    /**
     * @brief Reader: copy out everything published so far and free it for the writer.
     * @param out receives up to SIZE bytes: whole records, in the order they were written.
     * @return number of bytes copied (0 if the ring is empty).
     */
    uint32_t readAll(uint8_t *out) noexcept
    {
        const uint64_t head = sharedAtomic(m_head).load(std::memory_order_relaxed);
        const uint64_t tail = sharedAtomic(m_tail).load();
        const uint64_t available = tail - head;
        if (available == 0) {
            return 0;
        }
        if (available > CAPACITY) {
            // Not a state this code produces (damaged memory): drop it instead of reading garbage.
            sharedAtomic(m_head).store(tail, std::memory_order_release);
            return 0;
        }

        const auto sz = static_cast<uint32_t>(available);
        const auto from = static_cast<uint32_t>(head & MASK);
        const uint32_t first = sz < CAPACITY - from ? sz : CAPACITY - from;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
        std::memcpy(out, m_data.data() + from, first);
        if (sz > first) {
            std::memcpy(out + first, m_data.data(), sz - first);
        }
#pragma clang diagnostic pop

        // Sequentially consistent: the reader then looks at the writer's "waiting for room" flag, and
        // the writer sets that flag before it tries to write once more. One of them sees the other.
        sharedAtomic(m_head).store(tail);
        return sz;
    }

    /// @brief Reader: drop everything published so far.
    void discard() noexcept
    {
        sharedAtomic(m_head).store(sharedAtomic(m_tail).load(), std::memory_order_release);
    }

    bool empty() noexcept
    {
        return sharedAtomic(m_tail).load() == sharedAtomic(m_head).load();
    }

    /// @return bytes written and not read yet (a moment's value: both sides keep working).
    uint32_t used() noexcept
    {
        const uint64_t used = sharedAtomic(m_tail).load() - sharedAtomic(m_head).load();
        return used > CAPACITY ? CAPACITY : static_cast<uint32_t>(used);
    }

private:
    void copyIn(uint64_t position, const uint8_t *data, uint32_t sz) noexcept
    {
        if (sz == 0) {
            return;
        }
        const auto to = static_cast<uint32_t>(position & MASK);
        const uint32_t first = sz < CAPACITY - to ? sz : CAPACITY - to;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
        std::memcpy(m_data.data() + to, data, first);
        if (sz > first) {
            std::memcpy(m_data.data(), data + first, sz - first);
        }
#pragma clang diagnostic pop
    }

private:
    /// Position of the reader; only the reader changes it. Positions only grow (no wrap-around).
    alignas(64) uint64_t m_head = 0;
    /// Position of the writer; only the writer changes it.
    alignas(64) uint64_t m_tail = 0;
    alignas(64) std::array<uint8_t, CAPACITY> m_data;
};

} // namespace psi::ipc
