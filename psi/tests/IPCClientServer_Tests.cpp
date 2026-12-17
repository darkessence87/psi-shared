
#include <condition_variable>
#include <mutex>
#include <string>
#include <vector>

#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

#include "IPCClientServer_Tests.h"

#include "psi/thread/ThreadPool.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <time.h>
#endif

using namespace psi::test;

namespace {
// CPU time (user + kernel) this process has used so far, in ms.
double processCpuMs()
{
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    const auto ticks = [](const FILETIME &ft) {
        return (static_cast<unsigned long long>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    };
    return static_cast<double>(ticks(kernel) + ticks(user)) / 10000.0; // 100 ns units
#else
    timespec ts {};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) / 1e6;
#endif
}
} // namespace

TEST(IPCClientServer_Tests, no_callbacks)
{
    run_test_ClientServer([](TestClient &client, TestServer &) {
        client.call_NoArgs_NoCb();
        client.call_Args_NoCb(17.7424624, true, "call_Args_NoCb", -13);
        client.string_callArgs(159.16524165421, true, "", 16);
        client.vector_callArgs();
    });
}

TEST(IPCClientServer_Tests, callbacks_call_NoArgs_VoidCb)
{
    auto test_fn = MockedFn<ITest::VoidCb::OnCallbackFn>::create();

    run_test_ClientServer([test_fn](TestClient &client, TestServer &) {
        EXPECT_CALL(test_fn, 1);
        client.call_NoArgs_VoidCb(test_fn->fn());
    });
}

TEST(IPCClientServer_Tests, callbacks_call_NoArgs_ComplexCb)
{
    auto test_fn = MockedFn<ITest::ComplexCb::OnCallbackFn>::create();

    run_test_ClientServer([test_fn](TestClient &client, TestServer &) {
        EXPECT_CALL(test_fn, 1)
            .WithArgs(0, "", 10.7, {'a', 'b', 'c'}, true, {"a", "bb", "ccc"}, "callback_call_NoArgs_ComplexCb", -10);
        client.call_NoArgs_ComplexCb(test_fn->fn());
    });
}

TEST(IPCClientServer_Tests, callbacks_call_Args_VoidCb)
{
    auto test_fn = MockedFn<ITest::VoidCb::OnCallbackFn>::create();

    run_test_ClientServer([test_fn](TestClient &client, TestServer &) {
        uint8_t arg0 = 'd';
        std::string arg1 = "call_Args_VoidCb";
        std::vector<uint64_t> arg2 = {123, 234, 345};

        EXPECT_CALL(test_fn, 1);
        client.call_Args_VoidCb(arg0, arg1, arg2, test_fn->fn());
    });
}

TEST(IPCClientServer_Tests, callbacks_call_Args_ComplexCb)
{
    auto test_fn = MockedFn<ITest::ComplexCb::OnCallbackFn>::create();

    run_test_ClientServer([test_fn](TestClient &client, TestServer &) {
        std::vector<std::string> arg0 = {"a", "b", "cc"};
        std::vector<bool> arg1 = {true, false, true};
        std::string arg2 = "call_Args_ComplexCb";
        uint64_t arg3 = 13;

        EXPECT_CALL(test_fn, 1)
            .WithArgs(0, "", 10.7, {'a', 'b', 'c'}, true, {"a", "bb", "ccc"}, "callback_call_Args_ComplexCb", -10);
        client.call_Args_ComplexCb(arg0, arg1, arg2, arg3, test_fn->fn());
    });
}

TEST(IPCClientServer_Tests, callbacks_call_VectorCb)
{
    auto test_fn = MockedFn<ITest::VectorCb::OnCallbackFn>::create();

    run_test_ClientServer([test_fn](TestClient &client, TestServer &) {
        EXPECT_CALL(test_fn, 1).WithArgs(0, "", {1, 2, 3, 4});
        client.call_VectorCb(test_fn->fn());
    });
}

TEST(IPCClientServer_Tests, callbacks_call_VectorStringCb)
{
    auto test_fn = MockedFn<ITest::VectorStringCb::OnCallbackFn>::create();

    run_test_ClientServer([test_fn](TestClient &client, TestServer &) {
        EXPECT_CALL(test_fn, 1).WithArgs(0, "", {"a", "bb", "ccc", "dddd"});
        client.call_VectorStringCb(test_fn->fn());
    });
}

