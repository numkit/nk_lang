// src/vm/vm_task.cpp
// Vm use("task") module dispatch: spawn, parMap, sleep, every, and handle methods.
#include "vm/vm_task.hpp"
#include "vm/vm.hpp"
#include "vm/lang_backend.hpp"
#include <numkit/engine/spi/engine_impl.hpp>

#include <keel/format.h>
#include <keel/math.h>
#include <keel/thread_pool.h>
#include <keel/time.h>
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

namespace {

keel::Array<keel::Arc<CaptureSlot>> detachCaptures(const ClosurePayload &cl)
{
    keel::Array<keel::Arc<CaptureSlot>> caps;
    caps.reserve(cl.captures.size());
    for (const auto &c : cl.captures) {
        auto nc = keel::make_arc<CaptureSlot>();
        if (c) nc->value = detachValueForSend(c->value);
        caps.push_back(keel::move(nc));
    }
    return caps;
}

keel::Array<ModuleGlobals> snapshotGlobals(keel::ArrayRef<ModuleGlobals> parent)
{
    keel::Array<ModuleGlobals> gSnap;
    gSnap.reserve(parent.size());
    for (const auto &mg : parent) {
        ModuleGlobals gc;
        gc.initialized = mg.initialized;
        gc.slots.reserve(mg.slots.size());
        for (const auto &sv : mg.slots) gc.slots.push_back(detachValueForSend(sv));
        gSnap.push_back(keel::move(gc));
    }
    return gSnap;
}

Value clearCancelFlagOnError(const Value &errVal)
{
    const auto *bp = tryPayload(errVal);
    if (!bp || bp->tag() != PayloadTag::ErrorVal) return errVal;
    const auto *ep = static_cast<const ErrorPayload *>(bp);
    if (!ep->isCancelSignal) return errVal;
    auto cp = keel::make_arc<ErrorPayload>();
    cp->id = ep->id.clone(); cp->message = ep->message.clone(); cp->file = ep->file.clone();
    cp->line = ep->line; cp->stackList = ep->stackList; cp->isCancelSignal = false;
    auto st = keel::make_arc<ObjectState>();
    st->className = keel::String::from("__nk_Error");
    st->native = keel::move(cp);
    return objects::create("__nk_Error", keel::move(st), false);
}

Value packParMapResult(keel::Array<Value> &&results, const Value &src, bool isRange, bool isList)
{
    if (isList) return makeList(kTypeAny, keel::move(results));
    const keel::usize n = results.size();
    Dims outDims = isRange ? Dims(1u, n) : src.dims();
    keel::u8 outRank = isRange ? keel::u8{2}
        : (src.isRankedMatrix() ? src.explicitRank() : keel::max<keel::u8>(2u, keel::as<keel::u8>(src.dims().ndim())));
    if (n == 0u) return Value::rankedMatrix(outDims, ValueType::DOUBLE, outRank);
    bool allDense = true;
    ValueType commonVt = results[0].type();
    for (keel::usize i = 0u; i < n; ++i) {
        const Value &rv = results[i];
        if (rv.isNone() || rv.isObject() || rv.isFuncHandle() || rv.isRankedMatrix() || rv.isText() || rv.numel() != 1u) {
            allDense = false;
            break;
        }
        if (rv.type() != commonVt) {
            auto isNum = [](ValueType vt) noexcept {
                return vt == ValueType::DOUBLE || vt == ValueType::SINGLE
                    || vt == ValueType::COMPLEX || vt == ValueType::COMPLEX_SINGLE
                    || isSignedIntegerType(vt) || isUnsignedIntegerType(vt);
            };
            if (isNum(rv.type()) && isNum(commonVt))
                commonVt = (rv.type() == ValueType::COMPLEX || commonVt == ValueType::COMPLEX) ? ValueType::COMPLEX : ValueType::DOUBLE;
            else { allDense = false; break; }
        }
    }
    if (allDense && (commonVt == ValueType::DOUBLE || commonVt == ValueType::SINGLE
                     || commonVt == ValueType::COMPLEX || commonVt == ValueType::COMPLEX_SINGLE
                     || commonVt == ValueType::LOGICAL
                     || isSignedIntegerType(commonVt) || isUnsignedIntegerType(commonVt))) {
        Value out = Value::rankedMatrixUninit(outDims, commonVt, outRank);
        for (keel::usize i = 0u; i < n; ++i) setElem(out, i, results[i]);
        return out;
    }
    keel::SmallArray<keel::usize, 4> shape;
    for (keel::usize k = 0u; k < outRank; ++k) shape.push_back(logicalDim(outDims, k));
    return makeBoxedMat(kTypeAny, "any", shape.as_ref(), outRank, keel::move(results));
}

} // namespace

