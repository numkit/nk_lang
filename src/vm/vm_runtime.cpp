// src/vm/vm_runtime.cpp
// Vm lifecycle, PausedState save/restore, frame stack, exception/defer unwinder,
// debug session control, and callable sync invocation.
#include "vm/vm.hpp"
#include "vm/vm_ffi.hpp"
#include "vm/vm_task.hpp"
#include <numkit/engine/spi/debug_hook.hpp>
#include <numkit/engine/spi/environment.hpp>
#include <numkit/engine/spi/engine_impl.hpp>
#include <numkit/engine/spi/func_registry.hpp>
#include <numkit/engine/spi/session_context.hpp>

#include <keel/format.h>
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

struct Vm::PausedState
{
    const CompiledProgram *prog = nullptr;
    keel::Array<ModuleGlobals> modGlobals;
    keel::Array<Value> regStack;
    keel::Array<Frame> frames;
    keel::Array<keel::u32> pendingInitOrder;
    keel::usize pendingInitPos = 0u;
    bool paused = false;
    bool waitingForMVm = false;
    keel::usize pendingMReg = 0u;
    keel::u32 pendingMReq = 0u;
    bool allowInternal = false;
    Value result;
};

Vm::Vm(EngineImpl &eng) noexcept
    : eng_(eng)
    , taskReg_(keel::make_unique<TaskRegistry>())
{}

Vm::~Vm()
{
    cancelAndJoinBackgroundTasks();
    if (eng_.funcs) {
        keel::LockGuard<keel::Mutex> lk(globalCallbackMutex());
        for (const auto &nm : registeredCbNames_)
            eng_.funcs->state().externalFuncs.remove(nm.as_ref());
    }
    registeredCbNames_.clear();
}

void Vm::cancelAndJoinBackgroundTasks() noexcept
{
    if (taskReg_) taskReg_->cancelAndJoinAll();
}

keel::UniquePtr<Vm::PausedState> Vm::savePausedState()
{
    auto st = keel::make_unique<PausedState>();
    st->prog = prog_;
    st->modGlobals = keel::move(modGlobals_);
    modGlobals_.clear();
    st->regStack = keel::move(regStack_);
    regStack_.clear();
    st->frames.reserve(frames_.size());
    for (const auto &fr : frames_) {
        Frame fc;
        fc.chunk = fr.chunk;
        fc.pc = fr.pc;
        fc.regBase = fr.regBase;
        fc.retDstBase = fr.retDstBase;
        fc.retRequested = fr.retRequested;
        fc.isTopLevel = fr.isTopLevel;
        fc.activeCaptures = fr.activeCaptures.clone();
        fc.defers = fr.defers.clone();
        fc.tries = fr.tries.clone();
        fc.borrows = fr.borrows.clone();
        fc.unwind = fr.unwind;
        fc.savedDeferUnwinds = fr.savedDeferUnwinds.clone();
        fc.inDefer = fr.inDefer;
        st->frames.push_back(keel::move(fc));
    }
    st->pendingInitOrder = pendingInitOrder_.clone();
    st->pendingInitPos = pendingInitPos_;
    st->paused = paused_;
    st->waitingForMVm = waitingForMVm_;
    st->pendingMReg = pendingMReg_;
    st->pendingMReq = pendingMReq_;
    st->allowInternal = allowInternal_;
    st->result = result_;
    return st;
}

void Vm::restorePausedState(keel::UniquePtr<PausedState> st)
{
    if (!st) return;
    prog_ = st->prog;
    if (modGlobals_.size() == st->modGlobals.size()) {
        for (keel::usize m = 0u; m < st->modGlobals.size(); ++m) {
            modGlobals_[m].initialized = st->modGlobals[m].initialized;
            if (modGlobals_[m].slots.size() == st->modGlobals[m].slots.size()) {
                for (keel::usize s = 0u; s < st->modGlobals[m].slots.size(); ++s)
                    modGlobals_[m].slots[s] = keel::move(st->modGlobals[m].slots[s]);
            } else {
                modGlobals_[m].slots = keel::move(st->modGlobals[m].slots);
            }
        }
    } else {
        modGlobals_ = keel::move(st->modGlobals);
    }
    if (regStack_.size() == st->regStack.size()) {
        for (keel::usize i = 0u; i < st->regStack.size(); ++i)
            regStack_[i] = keel::move(st->regStack[i]);
    } else {
        regStack_ = keel::move(st->regStack);
    }
    frames_ = keel::move(st->frames);
    pendingInitOrder_ = keel::move(st->pendingInitOrder);
    pendingInitPos_ = st->pendingInitPos;
    paused_ = st->paused;
    waitingForMVm_ = st->waitingForMVm;
    pendingMReg_ = st->pendingMReg;
    pendingMReq_ = st->pendingMReq;
    allowInternal_ = st->allowInternal;
    result_ = st->result;
}

