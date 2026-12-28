#include "frontend/resolver_internal.hpp"

#include <keel/format.h>
#include <keel/math.h>

namespace numkit::nk_lang {
namespace {

bool typeUsesParam(const Type *ty, keel::StringRef paramName)
{
    if (!ty) return false;
    if (ty->kind == TypeKind::Named) {
        if (ty->path.size() == 1u && ty->path[0].as_ref() == paramName) return true;
        for (const auto &a : ty->args) {
            if (a.kind == TypeOrDimKind::Type && typeUsesParam(a.typeArg.get(), paramName))
                return true;
        }
        return false;
    }
    if (ty->kind == TypeKind::Ref) return typeUsesParam(ty->innerType.get(), paramName);
    if (ty->kind == TypeKind::Fn) {
        for (const auto &p : ty->fnParams) {
            if (typeUsesParam(p.type.get(), paramName)) return true;
        }
        for (const auto &r : ty->returnTypes) {
            if (typeUsesParam(r.get(), paramName)) return true;
        }
    }
    return false;
}

} // namespace

bool ResolverCtx::evalCompileTimeConst(ModuleId modId, const Expr *e, ConstVal &out,
                                         bool reportErr)
{
    out = ConstVal{};
    if (!e) return false;
    switch (e->kind) {
    case ExprKind::IntLit:
        out.isAdaptableInt = true;
        if (e->intBits <= 0x7FFFFFFFFFFFFFFFULL) {
            out.kind = ConstKind::Int;
            out.i64Val = keel::as<keel::i64>(e->intBits);
        } else {
            out.kind = ConstKind::UInt;
            out.u64Bits = e->intBits;
        }
        return true;
    case ExprKind::FloatLit:
        out.kind = ConstKind::Float;
        out.isAdaptableFloat = true;
        out.f64Real = e->floatVal;
        return true;
    case ExprKind::ImagLit:
        out.kind = ConstKind::Complex;
        out.isAdaptableComplex = true;
        out.f64Imag = e->floatVal;
        return true;
    case ExprKind::BoolLit:
        out.kind = ConstKind::Bool;
        out.boolVal = e->boolVal;
        return true;
    case ExprKind::StringLit:
        out.kind = ConstKind::Str;
        out.strVal = e->strVal.clone(alloc);
        return true;
    case ExprKind::Ident: {
        if (const Symbol *sym = findTopSymbol(modId, e->strVal.as_ref())) {
            if (sym->constVal.kind != ConstKind::None) {
                out.kind = sym->constVal.kind;
                out.isAdaptableInt = sym->constVal.isAdaptableInt;
                out.isAdaptableFloat = sym->constVal.isAdaptableFloat;
                out.isAdaptableComplex = sym->constVal.isAdaptableComplex;
                out.boolVal = sym->constVal.boolVal;
                out.i64Val = sym->constVal.i64Val;
                out.u64Bits = sym->constVal.u64Bits;
                out.f64Real = sym->constVal.f64Real;
                out.f64Imag = sym->constVal.f64Imag;
                out.strVal = sym->constVal.strVal.clone(alloc);
                out.enumType = sym->constVal.enumType;
                return true;
            }
        }
        if (const auto *pc = findPreludeConst(e->strVal.as_ref())) {
            out.kind = ConstKind::Float;
            out.f64Real = pc->val;
            return true;
        }
        return false;
    }
    case ExprKind::Unary: {
        ConstVal v;
        if (!evalCompileTimeConst(modId, e->lhs.get(), v, reportErr)) return false;
        if (e->unaryOp == UnaryOp::Pos) { out = keel::move(v); return true; }
        if (e->unaryOp == UnaryOp::Neg) {
            if (v.kind == ConstKind::Int) { v.i64Val = -v.i64Val; out = keel::move(v); return true; }
            if (v.kind == ConstKind::UInt && v.u64Bits == 0x8000000000000000ULL) {
                v.kind = ConstKind::Int; v.i64Val = (-9223372036854775807LL - 1LL); out = keel::move(v); return true;
            }
            if (v.kind == ConstKind::Float) { v.f64Real = -v.f64Real; out = keel::move(v); return true; }
            if (v.kind == ConstKind::Complex) { v.f64Real = -v.f64Real; v.f64Imag = -v.f64Imag; out = keel::move(v); return true; }
        }
        if (e->unaryOp == UnaryOp::Not && v.kind == ConstKind::Bool) {
            v.boolVal = !v.boolVal; out = keel::move(v); return true;
        }
        return false;
    }
    case ExprKind::Binary: {
        ConstVal a, b;
        if (!evalCompileTimeConst(modId, e->lhs.get(), a, false)
            || !evalCompileTimeConst(modId, e->rhs.get(), b, false))
            return false;
        const bool allLit = (a.isAdaptableInt || a.isAdaptableFloat || a.isAdaptableComplex)
            && (b.isAdaptableInt || b.isAdaptableFloat || b.isAdaptableComplex);
        if (a.kind == ConstKind::Int && b.kind == ConstKind::Int && e->binaryOp != BinaryOp::Div) {
            out.kind = ConstKind::Int;
            out.isAdaptableInt = allLit;
            switch (e->binaryOp) {
            case BinaryOp::Add: out.i64Val = a.i64Val + b.i64Val; return true;
            case BinaryOp::Sub: out.i64Val = a.i64Val - b.i64Val; return true;
            case BinaryOp::Mul: out.i64Val = a.i64Val * b.i64Val; return true;
            default: break;
            }
        }
        auto toReal = [](const ConstVal &v) -> keel::f64 {
            if (v.kind == ConstKind::Int) return keel::as<keel::f64>(v.i64Val);
            if (v.kind == ConstKind::UInt) return keel::as<keel::f64>(v.u64Bits);
            return v.f64Real;
        };
        if ((a.kind == ConstKind::Complex || b.kind == ConstKind::Complex)
            && (e->binaryOp == BinaryOp::Add || e->binaryOp == BinaryOp::Sub)) {
            out.kind = ConstKind::Complex;
            out.isAdaptableComplex = allLit;
            const keel::f64 ar = toReal(a), br = toReal(b);
            const keel::f64 ai = (a.kind == ConstKind::Complex) ? a.f64Imag : 0.0;
            const keel::f64 bi = (b.kind == ConstKind::Complex) ? b.f64Imag : 0.0;
            out.f64Real = (e->binaryOp == BinaryOp::Add) ? (ar + br) : (ar - br);
            out.f64Imag = (e->binaryOp == BinaryOp::Add) ? (ai + bi) : (ai - bi);
            return true;
        }
        if (e->binaryOp == BinaryOp::Add || e->binaryOp == BinaryOp::Sub
            || e->binaryOp == BinaryOp::Mul || e->binaryOp == BinaryOp::Div) {
            const bool isNumA = a.kind == ConstKind::Int || a.kind == ConstKind::UInt || a.kind == ConstKind::Float;
            const bool isNumB = b.kind == ConstKind::Int || b.kind == ConstKind::UInt || b.kind == ConstKind::Float;
            if (isNumA && isNumB) {
                out.kind = ConstKind::Float;
                out.isAdaptableFloat = allLit;
                const keel::f64 ar = toReal(a), br = toReal(b);
                if (e->binaryOp == BinaryOp::Add) out.f64Real = ar + br;
                else if (e->binaryOp == BinaryOp::Sub) out.f64Real = ar - br;
                else if (e->binaryOp == BinaryOp::Mul) out.f64Real = ar * br;
                else out.f64Real = (br != 0.0) ? (ar / br) : keel::kInf;
                return true;
            }
        }
        return false;
    }
    case ExprKind::Call: {
        if (e->lhs && e->lhs->kind == ExprKind::Ident && e->argRows.size() == 1u) {
            const keel::StringRef fn = e->lhs->strVal.as_ref();
            if ((fn == "bitshl" || fn == "bitshr" || fn == "bitand" || fn == "bitor"
                 || fn == "bitxor" || fn == "idiv" || fn == "mod") && e->argRows[0].args.size() == 2u) {
                ConstVal a, b;
                if (evalCompileTimeConst(modId, e->argRows[0].args[0].value.get(), a, false)
                    && evalCompileTimeConst(modId, e->argRows[0].args[1].value.get(), b, false)
                    && a.kind == ConstKind::Int && b.kind == ConstKind::Int) {
                    out.kind = ConstKind::Int;
                    out.isAdaptableInt = a.isAdaptableInt && b.isAdaptableInt;
                    if (fn == "bitshl" && b.i64Val >= 0 && b.i64Val < 64) {
                        out.i64Val = keel::as<keel::i64>(keel::as<keel::u64>(a.i64Val) << b.i64Val);
                        return true;
                    }
                    if (fn == "bitshr" && b.i64Val >= 0 && b.i64Val < 64) {
                        out.i64Val = a.i64Val >> b.i64Val;
                        return true;
                    }
                    if (fn == "bitand") { out.i64Val = a.i64Val & b.i64Val; return true; }
                    if (fn == "bitor")  { out.i64Val = a.i64Val | b.i64Val; return true; }
                    if (fn == "bitxor") { out.i64Val = a.i64Val ^ b.i64Val; return true; }
                    if (fn == "idiv" && b.i64Val != 0) { out.i64Val = a.i64Val / b.i64Val; return true; }
                    if (fn == "mod" && b.i64Val != 0)  { out.i64Val = a.i64Val % b.i64Val; return true; }
                }
            }
        }
        return false;
    }
    default:
        return false;
    }
}

TypeId ResolverCtx::expandAlias(ModuleId modId, SymbolId symId,
                                    keel::ArrayRef<TypeOrDim> args, const Span &sp)
{
    const keel::u64 key = pairKey(modId, symId);
    AliasInfo *ai = aliases.get(key);
    if (!ai) return kTypeInvalid;
    if (ai->state == AliasState::Resolving) {
        emitError(sp, "nk:resolve:type_alias_cycle", "Cyclic type alias definition detected; wrap recursion in a nominal 'struct'");
        return kTypeInvalid;
    }
    if (ai->state == AliasState::Unresolved) {
        ai->state = AliasState::Resolving;
        const Stmt *decl = ai->declStmt;
        keel::Array<keel::String> savedNames;
        keel::Array<keel::u32> savedIds;
        for (const auto &kv : currentTypeParamMap) {
            savedNames.push_back(kv.key.clone());
            savedIds.push_back(kv.value);
        }
        keel::Array<keel::u32> savedCurIds;
        for (keel::u32 v : currentTypeParamIds) savedCurIds.push_back(v);
        currentTypeParamMap.clear();
        currentTypeParamIds.clear();

        if (decl && !decl->typeParams.empty()) {
            for (keel::usize i = 0; i < decl->typeParams.size(); ++i) {
                const keel::StringRef pn = decl->typeParams[i].name.as_ref();
                if (!typeUsesParam(ai->rhsAst, pn)) {
                    emitError(decl->typeParams[i].span, "nk:resolve:unused_type_param",
                              keel::format("Unused type parameter '{}' in alias '{}'", pn, decl->name).as_ref());
                }
                const keel::u32 pid = keel::as<keel::u32>(i);
                currentTypeParamMap.put(keel::String::from(pn), pid);
                currentTypeParamIds.push_back(pid);
            }
        }
        const TypeId bodyTy = resolveTypeAst(modId, ai->rhsAst, true, false, true);
        currentTypeParamMap.clear();
        currentTypeParamIds.clear();
        for (keel::usize i = 0; i < savedNames.size(); ++i)
            currentTypeParamMap.put(keel::move(savedNames[i]), savedIds[i]);
        for (keel::u32 v : savedCurIds) currentTypeParamIds.push_back(v);

        ai->resolvedType = bodyTy;
        ai->state = AliasState::Resolved;
        prog.modules[modId].symbols[symId].type = bodyTy;
    }

    const Stmt *decl = ai->declStmt;
    if (!decl || decl->typeParams.empty()) {
        if (!args.empty()) {
            emitError(sp, "nk:resolve:unexpected_type_args", "Non-generic type alias does not accept '<...>' arguments");
        }
        return ai->resolvedType;
    }
    keel::HashMap<keel::u32, TypeId> tsub;
    keel::HashMap<keel::u32, ShapeDim> dsub;
    for (keel::usize i = 0; i < decl->typeParams.size(); ++i) {
        if (i < args.size()) {
            if (args[i].kind == TypeOrDimKind::Type)
                tsub.put(keel::as<keel::u32>(i), resolveTypeAst(modId, args[i].typeArg.get(), true, false, true));
            else if (args[i].kind == TypeOrDimKind::IntDim)
                dsub.put(keel::as<keel::u32>(i), {ShapeDimKind::Fixed, keel::as<keel::i64>(args[i].intDim), 0u});
            else
                dsub.put(keel::as<keel::u32>(i), {ShapeDimKind::Dynamic, -1, 0u});
        } else if (decl->typeParams[i].hasDefault) {
            const auto &dv = decl->typeParams[i].defaultVal;
            if (dv.kind == TypeOrDimKind::Type)
                tsub.put(keel::as<keel::u32>(i), resolveTypeAst(modId, dv.typeArg.get(), true, false, true));
            else if (dv.kind == TypeOrDimKind::IntDim)
                dsub.put(keel::as<keel::u32>(i), {ShapeDimKind::Fixed, keel::as<keel::i64>(dv.intDim), 0u});
            else
                dsub.put(keel::as<keel::u32>(i), {ShapeDimKind::Dynamic, -1, 0u});
        } else {
            emitError(sp, "nk:resolve:missing_type_arg",
                      keel::format("Missing required type argument '{}' for alias '{}'",
                                   decl->typeParams[i].name, decl->name).as_ref());
        }
    }
    return substituteType(ai->resolvedType, tsub, dsub);
}

TypeId ResolverCtx::resolveTypeAst(ModuleId modId, const Type *tyAst,
                                       bool allowRef, bool allowDynamicRef, bool reportErrors)
{
    if (!tyAst) return kTypeInvalid;
    if (tyAst->kind == TypeKind::NoneType) return kTypeNone;
    if (tyAst->kind == TypeKind::Ref) {
        if (!allowRef && reportErrors) {
            emitError(tyAst->span, "nk:resolve:ref_position",
                      "'ref<T>' is only allowed in function parameters and local borrow aliases");
        }
        if (!tyAst->innerType) {
            if (!allowDynamicRef && reportErrors) {
                emitError(tyAst->span, "nk:resolve:bare_ref", "Expected 'ref<T>' type argument");
            }
            return prog.types.makeRef(kTypeAny, true);
        }
        if (tyAst->innerType->kind == TypeKind::Ref && reportErrors) {
            emitError(tyAst->span, "nk:resolve:nested_ref", "Nested 'ref<ref<T>>' is forbidden");
        }
        const TypeId inner = resolveTypeAst(modId, tyAst->innerType.get(), false, false, reportErrors);
        return prog.types.makeRef(inner, false);
    }
    if (tyAst->kind == TypeKind::Fn) {
        if (!tyAst->hasExplicitParams) return prog.types.makeFn({}, {}, true);
        keel::Array<SemFnParam> ps;
        for (const auto &p : tyAst->fnParams) {
            SemFnParam sp;
            sp.name = p.name.clone(alloc);
            sp.type = resolveTypeAst(modId, p.type.get(), true, true, reportErrors);
            ps.push_back(keel::move(sp));
        }
        keel::SmallArray<TypeId, 2> rs;
        for (const auto &r : tyAst->returnTypes)
            rs.push_back(resolveTypeAst(modId, r.get(), false, false, reportErrors));
        return prog.types.makeFn(ps.as_ref(), rs.as_ref(), false);
    }
    if (tyAst->path.empty()) return kTypeInvalid;
    const keel::StringRef head = tyAst->path[0].as_ref();

    // Active concrete or generic parameter <T>
    if (tyAst->path.size() == 1u && tyAst->args.empty()) {
        if (const TypeId *ct = concreteTypeParams.get(head))
            return *ct;
        if (const keel::u32 *pid = currentTypeParamMap.get(head))
            return prog.types.makeTypeParam(*pid, false);
    }

    // Built-in scalar types
    if (tyAst->path.size() == 1u && tyAst->args.empty()) {
        const TypeId sc = lookupBuiltinScalarType(head);
        if (sc != kTypeInvalid) return sc;
    }

    // Built-in generic constructors
    if (tyAst->path.size() == 1u) {
        auto resolveDimArg = [&](const TypeOrDim &d) -> ShapeDim {
            if (d.kind == TypeOrDimKind::Wildcard) return {ShapeDimKind::Dynamic, -1, 0u};
            if (d.kind == TypeOrDimKind::IntDim) return {ShapeDimKind::Fixed, keel::as<keel::i64>(d.intDim), 0u};
            if (d.typeArg && d.typeArg->kind == TypeKind::Named && d.typeArg->path.size() == 1u) {
                const keel::StringRef nm = d.typeArg->path[0].as_ref();
                if (const ShapeDim *cd = concreteDimParams.get(nm))
                    return *cd;
                if (const keel::u32 *pid = currentTypeParamMap.get(nm))
                    return {ShapeDimKind::Param, -1, *pid};
                if (const Symbol *sym = findTopSymbol(modId, nm)) {
                    if (sym->constVal.kind == ConstKind::Int)
                        return {ShapeDimKind::Fixed, sym->constVal.i64Val, 0u};
                }
            }
            if (d.typeArg && d.typeArg->kind == TypeKind::Named && d.typeArg->path.size() == 2u) {
                if (const Symbol *ms = findTopSymbol(modId, d.typeArg->path[0].as_ref())) {
                    if (ms->kind == SymbolKind::ModuleImport && ms->targetModuleId != kInvalidId) {
                        if (const Symbol *cs = findExportSymbol(ms->targetModuleId, d.typeArg->path[1].as_ref(), d.span, reportErrors)) {
                            if (cs->constVal.kind == ConstKind::Int)
                                return {ShapeDimKind::Fixed, cs->constVal.i64Val, 0u};
                        }
                    }
                }
            }
            return {ShapeDimKind::Dynamic, -1, 0u};
        };

        if (head == "mat") {
            if (tyAst->args.empty()) return prog.types.makeMat(kTypeAny, {});
            const TypeId elem = (tyAst->args[0].kind == TypeOrDimKind::Type)
                ? resolveTypeAst(modId, tyAst->args[0].typeArg.get(), false, false, reportErrors)
                : kTypeAny;
            keel::SmallArray<ShapeDim, 4> dims;
            for (keel::usize i = 1u; i < tyAst->args.size(); ++i)
                dims.push_back(resolveDimArg(tyAst->args[i]));
            if (dims.size() == 1u && reportErrors) {
                emitError(tyAst->span, "nk:resolve:mat_min_dims",
                          "Matrix shape in 'mat<T, R, C, ...>' requires at least 2 axes");
            }
            return prog.types.makeMat(elem, dims.as_ref());
        }
        if (head == "list") {
            const TypeId el = tyAst->args.empty() ? kTypeAny
                : resolveTypeAst(modId, tyAst->args[0].typeArg.get(), false, false, reportErrors);
            return prog.types.makeList(el);
        }
        if (head == "dict") {
            if (tyAst->args.empty()) return prog.types.makeDict(kTypeAny, kTypeAny);
            const TypeId k = resolveTypeAst(modId, tyAst->args[0].typeArg.get(), false, false, reportErrors);
            const TypeId v = (tyAst->args.size() >= 2u)
                ? resolveTypeAst(modId, tyAst->args[1].typeArg.get(), false, false, reportErrors)
                : kTypeAny;
            if (reportErrors && k != kTypeAny && k != kTypeInvalid
                && prog.types.get(k).kind != SemTypeKind::TypeParam && !prog.types.isHashableKey(k)) {
                emitError(tyAst->span, "nk:resolve:unhashable_key",
                          keel::format("Type '{}' cannot be used as a dict key", prog.types.format(k)).as_ref());
            }
            return prog.types.makeDict(k, v);
        }
        if (head == "range") {
            const TypeId el = tyAst->args.empty() ? kTypeF64
                : resolveTypeAst(modId, tyAst->args[0].typeArg.get(), false, false, reportErrors);
            return prog.types.makeRange(el);
        }
        if (head == "iter") {
            const TypeId el = tyAst->args.empty() ? kTypeAny
                : resolveTypeAst(modId, tyAst->args[0].typeArg.get(), false, false, reportErrors);
            return prog.types.makeIter(el);
        }
        if (head == "box") {
            const TypeId el = tyAst->args.empty() ? kTypeAny
                : resolveTypeAst(modId, tyAst->args[0].typeArg.get(), false, false, reportErrors);
            if (el != kTypeInvalid && prog.types.get(el).kind == SemTypeKind::Ref && reportErrors) {
                emitError(tyAst->span, "nk:resolve:box_ref", "'box<ref<T>>' is forbidden");
            }
            return prog.types.makeBox(el);
        }
        if (head == "opt") {
            if (tyAst->args.empty()) {
                if (reportErrors) emitError(tyAst->span, "nk:resolve:invalid_opt", "Bare 'opt' is forbidden; write 'opt<T>' (or use 'any')");
                return kTypeInvalid;
            }
            const TypeId el = resolveTypeAst(modId, tyAst->args[0].typeArg.get(), true, false, reportErrors);
            if (reportErrors && (el == kTypeAny || el == kTypeNone || prog.types.get(el).kind == SemTypeKind::Opt)) {
                emitError(tyAst->span, "nk:resolve:invalid_opt",
                          keel::format("'opt<{}>' is forbidden; nested opt, opt<any>, and opt<none> are disallowed",
                                       prog.types.format(el)).as_ref());
            }
            return prog.types.makeOpt(el);
        }
    }

    // Qualified module path: mod.Type<...>
    ModuleId targetMod = modId;
    keel::StringRef typeName = head;
    if (tyAst->path.size() >= 2u) {
        const Symbol *ms = findTopSymbol(modId, head);
        if (!ms || ms->kind != SymbolKind::ModuleImport || ms->targetModuleId == kInvalidId) {
            if (reportErrors)
                emitError(tyAst->span, "nk:resolve:unknown_type",
                          keel::format("Unknown module or type '{}'", head).as_ref());
            return kTypeInvalid;
        }
        if (Symbol *msMut = findTopSymbol(modId, head)) msMut->isUsed = true;
        targetMod = ms->targetModuleId;
        typeName = tyAst->path[1].as_ref();
        const ResolvedModule &dep = prog.modules[targetMod];
        if (dep.kind == ModuleKind::StdBuiltin) {
            if (isStdModuleType(dep.canonicalPath.as_ref(), typeName)) {
                keel::SmallArray<TypeId, 2> targs;
                for (const auto &a : tyAst->args) {
                    if (a.kind == TypeOrDimKind::Type)
                        targs.push_back(resolveTypeAst(modId, a.typeArg.get(), false, false, reportErrors));
                }
                const TypeId hTy = prog.types.makeExtHandle(keel::format("{}.{}", dep.canonicalPath, typeName), targs.as_ref());
                if (reportErrors) {
                    if (dep.canonicalPath == "task" && (typeName == "Channel" || typeName == "Mutex")) {
                        if (targs.size() != 1u)
                            emitError(tyAst->span, "nk:resolve:missing_type_arg",
                                      keel::format("task.{}<T> requires exactly 1 type argument", typeName).as_ref());
                        else if (!prog.types.isSendable(targs[0]))
                            emitError(tyAst->span, "nk:resolve:not_sendable",
                                      keel::format("Type argument '{}' for task.{}<T> must be Sendable",
                                                   prog.types.format(targs[0]), typeName).as_ref());
                    } else if (dep.canonicalPath == "ffi" && typeName == "CPtr") {
                        if (targs.size() != 1u)
                            emitError(tyAst->span, "nk:resolve:missing_type_arg",
                                      "ffi.CPtr<T> requires exactly 1 type argument");
                        else if (!prog.types.isCAbiCompatible(targs[0]))
                            emitError(tyAst->span, "nk:resolve:not_c_abi",
                                      keel::format("Pointee type '{}' for ffi.CPtr<T> is not C-ABI compatible",
                                                   prog.types.format(targs[0])).as_ref());
                    } else if (dep.canonicalPath == "ffi" && typeName == "Callback") {
                        if (targs.size() != 1u)
                            emitError(tyAst->span, "nk:resolve:missing_type_arg",
                                      "ffi.Callback<Fn> requires a function type argument");
                        else
                            validateCAbiFnType(targs[0], tyAst->span, "ffi.Callback");
                    }
                }
                return hTy;
            }
            if (const Symbol *es = findExportSymbol(targetMod, typeName, tyAst->span, false);
                es && es->kind == SymbolKind::StructType) {
                return es->type;
            }
            if (reportErrors)
                emitError(tyAst->span, "nk:resolve:unknown_type",
                          keel::format("Module '{}' has no type '{}'", dep.canonicalPath, typeName).as_ref());
            return kTypeInvalid;
        }
    }

    Symbol *sym = (targetMod == modId)
        ? findTopSymbol(modId, typeName)
        : findExportSymbol(targetMod, typeName, tyAst->span, reportErrors);
    if (!sym) {
        if (reportErrors)
            emitError(tyAst->span, "nk:resolve:unknown_type",
                      keel::format("Unknown type '{}'", typeName).as_ref());
        return kTypeInvalid;
    }
    sym->isUsed = true;
    if (sym->kind == SymbolKind::TypeAlias) {
        return expandAlias(targetMod, sym->id, tyAst->args.as_ref(), tyAst->span);
    }
    if (sym->kind == SymbolKind::StructType) {
        if (sym->declStmtIdx != kInvalidId
            && sym->declStmtIdx < prog.modules[targetMod].parse.module.items.size()) {
            const Stmt *decl = prog.modules[targetMod].parse.module.items[sym->declStmtIdx].get();
            if (decl && !decl->typeParams.empty()) {
                return instantiateStruct(targetMod, sym->id, tyAst->args.as_ref(), modId, tyAst->span, reportErrors);
            }
            if (!tyAst->args.empty() && reportErrors) {
                emitError(tyAst->span, "nk:resolve:unexpected_type_args",
                          keel::format("Non-generic struct '{}' does not accept '<...>' arguments", typeName).as_ref());
            }
        }
        return sym->type;
    }
    if (sym->kind == SymbolKind::EnumType) {
        if (!tyAst->args.empty() && reportErrors) {
            emitError(tyAst->span, "nk:resolve:unexpected_type_args",
                      keel::format("Enum '{}' does not accept '<...>' arguments", typeName).as_ref());
        }
        return sym->type;
    }
    if (reportErrors)
        emitError(tyAst->span, "nk:resolve:not_a_type",
                  keel::format("'{}' is not a type", typeName).as_ref());
    return kTypeInvalid;
}

bool ResolverCtx::isModuleFnPure(ModuleId modId, SymbolId symId)
{
    const keel::u64 key = pairKey(modId, symId);
    if (const keel::u8 *c = pureFnCache.get(key)) return *c == 2u;
    pureFnCache.put(key, keel::u8{1});
    const Symbol &sym = prog.modules[modId].symbols[symId];
    if (sym.kind == SymbolKind::BuiltinFn) {
        pureFnCache.put(key, sym.isPure ? keel::u8{2} : keel::u8{3});
        return sym.isPure;
    }
    if (sym.kind != SymbolKind::ModuleFn || sym.declStmtIdx >= prog.modules[modId].parse.module.items.size()) {
        pureFnCache.put(key, keel::u8{3});
        return false;
    }
    const Stmt *st = prog.modules[modId].parse.module.items[sym.declStmtIdx].get();
    const bool pure = st && st->expr ? checkPureInitExpr(modId, st->expr.get(), sym.declStmtIdx, false) : false;
    pureFnCache.put(key, pure ? keel::u8{2} : keel::u8{3});
    return pure;
}

bool ResolverCtx::checkPureInitExpr(ModuleId modId, const Expr *e, keel::u32 declIdx, bool reportErr)
{
    if (!e) return true;
    switch (e->kind) {
    case ExprKind::IntLit: case ExprKind::FloatLit: case ExprKind::ImagLit:
    case ExprKind::StringLit: case ExprKind::BoolLit: case ExprKind::NoneLit:
    case ExprKind::ShortEnumLit: case ExprKind::EndSentinel: case ExprKind::ColonAll:
        return true;
    case ExprKind::FnLit:
        for (const auto &s : e->body.stmts) {
            if (!s) continue;
            if (!checkPureInitExpr(modId, s->expr.get(), declIdx, false)) return false;
            if (!checkPureInitExpr(modId, s->iterExpr.get(), declIdx, false)) return false;
            for (const auto &ex : s->exprs)
                if (!checkPureInitExpr(modId, ex.get(), declIdx, false)) return false;
        }
        return checkPureInitExpr(modId, e->body.trailingExpr.get(), declIdx, false);
    case ExprKind::Ident: {
        if (const Symbol *sym = findTopSymbol(modId, e->strVal.as_ref())) {
            if (sym->kind == SymbolKind::ModuleConst && sym->declStmtIdx > declIdx) {
                if (reportErr)
                    emitError(e->span, "nk:resolve:const_init_cycle",
                              keel::format("Module constant '{}' cannot reference constant declared later", e->strVal).as_ref());
                return false;
            }
            if (sym->kind == SymbolKind::ScriptVar) {
                if (reportErr)
                    emitError(e->span, "nk:resolve:pure_init_violation",
                              keel::format("Module constant cannot depend on impure script variable '{}'", e->strVal).as_ref());
                return false;
            }
        }
        return true;
    }
    case ExprKind::Call: {
        keel::StringRef modName, fnName;
        if (e->lhs && e->lhs->kind == ExprKind::Ident) {
            fnName = e->lhs->strVal.as_ref();
            if (const Symbol *sym = findTopSymbol(modId, fnName)) {
                if (sym->kind == SymbolKind::StructType || sym->kind == SymbolKind::TypeAlias) {
                    // constructors are pure
                } else if (sym->kind == SymbolKind::ModuleImport && sym->targetModuleId != kInvalidId) {
                    const auto &dep = prog.modules[sym->targetModuleId];
                    if (dep.kind == ModuleKind::MFileFunction || dep.kind == ModuleKind::MFileClass) {
                        if (reportErr)
                            emitError(e->span, "nk:resolve:pure_init_violation",
                                      "Module constant initializer cannot call .m code");
                        return false;
                    }
                } else if (sym->kind == SymbolKind::ModuleFn && !isModuleFnPure(modId, sym->id)) {
                    if (reportErr)
                        emitError(e->span, "nk:resolve:pure_init_violation",
                                  keel::format("Call to impure function '{}' is forbidden in module constant", fnName).as_ref());
                    return false;
                }
            } else if (const auto *bf = findPreludeFn(fnName)) {
                if (!bf->isPure) {
                    if (reportErr)
                        emitError(e->span, "nk:resolve:pure_init_violation",
                                  keel::format("Call to impure builtin '{}' is forbidden in module constant", fnName).as_ref());
                    return false;
                }
            } else if (fnName != "mat" && fnName != "list" && fnName != "dict"
                       && lookupBuiltinScalarType(fnName) == kTypeInvalid) {
                return false;
            }
        } else if (e->lhs && e->lhs->kind == ExprKind::FieldAccess && e->lhs->lhs
                   && e->lhs->lhs->kind == ExprKind::Ident) {
            const keel::StringRef obj = e->lhs->lhs->strVal.as_ref();
            fnName = e->lhs->strVal.as_ref();
            if (const Symbol *ms = findTopSymbol(modId, obj)) {
                if (ms->kind == SymbolKind::ModuleImport && ms->targetModuleId != kInvalidId) {
                    const auto &dep = prog.modules[ms->targetModuleId];
                    modName = dep.canonicalPath.as_ref();
                    if (dep.kind == ModuleKind::StdBuiltin) {
                        if (!isPureBuiltinCall(modName, fnName)) {
                            if (reportErr)
                                emitError(e->span, "nk:resolve:pure_init_violation",
                                          keel::format("Call to impure '{}.{}' is forbidden in module constant", modName, fnName).as_ref());
                            return false;
                        }
                    } else if (dep.kind == ModuleKind::MFileFunction || dep.kind == ModuleKind::MFileClass) {
                        if (reportErr)
                            emitError(e->span, "nk:resolve:pure_init_violation",
                                      "Module constant initializer cannot call .m code");
                        return false;
                    }
                }
            }
        }
        for (const auto &row : e->argRows)
            for (const auto &a : row.args)
                if (!checkPureInitExpr(modId, a.value.get(), declIdx, reportErr)) return false;
        return true;
    }
    default:
        if (!checkPureInitExpr(modId, e->lhs.get(), declIdx, reportErr)) return false;
        if (!checkPureInitExpr(modId, e->rhs.get(), declIdx, reportErr)) return false;
        if (!checkPureInitExpr(modId, e->mid.get(), declIdx, reportErr)) return false;
        for (const auto &mr : e->matRows)
            for (const auto &el : mr.elems)
                if (!checkPureInitExpr(modId, el.get(), declIdx, reportErr)) return false;
        for (const auto &sf : e->structFields)
            if (!checkPureInitExpr(modId, sf.value.get(), declIdx, reportErr)) return false;
        return true;
    }
}

} // namespace numkit::nk_lang
