#include "psi/shared/ipc/client/IClientIPC.hpp"
#include "psi/shared/ipc/ChannelSegment.h"
#include "psi/shared/ipc/IdleSpin.h"
#include "psi/shared/ipc/SignalPtr.h"
#include "psi/shared/os_lease.h"
#include "psi/shared/os_signal.h"

#include <array>
#include <bit>
#include <deque>
#include <format>
#include <thread>
#include <unordered_map>
#include <vector>

namespace psi::ipc::client {

namespace {
// The reader thread sleeps on its Signal when it finds nothing: a server sets it right after
// writing a result or an event for this client, so data is picked up at once and an idle client
// costs no CPU.
//
// IDLE_WAIT is only the fallback: the longest sleep without a signal.
constexpr auto IDLE_WAIT = std::chrono::milliseconds(100);

// Used instead when the Signal could not be created: bounded polling.
constexpr auto IDLE_POLL_PAUSE = std::chrono::microseconds(500);

// Under a steady stream of results the deadlines of the waiting calls are still checked this often.
constexpr auto TIMEOUT_CHECK_PERIOD = std::chrono::milliseconds(10);

// How often a client looks for started and killed servers without being told (a server that
// starts or stops in an orderly way tells the connected clients at once).
constexpr auto TOPOLOGY_POLL_PERIOD = std::chrono::seconds(1);

// While calls wait in the client, the reader looks this often whether the server has read enough
// of the call queue to send them (results that arrive make it look at once).
constexpr auto BACKLOG_POLL_PERIOD = std::chrono::milliseconds(1);

// Calls that had to wait are reported on stderr at most this often.
constexpr auto DELAY_REPORT_PERIOD = std::chrono::seconds(5);

// Events that did not reach the client are reported on stderr at most this often.
constexpr auto DROP_LOG_PERIOD = std::chrono::seconds(1);

constexpr auto DEFAULT_RESULT_SPIN = std::chrono::microseconds(200);

constexpr size_t DEFAULT_BACKLOG_CALLS = 100000;
constexpr size_t DEFAULT_BACKLOG_BYTES = 64u * 1024u * 1024u;

int64_t steadyNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

template <typename T>
T readAt(const uint8_t *data, uint32_t offset)
{
    T value;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    std::memcpy(&value, data + offset, sizeof(T));
#pragma clang diagnostic pop
    return value;
}
} // namespace

struct IClientIPC::Transport final {
    using Space = IPCChannelSpace;
    using Channel = Space::Channel;

    static constexpr uint16_t CHANNELS = Space::CHANNELS_SIZE;
    /// Most calls of this client that may wait for their result at the same time.
    static constexpr size_t MAX_PENDING = IPCConfig::User_CallbackSpace::QUEUE_SIZE;

    /// One server slot of the service, as this client sees it.
    struct Server {
        std::shared_ptr<i_sm_object<Space>> memory;
        Space *space = nullptr;
        /// This client's channel in the slot; set before the slot's bit appears in `attached`.
        Channel *channel = nullptr;
        /// Wakes the slot's server.
        SignalPtr signal;
        /// Calls may come from several threads; the ring takes one writer at a time.
        std::mutex callMtx;
        /// Channel::droppedEvents as the reader thread saw it last (at first: as the client found it).
        uint64_t seenDropped = 0;
    };
    std::array<Server, MAX_SERVERS> servers;
    /// The service in this process's namespace: what the names of its system objects are made of.
    std::string key;
    /// Bit per slot whose channel this client has set up.
    std::atomic<uint32_t> attached = 0;
    /// Bit per attached slot with a running server.
    std::atomic<uint32_t> live = 0;
    std::atomic<uint32_t> nextServer = 0;

    /// Held while this client owns its channel; the system drops it when the process ends,
    /// so the channel of a killed client is taken over by the next client.
    std::shared_ptr<ProcessLease> lease;
    uint32_t generation = 0;
    /// Set by servers after writing to this client's rings, and when a server starts or stops.
    SignalPtr wake;

    /// Guards attaching to slots and the availability attribute.
    std::mutex topologyMtx;
    std::atomic<uint64_t> seenEpoch = 0;

    std::mutex pendingMtx;
    std::unordered_map<uint64_t, PendingCall> pending;
    /// Calls with a callback that were handed to a server and are not answered yet (the ones in
    /// `pending` with `sent` set). Guarded by pendingMtx.
    size_t inFlight = 0;
    /// Calls with a callback are registered only while the reader thread runs: it is the one
    /// that takes their results and ends them when their time is up. Guarded by pendingMtx.
    bool accepting = false;