void Vm::completePausedMCall(const Value &val)
{
    if (!waitingForMVm_) return;
    waitingForMVm_ = false;
    if (pendingMReq_ >= 1u && pendingMReg_ < regStack_.size())
        regStack_[pendingMReg_] = marshalMToNk(val, false);
}

void Vm::prepareProgram(const CompiledProgram &prog)
{
    prog_ = &prog;
    modGlobals_.clear();
    modGlobals_.resize(prog.modules.size());
    for (keel::usize i = 0u; i < prog.modules.size(); ++i)
        modGlobals_[i].slots.resize(prog.modules[i].numGlobals);
    if (!prog.replSeedGlobals.empty() && prog.entryModuleId < prog.modules.size()) {
        const auto &entryMod = prog.modules[prog.entryModuleId];
        auto &gSlots = modGlobals_[prog.entryModuleId].slots;
        Environment &wenv = eng_.session->workspaceEnv();
        for (const auto &nm : prog.replSeedGlobals) {
            if (const keel::u32 *slot = entryMod.globalSlots.get(nm.as_ref()); slot && *slot < gSlots.size()) {
                if (const Value *wv = wenv.get(nm.as_ref())) {
                    gSlots[*slot] = *wv;
                }
            }
        }
    }
    regStack_.clear();
    regStack_.reserve(2048u);
    frames_.clear();
    pendingInitOrder_ = prog.initOrder.clone();
    pendingInitPos_ = 0u;
    paused_ = false;
    waitingForMVm_ = false;
    pendingMReg_ = 0u;
    pendingMReq_ = 0u;
    result_ = Value();
}

void Vm::pushFrame(keel::u32 chunkId, keel::ArrayRef<Value> args, keel::u32 retDstBase,
                     keel::u32 retReq, bool isTopLevel,
                     keel::ArrayRef<keel::Arc<CaptureSlot>> captures)
{
    if (!prog_ || chunkId >= prog_->chunks.size())
        throw Error("Invalid .nk chunk id", 0, 0, "", "", "nk:internal");
    if (frames_.size() >= 1024u)
        throw Error("Stack overflow in .nk execution", 0, 0, "", "", "nk:stack_overflow");
    const Chunk &ch = prog_->chunks[chunkId];
    const keel::usize base = regStack_.size();
    regStack_.resize(base + ch.numRegs);
    for (keel::usize i = 0u; i < keel::min<keel::usize>(args.size(), ch.numParams); ++i)
        regStack_[base + i] = args[i];
    Frame fr;
    fr.chunk = &ch;
    fr.regBase = base;
    fr.retDstBase = retDstBase;
    fr.retRequested = retReq;
    fr.isTopLevel = isTopLevel;
    fr.activeCaptures.reserve(captures.size());
    for (const auto &c : captures) fr.activeCaptures.push_back(c);
    frames_.push_back(keel::move(fr));
    if (!isWorkerVm_) {
        if (DebugHook *dh = eng_.session->debugHook()) {
            DebugCallFrame dcf;
            dcf.file = ch.filePath.clone();
            dcf.functionName = ch.name.clone();
            dcf.line = ch.sourceMap.empty() ? keel::u16{1} : keel::as<keel::u16>(ch.sourceMap[0].line);
            dh->pushFrame(keel::move(dcf));
        }
    }
}

void Vm::beginDeferUnwind(Frame &fr, keel::u16 targetScope)
{
    if (!fr.defers.empty() && fr.defers.back().scopeDepth >= targetScope) {
        const DeferEntry de = fr.defers.back();
        fr.defers.pop_back();
        fr.inDefer = true;
        fr.pc = de.handlerPc;
        return;
    }
    fr.inDefer = false;
}

keel::Array<CallStackFrame> Vm::captureCurrentStack(keel::i32 &outLine, keel::i32 &outCol) const
{
    outLine = 0;
    outCol = 0;
    keel::Array<CallStackFrame> stack;
    stack.reserve(frames_.size());
    for (keel::usize idx = frames_.size(); idx > 0u; --idx) {
        const Frame &fr = frames_[idx - 1u];
        if (!fr.chunk) continue;
        const keel::usize pcIdx = (fr.pc > 0u && fr.pc <= fr.chunk->sourceMap.size()) ? (fr.pc - 1u) : 0u;
        const SourceLoc loc = (pcIdx < fr.chunk->sourceMap.size()) ? fr.chunk->sourceMap[pcIdx] : SourceLoc{};
        CallStackFrame sf;
        sf.file = fr.chunk->filePath.clone();
        sf.name = fr.chunk->name.clone();
        sf.line = keel::as<keel::i32>(loc.line);
        sf.col = keel::as<keel::i32>(loc.col);
        if (stack.empty()) {
            outLine = sf.line;
            outCol = sf.col;
        }
        stack.push_back(keel::move(sf));
    }
    return stack;
}

