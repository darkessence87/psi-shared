// Several servers and many clients on one service: each client has a channel of its own, each
// server a slot of its own.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

#include "IPCClientServer_Tests.h"

using namespace psi::test;

namespace {
template <typename Pred>
bool waitFor(Pred pred, int timeoutMs = 3000)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!pred()) {
        if (std::chrono::steady_clock::now() > end) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

/// Counts the calls it serves instead of printing them.
class CountingServer : public TestServer
{
public:
    ~CountingServer() override
    {
        stop(); // before the members the handlers use are destroyed
    }

    explicit CountingServer(const std::string &service)
        : TestServer(nullptr, service)
    {
    }

    void call_NoArgs_VoidCb(VoidCb cb) override
    {
        ++calls;
        cb.success();
    }

    std::atomic<int> calls {0};
};

/// Makes @p n calls and waits for all results. @return how many succeeded.
int callAndWait(TestClient &client, int n)
{
    std::atomic<int> succeeded {0};
    std::atomic<int> answered {0};
    for (int i = 0; i < n; ++i) {
        client.call_NoArgs_VoidCb(ITest::VoidCb([&](uint16_t err, std::string) {
            if (err == psi::ipc::IPCError::None) {
                ++succeeded;
            }
            ++answered;
        }));
    }
    waitFor([&] { return answered.load() == n; }, 15000);
    return succeeded.load();
}
} // namespace

TEST(IPCScaling_Tests, servers_of_one_service_take_slots_of_their_own)
{
    const std::string service = "ScalingSlots";
    auto first = std::make_unique<CountingServer>(service);
    CountingServer second(service);
    EXPECT_EQ(first->slot().value(), uint16_t(0));
    EXPECT_EQ(second.slot().value(), uint16_t(1));

    // A slot given back is taken by the next server.
    first.reset();
    CountingServer third(service);
    EXPECT_EQ(third.slot().value(), uint16_t(0));
}

TEST(IPCScaling_Tests, server_without_a_free_slot_does_not_serve)
{
    const std::string service = "ScalingNoSlot";
    std::vector<std::unique_ptr<CountingServer>> servers;
    for (uint16_t i = 0; i < psi::ipc::MAX_SERVERS; ++i) {
        servers.push_back(std::make_unique<CountingServer>(service));
        EXPECT_TRUE(servers.back()->slot().has_value());
    }

    CountingServer extra(service);
    EXPECT_FALSE(extra.slot().has_value());
    extra.run();              // does nothing
    extra.notify_VoidEvent(); // does nothing
}

TEST(IPCScaling_Tests, calls_are_spread_over_all_servers)
{
    const std::string service = "ScalingSpread";
    CountingServer a(service);
    CountingServer b(service);
    CountingServer c(service);
    a.run();
    b.run();
    c.run();

    TestClient client(service);
    ASSERT_TRUE(client.connect());

    constexpr int CALLS = 600;
    EXPECT_EQ(callAndWait(client, CALLS), CALLS);

    EXPECT_EQ(a.calls + b.calls + c.calls, CALLS);
    EXPECT_EQ(a.calls.load(), CALLS / 3);
    EXPECT_EQ(b.calls.load(), CALLS / 3);
    EXPECT_EQ(c.calls.load(), CALLS / 3);
}

TEST(IPCScaling_Tests, server_started_later_gets_its_share)
{
    const std::string service = "ScalingLate";
    CountingServer a(service);
    a.run();

    TestClient client(service);
    ASSERT_TRUE(client.connect());
    EXPECT_EQ(callAndWait(client, 50), 50);
    EXPECT_EQ(a.calls.load(), 50);

    CountingServer b(service);
    b.run();

    // The connected client is told about the new server; nothing has to be restarted.
    EXPECT_TRUE(waitFor([&] {
        EXPECT_EQ(callAndWait(client, 10), 10);
        return b.calls.load() > 0;
    }));
}

TEST(IPCScaling_Tests, stopped_server_gets_no_more_calls)
{
    const std::string service = "ScalingStop";
    CountingServer a(service);
    auto b = std::make_unique<CountingServer>(service);
    a.run();
    b->run();

    TestClient client(service);
    ASSERT_TRUE(client.connect());
    EXPECT_EQ(callAndWait(client, 100), 100);
    EXPECT_TRUE(b->calls.load() > 0);

    b.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the client is told at once

    const int before = a.calls.load();
    EXPECT_EQ(callAndWait(client, 100), 100);
    EXPECT_EQ(a.calls.load() - before, 100);
    EXPECT_TRUE(client.isServerAvailableAttribute().value());
}

