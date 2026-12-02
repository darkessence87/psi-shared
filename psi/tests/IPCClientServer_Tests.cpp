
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
            .WithArgContains(1, "call arguments are too big (3033)");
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

    ASSERT_TRUE(client.isServerAvailableAttribute().value());
}

TEST(IPCClientServer_Tests, server_unavailable_detected_after_destruction)
{
    auto server = std::make_unique<TestServer>();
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

// EventSpace has a fixed number of client slots (16 by default). A destroyed client must give its
// slot back, otherwise clients after the 16th never receive events (and on Linux the leak even
// survives the process, as the shared memory is never removed).
TEST(IPCClientServer_Tests, more_clients_than_event_slots_over_time_all_receive_events)
{
    TestServer server;
    server.run();

    constexpr int CLIENTS = 3 * psi::ipc::IPCConfig::User_EventSpace::CLIENTS_SIZE;

    // Clients that never subscribe still take an event slot in their constructor.
    for (int i = 0; i < CLIENTS; ++i) {
        TestClient client;
        client.connect();
    }

    TestClient client;
    client.connect();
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
