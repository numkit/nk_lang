// src/codegen/aot_fusion.cpp — Loop Fusion (__restrict kernels), shape guards & zero-alloc loops.

#include "aot_internal.hpp"

#include <keel/format.h>
#include <keel/hash.h>

namespace numkit::nk_lang::codegen {

namespace {

keel::u64 fusionModNameKey(ModuleId m, keel::StringRef n) noexcept {
    return (keel::as<keel::u64>(m) << 32) | (keel::fnv1a64_chars(n.data(), n.size()) & 0xFFFFFFFFULL);
}

bool isFusibleUnaryMath(keel::StringRef nm) noexcept {
    return nm == "sin" || nm == "cos" || nm == "tan" || nm == "asin" || nm == "acos" || nm == "atan"
           || nm == "sinh" || nm == "cosh" || nm == "tanh" || nm == "exp" || nm == "log"
           || nm == "log2" || nm == "log10" || nm == "sqrt" || nm == "cbrt" || nm == "abs"
           || nm == "floor" || nm == "ceil" || nm == "round" || nm == "trunc" || nm == "sign";
}

bool isFusibleBinaryOp(BinaryOp op) noexcept {
    switch (op) {
    case BinaryOp::Add: case BinaryOp::Sub: case BinaryOp::ElemMul: case BinaryOp::ElemDiv:
    case BinaryOp::ElemPow: case BinaryOp::Eq: case BinaryOp::Ne:
    case BinaryOp::Lt: case BinaryOp::Le: case BinaryOp::Gt: case BinaryOp::Ge:
    case BinaryOp::ElemAnd: case BinaryOp::ElemOr:
        return true;
    default:
        return false;
    }
}

bool isScalarValueType(const TypePool &types, TypeId id) noexcept {
    return id != kTypeInvalid && id < types.typeCount()
           && (types.isNumeric(id) || types.get(id).kind == SemTypeKind::Bool);
}

const AotFnMeta *findFusibleScalarUserFn(const EmitCtx &ctx, const Expr *call) noexcept {
    if (!call || !call->isBroadcast || ctx.plan.requiresUi || !call->lhs || call->lhs->kind != ExprKind::Ident)
        return nullptr;
    const auto *info = ctx.exprInfo(call);
    const keel::usize *fi = nullptr;
    if (info && info->monomorphId != kInvalidId)
        fi = ctx.plan.fnByMonoId.get(info->monomorphId);
    if (!fi && ctx.mod)
        fi = ctx.plan.fnByModName.get(fusionModNameKey(ctx.mod->id, call->lhs->strVal.as_ref()));
    if (!fi || *fi >= ctx.plan.fns.size()) return nullptr;
    const AotFnMeta &fm = ctx.plan.fns[*fi];
    if (!fm.isReachable || fm.ownerStruct != kTypeInvalid || fm.fnType == kTypeInvalid) return nullptr;
    const TypePool &types = ctx.plan.prog->types;
    const SemType &ft = types.get(fm.fnType);
    if (ft.kind != SemTypeKind::Fn || ft.returnTypes.size() != 1u) return nullptr;
    if (!isScalarValueType(types, ft.returnTypes[0])) return nullptr;
    if (call->argRows.size() != 1u || call->argRows[0].args.size() != ft.fnParams.size()) return nullptr;
    for (const auto &p : ft.fnParams) {
        if (!isScalarValueType(types, p.type)) return nullptr;
    }
    for (const auto &a : call->argRows[0].args) {
        if (!a.name.empty()) return nullptr;
    }
    return &fm;
}

const Expr *callArgNode(const Expr *call, keel::usize pos, keel::StringRef named = {}) {
    if (!call || call->argRows.empty()) return nullptr;
    const auto &args = call->argRows[0].args;
    if (!named.empty()) {
        for (const auto &a : args) if (a.name == named) return a.value.get();
    }
    keel::usize p = 0u;
    for (const auto &a : args) {
        if (a.name.empty()) {
            if (p == pos) return a.value.get();
            ++p;
        }
    }
    return nullptr;
}

struct FusionInput {
    keel::String objVar;
    keel::String ptrVar;
    keel::String lenVar;
    keel::String decl;
    keel::String srcExpr;
    bool isRange = false;
};

struct FusionCtx {
    EmitCtx &emit;
    keel::Array<FusionInput> inputs;
    keel::u32 matInputCount = 0u;
    bool hasNonTrivial = false;

