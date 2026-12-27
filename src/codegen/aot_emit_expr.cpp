// src/codegen/aot_emit_expr.cpp — Core expressions, literals, binary/unary, closures, if/match/try.

#include "aot_internal.hpp"

#include <keel/format.h>

namespace numkit::nk_lang::codegen {

namespace {

keel::String emitBinaryExpr(EmitCtx &ctx, const Expr *e) {
    keel::String l = emitExpr(ctx, e->lhs.get());
    keel::String r = emitExpr(ctx, e->rhs.get());
    const auto *li = ctx.exprInfo(e->lhs.get());
    const auto *ri = ctx.exprInfo(e->rhs.get());
    const TypeId lt = ctx.effectiveType(e->lhs.get());
    const TypeId rt = ctx.effectiveType(e->rhs.get());
    const auto &types = ctx.plan.prog->types;
    const bool lRange = (li && types.get(li->type).kind == SemTypeKind::Range) || (e->lhs && e->lhs->kind == ExprKind::Range);
    const bool rRange = (ri && types.get(ri->type).kind == SemTypeKind::Range) || (e->rhs && e->rhs->kind == ExprKind::Range);
    if (lRange) l = keel::format("nk_rt::rangeToTensor<keel::f64>({})", l);
    if (rRange) r = keel::format("nk_rt::rangeToTensor<keel::f64>({})", r);
    const bool lMat = lRange || ctx.isMatType(lt);
    const bool rMat = rRange || ctx.isMatType(rt);
    const bool lStr = li && types.get(li->type).kind == SemTypeKind::Str;

    if (lStr && e->binaryOp == BinaryOp::Add)
        return keel::format("nk_rt::strConcat({}, {})", l, r);

    if (lMat || rMat) {
        switch (e->binaryOp) {
        case BinaryOp::Add:     return keel::format("rt::add({}, {})", l, r);
        case BinaryOp::Sub:     return keel::format("rt::sub({}, {})", l, r);
        case BinaryOp::Mul:     return keel::format("rt::matMul({}, {})", l, r);
        case BinaryOp::ElemMul: return keel::format("rt::ewMul({}, {})", l, r);
        case BinaryOp::Div:     return keel::format("rt::mrdiv({}, {})", l, r);
        case BinaryOp::ElemDiv: return keel::format("rt::ewDiv({}, {})", l, r);
        case BinaryOp::LeftDiv: return keel::format("rt::mldiv({}, {})", l, r);
        case BinaryOp::ElemPow: return keel::format("rt::ewPow({}, {})", l, r);
        case BinaryOp::Pow:     return keel::format("rt::mpow({}, {})", l, r);
        case BinaryOp::Eq:      return keel::format("rt::cmpEq({}, {})", l, r);
        case BinaryOp::Ne:      return keel::format("rt::cmpNe({}, {})", l, r);
        case BinaryOp::Lt:      return keel::format("rt::cmpLt({}, {})", l, r);
        case BinaryOp::Le:      return keel::format("rt::cmpLe({}, {})", l, r);
        case BinaryOp::Gt:      return keel::format("rt::cmpGt({}, {})", l, r);
        case BinaryOp::Ge:      return keel::format("rt::cmpGe({}, {})", l, r);
        case BinaryOp::ElemAnd: return keel::format("rt::ewAnd({}, {})", l, r);
        case BinaryOp::ElemOr:  return keel::format("rt::ewOr({}, {})", l, r);
        default: break;
        }
    }

    switch (e->binaryOp) {
    case BinaryOp::Add:     return keel::format("(({}) + ({}))", l, r);
    case BinaryOp::Sub:     return keel::format("(({}) - ({}))", l, r);
    case BinaryOp::Mul:
    case BinaryOp::ElemMul: return keel::format("(({}) * ({}))", l, r);
    case BinaryOp::Div:
    case BinaryOp::ElemDiv: return keel::format("(keel::as<keel::f64>({}) / keel::as<keel::f64>({}))", l, r);
    case BinaryOp::LeftDiv: return keel::format("(keel::as<keel::f64>({}) / keel::as<keel::f64>({}))", r, l);
    case BinaryOp::Pow:
    case BinaryOp::ElemPow: return keel::format("keel::pow(keel::as<keel::f64>({}), keel::as<keel::f64>({}))", l, r);
    case BinaryOp::Eq:      return keel::format("(({}) == ({}))", l, r);
    case BinaryOp::Ne:      return keel::format("(({}) != ({}))", l, r);
    case BinaryOp::Lt:      return keel::format("(({}) < ({}))", l, r);
    case BinaryOp::Le:      return keel::format("(({}) <= ({}))", l, r);
    case BinaryOp::Gt:      return keel::format("(({}) > ({}))", l, r);
    case BinaryOp::Ge:      return keel::format("(({}) >= ({}))", l, r);
    case BinaryOp::ElemAnd: return keel::format("((({}) != 0) && (({}) != 0))", l, r);
    case BinaryOp::ElemOr:  return keel::format("((({}) != 0) || (({}) != 0))", l, r);
    case BinaryOp::ShortAnd:return keel::format("(({}) && ({}))", l, r);
    case BinaryOp::ShortOr: return keel::format("(({}) || ({}))", l, r);
    }
    return keel::format("(({}) + ({}))", l, r);
}

keel::String emitMatLit(EmitCtx &ctx, const Expr *e) {
    const auto *info = ctx.exprInfo(e);
    const TypeId ty = info ? info->type : kTypeInvalid;
    TypeId elemTy = kTypeF64;
    if (ty != kTypeInvalid && ty < ctx.plan.prog->types.typeCount()
        && ctx.plan.prog->types.get(ty).kind == SemTypeKind::Mat) {
        const TypeId et = ctx.plan.prog->types.get(ty).elemType;
        if (et != kTypeInvalid && et != kTypeAny) elemTy = et;
    }
    const keel::String el = ctx.cppType(elemTy);
    const bool castScalar = ctx.plan.prog->types.isNumeric(elemTy) || elemTy == kTypeBool;
    const keel::usize rows = e->matRows.size();
    const keel::usize cols = (rows > 0u) ? e->matRows[0].elems.size() : 0u;
    if (rows == 0u || cols == 0u)
        return keel::format("[&]() {{ const keel::usize _sh[2] = {{0u, 0u}}; return nk_rt::zeros<{}>(keel::ArrayRef<keel::usize>(_sh, 2u)); }}()", el);
    keel::String vals;
    for (const auto &row : e->matRows) {
        for (const auto &elE : row.elems) {
            if (!vals.empty()) vals.append(", ");
            const keel::String ev = emitExpr(ctx, elE.get());
            if (castScalar) keel::format_into(vals, "keel::as<{}>({})", el, ev);
            else vals.append(ev.as_ref());
        }
    }
    return keel::format("[&]() {{ const {} _ml[] = {{{}}}; return nk_rt::fromRowMajor<{}>({}u, {}u, keel::ArrayRef<{}>(_ml, {}u)); }}()",
                        el, vals, el, rows, cols, el, rows * cols);
}

static void collectUsedIdentsExpr(const Expr *e, keel::HashSet<keel::String> &used);
static void collectUsedIdentsBlock(const Block &blk, keel::HashSet<keel::String> &used);

static void collectUsedIdentsStmt(const Stmt *s, keel::HashSet<keel::String> &used) {
    if (!s) return;
    collectUsedIdentsExpr(s->expr.get(), used);
    collectUsedIdentsExpr(s->iterExpr.get(), used);
    for (const auto &ex : s->exprs) collectUsedIdentsExpr(ex.get(), used);
    for (const auto &t : s->targets) collectUsedIdentsExpr(t.lvalue.get(), used);
    for (const auto &br : s->ifBranches) {
        collectUsedIdentsExpr(br.cond.get(), used);
        collectUsedIdentsBlock(br.body, used);
    }
    for (const auto &arm : s->matchArms) collectUsedIdentsBlock(arm.body, used);
    collectUsedIdentsBlock(s->block, used);
    collectUsedIdentsBlock(s->elseBlock, used);
}

static void collectUsedIdentsBlock(const Block &blk, keel::HashSet<keel::String> &used) {
    for (const auto &st : blk.stmts) collectUsedIdentsStmt(st.get(), used);
    collectUsedIdentsExpr(blk.trailingExpr.get(), used);
}

static void collectUsedIdentsExpr(const Expr *e, keel::HashSet<keel::String> &used) {
    if (!e) return;
    if (e->kind == ExprKind::Ident && !e->strVal.empty()) used.insert(e->strVal.clone());
    collectUsedIdentsExpr(e->lhs.get(), used);
    collectUsedIdentsExpr(e->mid.get(), used);
    collectUsedIdentsExpr(e->rhs.get(), used);
    for (const auto &row : e->argRows) for (const auto &a : row.args) collectUsedIdentsExpr(a.value.get(), used);
    for (const auto &sf : e->structFields) collectUsedIdentsExpr(sf.value.get(), used);
    for (const auto &ix : e->indices) collectUsedIdentsExpr(ix.get(), used);
    for (const auto &mr : e->matRows) for (const auto &el : mr.elems) collectUsedIdentsExpr(el.get(), used);
    for (const auto &br : e->ifBranches) {
        collectUsedIdentsExpr(br.cond.get(), used);
        collectUsedIdentsBlock(br.body, used);
    }
    collectUsedIdentsBlock(e->elseBody, used);
    for (const auto &arm : e->matchArms) collectUsedIdentsBlock(arm.body, used);
    collectUsedIdentsBlock(e->body, used);
}

keel::String emitFnLitExpr(EmitCtx &ctx, const Expr *e) {
    const auto *info = ctx.exprInfo(e);
    const SemType *ft = (info && ctx.plan.prog->types.get(info->type).kind == SemTypeKind::Fn)
        ? &ctx.plan.prog->types.get(info->type) : nullptr;
    keel::String ret = keel::String::from("void");
    keel::Array<TypeId> retTys;
    if (ft) {
        for (TypeId rt : ft->returnTypes) retTys.push_back(rt);
        if (ft->returnTypes.size() == 1u) ret = ctx.cppType(ft->returnTypes[0]);
        else if (ft->returnTypes.size() >= 2u) ret = ctx.multiRetStructName(ft->returnTypes.as_ref());
    }
    if (retTys.empty() && !e->returnTypes.empty()) {
        for (const auto &rtAst : e->returnTypes) {
            const TypeId rt = ctx.resolveTypeAst(rtAst.get());
            if (rt != kTypeInvalid) retTys.push_back(rt);
        }
        if (retTys.size() == 1u) ret = ctx.cppType(retTys[0]);
        else if (retTys.size() >= 2u) ret = ctx.multiRetStructName(retTys.as_ref());
    }
    keel::String ps;
    keel::HashSet<keel::String> paramNames;
    for (keel::usize i = 0u; i < e->params.size(); ++i) {
        if (i > 0u) ps.append(", ");
        paramNames.insert(e->params[i].name.clone());
        const keel::String pName = ctx.sanitize(e->params[i].name.as_ref());
        if (ft && i < ft->fnParams.size()) {
            keel::format_into(ps, "{} {}", ctx.cppType(ft->fnParams[i].type), pName);
        } else if (e->params[i].type) {
            const TypeId pt = ctx.resolveTypeAst(e->params[i].type.get());
            keel::format_into(ps, "{} {}", ctx.cppType(pt), pName);
        } else {
            keel::format_into(ps, "auto {}", pName);
        }
    }
    keel::HashSet<keel::String> used;
    collectUsedIdentsBlock(e->body, used);
    keel::String caps;
    keel::HashSet<keel::String> seenCaps;
    for (const auto &lb : ctx.locals) {
        if (lb.name.empty() || paramNames.contains(lb.name.as_ref()) || !used.contains(lb.name.as_ref()))
            continue;
        if (!seenCaps.insert(lb.cppName.clone())) continue;
        if (!caps.empty()) caps.append(", ");
        if (lb.isRef) {
            keel::format_into(caps, "&{}", lb.cppName);
        } else if (ctx.plan.usesTask && lb.type != kTypeInvalid
                   && lb.type < ctx.plan.prog->types.typeCount()
                   && ctx.plan.prog->types.isSendable(lb.type)) {
            keel::format_into(caps, "{} = nk_rt::detachForSend({})", lb.cppName, lb.cppName);
        } else {
            keel::format_into(caps, "{} = nk_rt::cloneVal({})", lb.cppName, lb.cppName);
        }
    }
    keel::String lam = keel::format("[{}]({}) -> {} {{\n", caps, ps, ret);
    EmitCtx sub = ctx.forkSubCtx();
    sub.out.clear();
    sub.deferScopes.clear();
    sub.loopDeferBase = 0u;
    sub.indent = 1u;
    sub.curRetTypes = retTys.clone();
    sub.curRetStructName = (retTys.size() >= 2u) ? ret.clone() : keel::String{};
    for (keel::usize i = 0u; i < e->params.size(); ++i) {
        TypeId pt = (ft && i < ft->fnParams.size()) ? ft->fnParams[i].type : kTypeAny;
        sub.pushLocal(e->params[i].name.as_ref(), ctx.sanitize(e->params[i].name.as_ref()).as_ref(),
                      pt, false, false, false, true, sub.scopeDepth);
    }
    emitBlock(sub, e->body, e->body.trailingExpr != nullptr);
    ctx.tmpSeq = sub.tmpSeq;
    lam.append(sub.out.as_ref());
    lam.append("}");
    return lam;
}

} // namespace

keel::String emitExpr(EmitCtx &ctx, const Expr *e, TypeId expected) {
    keel::unused(expected);
    if (!e) return {};
    const auto *info = ctx.exprInfo(e);
    switch (e->kind) {
    case ExprKind::IntLit:
        if (info && info->type == kTypeU64) return keel::format("{}ULL", e->intBits);
        if (info && info->type == kTypeU32) return keel::format("{}u", keel::as<keel::u32>(e->intBits));
        if (info && info->type == kTypeU8)  return keel::format("keel::u8{{{}u}}", keel::as<keel::u8>(e->intBits));
        if (info && info->type == kTypeI32) return keel::format("keel::i32{{{}}}", keel::as<keel::i32>(e->intBits));
        return keel::format("keel::i64{{{}LL}}", keel::as<keel::i64>(e->intBits));
    case ExprKind::FloatLit:
        if (info && info->type == kTypeF32) return keel::format("{:.9g}f", e->floatVal);
        return keel::format("{:.17g}", e->floatVal);
    case ExprKind::ImagLit:
        return keel::format("rt::c128(0.0, {:.17g})", e->floatVal);
    case ExprKind::StringLit:
        return keel::format("keel::String::from({})", escapeStr(e->strVal.as_ref()));
    case ExprKind::BoolLit:
        return keel::String::from(e->boolVal ? "true" : "false");
    case ExprKind::NoneLit:
        return keel::String::from("keel::kNullOpt");
    case ExprKind::EndSentinel:
        if (!ctx.endStack.empty()) {
            const auto &ec = ctx.endStack.back();
            return keel::format("nk_rt::endLen({}, {}u, {}u)", ec.baseExpr, ec.axis0, ec.totalAxes);
        }
        return keel::String::from("keel::i64{0LL}");
    case ExprKind::Ident: {
        if (e->strVal == "pi")  return keel::String::from("keel::kPi");
        if (e->strVal == "inf") return keel::String::from("keel::kInf");
        if (e->strVal == "nan") return keel::String::from("keel::kNaN");
        if (const auto *loc = ctx.findLocal(e->strVal.as_ref())) return loc->cppName.clone();
        if (ctx.mod) {
            if (const SymbolId *sid = ctx.mod->allTopSymbols.get(e->strVal.as_ref())) {
                const Symbol &sym = ctx.mod->symbols[*sid];
                if (sym.kind == SymbolKind::ModuleConst || sym.kind == SymbolKind::ScriptVar)
                    return ctx.globalCpp(ctx.mod->id, sym.name.as_ref());
            }
        }
        return ctx.sanitize(e->strVal.as_ref());
    }
    case ExprKind::ShortEnumLit:
        if (info && ctx.plan.prog->types.get(info->type).kind == SemTypeKind::Enum)
            return keel::format("{}::{}", ctx.cppType(info->type), sanitizeIdent(e->strVal.as_ref()));
        return sanitizeIdent(e->strVal.as_ref());
    case ExprKind::Unary: {
        const keel::String sub = emitExpr(ctx, e->lhs.get());
        switch (e->unaryOp) {
        case UnaryOp::Neg: return keel::format("(-({}))", sub);
        case UnaryOp::Pos: return keel::format("(+({}))", sub);
        case UnaryOp::Not: return keel::format("(!({}))", sub);
        case UnaryOp::Borrow: return sub.clone();
        case UnaryOp::Deref: {
            bool lhsIsRef = false;
            if (e->lhs && e->lhs->kind == ExprKind::Ident) {
                if (const auto *loc = ctx.findLocal(e->lhs->strVal.as_ref()); loc && loc->isRef)
                    lhsIsRef = true;
            }
            if (const auto *li = ctx.exprInfo(e->lhs.get());
                li && li->type < ctx.plan.prog->types.typeCount()
                && ctx.plan.prog->types.get(li->type).kind == SemTypeKind::Ref) {
                lhsIsRef = true;
            }
            return lhsIsRef ? sub.clone() : keel::format("(*({}))", sub);
        }
        case UnaryOp::TransposeConj: return keel::format("rt::ctranspose({})", sub);
        case UnaryOp::TransposeNonConj: return keel::format("rt::transpose({})", sub);
        }
        return sub.clone();
    }
    case ExprKind::Binary: return emitBinaryExpr(ctx, e);
    case ExprKind::Range: {
        const TypeId elTy = (info && ctx.plan.prog->types.get(info->type).kind == SemTypeKind::Range)
            ? ctx.plan.prog->types.get(info->type).elemType : kTypeI64;
        const keel::String ec = cppScalar(elTy);
        return keel::format("nk_rt::Range<{}>{{{}, {}, {}}}", ec,
                            emitExpr(ctx, e->lhs.get()),
                            e->mid ? emitExpr(ctx, e->mid.get()) : keel::String::from(elTy == kTypeF64 ? "1.0" : "1"),
                            emitExpr(ctx, e->rhs.get()));
    }
    case ExprKind::MatLit: return emitMatLit(ctx, e);
    case ExprKind::Index:  return emitIndexExpr(ctx, e);
    case ExprKind::FieldAccess: {
        if (e->lhs && e->lhs->kind == ExprKind::Ident && e->strVal == "null") {
            if (e->lhs->strVal == "ffi") return keel::String::from("nk_rt::kFfiNull");
            if (ctx.mod) {
                if (const SymbolId *sid = ctx.mod->allTopSymbols.get(e->lhs->strVal.as_ref())) {
                    const Symbol &sym = ctx.mod->symbols[*sid];
                    if (sym.kind == SymbolKind::ModuleImport && sym.targetModuleId < ctx.plan.prog->modules.size()) {
                        const auto &dep = ctx.plan.prog->modules[sym.targetModuleId];
                        if (dep.kind == ModuleKind::StdBuiltin && dep.canonicalPath == "ffi")
                            return keel::String::from("nk_rt::kFfiNull");
                    }
                }
            }
        }
        const keel::String base = emitExpr(ctx, e->lhs.get());
        const auto *bi = ctx.exprInfo(e->lhs.get());
        TypeId declBaseTy = bi ? bi->type : kTypeInvalid;
        if (e->lhs && e->lhs->kind == ExprKind::Ident) {
            if (const auto *loc = ctx.findLocal(e->lhs->strVal.as_ref())) {
                if (loc->type != kTypeInvalid) declBaseTy = loc->type;
            } else if (ctx.mod) {
                if (const SymbolId *sid = ctx.mod->allTopSymbols.get(e->lhs->strVal.as_ref());
                    sid && *sid < ctx.mod->symbols.size()) {
                    const Symbol &sym = ctx.mod->symbols[*sid];
                    if (sym.kind == SymbolKind::ModuleConst || sym.kind == SymbolKind::ScriptVar)
                        declBaseTy = sym.type;
                }
            }
        }
        if (bi && ctx.plan.prog->types.get(bi->type).kind == SemTypeKind::Enum)
            return keel::format("{}::{}", ctx.cppType(bi->type), sanitizeIdent(e->strVal.as_ref()));
        if (declBaseTy != kTypeInvalid && declBaseTy < ctx.plan.prog->types.typeCount()
            && ctx.plan.prog->types.get(declBaseTy).kind == SemTypeKind::Box)
            return keel::format("({})->{}", base, sanitizeIdent(e->strVal.as_ref()));
        if (declBaseTy != kTypeInvalid && declBaseTy < ctx.plan.prog->types.typeCount()
            && ctx.plan.prog->types.get(declBaseTy).kind == SemTypeKind::Opt)
            return keel::format("({}).value().{}", base, sanitizeIdent(e->strVal.as_ref()));
        return keel::format("({}).{}", base, sanitizeIdent(e->strVal.as_ref()));
    }
    case ExprKind::StructLit: {
        const TypeId sTy = info ? info->type : kTypeInvalid;
        return emitStructInit(ctx, sTy, e->structFields.as_ref());
    }
    case ExprKind::FnLit: return emitFnLitExpr(ctx, e);
    case ExprKind::Call:  return emitCallOrBroadcast(ctx, e);
    case ExprKind::IfExpr: {
        keel::String lam = keel::String::from("[&]() {\n");
        EmitCtx sub = ctx.forkSubCtx(); sub.out.clear(); sub.indent = 1u;
        for (keel::usize i = 0u; i < e->ifBranches.size(); ++i) {
            sub.line(keel::format("{}if ({}) {{", i == 0u ? "" : "else ", emitExpr(sub, e->ifBranches[i].cond.get())));
            ++sub.indent; emitBlock(sub, e->ifBranches[i].body, true); --sub.indent;
            sub.line("}");
        }
        sub.line("else {");
        ++sub.indent; emitBlock(sub, e->elseBody, true); --sub.indent;
        sub.line("}");
        ctx.tmpSeq = sub.tmpSeq;
        lam.append(sub.out.as_ref());
        lam.append("}()");
        return lam;
    }
    case ExprKind::MatchExpr: {
        const keel::String sv = ctx.fresh("_ms");
        const auto *si = ctx.exprInfo(e->lhs.get());
        const TypeId sTy = si ? si->type : kTypeAny;
        const SemType &st = ctx.plan.prog->types.get(sTy);
        keel::String lam = keel::format("[&]() {{\n    const auto {} = {};\n", sv, emitExpr(ctx, e->lhs.get()));
        EmitCtx sub = ctx.forkSubCtx(); sub.out.clear(); sub.indent = 1u;
        for (keel::usize i = 0u; i < e->matchArms.size(); ++i) {
            const auto &arm = e->matchArms[i];
            if (arm.isWildcard) {
                sub.line("else {");
            } else {
                keel::String cond;
                for (keel::usize j = 0u; j < arm.items.size(); ++j) {
                    if (j > 0u) cond.append(" || ");
                    const auto &it = arm.items[j];
                    if (it.kind == MatchPatKind::NoneLit) {
                        keel::format_into(cond, "(!{}.has_value())", sv);
                    } else if ((it.kind == MatchPatKind::ShortVariant || it.kind == MatchPatKind::Path) && !it.path.empty()) {
                        const keel::StringRef vn = it.path.back().as_ref();
                        if (st.kind == SemTypeKind::Opt && ctx.plan.prog->types.get(st.elemType).kind == SemTypeKind::Enum)
                            keel::format_into(cond, "({}.has_value() && *{} == {}::{})", sv, sv, ctx.cppType(st.elemType), sanitizeIdent(vn));
                        else if (st.kind == SemTypeKind::Enum)
                            keel::format_into(cond, "({} == {}::{})", sv, ctx.cppType(sTy), sanitizeIdent(vn));
                        else cond.append("true");
                    } else if (it.kind == MatchPatKind::BoolLit) {
                        keel::format_into(cond, "({} == {})", sv, it.boolVal ? "true" : "false");
                    } else if (it.kind == MatchPatKind::IntLit) {
                        const keel::i64 val = it.isNegative ? -keel::as<keel::i64>(it.intBits) : keel::as<keel::i64>(it.intBits);
                        keel::format_into(cond, "({} == {}LL)", sv, val);
                    } else if (it.kind == MatchPatKind::StringLit) {
                        keel::format_into(cond, "({} == {})", sv, escapeStr(it.strVal.as_ref()));
                    } else cond.append("true");
                }
                sub.line(keel::format("{}if ({}) {{", i == 0u ? "" : "else ", cond.empty() ? keel::StringRef("true") : cond.as_ref()));
            }
            ++sub.indent; emitBlock(sub, arm.body, true); --sub.indent;
            sub.line("}");
        }
        ctx.tmpSeq = sub.tmpSeq;
        lam.append(sub.out.as_ref());
        lam.append("}()");
        return lam;
    }
    case ExprKind::TryExpr: {
        keel::String lam = keel::String::from("[&]() {\n");
        EmitCtx sub = ctx.forkSubCtx(); sub.out.clear(); sub.indent = 1u;
        sub.line("try {");
        ++sub.indent; emitBlock(sub, e->body, true); --sub.indent;
        sub.line("} catch (const nk_rt::Error &_nk_err) {");
        ++sub.indent;
        if (ctx.plan.usesTask) sub.line("if (nk_rt::shouldPierceCatch(_nk_err)) throw;");
        ++sub.scopeDepth;
        if (!e->catchVar.empty() && e->catchVar != "_") {
            const keel::String cv = sub.sanitize(e->catchVar.as_ref());
            sub.line(keel::format("const nk_rt::Error &{} = _nk_err;", cv));
            sub.pushLocal(e->catchVar.as_ref(), cv.as_ref(), kTypeErrorStruct, false, false, false, false, sub.scopeDepth);
        } else {
            sub.line("keel::unused(_nk_err);");
        }
        emitBlock(sub, e->elseBody, true);
        --sub.scopeDepth;
        while (!sub.locals.empty() && sub.locals.back().depth > sub.scopeDepth) sub.locals.pop_back();
        --sub.indent;
        sub.line("} catch (const keel::Exception &_kex) {");
        ++sub.indent;
        ++sub.scopeDepth;
        if (!e->catchVar.empty() && e->catchVar != "_") {
            const keel::String cv = sub.sanitize(e->catchVar.as_ref());
            sub.line(keel::format("const nk_rt::Error {} (\"nk:runtime\", _kex.what());", cv));
            sub.pushLocal(e->catchVar.as_ref(), cv.as_ref(), kTypeErrorStruct, false, false, false, false, sub.scopeDepth);
        } else {
            sub.line("keel::unused(_kex);");
        }
        emitBlock(sub, e->elseBody, true);
        --sub.scopeDepth;
        while (!sub.locals.empty() && sub.locals.back().depth > sub.scopeDepth) sub.locals.pop_back();
        --sub.indent;
        sub.line("}");
        ctx.tmpSeq = sub.tmpSeq;
        lam.append(sub.out.as_ref());
        lam.append("}()");
        return lam;
    }
    default:
        return keel::String::from("0");
    }
}

} // namespace numkit::nk_lang::codegen
