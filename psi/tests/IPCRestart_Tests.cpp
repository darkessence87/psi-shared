// Restarting servers and clients with the previous run's objects still in /dev/shm.
//
// The processes are this test binary again: Helper::start() runs one of the
// DISABLED_IPCRestartHelper tests in a child process (an exact --gtest_filter name runs a
// disabled test). They are killed with SIGKILL or leave through exit() while their threads are
// busy, as a container stop does. Every check runs against a deadline, so a regression fails
// the test instead of hanging the run.

#ifdef __linux__

#include "IPCClientServer_Tests.h"

#include "psi/shared/os_mutex.h"
#include "psi/test/psi_mock.h"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <random>
#include <string>
#include <thread>
#include <typeinfo>
#include <vector>

extern char **environ;

using namespace psi::test;
using namespace std::chrono_literals;

namespace {

const char *const ENV_SERVICE = "PSI_RESTART_SERVICE";
const char *const ENV_MUTEX = "PSI_RESTART_MUTEX";
const char *const ENV_READY = "PSI_RESTART_READY";
const char *const ENV_EXIT_MS = "PSI_RESTART_EXIT_MS";

std::string envOr(const char *name, const std::string &fallback = {})
{
    const char *value = std::getenv(name);
    return value ? std::string(value) : fallback;
}

/// Tell the parent that this helper is set up.
void signalReady()
{
    std::ofstream(envOr(ENV_READY)) << "ready";
}

/// With PSI_RESTART_EXIT_MS set, leave through exit() after that long, whatever the other
/// threads are doing (a graceful stop: atexit handlers run, no destructors of live objects).
void exitLaterIfAsked()
{
    const auto ms = envOr(ENV_EXIT_MS);
    if (ms.empty()) {
        return;
    }
    std::thread([ms = std::stoi(ms)] {
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        std::exit(0);
    }).detach();
}

[[noreturn]] void sleepForever()
{
    for (;;) {
        std::this_thread::sleep_for(1s);
    }
}

/// A child process running one helper test.
class Helper
{
public:
    static Helper start(const std::string &role, const std::vector<std::string> &env)
    {
        static std::atomic<int> s_counter {0};
        Helper h;
        h.m_ready = "/tmp/psi_restart_" + std::to_string(getpid()) + "_" + std::to_string(++s_counter);
        std::filesystem::remove(h.m_ready);

        // Our variables first: getenv() returns the first match.
        std::vector<std::string> envStore = env;
        envStore.push_back(std::string(ENV_READY) + "=" + h.m_ready);
        for (char **e = environ; *e; ++e) {
            envStore.emplace_back(*e);
        }
        std::vector<char *> envp;
        for (auto &s : envStore) {
            envp.push_back(s.data());
        }
        envp.push_back(nullptr);

        std::string exe = "/proc/self/exe";
        std::string filter = "--gtest_filter=DISABLED_IPCRestartHelper." + role;
        char *argv[] = {exe.data(), filter.data(), nullptr};

        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        // The helper's output, for a failing test (kept with PSI_RESTART_KEEP_LOGS=1).
        const std::string log = h.m_ready + ".log";
        posix_spawn_file_actions_addopen(&actions, 1, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&actions, 1, 2);
        if (posix_spawn(&h.m_pid, exe.c_str(), &actions, nullptr, argv, envp.data()) != 0) {
            h.m_pid = -1;
        }
        posix_spawn_file_actions_destroy(&actions);
        return h;
    }

    Helper() = default;
    Helper(Helper &&other) noexcept
        : m_pid(std::exchange(other.m_pid, -1))
        , m_ready(std::move(other.m_ready))
    {
    }
    Helper &operator=(Helper &&other) noexcept
    {
        kill9();
        m_pid = std::exchange(other.m_pid, -1);
        m_ready = std::move(other.m_ready);
        return *this;
    }
    ~Helper()
    {
        kill9();
        if (!m_ready.empty()) {
            std::filesystem::remove(m_ready);
            if (envOr("PSI_RESTART_KEEP_LOGS").empty()) {
                std::filesystem::remove(m_ready + ".log");
            }
        }
    }

    /// @return true once the helper reported ready; false if it died or did not within @p limit.
    bool waitReady(std::chrono::milliseconds limit = 10s)
    {
        const auto end = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < end) {
            if (std::filesystem::exists(m_ready)) {
                return true;
            }
            if (!alive()) {
                return false;
            }
            std::this_thread::sleep_for(5ms);
        }
        return false;
    }