TEST(IPCClientServer_Tests, callbacks_call_BigArgs)
{
    auto test_fn = MockedFn<ITest::VoidCb::OnCallbackFn>::create();

    run_test_ClientServer([test_fn](TestClient &client, TestServer &) {
        uint8_t arg0 = 'd';
        std::string arg1(3000, 'a');
        std::vector<uint64_t> arg2 = {123, 234, 345};

        EXPECT_CALL(test_fn, 1)
            // 1 + (8 + 3000) + (8 + 3 * 8): the vector counts with its elements
            .WithArgContains(1, "call arguments are too big (3041 bytes");
        client.call_Args_VoidCb(arg0, arg1, arg2, test_fn->fn());
    });
}

TEST(IPCClientServer_Tests, events_voidEvent)
{
    auto on_event_fn = MockedFn<ITest::VoidEv::OnEventUpdateFn>::create();

    run_test_ClientServer([on_event_fn](TestClient &client, TestServer &server) {
        auto sub = client.voidEvent().subscribe(on_event_fn->fn());
        EXPECT_CALL(on_event_fn, 1);
        server.notify_VoidEvent();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    });
}

TEST(IPCClientServer_Tests, events_complexEvent)
{
    auto on_event_fn = MockedFn<ITest::ComplexEv::OnEventUpdateFn>::create();

    run_test_ClientServer([on_event_fn](TestClient &client, TestServer &server) {
        auto sub = client.complexEvent().subscribe(on_event_fn->fn());
        EXPECT_CALL(on_event_fn, 1).WithArgs(10.7, true, "complex_event", -13);
        server.notify_ComplexEvent(10.7, true, "complex_event", -13);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    });
}

TEST(IPCClientServer_Tests, events_vectorEvent)
{
    auto on_event_fn = MockedFn<ITest::VectorEv::OnEventUpdateFn>::create();

    run_test_ClientServer([on_event_fn](TestClient &client, TestServer &server) {
        auto sub = client.vectorEvent().subscribe(on_event_fn->fn());
        EXPECT_CALL(on_event_fn, 1).WithArgs({123, 234, 345, 456, 567});
        server.notify_VectorEvent({123, 234, 345, 456, 567});
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    });
}

TEST(IPCClientServer_Tests, events_vectorStringEvent)
{
    auto on_event_fn = MockedFn<ITest::VectorStringEv::OnEventUpdateFn>::create();

    run_test_ClientServer([on_event_fn](TestClient &client, TestServer &server) {
        auto sub = client.vectorStringEvent().subscribe(on_event_fn->fn());
        EXPECT_CALL(on_event_fn, 1).WithArgs({"a", "bb", "cccc"});
        server.notify_VectorStringEvent({"a", "bb", "cccc"});
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    });
}

TEST(IPCClientServer_Tests, server_available_when_running)
{
    TestServer server;
    TestClient client;

    // A server that was only created does not answer calls yet.
    EXPECT_FALSE(client.isServerAvailableAttribute().value());

    server.run();
    for (int i = 0; i < 2000 && !client.isServerAvailableAttribute().value(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(client.isServerAvailableAttribute().value());
}

TEST(IPCClientServer_Tests, server_unavailable_detected_after_destruction)
{
    auto server = std::make_unique<TestServer>();
    server->run();
    TestClient client;

    ASSERT_TRUE(client.isServerAvailableAttribute().value());

    std::mutex mtx;
    std::condition_variable cv;
    bool detectedFalse = false;

    auto sub = client.isServerAvailableAttribute().subscribe([&](bool, bool newVal) {
        if (!newVal) {
            std::lock_guard<std::mutex> lk(mtx);
            detectedFalse = true;
            cv.notify_one();
        }
    });

    server.reset();

    std::unique_lock<std::mutex> lk(mtx);
    const bool detected = cv.wait_for(lk, std::chrono::seconds(2), [&]() { return detectedFalse; });

    ASSERT_TRUE(detected);
    ASSERT_FALSE(client.isServerAvailableAttribute().value());
}

// A client with a permanent event subscription and nothing to read must not spin: its event
// reader used to busy-poll shared memory (wait_for with an already-true predicate never waits),
// one full core per client process (ChannelOS node gateway, 2026-12-01).
TEST(IPCClientServer_Tests, idle_subscribed_client_does_not_spin)
{
    auto on_event_fn = MockedFn<ITest::VoidEv::OnEventUpdateFn>::create();

    run_test_ClientServer([on_event_fn](TestClient &client, TestServer &) {
        auto sub = client.voidEvent().subscribe(on_event_fn->fn());
        std::this_thread::sleep_for(std::chrono::milliseconds(50)); // settle

        constexpr double WALL_MS = 300.0;
        const double cpu0 = processCpuMs();
        std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(WALL_MS)));
        const double used = processCpuMs() - cpu0;

        // a spinning reader alone burns >= WALL_MS; client + server polling with pauses stay far below
        std::cout << "process used " << used << " ms CPU in " << WALL_MS << " ms idle" << std::endl;
        EXPECT_TRUE(used < WALL_MS / 2);
    });
}

