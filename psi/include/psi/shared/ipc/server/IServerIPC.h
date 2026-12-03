#pragma once

#include <iostream>
#include <map>

#include "IServerIPCBase.h"

#include "psi/comm/SafeCaller.h"
#include "psi/shared/ipc/IPCCall.h"
#include "psi/thread/ILoop.h"
#include "psi/tools/Tools.h"

#include "MemberFnWrapper.h"

namespace psi::ipc::server {

template <typename T>
using FnServiceMap = std::map<uint16_t, MemberFnWrapper<T>>;

template <typename T>
class IServerIPC : public IServerIPCBase
{
public:
    IServerIPC(const std::string &name, std::shared_ptr<thread::ILoop> loop)
        : IServerIPCBase(name)
        , m_loop(loop)
        , m_guard(this)
    {
    }

    virtual ~IServerIPC() override = default;

    virtual T &server() = 0;
    virtual FnServiceMap<T> generateFnMap() = 0;

    /// @copydoc IServerIPCBase::run
    void run(std::chrono::microseconds pollInterval = std::chrono::milliseconds(100))
    {
        m_fnServiceMap = server().generateFnMap();
        static_cast<IServerIPCBase*>(this)->run(pollInterval);
    }

private:
    void onReadCallMemory(uint8_t *queue, uint32_t queueSz) override
    {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
        for (uint32_t i = 0; i < queueSz;) {
            if (i + IPCCall::HEAD_SZ > queueSz) {
                break;
            }
            IPCCallT<IPCConfig::User_CallSpace::CALL_SZ> ipcCall;
            ipcCall.deserialize(queue, i);
            i += IPCCall::HEAD_SZ;

            if (i + sizeof(uint16_t) > queueSz) {
                break;
            }
            uint16_t callSz;
            std::memcpy(&callSz, queue + i, sizeof(uint16_t));
            i += sizeof(uint16_t);

            if (i + callSz > queueSz) {
                break;
            }
            if (auto fnItr = m_fnServiceMap.find(ipcCall.m_method_id); fnItr != m_fnServiceMap.end()) {
                // The map is fixed once run() starts: refer to the wrapper instead of copying it
                // (with the std::function inside) for every call.
                const MemberFnWrapper<T> *fn = &fnItr->second;
                const uint16_t clientId = ipcCall.m_client_id;
                const uint64_t callId = ipcCall.m_call_id;
                const uint16_t cbIndex = ipcCall.m_cb_index;
                if (m_loop) {
                    // Runs later on the loop: copy the arguments (one allocation for data + count).
                    auto callData = std::make_shared<uint8_t[]>(callSz);
                    std::memcpy(callData.get(), queue + i, callSz);
                    m_loop->invoke(m_guard.invoke([this, fn, data = std::move(callData), clientId, callId, cbIndex]() {
                        (*fn)(server(), data.get(), m_guard.invoke([this, clientId, callId, cbIndex](auto... args) {
                            this->onCallback(clientId, callId, cbIndex, args...);
                        }));
                    }));
                } else {
                    // Synchronous: the arguments are deserialized before this returns, so they are
                    // read in place from the queue.
                    (*fn)(server(), queue + i, m_guard.invoke([this, clientId, callId, cbIndex](auto... args) {
                        this->onCallback(clientId, callId, cbIndex, args...);
                    }));
                }
            } else {
                std::cerr << "Unsupported method: " << tools::to_hex_string(ipcCall.m_method_id) << std::endl;
            }

            i += callSz;
        }
#pragma clang diagnostic pop
    }

private:
    FnServiceMap<T> m_fnServiceMap;
    std::shared_ptr<thread::ILoop> m_loop;
    comm::SafeCaller m_guard;
};

} // namespace psi::ipc::server
