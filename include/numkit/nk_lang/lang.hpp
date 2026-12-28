#pragma once
// include/numkit/nk_lang/lang.hpp
//
// Public entry points for attaching the .nk language backend to a numkit::Engine.

namespace numkit {
class Engine;
} // namespace numkit

namespace numkit::nk_lang {

using EventWakeFn = void (*)(void *ctx) noexcept;

/// Install the .nk language backend onto `engine` (idempotent).
void install(Engine &engine);

/// Ensure the .nk language backend is installed onto `engine`.
void ensureInstalled(Engine &engine);

/// Register a domain-agnostic event-loop wake hook invoked when async channels/timers produce data.
void setEventWakeHook(Engine &engine, EventWakeFn fn, void *ctx = nullptr) noexcept;

/// Invoke the registered event-loop wake hook on `engine`, if any.
void triggerEventWake(const Engine &engine) noexcept;

} // namespace numkit::nk_lang
