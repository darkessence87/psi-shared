// The size limits of this build's IPC configuration: the largest call, result and event pass
// intact, and one byte more is refused cleanly. Built twice: for the default configuration
// (in PSI_TEST_Shared) and for the 32 KB one (PSI_TEST_Shared_32K).

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

#include "IPCClientServer_Tests.h"

#include "psi/shared/ipc/Limits.h"
#include "psi/shared/ipc/Maintenance.h"
#include "psi/shared/ipc/Namespace.h"

using namespace psi::test;

namespace {
constexpr size_t MAX_ARGS = psi::ipc::IPCCallT<psi::ipc::IPCConfig::User_CallSpace::CALL_SZ>::MAX_ARGS_SZ;
constexpr size_t MAX_RESULT = psi::ipc::IPCConfig::User_CallbackSpace::DATA_SIZE;
constexpr size_t MAX_EVENT = psi::ipc::IPCConfig::User_EventSpace::EVENT_SZ;

// What the serializer adds: a string and a vector each carry an 8-byte length.
constexpr size_t LENGTH = 8;
// A result starts with an error code and the size of its payload.
constexpr size_t RESULT_HEAD = psi::ipc::IPCCallback<>::RESULT_HEAD;

/// A service of its own per test and configuration.
std::string service(const std::string &test)
{
    return "Limits" + std::to_string(MAX_RESULT) + test;
}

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

/// A text whose content depends on its length, so a truncated or shifted copy differs.
std::string text(size_t length)
{
    std::string result(length, ' ');
    for (size_t i = 0; i < length; ++i) {
        result[i] = static_cast<char>('a' + (i * 7 + length) % 26);
    }
    return result;
}

/// Remembers what it was called with and answers with results of a chosen size.
class LimitsServer : public TestServer
{
public:
    ~LimitsServer() override
    {
        stop(); // before the members the handlers use are destroyed
    }

    explicit LimitsServer(const std::string &serviceName)
        : TestServer(nullptr, serviceName)
    {
    }

    void call_Args_VoidCb(uint8_t, std::string text_, std::vector<uint64_t> numbers, VoidCb cb) override
    {
        {
            std::lock_guard<std::mutex> lock(mtx);
            receivedText = std::move(text_);
            receivedNumbers = std::move(numbers);
        }
        cb.success();
    }

    void call_VectorStringCb(VectorStringCb cb) override
    {
        cb.success({text(resultLength)});
    }

    std::string string_callArgs(long double, bool, std::string, uint16_t) override
    {
        return text(resultLength);
    }

    bool notifyText(const std::string &value)
    {
        return m_vector_string_event.notify({value});
    }

    bool notifyStrings(const std::vector<std::string> &values)
    {
        return m_vector_string_event.notify(values);
    }

    std::mutex mtx;
    std::string receivedText;
    std::vector<uint64_t> receivedNumbers;
    std::atomic<size_t> resultLength {0};
};

struct Reply {
    std::mutex mtx;
    std::condition_variable cv;
    int calls = 0;
    uint16_t error = 0;
    std::string message;
    std::vector<std::string> value;

    bool wait()
    {
        std::unique_lock<std::mutex> lock(mtx);
        return cv.wait_for(lock, std::chrono::seconds(5), [this] { return calls > 0; });
    }

    ITest::VoidCb voidCb()
    {
        return ITest::VoidCb([this](uint16_t err, std::string msg) { set(err, std::move(msg), {}); });
    }

    ITest::VectorStringCb stringsCb()
    {
        return ITest::VectorStringCb([this](uint16_t err, std::string msg, std::vector<std::string> v) {
            set(err, std::move(msg), std::move(v));
        });
    }

private:
    void set(uint16_t err, std::string msg, std::vector<std::string> v)
    {
        std::lock_guard<std::mutex> lock(mtx);
        ++calls;
        error = err;
        message = std::move(msg);
        value = std::move(v);
        cv.notify_all();
    }
};
} // namespace

TEST(IPCLimits_Tests, largest_call_arrives_intact)
{
    LimitsServer server(service("Call"));
    server.run();
    TestClient client(service("Call"));
    ASSERT_TRUE(client.connect());

    // uint8_t + string + empty vector fill the call to the last byte.
    const std::string big = text(MAX_ARGS - 1 - LENGTH - LENGTH);
    Reply reply;
    client.call_Args_VoidCb(1, big, {}, reply.voidCb());
    ASSERT_TRUE(reply.wait());
    EXPECT_EQ(reply.error, uint16_t(psi::ipc::IPCError::None));

    std::lock_guard<std::mutex> lock(server.mtx);
    EXPECT_TRUE(server.receivedText == big);
}

TEST(IPCLimits_Tests, call_one_byte_too_big_is_refused)
{
    LimitsServer server(service("CallTooBig"));
    server.run();
    TestClient client(service("CallTooBig"));
    ASSERT_TRUE(client.connect());

    Reply reply;
    client.call_Args_VoidCb(1, text(MAX_ARGS - 1 - LENGTH - LENGTH + 1), {}, reply.voidCb());
    ASSERT_TRUE(reply.wait());
    EXPECT_EQ(reply.error, uint16_t(psi::ipc::IPCError::InvalidPayload));
    EXPECT_CONTAINS(reply.message, std::string("too big"));

    // the client still works
    Reply next;
    client.call_Args_VoidCb(1, "ok", {1, 2}, next.voidCb());
    ASSERT_TRUE(next.wait());
    EXPECT_EQ(next.error, uint16_t(psi::ipc::IPCError::None));
}

