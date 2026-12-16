# IPC throughput benchmark

Measures calls and events between real separate processes: one or more servers of one service,
one or more clients.

## Build

The example targets are built with the rest of the project (`PSI_BUILD_EXAMPLES`):

| Executable | Clients | Largest call / result | Queues per client (calls + results + events) | Shared memory per server |
|---|---|---|---|---|
| `PSI_EXAMPLE_2.0_IPC_Benchmark` (default) | 32 | 512 B | 64 + 64 + 128 KB | 8 MB |
| `..._Q2048_D512` | 32 | 512 B | 128 + 128 + 128 KB | 12 MB |
| `..._Q1024_D2048` | 32 | 2048 B | 256 + 256 + 128 KB | 20 MB |
| `..._Q2048_D2048_C64` | 64 | 2048 B | 512 + 512 + 128 KB | 72 MB |

The system really allocates only the channels that are in use (0.26 MB per client with the
default configuration). The configuration is a compile-time choice (`PSI_IPC_CONFIG`), so the
variants compile the library sources themselves with `BenchConfig.h` force-included. It does not
change the speed; it sets the largest call and how much can wait in the queues.

## Run

```
bash run.sh <path-to-benchmark-exe> [full]
```

Works on Linux and in Git Bash on Windows. `full` adds the scaling runs: 4/8/16 event
subscribers, 1/2/4/8 clients against 1, 2 and 4 servers, and 1/2/4/8 servers whose handlers cost
20 us per call. The modes of the executable are listed at the top of `EntryPoint.cpp`.

Two environment variables change what is measured:

* `PSI_BENCH_IDLE_SPIN_US=<n>`: how long readers stay awake after a message (`setIdleSpin()`);
  0 = sleep at once.
* `PSI_BENCH_WORK_US=<n>`: CPU time the server spends on each call with a callback.

## Results

One machine with 20 logical cores; Windows 11, and Linux in Docker Desktop (a WSL2 virtual
machine). Single runs, about ±10 %. "Before" is v0.0.13, where all clients of a service shared
three memory areas, each behind a cross-process lock.

| One client, one server | Windows before | Windows now | Linux before | Linux now |
|---|---|---|---|---|
| Call with a callback, up to 64 in flight | 132 k/s | 1.4 M/s | 476 k/s | 1.3 M/s |
| Call with a callback, one at a time | 83 k/s | 860 k/s | 25 k/s | 920 k/s |
| Returning (synchronous) call | 77 k/s, 13 us | 640 k/s, 1.6 us | 15 k/s, 65 us | 190 k/s, 5.3 us |
| Call with a callback, 400 B argument | 115 k/s | 1.2 M/s | 374 k/s | 1.2 M/s |
| Call without a result | 850 k/s | 7 - 15 M/s | 9.2 M/s | 10 - 15 M/s |

Events are sent as fast as the server can raise them; a subscriber that is slower loses the
excess (with one subscriber the server raises about 20 M/s and 10 - 25 % are lost; from 4
subscribers on nothing was lost):

| Event subscribers (events/s received by each) | Windows before | Windows now | Linux before | Linux now |
|---|---|---|---|---|
| 4 | 47 k/s | 4.5 M/s | 43 k/s | 4.1 M/s |
| 8 | 38 k/s | 2.4 M/s | 41 k/s | 2.4 M/s |
| 16 | 36 k/s | 1.3 M/s | 37 k/s | 1.2 M/s |

### Configurations

The speed is the same in all four (differences are within the noise); what grows is how much
fits. Windows / Linux:

| | default | `Q2048_D512` | `Q1024_D2048` | `Q2048_D2048_C64` |
|---|---|---|---|---|
| Call with a callback, up to 64 in flight | 1.6 / 1.3 M/s | 1.5 / 1.3 M/s | 1.5 / 1.3 M/s | 1.5 / 1.2 M/s |
| The same, 8 clients, total | 5.7 / 7.5 M/s | 6.2 / 8.0 M/s | 5.8 / 8.6 M/s | 5.7 / 7.9 M/s |
| 400 B argument | 1.3 / 1.1 M/s | 1.3 / 1.0 M/s | 1.3 / 1.1 M/s | 1.3 / 1.1 M/s |
| Largest argument | 440 B: 1.3 / 1.1 M/s | 440 B: 1.2 / 1.1 M/s | 1976 B: 1.2 / 0.85 M/s | 1976 B: 1.1 / 0.81 M/s |
| Calls of one client waiting for a result | 1024 | 2048 | 1024 | 2048 |
| Small calls that fit into one client's queue at once | 3 200 | 6 500 | 13 000 | 26 000 |

A burst above the last row loses calls (`Call queue is full`) unless the server reads at that
moment. After all four variants ran with 8 clients each, 16 MB of `/dev/shm` were in use: the
size of the segment (8 - 72 MB) is address space, not memory taken.

### Big messages: the 32 KB configuration

