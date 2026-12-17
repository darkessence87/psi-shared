#include "psi/shared/ipc/server/IServerIPCBase.h"
#include "psi/shared/ipc/ChannelSegment.h"
#include "psi/shared/ipc/IdleSpin.h"
#include "psi/shared/ipc/SignalPtr.h"
#include "psi/shared/os_lease.h"
#include "psi/shared/os_signal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace psi::ipc::server {

namespace {
// Results kept for one client whose ring is full; beyond that the newest result is dropped.
constexpr size_t MAX_KEPT_RESULTS = 4u * IPCConfig::User_CallbackSpace::QUEUE_SIZE;

// A client whose ring stays full is tested for being alive at most this often.
constexpr int64_t CLIENT_PROBE_PERIOD_MS = 200;

// Dropped events are reported at most this often.
constexpr auto DROP_REPORT_PERIOD = std::chrono::seconds(1);

// Marks IServerIPCBase::Impl::Client::goneMark as valid (the low bits are a generation).
constexpr uint64_t GONE = uint64_t(1) << 32;

int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

template <typename T>
void writeAt(uint8_t *data, uint32_t offset, T value)
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    std::memcpy(data + offset, &value, sizeof(T));
#pragma clang diagnostic pop
}
} // namespace

struct IServerIPCBase::Impl final {
    using Space = IPCChannelSpace;
    using Channel = Space::Channel;
    static constexpr uint16_t CHANNELS = Space::CHANNELS_SIZE;

    /// What the server keeps per client channel.
    struct Client {
        /// Results may come from several threads; the ring takes one writer at a time.
        std::mutex resultMtx;
        /// Whole result records that did not fit into the ring, oldest first.
        std::deque<std::vector<uint8_t>> kept;
        /// Wakes the client's reader; created on first use (owned by Impl::signals).
        std::atomic<Signal *> wake = nullptr;
        /// GONE | generation of the channel whose owner was found dead. A new owner changes the
        /// generation, which makes the mark void without the server writing anything shared.
        std::atomic<uint64_t> goneMark = 0;
        std::atomic<int64_t> lastProbeMs = 0;
    };

    explicit Impl(const std::string &serviceName)
        : service(serviceName)
    {
    }

    Channel &channel(uint16_t client)
    {
        return segment.space->channels[client];
    }

    Signal *clientSignal(uint16_t client)
    {
        auto &wake = clients[client].wake;
        if (auto *existing = wake.load()) {
            return existing;
        }
        std::lock_guard<std::mutex> lock(signalsMtx);
        if (auto *existing = wake.load()) {
            return existing;
        }
        signals.push_back(makeSignal(object_name::clientSignal(key, client)));
        wake.store(signals.back().get());
        return signals.back().get();
    }

    /// Wake the client's reader if it sleeps (no system call for a busy reader).
    void wakeClient(uint16_t client)
    {
        auto sleeping = sharedAtomic(channel(client).clientSleeping);
        if (sleeping.load() != 0 && sleeping.exchange(0) != 0) {
            clientSignal(client)->notify();
        }
    }

    /// Tell all clients of the service that a server started or stopped.
    void announce()
    {
        sharedAtomic(directory.space->topologyEpoch).fetch_add(1);
        const uint64_t mask = sharedAtomic(directory.space->clientMask).load();
        for (uint16_t client = 0; client < CHANNELS; ++client) {
            if (mask & (uint64_t(1) << client)) {
                clientSignal(client)->notify();
            }
        }
    }

    bool isMarkedGone(uint16_t client)
    {
        const uint64_t mark = GONE | sharedAtomic(channel(client).generation).load();
        return clients[client].goneMark.load() == mark;
    }