TEST(IPCScaling_Tests, service_is_available_while_any_server_runs)
{
    const std::string service = "ScalingAvailable";
    auto a = std::make_unique<CountingServer>(service);
    auto b = std::make_unique<CountingServer>(service);
    a->run();
    b->run();

    TestClient client(service); // not connected: availability is tracked anyway
    EXPECT_TRUE(client.isServerAvailableAttribute().value());

    a.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    EXPECT_TRUE(client.isServerAvailableAttribute().value());

    b.reset();
    EXPECT_TRUE(waitFor([&] { return !client.isServerAvailableAttribute().value(); }));

    CountingServer c(service);
    c.run();
    EXPECT_TRUE(waitFor([&] { return client.isServerAvailableAttribute().value(); }));
}

TEST(IPCScaling_Tests, events_of_every_server_reach_the_client)
{
    const std::string service = "ScalingEvents";
    CountingServer a(service);
    CountingServer b(service);

    TestClient client(service);
    ASSERT_TRUE(client.connect());
    std::atomic<int> received {0};
    auto sub = client.voidEvent().subscribe([&received]() { ++received; });

    a.notify_VoidEvent();
    b.notify_VoidEvent();
    b.notify_VoidEvent();
    EXPECT_TRUE(waitFor([&] { return received.load() == 3; }));
}

TEST(IPCScaling_Tests, client_gets_only_the_events_it_listens_to)
{
    const std::string service = "ScalingEventMask";
    CountingServer server(service);

    // Its callback blocks the reader, so whatever is written for this client stays in its ring.
    TestClient client(service);
    ASSERT_TRUE(client.connect());
    std::mutex mtx;
    std::condition_variable cv;
    bool release = false;
    std::atomic<int> received {0};
    auto sub = client.voidEvent().subscribe([&] {
        ++received;
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait(lock, [&] { return release; });
    });
    server.notify_VoidEvent();
    ASSERT_TRUE(waitFor([&] { return received.load() == 1; }));

    // Far more events without a listener than the ring could hold: none of them is written,
    // so none is counted as dropped.
    const std::vector<uint64_t> payload(50, 7);
    for (int i = 0; i < 2000; ++i) {
        server.notify_VectorEvent(payload);
    }
    EXPECT_EQ(server.droppedEvents(), uint64_t(0));

    {
        std::lock_guard<std::mutex> lock(mtx);
        release = true;
    }
    cv.notify_all();
    client.disconnect(); // the callback is done with mtx and cv before they go
}

TEST(IPCScaling_Tests, slow_subscriber_loses_events_and_never_blocks_the_server)
{
    const std::string service = "ScalingEventDrop";
    CountingServer server(service);

    TestClient slow(service);
    ASSERT_TRUE(slow.connect());
    std::mutex mtx;
    std::condition_variable cv;
    bool release = false;
    std::atomic<int> slowReceived {0};
    auto slowSub = slow.voidEvent().subscribe([&] {
        if (++slowReceived == 1) {
            std::unique_lock<std::mutex> lock(mtx);
            cv.wait(lock, [&] { return release; });
        }
    });

    TestClient fast(service);
    ASSERT_TRUE(fast.connect());
    std::atomic<int> fastReceived {0};
    auto fastSub = fast.voidEvent().subscribe([&] { ++fastReceived; });

    // More events than the slow client's ring holds while its reader is stuck in the callback.
    const int EVENTS = static_cast<int>(psi::ipc::IPCChannelSpace::EVENT_RING_SZ / psi::ipc::EVENT_HEAD_SZ) + 5000;
    for (int i = 0; i < EVENTS; ++i) {
        server.notify_VoidEvent();
        if (i % 1000 == 999) {
            // the fast client keeps up; only the slow one may lose events
            ASSERT_TRUE(waitFor([&] { return fastReceived.load() == i + 1; }));
        }
    }
    EXPECT_TRUE(waitFor([&] { return fastReceived.load() == EVENTS; }));
    EXPECT_TRUE(server.droppedEvents() >= uint64_t(4000));

    {
        std::lock_guard<std::mutex> lock(mtx);
        release = true;
    }
    cv.notify_all();

    // The slow client gets everything that was not dropped.
    EXPECT_TRUE(waitFor([&] { return uint64_t(slowReceived.load()) + server.droppedEvents() == uint64_t(EVENTS); }));
    slow.disconnect(); // the callback is done with mtx and cv before they go
}

namespace {
/// Answers call_VectorStringCb with ~400 bytes.
class BigResultServer : public TestServer
{
public:
    ~BigResultServer() override
    {
        stop(); // before the members the handlers use are destroyed
    }

