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

    /// Stops the server thread before the members it uses (the method map, the loop) are destroyed.
    /// A class derived from this one calls stop() in its own destructor: see IServerIPCBase::stop().
    virtual ~IServerIPC() override
    {
        stop();
    }

    virtual T &server() = 0;
    virtual FnServiceMap<T> generateFnMap() = 0;

    /// @copydoc IServerIPCBase::run
    void run(std::chrono::microseconds pollInterval = std::chrono::milliseconds(100))
    {
        if (isRunning()) {
            return; // the method map is in use
        }
        m_fnServiceMap = server().generateFnMap();
        static_cast<IServerIPCBase *>(this)->run(pollInterval);
    }

private:
    void onReadCallMemory(uint16_t clientId, uint8_t *queue, uint32_t queueSz) override
    {
        constexpr uint32_t RECORD_HEAD_SZ = IPCCall::RECORD_HEAD_SZ;

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
        uint64_t calls = 0;
        for (uint32_t i = 0; i + RECORD_HEAD_SZ <= queueSz;) {
            IPCCallT<IPCConfig::User_CallSpace::CALL_SZ> ipcCall;
            ipcCall.deserialize(queue, i);
            i += IPCCall::HEAD_SZ;

            uint32_t callSz;
            std::memcpy(&callSz, queue + i, sizeof(uint32_t));
            i += sizeof(uint32_t);

            if (callSz > queueSz - i) {
                break;
            }

            // The client is the one whose ring the call was read from, whatever the call says.
            const uint16_t methodId = ipcCall.m_method_id;
            const uint64_t callId = ipcCall.m_call_id;
            const uint16_t cbIndex = ipcCall.m_cb_index;
            if (m_loop) {
                // Runs later on the loop: copy the arguments.
                auto callData = std::make_shared<uint8_t[]>(callSz ? callSz : 1u);
                std::memcpy(callData.get(), queue + i, callSz);
                m_loop->invoke(m_guard.invoke([this, data = std::move(callData), callSz, methodId, clientId, callId, cbIndex]() {
                    dispatch(methodId, clientId, callId, cbIndex, data.get(), callSz);
                }));
            } else {
                // Synchronous: the arguments are deserialized before this returns, so they are
                // read in place from the queue.
                dispatch(methodId, clientId, callId, cbIndex, queue + i, callSz);
            }

            i += callSz;
            ++calls;
        }
#pragma clang diagnostic pop
        this->countCalls(calls);
    }

    /// Runs the handler of one call. What goes wrong is answered with an error, so the caller
    /// does not wait for its timeout, and never leaves this function as an exception.
    void dispatch(uint16_t methodId, uint16_t clientId, uint64_t callId, uint16_t cbIndex, const uint8_t *args, uint32_t argsSz)
    {
        const detail::OnCallbackResult reply = m_guard.invoke([this, clientId, callId, cbIndex](auto... result) {
            this->onCallback(clientId, callId, cbIndex, result...);
        });
        const auto where = [&]() {
            return "methodId: " + std::to_string(methodId) + ", clientId: " + std::to_string(clientId)
                   + ", callId: " + std::to_string(callId);
        };
        const auto fail = [&](uint16_t error, const std::string &what) {
            std::cerr << "[IServerIPC] " << what << " (" << where() << ")" << std::endl;
            detail::sendError(reply, error, what + " (" + where() + ")");
        };

        // The map is fixed once run() starts.
        const auto fnItr = m_fnServiceMap.find(methodId);
        if (fnItr == m_fnServiceMap.end()) {
            fail(IPCError::InvalidPayload, "Unsupported method: " + tools::to_hex_string(methodId));
            return;
        }

        try {
            if (!fnItr->second(server(), args, argsSz, reply)) {
                fail(IPCError::InvalidPayload,
                     "Call arguments could not be read (" + std::to_string(argsSz)
                         + " bytes): the client and the server do not agree about the method");
            }
        } catch (const std::exception &e) {
            fail(IPCError::ServerError, std::string("The server failed to handle the call: ") + e.what());
        } catch (...) {
            fail(IPCError::ServerError, "The server failed to handle the call");
        }
    }

private:
    FnServiceMap<T> m_fnServiceMap;
    std::shared_ptr<thread::ILoop> m_loop;
    comm::SafeCaller m_guard;
};

} // namespace psi::ipc::server
