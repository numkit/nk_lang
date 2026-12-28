// src/vm/lang_backend.cpp
// Implements ILanguageBackend + IDebugSessionBackend for .nk, owning Vm and wake hook.
#include "vm/lang_backend.hpp"
#include "compiler/compile.hpp"
#include "vm/vm.hpp"
#include <numkit/engine/engine.hpp>
#include <numkit/engine/plugin_loader.hpp>
#include <numkit/engine/spi/debug_hook.hpp>
#include <numkit/engine/spi/engine_impl.hpp>
#include <numkit/engine/spi/func_registry.hpp>
#include <numkit/engine/spi/session_context.hpp>
#include <numkit/nk_lang/resolver.hpp>
#include <numkit/nk_lang/runtime.hpp>
#include <numkit/value/error.hpp>
#include <numkit/value/fn_handle.hpp>

#include <keel/exception.h>
#include <keel/format.h>
#include <keel/hash_map.h>
#include <keel/smart_ptr.h>

namespace numkit::nk_lang {

namespace {

bool foreignInspectAdapter(keel::StringRef src, keel::StringRef stem,
                           MFileSig &out, void *ctx)
{
    Engine *eng = static_cast<Engine *>(ctx);
    if (!eng) return false;
    ILanguageBackend *m = eng->findLanguageByExtension(".m");
    if (!m) return false;
    ForeignModuleSig fsig;
    if (!m->inspectModuleExports(src, stem, fsig))
        return false;
    out.primaryName = keel::move(fsig.primaryName);
    out.isClassDef = fsig.isClassDef;
    out.hasVarargin = fsig.hasVarArgs;
    out.maxOutputs = fsig.maxOutputs;
    out.paramNames = keel::move(fsig.paramNames);
    out.argBlockFields = keel::move(fsig.namedOptionFields);
    out.staticMethods = keel::move(fsig.staticMethods);
    return true;
}

bool engineExternalInspectAdapter(ExternalQueryKind query,
                                  keel::StringRef modName,
                                  keel::StringRef fnName,
                                  ExternalFnSig &outSig,
                                  void *ctx)
{
    Engine *eng = static_cast<Engine *>(ctx);
    if (!eng || modName.empty()) return false;
    auto &eimpl = engineImpl(*eng);
    auto &fstate = eimpl.funcs->state();
    if (query == ExternalQueryKind::ModuleExists) {
        if (fstate.namespaceSet.contains(modName)) return true;
        const keel::String pkgLib = eng->pluginLoader().findPackageLibrary(modName);
        if (!pkgLib.empty()) {
            try {
                keel::discard(eng->pluginLoader().loadModule(pkgLib));
            } catch (...) {}
            return fstate.namespaceSet.contains(modName);
        }
        return false;
    }
    if (fnName.empty()) return false;
    const keel::String fullName = keel::format("{}.{}", modName, fnName);
    const keel::Arc<ExternalFunc> *arcPtr = fstate.externalFuncs.get(fullName.as_ref());
    if (!arcPtr || !*arcPtr) {
        if (eng->pluginLoader().tryAutoLoadForFunction(fullName.as_ref()))
            arcPtr = fstate.externalFuncs.get(fullName.as_ref());
    }
    if (!arcPtr || !*arcPtr) return false;
    outSig = ExternalFnSig{};
    if (const keel::i32 *mo = fstate.externalMaxOuts.get(reinterpret_cast<keel::usize>(arcPtr->get()))) {
        outSig.maxOutputs = *mo;
        outSig.returnsVoid = (*mo == 0);
    }
    return true;
}

void captureError(const Error *mle, keel::StringRef msg, DebugErrorState &err)
{
    err.hasError = true;
    err.cancelled = false;
    err.message = keel::String::from(msg);
    if (mle) {
        err.id = keel::String::from(mle->identifier().as_ref());
        err.line = mle->line();
        err.col = mle->col();
        err.file = keel::String::from(mle->funcName().as_ref());
        err.context = keel::String::from(mle->context().as_ref());
    }
}

class DebugSessionBackend final : public IDebugSessionBackend
{
public:
    explicit DebugSessionBackend(Engine &eng) : eng_(eng) {}

    keel::StringRef langId() const noexcept override { return "nk"; }

