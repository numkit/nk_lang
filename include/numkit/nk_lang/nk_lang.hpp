#pragma once
// include/numkit/nk_lang/nk_lang.hpp
//
// Public entry points for attaching the .nk language backend to a numkit::Engine.

namespace numkit {
class Engine;
} // namespace numkit

namespace numkit::nk_lang {

/// Install the .nk language backend onto `engine` (idempotent).
void install(Engine &engine);

/// Ensure the .nk language backend is installed onto `engine`.
void ensureInstalled(Engine &engine);

} // namespace numkit::nk_lang
