// src/codegen/aot_emit_builtins.cpp — Struct init, N-D indexing, and Prelude builtins.

#include "aot_internal.hpp"

#include <keel/format.h>

namespace numkit::nk_lang::codegen {

namespace {

const Expr *argNode(const Expr *call, keel::usize pos, keel::StringRef named = {}) {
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

keel::String argExpr(EmitCtx &ctx, const Expr *call, keel::usize pos, keel::StringRef named = {}) {
    const Expr *n = argNode(call, pos, named);
    return n ? emitExpr(ctx, n) : keel::String{};
}

bool exprHasEndSentinel(const Expr *e) noexcept {
    if (!e) return false;
    if (e->kind == ExprKind::EndSentinel) return true;
    if (exprHasEndSentinel(e->lhs.get()) || exprHasEndSentinel(e->mid.get()) || exprHasEndSentinel(e->rhs.get()))
        return true;
    for (const auto &r : e->argRows) for (const auto &a : r.args) if (exprHasEndSentinel(a.value.get())) return true;
    return false;
}

keel::String emitShapeArrayCall(EmitCtx &ctx, const Expr *call, keel::StringRef fn) {
    keel::String dims;
    if (!call->argRows.empty()) {
        for (keel::usize i = 0u; i < call->argRows[0].args.size(); ++i) {
            if (i > 0u) dims.append(", ");
            keel::format_into(dims, "keel::as<keel::usize>({})", emitExpr(ctx, call->argRows[0].args[i].value.get()));
        }
    }
    if (dims.empty()) dims = keel::String::from("1u, 1u");
    return keel::format("[&]() {{ const keel::usize _sh[] = {{{}}}; return {}(keel::ArrayRef<keel::usize>(_sh, sizeof(_sh)/sizeof(_sh[0]))); }}()", dims, fn);
}

bool isFmtDirectScalarOrStr(const TypePool &types, TypeId id) noexcept {
    if (id == kTypeInvalid || id >= types.typeCount()) return false;
    switch (types.get(id).kind) {
    case SemTypeKind::Bool: case SemTypeKind::Str:
    case SemTypeKind::I8: case SemTypeKind::I16: case SemTypeKind::I32: case SemTypeKind::I64:
    case SemTypeKind::U8: case SemTypeKind::U16: case SemTypeKind::U32: case SemTypeKind::U64:
    case SemTypeKind::F32: case SemTypeKind::F64:
        return true;
    default:
        return false;
    }
}

keel::String emitMatTableCall(EmitCtx &ctx, const Expr *callExpr) {
    const auto *info = ctx.exprInfo(callExpr);
    TypeId elemTy = kTypeF64;
    if (info && info->type < ctx.plan.prog->types.typeCount()
        && ctx.plan.prog->types.get(info->type).kind == SemTypeKind::Mat) {
        const TypeId et = ctx.plan.prog->types.get(info->type).elemType;
        if (et != kTypeInvalid && et != kTypeAny) elemTy = et;
    }
    const keel::String el = ctx.cppType(elemTy);
    const bool castScalar = ctx.plan.prog->types.isNumeric(elemTy) || elemTy == kTypeBool;
    const keel::usize rows = callExpr->argRows.size();
    const keel::usize cols = (rows > 0u) ? callExpr->argRows[0].args.size() : 0u;
    if (rows == 0u || cols == 0u)
        return keel::format("[&]() {{ const keel::usize _sh[2] = {{0u, 0u}}; return nk_rt::zeros<{}>(keel::ArrayRef<keel::usize>(_sh, 2u)); }}()", el);
    keel::String vals;
    for (const auto &row : callExpr->argRows) {
        for (const auto &a : row.args) {
            if (!vals.empty()) vals.append(", ");
            const keel::String ev = emitExpr(ctx, a.value.get());
            if (castScalar) keel::format_into(vals, "keel::as<{}>({})", el, ev);
            else vals.append(ev.as_ref());
        }
    }
    return keel::format("[&]() {{ const {} _ml[] = {{{}}}; return nk_rt::fromRowMajor<{}>({}u, {}u, keel::ArrayRef<{}>(_ml, {}u)); }}()",
                        el, vals, el, rows, cols, el, rows * cols);
}

keel::String emitDictCtorCall(EmitCtx &ctx, const Expr *callExpr) {
    const auto *info = ctx.exprInfo(callExpr);
    keel::String kc = keel::String::from("keel::String");
    keel::String vc = keel::String::from("keel::f64");
    if (info && info->type < ctx.plan.prog->types.typeCount()
        && ctx.plan.prog->types.get(info->type).kind == SemTypeKind::Dict) {
        const auto &dt = ctx.plan.prog->types.get(info->type);
        kc = ctx.cppType(dt.elemType);
        vc = ctx.cppType(dt.valType);
    }
    if (callExpr->argRows.empty())
        return keel::format("nk_rt::Dict<{}, {}>{{}}", kc, vc);
    keel::String body = keel::format("[&]() {{ nk_rt::Dict<{}, {}> _d; ", kc, vc);
    for (const auto &row : callExpr->argRows) {
        if (row.args.size() < 2u) continue;
        keel::format_into(body, "_d.set({}, {}); ",
                          emitExpr(ctx, row.args[0].value.get()),
                          emitExpr(ctx, row.args[1].value.get()));
    }
    body.append("return _d; }()");
    return body;
}

} // namespace

keel::String emitStructInit(EmitCtx &ctx, TypeId structTy, keel::ArrayRef<CallArg> args) {
    const TypePool &types = ctx.plan.prog->types;
    if (structTy == kTypeInvalid || structTy >= types.typeCount() || types.get(structTy).kind != SemTypeKind::Struct)
        return keel::format("{}{{}}", ctx.cppType(structTy));
    const auto &si = types.structInfo(types.get(structTy).defIdx);
    const Stmt *defStmt = nullptr;
    if (si.moduleId < ctx.plan.prog->modules.size()) {
        const auto &rm = ctx.plan.prog->modules[si.moduleId];
        if (si.defStmtIdx < rm.parse.module.items.size()) defStmt = rm.parse.module.items[si.defStmtIdx].get();
    }
    keel::String init;
    for (keel::usize fi = 0u; fi < si.fields.size(); ++fi) {
        const auto &fd = si.fields[fi];
        const Expr *valE = nullptr;
        for (keel::usize ai = 0u; ai < args.size(); ++ai) {
            if (args[ai].name == fd.name) { valE = args[ai].value.get(); break; }
        }
        if (!valE) {
            keel::usize p = 0u;
            for (keel::usize ai = 0u; ai < args.size(); ++ai) {
                if (args[ai].name.empty()) {
                    if (p == fi) { valE = args[ai].value.get(); break; }
                    ++p;
                }
            }
        }
        if (valE) {
            if (!init.empty()) init.append(", ");
            const keel::String vs = ctx.wrapShapeCheck(emitExpr(ctx, valE).as_ref(), fd.type);
            keel::format_into(init, ".{} = {}", sanitizeIdent(fd.name.as_ref()), vs);
        } else if (defStmt && fi < defStmt->structFields.size() && defStmt->structFields[fi].defaultExpr) {
            EmitCtx sub = ctx.forkSubCtx();
            sub.mod = &ctx.plan.prog->modules[si.moduleId];
            if (!init.empty()) init.append(", ");
            const keel::String vs = ctx.wrapShapeCheck(emitExpr(sub, defStmt->structFields[fi].defaultExpr.get()).as_ref(), fd.type);
            ctx.tmpSeq = sub.tmpSeq;
            keel::format_into(init, ".{} = {}", sanitizeIdent(fd.name.as_ref()), vs);
        }
    }
    return keel::format("{}{{{}}}", ctx.cppType(structTy), init);
}

keel::String emitIndexExpr(EmitCtx &ctx, const Expr *e) {
    const auto *bi = ctx.exprInfo(e->lhs.get());
    const TypeId bTy = bi ? bi->type : kTypeAny;
    const SemType &bt = ctx.plan.prog->types.get(bTy);
    const bool baseIsBox = (bt.kind == SemTypeKind::Box);
    const SemType &effBt = baseIsBox ? ctx.plan.prog->types.get(bt.elemType) : bt;
    const keel::usize nAx = e->indices.size();

    bool needsTemp = (nAx >= 3u);
    for (keel::usize i = 0u; i < nAx; ++i) {
        const Expr *ix = e->indices[i].get();
        if (!ix || ix->kind == ExprKind::ColonAll || ix->kind == ExprKind::Range || exprHasEndSentinel(ix)) {
            needsTemp = true;
            break;
        }
    }

    if (!needsTemp) {
        const keel::String rawBase = emitExpr(ctx, e->lhs.get());
        const keel::String base = baseIsBox ? keel::format("(*({}))", rawBase) : rawBase.clone();
        if (effBt.kind == SemTypeKind::List && nAx == 1u)
            return keel::format("{}.at1({})", base, emitExpr(ctx, e->indices[0].get()));
        if (effBt.kind == SemTypeKind::Dict && nAx == 1u)
            return keel::format("{}.get({})", base, emitExpr(ctx, e->indices[0].get()));
        if (nAx == 1u) {
            const Expr *ix = e->indices[0].get();
            if (ctx.isBoolMatType(ctx.effectiveType(ix)))
                return keel::format("nk_rt::maskGet({}, {})", base, emitExpr(ctx, ix));
            return keel::format("{}.at1(keel::as<keel::f64>({}))", base, emitExpr(ctx, ix));
        }
        if (nAx == 2u) {
            return keel::format("{}.at2(keel::as<keel::f64>({}), keel::as<keel::f64>({}))",
                                base, emitExpr(ctx, e->indices[0].get()), emitExpr(ctx, e->indices[1].get()));
        }
        return base.clone();
    }

    const keel::String bv = ctx.fresh("_ib");
    const keel::String rawBaseStr = emitExpr(ctx, e->lhs.get());
    const keel::String baseStr = baseIsBox ? keel::format("(*({}))", rawBaseStr) : rawBaseStr.clone();
    if (effBt.kind == SemTypeKind::Str && nAx == 1u && e->indices[0] && e->indices[0]->kind == ExprKind::Range) {
        const Expr *rg = e->indices[0].get();
        ctx.endStack.push_back(EndCtx{bv.clone(), 0u, 1u});
        const keel::String s1 = emitExpr(ctx, rg->lhs.get());
        const keel::String s2 = emitExpr(ctx, rg->rhs.get());
        ctx.endStack.pop_back();
        return keel::format("[&]() {{ const auto &{} = {}; return nk_rt::strSlice({}, {}, {}); }}()", bv, baseStr, bv, s1, s2);
    }
    if (effBt.kind == SemTypeKind::List && nAx == 1u) {
        ctx.endStack.push_back(EndCtx{bv.clone(), 0u, 1u});
        const keel::String i0 = emitExpr(ctx, e->indices[0].get());
        ctx.endStack.pop_back();
        return keel::format("[&]() {{ const auto &{} = {}; return {}.at1({}); }}()", bv, baseStr, bv, i0);
    }

    keel::String axList;
    for (keel::usize i = 0u; i < nAx; ++i) {
        if (i > 0u) axList.append(", ");
        const Expr *ix = e->indices[i].get();
        if (!ix || ix->kind == ExprKind::ColonAll) {
            axList.append("nk_rt::SliceAxis::colon()");
        } else {
            ctx.endStack.push_back(EndCtx{bv.clone(), i, nAx});
            if (ix->kind == ExprKind::Range)
                keel::format_into(axList, "nk_rt::SliceAxis::range({})", emitExpr(ctx, ix));
            else
                keel::format_into(axList, "nk_rt::SliceAxis::scalarF64(keel::as<keel::f64>({}))", emitExpr(ctx, ix));
            ctx.endStack.pop_back();
        }
    }
    return keel::format("[&]() {{ const auto &{} = {}; const nk_rt::SliceAxis _sa[] = {{{}}}; return nk_rt::indexGetNd({}, keel::ArrayRef<nk_rt::SliceAxis>(_sa, {}u)); }}()",
                        bv, baseStr, axList, bv, nAx);
}

keel::String emitBuiltinCall(EmitCtx &ctx, keel::StringRef name, const Expr *callExpr) {
    if (name == "zeros")   return emitShapeArrayCall(ctx, callExpr, "nk_rt::zeros<keel::f64>");
    if (name == "ones")    return emitShapeArrayCall(ctx, callExpr, "nk_rt::ones<keel::f64>");
    if (name == "rand")    return emitShapeArrayCall(ctx, callExpr, "nk_rt::rand");
    if (name == "randn")   return emitShapeArrayCall(ctx, callExpr, "nk_rt::randn");
    if (name == "eye")     return keel::format("nk_rt::eye<keel::f64>(keel::as<keel::usize>({}), keel::as<keel::usize>({}))",
                                               argExpr(ctx, callExpr, 0u),
                                               argNode(callExpr, 1u) ? argExpr(ctx, callExpr, 1u) : argExpr(ctx, callExpr, 0u));
    if (name == "mat")     return emitMatTableCall(ctx, callExpr);
    if (name == "dict")    return emitDictCtorCall(ctx, callExpr);
    if (name == "list") {
        keel::String items;
        if (!callExpr->argRows.empty()) {
            for (keel::usize i = 0u; i < callExpr->argRows[0].args.size(); ++i) {
                if (i > 0u) items.append(", ");
                items.append(emitExpr(ctx, callExpr->argRows[0].args[i].value.get()).as_ref());
            }
        }
        const auto *info = ctx.exprInfo(callExpr);
        const TypeId elTy = (info && ctx.plan.prog->types.get(info->type).kind == SemTypeKind::List)
            ? ctx.plan.prog->types.get(info->type).elemType : kTypeAny;
        const keel::String ec = ctx.cppType(elTy);
        if (items.empty()) return keel::format("nk_rt::List<{}>{{}}", ec);
        return keel::format("[&]() {{ const {} _li[] = {{{}}}; return nk_rt::List<{}>::fromItems(keel::ArrayRef<{}>(_li, sizeof(_li)/sizeof(_li[0]))); }}()", ec, items, ec, ec);
    }
    if (name == "box") {
        const auto *info = ctx.exprInfo(callExpr);
        const TypeId elTy = (info && ctx.plan.prog->types.get(info->type).kind == SemTypeKind::Box)
            ? ctx.plan.prog->types.get(info->type).elemType : kTypeAny;
        const bool *tr = ctx.plan.typeTraceable.get(elTy);
        return keel::format("{}<{}>({})", (tr && *tr) ? "keel::make_traceable_rc" : "keel::make_rc",
                            ctx.cppType(elTy), argExpr(ctx, callExpr, 0u));
    }
    if (name == "unwrapOr") return keel::format("nk_rt::unwrapOr({}, {})", argExpr(ctx, callExpr, 0u), argExpr(ctx, callExpr, 1u));
    if (name == "numel")    return keel::format("nk_rt::numel({})", argExpr(ctx, callExpr, 0u));
    if (name == "ndims")    return keel::format("nk_rt::ndims({})", argExpr(ctx, callExpr, 0u));
    if (name == "isempty")  return keel::format("nk_rt::isEmpty({})", argExpr(ctx, callExpr, 0u));
    if (name == "size") {
        if (argNode(callExpr, 1u))
            return keel::format("nk_rt::sizeDim({}, keel::as<keel::i64>({}))", argExpr(ctx, callExpr, 0u), argExpr(ctx, callExpr, 1u));
        return keel::format("nk_rt::sizeVec({})", argExpr(ctx, callExpr, 0u));
    }
    if (name == "reshape") {
        keel::String dims;
        if (!callExpr->argRows.empty()) {
            for (keel::usize i = 1u; i < callExpr->argRows[0].args.size(); ++i) {
                if (i > 1u) dims.append(", ");
                keel::format_into(dims, "keel::as<keel::usize>({})", emitExpr(ctx, callExpr->argRows[0].args[i].value.get()));
            }
        }
        return keel::format("[&]() {{ const keel::usize _rs[] = {{{}}}; return nk_rt::reshape({}, keel::ArrayRef<keel::usize>(_rs, sizeof(_rs)/sizeof(_rs[0]))); }}()",
                            dims, argExpr(ctx, callExpr, 0u));
    }
    if (name == "scalar")   return keel::format("nk_rt::scalar({})", argExpr(ctx, callExpr, 0u));
    if (name == "str")      return keel::format("nk_rt::formatVal({})", argExpr(ctx, callExpr, 0u));
    if (name == "fmt") {
        const Expr *f0 = argNode(callExpr, 0u);
        keel::String fStr = (f0 && f0->kind == ExprKind::StringLit)
            ? escapeStr(f0->strVal.as_ref()) : keel::format("({}).as_ref()", argExpr(ctx, callExpr, 0u));
        keel::String rest;
        if (!callExpr->argRows.empty()) {
            for (keel::usize i = 1u; i < callExpr->argRows[0].args.size(); ++i) {
                const Expr *an = callExpr->argRows[0].args[i].value.get();
                const TypeId at = ctx.effectiveType(an);
                const keel::String ae = emitExpr(ctx, an);
                rest.append(", ");
                if (isFmtDirectScalarOrStr(ctx.plan.prog->types, at)) {
                    if (at == kTypeStr) keel::format_into(rest, "({}).as_ref()", ae);
                    else rest.append(ae.as_ref());
                } else {
                    keel::format_into(rest, "nk_rt::formatVal({})", ae);
                }
            }
        }
        return keel::format("keel::format({}{})", fStr, rest);
    }
    if (name == "where")    return keel::format("nk_rt::where({}, {}, {})", argExpr(ctx, callExpr, 0u), argExpr(ctx, callExpr, 1u), argExpr(ctx, callExpr, 2u));
    if (name == "sum" || name == "anyof" || name == "allof") {
        keel::String fused;
        if (tryEmitFusedReduction(ctx, name, argNode(callExpr, 0u), fused)) return fused;
        if (name == "sum")   return keel::format("rt::fn_sum_all({})", argExpr(ctx, callExpr, 0u));
        if (name == "anyof") return keel::format("rt::fn_any_all({})", argExpr(ctx, callExpr, 0u));
        return keel::format("rt::fn_all_all({})", argExpr(ctx, callExpr, 0u));
    }
    if (name == "error") {
        if (argNode(callExpr, 1u))
            return keel::format("nk_rt::raiseError({}, {})", argExpr(ctx, callExpr, 0u), argExpr(ctx, callExpr, 1u));
        return keel::format("nk_rt::raiseError(\"nk:error\", {})", argExpr(ctx, callExpr, 0u));
    }
    if (name == "assert") {
        const keel::String msg = argExpr(ctx, callExpr, 1u, "message");
        return keel::format("[&]() {{ if (!({})) nk_rt::raiseError(\"nk:assert\", {}); }}()",
                            argExpr(ctx, callExpr, 0u),
                            msg.empty() ? keel::StringRef("\"Assertion failed\"") : msg.as_ref());
    }
    if (name == "print") {
        keel::String out = keel::String::from("[&]() { ");
        if (!callExpr->argRows.empty()) {
            for (keel::usize i = 0u; i < callExpr->argRows[0].args.size(); ++i) {
                if (i > 0u) out.append("keel::print(\" \"); ");
                keel::format_into(out, "keel::print(\"{{}}\", nk_rt::formatVal({})); ", emitExpr(ctx, callExpr->argRows[0].args[i].value.get()));
            }
        }
        out.append("keel::println(\"\"); }()");
        return out;
    }
    if (name == "isa") {
        const auto *info = ctx.exprInfo(callExpr);
        if (info && info->staticIsaKnown) return keel::String::from(info->staticIsaResult ? "true" : "false");
        return keel::String::from("true");
    }
    if (name == "swapelems" && argNode(callExpr, 2u))
        return keel::format("nk_rt::swapElems1D({}, {}, {})", argExpr(ctx, callExpr, 0u), argExpr(ctx, callExpr, 1u), argExpr(ctx, callExpr, 2u));
    if (name == "sin" || name == "cos" || name == "tan" || name == "exp" || name == "log"
        || name == "log2" || name == "log10" || name == "sqrt" || name == "abs"
        || name == "floor" || name == "ceil" || name == "round" || name == "real" || name == "imag") {
        const Expr *a0 = argNode(callExpr, 0u);
        if (ctx.isMatType(ctx.effectiveType(a0)))
            return keel::format("rt::fn_{}({})", name, argExpr(ctx, callExpr, 0u));
        return keel::format("keel::{}({})", name, argExpr(ctx, callExpr, 0u));
    }
    if (name == "f64" || name == "f32" || name == "i64" || name == "i32" || name == "i16" || name == "i8"
        || name == "u64" || name == "u32" || name == "u16" || name == "u8") {
        const Expr *a0 = argNode(callExpr, 0u);
        const keel::String target = keel::format("keel::{}", name);
        if (ctx.isMatType(ctx.effectiveType(a0)))
            return keel::format("rt::castVal<{}>({})", target, argExpr(ctx, callExpr, 0u));
        return keel::format("keel::as<{}>({})", target, argExpr(ctx, callExpr, 0u));
    }
    return {};
}

} // namespace numkit::nk_lang::codegen
