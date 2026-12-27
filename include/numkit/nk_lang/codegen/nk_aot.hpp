#pragma once
// include/numkit/nk_lang/codegen/nk_aot.hpp
// Public entry point for .nk AOT C++20 transpilation and target builders.

#include <keel/array.h>
#include <keel/core.h>
#include <keel/ref.h>
#include <keel/string.h>
#include <numkit/codegen/aot.hpp>
#include <numkit/codegen/lang_aot_backend.hpp>

namespace numkit::nk_lang::codegen {

struct NkAotOptions {
    numkit::codegen::LowerMode mode = numkit::codegen::LowerMode::PureKeel;
    keel::String exportName;
    keel::String pluginNamespace;
    keel::Array<keel::String> searchPaths;
    keel::Array<keel::String> ffiManifestLibs;
    bool emitMain = true;
    bool enforceKeelGuidelines = true;

    NkAotOptions() noexcept = default;
    NkAotOptions(const NkAotOptions &o)
        : mode(o.mode), exportName(o.exportName.clone()),
          pluginNamespace(o.pluginNamespace.clone()),
          searchPaths(o.searchPaths.clone()),
          ffiManifestLibs(o.ffiManifestLibs.clone()),
          emitMain(o.emitMain),
          enforceKeelGuidelines(o.enforceKeelGuidelines) {}
    NkAotOptions &operator=(const NkAotOptions &o) {
        if (this != &o) {
            mode = o.mode;
            exportName = o.exportName.clone();
            pluginNamespace = o.pluginNamespace.clone();
            searchPaths = o.searchPaths.clone();
            ffiManifestLibs = o.ffiManifestLibs.clone();
            emitMain = o.emitMain;
            enforceKeelGuidelines = o.enforceKeelGuidelines;
        }
        return *this;
    }
    NkAotOptions(NkAotOptions &&) noexcept = default;
    NkAotOptions &operator=(NkAotOptions &&) noexcept = default;
    ~NkAotOptions() noexcept = default;
};

struct NkAotResult {
    keel::String cppSource;
    keel::String entryCppName;
    keel::String exportName;
    bool requiresSdk = false;
    bool requiresUi = false;
    bool usesJson = false;
    bool usesBin = false;
    bool usesDsp = false;
    bool usesTask = false;
    bool usesFfi = false;
    keel::Array<keel::String> ffiLinkLibs;
};

[[nodiscard]] bool isNkPath(keel::StringRef path) noexcept;

[[nodiscard]] NkAotResult transpileNkFile(keel::StringRef filePath,
                                          const NkAotOptions &opts = {});

[[nodiscard]] NkAotResult transpileNkSource(keel::StringRef source,
                                            const NkAotOptions &opts = {},
                                            keel::StringRef virtualName = "<source>");

// Pure-keel .nk AOT C++20 compile profile (zero-Engine unless `requiresSdk`).
[[nodiscard]] numkit::codegen::aot::CompileOptions defaultNkCompileOptions(
    bool requiresSdk, bool requiresUi, bool usesJson = false, bool usesDsp = false);

// Compile .nk-emitted C++20 to WebAssembly (.wasm) via em++ or zig c++.
[[nodiscard]] numkit::codegen::aot::CompileResult compileNkToWasm32(
    keel::StringRef cppSource,
    keel::StringRef wasmPath,
    const numkit::codegen::aot::CompileOptions &opts = {},
    bool requiresUi = false,
    bool usesJson = false,
    bool usesDsp = false);

// Register the .nk IAotLanguageBackend with numkit_codegen_core.
void registerAotBackend();

} // namespace numkit::nk_lang::codegen

// Compatibility alias for existing .nk AOT callers and tests.
namespace numkit::codegen::nk {
using numkit::nk_lang::codegen::NkAotOptions;
using numkit::nk_lang::codegen::NkAotResult;
using numkit::nk_lang::codegen::isNkPath;
using numkit::nk_lang::codegen::transpileNkFile;
using numkit::nk_lang::codegen::transpileNkSource;
using numkit::nk_lang::codegen::defaultNkCompileOptions;
using numkit::nk_lang::codegen::compileNkToWasm32;
using numkit::nk_lang::codegen::registerAotBackend;
} // namespace numkit::codegen::nk