    ExecStatus startSection(keel::StringRef code,
                            keel::u32,
                            keel::StringRef,
                            keel::StringRef virtualPath,
                            bool forceStepFirstLine,
                            bool,
                            DebugController &,
                            DebugErrorState &outErr) override
    {
        auto &eimpl = engineImpl(eng_);
        auto &nk = backendOf(eng_).vm();
        try {
            ResolveOptions ro;
            ro.entryVirtualPath = keel::String::from(virtualPath);
            bindEngineResolveOptions(eng_, ro);
            ResolvedProgram resolved = resolveSource(code, ro, eimpl.mr);
            if (resolved.hasErrors()) {
                outErr.hasError = true;
                for (const auto &d : resolved.diagnostics) {
                    if (d.severity == DiagSeverity::Error) {
                        outErr.message = d.message.clone();
                        outErr.id = d.code.clone();
                        outErr.line = keel::as<keel::i32>(d.line);
                        outErr.col = keel::as<keel::i32>(d.col);
                        outErr.file = keel::String::from(virtualPath);
                        break;
                    }
                }
                return ExecStatus::Completed;
            }
            prog_ = keel::make_arc<CompiledProgram>(compileProgram(keel::move(resolved), eimpl.mr));
            const bool runToStop = eimpl.session->breakpoints().hasAnyEnabled();
            const DebugAction initial = (!forceStepFirstLine && runToStop)
                                            ? DebugAction::Continue
                                            : DebugAction::StepInto;
            ExecStatus st = nk.startDebug(prog_, initial);
            if (st != ExecStatus::Paused)
                nk.syncEntryGlobalsToWorkspace();
            return st;
        } catch (const Error &e) {
            captureError(&e, e.what(), outErr);
            return ExecStatus::Completed;
        } catch (const keel::Exception &e) {
            captureError(nullptr, e.what(), outErr);
            return ExecStatus::Completed;
        }
    }

    ExecStatus resume(DebugAction action,
                      const keel::HashMap<keel::String, Value> &,
                      keel::usize,
                      DebugController &,
                      DebugErrorState &outErr) override
    {
        auto &nk = backendOf(eng_).vm();
        ILanguageBackend *m = eng_.findLanguageByExtension(".m");
        if (m && m->isDebugPaused()) {
            try {
                ExecStatus ms = m->resumeDebugCallable(action);
                if (ms == ExecStatus::Paused)
                    return ExecStatus::Paused;
                nk.completePausedMCall(m->takeDebugCallableResult());
            } catch (const Error &e) {
                captureError(&e, e.what(), outErr);
                return ExecStatus::Completed;
            } catch (const keel::Exception &e) {
                captureError(nullptr, e.what(), outErr);
                return ExecStatus::Completed;
            }
        }
        try {
            ExecStatus st = nk.resumeDebug(action);
            if (st != ExecStatus::Paused)
                nk.syncEntryGlobalsToWorkspace();
            return st;
        } catch (const Error &e) {
            captureError(&e, e.what(), outErr);
            return ExecStatus::Completed;
        } catch (const keel::Exception &e) {
            captureError(nullptr, e.what(), outErr);
            return ExecStatus::Completed;
        }
    }

    void stop(const keel::HashMap<keel::String, Value> &, keel::usize) override
    {
        if (auto *b = findBackend(eng_))
            const_cast<LangBackend *>(b)->vm().abortDebug();
    }

    void setStopOnError(bool) override {}
    bool atErrorPause() const override { return false; }
    keel::String errorPauseMessage() const override { return {}; }

