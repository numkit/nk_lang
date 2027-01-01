// src/vm/vm_exec.cpp
// Core .nk bytecode dispatch loop (runLoop) with pausable debug hooks and .nk -> .m stepping.
#include "vm/vm.hpp"
#include "vm/vm_ffi.hpp"
#include "vm/vm_task.hpp"
#include <numkit/engine/lang_backend.hpp>
#include <numkit/engine/spi/debug_hook.hpp>
#include <numkit/engine/spi/engine_impl.hpp>
#include <numkit/engine/spi/session_context.hpp>

#include <keel/format.h>
#include <keel/fs.h>
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

namespace {

bool isTruthy(const Value &v) noexcept
{
    if (v.isNone() || v.isUnset()) return false;
    return v.toBool();
}

keel::usize nextUtf8Offset(keel::StringRef s, keel::usize off) noexcept
{
    if (off >= s.size()) return s.size();
    const keel::u8 b0 = keel::as<keel::u8>(s[off]);
    keel::usize step = 1u;
    if ((b0 & 0xE0u) == 0xC0u) step = 2u;
    else if ((b0 & 0xF0u) == 0xE0u) step = 3u;
    else if ((b0 & 0xF8u) == 0xF0u) step = 4u;
    return keel::min(off + step, s.size());
}

Value sliceMatrixAxis(const Value &src, keel::usize sIdx, keel::usize ax, bool dropLast)
{
    const Dims d = src.dims();
    const keel::u8 srcRank = keel::max<keel::u8>(2u, src.explicitRank() >= 2u ? src.explicitRank() : keel::as<keel::u8>(d.ndim()));
    keel::SmallArray<keel::usize, 4> shape, outShape, srcStrides;
    keel::usize st = 1u;
    for (keel::usize k = 0u; k < srcRank; ++k) {
        const keel::usize dk = logicalDim(d, k);
        shape.push_back(dk);
        outShape.push_back((k == ax) ? 1u : dk);
        srcStrides.push_back(st);
        st *= dk;
    }
    keel::u8 outRank = srcRank;
    if (dropLast && srcRank >= 3u && ax == keel::as<keel::usize>(srcRank - 1u)) {
        outShape.pop_back();
        outRank = keel::as<keel::u8>(outShape.size());
    }
    Dims outDims = makeDims(outShape.as_ref());
    Value out = Value::rankedMatrixUninit(outDims, src.type(), outRank);
    const keel::usize outN = out.numel();
    for (keel::usize oi = 0u; oi < outN; ++oi) {
        keel::usize rem = oi, srcLin = 0u;
        for (keel::usize k = 0u; k < shape.size(); ++k) {
            const keel::usize coord = (k == ax) ? sIdx : (rem % outShape[k]);
            if (k != ax) rem /= outShape[k];
            srcLin += coord * srcStrides[k];
        }
        setElem(out, oi, getElem(src, srcLin));
    }
    return out;
}

struct RecSlotPayload final : BasePayload
{
    keel::Arc<CaptureSlot> slot;
    PayloadTag tag() const noexcept override { return PayloadTag::Closure; }
    keel::Arc<NativePayload> clone(keel::Allocator *) const override
    {
        auto cp = keel::make_arc<RecSlotPayload>(); cp->slot = slot; return cp;
    }
};

struct OriginGuard
{
    SessionContext &sess;
    bool active = false;
    ~OriginGuard() noexcept { if (active) sess.popScriptOrigin(); }
};

} // namespace