    /// A call that could not be sent when it was made.
    struct Waiting {
        uint64_t callId = 0;
        bool hasCallback = false;
        std::vector<uint8_t> call;
    };
    /// Guards the backlog and keeps the order of the calls: taken before pendingMtx.
    std::mutex backlogMtx;
    std::deque<Waiting> backlog;
    size_t backlogBytes = 0;
    size_t peakWaiting = 0;
    size_t peakBytes = 0;
    uint64_t unreportedDelays = 0;
    std::chrono::steady_clock::time_point lastDelayReport;
    /// backlog.size(), readable without the lock: while it is not 0 new calls go behind the backlog.
    std::atomic<size_t> backlogCount = 0;
    std::atomic<uint64_t> delayed = 0;
    std::atomic<size_t> limitCalls = DEFAULT_BACKLOG_CALLS;
    std::atomic<size_t> limitBytes = DEFAULT_BACKLOG_BYTES;

    std::thread readerThread;
    std::thread connectionThread;
    std::mutex connectionMtx;
    std::condition_variable connectionCv;

    std::atomic<uint64_t> calls = 0;
    std::atomic<uint64_t> callsRefused = 0;
    std::atomic<uint64_t> results = 0;
    std::atomic<uint64_t> timeouts = 0;
    std::atomic<uint64_t> events = 0;
    std::atomic<uint64_t> droppedEvents = 0;
    /// Guards onDropped.
    std::mutex dropMtx;
    std::shared_ptr<std::function<void(uint64_t)>> onDropped;
    std::atomic<bool> hasDropHandler = false;
    /// Lost events not passed to a handler yet (there was none). Reader thread only.
    uint64_t unreportedDrops = 0;
    uint64_t unloggedDrops = 0;
    std::chrono::steady_clock::time_point lastDropLog;

    std::atomic<int64_t> idleSpinUs = detail::DEFAULT_IDLE_SPIN.count();
    std::atomic<int64_t> resultSpinUs = DEFAULT_RESULT_SPIN.count();
    /// Set by a call with a result when it is sent: the reader then looks for the result for a
    /// while instead of sleeping. Only a flag, so the way of a call does not read the clock.
    std::atomic<bool> expecting = false;
    /// Until when (steady clock, nanoseconds) the reader looks for that result. Reader thread only.
    int64_t expectUntilNs = 0;
    /// true while the reader thread sleeps on its signal (for this process; the servers have
    /// Channel::clientSleeping).
    std::atomic<bool> readerSleeping = false;
};

IClientIPC::IClientIPC(const std::string &name, std::shared_ptr<psi::thread::ILoop> loop, uint64_t configId)
    : m_loop(loop)
    , m_guard(this)
    , m_serviceName(name)
    , m_transport(std::make_unique<Transport>())
{
    // A program built for another configuration than the library gets a client that cannot connect.
    if (detail::isValidServiceName(name, "IClientIPC") && detail::isLibraryConfig(configId, "IClientIPC", name)) {
        m_transport->key = detail::serviceKey(name);
        m_hasChannel = claimChannel();
        refreshServers();
    }
    readConnectionData();
}

IClientIPC::~IClientIPC()
{
    disconnect();

    m_isTrackingConnection = false;
    {
        std::lock_guard<std::mutex> lock(m_transport->connectionMtx);
    }
    m_transport->connectionCv.notify_one();
    if (m_transport->connectionThread.joinable()) {
        m_transport->connectionThread.join();
    }
    m_isServerAvailableAttribute.setValue(false);

    // Tell the servers that nobody reads this channel any more, then give it back.
    if (m_hasChannel) {
        const uint32_t attached = m_transport->attached.load();
        for (uint16_t slot = 0; slot < MAX_SERVERS; ++slot) {
            if (attached & (1u << slot)) {
                auto &server = m_transport->servers[slot];
                sharedAtomic(server.channel->eventMask).store(0);
                sharedAtomic(server.space->clientMask).fetch_and(~(uint64_t(1) << m_clientId));
            }
        }
    }
    m_transport->lease.reset();
}

bool IClientIPC::claimChannel()
{
    auto &t = *m_transport;

    const auto segment = detail::openSegment(t.key, 0);
    t.servers[0].memory = segment.memory;
    t.servers[0].space = segment.space;
    if (!segment.space) {
        std::cerr << "[IClientIPC] could not open the shared memory of [" << m_serviceName << "]" << std::endl;
        return false;
    }

    for (uint16_t channel = 0; channel < Transport::CHANNELS; ++channel) {
        auto lease = ProcessLease::tryAcquire(object_name::clientLease(t.key, channel));
        if (!lease) {
            continue; // a live client owns it
        }

        if (sharedAtomic(segment.space->clientMask).load() & (uint64_t(1) << channel)) {
            std::cerr << "[IClientIPC] channel " << channel << " of [" << m_serviceName
                      << "] was left by a client that is gone; taking it over" << std::endl;
        }

        t.lease = std::move(lease);
        m_clientId = channel;
        // Slot 0 holds the generation counter of the channel in all slots.
        t.generation = sharedAtomic(segment.space->channels[channel].generation).fetch_add(1) + 1;
        m_generation = static_cast<uint16_t>(t.generation);
        t.wake = makeSignal(object_name::clientSignal(t.key, channel));

        // The first server of a service takes slot 0, so the client is set up there before any
        // server exists: calls and subscriptions made now are not lost.
        return attachServer(0);
    }

    std::cerr << "[IClientIPC] no free channel in [" << m_serviceName << "]: all " << Transport::CHANNELS
              << " are used by live clients; this client cannot call the service or receive its events"
              << std::endl;
    return false;
}

bool IClientIPC::attachServer(uint16_t slot)
{
    auto &t = *m_transport;
    auto &server = t.servers[slot];

    if (!server.space) {
        const auto segment = detail::openSegment(t.key, slot);
        if (!segment.space) {
            return false;
        }
        server.memory = segment.memory;
        server.space = segment.space;
    }

    auto &channel = server.space->channels[m_clientId];
    sharedAtomic(channel.generation).store(t.generation);
    // What the previous owner of the channel did not read is not for this client. Calls it left
    // unread by the server are still executed; their results carry its generation and are ignored.
    channel.results.discard();
    channel.events.discard();
    // Nor are the events its predecessor lost.
    server.seenDropped = sharedAtomic(channel.droppedEvents).load();
    sharedAtomic(channel.clientSleeping).store(0);

    server.channel = &channel;
    server.signal = makeSignal(object_name::serverSignal(t.key, slot));
    sharedAtomic(server.space->clientMask).fetch_or(uint64_t(1) << m_clientId);
    t.attached.fetch_or(1u << slot);

    std::lock_guard<std::mutex> lock(m_evListeners->mtx);
    sharedAtomic(channel.eventMask).store(m_evListeners->mask());
    return true;
}

void IClientIPC::refreshServers()
{
    auto &t = *m_transport;
    std::lock_guard<std::mutex> lock(t.topologyMtx);

    auto *directory = t.servers[0].space;
    if (!directory) {
        return;
    }

    // Read first: a server that starts during the scan changes it again, and the scan is repeated.
    const uint64_t epoch = sharedAtomic(directory->topologyEpoch).load();

    uint32_t live = 0;
    for (uint16_t slot = 0; slot < MAX_SERVERS; ++slot) {
        if (!ProcessLease::isHeld(object_name::serverLease(t.key, slot))) {
            continue;
        }

        auto &server = t.servers[slot];
        if (m_hasChannel) {
            if (!(t.attached.load() & (1u << slot)) && !attachServer(slot)) {
                continue;
            }
        } else if (!server.space) {
            // No channel: the client cannot call, but it still reports whether a server runs.
            const auto segment = detail::openSegment(t.key, slot);
            server.memory = segment.memory;
            server.space = segment.space;
        }

        if (server.space && sharedAtomic(server.space->serverAvailable).load() != 0) {
            live |= 1u << slot;
        }
    }

    t.seenEpoch.store(epoch);
    t.live.store(live);

    const bool available = live != 0;
    if (available != m_isServerAvailableAttribute.value()) {
        m_isServerAvailableAttribute.setValue(bool(available));
    }
}

bool IClientIPC::connect()
{
    if (m_isActive) {
        return true;
    }
    if (!m_hasChannel) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(m_transport->pendingMtx);
        m_transport->accepting = true;
    }
    m_isActive = true;
    m_transport->readerThread = std::thread([this]() { readData(); });
    return true;
}

