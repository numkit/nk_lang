#include "frontend/resolver_internal.hpp"

#include <keel/format.h>

namespace numkit::nk_lang {
namespace {

bool pathsOverlap(const BorrowPath &a, const BorrowPath &b) noexcept
{
    if (a.rootName.as_ref() != b.rootName.as_ref()) return false;
    if (a.crossesBox || b.crossesBox) return false; // box indirection checked at runtime via borrowPinCount
    const keel::usize n = keel::min(a.fields.size(), b.fields.size());
    for (keel::usize i = 0; i < n; ++i) {
        if (a.fields[i].as_ref() != b.fields[i].as_ref()) return false; // disjoint struct fields
    }
    return true;
}

bool isEmptyMatLit(const Expr *e) noexcept
{
    return e && e->kind == ExprKind::MatLit && e->matRows.empty();
}

void collectPatternKey(const MatchPatItem &it, keel::String &outKey)
{
    switch (it.kind) {
    case MatchPatKind::Wildcard: outKey.assign("_"); break;
    case MatchPatKind::NoneLit: outKey.assign("none"); break;
    case MatchPatKind::BoolLit: outKey.assign(it.boolVal ? "bool:1" : "bool:0"); break;
    case MatchPatKind::IntLit:
        outKey = keel::format("int:{}{}", it.isNegative ? "-" : "", it.intBits);
        break;
    case MatchPatKind::StringLit:
        outKey = keel::format("str:{}", it.strVal);
        break;
    case MatchPatKind::ShortVariant:
        if (!it.path.empty()) outKey = keel::format("var:{}", it.path[0]);
        break;
    case MatchPatKind::Path:
        outKey.assign("path:");
        for (keel::usize i = 0; i < it.path.size(); ++i) {
            if (i > 0u) outKey.push_back('.');
            outKey.append(it.path[i].as_ref());
        }
        break;
    }
}


bool isLiveLocalName(const keel::Array<keel::String> &live, keel::StringRef name) noexcept
{
    for (const auto &s : live) {
        if (s.as_ref() == name) return true;
    }
    return false;
}

void scanSplitType(const Type *ty, const keel::Array<keel::String> &live,
                   const keel::HashMap<keel::String, keel::u8> &recGroup,
                   keel::HashMap<keel::String, keel::u8> &usedAsOuter)
{
    if (!ty) return;
    if (ty->kind == TypeKind::Named) {
        if (!ty->path.empty()) {
            const keel::StringRef h = ty->path[0].as_ref();
            if (!recGroup.contains(h) && !isLiveLocalName(live, h))
                usedAsOuter.put(ty->path[0].clone(), keel::u8{1});
        }
        for (const auto &a : ty->args) {
            if (a.kind == TypeOrDimKind::Type) scanSplitType(a.typeArg.get(), live, recGroup, usedAsOuter);
        }
    } else if (ty->kind == TypeKind::Ref) {
        scanSplitType(ty->innerType.get(), live, recGroup, usedAsOuter);
    } else if (ty->kind == TypeKind::Fn) {
        for (const auto &p : ty->fnParams) scanSplitType(p.type.get(), live, recGroup, usedAsOuter);
        for (const auto &r : ty->returnTypes) scanSplitType(r.get(), live, recGroup, usedAsOuter);
    }
}

void scanSplitExpr(const Expr *e, const keel::Array<keel::String> &live,
                   const keel::HashMap<keel::String, keel::u8> &recGroup,
                   keel::HashMap<keel::String, keel::u8> &usedAsOuter)
{
    if (!e || e->kind == ExprKind::FnLit) return;
    if (e->kind == ExprKind::Ident) {
        const keel::StringRef nm = e->strVal.as_ref();
        if (!recGroup.contains(nm) && !isLiveLocalName(live, nm))
            usedAsOuter.put(e->strVal.clone(), keel::u8{1});
    }
    for (const auto &ta : e->typeArgs) {
        if (ta.kind == TypeOrDimKind::Type) scanSplitType(ta.typeArg.get(), live, recGroup, usedAsOuter);
    }
    scanSplitExpr(e->lhs.get(), live, recGroup, usedAsOuter);
    scanSplitExpr(e->rhs.get(), live, recGroup, usedAsOuter);
    scanSplitExpr(e->mid.get(), live, recGroup, usedAsOuter);
    for (const auto &sf : e->structFields) scanSplitExpr(sf.value.get(), live, recGroup, usedAsOuter);
    for (const auto &row : e->argRows)
        for (const auto &a : row.args) scanSplitExpr(a.value.get(), live, recGroup, usedAsOuter);
    for (const auto &ix : e->indices) scanSplitExpr(ix.get(), live, recGroup, usedAsOuter);
    for (const auto &mr : e->matRows)
        for (const auto &el : mr.elems) scanSplitExpr(el.get(), live, recGroup, usedAsOuter);
}

void scanSplitStmt(const Stmt *st, keel::Array<keel::String> &live,
                   const keel::HashMap<keel::String, keel::u8> &recGroup,
                   keel::HashMap<keel::String, keel::u8> &usedAsOuter,
                   keel::HashMap<keel::String, Span> &allBound);

void scanSplitBlock(const Block &blk, keel::Array<keel::String> &live,
                    const keel::HashMap<keel::String, keel::u8> &recGroup,
                    keel::HashMap<keel::String, keel::u8> &usedAsOuter,
                    keel::HashMap<keel::String, Span> &allBound)
{
    const keel::usize mark = live.size();
    for (const auto &s : blk.stmts) scanSplitStmt(s.get(), live, recGroup, usedAsOuter, allBound);
    if (blk.trailingExpr) scanSplitExpr(blk.trailingExpr.get(), live, recGroup, usedAsOuter);
    live.resize(mark);
}

void scanSplitStmt(const Stmt *st, keel::Array<keel::String> &live,
                   const keel::HashMap<keel::String, keel::u8> &recGroup,
                   keel::HashMap<keel::String, keel::u8> &usedAsOuter,
                   keel::HashMap<keel::String, Span> &allBound)
{
    if (!st) return;
    auto bindName = [&](keel::StringRef nm, const Span &sp) {
        if (nm.empty() || nm == "_" || recGroup.contains(nm)) return;
        allBound.put(keel::String::from(nm), sp);
        if (!isLiveLocalName(live, nm)) live.push_back(keel::String::from(nm));
    };
    if (st->kind == StmtKind::VarDecl || st->kind == StmtKind::DeclOrRange) {
        scanSplitType(st->typeAnn.get(), live, recGroup, usedAsOuter);
        bindName(st->name.as_ref(), st->span);
        return;
    }
    if (st->kind == StmtKind::FnDef && st->isLocal) {
        scanSplitType(st->typeAnn.get(), live, recGroup, usedAsOuter);
        bindName(st->name.as_ref(), st->span);
        return; // do not descend into nested fn body
    }
    if (st->kind == StmtKind::Assign) {
        for (const auto &ex : st->exprs) scanSplitExpr(ex.get(), live, recGroup, usedAsOuter);
        for (const auto &t : st->targets) {
            if (t.kind == AssignTargetKind::TypedVar) {
                scanSplitType(t.varType.get(), live, recGroup, usedAsOuter);
                bindName(t.varName.as_ref(), t.span);
            } else if (t.kind == AssignTargetKind::LValue && t.lvalue) {
                if (t.lvalue->kind == ExprKind::Ident) bindName(t.lvalue->strVal.as_ref(), t.span);
                else scanSplitExpr(t.lvalue.get(), live, recGroup, usedAsOuter);
            }
        }
        return;
    }
    if (st->kind == StmtKind::For) {
        scanSplitExpr(st->iterExpr.get(), live, recGroup, usedAsOuter);
        const keel::usize mark = live.size();
        bindName(st->name.as_ref(), st->span);
        bindName(st->var2.as_ref(), st->span);
        scanSplitBlock(st->block, live, recGroup, usedAsOuter, allBound);
        live.resize(mark);
        return;
    }
    if (st->kind == StmtKind::Try) {
        scanSplitBlock(st->block, live, recGroup, usedAsOuter, allBound);
        const keel::usize mark = live.size();
        bindName(st->catchVar.as_ref(), st->span);
        scanSplitBlock(st->elseBlock, live, recGroup, usedAsOuter, allBound);
        live.resize(mark);
        return;
    }
    scanSplitExpr(st->expr.get(), live, recGroup, usedAsOuter);
    scanSplitExpr(st->iterExpr.get(), live, recGroup, usedAsOuter);
    for (const auto &ex : st->exprs) scanSplitExpr(ex.get(), live, recGroup, usedAsOuter);
    for (const auto &b : st->ifBranches) {
        scanSplitExpr(b.cond.get(), live, recGroup, usedAsOuter);
        scanSplitBlock(b.body, live, recGroup, usedAsOuter, allBound);
    }
    scanSplitBlock(st->block, live, recGroup, usedAsOuter, allBound);
    scanSplitBlock(st->elseBlock, live, recGroup, usedAsOuter, allBound);
    for (const auto &arm : st->matchArms) scanSplitBlock(arm.body, live, recGroup, usedAsOuter, allBound);
}

} // namespace

LocalBinding *ResolverCtx::findLocal(FnContext &fnCtx, keel::StringRef name) noexcept
{
    for (keel::usize i = fnCtx.locals.size(); i > 0u; --i) {
        if (fnCtx.locals[i - 1u].name.as_ref() == name) return &fnCtx.locals[i - 1u];
    }
    return nullptr;
}

const LocalBinding *ResolverCtx::findLocal(const FnContext &fnCtx, keel::StringRef name) const noexcept
{
    for (keel::usize i = fnCtx.locals.size(); i > 0u; --i) {
        if (fnCtx.locals[i - 1u].name.as_ref() == name) return &fnCtx.locals[i - 1u];
    }
    return nullptr;
}

Symbol *ResolverCtx::findTopSymbol(ModuleId modId, keel::StringRef name) noexcept
{
    if (modId >= prog.modules.size()) return nullptr;
    auto &mod = prog.modules[modId];
    if (const SymbolId *id = mod.allTopSymbols.get(name)) return &mod.symbols[*id];
    return nullptr;
}

Symbol *ResolverCtx::findExportSymbol(ModuleId modId, keel::StringRef name,
                                          const Span &sp, bool reportPrivate)
{
    if (modId >= prog.modules.size()) return nullptr;
    auto &mod = prog.modules[modId];
    if (const SymbolId *id = mod.exports.get(name)) {
        mod.symbols[*id].isUsed = true;
        return &mod.symbols[*id];
    }
    if (const SymbolId *id = mod.allTopSymbols.get(name)) {
        if (opts.allowInternalModuleAccess) {
            mod.symbols[*id].isUsed = true;
            return &mod.symbols[*id];
        }
        if (reportPrivate) {
            emitError(sp, "nk:resolve:private_symbol",
                      keel::format("Symbol '{}' in module '{}' is private; add 'pub' in target module",
                                   name, mod.canonicalPath).as_ref());
        }
        return nullptr;
    }
    if (reportPrivate) {
        emitError(sp, "nk:resolve:unknown_member",
                  keel::format("Module '{}' has no symbol '{}'", mod.canonicalPath, name).as_ref());
    }
    return nullptr;
}

void ResolverCtx::checkDisjointBorrows(const keel::Array<BorrowPath> &paths, const Span &callSp)
{
    for (keel::usize i = 0; i < paths.size(); ++i) {
        for (keel::usize j = i + 1u; j < paths.size(); ++j) {
            if ((paths[i].isMutable || paths[j].isMutable) && pathsOverlap(paths[i], paths[j])) {
                emitError(callSp, "nk:resolve:aliasing_borrow",
                          keel::format("Overlapping borrows of '{}' violate Disjoint Projection Rule; use separate fields or swapelems()",
                                       paths[i].rootName).as_ref());
            }
        }
    }
}

void ResolverCtx::checkBorrowConflictWithAccess(FnContext &fnCtx, const BorrowPath &access,
                                                  bool isWrite, bool isRead)
{
    keel::discard(isRead);
    for (const auto &ab : fnCtx.activeBorrows) {
        if (ab.borrowVarName.as_ref() == access.rootName.as_ref()) continue;
        if (pathsOverlap(ab, access) && (isWrite || ab.isMutable)) {
            emitError(access.span, "nk:resolve:live_borrow_conflict",
                      keel::format("Cannot access '{}' while borrow '{}' is still live",
                                   access.rootName, ab.borrowVarName).as_ref());
        }
    }
}

void ResolverCtx::prescanSplitBinding(ModuleId modId, FnContext &fnCtx, const Expr *fnLit,
                                        const keel::Array<keel::String> &outerNames,
                                        const keel::HashMap<keel::String, keel::u8> &recGroupNames)
{
    if (!fnLit) return;
    keel::Array<keel::String> live;
    keel::HashMap<keel::String, keel::u8> usedAsOuter;
    keel::HashMap<keel::String, Span> boundLocals;
    // Scan param types, return types, and default expressions BEFORE binding params.
    for (const auto &p : fnLit->params) {
        scanSplitType(p.type.get(), live, recGroupNames, usedAsOuter);
        if (p.defaultExpr) scanSplitExpr(p.defaultExpr.get(), live, recGroupNames, usedAsOuter);
    }
    for (const auto &rt : fnLit->returnTypes)
        scanSplitType(rt.get(), live, recGroupNames, usedAsOuter);
    for (const auto &p : fnLit->params) {
        if (p.name.as_ref() != "_" && !recGroupNames.contains(p.name.as_ref())) {
            boundLocals.put(p.name.clone(alloc), p.span);
            live.push_back(p.name.clone(alloc));
        }
    }
    scanSplitBlock(fnLit->body, live, recGroupNames, usedAsOuter, boundLocals);

    for (const auto &kv : boundLocals) {
        if (!usedAsOuter.contains(kv.key.as_ref()) || kv.key.as_ref() == "self") continue;
        bool existsExtern = false;
        for (const auto &on : outerNames) {
            if (on.as_ref() == kv.key.as_ref()) { existsExtern = true; break; }
        }
        if (!existsExtern && (findTopSymbol(modId, kv.key.as_ref()) != nullptr
                              || findPreludeFn(kv.key.as_ref()) != nullptr
                              || findPreludeConst(kv.key.as_ref()) != nullptr))
            existsExtern = true;
        if (existsExtern) {
            emitError(kv.value, "nk:resolve:split_binding",
                      keel::format("Identifier '{}' cannot both refer to an outer symbol and bind a local in the same fn (wrap shared state in 'box(val)' or rename local)",
                                   kv.key).as_ref());
        }
    }
    keel::discard(fnCtx);
}

void ResolverCtx::resolveMatchExhaustiveness(ModuleId modId, TypeId scrutType,
                                               const keel::Array<MatchArm> &arms,
                                               bool isExpr, const Span &sp, bool &outCoversAll)
{
    outCoversAll = false;
    const SemType &st = prog.types.get(scrutType);
    const bool isOpt = (st.kind == SemTypeKind::Opt);
    const TypeId innerTy = isOpt ? st.elemType : scrutType;
    const SemType &it = prog.types.get(innerTy);

    if (prog.types.isFloat(innerTy) || prog.types.isComplex(innerTy)) {
        emitError(sp, "nk:resolve:match_float",
                  "Floating-point and complex types cannot be matched in 'match'; use 'if / else if'");
        return;
    }

    bool hasWildcard = false, hasNone = false, hasTrue = false, hasFalse = false;
    keel::HashMap<keel::String, keel::u8> seen;
    keel::HashMap<keel::String, keel::u8> seenVariants;

    for (const auto &arm : arms) {
        if (arm.isWildcard) {
            if (hasWildcard)
                emitError(arm.span, "nk:resolve:duplicate_match_pattern", "Duplicate '_' wildcard arm in 'match'");
            hasWildcard = true;
            continue;
        }
        for (const auto &pat : arm.items) {
            keel::String pkey;
            collectPatternKey(pat, pkey);
            if (seen.contains(pkey.as_ref())) {
                emitError(pat.span, "nk:resolve:duplicate_match_pattern", "Duplicate pattern in 'match'");
            } else {
                seen.put(pkey.clone(alloc), keel::u8{1});
            }
            if (pat.kind == MatchPatKind::NoneLit) hasNone = true;
            else if (pat.kind == MatchPatKind::BoolLit) {
                if (pat.boolVal) hasTrue = true; else hasFalse = true;
            } else if (pat.kind == MatchPatKind::ShortVariant && !pat.path.empty()) {
                seenVariants.put(pat.path[0].clone(alloc), keel::u8{1});
            } else if (pat.kind == MatchPatKind::Path && pat.path.size() == 1u) {
                const Symbol *ts = findTopSymbol(modId, pat.path[0].as_ref());
                if (!ts || ts->constVal.kind == ConstKind::None) {
                    emitError(pat.span, "nk:resolve:local_var_in_match_pattern",
                              keel::format("Pattern '{}' must be a compile-time constant or enum variant; use 'if x == {}'",
                                           pat.path[0], pat.path[0]).as_ref());
                }
            }
        }
    }

    if (hasWildcard) { outCoversAll = true; return; }
    if (isOpt && !hasNone) {
        outCoversAll = false;
    } else if (it.kind == SemTypeKind::Enum) {
        const auto &ei = prog.types.enumInfo(it.defIdx);
        bool all = true;
        for (const auto &v : ei.variants) {
            if (!seenVariants.contains(v.name.as_ref())) { all = false; break; }
        }
        outCoversAll = all;
    } else if (it.kind == SemTypeKind::Bool) {
        outCoversAll = hasTrue && hasFalse;
    } else {
        outCoversAll = false;
    }
    if (isExpr && !outCoversAll && innerTy != kTypeAny && innerTy != kTypeInvalid) {
        emitError(sp, "nk:resolve:non_exhaustive_match",
                  "Non-exhaustive 'match' expression; cover all variants or add a '_ { ... }' arm");
    }
}

void ResolverCtx::resolveAssignStmt(ModuleId modId, FnContext &fnCtx, Stmt *st)
{
    if (st->listMeta.hasAmbiguousGeneric)
        keel::discard(resolveAmbiguousExprList(modId, &fnCtx, st->exprs, st->listMeta));

    // Reject slice deletion `A[:, 2] = []` (§10.3)
    if (st->targets.size() == 1u && st->exprs.size() == 1u
        && st->targets[0].kind == AssignTargetKind::LValue
        && st->targets[0].lvalue && st->targets[0].lvalue->kind == ExprKind::Index
        && isEmptyMatLit(st->exprs[0].get())) {
        emitError(st->span, "nk:resolve:slice_delete",
                  "Indexed assignment cannot resize or delete slices; use dropcols(A, j), droprows(A, i), or x = x[x >= 0]");
        return;
    }

    // Evaluate RHS expressions first (parallel assignment semantics §8.8.2)
    keel::Array<ResolvedExprInfo> rhsInfos;
    for (keel::usize i = 0; i < st->exprs.size(); ++i) {
        TypeId hint = kTypeInvalid;
        if (i < st->targets.size() && st->targets[i].kind == AssignTargetKind::TypedVar)
            hint = resolveTypeAst(modId, st->targets[i].varType.get(), true, false, true);
        else if (i < st->targets.size() && st->targets[i].kind == AssignTargetKind::LValue
                 && st->targets[i].lvalue && st->targets[i].lvalue->kind == ExprKind::Ident) {
            if (const LocalBinding *lb = findLocal(fnCtx, st->targets[i].lvalue->strVal.as_ref()))
                hint = lb->baseType;
        }
        rhsInfos.push_back(resolveExpr(modId, &fnCtx, st->exprs[i].get(), hint));
    }

    // Check arity: single multi-return call OR exact parallel count
    if (st->exprs.size() == 1u && st->targets.size() > 1u) {
        if (rhsInfos[0].multiTypes.empty() && rhsInfos[0].type != kTypeAny && rhsInfos[0].type != kTypeInvalid) {
            emitError(st->span, "nk:resolve:arity_mismatch",
                      keel::format("Cannot unpack single value of type '{}' into {} targets",
                                   prog.types.format(rhsInfos[0].type), st->targets.size()).as_ref());
        } else if (!rhsInfos[0].multiTypes.empty() && st->targets.size() > rhsInfos[0].multiTypes.size()) {
            emitError(st->span, "nk:resolve:arity_mismatch",
                      keel::format("Expected at most {} return values, got {} targets",
                                   rhsInfos[0].multiTypes.size(), st->targets.size()).as_ref());
        }
    } else if (st->exprs.size() != st->targets.size()) {
        emitError(st->span, "nk:resolve:arity_mismatch",
                  "Parallel assignment requires matching number of targets and expressions");
    }

    for (keel::usize ti = 0; ti < st->targets.size(); ++ti) {
        auto &tgt = st->targets[ti];
        if (tgt.kind == AssignTargetKind::Discard) continue;
        const TypeId rType = (st->exprs.size() == 1u && st->targets.size() > 1u)
            ? (ti < rhsInfos[0].multiTypes.size() ? rhsInfos[0].multiTypes[ti] : kTypeAny)
            : (ti < rhsInfos.size() ? rhsInfos[ti].type : kTypeInvalid);
        const ConstVal *rConst = (ti < rhsInfos.size()) ? &rhsInfos[ti].constVal : nullptr;

        if (rType == kTypeNever) {
            emitError(st->span, "nk:resolve:unreachable_assign",
                      "Right-hand side diverges ('never') on all branches; assignment is unreachable");
            continue;
        }

        if (tgt.kind == AssignTargetKind::TypedVar) {
            const TypeId annTy = resolveTypeAst(modId, tgt.varType.get(), true, false, true);
            if (isBuiltinTypeName(tgt.varName.as_ref()) || isShadowingTypeParam(tgt.varName.as_ref()))
                emitError(tgt.span, "nk:resolve:forbidden_type_shadow",
                          keel::format("Cannot shadow built-in or template type '{}'", tgt.varName).as_ref());
            if (const LocalBinding *ex = findLocal(fnCtx, tgt.varName.as_ref())) {
                if (ex->fnDepth == fnCtx.fnDepth) {
                    emitError(tgt.span, "nk:resolve:duplicate_type_ann",
                              keel::format("Variable '{}' is already declared in this function; remove duplicate ': Type'",
                                           tgt.varName).as_ref());
                }
            }
            if (!canImplicitlyConvert(prog.types, rType, annTy, rConst)) {
                emitError(tgt.span, "nk:resolve:type_mismatch",
                          keel::format("Cannot assign '{}' to variable '{}' of type '{}'",
                                       prog.types.format(rType), tgt.varName, prog.types.format(annTy)).as_ref());
            }
            LocalBinding lb;
            lb.name = tgt.varName.clone(alloc);
            lb.kind = SymbolKind::LocalVar;
            lb.baseType = annTy;
            lb.flowType = annTy;
            lb.isAssigned = true;
            lb.hasExplicitTypeAnn = true;
            lb.scopeDepth = keel::as<keel::u32>(fnCtx.scopeMarks.size());
            lb.fnDepth = fnCtx.fnDepth;
            lb.span = tgt.span;
            if (rConst) lb.constVal = cloneConstVal(*rConst, alloc);
            fnCtx.locals.push_back(keel::move(lb));
            continue;
        }

        // LValue target
        Expr *lv = tgt.lvalue.get();
        if (!lv) continue;
        if (lv->kind == ExprKind::Ident) {
            const keel::StringRef vname = lv->strVal.as_ref();
            if (fnCtx.deferLockedVars.contains(vname)) {
                emitError(tgt.span, "nk:resolve:defer_var_reassign",
                          keel::format("Cannot reassign '{}' because it is referenced by a short 'defer' call in this block",
                                       vname).as_ref());
            }
            if (LocalBinding *lb = findLocal(fnCtx, vname)) {
                if (lb->fnDepth == fnCtx.fnDepth) {
                    if (lb->isImmutableRecFn) {
                        emitError(tgt.span, "nk:resolve:reassign_recursive_fn",
                                  keel::format("Cannot reassign recursive local function '{}'", vname).as_ref());
                    }
                    if (prog.types.get(lb->baseType).kind == SemTypeKind::Ref) {
                        emitError(tgt.span, "nk:resolve:ref_rebind",
                                  keel::format("Cannot rebind 'ref' variable '{}'; use '*{} = ...' to write through the borrow",
                                               vname, vname).as_ref());
                    }
                    if (lb->kind == SymbolKind::ForVar) {
                        lb->hasPendingValueMut = true;
                        lb->readSincePendingMut = false;
                    }
                    if (vname == "self" && fnCtx.isMethodByValueSelf) {
                        fnCtx.selfMutatedUnreturned = true;
                        fnCtx.selfMutSpan = tgt.span;
                    }
                    lb->isAssigned = true;
                    lb->isMutated = true;
                    lb->flowType = rType;
                    if (!canImplicitlyConvert(prog.types, rType, lb->baseType, rConst)
                        && !(prog.types.get(lb->baseType).kind == SemTypeKind::Mat
                             && prog.types.get(rType).kind == SemTypeKind::Mat
                             && prog.types.get(lb->baseType).elemType == prog.types.get(rType).elemType)) {
                        if (opts.isRepl && fnCtx.isScriptMain && lb->scopeDepth == 0u && !lb->hasExplicitTypeAnn) {
                            lb->baseType = (prog.types.get(rType).kind == SemTypeKind::Mat)
                                ? prog.types.makeMat(prog.types.get(rType).elemType, {})
                                : rType;
                            lb->flowType = rType;
                        } else {
                            emitError(tgt.span, "nk:resolve:type_mismatch",
                                      keel::format("Cannot assign '{}' to variable '{}' of type '{}'",
                                                   prog.types.format(rType), vname, prog.types.format(lb->baseType)).as_ref());
                        }
                    }
                    BorrowPath bp;
                    if (extractBorrowPath(lv, &fnCtx, bp)) checkBorrowConflictWithAccess(fnCtx, bp, true, false);
                    invalidateNarrowedFieldsForRoot(fnCtx, vname);
                    if (fnCtx.isScriptMain) {
                        if (Symbol *ts = findTopSymbol(modId, vname)) {
                            if (ts->kind == SymbolKind::ModuleConst || ts->kind == SymbolKind::ScriptVar)
                                ts->type = lb->baseType;
                        }
                    }
                    continue;
                }
            }
            if (isBuiltinTypeName(vname) || isShadowingTypeParam(vname))
                emitError(tgt.span, "nk:resolve:forbidden_type_shadow",
                          keel::format("Cannot shadow built-in or template type '{}'", vname).as_ref());
            if (const Symbol *ts = findTopSymbol(modId, vname)) {
                if (ts->kind == SymbolKind::StructType || ts->kind == SymbolKind::EnumType
                    || ts->kind == SymbolKind::TypeAlias) {
                    emitError(tgt.span, "nk:resolve:forbidden_type_shadow",
                              keel::format("Cannot shadow module type '{}'", vname).as_ref());
                }
            }
            LocalBinding lb;
            lb.name = keel::String::from(vname, alloc);
            lb.kind = SymbolKind::LocalVar;
            if (prog.types.get(rType).kind == SemTypeKind::Mat) {
                lb.baseType = prog.types.makeMat(prog.types.get(rType).elemType, {});
                lb.flowType = rType;
            } else {
                lb.baseType = rType;
                lb.flowType = rType;
            }
            lb.isAssigned = true;
            lb.hasExplicitTypeAnn = false;
            lb.scopeDepth = keel::as<keel::u32>(fnCtx.scopeMarks.size());
            lb.fnDepth = fnCtx.fnDepth;
            lb.span = tgt.span;
            if (rConst) lb.constVal = cloneConstVal(*rConst, alloc);
            fnCtx.locals.push_back(keel::move(lb));
            if (fnCtx.isScriptMain) {
                if (Symbol *ts = findTopSymbol(modId, vname)) {
                    if (ts->kind == SymbolKind::ModuleConst || ts->kind == SymbolKind::ScriptVar)
                        ts->type = rType;
                }
            }

            // Track local borrow alias (`elem = &items[i];`)
            if (ti < st->exprs.size() && st->exprs[ti]
                && st->exprs[ti]->kind == ExprKind::Unary
                && st->exprs[ti]->unaryOp == UnaryOp::Borrow) {
                BorrowPath bp;
                if (extractBorrowPath(st->exprs[ti]->lhs.get(), &fnCtx, bp)) {
                    bp.isMutable = true;
                    bp.isLocalBorrowVar = true;
                    bp.borrowVarName = keel::String::from(vname, alloc);
                    bp.borrowScopeDepth = keel::as<keel::u32>(fnCtx.scopeMarks.size());
                    bp.borrowFnDepth = fnCtx.fnDepth;
                    fnCtx.activeBorrows.push_back(keel::move(bp));
                }
            }
        } else {
            keel::discard(resolveExpr(modId, &fnCtx, lv));
            keel::String rootNm;
            if (isTopLevelBorrowRootIdent(lv, rootNm)) {
                if (rootNm.as_ref() == "self" && fnCtx.isMethodByValueSelf) {
                    fnCtx.selfMutatedUnreturned = true;
                    fnCtx.selfMutSpan = tgt.span;
                }
                if (LocalBinding *lb = findLocal(fnCtx, rootNm.as_ref())) {
                    if (lb->kind == SymbolKind::ForVar) {
                        lb->hasPendingValueMut = true;
                        lb->readSincePendingMut = false;
                    }
                }
                BorrowPath bp;
                if (extractBorrowPath(lv, &fnCtx, bp)) checkBorrowConflictWithAccess(fnCtx, bp, true, false);
            }
            if (lv->kind == ExprKind::FieldAccess) {
                keel::String fk, fr;
                if (extractFieldPathKey(lv, fk, fr))
                    invalidateNarrowedFieldsForRoot(fnCtx, fr.as_ref(), fk.as_ref());
            }
        }
    }
}

} // namespace numkit::nk_lang