// An event that arrives while the reader is in its idle pause is still delivered.
TEST(IPCClientServer_Tests, event_after_idle_pause_is_delivered)
{
    auto on_event_fn = MockedFn<ITest::VoidEv::OnEventUpdateFn>::create();

    run_test_ClientServer([on_event_fn](TestClient &client, TestServer &server) {
        auto sub = client.voidEvent().subscribe(on_event_fn->fn());
        std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the reader is pausing by now
        EXPECT_CALL(on_event_fn, 1);
        server.notify_VoidEvent();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    });
}

namespace {
template <typename Pred>
bool waitFor(Pred pred, int timeoutMs = 2000)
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
} // namespace

// A service has a fixed number of client channels (32 by default). A destroyed client must give
// its channel back, otherwise the clients after the 32nd cannot connect (and on Linux the leak
// even survives the process, as the shared memory is never removed).
TEST(IPCClientServer_Tests, more_clients_than_channels_over_time_all_connect_and_receive_events)
{
    TestServer server;
    server.run();

    constexpr int CLIENTS = 3 * psi::ipc::IPCChannelSpace::CHANNELS_SIZE;

    // Every client takes a channel in its constructor.
    for (int i = 0; i < CLIENTS; ++i) {
        TestClient client;
        EXPECT_TRUE(client.connect());
    }

    TestClient client;
    EXPECT_TRUE(client.connect());
    std::atomic<int> received {0};
    auto sub = client.voidEvent().subscribe([&received]() { ++received; });
    EXPECT_TRUE(sub != nullptr);
    server.notify_VoidEvent();
    EXPECT_TRUE(waitFor([&received]() { return received.load() == 1; }));
}

// Destroying one subscription removes only that listener: other listeners of the same client keep
// receiving events, and the removed one is not called any more.
TEST(IPCClientServer_Tests, unsubscribing_one_listener_keeps_the_others)
{
    run_test_ClientServer([](TestClient &client, TestServer &server) {
        std::atomic<int> received1 {0};
        std::atomic<int> received2 {0};
        auto sub1 = client.voidEvent().subscribe([&received1]() { ++received1; });
        auto sub2 = client.voidEvent().subscribe([&received2]() { ++received2; });

        server.notify_VoidEvent();
        EXPECT_TRUE(waitFor([&]() { return received1.load() == 1 && received2.load() == 1; }));

        sub1.reset();
        server.notify_VoidEvent();
        EXPECT_TRUE(waitFor([&]() { return received2.load() == 2; }));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EXPECT_EQ(received1.load(), 1);

        // a new subscription after an unsubscribe still works
        std::atomic<int> received3 {0};
        auto sub3 = client.voidEvent().subscribe([&received3]() { ++received3; });
        server.notify_VoidEvent();
        EXPECT_TRUE(waitFor([&]() { return received3.load() == 1 && received2.load() == 3; }));
    });
}

