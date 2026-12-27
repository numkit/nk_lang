// src/compiler/compile_stmt.cpp
// .nk statement lowering: blocks, parallel assignment, fast loops, match, defer, try/catch.
#include "compiler/compile_internal.hpp"
#include "vm/payloads.hpp"

namespace numkit::nk_lang {

namespace {

bool isLocalFnStmt(const Stmt *s) noexcept
{
    return s && s->kind == StmtKind::FnDef && s->isLocal;
}

void skipFrozenLValue(const Expr *lv, keel::usize &cursor) noexcept
{
    if (!lv || lv->kind == ExprKind::Ident) return;
    if (lv->kind == ExprKind::Unary && lv->unaryOp == UnaryOp::Deref) { ++cursor; return; }
    if (lv->kind == ExprKind::FieldAccess) { skipFrozenLValue(lv->lhs.get(), cursor); ++cursor; return; }
    if (lv->kind == ExprKind::Index) {
        skipFrozenLValue(lv->lhs.get(), cursor);
        cursor += 1u + lv->indices.size();
    }
}

} // namespace

void CompileCtx::compileBlock(ChunkBuildState &st, const Block &blk, bool needTrail,
                                keel::u16 dstReg, keel::u32 nRequested)
{
    st.pushScope();
    const keel::u32 entryBorrow = st.borrowDepth;
    const keel::u32 entryDefer = st.scopeDeferMarks.back();
    keel::discard(entryDefer);
    for (keel::usize i = 0u; i < blk.stmts.size(); ++i) {
        const Stmt *s = blk.stmts[i].get();
        if (isLocalFnStmt(s)) {
            keel::usize end = i + 1u;
            while (end < blk.stmts.size() && isLocalFnStmt(blk.stmts[end].get())) ++end;
            compileLocalFnGroup(st, blk, i, end);
            i = end - 1u;
            continue;
        }
        compileStmt(st, s);
    }
    if (blk.trailingExpr) {
        if (needTrail) compileExprInto(st, blk.trailingExpr.get(), dstReg, nRequested);
        else keel::discard(compileExpr(st, blk.trailingExpr.get()));
    }
    st.emit(Op::RunDefersToDepth, 0u, 0u, 0u, st.scopeDepth);
    st.emit(Op::CommitBorrow, 0u, 0u, 0u, entryBorrow);
    st.borrowDepth = entryBorrow;
    st.popScopeMetadataOnly();
}

void CompileCtx::compileLocalFnGroup(ChunkBuildState &st, const Block &blk,
                                       keel::usize startIdx, keel::usize endIdx)
{
    const keel::usize cnt = endIdx - startIdx;
    keel::Array<keel::u16> slotRegs;
    slotRegs.reserve(cnt);
    for (keel::usize k = startIdx; k < endIdx; ++k) {
        const Stmt *fnSt = blk.stmts[k].get();
        const keel::u16 r = st.bindLocal(fnSt->name.as_ref(), kTypeAny, false, true);
        st.emit(Op::InitRecCapture, r);
        slotRegs.push_back(r);
    }
    keel::Array<keel::u16> closureRegs;
    closureRegs.reserve(cnt);
    for (keel::usize k = 0u; k < cnt; ++k) {
        const Stmt *fnSt = blk.stmts[startIdx + k].get();
        if (!fnSt->expr) { closureRegs.push_back(0xFFFFu); continue; }
        keel::Array<CaptureBinding> caps;
        const keel::u32 cid = compileFnBody(st.modId, fnSt->name.as_ref(), fnSt->expr.get(),
                                            kTypeInvalid, false, false, st.activeMono, &st, &caps,
                                            exprType(st, fnSt->expr.get()));
        st.chunk = &out.chunks[st.chunkId];
        ClosureDesc cd;
        cd.chunkId = cid;
        cd.debugName = fnSt->name.clone(alloc);
        for (const auto &c : caps) {
            cd.captureRegs.push_back(c.outerReg);
            cd.captureIsRecSlot.push_back(c.isRecSlot);
        }
        const keel::u32 dIdx = keel::as<keel::u32>(st.chunk->closureDescs.size());
        st.chunk->closureDescs.push_back(keel::move(cd));
        const keel::u16 tmp = st.allocReg();
        st.emit(Op::MakeClosure, tmp, 0u, 0u, dIdx);
        st.emitFlags(Op::InitRecCapture, 1u, slotRegs[k], tmp);
        closureRegs.push_back(tmp);
    }
    for (keel::usize k = 0u; k < cnt; ++k) {
        if (closureRegs[k] != 0xFFFFu) st.emit(Op::Move, slotRegs[k], closureRegs[k]);
    }
}

void CompileCtx::compileStmt(ChunkBuildState &st, const Stmt *s)
{
    if (!s) return;
    st.setSpan(s->span, true);
    switch (s->kind) {
    case StmtKind::Empty:
    case StmtKind::Use:
    case StmtKind::StructDef:
    case StmtKind::EnumDef:
    case StmtKind::TypeAlias:
        break;
    case StmtKind::PubConst: {
        const keel::u16 valReg = s->expr ? compileExpr(st, s->expr.get()) : st.allocReg();
        const TypeId annTy = s->typeAnn ? lowerTypeAst(st, s->typeAnn.get()) : kTypeInvalid;
        if (annTy != kTypeInvalid) emitCoerceIfNeeded(st, valReg, annTy);
        else if (const Symbol *ps = findTopSymbol(st.modId, s->name.as_ref()))
            emitCoerceIfNeeded(st, valReg, ps->type);
        if (const keel::u32 *gSlot = out.modules[st.modId].globalSlots.get(s->name.as_ref()))
            st.emit(Op::StoreGlobal, valReg, 0u, keel::as<keel::u16>(st.modId), *gSlot);
        break;
    }
    case StmtKind::AssignOrAlias: {
        if (!s->expr) break;
        const Symbol *sym = findTopSymbol(st.modId, s->name.as_ref());
        if (sym && sym->kind == SymbolKind::TypeAlias) break;
        const keel::u16 valReg = compileExpr(st, s->expr.get());
        if (st.parent == nullptr && st.scopeDepth == 0u) {
            if (const keel::u32 *gSlot = out.modules[st.modId].globalSlots.get(s->name.as_ref())) {
                st.emit(Op::StoreGlobal, valReg, 0u, keel::as<keel::u16>(st.modId), *gSlot);
                break;
            }
        }
        if (LocalSlot *loc = st.findLocal(s->name.as_ref())) st.emit(Op::Move, loc->reg, valReg);
        else {
            const keel::u16 r = st.bindLocal(s->name.as_ref(), exprType(st, s->expr.get()));
            st.emit(Op::Move, r, valReg);
        }
        break;
    }
    case StmtKind::VarDecl: {
        const TypeId vTy = lowerTypeAst(st, s->typeAnn.get());
        const keel::u16 r = st.findLocal(s->name.as_ref()) ? st.findLocal(s->name.as_ref())->reg
                                                           : st.bindLocal(s->name.as_ref(), vTy != kTypeInvalid ? vTy : kTypeAny);
        if (s->expr) {
            compileExprInto(st, s->expr.get(), r, 1u);
            emitCoerceIfNeeded(st, r, vTy);
        } else {
            st.emit(Op::LoadNone, r);
        }
        if (st.parent == nullptr && st.scopeDepth == 0u) {
            if (const keel::u32 *gSlot = out.modules[st.modId].globalSlots.get(s->name.as_ref()))
                st.emit(Op::StoreGlobal, r, 0u, keel::as<keel::u16>(st.modId), *gSlot);
        }
        break;
    }
    case StmtKind::DeclOrRange:
        if (s->expr) keel::discard(compileExpr(st, s->expr.get()));
        break;
    case StmtKind::Assign:
        compileAssign(st, s);
        break;
    case StmtKind::CompoundAssign:
        compileCompoundAssign(st, s);
        break;
    case StmtKind::If: {
        keel::Array<keel::u32> endJumps;
        for (const auto &br : s->ifBranches) {
            const ResolvedExprInfo *ci = exprInfo(st, br.cond.get());
            if (ci && ci->staticIsaKnown) {
                if (!ci->staticIsaResult) continue;
                compileBlock(st, br.body, false, 0u, 1u);
                for (keel::u32 jp : endJumps) st.patchJump(jp, st.curPc());
                return;
            }
            const keel::u16 cr = compileExpr(st, br.cond.get());
            const keel::u32 jNext = st.emit(Op::JumpIfFalse, cr);
            compileBlock(st, br.body, false, 0u, 1u);
            endJumps.push_back(st.emit(Op::Jump));
            st.patchJump(jNext, st.curPc());
        }
        if (!s->elseBlock.stmts.empty() || s->elseBlock.trailingExpr)
            compileBlock(st, s->elseBlock, false, 0u, 1u);
        for (keel::u32 jp : endJumps) st.patchJump(jp, st.curPc());
        break;
    }
    case StmtKind::Match:
        compileMatch(st, s, false, 0u, 1u);
        break;
    case StmtKind::For:
        compileFor(st, s);
        break;
    case StmtKind::While: {
        const keel::u32 loopStart = st.curPc();
        LoopCtx lc;
        lc.outerScopeDepth = st.scopeDepth;
        lc.iterScopeDepth = st.scopeDepth + 1u;
        lc.outerBorrowDepth = st.borrowDepth;
        lc.iterBorrowDepth = st.borrowDepth;
        lc.continuePc = loopStart;
        st.loops.push_back(keel::move(lc));
        const keel::u16 cr = compileExpr(st, s->expr.get());
        const keel::u32 jExit = st.emit(Op::JumpIfFalse, cr);
        compileBlock(st, s->block, false, 0u, 1u);
        st.emit(Op::Jump, 0u, 0u, 0u, loopStart);
        const keel::u32 exitPc = st.curPc();
        st.patchJump(jExit, exitPc);
        for (keel::u32 bp : st.loops.back().breakPatches) st.patchJump(bp, exitPc);
        for (keel::u32 cp : st.loops.back().continuePatches) st.patchJump(cp, loopStart);
        st.loops.pop_back();
        break;
    }
    case StmtKind::Try: {
        st.pushScope();
        const keel::u16 catchReg = st.allocReg();
        const keel::u32 enterPc = st.emit(Op::EnterTry, catchReg, keel::as<keel::u16>(st.scopeDepth),
                                          keel::as<keel::u16>(st.borrowDepth), 0u);
        compileBlock(st, s->block, false, 0u, 1u);
        st.emit(Op::LeaveTry);
        const keel::u32 jAfter = st.emit(Op::Jump);
        const keel::u32 catchPc = st.curPc();
        st.patchJump(enterPc, catchPc);
        st.pushScope();
        if (!s->catchVar.empty() && s->catchVar.as_ref() != "_")
            st.bindLocal(s->catchVar.as_ref(), kTypeErrorStruct, false, false, catchReg);
        compileBlock(st, s->elseBlock, false, 0u, 1u);
        st.popScopeMetadataOnly();
        st.patchJump(jAfter, st.curPc());
        st.popScopeMetadataOnly();
        break;
    }
    case StmtKind::Defer:
        compileDefer(st, s);
        break;
    case StmtKind::Return: {
        const keel::u32 n = keel::as<keel::u32>(s->exprs.size());
        keel::u16 base = 0u;
        if (n > 0u) {
            base = st.nextReg;
            for (keel::u32 i = 0u; i < n; ++i) keel::discard(st.allocReg());
            for (keel::u32 i = 0u; i < n; ++i) {
                compileExprInto(st, s->exprs[i].get(), keel::as<keel::u16>(base + i), 1u);
                if (i < st.chunk->returnTypes.size())
                    emitCoerceIfNeeded(st, keel::as<keel::u16>(base + i), st.chunk->returnTypes[i]);
            }
        }
        st.emit(Op::RunDefersToDepth, 0u, 0u, 0u, 0u);
        st.emit(Op::CommitBorrow, 0u, 0u, 0u, 0u);
        st.emit(Op::Return, base, 0u, 0u, n);
        break;
    }
    case StmtKind::Break: {
        if (!st.loops.empty()) {
            const auto &lc = st.loops.back();
            st.emit(Op::RunDefersToDepth, 0u, 0u, 0u, lc.outerScopeDepth + 1u);
            st.emit(Op::CommitBorrow, 0u, 0u, 0u, lc.outerBorrowDepth);
            st.loops.back().breakPatches.push_back(st.emit(Op::Jump));
        }
        break;
    }
    case StmtKind::Continue: {
        if (!st.loops.empty()) {
            const auto &lc = st.loops.back();
            st.emit(Op::RunDefersToDepth, 0u, 0u, 0u, lc.iterScopeDepth + 1u);
            st.emit(Op::CommitBorrow, 0u, 0u, 0u, lc.iterBorrowDepth);
            st.loops.back().continuePatches.push_back(st.emit(Op::Jump));
        }
        break;
    }
    case StmtKind::CallWithBlock: {
        const keel::u16 tmp = st.allocReg();
        compileCallInto(st, s->expr.get(), &s->block, tmp, 1u);
        break;
    }
    case StmtKind::Expr:
        if (s->expr) keel::discard(compileExpr(st, s->expr.get()));
        break;
    case StmtKind::FnDef:
        if (s->isLocal && s->expr) {
            keel::Array<CaptureBinding> caps;
            const keel::u32 cid = compileFnBody(st.modId, s->name.as_ref(), s->expr.get(),
                                                kTypeInvalid, false, false, st.activeMono, &st, &caps,
                                                exprType(st, s->expr.get()));
            st.chunk = &out.chunks[st.chunkId];
            ClosureDesc cd;
            cd.chunkId = cid;
            cd.debugName = s->name.clone(alloc);
            for (const auto &c : caps) {
                cd.captureRegs.push_back(c.outerReg);
                cd.captureIsRecSlot.push_back(c.isRecSlot);
            }
            const keel::u32 dIdx = keel::as<keel::u32>(st.chunk->closureDescs.size());
            st.chunk->closureDescs.push_back(keel::move(cd));
            LocalSlot *loc = st.findLocal(s->name.as_ref());
            const keel::u16 r = loc ? loc->reg : st.bindLocal(s->name.as_ref(), kTypeAny);
            st.emit(Op::MakeClosure, r, 0u, 0u, dIdx);
        }
        break;
    }
}

void CompileCtx::freezeLValueSubexprs(ChunkBuildState &st, const Expr *lv, keel::Array<keel::u16> &frozen)
{
    if (!lv || lv->kind == ExprKind::Ident) return;
    if (lv->kind == ExprKind::Unary && lv->unaryOp == UnaryOp::Deref) {
        if (lv->lhs && lv->lhs->kind == ExprKind::Ident) {
            if (LocalSlot *loc = st.findLocal(lv->lhs->strVal.as_ref()); loc && loc->isRef) {
                frozen.push_back(loc->reg);
                return;
            }
        }
        frozen.push_back(compileExpr(st, lv->lhs.get()));
    } else if (lv->kind == ExprKind::FieldAccess) {
        const keel::usize lhsStart = frozen.size();
        freezeLValueSubexprs(st, lv->lhs.get(), frozen);
        const keel::u16 baseReg = st.allocReg();
        keel::usize rc = lhsStart;
        compileReadFrozenLValue(st, lv->lhs.get(), baseReg, frozen, rc);
        frozen.push_back(baseReg);
    } else if (lv->kind == ExprKind::Index) {
        const keel::usize lhsStart = frozen.size();
        freezeLValueSubexprs(st, lv->lhs.get(), frozen);
        const keel::u16 baseReg = st.allocReg();
        keel::usize rc = lhsStart;
        compileReadFrozenLValue(st, lv->lhs.get(), baseReg, frozen, rc);
        frozen.push_back(baseReg);
        const keel::usize nAx = lv->indices.size();
        for (keel::usize i = 0u; i < nAx; ++i) {
            const Expr *ix = lv->indices[i].get();
            if (!ix || ix->kind == ExprKind::ColonAll) frozen.push_back(0xFFFFu);
            else {
                st.endStack.push_back({baseReg, (nAx == 1u) ? keel::u16{0u} : keel::as<keel::u16>(i + 1u)});
                frozen.push_back(compileExpr(st, ix));
                st.endStack.pop_back();
            }
        }
    }
}

void CompileCtx::compileReadFrozenLValue(ChunkBuildState &st, const Expr *lv, keel::u16 dstReg,
                                           const keel::Array<keel::u16> &frozen, keel::usize &cursor)
{
    if (!lv) { st.emit(Op::LoadNone, dstReg); return; }
    if (lv->kind == ExprKind::Ident) { compileExprInto(st, lv, dstReg, 1u); return; }
    if (lv->kind == ExprKind::Unary && lv->unaryOp == UnaryOp::Deref) {
        st.emit(Op::DerefRead, dstReg, frozen[cursor++]);
        return;
    }
    if (lv->kind == ExprKind::FieldAccess) {
        skipFrozenLValue(lv->lhs.get(), cursor);
        const keel::u16 baseReg = frozen[cursor++];
        st.emit(Op::GetField, dstReg, baseReg, 0u, st.addConst(makeStr(lv->strVal.as_ref(), alloc)));
        return;
    }
    if (lv->kind == ExprKind::Index) {
        skipFrozenLValue(lv->lhs.get(), cursor);
        const keel::u16 baseReg = frozen[cursor++];
        IndexDesc id;
        id.baseReg = baseReg;
        for (keel::usize i = 0u; i < lv->indices.size(); ++i) {
            const keel::u16 ir = frozen[cursor++];
            if (ir == 0xFFFFu) { id.idxRegs.push_back(0u); id.isColon.push_back(1u); }
            else { id.idxRegs.push_back(ir); id.isColon.push_back(0u); }
        }
        const keel::u32 di = keel::as<keel::u32>(st.chunk->indexDescs.size());
        st.chunk->indexDescs.push_back(keel::move(id));
        st.emit(Op::IndexDynamic, dstReg, 0u, 0u, di);
    }
}

void CompileCtx::compileWriteLValue(ChunkBuildState &st, const Expr *lv, keel::u16 valReg,
                                      const keel::Array<keel::u16> &frozen, keel::usize &cursor)
{
    if (!lv) return;
    if (lv->kind == ExprKind::Ident) {
        const keel::StringRef nm = lv->strVal.as_ref();
        if (LocalSlot *loc = st.findLocal(nm)) {
            if (loc->isRef) st.emit(Op::DerefWrite, loc->reg, valReg);
            else {
                emitCoerceIfNeeded(st, valReg, loc->type);
                st.emit(Op::Move, loc->reg, valReg);
            }
            return;
        }
        if (const keel::u32 *gSlot = out.modules[st.modId].globalSlots.get(nm)) {
            if (const Symbol *sym = findTopSymbol(st.modId, nm)) {
                const auto &items = resolved.modules[st.modId].parse.module.items;
                if (sym->declStmtIdx < items.size() && items[sym->declStmtIdx]) {
                    const Stmt *ds = items[sym->declStmtIdx].get();
                    if (ds->kind == StmtKind::VarDecl || ds->kind == StmtKind::PubConst)
                        emitCoerceIfNeeded(st, valReg, lowerTypeAst(st, ds->typeAnn.get()));
                    else if (ds->kind == StmtKind::Assign && !ds->targets.empty()
                             && ds->targets[0].kind == AssignTargetKind::TypedVar)
                        emitCoerceIfNeeded(st, valReg, lowerTypeAst(st, ds->targets[0].varType.get()));
                }
            }
            st.emit(Op::StoreGlobal, valReg, 0u, keel::as<keel::u16>(st.modId), *gSlot);
            return;
        }
        const keel::u16 r = st.bindLocal(nm, kTypeAny);
        st.emit(Op::Move, r, valReg);
        return;
    }
    if (lv->kind == ExprKind::Unary && lv->unaryOp == UnaryOp::Deref) {
        st.emit(Op::DerefWrite, frozen[cursor++], valReg);
        return;
    }
    if (lv->kind == ExprKind::FieldAccess) {
        keel::usize lhsCur = cursor;
        skipFrozenLValue(lv->lhs.get(), cursor);
        const keel::u16 baseReg = frozen[cursor++];
        const keel::u32 nameIdx = st.addConst(makeStr(lv->strVal.as_ref(), alloc));
        st.emit(Op::SetField, baseReg, valReg, 0u, nameIdx);
        compileWriteLValue(st, lv->lhs.get(), baseReg, frozen, lhsCur);
        return;
    }
    if (lv->kind == ExprKind::Index) {
        keel::usize lhsCur = cursor;
        skipFrozenLValue(lv->lhs.get(), cursor);
        const keel::u16 baseReg = frozen[cursor++];
        IndexDesc id;
        id.baseReg = baseReg;
        id.valReg = valReg;
        for (keel::usize i = 0u; i < lv->indices.size(); ++i) {
            const keel::u16 ir = frozen[cursor++];
            if (ir == 0xFFFFu) { id.idxRegs.push_back(0u); id.isColon.push_back(1u); }
            else { id.idxRegs.push_back(ir); id.isColon.push_back(0u); }
        }
        const keel::u32 di = keel::as<keel::u32>(st.chunk->indexDescs.size());
        st.chunk->indexDescs.push_back(keel::move(id));
        st.emit(Op::IndexSet, 0u, 0u, 0u, di);
        compileWriteLValue(st, lv->lhs.get(), baseReg, frozen, lhsCur);
    }
}

void CompileCtx::compileAssign(ChunkBuildState &st, const Stmt *s)
{
    const keel::usize nt = s->targets.size();
    const keel::usize ne = s->exprs.size();
    if (nt == 0u || ne == 0u) return;

    // Step 1: freeze LValue subexpressions left-to-right (§8.8.2)
    keel::Array<keel::u16> frozen;
    for (const auto &t : s->targets) {
        if (t.kind == AssignTargetKind::LValue) freezeLValueSubexprs(st, t.lvalue.get(), frozen);
    }

    // Step 2: evaluate RHS left-to-right (supporting multi-return prefix 1 <= k <= N)
    keel::u16 valBase = st.nextReg;
    for (keel::usize i = 0u; i < nt; ++i) keel::discard(st.allocReg());
    if (ne == 1u && nt >= 1u) {
        compileExprInto(st, s->exprs[0].get(), valBase, keel::as<keel::u32>(nt));
    } else {
        for (keel::usize i = 0u; i < keel::min(nt, ne); ++i)
            compileExprInto(st, s->exprs[i].get(), keel::as<keel::u16>(valBase + i), 1u);
    }

    // Step 3: perform writes left-to-right
    keel::usize cursor = 0u;
    for (keel::usize i = 0u; i < nt; ++i) {
        const auto &t = s->targets[i];
        const keel::u16 vr = keel::as<keel::u16>(valBase + i);
        if (t.kind == AssignTargetKind::Discard) continue;
        if (t.kind == AssignTargetKind::TypedVar) {
            const TypeId vTy = lowerTypeAst(st, t.varType.get());
            emitCoerceIfNeeded(st, vr, vTy);
            LocalSlot *loc = st.findLocal(t.varName.as_ref());
            if (!loc) {
                const keel::u16 r = st.bindLocal(t.varName.as_ref(), vTy != kTypeInvalid ? vTy : kTypeAny);
                st.emit(Op::Move, r, vr);
            } else {
                loc->type = (vTy != kTypeInvalid) ? vTy : loc->type;
                st.emit(Op::Move, loc->reg, vr);
            }
            if (st.parent == nullptr && st.scopeDepth == 0u) {
                if (const keel::u32 *gSlot = out.modules[st.modId].globalSlots.get(t.varName.as_ref()))
                    st.emit(Op::StoreGlobal, vr, 0u, keel::as<keel::u16>(st.modId), *gSlot);
            }
            continue;
        }
        compileWriteLValue(st, t.lvalue.get(), vr, frozen, cursor);
    }
}

void CompileCtx::compileCompoundAssign(ChunkBuildState &st, const Stmt *s)
{
    if (!s->expr || !s->iterExpr) return;
    const Expr *lv = s->expr.get();
    keel::Array<keel::u16> frozen;
    freezeLValueSubexprs(st, lv, frozen);
    const keel::u16 cur = st.allocReg();
    keel::usize rc = 0u;
    compileReadFrozenLValue(st, lv, cur, frozen, rc);
    const keel::u16 rhs = compileExpr(st, s->iterExpr.get());
    const keel::u16 res = st.allocReg();
    Op op = Op::BinAdd;
    switch (s->compoundOp) {
    case CompoundOp::AddEq: op = Op::BinAdd; break;
    case CompoundOp::SubEq: op = Op::BinSub; break;
    case CompoundOp::MulEq: op = Op::BinMul; break;
    case CompoundOp::DivEq: op = Op::BinDiv; break;
    case CompoundOp::ElemMulEq: op = Op::ElemMul; break;
    case CompoundOp::ElemDivEq: op = Op::ElemDiv; break;
    case CompoundOp::ElemPowEq: op = Op::ElemPow; break;
    case CompoundOp::AndEq: op = Op::ElemAnd; break;
    case CompoundOp::OrEq: op = Op::ElemOr; break;
    }
    st.emit(op, res, cur, rhs);
    keel::usize cursor = 0u;
    compileWriteLValue(st, lv, res, frozen, cursor);
}

void CompileCtx::compileFor(ChunkBuildState &st, const Stmt *s)
{
    if (!s->iterExpr) return;
    st.pushScope();
    const keel::u32 outerScope = st.scopeDepth - 1u;
    const keel::u32 outerBorrow = st.borrowDepth;

    ForFastDesc fd;
    bool useFast = true;
    const Expr *it = s->iterExpr.get();
    if (it->kind == ExprKind::Range) {
        fd.kind = ForFastDesc::Kind::Range;
        fd.srcReg = compileExpr(st, it);
    } else if (it->kind == ExprKind::Call && it->lhs && it->lhs->kind == ExprKind::Ident
               && (it->lhs->strVal == "eachcol" || it->lhs->strVal == "eachrow" || it->lhs->strVal == "eachslice")
               && !it->argRows.empty() && !it->argRows[0].args.empty()) {
        fd.srcReg = compileExpr(st, it->argRows[0].args[0].value.get());
        if (it->lhs->strVal == "eachcol") fd.kind = ForFastDesc::Kind::MatCol;
        else if (it->lhs->strVal == "eachrow") fd.kind = ForFastDesc::Kind::MatRow;
        else {
            fd.kind = ForFastDesc::Kind::MatSlice;
            if (it->argRows[0].args.size() >= 2u) fd.auxReg = compileExpr(st, it->argRows[0].args[1].value.get());
        }
    } else if (it->kind == ExprKind::Call && it->lhs && it->lhs->kind == ExprKind::FieldAccess
               && (it->lhs->strVal == "chars" || it->lhs->strVal == "charIndices")) {
        fd.srcReg = compileExpr(st, it->lhs->lhs.get());
        fd.kind = (it->lhs->strVal == "chars") ? ForFastDesc::Kind::Utf8Chars : ForFastDesc::Kind::Utf8CharIndices;
    } else {
        const TypeId ty = exprType(st, it);
        const SemTypeKind tk = out.types.get(ty).kind;
        if (tk == SemTypeKind::Range) { fd.kind = ForFastDesc::Kind::Range; fd.srcReg = compileExpr(st, it); }
        else if (tk == SemTypeKind::List) { fd.kind = ForFastDesc::Kind::List; fd.srcReg = compileExpr(st, it); }
        else if (tk == SemTypeKind::Dict) { fd.kind = ForFastDesc::Kind::Dict; fd.srcReg = compileExpr(st, it); }
        else if (tk == SemTypeKind::Mat) { fd.kind = ForFastDesc::Kind::Mat1D; fd.srcReg = compileExpr(st, it); }
        else if (tk == SemTypeKind::Iter) { useFast = false; }
        else if (tk == SemTypeKind::ExtHandle && out.types.get(ty).handleTag.as_ref() == "task.Channel") {
            fd.kind = ForFastDesc::Kind::Channel; fd.srcReg = compileExpr(st, it);
        }
        else { fd.kind = ForFastDesc::Kind::Mat1D; fd.srcReg = compileExpr(st, it); }
    }

    const keel::u16 v1 = (!s->name.empty() && s->name != "_") ? st.bindLocal(s->name.as_ref(), kTypeAny) : st.allocReg();
    const keel::u16 v2 = (!s->var2.empty() && s->var2 != "_") ? st.bindLocal(s->var2.as_ref(), kTypeAny) : 0xFFFFu;
    if (useFast) {
        fd.stepStateReg = st.allocReg();
        fd.lenStateReg = st.allocReg();
        fd.var1Reg = v1;
        fd.var2Reg = v2;
        const keel::u32 di = keel::as<keel::u32>(st.chunk->forDescs.size());
        st.chunk->forDescs.push_back(fd);
        st.emit(Op::ForFastInit, 0u, 0u, 0u, di);
        const keel::u32 stepPc = st.curPc();
        st.emit(Op::ForFastStep, 0u, 0u, 0u, di);
        LoopCtx lc;
        lc.outerScopeDepth = outerScope;
        lc.iterScopeDepth = st.scopeDepth;
        lc.outerBorrowDepth = outerBorrow;
        lc.iterBorrowDepth = st.borrowDepth;
        lc.continuePc = stepPc;
        st.loops.push_back(keel::move(lc));
        compileBlock(st, s->block, false, 0u, 1u);
        st.emit(Op::Jump, 0u, 0u, 0u, stepPc);
        const keel::u32 exitPc = st.curPc();
        st.chunk->forDescs[di].exitPc = exitPc;
        for (keel::u32 bp : st.loops.back().breakPatches) st.patchJump(bp, exitPc);
        for (keel::u32 cp : st.loops.back().continuePatches) st.patchJump(cp, stepPc);
        st.loops.pop_back();
    } else {
        const keel::u16 iterReg = compileExpr(st, it);
        const keel::u16 idxReg = st.allocReg();
        st.emit(Op::LoadI64Imm, idxReg, 0u, 0u, st.addConst(Value::intScalar<keel::i64>(0)));
        const keel::u32 stepPc = st.curPc();
        const keel::u32 jExit = st.emit(Op::ForIterNext, iterReg, v1, v2, 0u);
        st.chunk->code[jExit].flags = 0u;
        LoopCtx lc;
        lc.outerScopeDepth = outerScope;
        lc.iterScopeDepth = st.scopeDepth;
        lc.outerBorrowDepth = outerBorrow;
        lc.iterBorrowDepth = st.borrowDepth;
        lc.continuePc = stepPc;
        st.loops.push_back(keel::move(lc));
        compileBlock(st, s->block, false, 0u, 1u);
        st.emit(Op::Jump, 0u, 0u, 0u, stepPc);
        const keel::u32 exitPc = st.curPc();
        st.patchJump(jExit, exitPc);
        for (keel::u32 bp : st.loops.back().breakPatches) st.patchJump(bp, exitPc);
        for (keel::u32 cp : st.loops.back().continuePatches) st.patchJump(cp, stepPc);
        st.loops.pop_back();
    }
    st.popScopeMetadataOnly();
}

void CompileCtx::compileMatch(ChunkBuildState &st, const Stmt *s, bool isExpr,
                                keel::u16 dstReg, keel::u32 nReq)
{
    const keel::u16 scrut = compileExpr(st, s->expr.get());
    keel::Array<keel::u32> endJumps;
    for (const auto &arm : s->matchArms) {
        if (arm.isWildcard) {
            compileBlock(st, arm.body, isExpr, dstReg, nReq);
            endJumps.push_back(st.emit(Op::Jump));
            continue;
        }
        keel::Array<keel::u32> hitJumps;
        for (const auto &pat : arm.items) {
            const keel::u16 pr = st.allocReg();
            if (pat.kind == MatchPatKind::NoneLit) {
                st.emit(Op::LoadNone, pr);
            } else if (pat.kind == MatchPatKind::BoolLit) {
                st.emit(Op::LoadBool, pr, pat.boolVal ? 1u : 0u);
            } else if (pat.kind == MatchPatKind::IntLit) {
                const keel::i64 v = pat.isNegative ? -keel::as<keel::i64>(pat.intBits) : keel::as<keel::i64>(pat.intBits);
                st.emit(Op::LoadConst, pr, 0u, 0u, st.addConst(Value::intScalar<keel::i64>(v)));
            } else if (pat.kind == MatchPatKind::StringLit) {
                st.emit(Op::LoadConst, pr, 0u, 0u, st.addConst(makeStr(pat.strVal.as_ref(), alloc)));
            } else {
                const keel::StringRef vName = pat.path.empty() ? keel::StringRef{} : pat.path.back().as_ref();
                const TypeId stTy = exprType(st, s->expr.get());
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
                } else {
                    st.emit(Op::LoadConst, pr, 0u, 0u, st.addConst(makeStr(vName, alloc)));
                }
            }
            const keel::u16 eqR = st.allocReg();
            st.emitFlags(Op::CmpEq, 1u, eqR, scrut, pr); // flags=1: scalar equality
            hitJumps.push_back(st.emit(Op::JumpIfTrue, eqR));
        }
        const keel::u32 jSkip = st.emit(Op::Jump);
        const keel::u32 bodyPc = st.curPc();
        for (keel::u32 hj : hitJumps) st.patchJump(hj, bodyPc);
        compileBlock(st, arm.body, isExpr, dstReg, nReq);
        endJumps.push_back(st.emit(Op::Jump));
        st.patchJump(jSkip, st.curPc());
    }
    for (keel::u32 ej : endJumps) st.patchJump(ej, st.curPc());
}

void CompileCtx::compileDefer(ChunkBuildState &st, const Stmt *s)
{
    const keel::u32 jOver = st.emit(Op::Jump);
    const keel::u32 handlerPc = st.curPc();
    if (s->isBlock) compileBlock(st, s->block, false, 0u, 1u);
    else if (s->expr) keel::discard(compileExpr(st, s->expr.get()));
    st.emit(Op::EndDefer);
    st.patchJump(jOver, st.curPc());
    st.emit(Op::PushDefer, keel::as<keel::u16>(st.scopeDepth), keel::as<keel::u16>(st.borrowDepth), 0u, handlerPc);
}

} // namespace numkit::nk_lang
