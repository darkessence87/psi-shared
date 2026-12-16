#pragma once

#include "Common.h"

#include <cstddef>
#include <cstring>
#include <limits>
#include <string>
#include <tuple>
#include <type_traits>

namespace psi::ipc::deserializer {

/**
 * @brief Reads serialized values from a buffer of a known size.
 *
 * The data comes from another process: a length inside it may be anything (a peer built from
 * another version of an interface, damaged memory). Nothing is read beyond @p size; the first
 * value that does not fit clears `ok`, and from then on every read returns an empty value.
 */
struct Reader final {
    Reader(const uint8_t *data_, size_t size_)
        : data(data_)
        , size(size_)
    {
    }

    const uint8_t *data;
    size_t size;
    size_t offset = 0;
    bool ok = true;

    size_t left() const
    {
        return size - offset;
    }

    /// @return true if everything was read without an error and nothing is left over.
    bool finished() const
    {
        return ok && offset == size;
    }
};

template <typename R>
inline R read(Reader &reader);

template <TrivialConcept R>
inline R read(Reader &reader)
{
    static_assert(std::is_trivially_copyable_v<R>, "R must be trivially copyable");

    if (!reader.ok || reader.left() < sizeof(R)) {
        reader.ok = false;
        return R {};
    }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    if constexpr (std::is_same_v<R, bool>) {
        // Any byte but 0 and 1 is not a bool: copying it into one is undefined.
        const uint8_t byte = reader.data[reader.offset];
        reader.offset += 1;
        return byte != 0;
    } else {
        R result;
        std::memcpy(&result, reader.data + reader.offset, sizeof(R));
        reader.offset += sizeof(R);
        return result;
    }
#pragma clang diagnostic pop
}

template <>
inline std::string read<std::string>(Reader &reader)
{
    const uint64_t len = read<STRING_HEADER_TYPE>(reader);
    if (!reader.ok || len > reader.left()) {
        reader.ok = false;
        return {};
    }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    std::string result(reinterpret_cast<const char *>(reader.data + reader.offset), static_cast<size_t>(len));
#pragma clang diagnostic pop
    reader.offset += static_cast<size_t>(len);
    return result;
}

template <VectorConcept C>
inline C read(Reader &reader)
{
    using T = typename C::value_type;

    const uint64_t count = read<VECTOR_HEADER_TYPE>(reader);
    // The least an element takes on the wire: a count that cannot fit into what is left is
    // refused before anything is allocated for it.
    constexpr size_t MIN_ELEMENT_SZ = std::is_trivially_copyable_v<T> ? sizeof(T) : STRING_HEADER_SIZE;
    if (!reader.ok || count > reader.left() / MIN_ELEMENT_SZ) {
        reader.ok = false;
        return {};
    }

    C result;
    result.reserve(static_cast<size_t>(count));
    for (uint64_t i = 0; i < count && reader.ok; ++i) {
        result.push_back(read<T>(reader));
    }
    if (!reader.ok) {
        result.clear();
    }
    return result;
}

/// Reads every element of the tuple in turn. @return reader.ok
template <typename Tuple>
inline bool readTuple(Tuple &values, Reader &reader)
{
    std::apply(
        [&reader](auto &...value) { ((value = read<std::remove_reference_t<decltype(value)>>(reader)), ...); },
        values);
    return reader.ok;
}

// ---- The interface without a size: for buffers the caller wrote itself ----
//
// Reads at most up to the largest offset a SIZE_TYPE holds; data received from another process
// goes through a Reader with the size of what was received.

template <typename R>
inline R deserializeType(const uint8_t *data, SIZE_TYPE &offset)
{
    Reader reader(data, std::numeric_limits<SIZE_TYPE>::max());
    reader.offset = offset;
    R result = read<R>(reader);
    if (reader.ok) {
        offset = static_cast<SIZE_TYPE>(reader.offset);
    }
    return result;
}

template <typename R>
inline void deserializeTuple(R &result, const uint8_t *const data, SIZE_TYPE &offset)
{
    result = deserializeType<R>(data, offset);
}

template <typename R>
inline std::tuple<R> deserializeTypeVariadic(const uint8_t *const data, SIZE_TYPE offset, R * = nullptr)
{
    return {deserializeType<R>(data, offset)};
}

template <typename T, typename... R>
inline std::tuple<T, R...> deserializeTypeVariadic(const uint8_t *const data, SIZE_TYPE offset, T *, R *...)
{
    T head;
    SIZE_TYPE local_offset = offset;
    deserializeTuple(head, data, local_offset);
    auto tail = deserializeTypeVariadic<R...>(data, local_offset, static_cast<R *>(nullptr)...);
    return std::tuple_cat(std::make_tuple(std::move(head)), tail);
}

} // namespace psi::ipc::deserializer
