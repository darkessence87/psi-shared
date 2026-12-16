// Throughput benchmark of the IPC layer with real separate processes (see README.md).
//
//   <exe> sizes                                  memory and capacity of this build's configuration
//   <exe> micro                                  cost of the primitives (lock, signal, format)
//   <exe> server <service>                       the service; runs until it is killed
//   <exe> sync   <service> <N>                   returning calls, one after another
//   <exe> async  <service> <N> <window> [startAtEpochMs]
//                                                calls with a callback, at most <window> in flight
//                                                (0 = nearly all callback slots)
//   <exe> str    <service> <N> <window> <bytes>  the same with a string argument echoed back
//                                                (0 = nearly the largest that fits)
//   <exe> oneway <service> <N> <chunk>           calls without a result
//   <exe> events <service> <N> <ratePerSec>      events from the server (0 = as fast as it can)
//   <exe> evsub  <service> <seconds>             an extra event subscriber
//   <exe> lat    <service> <N> <bytes> [pauseMs] returning calls with a string of <bytes> there and
//                                                back: calls/s and the time of a call (p50, p99);
//                                                with a pause both sides are asleep before each call
//   <exe> evstr  <service> <N> <bytes>           events with a string of <bytes>, as fast as the
//                                                subscriber takes them (none is lost)
//   <exe> rss    <service>                       memory in use by this client and by the server
//   <exe> report <service>                       rss, lat and evstr for 400 B, 8 KB and 32 KB
//   <exe> burst  <service> <N>                   <N> calls with a callback made at once: the ones
//                                                that cannot be sent wait in the client

//
// run.sh runs the whole set against one executable.

#include "psi/shared/ipc/IPCCallback.h"
#include "psi/shared/ipc/IPCEvent.h"
#include "psi/shared/ipc/client/IClientIPC.hpp"
#include "psi/shared/ipc/client/IEventClientIPC.h"
#include "psi/shared/ipc/server/IEventServerIPC.h"
#include "psi/shared/ipc/server/IServerIPC.h"

#include "psi/shared/os_mutex.h"
#include "psi/shared/os_signal.h"

#ifdef _WIN32


#include <Windows.h>

#include <Psapi.h>
#else
#include <fstream>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <string>
#include <thread>
#include <vector>

using namespace psi::ipc;
using Clock = std::chrono::steady_clock;

enum : uint16_t
{
    CMD_ONEWAY = 1,
    CMD_ECHO,
    CMD_SYNC,
    CMD_STR,
    CMD_COUNT,
    CMD_EMIT,
    CMD_SYNC_STR,
    CMD_EMIT_STR,
    CMD_RSS
};
using U32Cb = IPCCallback<uint32_t>;
using StrCb = IPCCallback<std::string>;

/// Memory of this process that is really in use, in KB: all of it, and the part that is not its
/// own (Linux: pages of files and shared segments it touched; Windows: the working set less the
/// private bytes is not known, so the private bytes are given instead).
struct Rss {
    uint32_t totalKb = 0;
    uint32_t otherKb = 0;
};

static Rss processRss()
{
    Rss rss;
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX pmc {};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc), sizeof(pmc))) {
        rss.totalKb = uint32_t(pmc.WorkingSetSize / 1024);
        rss.otherKb = uint32_t(pmc.PrivateUsage / 1024);
    }
#else
    std::ifstream statm("/proc/self/statm");
    unsigned long long size = 0, resident = 0, shared = 0;
    statm >> size >> resident >> shared;
    const auto pageKb = static_cast<unsigned long long>(sysconf(_SC_PAGESIZE)) / 1024;
    rss.totalKb = uint32_t(resident * pageKb);
    rss.otherKb = uint32_t(shared * pageKb);
#endif
    return rss;
}

#ifdef _WIN32
static const char *const RSS_FORMAT = "%s: working set %.1f MB, private %.1f MB\n";
#else
static const char *const RSS_FORMAT = "%s: resident %.1f MB, of it shared %.1f MB\n";
#endif