    bool alive()
    {
        if (m_pid <= 0) {
            return false;
        }
        if (waitpid(m_pid, &m_status, WNOHANG) == m_pid) {
            m_pid = -1;
            return false;
        }
        return true;
    }

    /// @return true if the helper ended on its own within @p limit.
    bool waitExit(std::chrono::milliseconds limit = 10s)
    {
        const auto end = std::chrono::steady_clock::now() + limit;
        while (alive()) {
            if (std::chrono::steady_clock::now() > end) {
                return false;
            }
            std::this_thread::sleep_for(5ms);
        }
        return true;
    }

    /// @return the exit code once the helper ended through exit(), or -1.
    int exitCode() const
    {
        return m_pid == -1 && WIFEXITED(m_status) ? WEXITSTATUS(m_status) : -1;
    }

    void kill9()
    {
        if (m_pid > 0) {
            ::kill(m_pid, SIGKILL);
            waitpid(m_pid, &m_status, 0);
            m_pid = -1;
        }
    }

private:
    pid_t m_pid = -1;
    int m_status = 0;
    std::string m_ready;
};

/// A service name of its own per test and run, so runs and tests do not see each other's objects.
std::string uniqueService(const std::string &tag)
{
    return "Restart" + tag + std::to_string(getpid());
}

/// Remove what the test's processes left in /dev/shm (segments, mutexes, leases, signals).
void removeShmObjects(const std::string &service)
{
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator("/dev/shm", ec)) {
        if (entry.path().filename().string().find(service) != std::string::npos) {
            std::filesystem::remove(entry.path(), ec);
        }
    }
}

/// One call to @p service from a fresh client process ("call_once" helper). A client that blocks
/// for good (the bug) makes this return false after @p limit instead of hanging the test run.
/// (A client in this process would keep the service mapped until the run ends: Docker's 64 MB
/// /dev/shm is full after a few services.)
bool callSucceedsWithin(const std::string &service, std::chrono::milliseconds limit = 10s)
{
    auto caller = Helper::start("call_once", {std::string(ENV_SERVICE) + "=" + service});
    return caller.waitExit(limit) && caller.exitCode() == 0;
}

/// Lock and unlock mutex @p name on a thread of its own.
/// @return how often the lock was taken over from a dead holder, or -1 if it blocked past @p limit
/// (the thread and its mutex are then left behind on purpose, so the test fails instead of hanging).
int lockWithin(const std::string &name, std::chrono::milliseconds limit)
{
    auto done = std::make_shared<std::promise<int>>();
    auto future = done->get_future();
    std::thread([name, done] {
        auto *mutex = new psi::Mutex(name);
        mutex->lock();
        mutex->unlock();
        done->set_value(static_cast<int>(mutex->recoveredCount()));
        delete mutex;
    }).detach();
    return future.wait_for(limit) == std::future_status::ready ? future.get() : -1;
}

void sleepRandom(int minMs, int maxMs)
{
    static std::mt19937 rng(std::random_device {}());
    std::this_thread::sleep_for(std::chrono::milliseconds(std::uniform_int_distribution<int>(minMs, maxMs)(rng)));
}

Helper startServer(const std::string &service, const std::string &exitMs = {})
{
    std::vector<std::string> env {std::string(ENV_SERVICE) + "=" + service};
    if (!exitMs.empty()) {
        env.push_back(std::string(ENV_EXIT_MS) + "=" + exitMs);
    }
    return Helper::start("server", env);
}

Helper startBusyClient(const std::string &service, const std::string &exitMs = {})
{
    std::vector<std::string> env {std::string(ENV_SERVICE) + "=" + service};
    if (!exitMs.empty()) {
        env.push_back(std::string(ENV_EXIT_MS) + "=" + exitMs);
    }
    return Helper::start("busy_client", env);
}

} // namespace

// ----------------------------------------------------------------------------
// Helper processes (run only through Helper::start())
// ----------------------------------------------------------------------------

TEST(DISABLED_IPCRestartHelper, hold_mutex)
{
    psi::Mutex mutex(envOr(ENV_MUTEX));
    mutex.lock();
    signalReady();
    exitLaterIfAsked(); // leaves with the mutex still held
    sleepForever();
}

