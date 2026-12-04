# Description
This library is used for communication between processes (IPC) in a scope of single machine using shared memory approach.

It consists of 3 spaces for data transfer:
* [call space](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc/space/CallSpace.h): is written by clients, is read by server
* [callback space](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc/space/CallbackSpace.h): is read by clients, is written by server
* [event space](https://github.com/darkessence87/psi-shared/blob/master/psi/include/psi/shared/ipc/space/EventSpace.h): is read by clients, is written by server

Synchronization is done using robust process-shared mutexes on Linux and named mutexes on Windows.
IPCServer and IPCClient have to implement same interface (see example below).

## Restarts, crashes and leftovers in /dev/shm (Linux)
Shared memory objects outlive the processes that use them, so a server or client may start with
the previous run's objects still present. This is handled without any cleanup by the application:
* A process that is killed, crashes or calls `exit()` while holding a lock does not block anyone:
  the next process that locks takes the lock over (`[psi::Mutex] ... recovered` on stderr).
* A segment whose size does not match the build's layout (left by another psi version, or by a
  process that died while creating it) is replaced (`[psi::shared] replaced shared memory object`).
* The event slot of a client that is gone (killed, or exited without destroying its client) is
  reused by the next client (`[IClientIPC] event slot N ... taking it over`).

All processes that talk to one service must use the same psi version: the layout of the spaces
changes between versions. A segment is removed when the last process attached to it exits
normally (after a kill it stays and is reused by the next run). The small lock files
(`psi.mtx.*`, `psi.ipc.*.evslot.*`) are never removed; they are reused by the next run.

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