void IClientIPC::disconnect()
{
    if (!m_isActive) {
        return;
    }

    m_isActive = false;
    // The signal stays set if the reader is not waiting yet, so it cannot miss this.
    notifySignal(m_transport->wake.get());
    if (m_transport->readerThread.joinable()) {
        m_transport->readerThread.join();
    }
}

IClientIPC::IsServerAvailableAttribute::Interface &IClientIPC::isServerAvailableAttribute()
{
    return m_isServerAvailableAttribute;
}

void IClientIPC::setIdleSpin(std::chrono::microseconds spin)
{
    m_transport->idleSpinUs.store(std::max<int64_t>(0, spin.count()));
}

void IClientIPC::setResultSpin(std::chrono::microseconds spin)
{
    m_transport->resultSpinUs.store(std::max<int64_t>(0, spin.count()));
}

void IClientIPC::expectResult()
{
    auto &t = *m_transport;
    const int64_t spinUs = t.resultSpinUs.load(std::memory_order_relaxed);
    if (spinUs <= 0) {
        return;
    }
    // This flag first, then the reader's; the reader sets its flag first and then looks at this one.
    // Not sequentially consistent on this side (it is on the way of every call): at worst the
    // reader falls asleep once more and is woken by the server with the result, as without this.
    t.expecting.store(true, std::memory_order_relaxed);
    if (t.readerSleeping.load(std::memory_order_relaxed) && t.readerSleeping.exchange(false)) {
        notifySignal(t.wake.get());
    }
}

void IClientIPC::awaitResult(const std::atomic<bool> &ready) const
{
    const int64_t spinUs = m_transport->resultSpinUs.load(std::memory_order_relaxed);
    if (spinUs <= 0 || !m_isActive) {
        return;
    }
    const int64_t until = steadyNs() + spinUs * 1000;
    for (unsigned step = 0; !ready.load(std::memory_order_acquire) && steadyNs() < until; ++step) {
        detail::IdleSpin::pause(step);
    }
}

