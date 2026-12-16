#pragma once

#include <array>
#include <cstdint>

#include "ByteRing.h"

namespace psi::ipc {

/// How many server processes can serve one service at the same time (one slot each).
inline constexpr uint16_t MAX_SERVERS = 8;

/// Size of the header in front of every call result in Channel::results:
/// call id (8), generation of the calling client (2), payload size (4).
inline constexpr uint32_t RESULT_HEAD_SZ = 14;

/// Size of the header in front of every event in Channel::events: event id (2), payload size (4).
inline constexpr uint32_t EVENT_HEAD_SZ = 6;

/**
 * @brief The shared memory of one server slot of a service: one channel per client.
 *
 * A channel belongs to one client process (the holder of the channel's lease) and to the one
 * server process of this slot. Each of its three rings has a single writer and a single reader,
 * so calls, results and events move without any cross-process lock, and clients do not slow
 * each other down:
 *
 *   calls    client -> server   serialized IPCCall records, one after another
 *   results  server -> client   RESULT_HEAD_SZ + payload
 *   events   server -> client   EVENT_HEAD_SZ + payload
 *
 * A service has up to MAX_SERVERS slots, each with a segment of this type. A client holds the
 * same channel number in all of them and spreads its calls over the slots with a live server.
 * The segment of slot 0 also carries what all processes of the service share (topologyEpoch,
 * the generation counters).
 *
 * A zero-filled object is the valid initial state. All fields are plain integers accessed
 * through sharedAtomic(), which keeps the type trivially copyable.
 *
 * @tparam LAYOUT is part of the type name and with it of the segment name: change it when the
 *         layout changes without a change in size.
 */
template <uint16_t CHANNELS, uint32_t CALL_BYTES, uint32_t RESULT_BYTES, uint32_t EVENT_BYTES, uint16_t LAYOUT = 2>
struct ChannelSpace final {
    static_assert(CHANNELS >= 1 && CHANNELS <= 64, "Clients are tracked in a 64-bit mask");

    static constexpr uint16_t CHANNELS_SIZE = CHANNELS;
    static constexpr uint32_t CALL_RING_SZ = CALL_BYTES;
    static constexpr uint32_t RESULT_RING_SZ = RESULT_BYTES;
    static constexpr uint32_t EVENT_RING_SZ = EVENT_BYTES;

    struct Channel {
        /// 1 while the client's reader thread sleeps on its signal: whoever writes a result or an
        /// event then clears it and notifies the signal. Skips the system call for a busy reader.
        alignas(64) uint32_t clientSleeping = 0;
        /// 1 while the server holds results that did not fit into the ring: the client notifies
        /// the server's signal after reading.
        uint32_t resultWriterWaiting = 0;
        /// Changes with every client that takes the channel. Sent with each call and returned
        /// with its result, so a client ignores results meant for its predecessor.
        uint32_t generation = 0;
        /// Bit (event id % 64) is set while the client has a listener for such an event; the
        /// server writes an event only to the channels that want it.
        uint64_t eventMask = 0;
        /// Events not written because the events ring was full.
        uint64_t droppedEvents = 0;

        ByteRing<CALL_BYTES> calls;
        ByteRing<RESULT_BYTES> results;
        ByteRing<EVENT_BYTES> events;
    };

    /// 1 between the constructor and the destructor of this slot's server. A killed server leaves
    /// it set, so "the server is alive" also needs the slot's lease to be held.
    alignas(64) uint32_t serverAvailable = 0;
    /// 1 while the server thread sleeps on its signal (see Channel::clientSleeping).
    uint32_t serverSleeping = 0;
    /// Bit N is set while a client uses channel N of this slot.
    uint64_t clientMask = 0;
    /// Slot 0 only: grows whenever a server of the service starts or stops; clients then look
    /// for servers again.
    uint64_t topologyEpoch = 0;

    std::array<Channel, CHANNELS> channels;
};

} // namespace psi::ipc
