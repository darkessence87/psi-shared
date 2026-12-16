# Description
This library is used for communication between processes (IPC) in a scope of single machine using shared memory approach.

Every client of a service has a [channel](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc/space/ChannelSpace.h) of its own in the shared memory, made of three queues:
* calls: written by the client, read by the server
* results: written by the server, read by the client
* events: written by the server, read by the client

Each queue has exactly one writing and one reading process, so no cross-process lock is taken on the way of a call, a result or an event, and clients do not slow each other down.
IPCServer and IPCClient have to implement same interface (see example below).

## Scaling
* **More clients.** Up to 32 live clients per service with the default configuration (16 with the 32 KB one, 8 with the 1 MB one, at most 64 with a configuration of your own). Their calls are served independently, so the total throughput grows with the number of clients until the server thread is saturated.
* **More servers.** Up to 8 server processes can serve one service at the same time: start another process with the same service name, nothing else is needed. Clients find the servers by themselves, also the ones started later, and send their calls to them in turn. A call is answered by the server that received it. A server that stops gets no more calls; a call already sent to it is answered by the server that next takes its place, or times out.
* **What several servers do not give.** Calls of one client are executed in order only within one server, so servers that share a service must not depend on the order of calls or on state kept in one process. An event reaches the clients from the server that raised it.