void IClientIPC::setCallBacklogLimit(size_t calls, size_t bytes)
{
    m_transport->limitCalls.store(calls);
    m_transport->limitBytes.store(bytes);
}

IClientIPC::CallBacklog IClientIPC::callBacklog() const
{
    auto &t = *m_transport;
    std::lock_guard<std::mutex> lock(t.backlogMtx);
    CallBacklog result;
    result.waiting = t.backlog.size();
    result.waitingBytes = t.backlogBytes;
    result.peakWaiting = t.peakWaiting;
    result.peakBytes = t.peakBytes;
    result.delayed = t.delayed.load();
    return result;
}

uint64_t IClientIPC::delayedCalls() const
{
    return m_transport->delayed.load();
}

void IClientIPC::setDroppedEventsHandler(std::function<void(uint64_t dropped)> handler)
{
    auto &t = *m_transport;
    std::lock_guard<std::mutex> lock(t.dropMtx);
    t.onDropped = handler ? std::make_shared<std::function<void(uint64_t)>>(std::move(handler)) : nullptr;
    t.hasDropHandler.store(t.onDropped != nullptr);
    notifySignal(t.wake.get()); // the reader passes on what was lost before
}

uint64_t IClientIPC::droppedEvents() const
{
    return m_transport->droppedEvents.load();
}

IClientIPC::Stats IClientIPC::stats() const
{
    auto &t = *m_transport;
    Stats result;
    result.calls = t.calls.load();
    result.callsRefused = t.callsRefused.load();
    result.results = t.results.load();
    result.timeouts = t.timeouts.load();
    result.events = t.events.load();
    result.eventsDropped = t.droppedEvents.load();
    result.backlog = callBacklog();
    {
        std::lock_guard<std::mutex> lock(t.pendingMtx);
        result.waitingForResult = t.pending.size();
    }
    result.liveServers = static_cast<uint16_t>(std::popcount(t.live.load()));
    result.callQueueBytes = Transport::Space::CALL_RING_SZ;
    const uint32_t attached = t.attached.load();
    for (uint16_t slot = 0; slot < MAX_SERVERS; ++slot) {
        if (attached & (1u << slot)) {
            result.callQueueBytesUsed = std::max(result.callQueueBytesUsed, t.servers[slot].channel->calls.used());
        }
    }
    return result;
}

void IClientIPC::removeEventListener(uint64_t listenerId)
{
    m_evListeners->remove(listenerId);
}

void IClientIPC::publishEventMask()
{
    const uint64_t mask = m_evListeners->mask();
    const uint32_t attached = m_transport->attached.load();
    for (uint16_t slot = 0; slot < MAX_SERVERS; ++slot) {
        if (attached & (1u << slot)) {
            sharedAtomic(m_transport->servers[slot].channel->eventMask).store(mask);
        }
    }
}

IClientIPC::SendResult IClientIPC::submitCall(const uint8_t *call,
                                               uint32_t sz,
                                               uint64_t callId,
                                               bool hasCallback,
                                               bool reserved)
{
    const auto result = routeCall(call, sz, callId, hasCallback, reserved);
    (isRefused(result) ? m_transport->callsRefused : m_transport->calls).fetch_add(1, std::memory_order_relaxed);
    return result;
}

IClientIPC::SendResult IClientIPC::routeCall(const uint8_t *call,
                                              uint32_t sz,
                                              uint64_t callId,
                                              bool hasCallback,
                                              bool reserved)
{
    if (!m_hasChannel) {
        return SendResult::QueueFull;
    }

    auto &t = *m_transport;

    // The usual way: nothing waits, so this call does not overtake anything.
    if (hasCallback ? reserved : t.backlogCount.load(std::memory_order_relaxed) == 0) {
        if (sendCall(call, sz)) {
            if (hasCallback) {
                expectResult();
            }
            return SendResult::Sent;
        }
        if (reserved) {
            std::lock_guard<std::mutex> lock(t.pendingMtx);
            auto itr = t.pending.find(callId);
            if (itr != t.pending.end() && itr->second.sent) {
                itr->second.sent = false;
                --t.inFlight;
            }
        }
    }

    std::lock_guard<std::mutex> lock(t.backlogMtx);
    flushBacklog();
    if (t.backlog.empty() && trySend(call, sz, callId, hasCallback)) {
        return SendResult::Sent;
    }

    // Without the reader thread nobody would send the call later.
    if (!m_isActive || t.backlog.size() >= t.limitCalls.load() || t.backlogBytes + sz > t.limitBytes.load()) {
        if (hasCallback) {
            std::lock_guard<std::mutex> pendingLock(t.pendingMtx);
            if (t.inFlight >= Transport::MAX_PENDING) {
                return SendResult::NoCallbackSpace;
            }
        }
        return SendResult::QueueFull;
    }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    t.backlog.push_back(Transport::Waiting {callId, hasCallback, std::vector<uint8_t>(call, call + sz)});
#pragma clang diagnostic pop
    t.backlogBytes += sz;
    t.peakWaiting = std::max(t.peakWaiting, t.backlog.size());
    t.peakBytes = std::max(t.peakBytes, t.backlogBytes);
    t.backlogCount.store(t.backlog.size());
    ++t.delayed;
    ++t.unreportedDelays;

    const auto now = std::chrono::steady_clock::now();
    if (now - t.lastDelayReport >= DELAY_REPORT_PERIOD) {
        std::cerr << "[IClientIPC] " << t.unreportedDelays << " call(s) to [" << m_serviceName
                  << "] had to wait in the client: the server does not keep up (waiting now: " << t.backlog.size()
                  << ")" << std::endl;
        t.unreportedDelays = 0;
        t.lastDelayReport = now;
    }

    if (t.backlog.size() == 1) {
        notifySignal(t.wake.get()); // the reader may be asleep for long
    }
    return SendResult::Queued;
}