// The size of a vector argument used to be taken as the size of the vector object: a vector
// far bigger than a call passed the check and was written past the end of the call buffer.
TEST(IPCLimits_Tests, vector_argument_counts_with_its_elements)
{
    LimitsServer server(service("Vector"));
    server.run();
    TestClient client(service("Vector"));
    ASSERT_TRUE(client.connect());

    // as many numbers as fit
    const size_t fits = (MAX_ARGS - 1 - LENGTH - LENGTH) / sizeof(uint64_t);
    std::vector<uint64_t> numbers(fits);
    for (size_t i = 0; i < fits; ++i) {
        numbers[i] = i * 1000003;
    }
    Reply reply;
    client.call_Args_VoidCb(1, "", numbers, reply.voidCb());
    ASSERT_TRUE(reply.wait());
    EXPECT_EQ(reply.error, uint16_t(psi::ipc::IPCError::None));
    {
        std::lock_guard<std::mutex> lock(server.mtx);
        EXPECT_TRUE(server.receivedNumbers == numbers);
    }

    // one number more, and many times more
    for (const size_t count : {fits + 1, MAX_ARGS * 4}) {
        Reply refused;
        client.call_Args_VoidCb(1, "", std::vector<uint64_t>(count, 7), refused.voidCb());
        ASSERT_TRUE(refused.wait());
        EXPECT_EQ(refused.error, uint16_t(psi::ipc::IPCError::InvalidPayload));
    }
}

// Lengths used to travel as 16-bit numbers: a longer string was cut to its length modulo 65536
// (so a 70 000-byte string could even pass as a 4 464-byte one).
TEST(IPCLimits_Tests, string_far_longer_than_a_call_is_refused_not_cut)
{
    LimitsServer server(service("LongString"));
    server.run();
    TestClient client(service("LongString"));
    ASSERT_TRUE(client.connect());

    for (const size_t length : {MAX_ARGS + 65536 + 100, MAX_ARGS + 70000, MAX_ARGS * 2 + 4464}) {
        Reply reply;
        client.call_Args_VoidCb(1, text(length), {}, reply.voidCb());
        ASSERT_TRUE(reply.wait());
        EXPECT_EQ(reply.error, uint16_t(psi::ipc::IPCError::InvalidPayload));
    }
}

TEST(IPCLimits_Tests, largest_result_arrives_intact)
{
    LimitsServer server(service("Result"));
    server.run();
    TestClient client(service("Result"));
    ASSERT_TRUE(client.connect());

    // a vector with one string fills the result to the last byte
    server.resultLength = MAX_RESULT - RESULT_HEAD - LENGTH - LENGTH;
    Reply reply;
    client.call_VectorStringCb(reply.stringsCb());
    ASSERT_TRUE(reply.wait());
    EXPECT_EQ(reply.error, uint16_t(psi::ipc::IPCError::None));
    ASSERT_EQ(reply.value.size(), size_t(1));
    EXPECT_TRUE(reply.value[0] == text(server.resultLength));
}

TEST(IPCLimits_Tests, result_one_byte_too_big_fails_the_call)
{
    LimitsServer server(service("ResultTooBig"));
    server.run();
    TestClient client(service("ResultTooBig"));
    ASSERT_TRUE(client.connect());

    for (const size_t length : {MAX_RESULT - RESULT_HEAD - LENGTH - LENGTH + 1, MAX_RESULT * 3, MAX_RESULT + 200000}) {
        server.resultLength = length;
        Reply reply;
        client.call_VectorStringCb(reply.stringsCb());
        ASSERT_TRUE(reply.wait());
        EXPECT_EQ(reply.error, uint16_t(psi::ipc::IPCError::InvalidPayload));
        EXPECT_CONTAINS(reply.message, std::string("Result is too big"));
    }

    // a returning call throws with the same message
    bool thrown = false;
    try {
        client.string_callArgs(1.0L, true, "x", 1);
    } catch (const std::runtime_error &e) {
        thrown = true;
        EXPECT_CONTAINS(std::string(e.what()), std::string("Result is too big"));
    }
    EXPECT_TRUE(thrown);

    // the server still answers
    server.resultLength = 10;
    EXPECT_TRUE(client.string_callArgs(1.0L, true, "x", 1) == text(10));
}

TEST(IPCLimits_Tests, largest_event_arrives_intact)
{
    LimitsServer server(service("Event"));
    TestClient client(service("Event"));
    ASSERT_TRUE(client.connect());

    std::mutex mtx;
    std::vector<std::string> received;
    auto sub = client.vectorStringEvent().subscribe([&](std::vector<std::string> v) {
        std::lock_guard<std::mutex> lock(mtx);
        received.push_back(v.empty() ? std::string() : v[0]);
    });

    const std::string big = text(MAX_EVENT - LENGTH - LENGTH);
    EXPECT_TRUE(server.notifyText(big));
    EXPECT_TRUE(waitFor([&] {
        std::lock_guard<std::mutex> lock(mtx);
        return received.size() == 1;
    }));
    std::lock_guard<std::mutex> lock(mtx);
    ASSERT_EQ(received.size(), size_t(1));
    EXPECT_TRUE(received[0] == big);
}