`PSI_EXAMPLE_2.0_IPC_Benchmark_32K` links the prebuilt `psi-shared-32k` (calls, results and
events up to 32 KB; 16 clients; 2 MB + 2 MB + 2 MB queues per client; 96 MB of address space per
server). `<exe> report <service>` against a running `<exe> server <service>` prints this table
for the configuration of the executable. One client, one server; a returning call carries a
string of the given size there and back.

| Returning call (calls/s, p50 / p99) | Windows default | Windows 32 KB | Linux default | Linux 32 KB |
|---|---|---|---|---|
| 400 B | 463 k/s, 1.8 / 4.3 us | 389 k/s, 2.1 / 6.3 us | 167 k/s, 3.9 / 36 us | 109 k/s, 4.2 / 46 us |
| 8 KB | does not fit | 179 k/s, 4.5 / 23 us | does not fit | 49 k/s, 19 / 59 us |
| 32 KB | does not fit | 30 k/s, 22 / 141 us | does not fit | 32 k/s, 29 / 77 us |

Those calls follow one another at once, so both sides are awake. When calls are rare (here one
every 20 ms) both sides sleep and a call costs two wake-ups; its size hardly matters:

| Returning call after a pause (p50 / p99) | Windows default | Windows 32 KB | Linux default | Linux 32 KB |
|---|---|---|---|---|
| 400 B | 98 / 180 us | 97 / 198 us | 187 / 352 us | 195 / 386 us |
| 8 KB | does not fit | 106 / 210 us | does not fit | 211 / 467 us |
| 32 KB | does not fit | 143 / 263 us | does not fit | 234 / 444 us |

Events with a string, one subscriber, as fast as the subscriber takes them (none lost):

| Event | Windows default | Windows 32 KB | Linux default | Linux 32 KB |
|---|---|---|---|---|
| 400 B | 5.1 M/s | 5.0 M/s | 8.4 M/s | 6.0 M/s |
| 8 KB | does not fit | 1.07 M/s | does not fit | 1.40 M/s |
| 32 KB | does not fit | 266 k/s | does not fit | 324 k/s |

Memory really in use by a process (Windows: working set; Linux: resident), before any load and
after all the runs above, which fill the three queues of the client's channel completely:

| | Windows default | Windows 32 KB | Linux default | Linux 32 KB |
|---|---|---|---|---|
| Server, idle / after | 5.1 / 5.4 MB | 7.1 / 13.2 MB | 3.9 / 3.9 MB | 5.9 / 11.9 MB |
| Client, idle / after | 5.2 / 5.8 MB | 7.1 / 13.6 MB | 3.9 / 4.2 MB | 5.6 / 11.4 MB |
| Segment, address space | 8 MB | 96 MB | 8 MB | 96 MB |
| Segment, really allocated after the runs | | | 0.3 MB | 6.3 MB |

The 6 MB of the segment are the same pages in both processes: they are counted in each
process's number but exist once.

### Bursts: more calls at once than the queues take

`<exe> burst <service> <N>` makes N calls with a callback without waiting for any result. Only
1024 calls of a client (512 in the 32 KB configuration) may wait for a result at a time; the
rest waits in the client and follows as results come back. Here the server's handler costs
20 us (`PSI_BENCH_WORK_US=20`), so it sets the pace: about 48 000 calls/s.

| Calls made at once | Windows | Linux | Waited in the client | Client memory while they waited |
|---|---|---|---|---|
| 10 000 | all answered in 205 ms | all answered in 207 ms | about 9 000 | +5 MB / +2.5 MB |
| 100 000 | all answered in 2.05 s | all answered in 2.05 s | about 99 000 | +39 MB / +26 MB |

No call failed, in either configuration. A waiting call takes 0.3 - 0.5 KB (its arguments,
20 bytes here, are the smallest part; the rest is the callback and its bookkeeping). With a
server that answers at once nothing waits: 10 000 calls are made and answered in 7 ms.

### More clients

Calls with a callback, up to 64 in flight per client, total of all clients. Before, every client
made the others slower; now the total grows until the server thread is busy all the time, and
then with the number of servers:

| Clients | Windows before | Windows, 1 server | Windows, 2 servers | Linux before | Linux, 1 server | Linux, 2 servers |
|---|---|---|---|---|---|---|
| 1 | 132 k/s | 1.6 M/s | 1.4 M/s | 476 k/s | 1.4 M/s | 1.3 M/s |
| 2 | 60 k/s | 2.8 M/s | 2.8 M/s | 429 k/s | 2.5 M/s | 2.5 M/s |
| 4 | 52 k/s | 4.5 M/s | 5.4 M/s | 271 k/s | 4.7 M/s | 4.7 M/s |
| 8 | 35 k/s | 5.3 M/s | 10.0 M/s | 95 k/s | 8.1 M/s | 9.2 M/s |

With handlers that do nothing, as here, the clients are the limit most of the time: more servers
help only where one server thread is saturated (8 clients). With 8 clients and 4 servers the
machine runs out of cores (8.4 M/s on both systems).

### More servers

The usual case is the opposite: the handlers cost more than the transport. With a handler that
takes 20 us of CPU, one server thread can do at most 50 000 calls a second, and every further
server process of the same service adds as much (4 clients, total):