bool IClientIPC::trySend(const uint8_t *call, uint32_t sz, uint64_t callId, bool hasCallback)
{
    auto &t = *m_transport;

    // Counted before it is written: its result may come at once.
    if (hasCallback) {
        std::lock_guard<std::mutex> lock(t.pendingMtx);
        auto itr = t.pending.find(callId);
        if (itr == t.pending.end()) {
            return true; // timed out while it waited: there is nothing to send
        }
        if (t.inFlight >= Transport::MAX_PENDING) {
            return false;
        }
        itr->second.sent = true;
        ++t.inFlight;
    }

    if (sendCall(call, sz)) {
        if (hasCallback) {
            expectResult();
        }
        return true;
    }

    if (hasCallback) {
        std::lock_guard<std::mutex> lock(t.pendingMtx);
        auto itr = t.pending.find(callId);
        if (itr != t.pending.end() && itr->second.sent) {
            itr->second.sent = false;
            --t.inFlight;
        }
    }
    return false;
}

void IClientIPC::flushBacklog()
{
    auto &t = *m_transport;
    while (!t.backlog.empty()) {
        auto &front = t.backlog.front();
        if (!trySend(front.call.data(), static_cast<uint32_t>(front.call.size()), front.callId, front.hasCallback)) {
            break;
        }
        t.backlogBytes -= front.call.size();
        t.backlog.pop_front();
    }
    t.backlogCount.store(t.backlog.size());
}

bool IClientIPC::sendCall(const uint8_t *call, uint32_t sz)
{
    if (!m_hasChannel) {
        return false;
    }

    auto &t = *m_transport;

    // The servers that run now, in turn. Without any, the call waits in slot 0: that is where
    // the first server to start looks.
    // Not relaxed: a slot's bit in `attached` is what publishes its channel pointers to this thread.
    uint32_t candidates = t.live.load() & t.attached.load();
    if (candidates == 0) {
        candidates = 1u;
    }

    const auto count = static_cast<uint32_t>(std::popcount(candidates));
    uint32_t skip = count > 1 ? t.nextServer.fetch_add(1, std::memory_order_relaxed) % count : 0;

    // Start at the server whose turn it is; if its ring is full, try the others.
    for (uint32_t tried = 0; tried < count; ++tried) {
        uint16_t slot = 0;
        for (uint32_t seen = 0;; ++slot) {
            if (candidates & (1u << slot)) {
                if (seen == skip) {
                    break;
                }
                ++seen;
            }
        }
        skip = (skip + 1) % count;

        auto &server = t.servers[slot];
        bool written = false;
        {
            std::lock_guard<std::mutex> lock(server.callMtx);
            written = server.channel->calls.write(call, sz);
        }
        if (written) {
            auto sleeping = sharedAtomic(server.space->serverSleeping);
            if (sleeping.load() != 0 && sleeping.exchange(0) != 0) {
                notifySignal(server.signal.get());
            }
            return true;
        }
    }

    return false;
}

std::optional<bool> IClientIPC::addPending(uint64_t callId, PendingCall &&call)
{
    auto &t = *m_transport;
    std::lock_guard<std::mutex> lock(t.pendingMtx);
    if (!t.accepting) {
        return std::nullopt;
    }
    // Behind waiting calls, or with too many unanswered ones, the call goes to the backlog.
    const bool reserved = t.backlogCount.load(std::memory_order_relaxed) == 0 && t.inFlight < Transport::MAX_PENDING;
    if (reserved) {
        call.sent = true;
        ++t.inFlight;
    }
    t.pending.emplace(callId, std::move(call));
    return reserved;
}

bool IClientIPC::cancelPending(uint64_t callId)
{
    auto &t = *m_transport;
    std::lock_guard<std::mutex> lock(t.pendingMtx);
    auto itr = t.pending.find(callId);
    if (itr == t.pending.end()) {
        return false;
    }
    if (itr->second.sent) {
        --t.inFlight;
    }
    t.pending.erase(itr);
    return true;
}

