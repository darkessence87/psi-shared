#include "psi/shared/ipc/server/IServerIPCBase.h"
#include "psi/shared/os_signal.h"

#include <algorithm>

namespace psi::ipc::server {

namespace {
// Clients come and go (call client ids only grow); drop the cached handles of past clients
// instead of keeping one per client ever served.
constexpr size_t MAX_CACHED_CB_SIGNALS = 64;
} // namespace

IServerIPCBase::~IServerIPCBase()
{
    m_isActive = false;
    m_callSignal->notify(); // wake the server thread so it sees m_isActive at once
    if (m_serverThread.joinable()) {
        m_serverThread.join();
    }

    freeMemory(m_callMemory);
    freeMemory(m_cbMemory);
    freeMemory(m_evMemory);
}

void IServerIPCBase::run(std::chrono::microseconds pollInterval)
{
    m_isActive = true;

    const auto timeout = std::max(std::chrono::milliseconds(1),
                                  std::chrono::duration_cast<std::chrono::milliseconds>(pollInterval));

    m_serverThread = std::thread([this, timeout]() {
        while (m_isActive) {
            readMemory();
            if (!m_isActive) {
                break;
            }
            // readMemory() took everything that was queued; a call pushed after that sets the
            // signal, so this returns at once instead of after a sleep.
            m_callSignal->wait(timeout);
        }
    });
}

void IServerIPCBase::readMemory()
{
    if (!m_callMemory->getSharedMemory()->read()->isDataAvailable()) {
        return;
    }

    auto mem = m_callMemory->getSharedMemory();
    mem->lock();

    auto obj = mem->read();
    uint32_t dataSz = 0;
    const uint8_t *data = obj->pop(dataSz);
    if (!data || dataSz == 0) {
        mem->unlock();
        return;
    }

    auto buffer = std::unique_ptr<uint8_t[]>(new uint8_t[dataSz]);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage-in-libc-call"
    std::memcpy(buffer.get(), data, dataSz);
#pragma clang diagnostic pop

    obj->clear();
    mem->unlock();

    onReadCallMemory(buffer.get(), dataSz);
}

void IServerIPCBase::onCallback(uint16_t clientId,
                                uint64_t callId,
                                std::optional<uint16_t> cbIndex,
                                const uint8_t *cbData,
                                uint16_t cbLen)
{
    if (!cbIndex.has_value()) {
        return;
    }

    auto mem = m_cbMemory->getSharedMemory();
    mem->lock();
    const bool stored = mem->read()->updateCallback(cbIndex.value(), clientId, callId, cbData, cbLen);
    mem->unlock();

    if (!stored) {
        // The client stopped waiting (timeout) and may have reused the slot for another call.
        std::cerr << "[IServerIPCBase] result dropped, the client no longer waits for it: clientId: " << clientId
                  << ", callId: " << callId << ", cbIndex: " << cbIndex.value() << std::endl;
        return;
    }

    wakeCallbackClient(clientId);
}

void IServerIPCBase::wakeCallbackClient(uint16_t clientId)
{
    std::lock_guard<std::mutex> lock(m_signalsMtx);

    auto itr = m_cbSignals.find(clientId);
    if (itr == m_cbSignals.end()) {
        if (m_cbSignals.size() >= MAX_CACHED_CB_SIGNALS) {
            m_cbSignals.clear();
        }
        itr = m_cbSignals.emplace(clientId, makeSignal(signal_name::callback(m_serviceName, clientId)))
                  .first;
    }
    itr->second->notify();
}

void IServerIPCBase::wakeEventClient(uint16_t eventClientId)
{
    std::lock_guard<std::mutex> lock(m_signalsMtx);

    if (eventClientId >= m_evSignals.size()) {
        return;
    }

    auto &signal = m_evSignals[eventClientId];
    if (!signal) {
        signal = makeSignal(signal_name::event(m_serviceName, eventClientId));
    }
    signal->notify();
}

} // namespace psi::ipc::server