    bool isFusible(const Expr *e, keel::u32 depth) const {
        if (!e || depth > 24u) return false;
        const auto *info = emit.exprInfo(e);
        if (!info) return false;
        const TypePool &types = emit.plan.prog->types;
        const SemType &ty = types.get(info->type);
        switch (e->kind) {
        case ExprKind::IntLit:
        case ExprKind::FloatLit:
        case ExprKind::BoolLit:
            return true;
        case ExprKind::Ident:
            return types.isNumeric(info->type)
                   || ty.kind == SemTypeKind::Bool
                   || (ty.kind == SemTypeKind::Mat
                       && (types.isNumeric(ty.elemType) || ty.elemType == kTypeBool));
        case ExprKind::FieldAccess:
            return types.isNumeric(info->type) || ty.kind == SemTypeKind::Bool;
        case ExprKind::Range:
            return true;
        case ExprKind::Unary:
            if (e->unaryOp == UnaryOp::Neg || e->unaryOp == UnaryOp::Pos || e->unaryOp == UnaryOp::Not)
                return isFusible(e->lhs.get(), depth + 1u);
            return false;
        case ExprKind::Binary:
            if ((e->binaryOp == BinaryOp::Mul || e->binaryOp == BinaryOp::Div) && e->lhs && e->rhs) {
                const auto *li = emit.exprInfo(e->lhs.get());
                const auto *ri = emit.exprInfo(e->rhs.get());
                const bool lMat = li && types.get(li->type).kind == SemTypeKind::Mat;
                const bool rMat = ri && types.get(ri->type).kind == SemTypeKind::Mat;
                if (lMat && rMat) return false;
                return isFusible(e->lhs.get(), depth + 1u) && isFusible(e->rhs.get(), depth + 1u);
            }
            if (!isFusibleBinaryOp(e->binaryOp)) return false;
            return isFusible(e->lhs.get(), depth + 1u) && isFusible(e->rhs.get(), depth + 1u);
        case ExprKind::Call:
            if (!e->lhs || e->lhs->kind != ExprKind::Ident || e->argRows.size() != 1u) return false;
            if (isFusibleUnaryMath(e->lhs->strVal.as_ref()) && e->argRows[0].args.size() == 1u
                && e->argRows[0].args[0].name.empty()) {
                return isFusible(e->argRows[0].args[0].value.get(), depth + 1u);
            }
            if (e->lhs->strVal == "where" && e->argRows[0].args.size() == 3u) {
                return isFusible(e->argRows[0].args[0].value.get(), depth + 1u)
                       && isFusible(e->argRows[0].args[1].value.get(), depth + 1u)
                       && isFusible(e->argRows[0].args[2].value.get(), depth + 1u);
            }
            if (findFusibleScalarUserFn(emit, e) != nullptr) {
                for (const auto &a : e->argRows[0].args) {
                    if (!isFusible(a.value.get(), depth + 1u)) return false;
                }
                return true;
            }
            return false;
        default:
            return false;
        }
    }