    /**
     * @brief Whether the owner of the channel is dead (killed, or exited without its destructor).
     *
     * Asked only when the client does not read: its lease tells. Rate-limited, as it is a
     * system call.
     */
    bool isClientGone(uint16_t client)
    {
        // The generation is read before the lease is tested: a client that takes the channel
        // after the test changes the generation, and the mark below does not apply to it.
        const uint64_t mark = GONE | sharedAtomic(channel(client).generation).load();
        auto &state = clients[client];
        if (state.goneMark.load() == mark) {
            return true;
        }

        const int64_t now = nowMs();
        if (now - state.lastProbeMs.load() < CLIENT_PROBE_PERIOD_MS) {
            return false;
        }
        state.lastProbeMs.store(now);

        if (ProcessLease::isHeld(object_name::clientLease(key, client))) {
            return false;
        }

        state.goneMark.store(mark);
        std::cerr << "[IServerIPCBase] the client of channel " << client << " of [" << service
                  << "] is gone; what is left for it is dropped" << std::endl;
        return true;
    }

    /// Write kept results of @p client while they fit. Call with its resultMtx held.
    /// @return true if at least one was written.
    bool flushKept(uint16_t client)
    {
        auto &state = clients[client];
        auto &ch = channel(client);
        if (state.kept.empty()) {
            return false;
        }

        // The flag first, then the attempt: the client reads first, then looks at the flag.
        // So either this attempt finds the room the client made, or the client sees the flag
        // and signals the server.
        sharedAtomic(ch.resultWriterWaiting).store(1);

        bool written = false;
        while (!state.kept.empty()) {
            const auto &record = state.kept.front();
            if (!ch.results.write(record.data(), static_cast<uint32_t>(record.size()))) {
                break;
            }
            state.kept.pop_front();
            --keptTotal;
            ++resultsSent;
            written = true;
        }

        if (state.kept.empty()) {
            sharedAtomic(ch.resultWriterWaiting).store(0);
        }
        return written;
    }

    /// @return true if a kept result of any client was written.
    bool flushAllKept()
    {
        bool written = false;
        for (uint16_t client = 0; client < CHANNELS; ++client) {
            auto &state = clients[client];
            bool wake = false;
            {
                std::lock_guard<std::mutex> lock(state.resultMtx);
                if (state.kept.empty()) {
                    continue;
                }
                wake = flushKept(client);
                if (!wake && isClientGone(client)) {
                    resultsDropped += state.kept.size();
                    keptTotal -= state.kept.size();
                    state.kept.clear();
                }
            }
            if (wake) {
                wakeClient(client);
                written = true;
            }
        }
        return written;
    }

    const std::string service;
    /// The service in this process's namespace: what the names of its system objects are made of.
    std::string key;

    /// Held while this server owns its slot; the system drops it when the process ends.
    std::shared_ptr<ProcessLease> lease;
    std::optional<uint16_t> slot;
    detail::Segment segment;
    /// Slot 0's segment: what all processes of the service share.
    detail::Segment directory;
    /// Set by clients after writing a call; the server thread sleeps on it.
    SignalPtr signal;

    std::array<Client, CHANNELS> clients;
    std::mutex signalsMtx;
    std::vector<SignalPtr> signals;
    /// Results kept for all clients together (lets the server thread skip the per-client look).
    std::atomic<size_t> keptTotal = 0;

    /// Events may be raised from several threads; a ring takes one writer at a time.
    std::mutex eventMtx;
    std::atomic<uint64_t> droppedEvents = 0;
    std::atomic<uint64_t> sentEvents = 0;
    std::atomic<uint64_t> callsServed = 0;
    std::atomic<uint64_t> resultsSent = 0;
    std::atomic<uint64_t> resultsDropped = 0;
    uint64_t unreportedDrops = 0;
    std::chrono::steady_clock::time_point lastDropReport;

    std::atomic<bool> isActive = false;
    /// Guards starting and stopping the thread.
    std::mutex runMtx;
    std::thread thread;
    std::atomic<int64_t> idleSpinUs = detail::DEFAULT_IDLE_SPIN.count();
};