void Vm::initAsWorkerFrom(const CompiledProgram &prog, keel::ArrayRef<ModuleGlobals> parentGlobals,
                            keel::Atomic<bool> *cancelFlag, bool allowInternal)
{
    prog_ = &prog;
    isWorkerVm_ = true;
    workerCancelFlag_ = cancelFlag;
    allowInternal_ = allowInternal;
    modGlobals_ = snapshotGlobals(parentGlobals);
    regStack_.clear();
    regStack_.reserve(512u);
    frames_.clear();
}

keel::Array<Value> Vm::callTaskMod(keel::StringRef fnName, TypeId typeArg,
                                     keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                     keel::u32 nRequested)
{
    keel::discard(nRequested);
    keel::Array<Value> out;
    auto ret1 = [&](Value v) { out.push_back(keel::move(v)); return keel::move(out); };

    if (fnName == "Channel") {
        keel::i64 cap = 0;
        if (!args.empty()) cap = requireI64Index(args[0], "task.Channel");
        TypeId elTy = kTypeAny;
        if (prog_ && typeArg != kTypeInvalid && prog_->types.get(typeArg).kind == SemTypeKind::ExtHandle
            && !prog_->types.get(typeArg).typeArgs.empty()) {
            elTy = prog_->types.get(typeArg).typeArgs[0];
        }
        EventWakeFn wfn = nullptr;
        void *wctx = nullptr;
        if (const auto *b = findBackend(eng_.facade)) {
            wfn = b->wakeFn();
            wctx = b->wakeCtx();
        }
        return ret1(makeTaskChannel(elTy, cap, wfn, wctx));
    }
    if (fnName == "Mutex") {
        TypeId inTy = kTypeAny;
        if (prog_ && typeArg != kTypeInvalid && prog_->types.get(typeArg).kind == SemTypeKind::ExtHandle
            && !prog_->types.get(typeArg).typeArgs.empty()) {
            inTy = prog_->types.get(typeArg).typeArgs[0];
        }
        return ret1(makeTaskMutex(inTy, args.empty() ? Value::none() : args[0]));
    }
    if (fnName == "isCancelled") return ret1(Value::logicalScalar(currentWorkerIsCancelled()));
    if (fnName == "checkCancel") { checkWorkerCancel(); return out; }
    if (fnName == "sleep" && !args.empty()) {
        const keel::f64 sec = readF64(args[0]);
        if (keel::is_nan(sec) || sec < 0.0)
            throw Error("task.sleep seconds must be >= 0", 0, 0, "", "", "task:invalid_timeout");
        keel::u64 remNs = (sec >= 1.0e9) ? 1000000000000000000ULL : keel::as<keel::u64>(sec * 1.0e9);
        constexpr keel::u64 kSliceNs = 10000000ULL;
        while (remNs > 0u) {
            checkWorkerCancel();
            const keel::u64 step = remNs < kSliceNs ? remNs : kSliceNs;
            keel::sleep_ns(step);
            remNs -= step;
        }
        return out;
    }
    if (fnName == "spawn" && !args.empty()) {
        if (!prog_) throw Error("task.spawn requires active .nk program", 0, 0, "", "", "nk:internal");
        const BasePayload *bp = tryPayload(args[0]);
        if (!bp || bp->tag() != PayloadTag::Closure)
            throw Error("task.spawn expects a .nk function or closure", 0, 0, "", "", "task:invalid_fn");
        const auto *cl = static_cast<const ClosurePayload *>(bp);
        const keel::u32 chunkId = cl->chunkId;
        auto caps = detachCaptures(*cl);
        auto gSnap = snapshotGlobals(modGlobals_.as_ref());
        auto shared = keel::make_arc<TaskShared>();
        shared->progKeepAlive = progArc_;
        EngineImpl *engPtr = &eng_;
        const CompiledProgram *progPtr = shared->progKeepAlive ? shared->progKeepAlive.get() : prog_;
        const bool allowInt = allowInternal_;
        auto thRes = keel::Thread::spawn([engPtr, progPtr, allowInt, progKeepAlive = shared->progKeepAlive,
                                          chunkId, caps = keel::move(caps), gSnap = keel::move(gSnap), shared]() mutable {
            WorkerCancelGuard cg(&shared->cancelFlag);
            try {
                Vm worker(*engPtr);
                worker.initAsWorkerFrom(*progPtr, gSnap.as_ref(), &shared->cancelFlag, allowInt);
                auto res = worker.invokeChunkSync(*progPtr, chunkId, {}, 1u, caps.as_ref());
                Value rv = res.empty() ? Value::none() : detachValueForSend(res[0]);
                keel::LockGuard<keel::Mutex> lk(shared->mtx);
                shared->resultOrErr = rv;
                shared->hasError = false;
                shared->done.store(true, keel::MemoryOrder::Release);
            } catch (const Error &e) {
                Value savedErr;
                bool savedCancel = false;
                const bool hasSaved = consumeInFlightErrorValue(savedErr, savedCancel);
                const auto *sbp = hasSaved ? tryPayload(savedErr) : nullptr;
                const bool matchSaved = sbp && sbp->tag() == PayloadTag::ErrorVal
                    && static_cast<const ErrorPayload *>(sbp)->id.as_ref() == e.identifier().as_ref();
                if (matchSaved) {
                    const bool keepCancel = savedCancel && shared->cancelFlag.load(keel::MemoryOrder::Acquire);
                    if (!keepCancel) savedErr = clearCancelFlagOnError(savedErr);
                    keel::LockGuard<keel::Mutex> lk(shared->mtx);
                    shared->resultOrErr = savedErr;
                    shared->hasError = true;
                    shared->done.store(true, keel::MemoryOrder::Release);
                } else {
                    const bool isCancel = (hasSaved ? savedCancel : consumeInFlightCancelSignal())
                        && shared->cancelFlag.load(keel::MemoryOrder::Acquire);
                    keel::LockGuard<keel::Mutex> lk(shared->mtx);
                    shared->resultOrErr = makeErrorValue(e, {}, isCancel);
                    shared->hasError = true;
                    shared->done.store(true, keel::MemoryOrder::Release);
                }
            } catch (const keel::Exception &e) {
                clearInFlightErrorState();
                Error err(e.what(), 0, 0, "", "", "nk:runtime_error");
                keel::LockGuard<keel::Mutex> lk(shared->mtx);
                shared->resultOrErr = makeErrorValue(err, {}, false);
                shared->hasError = true;
                shared->done.store(true, keel::MemoryOrder::Release);
            }
            shared->doneCv.notify_all();
        });
        if (!thRes.is_ok()) throw Error("Failed to spawn worker thread", 0, 0, "", "", "task:spawn_failed");
        shared->thread = keel::move(*thRes);
        if (taskReg_) taskReg_->track(shared);
        return ret1(makeTaskHandle(kTypeAny, shared));
    }
    if (fnName == "every" && args.size() >= 2u) {
        const keel::f64 sec = readF64(args[0]);
        if (keel::is_nan(sec) || sec <= 0.0)
            throw Error("task.every intervalSec must be > 0", 0, 0, "", "", "task:invalid_timeout");
        const BasePayload *bp = tryPayload(args[1]);
        if (!bp || bp->tag() != PayloadTag::Closure)
            throw Error("task.every expects a .nk function or closure", 0, 0, "", "", "task:invalid_fn");
        const auto *cl = static_cast<const ClosurePayload *>(bp);
        const keel::u32 chunkId = cl->chunkId;
        auto caps = detachCaptures(*cl);
        auto gSnap = snapshotGlobals(modGlobals_.as_ref());
        auto shared = keel::make_arc<TaskShared>();
        shared->isTimer = true;
        shared->progKeepAlive = progArc_;
        EngineImpl *engPtr = &eng_;
        const CompiledProgram *progPtr = shared->progKeepAlive ? shared->progKeepAlive.get() : prog_;
        const bool allowInt = allowInternal_;
        const keel::u64 intervalNs = keel::max<keel::u64>(1000000ULL, keel::as<keel::u64>(sec * 1.0e9));
        auto thRes = keel::Thread::spawn([engPtr, progPtr, chunkId, allowInt, intervalNs, progKeepAlive = shared->progKeepAlive,
                                          caps = keel::move(caps), gSnap = keel::move(gSnap), shared]() mutable {
            WorkerCancelGuard cg(&shared->cancelFlag);
            Vm worker(*engPtr);
            worker.initAsWorkerFrom(*progPtr, gSnap.as_ref(), &shared->cancelFlag, allowInt);
            while (!shared->cancelFlag.load(keel::MemoryOrder::Acquire)) {
                keel::u64 rem = intervalNs;
                constexpr keel::u64 kSliceNs = 5000000ULL;
                while (rem > 0u && !shared->cancelFlag.load(keel::MemoryOrder::Acquire)) {
                    const keel::u64 st = rem < kSliceNs ? rem : kSliceNs;
                    keel::sleep_ns(st);
                    rem -= st;
                }
                if (shared->cancelFlag.load(keel::MemoryOrder::Acquire)) break;
                try {
                    keel::discard(worker.invokeChunkSync(*progPtr, chunkId, {}, 0u, caps.as_ref()));
                    if (const auto *b = findBackend(engPtr->facade)) b->triggerWake();
                } catch (...) { break; }
            }
            keel::LockGuard<keel::Mutex> lk(shared->mtx);
            shared->resultOrErr = Value::none();
            shared->done.store(true, keel::MemoryOrder::Release);
            shared->doneCv.notify_all();
        });
        if (!thRes.is_ok()) throw Error("Failed to spawn timer thread", 0, 0, "", "", "task:spawn_failed");
        shared->thread = keel::move(*thRes);
        if (taskReg_) taskReg_->track(shared);
        return ret1(makeTaskHandle(kTypeVoid, shared));
    }
    if (fnName == "parMap" && args.size() >= 2u) {
        if (!prog_) throw Error("task.parMap requires active .nk program", 0, 0, "", "", "nk:internal");
        Value src = args[0], fnArg = args[1];
        keel::usize maxWorkers = 0u;
        for (keel::usize i = 0u; i < args.size(); ++i) {
            if (i < argNames.size() && !argNames[i].empty()) {
                if (argNames[i] == "src") src = args[i];
                else if (argNames[i] == "fn") fnArg = args[i];
                else if (argNames[i] == "workers") {
                    const keel::i64 w = requireI64Index(args[i], "task.parMap");
                    if (w > 0) maxWorkers = keel::as<keel::usize>(w);
                }
            } else if (i == 2u) {
                const keel::i64 w = requireI64Index(args[i], "task.parMap");
                if (w > 0) maxWorkers = keel::as<keel::usize>(w);
            }
        }
        const BasePayload *cbp = tryPayload(fnArg);
        if (!cbp || cbp->tag() != PayloadTag::Closure)
            throw Error("task.parMap expects a .nk function or closure", 0, 0, "", "", "task:invalid_fn");
        const auto *cl = static_cast<const ClosurePayload *>(cbp);
        const BasePayload *sbp = tryPayload(src);
        const bool isRange = (sbp && sbp->tag() == PayloadTag::Range);
        const bool isList = (sbp && sbp->tag() == PayloadTag::List);
        const bool isBoxedMat = (sbp && sbp->tag() == PayloadTag::BoxedMat);
        keel::usize n = isRange ? keel::as<keel::usize>(keel::max<keel::i64>(0, static_cast<const RangePayload *>(sbp)->len))
            : (isList ? static_cast<const ListPayload *>(sbp)->storage->items.size()
            : (isBoxedMat ? static_cast<const BoxedMatPayload *>(sbp)->numel() : src.numel()));
        keel::Array<Value> results;
        results.resize(n);
        if (n == 0u) return ret1(packParMapResult(keel::move(results), src, isRange, isList));

        Value detachedSrc = detachValueForSend(src);
        const keel::u32 chunkId = cl->chunkId;
        auto caps = detachCaptures(*cl);
        auto gSnap = snapshotGlobals(modGlobals_.as_ref());
        keel::Atomic<bool> abortFlag{false};
        keel::Mutex errMtx;
        bool hasErr = false;
        keel::usize firstErrIdx = n;
        Value firstErrVal;
        EngineImpl *engPtr = &eng_;
        const CompiledProgram *progPtr = prog_;
        const bool allowInt = allowInternal_;
        keel::Atomic<bool> *parentCancel = workerCancelFlag_;

        keel::parallel_for(n, 1u, [&](keel::usize begin, keel::usize end) {
            WorkerCancelGuard cg(&abortFlag);
            Vm worker(*engPtr);
            worker.initAsWorkerFrom(*progPtr, gSnap.as_ref(), &abortFlag, allowInt);
            for (keel::usize i = begin; i < end; ++i) {
                if (abortFlag.load(keel::MemoryOrder::Acquire)) return;
                if (parentCancel && parentCancel->load(keel::MemoryOrder::Acquire)) {
                    abortFlag.store(true, keel::MemoryOrder::Release);
                    keel::LockGuard<keel::Mutex> lk(errMtx);
                    if (!hasErr) {
                        hasErr = true; firstErrIdx = i;
                        Error e("Task was cancelled", 0, 0, "", "", "task:cancelled");
                        firstErrVal = makeErrorValue(e, {}, true);
                    }
                    return;
                }
                const BasePayload *dbp = tryPayload(detachedSrc);
                Value elem = isRange ? static_cast<const RangePayload *>(dbp)->at1Based(keel::as<keel::i64>(i + 1u))
                    : (isList ? static_cast<const ListPayload *>(dbp)->storage->items[i]
                    : (isBoxedMat ? static_cast<const BoxedMatPayload *>(dbp)->buf->elems[i]
                    : getElem(detachedSrc, i)));
                try {
                    Value arg1[1] = {elem};
                    auto outs = worker.invokeChunkSync(*progPtr, chunkId, keel::ArrayRef<Value>(arg1, 1), 1u, caps.as_ref());
                    results[i] = outs.empty() ? Value::none() : detachValueForSend(outs[0]);
                } catch (const Error &e) {
                    Value savedErr;
                    bool savedCancel = false;
                    const bool hasSaved = consumeInFlightErrorValue(savedErr, savedCancel);
                    const auto *sbp = hasSaved ? tryPayload(savedErr) : nullptr;
                    const bool matchSaved = sbp && sbp->tag() == PayloadTag::ErrorVal
                        && static_cast<const ErrorPayload *>(sbp)->id.as_ref() == e.identifier().as_ref();
                    const bool inFlight = hasSaved ? savedCancel : consumeInFlightCancelSignal();
                    const bool isCancel = inFlight
                        && (abortFlag.load(keel::MemoryOrder::Acquire)
                            || (parentCancel && parentCancel->load(keel::MemoryOrder::Acquire)));
                    abortFlag.store(true, keel::MemoryOrder::Release);
                    keel::LockGuard<keel::Mutex> lk(errMtx);
                    if (!hasErr || i < firstErrIdx) {
                        hasErr = true; firstErrIdx = i;
                        if (matchSaved) firstErrVal = isCancel ? savedErr : clearCancelFlagOnError(savedErr);
                        else firstErrVal = makeErrorValue(e, {}, isCancel);
                    }
                    return;
                } catch (const keel::Exception &e) {
                    clearInFlightErrorState();
                    abortFlag.store(true, keel::MemoryOrder::Release);
                    keel::LockGuard<keel::Mutex> lk(errMtx);
                    if (!hasErr || i < firstErrIdx) {
                        hasErr = true; firstErrIdx = i;
                        Error err(e.what(), 0, 0, "", "", "nk:runtime_error");
                        firstErrVal = makeErrorValue(err, {}, false);
                    }
                    return;
                }
            }
        }, keel::as<keel::u32>(maxWorkers));

        if (hasErr) {
            bool keepCancel = false;
            if (!currentWorkerIsCancelled()) {
                firstErrVal = clearCancelFlagOnError(firstErrVal);
            } else if (const auto *bp = tryPayload(firstErrVal);
                       bp && bp->tag() == PayloadTag::ErrorVal
                       && static_cast<const ErrorPayload *>(bp)->isCancelSignal) {
                keepCancel = true;
            }
            setInFlightErrorValue(firstErrVal, keepCancel);
            throw errorValueToException(firstErrVal);
        }
        return ret1(packParMapResult(keel::move(results), src, isRange, isList));
    }
    throw Error(keel::format("Unknown task function '{}'", fnName), 0, 0, "", "", "nk:unknown_member");
}

