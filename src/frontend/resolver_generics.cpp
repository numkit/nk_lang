#include "frontend/resolver_internal.hpp"

#include <keel/format.h>

namespace numkit::nk_lang {

bool ResolverCtx::unifyType(TypeId pattern, TypeId actual,
                              keel::HashMap<keel::u32, TypeId> &typeSubst,
                              keel::HashMap<keel::u32, ShapeDim> &dimSubst,
                              const ConstVal *actualConst)
{
    if (pattern == kTypeInvalid || actual == kTypeInvalid) return true;
    if (actual == kTypeNever) return true;
    if (pattern == kTypeAny) return true;
    const SemType &pt = prog.types.get(pattern);
    const SemType &at = prog.types.get(actual);

    if (pt.kind == SemTypeKind::TypeParam && !pt.isDimParam) {
        if (const TypeId *bound = typeSubst.get(pt.paramIdx)) {
            if (*bound == actual) return true;
            if (canImplicitlyConvert(prog.types, actual, *bound, actualConst)) return true;
            const TypeId num = commonNumericType(prog.types, *bound, actual, nullptr, actualConst);
            if (num != kTypeInvalid) {
                typeSubst.put(pt.paramIdx, num);
                return true;
            }
            return false;
        }
        typeSubst.put(pt.paramIdx, actual);
        return true;
    }

    if (pt.kind == SemTypeKind::Ref && at.kind != SemTypeKind::Ref) {
        if (at.kind == SemTypeKind::Fn && prog.types.get(pt.elemType).kind == SemTypeKind::Fn) {
            return unifyType(pt.elemType, actual, typeSubst, dimSubst, nullptr);
        }
        return false;
    }
    if (pt.kind == SemTypeKind::Ref && at.kind == SemTypeKind::Ref) {
        if (pt.isDynamicRef) return true;
        return unifyType(pt.elemType, at.elemType, typeSubst, dimSubst, nullptr);
    }

    if (pt.kind == SemTypeKind::Opt) {
        if (actual == kTypeNone) return true;
        const TypeId inner = (at.kind == SemTypeKind::Opt) ? at.elemType : actual;
        return unifyType(pt.elemType, inner, typeSubst, dimSubst, actualConst);
    }
    if (pt.kind == SemTypeKind::Mat && at.kind == SemTypeKind::Mat) {
        if (!unifyType(pt.elemType, at.elemType, typeSubst, dimSubst, nullptr))
            return false;
        if (pt.dims.empty()) return true;
        if (at.dims.empty()) {
            for (const auto &d : pt.dims) {
                if (d.kind == ShapeDimKind::Param && !dimSubst.contains(d.paramIdx))
                    dimSubst.put(d.paramIdx, {ShapeDimKind::Dynamic, -1, 0u});
            }
            return true;
        }
        if (pt.dims.size() != at.dims.size()) return false;
        for (keel::usize i = 0; i < pt.dims.size(); ++i) {
            if (pt.dims[i].kind == ShapeDimKind::Param) {
                if (const ShapeDim *bd = dimSubst.get(pt.dims[i].paramIdx)) {
                    if (bd->kind == ShapeDimKind::Fixed && at.dims[i].kind == ShapeDimKind::Fixed
                        && bd->fixedVal != at.dims[i].fixedVal)
                        return false;
                } else {
                    dimSubst.put(pt.dims[i].paramIdx, at.dims[i]);
                }
            } else if (pt.dims[i].kind == ShapeDimKind::Fixed && at.dims[i].kind == ShapeDimKind::Fixed
                       && pt.dims[i].fixedVal != at.dims[i].fixedVal) {
                return false;
            }
        }
        return true;
    }
    if ((pt.kind == SemTypeKind::List && at.kind == SemTypeKind::List)
        || (pt.kind == SemTypeKind::Range && at.kind == SemTypeKind::Range)
        || (pt.kind == SemTypeKind::Iter && at.kind == SemTypeKind::Iter)
        || (pt.kind == SemTypeKind::Box && at.kind == SemTypeKind::Box)) {
        return unifyType(pt.elemType, at.elemType, typeSubst, dimSubst, nullptr);
    }
    if (pt.kind == SemTypeKind::Dict && at.kind == SemTypeKind::Dict) {
        return unifyType(pt.elemType, at.elemType, typeSubst, dimSubst, nullptr)
            && unifyType(pt.valType, at.valType, typeSubst, dimSubst, nullptr);
    }
    if (pt.kind == SemTypeKind::Fn && at.kind == SemTypeKind::Fn) {
        if (pt.isDynamicFn || at.isDynamicFn) return true;
        if (pt.fnParams.size() != at.fnParams.size()) return false;
        for (keel::usize i = 0; i < pt.fnParams.size(); ++i) {
            if (!unifyType(pt.fnParams[i].type, at.fnParams[i].type, typeSubst, dimSubst, nullptr))
                return false;
        }
        // Return-only generic R may unify with void (e.g. Mutex.withLock).
        if (pt.returnTypes.size() == 1u && at.returnTypes.empty()) {
            const SemType &rt = prog.types.get(pt.returnTypes[0]);
            if (rt.kind == SemTypeKind::TypeParam && !rt.isDimParam) {
                typeSubst.put(rt.paramIdx, kTypeVoid);
                return true;
            }
        }
        if (pt.returnTypes.size() != at.returnTypes.size()) return false;
        for (keel::usize i = 0; i < pt.returnTypes.size(); ++i) {
            if (!unifyType(pt.returnTypes[i], at.returnTypes[i], typeSubst, dimSubst, nullptr))
                return false;
        }
        return true;
    }
    if (pt.kind == SemTypeKind::Struct && at.kind == SemTypeKind::Struct) {
        if (pt.defIdx == at.defIdx) return true;
        const auto &ps = prog.types.structInfo(pt.defIdx);
        const auto &as = prog.types.structInfo(at.defIdx);
        if (ps.moduleId == as.moduleId && ps.name.as_ref() == as.name.as_ref()
            && ps.typeArgs.size() == as.typeArgs.size()
            && ps.dimArgs.size() == as.dimArgs.size()) {
            for (keel::usize i = 0; i < ps.typeArgs.size(); ++i) {
                if (!unifyType(ps.typeArgs[i], as.typeArgs[i], typeSubst, dimSubst, nullptr))
                    return false;
            }
            for (keel::usize i = 0; i < ps.dimArgs.size(); ++i) {
                if (ps.dimArgs[i].kind == ShapeDimKind::Param) {
                    if (const ShapeDim *bd = dimSubst.get(ps.dimArgs[i].paramIdx)) {
                        if (bd->kind == ShapeDimKind::Fixed && as.dimArgs[i].kind == ShapeDimKind::Fixed
                            && bd->fixedVal != as.dimArgs[i].fixedVal)
                            return false;
                    } else {
                        dimSubst.put(ps.dimArgs[i].paramIdx, as.dimArgs[i]);
                    }
                } else if (ps.dimArgs[i].kind == ShapeDimKind::Fixed && as.dimArgs[i].kind == ShapeDimKind::Fixed
                           && ps.dimArgs[i].fixedVal != as.dimArgs[i].fixedVal) {
                    return false;
                }
            }
            return true;
        }
        return false;
    }
    return canImplicitlyConvert(prog.types, actual, pattern, actualConst);
}

TypeId ResolverCtx::substituteType(TypeId ty,
                                       const keel::HashMap<keel::u32, TypeId> &typeSubst,
                                       const keel::HashMap<keel::u32, ShapeDim> &dimSubst)
{
    if (ty == kTypeInvalid) return kTypeInvalid;
    const SemType &t = prog.types.get(ty);
    switch (t.kind) {
    case SemTypeKind::TypeParam:
        if (!t.isDimParam) {
            if (const TypeId *r = typeSubst.get(t.paramIdx)) return *r;
        }
        return ty;
    case SemTypeKind::Mat: {
        const TypeId el = substituteType(t.elemType, typeSubst, dimSubst);
        keel::SmallArray<ShapeDim, 4> dims;
        for (const auto &d : t.dims) {
            if (d.kind == ShapeDimKind::Param) {
                if (const ShapeDim *rd = dimSubst.get(d.paramIdx)) dims.push_back(*rd);
                else dims.push_back(d);
            } else {
                dims.push_back(d);
            }
        }
        return prog.types.makeMat(el, dims.as_ref());
    }
    case SemTypeKind::List: return prog.types.makeList(substituteType(t.elemType, typeSubst, dimSubst));
    case SemTypeKind::Dict:
        return prog.types.makeDict(substituteType(t.elemType, typeSubst, dimSubst),
                                   substituteType(t.valType, typeSubst, dimSubst));
    case SemTypeKind::Range: return prog.types.makeRange(substituteType(t.elemType, typeSubst, dimSubst));
    case SemTypeKind::Iter: return prog.types.makeIter(substituteType(t.elemType, typeSubst, dimSubst));
    case SemTypeKind::Opt: return prog.types.makeOpt(substituteType(t.elemType, typeSubst, dimSubst));
    case SemTypeKind::Ref:
        return t.isDynamicRef ? ty : prog.types.makeRef(substituteType(t.elemType, typeSubst, dimSubst));
    case SemTypeKind::Box: return prog.types.makeBox(substituteType(t.elemType, typeSubst, dimSubst));
    case SemTypeKind::Fn: {
        if (t.isDynamicFn) return ty;
        keel::Array<SemFnParam> ps;
        for (const auto &p : t.fnParams) {
            SemFnParam np;
            np.name = p.name.clone(alloc);
            np.type = substituteType(p.type, typeSubst, dimSubst);
            np.hasDefault = p.hasDefault;
            ps.push_back(keel::move(np));
        }
        keel::SmallArray<TypeId, 2> rs;
        for (TypeId r : t.returnTypes) rs.push_back(substituteType(r, typeSubst, dimSubst));
        return prog.types.makeFn(ps.as_ref(), rs.as_ref(), false);
    }
    case SemTypeKind::ExtHandle: {
        keel::SmallArray<TypeId, 2> args;
        for (TypeId a : t.typeArgs) args.push_back(substituteType(a, typeSubst, dimSubst));
        return prog.types.makeExtHandle(t.handleTag.as_ref(), args.as_ref());
    }
    case SemTypeKind::Struct: {
        const SemStructInfo &si = prog.types.structInfo(t.defIdx);
        if (!si.isGenericTemplate && si.typeArgs.empty() && si.dimArgs.empty()) return ty;
        const ModuleId defModId = si.moduleId;
        const SymbolId tmplSym = si.templateSymId;
        keel::u32 baseDefIdx = t.defIdx;
        if (defModId < prog.modules.size() && tmplSym != kInvalidId
            && tmplSym < prog.modules[defModId].symbols.size()) {
            const TypeId baseTy = prog.modules[defModId].symbols[tmplSym].type;
            if (prog.types.get(baseTy).kind == SemTypeKind::Struct)
                baseDefIdx = prog.types.get(baseTy).defIdx;
        }
        bool hasParam = false;
        keel::Array<TypeId> newTargs;
        keel::Array<ShapeDim> newDargs;
        if (si.isGenericTemplate) {
            const Stmt *decl = (defModId < prog.modules.size()
                                  && si.defStmtIdx < prog.modules[defModId].parse.module.items.size())
                ? prog.modules[defModId].parse.module.items[si.defStmtIdx].get() : nullptr;
            if (!decl || decl->typeParams.empty()) return ty;
            for (keel::usize pi = 0; pi < decl->typeParams.size(); ++pi) {
                const keel::u32 id = keel::as<keel::u32>(pi);
                if (const TypeId *rt = typeSubst.get(id)) {
                    newTargs.push_back(*rt);
                    newDargs.push_back({ShapeDimKind::Dynamic, -1, 0u});
                    hasParam = true;
                } else if (const ShapeDim *rd = dimSubst.get(id)) {
                    newTargs.push_back(kTypeInvalid);
                    newDargs.push_back(*rd);
                    hasParam = true;
                } else {
                    return ty;
                }
            }
            return hasParam ? instantiateStructResolved(defModId, baseDefIdx, newTargs.as_ref(), newDargs.as_ref()) : ty;
        }
        for (TypeId a : si.typeArgs) {
            const TypeId sa = substituteType(a, typeSubst, dimSubst);
            if (sa != a) hasParam = true;
            newTargs.push_back(sa);
        }
        for (const auto &d : si.dimArgs) {
            if (d.kind == ShapeDimKind::Param) {
                if (const ShapeDim *rd = dimSubst.get(d.paramIdx)) {
                    newDargs.push_back(*rd);
                    hasParam = true;
                } else {
                    newDargs.push_back(d);
                }
            } else {
                newDargs.push_back(d);
            }
        }
        return hasParam ? instantiateStructResolved(defModId, baseDefIdx, newTargs.as_ref(), newDargs.as_ref()) : ty;
    }
    default:
        return ty;
    }
}

bool ResolverCtx::isShadowingTypeParam(keel::StringRef name) const noexcept
{
    return currentTypeParamMap.contains(name)
        || concreteTypeParams.contains(name)
        || concreteDimParams.contains(name);
}

TypeId ResolverCtx::instantiateStructResolved(ModuleId defModId, keel::u32 baseDefIdx,
                                                  keel::ArrayRef<TypeId> targs,
                                                  keel::ArrayRef<ShapeDim> dargs)
{
    if (baseDefIdx >= prog.types.typeCount()) return kTypeInvalid;
    const keel::String baseName = prog.types.structInfo(baseDefIdx).name.clone(alloc);
    if (const TypeId ex = prog.types.lookupStruct(defModId, baseName.as_ref(), targs, dargs);
        ex != kTypeInvalid)
        return ex;

    // Copy template fields/methods metadata before registering (vector may reallocate).
    const SemStructInfo baseCopy = [&]() {
        const SemStructInfo &src = prog.types.structInfo(baseDefIdx);
        SemStructInfo c;
        c.moduleId = src.moduleId;
        c.defStmtIdx = src.defStmtIdx;
        c.isPub = src.isPub;
        c.name = src.name.clone(alloc);
        c.isGenericTemplate = false;
        c.templateSymId = src.templateSymId;
        for (const auto &f : src.fields) {
            SemStructField cf;
            cf.name = f.name.clone(alloc);
            cf.type = f.type;
            cf.hasDefault = f.hasDefault;
            cf.isCallbackField = f.isCallbackField;
            c.fields.push_back(keel::move(cf));
        }
        for (const auto &m : src.methods) {
            SemStructMethod cm;
            cm.name = m.name.clone(alloc);
            cm.methodSymId = m.methodSymId;
            cm.fnType = m.fnType;
            cm.takesSelf = m.takesSelf;
            cm.takesSelfRef = m.takesSelfRef;
            cm.isGeneric = m.isGeneric;
            c.methods.push_back(keel::move(cm));
        }
        return c;
    }();

    SemStructInfo instInfo;
    instInfo.moduleId = baseCopy.moduleId;
    instInfo.defStmtIdx = baseCopy.defStmtIdx;
    instInfo.isPub = baseCopy.isPub;
    instInfo.name = baseCopy.name.clone(alloc);
    instInfo.isGenericTemplate = false;
    instInfo.templateSymId = baseCopy.templateSymId;
    for (TypeId a : targs) instInfo.typeArgs.push_back(a);
    for (const auto &d : dargs) instInfo.dimArgs.push_back(d);
    const TypeId newStructTy = prog.types.registerStruct(keel::move(instInfo));

    keel::HashMap<keel::u32, TypeId> tsub;
    keel::HashMap<keel::u32, ShapeDim> dsub;
    const Stmt *decl = (defModId < prog.modules.size()
                          && baseCopy.defStmtIdx < prog.modules[defModId].parse.module.items.size())
        ? prog.modules[defModId].parse.module.items[baseCopy.defStmtIdx].get() : nullptr;
    if (decl) {
        for (keel::usize pi = 0; pi < decl->typeParams.size(); ++pi) {
            if (pi < targs.size() && targs[pi] != kTypeInvalid)
                tsub.put(keel::as<keel::u32>(pi), targs[pi]);
            if (pi < dargs.size() && (pi >= targs.size() || targs[pi] == kTypeInvalid))
                dsub.put(keel::as<keel::u32>(pi), dargs[pi]);
        }
    }

    keel::Array<SemStructField> newFields;
    for (const auto &f : baseCopy.fields) {
        SemStructField nf;
        nf.name = f.name.clone(alloc);
        nf.type = substituteType(f.type, tsub, dsub);
        nf.hasDefault = f.hasDefault;
        nf.isCallbackField = (prog.types.get(nf.type).kind == SemTypeKind::Fn);
        newFields.push_back(keel::move(nf));
    }
    keel::Array<SemStructMethod> newMethods;
    for (const auto &m : baseCopy.methods) {
        SemStructMethod nm;
        nm.name = m.name.clone(alloc);
        nm.methodSymId = m.methodSymId;
        nm.takesSelf = m.takesSelf;
        nm.takesSelfRef = m.takesSelfRef;
        nm.isGeneric = m.isGeneric;
        const TypeId subFn = substituteType(m.fnType, tsub, dsub);
        const SemType &ft = prog.types.get(subFn);
        keel::Array<SemFnParam> fps;
        for (keel::usize pi = 0; pi < ft.fnParams.size(); ++pi) {
            SemFnParam fp;
            fp.name = ft.fnParams[pi].name.clone(alloc);
            fp.hasDefault = ft.fnParams[pi].hasDefault;
            if (pi == 0u && m.takesSelf) {
                fp.type = m.takesSelfRef ? prog.types.makeRef(newStructTy, false) : newStructTy;
            } else {
                fp.type = ft.fnParams[pi].type;
            }
            fps.push_back(keel::move(fp));
        }
        nm.fnType = prog.types.makeFn(fps.as_ref(), ft.returnTypes.as_ref(), ft.isDynamicFn);
        newMethods.push_back(keel::move(nm));
    }
    auto &dst = prog.types.structInfoMut(prog.types.get(newStructTy).defIdx);
    dst.fields = keel::move(newFields);
    dst.methods = keel::move(newMethods);
    return newStructTy;
}

TypeId ResolverCtx::instantiateStruct(ModuleId defModId, SymbolId structSymId,
                                          keel::ArrayRef<TypeOrDim> astArgs,
                                          ModuleId callerModId, const Span &sp,
                                          bool reportErrors)
{
    if (defModId >= prog.modules.size() || structSymId >= prog.modules[defModId].symbols.size())
        return kTypeInvalid;
    const Symbol &sym = prog.modules[defModId].symbols[structSymId];
    const TypeId baseTy = sym.type;
    if (sym.declStmtIdx == kInvalidId
        || sym.declStmtIdx >= prog.modules[defModId].parse.module.items.size())
        return baseTy;
    const Stmt *decl = prog.modules[defModId].parse.module.items[sym.declStmtIdx].get();
    if (!decl || decl->typeParams.empty()) {
        if (!astArgs.empty() && reportErrors)
            emitError(sp, "nk:resolve:unexpected_type_args",
                      keel::format("Non-generic struct '{}' does not accept '<...>' arguments", sym.name).as_ref());
        return baseTy;
    }
    if (astArgs.empty() && reportErrors) {
        bool anyReq = false;
        for (const auto &tp : decl->typeParams) {
            if (!tp.hasDefault) { anyReq = true; break; }
        }
        if (anyReq) {
            emitError(sp, "nk:resolve:missing_type_arg",
                      keel::format("Missing required type arguments for generic struct '{}'", sym.name).as_ref());
            return baseTy;
        }
    }
    if (astArgs.size() > decl->typeParams.size() && reportErrors) {
        emitError(sp, "nk:resolve:too_many_type_args",
                  keel::format("Too many type arguments for generic struct '{}'", sym.name).as_ref());
    }

    keel::Array<TypeId> targs;
    keel::Array<ShapeDim> dargs;
    keel::HashMap<keel::u32, TypeId> tsub;
    keel::HashMap<keel::u32, ShapeDim> dsub;
    bool allConcrete = true;
    for (keel::usize i = 0; i < decl->typeParams.size(); ++i) {
        const TypeOrDim *src = nullptr;
        ModuleId srcMod = callerModId;
        if (i < astArgs.size()) {
            src = &astArgs[i];
        } else if (decl->typeParams[i].hasDefault) {
            src = &decl->typeParams[i].defaultVal;
            srcMod = defModId;
        } else {
            if (reportErrors)
                emitError(sp, "nk:resolve:missing_type_arg",
                          keel::format("Missing required type argument '{}' for struct '{}'",
                                       decl->typeParams[i].name, decl->name).as_ref());
            targs.push_back(kTypeAny);
            dargs.push_back({ShapeDimKind::Dynamic, -1, 0u});
            continue;
        }
        if (src->kind == TypeOrDimKind::IntDim) {
            const ShapeDim d{ShapeDimKind::Fixed, keel::as<keel::i64>(src->intDim), 0u};
            dsub.put(keel::as<keel::u32>(i), d);
            dargs.push_back(d);
            targs.push_back(kTypeInvalid);
        } else if (src->kind == TypeOrDimKind::Wildcard) {
            const ShapeDim d{ShapeDimKind::Dynamic, -1, 0u};
            dsub.put(keel::as<keel::u32>(i), d);
            dargs.push_back(d);
            targs.push_back(kTypeInvalid);
        } else if (src->typeArg && src->typeArg->kind == TypeKind::Named
                   && src->typeArg->path.size() == 1u && src->typeArg->args.empty()) {
            const keel::StringRef nm = src->typeArg->path[0].as_ref();
            if (const ShapeDim *cd = concreteDimParams.get(nm)) {
                dsub.put(keel::as<keel::u32>(i), *cd);
                dargs.push_back(*cd);
                targs.push_back(kTypeInvalid);
            } else if (const Symbol *cs = findTopSymbol(srcMod, nm);
                       cs && cs->constVal.kind == ConstKind::Int) {
                const ShapeDim d{ShapeDimKind::Fixed, cs->constVal.i64Val, 0u};
                dsub.put(keel::as<keel::u32>(i), d);
                dargs.push_back(d);
                targs.push_back(kTypeInvalid);
            } else {
                const TypeId t = resolveTypeAst(srcMod, src->typeArg.get(), false, false, reportErrors);
                if (prog.types.get(t).kind == SemTypeKind::TypeParam) allConcrete = false;
                tsub.put(keel::as<keel::u32>(i), t);
                targs.push_back(t);
                dargs.push_back({ShapeDimKind::Dynamic, -1, 0u});
            }
        } else {
            const TypeId t = resolveTypeAst(srcMod, src->typeArg.get(), false, false, reportErrors);
            if (prog.types.get(t).kind == SemTypeKind::TypeParam) allConcrete = false;
            tsub.put(keel::as<keel::u32>(i), t);
            targs.push_back(t);
            dargs.push_back({ShapeDimKind::Dynamic, -1, 0u});
        }
    }
    keel::discard(allConcrete);
    const keel::u32 baseDefIdx = prog.types.get(baseTy).defIdx;
    return instantiateStructResolved(defModId, baseDefIdx, targs.as_ref(), dargs.as_ref());
}

keel::u32 ResolverCtx::recordMonomorph(ModuleId modId, SymbolId symId,
                                         keel::ArrayRef<TypeId> targs,
                                         keel::ArrayRef<ShapeDim> dargs,
                                         TypeId concreteFnType)
{
    if (inUninstantiatedGeneric) return kInvalidId;
    for (TypeId t : targs) {
        if (t != kTypeInvalid && prog.types.get(t).kind == SemTypeKind::TypeParam)
            return kInvalidId;
    }
    for (const auto &d : dargs) {
        if (d.kind == ShapeDimKind::Param) return kInvalidId;
    }
    keel::u64 h = keel::hash_combine(pairKey(modId, symId), concreteFnType);
    for (TypeId t : targs) h = keel::hash_combine(h, t);
    for (const auto &d : dargs) h = keel::hash_combine(h, keel::as<keel::u64>(d.fixedVal));
    if (const keel::u32 *ex = monomorphMap.get(h)) return *ex;
    const keel::u32 id = keel::as<keel::u32>(prog.monomorphs.size());
    MonomorphInst inst;
    inst.instId = id;
    inst.originModuleId = modId;
    inst.originSymId = symId;
    keel::String baseName = (modId < prog.modules.size() && symId < prog.modules[modId].symbols.size())
        ? prog.modules[modId].symbols[symId].name.clone(alloc)
        : keel::String::from("gen", alloc);
    inst.mangledName = keel::format("{}__{}", baseName, id);
    for (TypeId t : targs) inst.typeArgs.push_back(t);
    for (const auto &d : dargs) inst.dimArgs.push_back(d);
    inst.concreteFnType = concreteFnType;
    prog.monomorphs.push_back(keel::move(inst));
    monomorphMap.put(h, id);
    return id;
}

keel::u32 ResolverCtx::recordMethodMonomorph(ModuleId modId, SymbolId structSymId,
                                               keel::u32 methodIdx, TypeId ownerStructTy,
                                               keel::ArrayRef<TypeId> targs,
                                               keel::ArrayRef<ShapeDim> dargs,
                                               TypeId concreteFnType)
{
    if (inUninstantiatedGeneric) return kInvalidId;
    for (TypeId t : targs) {
        if (t != kTypeInvalid && prog.types.get(t).kind == SemTypeKind::TypeParam)
            return kInvalidId;
    }
    for (const auto &d : dargs) {
        if (d.kind == ShapeDimKind::Param) return kInvalidId;
    }
    keel::u64 h = keel::hash_combine(pairKey(modId, structSymId), pairKey(methodIdx, ownerStructTy));
    h = keel::hash_combine(h, concreteFnType);
    for (TypeId t : targs) h = keel::hash_combine(h, t);
    for (const auto &d : dargs) h = keel::hash_combine(h, keel::as<keel::u64>(d.fixedVal));
    if (const keel::u32 *ex = monomorphMap.get(h)) return *ex;
    const keel::u32 id = keel::as<keel::u32>(prog.monomorphs.size());
    MonomorphInst inst;
    inst.instId = id;
    inst.originModuleId = modId;
    inst.originSymId = structSymId;
    inst.originMethodIdx = methodIdx;
    inst.ownerStructType = ownerStructTy;
    inst.mangledName = keel::format("m__{}_{}", methodIdx, id);
    for (TypeId t : targs) inst.typeArgs.push_back(t);
    for (const auto &d : dargs) inst.dimArgs.push_back(d);
    inst.concreteFnType = concreteFnType;
    prog.monomorphs.push_back(keel::move(inst));
    monomorphMap.put(h, id);
    return id;
}

void ResolverCtx::instantiatePendingMonomorphs()
{
    for (keel::usize idx = 0u; idx < prog.monomorphs.size(); ++idx) {
        if (prog.monomorphs[idx].bodyResolved) continue;
        prog.monomorphs[idx].bodyResolved = true;
        const ModuleId modId = prog.monomorphs[idx].originModuleId;
        const SymbolId symId = prog.monomorphs[idx].originSymId;
        const keel::u32 methodIdx = prog.monomorphs[idx].originMethodIdx;
        const TypeId ownerTy = prog.monomorphs[idx].ownerStructType;
        const TypeId concFnTy = prog.monomorphs[idx].concreteFnType;
        if (modId >= prog.modules.size() || symId >= prog.modules[modId].symbols.size()) continue;
        const keel::u32 declIdx = prog.modules[modId].symbols[symId].declStmtIdx;
        if (declIdx == kInvalidId || declIdx >= prog.modules[modId].parse.module.items.size()) continue;
        Stmt *decl = prog.modules[modId].parse.module.items[declIdx].get();
        if (!decl) continue;

        Expr *fnLit = nullptr;
        keel::Array<keel::String> paramNames;
        bool isMethodByVal = false;
        if (methodIdx != kInvalidId) {
            if (methodIdx >= decl->structMethods.size()) continue;
            auto &md = decl->structMethods[methodIdx];
            fnLit = md.fnLit.get();
            for (const auto &tp : decl->typeParams) paramNames.push_back(tp.name.clone(alloc));
            for (const auto &tp : md.typeParams) paramNames.push_back(tp.name.clone(alloc));
            if (fnLit && !fnLit->params.empty() && fnLit->params[0].name.as_ref() == "self") {
                isMethodByVal = !(fnLit->params[0].type && fnLit->params[0].type->kind == TypeKind::Ref);
            }
        } else {
            fnLit = decl->expr.get();
            for (const auto &tp : decl->typeParams) paramNames.push_back(tp.name.clone(alloc));
        }
        if (!fnLit) continue;

        keel::Array<TypeId> targsCopy;
        keel::Array<ShapeDim> dargsCopy;
        for (TypeId t : prog.monomorphs[idx].typeArgs) targsCopy.push_back(t);
        for (const auto &d : prog.monomorphs[idx].dimArgs) dargsCopy.push_back(d);

        const keel::u32 savedMono = activeMonomorphId;
        const bool savedInGen = inUninstantiatedGeneric;
        keel::Array<keel::String> sTpKeys, sCtKeys, sCdKeys;
        keel::Array<keel::u32> sTpVals;
        keel::Array<TypeId> sCtVals;
        keel::Array<ShapeDim> sCdVals;
        for (const auto &kv : currentTypeParamMap) { sTpKeys.push_back(kv.key.clone()); sTpVals.push_back(kv.value); }
        for (const auto &kv : concreteTypeParams) { sCtKeys.push_back(kv.key.clone()); sCtVals.push_back(kv.value); }
        for (const auto &kv : concreteDimParams) { sCdKeys.push_back(kv.key.clone()); sCdVals.push_back(kv.value); }

        activeMonomorphId = keel::as<keel::u32>(idx);
        inUninstantiatedGeneric = false;
        currentTypeParamMap.clear();
        concreteTypeParams.clear();
        concreteDimParams.clear();
        for (keel::usize pi = 0; pi < paramNames.size(); ++pi) {
            if (pi < targsCopy.size() && targsCopy[pi] != kTypeInvalid) {
                concreteTypeParams.put(paramNames[pi].clone(alloc), targsCopy[pi]);
            }
            if (pi < dargsCopy.size()) {
                if (pi >= targsCopy.size() || targsCopy[pi] == kTypeInvalid)
                    concreteDimParams.put(paramNames[pi].clone(alloc), dargsCopy[pi]);
            }
        }

        FnContext fctx;
        fctx.fnDepth = 1u;
        fctx.isModuleFn = true;
        fctx.isMethodByValueSelf = isMethodByVal;
        fctx.currentFnDecl = decl;
        const SemType &ft = prog.types.get(concFnTy);
        for (keel::usize pi = 0; pi < fnLit->params.size(); ++pi) {
            const auto &p = fnLit->params[pi];
            if (p.name.as_ref() == "_") continue;
            LocalBinding lb;
            lb.name = p.name.clone(alloc);
            lb.kind = SymbolKind::Param;
            lb.baseType = (pi < ft.fnParams.size()) ? ft.fnParams[pi].type : kTypeAny;
            if (pi == 0u && p.name.as_ref() == "self" && ownerTy != kTypeInvalid) {
                lb.baseType = isMethodByVal ? ownerTy : prog.types.makeRef(ownerTy, false);
            }
            lb.flowType = lb.baseType;
            lb.isAssigned = true;
            lb.isRead = true;
            lb.fnDepth = 1u;
            lb.span = p.span;
            fctx.locals.push_back(keel::move(lb));
        }
        for (TypeId rt : ft.returnTypes) {
            if (rt != kTypeVoid) fctx.expectedReturns.push_back(rt);
        }
        fctx.hasExplicitReturn = !fnLit->returnTypes.empty() && !fctx.expectedReturns.empty();
        TypeId ut = kTypeVoid; bool div = false;
        keel::discard(resolveBlock(modId, fctx, fnLit->body, false, kTypeInvalid, ut, div));
        if (fctx.hasExplicitReturn && !div) {
            emitError(decl->span, "nk:resolve:missing_return",
                      keel::format("Function '{}' must return a value on all control-flow paths",
                                   decl->name).as_ref());
        }
        if (fctx.isMethodByValueSelf && fctx.selfMutatedUnreturned) {
            emitError(fctx.selfMutSpan, "nk:resolve:lost_self_mutation",
                      "Mutation of by-value 'self' is lost on return; change parameter to 'self: ref' or add 'return self;'");
        }

        activeMonomorphId = savedMono;
        inUninstantiatedGeneric = savedInGen;
        currentTypeParamMap.clear();
        concreteTypeParams.clear();
        concreteDimParams.clear();
        for (keel::usize k = 0; k < sTpKeys.size(); ++k) currentTypeParamMap.put(keel::move(sTpKeys[k]), sTpVals[k]);
        for (keel::usize k = 0; k < sCtKeys.size(); ++k) concreteTypeParams.put(keel::move(sCtKeys[k]), sCtVals[k]);
        for (keel::usize k = 0; k < sCdKeys.size(); ++k) concreteDimParams.put(keel::move(sCdKeys[k]), sCdVals[k]);
    }
}

bool ResolverCtx::evalStaticIsa(TypeId valType, TypeId targetType, bool &outResult) const noexcept
{
    if (valType == kTypeInvalid || targetType == kTypeInvalid) return false;
    const SemType &vt = prog.types.get(valType);
    const SemType &tt = prog.types.get(targetType);
    if (vt.kind == SemTypeKind::Any || vt.kind == SemTypeKind::TypeParam
        || tt.kind == SemTypeKind::TypeParam)
        return false;
    if (vt.kind == SemTypeKind::Opt) {
        if (targetType == kTypeNone) return false;
        return false; // runtime check needed for opt<T>
    }
    if (targetType == kTypeAny) { outResult = true; return true; }
    if (vt.kind == SemTypeKind::Mat && tt.kind == SemTypeKind::Mat) {
        if (tt.elemType != kTypeAny && vt.elemType != tt.elemType) { outResult = false; return true; }
        if (tt.dims.empty()) { outResult = true; return true; }
        if (vt.dims.empty()) return false;
        if (vt.dims.size() != tt.dims.size()) { outResult = false; return true; }
        for (keel::usize i = 0; i < vt.dims.size(); ++i) {
            if (tt.dims[i].kind == ShapeDimKind::Fixed) {
                if (vt.dims[i].kind != ShapeDimKind::Fixed) return false;
                if (vt.dims[i].fixedVal != tt.dims[i].fixedVal) { outResult = false; return true; }
            }
        }
        outResult = true;
        return true;
    }
    outResult = (valType == targetType);
    return true;
}

} // namespace numkit::nk_lang