IServerIPCBase::IServerIPCBase(const std::string &serviceName, uint64_t configId)
    : m_impl(std::make_unique<Impl>(serviceName))
{
    auto &impl = *m_impl;

    if (!detail::isValidServiceName(serviceName, "IServerIPCBase")
        || !detail::isLibraryConfig(configId, "IServerIPCBase", serviceName)) {
        return; // no slot: the server does nothing
    }
    impl.key = detail::serviceKey(serviceName);

    for (uint16_t slot = 0; slot < MAX_SERVERS && !impl.lease; ++slot) {
        impl.lease = ProcessLease::tryAcquire(object_name::serverLease(impl.key, slot));
        if (impl.lease) {
            impl.slot = slot;
        }
    }
    if (!impl.slot.has_value()) {
        std::cerr << "[IServerIPCBase] all " << MAX_SERVERS << " server slots of [" << serviceName
                  << "] are taken by live servers; this server does not serve" << std::endl;
        return;
    }

    const uint16_t slot = impl.slot.value();
    impl.segment = detail::openSegment(impl.key, slot);
    impl.directory = slot == 0 ? impl.segment : detail::openSegment(impl.key, 0);
    if (!impl.segment.space || !impl.directory.space) {
        std::cerr << "[IServerIPCBase] could not open the shared memory of [" << serviceName << "]" << std::endl;
        impl.slot.reset();
        impl.lease.reset();
        return;
    }

    impl.signal = makeSignal(object_name::serverSignal(impl.key, slot));

    // Whatever a previous server of this slot left in the rings stays: calls it did not read
    // are executed once run() is called. Until then the slot is taken but not available.
    sharedAtomic(impl.segment.space->serverSleeping).store(0);
    sharedAtomic(impl.segment.space->serverAvailable).store(0);
    impl.announce();

    std::cout << "[IServerIPCBase] Serving [" << serviceName << "] in slot " << slot << std::endl;
}

void IServerIPCBase::stop()
{
    auto &impl = *m_impl;
    if (!impl.slot.has_value()) {
        return;
    }

    std::lock_guard<std::mutex> lock(impl.runMtx);
    const bool wasActive = impl.isActive.exchange(false);
    notifySignal(impl.signal.get()); // wake the server thread so it sees isActive at once
    if (impl.thread.joinable()) {
        impl.thread.join();
    }
    if (wasActive) {
        // Before the calls on a loop are finished: no client sends this server a new call
        // while it waits for them.
        sharedAtomic(impl.segment.space->serverAvailable).store(0);
        impl.announce();
    }
    // In the destructor of this class this is the empty one: IServerIPC has done it already.
    onServerThreadStopped();
}

bool IServerIPCBase::isRunning() const
{
    return m_impl->isActive.load();
}

IServerIPCBase::~IServerIPCBase()
{
    auto &impl = *m_impl;
    if (!impl.slot.has_value()) {
        return;
    }

    stop();
    impl.lease.reset();
    impl.announce();

    std::cout << "[IServerIPCBase] Stopped serving [" << impl.service << "] in slot " << impl.slot.value()
              << std::endl;
}

std::optional<uint16_t> IServerIPCBase::slot() const
{
    return m_impl->slot;
}

uint64_t IServerIPCBase::droppedEvents() const
{
    return m_impl->droppedEvents.load();
}

IServerIPCBase::Stats IServerIPCBase::stats() const
{
    auto &impl = *m_impl;
    Stats result;
    result.callsServed = impl.callsServed.load();
    result.resultsSent = impl.resultsSent.load();
    result.resultsDropped = impl.resultsDropped.load();
    result.resultsWaiting = impl.keptTotal.load();
    result.eventsSent = impl.sentEvents.load();
    result.eventsDropped = impl.droppedEvents.load();
    result.callQueueBytes = Impl::Space::CALL_RING_SZ;
    if (!impl.slot.has_value()) {
        return result;
    }

    // The clients of this server: a client is in the mask of every slot it is attached to.
    const uint64_t clients = sharedAtomic(impl.segment.space->clientMask).load();
    for (uint16_t client = 0; client < Impl::CHANNELS; ++client) {
        const uint32_t waiting = impl.channel(client).calls.used();
        result.callBytesWaiting += waiting;
        result.fullestCallQueueBytes = std::max(result.fullestCallQueueBytes, waiting);
        if ((clients & (uint64_t(1) << client)) && ProcessLease::isHeld(object_name::clientLease(impl.key, client))) {
            ++result.liveClients;
        }
    }
    return result;
}

