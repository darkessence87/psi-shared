# Description
This library is used for communication between processes (IPC) in a scope of single machine using shared memory approach.

Every client of a service has a [channel](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc/space/ChannelSpace.h) of its own in the shared memory, made of three queues:
* calls: written by the client, read by the server
* results: written by the server, read by the client
* events: written by the server, read by the client

Each queue has exactly one writing and one reading process, so no cross-process lock is taken on the way of a call, a result or an event, and clients do not slow each other down.
IPCServer and IPCClient have to implement same interface (see example below).

## Scaling
* **More clients.** Up to 32 live clients per service with the default configuration (16 with the 32 KB one, at most 64 with a configuration of your own). Their calls are served independently, so the total throughput grows with the number of clients until the server thread is saturated.
* **More servers.** Up to 8 server processes can serve one service at the same time: start another process with the same service name, nothing else is needed. Clients find the servers by themselves, also the ones started later, and send their calls to them in turn. A call is answered by the server that received it. A server that stops gets no more calls; a call already sent to it is answered by the server that next takes its place, or times out.
* **What several servers do not give.** Calls of one client are executed in order only within one server, so servers that share a service must not depend on the order of calls or on state kept in one process. An event reaches the clients from the server that raised it.

Measured throughput and how to measure it on your machine: [2.0_IPC_Benchmark](https://github.com/darkessence87/psi-shared/tree/master/psi/examples/2.0_IPC_Benchmark).

## Limits and what happens at them
| Limit | Default | 32 KB configuration | At the limit |
|---|---|---|---|
| Live clients of a service | 32 | 16 | `connect()` returns false, calls fail with `TransportFailure` |
| Servers of a service | 8 | 8 | the extra server does not serve (`slot()` is empty) |
| Size of one call (all arguments) | 512 bytes | 32 KB | the call is rejected on the client (`InvalidPayload`, `call arguments are too big`) |
| Size of one result | 512 bytes | 32 KB | the call fails with `InvalidPayload` (`Result is too big`), the server logs it |
| Size of one event | 512 bytes | 32 KB | the event is not sent: `notify()` returns false, the server logs it |
| Calls of one client not yet read by the server | 64 KB | 2 MB | the call fails at once (`Call queue is full`) |
| Calls of one client waiting for a result | 1024 | 512 | the call fails at once (`Not enough space for callback processing`) |
| Results not yet read by a client | 64 KB | 2 MB | nothing is lost: the server keeps them until the client reads |
| Events not yet read by a client | 128 KB | 2 MB | the event is lost for that client only; the server counts it (`droppedEvents()`) and reports it on stderr |
| Shared memory of one server (address space) | 8 MB | 96 MB | |

The sizes are those of the serialized data: a string or a vector takes 8 bytes more than its content. A string or vector with more than 65535 elements is never sent.

A queue holds records of their real size: a 64 KB queue takes about 3000 calls with a small argument, a 2 MB queue 64 calls of 32 KB. The system really allocates only the memory that was used: an idle channel takes nothing, a channel through which the largest messages went takes its three queues.

## Configurations
The limits are a compile-time choice, and the library is built with it too (see [ipc_config.h](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc_config.h)):

| Configuration | Library | Compile definition |
|---|---|---|
| `IPCConfig_Default` | `psi-shared` | none |
| `IPCConfig_32K` | `psi-shared-32k` | `PSI_IPC_CONFIG_32K` |

To use the 32 KB configuration, define `PSI_IPC_CONFIG_32K` for every source file that includes psi-shared headers and link `psi-shared-32k` instead of `psi-shared`. A program compiled for one configuration and linked with the library of the other is refused when it creates a client or a server (the reason is printed; the client has no channel, the server has no slot). For other limits define `PSI_IPC_CONFIG` to a type of your own and build the library with the same definition.

Messages cost the same in both configurations; only a bigger message costs more (it is copied).

A server sends an event only to the clients that listen to it, and never waits for a client.

## CPU use
A reader (the server thread, a client's reader thread) that has just received something keeps looking for the next message for 50 microseconds before it sleeps. In a stream of messages this saves the system calls of sleeping and waking, which is most of the cost of a call. The time grows by itself (up to 1 millisecond) while the reader is woken right after falling asleep, and shrinks back when messages get rare. Idle processes sleep and use no CPU. `setIdleSpin()` on the client and on the server changes the base time; 0 turns the waiting off (lowest CPU use, several microseconds more per message when they come one at a time).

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
The small lock and signal files (`psi.mtx.*`, `psi.ipc.*`, `sem.psi.ipc.*`) are never removed;
they are reused by the next run.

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