TEST(DISABLED_IPCRestartHelper, server)
{
    TestServer server(nullptr, envOr(ENV_SERVICE));
    server.run();
    signalReady();
    exitLaterIfAsked();
    sleepForever();
}

TEST(DISABLED_IPCRestartHelper, busy_client)
{
    TestClient client(envOr(ENV_SERVICE));
    client.connect();
    exitLaterIfAsked();
    bool ready = false;
    for (;;) {
        client.string_callArgs(1.5L, true, "busy", 7);
        client.call_NoArgs_NoCb();
        if (!ready) {
            signalReady();
            ready = true;
        }
    }
}

TEST(DISABLED_IPCRestartHelper, call_once)
{
    TestClient client(envOr(ENV_SERVICE));
    if (!client.connect()) {
        std::exit(2);
    }
    auto reply = std::make_shared<std::promise<uint16_t>>();
    auto replied = reply->get_future();
    client.call_with_timeout(ITest::CMD_2,
                             ITest::VoidCb([reply](uint16_t err, std::string) { reply->set_value(err); }),
                             3000);
    const bool ok = replied.wait_for(5s) == std::future_status::ready && replied.get() == psi::ipc::IPCError::None;
    std::cout << "call_once: " << (ok ? "ok" : "failed") << std::endl;
    std::exit(ok ? 0 : 3);
}

TEST(DISABLED_IPCRestartHelper, notifying_server)
{
    TestServer server(nullptr, envOr(ENV_SERVICE));
    server.run();
    signalReady();
    for (;;) {
        server.notify_VoidEvent();
        std::this_thread::sleep_for(50ms);
    }
}

TEST(DISABLED_IPCRestartHelper, event_receiver)
{
    TestClient client(envOr(ENV_SERVICE));
    client.connect();
    std::atomic<int> received {0};
    auto sub = client.voidEvent().subscribe([&received]() { ++received; });
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (received.load() == 0 && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(5ms);
    }
    std::cout << "event_receiver: " << received.load() << " event(s)" << std::endl;
    std::exit(received.load() > 0 ? 0 : 3);
}

TEST(DISABLED_IPCRestartHelper, event_client)
{
    TestClient client(envOr(ENV_SERVICE)); // takes a channel
    signalReady();
    sleepForever();
}

// ----------------------------------------------------------------------------
// Tests
// ----------------------------------------------------------------------------

TEST(IPCRestart_Tests, mutex_is_taken_over_when_its_holder_is_killed)
{
    const auto name = uniqueService("Mtx");
    auto holder = Helper::start("hold_mutex", {std::string(ENV_MUTEX) + "=" + name});
    ASSERT_TRUE(holder.waitReady());
    holder.kill9();

    EXPECT_EQ(lockWithin(name, 5s), 1);
    removeShmObjects(name);
}

TEST(IPCRestart_Tests, mutex_is_taken_over_when_its_holder_exits)
{
    const auto name = uniqueService("MtxExit");
    auto holder = Helper::start("hold_mutex", {std::string(ENV_MUTEX) + "=" + name, std::string(ENV_EXIT_MS) + "=0"});
    ASSERT_TRUE(holder.waitExit());

    EXPECT_EQ(lockWithin(name, 5s), 1);
    removeShmObjects(name);
}

TEST(IPCRestart_Tests, client_restarts_after_clients_are_killed_during_traffic)
{
    const auto service = uniqueService("KillClient");
    auto server = startServer(service);
    ASSERT_TRUE(server.waitReady());

    for (int i = 0; i < 6; ++i) {
        auto client = startBusyClient(service);
        ASSERT_TRUE(client.waitReady());
        sleepRandom(20, 200);
        client.kill9();
        EXPECT_TRUE(callSucceedsWithin(service));
    }

    server.kill9();
    removeShmObjects(service);
}

TEST(IPCRestart_Tests, server_restarts_after_it_is_killed_during_traffic)
{
    const auto service = uniqueService("KillServer");
    for (int i = 0; i < 4; ++i) {
        auto server = startServer(service);
        ASSERT_TRUE(server.waitReady());
        auto client = startBusyClient(service);
        ASSERT_TRUE(client.waitReady());
        sleepRandom(20, 200);
        server.kill9();
        client.kill9();

        auto restarted = startServer(service);
        ASSERT_TRUE(restarted.waitReady());
        EXPECT_TRUE(callSucceedsWithin(service));
    }
    removeShmObjects(service);
}

