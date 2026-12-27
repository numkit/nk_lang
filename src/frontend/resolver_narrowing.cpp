#include "frontend/resolver_internal.hpp"

#include <keel/format.h>

namespace numkit::nk_lang {

bool extractFieldPathKey(const Expr *e, keel::String &outKey, keel::String &outRoot)
{
    outKey.clear();
    outRoot.clear();
    if (!e || e->kind != ExprKind::FieldAccess) return false;
    keel::SmallArray<keel::StringRef, 4> segs;
    const Expr *cur = e;
    while (cur && cur->kind == ExprKind::FieldAccess) {
        segs.push_back(cur->strVal.as_ref());
        cur = cur->lhs.get();
    }
    if (!cur || cur->kind != ExprKind::Ident || segs.empty()) return false;
    outRoot = cur->strVal.clone();
    outKey = cur->strVal.clone();
    for (keel::usize i = segs.size(); i > 0u; --i) {
        outKey.push_back('.');
        outKey.append(segs[i - 1u]);
    }
    return true;
}

namespace {

bool typeContainsBox(const TypePool &pool, TypeId id, keel::u32 depth = 0u) noexcept
{
    if (depth > 8u) return false;
    const SemType &t = pool.get(id);
    if (t.kind == SemTypeKind::Box) return true;
    if (t.kind == SemTypeKind::Ref || t.kind == SemTypeKind::Opt
        || t.kind == SemTypeKind::Mat || t.kind == SemTypeKind::List)
        return typeContainsBox(pool, t.elemType, depth + 1u);
    if (t.kind == SemTypeKind::Dict)
        return typeContainsBox(pool, t.elemType, depth + 1u) || typeContainsBox(pool, t.valType, depth + 1u);
    if (t.kind == SemTypeKind::Struct) {
        for (const auto &f : pool.structInfo(t.defIdx).fields) {
            if (typeContainsBox(pool, f.type, depth + 1u)) return true;
        }
    }
    return false;
}

TypeId lookupFieldPathType(ResolverCtx &ctx, FnContext &fnCtx, const Expr *e)
{
    keel::SmallArray<keel::StringRef, 4> segs;
    const Expr *cur = e;
    while (cur && cur->kind == ExprKind::FieldAccess) {
        segs.push_back(cur->strVal.as_ref());
        cur = cur->lhs.get();
    }
    if (!cur || cur->kind != ExprKind::Ident || segs.empty()) return kTypeInvalid;
    const LocalBinding *lb = ctx.findLocal(fnCtx, cur->strVal.as_ref());
    if (!lb) return kTypeInvalid;
    TypeId ty = lb->flowType;
    keel::String path = cur->strVal.clone();
    for (keel::usize i = segs.size(); i > 0u; --i) {
        const SemType &pt = ctx.prog.types.get(ty);
        if (pt.kind == SemTypeKind::Ref || pt.kind == SemTypeKind::Box) ty = pt.elemType;
        const SemType &ot = ctx.prog.types.get(ty);
        if (ot.kind != SemTypeKind::Struct) return kTypeInvalid;
        bool found = false;
        for (const auto &f : ctx.prog.types.structInfo(ot.defIdx).fields) {
            if (f.name.as_ref() == segs[i - 1u]) {
                ty = f.type;
                found = true;
                break;
            }
        }
        if (!found) return kTypeInvalid;
        path.push_back('.');
        path.append(segs[i - 1u]);
        if (const TypeId *nt = fnCtx.narrowedFields.get(path.as_ref())) ty = *nt;
    }
    return ty;
}

void saveFieldNarrow(FnContext &fnCtx, NarrowSnapshot &snap, keel::StringRef key)
{
    for (const auto &ek : snap.fieldKeys) {
        if (ek.as_ref() == key) return;
    }
    snap.fieldKeys.push_back(keel::String::from(key));
    if (const TypeId *old = fnCtx.narrowedFields.get(key)) {
        snap.fieldExisted.push_back(true);
        snap.fieldOldTypes.push_back(*old);
    } else {
        snap.fieldExisted.push_back(false);
        snap.fieldOldTypes.push_back(kTypeInvalid);
    }
}

void collectMutatedIdentExpr(const Expr *e, keel::HashMap<keel::String, keel::u8> &out)
{
    if (!e) return;
    if (e->kind == ExprKind::Unary && e->unaryOp == UnaryOp::Borrow && e->lhs) {
        keel::String r;
        if (isTopLevelBorrowRootIdent(e->lhs.get(), r)) out.put(keel::move(r), keel::u8{1});
    }
    collectMutatedIdentExpr(e->lhs.get(), out);
    collectMutatedIdentExpr(e->rhs.get(), out);
    collectMutatedIdentExpr(e->mid.get(), out);
    for (const auto &row : e->argRows)
        for (const auto &a : row.args) collectMutatedIdentExpr(a.value.get(), out);
    for (const auto &ix : e->indices) collectMutatedIdentExpr(ix.get(), out);
    for (const auto &br : e->ifBranches) {
        collectMutatedIdentExpr(br.cond.get(), out);
        for (const auto &s : br.body.stmts) {
            if (s && s->kind == StmtKind::Assign) {
                for (const auto &t : s->targets) {
                    keel::String r;
                    if (t.kind == AssignTargetKind::LValue && isTopLevelBorrowRootIdent(t.lvalue.get(), r))
                        out.put(keel::move(r), keel::u8{1});
                }
            }
        }
    }
}

void collectMutatedIdentStmt(const Stmt *st, keel::HashMap<keel::String, keel::u8> &out)
{
    if (!st) return;
    if (st->kind == StmtKind::Assign) {
        for (const auto &t : st->targets) {
            keel::String r;
            if (t.kind == AssignTargetKind::LValue && isTopLevelBorrowRootIdent(t.lvalue.get(), r))
                out.put(keel::move(r), keel::u8{1});
        }
    } else if (st->kind == StmtKind::CompoundAssign) {
        keel::String r;
        if (isTopLevelBorrowRootIdent(st->expr.get(), r)) out.put(keel::move(r), keel::u8{1});
    }
    collectMutatedIdentExpr(st->expr.get(), out);
    collectMutatedIdentExpr(st->iterExpr.get(), out);
    for (const auto &ex : st->exprs) collectMutatedIdentExpr(ex.get(), out);
    for (const auto &br : st->ifBranches) {
        collectMutatedIdentExpr(br.cond.get(), out);
        for (const auto &s : br.body.stmts) collectMutatedIdentStmt(s.get(), out);
    }
    for (const auto &s : st->block.stmts) collectMutatedIdentStmt(s.get(), out);
    for (const auto &s : st->elseBlock.stmts) collectMutatedIdentStmt(s.get(), out);
    for (const auto &arm : st->matchArms)
        for (const auto &s : arm.body.stmts) collectMutatedIdentStmt(s.get(), out);
}

} // namespace

void extractNarrowingFromCond(ResolverCtx &ctx, ModuleId modId, FnContext &fnCtx,
                                const Expr *cond, bool negate, NarrowSnapshot &snap)
{
    if (!cond) return;
    if (cond->kind == ExprKind::Unary && cond->unaryOp == UnaryOp::Not) {
        extractNarrowingFromCond(ctx, modId, fnCtx, cond->lhs.get(), !negate, snap);
        return;
    }
    if (cond->kind == ExprKind::Binary) {
        if (cond->binaryOp == BinaryOp::ShortAnd && !negate) {
            extractNarrowingFromCond(ctx, modId, fnCtx, cond->lhs.get(), false, snap);
            extractNarrowingFromCond(ctx, modId, fnCtx, cond->rhs.get(), false, snap);
            return;
        }
        if (cond->binaryOp == BinaryOp::ShortOr && negate) {
            extractNarrowingFromCond(ctx, modId, fnCtx, cond->lhs.get(), true, snap);
            extractNarrowingFromCond(ctx, modId, fnCtx, cond->rhs.get(), true, snap);
            return;
        }
        if (cond->binaryOp == BinaryOp::Ne || cond->binaryOp == BinaryOp::Eq) {
            const bool isNotNone = (cond->binaryOp == BinaryOp::Ne) != negate;
            if (!isNotNone) return;
            const Expr *varExpr = nullptr;
            if (cond->rhs && cond->rhs->kind == ExprKind::NoneLit) varExpr = cond->lhs.get();
            else if (cond->lhs && cond->lhs->kind == ExprKind::NoneLit) varExpr = cond->rhs.get();
            if (!varExpr) return;
            if (varExpr->kind == ExprKind::Ident) {
                if (LocalBinding *lb = ctx.findLocal(fnCtx, varExpr->strVal.as_ref())) {
                    const SemType &bt = ctx.prog.types.get(lb->flowType);
                    if (bt.kind == SemTypeKind::Opt) {
                        snap.varNames.push_back(lb->name.clone());
                        snap.varTypes.push_back(lb->flowType);
                        snap.varOpts.push_back(lb->isNarrowedFromOpt);
                        snap.varAnys.push_back(lb->isNarrowedFromAny);
                        lb->flowType = bt.elemType;
                        lb->isNarrowedFromOpt = true;
                    }
                }
            } else if (varExpr->kind == ExprKind::FieldAccess) {
                keel::String key, root;
                if (extractFieldPathKey(varExpr, key, root)) {
                    const TypeId fty = lookupFieldPathType(ctx, fnCtx, varExpr);
                    const SemType &ft = ctx.prog.types.get(fty);
                    if (ft.kind == SemTypeKind::Opt) {
                        saveFieldNarrow(fnCtx, snap, key.as_ref());
                        fnCtx.narrowedFields.put(keel::move(key), ft.elemType);
                    }
                }
            }
        }
        return;
    }
    if (!negate && cond->kind == ExprKind::Call && cond->lhs
        && cond->lhs->kind == ExprKind::Ident && cond->lhs->strVal.as_ref() == "isa"
        && !cond->lhs->typeArgs.empty() && !cond->argRows.empty()
        && !cond->argRows[0].args.empty()) {
        const Expr *varExpr = cond->argRows[0].args[0].value.get();
        const TypeId tgt = ctx.resolveTypeAst(modId, cond->lhs->typeArgs[0].typeArg.get(),
                                                false, false, false);
        if (tgt == kTypeInvalid || !varExpr) return;
        if (varExpr->kind == ExprKind::Ident) {
            if (LocalBinding *lb = ctx.findLocal(fnCtx, varExpr->strVal.as_ref())) {
                snap.varNames.push_back(lb->name.clone());
                snap.varTypes.push_back(lb->flowType);
                snap.varOpts.push_back(lb->isNarrowedFromOpt);
                snap.varAnys.push_back(lb->isNarrowedFromAny);
                if (lb->flowType == kTypeAny) lb->isNarrowedFromAny = true;
                lb->flowType = tgt;
            }
        } else if (varExpr->kind == ExprKind::FieldAccess) {
            keel::String key, root;
            if (extractFieldPathKey(varExpr, key, root)) {
                saveFieldNarrow(fnCtx, snap, key.as_ref());
                fnCtx.narrowedFields.put(keel::move(key), tgt);
            }
        }
    }
}

void applyMatchArmNarrowing(ResolverCtx &ctx, FnContext &fnCtx, const Expr *scrut,
                              TypeId scrutType, const MatchArm &arm, NarrowSnapshot &snap)
{
    if (!scrut || ctx.prog.types.get(scrutType).kind != SemTypeKind::Opt) return;
    if (arm.isWildcard) return;
    for (const auto &it : arm.items) {
        if (it.kind == MatchPatKind::NoneLit) return;
    }
    const TypeId inner = ctx.prog.types.get(scrutType).elemType;
    if (scrut->kind == ExprKind::Ident) {
        if (LocalBinding *lb = ctx.findLocal(fnCtx, scrut->strVal.as_ref())) {
            snap.varNames.push_back(lb->name.clone());
            snap.varTypes.push_back(lb->flowType);
            snap.varOpts.push_back(lb->isNarrowedFromOpt);
            snap.varAnys.push_back(lb->isNarrowedFromAny);
            lb->flowType = inner;
            lb->isNarrowedFromOpt = true;
        }
    } else if (scrut->kind == ExprKind::FieldAccess) {
        keel::String key, root;
        if (extractFieldPathKey(scrut, key, root)) {
            saveFieldNarrow(fnCtx, snap, key.as_ref());
            fnCtx.narrowedFields.put(keel::move(key), inner);
        }
    }
}

void restoreNarrowings(ResolverCtx &ctx, FnContext &fnCtx, const NarrowSnapshot &snap)
{
    for (keel::usize i = snap.varNames.size(); i > 0u; --i) {
        const keel::usize k = i - 1u;
        if (LocalBinding *lb = ctx.findLocal(fnCtx, snap.varNames[k].as_ref())) {
            lb->flowType = snap.varTypes[k];
            lb->isNarrowedFromOpt = snap.varOpts[k];
            lb->isNarrowedFromAny = snap.varAnys[k];
        }
    }
    for (keel::usize i = snap.fieldKeys.size(); i > 0u; --i) {
        const keel::usize k = i - 1u;
        if (snap.fieldExisted[k])
            fnCtx.narrowedFields.put(snap.fieldKeys[k].clone(), snap.fieldOldTypes[k]);
        else
            fnCtx.narrowedFields.remove(snap.fieldKeys[k].as_ref());
    }
}

void widenLoopMutatedMats(ResolverCtx &ctx, FnContext &fnCtx, const Block &blk, keel::usize nLoc)
{
    keel::HashMap<keel::String, keel::u8> mutated;
    for (const auto &s : blk.stmts) collectMutatedIdentStmt(s.get(), mutated);
    for (keel::usize i = 0; i < nLoc && i < fnCtx.locals.size(); ++i) {
        auto &lb = fnCtx.locals[i];
        if (!lb.hasExplicitTypeAnn && ctx.prog.types.get(lb.baseType).kind == SemTypeKind::Mat
            && mutated.contains(lb.name.as_ref())) {
            lb.flowType = lb.baseType;
        }
    }
}

void ResolverCtx::invalidateNarrowedFieldsForRoot(FnContext &fnCtx, keel::StringRef root,
                                                    keel::StringRef fullPath, bool isImpureCall)
{
    if (fnCtx.narrowedFields.empty()) return;
    keel::Array<keel::String> dropKeys;
    for (const auto &kv : fnCtx.narrowedFields) {
        const keel::StringRef k = kv.key.as_ref();
        const keel::usize dot = k.find('.');
        const keel::StringRef kRoot = (dot == keel::npos) ? k : k.substr(0u, dot);
        if (isImpureCall) {
            if (const LocalBinding *lb = findLocal(fnCtx, kRoot)) {
                if (typeContainsBox(prog.types, lb->baseType)) dropKeys.push_back(kv.key.clone());
            }
            continue;
        }
        if (!fullPath.empty()) {
            if (k == fullPath || k.starts_with(keel::format("{}.", fullPath).as_ref())
                || fullPath.starts_with(keel::format("{}.", k).as_ref()))
                dropKeys.push_back(kv.key.clone());
        } else if (!root.empty() && kRoot == root) {
            dropKeys.push_back(kv.key.clone());
        }
    }
    for (const auto &dk : dropKeys) fnCtx.narrowedFields.remove(dk.as_ref());
}

void ResolverCtx::resolveCompoundAssignStmt(ModuleId modId, FnContext &fnCtx, Stmt *st)
{
    if (!st || !st->expr) return;
    const ResolvedExprInfo lv = resolveExpr(modId, &fnCtx, st->expr.get());
    if (!lv.isLValue) {
        emitError(st->expr->span, "nk:resolve:invalid_lvalue",
                  "Left-hand side of compound assignment must be an assignable lvalue");
    }
    keel::String rootNm;
    const bool hasRoot = isTopLevelBorrowRootIdent(st->expr.get(), rootNm);
    TypeId targetBaseTy = lv.type;
    LocalBinding *targetLb = nullptr;
    if (st->expr->kind == ExprKind::Ident) {
        const keel::StringRef vname = st->expr->strVal.as_ref();
        if (fnCtx.deferLockedVars.contains(vname)) {
            emitError(st->span, "nk:resolve:defer_var_reassign",
                      keel::format("Cannot reassign '{}' because it is referenced by a short 'defer' call in this block",
                                   vname).as_ref());
        }
        if (LocalBinding *lb = findLocal(fnCtx, vname)) {
            if (lb->fnDepth == fnCtx.fnDepth) {
                if (lb->isImmutableRecFn) {
                    emitError(st->span, "nk:resolve:reassign_recursive_fn",
                              keel::format("Cannot reassign recursive local function '{}'", vname).as_ref());
                }
                if (prog.types.get(lb->baseType).kind == SemTypeKind::Ref) {
                    emitError(st->span, "nk:resolve:ref_rebind",
                              keel::format("Cannot rebind 'ref' variable '{}'; use '*{} = ...' to write through the borrow",
                                           vname, vname).as_ref());
                }
                targetLb = lb;
                targetBaseTy = lb->baseType;
            }
        }
    }
    if (hasRoot) {
        if (rootNm.as_ref() == "self" && fnCtx.isMethodByValueSelf) {
            fnCtx.selfMutatedUnreturned = true;
            fnCtx.selfMutSpan = st->span;
        }
        if (LocalBinding *lb = findLocal(fnCtx, rootNm.as_ref())) {
            if (lb->kind == SymbolKind::ForVar) {
                lb->hasPendingValueMut = true;
                lb->readSincePendingMut = false;
            }
        }
    }
    BorrowPath bp;
    if (extractBorrowPath(st->expr.get(), &fnCtx, bp))
        checkBorrowConflictWithAccess(fnCtx, bp, true, true);

    const ResolvedExprInfo rv = resolveExpr(modId, &fnCtx, st->iterExpr.get(), lv.type);
    const SemType &lt = prog.types.get(lv.type);
    const SemType &rt = prog.types.get(rv.type);
    TypeId resTy = kTypeInvalid;
    if (lv.type == kTypeAny || rv.type == kTypeAny
        || lv.type == kTypeInvalid || rv.type == kTypeInvalid) {
        resTy = lv.type;
    } else if (st->compoundOp == CompoundOp::AndEq || st->compoundOp == CompoundOp::OrEq) {
        const TypeId le = (lt.kind == SemTypeKind::Mat) ? lt.elemType : lv.type;
        const TypeId re = (rt.kind == SemTypeKind::Mat) ? rt.elemType : rv.type;
        if (le != kTypeBool || re != kTypeBool) {
            emitError(st->span, "nk:resolve:type_mismatch",
                      "Operators '&=' and '|=' require 'bool' or 'mat<bool>' operands");
        }
        resTy = lv.type;
    } else if (st->compoundOp == CompoundOp::AddEq && (lv.type == kTypeStr || rv.type == kTypeStr)) {
        if (lv.type != kTypeStr || rv.type != kTypeStr) {
            emitError(st->span, "nk:resolve:str_concat_non_str",
                      "String '+=' requires both operands to be 'str'; use str(x) or fmt(...)");
        }
        resTy = kTypeStr;
    } else if (lt.kind == SemTypeKind::Struct || rt.kind == SemTypeKind::Struct) {
        emitError(st->span, "nk:resolve:struct_operator",
                  "Custom operator overloading on structs does not exist in .nk");
        resTy = lv.type;
    } else {
        const bool lMat = (lt.kind == SemTypeKind::Mat || lt.kind == SemTypeKind::Range);
        const bool rMat = (rt.kind == SemTypeKind::Mat || rt.kind == SemTypeKind::Range);
        const TypeId le = lMat ? lt.elemType : lv.type;
        const TypeId re = rMat ? rt.elemType : rv.type;
        TypeId elem = kTypeInvalid;
        if (st->compoundOp == CompoundOp::DivEq || st->compoundOp == CompoundOp::ElemDivEq) {
            elem = (le == kTypeF32 && re == kTypeF32) ? kTypeF32
                 : (le == kTypeC32 || re == kTypeC32) ? kTypeC32
                 : (le == kTypeC64 || re == kTypeC64) ? kTypeC64
                 : kTypeF64;
        } else if (st->compoundOp == CompoundOp::ElemPowEq) {
            elem = (le == kTypeC64 || re == kTypeC64) ? kTypeC64
                 : (le == kTypeC32 || re == kTypeC32) ? kTypeC32
                 : (le == kTypeF32 && re == kTypeF32) ? kTypeF32
                 : kTypeF64;
        } else {
            elem = commonNumericType(prog.types, le, re, nullptr, &rv.constVal);
        }
        if (elem == kTypeInvalid) {
            emitError(st->span, "nk:resolve:type_mismatch",
                      keel::format("Incompatible operand types '{}' and '{}' for compound assignment",
                                   prog.types.format(lv.type), prog.types.format(rv.type)).as_ref());
            resTy = lv.type;
        } else if (lMat || rMat) {
            keel::SmallArray<ShapeDim, 4> dims;
            bool outerWarn = false;
            if (lt.kind == SemTypeKind::Mat && rt.kind == SemTypeKind::Mat) {
                if (st->compoundOp != CompoundOp::MulEq)
                    keel::discard(broadcastDimsND(lt.dims.as_ref(), rt.dims.as_ref(), dims, outerWarn));
            } else if (lt.kind == SemTypeKind::Mat) copyDims(dims, lt.dims.as_ref());
            else if (rt.kind == SemTypeKind::Mat) copyDims(dims, rt.dims.as_ref());
            resTy = prog.types.makeMat(elem, dims.as_ref());
        } else {
            resTy = elem;
        }
    }

    if (resTy != kTypeInvalid && targetBaseTy != kTypeInvalid
        && !canImplicitlyConvert(prog.types, resTy, targetBaseTy, nullptr)) {
        const bool unannMatOk = targetLb && !targetLb->hasExplicitTypeAnn
            && prog.types.get(targetBaseTy).kind == SemTypeKind::Mat
            && prog.types.get(resTy).kind == SemTypeKind::Mat
            && prog.types.get(targetBaseTy).elemType == prog.types.get(resTy).elemType;
        if (!unannMatOk) {
            emitError(st->span, "nk:resolve:type_mismatch",
                      keel::format("Cannot store result of type '{}' back into '{}'",
                                   prog.types.format(resTy), prog.types.format(targetBaseTy)).as_ref());
        }
    }
    if (targetLb) {
        targetLb->isAssigned = true;
        targetLb->isMutated = true;
        if (!targetLb->hasExplicitTypeAnn && prog.types.get(targetBaseTy).kind == SemTypeKind::Mat
            && prog.types.get(resTy).kind == SemTypeKind::Mat) {
            targetLb->flowType = resTy;
        }
    }
    if (st->expr->kind == ExprKind::FieldAccess) {
        keel::String fk, fr;
        if (extractFieldPathKey(st->expr.get(), fk, fr))
            invalidateNarrowedFieldsForRoot(fnCtx, fr.as_ref(), fk.as_ref());
    } else if (st->expr->kind == ExprKind::Ident) {
        invalidateNarrowedFieldsForRoot(fnCtx, st->expr->strVal.as_ref());
    }
}

} // namespace numkit::nk_lang