// A server running its handlers on a thread pool executes calls concurrently. Each call must get
// its own arguments and its own result (the per-method wrapper is shared by all of them).
TEST(IPCClientServer_Tests, concurrent_calls_on_server_loop_keep_their_own_arguments)
{
    auto pool = std::make_shared<psi::thread::ThreadPool>(uint8_t(4));
    pool->run();

    TestServer server(pool);
    server.run();

    constexpr int CLIENTS = 4;
    constexpr int CALLS = 200;
    std::atomic<int> mismatches {0};
    std::atomic<int> voidCallbacks {0};
    std::vector<std::thread> threads;
    for (int c = 0; c < CLIENTS; ++c) {
        threads.emplace_back([c, &mismatches, &voidCallbacks]() {
            TestClient client;
            client.connect();
            const std::string tag = "client" + std::to_string(c) + "_with_a_heap_allocated_tag";
            for (int i = 0; i < CALLS; ++i) {
                // returning method with arguments
                const auto result = client.string_callArgs(1.5L, true, tag, static_cast<uint16_t>(i));
                if (result != tag + ":" + std::to_string(i)) {
                    ++mismatches;
                }
                // void method with arguments and a callback
                client.call_Args_VoidCb(uint8_t(c), tag, {1, 2, 3}, ITest::VoidCb([&voidCallbacks](uint16_t, std::string) {
                    ++voidCallbacks;
                }));
            }
            waitFor([&voidCallbacks]() { return voidCallbacks.load() >= CLIENTS * CALLS; }, 10000);
        });
    }
    for (auto &t : threads) {
        t.join();
    }

    EXPECT_EQ(mismatches.load(), 0);
    EXPECT_EQ(voidCallbacks.load(), CLIENTS * CALLS);

    pool->interrupt();
}

// A subscription may outlive its client (e.g. a member declared before the client, or a client
// reset first). Destroying it then must not touch the destroyed client or event object: the
// listener used to reach both through plain references (ASan: heap-use-after-free).
TEST(IPCClientServer_Tests, subscription_outliving_its_client_is_safe)
{
    TestServer server;
    server.run();

    std::atomic<int> received {0};
    psi::comm::Subscription sub;
    auto client = std::make_unique<TestClient>();
    client->connect();
    sub = client->voidEvent().subscribe([&received]() { ++received; });
    EXPECT_TRUE(sub != nullptr);

    server.notify_VoidEvent();
    EXPECT_TRUE(waitFor([&received]() { return received.load() == 1; }));

    client.reset(); // the client (and its events) go first
    sub.reset();    // then the subscription

    // a new client still works afterwards
    TestClient client2;
    client2.connect();
    std::atomic<int> received2 {0};
    auto sub2 = client2.voidEvent().subscribe([&received2]() { ++received2; });
    server.notify_VoidEvent();
    EXPECT_TRUE(waitFor([&received2]() { return received2.load() == 1; }));
}

namespace {
/// Answers CMD_7 (call_VectorCb) only after a delay.
class SlowServer : public TestServer
{
public:
    ~SlowServer() override
    {
        stop(); // before the members the handlers use are destroyed
    }

    explicit SlowServer(std::chrono::milliseconds delay)
        : m_delay(delay)
    {
    }

    void call_VectorCb(VectorCb cb) override
    {
        std::this_thread::sleep_for(m_delay);
        TestServer::call_VectorCb(cb);
    }

private:
    std::chrono::milliseconds m_delay;
};
} // namespace

