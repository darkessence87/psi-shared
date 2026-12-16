
#pragma once

#include <optional>

#include "IServerIPC.h"
#include "psi/comm/Subscription.h"
#include "psi/shared/ipc/IPCEvent.h"

namespace psi::ipc::server {

template <uint16_t EventId, typename... Args>
class IEventServerIPC : public IPCEvent<EventId, Args...>
{
    using Interface = IPCEvent<EventId, Args...>;

public:
    IEventServerIPC(IServerIPCBase &s)
        : server(s)
    {
    }

public: /// IPCEvent implementation
    comm::Subscription subscribe(Interface::OnEventUpdateFn &&) override
    {
        return nullptr;
    }

public:
    /// @return false if the event was not sent: it is bigger than the configuration allows (logged).
    bool notify(Args... args)
    {
        return server.notifyEvent(Interface::s_event_id, args...);
    }

private:
    IServerIPCBase &server;
};

} // namespace psi::ipc::server