TEST(IPCRestart_Tests, both_restart_after_exit_during_traffic_in_either_order)
{
    const auto service = uniqueService("Exit");
    for (const auto &[serverExitMs, clientExitMs] :
         {std::pair {"600", "300"}, std::pair {"300", "600"}, std::pair {"300", "300"}}) {
        auto server = startServer(service, serverExitMs);
        ASSERT_TRUE(server.waitReady());
        auto client = startBusyClient(service, clientExitMs);
        client.waitReady(); // may already be gone when the server left first
        EXPECT_TRUE(server.waitExit());
        if (!client.waitExit(3s)) {
            client.kill9(); // left waiting on a server that is gone: stop it
        }

        auto restarted = startServer(service);
        ASSERT_TRUE(restarted.waitReady());
        EXPECT_TRUE(callSucceedsWithin(service));
    }
    removeShmObjects(service);
}

TEST(IPCRestart_Tests, segment_with_another_layout_is_replaced)
{
    // A segment with this build's name but another size (left by a build with another layout,
    // or by a process that died between creating and sizing it). Mapping it as it is ends in
    // SIGBUS on the first access past its end.
    const auto service = uniqueService("Layout");
    const std::string segment = "shmap." + std::string(typeid(psi::ipc::IPCChannelSpace).name()) + "_" + service;
    const int fd = shm_open(segment.c_str(), O_CREAT | O_RDWR, S_IRUSR | S_IWUSR);
    ASSERT_TRUE(fd != -1);
    EXPECT_EQ(ftruncate(fd, 527361), 0);
    close(fd);

    auto server = startServer(service);
    ASSERT_TRUE(server.waitReady());
    EXPECT_TRUE(callSucceedsWithin(service));
    EXPECT_TRUE(server.alive());

    struct stat st {};
    EXPECT_EQ(stat(("/dev/shm/" + segment).c_str(), &st), 0);
    EXPECT_EQ(static_cast<size_t>(st.st_size), sizeof(psi::ipc::IPCChannelSpace));

    server.kill9();
    removeShmObjects(service);
}

TEST(IPCRestart_Tests, channels_of_killed_clients_are_reused)
{
    // More killed clients than the service has channels: each left its channel marked as used.
    const auto service = uniqueService("Channels");
    constexpr int KILLED = psi::ipc::IPCChannelSpace::CHANNELS_SIZE + 2;
    for (int i = 0; i < KILLED; ++i) {
        auto client = Helper::start("event_client", {std::string(ENV_SERVICE) + "=" + service});
        ASSERT_TRUE(client.waitReady());
        client.kill9();
    }

    auto server = Helper::start("notifying_server", {std::string(ENV_SERVICE) + "=" + service});
    ASSERT_TRUE(server.waitReady());
    auto receiver = Helper::start("event_receiver", {std::string(ENV_SERVICE) + "=" + service});
    EXPECT_TRUE(receiver.waitExit());
    EXPECT_EQ(receiver.exitCode(), 0);
    EXPECT_TRUE(callSucceedsWithin(service));
    server.kill9();
    removeShmObjects(service);
}

TEST(IPCRestart_Tests, calls_go_on_when_one_of_two_servers_is_killed)
{
    const auto service = uniqueService("TwoServers");
    auto first = startServer(service);
    ASSERT_TRUE(first.waitReady());
    auto second = startServer(service);
    ASSERT_TRUE(second.waitReady());

    for (int i = 0; i < 3; ++i) {
        auto client = startBusyClient(service);
        ASSERT_TRUE(client.waitReady());
        sleepRandom(20, 200);

        // The server of slot 0 dies with calls in its rings; new clients use the one that is left.
        first.kill9();
        client.kill9();
        for (int k = 0; k < 3; ++k) {
            EXPECT_TRUE(callSucceedsWithin(service));
        }

        // Its successor takes the slot over, with whatever was left there.
        first = startServer(service);
        ASSERT_TRUE(first.waitReady());
        for (int k = 0; k < 3; ++k) {
            EXPECT_TRUE(callSucceedsWithin(service));
        }
    }

    first.kill9();
    second.kill9();
    removeShmObjects(service);
}

#endif // __linux__