    explicit BigResultServer(const std::string &service)
        : TestServer(nullptr, service)
    {
    }

    void call_VectorStringCb(VectorStringCb cb) override
    {
        cb.success({std::string(100, 'a'), std::string(100, 'b'), std::string(100, 'c'), std::string(100, 'd')});
    }
};
} // namespace

TEST(IPCScaling_Tests, results_that_do_not_fit_into_the_ring_are_kept_and_delivered)
{
    const std::string service = "ScalingResults";
    BigResultServer server(service);
    server.run();

    TestClient client(service);
    ASSERT_TRUE(client.connect());

    // 600 results of ~400 bytes are far more than the 64 KB results ring, and the client does
    // not read: its reader is stuck in the first callback until all calls were answered.
    constexpr int CALLS = 600;
    std::mutex mtx;
    std::condition_variable cv;
    bool release = false;
    std::atomic<int> answered {0};
    std::atomic<int> wrong {0};
    for (int i = 0; i < CALLS; ++i) {
        client.call_VectorStringCb(ITest::VectorStringCb([&](uint16_t err, std::string, std::vector<std::string> v) {
            if (err != psi::ipc::IPCError::None || v.size() != 4 || v[3] != std::string(100, 'd')) {
                ++wrong;
            }
            if (++answered == 1) {
                std::unique_lock<std::mutex> lock(mtx);
                cv.wait(lock, [&] { return release; });
            }
        }));
    }
    ASSERT_TRUE(waitFor([&] { return answered.load() == 1; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(200)); // the server answers the rest meanwhile

    {
        std::lock_guard<std::mutex> lock(mtx);
        release = true;
    }
    cv.notify_all();

    EXPECT_TRUE(waitFor([&] { return answered.load() == CALLS; }, 10000));
    EXPECT_EQ(wrong.load(), 0);
    client.disconnect(); // the callbacks are done with mtx and cv before they go
}

TEST(IPCScaling_Tests, client_without_a_free_channel_cannot_connect)
{
    const std::string service = "ScalingChannels";
    CountingServer server(service);
    server.run();

    std::vector<std::unique_ptr<TestClient>> clients;
    for (uint16_t i = 0; i < psi::ipc::IPCChannelSpace::CHANNELS_SIZE; ++i) {
        clients.push_back(std::make_unique<TestClient>(service));
        EXPECT_TRUE(clients.back()->connect());
    }

    {
        TestClient extra(service);
        EXPECT_FALSE(extra.connect());
        EXPECT_TRUE(extra.isServerAvailableAttribute().value()); // it still sees the server
        EXPECT_TRUE(extra.voidEvent().subscribe([] {}) == nullptr);

        int calls = 0;
        std::string message;
        extra.call_NoArgs_VoidCb(ITest::VoidCb([&](uint16_t err, std::string msg) {
            ++calls;
            EXPECT_EQ(err, uint16_t(psi::ipc::IPCError::TransportFailure));
            message = std::move(msg);
        }));
        EXPECT_EQ(calls, 1);
        EXPECT_CONTAINS(message, std::string("no channel"));
    }

    // A channel given back is taken by the next client, and every client still works.
    clients.pop_back();
    TestClient next(service);
    EXPECT_TRUE(next.connect());
    EXPECT_EQ(callAndWait(next, 10), 10);
    EXPECT_EQ(callAndWait(*clients.front(), 10), 10);
}

// Many clients call at the same time from their own threads; every call is answered once.
TEST(IPCScaling_Tests, many_clients_and_servers_at_once_lose_nothing)
{
    const std::string service = "ScalingLoad";
    CountingServer a(service);
    CountingServer b(service);
    a.run();
    b.run();

    constexpr int CLIENTS = 8;
    constexpr int CALLS = 2000;
    std::atomic<int> succeeded {0};
    std::vector<std::thread> threads;
    for (int c = 0; c < CLIENTS; ++c) {
        threads.emplace_back([&] {
            TestClient client(service);
            if (!client.connect()) {
                return;
            }
            for (int done = 0; done < CALLS; done += 100) { // at most 100 in flight
                succeeded += callAndWait(client, 100);
            }
        });
    }
    for (auto &thread : threads) {
        thread.join();
    }

    EXPECT_EQ(succeeded.load(), CLIENTS * CALLS);
    EXPECT_EQ(a.calls + b.calls, CLIENTS * CALLS);
    EXPECT_TRUE(a.calls.load() > 0);
    EXPECT_TRUE(b.calls.load() > 0);
}