    void bindFrame(keel::usize depthFromTop, DebugFrameBinding &out) override
    {
        if (ILanguageBackend *m = eng_.findLanguageByExtension(".m"); m && m->isDebugPaused()) {
            m->bindPausedDebugFrame(depthFromTop, out);
            return;
        }
        auto &nk = backendOf(eng_).vm();
        const Chunk *ch = nk.frameChunkAt(depthFromTop);
        if (!ch) return;
        const keel::u32 pc = nk.framePcAt(depthFromTop);
        for (const auto &dl : ch->debugLocals) {
            if (pc >= dl.startPc && pc <= dl.endPc) {
                if (Value *p = nk.frameRegPtr(depthFromTop, dl.reg)) {
                    out.framePtrs.put(dl.name.clone(), p);
                    out.assignedInFrame.insert(dl.name.clone());
                }
            }
        }
        if (const CompiledProgram *prog = nk.activeProgram()) {
            const ModuleId mid = ch->moduleId;
            if (mid < prog->modules.size() && mid < nk.moduleGlobals().size()) {
                const auto &mod = prog->modules[mid];
                auto &gs = nk.moduleGlobals()[mid].slots;
                for (const auto &[nm, slot] : mod.globalSlots) {
                    if (slot < gs.size() && !out.framePtrs.contains(nm)) {
                        out.framePtrs.put(nm.clone(), &gs[slot]);
                        out.assignedInFrame.insert(nm.clone());
                    }
                }
            }
        }
    }

    keel::Array<StackFrame> callStack() const override { return {}; }

