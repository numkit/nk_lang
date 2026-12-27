#pragma once
// include/numkit/nk_lang/codegen/aot.hpp
// Public entry point for .nk AOT C++20 transpilation and target builders.

#include <keel/array.h>
#include <keel/core.h>
#include <keel/ref.h>
#include <keel/string.h>
#include <numkit/codegen/aot.hpp>
#include <numkit/codegen/lang_aot_backend.hpp>

namespace numkit::nk_lang::codegen {

struct AotOptions {
    numkit::codegen::LowerMode mode = numkit::codegen::LowerMode::PureKeel;
    keel::String exportName;
    keel::String pluginNamespace;
    keel::Array<keel::String> searchPaths;
    keel::Array<keel::String> ffiManifestLibs;
    bool emitMain = true;
    bool enforceKeelGuidelines = true;

    AotOptions() noexcept = default;
    AotOptions(const AotOptions &o)
        : mode(o.mode), exportName(o.exportName.clone()),
          pluginNamespace(o.pluginNamespace.clone()),
          searchPaths(o.searchPaths.clone()),
          ffiManifestLibs(o.ffiManifestLibs.clone()),
          emitMain(o.emitMain),
          enforceKeelGuidelines(o.enforceKeelGuidelines) {}
    AotOptions &operator=(const AotOptions &o) {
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
    AotOptions(AotOptions &&) noexcept = default;
    AotOptions &operator=(AotOptions &&) noexcept = default;
    ~AotOptions() noexcept = default;
};

struct AotResult {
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

[[nodiscard]] bool isSourcePath(keel::StringRef path) noexcept;

[[nodiscard]] AotResult transpileFile(keel::StringRef filePath,
                                          const AotOptions &opts = {});

[[nodiscard]] AotResult transpileSource(keel::StringRef source,
                                            const AotOptions &opts = {},
                                            keel::StringRef virtualName = "<source>");

// Pure-keel .nk AOT C++20 compile profile (zero-Engine unless `requiresSdk`).
[[nodiscard]] numkit::codegen::aot::CompileOptions defaultCompileOptions(
    bool requiresSdk, bool requiresUi, bool usesJson = false, bool usesDsp = false);

// Compile .nk-emitted C++20 to WebAssembly (.wasm) via em++ or zig c++.
[[nodiscard]] numkit::codegen::aot::CompileResult compileToWasm32(
    keel::StringRef cppSource,
    keel::StringRef wasmPath,
    const numkit::codegen::aot::CompileOptions &opts = {},
    bool requiresUi = false,
    bool usesJson = false,
    bool usesDsp = false);

// Register the .nk IAotLanguageBackend with numkit_codegen_core.
void registerAotBackend();

} // namespace numkit::nk_lang::codegen

