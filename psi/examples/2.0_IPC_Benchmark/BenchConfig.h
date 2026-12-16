#pragma once

// Force-included into the benchmark variants built with another IPC configuration
// (see CMakeLists.txt): the space types come from the compile definitions.
#include "psi/shared/ipc/space/CallSpace.h"
#include "psi/shared/ipc/space/CallbackSpace.h"
#include "psi/shared/ipc/space/EventSpace.h"

namespace psi::ipc::bench {
struct Config {
    using User_CallSpace = psi::ipc::PSI_BENCH_CALL_SPACE;
    using User_CallbackSpace = psi::ipc::PSI_BENCH_CALLBACK_SPACE;
    using User_EventSpace = psi::ipc::PSI_BENCH_EVENT_SPACE;
};
} // namespace psi::ipc::bench

#define PSI_IPC_CONFIG psi::ipc::bench::Config
