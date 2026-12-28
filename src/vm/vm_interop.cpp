// src/vm/vm_interop.cpp
// Core module dispatch, Engine external toolbox bridge, .nk <-> .m interop,
// broadcast `.(` calls, callback poisoning guard, and public evalNk* API entry points.
#include "vm/vm.hpp"
#include "vm/vm_task.hpp"
#include "compiler/compile.hpp"
#include "vm/lang_backend.hpp"
#include <numkit/engine/lang_backend.hpp>
#include <numkit/engine/spi/engine_impl.hpp>
#include <numkit/engine/spi/func_registry.hpp>
#include <numkit/engine/spi/session_context.hpp>
#include <numkit/nk_lang/resolver.hpp>
#include <numkit/nk_lang/runtime.hpp>
#include <numkit/engine/plugin_loader.hpp>
#include <numkit/nk_lang/native_module.hpp>
#include <numkit/value/error.hpp>
#include <numkit/value/fn_handle.hpp>
#include <numkit/value/struct_ops.hpp>

#include <keel/format.h>
#include <keel/fs.h>
#include <keel/math.h>

namespace numkit::nk_lang {

namespace {

inline constexpr keel::i64 kMaxExactF64Int = 9007199254740992LL;

bool hasSourceExt(keel::StringRef path) noexcept
{
    if (path.size() < 3u) return false;
    const keel::StringRef tail = path.substr(path.size() - 3u);
    return tail[0] == '.'
        && (tail[1] == 'n' || tail[1] == 'N')
        && (tail[2] == 'k' || tail[2] == 'K');
}

struct PoisonableCb
{
    keel::String name;
    keel::Arc<bool> alive;
};

PoisonableCb registerPoisonableCallback(EngineImpl &eng, Vm &vm, const Value &fnVal)
{
    static keel::Atomic<keel::u64> gSeq{0ULL};
    const keel::String nm = keel::format("__nk_cb_{}", gSeq.fetch_add(1ULL, keel::MemoryOrder::Relaxed) + 1ULL);
    auto alive = keel::make_arc<bool>(true);
    auto fnCopy = fnVal;
    {
        keel::LockGuard<keel::Mutex> lk(globalCallbackMutex());
        eng.funcs->registerDynamicFunction(nm.as_ref(),
            [&vm, fnCopy, alive](keel::ArrayRef<Value> cArgs, keel::usize nout,
                                 keel::MutArrayRef<Value> outs, CallContext &) {
                if (!alive || !*alive) {
                    throw Error("Callback handle escaped its synchronous C++ solver scope",
                                0, 0, "", "", "nk:expired_callback_handle");
                }
                keel::Array<Value> nkArgs;
                nkArgs.reserve(cArgs.size());
                for (const auto &a : cArgs) nkArgs.push_back(a);
                auto res = vm.invokeValueSync(fnCopy, nkArgs.as_ref(),
                                              keel::as<keel::u32>(keel::max<keel::usize>(1u, nout)));
                for (keel::usize i = 0u; i < keel::min(nout, res.size()); ++i) outs[i] = res[i];
            });
    }
    vm.registerTempCallbackName(nm.clone());
    return PoisonableCb{nm.clone(), keel::move(alive)};
}

} // namespace

bool isFilePath(keel::StringRef path) noexcept
{
    return hasSourceExt(path);
}

Value Vm::marshalNkToM(const Value &v)
{
    if (v.isNone())
        throw Error("Cannot pass 'none' across boundary to .m function", 0, 0, "", "", "nk:unexpected_none");
    if (v.type() == ValueType::INT64 && !v.isRankedMatrix()) {
        const keel::i64 iv = readI64(v);
        if (iv >= -kMaxExactF64Int && iv <= kMaxExactF64Int)
            return Value::scalar(keel::as<keel::f64>(iv));
        return v;
    }
    if (const auto *bp = tryPayload(v)) {
        if (bp->tag() == PayloadTag::Range) {
            const auto *rp = static_cast<const RangePayload *>(bp);
            const keel::usize n = keel::as<keel::usize>(keel::max<keel::i64>(0, rp->len));
            Value row = Value::forDims(Dims(1u, n), ValueType::DOUBLE);
            for (keel::usize i = 0u; i < n; ++i)
                setElem(row, i, Value::scalar(readF64(rp->at1Based(keel::as<keel::i64>(i + 1u)))));
            return row;
        }
        if (bp->tag() == PayloadTag::Struct) {
            const auto *sp = static_cast<const StructInstancePayload *>(bp);
            Value st = structs::create();
            if (sp->fieldNames && sp->storage) {
                for (keel::usize i = 0u; i < keel::min(sp->fieldNames->size(), sp->storage->fields.size()); ++i)
                    structs::setField(st, 0u, (*sp->fieldNames)[i].as_ref(), marshalNkToM(sp->storage->fields[i]));
            }
            return st;
        }
        if (bp->tag() == PayloadTag::BoxedMat) {
            const auto *bm = static_cast<const BoxedMatPayload *>(bp);
            const keel::usize n = bm->numel();
            if (n > 0u && tryPayload(bm->buf->elems[0]) && tryPayload(bm->buf->elems[0])->tag() == PayloadTag::Struct) {
                Value st = structs::createArray(bm->dim(0), bm->dim(1));
                for (keel::usize i = 0u; i < n; ++i) {
                    const auto *sp = static_cast<const StructInstancePayload *>(tryPayload(bm->buf->elems[i]));
                    if (sp && sp->fieldNames && sp->storage) {
                        for (keel::usize f = 0u; f < keel::min(sp->fieldNames->size(), sp->storage->fields.size()); ++f)
                            structs::setField(st, i, (*sp->fieldNames)[f].as_ref(), marshalNkToM(sp->storage->fields[f]));
                    }
                }
                return st;
            }
        }
    }
    return v;
}

Value Vm::marshalMToNk(const Value &v, bool stampMatrix)
{
    if (v.type() == ValueType::CHAR && !v.isRankedMatrix() && v.dims().rows() <= 1u)
        return makeStr(v.toString());
    if (stampMatrix && !v.isNone() && !v.isObject() && !v.isFuncHandle()
        && v.type() != ValueType::STRUCT && v.type() != ValueType::CELL
        && (v.numel() > 1u || v.dims().ndim() > 2u || v.type() == ValueType::EMPTY)) {
        Value cp = v;
        cp.stampRankedMatrix(keel::max<keel::u8>(2u, keel::as<keel::u8>(cp.dims().ndim())));
        return cp;
    }
    return v;
}

keel::Array<Value> Vm::invokeEngineExternal(keel::StringRef name, keel::ArrayRef<Value> args,
                                              keel::u32 nRequested, bool stampOutputs)
{
    const keel::Arc<ExternalFunc> *extPtr = nullptr;
    {
        keel::LockGuard<keel::Mutex> lk(globalCallbackMutex());
        extPtr = eng_.funcs->state().externalFuncs.get(name);
    }
    if (!extPtr || !*extPtr) {
        if (eng_.facade.pluginLoader().tryAutoLoadForFunction(name)) {
            keel::LockGuard<keel::Mutex> lk(globalCallbackMutex());
            extPtr = eng_.funcs->state().externalFuncs.get(name);
        }
    }
    if (!extPtr || !*extPtr) {
        throw Error(keel::format("Function '{}' is not available in current Engine", name),
                    0, 0, "", "", "nk:module_unavailable");
    }
    const ExternalFunc *ext = extPtr->get();
    keel::Array<Value> mArgs;
    mArgs.reserve(args.size());
    for (const auto &a : args) mArgs.push_back(marshalNkToM(a));
    const keel::usize bufCount = keel::max<keel::usize>(1u, nRequested);
    keel::Array<Value> outs;
    outs.resize(bufCount);
    CallContext ctx{&eng_.facade, isWorkerVm_ ? &workerEnv_ : &eng_.session->workspaceEnv()};
    (*ext)(mArgs.as_ref(), nRequested, keel::MutArrayRef<Value>(outs.data(), outs.size()), ctx);
    if (nRequested == 0u) return {};
    outs.resize(nRequested);
    if (stampOutputs) {
        for (auto &ov : outs) ov = marshalMToNk(ov, true);
    }
    return outs;
}

void stampNativeReturnType(const TypePool &types, Value &v, TypeId expectedTy) noexcept;

keel::Array<Value> Vm::callStdMod(keel::StringRef modName, keel::StringRef fnName, TypeId typeArg,
                                    keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                    keel::u32 nRequested, TypeId retType)
{
    keel::Array<Value> out;
    auto ret1 = [&](Value v) { out.push_back(keel::move(v)); return keel::move(out); };

    if (modName == "task") return callTaskMod(fnName, typeArg, args, argNames, nRequested);
    if (modName == "ffi") return callFfiMod(fnName, typeArg, args, argNames, nRequested);
    if (modName == "json") {
        if (fnName == "encode") return ret1(evalJsonEncode(typeArg, args, argNames));
        if (fnName == "decode") return ret1(evalJsonDecode(typeArg, args));
        throw Error(keel::format("Unknown json function '{}'", fnName), 0, 0, "", "", "nk:unknown_member");
    }
    if (modName == "bin") {
        if (fnName == "pack") return ret1(evalBinPack(typeArg, args, argNames));
        if (fnName == "unpack") return evalBinUnpack(typeArg, args, argNames, nRequested);
        throw Error(keel::format("Unknown bin function '{}'", fnName), 0, 0, "", "", "nk:unknown_member");
    }
    if (modName == "ui") {
        return callUiStdMod(fnName, args, argNames, nRequested);
    }
    if (const LangBackend *lb = findBackend(eng_.facade)) {
        if (const NativeModuleDef *nm = lb->findNativeModule(modName)) {
            const NativeFnDef *nf = nm->findFn(fnName);
            if (!nf)
                throw Error(keel::format("Module '{}' has no function '{}'", modName, fnName), 0, 0, "", "", "nk:unknown_member");
            bool hasNamed = false;
            for (keel::usize i = 0u; i < argNames.size(); ++i) {
                if (!argNames[i].empty()) {
                    hasNamed = true;
                    break;
                }
            }
            Value v = Value::none();
            if (hasNamed && !nf->params.empty()) {
                keel::Array<Value> ordered;
                ordered.resize(nf->params.size(), Value::none());
                keel::usize pos = 0u;
                for (keel::usize i = 0u; i < args.size(); ++i) {
                    const keel::StringRef nmArg = (i < argNames.size()) ? argNames[i].as_ref() : keel::StringRef{};
                    if (!nmArg.empty()) {
                        for (keel::usize p = 0u; p < nf->params.size(); ++p) {
                            if (nf->params[p].name.as_ref() == nmArg) {
                                ordered[p] = args[i];
                                break;
                            }
                        }
                    } else if (pos < nf->params.size()) {
                        ordered[pos++] = args[i];
                    }
                }
                v = nf->callback ? nf->callback(ordered.as_ref()) : Value::none();
            } else {
                v = nf->callback ? nf->callback(args) : Value::none();
            }
            if (prog_ && retType != kTypeInvalid) {
                stampNativeReturnType(prog_->types, v, retType);
            }
            if (nRequested > 0u) out.push_back(keel::move(v));
            return out;
        }
    }

    if (modName == "io") {
        bool handled = false;
        auto res = callIoStdMod(fnName, args, nRequested, handled);
        if (handled) return res;
    }

    // External Engine toolbox bridge with closure handle poisoning guard
    keel::Array<keel::Arc<bool>> tempAliveFlags;
    keel::Array<Value> fwdArgs;
    for (keel::usize i = 0u; i < args.size(); ++i) {
        if (i < argNames.size() && !argNames[i].empty()) fwdArgs.push_back(Value::fromString(argNames[i].as_ref()));
        if (const auto *bp = tryPayload(args[i]); bp && bp->tag() == PayloadTag::Closure) {
            PoisonableCb cb = registerPoisonableCallback(eng_, *this, args[i]);
            tempAliveFlags.push_back(cb.alive);
            fwdArgs.push_back(fn_handle::create(cb.name.as_ref()));
        } else {
            fwdArgs.push_back(args[i]);
        }
    }
    struct MultiGuard {
        const keel::Array<keel::Arc<bool>> &flags;
        ~MultiGuard() noexcept {
            for (const auto &f : flags) if (f) *f = false;
        }
    } guard{tempAliveFlags};

    const keel::String qualName = keel::format("{}.{}", modName, fnName);
    bool hasQual = false;
    {
        keel::LockGuard<keel::Mutex> lk(globalCallbackMutex());
        hasQual = eng_.funcs->state().externalFuncs.contains(qualName.as_ref());
    }
    if (!hasQual && eng_.facade.pluginLoader().tryAutoLoadForFunction(qualName.as_ref())) {
        keel::LockGuard<keel::Mutex> lk(globalCallbackMutex());
        hasQual = eng_.funcs->state().externalFuncs.contains(qualName.as_ref());
    }
    return invokeEngineExternal(hasQual ? qualName.as_ref() : fnName, fwdArgs.as_ref(), nRequested, true);
}

keel::Array<Value> Vm::callMFile(ModuleId mModId, keel::StringRef memName,
                                   keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                   keel::u32 nRequested)
{
    const CompiledModule &mod = prog_->modules[mModId];
    struct OriginScope {
        SessionContext &sess;
        bool pushed = false;
        ~OriginScope() noexcept { if (pushed) sess.popScriptOrigin(); }
    } oscope{*eng_.session, false};
    if (!mod.canonicalPath.empty()) {
        eng_.session->pushScriptOrigin("native", keel::path_dirname(mod.canonicalPath.as_ref()), mod.canonicalPath.as_ref());
        oscope.pushed = true;
    }
    keel::Array<Value> mArgs;
    for (keel::usize i = 0u; i < args.size(); ++i) {
        if (i < argNames.size() && !argNames[i].empty() && mod.mfileSig.hasVarargin)
            mArgs.push_back(Value::fromString(argNames[i].as_ref()));
        mArgs.push_back(marshalNkToM(args[i]));
    }
    keel::String target = memName.empty() ? mod.mfileSig.primaryName.clone() : keel::String::from(memName);
    if (mod.mfileSig.isClassDef && !memName.empty() && memName != mod.mfileSig.primaryName.as_ref())
        target = keel::format("{}.{}", mod.mfileSig.primaryName, memName);
    const Value handle = fn_handle::create(target.as_ref());
    if (eng_.funcs->hasDirectExternalFunction(target.as_ref()) || !eng_.facade.findLanguageByExtension(".m")) {
        auto outs = invokeEngineExternal(target.as_ref(), mArgs.as_ref(),
                                         keel::max<keel::u32>(1u, nRequested), false);
        for (auto &v : outs) v = marshalMToNk(v, false);
        return outs;
    }
    auto outs = eng_.facade.callFunctionHandleMulti(handle, mArgs.as_ref(), keel::max<keel::usize>(1u, nRequested));
    for (auto &v : outs) v = marshalMToNk(v, false);
    return outs;
}

keel::Array<Value> Vm::callBroadcast(const Value &fnVal, keel::StringRef /*fnName*/,
                                       keel::u64 unpackedMask, keel::ArrayRef<Value> args,
                                       keel::u32 nRequested)
{
    keel::usize totalElems = 1u;
    Dims shape(1u, 1u);
    keel::u8 outRank = 2u;
    bool useList = false;
    for (keel::usize i = 0u; i < args.size(); ++i) {
        const bool unpack = (unpackedMask == 0ULL) || ((unpackedMask & (1ULL << i)) != 0ULL);
        if (!unpack) continue;
        if (const auto *bp = tryPayload(args[i])) {
            if (bp->tag() == PayloadTag::List) {
                useList = true;
                totalElems = static_cast<const ListPayload *>(bp)->storage->items.size();
                break;
            }
            if (bp->tag() == PayloadTag::Range) {
                totalElems = keel::as<keel::usize>(static_cast<const RangePayload *>(bp)->len);
                shape = Dims(1u, totalElems);
                break;
            }
        }
        if (args[i].numel() > 1u || args[i].isRankedMatrix()) {
            totalElems = args[i].numel();
            shape = args[i].dims();
            outRank = effectiveRank(args[i]);
            break;
        }
    }
    const keel::u32 nOut = keel::max<keel::u32>(1u, nRequested);
    keel::Array<keel::Array<Value>> cols;
    cols.resize(nOut);
    for (keel::u32 o = 0u; o < nOut; ++o) cols[o].reserve(totalElems);

    keel::Array<Value> callArgs;
    callArgs.resize(args.size());
    for (keel::usize k = 0u; k < totalElems; ++k) {
        for (keel::usize i = 0u; i < args.size(); ++i) {
            const bool unpack = (unpackedMask == 0ULL) || ((unpackedMask & (1ULL << i)) != 0ULL);
            if (!unpack) { callArgs[i] = args[i]; continue; }
            if (const auto *bp = tryPayload(args[i])) {
                if (bp->tag() == PayloadTag::List) {
                    callArgs[i] = static_cast<const ListPayload *>(bp)->storage->items[k];
                    continue;
                }
                if (bp->tag() == PayloadTag::Range) {
                    callArgs[i] = static_cast<const RangePayload *>(bp)->at1Based(keel::as<keel::i64>(k + 1u));
                    continue;
                }
            }
            callArgs[i] = (args[i].numel() == 1u) ? getElem(args[i], 0u) : getElem(args[i], k);
        }
        auto r = invokeValueSync(fnVal, callArgs.as_ref(), nOut);
        for (keel::u32 o = 0u; o < nOut; ++o) cols[o].push_back(o < r.size() ? r[o] : Value::none());
    }

    keel::Array<Value> outs;
    outs.reserve(nOut);
    for (keel::u32 o = 0u; o < nOut; ++o) {
        if (useList) { outs.push_back(makeList(kTypeAny, keel::move(cols[o]))); continue; }
        if (totalElems == 0u) { outs.push_back(Value::rankedMatrix(shape, ValueType::DOUBLE, outRank)); continue; }
        const ValueType vt0 = cols[o][0].type();
        bool allSameDense = !cols[o][0].isObject() && !cols[o][0].isNone();
        for (keel::usize k = 1u; k < totalElems && allSameDense; ++k) {
            if (cols[o][k].isObject() || cols[o][k].isNone() || cols[o][k].type() != vt0)
                allSameDense = false;
        }
        if (allSameDense) {
            Value m = Value::rankedMatrixUninit(shape, vt0, outRank);
            for (keel::usize k = 0u; k < totalElems; ++k) setElem(m, k, cols[o][k]);
            outs.push_back(keel::move(m));
        } else {
            keel::SmallArray<keel::usize, 4> d;
            for (keel::usize ax = 0u; ax < outRank; ++ax) d.push_back(shape.dim(keel::as<keel::i32>(ax)));
            outs.push_back(makeBoxedMat(kTypeAny, "any", d.as_ref(), outRank, keel::move(cols[o])));
        }
    }
    return outs;
}

// ── Public nk_runtime.hpp entry points ───────────────────────────────────
Value evalSource(Engine &engine, keel::StringRef source, const ExecOptions &opts)
{
    auto &ei = engineImpl(engine);
    ResolveOptions ro;
    ro.denyWarnings = opts.denyWarnings;
    ro.isRepl = opts.isRepl;
    ro.allowInternalModuleAccess = opts.allowInternalModuleAccess;
    ro.entryVirtualPath = opts.entryVirtualPath.clone();
    ro.virtualFiles = opts.virtualFiles;
    for (const auto &p : opts.packageSearchPaths) {
        ro.packageSearchPaths.push_back(p.clone());
    }
    bindEngineResolveOptions(engine, ro);
    ResolvedProgram resolved = resolveSource(source, ro, ei.mr);
    if (resolved.hasErrors()) {
        for (const auto &d : resolved.diagnostics) {
            if (d.severity == DiagSeverity::Error)
                throw Error(d.message, keel::as<keel::i32>(d.line), keel::as<keel::i32>(d.col),
                            "", "", d.code);
        }
    }
    auto compiled = keel::make_arc<CompiledProgram>(compileProgram(keel::move(resolved), ei.mr));
    Vm &nkVm = backendOf(engine).vm();
    Value res = nkVm.executeProgram(compiled, opts.allowInternalModuleAccess);
    if (!opts.allowInternalModuleAccess)
        nkVm.syncEntryGlobalsToWorkspace();
    return res;
}

Value evalFile(Engine &engine, keel::StringRef filePath, const ExecOptions &opts)
{
    auto textRes = keel::fs_read_text(filePath);
    if (!textRes.is_ok())
        throw Error(keel::format("Cannot open .nk file '{}'", filePath), 0, 0, "", "", "nk:io_not_found");
    ExecOptions eff;
    eff.denyWarnings = opts.denyWarnings;
    eff.isRepl = opts.isRepl;
    eff.allowInternalModuleAccess = opts.allowInternalModuleAccess;
    eff.suppressEntryDisplay = opts.suppressEntryDisplay;
    eff.entryVirtualPath = opts.entryVirtualPath.empty() ? keel::String::from(filePath) : opts.entryVirtualPath.clone();
    eff.virtualFiles = opts.virtualFiles;
    for (const auto &p : opts.packageSearchPaths) {
        eff.packageSearchPaths.push_back(p.clone());
    }
    return evalSource(engine, textRes.value().as_ref(), eff);
}

Engine::EvalResult evalSourceSafe(Engine &engine, keel::StringRef source, const ExecOptions &opts)
{
    Engine::EvalResult r;
    try {
        r.value = evalSource(engine, source, opts);
    } catch (const Error &e) {
        r.ok = false;
        r.errorMessage.assign(e.what());
        r.errorId = keel::String::from(e.identifier().as_ref());
        r.errorLine = e.line();
        r.errorCol = e.col();
        r.errorFile = opts.entryVirtualPath.clone();
    } catch (const keel::Exception &e) {
        r.ok = false;
        r.errorMessage.assign(e.what());
        r.errorFile = opts.entryVirtualPath.clone();
    }
    return r;
}

Engine::EvalResult evalFileSafe(Engine &engine, keel::StringRef filePath, const ExecOptions &opts)
{
    Engine::EvalResult r;
    try {
        r.value = evalFile(engine, filePath, opts);
    } catch (const Error &e) {
        r.ok = false;
        r.errorMessage.assign(e.what());
        r.errorId = keel::String::from(e.identifier().as_ref());
        r.errorLine = e.line();
        r.errorCol = e.col();
        r.errorFile = keel::String::from(filePath);
    } catch (const keel::Exception &e) {
        r.ok = false;
        r.errorMessage.assign(e.what());
        r.errorFile = keel::String::from(filePath);
    }
    return r;
}

} // namespace numkit::nk_lang