void Vm::handleRuntimeException(const Value &errVal, bool isCancel)
{
    Value curErr = errVal;
    bool curCancel = isCancel;
    auto stampCancel = [](const Value &ev) -> Value {
        const auto *bp = tryPayload(ev);
        if (!bp || bp->tag() != PayloadTag::ErrorVal) return ev;
        const auto *ep = static_cast<const ErrorPayload *>(bp);
        if (ep->isCancelSignal) return ev;
        auto cp = keel::make_arc<ErrorPayload>();
        cp->id = ep->id.clone();
        cp->message = ep->message.clone();
        cp->file = ep->file.clone();
        cp->line = ep->line;
        cp->stackList = ep->stackList;
        cp->isCancelSignal = true;
        auto st = keel::make_arc<ObjectState>();
        st->className = keel::String::from("__nk_Error");
        st->native = keel::move(cp);
        return objects::create("__nk_Error", keel::move(st), false);
    };

    auto appendSuppressed = [](const Value &secVal, const Value &primVal) -> Value {
        const auto *sbp = tryPayload(secVal);
        const auto *pbp = tryPayload(primVal);
        if (!sbp || sbp->tag() != PayloadTag::ErrorVal || !pbp || pbp->tag() != PayloadTag::ErrorVal)
            return secVal;
        const auto *sep = static_cast<const ErrorPayload *>(sbp);
        const auto *pep = static_cast<const ErrorPayload *>(pbp);
        keel::Array<Value> items;
        if (const auto *lbp = tryPayload(sep->stackList); lbp && lbp->tag() == PayloadTag::List) {
            const auto *lp = static_cast<const ListPayload *>(lbp);
            if (lp->storage) items = lp->storage->items.clone();
        }
        items.push_back(makeStr(keel::format("suppressed [{}]: {}", pep->id, pep->message)));
        auto cp = keel::make_arc<ErrorPayload>();
        cp->id = sep->id.clone();
        cp->message = sep->message.clone();
        cp->file = sep->file.clone();
        cp->line = sep->line;
        cp->stackList = makeList(kTypeStr, keel::move(items));
        cp->isCancelSignal = sep->isCancelSignal;
        auto st = keel::make_arc<ObjectState>();
        st->className = keel::String::from("__nk_Error");
        st->native = keel::move(cp);
        return objects::create("__nk_Error", keel::move(st), false);
    };

    while (!frames_.empty()) {
        Frame &fr = frames_.back();
        const keel::usize curDeferDepth = fr.savedDeferUnwinds.size();
        bool inAnyActiveDefer = false;
        for (const auto &af : frames_) {
            if (!af.savedDeferUnwinds.empty()) { inAnyActiveDefer = true; break; }
        }

        // 1. Local try/catch at the current defer depth catches non-cancel exceptions
        //    and also suspends cancel piercing while inside any active defer body (§4.6.2, §6.2).
        if ((!curCancel || inAnyActiveDefer) && !fr.tries.empty() && fr.tries.back().deferDepth == curDeferDepth) {
            const TryHandler th = fr.tries.back();
            if (fr.defers.size() > th.deferCount) {
                const DeferEntry de = fr.defers.back();
                fr.defers.pop_back();
                UnwindState uw;
                uw.mode = UnwindState::Mode::Exception;
                uw.hasError = true;
                uw.errorVal = curErr;
                uw.isCancelSignal = curCancel;
                fr.savedDeferUnwinds.push_back(keel::move(uw));
                fr.unwind = UnwindState{};
                fr.inDefer = true;
                fr.pc = de.handlerPc;
                return;
            }
            abortBorrows(fr, th.borrowDepth);
            fr.tries.pop_back();
            *regPtr(fr, th.catchReg) = curErr;
            fr.unwind = UnwindState{};
            fr.inDefer = !fr.savedDeferUnwinds.empty();
            fr.pc = th.catchPc;
            return;
        }

        // 2. Exception escaping out of an active defer body records suppressed primary error
        //    and inherits outer isCancelSignal (§4.6.2, §6.2).
        if (!fr.savedDeferUnwinds.empty()) {
            while (!fr.tries.empty() && fr.tries.back().deferDepth == curDeferDepth)
                fr.tries.pop_back();
            UnwindState outer = fr.savedDeferUnwinds.back();
            fr.savedDeferUnwinds.pop_back();
            fr.inDefer = !fr.savedDeferUnwinds.empty();
            if (outer.mode == UnwindState::Mode::Exception && outer.hasError) {
                curErr = appendSuppressed(curErr, outer.errorVal);
            }
            if (outer.isCancelSignal) {
                curCancel = true;
                curErr = stampCancel(curErr);
            }
            continue;
        }

        // 3. Top-level frame unwind (deferDepth == 0): cancel pierces all remaining tries.
        if (curCancel) fr.tries.clear();
        fr.unwind.mode = UnwindState::Mode::Exception;
        fr.unwind.hasError = true;
        fr.unwind.errorVal = curErr;
        fr.unwind.isCancelSignal = curCancel;
        if (!fr.defers.empty()) {
            const DeferEntry de = fr.defers.back();
            fr.defers.pop_back();
            fr.savedDeferUnwinds.push_back(fr.unwind);
            fr.unwind = UnwindState{};
            fr.inDefer = true;
            fr.pc = de.handlerPc;
            return;
        }
        abortBorrows(fr, 0u);
        if (!isWorkerVm_) {
            if (DebugHook *dh = eng_.session->debugHook()) dh->popFrame();
        }
        const bool wasTop = fr.isTopLevel;
        const keel::usize base = fr.regBase;
        frames_.pop_back();
        regStack_.resize(base);
        if (wasTop) break;
    }
    setInFlightErrorValue(curErr, curCancel);
    throw errorValueToException(curErr);
}