static void printRss(const std::string &who, Rss rss)
{
    std::printf(RSS_FORMAT, who.c_str(), rss.totalKb / 1024.0, rss.otherKb / 1024.0);
}

/// PSI_BENCH_IDLE_SPIN_US=<microseconds> overrides how long readers stay awake after a message
/// (see setIdleSpin(); 0 = sleep at once).
template <typename T>
void applyIdleSpin(T &endpoint)
{
#pragma warning(suppress : 4996)
    if (const char *value = std::getenv("PSI_BENCH_IDLE_SPIN_US")) {
        endpoint.setIdleSpin(std::chrono::microseconds(std::atoll(value)));
    }
}

class BenchClient : public client::IClientIPC
{
public:
    explicit BenchClient(const std::string &s)
        : client::IClientIPC(s, nullptr)
        , ev(*this)
        , evStr(*this)
    {
    }
    void oneWay(uint32_t x) { INVOKE_SERVER_FN(CMD_ONEWAY, x); }
    void echo(uint32_t x, U32Cb cb) { INVOKE_SERVER_FN(CMD_ECHO, x, cb); }
    uint32_t sync(uint32_t x) { return INVOKE_SERVER_FN_RETURN<uint32_t>(CMD_SYNC, x); }
    void str(std::string s, StrCb cb) { INVOKE_SERVER_FN(CMD_STR, s, cb); }
    uint64_t count() { return INVOKE_SERVER_FN_RETURN<uint64_t>(CMD_COUNT); }
    void emit(uint32_t n, uint32_t rate) { INVOKE_SERVER_FN(CMD_EMIT, n, rate); }
    client::IEventClientIPC<0, uint32_t> ev;
    std::string syncStr(std::string s) { return INVOKE_SERVER_FN_RETURN<std::string>(CMD_SYNC_STR, s); }
    void emitStr(uint32_t n, uint32_t bytes) { INVOKE_SERVER_FN(CMD_EMIT_STR, n, bytes); }
    uint64_t rss() { return INVOKE_SERVER_FN_RETURN<uint64_t>(CMD_RSS); }
    client::IEventClientIPC<1, std::string> evStr;
};

class BenchServer : public server::IServerIPC<BenchServer>
{
public:
    explicit BenchServer(const std::string &s)
        : server::IServerIPC<BenchServer>(s, nullptr)
        , ev(*this)
        , evStr(*this)
    {
    }
    ~BenchServer() override { stop(); }
    BenchServer &server() override { return *this; }
    server::FnServiceMap<BenchServer> generateFnMap() override
    {
        return {
            {CMD_ONEWAY, &BenchServer::oneWay}, {CMD_ECHO, &BenchServer::echo},   {CMD_SYNC, &BenchServer::sync},
            {CMD_STR, &BenchServer::str},       {CMD_COUNT, &BenchServer::count}, {CMD_EMIT, &BenchServer::emit},
            {CMD_SYNC_STR, &BenchServer::syncStr}, {CMD_EMIT_STR, &BenchServer::emitStr}, {CMD_RSS, &BenchServer::rss},
        };
    }
    void oneWay(uint32_t) { ++m_count; }
    void echo(uint32_t x, U32Cb cb)
    {
        work();
        cb.success(x);
    }
    uint32_t sync(uint32_t x) { return x; }
    void str(std::string s, StrCb cb) { cb.success(s); }
    uint64_t count() { return m_count.load(); }
    void emit(uint32_t n, uint32_t rate)
    {
        std::thread([this, n, rate] {
            const auto t0 = Clock::now();
            for (uint32_t i = 0; i < n; ++i) {
                if (rate) { // spin to the target rate (sleep is too coarse)
                    const auto due = t0 + std::chrono::nanoseconds(uint64_t(i) * 1000000000ull / rate);
                    while (Clock::now() < due) {
                    }
                }
                ev.notify(i);
            }
        }).detach();
    }
    std::string syncStr(std::string s) { return s; }
    uint64_t rss()
    {
        const Rss rss = processRss();
        return (uint64_t(rss.totalKb) << 32) | rss.otherKb;
    }
    /// Events with a string of the given size, as fast as the subscriber takes them: an event
    /// that did not fit into the queue of a client is sent again, so none is lost.
    void emitStr(uint32_t n, uint32_t bytes)
    {
        std::thread([this, n, bytes] {
            const std::string payload(bytes, 'e');
            for (uint32_t i = 0; i < n; ++i) {
                for (;;) {
                    const uint64_t dropped = droppedEvents();
                    if (!evStr.notify(payload)) {
                        return; // too big
                    }
                    if (droppedEvents() == dropped) {
                        break;
                    }
                    std::this_thread::yield();
                }
            }
        }).detach();
    }
    server::IEventServerIPC<0, uint32_t> ev;
    server::IEventServerIPC<1, std::string> evStr;

private:
    /// PSI_BENCH_WORK_US=<microseconds>: what handling one echo call costs the server (a busy loop),
    /// to measure a service whose handlers, not the transport, limit the throughput.
    void work() const
    {
        if (m_workUs > 0) {
            const auto until = Clock::now() + std::chrono::microseconds(m_workUs);
            while (Clock::now() < until) {
            }
        }
    }