    keel::String lower(const Expr *e, keel::StringRef idxVar) {
        const auto *info = emit.exprInfo(e);
        const SemType &ty = emit.plan.prog->types.get(info->type);
        if (e->kind == ExprKind::IntLit || e->kind == ExprKind::FloatLit || e->kind == ExprKind::BoolLit || e->kind == ExprKind::FieldAccess)
            return emitExpr(emit, e);
        if (e->kind == ExprKind::Ident) {
            if (ty.kind != SemTypeKind::Mat) return emitExpr(emit, e);
            const keel::String expr = emitExpr(emit, e);
            for (const auto &in : inputs) {
                if (!in.isRange && in.srcExpr == expr) {
                    return keel::format("{}[({} == 1u) ? 0u : {}]", in.ptrVar, in.lenVar, idxVar);
                }
            }
            const keel::u32 id = matInputCount++;
            FusionInput fi;
            fi.srcExpr = expr.clone();
            const keel::String el = cppScalar(ty.elemType);
            fi.objVar = keel::format("_fo_{}", id);
            fi.ptrVar = keel::format("_fp_{}", id);
            fi.lenVar = keel::format("_fl_{}", id);
            fi.decl = keel::format("const auto &{} = {}; const {} * __restrict {} = {}.raw(); const keel::usize {} = {}.numel();",
                                   fi.objVar, expr, el, fi.ptrVar, fi.objVar, fi.lenVar, fi.objVar);
            keel::String acc = keel::format("{}[({} == 1u) ? 0u : {}]", fi.ptrVar, fi.lenVar, idxVar);
            inputs.push_back(keel::move(fi));
            return acc;
        }
        if (e->kind == ExprKind::Range) {
            hasNonTrivial = true;
            const keel::String st = emitExpr(emit, e->lhs.get());
            const keel::String sp = e->mid ? emitExpr(emit, e->mid.get()) : keel::String::from("1");
            const keel::String en = emitExpr(emit, e->rhs.get());
            const keel::String rv = emit.fresh("_fr");
            const keel::String el = cppScalar(ty.elemType);
            FusionInput fi;
            fi.isRange = true;
            fi.objVar = rv.clone();
            fi.ptrVar = rv.clone();
            fi.lenVar = keel::format("{}.numel()", rv);
            fi.decl = keel::format("const nk_rt::Range<{}> {} {{{}, {}, {}}};", el, rv, st, sp, en);
            keel::String acc = keel::format("{}.at0(({} == 1u) ? 0u : {})", rv, fi.lenVar, idxVar);
            inputs.push_back(keel::move(fi));
            return acc;
        }
        if (e->kind == ExprKind::Unary) {
            hasNonTrivial = true;
            const keel::String sub = lower(e->lhs.get(), idxVar);
            if (e->unaryOp == UnaryOp::Neg) return keel::format("(-({}))", sub);
            if (e->unaryOp == UnaryOp::Pos) return keel::format("(+({}))", sub);
            return keel::format("(!({}))", sub);
        }
        if (e->kind == ExprKind::Binary) {
            hasNonTrivial = true;
            const keel::String l = lower(e->lhs.get(), idxVar);
            const keel::String r = lower(e->rhs.get(), idxVar);
            switch (e->binaryOp) {
            case BinaryOp::Add: return keel::format("(({}) + ({}))", l, r);
            case BinaryOp::Sub: return keel::format("(({}) - ({}))", l, r);
            case BinaryOp::Mul:
            case BinaryOp::ElemMul: return keel::format("(({}) * ({}))", l, r);
            case BinaryOp::Div:
            case BinaryOp::ElemDiv: return keel::format("(keel::as<keel::f64>({}) / keel::as<keel::f64>({}))", l, r);
            case BinaryOp::ElemPow: return keel::format("keel::pow(keel::as<keel::f64>({}), keel::as<keel::f64>({}))", l, r);
            case BinaryOp::Eq: return keel::format("(({}) == ({}))", l, r);
            case BinaryOp::Ne: return keel::format("(({}) != ({}))", l, r);
            case BinaryOp::Lt: return keel::format("(({}) < ({}))", l, r);
            case BinaryOp::Le: return keel::format("(({}) <= ({}))", l, r);
            case BinaryOp::Gt: return keel::format("(({}) > ({}))", l, r);
            case BinaryOp::Ge: return keel::format("(({}) >= ({}))", l, r);
            case BinaryOp::ElemAnd: return keel::format("((({}) != 0) && (({}) != 0))", l, r);
            case BinaryOp::ElemOr:  return keel::format("((({}) != 0) || (({}) != 0))", l, r);
            default: return keel::format("(({}) + ({}))", l, r);
            }
        }
        if (e->kind == ExprKind::Call && e->lhs && e->lhs->kind == ExprKind::Ident) {
            hasNonTrivial = true;
            const keel::StringRef nm = e->lhs->strVal.as_ref();
            if (nm == "where") {
                const keel::String m = lower(e->argRows[0].args[0].value.get(), idxVar);
                const keel::String a = lower(e->argRows[0].args[1].value.get(), idxVar);
                const keel::String b = lower(e->argRows[0].args[2].value.get(), idxVar);
                return keel::format("((({}) != 0) ? ({}) : ({}))", m, a, b);
            }
            if (const AotFnMeta *uf = findFusibleScalarUserFn(emit, e)) {
                const auto &ft = emit.plan.prog->types.get(uf->fnType);
                keel::String args;
                for (keel::usize i = 0u; i < e->argRows[0].args.size(); ++i) {
                    if (i > 0u) args.append(", ");
                    const keel::String pCpp = emit.cppType(ft.fnParams[i].type);
                    keel::format_into(args, "keel::as<{}>({})", pCpp, lower(e->argRows[0].args[i].value.get(), idxVar));
                }
                return keel::format("{}({})", uf->cppName, args);
            }
            const keel::String x = lower(e->argRows[0].args[0].value.get(), idxVar);
            if (nm == "log") return keel::format("keel::log(keel::as<keel::f64>({}))", x);
            if (nm == "log2") return keel::format("keel::log2(keel::as<keel::f64>({}))", x);
            if (nm == "log10") return keel::format("keel::log10(keel::as<keel::f64>({}))", x);
            if (nm == "sign") return keel::format("((({}) > 0) ? 1.0 : ((({}) < 0) ? -1.0 : 0.0))", x, x);
            return keel::format("keel::{}(keel::as<keel::f64>({}))", nm, x);
        }
        return emitExpr(emit, e);
    }
};

keel::String emitShapeGuardDecl(const FusionCtx &fc, keel::StringRef nVar, keel::StringRef refDeclOut,
                                keel::String &outRefExpr) {
    keel::String guard;
    keel::format_into(guard, "keel::SmallArray<keel::usize, 4> _fref; ");
    bool first = true;
    for (const auto &in : fc.inputs) {
        if (!in.isRange) {
            keel::format_into(guard, "{}if ({} > 1u && _fref.empty()) {{ for (keel::usize _k = 0u; _k < {}.dims.size(); ++_k) _fref.push_back({}.dims[_k]); }} ",
                              first ? "" : "", in.lenVar, in.objVar, in.objVar);
        } else {
            keel::format_into(guard, "if ({} > 1u && _fref.empty()) {{ _fref.push_back(1u); _fref.push_back({}); }} ",
                              in.lenVar, in.lenVar);
        }
        first = false;
    }
    keel::unused(nVar, refDeclOut);
    keel::format_into(guard, "if (_fref.empty()) {{ _fref.push_back(1u); _fref.push_back(1u); }} ");
    guard.append("const bool _fok = ");
    for (keel::usize i = 0u; i < fc.inputs.size(); ++i) {
        if (i > 0u) guard.append(" && ");
        keel::format_into(guard, "nk_rt::sameFusionDims({}, _fref.as_ref())", fc.inputs[i].objVar);
    }
    guard.append(";");
    outRefExpr = keel::String::from("_fref.as_ref()");
    return guard;
}

} // namespace

bool tryEmitFusedAssign(EmitCtx &ctx, keel::StringRef targetVar, TypeId targetTy, const Expr *rhs) {
    if (!rhs || targetTy == kTypeInvalid) return false;
    TypeId outElemTy = kTypeInvalid;
    if (targetTy == 0xFFFFFF01u) outElemTy = kTypeF64;
    else if (targetTy == 0xFFFFFF03u) outElemTy = kTypeBool;
    else if (targetTy >= ctx.plan.prog->types.typeCount()) return false;
    else {
        const SemType &tt = ctx.plan.prog->types.get(targetTy);
        if (tt.kind != SemTypeKind::Mat || (!ctx.plan.prog->types.isNumeric(tt.elemType) && tt.elemType != kTypeBool))
            return false;
        outElemTy = tt.elemType;
    }
    if (rhs->kind == ExprKind::Ident || rhs->kind == ExprKind::IntLit || rhs->kind == ExprKind::FloatLit)
        return false;

    FusionCtx fc{ctx, {}, 0u, false};
    if (!fc.isFusible(rhs, 0u)) return false;

    const keel::String idx = ctx.fresh("_fk");
    const keel::String body = fc.lower(rhs, idx);
    if (!fc.hasNonTrivial || fc.inputs.empty()) return false;

    const keel::String outElem = cppScalar(outElemTy);
    const keel::String outName = ctx.fresh("_fout");
    const keel::String nVar = ctx.fresh("_fn");
    ctx.line("{");
    ++ctx.indent;
    for (const auto &in : fc.inputs) ctx.line(in.decl);

    ctx.line(keel::format("keel::usize {} = 0u;", nVar));
    for (const auto &in : fc.inputs)
        ctx.line(keel::format("if ({} > {}) {} = {};", in.lenVar, nVar, nVar, in.lenVar));

    keel::String refExpr;
    if (fc.inputs.size() >= 2u) {
        ctx.line(emitShapeGuardDecl(fc, nVar, {}, refExpr));
        ctx.line("if (_fok) [[likely]] {");
        ++ctx.indent;
        ctx.line(keel::format("rt::Tensor<{}> {} = nk_rt::uninit<{}>({});", outElem, outName, outElem, refExpr));
        ctx.line(keel::format("{} * __restrict _fop = {}.rawMut();", outElem, outName));
        ctx.line(keel::format("for (keel::usize {} = 0u; {} < {}; ++{}) {{", idx, idx, nVar, idx));
        ++ctx.indent;
        ctx.line(keel::format("_fop[{}] = keel::as<{}>({});", idx, outElem, body));
        --ctx.indent;
        ctx.line("}");
        ctx.line(keel::format("{} = {};", targetVar, ctx.wrapShapeCheck(keel::format("keel::move({})", outName).as_ref(), targetTy)));
        --ctx.indent;
        ctx.line("} else {");
        ++ctx.indent;
        ctx.line(keel::format("{} = {};", targetVar, ctx.wrapShapeCheck(emitExpr(ctx, rhs).as_ref(), targetTy)));
        --ctx.indent;
        ctx.line("}");
    } else {
        if (!fc.inputs[0].isRange) {
            ctx.line(keel::format("rt::Tensor<{}> {} = nk_rt::uninit<{}>({}.dims.as_ref());", outElem, outName, outElem, fc.inputs[0].objVar));
        } else {
            ctx.line(keel::format("const keel::usize {}_sh[2] = {{1u, {}}};", outName, nVar));
            ctx.line(keel::format("rt::Tensor<{}> {} = nk_rt::uninit<{}>(keel::ArrayRef<keel::usize>({}_sh, 2u));", outElem, outName, outElem, outName));
        }
        ctx.line(keel::format("{} * __restrict _fop = {}.rawMut();", outElem, outName));
        ctx.line(keel::format("for (keel::usize {} = 0u; {} < {}; ++{}) {{", idx, idx, nVar, idx));
        ++ctx.indent;
        ctx.line(keel::format("_fop[{}] = keel::as<{}>({});", idx, outElem, body));
        --ctx.indent;
        ctx.line("}");
        ctx.line(keel::format("{} = {};", targetVar, ctx.wrapShapeCheck(keel::format("keel::move({})", outName).as_ref(), targetTy)));
    }
    --ctx.indent;
    ctx.line("}");
    return true;
}

bool tryEmitFusedReduction(EmitCtx &ctx, keel::StringRef fnName, const Expr *arg, keel::String &outExpr) {
    if (!arg || (fnName != "sum" && fnName != "anyof" && fnName != "allof")) return false;
    if (arg->kind == ExprKind::Ident || arg->kind == ExprKind::IntLit || arg->kind == ExprKind::FloatLit)
        return false;
    FusionCtx fc{ctx, {}, 0u, false};
    if (!fc.isFusible(arg, 0u)) return false;

    const keel::String idx = ctx.fresh("_rk");
    const keel::String body = fc.lower(arg, idx);
    if (!fc.hasNonTrivial || fc.inputs.empty()) return false;

    keel::String lam = keel::String::from("[&]() { ");
    for (const auto &in : fc.inputs) { lam.append(in.decl.as_ref()); lam.push_back(' '); }
    lam.append("keel::usize _rn = 0u; ");
    for (const auto &in : fc.inputs)
        keel::format_into(lam, "if ({} > _rn) _rn = {}; ", in.lenVar, in.lenVar);
    if (fc.inputs.size() >= 2u) {
        keel::String refExpr;
        lam.append(emitShapeGuardDecl(fc, "_rn", {}, refExpr).as_ref());
        lam.append(" if (_fok) [[likely]] { ");
    }
    if (fnName == "sum") {
        keel::format_into(lam, "keel::f64 _acc = 0.0; for (keel::usize {} = 0u; {} < _rn; ++{}) _acc += keel::as<keel::f64>({}); return _acc;", idx, idx, idx, body);
    } else if (fnName == "anyof") {
        keel::format_into(lam, "for (keel::usize {} = 0u; {} < _rn; ++{}) if (({}) != 0) return true; return false;", idx, idx, idx, body);
    } else {
        keel::format_into(lam, "for (keel::usize {} = 0u; {} < _rn; ++{}) if (({}) == 0) return false; return true;", idx, idx, idx, body);
    }
    if (fc.inputs.size() >= 2u) {
        const keel::StringRef fb = (fnName == "sum") ? keel::StringRef("rt::fn_sum_all")
                                : (fnName == "anyof") ? keel::StringRef("rt::fn_any_all")
                                                      : keel::StringRef("rt::fn_all_all");
        keel::format_into(lam, " }} return {}({}); }}()", fb, emitExpr(ctx, arg));
    } else {
        lam.append(" }()");
    }
    outExpr = keel::move(lam);
    return true;
}

bool tryEmitZeroAllocFor(EmitCtx &ctx, const Stmt *st) {
    if (!st || !st->iterExpr) return false;
    const Expr *it = st->iterExpr.get();

    // 1. Direct range loop: `for x in a:b` or `for i, x in a:b` (i is 1-based index, x is element)
    if (it->kind == ExprKind::Range) {
        const auto *ri = ctx.exprInfo(it);
        const TypeId elTy = (ri && ctx.plan.prog->types.get(ri->type).kind == SemTypeKind::Range)
            ? ctx.plan.prog->types.get(ri->type).elemType : kTypeI64;
        const keel::String elCpp = cppScalar(elTy);
        const keel::String rv = ctx.fresh("_rg");
        const keel::String iv = ctx.fresh("_ri");
        const keel::String stE = emitExpr(ctx, it->lhs.get(), elTy);
        const keel::String spE = it->mid ? emitExpr(ctx, it->mid.get(), elTy) : keel::String::from(elTy == kTypeF64 ? "1.0" : "1");
        const keel::String enE = emitExpr(ctx, it->rhs.get(), elTy);
        ctx.line("{");
        ++ctx.indent;
        ctx.line(keel::format("const nk_rt::Range<{}> {} {{{}, {}, {}}};", elCpp, rv, stE, spE, enE));
        ctx.line(keel::format("const keel::usize {}_n = {}.numel();", rv, rv));
        ctx.line(keel::format("for (keel::usize {} = 0u; {} < {}_n; ++{}) {{", iv, iv, rv, iv));
        ++ctx.indent;
        if (!st->var2.empty()) {
            if (st->name != "_") {
                const keel::String iCpp = ctx.sanitize(st->name.as_ref());
                ctx.line(keel::format("const keel::i64 {} = keel::as<keel::i64>({} + 1u);", iCpp, iv));
                ctx.pushLocal(st->name.as_ref(), iCpp.as_ref(), kTypeI64, false, false, false, false, ctx.scopeDepth + 1u);
            }
            if (st->var2 != "_") {
                const keel::String xCpp = ctx.sanitize(st->var2.as_ref());
                ctx.line(keel::format("const {} {} = {}.at0({});", elCpp, xCpp, rv, iv));
                ctx.pushLocal(st->var2.as_ref(), xCpp.as_ref(), elTy, false, false, false, false, ctx.scopeDepth + 1u);
            }
        } else if (st->name != "_") {
            const keel::String xCpp = ctx.sanitize(st->name.as_ref());
            ctx.line(keel::format("const {} {} = {}.at0({});", elCpp, xCpp, rv, iv));
            ctx.pushLocal(st->name.as_ref(), xCpp.as_ref(), elTy, false, false, false, false, ctx.scopeDepth + 1u);
        }
        ++ctx.scopeDepth;
        const keel::usize prevLD = ctx.loopDeferBase;
        ctx.loopDeferBase = ctx.deferScopes.size();
        emitBlock(ctx, st->block);
        ctx.loopDeferBase = prevLD;
        --ctx.scopeDepth;
        while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
        --ctx.indent;
        ctx.line("}");
        --ctx.indent;
        ctx.line("}");
        return true;
    }

    // 2. Zero-alloc `eachcol(M)` / `eachrow(M)` / `eachslice(M, .dim = d)`
    if (it->kind == ExprKind::Call && it->lhs && it->lhs->kind == ExprKind::Ident
        && (it->lhs->strVal == "eachcol" || it->lhs->strVal == "eachrow" || it->lhs->strVal == "eachslice")
        && it->argRows.size() == 1u && !it->argRows[0].args.empty()) {
        const Expr *matE = it->argRows[0].args[0].value.get();
        const auto *mi = ctx.exprInfo(matE);
        if (!mi || ctx.plan.prog->types.get(mi->type).kind != SemTypeKind::Mat) return false;
        const TypeId elTy = ctx.plan.prog->types.get(mi->type).elemType;
        const keel::String elCpp = cppScalar(elTy);
        const keel::String matVar = ctx.fresh("_fm");
        const keel::String idxVar = ctx.fresh("_fi");
        const keel::String srcStr = emitExpr(ctx, matE);
        const bool isCol = (it->lhs->strVal == "eachcol");
        const bool isSlice = (it->lhs->strVal == "eachslice");
        const keel::StringRef valNm = st->var2.empty() ? st->name.as_ref() : st->var2.as_ref();
        ctx.line("{");
        ++ctx.indent;
        ctx.line(keel::format("const auto &{} = {};", matVar, srcStr));
        if (isSlice) {
            const Expr *dimN = callArgNode(it, 1u, "dim");
            const keel::String dimExpr = dimN ? emitExpr(ctx, dimN) : keel::String::from("1");
            ctx.line(keel::format("const keel::i64 {}_dim = keel::as<keel::i64>({});", matVar, dimExpr));
            ctx.line(keel::format("const keel::usize {}_cnt = nk_rt::sliceAxisCount({}, {}_dim);", matVar, matVar, matVar));
            ctx.line(keel::format("rt::Tensor<{}> {}_scr;", elCpp, matVar));
        } else {
            ctx.line(keel::format("const keel::usize {}_cnt = {}.{}();", matVar, matVar, isCol ? "cols" : "rows"));
            if (!isCol) ctx.line(keel::format("rt::Tensor<{}> {}_row;", elCpp, matVar));
        }
        ctx.line(keel::format("for (keel::usize {} = 0u; {} < {}_cnt; ++{}) {{", idxVar, idxVar, matVar, idxVar));
        ++ctx.indent;
        if (!st->var2.empty() && st->name != "_") {
            const keel::String kCpp = ctx.sanitize(st->name.as_ref());
            ctx.line(keel::format("const keel::i64 {} = keel::as<keel::i64>({} + 1u);", kCpp, idxVar));
            ctx.pushLocal(st->name.as_ref(), kCpp.as_ref(), kTypeI64, false, false, false, false, ctx.scopeDepth + 1u);
        }
        if (valNm != "_") {
            const keel::String vCpp = ctx.sanitize(valNm);
            if (isSlice) ctx.line(keel::format("auto {} = nk_rt::eachSliceStep({}, {}_dim, {}, {}_scr);", vCpp, matVar, matVar, idxVar, matVar));
            else if (isCol) ctx.line(keel::format("auto {} = nk_rt::colView({}, {});", vCpp, matVar, idxVar));
            else { ctx.line(keel::format("nk_rt::readRowInto({}, {}, {}_row);", matVar, idxVar, matVar)); ctx.line(keel::format("const auto &{} = {}_row;", vCpp, matVar)); }
            ctx.pushLocal(valNm, vCpp.as_ref(), mi->type, false, true, false, false, ctx.scopeDepth + 1u);
        }
        ++ctx.scopeDepth;
        const keel::usize prevLD = ctx.loopDeferBase;
        ctx.loopDeferBase = ctx.deferScopes.size();
        emitBlock(ctx, st->block);
        ctx.loopDeferBase = prevLD;
        --ctx.scopeDepth;
        while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
        --ctx.indent;
        ctx.line("}");
        --ctx.indent;
        ctx.line("}");
        return true;
    }

    // 3. Zero-alloc UTF-8 loops: `s.chars()`, `s.charIndices()`, `s.bytes()` (1-var or 2-var)
    if (it->kind == ExprKind::Call && it->lhs && it->lhs->kind == ExprKind::FieldAccess
        && (it->lhs->strVal == "chars" || it->lhs->strVal == "charIndices" || it->lhs->strVal == "bytes")) {
        const keel::String sv = ctx.fresh("_fs");
        const keel::String iv = ctx.fresh("_bp");
        const keel::String src = emitExpr(ctx, it->lhs->lhs.get());
        const keel::StringRef valNm = st->var2.empty() ? st->name.as_ref() : st->var2.as_ref();
        ctx.line("{");
        ++ctx.indent;
        ctx.line(keel::format("const keel::String {} = {};", sv, src));
        ctx.line(keel::format("const keel::StringRef {}_r = {}.as_ref();", sv, sv));
        if (it->lhs->strVal == "bytes") {
            ctx.line(keel::format("for (keel::usize {} = 0u; {} < {}_r.size(); ++{}) {{", iv, iv, sv, iv));
            ++ctx.indent;
            if (!st->var2.empty() && st->name != "_") {
                const keel::String kCpp = ctx.sanitize(st->name.as_ref());
                ctx.line(keel::format("const keel::i64 {} = keel::as<keel::i64>({} + 1u);", kCpp, iv));
                ctx.pushLocal(st->name.as_ref(), kCpp.as_ref(), kTypeI64, false, false, false, false, ctx.scopeDepth + 1u);
            }
            if (valNm != "_") {
                const keel::String vCpp = ctx.sanitize(valNm);
                ctx.line(keel::format("const keel::u8 {} = keel::as<keel::u8>({}_r[{}]);", vCpp, sv, iv));
                ctx.pushLocal(valNm, vCpp.as_ref(), kTypeU8, false, false, false, false, ctx.scopeDepth + 1u);
            }
        } else {
            const keel::String cpIdx = ctx.fresh("_ci");
            ctx.line(keel::format("keel::usize {} = 0u; keel::usize {} = 0u;", iv, cpIdx));
            ctx.line(keel::format("while ({} < {}_r.size()) {{", iv, sv));
            ++ctx.indent;
            ctx.line(keel::format("const keel::usize {}_start = {};", iv, iv));
            ctx.line(keel::format("const keel::u8 {}_b0 = keel::as<keel::u8>({}_r[{}]);", iv, sv, iv));
            ctx.line(keel::format("const keel::usize {}_w = ({}_b0 < 0x80u) ? 1u : (({}_b0 & 0xE0u) == 0xC0u ? 2u : (({}_b0 & 0xF0u) == 0xE0u ? 3u : 4u));", iv, iv, iv, iv));
            ctx.line(keel::format("{} += ({}_start + {}_w <= {}_r.size()) ? {}_w : ({}_r.size() - {}_start);", iv, iv, iv, sv, iv, sv, iv));
            ctx.line(keel::format("++{};", cpIdx));
            if (!st->var2.empty() && st->name != "_") {
                const keel::String kCpp = ctx.sanitize(st->name.as_ref());
                ctx.line(keel::format("const keel::i64 {} = keel::as<keel::i64>({});", kCpp, cpIdx));
                ctx.pushLocal(st->name.as_ref(), kCpp.as_ref(), kTypeI64, false, false, false, false, ctx.scopeDepth + 1u);
            }
            if (valNm != "_") {
                const keel::String vCpp = ctx.sanitize(valNm);
                if (it->lhs->strVal == "charIndices") {
                    ctx.line(keel::format("const keel::i64 {} = keel::as<keel::i64>({}_start + 1u);", vCpp, iv));
                    ctx.pushLocal(valNm, vCpp.as_ref(), kTypeI64, false, false, false, false, ctx.scopeDepth + 1u);
                } else {
                    ctx.line(keel::format("const keel::String {} = keel::String::from({}_r.substr({}_start, {} - {}_start));", vCpp, sv, iv, iv, iv));
                    ctx.pushLocal(valNm, vCpp.as_ref(), kTypeStr, false, false, false, false, ctx.scopeDepth + 1u);
                }
            }
        }
        ++ctx.scopeDepth;
        const keel::usize prevLD = ctx.loopDeferBase;
        ctx.loopDeferBase = ctx.deferScopes.size();
        emitBlock(ctx, st->block);
        ctx.loopDeferBase = prevLD;
        --ctx.scopeDepth;
        while (!ctx.locals.empty() && ctx.locals.back().depth > ctx.scopeDepth) ctx.locals.pop_back();
        --ctx.indent;
        ctx.line("}");
        --ctx.indent;
        ctx.line("}");
        return true;
    }

    return false;
}

} // namespace numkit::nk_lang::codegen