Measured throughput and how to measure it on your machine: [2.0_IPC_Benchmark](https://github.com/darkessence87/psi-shared/tree/master/psi/examples/2.0_IPC_Benchmark).

## Limits and what happens at them
| Limit | Default | 32 KB configuration | 1 MB configuration | At the limit |
|---|---|---|---|---|
| Live clients of a service | 32 | 16 | 8 | `connect()` returns false, calls fail with `TransportFailure` |
| Servers of a service | 8 | 8 | 8 | the extra server does not serve (`slot()` is empty) |
| Arguments of one call | 494 bytes | 32 750 bytes | 1 048 558 bytes | the call is rejected on the client (`InvalidPayload`, `call arguments are too big`) |
| Values of one result | 506 bytes | 32 762 bytes | 1 048 570 bytes | the call fails with `InvalidPayload` (`Result is too big`), the server logs it |
| Arguments of one event | 512 bytes | 32 768 bytes | 1 048 576 bytes | the event is not sent: `notify()` returns false, the server logs it |
| Calls of one client not yet read by the server | 64 KB | 2 MB | 4 MB | the next calls wait in the client |
| Calls of one client waiting for a result | 1024 | 512 | 512 | the next calls wait in the client |
| Calls waiting in the client | 100 000 calls, 64 MB | the same | the same | the call fails at once (`Call queue is full`, `Not enough space for callback processing`) |
| Results not yet read by a client | 64 KB | 2 MB | 4 MB | nothing is lost: the server keeps them until the client reads (up to 4096 / 2048 / 2048 results; a client that reads nothing for that long loses the next ones, logged) |
| Events not yet read by a client | 128 KB | 2 MB | 4 MB | the event is lost for that client only; the server counts it and the client is told how many it missed (see below) |
| Shared memory of one server (address space) | 8 MB | 96 MB | 96 MB | |

The sizes are those of the serialized data: a number takes its own size, a string or a vector 8 bytes more than its content.

The limits are also in code, so a program need not repeat the numbers ([Limits.h](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc/Limits.h)):
```cpp
#include "psi/shared/ipc/Limits.h"
using namespace psi::ipc;

static_assert(limits::MAX_EVENT >= 32768);                 // MAX_CALL_ARGS, MAX_RESULT, MAX_EVENT, MAX_CLIENTS, ...
size_t bytes = limits::serializedSize(id, text, numbers);  // what these values take in a message
if (!limits::fitsEvent(id, text, numbers)) { /* split it */ }   // also fitsCall(), fitsResult()
```

A queue holds records of their real size: a 64 KB queue takes about 3000 calls with a small argument, a 2 MB queue 64 calls of 32 KB, a 4 MB queue 3 calls of 1 MB. The system really allocates only the memory that was used: an idle channel takes nothing, a channel through which the largest messages went takes its three queues.

## What a call can end with
Every call with a callback or a returned value ends exactly once: with its result or with one of these errors (a returning call throws `std::runtime_error` with the message).

| Error | When |
|---|---|
| `Timeout` | no answer within 10 seconds of the call being made (no server, a server that is busy or gone) |
| `TransportFailure` | the client is not connected, has no channel, was disconnected while the call waited, or too many calls already wait in it |
| `InvalidPayload` | the arguments or the result are too big; the server has no such method; the server cannot read the arguments, or the client the result (the two were built from different versions of the interface) |
| `ServerError` | the handler of the call threw an exception (its text is the message); the server goes on |

A call without a result that the server cannot execute is only logged by the server.

## Lifetime rules
* **Server.** Clients see a server as available from `run()` until `stop()` or its destruction. The server thread calls the handlers of your class, so **call `stop()` first thing in the destructor of the class that has the handlers**; without it the thread may still be in a handler while the members of your class are destroyed. Calls made while no server runs wait for the first one that does.
* **Client.** A call with a result needs a connected client (`connect()`): the reader thread is what takes results and ends calls whose time is up. Calls without a result can be made at any time, also right before the client is destroyed: the server executes what a client left in its queue.
* **Callbacks without a loop** (results, timeouts, events, the availability attribute) run on the client's reader thread. From there do not call `disconnect()`, do not destroy the client and do not make a returning call: the thread would wait for itself. With a loop they run on the loop.
* **Service names** are 1 to 100 characters: letters, digits, `_`, `-` and `.`. Anything else is refused when the client or server is created.

## Bursts of calls
A client may make more calls at once than the two limits above let through. The calls that cannot be sent wait in the client and are sent as soon as there is room, in the order in which they were made, so a caller need not know the limits or slow itself down.
* The time limit of a call (10 seconds) counts from the moment the call was made, also while it waits. A burst that the server cannot work off in that time ends in timeouts for its last calls.
* `setCallBacklogLimit(calls, bytes)` changes how much may wait (default 100 000 calls and 64 MB of arguments); a call above it fails at once. `setCallBacklogLimit(0, 0)` makes every call that cannot be sent fail at once.
* Waiting calls mean that the server does not keep up: `delayedCalls()` counts them, `callBacklog()` tells how many wait now and how many waited at most, and the client reports them on stderr (at most every 5 seconds).
* Calls wait only in a connected client: its reader thread sends them. When the client disconnects, the waiting calls fail like the sent ones (`TransportFailure`); waiting calls without a result are dropped and reported.

## Events a client missed
A server never waits for a client. An event that does not fit into the events queue of a client (the client reads too slowly, or its thread is busy in a callback) is not delivered to that client; the other clients get it.
* The client is told: `setDroppedEventsHandler([](uint64_t dropped) { ... })` is called with the number of events lost since it was last called, after the events that arrived before them. A client that mirrors the state of the server asks for the state again there. `droppedEvents()` is the total.
* The number counts the events the client listens to; which events they were is not known.
* The server counts them too (`droppedEvents()`, `stats().eventsDropped`), and both sides report them on stderr (at most once a second).

## Statistics
One call returns everything a metrics endpoint needs; both may be called from any thread.
* `server.stats()`: `callsServed`, `resultsSent`, `resultsDropped`, `resultsWaiting`, `eventsSent`, `eventsDropped`, `liveClients`, `callBytesWaiting`, `fullestCallQueueBytes`, `callQueueBytes`.
* `client.stats()`: `calls`, `callsRefused`, `results`, `timeouts`, `waitingForResult`, `backlog` (the calls waiting in the client), `events`, `eventsDropped`, `liveServers`, `callQueueBytesUsed`, `callQueueBytes`.

`server.stats()` asks the system once per client whether the client is alive: call it now and then, not per call.

## Namespaces
The environment variable `PSI_IPC_NAMESPACE` puts a prefix into the name of every system object of IPC (shared memory, semaphores, lock files). Processes started with different values do not see each other, even when their services have the same name: two test runs or two installations on one machine (or in containers that share the IPC namespace of the host) stay apart.
* A namespace is up to 32 characters: letters, digits, `_`, `-` and `.`. With a value that is not such a name no client or server works (the reason is printed).
* Without the variable nothing changes: the names are the ones of the versions before.
* `psi::ipc::setIpcNamespace("name")` sets it from code instead ([Namespace.h](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc/Namespace.h)); a client or server keeps the namespace it was created in.

## Configurations
The limits are a compile-time choice, and the library is built with it too (see [ipc_config.h](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc_config.h)):

| Configuration | Library | Compile definition |
|---|---|---|
| `IPCConfig_Default` | `psi-shared` | none |
| `IPCConfig_32K` | `psi-shared-32k` | `PSI_IPC_CONFIG_32K` |
| `IPCConfig_1M` | `psi-shared-1m` | `PSI_IPC_CONFIG_1M` |

To use the 32 KB configuration, define `PSI_IPC_CONFIG_32K` for every source file that includes psi-shared headers and link `psi-shared-32k` instead of `psi-shared`; the 1 MB configuration likewise with `PSI_IPC_CONFIG_1M` and `psi-shared-1m`. A program compiled for one configuration and linked with the library of another is refused when it creates a client or a server (the reason is printed; the client has no channel, the server has no slot). For other limits define `PSI_IPC_CONFIG` to a type of your own and build the library with the same definition.

Messages cost the same in every configuration; only a bigger message costs more: it is copied several times on its way (a call of 1 MB with a result of 1 MB takes about 3 ms), so this is a transport for messages, not for files. What a bigger configuration costs is memory: a queue that the largest messages went through is real memory from then on (up to 12 MB per client and server with the 1 MB configuration).

A server sends an event only to the clients that listen to it, and never waits for a client.

## CPU use
A reader (the server thread, a client's reader thread) that has just received something keeps looking for the next message for 50 microseconds before it sleeps. In a stream of messages this saves the system calls of sleeping and waking, which is most of the cost of a call. The time grows by itself (up to 1 millisecond) while the reader is woken right after falling asleep, and shrinks back when messages get rare. Idle processes sleep and use no CPU. `setIdleSpin()` on the client and on the server changes the base time; 0 turns the waiting off (lowest CPU use, several microseconds more per message when they come one at a time).

After a pause everything sleeps: the server thread, the reader thread of the client and the thread that waits for a returned value. So a call with a result wakes the reader of its client at once, while the server is still waking up, and the reader and the caller look for the result for up to 200 microseconds before they sleep: of three wake-ups of the system one is left, the one of the server. The price is a busy core until the result comes, at most 200 microseconds per call. `setResultSpin()` on the client changes the time; 0 turns it off.

## Restarts, crashes and leftovers in /dev/shm (Linux)
Shared memory objects outlive the processes that use them, so a server or client may start with
the previous run's objects still present. This is handled without any cleanup by the application:
* No process holds a lock while it works with a queue, so a process that is killed, crashes or
  calls `exit()` cannot block the others. A message it was writing is not seen by the reader.
* A restarted server continues with its predecessor's queues: calls that were not read yet are
  executed.
* The channel of a client that is gone (killed, or exited without destroying its client) is
  reused by the next client (`[IClientIPC] channel N ... taking it over`). Results meant for the
  previous owner are ignored.
* A killed server is detected by the clients within a second (`isServerAvailableAttribute()`), a
  stopped one at once.
* A segment whose size does not match the build's layout (left by another psi version, or by a
  process that died while creating it) is replaced (`[psi::shared] replaced shared memory object`).

All processes that talk to one service must use the same psi version and the same
configuration: the layout of the shared memory depends on both. A segment is removed when the
last process attached to it exits normally (after a kill it stays and is reused by the next run).
The small lock and signal files (`psi.mtx.*`, `psi.ipc.*`, `sem.psi.ipc.*`) stay; they are
reused by the next run.

What is left can be listed and removed ([Maintenance.h](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc/Maintenance.h)):
* `psi::ipc::listSystemObjects()` returns, per service, the names of its objects, the memory
  they take and whether a live process uses the service.
* `psi::ipc::removeStaleObjects()` removes the objects of every service that no live process
  uses (`removeStaleObjects("name")`: of one namespace only). Services in use are never touched.
  Call it before the processes start (a container's entry point, the beginning of a test run),
  not while a process of a service that is not in use yet may be starting.
* The example [3.0_IPC_Objects](https://github.com/darkessence87/psi-shared/tree/master/psi/examples/3.0_IPC_Objects)
  is both as a program: without arguments it lists, with `--remove` it removes.

Windows removes an object with its last user: there is nothing to list or to remove.

## Known limits of the design
* **Linux, `/dev/shm`.** The memory of a segment is taken from `/dev/shm` when it is first used. If `/dev/shm` is full at that moment the process is killed by SIGBUS: give it room for the segments in use (Docker's default is 64 MB; one server of the 32 KB or 1 MB configuration with all its clients busy uses up to 96 MB).
* **One user.** The system objects of a service are created for their owner only and are not removed. A service started once under another user (for example with `sudo`) cannot be used by the others until the objects in `/dev/shm` are removed. On Windows a service and a desktop program in different sessions do not see each other.
* **One build.** Arguments travel as the bytes of the values: both sides must be built with the same compiler settings and the same interface. A mismatch is detected only where the sizes differ (`InvalidPayload`). Pointers and views (`const char*`, `std::string_view`) compile as arguments but carry no data: pass `std::string`.
* **`fork()` without `exec`.** A child keeps the lease of its parent: a server that forks and exits still looks alive.
* **Removing an event listener** does not wait for a callback of it that is running on another thread.

Acceptable function definitions ([details](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc/server/MemberFnWrapper.h)):
* void call ( ) *// without arguments*
* void call ( serializable_param... ) *// with any number of serializable arguments*
* void call ( serializable_callback ) *// with only serializable callback*
* void call ( serializable_param... , serializable_callback ) *// with any number of serializable arguments and serializable callback in the end*
* serializable_param call ( ) *// serializable return value, without arguments*
* serializable_param call ( serializable_param... ) *// serializable return value,  with any number of serializable arguments*
> serializable_param: any object for which 'serialization' template specialized
> 
> serializable_callback: function with arguments of any object(s) for which 'serialization' template specialized

# Usage examples
- [1.0_Simple_SharedMemory](https://github.com/darkessence87/psi-shared/tree/master/psi/examples/1.0_Simple_SharedMemory)
- [2.0_IPC_Benchmark](https://github.com/darkessence87/psi-shared/tree/master/psi/examples/2.0_IPC_Benchmark)
- [3.0_IPC_Objects](https://github.com/darkessence87/psi-shared/tree/master/psi/examples/3.0_IPC_Objects)