    static long long workFromEnv()
    {
#pragma warning(suppress : 4996)
        const char *value = std::getenv("PSI_BENCH_WORK_US");
        return value ? std::atoll(value) : 0;
    }

    const long long m_workUs = workFromEnv();
    std::atomic<uint64_t> m_count {0};
};

static double secSince(Clock::time_point t0)
{
    return std::chrono::duration<double>(Clock::now() - t0).count();
}

/// Returning calls with a string of the given size there and back.
static void runLatency(BenchClient &c, long long n, long long bytes, long long pauseMs)
{
    const long long maxArg = static_cast<long long>(IPCCallT<IPCConfig::User_CallSpace::CALL_SZ>::MAX_ARGS_SZ) - 8;
    const long long maxResult = static_cast<long long>(IPCConfig::User_CallbackSpace::DATA_SIZE) - 12;
    if (bytes > (std::min)(maxArg, maxResult)) {
        std::printf("lat bytes=%lld: does not fit (the largest argument is %lld B, the largest result %lld B)\n", bytes,
                    maxArg, maxResult);
        return;
    }
    const std::string payload(size_t(bytes), 'x');
    std::vector<double> us;
    us.reserve(size_t(n));
    c.syncStr(payload);
    const auto t0 = Clock::now();
    double callSec = 0;
    for (long long i = 0; i < n; ++i) {
        if (pauseMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(pauseMs));
        }
        const auto c0 = Clock::now();
        const std::string back = c.syncStr(payload);
        const double sec = secSince(c0);
        callSec += sec;
        us.push_back(sec * 1e6);
        if (back.size() != payload.size()) {
            std::printf("lat bytes=%lld: wrong result size %zu\n", bytes, back.size());
            return;
        }
    }
    const double total = secSince(t0);
    std::sort(us.begin(), us.end());
    const auto at = [&](double q) { return us[(std::min)(us.size() - 1, size_t(q * double(us.size())))]; };
    if (pauseMs > 0) {
        std::printf("lat bytes=%lld n=%lld pause=%lld ms: p50 %.0f us, p99 %.0f us, max %.0f us\n", bytes, n, pauseMs,
                    at(0.50), at(0.99), us.back());
    } else {
        std::printf("lat bytes=%lld n=%lld: %.0f calls/s, p50 %.1f us, p99 %.1f us, max %.0f us\n", bytes, n,
                    double(n) / total, at(0.50), at(0.99), us.back());
    }
    (void)callSec;
}

