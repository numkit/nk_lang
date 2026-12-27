// src/codegen/aot_emit_calls.cpp — Borrowing/Rc pinning, named/default calls & broadcast .().

#include "aot_internal.hpp"

#include <keel/format.h>
#include <keel/hash.h>

namespace numkit::nk_lang::codegen {

namespace {

keel::u64 modNameKey(ModuleId m, keel::StringRef n) noexcept {
    return (keel::as<keel::u64>(m) << 32) | (keel::fnv1a64_chars(n.data(), n.size()) & 0xFFFFFFFFULL);
}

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

keel::String emitBorrowExprForCall(EmitCtx &ctx, const Expr *lval, keel::Array<keel::String> &prelude) {
    if (!lval) return {};
    const TypePool &types = ctx.plan.prog->types;
    // Case 1: `&container[idx]` (including `&(*boxCell)[idx]`).
    if (lval->kind == ExprKind::Index && lval->lhs) {
        const Expr *cont = lval->lhs.get();
        const Expr *unwrapped = cont;
        bool throughBox = false;
        if (cont->kind == ExprKind::Unary && cont->unaryOp == UnaryOp::Deref && cont->lhs) {
            const auto *ci = ctx.exprInfo(cont->lhs.get());
            if (ci && ci->type < types.typeCount() && types.get(ci->type).kind == SemTypeKind::Box) {
                unwrapped = cont->lhs.get();
                throughBox = true;
            }
        }
        const auto *bi = ctx.exprInfo(cont);
        if (bi && bi->type < types.typeCount()) {
            const auto &bt = types.get(bi->type);
            keel::String baseExpr;
            if (throughBox) {
                const keel::String pinRc = ctx.fresh("_rcp");
                prelude.push_back(keel::format("auto {} = {};", pinRc, emitExpr(ctx, unwrapped)));
                baseExpr = keel::format("(*{})", pinRc);
            } else {
                baseExpr = emitExpr(ctx, cont);
            }
            const keel::String guard = ctx.fresh("_pin");
            if (bt.kind == SemTypeKind::List && lval->indices.size() == 1u) {
                prelude.push_back(keel::format("nk_rt::ListPinGuard<{}> {}({});", ctx.cppType(bt.elemType), guard, baseExpr));
                return keel::format("{}.at1Mut({})", baseExpr, emitExpr(ctx, lval->indices[0].get()));
            }
            if (bt.kind == SemTypeKind::Dict && lval->indices.size() == 1u) {
                prelude.push_back(keel::format("nk_rt::DictPinGuard<{}, {}> {}({});", ctx.cppType(bt.elemType), ctx.cppType(bt.valType), guard, baseExpr));
                return keel::format("{}.atMutExisting({})", baseExpr, emitExpr(ctx, lval->indices[0].get()));
            }
            if (bt.kind == SemTypeKind::Mat && lval->indices.size() == 1u) {
                prelude.push_back(keel::format("nk_rt::TensorPinGuard<{}> {}({});", ctx.cppType(bt.elemType), guard, baseExpr));
                return keel::format("{}.at1Mut(keel::as<keel::f64>({}))", baseExpr, emitExpr(ctx, lval->indices[0].get()));
            }
            if (bt.kind == SemTypeKind::Mat && lval->indices.size() == 2u) {
                prelude.push_back(keel::format("nk_rt::TensorPinGuard<{}> {}({});", ctx.cppType(bt.elemType), guard, baseExpr));
                return keel::format("{}.at2Mut(keel::as<keel::f64>({}), keel::as<keel::f64>({}))",
                                    baseExpr, emitExpr(ctx, lval->indices[0].get()), emitExpr(ctx, lval->indices[1].get()));
            }
        }
    }
    // Case 2: intermediate box<T> Rc pinning (`&cell.field` or `&*cell`).
    if (lval->kind == ExprKind::FieldAccess && lval->lhs) {
        keel::Array<const Expr *> chain;
        const Expr *cur = lval;
        while (cur && cur->kind == ExprKind::FieldAccess) { chain.push_back(cur); cur = cur->lhs.get(); }
        bool anyBox = false;
        for (const Expr *step : chain) {
            const auto *si = ctx.exprInfo(step->lhs.get());
            if (si && si->type < types.typeCount() && types.get(si->type).kind == SemTypeKind::Box) { anyBox = true; break; }
        }
        if (anyBox) {
            keel::String acc = emitExpr(ctx, cur);
            for (keel::usize i = chain.size(); i > 0u; --i) {
                const Expr *step = chain[i - 1u];
                const auto *si = ctx.exprInfo(step->lhs.get());
                const bool isBox = si && si->type < types.typeCount() && types.get(si->type).kind == SemTypeKind::Box;
                const bool isOpt = si && si->type < types.typeCount() && types.get(si->type).kind == SemTypeKind::Opt;
                if (isBox) {
                    const keel::String pinRc = ctx.fresh("_rcp");
                    prelude.push_back(keel::format("auto {} = {};", pinRc, acc));
                    acc = keel::format("(*{}).{}", pinRc, sanitizeIdent(step->strVal.as_ref()));
                } else if (isOpt) {
                    acc = keel::format("({}).value().{}", acc, sanitizeIdent(step->strVal.as_ref()));
                } else {
                    acc = keel::format("({}).{}", acc, sanitizeIdent(step->strVal.as_ref()));
                }
            }
            return acc;
        }
    }
    if (lval->kind == ExprKind::Unary && lval->unaryOp == UnaryOp::Deref && lval->lhs) {
        const auto *bi = ctx.exprInfo(lval->lhs.get());
        if (bi && bi->type < types.typeCount() && types.get(bi->type).kind == SemTypeKind::Box) {
            const keel::String pinRc = ctx.fresh("_rcp");
            prelude.push_back(keel::format("auto {} = {};", pinRc, emitExpr(ctx, lval->lhs.get())));
            return keel::format("(*{})", pinRc);
        }
    }
    return emitExpr(ctx, lval);
}

keel::String emitFnRefArg(EmitCtx &ctx, const Expr *argVal) {
    if (!argVal) return {};
    if (argVal->kind == ExprKind::Ident && ctx.mod && !ctx.findLocal(argVal->strVal.as_ref())) {
        if (const keel::usize *fi = ctx.plan.fnByModName.get(modNameKey(ctx.mod->id, argVal->strVal.as_ref()))) {
            const auto &fm = ctx.plan.fns[*fi];
            if (!ctx.plan.requiresUi) return fm.cppName.clone();
            const TypePool &types = ctx.plan.prog->types;
            keel::String ps, cs;
            cs.append(ctx.uiHostExpr.empty() ? "_uiHost" : ctx.uiHostExpr.as_ref());
            if (fm.fnType != kTypeInvalid && types.get(fm.fnType).kind == SemTypeKind::Fn) {
                const auto &ft = types.get(fm.fnType);
                for (keel::usize i = 0u; i < ft.fnParams.size(); ++i) {
                    if (i > 0u) ps.append(", ");
                    keel::format_into(ps, "{} _p{}", ctx.cppType(ft.fnParams[i].type), i);
                    keel::format_into(cs, ", _p{}", i);
                }
            }
            return keel::format("[&]({}) {{ return {}({}); }}", ps, fm.cppName, cs);
        }
    }
    return emitExpr(ctx, argVal);
}

keel::String emitUserCall(EmitCtx &ctx, const AotFnMeta &fm, const Expr *callExpr,
                          const Expr *selfRecvExpr) {
    const TypePool &types = ctx.plan.prog->types;
    const SemType *ft = (fm.fnType != kTypeInvalid && fm.fnType < types.typeCount())
        ? &types.get(fm.fnType) : nullptr;
    const keel::usize startP = (fm.ownerStruct != kTypeInvalid && (fm.takesSelf || fm.takesSelfRef)) ? 1u : 0u;
    const keel::usize totalP = fm.fnLit ? fm.fnLit->params.size() : 0u;
    const keel::usize userP = (totalP >= startP) ? (totalP - startP) : 0u;

    keel::Array<const Expr *> boundArgs;
    boundArgs.resize(userP, nullptr);
    if (callExpr && !callExpr->argRows.empty()) {
        const auto &args = callExpr->argRows[0].args;
        keel::usize pos = 0u;
        for (const auto &a : args) {
            if (!a.name.empty() && fm.fnLit) {
                for (keel::usize pi = 0u; pi < userP; ++pi) {
                    if (fm.fnLit->params[startP + pi].name == a.name) { boundArgs[pi] = a.value.get(); break; }
                }
            } else if (pos < userP) {
                boundArgs[pos++] = a.value.get();
            }
        }
    }

    keel::Array<keel::String> prelude;
    keel::String callArgs;
    if (ctx.plan.requiresUi) callArgs.append(ctx.uiHostExpr.empty() ? "_uiHost" : ctx.uiHostExpr.as_ref());
    if (selfRecvExpr && fm.ownerStruct != kTypeInvalid && (fm.takesSelf || fm.takesSelfRef)) {
        if (!callArgs.empty()) callArgs.append(", ");
        if (fm.takesSelfRef) {
            callArgs.append(emitBorrowExprForCall(ctx, selfRecvExpr, prelude).as_ref());
        } else {
            const auto *si = ctx.exprInfo(selfRecvExpr);
            const bool selfIsBox = si && si->type < types.typeCount()
                && types.get(si->type).kind == SemTypeKind::Box;
            const keel::String sr = emitExpr(ctx, selfRecvExpr);
            if (selfIsBox) keel::format_into(callArgs, "(*({}))", sr);
            else callArgs.append(sr.as_ref());
        }
    }
    for (keel::usize pi = 0u; pi < userP; ++pi) {
        if (!callArgs.empty()) callArgs.append(", ");
        const keel::usize fpi = startP + pi;
        const TypeId pTy = (ft && ft->kind == SemTypeKind::Fn && fpi < ft->fnParams.size())
            ? ft->fnParams[fpi].type : kTypeInvalid;
        const bool pIsRef = (pTy != kTypeInvalid && pTy < types.typeCount() && types.get(pTy).kind == SemTypeKind::Ref);
        const bool pIsFnRef = pIsRef && types.get(types.get(pTy).elemType).kind == SemTypeKind::Fn;
        const Expr *av = boundArgs[pi];
        keel::String exprStr;
        if (av) {
            if (pIsFnRef) {
                exprStr = emitFnRefArg(ctx, av);
            } else if (pIsRef && av->kind == ExprKind::Unary && av->unaryOp == UnaryOp::Borrow) {
                exprStr = emitBorrowExprForCall(ctx, av->lhs.get(), prelude);
                const TypeId innerTy = types.get(pTy).elemType;
                if (innerTy < types.typeCount() && types.get(innerTy).kind == SemTypeKind::Mat) {
                    const auto &mt = types.get(innerTy);
                    if (mt.dims.size() >= 2u) {
                        bool needsChk = (mt.dims.size() >= 3u);
                        keel::String dc;
                        for (keel::usize k = 0u; k < mt.dims.size(); ++k) {
                            if (k > 0u) dc.append(", ");
                            if (mt.dims[k].kind == ShapeDimKind::Fixed && mt.dims[k].fixedVal >= 0) {
                                needsChk = true;
                                keel::format_into(dc, "{}LL", mt.dims[k].fixedVal);
                            } else {
                                dc.append("-1LL");
                            }
                        }
                        if (needsChk) {
                            const keel::String dv = ctx.fresh("_ed");
                            prelude.push_back(keel::format("const keel::i64 {}[] = {{{}}}; nk_rt::checkShape({}, {}u, {});",
                                                           dv, dc, exprStr, mt.dims.size(), dv));
                        }
                    }
                }
            } else if (pIsRef) {
                exprStr = emitExpr(ctx, av);
            } else {
                exprStr = ctx.wrapShapeCheck(emitExpr(ctx, av).as_ref(), pTy);
            }
        } else if (fm.fnLit && fm.fnLit->params[fpi].defaultExpr) {
            EmitCtx sub = ctx.forkSubCtx();
            sub.mod = fm.mod; sub.mono = fm.mono;
            exprStr = ctx.wrapShapeCheck(emitExpr(sub, fm.fnLit->params[fpi].defaultExpr.get()).as_ref(), pTy);
            ctx.tmpSeq = sub.tmpSeq;
        } else {
            exprStr = keel::String::from("{}");
        }
        callArgs.append(exprStr.as_ref());
    }

    keel::String call = keel::format("{}({})", fm.cppName, callArgs);
    if (prelude.empty()) return call;
    keel::String out = keel::String::from("[&]() { ");
    for (const auto &ps : prelude) { out.append(ps.as_ref()); out.push_back(' '); }
    keel::format_into(out, "return {}; }}()", call);
    return out;
}

keel::String emitBroadcastCall(EmitCtx &ctx, const Expr *e) {
    const TypePool &types = ctx.plan.prog->types;
    const auto *info = ctx.exprInfo(e);
    const TypeId outTy = info ? info->type : kTypeInvalid;
    const SemType *outSem = (outTy != kTypeInvalid && outTy < types.typeCount()) ? &types.get(outTy) : nullptr;
    const bool outIsList = (outSem && outSem->kind == SemTypeKind::List);
    const keel::String outElem = (outSem && (outSem->kind == SemTypeKind::Mat || outSem->kind == SemTypeKind::List))
        ? ctx.cppType(outSem->elemType) : keel::String::from("keel::f64");

    if (e->lhs && e->lhs->kind == ExprKind::FieldAccess) {
        const Expr *fa = e->lhs.get();
        const auto *bi = ctx.exprInfo(fa->lhs.get());
        if (bi && bi->type < types.typeCount()) {
            const SemType &bt = types.get(bi->type);
            const TypeId elTy = (bt.kind == SemTypeKind::Mat || bt.kind == SemTypeKind::List)
                ? bt.elemType : bi->type;
            if (const keel::usize *fi = ctx.plan.methodByStructName.get(modNameKey(elTy, fa->strVal.as_ref()))) {
                const auto &fm = ctx.plan.fns[*fi];
                const keel::String recvStr = emitExpr(ctx, fa->lhs.get());
                keel::String extraArgs;
                if (!e->argRows.empty()) {
                    for (const auto &a : e->argRows[0].args)
                        keel::format_into(extraArgs, ", {}", emitExpr(ctx, a.value.get()));
                }
                const keel::String uiArg = ctx.plan.requiresUi
                    ? keel::format("{}, ", ctx.uiHostExpr.empty() ? "_uiHost" : ctx.uiHostExpr.as_ref()) : keel::String{};
                if (bt.kind == SemTypeKind::List || outIsList) {
                    return keel::format(
                        "[&]() {{ const auto &_br = {}; nk_rt::List<{}> _bo; for (keel::usize _bi = 0u; _bi < _br.len(); ++_bi) _bo.push({}({}_br[_bi]{})); return _bo; }}()",
                        recvStr, outElem, fm.cppName, uiArg, extraArgs);
                }
                return keel::format(
                    "[&]() {{ const auto &_br = {}; auto _bo = nk_rt::uninit<{}>(_br.dims.as_ref()); _bo.explicitRank = _br.explicitRank; const keel::usize _bn = _br.numel(); for (keel::usize _bi = 0u; _bi < _bn; ++_bi) _bo.rawMut()[_bi] = {}({}_br.raw()[_bi]{}); return _bo; }}()",
                    recvStr, outElem, fm.cppName, uiArg, extraArgs);
            }
        }
    }

    const keel::usize nArgs = e->argRows.empty() ? 0u : e->argRows[0].args.size();
    keel::String calleeName;
    if (e->lhs && e->lhs->kind == ExprKind::Ident) {
        const keel::StringRef nm = e->lhs->strVal.as_ref();
        if (info && info->monomorphId != kInvalidId) {
            if (const keel::usize *fi = ctx.plan.fnByMonoId.get(info->monomorphId))
                calleeName = ctx.plan.fns[*fi].cppName.clone();
        }
        if (calleeName.empty() && ctx.mod) {
            if (const keel::usize *fi = ctx.plan.fnByModName.get(modNameKey(ctx.mod->id, nm)))
                calleeName = ctx.plan.fns[*fi].cppName.clone();
        }
        if (calleeName.empty() && (nm == "sin" || nm == "cos" || nm == "tan" || nm == "exp" || nm == "log"
            || nm == "log2" || nm == "log10" || nm == "sqrt" || nm == "abs" || nm == "floor" || nm == "ceil"
            || nm == "round" || nm == "real" || nm == "imag" || nm == "atan2" || nm == "hypot" || nm == "mod")) {
            calleeName = keel::format("keel::{}", nm);
        }
        if (calleeName.empty()) calleeName = emitExpr(ctx, e->lhs.get());
    } else {
        calleeName = emitExpr(ctx, e->lhs.get());
    }

    keel::String body = keel::String::from("[&]() { ");
    keel::Array<keel::String> tmpVars;
    keel::Array<bool> isUnpacked, isRange;
    keel::String shapeInit;
    for (keel::usize i = 0u; i < nArgs; ++i) {
        const Expr *av = e->argRows[0].args[i].value.get();
        const auto *ai = ctx.exprInfo(av);
        const bool isRg = (av && av->kind == ExprKind::Range)
            || (ai && ai->type < types.typeCount() && types.get(ai->type).kind == SemTypeKind::Range);
        const bool isMat = isRg || ctx.isMatType(ctx.effectiveType(av));
        const bool isLst = ai && ai->type < types.typeCount() && types.get(ai->type).kind == SemTypeKind::List;
        const bool maskBit = info && ((info->unpackedArgMask & (1ULL << (i < 63u ? i : 63u))) != 0ULL);
        const bool unp = maskBit || isMat || isLst;
        keel::String tv = keel::format("_ba_{}", i);
        if (isRg) {
            keel::format_into(body, "const auto {} = {}; ", tv, emitExpr(ctx, av));
            if (shapeInit.empty())
                keel::format_into(shapeInit, "keel::SmallArray<keel::usize, 4> _bsh; _bsh.push_back(1u); _bsh.push_back({}.numel()); ", tv);
            else
                keel::format_into(shapeInit, "{{ const keel::usize _rs[2] = {{1u, {}.numel()}}; _bsh = rt::broadcastDimsNd(_bsh.as_ref(), keel::ArrayRef<keel::usize>(_rs, 2u)); }} ", tv);
        } else {
            keel::format_into(body, "const auto &{} = {}; ", tv, emitExpr(ctx, av));
            if (unp && isMat) {
                if (shapeInit.empty())
                    keel::format_into(shapeInit, "keel::SmallArray<keel::usize, 4> _bsh; for (keel::usize _k = 0u; _k < {}.dims.size(); ++_k) _bsh.push_back({}.dims[_k]); ", tv, tv);
                else
                    keel::format_into(shapeInit, "_bsh = rt::broadcastDimsNd(_bsh.as_ref(), {}.dims.as_ref()); ", tv);
            }
        }
        tmpVars.push_back(keel::move(tv)); isUnpacked.push_back(unp); isRange.push_back(isRg);
    }

    if (outIsList) {
        keel::String lenExpr = keel::String::from("0u");
        for (keel::usize i = 0u; i < nArgs; ++i) if (isUnpacked[i]) { lenExpr = keel::format("{}.len()", tmpVars[i]); break; }
        keel::format_into(body, "nk_rt::List<{}> _bo; const keel::usize _bn = {}; for (keel::usize _bi = 0u; _bi < _bn; ++_bi) _bo.push({}(", outElem, lenExpr, calleeName);
        for (keel::usize i = 0u; i < nArgs; ++i) {
            if (i > 0u) body.append(", ");
            if (isUnpacked[i]) keel::format_into(body, "{}[_bi]", tmpVars[i]);
            else body.append(tmpVars[i].as_ref());
        }
        body.append(")); return _bo; }()");
        return body;
    }

    if (shapeInit.empty()) shapeInit = keel::String::from("keel::SmallArray<keel::usize, 4> _bsh; _bsh.push_back(1u); _bsh.push_back(1u); ");
    body.append(shapeInit.as_ref());
    keel::format_into(body, "auto _bo = nk_rt::uninit<{}>(_bsh.as_ref()); const keel::usize _bn = _bo.numel(); for (keel::usize _bi = 0u; _bi < _bn; ++_bi) {{ ", outElem);
    keel::String callArgs;
    if (ctx.plan.requiresUi) callArgs.append(ctx.uiHostExpr.empty() ? "_uiHost" : ctx.uiHostExpr.as_ref());
    for (keel::usize i = 0u; i < nArgs; ++i) {
        if (!callArgs.empty()) callArgs.append(", ");
        if (!isUnpacked[i]) callArgs.append(tmpVars[i].as_ref());
        else if (isRange[i]) keel::format_into(callArgs, "{}.at0(({}.numel() == 1u) ? 0u : (_bi % {}.numel()))", tmpVars[i], tmpVars[i], tmpVars[i]);
        else {
            const keel::String ix = keel::format("_bx_{}", i);
            keel::format_into(body, "keel::usize {} = 0u; if ({}.numel() > 1u) {{ keel::usize _rem = _bi, _st = 1u; for (keel::usize _k = 0u; _k < _bsh.size(); ++_k) {{ const keel::usize _c = _rem % _bsh[_k]; _rem /= _bsh[_k]; const keel::usize _dk = {}.dim(_k); {} += (_dk == 1u ? 0u : _c) * _st; _st *= _dk; }} }} ",
                              ix, tmpVars[i], tmpVars[i], ix);
            keel::format_into(callArgs, "{}.raw()[{}]", tmpVars[i], ix);
        }
    }
    keel::format_into(body, "_bo.rawMut()[_bi] = {}({}); }} return _bo; }}()", calleeName, callArgs);
    return body;
}

} // namespace

bool emitLocalBorrowDecl(EmitCtx &ctx, keel::StringRef vName, TypeId ty, const Expr *rhs) {
    if (!rhs || rhs->kind != ExprKind::Unary || rhs->unaryOp != UnaryOp::Borrow || !rhs->lhs) return false;
    keel::Array<keel::String> prelude;
    const keel::String refExpr = emitBorrowExprForCall(ctx, rhs->lhs.get(), prelude);
    for (const auto &ps : prelude) ctx.line(ps);
    const keel::String vcpp = ctx.sanitize(vName);
    const TypePool &types = ctx.plan.prog->types;
    const TypeId innerTy = (ty != kTypeInvalid && ty < types.typeCount() && types.get(ty).kind == SemTypeKind::Ref)
        ? types.get(ty).elemType : ty;
    ctx.line(keel::format("auto &{} = {};", vcpp, refExpr));
    ctx.pushLocal(vName, vcpp.as_ref(), innerTy, true, false, false, true, ctx.scopeDepth);
    return true;
}

keel::String emitCallOrBroadcast(EmitCtx &ctx, const Expr *e) {
    if (e->isBroadcast) return emitBroadcastCall(ctx, e);
    const auto *info = ctx.exprInfo(e);

    if (e->lhs && e->lhs->kind == ExprKind::FieldAccess) {
        const Expr *fa = e->lhs.get();
        if (fa->lhs && fa->lhs->kind == ExprKind::Ident) {
            const keel::StringRef objNm = fa->lhs->strVal.as_ref();
            if (objNm == "ui") {
                keel::String uo;
                if (emitUiCall(ctx, fa->strVal.as_ref(), e, nullptr, uo)) return uo;
            }
            if (objNm == "json" || objNm == "bin" || objNm == "dsp" || objNm == "signal")
                return emitStdCall(ctx, objNm, fa->strVal.as_ref(), e);
            if (objNm == "task" || objNm == "ffi") {
                keel::String tfo;
                if (emitTaskOrFfiCall(ctx, objNm, fa->strVal.as_ref(), e, tfo)) return tfo;
            }
            if (const auto *loc = ctx.findLocal(objNm); loc && loc->cppName == "_cv") {
                keel::String co;
                if (emitCanvasCall(ctx, loc->cppName.as_ref(), fa->strVal.as_ref(), e, co)) return co;
            }
            if (ctx.mod) {
                if (const SymbolId *sid = ctx.mod->allTopSymbols.get(objNm)) {
                    const Symbol &sym = ctx.mod->symbols[*sid];
                    if (sym.kind == SymbolKind::ModuleImport) {
                        if (sym.targetModuleId < ctx.plan.prog->modules.size()) {
                            const auto &dep = ctx.plan.prog->modules[sym.targetModuleId];
                            if (dep.kind == ModuleKind::StdBuiltin) {
                                const keel::StringRef cp = dep.canonicalPath.as_ref();
                                if (cp == "ui") {
                                    keel::String uo;
                                    if (emitUiCall(ctx, fa->strVal.as_ref(), e, nullptr, uo)) return uo;
                                }
                                if (cp == "json" || cp == "bin" || cp == "dsp" || cp == "signal")
                                    return emitStdCall(ctx, cp, fa->strVal.as_ref(), e);
                                if (cp == "task" || cp == "ffi") {
                                    keel::String tfo;
                                    if (emitTaskOrFfiCall(ctx, cp, fa->strVal.as_ref(), e, tfo)) return tfo;
                                }
                            }
                        }
                        if (const keel::usize *fi = ctx.plan.fnByModName.get(modNameKey(sym.targetModuleId, fa->strVal.as_ref())))
                            return emitUserCall(ctx, ctx.plan.fns[*fi], e, nullptr);
                    } else if (sym.kind == SymbolKind::StructType && sym.type != kTypeInvalid) {
                        if (const keel::usize *fi = ctx.plan.methodByStructName.get(modNameKey(sym.type, fa->strVal.as_ref())))
                            return emitUserCall(ctx, ctx.plan.fns[*fi], e, nullptr);
                    }
                }
            }
        }
        const auto *bi = ctx.exprInfo(fa->lhs.get());
        if (bi) {
            TypeId bTy = bi->type;
            const auto &bt = ctx.plan.prog->types.get(bTy);
            if (bt.kind == SemTypeKind::Ref || bt.kind == SemTypeKind::Box || bt.kind == SemTypeKind::Opt)
                bTy = bt.elemType;
            const auto &eff = ctx.plan.prog->types.get(bTy);
            const keel::StringRef meth = fa->strVal.as_ref();
            const keel::String rawBase = emitExpr(ctx, fa->lhs.get());
            const keel::String base = (bt.kind == SemTypeKind::Box) ? keel::format("(*({}))", rawBase)
                                    : (bt.kind == SemTypeKind::Opt) ? keel::format("({}).value()", rawBase)
                                                                      : rawBase.clone();
            if (eff.kind == SemTypeKind::ExtHandle) {
                keel::String tmo;
                if (emitTaskOrFfiMethod(ctx, eff, base, meth, e, tmo)) return tmo;
            }
            if (eff.kind == SemTypeKind::List) {
                if (meth == "push")    return keel::format("{}.push({})", base, argExpr(ctx, e, 0u));
                if (meth == "pop")     return keel::format("{}.pop()", base);
                if (meth == "clear")   return keel::format("{}.clear()", base);
                if (meth == "swap")    return keel::format("{}.swapElems({}, {})", base, argExpr(ctx, e, 0u), argExpr(ctx, e, 1u));
                if (meth == "len")     return keel::format("keel::as<keel::i64>({}.len())", base);
                if (meth == "isEmpty") return keel::format("{}.isEmpty()", base);
            }
            if (eff.kind == SemTypeKind::Dict) {
                if (meth == "set")     return keel::format("{}.set({}, {})", base, argExpr(ctx, e, 0u), argExpr(ctx, e, 1u));
                if (meth == "get")     return keel::format("{}.get({})", base, argExpr(ctx, e, 0u));
                if (meth == "tryGet")  return keel::format("{}.tryGet({})", base, argExpr(ctx, e, 0u));
                if (meth == "has")     return keel::format("{}.has({})", base, argExpr(ctx, e, 0u));
                if (meth == "remove")  return keel::format("{}.remove({})", base, argExpr(ctx, e, 0u));
                if (meth == "clear")   return keel::format("{}.clear()", base);
                if (meth == "len")     return keel::format("keel::as<keel::i64>({}.len())", base);
                if (meth == "isEmpty") return keel::format("{}.isEmpty()", base);
            }
            if (eff.kind == SemTypeKind::Str) {
                if (meth == "byteLen")    return keel::format("keel::as<keel::i64>({}.size())", base);
                if (meth == "isEmpty")    return keel::format("{}.empty()", base);
                if (meth == "startsWith") return keel::format("{}.as_ref().starts_with({})", base, argExpr(ctx, e, 0u));
                if (meth == "endsWith")   return keel::format("{}.as_ref().ends_with({})", base, argExpr(ctx, e, 0u));
                if (meth == "contains")   return keel::format("({}.as_ref().find({}) != keel::kInvalidIndex)", base, argExpr(ctx, e, 0u));
                if (meth == "trim")       return keel::format("keel::String::from({}.as_ref().trim())", base);
                if (meth == "indexOf")    return keel::format("nk_rt::strIndexOf({}, {})", base, argExpr(ctx, e, 0u));
                if (meth == "parseF64")   return keel::format("nk_rt::parseF64({})", base);
                if (meth == "parseI64")   return keel::format("nk_rt::parseI64({})", base);
            }
            if (const keel::usize *fi = ctx.plan.methodByStructName.get(modNameKey(bTy, meth)))
                return emitUserCall(ctx, ctx.plan.fns[*fi], e, fa->lhs.get());
        }
    }

    if (e->lhs && e->lhs->kind == ExprKind::Ident) {
        const keel::StringRef nm = e->lhs->strVal.as_ref();
        if (const auto *loc = ctx.findLocal(nm)) {
            keel::String args;
            if (!e->argRows.empty()) {
                for (keel::usize i = 0u; i < e->argRows[0].args.size(); ++i) {
                    if (i > 0u) args.append(", ");
                    args.append(emitExpr(ctx, e->argRows[0].args[i].value.get()).as_ref());
                }
            }
            return keel::format("{}({})", loc->cppName, args);
        }
        const keel::String builtin = emitBuiltinCall(ctx, nm, e);
        if (!builtin.empty()) return builtin.clone();
        if (ctx.mod) {
            if (const SymbolId *sid = ctx.mod->allTopSymbols.get(nm)) {
                const Symbol &sym = ctx.mod->symbols[*sid];
                if ((sym.kind == SymbolKind::StructType || sym.kind == SymbolKind::TypeAlias)
                    && sym.type != kTypeInvalid && ctx.plan.prog->types.get(sym.type).kind == SemTypeKind::Struct) {
                    return emitStructInit(ctx, sym.type, e->argRows.empty() ? keel::ArrayRef<CallArg>{} : e->argRows[0].args.as_ref());
                }
                if (sym.kind == SymbolKind::ModuleImport) {
                    for (const auto &mf : ctx.plan.mfiles) {
                        if (mf.modId == sym.targetModuleId) {
                            keel::String args;
                            if (!e->argRows.empty()) {
                                for (keel::usize i = 0u; i < e->argRows[0].args.size(); ++i) {
                                    if (i > 0u) args.append(", ");
                                    args.append(emitExpr(ctx, e->argRows[0].args[i].value.get()).as_ref());
                                }
                            }
                            return keel::format("{}::{}({})", mf.nsName, mf.cppEntryName, args);
                        }
                    }
                }
            }
        }
        if (info && info->monomorphId != kInvalidId) {
            if (const keel::usize *fi = ctx.plan.fnByMonoId.get(info->monomorphId))
                return emitUserCall(ctx, ctx.plan.fns[*fi], e, nullptr);
        }
        if (ctx.mod) {
            if (const keel::usize *fi = ctx.plan.fnByModName.get(modNameKey(ctx.mod->id, nm)))
                return emitUserCall(ctx, ctx.plan.fns[*fi], e, nullptr);
        }
    }

    keel::String args;
    if (!e->argRows.empty()) {
        for (keel::usize i = 0u; i < e->argRows[0].args.size(); ++i) {
            if (i > 0u) args.append(", ");
            args.append(emitExpr(ctx, e->argRows[0].args[i].value.get()).as_ref());
        }
    }
    return keel::format("{}({})", emitExpr(ctx, e->lhs.get()), args);
}

} // namespace numkit::nk_lang::codegen