Value Vm::executeProgram(keel::Arc<const CompiledProgram> progArc, bool allowInternal)
{
    progArc_ = progArc;
    return executeProgram(*progArc, allowInternal);
}

Value Vm::executeProgram(const CompiledProgram &prog, bool allowInternal)
{
    clearInFlightErrorState();
    struct ErrClearGuard { ~ErrClearGuard() noexcept { clearInFlightErrorState(); } } _ecg;
    allowInternal_ = allowInternal;
    prepareProgram(prog);
    while (pendingInitPos_ < pendingInitOrder_.size()) {
        const keel::u32 mi = pendingInitOrder_[pendingInitPos_++];
        if (!modGlobals_[mi].initialized && prog.modules[mi].initChunkId != kInvalidId) {
            modGlobals_[mi].initialized = true;
            pushFrame(prog.modules[mi].initChunkId, {}, 0u, 0u, true);
            keel::discard(runLoop(false));
        }
    }
    const keel::u32 mainCid = prog.modules[prog.entryModuleId].mainChunkId;
    if (mainCid != kInvalidId) {
        pushFrame(mainCid, {}, 0u, 1u, true);
        keel::discard(runLoop(false));
    }
    return takeResult();
}

void Vm::syncEntryGlobalsToWorkspace()
{
    if (!prog_ || prog_->entryModuleId >= prog_->modules.size()
        || prog_->entryModuleId >= modGlobals_.size())
        return;
    const auto &entryMod = prog_->modules[prog_->entryModuleId];
    const auto &gSlots = modGlobals_[prog_->entryModuleId].slots;
    Environment &wenv = eng_.session->workspaceEnv();
    for (const auto &[nm, slot] : entryMod.globalSlots) {
        if (slot < gSlots.size() && !gSlots[slot].isUnset() && !gSlots[slot].isDeleted())
            wenv.set(nm.as_ref(), gSlots[slot]);
    }
}

ExecStatus Vm::startDebug(keel::Arc<const CompiledProgram> progArc, DebugAction initialAction)
{
    progArc_ = progArc;
    return startDebug(*progArc, initialAction);
}

ExecStatus Vm::startDebug(const CompiledProgram &prog, DebugAction initialAction)
{
    allowInternal_ = true;
    prepareProgram(prog);
    if (DebugHook *dh = eng_.session->debugHook()) dh->reset(initialAction);
    while (pendingInitPos_ < pendingInitOrder_.size()) {
        const keel::u32 mi = pendingInitOrder_[pendingInitPos_++];
        if (!modGlobals_[mi].initialized && prog.modules[mi].initChunkId != kInvalidId) {
            modGlobals_[mi].initialized = true;
            pushFrame(prog.modules[mi].initChunkId, {}, 0u, 0u, true);
            const ExecStatus st = runLoop(true);
            if (st == ExecStatus::Paused) { paused_ = true; return ExecStatus::Paused; }
        }
    }
    const keel::u32 mainCid = prog.modules[prog.entryModuleId].mainChunkId;
    if (mainCid != kInvalidId) {
        pushFrame(mainCid, {}, 0u, 1u, true);
        const ExecStatus st = runLoop(true);
        paused_ = (st == ExecStatus::Paused);
        return st;
    }
    paused_ = false;
    return ExecStatus::Completed;
}

