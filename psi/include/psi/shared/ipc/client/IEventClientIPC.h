#pragma once

#include "psi/shared/ipc/IPCEvent.h"
#include "psi/shared/ipc/client/IClientIPC.hpp"

namespace psi::ipc::client {

template <uint16_t EventId, typename... Args>
class IEventClientIPC : public IPCEvent<EventId, Args...>
{
public:
    using Interface = IPCEvent<EventId, Args...>;
    using OnEventUpdateFn = typename Interface::OnEventUpdateFn;
    struct Listener;
    using WeakSubscription = std::weak_ptr<Listener>;
    using ListenersList = std::list<WeakSubscription>;

    ///
    /// Listener will automatically unsubscribe from event if it is destroyed.
    ///
    /// Like comm::Event listeners, it holds only weak references: a subscription may outlive both
    /// the client and this event object, and then its destruction touches neither.
    ///
    struct Listener final : std::enable_shared_from_this<Listener>, comm::Subscribable {
        using Identifier = typename ListenersList::iterator;

        Listener(std::weak_ptr<IClientIPC::EventListeners> registry,
                 std::weak_ptr<ListenersList> holder,
                 uint64_t listenerId)
            : m_registry(std::move(registry))
            , m_holder(std::move(holder))
            , m_listenerId(listenerId)
        {
        }

        ~Listener() override
        {
            // Only this listener: the client's other listeners and its event slot stay.
            if (auto registry = m_registry.lock()) {
                registry->remove(m_listenerId);
            }
            if (auto holder = m_holder.lock()) {
                holder->erase(m_identifier);
            }
        }

    private:
        std::weak_ptr<IClientIPC::EventListeners> m_registry;
        std::weak_ptr<ListenersList> m_holder;
        Identifier m_identifier;
        uint64_t m_listenerId;

        friend class IEventClientIPC<EventId, Args...>;
    };

    IEventClientIPC(IClientIPC &cl)
        : m_client(cl)
        , m_listeners(std::make_shared<ListenersList>())
    {
    }

public: /// IPCEvent implementation
    comm::Subscription subscribe(OnEventUpdateFn &&fn) override
    {
        std::function<void(Args...)> f = std::forward<OnEventUpdateFn>(fn);
        auto listenerId = m_client.subscribeToEventUpdates<Args...>(Interface::s_event_id, f);

        if (!listenerId.has_value()) {
            return nullptr;
        }

        auto listener = std::make_shared<Listener>(m_client.m_evListeners, m_listeners, listenerId.value());
        m_listeners->emplace_front(listener);
        listener->m_identifier = m_listeners->begin();
        return std::dynamic_pointer_cast<comm::Subscribable>(listener);
    }

private:
    IClientIPC &m_client;
    std::shared_ptr<ListenersList> m_listeners;
};

} // namespace psi::ipc::client
