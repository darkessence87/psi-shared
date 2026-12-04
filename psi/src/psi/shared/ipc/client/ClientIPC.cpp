#include "psi/shared/ipc/client/IClientIPC.hpp"
#include "psi/shared/os_lease.h"
#include "psi/shared/os_signal.h"

namespace psi::ipc::client {

namespace {
// A reader thread that found nothing in shared memory sleeps on its Signal: the server sets it
// right after writing a call result / an event for this client, so data is picked up at once and
// an idle client costs no CPU. (A condition_variable::wait_for whose predicate is already true does
// not wait at all — with a permanent event subscription the reader used to spin at 100 % of a core.)
//
// IDLE_WAIT is only the fallback: the longest sleep without a signal. It bounds how late a call
// timeout is detected and covers a server that does not signal.
constexpr auto IDLE_WAIT = std::chrono::milliseconds(100);

// Used instead when the Signal could not be created: bounded polling, as before signals existed.
constexpr auto IDLE_POLL_PAUSE = std::chrono::microseconds(500);

// Events taken from the shared ring per cross-process lock.
constexpr size_t EVENT_BATCH = 64;

void idleWait(Signal *signal, std::mutex &mtx, std::condition_variable &cv, const std::atomic<bool> &isActive)
{
    if (signal && signal->isValid()) {
        signal->wait(IDLE_WAIT);
        return;
    }

    std::unique_lock<std::mutex> pause(mtx);
    cv.wait_for(pause, IDLE_POLL_PAUSE, [&isActive]() { return !isActive; });
}
} // namespace

IClientIPC::~IClientIPC()
{
    disconnect();

    m_isTrackingConnection = false;
    m_conditionConnection.notify_one();
    if (m_connectionDataThread.joinable()) {
        m_connectionDataThread.join();
    }

    // Give the event slot back: EventSpace has a fixed number of them (and on Linux the shared
    // memory outlives the process), so a slot kept by a destroyed client is lost for good.
    if (m_evClientId.has_value()) {
        m_evMemory->lock();
        m_evMemory->read()->unregisterClient(m_evClientId.value());
        m_evMemory->unlock();
    }
    m_evLease.reset();
}

std::optional<uint16_t> IClientIPC::registerEventSlot()
{
    constexpr uint16_t SLOTS = IPCConfig::User_EventSpace::CLIENTS_SIZE;

    std::optional<uint16_t> slot;
    m_evMemory->lock();
    auto *space = m_evMemory->read();
    for (uint16_t i = 0; i < SLOTS && !slot.has_value(); ++i) {
        auto lease = ProcessLease::tryAcquire("psi.ipc." + m_serviceName + ".evslot." + std::to_string(i));
        if (!lease) {
            continue; // a live client owns it
        }
        if (space->isClientRegistered(i)) {
            std::cerr << "[IClientIPC] event slot " << i << " of [" << m_serviceName
                      << "] was left by a client that is gone; taking it over" << std::endl;
        }
        space->takeClientSlot(i);
        m_evLease = std::move(lease);
        slot = i;
    }
    m_evMemory->unlock();

    if (!slot.has_value()) {
        std::cerr << "[IClientIPC] no free event slot in [" << m_serviceName << "]: all " << SLOTS
                  << " are used by live clients; events are not delivered to this client" << std::endl;
    }
    return slot;
}

bool IClientIPC::connect()
{
    if (m_isActive) {
        return true;
    }

    m_callMemory->lock();
    auto clientId = m_callMemory->read()->generateClientId();
    m_callMemory->unlock();

    if (!clientId.has_value()) {
        return false;
    }

    m_clientId = clientId.value();

    // Per-instance name: unlink it on destruction (Linux) so names do not pile up in /dev/shm.
    m_cbSignal = makeSignal(signal_name::callback(m_serviceName, m_clientId), true);

    m_isActive = true;

    readCbData();
    readEvData();

    return true;
}

void IClientIPC::disconnect()
{
    if (!m_isActive) {
        return;
    }

    m_isActive = false;

    // Taking each mutex once orders the flag before a waiter's predicate check, so the notify
    // below cannot be missed; the signals wake readers sleeping in idleWait().
    {
        std::lock_guard<std::mutex> lock(m_mtxCbData);
    }
    m_conditionCbData.notify_all();
    if (m_cbSignal) {
        m_cbSignal->notify();
    }
    if (m_cbDataThread.joinable()) {
        m_cbDataThread.join();
    }

    {
        std::lock_guard<std::mutex> lock(m_evListeners->mtx);
        if (m_evSignal) {
            m_evSignal->notify();
        }
    }
    m_conditionEvData.notify_all();
    if (m_evDataThread.joinable()) {
        m_evDataThread.join();
    }
}

IClientIPC::IsServerAvailableAttribute::Interface &IClientIPC::isServerAvailableAttribute()
{
    return m_isServerAvailableAttribute;
}

void IClientIPC::removeEventListener(uint64_t listenerId)
{
    m_evListeners->remove(listenerId);
}

void IClientIPC::cancelCb(uint16_t cbIndex)
{
    {
        std::lock_guard<std::mutex> lock(m_mtxCbData);
        m_cbDataSubs.remove_if([cbIndex](const auto &sub) { return sub->cbIndex == cbIndex; });
    }

    m_cbMemory->lock();
    m_cbMemory->read()->clearCallback(cbIndex);
    m_cbMemory->unlock();
}

void IClientIPC::updateConnectionStatus()
{
    m_callMemory->lock();
    const bool cond1 = m_callMemory->read()->isAvailable();
    m_callMemory->unlock();

    m_cbMemory->lock();
    const bool cond2 = m_cbMemory->read()->isAvailable();
    m_cbMemory->unlock();

    m_evMemory->lock();
    const bool cond3 = m_evMemory->read()->isAvailable();
    m_evMemory->unlock();

    const bool newStatus = cond1 && cond2 && cond3;
    if (newStatus != m_isServerAvailableAttribute.value()) {
        m_isServerAvailableAttribute.setValue(bool(newStatus));
    }
}

void IClientIPC::readCbData()
{
    m_cbDataThread = std::thread([this]() {
        while (m_isActive) {
            std::unique_lock<std::mutex> lock(m_mtxCbData);
            m_conditionCbData.wait(lock, [this]() { return !m_cbDataSubs.empty() || !m_isActive; });

            if (m_cbDataSubs.empty()) {
                continue;
            }

            // One pass over all pending calls under a single cross-process lock (taken lazily, only
            // if some call still waits for its result) instead of one lock per pending call: with
            // N calls in flight that was N kernel-mutex round trips per pass, and a pass follows
            // every arriving result.
            const auto now = std::chrono::high_resolution_clock::now();
            std::vector<std::function<void()>> callbacks;
            IPCConfig::User_CallbackSpace *cbSpace = nullptr;
            for (auto itr = m_cbDataSubs.begin(); itr != m_cbDataSubs.end();) {
                auto *sub = itr->get();

                if (!cbSpace) {
                    m_cbMemory->lock();
                    cbSpace = m_cbMemory->read();
                }

                if (sub->timeout < now) {
                    // Free the slot: the server's late result for this call is then refused.
                    cbSpace->clearCallback(sub->cbIndex);
                    auto error_msg = std::format("IPC timeout ({} ms), {}", sub->timeoutMs, sub->callInfo);
                    std::cerr << error_msg << std::endl;
                    callbacks.emplace_back([fn = std::move(sub->onFail), msg = std::move(error_msg)]() {
                        fn(IPCError::Timeout, msg);
                    });
                    itr = m_cbDataSubs.erase(itr);
                    continue;
                }

                std::shared_ptr<uint8_t[]> cb_data;
                if (cbSpace->isCallbackAvailable(sub->cbIndex)) {
                    if (auto cb_view = cbSpace->popCallback(sub->cbIndex); cb_view.has_value()) {
                        cb_data.reset(new uint8_t[cb_view->sz]);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
                        std::memcpy(cb_data.get(), cb_view->data, cb_view->sz);
#pragma clang diagnostic pop
                    }
                }

                if (cb_data) {
                    callbacks.emplace_back([fn = std::move(sub->onData), cb_data]() { fn(cb_data.get()); });
                    itr = m_cbDataSubs.erase(itr);
                } else {
                    ++itr;
                }
            }
            if (cbSpace) {
                m_cbMemory->unlock();
            }

            lock.unlock();

            const bool idle = callbacks.empty();
            for (auto &cb : callbacks) {
                if (m_loop) {
                    m_loop->invoke([cb_ = std::move(cb)]() { cb_(); });
                } else {
                    cb();
                }
            }

            // Calls are pending but no result has arrived yet: sleep until the server signals a
            // result (or disconnect()), instead of polling. A result written between the pass
            // above and this wait leaves the signal set, so it is not missed.
            if (idle && m_isActive) {
                idleWait(m_cbSignal.get(), m_mtxCbData, m_conditionCbData, m_isActive);
            }
        }

        failPendingCalls();
    });
}

void IClientIPC::failPendingCalls()
{
    std::list<std::unique_ptr<CallbackInfo>> pending;
    {
        std::lock_guard<std::mutex> lock(m_mtxCbData);
        pending.swap(m_cbDataSubs);
    }
    if (pending.empty()) {
        return;
    }

    // Their slots are freed, so results that still come are refused by the server side.
    m_cbMemory->lock();
    auto *cbSpace = m_cbMemory->read();
    for (const auto &sub : pending) {
        cbSpace->clearCallback(sub->cbIndex);
    }
    m_cbMemory->unlock();

    for (auto &sub : pending) {
        auto error_msg = std::format("IPC client disconnected before the result arrived, {}", sub->callInfo);
        std::cerr << error_msg << std::endl;
        auto task = [fn = std::move(sub->onFail), msg = std::move(error_msg)]() { fn(IPCError::TransportFailure, msg); };
        if (m_loop) {
            m_loop->invoke(std::move(task));
        } else {
            task();
        }
    }
}

void IClientIPC::readEvData()
{
    m_evDataThread = std::thread([this]() {
        struct PendingEvent {
            uint16_t event_id = 0;
            uint16_t sz = 0;
            std::array<uint8_t, MAX_EVENT_SZ> data;
        };
        std::vector<PendingEvent> batch;
        batch.reserve(EVENT_BATCH);

        while (m_isActive) {
            Signal *evSignal = nullptr;
            {
                // No listener yet: sleep until one subscribes (subscribeToEventUpdates notifies)
                // or disconnect(). With listeners this predicate is true and the call returns at
                // once (the signal wait below does the waiting).
                std::unique_lock<std::mutex> lock(m_evListeners->mtx);
                m_conditionEvData.wait_for(lock, std::chrono::milliseconds(100), [this]() {
                    return (!m_evListeners->items.empty() && m_evClientId.has_value()) || !m_isActive;
                });
                evSignal = m_evSignal.get(); // never replaced once created
            }

            if (!m_isActive || !m_evClientId.has_value()) {
                continue;
            }

            bool popped = false;
            std::vector<std::function<void()>> tasks;
            for (;;) {
                // Drain the ring in batches: one cross-process lock per batch instead of one per
                // event. The batch is bounded so the server's notifyEvent() is never held up long.
                batch.clear();
                m_evMemory->lock();
                auto *evSpace = m_evMemory->read();
                while (batch.size() < EVENT_BATCH) {
                    auto event_view = evSpace->pop(m_evClientId.value());
                    if (!event_view) {
                        break;
                    }
                    auto &ev = batch.emplace_back();
                    ev.event_id = event_view->event_id;
                    ev.sz = event_view->sz;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
                    std::memcpy(ev.data.data(), event_view->data, event_view->sz);
#pragma clang diagnostic pop
                }
                m_evMemory->unlock();

                if (batch.empty()) {
                    break;
                }
                popped = true;

                // Match listeners for the whole batch under one lock.
                std::lock_guard<std::mutex> lock(m_evListeners->mtx);
                for (auto &ev : batch) {
                    std::vector<std::shared_ptr<EventInfo>> targets;
                    for (auto &lsn : m_evListeners->items) {
                        if (lsn->event_id == ev.event_id) {
                            targets.push_back(lsn);
                        }
                    }

                    if (targets.empty()) {
                        continue;
                    }

                    tasks.emplace_back([listeners = std::move(targets), local = ev.data, sz = ev.sz]() mutable {
                        for (auto &lsn : listeners) {
                            if (lsn->active) { // removed while this delivery was queued
                                lsn->event_fn(local.data(), sz);
                            }
                        }
                    });
                }

                if (batch.size() < EVENT_BATCH) {
                    break; // the ring was emptied
                }
            }

            for (auto &t : tasks) {
                if (m_loop) {
                    m_loop->invoke(std::move(t));
                } else {
                    t();
                }
            }

            // The ring was empty: sleep until the server signals a new event (or disconnect()).
            // Without this wait the thread spins (the wait_for above returns at once while there
            // are listeners).
            if (!popped && m_isActive) {
                idleWait(evSignal, m_evListeners->mtx, m_conditionEvData, m_isActive);
            }
        }
    });
}

void IClientIPC::readConnectionData()
{
    updateConnectionStatus();

    m_isTrackingConnection = true;
    m_connectionDataThread = std::thread([this]() {
        while (m_isTrackingConnection) {
            updateConnectionStatus();

            std::unique_lock<std::mutex> lock(m_mtxConnection);
            m_conditionConnection.wait_for(lock, std::chrono::seconds(1), [this]() {
                return !m_isTrackingConnection;
            });
        }

        m_isServerAvailableAttribute.setValue(false);
    });
}

} // namespace psi::ipc::client
