// src/vm/vm.hpp
// Pausable non-recursive .nk register bytecode VM with borrow pinning, LIFO defers,
// standard library bridges, .m interop, and DebugHook integration.
#pragma once

#include <keel/array.h>
#include <keel/atomic.h>
#include <keel/core.h>
#include <keel/hash_map.h>
#include <keel/smart_ptr.h>
#include <keel/string.h>
#include "compiler/bytecode.hpp"
#include "vm/payloads.hpp"
#include <numkit/engine/spi/environment.hpp>
#include <numkit/engine/debug_session.hpp>
#include <numkit/value/value.hpp>

namespace numkit {
struct EngineImpl;
} // namespace numkit

namespace numkit::nk_lang {

struct CompiledProgram;
struct TaskRegistry;

struct RefCell
{
    enum class Kind : keel::u8 { DirectPtr, GlobalSlot, FieldPath, PinMatElem, PinListElem, PinDictElem, WriteBackTemp };
    Kind kind = Kind::DirectPtr;
    Value *directPtr = nullptr;
    Value *rootVarPtr = nullptr;
    bool directInRegStack = false;
    bool rootInRegStack = false;
    keel::usize directStackOffset = 0u;
    keel::usize rootStackOffset = 0u;
    keel::usize frameIdx = 0u;
    keel::u16 regIdx = 0u;
    ModuleId modId = kInvalidId;
    keel::u32 globalSlot = 0u;
    keel::usize matLinearIdx = 0u;
    Value dictKey;
    keel::Array<FieldPathStep> steps;
    keel::Array<keel::u16> stepIdxVals;
    keel::Arc<StructStorage> pinnedStruct;
    keel::Arc<ListStorage> pinnedList;
    keel::Arc<DictStorage> pinnedDict;
    keel::Arc<ElemBuffer> pinnedElemBuf;
    keel::Arc<BoxCell> pinnedBox;
    DataBuffer *pinnedMatBuf = nullptr;
};

struct BorrowRecord
{
    keel::u32 depthId = 0u;
    keel::Arc<RefCell> cell;
    keel::u16 tempSlotReg = 0u;
    bool isWriteBack = false;
    bool isWriteBackStrMat = false;
};

struct DeferEntry
{
    keel::u32 handlerPc = 0u;
    keel::u16 scopeDepth = 0u;
    keel::u16 borrowDepth = 0u;
};

struct TryHandler
{
    keel::u32 catchPc = 0u;
    keel::u16 catchReg = 0u;
    keel::u16 scopeDepth = 0u;
    keel::u16 borrowDepth = 0u;
    keel::usize deferCount = 0u;
    bool isLocalToDefer = false;
    keel::usize deferDepth = 0u;
};

struct UnwindState
{
    enum class Mode : keel::u8 { None, Return, Jump, Exception };
    Mode mode = Mode::None;
    keel::u32 targetPc = 0u;
    keel::u32 targetScope = 0u;
    keel::u16 retBase = 0u;
    keel::u32 retCount = 0u;
    bool hasError = false;
    bool isCancelSignal = false;
    Value errorVal;
};

struct Frame
{
    const Chunk *chunk = nullptr;
    keel::u32 pc = 0u;
    keel::usize regBase = 0u;
    keel::u32 retDstBase = 0u;
    keel::u32 retRequested = 0u;
    bool isTopLevel = false;
    keel::Array<keel::Arc<CaptureSlot>> activeCaptures;
    keel::Array<DeferEntry> defers;
    keel::Array<TryHandler> tries;
    keel::Array<BorrowRecord> borrows;
    UnwindState unwind;
    keel::Array<UnwindState> savedDeferUnwinds;
    bool inDefer = false;
};

struct ModuleGlobals
{
    keel::Array<Value> slots;
    bool initialized = false;
};

struct TaskRegistry;

class Vm
{
public:
    explicit Vm(EngineImpl &eng) noexcept;
    ~Vm();

    Vm(const Vm &) = delete;
    Vm &operator=(const Vm &) = delete;