TEST(IPCLimits_Tests, event_one_byte_too_big_is_not_sent)
{
    LimitsServer server(service("EventTooBig"));
    TestClient client(service("EventTooBig"));
    ASSERT_TRUE(client.connect());

    std::mutex mtx;
    std::vector<std::string> received;
    auto sub = client.vectorStringEvent().subscribe([&](std::vector<std::string> v) {
        std::lock_guard<std::mutex> lock(mtx);
        received.push_back(v.empty() ? std::string() : v[0]);
    });

    EXPECT_FALSE(server.notifyText(text(MAX_EVENT - LENGTH - LENGTH + 1)));
    EXPECT_FALSE(server.notifyText(text(MAX_EVENT + 200000)));
    EXPECT_TRUE(server.notifyText("after")); // the next event is not affected

    EXPECT_TRUE(waitFor([&] {
        std::lock_guard<std::mutex> lock(mtx);
        return !received.empty();
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::lock_guard<std::mutex> lock(mtx);
    ASSERT_EQ(received.size(), size_t(1));
    EXPECT_TRUE(received[0] == "after");
}

// Many calls and results of the largest size at once: nothing is lost or mixed up.
TEST(IPCLimits_Tests, stream_of_largest_calls_and_results)
{
    LimitsServer server(service("Stream"));
    server.run();
    TestClient client(service("Stream"));
    ASSERT_TRUE(client.connect());

    server.resultLength = MAX_RESULT - RESULT_HEAD - LENGTH - LENGTH;
    const std::string expected = text(server.resultLength);

    constexpr int CALLS = 200;
    std::atomic<int> answered {0};
    std::atomic<int> wrong {0};
    for (int i = 0; i < CALLS; ++i) {
        client.call_VectorStringCb(
            ITest::VectorStringCb([&](uint16_t err, std::string, std::vector<std::string> v) {
                if (err != psi::ipc::IPCError::None || v.size() != 1 || v[0] != expected) {
                    ++wrong;
                }
                ++answered;
            }));
    }
    EXPECT_TRUE(waitFor([&] { return answered.load() == CALLS; }, 15000));
    EXPECT_EQ(wrong.load(), 0);
}

namespace {
/// As a program compiled for another configuration than the library would create them.
class OtherConfigClient : public psi::ipc::client::IClientIPC
{
public:
    explicit OtherConfigClient(const std::string &serviceName)
        : psi::ipc::client::IClientIPC(serviceName, nullptr, psi::ipc::detail::configId() + 1)
    {
    }

    void call(ITest::VoidCb cb)
    {
        INVOKE_SERVER_FN(ITest::CMD_2, cb);
    }
};

class OtherConfigServer : public psi::ipc::server::IServerIPCBase
{
public:
    explicit OtherConfigServer(const std::string &serviceName)
        : psi::ipc::server::IServerIPCBase(serviceName, psi::ipc::detail::configId() + 1)
    {
    }

private:
    void onReadCallMemory(uint16_t, uint8_t *, uint32_t) override
    {
    }
};
} // namespace

TEST(IPCLimits_Tests, program_built_for_another_configuration_is_refused)
{
    OtherConfigServer server(service("Mismatch"));
    EXPECT_FALSE(server.slot().has_value());
    server.run(); // does nothing

    OtherConfigClient client(service("Mismatch"));
    EXPECT_FALSE(client.connect());
    EXPECT_FALSE(client.isServerAvailableAttribute().value());

    int calls = 0;
    client.call(ITest::VoidCb([&](uint16_t err, std::string) {
        ++calls;
        EXPECT_EQ(err, uint16_t(psi::ipc::IPCError::TransportFailure));
    }));
    EXPECT_EQ(calls, 1);
}

// ---- Calls that cannot be sent at once wait in the client (setCallBacklogLimit) ----

namespace {
constexpr size_t IN_FLIGHT = psi::ipc::IPCConfig::User_CallbackSpace::QUEUE_SIZE;

/// Remembers the order in which the calls arrived.
class OrderServer : public TestServer
{
public:
    ~OrderServer() override
    {
        stop(); // before the members the handlers use are destroyed
    }

    explicit OrderServer(const std::string &serviceName)
        : TestServer(nullptr, serviceName)
    {
    }

    void call_Args_VoidCb(uint8_t, std::string, std::vector<uint64_t> numbers, VoidCb cb) override
    {
        {
            std::lock_guard<std::mutex> lock(mtx);
            order.push_back(numbers.empty() ? ~uint64_t(0) : numbers[0]);
        }
        cb.success();
    }

    void call_Args_NoCb(double number, bool, std::string, int8_t) override
    {
        std::lock_guard<std::mutex> lock(mtx);
        order.push_back(static_cast<uint64_t>(number));
    }

    size_t count()
    {
        std::lock_guard<std::mutex> lock(mtx);
        return order.size();
    }

    bool inOrder(size_t expected)
    {
        std::lock_guard<std::mutex> lock(mtx);
        if (order.size() != expected) {
            return false;
        }
        for (size_t i = 0; i < order.size(); ++i) {
            if (order[i] != i) {
                return false;
            }
        }
        return true;
    }

    std::mutex mtx;
    std::vector<uint64_t> order;
};

class BacklogClient : public TestClient
{
public:
    using TestClient::TestClient;

    void cb_call(ITest::VoidCb cb, int timeoutMs)
    {
        callServer(psi::ipc::client::CallStruct<ITest::VoidCb>(ITest::CMD_2, std::move(cb)), timeoutMs);
    }
};
} // namespace

// More calls at once than may wait for a result: the rest waits in the client and follows.
TEST(IPCLimits_Tests, burst_of_calls_with_callback_is_answered_completely_and_in_order)
{
    const size_t calls = IN_FLIGHT * 4 + 100;
    std::atomic<size_t> answered {0};
    std::atomic<size_t> failed {0};

    TestClient client(service("Burst"));
    ASSERT_TRUE(client.connect());
    // No server yet, so nothing is answered while the calls are made.
    for (size_t i = 0; i < calls; ++i) {
        client.call_Args_VoidCb(1, "", {uint64_t(i)}, ITest::VoidCb([&](uint16_t err, std::string) {
                                    if (err != psi::ipc::IPCError::None) {
                                        ++failed;
                                    }
                                    ++answered;
                                }));
    }
    EXPECT_EQ(answered.load(), size_t(0));
    EXPECT_TRUE(client.delayedCalls() >= calls - IN_FLIGHT);
    EXPECT_TRUE(client.callBacklog().waiting >= calls - IN_FLIGHT);
    EXPECT_TRUE(client.callBacklog().waitingBytes > 0);

    OrderServer server(service("Burst"));
    server.run();
    EXPECT_TRUE(waitFor([&] { return answered.load() == calls; }, 15000));
    EXPECT_EQ(failed.load(), size_t(0));
    EXPECT_TRUE(server.inOrder(calls));

    const auto backlog = client.callBacklog();
    EXPECT_EQ(backlog.waiting, size_t(0));
    EXPECT_EQ(backlog.waitingBytes, size_t(0));
    EXPECT_TRUE(backlog.peakWaiting >= calls - IN_FLIGHT);
    client.disconnect();
}

// Calls without a result, three times more than the call queue holds.
TEST(IPCLimits_Tests, burst_of_calls_without_result_arrives_completely_and_in_order)
{
    const std::string payload(300, 'b');
    const size_t calls = size_t(psi::ipc::IPCChannelSpace::CALL_RING_SZ) * 3 / payload.size();

    TestClient client(service("BurstOneWay"));
    ASSERT_TRUE(client.connect());
    for (size_t i = 0; i < calls; ++i) {
        client.call_Args_NoCb(double(i), true, payload, 0);
    }
    EXPECT_TRUE(client.delayedCalls() > calls / 2);

    OrderServer server(service("BurstOneWay"));
    server.run();
    EXPECT_TRUE(waitFor([&] { return server.count() == calls; }, 15000));
    EXPECT_TRUE(server.inOrder(calls));
    EXPECT_TRUE(waitFor([&] { return client.callBacklog().waiting == 0; }));
}

// The time limit of a call counts from the moment it was made, also while it waits in the client.
TEST(IPCLimits_Tests, call_waiting_in_the_client_times_out_like_any_other)
{
    const size_t calls = IN_FLIGHT + 20;
    std::atomic<size_t> timedOut {0};
    std::atomic<size_t> other {0};

    BacklogClient client(service("BacklogTimeout")); // no server
    ASSERT_TRUE(client.connect());
    const auto start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < calls; ++i) {
        client.cb_call(ITest::VoidCb([&](uint16_t err, std::string) {
                           ++(err == psi::ipc::IPCError::Timeout ? timedOut : other);
                       }),
                       300);
    }
    EXPECT_EQ(timedOut.load() + other.load(), size_t(0)); // nothing is refused
    EXPECT_TRUE(waitFor([&] { return timedOut.load() + other.load() == calls; }, 5000));
    const auto took = std::chrono::steady_clock::now() - start;
    EXPECT_EQ(timedOut.load(), calls);
    EXPECT_TRUE(took < std::chrono::milliseconds(2500));
    client.disconnect();
}

TEST(IPCLimits_Tests, call_above_the_backlog_limit_fails_at_once)
{
    std::atomic<size_t> refused {0};
    std::atomic<size_t> disconnected {0};
    std::mutex mtx;
    std::string message;

    BacklogClient client(service("BacklogLimit")); // no server
    client.setCallBacklogLimit(5, 1024 * 1024);
    ASSERT_TRUE(client.connect());

    const auto call = [&] {
        client.cb_call(ITest::VoidCb([&](uint16_t, std::string msg) {
                           if (msg.find("disconnected") != std::string::npos) {
                               ++disconnected;
                               return;
                           }
                           ++refused;
                           std::lock_guard<std::mutex> lock(mtx);
                           message = std::move(msg);
                       }),
                       60000);
    };

    for (size_t i = 0; i < IN_FLIGHT + 5; ++i) {
        call();
    }
    EXPECT_EQ(refused.load(), size_t(0));
    EXPECT_EQ(client.callBacklog().waiting, size_t(5));

    call();
    EXPECT_EQ(refused.load(), size_t(1));
    {
        std::lock_guard<std::mutex> lock(mtx);
        EXPECT_CONTAINS(message, std::string("Not enough space for callback processing"));
    }
    EXPECT_EQ(client.callBacklog().waiting, size_t(5));
    EXPECT_EQ(client.delayedCalls(), uint64_t(5));

    // the waiting calls are failed with the sent ones when the client disconnects
    client.disconnect();
    EXPECT_EQ(disconnected.load(), IN_FLIGHT + 5);
    EXPECT_EQ(client.callBacklog().waiting, size_t(0));
}

// ---- What goes wrong is answered, not left to a timeout or a crash ----

namespace {
enum : uint16_t
{
    X_SUM = 1,
    X_TEXT,
    X_THROW,
    X_COUNT,
    X_UNKNOWN = 99
};

/// A service of its own, with methods the common test interface does not have.
class ExtraServer : public psi::ipc::server::IServerIPC<ExtraServer>
{
public:
    explicit ExtraServer(const std::string &serviceName)
        : psi::ipc::server::IServerIPC<ExtraServer>(serviceName, nullptr)
    {
    }

    ~ExtraServer() override
    {
        stop();
    }

    ExtraServer &server() override
    {
        return *this;
    }

    psi::ipc::server::FnServiceMap<ExtraServer> generateFnMap() override
    {
        return {
            {X_SUM, &ExtraServer::sum},
            {X_TEXT, &ExtraServer::text},
            {X_THROW, &ExtraServer::fail},
            {X_COUNT, &ExtraServer::count},
        };
    }

    /// A returned value and a vector argument.
    uint64_t sum(std::vector<uint64_t> numbers, std::string suffix)
    {
        uint64_t total = suffix.size();
        for (const auto n : numbers) {
            total += n;
        }
        return total;
    }

    void text(std::string value, ITest::VoidCb cb)
    {
        ++texts;
        lastText = std::move(value);
        cb.success();
    }

    void fail(ITest::VoidCb)
    {
        throw std::runtime_error("handler is broken");
    }

    void count()
    {
        ++counted;
    }

    std::atomic<int> texts {0};
    std::atomic<int> counted {0};
    std::string lastText;
};

class ExtraClient : public psi::ipc::client::IClientIPC
{
public:
    explicit ExtraClient(const std::string &serviceName)
        : psi::ipc::client::IClientIPC(serviceName, nullptr)
    {
    }

    uint64_t sum(std::vector<uint64_t> numbers, std::string suffix)
    {
        return INVOKE_SERVER_FN_RETURN<uint64_t>(X_SUM, numbers, suffix);
    }
    /// What a client built from another version of the interface would do.
    std::string sumAsText(std::vector<uint64_t> numbers, std::string suffix)
    {
        return INVOKE_SERVER_FN_RETURN<std::string>(X_SUM, numbers, suffix);
    }
    void text(std::string value, ITest::VoidCb cb)
    {
        INVOKE_SERVER_FN(X_TEXT, value, cb);
    }
    void textAsNumber(uint32_t value, ITest::VoidCb cb)
    {
        INVOKE_SERVER_FN(X_TEXT, value, cb);
    }
    void textWithExtra(std::string value, uint32_t extra, ITest::VoidCb cb)
    {
        INVOKE_SERVER_FN(X_TEXT, value, extra, cb);
    }
    void fail(ITest::VoidCb cb)
    {
        INVOKE_SERVER_FN(X_THROW, cb);
    }
    void count()
    {
        INVOKE_SERVER_FN(X_COUNT);
    }
    void unknown(ITest::VoidCb cb)
    {
        INVOKE_SERVER_FN(X_UNKNOWN, cb);
    }
};

std::string thrownBy(const std::function<void()> &fn)
{
    try {
        fn();
    } catch (const std::runtime_error &e) {
        return e.what();
    }
    return {};
}
} // namespace

TEST(IPCLimits_Tests, method_with_returned_value_takes_a_vector_argument)
{
    ExtraServer server(service("ExtraSum"));
    server.run();
    ExtraClient client(service("ExtraSum"));
    ASSERT_TRUE(client.connect());

    EXPECT_EQ(client.sum({1, 2, 3, 4}, "ab"), uint64_t(12));
    EXPECT_EQ(client.sum({}, ""), uint64_t(0));
}

// The two sides were built from different versions of an interface: the bytes of the arguments
// or of the result are not what the other side expects.
TEST(IPCLimits_Tests, arguments_the_server_cannot_read_fail_the_call)
{
    ExtraServer server(service("ExtraMismatch"));
    server.run();
    ExtraClient client(service("ExtraMismatch"));
    ASSERT_TRUE(client.connect());

    // 4 bytes where a string (8 bytes of length and its content) is expected
    Reply tooShort;
    client.textAsNumber(0xFFFFFFFFu, tooShort.voidCb());
    ASSERT_TRUE(tooShort.wait());
    EXPECT_EQ(tooShort.error, uint16_t(psi::ipc::IPCError::InvalidPayload));
    EXPECT_CONTAINS(tooShort.message, std::string("could not be read"));

    // more bytes than the method takes
    Reply tooLong;
    client.textWithExtra("abc", 7, tooLong.voidCb());
    ASSERT_TRUE(tooLong.wait());
    EXPECT_EQ(tooLong.error, uint16_t(psi::ipc::IPCError::InvalidPayload));
    EXPECT_EQ(server.texts.load(), 0); // the handler was not called with half the arguments

    // the server still works
    Reply fine;
    client.text("abc", fine.voidCb());
    ASSERT_TRUE(fine.wait());
    EXPECT_EQ(fine.error, uint16_t(psi::ipc::IPCError::None));
    EXPECT_EQ(server.texts.load(), 1);
    EXPECT_TRUE(server.lastText == "abc");
}

TEST(IPCLimits_Tests, result_the_client_cannot_read_fails_the_call)
{
    ExtraServer server(service("ExtraResult"));
    server.run();
    ExtraClient client(service("ExtraResult"));
    ASSERT_TRUE(client.connect());

    // the server answers with 8 bytes of a number, the client expects a string
    const auto error = thrownBy([&] { client.sumAsText({uint64_t(1) << 40}, ""); });
    EXPECT_CONTAINS(error, std::string("result could not be read"));
    EXPECT_EQ(client.sum({5}, ""), uint64_t(5));
}

TEST(IPCLimits_Tests, exception_in_a_handler_fails_the_call_and_the_server_goes_on)
{
    ExtraServer server(service("ExtraThrow"));
    server.run();
    ExtraClient client(service("ExtraThrow"));
    ASSERT_TRUE(client.connect());

    Reply reply;
    client.fail(reply.voidCb());
    ASSERT_TRUE(reply.wait());
    EXPECT_EQ(reply.error, uint16_t(psi::ipc::IPCError::ServerError));
    EXPECT_CONTAINS(reply.message, std::string("handler is broken"));

    EXPECT_EQ(client.sum({2, 3}, ""), uint64_t(5));
}

TEST(IPCLimits_Tests, unknown_method_fails_the_call_at_once)
{
    ExtraServer server(service("ExtraUnknown"));
    server.run();
    ExtraClient client(service("ExtraUnknown"));
    ASSERT_TRUE(client.connect());

    const auto start = std::chrono::steady_clock::now();
    Reply reply;
    client.unknown(reply.voidCb());
    ASSERT_TRUE(reply.wait());
    EXPECT_EQ(reply.error, uint16_t(psi::ipc::IPCError::InvalidPayload));
    EXPECT_CONTAINS(reply.message, std::string("Unsupported method"));
    EXPECT_TRUE(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
}

// Nobody would take the result or end the call when its time is up.
TEST(IPCLimits_Tests, call_with_result_on_a_client_that_is_not_connected_fails_at_once)
{
    ExtraServer server(service("ExtraNotConnected"));
    server.run();
    ExtraClient client(service("ExtraNotConnected"));

    Reply before;
    client.text("x", before.voidCb());
    EXPECT_EQ(before.calls, 1);
    EXPECT_EQ(before.error, uint16_t(psi::ipc::IPCError::TransportFailure));
    EXPECT_CONTAINS(before.message, std::string("not connected"));
    EXPECT_CONTAINS(thrownBy([&] { client.sum({1}, ""); }), std::string("not connected"));

    ASSERT_TRUE(client.connect());
    EXPECT_EQ(client.sum({1}, ""), uint64_t(1));

    client.disconnect();
    Reply after;
    client.text("x", after.voidCb());
    EXPECT_EQ(after.calls, 1);
    EXPECT_CONTAINS(thrownBy([&] { client.sum({1}, ""); }), std::string("not connected"));

    // a call without a result needs no reader
    client.count();
    EXPECT_TRUE(waitFor([&] { return server.counted.load() == 1; }));
}

// The calls a client made just before it was destroyed are executed, and by nobody else's name.
TEST(IPCLimits_Tests, calls_of_a_destroyed_client_are_executed)
{
    ExtraServer server(service("ExtraLeftCalls")); // not running yet: the calls stay in the ring
    {
        ExtraClient client(service("ExtraLeftCalls"));
        client.count();
        client.count();
        client.count();
    }
    EXPECT_EQ(server.counted.load(), 0);

    server.run();
    EXPECT_TRUE(waitFor([&] { return server.counted.load() == 3; }));
}

TEST(IPCLimits_Tests, server_is_available_from_run_to_stop)
{
    ExtraServer server(service("ExtraStop"));
    ExtraClient client(service("ExtraStop"));
    ASSERT_TRUE(client.connect());
    EXPECT_FALSE(client.isServerAvailableAttribute().value());

    server.run();
    EXPECT_TRUE(waitFor([&] { return client.isServerAvailableAttribute().value(); }));
    EXPECT_EQ(client.sum({4}, ""), uint64_t(4));

    server.stop();
    server.stop(); // harmless
    EXPECT_TRUE(waitFor([&] { return !client.isServerAvailableAttribute().value(); }));

    server.run();
    EXPECT_TRUE(waitFor([&] { return client.isServerAvailableAttribute().value(); }));
    EXPECT_EQ(client.sum({6}, ""), uint64_t(6));
}

TEST(IPCLimits_Tests, service_name_that_cannot_name_system_objects_is_refused)
{
    for (const std::string name : {std::string(), std::string("with/slash"), std::string("with\\backslash"),
                                   std::string("with space"), std::string("slot#1"), std::string(101, 'n')}) {
        ExtraServer server(name);
        EXPECT_FALSE(server.slot().has_value());
        ExtraClient client(name);
        EXPECT_FALSE(client.connect());
    }

    ExtraServer server(std::string(100, 'n'));
    EXPECT_TRUE(server.slot().has_value());
    ExtraServer dotted("Limits.with-dots_and.s1");
    EXPECT_TRUE(dotted.slot().has_value());
}

// As many strings as an event holds (4095 in the 32 KB configuration): a vector of more than
// 2047 strings used to be taken for damaged data and arrived empty.
TEST(IPCLimits_Tests, vector_of_many_strings_arrives_complete)
{
    LimitsServer server(service("ManyStrings"));
    TestClient client(service("ManyStrings"));
    ASSERT_TRUE(client.connect());

    std::mutex mtx;
    std::vector<std::vector<std::string>> received;
    auto sub = client.vectorStringEvent().subscribe([&](std::vector<std::string> v) {
        std::lock_guard<std::mutex> lock(mtx);
        received.push_back(std::move(v));
    });

    const size_t count = (MAX_EVENT - LENGTH) / LENGTH;
    std::vector<std::string> strings(count);
    strings[count / 2] = ""; // all empty: each takes only its length
    EXPECT_TRUE(server.notifyStrings(strings));
    EXPECT_TRUE(waitFor([&] {
        std::lock_guard<std::mutex> lock(mtx);
        return !received.empty();
    }));
    std::lock_guard<std::mutex> lock(mtx);
    ASSERT_EQ(received.size(), size_t(1));
    EXPECT_EQ(received[0].size(), count);
}

// ---------------------------------------------------------------------------------------------
// Limits in code, namespaces, lost events, statistics, system objects
// ---------------------------------------------------------------------------------------------

TEST(IPCLimits_Tests, limits_in_code_are_what_is_accepted)
{
    namespace limits = psi::ipc::limits;

    EXPECT_EQ(limits::MAX_CALL_ARGS, MAX_ARGS);
    EXPECT_EQ(limits::MAX_RESULT, MAX_RESULT - RESULT_HEAD);
    EXPECT_EQ(limits::MAX_EVENT, MAX_EVENT);

    EXPECT_EQ(limits::serializedSize(uint32_t(1), std::string("abc"), true), size_t(4 + LENGTH + 3 + 1));
    EXPECT_EQ(limits::serializedSize(std::vector<std::string> {"ab", "c"}), size_t(LENGTH + LENGTH + 2 + LENGTH + 1));
    EXPECT_EQ(limits::serializedSize(), size_t(0));

    // the same sizes as in the tests above that send them
    EXPECT_TRUE(limits::fitsEvent(std::vector<std::string> {text(MAX_EVENT - LENGTH - LENGTH)}));
    EXPECT_FALSE(limits::fitsEvent(std::vector<std::string> {text(MAX_EVENT - LENGTH - LENGTH + 1)}));
    EXPECT_TRUE(limits::fitsCall(uint8_t(1), text(MAX_ARGS - 1 - LENGTH - LENGTH), std::vector<uint64_t> {}));
    EXPECT_FALSE(limits::fitsCall(uint8_t(1), text(MAX_ARGS - 1 - LENGTH - LENGTH + 1), std::vector<uint64_t> {}));
    EXPECT_TRUE(limits::fitsResult(std::vector<std::string> {text(MAX_RESULT - RESULT_HEAD - LENGTH - LENGTH)}));
    EXPECT_FALSE(limits::fitsResult(std::vector<std::string> {text(MAX_RESULT - RESULT_HEAD - LENGTH - LENGTH + 1)}));
}

TEST(IPCLimits_Tests, namespaces_keep_services_of_the_same_name_apart)
{
    const auto isAvailable = [](TestClient &client) {
        return waitFor([&] { return client.isServerAvailableAttribute().value(); }, 1500);
    };

    EXPECT_TRUE(psi::ipc::ipcNamespace().empty());
    EXPECT_FALSE(psi::ipc::setIpcNamespace("not/a name"));
    EXPECT_FALSE(psi::ipc::setIpcNamespace(std::string(33, 'n')));
    EXPECT_TRUE(psi::ipc::ipcNamespace().empty());

    ASSERT_TRUE(psi::ipc::setIpcNamespace("first"));
    EXPECT_TRUE(psi::ipc::ipcNamespace() == "first");
    LimitsServer server(service("Namespace"));
    server.run();
    TestClient inFirst(service("Namespace"));

    ASSERT_TRUE(psi::ipc::setIpcNamespace("second"));
    TestClient inSecond(service("Namespace"));

    ASSERT_TRUE(psi::ipc::setIpcNamespace(""));
    TestClient inNone(service("Namespace"));

    EXPECT_TRUE(isAvailable(inFirst));
    EXPECT_FALSE(isAvailable(inSecond));
    EXPECT_FALSE(inNone.isServerAvailableAttribute().value());

    // a client keeps the namespace it was created in
    ASSERT_TRUE(inFirst.connect());
    server.resultLength = 10;
    EXPECT_TRUE(inFirst.string_callArgs(1.0L, true, "x", 1) == text(10));
}

TEST(IPCLimits_Tests, subscriber_is_told_how_many_events_it_missed)
{
    LimitsServer server(service("Missed"));
    TestClient client(service("Missed"));
    ASSERT_TRUE(client.connect());

    std::mutex mtx;
    std::condition_variable cv;
    bool release = false;
    size_t received = 0;
    uint64_t reported = 0;
    size_t receivedWhenReported = 0;

    client.setDroppedEventsHandler([&](uint64_t dropped) {
        std::lock_guard<std::mutex> lock(mtx);
        reported += dropped;
        receivedWhenReported = received;
    });
    // The first event keeps the client's reader busy: what comes meanwhile fills its queue.
    auto sub = client.vectorStringEvent().subscribe([&](std::vector<std::string>) {
        std::unique_lock<std::mutex> lock(mtx);
        ++received;
        cv.wait(lock, [&] { return release; });
    });

    const std::string event = text(MAX_EVENT / 4);
    size_t sent = 0;
    ASSERT_TRUE(server.notifyText(event));
    ++sent;
    ASSERT_TRUE(waitFor([&] {
        std::lock_guard<std::mutex> lock(mtx);
        return received == 1;
    }));
    while (server.droppedEvents() < 5 && sent < 100000) {
        server.notifyText(event);
        ++sent;
    }
    const uint64_t dropped = server.droppedEvents();
    ASSERT_EQ(dropped, uint64_t(5));

    {
        std::lock_guard<std::mutex> lock(mtx);
        release = true;
    }
    cv.notify_all();

    EXPECT_TRUE(waitFor([&] {
        std::lock_guard<std::mutex> lock(mtx);
        return reported == dropped;
    }));
    EXPECT_EQ(client.droppedEvents(), dropped);
    {
        // told after the events that did arrive
        std::lock_guard<std::mutex> lock(mtx);
        EXPECT_EQ(reported, dropped);
        EXPECT_EQ(receivedWhenReported, sent - dropped);
        EXPECT_EQ(received, sent - dropped);
    }

    // events go on, and nothing more is reported
    EXPECT_TRUE(server.notifyText("after"));
    EXPECT_TRUE(waitFor([&] {
        std::lock_guard<std::mutex> lock(mtx);
        return received == sent - dropped + 1;
    }));
    std::lock_guard<std::mutex> lock(mtx);
    EXPECT_EQ(reported, dropped);
}

TEST(IPCLimits_Tests, statistics_in_one_call)
{
    LimitsServer server(service("Stats"));
    server.run();
    TestClient client(service("Stats"));
    ASSERT_TRUE(client.connect());
    ASSERT_TRUE(waitFor([&] { return client.isServerAvailableAttribute().value(); }));

    std::atomic<int> events = 0;
    auto sub = client.vectorStringEvent().subscribe([&](std::vector<std::string>) { ++events; });

    server.resultLength = 10;
    for (int i = 0; i < 5; ++i) {
        EXPECT_TRUE(client.string_callArgs(1.0L, true, "x", 1) == text(10));
    }
    client.call_NoArgs_NoCb();
    for (int i = 0; i < 3; ++i) {
        EXPECT_TRUE(server.notifyText("event"));
    }
    ASSERT_TRUE(waitFor([&] { return events == 3 && server.stats().callsServed == 6; }));

    const auto serverStats = server.stats();
    EXPECT_EQ(serverStats.callsServed, uint64_t(6));
    EXPECT_EQ(serverStats.resultsSent, uint64_t(5));
    EXPECT_EQ(serverStats.resultsDropped, uint64_t(0));
    EXPECT_EQ(serverStats.resultsWaiting, size_t(0));
    EXPECT_EQ(serverStats.eventsSent, uint64_t(3));
    EXPECT_EQ(serverStats.eventsDropped, uint64_t(0));
    EXPECT_EQ(serverStats.liveClients, uint16_t(1));
    EXPECT_EQ(serverStats.callBytesWaiting, uint64_t(0));
    EXPECT_TRUE(serverStats.callQueueBytes >= 3 * MAX_ARGS);

    const auto clientStats = client.stats();
    EXPECT_EQ(clientStats.calls, uint64_t(6));
    EXPECT_EQ(clientStats.callsRefused, uint64_t(0));
    EXPECT_EQ(clientStats.results, uint64_t(5));
    EXPECT_EQ(clientStats.timeouts, uint64_t(0));
    EXPECT_EQ(clientStats.waitingForResult, size_t(0));
    EXPECT_EQ(clientStats.backlog.waiting, size_t(0));
    EXPECT_EQ(clientStats.events, uint64_t(3));
    EXPECT_EQ(clientStats.eventsDropped, uint64_t(0));
    EXPECT_EQ(clientStats.liveServers, uint16_t(1));
    EXPECT_EQ(clientStats.callQueueBytesUsed, uint32_t(0));
    EXPECT_EQ(clientStats.callQueueBytes, serverStats.callQueueBytes);
}

TEST(IPCLimits_Tests, system_objects_of_a_service_in_use_are_listed_and_kept)
{
    const std::string ns = "objects" + std::to_string(MAX_RESULT);
    ASSERT_TRUE(psi::ipc::setIpcNamespace(ns));
    LimitsServer server(service("Objects"));
    server.run();
    TestClient client(service("Objects"));
    ASSERT_TRUE(psi::ipc::setIpcNamespace(""));

    const auto find = [&]() {
        for (const auto &entry : psi::ipc::listSystemObjects()) {
            if (entry.service == ns + "@" + service("Objects")) {
                return entry;
            }
        }
        return psi::ipc::ServiceObjects {};
    };

#ifdef __linux__
    const auto entry = find();
    EXPECT_TRUE(entry.inUse);
    // the segment and its mutex, two leases, the server's signal at least
    EXPECT_TRUE(entry.objects.size() >= 5);
    bool hasSegment = false;
    for (const auto &object : entry.objects) {
        hasSegment = hasSegment || object.rfind("shmap.", 0) == 0;
    }
    EXPECT_TRUE(hasSegment);
    EXPECT_TRUE(entry.bytes > 0);

    const auto removed = psi::ipc::removeStaleObjects(ns);
    EXPECT_EQ(removed.objects, size_t(0));
    EXPECT_EQ(find().objects.size(), entry.objects.size());
#else
    // the system removes an object with its last user: nothing to look after
    EXPECT_TRUE(psi::ipc::listSystemObjects().empty());
    EXPECT_EQ(psi::ipc::removeStaleObjects(ns).objects, size_t(0));
    EXPECT_TRUE(find().objects.empty());
#endif
}
