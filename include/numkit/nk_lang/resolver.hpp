#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/hash_map.h>
#include <keel/string.h>
#include <numkit/nk_lang/parser.hpp>
#include <numkit/nk_lang/sema.hpp>

namespace numkit::sys {
class FsContext;
} // namespace numkit::sys

namespace numkit::nk_lang {

struct NativeModuleDef;

enum class ModuleKind : keel::u8 { Source, StdBuiltin, MFileFunction, MFileClass };

struct ReplVarSpec
{
    keel::String name;
    keel::String typeText;
};

struct MFileSig
{
    keel::String primaryName;
    bool isClassDef = false;
    bool hasVarargin = false;
    keel::i32 maxOutputs = 1;
    keel::Array<keel::String> paramNames;
    keel::Array<keel::String> argBlockFields;
    keel::Array<keel::String> staticMethods;
};

struct VirtualSourceMap
{
    keel::HashMap<keel::String, keel::String> files;

    void add(keel::StringRef path, keel::StringRef content)
    {
        files.put(keel::String::from(path), keel::String::from(content));
    }

    [[nodiscard]] const keel::String *find(keel::StringRef path) const noexcept
    {
        return files.get(path);
    }
};

struct ExternalFnSig
{
    keel::i32 maxOutputs = -1; // -1 = variable/unknown (1..8), 0 = void, >=1 = exact max
    keel::i32 minArgs = 0;
    keel::i32 maxArgs = -1;    // -1 = variadic / open
    bool acceptsNamedOpts = true;
    bool returnsVoid = false;
};

enum class ExternalQueryKind : keel::u8 { ModuleExists, FunctionSig };

using ExternalNamespaceInspector = bool (*)(ExternalQueryKind query,
                                            keel::StringRef modName,
                                            keel::StringRef fnName,
                                            ExternalFnSig &outSig,
                                            void *ctx);

using ForeignModuleInspector = bool (*)(keel::StringRef src, keel::StringRef stem,
                                          MFileSig &out, void *ctx);

void setDefaultForeignModuleInspector(ForeignModuleInspector fn, void *ctx = nullptr) noexcept;

struct ResolveOptions
{
    bool denyWarnings = false;
    bool isEntryScript = true;
    bool isRepl = false;
    bool allowInternalModuleAccess = false;
    keel::String entryVirtualPath;
    const sys::FsContext *fs = nullptr;
    const VirtualSourceMap *virtualFiles = nullptr;
    keel::Array<keel::String> packageSearchPaths;
    const keel::HashMap<keel::String, NativeModuleDef> *nativeModules = nullptr;
    keel::Array<ReplVarSpec> replVars;
    ForeignModuleInspector foreignInspector = nullptr;
    void *foreignInspectorCtx = nullptr;
    ExternalNamespaceInspector externalInspector = nullptr;
    void *externalInspectorCtx = nullptr;
};

struct ResolvedModule
{
    ModuleId id = kInvalidId;
    ModuleKind kind = ModuleKind::Source;
    keel::String canonicalPath;
    keel::String source;
    ParseResult parse;
    MFileSig mfileSig;
    keel::Array<Symbol> symbols;
    keel::HashMap<keel::String, SymbolId> exports;
    keel::HashMap<keel::String, SymbolId> allTopSymbols;
    keel::Array<keel::u32> moduleConstInitOrder;
    keel::Array<keel::u32> scriptMainItems;
    keel::HashMap<keel::u64, ResolvedExprInfo> exprInfo;

    [[nodiscard]] const ResolvedExprInfo *findExpr(const Expr *e) const noexcept
    {
        if (!e)
            return nullptr;
        return exprInfo.get(keel::as<keel::u64>(reinterpret_cast<keel::usize>(e)));
    }
};

struct ResolvedProgram
{
    TypePool types;
    keel::Array<ResolvedModule> modules;
    keel::Array<MonomorphInst> monomorphs;
    ModuleId entryModuleId = 0u;
    keel::Array<Diagnostic> diagnostics;

    [[nodiscard]] bool hasErrors() const noexcept
    {
        for (const auto &d : diagnostics) {
            if (d.severity == DiagSeverity::Error)
                return true;
        }
        return false;
    }

    [[nodiscard]] bool ok() const noexcept { return !hasErrors(); }
};

[[nodiscard]] ResolvedProgram resolveSource(keel::StringRef source,
                                                const ResolveOptions &opts = {},
                                                keel::Allocator *alloc = nullptr);

[[nodiscard]] ResolvedProgram resolveFile(keel::StringRef entryPath,
                                              const ResolveOptions &opts = {},
                                              keel::Allocator *alloc = nullptr);

} // namespace numkit::nk_lang