    Value executeProgram(const CompiledProgram &prog, bool allowInternal = false);
    Value executeProgram(keel::Arc<const CompiledProgram> progArc, bool allowInternal = false);
    void cancelAndJoinBackgroundTasks() noexcept;
    void initAsWorkerFrom(const CompiledProgram &prog, keel::ArrayRef<ModuleGlobals> parentGlobals,
                          keel::Atomic<bool> *cancelFlag, bool allowInternal = false);
    [[nodiscard]] bool isWorkerVm() const noexcept { return isWorkerVm_; }
    [[nodiscard]] keel::ArrayRef<ModuleGlobals> moduleGlobalsRef() const noexcept { return modGlobals_.as_ref(); }
    [[nodiscard]] bool allowInternal() const noexcept { return allowInternal_; }
    ExecStatus startDebug(const CompiledProgram &prog, DebugAction initialAction);
    ExecStatus startDebug(keel::Arc<const CompiledProgram> progArc, DebugAction initialAction);
    ExecStatus resumeDebug(DebugAction action);
    void syncEntryGlobalsToWorkspace();
    void abortDebug();
    [[nodiscard]] bool isPaused() const noexcept { return paused_; }
    [[nodiscard]] bool isWaitingForMVm() const noexcept { return waitingForMVm_; }
    void completePausedMCall(const Value &val);
    [[nodiscard]] Value takeResult() { Value r = result_; result_ = Value(); return r; }

    struct PausedState;
    keel::UniquePtr<PausedState> savePausedState();
    void restorePausedState(keel::UniquePtr<PausedState> state);
    void registerTempCallbackName(keel::String name) { registeredCbNames_.push_back(keel::move(name)); }

    // Frame inspection for DebugSession / DebugWorkspace
    [[nodiscard]] keel::usize frameCount() const noexcept { return frames_.size(); }
    [[nodiscard]] const Chunk *frameChunkAt(keel::usize depthFromTop) const noexcept;
    [[nodiscard]] keel::u32 framePcAt(keel::usize depthFromTop) const noexcept;
    [[nodiscard]] Value *frameRegPtr(keel::usize depthFromTop, keel::u16 reg) noexcept;
    [[nodiscard]] const CompiledProgram *activeProgram() const noexcept { return prog_; }
    [[nodiscard]] keel::Array<ModuleGlobals> &moduleGlobals() noexcept { return modGlobals_; }

    // Callable invocation (used by callbacks / broadcast / toolboxes / .m bridge)
    keel::Array<Value> invokeChunkSync(const CompiledProgram &prog, keel::u32 chunkId,
                                       keel::ArrayRef<Value> args, keel::u32 nRequested,
                                       keel::ArrayRef<keel::Arc<CaptureSlot>> captures = {});
    keel::Array<Value> invokeValueSync(const Value &fnVal, keel::ArrayRef<Value> args,
                                       keel::u32 nRequested);

    // Runtime ops (nk_vm_ops.cpp, nk_vm_index.cpp)
    [[nodiscard]] Value evalBinaryOp(Op op, const Value &a, const Value &b, bool scalarEqOnly = false) const;
    [[nodiscard]] Value evalUnaryOp(Op op, const Value &a) const;
    [[nodiscard]] Value evalCastScalar(const Value &v, TypeId targetTy) const;
    [[nodiscard]] Value evalCoerceImplicit(const Value &v, TypeId targetTy) const;
    [[nodiscard]] Value evalBitcast(const Value &v, TypeId targetTy) const;
    [[nodiscard]] bool evalIsaCheck(const Value &v, TypeId targetTy) const;
    [[nodiscard]] Value evalMakeMatLit(const MatLitDesc &desc, const Value *regs) const;
    [[nodiscard]] Value evalEndLength(const Value &base, keel::u16 axis1) const;
    [[nodiscard]] Value evalIndexGet(const Value &base, keel::ArrayRef<Value> idxs,
                                     keel::ArrayRef<keel::u8> isColon, bool forceScalar, bool forceSlice) const;
    void evalIndexSet(Value &base, keel::ArrayRef<Value> idxs,
                      keel::ArrayRef<keel::u8> isColon, const Value &rhs) const;
    [[nodiscard]] Value evalGetField(const Value &base, keel::StringRef field) const;
    void evalSetField(Value &base, keel::StringRef field, const Value &val) const;

