#pragma once

#include <atomic>
#include <bitset>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "psi/shared/ipc/SignalNames.h"
#include "psi/shared/ipc/protocol/Serializer.h"
#include "psi/shared/ipc/space/CallSpace.h"
#include "psi/shared/ipc/space/CallbackSpace.h"
#include "psi/shared/ipc/space/EventSpace.h"

#include "psi/shared/i_sm_managers.h"
#include "psi/shared/ipc/SignalPtr.h"

#include "psi/shared/ipc_config.h"

namespace psi::ipc::server {

class IServerIPCBase
{
    template <typename C>
    using ServiceMemoryPtr = std::shared_ptr<i_typed_sm_manager<C>>;

    using CallMemoryPtr = ServiceMemoryPtr<IPCConfig::User_CallSpace>;
    using CbMemoryPtr = ServiceMemoryPtr<IPCConfig::User_CallbackSpace>;
    using EvMemoryPtr = ServiceMemoryPtr<IPCConfig::User_EventSpace>;

public:
    IServerIPCBase(const std::string &serviceName)
        : m_serviceName(serviceName)
        , m_callMemory(allocateMemory<IPCConfig::User_CallSpace>(serviceName))
        , m_cbMemory(allocateMemory<IPCConfig::User_CallbackSpace>(serviceName))
        , m_evMemory(allocateMemory<IPCConfig::User_EventSpace>(serviceName))
        , m_callSignal(makeSignal(signal_name::call(serviceName)))
        , m_evSignals(IPCConfig::User_EventSpace::CLIENTS_SIZE)
    {
    }
    virtual ~IServerIPCBase();

    /**
     * @brief Start the server thread.
     *
     * The thread sleeps until a client signals that it pushed a call, so calls are picked up
     * at once and an idle server costs no CPU.  @p pollInterval is only a fallback: the longest
     * the thread sleeps without a signal (e.g. for clients that do not signal).
     */
    void run(std::chrono::microseconds pollInterval = std::chrono::milliseconds(100));

protected:
    virtual void onReadCallMemory(uint8_t *, uint32_t) = 0;
    void onCallback(uint16_t clientId,
                    uint64_t callId,
                    std::optional<uint16_t> cbIndex,
                    const uint8_t *cbData,
                    uint16_t cbLen);

    template <typename... Args>
    void notifyEvent(uint16_t event_id, Args... args)
    {
        constexpr size_t DATA_SIZE = IPCConfig::User_EventSpace::EVENT_SZ;
        constexpr uint16_t CLIENTS_SIZE = IPCConfig::User_EventSpace::CLIENTS_SIZE;
        uint8_t data[DATA_SIZE] = {};
        const auto n = serializer::serializeType(data, args...);

        std::bitset<CLIENTS_SIZE> receivers;
        auto mem = m_evMemory->getSharedMemory();
        mem->lock();
        auto *space = mem->read();
        if (space->push(event_id, data, n)) {
            for (uint16_t clientId = 0; clientId < CLIENTS_SIZE; ++clientId) {
                receivers.set(clientId, space->isClientRegistered(clientId));
            }
        }
        mem->unlock();

        for (uint16_t clientId = 0; clientId < CLIENTS_SIZE; ++clientId) {
            if (receivers.test(clientId)) {
                wakeEventClient(clientId);
            }
        }
    }

private:
    template <typename C>
    std::shared_ptr<i_sm_object<C>> get_sm_object(const std::shared_ptr<i_sm_manager> &base)
    {
        auto typed = std::dynamic_pointer_cast<i_typed_sm_manager<C>>(base);
        return typed ? typed->getSharedMemory() : nullptr;
    }

    template <typename C>
    ServiceMemoryPtr<C> allocateMemory(const std::string &name)
    {
        auto mgr = i_sm_managers::create<C>(name);

        if (mgr->isShared()) {
            mgr->loadFromShared();
            auto mem = get_sm_object<C>(mgr);
            mem->lock();
            mem->read()->setAvailable(true);
            mem->unlock();
            std::cout << "[IServerIPCBase] Initialized service [" << mgr->name() << "] for all connected clients"
                      << std::endl;
        } else {
            auto space = std::make_unique<C>();
            space->setAvailable(true);
            mgr->loadToShared(space.get(), sizeof(C));
            std::cout << "[IServerIPCBase] Created service [" << mgr->name() << "]" << std::endl;
        }

        return std::dynamic_pointer_cast<i_typed_sm_manager<C>>(mgr);
    }

    template <typename C>
    void freeMemory(ServiceMemoryPtr<C> mgr)
    {
        if (!mgr) {
            std::cout << "[IServerIPCBase] service is not created" << std::endl;
            return;
        }

        auto mem = get_sm_object<C>(mgr);
        mem->lock();
        auto obj = mem->read();
        obj->setAvailable(false);
        mem->unlock();

        std::cout << "[IServerIPCBase] Destroyed service [" << mgr->name() << "]" << std::endl;
    }

    void readMemory();

    /// @brief Wake the client waiting for a call result (callback) written to CallbackSpace.
    void wakeCallbackClient(uint16_t clientId);

    /// @brief Wake the client whose EventSpace ring just received an event.
    void wakeEventClient(uint16_t eventClientId);

private:
    std::atomic<bool> m_isActive = false;
    std::thread m_serverThread;

    const std::string m_serviceName;
    CallMemoryPtr m_callMemory;
    CbMemoryPtr m_cbMemory;
    EvMemoryPtr m_evMemory;

    /// @brief Set by clients after pushing a call; the server thread sleeps on it.
    SignalPtr m_callSignal;

    /// @brief Opened on first use; guarded by m_signalsMtx (callbacks may come from several loop threads).
    std::mutex m_signalsMtx;
    std::map<uint16_t, SignalPtr> m_cbSignals;
    std::vector<SignalPtr> m_evSignals;

private:
    template <uint16_t EventId, typename... Args>
    friend class IEventServerIPC;
};

} // namespace psi::ipc::server