keel::Array<Value> Vm::callTaskMethod(Value &self, keel::StringRef method,
                                        keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                        keel::u32 nRequested)
{
    keel::unused(argNames, nRequested);
    keel::Array<Value> out;
    auto ret1 = [&](Value v) { out.push_back(keel::move(v)); return keel::move(out); };
    const BasePayload *bp = tryPayload(self);
    if (!bp) return out;
    if (bp->tag() == PayloadTag::TaskHandle) {
        auto *hp = static_cast<const TaskHandlePayload *>(bp);
        if (method == "join") return ret1(hp->shared->join());
        if (method == "cancel") { hp->shared->cancel(); return out; }
        if (method == "isDone") return ret1(Value::logicalScalar(hp->shared->done.load(keel::MemoryOrder::Acquire)));
    } else if (bp->tag() == PayloadTag::TaskChannel) {
        auto *cp = static_cast<const TaskChannelPayload *>(bp);
        if (method == "send" && !args.empty()) { cp->state->send(args[0]); return out; }
        if (method == "trySend" && !args.empty()) return ret1(Value::logicalScalar(cp->state->trySend(args[0])));
        if (method == "sendTimeout" && args.size() >= 2u)
            return ret1(Value::logicalScalar(cp->state->sendTimeout(args[0], readF64(args[1]))));
        if (method == "recv") return ret1(cp->state->recv());
        if (method == "tryRecv") return ret1(cp->state->tryRecv());
        if (method == "recvTimeout" && !args.empty()) return ret1(cp->state->recvTimeout(readF64(args[0])));
        if (method == "close") { cp->state->close(); return out; }
        if (method == "isClosed") return ret1(Value::logicalScalar(cp->state->isClosed()));
    } else if (bp->tag() == PayloadTag::TaskMutex) {
        auto *mp = static_cast<const TaskMutexPayload *>(bp);
        if (method == "withLock" && !args.empty()) {
            keel::LockGuard<keel::Mutex> lk(mp->state->mtx);
            auto cell = keel::make_arc<RefCell>();
            cell->kind = RefCell::Kind::DirectPtr;
            cell->directPtr = &mp->state->value;
            Value refVal = makeRefHandle(cell);
            Value arg1[1] = {refVal};
            keel::Array<Value> res;
            try {
                res = invokeValueSync(args[0], keel::ArrayRef<Value>(arg1, 1), 1u);
            } catch (...) {
                cell->directPtr = nullptr;
                mp->state->value = detachValueForSend(mp->state->value);
                throw;
            }
            cell->directPtr = nullptr;
            mp->state->value = detachValueForSend(mp->state->value);
            return res;
        }
    }
    throw Error(keel::format("Unknown task method '{}'", method), 0, 0, "", "", "nk:unknown_member");
}

} // namespace numkit::nk_lang
