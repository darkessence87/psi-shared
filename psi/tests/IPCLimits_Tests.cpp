// The size limits of this build's IPC configuration: the largest call, result and event pass
// intact, and one byte more is refused cleanly. Built twice: for the default configuration
// (in PSI_TEST_Shared) and for the 32 KB one (PSI_TEST_Shared_32K).

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "psi/test/TestHelper.h"
#include "psi/test/psi_mock.h"

#include "IPCClientServer_Tests.h"

using namespace psi::test;

namespace {
constexpr size_t MAX_ARGS = psi::ipc::IPCCallT<psi::ipc::IPCConfig::User_CallSpace::CALL_SZ>::MAX_ARGS_SZ;
constexpr size_t MAX_RESULT = psi::ipc::IPCConfig::User_CallbackSpace::DATA_SIZE;
constexpr size_t MAX_EVENT = psi::ipc::IPCConfig::User_EventSpace::EVENT_SZ;

// What the serializer adds: a string and a vector each carry an 8-byte length.
constexpr size_t LENGTH = 8;
// A result starts with an error code and the size of its payload.
constexpr size_t RESULT_HEAD = 4;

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

// Lengths travel as 16-bit numbers: a longer string used to be cut to the length modulo 65536
// (so a 70 000-byte string could even pass as a 4 464-byte one).
TEST(IPCLimits_Tests, string_longer_than_64_kb_is_refused_not_cut)
{
    LimitsServer server(service("LongString"));
    server.run();
    TestClient client(service("LongString"));
    ASSERT_TRUE(client.connect());

    for (const size_t length : {size_t(65536 + 100), size_t(70000), size_t(900000)}) {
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

    for (const size_t length : {MAX_RESULT - RESULT_HEAD - LENGTH - LENGTH + 1, MAX_RESULT * 3, size_t(200000)}) {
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
    EXPECT_FALSE(server.notifyText(text(200000)));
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
    void onReadCallMemory(uint8_t *, uint32_t) override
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