    keel::String evalInPausedScope(
        keel::StringRef code,
        bool applyChanges,
        keel::usize selectedDepth,
        keel::ArrayRef<keel::String> visibleNames,
        keel::FunctionRef<const Value *(keel::StringRef)> readVar,
        keel::FunctionRef<void(keel::StringRef, const Value &)> writeVar,
        keel::FunctionRef<void(keel::StringRef)>,
        keel::FunctionRef<void()>,
        Value &outValue,
        bool &outHasValue,
        DebugController &) override
    {
        if (ILanguageBackend *m = eng_.findLanguageByExtension(".m"); m && m->isDebugPaused())
            return keel::String::from("Error: paused inside foreign frame");

        keel::StringRef trimmed = code.trim();
        if (trimmed.empty()) return {};
        if (const Value *direct = readVar(trimmed)) {
            outValue = *direct;
            outHasValue = true;
            return formatValue(*direct, true);
        }

        auto &eimpl = engineImpl(eng_);
        auto &nk = backendOf(eng_).vm();
        auto savedState = nk.savePausedState();
        DebugHook *prevHook = eimpl.session->debugHook();
        eimpl.session->setDebugHook(nullptr);
        keel::String evalOut;
        auto prevOut = eng_.swapOutputFunc([&evalOut](keel::StringRef s) { evalOut.append(s); });

        auto capMap = keel::make_arc<keel::HashMap<keel::String, Value>>();
        for (const auto &nm : visibleNames) {
            if (const Value *vp = readVar(nm)) capMap->put(nm.clone(), *vp);
        }
        const keel::String getName = keel::String::from("__nk_dbg_get__");
        eimpl.funcs->registerDynamicFunction(getName.as_ref(),
            [capMap](keel::ArrayRef<Value> cArgs, keel::usize nout, keel::MutArrayRef<Value> outs, CallContext &) {
                if (nout == 0u) return;
                if (!cArgs.empty()) {
                    if (const Value *vp = capMap->get(cArgs[0].toString().as_ref())) {
                        outs[0] = *vp;
                        return;
                    }
                }
                outs[0] = Value::none();
            });
        struct DbgCleanup {
            Engine &e;
            keel::String g;
            ~DbgCleanup() noexcept { e.removeDynamicFunction(g.as_ref()); }
        } cleanup{eng_, getName.clone()};

        const keel::usize eqPos = trimmed.find('=');
        const bool isAssign = (eqPos != keel::npos)
            && (eqPos + 1u < trimmed.size() && trimmed[eqPos + 1u] != '=')
            && (eqPos == 0u || (trimmed[eqPos - 1u] != '=' && trimmed[eqPos - 1u] != '!'
                                && trimmed[eqPos - 1u] != '<' && trimmed[eqPos - 1u] != '>'));
        keel::Array<keel::Pair<keel::String, Value>> updatedVars;
        try {
            VirtualSourceMap vfs;
            vfs.add("__nk_dbg_get__.m", "function y = __nk_dbg_get__(k)\nend\n");
            keel::String codeBuf;
            if (!visibleNames.empty()) {
                codeBuf.append("__nk_get = use(\"./__nk_dbg_get__\");\n");
                for (const auto &nm : visibleNames) {
                    if (nm == "__nk_get" || nm == "__nk_dbg_ans") continue;
                    keel::format_into(codeBuf, "{} = __nk_get(\"{}\");\n", nm, nm);
                }
            }
            if (isAssign) {
                codeBuf.append(trimmed);
                if (!trimmed.ends_with(";")) codeBuf.push_back(';');
                codeBuf.push_back('\n');
            } else {
                keel::StringRef exprNoSemi = trimmed;
                if (exprNoSemi.ends_with(";")) exprNoSemi.remove_suffix(1u);
                keel::format_into(codeBuf, "__nk_dbg_ans = {};\n", exprNoSemi);
            }
            ResolveOptions ro;
            ro.allowInternalModuleAccess = true;
            ro.entryVirtualPath = keel::String::from("__nk_dbg_eval__.nk");
            ro.virtualFiles = &vfs;
            bindEngineResolveOptions(eng_, ro);
            ResolvedProgram resolved = resolveSource(codeBuf.as_ref(), ro, eimpl.mr);
            if (resolved.hasErrors()) {
                for (const auto &d : resolved.diagnostics) {
                    if (d.severity == DiagSeverity::Error) {
                        evalOut = keel::format("Error: {}", d.message);
                        break;
                    }
                }
            } else {
                auto compiled = keel::make_arc<CompiledProgram>(compileProgram(keel::move(resolved), eimpl.mr));
                keel::discard(nk.executeProgram(compiled, true));
                const auto &entryMod = compiled->modules[compiled->entryModuleId];
                const auto &gSlots = nk.moduleGlobals()[compiled->entryModuleId].slots;
                if (!isAssign) {
                    if (const keel::u32 *ansSlot = entryMod.globalSlots.get("__nk_dbg_ans");
                        ansSlot && *ansSlot < gSlots.size()) {
                        outValue = gSlots[*ansSlot];
                        outHasValue = true;
                        if (evalOut.empty())
                            evalOut = formatValue(outValue, true);
                    }
                }
                if (applyChanges) {
                    for (const auto &[nm, slot] : entryMod.globalSlots) {
                        if (nm == "__nk_dbg_ans" || nm == "__nk_get" || slot >= gSlots.size()) continue;
                        updatedVars.push_back(keel::Pair<keel::String, Value>{nm.clone(), gSlots[slot]});
                    }
                }
            }
        } catch (const keel::Exception &e) {
            evalOut = keel::format("Error: {}", e.what());
        }

        eng_.swapOutputFunc(keel::move(prevOut));
        eimpl.session->setDebugHook(prevHook);
        nk.restorePausedState(keel::move(savedState));
        if (applyChanges) {
            const Chunk *ch = nk.frameChunkAt(selectedDepth);
            const keel::u32 pc = nk.framePcAt(selectedDepth);
            const CompiledProgram *activeProg = nk.activeProgram();
            for (const auto &kv : updatedVars) {
                bool wroteDirect = false;
                if (ch) {
                    for (const auto &dl : ch->debugLocals) {
                        if (dl.name == kv.first && pc >= dl.startPc && pc <= dl.endPc) {
                            if (Value *p = nk.frameRegPtr(selectedDepth, dl.reg)) {
                                *p = kv.second;
                                wroteDirect = true;
                            }
                            break;
                        }
                    }
                    if (!wroteDirect && activeProg) {
                        const ModuleId mid = ch->moduleId;
                        if (mid < activeProg->modules.size() && mid < nk.moduleGlobals().size()) {
                            if (const keel::u32 *slot = activeProg->modules[mid].globalSlots.get(kv.first.as_ref());
                                slot && *slot < nk.moduleGlobals()[mid].slots.size()) {
                                nk.moduleGlobals()[mid].slots[*slot] = kv.second;
                                wroteDirect = true;
                            }
                        }
                    }
                }
                writeVar(kv.first.as_ref(), kv.second);
            }
        }
        return evalOut;
    }

private:
    Engine &eng_;
    keel::Arc<CompiledProgram> prog_;
};

} // namespace

LangBackend::LangBackend(Engine &eng)
    : eng_(eng)
    , vm_(keel::make_unique<Vm>(engineImpl(eng)))
{}

LangBackend::~LangBackend() = default;

void LangBackend::shutdown() noexcept
{
    wakeFn_ = nullptr;
    wakeCtx_ = nullptr;
    if (vm_) vm_->cancelAndJoinBackgroundTasks();
}

BackendEvalResult LangBackend::evalSafe(keel::StringRef code)
{
    const auto r = evalSourceSafe(eng_, code);
    BackendEvalResult out;
    out.value = r.value;
    out.ok = r.ok;
    out.debugStop = r.debugStop;
    out.errorMessage = r.errorMessage.clone();
    out.errorId = r.errorId.clone();
    out.errorLine = r.errorLine;
    out.errorCol = r.errorCol;
    out.errorFunc = r.errorFunc.clone();
    out.errorFile = r.errorFile.clone();
    out.errorContext = r.errorContext.clone();
    out.errorStack = r.errorStack.clone();
    return out;
}

Value LangBackend::eval(keel::StringRef code, Environment *, bool)
{
    return evalSource(eng_, code);
}

Value LangBackend::callFunctionHandle(const Value &handle, keel::ArrayRef<Value> args, Environment *env)
{
    auto outs = callFunctionHandleMulti(handle, args, 1u, env);
    return outs.empty() ? Value::Empty : outs[0u];
}

keel::Array<Value> LangBackend::callFunctionHandleMulti(const Value &handle, keel::ArrayRef<Value> args,
                                                          keel::usize nout, Environment *env)
{
    keel::Array<Value> out;
    if (!handle.isFuncHandle()) return out;
    const keel::StringRef name = fn_handle::nameRef(handle);
    if (const ExternalFunc *ef = eng_.findExternal(name, env)) {
        const keel::usize n = keel::max<keel::usize>(1u, nout);
        out.resize(n);
        CallContext ctx{&eng_, env ? env : &eng_.workspaceEnv()};
        (*ef)(args, n, out.as_mut_ref(), ctx);
        return out;
    }
    return out;
}

keel::UniquePtr<IDebugSessionBackend> LangBackend::createDebugSessionBackend(Engine &engine)
{
    return keel::make_unique<DebugSessionBackend>(engine);
}

void LangBackend::registerNativeModule(NativeModuleDef &&mod)
{
    if (mod.name.empty()) return;
    keel::String key = mod.name.clone();
    nativeModules_.put(keel::move(key), keel::move(mod));
}

void LangBackend::unregisterNativeModule(keel::StringRef name)
{
    nativeModules_.remove(name);
}

const NativeModuleDef *LangBackend::findNativeModule(keel::StringRef name) const noexcept
{
    return nativeModules_.get(name);
}

void install(Engine &engine)
{
    if (engine.findLanguageBackend("nk"))
        return;
    engine.registerLanguageBackend(keel::make_unique<LangBackend>(engine));
}

void ensureInstalled(Engine &engine)
{
    install(engine);
}

void setEventWakeHook(Engine &engine, EventWakeFn fn, void *ctx) noexcept
{
    if (auto *b = static_cast<LangBackend *>(engine.findLanguageBackend("nk"))) {
        b->setEventWakeHook(fn, ctx);
    } else if (fn) {
        backendOf(engine).setEventWakeHook(fn, ctx);
    }
}

void triggerEventWake(const Engine &engine) noexcept
{
    if (const auto *b = findBackend(engine))
        b->triggerWake();
}

LangBackend &backendOf(Engine &engine)
{
    ensureInstalled(engine);
    return *static_cast<LangBackend *>(engine.findLanguageBackend("nk"));
}

const LangBackend *findBackend(const Engine &engine) noexcept
{
    return static_cast<const LangBackend *>(engine.findLanguageBackend("nk"));
}

void bindEngineResolveOptions(Engine &engine, ResolveOptions &ro)
{
    auto &ei = engineImpl(engine);
    ro.fs = &ei.session->fsContext();
    ro.nativeModules = &backendOf(engine).nativeModules();
    for (const auto &p : engine.pluginLoader().searchPaths()) {
        bool dup = false;
        for (const auto &ex : ro.packageSearchPaths) {
            if (ex.as_ref() == p.as_ref()) { dup = true; break; }
        }
        if (!dup) ro.packageSearchPaths.push_back(p.clone());
    }
    ro.foreignInspector = &foreignInspectAdapter;
    ro.foreignInspectorCtx = &engine;
    ro.externalInspector = &engineExternalInspectAdapter;
    ro.externalInspectorCtx = &engine;
}

} // namespace numkit::nk_lang
