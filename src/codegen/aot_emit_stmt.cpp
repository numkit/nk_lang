// src/codegen/aot_emit_stmt.cpp — Statements, block defer, local fns, borrows, shape checks & slicing.

#include "aot_internal.hpp"

#include <keel/format.h>

namespace numkit::nk_lang::codegen {

namespace {

bool isLocalFnStmt(const Stmt *s) noexcept {
    return s && s->kind == StmtKind::FnDef && s->isLocal;
}

bool exprHasEnd(const Expr *e) noexcept {
    if (!e) return false;
    if (e->kind == ExprKind::EndSentinel) return true;
    if (exprHasEnd(e->lhs.get()) || exprHasEnd(e->mid.get()) || exprHasEnd(e->rhs.get())) return true;
    for (const auto &r : e->argRows) for (const auto &a : r.args) if (exprHasEnd(a.value.get())) return true;
    return false;
}

void emitLocalFnGroup(EmitCtx &ctx, const Block &blk, keel::usize startIdx, keel::usize endIdx) {
    auto resolveFnMeta = [&](const Expr *fn, TypeId &outFnTy, keel::String &outRet,
                             keel::Array<TypeId> &outRetTys, keel::String &outSigParams,
                             keel::String &outCppFnType, keel::Array<TypeId> &outParamTys) {
        const auto *info = ctx.exprInfo(fn);
        const SemType *ft = (info && info->type < ctx.plan.prog->types.typeCount()
                               && ctx.plan.prog->types.get(info->type).kind == SemTypeKind::Fn)
            ? &ctx.plan.prog->types.get(info->type) : nullptr;
        outFnTy = ft ? info->type : kTypeAny;
        outRet = keel::String::from("void");
        outRetTys.clear();
        outParamTys.clear();
        keel::String typePs;
        outSigParams.clear();
        if (ft) {
            for (TypeId rt : ft->returnTypes) outRetTys.push_back(rt);
            for (const auto &fp : ft->fnParams) outParamTys.push_back(fp.type);
        } else {
            for (const auto &rtAst : fn->returnTypes) {
                const TypeId rt = ctx.resolveTypeAst(rtAst.get());
                outRetTys.push_back(rt != kTypeInvalid ? rt : kTypeAny);
            }
            for (const auto &pa : fn->params) {
                const TypeId pt = pa.type ? ctx.resolveTypeAst(pa.type.get()) : kTypeAny;
                outParamTys.push_back(pt != kTypeInvalid ? pt : kTypeAny);
            }
        }
        if (outRetTys.size() == 1u) outRet = ctx.cppType(outRetTys[0]);
        else if (outRetTys.size() >= 2u) outRet = ctx.multiRetStructName(outRetTys.as_ref());
        for (keel::usize p = 0u; p < fn->params.size(); ++p) {
            if (p > 0u) { outSigParams.append(", "); typePs.append(", "); }
            const keel::String ptCpp = (p < outParamTys.size()) ? ctx.cppType(outParamTys[p]) : keel::String::from("keel::f64");
            keel::format_into(outSigParams, "{} {}", ptCpp, ctx.sanitize(fn->params[p].name.as_ref()));
            typePs.append(ptCpp.as_ref());
        }
        outCppFnType = keel::format("keel::Function<{}({})>", outRet, typePs);
    };

    // Pre-declare every function in the group for self/mutual recursion.
    for (keel::usize i = startIdx; i < endIdx; ++i) {
        const Stmt *fs = blk.stmts[i].get();
        if (!fs || !fs->expr) continue;
        TypeId fTy = kTypeAny;
        keel::String ret, sigPs, cppFnTy;
        keel::Array<TypeId> retTys, paramTys;
        resolveFnMeta(fs->expr.get(), fTy, ret, retTys, sigPs, cppFnTy, paramTys);
        const keel::String vc = ctx.sanitize(fs->name.as_ref());
        ctx.line(keel::format("{} {};", cppFnTy, vc));
        ctx.pushLocal(fs->name.as_ref(), vc.as_ref(), fTy, false, false, false, true, ctx.scopeDepth);
    }
    for (keel::usize i = startIdx; i < endIdx; ++i) {
        const Stmt *fs = blk.stmts[i].get();
        if (!fs || !fs->expr || fs->expr->kind != ExprKind::FnLit) continue;
        const Expr *fn = fs->expr.get();
        TypeId fTy = kTypeAny;
        keel::String ret, sigPs, cppFnTy;
        keel::Array<TypeId> retTys, paramTys;
        resolveFnMeta(fn, fTy, ret, retTys, sigPs, cppFnTy, paramTys);
        const keel::String vc = ctx.sanitize(fs->name.as_ref());
        ctx.line(keel::format("{} = [&]({}) -> {} {{", vc, sigPs, ret));
        EmitCtx sub = ctx.forkSubCtx();
        sub.out.clear();
        sub.deferScopes.clear();
        sub.indent = ctx.indent + 1u;
        sub.curRetTypes = retTys.clone();
        sub.curRetStructName = (retTys.size() >= 2u) ? ret.clone() : keel::String{};
        for (keel::usize p = 0u; p < fn->params.size(); ++p) {
            const TypeId pt = (p < paramTys.size()) ? paramTys[p] : kTypeAny;
            sub.pushLocal(fn->params[p].name.as_ref(), ctx.sanitize(fn->params[p].name.as_ref()).as_ref(),
                          pt, false, false, false, true, sub.scopeDepth);
        }
        emitBlock(sub, fn->body, fn->body.trailingExpr != nullptr);
        ctx.tmpSeq = sub.tmpSeq;
        ctx.out.append(sub.out.as_ref());
        ctx.line("};");
    }
}

void emitMatchArmCond(EmitCtx &ctx, const MatchArm &arm, keel::StringRef scrut, TypeId scrutTy) {
    if (arm.isWildcard) {
        ctx.line("else {");
        return;
    }
    const TypePool &types = ctx.plan.prog->types;
    const SemType &st = types.get(scrutTy);
    keel::String cond;
    for (keel::usize i = 0u; i < arm.items.size(); ++i) {
        if (i > 0u) cond.append(" || ");
        const auto &it = arm.items[i];
        if (it.kind == MatchPatKind::NoneLit) {
            keel::format_into(cond, "(!{}.has_value())", scrut);
        } else if ((it.kind == MatchPatKind::ShortVariant || it.kind == MatchPatKind::Path) && !it.path.empty()) {
            const keel::StringRef vn = it.path.back().as_ref();
            if (st.kind == SemTypeKind::Opt && types.get(st.elemType).kind == SemTypeKind::Enum)
                keel::format_into(cond, "({}.has_value() && *{} == {}::{})", scrut, scrut, ctx.cppType(st.elemType), sanitizeIdent(vn));
            else if (st.kind == SemTypeKind::Enum)
                keel::format_into(cond, "({} == {}::{})", scrut, ctx.cppType(scrutTy), sanitizeIdent(vn));
            else
                cond.append("true");
        } else if (it.kind == MatchPatKind::BoolLit) {
            keel::format_into(cond, "({} == {})", scrut, it.boolVal ? "true" : "false");
        } else if (it.kind == MatchPatKind::IntLit) {
            const keel::i64 val = it.isNegative ? -keel::as<keel::i64>(it.intBits) : keel::as<keel::i64>(it.intBits);
            keel::format_into(cond, "({} == {}LL)", scrut, val);
        } else if (it.kind == MatchPatKind::StringLit) {
            keel::format_into(cond, "({} == {})", scrut, escapeStr(it.strVal.as_ref()));
        } else {
            cond.append("true");
        }
    }
    ctx.line(keel::format("if ({}) {{", cond.empty() ? keel::StringRef("true") : cond.as_ref()));
}

void emitMultiAssign(EmitCtx &ctx, const Stmt *st) {
    if (st->exprs.size() == 1u && st->targets.size() >= 2u) {
        const keel::String rv = ctx.fresh("_mr");
        const keel::String rhs = emitExpr(ctx, st->exprs[0].get());
        ctx.line(keel::format("auto {} = {};", rv, rhs));
        for (keel::usize i = 0u; i < st->targets.size(); ++i) {
            const auto &t = st->targets[i];
            if (t.kind == AssignTargetKind::Discard) continue;
            const keel::String slot = keel::format("{}.out{}", rv, i);
            if (t.kind == AssignTargetKind::TypedVar
                || (t.kind == AssignTargetKind::LValue && t.lvalue && t.lvalue->kind == ExprKind::Ident)) {
                const keel::StringRef vName = (t.kind == AssignTargetKind::TypedVar)
                    ? t.varName.as_ref() : t.lvalue->strVal.as_ref();
                const TypeId annTy = (t.kind == AssignTargetKind::TypedVar && t.varType)
                    ? ctx.resolveTypeAst(t.varType.get()) : kTypeInvalid;
                if (const auto *loc = ctx.findLocal(vName)) {
                    ctx.line(keel::format("{} = {};", loc->cppName, ctx.wrapShapeCheck(slot.as_ref(), loc->type)));
                } else {
                    const keel::String vc = ctx.sanitize(vName);
                    if (annTy != kTypeInvalid) {
                        ctx.line(keel::format("{} {} = {};", ctx.cppType(annTy), vc, ctx.wrapShapeCheck(slot.as_ref(), annTy)));
                        ctx.pushLocal(vName, vc.as_ref(), annTy, false, false, false, true, ctx.scopeDepth);
                    } else {
                        ctx.line(keel::format("auto {} = {};", vc, slot));
                        ctx.pushLocal(vName, vc.as_ref(), kTypeAny, false, false, false, true, ctx.scopeDepth);
                    }
                }
            } else if (t.lvalue) {
                ctx.line(keel::format("{} = {};", emitExpr(ctx, t.lvalue.get()), slot));
            }
        }
        return;
    }

    // 3-phase deterministic parallel assignment (§8.8.2)
    keel::Array<keel::String> rhsTmps;
    rhsTmps.reserve(st->exprs.size());
    for (keel::usize i = 0u; i < st->exprs.size(); ++i) {
        const keel::String tv = ctx.fresh("_pa");
        ctx.line(keel::format("auto {} = {};", tv, emitExpr(ctx, st->exprs[i].get())));
        rhsTmps.push_back(tv.clone());
    }
    for (keel::usize i = 0u; i < st->targets.size() && i < rhsTmps.size(); ++i) {
        const auto &t = st->targets[i];
        if (t.kind == AssignTargetKind::Discard) continue;
        if (t.kind == AssignTargetKind::TypedVar) {
            const TypeId annTy = t.varType ? ctx.resolveTypeAst(t.varType.get()) : kTypeInvalid;
            if (const auto *loc = ctx.findLocal(t.varName.as_ref())) {
                ctx.line(keel::format("{} = {};", loc->cppName, ctx.wrapShapeCheck(keel::format("keel::move({})", rhsTmps[i]).as_ref(), loc->type)));
            } else {
                const keel::String vc = ctx.sanitize(t.varName.as_ref());
                if (annTy != kTypeInvalid) {
                    ctx.line(keel::format("{} {} = {};", ctx.cppType(annTy), vc, ctx.wrapShapeCheck(keel::format("keel::move({})", rhsTmps[i]).as_ref(), annTy)));
                    ctx.pushLocal(t.varName.as_ref(), vc.as_ref(), annTy, false, false, false, true, ctx.scopeDepth);
                } else {
                    ctx.line(keel::format("auto {} = keel::move({});", vc, rhsTmps[i]));
                    ctx.pushLocal(t.varName.as_ref(), vc.as_ref(), kTypeAny, false, false, false, true, ctx.scopeDepth);
                }
            }
        } else if (t.lvalue) {
            ctx.line(keel::format("{} = keel::move({});", emitExpr(ctx, t.lvalue.get()), rhsTmps[i]));
        }
    }
}

void emitIndexedAssign(EmitCtx &ctx, const Expr *ix, const Expr *rhs) {
    const keel::usize nAx = ix->indices.size();
    bool needsSliceNd = (nAx >= 3u);
    for (keel::usize i = 0u; i < nAx; ++i) {
        const Expr *a = ix->indices[i].get();
        if (!a || a->kind == ExprKind::ColonAll || a->kind == ExprKind::Range || exprHasEnd(a)) {
            needsSliceNd = true;
            break;
        }
    }
    const keel::String rawBase = emitExpr(ctx, ix->lhs.get());
    const keel::String rhsStr = emitExpr(ctx, rhs);
    const TypeId baseTy = ctx.effectiveType(ix->lhs.get());
    const auto *bi = ctx.exprInfo(ix->lhs.get());
    const auto &bt = bi ? ctx.plan.prog->types.get(bi->type) : ctx.plan.prog->types.get(kTypeAny);
    const bool baseIsBox = (bt.kind == SemTypeKind::Box);
    const auto &effBt = baseIsBox ? ctx.plan.prog->types.get(bt.elemType) : bt;
    const keel::String base = baseIsBox ? keel::format("(*({}))", rawBase) : rawBase.clone();

    if (effBt.kind == SemTypeKind::List && nAx == 1u) {
        ctx.line(keel::format("{}.at1Mut({}) = {};", base, emitExpr(ctx, ix->indices[0].get()), rhsStr));
        return;
    }
    if (effBt.kind == SemTypeKind::Dict && nAx == 1u) {
        ctx.line(keel::format("{}.set({}, {});", base, emitExpr(ctx, ix->indices[0].get()), rhsStr));
        return;
    }
    if ((effBt.kind == SemTypeKind::Mat || ctx.isMatType(baseTy)) && !needsSliceNd) {
        if (nAx == 1u) {
            const Expr *idx0 = ix->indices[0].get();
            if (ctx.isBoolMatType(ctx.effectiveType(idx0))) {
                if (ctx.isMatType(ctx.effectiveType(rhs)))
                    ctx.line(keel::format("nk_rt::maskSetTensor({}, {}, {});", base, emitExpr(ctx, idx0), rhsStr));
                else {
                    const keel::String elCpp = (effBt.kind == SemTypeKind::Mat) ? ctx.cppType(effBt.elemType) : keel::String::from("keel::f64");
                    ctx.line(keel::format("nk_rt::maskSetScalar({}, {}, keel::as<{}>({}));", base, emitExpr(ctx, idx0), elCpp, rhsStr));
                }
                return;
            }
            ctx.line(keel::format("{}.at1Mut(keel::as<keel::f64>({})) = {};", base, emitExpr(ctx, idx0), rhsStr));
            return;
        }
        if (nAx == 2u) {
            ctx.line(keel::format("{}.at2Mut(keel::as<keel::f64>({}), keel::as<keel::f64>({})) = {};",
                                  base, emitExpr(ctx, ix->indices[0].get()), emitExpr(ctx, ix->indices[1].get()), rhsStr));
            return;
        }
    }
    if ((effBt.kind == SemTypeKind::Mat || ctx.isMatType(baseTy)) && needsSliceNd) {
        const keel::String bv = ctx.fresh("_sb");
        ctx.line("{"); ++ctx.indent; ctx.line(keel::format("auto &{} = {};", bv, base));
        keel::String axList;
        for (keel::usize i = 0u; i < nAx; ++i) {
            if (i > 0u) axList.append(", ");
            const Expr *a = ix->indices[i].get();
            if (!a || a->kind == ExprKind::ColonAll) axList.append("nk_rt::SliceAxis::colon()");
            else {
                ctx.endStack.push_back(EndCtx{bv.clone(), i, nAx});
                if (a->kind == ExprKind::Range) keel::format_into(axList, "nk_rt::SliceAxis::range({})", emitExpr(ctx, a));
                else keel::format_into(axList, "nk_rt::SliceAxis::scalarF64(keel::as<keel::f64>({}))", emitExpr(ctx, a));
                ctx.endStack.pop_back();
            }
        }
        ctx.line(keel::format("const nk_rt::SliceAxis _sa[] = {{{}}};", axList));
        if (ctx.isMatType(ctx.effectiveType(rhs)))
            ctx.line(keel::format("nk_rt::indexSetNdTensor({}, keel::ArrayRef<nk_rt::SliceAxis>(_sa, {}u), {});", bv, nAx, rhsStr));
        else {
            const keel::String elCpp = (effBt.kind == SemTypeKind::Mat) ? ctx.cppType(effBt.elemType) : keel::String::from("keel::f64");
            ctx.line(keel::format("nk_rt::indexSetNdScalar({}, keel::ArrayRef<nk_rt::SliceAxis>(_sa, {}u), keel::as<{}>({}));", bv, nAx, elCpp, rhsStr));
        }
        --ctx.indent; ctx.line("}"); return;
    }
    ctx.line(keel::format("{} = {};", emitExpr(ctx, ix), rhsStr));
}

} // namespace

bool blockHasDirectDefer(const Block &blk) noexcept {
    for (const auto &st : blk.stmts) {
        if (st && st->kind == StmtKind::Defer) return true;
    }
    return false;
}

void emitBlock(EmitCtx &ctx, const Block &blk, bool emitTrailingExpr, keel::StringRef trailingTarget) {
    const bool pushDefer = blockHasDirectDefer(blk);
    keel::String ds;
    if (pushDefer) {
        ds = ctx.fresh("_nk_defers");
        ctx.line(keel::format("nk_rt::DeferScope {};", ds));
        ctx.deferScopes.push_back(ds.clone());
        ctx.line("#if KEEL_HAS_EXCEPTIONS"); ctx.line("try {"); ctx.line("#endif"); ++ctx.indent;
    }
    for (keel::usize i = 0u; i < blk.stmts.size(); ++i) {
        const Stmt *s = blk.stmts[i].get();
        if (isLocalFnStmt(s)) {
            keel::usize end = i + 1u;
            while (end < blk.stmts.size() && isLocalFnStmt(blk.stmts[end].get())) ++end;
            emitLocalFnGroup(ctx, blk, i, end); i = end - 1u; continue;
        }
        emitStmt(ctx, s);
    }
    keel::String retTmp;
    if (emitTrailingExpr && blk.trailingExpr) {
        const keel::String ex = emitExpr(ctx, blk.trailingExpr.get());
        if (!trailingTarget.empty()) ctx.line(keel::format("{} = {};", trailingTarget, ex));
        else if (pushDefer) { retTmp = ctx.fresh("_tr"); ctx.line(keel::format("auto {} = {};", retTmp, ex)); }
        else ctx.line(keel::format("return {};", ex));
    }
    if (pushDefer) {
        --ctx.indent; ctx.line("#if KEEL_HAS_EXCEPTIONS");
        ctx.line(keel::format("}} catch (nk_rt::Error &_de) {{ {}.runUnwind(_de); throw _de; }}", ds));
        ctx.line(keel::format("catch (const keel::Exception &_ke) {{ nk_rt::Error _de(\"nk:runtime_error\", _ke.what()); {}.runUnwind(_de); throw _de; }}", ds));
        ctx.line("#endif"); ctx.line(keel::format("{}.runNormal();", ds));
        if (!retTmp.empty()) ctx.line(keel::format("return {};", retTmp));
        ctx.deferScopes.pop_back();
    }
}

void emitStmt(EmitCtx &ctx, const Stmt *st) {
    if (!st) return;
    switch (st->kind) {
    case StmtKind::Empty:
    case StmtKind::Use:
    case StmtKind::StructDef:
    case StmtKind::EnumDef:
    case StmtKind::TypeAlias:
    case StmtKind::FnDef:
        return;

    case StmtKind::PubConst:
    case StmtKind::VarDecl: {
        const TypeId annTy = st->typeAnn ? ctx.resolveTypeAst(st->typeAnn.get()) : kTypeInvalid;
        const auto *info = st->expr ? ctx.exprInfo(st->expr.get()) : nullptr;
        const TypeId ty = (annTy != kTypeInvalid) ? annTy : (info ? info->type : kTypeAny);
        const SymbolId *topSid = (ctx.inEntryScript && ctx.mod) ? ctx.mod->allTopSymbols.get(st->name.as_ref()) : nullptr;
        const bool isTopGlobal = topSid && (*topSid < ctx.mod->symbols.size())
            && (ctx.mod->symbols[*topSid].kind == SymbolKind::ModuleConst
                || ctx.mod->symbols[*topSid].kind == SymbolKind::ScriptVar);
        const keel::String vcpp = isTopGlobal ? ctx.globalCpp(ctx.mod->id, st->name.as_ref())
                                              : ctx.sanitize(st->name.as_ref());
        if (!isTopGlobal && st->expr && emitLocalBorrowDecl(ctx, st->name.as_ref(), ty, st->expr.get()))
            return;
        if (!isTopGlobal) {
            ctx.line(keel::format("{} {} {{}};", ctx.cppType(ty), vcpp));
            ctx.pushLocal(st->name.as_ref(), vcpp.as_ref(), ty, false, false, false, true, ctx.scopeDepth);
        }
        if (st->expr) {
            if (!tryEmitFusedAssign(ctx, vcpp.as_ref(), ty, st->expr.get())) {
                const keel::String rhs = ctx.wrapShapeCheck(emitExpr(ctx, st->expr.get(), ty).as_ref(), ty);
                ctx.line(keel::format("{} = {};", vcpp, rhs));
            }
        }
        return;
    }

    case StmtKind::Assign: {
        if (st->targets.size() > 1u || st->exprs.size() > 1u) {
            emitMultiAssign(ctx, st);
            return;
        }
        if (st->targets.empty() || st->exprs.empty()) return;
        const auto &t = st->targets[0];
        const Expr *rhs = st->exprs[0].get();
        if (t.kind == AssignTargetKind::Discard) {
            ctx.line(keel::format("keel::discard({});", emitExpr(ctx, rhs)));
            return;
        }
        if (t.kind == AssignTargetKind::TypedVar
            || (t.kind == AssignTargetKind::LValue && t.lvalue && t.lvalue->kind == ExprKind::Ident)) {
            const keel::StringRef vName = (t.kind == AssignTargetKind::TypedVar)
                ? t.varName.as_ref() : t.lvalue->strVal.as_ref();
            const TypeId annTy = (t.kind == AssignTargetKind::TypedVar && t.varType)
                ? ctx.resolveTypeAst(t.varType.get()) : kTypeInvalid;
            TypeId rTy = (annTy != kTypeInvalid) ? annTy : ctx.effectiveType(rhs);
            if ((rTy == kTypeInvalid || rTy == kTypeAny) && ctx.mod) {
                if (const SymbolId *sid = ctx.mod->allTopSymbols.get(vName)) {
                    if (*sid < ctx.mod->symbols.size() && ctx.mod->symbols[*sid].type != kTypeInvalid
                        && ctx.mod->symbols[*sid].type != kTypeAny)
                        rTy = ctx.mod->symbols[*sid].type;
                }
            }
            if (const auto *loc = ctx.findLocal(vName)) {
                if (!tryEmitFusedAssign(ctx, loc->cppName.as_ref(), loc->type, rhs)) {
                    const keel::String rv = ctx.wrapShapeCheck(emitExpr(ctx, rhs, loc->type).as_ref(), loc->type);
                    if (loc->type == kTypeStr) ctx.line(keel::format("{} = nk_rt::cloneVal({});", loc->cppName, rv));
                    else ctx.line(keel::format("{} = {};", loc->cppName, rv));
                }
            } else {
                const SymbolId *topSid = (ctx.inEntryScript && ctx.mod) ? ctx.mod->allTopSymbols.get(vName) : nullptr;
                const bool isTopGlobal = topSid && (*topSid < ctx.mod->symbols.size())
                    && (ctx.mod->symbols[*topSid].kind == SymbolKind::ModuleConst
                        || ctx.mod->symbols[*topSid].kind == SymbolKind::ScriptVar);
                if (isTopGlobal) {
                    const keel::String g = ctx.globalCpp(ctx.mod->id, vName);
                    const TypeId gTy = (annTy != kTypeInvalid) ? annTy
                        : (ctx.mod->symbols[*topSid].type != kTypeInvalid ? ctx.mod->symbols[*topSid].type : rTy);
                    if (!tryEmitFusedAssign(ctx, g.as_ref(), gTy, rhs)) {
                        const keel::String rv = ctx.wrapShapeCheck(emitExpr(ctx, rhs, gTy).as_ref(), gTy);
                        ctx.line(keel::format("{} = {};", g, rv));
                    }
                } else if (!emitLocalBorrowDecl(ctx, vName, rTy, rhs)) {
                    const keel::String vc = ctx.sanitize(vName);
                    ctx.line(keel::format("{} {} {{}};", ctx.cppType(rTy), vc));
                    if (!tryEmitFusedAssign(ctx, vc.as_ref(), rTy, rhs)) {
                        const keel::String rv = ctx.wrapShapeCheck(emitExpr(ctx, rhs, rTy).as_ref(), rTy);
                        ctx.line(keel::format("{} = {};", vc, rv));
                    }
                    ctx.pushLocal(vName, vc.as_ref(), rTy, false, false, false, true, ctx.scopeDepth);
                }
            }
            return;
        }
        if (t.lvalue) {
            if (t.lvalue->kind == ExprKind::Index) {
                emitIndexedAssign(ctx, t.lvalue.get(), rhs);
                return;
            }
            const auto *lvi = ctx.exprInfo(t.lvalue.get());
            const TypeId lvTy = lvi ? lvi->type : kTypeInvalid;
            const keel::String lv = emitExpr(ctx, t.lvalue.get());
            ctx.line(keel::format("{} = {};", lv, ctx.wrapShapeCheck(emitExpr(ctx, rhs).as_ref(), lvTy)));
        }
        return;
    }

    case StmtKind::CompoundAssign: {
        if (!st->expr || !st->iterExpr) return;
        const TypeId lTy = ctx.effectiveType(st->expr.get());
        const TypeId rTy = ctx.effectiveType(st->iterExpr.get());
        const keel::String lv = emitExpr(ctx, st->expr.get());
        const keel::String rv = emitExpr(ctx, st->iterExpr.get());
        if (ctx.isMatType(lTy) || ctx.isMatType(rTy)) {
            keel::String res;
            switch (st->compoundOp) {
            case CompoundOp::AddEq:     res = keel::format("rt::add({}, {})", lv, rv); break;
            case CompoundOp::SubEq:     res = keel::format("rt::sub({}, {})", lv, rv); break;
            case CompoundOp::MulEq:     res = keel::format("rt::matMul({}, {})", lv, rv); break;
            case CompoundOp::DivEq:     res = keel::format("rt::mrdiv({}, {})", lv, rv); break;
            case CompoundOp::ElemMulEq: res = keel::format("rt::ewMul({}, {})", lv, rv); break;
            case CompoundOp::ElemDivEq: res = keel::format("rt::ewDiv({}, {})", lv, rv); break;
            case CompoundOp::ElemPowEq: res = keel::format("rt::ewPow({}, {})", lv, rv); break;
            case CompoundOp::AndEq:     res = keel::format("rt::ewAnd({}, {})", lv, rv); break;
            case CompoundOp::OrEq:      res = keel::format("rt::ewOr({}, {})", lv, rv); break;
            }
            ctx.line(keel::format("{} = {};", lv, ctx.wrapShapeCheck(res.as_ref(), lTy)));
            return;
        }
        switch (st->compoundOp) {
        case CompoundOp::AddEq:     ctx.line(keel::format("{} += {};", lv, rv)); break;
        case CompoundOp::SubEq:     ctx.line(keel::format("{} -= {};", lv, rv)); break;
        case CompoundOp::MulEq:
        case CompoundOp::ElemMulEq: ctx.line(keel::format("{} *= {};", lv, rv)); break;
        case CompoundOp::DivEq:
        case CompoundOp::ElemDivEq: ctx.line(keel::format("{} /= {};", lv, rv)); break;
        case CompoundOp::ElemPowEq:
            ctx.line(keel::format("{} = keel::as<{}>(keel::pow(keel::as<keel::f64>({}), keel::as<keel::f64>({})));",
                                  lv, ctx.cppType(lTy), lv, rv));
            break;
        case CompoundOp::AndEq:     ctx.line(keel::format("{} &= {};", lv, rv)); break;
        case CompoundOp::OrEq:      ctx.line(keel::format("{} |= {};", lv, rv)); break;
        }
        return;
    }

    case StmtKind::If: {
        for (keel::usize i = 0u; i < st->ifBranches.size(); ++i) {
            const auto &br = st->ifBranches[i];
            ctx.line(keel::format("{}if ({}) {{", i == 0u ? "" : "else ", emitExpr(ctx, br.cond.get(), kTypeBool)));
            ++ctx.indent;
            ++ctx.scopeDepth;
            emitBlock(ctx, br.body);
            --ctx.scopeDepth;
            while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
            --ctx.indent;
            ctx.line("}");
        }
        if (!st->elseBlock.stmts.empty()) {
            ctx.line("else {");
            ++ctx.indent;
            ++ctx.scopeDepth;
            emitBlock(ctx, st->elseBlock);
            --ctx.scopeDepth;
            while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
            --ctx.indent;
            ctx.line("}");
        }
        return;
    }

    case StmtKind::Match: {
        const keel::String sv = ctx.fresh("_ms");
        const auto *si = ctx.exprInfo(st->expr.get());
        const TypeId sTy = si ? si->type : kTypeAny;
        ctx.line(keel::format("{{ const auto {} = {};", sv, emitExpr(ctx, st->expr.get())));
        ++ctx.indent;
        for (keel::usize i = 0u; i < st->matchArms.size(); ++i) {
            const auto &arm = st->matchArms[i];
            if (i > 0u && !arm.isWildcard) ctx.line("else");
            emitMatchArmCond(ctx, arm, sv.as_ref(), sTy);
            ++ctx.indent;
            ++ctx.scopeDepth;
            emitBlock(ctx, arm.body);
            --ctx.scopeDepth;
            while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
            --ctx.indent;
            ctx.line("}");
        }
        --ctx.indent;
        ctx.line("}");
        return;
    }

    case StmtKind::For: {
        if (tryEmitZeroAllocFor(ctx, st)) return;
        const auto *itInfo = ctx.exprInfo(st->iterExpr.get());
        if (itInfo && itInfo->type < ctx.plan.prog->types.typeCount()
            && ctx.plan.prog->types.get(itInfo->type).kind == SemTypeKind::ExtHandle
            && ctx.plan.prog->types.get(itInfo->type).handleTag == "task.Channel") {
            const auto &ct = ctx.plan.prog->types.get(itInfo->type);
            const TypeId elTy = ct.typeArgs.empty() ? kTypeF64 : ct.typeArgs[0];
            const keel::String ch = ctx.fresh("_ch");
            const keel::String idx = ctx.fresh("_ci");
            const keel::String opt = ctx.fresh("_cm");
            ctx.line(keel::format("{{ auto {} = {}; keel::i64 {} = 0LL;", ch, emitExpr(ctx, st->iterExpr.get()), idx));
            ctx.line(keel::format("while (auto {} = {}.recv()) {{ ++{};", opt, ch, idx));
            ++ctx.indent;
            ++ctx.scopeDepth;
            const keel::StringRef valNm = st->var2.empty() ? st->name.as_ref() : st->var2.as_ref();
            if (!st->var2.empty() && st->name != "_") {
                const keel::String kc = ctx.sanitize(st->name.as_ref());
                ctx.line(keel::format("const keel::i64 {} = {};", kc, idx));
                ctx.pushLocal(st->name.as_ref(), kc.as_ref(), kTypeI64, false, false, false, false, ctx.scopeDepth);
            }
            if (valNm != "_") {
                const keel::String vc = ctx.sanitize(valNm);
                ctx.line(keel::format("auto {} = nk_rt::cloneVal(*{});", vc, opt));
                ctx.pushLocal(valNm, vc.as_ref(), elTy, false, false, false, false, ctx.scopeDepth);
            }
            const keel::usize prevLD = ctx.loopDeferBase;
            ctx.loopDeferBase = ctx.deferScopes.size();
            emitBlock(ctx, st->block);
            ctx.loopDeferBase = prevLD;
            --ctx.scopeDepth;
            while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
            --ctx.indent;
            ctx.line("}}");
            return;
        }
        const keel::String src = ctx.fresh("_fv");
        const keel::String idx = ctx.fresh("_fi");
        ctx.line(keel::format("{{ const auto &{} = {};", src, emitExpr(ctx, st->iterExpr.get())));
        ctx.line(keel::format("for (keel::usize {} = 0u; {} < {}.size(); ++{}) {{", idx, idx, src, idx));
        ++ctx.indent;
        const keel::StringRef valNm = st->var2.empty() ? st->name.as_ref() : st->var2.as_ref();
        if (!st->var2.empty() && st->name != "_") {
            const keel::String kc = ctx.sanitize(st->name.as_ref());
            ctx.line(keel::format("const keel::i64 {} = keel::as<keel::i64>({} + 1u);", kc, idx));
            ctx.pushLocal(st->name.as_ref(), kc.as_ref(), kTypeI64, false, false, false, false, ctx.scopeDepth + 1u);
        }
        if (valNm != "_") {
            const keel::String vc = ctx.sanitize(valNm);
            ctx.line(keel::format("const auto &{} = {}[{}];", vc, src, idx));
            ctx.pushLocal(valNm, vc.as_ref(), kTypeAny, false, false, false, false, ctx.scopeDepth + 1u);
        }
        ++ctx.scopeDepth;
        const keel::usize prevLD = ctx.loopDeferBase;
        ctx.loopDeferBase = ctx.deferScopes.size();
        emitBlock(ctx, st->block);
        ctx.loopDeferBase = prevLD;
        --ctx.scopeDepth;
        while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
        --ctx.indent;
        ctx.line("}}");
        return;
    }

    case StmtKind::While: {
        ctx.line(keel::format("while ({}) {{", emitExpr(ctx, st->expr.get(), kTypeBool)));
        ++ctx.indent;
        ++ctx.scopeDepth;
        const keel::usize prevLD = ctx.loopDeferBase;
        ctx.loopDeferBase = ctx.deferScopes.size();
        emitBlock(ctx, st->block);
        ctx.loopDeferBase = prevLD;
        --ctx.scopeDepth;
        while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
        --ctx.indent;
        ctx.line("}");
        return;
    }

    case StmtKind::Try: {
        ctx.line("try {");
        ++ctx.indent;
        ++ctx.scopeDepth;
        emitBlock(ctx, st->block);
        --ctx.scopeDepth;
        while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
        --ctx.indent;
        ctx.line("} catch (const nk_rt::Error &_nk_err) {");
        ++ctx.indent;
        if (ctx.plan.usesTask) ctx.line("if (nk_rt::shouldPierceCatch(_nk_err)) throw;");
        ++ctx.scopeDepth;
        if (!st->catchVar.empty() && st->catchVar != "_") {
            const keel::String cv = ctx.sanitize(st->catchVar.as_ref());
            ctx.line(keel::format("const nk_rt::Error &{} = _nk_err;", cv));
            ctx.pushLocal(st->catchVar.as_ref(), cv.as_ref(), kTypeErrorStruct, false, false, false, false, ctx.scopeDepth);
        } else {
            ctx.line("keel::unused(_nk_err);");
        }
        emitBlock(ctx, st->elseBlock);
        --ctx.scopeDepth;
        while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
        --ctx.indent;
        ctx.line("} catch (const keel::Exception &_kex) {");
        ++ctx.indent;
        ++ctx.scopeDepth;
        if (!st->catchVar.empty() && st->catchVar != "_") {
            const keel::String cv = ctx.sanitize(st->catchVar.as_ref());
            ctx.line(keel::format("const nk_rt::Error {} (\"nk:runtime\", _kex.what());", cv));
            ctx.pushLocal(st->catchVar.as_ref(), cv.as_ref(), kTypeErrorStruct, false, false, false, false, ctx.scopeDepth);
        } else {
            ctx.line("keel::unused(_kex);");
        }
        emitBlock(ctx, st->elseBlock);
        --ctx.scopeDepth;
        while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
        --ctx.indent;
        ctx.line("}");
        return;
    }

    case StmtKind::Defer: {
        const keel::StringRef ds = ctx.deferScopes.empty() ? keel::StringRef("_nk_defers") : ctx.deferScopes.back().as_ref();
        ctx.line(keel::format("{}.push([&]() {{", ds));
        ++ctx.indent;
        const bool prev = ctx.inDefer;
        ctx.inDefer = true;
        if (st->isBlock) emitBlock(ctx, st->block);
        else if (st->expr) ctx.line(keel::format("{};", emitExpr(ctx, st->expr.get())));
        ctx.inDefer = prev;
        --ctx.indent;
        ctx.line("});");
        return;
    }

    case StmtKind::Return: {
        if (st->exprs.empty()) {
            emitDeferCleanupRange(ctx, 0u);
            ctx.line("return;");
        } else if (st->exprs.size() == 1u) {
            const TypeId rTy = ctx.curRetTypes.empty() ? kTypeInvalid : ctx.curRetTypes[0];
            const keel::String ex = ctx.wrapShapeCheck(emitExpr(ctx, st->exprs[0].get(), rTy).as_ref(), rTy);
            if (ctx.deferScopes.empty()) ctx.line(keel::format("return {};", ex));
            else { const keel::String rt = ctx.fresh("_rv"); ctx.line(keel::format("auto {} = {};", rt, ex)); emitDeferCleanupRange(ctx, 0u); ctx.line(keel::format("return {};", rt)); }
        } else {
            keel::String vals;
            for (keel::usize i = 0u; i < st->exprs.size(); ++i) {
                if (i > 0u) vals.append(", ");
                const TypeId rTy = (i < ctx.curRetTypes.size()) ? ctx.curRetTypes[i] : kTypeInvalid;
                vals.append(ctx.wrapShapeCheck(emitExpr(ctx, st->exprs[i].get(), rTy).as_ref(), rTy).as_ref());
            }
            if (ctx.deferScopes.empty()) ctx.line(keel::format("return {}{{{}}};", ctx.curRetStructName, vals));
            else { const keel::String rt = ctx.fresh("_rv"); ctx.line(keel::format("auto {} = {}{{{}}};", rt, ctx.curRetStructName, vals)); emitDeferCleanupRange(ctx, 0u); ctx.line(keel::format("return {};", rt)); }
        }
        return;
    }

    case StmtKind::Break:    emitDeferCleanupRange(ctx, ctx.loopDeferBase); ctx.line("break;"); return;
    case StmtKind::Continue: emitDeferCleanupRange(ctx, ctx.loopDeferBase); ctx.line("continue;"); return;

    case StmtKind::CallWithBlock: {
        if (st->expr && st->expr->kind == ExprKind::Call && st->expr->lhs
            && st->expr->lhs->kind == ExprKind::FieldAccess
            && st->expr->lhs->lhs && st->expr->lhs->lhs->kind == ExprKind::Ident
            && st->expr->lhs->lhs->strVal == "ui") {
            keel::String out;
            if (emitUiCall(ctx, st->expr->lhs->strVal.as_ref(), st->expr.get(), &st->block, out)) {
                ctx.line(keel::format("{};", out));
                return;
            }
        }
        if (st->expr) ctx.line(keel::format("{};", emitExpr(ctx, st->expr.get())));
        return;
    }

    case StmtKind::Expr:
    case StmtKind::DeclOrRange:
    case StmtKind::AssignOrAlias: {
        if (st->expr) {
            const keel::String ex = emitExpr(ctx, st->expr.get());
            if (!ex.empty()) ctx.line(keel::format("{};", ex));
        }
        return;
    }
    }
}

} // namespace numkit::nk_lang::codegen
