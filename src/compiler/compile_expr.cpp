// src/compiler/compile_expr.cpp
// .nk non-call expression lowering: literals, ops, indexing, structs, closures, if/match/try expr.
#include "compiler/compile_internal.hpp"
#include "vm/payloads.hpp"
#include <numkit/value/fn_handle.hpp>

#include <keel/format.h>

namespace numkit::nk_lang {

namespace {

Value makeAdaptedIntConst(keel::u64 bits, TypeId ty) noexcept
{
    switch (ty) {
    case kTypeI8:  return Value::intScalar(keel::as<keel::i8>(keel::as<keel::i64>(bits)));
    case kTypeI16: return Value::intScalar(keel::as<keel::i16>(keel::as<keel::i64>(bits)));
    case kTypeI32: return Value::intScalar(keel::as<keel::i32>(keel::as<keel::i64>(bits)));
    case kTypeU8:  return Value::intScalar(keel::as<keel::u8>(bits));
    case kTypeU16: return Value::intScalar(keel::as<keel::u16>(bits));
    case kTypeU32: return Value::intScalar(keel::as<keel::u32>(bits));
    case kTypeU64: return Value::intScalar(bits);
    case kTypeF32: return Value::singleScalar(keel::as<keel::f32>(keel::as<keel::i64>(bits)));
    case kTypeF64: return Value::scalar(keel::as<keel::f64>(keel::as<keel::i64>(bits)));
    case kTypeC32: return Value::complexSingleScalar(keel::as<keel::f32>(keel::as<keel::i64>(bits)), 0.0f);
    case kTypeC64: return Value::complexScalar(keel::as<keel::f64>(keel::as<keel::i64>(bits)), 0.0);
    default:         return Value::intScalar(keel::as<keel::i64>(bits));
    }
}

} // namespace

keel::u16 CompileCtx::compileExpr(ChunkBuildState &st, const Expr *e)
{
    const keel::u16 r = st.allocReg();
    compileExprInto(st, e, r, 1u);
    return r;
}

keel::u16 CompileCtx::resolveOrCaptureIdent(ChunkBuildState &st, keel::StringRef nm,
                                              bool &outIsGlobal, ModuleId &outMod, keel::u32 &outSlot)
{
    outIsGlobal = false;
    if (LocalSlot *loc = st.findLocal(nm)) return loc->reg;
    if (const keel::u16 *cap = st.captureIndexMap.get(nm)) return *cap;
    ChunkBuildState *p = st.parent;
    while (p) {
        if (LocalSlot *pl = p->findLocal(nm)) {
            const keel::u16 cr = st.allocReg();
            const keel::u32 cIdx = keel::as<keel::u32>(st.parentCaptures.size());
            CaptureBinding cb;
            cb.name = keel::String::from(nm, alloc);
            cb.outerReg = pl->reg;
            cb.isRecSlot = pl->isRecFnSlot;
            if (st.isTrailingBlock) {
                cb.isBorrowRef = true;
                st.bindLocal(nm, pl->type, true, false, cr);
            } else if (pl->isRef && p->isTrailingBlock) {
                cb.snapshotRefValue = true;
            }
            st.parentCaptures.push_back(keel::move(cb));
            st.captureIndexMap.put(keel::String::from(nm, alloc), cr);
            st.emit(Op::LoadCapture, cr, 0u, 0u, cIdx);
            return cr;
        }
        p = p->parent;
    }
    if (const keel::u32 *g = out.modules[st.modId].globalSlots.get(nm)) {
        outIsGlobal = true;
        outMod = st.modId;
        outSlot = *g;
        return 0xFFFFu;
    }
    return 0xFFFFu;
}

void CompileCtx::compileExprInto(ChunkBuildState &st, const Expr *e, keel::u16 dstReg, keel::u32 nRequested)
{
    if (!e) { st.emit(Op::LoadNone, dstReg); return; }
    st.setSpan(e->span, false);
    const ResolvedExprInfo *info = exprInfo(st, e);
    const TypeId ty = info ? info->type : kTypeAny;

    switch (e->kind) {
    case ExprKind::ErrorExpr:
    case ExprKind::NoneLit:
        st.emit(Op::LoadNone, dstReg);
        break;
    case ExprKind::BoolLit:
        st.emit(Op::LoadBool, dstReg, e->boolVal ? 1u : 0u);
        break;
    case ExprKind::IntLit:
        st.emit(Op::LoadConst, dstReg, 0u, 0u, st.addConst(makeAdaptedIntConst(e->intBits, ty)));
        break;
    case ExprKind::FloatLit:
        st.emit(Op::LoadConst, dstReg, 0u, 0u, st.addConst(
            (ty == kTypeF32) ? Value::singleScalar(keel::as<keel::f32>(e->floatVal))
            : (ty == kTypeC32) ? Value::complexSingleScalar(keel::as<keel::f32>(e->floatVal), 0.0f)
            : (ty == kTypeC64) ? Value::complexScalar(e->floatVal, 0.0)
            : Value::scalar(e->floatVal)));
        break;
    case ExprKind::ImagLit:
        st.emit(Op::LoadConst, dstReg, 0u, 0u, st.addConst(
            (ty == kTypeC32) ? Value::complexSingleScalar(0.0f, keel::as<keel::f32>(e->floatVal))
                               : Value::complexScalar(0.0, e->floatVal)));
        break;
    case ExprKind::StringLit:
        st.emit(Op::LoadConst, dstReg, 0u, 0u, st.addConst(makeStr(e->strVal.as_ref(), alloc)));
        break;
    case ExprKind::ColonAll:
        st.emit(Op::MakeColonAll, dstReg);
        break;
    case ExprKind::EndSentinel:
        if (!st.endStack.empty()) {
            const auto top = st.endStack.back();
            st.emit(Op::EndLength, dstReg, top.first, top.second);
        } else {
            st.emit(Op::LoadI64Imm, dstReg, 0u, 0u, st.addConst(Value::intScalar<keel::i64>(-1)));
        }
        break;
    case ExprKind::Ident: {
        const keel::StringRef nm = e->strVal.as_ref();
        bool isGlobal = false;
        ModuleId gMod = 0u;
        keel::u32 gSlot = 0u;
        const keel::u16 lr = resolveOrCaptureIdent(st, nm, isGlobal, gMod, gSlot);
        if (lr != 0xFFFFu) {
            const LocalSlot *loc = st.findLocal(nm);
            if (loc && loc->isRef) st.emit(Op::DerefRead, dstReg, lr);
            else if (lr != dstReg) st.emit(Op::Move, dstReg, lr);
            break;
        }
        if (isGlobal) {
            st.emit(Op::LoadGlobal, dstReg, 0u, keel::as<keel::u16>(gMod), gSlot);
            break;
        }
        if (const BuiltinConstSpec *pc = findPreludeConst(nm)) {
            st.emit(Op::LoadConst, dstReg, 0u, 0u, st.addConst(Value::scalar(pc->val)));
            break;
        }
        if (info && info->monomorphId != kInvalidId) {
            if (const keel::u32 *mc = out.monoChunks.get(keel::as<keel::u64>(info->monomorphId))) {
                ClosureDesc cd{*mc, ty, keel::String::from(nm, alloc), {}, {}, {}};
                const keel::u32 di = keel::as<keel::u32>(st.chunk->closureDescs.size());
                st.chunk->closureDescs.push_back(keel::move(cd));
                st.emit(Op::MakeClosure, dstReg, 0u, 0u, di);
                break;
            }
        }
        if (const keel::u32 *fc = out.modules[st.modId].fnChunks.get(nm)) {
            ClosureDesc cd{*fc, ty, keel::String::from(nm, alloc), {}, {}, {}};
            const keel::u32 di = keel::as<keel::u32>(st.chunk->closureDescs.size());
            st.chunk->closureDescs.push_back(keel::move(cd));
            st.emit(Op::MakeClosure, dstReg, 0u, 0u, di);
            break;
        }
        st.emit(Op::LoadNone, dstReg);
        break;
    }
    case ExprKind::ShortEnumLit: {
        const SemType &et = out.types.get(ty);
        if (et.kind == SemTypeKind::Enum) {
            const auto &ei = out.types.enumInfo(et.defIdx);
            for (const auto &ev : ei.variants) {
                if (ev.name.as_ref() == e->strVal.as_ref()) {
                    EnumLitDesc ed{ty, ei.name.clone(alloc), ev.name.clone(alloc),
                                     ei.underlyingIntType, ev.signedVal, ev.unsignedBits};
                    const keel::u32 di = keel::as<keel::u32>(st.chunk->enumDescs.size());
                    st.chunk->enumDescs.push_back(keel::move(ed));
                    st.emit(Op::MakeEnum, dstReg, 0u, 0u, di);
                    break;
                }
            }
        } else {
            EnumLitDesc ed{kTypeAny, {}, e->strVal.clone(alloc), kTypeI32, 0, 0ULL};
            const keel::u32 di = keel::as<keel::u32>(st.chunk->enumDescs.size());
            st.chunk->enumDescs.push_back(keel::move(ed));
            st.emit(Op::MakeEnum, dstReg, 0u, 0u, di);
        }
        break;
    }
    case ExprKind::Unary: {
        if (e->unaryOp == UnaryOp::Borrow) {
            compileBorrowInto(st, e->lhs.get(), info ? info->borrowSlot : BorrowSlotKind::Direct, dstReg);
            break;
        }
        if (e->unaryOp == UnaryOp::Deref && e->lhs && e->lhs->kind == ExprKind::Ident) {
            if (LocalSlot *loc = st.findLocal(e->lhs->strVal.as_ref()); loc && loc->isRef) {
                st.emit(Op::DerefRead, dstReg, loc->reg);
                break;
            }
        }
        const keel::u16 sub = compileExpr(st, e->lhs.get());
        Op op = Op::UnaryNeg;
        switch (e->unaryOp) {
        case UnaryOp::Neg: op = Op::UnaryNeg; break;
        case UnaryOp::Pos: op = Op::UnaryPos; break;
        case UnaryOp::Not: op = Op::UnaryNot; break;
        case UnaryOp::Deref: op = Op::DerefRead; break;
        case UnaryOp::TransposeConj: op = Op::TransposeConj; break;
        case UnaryOp::TransposeNonConj: op = Op::TransposeNonConj; break;
        default: break;
        }
        st.emit(op, dstReg, sub);
        break;
    }
    case ExprKind::Binary: {
        if (e->binaryOp == BinaryOp::ShortAnd) {
            compileExprInto(st, e->lhs.get(), dstReg, 1u);
            const keel::u32 jFalse = st.emit(Op::JumpIfFalse, dstReg);
            compileExprInto(st, e->rhs.get(), dstReg, 1u);
            st.patchJump(jFalse, st.curPc());
            break;
        }
        if (e->binaryOp == BinaryOp::ShortOr) {
            compileExprInto(st, e->lhs.get(), dstReg, 1u);
            const keel::u32 jTrue = st.emit(Op::JumpIfTrue, dstReg);
            compileExprInto(st, e->rhs.get(), dstReg, 1u);
            st.patchJump(jTrue, st.curPc());
            break;
        }
        const keel::u16 l = compileExpr(st, e->lhs.get());
        const keel::u16 r = compileExpr(st, e->rhs.get());
        Op op = Op::BinAdd;
        switch (e->binaryOp) {
        case BinaryOp::Add: op = Op::BinAdd; break;
        case BinaryOp::Sub: op = Op::BinSub; break;
        case BinaryOp::Mul: op = Op::BinMul; break;
        case BinaryOp::Div: op = Op::BinDiv; break;
        case BinaryOp::LeftDiv: op = Op::BinLeftDiv; break;
        case BinaryOp::ElemMul: op = Op::ElemMul; break;
        case BinaryOp::ElemDiv: op = Op::ElemDiv; break;
        case BinaryOp::Pow: op = Op::BinPow; break;
        case BinaryOp::ElemPow: op = Op::ElemPow; break;
        case BinaryOp::Eq: op = Op::CmpEq; break;
        case BinaryOp::Ne: op = Op::CmpNe; break;
        case BinaryOp::Lt: op = Op::CmpLt; break;
        case BinaryOp::Le: op = Op::CmpLe; break;
        case BinaryOp::Gt: op = Op::CmpGt; break;
        case BinaryOp::Ge: op = Op::CmpGe; break;
        case BinaryOp::ElemAnd: op = Op::ElemAnd; break;
        case BinaryOp::ElemOr: op = Op::ElemOr; break;
        default: break;
        }
        st.emit(op, dstReg, l, r);
        break;
    }
    case ExprKind::Range: {
        const keel::u16 a = compileExpr(st, e->lhs.get());
        if (e->mid) {
            const keel::u16 s = compileExpr(st, e->mid.get());
            const keel::u16 b = compileExpr(st, e->rhs.get());
            st.emit(Op::MakeRange3, dstReg, a, s, b);
        } else {
            const keel::u16 b = compileExpr(st, e->rhs.get());
            st.emit(Op::MakeRange2, dstReg, a, b);
        }
        break;
    }
    case ExprKind::MatLit: {
        MatLitDesc md;
        const SemType &mt = out.types.get(ty);
        md.targetElemType = (mt.kind == SemTypeKind::Mat) ? mt.elemType : kTypeF64;
        md.isTable = false;
        for (const auto &row : e->matRows) {
            MatLitRowDesc rd;
            for (const auto &el : row.elems) rd.elemRegs.push_back(compileExpr(st, el.get()));
            md.rows.push_back(keel::move(rd));
        }
        const keel::u32 di = keel::as<keel::u32>(st.chunk->matDescs.size());
        st.chunk->matDescs.push_back(keel::move(md));
        st.emit(Op::MakeMatLit, dstReg, 0u, 0u, di);
        break;
    }
    case ExprKind::StructLit: {
        keel::Array<keel::String> names;
        keel::Array<keel::u16> regs;
        for (const auto &f : e->structFields) {
            names.push_back(f.name.clone(alloc));
            regs.push_back(compileExpr(st, f.value.get()));
        }
        compileStructInitWithDefaults(st, ty, names.as_ref(), regs.as_ref(), dstReg);
        break;
    }
    case ExprKind::FieldAccess: {
        ModuleId impModId = kInvalidId;
        if (e->lhs && e->lhs->kind == ExprKind::Ident && !st.findLocal(e->lhs->strVal.as_ref())) {
            if (const Symbol *ms = findTopSymbol(st.modId, e->lhs->strVal.as_ref());
                ms && ms->kind == SymbolKind::ModuleImport && ms->targetModuleId != kInvalidId) {
                impModId = ms->targetModuleId;
            }
        }
        const TypeId baseTy = exprType(st, e->lhs.get());
        const SemType &bt = out.types.get(baseTy);
        if (bt.kind == SemTypeKind::ModuleNs || impModId != kInvalidId) {
            const ModuleId mId = (bt.kind == SemTypeKind::ModuleNs) ? bt.moduleId : impModId;
            if (const Symbol *sym = findTopSymbol(mId, e->strVal.as_ref())) {
                if (sym->kind == SymbolKind::ModuleConst) {
                    if (const keel::u32 *gs = out.modules[mId].globalSlots.get(e->strVal.as_ref())) {
                        st.emit(Op::LoadGlobal, dstReg, 0u, keel::as<keel::u16>(mId), *gs);
                        break;
                    }
                } else if (sym->kind == SymbolKind::ModuleFn) {
                    const keel::u32 cid = (info && info->monomorphId != kInvalidId)
                        ? (*out.monoChunks.get(keel::as<keel::u64>(info->monomorphId)))
                        : (*out.modules[mId].fnChunks.get(e->strVal.as_ref()));
                    ClosureDesc cd{cid, ty, e->strVal.clone(alloc), {}, {}, {}};
                    const keel::u32 di = keel::as<keel::u32>(st.chunk->closureDescs.size());
                    st.chunk->closureDescs.push_back(keel::move(cd));
                    st.emit(Op::MakeClosure, dstReg, 0u, 0u, di);
                    break;
                }
            }
            if (const BuiltinConstSpec *mc = findStdModuleConst(resolved.modules[mId].canonicalPath.as_ref(), e->strVal.as_ref())) {
                if (resolved.modules[mId].canonicalPath == "ffi" && e->strVal.as_ref() == "null") {
                    CallDesc cd;
                    cd.modName = keel::String::from("ffi", alloc);
                    cd.name = keel::String::from("__null", alloc);
                    cd.dstBase = dstReg;
                    cd.nRequested = 1u;
                    const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
                    st.chunk->callDescs.push_back(keel::move(cd));
                    st.emit(Op::CallStdMod, dstReg, 0u, 0u, di);
                } else {
                    st.emit(Op::LoadConst, dstReg, 0u, 0u, st.addConst(Value::scalar(mc->val)));
                }
                break;
            }
            if (resolved.modules[mId].kind == ModuleKind::StdBuiltin
                && out.types.get(ty).kind == SemTypeKind::Fn) {
                const keel::String qn = keel::format("{}.{}", resolved.modules[mId].canonicalPath, e->strVal);
                st.emit(Op::LoadConst, dstReg, 0u, 0u, st.addConst(fn_handle::create(qn.as_ref())));
                break;
            }
        }
        if (out.types.get(ty).kind == SemTypeKind::Enum && e->lhs && e->lhs->kind == ExprKind::Ident) {
            const SemType &et = out.types.get(ty);
            const auto &ei = out.types.enumInfo(et.defIdx);
            for (const auto &ev : ei.variants) {
                if (ev.name.as_ref() == e->strVal.as_ref()) {
                    EnumLitDesc ed{ty, ei.name.clone(alloc), ev.name.clone(alloc),
                                     ei.underlyingIntType, ev.signedVal, ev.unsignedBits};
                    const keel::u32 di = keel::as<keel::u32>(st.chunk->enumDescs.size());
                    st.chunk->enumDescs.push_back(keel::move(ed));
                    st.emit(Op::MakeEnum, dstReg, 0u, 0u, di);
                    return;
                }
            }
        }
        const keel::u16 br = compileExpr(st, e->lhs.get());
        st.emit(Op::GetField, dstReg, br, 0u, st.addConst(makeStr(e->strVal.as_ref(), alloc)));
        break;
    }
    case ExprKind::Index: {
        const keel::u16 baseReg = compileExpr(st, e->lhs.get());
        IndexDesc id;
        id.baseReg = baseReg;
        const keel::usize nAx = e->indices.size();
        for (keel::usize i = 0u; i < nAx; ++i) {
            const Expr *ix = e->indices[i].get();
            if (!ix || ix->kind == ExprKind::ColonAll) {
                id.idxRegs.push_back(0u);
                id.isColon.push_back(1u);
            } else {
                const keel::u16 axis1 = (nAx == 1u) ? 0u : keel::as<keel::u16>(i + 1u);
                st.endStack.push_back({baseReg, axis1});
                const keel::u16 ir = compileExpr(st, ix);
                st.endStack.pop_back();
                id.idxRegs.push_back(ir);
                id.isColon.push_back(0u);
            }
        }
        const keel::u32 di = keel::as<keel::u32>(st.chunk->indexDescs.size());
        st.chunk->indexDescs.push_back(keel::move(id));
        const IndexMode mode = info ? info->indexMode : IndexMode::Dynamic;
        const Op op = (mode == IndexMode::Scalar) ? Op::IndexScalar
                      : (mode == IndexMode::Slice) ? Op::IndexSlice
                      : Op::IndexDynamic;
        st.emit(op, dstReg, 0u, 0u, di);
        break;
    }
    case ExprKind::FnLit: {
        keel::Array<CaptureBinding> caps;
        const keel::u32 cid = compileFnBody(st.modId, "anon", e, kTypeInvalid, false, false,
                                            st.activeMono, &st, &caps, ty);
        st.chunk = &out.chunks[st.chunkId];
        ClosureDesc cd;
        cd.chunkId = cid;
        cd.fnTypeId = ty;
        cd.debugName = keel::String::from("anon", alloc);
        for (const auto &c : caps) {
            cd.captureRegs.push_back(c.outerReg);
            cd.captureIsRecSlot.push_back(c.isRecSlot);
            cd.captureIsRefSnapshot.push_back(c.snapshotRefValue);
        }
        const keel::u32 di = keel::as<keel::u32>(st.chunk->closureDescs.size());
        st.chunk->closureDescs.push_back(keel::move(cd));
        st.emit(Op::MakeClosure, dstReg, 0u, 0u, di);
        break;
    }
    case ExprKind::IfExpr: {
        keel::Array<keel::u32> endJumps;
        for (const auto &br : e->ifBranches) {
            const ResolvedExprInfo *ci = exprInfo(st, br.cond.get());
            if (ci && ci->staticIsaKnown) {
                if (!ci->staticIsaResult) continue;
                compileBlock(st, br.body, true, dstReg, nRequested);
                for (keel::u32 jp : endJumps) st.patchJump(jp, st.curPc());
                return;
            }
            const keel::u16 cr = compileExpr(st, br.cond.get());
            const keel::u32 jNext = st.emit(Op::JumpIfFalse, cr);
            compileBlock(st, br.body, true, dstReg, nRequested);
            endJumps.push_back(st.emit(Op::Jump));
            st.patchJump(jNext, st.curPc());
        }
        if (e->hasElse) compileBlock(st, e->elseBody, true, dstReg, nRequested);
        else st.emit(Op::LoadNone, dstReg);
        for (keel::u32 jp : endJumps) st.patchJump(jp, st.curPc());
        break;
    }
    case ExprKind::MatchExpr: {
        const keel::u16 scrut = compileExpr(st, e->lhs.get());
        keel::Array<keel::u32> endJumps;
        for (const auto &arm : e->matchArms) {
            if (arm.isWildcard) {
                compileBlock(st, arm.body, true, dstReg, nRequested);
                endJumps.push_back(st.emit(Op::Jump));
                continue;
            }
            keel::Array<keel::u32> hitJumps;
            for (const auto &pat : arm.items) {
                const keel::u16 pr = st.allocReg();
                if (pat.kind == MatchPatKind::NoneLit) st.emit(Op::LoadNone, pr);
                else if (pat.kind == MatchPatKind::BoolLit) st.emit(Op::LoadBool, pr, pat.boolVal ? 1u : 0u);
                else if (pat.kind == MatchPatKind::IntLit) {
                    const keel::i64 v = pat.isNegative ? -keel::as<keel::i64>(pat.intBits) : keel::as<keel::i64>(pat.intBits);
                    st.emit(Op::LoadConst, pr, 0u, 0u, st.addConst(Value::intScalar<keel::i64>(v)));
                } else if (pat.kind == MatchPatKind::StringLit) {
                    st.emit(Op::LoadConst, pr, 0u, 0u, st.addConst(makeStr(pat.strVal.as_ref(), alloc)));
                } else {
                    const keel::StringRef vName = pat.path.empty() ? keel::StringRef{} : pat.path.back().as_ref();
                    const TypeId stTy = exprType(st, e->lhs.get());
                    const SemType &sem = out.types.get(stTy);
                    if (sem.kind == SemTypeKind::Enum) {
                        const auto &ei = out.types.enumInfo(sem.defIdx);
                        for (const auto &ev : ei.variants) {
                            if (ev.name.as_ref() == vName) {
                                EnumLitDesc ed{stTy, ei.name.clone(alloc), ev.name.clone(alloc),
                                                 ei.underlyingIntType, ev.signedVal, ev.unsignedBits};
                                const keel::u32 di = keel::as<keel::u32>(st.chunk->enumDescs.size());
                                st.chunk->enumDescs.push_back(keel::move(ed));
                                st.emit(Op::MakeEnum, pr, 0u, 0u, di);
                                break;
                            }
                        }
                    }
                }
                const keel::u16 eqR = st.allocReg();
                st.emitFlags(Op::CmpEq, 1u, eqR, scrut, pr);
                hitJumps.push_back(st.emit(Op::JumpIfTrue, eqR));
            }
            const keel::u32 jSkip = st.emit(Op::Jump);
            for (keel::u32 hj : hitJumps) st.patchJump(hj, st.curPc());
            compileBlock(st, arm.body, true, dstReg, nRequested);
            endJumps.push_back(st.emit(Op::Jump));
            st.patchJump(jSkip, st.curPc());
        }
        for (keel::u32 ej : endJumps) st.patchJump(ej, st.curPc());
        break;
    }
    case ExprKind::TryExpr: {
        st.pushScope();
        const keel::u16 catchReg = st.allocReg();
        const keel::u32 enterPc = st.emit(Op::EnterTry, catchReg, keel::as<keel::u16>(st.scopeDepth),
                                          keel::as<keel::u16>(st.borrowDepth), 0u);
        compileBlock(st, e->body, true, dstReg, nRequested);
        st.emit(Op::LeaveTry);
        const keel::u32 jAfter = st.emit(Op::Jump);
        st.patchJump(enterPc, st.curPc());
        st.pushScope();
        if (!e->catchVar.empty() && e->catchVar.as_ref() != "_")
            st.bindLocal(e->catchVar.as_ref(), kTypeErrorStruct, false, false, catchReg);
        compileBlock(st, e->elseBody, true, dstReg, nRequested);
        st.popScopeMetadataOnly();
        st.patchJump(jAfter, st.curPc());
        st.popScopeMetadataOnly();
        break;
    }
    case ExprKind::Call:
        compileCallInto(st, e, nullptr, dstReg, nRequested);
        break;
    }
}

} // namespace numkit::nk_lang