| Servers | Windows | Linux |
|---|---|---|
| 1 | 49 k/s | 48 k/s |
| 2 | 98 k/s | 97 k/s |
| 4 | 196 k/s | 196 k/s |
| 8 | 391 k/s | 388 k/s |

Before, further servers on a service gave nothing (they shared one queue and its locks).

### Since v0.0.14: 1 MB messages, and calls after a pause

The numbers in the sections above were taken before v0.0.14. Two things changed since.

**The client waits for the result of a call it has just sent** (`setResultSpin()`, 200 us by
default; `PSI_BENCH_RESULT_SPIN_US=0` turns it off here). A call with a result wakes the reader of
its client at once, and the reader and the calling thread look for the result for a moment before
they sleep. One client, one server, a returning call with 400 B there and back:

| | Windows off | Windows on | Linux off | Linux on |
|---|---|---|---|---|
| After a 20 ms pause, p50 | 107 us | 75 us | 186 - 193 us | 146 - 163 us |
| After a 20 ms pause, p99 | 214 - 230 us | 186 - 190 us | 364 us | 380 - 486 us |
| Back to back | 684 k/s, 1.5 us | 705 k/s, 1.4 us | 228 k/s, 4.4 us | 704 k/s, 1.4 us |
| Calls with a callback, up to 64 in flight | 1.35 - 1.42 M/s | 1.39 - 1.49 M/s | 1.25 - 1.29 M/s | 1.17 - 1.32 M/s |

What is left after a pause is the wake-up of the sleeping server thread, which on this machine
(Linux in a WSL2 virtual machine) is most of the 150 us; the tail (p99) did not get better.

**The 1 MB configuration** (`PSI_EXAMPLE_2.0_IPC_Benchmark_1M`, library `psi-shared-1m`: 8
clients, 4 MB + 4 MB + 4 MB queues per client, 96 MB of address space per server) next to the
32 KB one. A returning call carries a string of the given size there and back (p50 / p99):

| Returning call | Windows 32 KB | Windows 1 MB | Linux 32 KB | Linux 1 MB |
|---|---|---|---|---|
| 400 B, back to back | 448 k/s, 2.0 / 5 us | 457 k/s, 1.8 / 5.5 us | 541 k/s, 1.5 / 5 us | 505 k/s, 1.6 / 6 us |
| 32 KB, back to back | 22 k/s, 21 / 145 us | 22 k/s, 22 / 146 us | 71 k/s, 13 / 34 us | 70 k/s, 13 / 33 us |
| 1 MB, back to back | does not fit | 430 /s, 2.2 / 2.7 ms | does not fit | 395 /s, 2.5 / 3.0 ms |
| 400 B, after a 20 ms pause | 84 / 200 us | 84 / 183 us | 160 / 390 us | 167 / 430 us |
| 32 KB, after a 20 ms pause | 266 / 452 us | 259 / 450 us | 195 / 420 us | 203 / 527 us |
| 1 MB, after a 20 ms pause | does not fit | 2.7 / 3.6 ms | does not fit | 3.2 / 4.3 ms |

| Event, one subscriber, none lost | Windows 32 KB | Windows 1 MB | Linux 32 KB | Linux 1 MB |
|---|---|---|---|---|
| 400 B | 6.1 M/s | 6.6 M/s | 9.6 M/s | 10.1 M/s |
| 32 KB | 313 k/s | 167 k/s | 286 k/s | 315 k/s |
| 1 MB | does not fit | 7.4 k/s | does not fit | 7.8 k/s |

| Memory | Windows 32 KB | Windows 1 MB | Linux 32 KB | Linux 1 MB |
|---|---|---|---|---|
| Server, idle / after the runs | 7.2 / 13.2 MB | 9.2 / 24.1 MB | 5.6 / 11.6 MB | 7.8 / 20.8 MB |
| Client, idle | 7.3 MB | 9.3 MB | 5.6 MB | 7.8 MB |
| Segment really allocated after the runs (one client) | | | 6.2 MB | 12.3 MB |

Small messages cost the same in both configurations. The runs fill the three queues of the
client's channel completely, so "after" is the most one client costs: 6 MB of shared memory with
32 KB, 12 MB with 1 MB, counted in the server and in that client. A process also has a buffer of
the size of a queue (2 MB / 4 MB), which is the difference in the idle numbers.

### Staying awake after a message

Readers keep looking for the next message for a short time before they sleep (50 us, growing up
to 1 ms while they are woken right after falling asleep). Linux, `PSI_BENCH_IDLE_SPIN_US=0`
against the default:

| | Sleep at once | Default |
|---|---|---|
| Returning call | 21 k/s, 48 us | 190 k/s, 5.3 us |
| Events, 8 subscribers | 43 k/s | 2.4 M/s |
| Call with a callback, up to 64 in flight | 1.7 M/s | 1.3 M/s |

A busy stream does not need it (the readers never get to sleep); one-at-a-time traffic and
fan-out to many readers depend on it.
