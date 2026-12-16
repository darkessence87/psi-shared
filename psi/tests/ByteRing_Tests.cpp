#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

// The tests work on raw byte buffers.
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"

#include "psi/shared/ipc/space/ByteRing.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

using namespace psi::test;
using namespace psi::ipc;

namespace {
using Ring = ByteRing<256>;

std::vector<uint8_t> bytes(size_t n, uint8_t first)
{
    std::vector<uint8_t> data(n);
    for (size_t i = 0; i < n; ++i) {
        data[i] = static_cast<uint8_t>(first + i);
    }
    return data;
}

std::vector<uint8_t> readAll(Ring &ring)
{
    std::vector<uint8_t> out(Ring::SIZE);
    out.resize(ring.readAll(out.data()));
    return out;
}
} // namespace

TEST(ByteRing_Tests, new_ring_is_empty)
{
    auto ring = std::make_unique<Ring>();
    EXPECT_TRUE(ring->empty());
    EXPECT_EQ(readAll(*ring).size(), size_t(0));
}

TEST(ByteRing_Tests, zero_filled_memory_is_an_empty_ring)
{
    // New shared memory is zero-filled and is used as it is, without running a constructor.
    alignas(Ring) static uint8_t memory[sizeof(Ring)];
    std::memset(memory, 0, sizeof(memory));
    auto *ring = reinterpret_cast<Ring *>(memory);

    EXPECT_TRUE(ring->empty());
    const auto data = bytes(10, 1);
    EXPECT_TRUE(ring->write(data.data(), 10));
    EXPECT_EQ(readAll(*ring), data);
}

TEST(ByteRing_Tests, records_are_read_in_the_order_written)
{
    auto ring = std::make_unique<Ring>();
    const auto a = bytes(5, 10);
    const auto b = bytes(7, 50);
    const auto c = bytes(3, 90);

    EXPECT_TRUE(ring->write(a.data(), 5));
    EXPECT_TRUE(ring->write(b.data(), 4, b.data() + 4, 3)); // one record from two parts
    EXPECT_TRUE(ring->write(c.data(), 3));
    EXPECT_FALSE(ring->empty());

    auto expected = a;
    expected.insert(expected.end(), b.begin(), b.end());
    expected.insert(expected.end(), c.begin(), c.end());
    EXPECT_EQ(readAll(*ring), expected);
    EXPECT_TRUE(ring->empty());
}

TEST(ByteRing_Tests, record_that_does_not_fit_is_refused_as_a_whole)
{
    auto ring = std::make_unique<Ring>();
    const auto big = bytes(200, 0);
    const auto next = bytes(57, 100);

    EXPECT_TRUE(ring->write(big.data(), 200));
    EXPECT_FALSE(ring->write(next.data(), 57)); // 56 bytes are free
    EXPECT_TRUE(ring->write(next.data(), 56));  // a full ring is fine
    EXPECT_FALSE(ring->write(next.data(), 1));

    auto expected = big;
    expected.insert(expected.end(), next.begin(), next.begin() + 56);
    EXPECT_EQ(readAll(*ring), expected);

    // the refused record fits after the reader has read
    EXPECT_TRUE(ring->write(next.data(), 57));
    EXPECT_EQ(readAll(*ring), next);
}

TEST(ByteRing_Tests, empty_and_oversized_records_are_refused)
{
    auto ring = std::make_unique<Ring>();
    const auto data = bytes(300, 0);

    EXPECT_FALSE(ring->write(data.data(), 0));
    EXPECT_FALSE(ring->write(data.data(), 257));
    EXPECT_FALSE(ring->write(data.data(), 200, data.data(), 57));
    EXPECT_TRUE(ring->empty());
    EXPECT_TRUE(ring->write(data.data(), 256));
}

TEST(ByteRing_Tests, records_wrap_around_the_end)
{
    auto ring = std::make_unique<Ring>();

    // 100-byte records: every third one crosses the end of the 256-byte buffer.
    for (uint8_t i = 0; i < 50; ++i) {
        const auto record = bytes(100, i);
        EXPECT_TRUE(ring->write(record.data(), 60, record.data() + 60, 40));
        EXPECT_EQ(readAll(*ring), record);
    }
}

TEST(ByteRing_Tests, discard_drops_what_was_written)
{
    auto ring = std::make_unique<Ring>();
    const auto old = bytes(100, 0);
    const auto fresh = bytes(20, 200);

    EXPECT_TRUE(ring->write(old.data(), 100));
    ring->discard();
    EXPECT_TRUE(ring->empty());

    EXPECT_TRUE(ring->write(fresh.data(), 20));
    EXPECT_EQ(readAll(*ring), fresh);
}

// One thread writes numbered records of changing length, another reads: every record arrives
// once, whole and in order, with no lock between the two.
TEST(ByteRing_Tests, writer_and_reader_threads_lose_and_tear_nothing)
{
    using BigRing = ByteRing<4096>;
    auto ring = std::make_unique<BigRing>();
    constexpr uint32_t RECORDS = 200000;

    std::atomic<bool> failed {false};
    std::thread reader([&] {
        std::vector<uint8_t> buffer(BigRing::SIZE);
        uint32_t expected = 0;
        while (expected < RECORDS && !failed) {
            const uint32_t sz = ring->readAll(buffer.data());
            for (uint32_t i = 0; i < sz;) {
                uint32_t number = 0;
                std::memcpy(&number, buffer.data() + i, sizeof(number));
                const uint32_t length = number % 61;
                if (number != expected || i + 4 + length > sz) {
                    failed = true;
                    break;
                }
                for (uint32_t k = 0; k < length; ++k) {
                    if (buffer[i + 4 + k] != static_cast<uint8_t>(number + k)) {
                        failed = true;
                    }
                }
                i += 4 + length;
                ++expected;
            }
            if (sz == 0) {
                std::this_thread::yield();
            }
        }
    });

    std::vector<uint8_t> payload(64);
    for (uint32_t number = 0; number < RECORDS && !failed; ++number) {
        const uint32_t length = number % 61;
        for (uint32_t k = 0; k < length; ++k) {
            payload[k] = static_cast<uint8_t>(number + k);
        }
        while (!ring->write(reinterpret_cast<const uint8_t *>(&number), 4, payload.data(), length) && !failed) {
            std::this_thread::yield();
        }
    }
    reader.join();

    EXPECT_FALSE(failed.load());
    EXPECT_TRUE(ring->empty());
}