ExecStatus Vm::resumeDebug(DebugAction action)
{
    if (DebugHook *dh = eng_.session->debugHook())
        dh->setResumeAction(action, keel::as<keel::i32>(frames_.size()));
    paused_ = false;
    while (true) {
        if (!frames_.empty()) {
            const ExecStatus st = runLoop(true);
            if (st == ExecStatus::Paused) { paused_ = true; return ExecStatus::Paused; }
        }
        if (pendingInitPos_ < pendingInitOrder_.size()) {
            const keel::u32 mi = pendingInitOrder_[pendingInitPos_++];
            if (!modGlobals_[mi].initialized && prog_->modules[mi].initChunkId != kInvalidId) {
                modGlobals_[mi].initialized = true;
                pushFrame(prog_->modules[mi].initChunkId, {}, 0u, 0u, true);
                continue;
            }
            continue;
        }
        break;
    }
    return ExecStatus::Completed;
}

void Vm::abortDebug()
{
    while (!frames_.empty()) {
        abortBorrows(frames_.back(), 0u);
        if (DebugHook *dh = eng_.session->debugHook()) dh->popFrame();
        frames_.pop_back();
    }
    regStack_.clear();
    paused_ = false;
    waitingForMVm_ = false;
}

keel::Array<Value> Vm::invokeChunkSync(const CompiledProgram &prog, keel::u32 chunkId,
                                         keel::ArrayRef<Value> args, keel::u32 nRequested,
                                         keel::ArrayRef<keel::Arc<CaptureSlot>> captures)
{
    const CompiledProgram *prevProg = prog_;
    prog_ = &prog;
    const keel::usize targetDepth = frames_.size();
    const keel::usize outBase = regStack_.size();
    regStack_.resize(outBase + keel::max<keel::u32>(1u, nRequested));
    pushFrame(chunkId, args, keel::as<keel::u32>(outBase), nRequested, false, captures);
    while (frames_.size() > targetDepth) {
        try {
            keel::discard(runLoop(false, targetDepth));
        } catch (...) {
            prog_ = prevProg;
            throw;
        }
    }
    keel::Array<Value> outs;
    outs.reserve(nRequested);
    for (keel::u32 i = 0u; i < nRequested; ++i) outs.push_back(regStack_[outBase + i]);
    regStack_.resize(outBase);
    prog_ = prevProg;
    return outs;
}

keel::Array<Value> Vm::invokeValueSync(const Value &fnVal, keel::ArrayRef<Value> args,
                                         keel::u32 nRequested)
{
    if (const auto *bp = tryPayload(fnVal); bp && bp->tag() == PayloadTag::Closure) {
        const auto *cl = static_cast<const ClosurePayload *>(bp);
        return invokeChunkSync(*prog_, cl->chunkId, args, nRequested, cl->captures.as_ref());
    }
    if (const auto *bp = tryPayload(fnVal); bp && bp->tag() == PayloadTag::FfiBoundFn) {
        return invokeFfiBoundFn(fnVal, args, nRequested);
    }
    if (fnVal.isFuncHandle())
        return eng_.facade.callFunctionHandleMulti(fnVal, args, nRequested);
    throw Error("Value is not callable", 0, 0, "", "", "nk:not_callable");
}

const Chunk *Vm::frameChunkAt(keel::usize depthFromTop) const noexcept
{
    if (depthFromTop >= frames_.size()) return nullptr;
    return frames_[frames_.size() - 1u - depthFromTop].chunk;
}

keel::u32 Vm::framePcAt(keel::usize depthFromTop) const noexcept
{
    if (depthFromTop >= frames_.size()) return 0u;
    return frames_[frames_.size() - 1u - depthFromTop].pc;
}

Value *Vm::frameRegPtr(keel::usize depthFromTop, keel::u16 reg) noexcept
{
    if (depthFromTop >= frames_.size()) return nullptr;
    const Frame &fr = frames_[frames_.size() - 1u - depthFromTop];
    if (reg >= fr.chunk->numRegs) return nullptr;
    return &regStack_[fr.regBase + reg];
}

} // namespace numkit::nk_lang
