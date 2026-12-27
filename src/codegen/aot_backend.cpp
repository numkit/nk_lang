// src/codegen/aot_backend.cpp
// Implements IAotLanguageBackend for .nk files.
#include <numkit/nk_lang/codegen/aot.hpp>
#include <numkit/codegen/lang_aot_backend.hpp>

#include <keel/exception.h>
#include <keel/format.h>
#include <keel/fs.h>

namespace numkit::nk_lang::codegen {

namespace {

using numkit::codegen::AotCliBuildRequest;
using numkit::codegen::AotTranspileResult;
using numkit::codegen::IAotLanguageBackend;
using numkit::codegen::LowerMode;
using numkit::codegen::aot::CompileOptions;
using numkit::codegen::aot::CompileResult;
using numkit::codegen::aot::CompileStatus;
using numkit::codegen::aot::TargetArch;

AotOptions toAotOpts(const AotCliBuildRequest &req)
{
    AotOptions o;
    o.mode = req.mode;
    o.exportName = req.exportName.clone();
    o.pluginNamespace = req.pluginNamespace.clone();
    o.searchPaths = req.searchPaths.clone();
    o.emitMain = req.emitMain;
    o.enforceKeelGuidelines = req.enforceKeelGuidelines;
    return o;
}

class AotBackend final : public IAotLanguageBackend
{
public:
    keel::StringRef langId() const noexcept override { return "nk"; }
    bool handlesExtension(keel::StringRef ext) const noexcept override
    {
        return ext == ".nk" || ext == ".NK";
    }

    AotTranspileResult transpileFile(keel::StringRef filePath,
                                     const AotCliBuildRequest &req) const override
    {
        const AotResult nr = numkit::nk_lang::codegen::transpileFile(filePath, toAotOpts(req));
        AotTranspileResult out;
        out.cppSource = nr.cppSource.clone();
        out.entryCppName = nr.entryCppName.clone();
        out.requiresSdk = nr.requiresSdk;
        return out;
    }

    CompileResult compileFileToExecutable(keel::StringRef filePath,
                                          keel::StringRef outExePath,
                                          const AotCliBuildRequest &req) const override
    {
        const AotResult nr = numkit::nk_lang::codegen::transpileFile(filePath, toAotOpts(req));
        CompileOptions copts = defaultCompileOptions(
            nr.requiresSdk, nr.requiresUi, nr.usesJson, nr.usesDsp);
        if (nr.usesFfi) {
            for (const auto &lib : nr.ffiLinkLibs)
                copts.linkLibs.push_back(lib.clone());
        }
        if (req.targetArch == TargetArch::Wasm32) {
            return compileToWasm32(nr.cppSource, outExePath, copts,
                                     nr.requiresUi, nr.usesJson, nr.usesDsp);
        }
        return numkit::codegen::aot::compileToExecutable(nr.cppSource, outExePath, copts);
    }

    CompileResult compileFileToPlugin(keel::StringRef filePath,
                                      keel::StringRef outLibPath,
                                      const AotCliBuildRequest &req) const override
    {
        AotOptions nopts = toAotOpts(req);
        nopts.mode = LowerMode::Plugin;
        nopts.emitMain = false;
        const AotResult nr = numkit::nk_lang::codegen::transpileFile(filePath, nopts);
        CompileOptions copts = numkit::codegen::aot::defaultPluginCompileOptions(nr.requiresSdk);
        if (nr.usesFfi) {
            for (const auto &lib : nr.ffiLinkLibs)
                copts.linkLibs.push_back(lib.clone());
        }
        return numkit::codegen::aot::compileToSharedLibrary(nr.cppSource, outLibPath, copts);
    }
};

} // namespace

void registerAotBackend()
{
    static const AotBackend kBackend;
    numkit::codegen::registerAotLanguageBackend(&kBackend);
}

} // namespace numkit::nk_lang::codegen