void IServerIPCBase::countCalls(uint64_t calls)
{
    m_impl->callsServed.fetch_add(calls, std::memory_order_relaxed);
}

void IServerIPCBase::setIdleSpin(std::chrono::microseconds spin)
{
    m_impl->idleSpinUs.store(std::max<int64_t>(0, spin.count()));
}

void IServerIPCBase::run(std::chrono::microseconds pollInterval)
{
    auto &impl = *m_impl;
    if (!impl.slot.has_value()) {
        return;
    }

    std::lock_guard<std::mutex> lock(impl.runMtx);
    if (impl.isActive.exchange(true)) {
        return;
    }

    const auto timeout = std::max(std::chrono::milliseconds(1),
                                  std::chrono::duration_cast<std::chrono::milliseconds>(pollInterval));
    impl.thread = std::thread([this, timeout]() { serve(timeout); });

    // Only now calls are answered: clients send this slot its share from here on.
    sharedAtomic(impl.segment.space->serverAvailable).store(1);
    impl.announce();
}

void IServerIPCBase::serve(std::chrono::milliseconds timeout)
{
    auto &impl = *m_impl;
    auto *space = impl.segment.space;

    std::vector<uint8_t> buffer(Impl::Space::CALL_RING_SZ);
    auto lastWork = std::chrono::steady_clock::now() - std::chrono::hours(1);
    unsigned spinStep = 0;
    detail::IdleSpin idleSpin;

    while (impl.isActive) {
        bool worked = false;

        // Everything each client has written so far, client by client: the size of a client's
        // ring bounds how long the others wait for their turn. Every channel is looked at, not
        // only those of the clients present: a client may be gone (destroyed or killed) with
        // calls still in its ring, and those are executed now, not when the channel gets a
        // new owner.
        for (uint16_t client = 0; client < Impl::CHANNELS; ++client) {
            if (const uint32_t sz = space->channels[client].calls.readAll(buffer.data())) {
                worked = true;
                onReadCallMemory(client, buffer.data(), sz);
            }
        }

        if (impl.keptTotal.load() != 0) {
            worked = impl.flushAllKept() || worked;
        }

        if (!impl.isActive) {
            continue;
        }
        const auto now = std::chrono::steady_clock::now();
        if (worked) {
            lastWork = now;
            spinStep = 0;
            continue;
        }

        // Stay awake for a moment after the last call (see detail::IdleSpin).
        if (idleSpin.stayAwake(now, lastWork, impl.idleSpinUs.load(std::memory_order_relaxed))) {
            detail::IdleSpin::pause(spinStep++);
            continue;
        }

        // Nothing to do: sleep until a client signals. The flag is set first and the rings are
        // looked at once more after it, so a call written in between is not missed: its writer
        // sees the flag (and signals), or this check sees the call.
        sharedAtomic(space->serverSleeping).store(1);

        bool idle = true;
        for (uint16_t client = 0; client < Impl::CHANNELS && idle; ++client) {
            idle = space->channels[client].calls.empty();
        }
        if (idle && impl.isActive) {
            const auto asleep = std::chrono::steady_clock::now();
            const bool notified = impl.signal->wait(timeout);
            idleSpin.slept(std::chrono::steady_clock::now() - asleep, notified);
        }

        sharedAtomic(space->serverSleeping).store(0);
    }
}

