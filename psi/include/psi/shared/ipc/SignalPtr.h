#pragma once

#include <memory>
#include <string>

namespace psi {
/// Named cross-process wake-up signal; internal to psi-shared (src/psi/shared/os_signal.h).
class Signal;
} // namespace psi

namespace psi::ipc {

/// Deleter defined in os_signal.cpp, so headers can own a Signal without its definition.
struct SignalDeleter {
    void operator()(Signal *signal) const noexcept;
};

/// Owning handle to an internal psi::Signal.
using SignalPtr = std::unique_ptr<Signal, SignalDeleter>;

/**
 * @brief Create or open the named signal.
 * @param name            System-wide name (see SignalNames.h).
 * @param unlinkOnDestroy Linux only: remove the name when the handle is destroyed.
 */
SignalPtr makeSignal(const std::string &name, bool unlinkOnDestroy = false);

/// @brief Wake one waiter of @p signal (or leave it set for the next wait); no-op for nullptr.
void notifySignal(Signal *signal) noexcept;

} // namespace psi::ipc