ExecStatus Vm::runLoop(bool allowPause, keel::usize stopDepth)
{
    while (frames_.size() > stopDepth) {
        Frame &fr = frames_.back();
        const Chunk &ch = *fr.chunk;
        if (fr.pc >= ch.code.size()) {
            abortBorrows(fr, 0u);
            if (!isWorkerVm_) {
                if (DebugHook *dh = eng_.session->debugHook()) dh->popFrame();
            }
            const keel::usize base = fr.regBase;
            frames_.pop_back();
            regStack_.resize(base);
            continue;
        }

        if (!isWorkerVm_ && allowPause && ch.isStmtBoundary[fr.pc] != 0u) {
            if (DebugHook *dh = eng_.session->debugHook()) {
                const SourceLoc loc = ch.sourceMap[fr.pc];
                if (!dh->checkLine(keel::as<keel::u16>(loc.line),
                                   keel::as<keel::u16>(loc.col),
                                   keel::as<keel::i32>(frames_.size()))) {
                    return ExecStatus::Paused;
                }
            }
        }

        const Ins ins = ch.code[fr.pc++];
        try {
            switch (ins.op) {
            case Op::Nop: break;
            case Op::LoadConst: *regPtr(fr, ins.a) = ch.consts[ins.imm]; break;
            case Op::LoadNone: *regPtr(fr, ins.a) = Value::none(); break;
            case Op::LoadUnset: *regPtr(fr, ins.a) = Value(); break;
            case Op::LoadBool: *regPtr(fr, ins.a) = Value::logicalScalar(ins.b != 0u); break;
            case Op::LoadI64Imm: *regPtr(fr, ins.a) = ch.consts[ins.imm]; break;
            case Op::Move:
            case Op::CloneValue:
                *regPtr(fr, ins.a) = *regPtr(fr, ins.b);
                break;
            case Op::LoadGlobal:
                *regPtr(fr, ins.a) = modGlobals_[ins.c].slots[ins.imm];
                break;
            case Op::StoreGlobal:
                modGlobals_[ins.c].slots[ins.imm] = *regPtr(fr, ins.a);
                break;
            case Op::LoadCapture: {
                const auto &cap = fr.activeCaptures[ins.imm];
                *regPtr(fr, ins.a) = cap ? cap->value : Value::none();
                break;
            }
            case Op::InitRecCapture: {
                if (ins.flags == 0u) {
                    auto slot = keel::make_arc<CaptureSlot>();
                    auto rp = keel::make_arc<RecSlotPayload>();
                    rp->slot = slot;
                    auto st = keel::make_arc<ObjectState>();
                    st->className = keel::String::from("__nk_recslot");
                    st->native = rp;
                    *regPtr(fr, ins.a) = objects::create("__nk_recslot", keel::move(st), true);
                } else {
                    const Value &slotObj = *regPtr(fr, ins.a);
                    const auto *rp = static_cast<const RecSlotPayload *>(objects::stateConst(slotObj)->native.get());
                    rp->slot->value = *regPtr(fr, ins.b);
                }
                break;
            }
            case Op::CastScalar:
                *regPtr(fr, ins.a) = evalCastScalar(*regPtr(fr, ins.b), ins.imm);
                break;
            case Op::CoerceImplicit:
                *regPtr(fr, ins.a) = evalCoerceImplicit(*regPtr(fr, ins.b), ins.imm);
                break;
            case Op::CheckMatType: {
                Value coerced = evalCoerceImplicit(*regPtr(fr, ins.b), ins.imm);
                if (!evalIsaCheck(coerced, ins.imm))
                    throw Error("Matrix shape/type mismatch at runtime boundary", 0, 0, "", "", "nk:shape_mismatch");
                *regPtr(fr, ins.a) = coerced;
                break;
            }
            case Op::IsaCheck:
                *regPtr(fr, ins.a) = Value::logicalScalar(evalIsaCheck(*regPtr(fr, ins.b), ins.imm));
                break;
            case Op::UnwrapOr:
                *regPtr(fr, ins.a) = regPtr(fr, ins.b)->isNone() ? *regPtr(fr, ins.c) : *regPtr(fr, ins.b);
                break;
            case Op::Bitcast:
                *regPtr(fr, ins.a) = evalBitcast(*regPtr(fr, ins.b), ins.imm);
                break;
            case Op::UnaryNeg:
            case Op::UnaryPos:
            case Op::UnaryNot:
            case Op::TransposeConj:
            case Op::TransposeNonConj:
                *regPtr(fr, ins.a) = evalUnaryOp(ins.op, *regPtr(fr, ins.b));
                break;
            case Op::BinAdd: case Op::BinSub: case Op::BinMul: case Op::BinDiv:
            case Op::BinLeftDiv: case Op::ElemMul: case Op::ElemDiv: case Op::BinPow:
            case Op::ElemPow: case Op::CmpEq: case Op::CmpNe: case Op::CmpLt:
            case Op::CmpLe: case Op::CmpGt: case Op::CmpGe: case Op::ElemAnd: case Op::ElemOr:
                *regPtr(fr, ins.a) = evalBinaryOp(ins.op, *regPtr(fr, ins.b), *regPtr(fr, ins.c), ins.flags != 0u);
                break;
            case Op::MakeRange2: {
                const Value &va = *regPtr(fr, ins.b), &vb = *regPtr(fr, ins.c);
                if (va.type() == ValueType::DOUBLE || vb.type() == ValueType::DOUBLE
                    || va.type() == ValueType::SINGLE || vb.type() == ValueType::SINGLE)
                    *regPtr(fr, ins.a) = makeFloatRange(readF64(va), 1.0, readF64(vb));
                else
                    *regPtr(fr, ins.a) = makeIntRange(requireI64Index(va, "range"), 1, requireI64Index(vb, "range"));
                break;
            }
            case Op::MakeRange3: {
                const Value &va = *regPtr(fr, ins.b), &vs = *regPtr(fr, ins.c);
                const Value &vb = *regPtr(fr, keel::as<keel::u16>(ins.imm));
                if (va.type() == ValueType::DOUBLE || vs.type() == ValueType::DOUBLE || vb.type() == ValueType::DOUBLE
                    || va.type() == ValueType::SINGLE || vs.type() == ValueType::SINGLE || vb.type() == ValueType::SINGLE)
                    *regPtr(fr, ins.a) = makeFloatRange(readF64(va), readF64(vs), readF64(vb));
                else
                    *regPtr(fr, ins.a) = makeIntRange(requireI64Index(va, "range"),
                                                        requireI64Index(vs, "range"),
                                                        requireI64Index(vb, "range"));
                break;
            }
            case Op::MakeColonAll: *regPtr(fr, ins.a) = makeIntRange(1, 1, 0); break;
            case Op::MakeMatLit:
            case Op::MakeMatTable:
                *regPtr(fr, ins.a) = evalMakeMatLit(ch.matDescs[ins.imm], &regStack_[fr.regBase]);
                break;
            case Op::MakeList: {
                const CallDesc &cd = ch.callDescs[ins.imm];
                keel::Array<Value> items;
                items.reserve(cd.argRegs.size());
                for (keel::u16 ar : cd.argRegs) items.push_back(*regPtr(fr, ar));
                *regPtr(fr, ins.a) = makeList(cd.typeArg, keel::move(items));
                break;
            }
            case Op::MakeDict: *regPtr(fr, ins.a) = makeDict(ins.b, ins.c); break;
            case Op::MakeStruct: {
                const StructLitDesc &sd = ch.structDescs[ins.imm];
                auto fnames = keel::make_arc<keel::Array<keel::String>>();
                keel::Array<Value> fvals;
                for (keel::usize i = 0u; i < sd.fieldNames.size(); ++i) {
                    fnames->push_back(sd.fieldNames[i].clone());
                    fvals.push_back(*regPtr(fr, sd.fieldRegs[i]));
                }
                *regPtr(fr, ins.a) = makeStruct(sd.typeId, sd.structName.as_ref(), keel::move(fnames), keel::move(fvals));
                break;
            }
            case Op::MakeEnum: {
                const EnumLitDesc &ed = ch.enumDescs[ins.imm];
                *regPtr(fr, ins.a) = makeEnum(ed.typeId, ed.enumName.as_ref(), ed.variantName.as_ref(),
                                                ed.underlyingIntType, ed.signedVal, ed.unsignedBits);
                break;
            }
            case Op::MakeBox: *regPtr(fr, ins.a) = makeBox(ins.imm, *regPtr(fr, ins.b)); break;
            case Op::MakeClosure: {
                const ClosureDesc &cd = ch.closureDescs[ins.imm];
                keel::Array<keel::Arc<CaptureSlot>> caps;
                for (keel::usize i = 0u; i < cd.captureRegs.size(); ++i) {
                    const Value &cv = *regPtr(fr, cd.captureRegs[i]);
                    if (cd.captureIsRecSlot[i] && cv.isObject() && objects::classNameRef(cv) == "__nk_recslot") {
                        caps.push_back(static_cast<const RecSlotPayload *>(objects::stateConst(cv)->native.get())->slot);
                    } else {
                        auto slot = keel::make_arc<CaptureSlot>();
                        const bool snapRef = (i < cd.captureIsRefSnapshot.size()) && cd.captureIsRefSnapshot[i];
                        slot->value = snapRef ? readBorrow(cv) : cv;
                        caps.push_back(keel::move(slot));
                    }
                }
                *regPtr(fr, ins.a) = makeClosure(cd.chunkId, cd.fnTypeId, cd.debugName.as_ref(), keel::move(caps));
                break;
            }
            case Op::EndLength: *regPtr(fr, ins.a) = evalEndLength(*regPtr(fr, ins.b), ins.c); break;
            case Op::IndexScalar: case Op::IndexSlice: case Op::IndexDynamic: {
                const IndexDesc &id = ch.indexDescs[ins.imm];
                keel::Array<Value> idxs;
                idxs.reserve(id.idxRegs.size());
                for (keel::usize i = 0u; i < id.idxRegs.size(); ++i)
                    idxs.push_back(id.isColon[i] ? Value::none() : *regPtr(fr, id.idxRegs[i]));
                *regPtr(fr, ins.a) = evalIndexGet(*regPtr(fr, id.baseReg), idxs.as_ref(), id.isColon.as_ref(),
                                                  ins.op == Op::IndexScalar, ins.op == Op::IndexSlice);
                break;
            }
            case Op::IndexSet: {
                const IndexDesc &id = ch.indexDescs[ins.imm];
                keel::Array<Value> idxs;
                for (keel::usize i = 0u; i < id.idxRegs.size(); ++i)
                    idxs.push_back(id.isColon[i] ? Value::none() : *regPtr(fr, id.idxRegs[i]));
                evalIndexSet(*regPtr(fr, id.baseReg), idxs.as_ref(), id.isColon.as_ref(), *regPtr(fr, id.valReg));
                break;
            }
            case Op::GetField:
                *regPtr(fr, ins.a) = evalGetField(*regPtr(fr, ins.b), ch.consts[ins.imm].toString().as_ref());
                break;
            case Op::SetField:
                evalSetField(*regPtr(fr, ins.a), ch.consts[ins.imm].toString().as_ref(), *regPtr(fr, ins.b));
                break;
            case Op::MakeBorrowDirect: case Op::MakeBorrowField:
            case Op::MakeBorrowPinElem: case Op::MakeBorrowWriteBack:
                pushBorrow(fr, ch.borrowDescs[ins.imm]);
                break;
            case Op::MarkBorrow: break;
            case Op::CommitBorrow: commitBorrows(fr, ins.imm); break;
            case Op::AbortBorrow: abortBorrows(fr, ins.imm); break;
            case Op::DerefRead: *regPtr(fr, ins.a) = readBorrow(*regPtr(fr, ins.b)); break;
            case Op::DerefWrite: writeBorrow(*regPtr(fr, ins.a), *regPtr(fr, ins.b)); break;
            case Op::CallChunk: {
                const CallDesc &cd = ch.callDescs[ins.imm];
                if (isWorkerVm_) {
                    if (eng_.session->isCancelRequested())
                        throw Error("Execution interrupted", 0, 0, "", "", "numkit:interrupted");
                } else {
                    eng_.session->checkCancelled();
                }
                keel::Array<Value> args;
                args.reserve(cd.argRegs.size());
                for (keel::u16 ar : cd.argRegs) args.push_back(*regPtr(fr, ar));
                pushFrame(cd.targetId, args.as_ref(), keel::as<keel::u32>(fr.regBase + cd.dstBase), cd.nRequested, false);
                break;
            }
            case Op::CallValue: {
                const CallDesc &cd = ch.callDescs[ins.imm];
                const keel::u16 dstBase = keel::as<keel::u16>(cd.dstBase);
                const keel::u32 nReq = cd.nRequested;
                keel::Array<Value> args;
                for (keel::u16 ar : cd.argRegs) args.push_back(*regPtr(fr, ar));
                Value fnV = *regPtr(fr, ins.b);
                if (fnV.isObject() && objects::classNameRef(fnV) == "__nk_recslot") {
                    fnV = static_cast<const RecSlotPayload *>(objects::stateConst(fnV)->native.get())->slot->value;
                }
                if (const auto *bp = tryPayload(fnV); bp && bp->tag() == PayloadTag::Closure) {
                    const auto *cl = static_cast<const ClosurePayload *>(bp);
                    pushFrame(cl->chunkId, args.as_ref(), keel::as<keel::u32>(fr.regBase + dstBase), nReq, false, cl->captures.as_ref());
                } else if (const auto *fbp = tryPayload(fnV); fbp && fbp->tag() == PayloadTag::FfiBoundFn) {
                    auto outs = invokeFfiBoundFn(fnV, args.as_ref(), nReq);
                    Frame &curFr = frames_.back();
                    for (keel::u32 i = 0u; i < keel::min<keel::u32>(nReq, keel::as<keel::u32>(outs.size())); ++i)
                        *regPtr(curFr, keel::as<keel::u16>(dstBase + i)) = outs[i];
                } else {
                    auto outs = invokeValueSync(fnV, args.as_ref(), nReq);
                    Frame &curFr = frames_.back();
                    for (keel::u32 i = 0u; i < keel::min<keel::u32>(nReq, keel::as<keel::u32>(outs.size())); ++i)
                        *regPtr(curFr, keel::as<keel::u16>(dstBase + i)) = outs[i];
                }
                break;
            }
            case Op::CallBuiltin: {
                const CallDesc &cd = ch.callDescs[ins.imm];
                const keel::u16 dstBase = keel::as<keel::u16>(cd.dstBase);
                const keel::u32 nReq = cd.nRequested;
                keel::Array<Value> args;
                for (keel::u16 ar : cd.argRegs) args.push_back(*regPtr(fr, ar));
                auto outs = callBuiltin(cd.name.as_ref(), cd.typeArg, args.as_ref(), cd.argNames.as_ref(), nReq);
                Frame &curFr = frames_.back();
                for (keel::u32 i = 0u; i < keel::min<keel::u32>(nReq, keel::as<keel::u32>(outs.size())); ++i)
                    *regPtr(curFr, keel::as<keel::u16>(dstBase + i)) = outs[i];
                break;
            }
            case Op::CallStdMod: {
                const CallDesc &cd = ch.callDescs[ins.imm];
                const keel::u16 dstBase = keel::as<keel::u16>(cd.dstBase);
                const keel::u32 nReq = cd.nRequested;
                keel::Array<Value> args;
                for (keel::u16 ar : cd.argRegs) args.push_back(*regPtr(fr, ar));
                auto outs = callStdMod(cd.modName.as_ref(), cd.name.as_ref(), cd.typeArg, args.as_ref(), cd.argNames.as_ref(), nReq, cd.retType);
                Frame &curFr = frames_.back();
                for (keel::u32 i = 0u; i < keel::min<keel::u32>(nReq, keel::as<keel::u32>(outs.size())); ++i)
                    *regPtr(curFr, keel::as<keel::u16>(dstBase + i)) = outs[i];
                break;
            }
            case Op::CallMethod: {
                const CallDesc &cd = ch.callDescs[ins.imm];
                const keel::u16 dstBase = keel::as<keel::u16>(cd.dstBase);
                const keel::u32 nReq = cd.nRequested;
                keel::Array<Value> args;
                for (keel::u16 ar : cd.argRegs) args.push_back(*regPtr(fr, ar));
                Value *selfPtr = unwrapRefTarget(*regPtr(fr, ins.b));
                auto outs = callMethod(*selfPtr, cd.name.as_ref(), args.as_ref(), cd.argNames.as_ref(), nReq, cd.typeArg);
                Frame &curFr = frames_.back();
                for (keel::u32 i = 0u; i < keel::min<keel::u32>(nReq, keel::as<keel::u32>(outs.size())); ++i)
                    *regPtr(curFr, keel::as<keel::u16>(dstBase + i)) = outs[i];
                break;
            }
            case Op::CallMFile: {
                const CallDesc &cd = ch.callDescs[ins.imm];
                const keel::u16 dstBase = keel::as<keel::u16>(cd.dstBase);
                const keel::u32 nReq = cd.nRequested;
                keel::Array<Value> args;
                for (keel::u16 ar : cd.argRegs) args.push_back(*regPtr(fr, ar));
                // Support pausable .nk -> .m stepping under DebugSession via ILanguageBackend
                ILanguageBackend *mLang = eng_.facade.findLanguageByExtension(".m");
                if (allowPause && nReq <= 1u && eng_.session->debugHook() != nullptr && mLang && !mLang->isDebugPaused()) {
                    const CompiledModule &mod = prog_->modules[cd.targetId];
                    const keel::StringRef dirRef = keel::path_dirname(mod.canonicalPath.as_ref());
                    OriginGuard og{*eng_.session, false};
                    if (!mod.canonicalPath.empty()) {
                        eng_.session->pushScriptOrigin("native", dirRef, mod.canonicalPath.as_ref());
                        og.active = true;
                    }
                    keel::String target = cd.name.empty() ? mod.mfileSig.primaryName.clone() : cd.name.clone();
                    keel::Array<Value> mArgs;
                    for (const auto &a : args) mArgs.push_back(marshalNkToM(a));
                    ExecStatus ms = ExecStatus::Completed;
                    if (mLang->tryStartDebugCallable(target.as_ref(), mArgs.as_ref(), nReq, DebugAction::StepInto, ms)) {
                        if (ms == ExecStatus::Paused) {
                            waitingForMVm_ = true;
                            pendingMReg_ = frames_.back().regBase + dstBase;
                            pendingMReq_ = nReq;
                            return ExecStatus::Paused;
                        }
                        if (nReq >= 1u) *regPtr(frames_.back(), dstBase) = marshalMToNk(mLang->takeDebugCallableResult(), false);
                        break;
                    }
                }
                auto outs = callMFile(cd.targetId, cd.name.as_ref(), args.as_ref(), cd.argNames.as_ref(), nReq);
                Frame &curFr = frames_.back();
                for (keel::u32 i = 0u; i < keel::min<keel::u32>(nReq, keel::as<keel::u32>(outs.size())); ++i)
                    *regPtr(curFr, keel::as<keel::u16>(dstBase + i)) = outs[i];
                break;
            }
            case Op::CallBroadcast: {
                const CallDesc &cd = ch.callDescs[ins.imm];
                const keel::u16 dstBase = keel::as<keel::u16>(cd.dstBase);
                const keel::u32 nReq = cd.nRequested;
                keel::Array<Value> args;
                for (keel::u16 ar : cd.argRegs) args.push_back(*regPtr(fr, ar));
                auto outs = callBroadcast(*regPtr(fr, ins.b), cd.name.as_ref(), cd.unpackedMask, args.as_ref(), nReq);
                Frame &curFr = frames_.back();
                for (keel::u32 i = 0u; i < keel::min<keel::u32>(nReq, keel::as<keel::u32>(outs.size())); ++i)
                    *regPtr(curFr, keel::as<keel::u16>(dstBase + i)) = outs[i];
                break;
            }
            case Op::Jump: fr.pc = ins.imm; break;
            case Op::JumpIfFalse:
                if (ins.flags == 2u) { if (!regPtr(fr, ins.a)->isUnset()) fr.pc = ins.imm; }
                else if (!isTruthy(*regPtr(fr, ins.a))) fr.pc = ins.imm;
                break;
            case Op::JumpIfTrue: if (isTruthy(*regPtr(fr, ins.a))) fr.pc = ins.imm; break;
            case Op::JumpIfNone: if (regPtr(fr, ins.a)->isNone()) fr.pc = ins.imm; break;
            case Op::JumpIfNotNone: if (!regPtr(fr, ins.a)->isNone()) fr.pc = ins.imm; break;
            case Op::ForFastInit: {
                const ForFastDesc &fd = ch.forDescs[ins.imm];
                *regPtr(fr, fd.stepStateReg) = Value::intScalar<keel::i64>(0);
                const Value &src = *regPtr(fr, fd.srcReg);
                keel::i64 len = 0;
                if (fd.kind == ForFastDesc::Kind::Range) len = static_cast<const RangePayload *>(tryPayload(src))->len;
                else if (fd.kind == ForFastDesc::Kind::List) len = keel::as<keel::i64>(static_cast<const ListPayload *>(tryPayload(src))->storage->items.size());
                else if (fd.kind == ForFastDesc::Kind::Dict) len = keel::as<keel::i64>(static_cast<const DictPayload *>(tryPayload(src))->storage->entries.size());
                else if (fd.kind == ForFastDesc::Kind::Mat1D)
                    len = keel::as<keel::i64>(tryPayload(src) && tryPayload(src)->tag() == PayloadTag::BoxedMat
                        ? static_cast<const BoxedMatPayload *>(tryPayload(src))->numel() : src.numel());
                else if (fd.kind == ForFastDesc::Kind::MatCol) len = keel::as<keel::i64>(src.dims().cols());
                else if (fd.kind == ForFastDesc::Kind::MatRow) len = keel::as<keel::i64>(src.dims().rows());
                else if (fd.kind == ForFastDesc::Kind::MatSlice)
                    len = keel::as<keel::i64>(logicalDim(src.dims(), keel::as<keel::usize>(requireI64Index(*regPtr(fr, fd.auxReg), "eachslice") - 1)));
                else if (fd.kind == ForFastDesc::Kind::Channel) len = 0;
                else len = keel::as<keel::i64>(src.toString().size());
                *regPtr(fr, fd.lenStateReg) = Value::intScalar(len);
                break;
            }
            case Op::ForFastStep: {
                if (isWorkerVm_) {
                    if (eng_.session->isCancelRequested())
                        throw Error("Execution interrupted", 0, 0, "", "", "numkit:interrupted");
                } else {
                    eng_.session->checkCancelled();
                }
                const ForFastDesc &fd = ch.forDescs[ins.imm];
                keel::i64 pos = readI64(*regPtr(fr, fd.stepStateReg));
                const keel::i64 len = readI64(*regPtr(fr, fd.lenStateReg));
                const Value &src = *regPtr(fr, fd.srcReg);
                if (fd.kind == ForFastDesc::Kind::Channel) {
                    const auto *bp = tryPayload(src);
                    if (!bp || bp->tag() != PayloadTag::TaskChannel) { fr.pc = fd.exitPc; break; }
                    Value msg = static_cast<const TaskChannelPayload *>(bp)->state->recv();
                    if (msg.isNone()) { fr.pc = fd.exitPc; break; }
                    if (fd.var2Reg != 0xFFFFu) {
                        *regPtr(fr, fd.var1Reg) = Value::intScalar(pos + 1);
                        *regPtr(fr, fd.var2Reg) = msg;
                    } else {
                        *regPtr(fr, fd.var1Reg) = msg;
                    }
                    *regPtr(fr, fd.stepStateReg) = Value::intScalar(pos + 1);
                    break;
                }
                if (fd.kind == ForFastDesc::Kind::Dict) {
                    const auto *dp = static_cast<const DictPayload *>(tryPayload(src));
                    while (pos < len && !dp->storage->entries[keel::as<keel::usize>(pos)].alive) ++pos;
                    if (pos >= len) { fr.pc = fd.exitPc; break; }
                    const auto &en = dp->storage->entries[keel::as<keel::usize>(pos)];
                    *regPtr(fr, fd.var1Reg) = en.key;
                    if (fd.var2Reg != 0xFFFFu) *regPtr(fr, fd.var2Reg) = en.val;
                    *regPtr(fr, fd.stepStateReg) = Value::intScalar(pos + 1);
                    break;
                }
                if (pos >= len) { fr.pc = fd.exitPc; break; }
                Value v1, v2;
                if (fd.kind == ForFastDesc::Kind::Range) {
                    v1 = static_cast<const RangePayload *>(tryPayload(src))->at1Based(pos + 1);
                    v2 = Value::intScalar(pos + 1);
                } else if (fd.kind == ForFastDesc::Kind::List) {
                    v1 = static_cast<const ListPayload *>(tryPayload(src))->storage->items[keel::as<keel::usize>(pos)];
                    v2 = Value::intScalar(pos + 1);
                } else if (fd.kind == ForFastDesc::Kind::Mat1D) {
                    const keel::usize idx = keel::as<keel::usize>(pos);
                    v1 = (tryPayload(src) && tryPayload(src)->tag() == PayloadTag::BoxedMat)
                        ? static_cast<const BoxedMatPayload *>(tryPayload(src))->buf->elems[idx] : getElem(src, idx);
                    v2 = Value::intScalar(pos + 1);
                } else if (fd.kind == ForFastDesc::Kind::MatCol) v1 = sliceMatrixAxis(src, keel::as<keel::usize>(pos), 1u, false);
                else if (fd.kind == ForFastDesc::Kind::MatRow) v1 = sliceMatrixAxis(src, keel::as<keel::usize>(pos), 0u, false);
                else if (fd.kind == ForFastDesc::Kind::MatSlice)
                    v1 = sliceMatrixAxis(src, keel::as<keel::usize>(pos), keel::as<keel::usize>(requireI64Index(*regPtr(fr, fd.auxReg), "eachslice") - 1), true);
                else if (fd.kind == ForFastDesc::Kind::Utf8Chars || fd.kind == ForFastDesc::Kind::Utf8CharIndices) {
                    const keel::String s = src.toString();
                    const keel::usize start = keel::as<keel::usize>(pos), end = nextUtf8Offset(s.as_ref(), start);
                    *regPtr(fr, fd.var1Reg) = (fd.kind == ForFastDesc::Kind::Utf8Chars)
                        ? makeStr(s.as_ref().substr(start, end - start))
                        : Value::intScalar(keel::as<keel::i64>(start + 1u));
                    *regPtr(fr, fd.stepStateReg) = Value::intScalar(keel::as<keel::i64>(end));
                    break;
                }
                if (fd.var2Reg != 0xFFFFu && (fd.kind == ForFastDesc::Kind::Range || fd.kind == ForFastDesc::Kind::List || fd.kind == ForFastDesc::Kind::Mat1D)) {
                    *regPtr(fr, fd.var1Reg) = v2;
                    *regPtr(fr, fd.var2Reg) = v1;
                } else *regPtr(fr, fd.var1Reg) = v1;
                *regPtr(fr, fd.stepStateReg) = Value::intScalar(pos + 1);
                break;
            }
            case Op::ForIterNext: {
                auto *ip = static_cast<IterPayload *>(tryPayloadMut(*regPtr(fr, ins.a)));
                const Value nv = ip->cursor->next();
                if (nv.isNone()) { fr.pc = ins.imm; break; }
                *regPtr(fr, ins.b) = nv;
                break;
            }
            case Op::PushDefer: fr.defers.push_back(DeferEntry{ins.imm, ins.a, ins.b}); break;
            case Op::RunDefersToDepth:
                if (!fr.defers.empty() && fr.defers.back().scopeDepth >= ins.imm) {
                    UnwindState uw;
                    uw.mode = UnwindState::Mode::Jump;
                    uw.targetPc = fr.pc;
                    uw.targetScope = ins.imm;
                    const DeferEntry de = fr.defers.back();
                    fr.defers.pop_back();
                    fr.savedDeferUnwinds.push_back(keel::move(uw));
                    fr.unwind = UnwindState{};
                    fr.inDefer = true;
                    fr.pc = de.handlerPc;
                }
                break;
            case Op::EndDefer: {
                if (!fr.savedDeferUnwinds.empty()) {
                    UnwindState outer = fr.savedDeferUnwinds.back();
                    fr.savedDeferUnwinds.pop_back();
                    fr.inDefer = !fr.savedDeferUnwinds.empty();
                    if (outer.mode == UnwindState::Mode::Exception) {
                        handleRuntimeException(outer.errorVal, outer.isCancelSignal);
                    } else if (outer.mode == UnwindState::Mode::Jump) {
                        if (!fr.defers.empty() && fr.defers.back().scopeDepth >= outer.targetScope) {
                            const DeferEntry de = fr.defers.back();
                            fr.defers.pop_back();
                            fr.savedDeferUnwinds.push_back(keel::move(outer));
                            fr.unwind = UnwindState{};
                            fr.inDefer = true;
                            fr.pc = de.handlerPc;
                        } else {
                            fr.pc = outer.targetPc;
                            fr.unwind = UnwindState{};
                        }
                    }
                } else {
                    fr.inDefer = false;
                }
                break;
            }
            case Op::EnterTry: {
                TryHandler th{ins.imm, ins.a, ins.b, ins.c, fr.defers.size(),
                                !fr.savedDeferUnwinds.empty(), fr.savedDeferUnwinds.size()};
                fr.tries.push_back(th);
                break;
            }
            case Op::LeaveTry: if (!fr.tries.empty()) fr.tries.pop_back(); break;
            case Op::Return: {
                commitBorrows(fr, 0u);
                const keel::u32 nRet = ins.imm, dstAbs = fr.retDstBase, req = fr.retRequested;
                const bool wasTop = fr.isTopLevel;
                const keel::usize base = fr.regBase;
                keel::Array<Value> rets;
                rets.reserve(nRet);
                for (keel::u32 i = 0u; i < nRet; ++i) rets.push_back(*regPtr(fr, keel::as<keel::u16>(ins.a + i)));
                if (!isWorkerVm_) {
                    if (DebugHook *dh = eng_.session->debugHook()) dh->popFrame();
                }
                frames_.pop_back();
                regStack_.resize(base);
                if (wasTop) {
                    if (!rets.empty()) result_ = rets[0];
                    if (frames_.size() <= stopDepth) return ExecStatus::Completed;
                } else {
                    for (keel::u32 i = 0u; i < keel::min(req, nRet); ++i) regStack_[dstAbs + i] = rets[i];
                }
                break;
            }
            }
        } catch (const Error &e) {
            Value savedErr;
            bool savedCancel = false;
            const bool hasSaved = consumeInFlightErrorValue(savedErr, savedCancel);
            const auto *sbp = hasSaved ? tryPayload(savedErr) : nullptr;
            const bool matchSaved = sbp && sbp->tag() == PayloadTag::ErrorVal
                && static_cast<const ErrorPayload *>(sbp)->id.as_ref() == e.identifier().as_ref();
            if (matchSaved) {
                const bool effCancel = (e.identifier() == "numkit:interrupted")
                    || (savedCancel && currentWorkerIsCancelled());
                handleRuntimeException(savedErr, effCancel);
            } else {
                const bool inFlightCancel = hasSaved ? savedCancel : consumeInFlightCancelSignal();
                const bool isCancel = (e.identifier() == "numkit:interrupted")
                    || (inFlightCancel && currentWorkerIsCancelled());
                keel::i32 topLine = 0, topCol = 0;
                auto stack = captureCurrentStack(topLine, topCol);
                if (e.line() == 0 && topLine > 0) {
                    Error enriched(e.what(), topLine, topCol, "", "", e.identifier());
                    handleRuntimeException(makeErrorValue(enriched, stack.as_ref(), isCancel), isCancel);
                } else {
                    handleRuntimeException(makeErrorValue(e, stack.as_ref(), isCancel), isCancel);
                }
            }
        } catch (const keel::Exception &e) {
            clearInFlightErrorState();
            keel::i32 topLine = 0, topCol = 0;
            auto stack = captureCurrentStack(topLine, topCol);
            Error err(e.what(), topLine, topCol, "", "", "nk:runtime_error");
            handleRuntimeException(makeErrorValue(err, stack.as_ref(), false), false);
        }
    }
    return ExecStatus::Completed;
}

} // namespace numkit::nk_lang