/// Events with a string of the given size to this one subscriber.
static void runStringEvents(BenchClient &c, long long n, long long bytes)
{
    const long long maxEvent = static_cast<long long>(IPCConfig::User_EventSpace::EVENT_SZ) - 8;
    if (bytes > maxEvent) {
        std::printf("evstr bytes=%lld: does not fit (the largest event is %lld B)\n", bytes, maxEvent);
        return;
    }
    std::atomic<long long> received {0};
    std::atomic<long long> wrong {0};
    auto sub = c.evStr.subscribe([&](std::string s) {
        if (static_cast<long long>(s.size()) != bytes) {
            ++wrong;
        }
        ++received;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto t0 = Clock::now();
    c.emitStr(uint32_t(n), uint32_t(bytes));
    auto lastChange = Clock::now();
    long long prev = 0;
    while (received.load() < n) {
        const long long now = received.load();
        if (now != prev) {
            prev = now;
            lastChange = Clock::now();
        } else if (secSince(lastChange) > 3.0) {
            break;
        }
        std::this_thread::yield();
    }
    const double s = secSince(t0);
    const long long got = received.load();
    std::printf("evstr bytes=%lld n=%lld: delivered=%lld, wrong=%lld, %.0f events/s (%.1f MB/s)\n", bytes, n, got,
                wrong.load(), double(got) / s, double(got) * double(bytes) / s / 1048576.0);
}

static void printBothRss(BenchClient &c, const std::string &when)
{
    printRss("rss " + when + " client", processRss());
    const uint64_t server = c.rss();
    printRss("rss " + when + " server", Rss {uint32_t(server >> 32), uint32_t(server)});
}

int main(int argc, char **argv)
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunsafe-buffer-usage"
    const std::vector<std::string> args(argv, argv + argc);
#pragma clang diagnostic pop
    const std::string mode = args.size() > 1 ? args[1] : "";
    const std::string svc = args.size() > 2 ? args[2] : "Bench";
    auto arg = [&](size_t i, long long def) { return args.size() > i ? std::stoll(args[i]) : def; };

    if (mode == "micro") {
        const int n = 1000000;
        {
            psi::Mutex m("bench_micro_mtx");
            auto t0 = Clock::now();
            for (int i = 0; i < n; ++i) {
                m.lock();
                m.unlock();
            }
            std::printf("micro mutex lock+unlock: %.0f ns\n", secSince(t0) / n * 1e9);
        }
        {
            psi::Signal s("bench_micro_sig", true);
            auto t0 = Clock::now();
            for (int i = 0; i < n; ++i) {
                s.notify();
            }
            std::printf("micro signal notify: %.0f ns\n", secSince(t0) / n * 1e9);
            t0 = Clock::now();
            for (int i = 0; i < n / 10; ++i) {
                s.notify();
                s.wait(std::chrono::milliseconds(0));
            }
            std::printf("micro signal notify+wait: %.0f ns\n", secSince(t0) / (n / 10) * 1e9);
        }
        {
            auto t0 = Clock::now();
            size_t total = 0;
            for (int i = 0; i < n; ++i) {
                total += std::format("methodId: {}, clientId: {}, callId: {}", 2, 7, i).size();
            }
            std::printf("micro std::format(callInfo): %.0f ns (%zu)\n", secSince(t0) / n * 1e9, total);
        }
        return 0;
    }

    if (mode == "sizes") {
        using Space = IPCChannelSpace;
        std::printf("sizes %.1f MB per server slot | clients=%u | per client: calls %u B, results %u B, events %u B | "
                    "max: call %u B, result %u B, event %u B, calls waiting for a result %u\n",
                    sizeof(Space) / 1048576.0, unsigned(Space::CHANNELS_SIZE), unsigned(Space::CALL_RING_SZ),
                    unsigned(Space::RESULT_RING_SZ), unsigned(Space::EVENT_RING_SZ),
                    unsigned(IPCConfig::User_CallSpace::CALL_SZ), unsigned(IPCConfig::User_CallbackSpace::DATA_SIZE),
                    unsigned(IPCConfig::User_EventSpace::EVENT_SZ),
                    unsigned(IPCConfig::User_CallbackSpace::QUEUE_SIZE));
        return 0;
    }

    if (mode == "evsub") { // an extra event subscriber that only counts
        BenchClient sub(svc);
        applyIdleSpin(sub);
        sub.connect();
        std::atomic<uint64_t> got {0};
        auto s = sub.ev.subscribe([&](uint32_t) { ++got; });
        std::this_thread::sleep_for(std::chrono::seconds(arg(3, 30)));
        std::_Exit(0);
    }

    if (mode == "server") {
        BenchServer s(svc);
        applyIdleSpin(s);
        s.run();
        std::printf("SERVER_UP\n");
        std::fflush(stdout);
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }

    BenchClient c(svc);
    applyIdleSpin(c);
#pragma warning(suppress : 4996)
    if (const char *value = std::getenv("PSI_BENCH_RESULT_SPIN_US")) {
        c.setResultSpin(std::chrono::microseconds(std::atoll(value))); // see setResultSpin(); 0 = off
    }
    if (!c.connect()) {
        std::printf("connect failed\n");
        return 2;
    }
    c.sync(0); // warm-up, also waits for the server

    if (mode == "sync") {
        const long long n = arg(3, 20000);
        auto t0 = Clock::now();
        for (long long i = 0; i < n; ++i) {
            c.sync(uint32_t(i));
        }
        const double s = secSince(t0);
        std::printf("sync n=%lld: %.0f calls/s, %.1f us/call\n", n, double(n) / s, s / double(n) * 1e6);
    } else if (mode == "async" || mode == "str") {
        const long long n = arg(3, 200000);
        long long window = arg(4, 64);
        if (window <= 0) {
            window = IPCConfig::User_CallbackSpace::QUEUE_SIZE - 24;
        }
        long long bytes = mode == "str" ? arg(5, 400) : 0;
        if (mode == "str" && bytes <= 0) { // leaves room for the call / result headers
            bytes = std::min<long long>(IPCConfig::User_CallSpace::CALL_SZ, IPCConfig::User_CallbackSpace::DATA_SIZE) - 72;
        }
        const std::string payload(size_t(bytes), 'x');
        if (mode == "async" && argc > 5) { // synchronized start for several clients
            std::this_thread::sleep_until(std::chrono::system_clock::time_point(std::chrono::milliseconds(arg(5, 0))));
        }
        std::atomic<long long> done {0};
        std::atomic<long long> errors {0};
        long long sent = 0;
        auto t0 = Clock::now();
        while (sent < n) {
            while (sent - done.load(std::memory_order_relaxed) >= window) {
                std::this_thread::yield();
            }
            if (mode == "async") {
                c.echo(uint32_t(sent), U32Cb([&](uint16_t e, std::string, uint32_t) {
                    if (e) {
                        ++errors;
                    }
                    ++done;
                }));
            } else {
                c.str(payload, StrCb([&](uint16_t e, std::string, std::string) {
                    if (e) {
                        ++errors;
                    }
                    ++done;
                }));
            }
            ++sent;
        }
        while (done.load() < n) {
            std::this_thread::yield();
        }
        const double s = secSince(t0);
        std::printf("%s n=%lld window=%lld payload=%zu: %.0f calls/s, errors=%lld\n", mode.c_str(), n, window,
                    payload.size(), double(n) / s, errors.load());
    } else if (mode == "lat") {
        runLatency(c, arg(3, 20000), arg(4, 400), arg(5, 0));
    } else if (mode == "evstr") {
        runStringEvents(c, arg(3, 20000), arg(4, 400));
    } else if (mode == "rss") {
        printBothRss(c, "now");
    } else if (mode == "report") {
        printBothRss(c, "idle");
        for (const long long bytes : {400LL, 8000LL, 32000LL}) {
            runLatency(c, 20000, bytes, 0);
            runLatency(c, 300, bytes, 20);
        }
        for (const long long bytes : {400LL, 8000LL, 32000LL}) {
            runStringEvents(c, 50000, bytes);
        }
        printBothRss(c, "after");
    } else if (mode == "burst") {
        const long long n = arg(3, 10000);
        std::atomic<long long> done {0};
        std::atomic<long long> errors {0};
        const Rss before = processRss();
        const auto t0 = Clock::now();
        for (long long i = 0; i < n; ++i) {
            c.echo(uint32_t(i), U32Cb([&](uint16_t e, std::string, uint32_t) {
                if (e) {
                    ++errors;
                }
                ++done;
            }));
        }
        const double fired = secSince(t0);
        const auto waiting = c.callBacklog();
        const Rss atPeak = processRss();
        while (done.load() < n) {
            std::this_thread::yield();
        }
        const double s = secSince(t0);
        const auto backlog = c.callBacklog();
        std::printf("burst n=%lld: made in %.1f ms, all answered in %.1f ms (%.0f calls/s), errors=%lld\n", n, fired * 1e3,
                    s * 1e3, double(n) / s, errors.load());
        std::printf("burst waiting in the client right after the calls were made: %zu calls, %.1f KB of arguments; "
                    "most: %zu calls, %.1f KB; had to wait: %llu\n",
                    waiting.waiting, double(waiting.waitingBytes) / 1024.0, backlog.peakWaiting,
                    double(backlog.peakBytes) / 1024.0, static_cast<unsigned long long>(backlog.delayed));
        std::printf("burst client memory: before %.1f MB, with the calls waiting %.1f MB, after %.1f MB\n",
                    before.totalKb / 1024.0, atPeak.totalKb / 1024.0, processRss().totalKb / 1024.0);
    } else if (mode == "oneway") {
        const long long n = arg(3, 1000000);
        const long long chunk = arg(4, 2000);
        const uint64_t before = c.count();
        auto t0 = Clock::now();
        double pushSec = 0;
        for (long long i = 0; i < n;) {
            auto p0 = Clock::now();
            for (long long k = 0; k < chunk && i < n; ++k, ++i) {
                c.oneWay(uint32_t(i));
            }
            pushSec += secSince(p0);
            c.sync(0); // barrier: the queue is FIFO, so everything before it is processed
        }
        const double s = secSince(t0);
        const uint64_t got = c.count() - before;
        std::printf("oneway n=%lld chunk=%lld: %.0f calls/s end-to-end, push cost %.0f ns/call, delivered=%llu\n", n,
                    chunk, double(n) / s, pushSec / double(n) * 1e9, static_cast<unsigned long long>(got));
    } else if (mode == "events") {
        const uint32_t n = uint32_t(arg(3, 200000));
        const uint32_t rate = uint32_t(arg(4, 0));
        std::atomic<uint32_t> received {0};
        std::atomic<uint32_t> last {0};
        auto sub = c.ev.subscribe([&](uint32_t i) {
            ++received;
            last = i;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        auto t0 = Clock::now();
        c.emit(n, rate);
        auto lastChange = Clock::now();
        uint32_t prev = 0;
        double lastSec = 0;
        while (last.load() != n - 1) {
            const uint32_t now = received.load();
            if (now != prev) {
                prev = now;
                lastChange = Clock::now();
                lastSec = secSince(t0);
            } else if (secSince(lastChange) > 1.0) {
                break; // the tail was dropped
            }
            std::this_thread::yield();
        }
        const double s = last.load() == n - 1 ? secSince(t0) : lastSec;
        const uint32_t got = received.load();
        std::printf("events n=%u rate=%u: delivered=%u (%.1f%% lost), %.0f events/s received\n", n, rate, got,
                    100.0 * (n - got) / n, got / s);
    }
    std::fflush(stdout);
    std::_Exit(0);
}