    // Prelude, core methods, std modules, .m interop (nk_vm_prelude.cpp, nk_vm_stdmods.cpp)
    keel::Array<Value> callBuiltin(keel::StringRef name, TypeId typeArg,
                                   keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                   keel::u32 nRequested);
    bool tryCallStaticBuiltin(keel::StringRef name, TypeId typeArg,
                              keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                              keel::u32 nRequested, keel::Array<Value> &out);
    keel::Array<Value> callStdMod(keel::StringRef modName, keel::StringRef fnName, TypeId typeArg,
                                  keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                  keel::u32 nRequested, TypeId retType = kTypeInvalid);
    Value evalJsonEncode(TypeId staticTy, keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames);
    Value evalJsonDecode(TypeId targetTy, keel::ArrayRef<Value> args);
    Value evalBinPack(TypeId staticTy, keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames);
    keel::Array<Value> evalBinUnpack(TypeId targetTy, keel::ArrayRef<Value> args,
                                     keel::ArrayRef<keel::String> argNames, keel::u32 nRequested);
    keel::Array<Value> callIoStdMod(keel::StringRef fnName, keel::ArrayRef<Value> args,
                                    keel::u32 nRequested, bool &outHandled);
    keel::Array<Value> callNativeModuleFn(const NativeModuleDef &nm, keel::StringRef modName,
                                          keel::StringRef fnName, keel::ArrayRef<Value> args,
                                          keel::ArrayRef<keel::String> argNames,
                                          keel::u32 nRequested, TypeId retType);
    keel::Array<Value> callNativeHandleMethod(Value &self, keel::StringRef method,
                                              keel::ArrayRef<Value> args,
                                              keel::ArrayRef<keel::String> argNames,
                                              keel::u32 nRequested, TypeId retType = kTypeInvalid);
    keel::Array<Value> callMethod(Value &self, keel::StringRef method,
                                  keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                  keel::u32 nRequested, TypeId typeArg = kTypeInvalid);
    keel::Array<Value> callTaskMod(keel::StringRef fnName, TypeId typeArg,
                                   keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                   keel::u32 nRequested);
    keel::Array<Value> callTaskMethod(Value &self, keel::StringRef method,
                                      keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                      keel::u32 nRequested);
    keel::Array<Value> callFfiMod(keel::StringRef fnName, TypeId typeArg,
                                  keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                  keel::u32 nRequested);
    keel::Array<Value> callFfiMethod(Value &self, keel::StringRef method, TypeId typeArg,
                                     keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                     keel::u32 nRequested);
    keel::Array<Value> invokeFfiBoundFn(const Value &boundVal, keel::ArrayRef<Value> args,
                                        keel::u32 nRequested);
    keel::Array<Value> callMFile(ModuleId mModId, keel::StringRef memName,
                                 keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames,
                                 keel::u32 nRequested);
    keel::Array<Value> callBroadcast(const Value &fnVal, keel::StringRef fnName,
                                     keel::u64 unpackedMask, keel::ArrayRef<Value> args,
                                     keel::u32 nRequested);
    [[nodiscard]] Value readBorrow(const Value &refVal);
    Value *unwrapRefTarget(Value &refVal) noexcept;
    void writeBorrow(Value &refVal, const Value &val);
    void commitBorrows(Frame &fr, keel::u32 targetDepth);
    void abortBorrows(Frame &fr, keel::u32 targetDepth);
    void pushBorrow(Frame &fr, const BorrowDesc &bd);
    [[nodiscard]] Value *resolveCellDirectPtr(RefCell &c) noexcept
    {
        return c.directInRegStack ? &regStack_[c.directStackOffset] : c.directPtr;
    }
    [[nodiscard]] Value *resolveCellRootPtr(RefCell &c) noexcept
    {
        return c.rootInRegStack ? &regStack_[c.rootStackOffset] : c.rootVarPtr;
    }
    void recordCellDirectPtr(RefCell &c, Value *ptr) noexcept
    {
        c.directPtr = ptr;
        if (ptr && !regStack_.empty() && ptr >= regStack_.data() && ptr < regStack_.data() + regStack_.size()) {
            c.directInRegStack = true;
            c.directStackOffset = keel::as<keel::usize>(ptr - regStack_.data());
        } else {
            c.directInRegStack = false;
            c.directStackOffset = 0u;
        }
    }
    void recordCellRootPtr(RefCell &c, Value *ptr) noexcept
    {
        c.rootVarPtr = ptr;
        if (ptr && !regStack_.empty() && ptr >= regStack_.data() && ptr < regStack_.data() + regStack_.size()) {
            c.rootInRegStack = true;
            c.rootStackOffset = keel::as<keel::usize>(ptr - regStack_.data());
        } else {
            c.rootInRegStack = false;
            c.rootStackOffset = 0u;
        }
    }
    void resetCallSiteCounters() noexcept { callSiteHits_.clear(); }
    [[nodiscard]] keel::u64 nextCallSiteId();
    [[nodiscard]] EngineImpl &engineImplRef() noexcept { return eng_; }
    [[nodiscard]] const CompiledProgram *compiledProg() const noexcept { return prog_; }

private:
    void prepareProgram(const CompiledProgram &prog);
    void pushFrame(keel::u32 chunkId, keel::ArrayRef<Value> args, keel::u32 retDstBase,
                   keel::u32 retReq, bool isTopLevel,
                   keel::ArrayRef<keel::Arc<CaptureSlot>> captures = {});
    ExecStatus runLoop(bool allowPause, keel::usize stopDepth = 0u);
    void handleRuntimeException(const Value &errVal, bool isCancel);
    void beginDeferUnwind(Frame &fr, keel::u16 targetScope);
    keel::Array<CallStackFrame> captureCurrentStack(keel::i32 &outLine, keel::i32 &outCol) const;
    [[nodiscard]] Value *regPtr(const Frame &fr, keel::u16 r) noexcept { return &regStack_[fr.regBase + r]; }
    [[nodiscard]] keel::u8 effectiveRank(const Value &v) const noexcept;
    [[nodiscard]] Value marshalNkToM(const Value &v);
    [[nodiscard]] Value marshalMToNk(const Value &v, bool stampMatrix = false);
    keel::Array<Value> invokeEngineExternal(keel::StringRef name, keel::ArrayRef<Value> args,
                                            keel::u32 nRequested, bool stampOutputs = true);

    EngineImpl &eng_;
    const CompiledProgram *prog_ = nullptr;
    keel::Arc<const CompiledProgram> progArc_;
    keel::UniquePtr<TaskRegistry> taskReg_;
    keel::Array<ModuleGlobals> modGlobals_;
    keel::Array<Value> regStack_;
    keel::Array<Frame> frames_;
    keel::Array<keel::u32> pendingInitOrder_;
    keel::usize pendingInitPos_ = 0u;
    bool paused_ = false;
    bool waitingForMVm_ = false;
    bool isWorkerVm_ = false;
    keel::Atomic<bool> *workerCancelFlag_ = nullptr;
    Environment workerEnv_;
    keel::usize pendingMReg_ = 0u;
    keel::u32 pendingMReq_ = 0u;
    bool allowInternal_ = false;
    Value result_;
    keel::Array<keel::String> registeredCbNames_;
    keel::HashMap<keel::u64, keel::u32> callSiteHits_;
};

[[nodiscard]] Value makeRefHandle(keel::Arc<RefCell> cell);
} // namespace numkit::nk_lang