void IServerIPCBase::onCallback(uint16_t clientId,
                                uint64_t callId,
                                std::optional<uint16_t> cbIndex,
                                const uint8_t *cbData,
                                uint32_t cbLen)
{
    auto &impl = *m_impl;
    if (!impl.slot.has_value() || !cbIndex.has_value() || clientId >= Impl::CHANNELS) {
        return;
    }

    uint8_t head[RESULT_HEAD_SZ];
    writeAt(head, 0, callId);
    writeAt(head, 8, cbIndex.value());
    writeAt(head, 10, cbLen);

    auto &state = impl.clients[clientId];
    {
        std::lock_guard<std::mutex> lock(state.resultMtx);

        // Kept results go first, so results reach the client in the order they were given.
        if (!state.kept.empty() || !impl.channel(clientId).results.write(head, RESULT_HEAD_SZ, cbData, cbLen)) {
            if (impl.isClientGone(clientId)) {
                impl.resultsDropped += state.kept.size() + 1;
                impl.keptTotal -= state.kept.size();
                state.kept.clear();
                return;
            }
            if (state.kept.size() >= MAX_KEPT_RESULTS) {
                ++impl.resultsDropped;
                std::cerr << "[IServerIPCBase] result dropped, the client does not read its results: clientId: "
                          << clientId << ", callId: " << callId << std::endl;
                return;
            }

            auto &record = state.kept.emplace_back(RESULT_HEAD_SZ + cbLen);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
            std::memcpy(record.data(), head, RESULT_HEAD_SZ);
            if (cbLen) {
                std::memcpy(record.data() + RESULT_HEAD_SZ, cbData, cbLen);
            }
#pragma clang diagnostic pop
            ++impl.keptTotal;
            impl.flushKept(clientId);
        } else {
            ++impl.resultsSent;
        }
    }

    impl.wakeClient(clientId);
}

void IServerIPCBase::reportEventTooBig(uint16_t eventId, size_t sz) const
{
    std::cerr << "[IServerIPCBase] event " << eventId << " of [" << m_impl->service << "] is not sent: " << sz
              << " bytes, the limit is " << IPCConfig::User_EventSpace::EVENT_SZ << " bytes" << std::endl;
}

bool IServerIPCBase::pushEvent(uint16_t eventId, const uint8_t *data, uint32_t sz)
{
    auto &impl = *m_impl;
    if (!impl.slot.has_value()) {
        return false;
    }

    uint8_t head[EVENT_HEAD_SZ];
    writeAt(head, 0, eventId);
    writeAt(head, 2, sz);
    const uint64_t eventBit = uint64_t(1) << (eventId % 64);

    std::lock_guard<std::mutex> lock(impl.eventMtx);

    const uint64_t clients = sharedAtomic(impl.segment.space->clientMask).load();
    for (uint16_t client = 0; client < Impl::CHANNELS; ++client) {
        if (!(clients & (uint64_t(1) << client))) {
            continue;
        }
        auto &ch = impl.channel(client);
        if (!(sharedAtomic(ch.eventMask).load() & eventBit) || impl.isMarkedGone(client)) {
            continue;
        }

        if (ch.events.write(head, EVENT_HEAD_SZ, data, sz)) {
            impl.sentEvents.fetch_add(1, std::memory_order_relaxed);
            impl.wakeClient(client);
            continue;
        }

        // The ring is full. The server does not wait for a client: the event is lost for it.
        if (impl.isClientGone(client)) {
            continue;
        }
        sharedAtomic(ch.droppedEvents).fetch_add(1);
        // The client learns of it from the counter: its reader looks at it before it sleeps.
        impl.wakeClient(client);
        ++impl.droppedEvents;
        ++impl.unreportedDrops;
        const auto now = std::chrono::steady_clock::now();
        if (now - impl.lastDropReport >= DROP_REPORT_PERIOD) {
            std::cerr << "[IServerIPCBase] " << impl.unreportedDrops << " event(s) of [" << impl.service
                      << "] dropped: a client does not read fast enough (last: channel " << client << ")"
                      << std::endl;
            impl.unreportedDrops = 0;
            impl.lastDropReport = now;
        }
    }
    return true;
}

} // namespace psi::ipc::server