TEST(IPCClientServer_Tests, late_response_of_timed_out_call_does_not_reach_the_next_call)
{
    SlowServer server(std::chrono::milliseconds(400));
    TestClient client;
    server.run();
    client.connect();

    // Call A times out on the client while the server is still working on it.
    std::atomic<int> aCalls = 0;
    std::atomic<uint16_t> aError = 0;
    client.call_with_timeout(ITest::CMD_7,
                             ITest::VectorCb([&](uint16_t err, std::string, std::vector<uint64_t>) {
                                 aError = err;
                                 ++aCalls;
                             }),
                             50);
    for (int i = 0; i < 100 && aCalls == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(aCalls.load(), 1);
    EXPECT_EQ(aError.load(), uint16_t(psi::ipc::IPCError::Timeout));

    // Call B takes the freed callback slot; A's late answer must not be delivered to it.
    std::mutex mtx;
    std::condition_variable cv;
    int bCalls = 0;
    uint16_t bError = 0;
    std::vector<std::string> bResult;
    client.call_VectorStringCb(ITest::VectorStringCb([&](uint16_t err, std::string, std::vector<std::string> v) {
        std::lock_guard<std::mutex> lock(mtx);
        bError = err;
        bResult = std::move(v);
        ++bCalls;
        cv.notify_all();
    }));

    std::unique_lock<std::mutex> lock(mtx);
    cv.wait_for(lock, std::chrono::seconds(3), [&] { return bCalls > 0; });
    EXPECT_EQ(bCalls, 1);
    EXPECT_EQ(bError, uint16_t(0));
    EXPECT_EQ(bResult, std::vector<std::string> {"a", "bb", "ccc", "dddd"});
}

namespace {
/// A service of its own for every client without a server: what such a client sends stays queued
/// for good, so the next test must not find it. (Memory is taken only for what is really written.)
std::string lonelyService()
{
    static std::atomic<int> s_counter {0};
    return "LonelyService" + std::to_string(++s_counter);
}

/// A client of a service without a server, starting from an empty queue: what it sends stays queued.
class LonelyClient : public psi::ipc::client::IClientIPC
{
public:
    LonelyClient()
        : psi::ipc::client::IClientIPC(lonelyService(), nullptr)
    {
    }

    void big_call(const std::string &payload)
    {
        INVOKE_SERVER_FN(ITest::CMD_4, 0.0, true, payload, int8_t(0));
    }

    void empty_call()
    {
        INVOKE_SERVER_FN(ITest::CMD_1);
    }

    /// Fills the queue completely: big calls first, then the smallest call for the remainder
    /// (a call without arguments, which is as small as any call can be).
    void fill_queue()
    {
        const std::string payload(400, 'p');
        for (int i = 0; i < 2000; ++i) {
            big_call(payload);
        }
        for (int i = 0; i < 100; ++i) {
            empty_call();
        }
    }

    void cb_call(ITest::VoidCb cb, int timeoutMs)
    {
        callServer(psi::ipc::client::CallStruct<ITest::VoidCb>(ITest::CMD_2, std::move(cb)), timeoutMs);
    }

    void args_cb_call(ITest::VoidCb cb, int timeoutMs)
    {
        callServer(psi::ipc::client::CallStruct<uint8_t, std::string, std::vector<uint64_t>, ITest::VoidCb>(
                       ITest::CMD_5, uint8_t(1), std::string("x"), std::vector<uint64_t> {1}, std::move(cb)),
                   timeoutMs);
    }
};
} // namespace

TEST(IPCClientServer_Tests, call_with_full_queue_fails_at_once)
{
    LonelyClient client;
    client.setCallBacklogLimit(0, 0); // no call waits in the client
    client.connect();

    // Nobody reads the queue: fill it (64 KB by default). The calls that no longer fit are only logged.
    client.fill_queue();

    // A call with a callback is failed at once, not after its timeout...
    int calls = 0;
    uint16_t error = 0;
    std::string message;
    client.cb_call(ITest::VoidCb([&](uint16_t err, std::string msg) {
                       ++calls;
                       error = err;
                       message = std::move(msg);
                   }),
                   100);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(error, uint16_t(psi::ipc::IPCError::TransportFailure));
    EXPECT_CONTAINS(message, std::string("Call queue is full"));

    int argsCalls = 0;
    client.args_cb_call(ITest::VoidCb([&](uint16_t err, std::string) {
                            ++argsCalls;
                            EXPECT_EQ(err, uint16_t(psi::ipc::IPCError::TransportFailure));
                        }),
                        100);
    EXPECT_EQ(argsCalls, 1);

    // ...and its callback was withdrawn: no second (timeout) report later.
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(argsCalls, 1);
}

TEST(IPCClientServer_Tests, call_fails_when_no_callback_slot_is_free)
{
    LonelyClient client;
    client.setCallBacklogLimit(0, 0); // no call waits in the client
    client.connect();

    // As many calls waiting for their result as a client may have, none of them ever answered.
    for (uint16_t i = 0; i < psi::ipc::IPCConfig::User_CallbackSpace::QUEUE_SIZE; ++i) {
        client.cb_call(ITest::VoidCb([](uint16_t, std::string) {}), 60000);
    }

    int calls = 0;
    std::string message;
    client.cb_call(ITest::VoidCb([&](uint16_t err, std::string msg) {
                       ++calls;
                       EXPECT_EQ(err, uint16_t(psi::ipc::IPCError::TransportFailure));
                       message = std::move(msg);
                   }),
                   60000);
    EXPECT_EQ(calls, 1);
    EXPECT_CONTAINS(message, std::string("Not enough space for callback processing"));

    int argsCalls = 0;
    client.args_cb_call(ITest::VoidCb([&](uint16_t, std::string) { ++argsCalls; }), 60000);
    EXPECT_EQ(argsCalls, 1);
}

TEST(IPCClientServer_Tests, call_without_server_times_out)
{
    LonelyClient client;
    client.connect();

    std::mutex mtx;
    std::condition_variable cv;
    int calls = 0;
    uint16_t error = 0;
    std::string message;
    client.cb_call(ITest::VoidCb([&](uint16_t err, std::string msg) {
                       std::lock_guard<std::mutex> lock(mtx);
                       ++calls;
                       error = err;
                       message = std::move(msg);
                       cv.notify_all();
                   }),
                   50);

    std::unique_lock<std::mutex> lock(mtx);
    cv.wait_for(lock, std::chrono::seconds(2), [&] { return calls > 0; });
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(error, uint16_t(psi::ipc::IPCError::Timeout));
    EXPECT_CONTAINS(message, std::string("IPC timeout (50 ms)"));
}

namespace {
/// Rejects CMD_2 (call_NoArgs_VoidCb) with an error and a message.
class RejectingServer : public TestServer
{
public:
    ~RejectingServer() override
    {
        stop(); // before the members the handlers use are destroyed
    }

    void call_NoArgs_VoidCb(VoidCb cb) override
    {
        cb.fail(psi::ipc::IPCError::InvalidPayload, "rejected by the server");
    }
};
} // namespace

TEST(IPCClientServer_Tests, server_error_and_message_reach_the_client)
{
    RejectingServer server;
    TestClient client;
    server.run();
    client.connect();

    std::mutex mtx;
    std::condition_variable cv;
    int calls = 0;
    uint16_t error = 0;
    std::string message;
    client.call_NoArgs_VoidCb(ITest::VoidCb([&](uint16_t err, std::string msg) {
        std::lock_guard<std::mutex> lock(mtx);
        ++calls;
        error = err;
        message = std::move(msg);
        cv.notify_all();
    }));

    std::unique_lock<std::mutex> lock(mtx);
    cv.wait_for(lock, std::chrono::seconds(3), [&] { return calls > 0; });
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(error, uint16_t(psi::ipc::IPCError::InvalidPayload));
    EXPECT_EQ(message, std::string("rejected by the server"));
}

TEST(IPCClientServer_Tests, unknown_method_is_answered_with_an_error)
{
    TestServer server;
    TestClient client;
    server.run();
    client.connect();

    // CMD_B is not in the server's map: the server logs it and fails the call at once.
    std::mutex mtx;
    std::condition_variable cv;
    int calls = 0;
    uint16_t error = 0;
    client.call_with_timeout(ITest::CMD_B,
                             ITest::VoidCb([&](uint16_t err, std::string) {
                                 std::lock_guard<std::mutex> lock(mtx);
                                 ++calls;
                                 error = err;
                                 cv.notify_all();
                             }),
                             100);

    std::unique_lock<std::mutex> lock(mtx);
    cv.wait_for(lock, std::chrono::seconds(3), [&] { return calls > 0; });
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(error, uint16_t(psi::ipc::IPCError::InvalidPayload));
}

TEST(IPCClientServer_Tests, call_with_return_throws_on_failure)
{
    // INVOKE_SERVER_FN_RETURN turns a failed call into an exception.
    class ReturnClient : public psi::ipc::client::IClientIPC
    {
    public:
        ReturnClient()
            : psi::ipc::client::IClientIPC(lonelyService(), nullptr)
        {
        }

        std::string call()
        {
            return callServerWithReturn<std::string>(psi::ipc::client::CallStruct<>(ITest::CMD_A));
        }

        /// Fills this client's call queue (nobody reads it), down to the smallest call.
        void fill_queue()
        {
            const std::string payload(400, 'p');
            for (int i = 0; i < 2000; ++i) {
                INVOKE_SERVER_FN(ITest::CMD_4, 0.0, true, payload, int8_t(0));
            }
            for (int i = 0; i < 100; ++i) {
                INVOKE_SERVER_FN(ITest::CMD_1);
            }
        }
    };

    // It always waits up to 10 s for an answer, so fail it at once with a full queue instead.
    ReturnClient client;
    client.setCallBacklogLimit(0, 0); // no call waits in the client
    client.connect();
    bool thrown = false;
    client.fill_queue();
    try {
        client.call();
    } catch (const std::runtime_error &e) {
        thrown = true;
        EXPECT_CONTAINS(std::string(e.what()), std::string("Call queue is full"));
    }
    EXPECT_TRUE(thrown);
}

TEST(IPCClientServer_Tests, oversized_call_without_callback_is_not_sent)
{
    int calls = 0; // outlives the client: its pending call is failed when the client goes
    LonelyClient client;
    EXPECT_TRUE(client.connect());
    EXPECT_TRUE(client.connect()); // already connected

    // Too big for one call: rejected before it reaches the queue (only logged, there is no callback).
    client.big_call(std::string(3000, 'x'));
    // The queue still takes a normal call afterwards.
    client.cb_call(ITest::VoidCb([&](uint16_t, std::string) { ++calls; }), 60000);
    EXPECT_EQ(calls, 0); // queued, waiting for a server that never comes
}

TEST(IPCClientServer_Tests, pending_calls_fail_on_disconnect)
{
    // Used to be dropped without a word: the reader thread left before reporting them.
    int calls = 0;
    uint16_t error = 0;
    std::string message;
    {
        LonelyClient client;
        client.connect();
        client.cb_call(ITest::VoidCb([&](uint16_t err, std::string msg) {
                           ++calls;
                           error = err;
                           message = std::move(msg);
                       }),
                       60000);
        EXPECT_EQ(calls, 0);

        client.disconnect();
        EXPECT_EQ(calls, 1);
        EXPECT_EQ(error, uint16_t(psi::ipc::IPCError::TransportFailure));
        EXPECT_CONTAINS(message, std::string("IPC client disconnected before the result arrived"));
    }
    EXPECT_EQ(calls, 1); // not reported twice

    // Destroying a connected client does the same.
    int destroyedCalls = 0;
    {
        LonelyClient client;
        client.connect();
        client.cb_call(ITest::VoidCb([&](uint16_t err, std::string) {
                           ++destroyedCalls;
                           EXPECT_EQ(err, uint16_t(psi::ipc::IPCError::TransportFailure));
                       }),
                       60000);
    }
    EXPECT_EQ(destroyedCalls, 1);
}

TEST(IPCClientServer_Tests, blocked_call_with_return_throws_on_disconnect)
{
    class ReturnClient : public psi::ipc::client::IClientIPC
    {
    public:
        ReturnClient()
            : psi::ipc::client::IClientIPC(lonelyService(), nullptr)
        {
        }

        std::string call()
        {
            return callServerWithReturn<std::string>(psi::ipc::client::CallStruct<>(ITest::CMD_A));
        }
    };

    ReturnClient client;
    client.connect();

    std::string what;
    std::thread caller([&] {
        try {
            client.call(); // no server: would wait 10 s
        } catch (const std::exception &e) {
            what = e.what();
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto start = std::chrono::steady_clock::now();
    client.disconnect();
    caller.join();

    EXPECT_CONTAINS(what, std::string("IPC client disconnected before the result arrived"));
    EXPECT_TRUE(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
}

namespace {
/// Its handler of CMD_2 (call_NoArgs_VoidCb) stays in until it is released.
class GatedServer : public TestServer
{
public:
    GatedServer(std::shared_ptr<psi::thread::ILoop> loop, std::atomic<int> &started, std::atomic<int> &finished, std::atomic<bool> &release)
        : TestServer(std::move(loop))
        , m_started(started)
        , m_finished(finished)
        , m_release(release)
    {
    }

    ~GatedServer() override
    {
        stop(); // before the handlers lose this object
    }

    void call_NoArgs_VoidCb(VoidCb cb) override
    {
        ++m_started;
        while (!m_release.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        cb.success();
        ++m_finished;
    }

private:
    std::atomic<int> &m_started;
    std::atomic<int> &m_finished;
    std::atomic<bool> &m_release;
};

/// Its handler of CMD_1 (call_NoArgs_NoCb) stops the server it belongs to.
class SelfStoppingServer : public TestServer
{
public:
    SelfStoppingServer(std::shared_ptr<psi::thread::ILoop> loop, std::atomic<bool> &stopped)
        : TestServer(std::move(loop))
        , m_stopped(stopped)
    {
    }

    ~SelfStoppingServer() override
    {
        stop();
    }

    void call_NoArgs_NoCb() override
    {
        stop();
        m_stopped = true;
    }

private:
    std::atomic<bool> &m_stopped;
};
} // namespace

// The calls of a server with a loop run on the loop's threads. stop() used to wait for the server
// thread only: a call queued on the loop, or running there, went on after the destructor of the
// class with the handlers had called stop() and destroyed its members.
TEST(IPCClientServer_Tests, server_with_a_loop_is_destroyed_with_a_handler_running_and_calls_queued)
{
    auto pool = std::make_shared<psi::thread::ThreadPool>(uint8_t(1));
    pool->run();

    std::atomic<int> started {0};
    std::atomic<int> finished {0};
    std::atomic<bool> release {false};
    auto server = std::make_unique<GatedServer>(pool, started, finished, release);
    server->run();

    TestClient client;
    client.connect();

    constexpr int CALLS = 5;
    std::mutex mtx;
    int results = 0;
    int stoppedBeforeHandled = 0;
    for (int i = 0; i < CALLS; ++i) {
        client.call_NoArgs_VoidCb(ITest::VoidCb([&](uint16_t error, std::string message) {
            std::lock_guard<std::mutex> lock(mtx);
            ++results;
            if (error == uint16_t(psi::ipc::IPCError::TransportFailure)
                && message.find("The server stopped before it handled the call") != std::string::npos) {
                ++stoppedBeforeHandled;
            }
        }));
    }

    // One call is in its handler on the only thread of the pool, the others wait behind it.
    ASSERT_TRUE(waitFor([&]() { return started.load() == 1 && server->stats().callsServed == CALLS; }));

    std::thread releaser([&release]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        release = true;
    });
    server.reset(); // ~GatedServer calls stop()
    // stop() waited for the handler that was running, and none of the queued ones has started.
    EXPECT_EQ(finished.load(), 1);
    EXPECT_EQ(started.load(), 1);
    releaser.join();

    // The callers of the queued calls were answered, they do not wait for their timeout.
    EXPECT_TRUE(waitFor([&]() {
        std::lock_guard<std::mutex> lock(mtx);
        return results == CALLS;
    }));
    {
        std::lock_guard<std::mutex> lock(mtx);
        EXPECT_EQ(stoppedBeforeHandled, CALLS - 1);
    }

    // The loop gets to the queued tasks only now, with the server gone: they do nothing.
    pool->interrupt();
    EXPECT_EQ(started.load(), 1);
}

TEST(IPCClientServer_Tests, stop_does_nothing_to_the_loop_and_the_server_runs_again)
{
    auto pool = std::make_shared<psi::thread::ThreadPool>(uint8_t(2));
    pool->run();

    TestServer server(pool);
    server.run();

    TestClient client;
    client.connect();
    EXPECT_EQ(client.string_callArgs(1.5L, true, "a", 1), std::string("a:1"));

    server.stop();
    EXPECT_TRUE(pool->isRunning());

    server.run();
    ASSERT_TRUE(waitFor([&client]() { return client.isServerAvailableAttribute().value(); }));
    EXPECT_EQ(client.string_callArgs(1.5L, true, "b", 2), std::string("b:2"));

    server.stop();
    pool->interrupt();
}

TEST(IPCClientServer_Tests, handler_on_a_loop_thread_may_stop_its_server)
{
    auto pool = std::make_shared<psi::thread::ThreadPool>(uint8_t(2));
    pool->run();

    std::atomic<bool> stopped {false};
    SelfStoppingServer server(pool, stopped);
    server.run();

    TestClient client;
    client.connect();
    client.call_NoArgs_NoCb();

    EXPECT_TRUE(waitFor([&stopped]() { return stopped.load(); })); // used to be fine, must not wait for itself
    pool->interrupt();
}
