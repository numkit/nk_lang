// src/compiler/compile_calls.cpp
// .nk borrow lowering, named/default arg binding, struct defaults, static methods, and self: ref calls.
#include "compiler/compile_internal.hpp"
#include "vm/payloads.hpp"

#include <keel/format.h>

namespace numkit::nk_lang {

namespace {

bool isBuiltinScalarName(keel::StringRef nm, TypeId &outTy) noexcept
{
    outTy = lookupBuiltinScalarType(nm);
    return outTy != kTypeInvalid && outTy != kTypeAny && outTy != kTypeNone && outTy != kTypeErrorStruct;
}

bool isBuiltinStaticTypeName(keel::StringRef nm) noexcept
{
    return nm == "str" || nm == "f64" || nm == "i64" || nm == "mat" || nm == "list";
}

bool isMutatingCoreContainerMethod(keel::StringRef nm) noexcept
{
    return nm == "push" || nm == "pop" || nm == "insert" || nm == "removeAt"
        || nm == "swap" || nm == "clear" || nm == "remove";
}

TypeId extractFirstScalarTypeArg(const Expr *expr) noexcept
{
    if (!expr || expr->typeArgs.empty() || expr->typeArgs[0].kind != TypeOrDimKind::Type)
        return kTypeInvalid;
    const Type *ta = expr->typeArgs[0].typeArg.get();
    if (ta && ta->kind == TypeKind::Named && ta->path.size() == 1u)
        return lookupBuiltinScalarType(ta->path[0].as_ref());
    return kTypeInvalid;
}

keel::Array<keel::u16> orderArgsForChunk(ChunkBuildState &st, const Chunk &callee,
                                         keel::ArrayRef<keel::u16> evalRegs,
                                         keel::ArrayRef<keel::String> evalNames)
{
    const keel::usize nParams = callee.numParams;
    keel::Array<keel::u16> ordered;
    ordered.resize(nParams, 0xFFFFu);
    keel::usize pos = 0u;
    for (keel::usize i = 0u; i < evalRegs.size(); ++i) {
        if (i < evalNames.size() && !evalNames[i].empty()) {
            for (keel::usize p = 0u; p < callee.paramNames.size() && p < nParams; ++p) {
                if (callee.paramNames[p].as_ref() == evalNames[i].as_ref()) {
                    ordered[p] = evalRegs[i];
                    break;
                }
            }
        } else {
            if (pos < nParams) ordered[pos++] = evalRegs[i];
        }
    }
    for (keel::usize p = 0u; p < nParams; ++p) {
        if (ordered[p] == 0xFFFFu) {
            const keel::u16 ur = st.allocReg();
            st.emit(Op::LoadUnset, ur);
            ordered[p] = ur;
        }
    }
    return ordered;
}

BorrowSlotKind inferBorrowKind(const CompileCtx &ctx, const ChunkBuildState &st, const Expr *recv) noexcept
{
    const Expr *cur = recv;
    bool hasIdx = false;
    bool hasOpt = false;
    while (cur) {
        if (cur->kind == ExprKind::Index) {
            hasIdx = true;
            cur = cur->lhs.get();
        } else if (cur->kind == ExprKind::FieldAccess) {
            const TypeId bt = ctx.exprType(st, cur->lhs.get());
            if (ctx.out.types.get(bt).kind == SemTypeKind::Opt) hasOpt = true;
            cur = cur->lhs.get();
        } else {
            break;
        }
    }
    if (hasOpt) return BorrowSlotKind::WriteBackOptField;
    if (hasIdx) return BorrowSlotKind::PinContainerElem;
    return BorrowSlotKind::Direct;
}

} // namespace

void CompileCtx::compileStructInitWithDefaults(ChunkBuildState &st, TypeId structTy,
                                                 keel::ArrayRef<keel::String> argNames,
                                                 keel::ArrayRef<keel::u16> argRegs,
                                                 keel::u16 dstReg)
{
    const SemType &sem = out.types.get(structTy);
    StructLitDesc sd;
    sd.typeId = structTy;
    if (sem.kind != SemTypeKind::Struct) {
        for (keel::usize i = 0u; i < argRegs.size(); ++i) {
            sd.fieldNames.push_back(i < argNames.size() ? argNames[i].clone(alloc) : keel::String{});
            sd.fieldRegs.push_back(argRegs[i]);
        }
        const keel::u32 di = keel::as<keel::u32>(st.chunk->structDescs.size());
        st.chunk->structDescs.push_back(keel::move(sd));
        st.emit(Op::MakeStruct, dstReg, 0u, 0u, di);
        return;
    }
    const auto &si = out.types.structInfo(sem.defIdx);
    sd.structName = si.name.clone(alloc);
    const Stmt *defAst = nullptr;
    if (si.moduleId < resolved.modules.size() && si.defStmtIdx < resolved.modules[si.moduleId].parse.module.items.size())
        defAst = resolved.modules[si.moduleId].parse.module.items[si.defStmtIdx].get();

    const keel::usize nf = si.fields.size();
    keel::Array<keel::u16> fieldRegs;
    fieldRegs.resize(nf, 0xFFFFu);
    keel::usize pos = 0u;
    for (keel::usize i = 0u; i < argRegs.size(); ++i) {
        if (i < argNames.size() && !argNames[i].empty()) {
            for (keel::usize f = 0u; f < nf; ++f) {
                if (si.fields[f].name.as_ref() == argNames[i].as_ref()) {
                    fieldRegs[f] = argRegs[i];
                    break;
                }
            }
        } else if (pos < nf) {
            fieldRegs[pos++] = argRegs[i];
        }
    }
    for (keel::usize f = 0u; f < nf; ++f) {
        sd.fieldNames.push_back(si.fields[f].name.clone(alloc));
        if (fieldRegs[f] == 0xFFFFu) {
            const keel::u16 dr = st.allocReg();
            if (defAst && f < defAst->structFields.size() && defAst->structFields[f].defaultExpr) {
                const ModuleId savedMod = st.modId;
                st.modId = si.moduleId;
                compileExprInto(st, defAst->structFields[f].defaultExpr.get(), dr, 1u);
                st.modId = savedMod;
            } else {
                st.emit(Op::LoadNone, dr);
            }
            fieldRegs[f] = dr;
        }
        sd.fieldRegs.push_back(fieldRegs[f]);
    }
    const keel::u32 di = keel::as<keel::u32>(st.chunk->structDescs.size());
    st.chunk->structDescs.push_back(keel::move(sd));
    st.emit(Op::MakeStruct, dstReg, 0u, 0u, di);
}

void CompileCtx::compileBorrowInto(ChunkBuildState &st, const Expr *lv, BorrowSlotKind slotKind,
                                     keel::u16 outRefReg)
{
    BorrowDesc bd;
    bd.outRefReg = outRefReg;
    bd.slotKind = slotKind;
    if (!lv) {
        const keel::u16 tmp = st.allocReg();
        st.emit(Op::LoadNone, tmp);
        bd.rootReg = tmp;
        const keel::u32 di = keel::as<keel::u32>(st.chunk->borrowDescs.size());
        st.chunk->borrowDescs.push_back(keel::move(bd));
        st.emit(Op::MakeBorrowDirect, 0u, 0u, 0u, di);
        return;
    }
    keel::Array<const Expr *> chain;
    const Expr *cur = lv;
    while (cur && (cur->kind == ExprKind::FieldAccess || cur->kind == ExprKind::Index)) {
        chain.push_back(cur);
        cur = cur->lhs.get();
    }
    if (cur && cur->kind == ExprKind::Ident) {
        const keel::u16 lr = resolveOrCaptureIdent(st, cur->strVal.as_ref(), bd.rootIsGlobal, bd.rootModId, bd.rootGlobalSlot);
        bd.rootReg = (lr == 0xFFFFu) ? compileExpr(st, cur) : lr;
    } else if (cur && cur->kind == ExprKind::Unary && cur->unaryOp == UnaryOp::Deref) {
        if (cur->lhs && cur->lhs->kind == ExprKind::Ident) {
            if (LocalSlot *loc = st.findLocal(cur->lhs->strVal.as_ref()); loc && loc->isRef)
                bd.rootReg = loc->reg;
            else
                bd.rootReg = compileExpr(st, cur->lhs.get());
        } else {
            bd.rootReg = compileExpr(st, cur->lhs.get());
        }
        bd.steps.push_back(FieldPathStep{keel::String::from("__deref__"), false, false, 0u});
    } else if (cur) {
        bd.rootReg = compileExpr(st, cur);
    }
    for (keel::usize i = chain.size(); i > 0u; --i) {
        const Expr *node = chain[i - 1u];
        if (node->kind == ExprKind::FieldAccess) {
            const TypeId bTy = exprType(st, node->lhs.get());
            const bool isOpt = (out.types.get(bTy).kind == SemTypeKind::Opt);
            bd.steps.push_back(FieldPathStep{node->strVal.clone(alloc), isOpt, false, 0u});
        } else if (node->kind == ExprKind::Index) {
            for (const auto &ix : node->indices) {
                const keel::u16 ir = compileExpr(st, ix.get());
                bd.indexRegs.push_back(ir);
                bd.steps.push_back(FieldPathStep{{}, false, true, ir});
            }
        }
    }
    Op op = Op::MakeBorrowDirect;
    if (slotKind == BorrowSlotKind::WriteBackOptField
        || slotKind == BorrowSlotKind::WriteBackStrMat
        || slotKind == BorrowSlotKind::WriteBackDynamicRef) {
        bd.tempSlotReg = st.allocReg();
        op = Op::MakeBorrowWriteBack;
    } else if (slotKind == BorrowSlotKind::PinContainerElem) {
        op = Op::MakeBorrowPinElem;
    } else if (!bd.steps.empty()) {
        op = Op::MakeBorrowField;
    }
    const keel::u32 di = keel::as<keel::u32>(st.chunk->borrowDescs.size());
    st.chunk->borrowDescs.push_back(keel::move(bd));
    st.emit(op, 0u, 0u, 0u, di);
    ++st.borrowDepth;
}

void CompileCtx::compileCallInto(ChunkBuildState &st, const Expr *e, const Block *trailingBlk,
                                   keel::u16 dstReg, keel::u32 nRequested)
{
    if (!e || !e->lhs) { st.emit(Op::LoadNone, dstReg); return; }
    const ResolvedExprInfo *info = exprInfo(st, e);
    const TypeId retTy = info ? info->type : kTypeAny;
    const keel::u32 entryBorrow = st.borrowDepth;

    // Builtin table constructors, scalar casts, list, box, isa
    if (e->lhs->kind == ExprKind::Ident) {
        const keel::StringRef nm = e->lhs->strVal.as_ref();
        if (nm == "mat") {
            MatLitDesc md;
            const SemType &mt = out.types.get(retTy);
            md.targetElemType = (mt.kind == SemTypeKind::Mat) ? mt.elemType : kTypeF64;
            md.isTable = true;
            for (const auto &row : e->argRows) {
                MatLitRowDesc rd;
                for (const auto &a : row.args) rd.elemRegs.push_back(compileExpr(st, a.value.get()));
                md.rows.push_back(keel::move(rd));
            }
            const keel::u32 di = keel::as<keel::u32>(st.chunk->matDescs.size());
            st.chunk->matDescs.push_back(keel::move(md));
            st.emit(Op::MakeMatTable, dstReg, 0u, 0u, di);
            return;
        }
        if (nm == "dict") {
            const SemType &dt = out.types.get(retTy);
            st.emit(Op::MakeDict, dstReg, keel::as<keel::u16>(dt.elemType), keel::as<keel::u16>(dt.valType), 0u);
            for (const auto &row : e->argRows) {
                if (row.args.size() < 2u) continue;
                const keel::u16 kr = compileExpr(st, row.args[0].value.get());
                const keel::u16 vr = compileExpr(st, row.args[1].value.get());
                IndexDesc id;
                id.baseReg = dstReg; id.valReg = vr; id.idxRegs.push_back(kr); id.isColon.push_back(0u);
                const keel::u32 di = keel::as<keel::u32>(st.chunk->indexDescs.size());
                st.chunk->indexDescs.push_back(keel::move(id));
                st.emit(Op::IndexSet, 0u, 0u, 0u, di);
            }
            return;
        }
        TypeId scTy = kTypeInvalid;
        if (!st.findLocal(nm) && isBuiltinScalarName(nm, scTy)) {
            if (!e->argRows.empty() && !e->argRows[0].args.empty()) {
                const keel::u16 sr = compileExpr(st, e->argRows[0].args[0].value.get());
                st.emit(Op::CastScalar, dstReg, sr, 0u, scTy);
                return;
            }
        }
        if (!st.findLocal(nm) && nm == "list") {
            CallDesc cd;
            cd.dstBase = dstReg; cd.typeArg = out.types.get(retTy).elemType;
            if (!e->argRows.empty())
                for (const auto &a : e->argRows[0].args) cd.argRegs.push_back(compileExpr(st, a.value.get()));
            const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
            st.chunk->callDescs.push_back(keel::move(cd));
            st.emit(Op::MakeList, dstReg, 0u, 0u, di);
            return;
        }
        if (!st.findLocal(nm) && nm == "box") {
            const keel::u16 ir = (!e->argRows.empty() && !e->argRows[0].args.empty())
                ? compileExpr(st, e->argRows[0].args[0].value.get()) : st.allocReg();
            st.emit(Op::MakeBox, dstReg, ir, 0u, out.types.get(retTy).elemType);
            return;
        }
        if (!st.findLocal(nm) && nm == "isa" && !e->lhs->typeArgs.empty()) {
            const keel::u16 ar = (!e->argRows.empty() && !e->argRows[0].args.empty())
                ? compileExpr(st, e->argRows[0].args[0].value.get()) : st.allocReg();
            if (info && info->staticIsaKnown) {
                st.emit(Op::LoadBool, dstReg, info->staticIsaResult ? 1u : 0u);
                return;
            }
            const ResolvedExprInfo *tInfo = exprInfo(st, e->lhs.get());
            const TypeId tgt = (tInfo && tInfo->type != kTypeInvalid && tInfo->type != kTypeAny)
                ? tInfo->type : extractFirstScalarTypeArg(e->lhs.get());
            st.emit(Op::IsaCheck, dstReg, ar, 0u, tgt);
            return;
        }
    }

    auto emitCommitIfBorrowed = [&]() {
        if (st.borrowDepth > entryBorrow) {
            st.emit(Op::CommitBorrow, 0u, 0u, 0u, entryBorrow);
            st.borrowDepth = entryBorrow;
        }
    };

    CallDesc cd;
    cd.dstBase = dstReg;
    cd.nRequested = nRequested;
    cd.retType = retTy;
    cd.unpackedMask = info ? info->unpackedArgMask : 0ULL;
    if (!e->argRows.empty()) {
        for (const auto &a : e->argRows[0].args) {
            cd.argNames.push_back(a.name.clone(alloc));
            const Expr *av = a.value.get();
            bool forwardedRef = false;
            if (av && av->kind == ExprKind::Ident
                && out.types.get(exprType(st, av)).kind == SemTypeKind::Ref) {
                if (LocalSlot *loc = st.findLocal(av->strVal.as_ref()); loc && loc->isRef) {
                    cd.argRegs.push_back(loc->reg);
                    cd.borrowArgFlags.push_back(1u);
                    forwardedRef = true;
                }
            }
            if (!forwardedRef) {
                cd.argRegs.push_back(compileExpr(st, av));
                cd.borrowArgFlags.push_back(
                    (av && av->kind == ExprKind::Unary && av->unaryOp == UnaryOp::Borrow) ? 1u : 0u);
            }
        }
    }
    if (trailingBlk) {
        const keel::u32 cid = allocChunk(st.modId, "trailing", resolved.modules[st.modId].canonicalPath.as_ref());
        st.chunk = &out.chunks[st.chunkId];
        ChunkBuildState bst;
        bst.chunkId = cid;
        bst.chunk = &out.chunks[cid]; bst.modId = st.modId;
        bst.activeMono = st.activeMono; bst.parent = &st;
        bst.isTrailingBlock = true;
        compileBlock(bst, *trailingBlk, false, 0u, 1u);
        bst.emit(Op::Return, 0u, 0u, 0u, 0u);
        st.chunk = &out.chunks[st.chunkId];
        ClosureDesc cld;
        cld.chunkId = cid; cld.debugName = keel::String::from("trailing", alloc);
        for (const auto &c : bst.parentCaptures) {
            if (c.isBorrowRef) {
                LocalSlot *outerLoc = st.findLocal(c.name.as_ref());
                if (outerLoc && outerLoc->isRef) {
                    cld.captureRegs.push_back(c.outerReg);
                    cld.captureIsRecSlot.push_back(false);
                    cld.captureIsRefSnapshot.push_back(false);
                } else {
                    const keel::u16 br = st.allocReg();
                    BorrowDesc bd;
                    bd.rootReg = c.outerReg;
                    bd.outRefReg = br;
                    bd.slotKind = BorrowSlotKind::Direct;
                    const keel::u32 bdi = keel::as<keel::u32>(st.chunk->borrowDescs.size());
                    st.chunk->borrowDescs.push_back(keel::move(bd));
                    st.emit(Op::MakeBorrowDirect, 0u, 0u, 0u, bdi);
                    ++st.borrowDepth;
                    cld.captureRegs.push_back(br);
                    cld.captureIsRecSlot.push_back(false);
                    cld.captureIsRefSnapshot.push_back(false);
                }
            } else {
                cld.captureRegs.push_back(c.outerReg);
                cld.captureIsRecSlot.push_back(c.isRecSlot);
                cld.captureIsRefSnapshot.push_back(c.snapshotRefValue);
            }
        }
        const keel::u32 cdi = keel::as<keel::u32>(st.chunk->closureDescs.size());
        st.chunk->closureDescs.push_back(keel::move(cld));
        const keel::u16 tr = st.allocReg();
        st.emit(Op::MakeClosure, tr, 0u, 0u, cdi);
        cd.argNames.push_back({}); cd.argRegs.push_back(tr); cd.borrowArgFlags.push_back(1u);
    }

    auto emitChunkCall = [&](keel::u32 targetChunkId, bool prependSelf, keel::u16 selfReg) {
        if (targetChunkId < out.chunks.size()) {
            keel::Array<keel::u16> combinedRegs;
            keel::Array<keel::String> combinedNames;
            if (prependSelf) { combinedRegs.push_back(selfReg); combinedNames.push_back({}); }
            for (keel::usize i = 0u; i < cd.argRegs.size(); ++i) {
                combinedRegs.push_back(cd.argRegs[i]);
                combinedNames.push_back(i < cd.argNames.size() ? cd.argNames[i].clone(alloc) : keel::String{});
            }
            cd.argRegs = orderArgsForChunk(st, out.chunks[targetChunkId], combinedRegs.as_ref(), combinedNames.as_ref());
        }
        cd.targetId = targetChunkId;
        const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
        st.chunk->callDescs.push_back(keel::move(cd));
        st.emit(Op::CallChunk, dstReg, 0u, 0u, di);
        emitCommitIfBorrowed();
    };

    if (e->isBroadcast) {
        const keel::u16 fnReg = compileExpr(st, e->lhs.get());
        cd.targetId = fnReg;
        if (e->lhs->kind == ExprKind::Ident || e->lhs->kind == ExprKind::FieldAccess)
            cd.name = e->lhs->strVal.clone(alloc);
        const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
        st.chunk->callDescs.push_back(keel::move(cd));
        st.emit(Op::CallBroadcast, dstReg, fnReg, 0u, di);
        emitCommitIfBorrowed();
        return;
    }

    // Qualified / static / method calls
    if (e->lhs->kind == ExprKind::FieldAccess) {
        const Expr *recv = e->lhs->lhs.get();
        const keel::StringRef mem = e->lhs->strVal.as_ref();

        // Static builtin type methods: str.fromUtf8, str.join, f64.parse, i64.parse, mat.fill/row/col, list.from
        if (recv && recv->kind == ExprKind::Ident && !st.findLocal(recv->strVal.as_ref())) {
            const keel::StringRef rnm = recv->strVal.as_ref();
            if (isBuiltinStaticTypeName(rnm)) {
                cd.name = keel::format("{}.{}", rnm, mem);
                cd.typeArg = extractFirstScalarTypeArg(recv);
                const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
                st.chunk->callDescs.push_back(keel::move(cd));
                st.emit(Op::CallBuiltin, dstReg, 0u, 0u, di);
                emitCommitIfBorrowed();
                return;
            }
            if (const Symbol *ts = findTopSymbol(st.modId, rnm)) {
                if (ts->kind == SymbolKind::StructType || (ts->kind == SymbolKind::TypeAlias && out.types.get(ts->type).kind == SemTypeKind::Struct)) {
                    const TypeId sTy = ts->type;
                    const keel::u32 *mc = (info && info->monomorphId != kInvalidId)
                        ? out.monoChunks.get(keel::as<keel::u64>(info->monomorphId))
                        : out.methodChunks.get(methodKey(sTy, mem));
                    if (mc) { emitChunkCall(*mc, false, 0u); return; }
                }
            }
        }

        if (recv && recv->kind == ExprKind::Ident && !st.findLocal(recv->strVal.as_ref())) {
            if (const Symbol *ms = findTopSymbol(st.modId, recv->strVal.as_ref());
                ms && ms->kind == SymbolKind::ModuleImport && ms->targetModuleId != kInvalidId) {
                const ModuleId mId = ms->targetModuleId;
                const auto &mod = resolved.modules[mId];
                if (mod.kind == ModuleKind::StdBuiltin) {
                    cd.modName = mod.canonicalPath.clone(alloc);
                    cd.name = keel::String::from(mem, alloc);
                    if (!e->lhs->typeArgs.empty()) cd.typeArg = retTy;
                    else if (!e->argRows.empty() && !e->argRows[0].args.empty())
                        cd.typeArg = exprType(st, e->argRows[0].args[0].value.get());
                    const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
                    st.chunk->callDescs.push_back(keel::move(cd));
                    st.emit(Op::CallStdMod, dstReg, 0u, 0u, di);
                    emitCommitIfBorrowed();
                    return;
                }
                if (mod.kind == ModuleKind::MFileFunction || mod.kind == ModuleKind::MFileClass) {
                    cd.targetId = mId;
                    cd.name = keel::String::from(mem, alloc);
                    const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
                    st.chunk->callDescs.push_back(keel::move(cd));
                    st.emit(Op::CallMFile, dstReg, 0u, 0u, di);
                    emitCommitIfBorrowed();
                    return;
                }
                if (info && info->monomorphId != kInvalidId) {
                    if (const keel::u32 *mc = out.monoChunks.get(keel::as<keel::u64>(info->monomorphId))) {
                        emitChunkCall(*mc, false, 0u);
                        return;
                    }
                }
                if (const keel::u32 *fc = out.modules[mId].fnChunks.get(mem)) {
                    emitChunkCall(*fc, false, 0u);
                    return;
                }
            }
        }

        const TypeId rawObjTy = exprType(st, recv);
        const SemType &rot = out.types.get(rawObjTy);
        if (rot.kind == SemTypeKind::ModuleNs) {
            const ModuleId mId = rot.moduleId;
            const auto &mod = resolved.modules[mId];
            if (mod.kind == ModuleKind::StdBuiltin) {
                cd.modName = mod.canonicalPath.clone(alloc);
                cd.name = keel::String::from(mem, alloc);
                if (!e->lhs->typeArgs.empty()) cd.typeArg = retTy;
                else if (!e->argRows.empty() && !e->argRows[0].args.empty())
                    cd.typeArg = exprType(st, e->argRows[0].args[0].value.get());
                const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
                st.chunk->callDescs.push_back(keel::move(cd));
                st.emit(Op::CallStdMod, dstReg, 0u, 0u, di);
                emitCommitIfBorrowed();
                return;
            }
            if (mod.kind == ModuleKind::MFileFunction || mod.kind == ModuleKind::MFileClass) {
                cd.targetId = mId;
                cd.name = keel::String::from(mem, alloc);
                const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
                st.chunk->callDescs.push_back(keel::move(cd));
                st.emit(Op::CallMFile, dstReg, 0u, 0u, di);
                emitCommitIfBorrowed();
                return;
            }
            if (info && info->monomorphId != kInvalidId) {
                if (const keel::u32 *mc = out.monoChunks.get(keel::as<keel::u64>(info->monomorphId))) {
                    emitChunkCall(*mc, false, 0u);
                    return;
                }
            }
            if (const keel::u32 *fc = out.modules[mId].fnChunks.get(mem)) {
                emitChunkCall(*fc, false, 0u);
                return;
            }
        }

        // Struct instance method (including self: ref automatic borrow)
        TypeId sTy = rawObjTy;
        if (rot.kind == SemTypeKind::Ref || rot.kind == SemTypeKind::Box) sTy = rot.elemType;
        if (out.types.get(sTy).kind == SemTypeKind::Struct) {
            const auto &si = out.types.structInfo(out.types.get(sTy).defIdx);
            bool found = false, takesSelf = false, takesSelfRef = false;
            for (const auto &md : si.methods) {
                if (md.name.as_ref() == mem) {
                    found = true; takesSelf = md.takesSelf; takesSelfRef = md.takesSelfRef; break;
                }
            }
            const keel::u32 *mc = (info && info->monomorphId != kInvalidId)
                ? out.monoChunks.get(keel::as<keel::u64>(info->monomorphId))
                : out.methodChunks.get(methodKey(sTy, mem));
            if (found && mc) {
                keel::u16 selfReg = 0u;
                if (takesSelf) {
                    if (takesSelfRef) {
                        if (rot.kind == SemTypeKind::Ref) selfReg = compileExpr(st, recv);
                        else {
                            selfReg = st.allocReg();
                            compileBorrowInto(st, recv, inferBorrowKind(*this, st, recv), selfReg);
                        }
                    } else {
                        selfReg = compileExpr(st, recv);
                        if (rot.kind == SemTypeKind::Box) {
                            const keel::u16 dr = st.allocReg();
                            st.emit(Op::DerefRead, dr, selfReg);
                            selfReg = dr;
                        }
                    }
                }
                emitChunkCall(*mc, takesSelf, selfReg);
                return;
            }
        }

        keel::u16 selfReg = 0xFFFFu;
        if (recv && isMutatingCoreContainerMethod(mem)) {
            if (recv->kind == ExprKind::Ident) {
                if (LocalSlot *loc = st.findLocal(recv->strVal.as_ref())) {
                    selfReg = loc->reg;
                } else if (out.modules[st.modId].globalSlots.contains(recv->strVal.as_ref())) {
                    selfReg = st.allocReg();
                    compileBorrowInto(st, recv, BorrowSlotKind::Direct, selfReg);
                } else {
                    selfReg = compileExpr(st, recv);
                }
            } else if (recv->kind == ExprKind::FieldAccess || recv->kind == ExprKind::Index
                       || (recv->kind == ExprKind::Unary && recv->unaryOp == UnaryOp::Deref)) {
                selfReg = st.allocReg();
                compileBorrowInto(st, recv, inferBorrowKind(*this, st, recv), selfReg);
            } else {
                selfReg = compileExpr(st, recv);
            }
        } else {
            selfReg = compileExpr(st, recv);
        }
        cd.name = keel::String::from(mem, alloc);
        cd.targetId = selfReg;
        if (!e->lhs->typeArgs.empty()) cd.typeArg = retTy;
        const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
        st.chunk->callDescs.push_back(keel::move(cd));
        st.emit(Op::CallMethod, dstReg, selfReg, 0u, di);
        emitCommitIfBorrowed();
        return;
    }

    // Direct identifier calls
    if (e->lhs->kind == ExprKind::Ident) {
        const keel::StringRef nm = e->lhs->strVal.as_ref();
        if (!st.findLocal(nm)) {
            if (const Symbol *sym = findTopSymbol(st.modId, nm)) {
                if (sym->kind == SymbolKind::ModuleImport && sym->targetModuleId != kInvalidId) {
                    const auto &dep = resolved.modules[sym->targetModuleId];
                    if (dep.kind == ModuleKind::MFileFunction || dep.kind == ModuleKind::MFileClass) {
                        cd.targetId = sym->targetModuleId;
                        cd.name = dep.mfileSig.primaryName.clone(alloc);
                        const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
                        st.chunk->callDescs.push_back(keel::move(cd));
                        st.emit(Op::CallMFile, dstReg, 0u, 0u, di);
                        emitCommitIfBorrowed();
                        return;
                    }
                }
                if ((sym->kind == SymbolKind::StructType || sym->kind == SymbolKind::TypeAlias)
                    && out.types.get(retTy).kind == SemTypeKind::Struct) {
                    compileStructInitWithDefaults(st, retTy, cd.argNames.as_ref(), cd.argRegs.as_ref(), dstReg);
                    emitCommitIfBorrowed();
                    return;
                }
                if (sym->kind == SymbolKind::ModuleFn) {
                    if (info && info->monomorphId != kInvalidId) {
                        if (const keel::u32 *mc = out.monoChunks.get(keel::as<keel::u64>(info->monomorphId))) {
                            emitChunkCall(*mc, false, 0u);
                            return;
                        }
                    }
                    if (const keel::u32 *fc = out.modules[st.modId].fnChunks.get(nm)) {
                        emitChunkCall(*fc, false, 0u);
                        return;
                    }
                }
                if (sym->kind == SymbolKind::BuiltinFn && !sym->constVal.strVal.empty()) {
                    const keel::StringRef q = sym->constVal.strVal.as_ref();
                    const keel::usize dot = q.find('.');
                    if (dot != keel::kInvalidIndex) {
                        cd.modName = keel::String::from(q.substr(0u, dot), alloc);
                        cd.name = keel::String::from(q.substr(dot + 1u), alloc);
                        const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
                        st.chunk->callDescs.push_back(keel::move(cd));
                        st.emit(Op::CallStdMod, dstReg, 0u, 0u, di);
                        emitCommitIfBorrowed();
                        return;
                    }
                }
            }
            if (findPreludeFn(nm) != nullptr) {
                cd.name = keel::String::from(nm, alloc);
                cd.typeArg = extractFirstScalarTypeArg(e->lhs.get());
                const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
                st.chunk->callDescs.push_back(keel::move(cd));
                st.emit(Op::CallBuiltin, dstReg, 0u, 0u, di);
                emitCommitIfBorrowed();
                return;
            }
        }
    }

    const keel::u16 fnReg = compileExpr(st, e->lhs.get());
    cd.targetId = fnReg;
    const keel::u32 di = keel::as<keel::u32>(st.chunk->callDescs.size());
    st.chunk->callDescs.push_back(keel::move(cd));
    st.emit(Op::CallValue, dstReg, fnReg, 0u, di);
    emitCommitIfBorrowed();
}

} // namespace numkit::nk_lang