std::string IClientIPC::reportRefused(SendResult result, uint16_t methodId, uint64_t callId) const
{
    return result == SendResult::NoCallbackSpace ? reportNoCallbackSpace(callId) : reportNotSent(methodId, callId);
}

std::string IClientIPC::reportNotSent(uint16_t methodId, uint64_t callId) const
{
    auto error = m_hasChannel
                     ? std::format("Call queue is full, call is not sent: methodId: {}, clientId: {}, callId: {}",
                                   methodId,
                                   m_clientId,
                                   callId)
                     : std::format("IPC client has no channel, call is not sent: methodId: {}, callId: {}",
                                   methodId,
                                   callId);
    std::cerr << error << std::endl;
    return error;
}

std::string IClientIPC::reportNoCallbackSpace(uint64_t callId) const
{
    auto error = std::format("Not enough space for callback processing, callId: {}", callId);
    std::cout << error << std::endl;
    return error;
}

std::string IClientIPC::reportNotConnected(uint16_t methodId, uint64_t callId) const
{
    auto error = m_hasChannel ? std::format("IPC client is not connected, call is not made: methodId: {}, clientId: {}, "
                                            "callId: {}",
                                            methodId,
                                            m_clientId,
                                            callId)
                              : std::format("IPC client has no channel, call is not sent: methodId: {}, callId: {}",
                                            methodId,
                                            callId);
    std::cerr << error << std::endl;
    return error;
}

std::string IClientIPC::tooBigMessage(uint16_t methodId, uint64_t callId, size_t argsSz) const
{
    return std::format("Could not process methodId: {}, clientId: {}, callId: {} as call arguments are too big "
                       "({} bytes, the limit is {} bytes)!",
                       methodId,
                       m_clientId,
                       callId,
                       argsSz,
                       IPCCallT<MAX_CALL_SZ>::MAX_ARGS_SZ);
}

void IClientIPC::run(std::function<void()> &&task)
{
    if (m_loop) {
        m_loop->invoke(std::move(task));
    } else {
        task();
    }
}

void IClientIPC::readData()
{
    auto &t = *m_transport;
    auto *directory = t.servers[0].space;

    std::vector<uint8_t> buffer(std::max(Transport::Space::RESULT_RING_SZ, Transport::Space::EVENT_RING_SZ));
    uint64_t seenRemovals = m_evListeners->removals.load();
    auto lastTimeoutCheck = std::chrono::steady_clock::now();
    auto lastData = lastTimeoutCheck - std::chrono::hours(1);
    unsigned spinStep = 0;
    detail::IdleSpin idleSpin;

    const auto forEachAttached = [&t](auto &&fn) {
        const uint32_t attached = t.attached.load();
        for (uint16_t slot = 0; slot < MAX_SERVERS; ++slot) {
            if (attached & (1u << slot)) {
                fn(t.servers[slot]);
            }
        }
    };

    while (m_isActive) {
        // A server started or stopped.
        if (sharedAtomic(directory->topologyEpoch).load() != t.seenEpoch.load()) {
            refreshServers();
        }

        // A listener was removed: the servers need not send its event any more.
        if (const uint64_t removals = m_evListeners->removals.load(); removals != seenRemovals) {
            seenRemovals = removals;
            std::lock_guard<std::mutex> lock(m_evListeners->mtx);
            publishEventMask();
        }

        bool got = false;
        uint64_t lost = 0;
        forEachAttached([&](Transport::Server &server) {
            auto &channel = *server.channel;
            if (const uint32_t sz = channel.results.readAll(buffer.data())) {
                got = true;
                // The server kept results that did not fit: there is room for them now.
                auto waiting = sharedAtomic(channel.resultWriterWaiting);
                if (waiting.load() != 0 && waiting.exchange(0) != 0) {
                    notifySignal(server.signal.get());
                }
                takeResults(buffer.data(), sz);
            }
            // The counter of lost events is read before the events: an event was lost when the queue
            // was full of earlier ones, and those are all taken now, before the loss is reported.
            const uint64_t dropped = sharedAtomic(channel.droppedEvents).load();
            if (const uint32_t sz = channel.events.readAll(buffer.data())) {
                got = true;
                takeEvents(buffer.data(), sz);
            }
            if (dropped != server.seenDropped) {
                lost += dropped > server.seenDropped ? dropped - server.seenDropped : 0;
                server.seenDropped = dropped;
            }
        });
        if (lost != 0 || (t.unreportedDrops != 0 && t.hasDropHandler.load(std::memory_order_relaxed))) {
            reportDroppedEvents(lost);
        }

        // Calls that wait in the client: the results just taken made room, or the server read on.
        if (t.backlogCount.load(std::memory_order_relaxed) != 0) {
            std::lock_guard<std::mutex> lock(t.backlogMtx);
            flushBacklog();
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - lastTimeoutCheck >= TIMEOUT_CHECK_PERIOD) {
            lastTimeoutCheck = now;
            failTimedOutCalls();
        }

        if (got) {
            lastData = now;
            spinStep = 0;
            continue;
        }
        if (!m_isActive) {
            continue;
        }

        // Stay awake for a moment after the last data (see detail::IdleSpin).
        if (idleSpin.stayAwake(now, lastData, t.idleSpinUs.load(std::memory_order_relaxed))) {
            detail::IdleSpin::pause(spinStep++);
            continue;
        }
        // A call was just sent: its result is on its way (see setResultSpin()).
        if (t.expecting.load(std::memory_order_relaxed)) {
            t.expecting.store(false, std::memory_order_relaxed);
            t.expectUntilNs = steadyNs() + t.resultSpinUs.load(std::memory_order_relaxed) * 1000;
        }
        if (t.expectUntilNs != 0 && steadyNs() < t.expectUntilNs) {
            detail::IdleSpin::pause(spinStep++);
            continue;
        }
        t.expectUntilNs = 0;

        lastTimeoutCheck = now;
        auto wait = failTimedOutCalls();
        if (t.backlogCount.load(std::memory_order_relaxed) != 0) {
            wait = std::min(wait, std::chrono::duration_cast<std::chrono::milliseconds>(BACKLOG_POLL_PERIOD));
        }

        // Nothing to read: sleep until a server signals. The flag is set first and the rings
        // are looked at once more after it, so what is written in between is not missed: its
        // writer sees the flag (and signals), or this check sees its data.
        forEachAttached([](Transport::Server &server) { sharedAtomic(server.channel->clientSleeping).store(1); });
        t.readerSleeping.store(true);

        bool idle = sharedAtomic(directory->topologyEpoch).load() == t.seenEpoch.load()
                    && !t.expecting.load();
        forEachAttached([&idle](Transport::Server &server) {
            idle = idle && server.channel->results.empty() && server.channel->events.empty()
                   && sharedAtomic(server.channel->droppedEvents).load() == server.seenDropped;
        });

        if (idle && m_isActive) {
            if (t.wake && t.wake->isValid()) {
                const auto asleep = std::chrono::steady_clock::now();
                const bool notified = t.wake->wait(wait);
                idleSpin.slept(std::chrono::steady_clock::now() - asleep, notified);
            } else {
                std::this_thread::sleep_for(IDLE_POLL_PAUSE);
            }
        }

        t.readerSleeping.store(false);
        forEachAttached([](Transport::Server &server) { sharedAtomic(server.channel->clientSleeping).store(0); });
    }

    // Nobody sends the waiting calls any more. Those with a callback are failed below; a call
    // made from now on is refused (m_isActive is checked with backlogMtx held).
    {
        std::lock_guard<std::mutex> lock(t.backlogMtx);
        size_t lost = 0;
        for (const auto &waiting : t.backlog) {
            lost += waiting.hasCallback ? 0 : 1;
        }
        if (lost != 0) {
            std::cerr << "[IClientIPC] " << lost << " call(s) without a result to [" << m_serviceName
                      << "] were not sent: the client disconnected while they waited" << std::endl;
        }
        t.backlog.clear();
        t.backlogBytes = 0;
        t.backlogCount.store(0);
    }
    failPendingCalls();
}

