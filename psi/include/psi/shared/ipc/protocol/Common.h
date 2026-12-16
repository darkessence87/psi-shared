#pragma once

#include <cstddef>
#include <memory>
#include <stdint.h>
#include <vector>

namespace psi::ipc {

using STRING_HEADER_TYPE = uint64_t;
static constexpr uint16_t STRING_HEADER_SIZE = sizeof(STRING_HEADER_TYPE);

using VECTOR_HEADER_TYPE = uint64_t;
static constexpr uint16_t VECTOR_HEADER_SIZE = sizeof(VECTOR_HEADER_TYPE);

/// Sizes and offsets inside one message (a message may be bigger than 64 KB).
using SIZE_TYPE = uint32_t;

namespace detail {
/// Room to serialize one message of a known size: on the stack when it is small, allocated otherwise.
class Scratch final
{
public:
    explicit Scratch(size_t size)
    {
        if (size > sizeof(m_small)) {
            m_big = std::make_unique_for_overwrite<uint8_t[]>(size);
        }
    }

    uint8_t *data()
    {
        return m_big ? m_big.get() : m_small;
    }

private:
    uint8_t m_small[1024];
    std::unique_ptr<uint8_t[]> m_big;
};
} // namespace detail

template <typename T>
struct is_vector : std::false_type {
};

template <typename T, typename A>
struct is_vector<std::vector<T, A>> : std::true_type {
};

template <typename T>
concept VectorConcept = is_vector<T>::value;

template <typename T>
concept TrivialConcept = std::is_trivially_copyable_v<T>;

} // namespace psi::ipc
