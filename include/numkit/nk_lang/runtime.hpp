// include/numkit/nk_lang/runtime.hpp
//
// Public execution facade for .nk source files and snippets.
#pragma once

#include <keel/core.h>
#include <keel/string.h>
#include <numkit/engine/engine.hpp>
#include <numkit/value/value.hpp>

namespace numkit::nk_lang {

struct VirtualSourceMap;

struct ExecOptions
{
    bool denyWarnings = false;
    bool isRepl = false;
    bool allowInternalModuleAccess = false;
    bool suppressEntryDisplay = true;
    keel::String entryVirtualPath;
    const VirtualSourceMap *virtualFiles = nullptr;
    keel::Array<keel::String> packageSearchPaths;
};

[[nodiscard]] Value evalSource(Engine &engine, keel::StringRef source,
                                 const ExecOptions &opts = {});

[[nodiscard]] Value evalFile(Engine &engine, keel::StringRef filePath,
                               const ExecOptions &opts = {});

[[nodiscard]] Engine::EvalResult evalSourceSafe(Engine &engine, keel::StringRef source,
                                                  const ExecOptions &opts = {});

[[nodiscard]] Engine::EvalResult evalFileSafe(Engine &engine, keel::StringRef filePath,
                                                const ExecOptions &opts = {});

[[nodiscard]] bool isFilePath(keel::StringRef path) noexcept;

} // namespace numkit::nk_lang