void IClientIPC::reportDroppedEvents(uint64_t lost)
{
    auto &t = *m_transport;
    t.droppedEvents += lost;
    t.unreportedDrops += lost;
    t.unloggedDrops += lost;

    const auto now = std::chrono::steady_clock::now();
    if (t.unloggedDrops != 0 && now - t.lastDropLog >= DROP_LOG_PERIOD) {
        std::cerr << "[IClientIPC] " << t.unloggedDrops << " event(s) of [" << m_serviceName
                  << "] did not reach this client: it does not read them fast enough (clientId: " << m_clientId << ")"
                  << std::endl;
        t.unloggedDrops = 0;
        t.lastDropLog = now;
    }

    std::shared_ptr<std::function<void(uint64_t)>> handler;
    {
        std::lock_guard<std::mutex> lock(t.dropMtx);
        handler = t.onDropped;
    }
    if (handler) {
        run([handler, count = t.unreportedDrops]() { (*handler)(count); });
        t.unreportedDrops = 0;
    }
}

void IClientIPC::takeResults(uint8_t *data, uint32_t sz)
{
    auto &t = *m_transport;

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    for (uint32_t i = 0; i + RESULT_HEAD_SZ <= sz;) {
        const auto callId = readAt<uint64_t>(data, i);
        const auto generation = readAt<uint16_t>(data, i + 8);
        const auto resultSz = readAt<uint32_t>(data, i + 10);
        i += RESULT_HEAD_SZ;
        if (resultSz > sz - i) {
            break;
        }
        uint8_t *result = data + i;
        i += resultSz;

        if (generation != m_generation) {
            continue; // for the previous owner of this channel
        }

        PendingCall call;
        {
            std::lock_guard<std::mutex> lock(t.pendingMtx);
            auto itr = t.pending.find(callId);
            if (itr == t.pending.end()) {
                // The call timed out here while the server was still working on it.
                std::cerr << "[IClientIPC] result dropped, the client no longer waits for it: clientId: "
                          << m_clientId << ", callId: " << callId << std::endl;
                continue;
            }
            call = std::move(itr->second);
            t.pending.erase(itr);
            if (t.pending.empty()) {
                // Nothing is on its way any more (a call made from now on sets the flag again).
                t.expectUntilNs = 0;
            }
            t.results.fetch_add(1, std::memory_order_relaxed);
            if (call.sent) {
                --t.inFlight;
            }
        }

        if (m_loop) {
            // Runs later on the loop: the reader's buffer is reused by then.
            auto copy = std::make_shared<uint8_t[]>(resultSz ? resultSz : 1u);
            std::memcpy(copy.get(), result, resultSz);
            m_loop->invoke([fn = std::move(call.onData), copy, resultSz]() { fn(copy.get(), resultSz); });
        } else {
            call.onData(result, resultSz);
        }
    }
#pragma clang diagnostic pop
}

void IClientIPC::takeEvents(const uint8_t *data, uint32_t sz)
{
    std::vector<std::shared_ptr<EventInfo>> targets;

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    for (uint32_t i = 0; i + EVENT_HEAD_SZ <= sz;) {
        const auto eventId = readAt<uint16_t>(data, i);
        const auto eventSz = readAt<uint32_t>(data, i + 2);
        i += EVENT_HEAD_SZ;
        if (eventSz > sz - i) {
            break;
        }
        const uint8_t *event = data + i;
        i += eventSz;
        m_transport->events.fetch_add(1, std::memory_order_relaxed);

        targets.clear();
        {
            std::lock_guard<std::mutex> lock(m_evListeners->mtx);
            for (auto &listener : m_evListeners->items) {
                if (listener->event_id == eventId) {
                    targets.push_back(listener);
                }
            }
        }
        if (targets.empty()) {
            continue;
        }

        if (m_loop) {
            auto copy = std::make_shared<uint8_t[]>(eventSz ? eventSz : 1u);
            std::memcpy(copy.get(), event, eventSz);
            m_loop->invoke([listeners = std::move(targets), copy, eventSz]() {
                for (auto &listener : listeners) {
                    if (listener->active) { // removed while this delivery was queued
                        listener->event_fn(copy.get(), eventSz);
                    }
                }
            });
            targets = {};
        } else {
            for (auto &listener : targets) {
                if (listener->active) {
                    listener->event_fn(event, eventSz);
                }
            }
        }
    }
#pragma clang diagnostic pop
}

std::chrono::milliseconds IClientIPC::failTimedOutCalls()
{
    auto &t = *m_transport;
    auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(IDLE_WAIT);

    std::vector<std::pair<uint64_t, PendingCall>> expired;
    {
        std::lock_guard<std::mutex> lock(t.pendingMtx);
        const auto now = std::chrono::steady_clock::now();
        for (auto itr = t.pending.begin(); itr != t.pending.end();) {
            if (itr->second.deadline <= now) {
                if (itr->second.sent) {
                    --t.inFlight;
                }
                expired.emplace_back(itr->first, std::move(itr->second));
                itr = t.pending.erase(itr);
                continue;
            }
            // Wake up in time for the next deadline.
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(itr->second.deadline - now);
            wait = std::min(wait, std::max(left, std::chrono::milliseconds(1)));
            ++itr;
        }
    }

    t.timeouts += expired.size();
    for (auto &[callId, call] : expired) {
        auto error = std::format("IPC timeout ({} ms), methodId: {}, clientId: {}, callId: {}",
                                 call.timeoutMs,
                                 call.methodId,
                                 m_clientId,
                                 callId);
        std::cerr << error << std::endl;
        run([fn = std::move(call.onFail), msg = std::move(error)]() { fn(IPCError::Timeout, msg); });
    }

    return wait;
}

void IClientIPC::failPendingCalls()
{
    std::unordered_map<uint64_t, PendingCall> pending;
    {
        std::lock_guard<std::mutex> lock(m_transport->pendingMtx);
        pending.swap(m_transport->pending);
        m_transport->inFlight = 0;
        m_transport->accepting = false; // a call made from now on is refused, not left without an end
    }

    // Results that still come find no waiting call and are dropped.
    for (auto &[callId, call] : pending) {
        auto error = std::format("IPC client disconnected before the result arrived, methodId: {}, clientId: {}, "
                                 "callId: {}",
                                 call.methodId,
                                 m_clientId,
                                 callId);
        std::cerr << error << std::endl;
        run([fn = std::move(call.onFail), msg = std::move(error)]() { fn(IPCError::TransportFailure, msg); });
    }
}

void IClientIPC::readConnectionData()
{
    m_isTrackingConnection = true;
    m_transport->connectionThread = std::thread([this]() {
        auto &t = *m_transport;
        while (m_isTrackingConnection) {
            refreshServers();

            std::unique_lock<std::mutex> lock(t.connectionMtx);
            t.connectionCv.wait_for(lock, TOPOLOGY_POLL_PERIOD, [this]() { return !m_isTrackingConnection; });
        }
    });
}

} // namespace psi::ipc::client
