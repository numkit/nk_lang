#include "frontend/resolver_internal.hpp"
#include <numkit/nk_lang/native_module.hpp>

#include <keel/format.h>

namespace numkit::nk_lang {

ResolvedExprInfo ResolverCtx::resolveFieldAccess(ModuleId modId, FnContext *fnCtx, Expr *e)
{
    ResolvedExprInfo info;
    if (!e->lhs) return info;
    // Qualified type/enum access: Mod.Type or EnumType.Variant
    if (e->lhs->kind == ExprKind::Ident) {
        const keel::StringRef head = e->lhs->strVal.as_ref();
        if (!fnCtx || !findLocal(*fnCtx, head)) {
            if (Symbol *sym = findTopSymbol(modId, head)) {
                sym->isUsed = true;
                if (sym->kind == SymbolKind::EnumType) {
                    const auto &ei = prog.types.enumInfo(prog.types.get(sym->type).defIdx);
                    for (const auto &v : ei.variants) {
                        if (v.name.as_ref() == e->strVal.as_ref()) {
                            info.type = sym->type;
                            info.constVal.kind = ConstKind::EnumVal;
                            info.constVal.enumType = sym->type;
                            info.constVal.i64Val = v.signedVal;
                            info.constVal.u64Bits = v.unsignedBits;
                            return info;
                        }
                    }
                    emitError(e->span, "nk:resolve:unknown_enum_variant",
                              keel::format("Enum '{}' has no variant '{}'", ei.name, e->strVal).as_ref());
                    return info;
                }
                if (sym->kind == SymbolKind::ModuleImport && sym->targetModuleId != kInvalidId) {
                    const ResolvedModule &dep = prog.modules[sym->targetModuleId];
                    if (dep.kind == ModuleKind::StdBuiltin) {
                        if (const auto *cs = findStdModuleConst(dep.canonicalPath.as_ref(), e->strVal.as_ref())) {
                            info.type = (cs->type != kTypeInvalid) ? cs->type
                                                                     : prog.types.makeExtHandle("ffi.Ptr");
                            return info;
                        }
                        if (findStdModuleFn(dep.canonicalPath.as_ref(), e->strVal.as_ref())) {
                            info.type = prog.types.makeFn({}, {}, true);
                            return info;
                        }
                        if (const NativeModuleDef *nm = opts.nativeModules ? opts.nativeModules->get(dep.canonicalPath.as_ref()) : nullptr) {
                            if (nm->findFn(e->strVal.as_ref())) {
                                info.type = prog.types.makeFn({}, {}, true);
                                return info;
                            }
                        }
                        ExternalFnSig extSig;
                        if (opts.externalInspector
                            && opts.externalInspector(ExternalQueryKind::FunctionSig,
                                                      dep.canonicalPath.as_ref(), e->strVal.as_ref(),
                                                      extSig, opts.externalInspectorCtx)) {
                            info.type = prog.types.makeFn({}, {}, true);
                            return info;
                        }
                        emitError(e->span, "nk:resolve:unknown_member",
                                  keel::format("Module '{}' has no member '{}'", dep.canonicalPath, e->strVal).as_ref());
                        return info;
                    }
                    if (dep.kind == ModuleKind::Source) {
                        if (Symbol *es = findExportSymbol(sym->targetModuleId, e->strVal.as_ref(), e->span, true)) {
                            info.type = es->type;
                            info.resolvedSym = es->id;
                            info.constVal = cloneConstVal(es->constVal, alloc);
                            return info;
                        }
                        return info;
                    }
                    info.type = kTypeAny;
                    return info;
                }
                if (sym->kind == SymbolKind::TypeAlias && sym->wasAssignOrAlias) {
                    emitError(e->span, "nk:resolve:type_alias_as_value",
                              keel::format("'{}' is a type alias, not an instance; add '()' to call its constructor: '{}()'",
                                           head, head).as_ref());
                    return info;
                }
            }
        }
    }

    const ResolvedExprInfo base = resolveExpr(modId, fnCtx, e->lhs.get());
    if (fnCtx && !fnCtx->narrowedFields.empty()) {
        keel::String fk, fr;
        if (extractFieldPathKey(e, fk, fr)) {
            if (const TypeId *nt = fnCtx->narrowedFields.get(fk.as_ref())) {
                info.type = *nt;
                info.isLValue = base.isLValue || prog.types.get(base.type).kind == SemTypeKind::Ref
                    || prog.types.get(base.type).kind == SemTypeKind::Box;
                return info;
            }
        }
    }
    TypeId ownerTy = base.type;
    if (prog.types.get(ownerTy).kind == SemTypeKind::Ref
        || prog.types.get(ownerTy).kind == SemTypeKind::Box)
        ownerTy = prog.types.get(ownerTy).elemType;
    const SemType &ot = prog.types.get(ownerTy);
    if (ot.kind == SemTypeKind::Any) { info.type = kTypeAny; info.isLValue = base.isLValue; return info; }
    if (ot.kind == SemTypeKind::ErrorStruct) {
        if (e->strVal.as_ref() == "id" || e->strVal.as_ref() == "message" || e->strVal.as_ref() == "file")
            info.type = kTypeStr;
        else if (e->strVal.as_ref() == "line") info.type = kTypeI64;
        else if (e->strVal.as_ref() == "stack") info.type = prog.types.makeList(kTypeStr);
        return info;
    }
    if (ot.kind == SemTypeKind::ExtHandle && opts.nativeModules) {
        const keel::StringRef tag = ot.handleTag.as_ref();
        const keel::usize dot = tag.find('.');
        if (dot != keel::kInvalidIndex) {
            const keel::StringRef modNm = tag.substr(0u, dot);
            const keel::StringRef typeNm = tag.substr(dot + 1u);
            if (const NativeModuleDef *nmDef = opts.nativeModules->get(modNm)) {
                if (const NativeOpaqueTypeDef *otDef = nmDef->findOpaqueType(typeNm)) {
                    for (const auto &f : otDef->fields) {
                        if (f.name.as_ref() == e->strVal.as_ref()) {
                            info.type = parseAndResolveTypeText(modId, f.typeText.as_ref());
                            return info;
                        }
                    }
                    emitError(e->span, "nk:resolve:unknown_field",
                              keel::format("Type '{}' has no field '{}'", tag, e->strVal).as_ref());
                    return info;
                }
            }
        }
    }
    if (ot.kind == SemTypeKind::Struct) {
        const auto &si = prog.types.structInfo(ot.defIdx);
        for (const auto &f : si.fields) {
            if (f.name.as_ref() == e->strVal.as_ref()) {
                info.type = f.type;
                info.isLValue = base.isLValue || prog.types.get(base.type).kind == SemTypeKind::Ref
                    || prog.types.get(base.type).kind == SemTypeKind::Box;
                return info;
            }
        }
        emitError(e->span, "nk:resolve:unknown_field",
                  keel::format("Struct '{}' has no field '{}'", si.name, e->strVal).as_ref());
        return info;
    }
    // Strided field projection on mat<Struct> / list<Struct> (§8.4.1)
    if ((ot.kind == SemTypeKind::Mat || ot.kind == SemTypeKind::List)
        && prog.types.get(ot.elemType).kind == SemTypeKind::Struct) {
        const auto &si = prog.types.structInfo(prog.types.get(ot.elemType).defIdx);
        for (const auto &f : si.fields) {
            if (f.name.as_ref() == e->strVal.as_ref()) {
                info.type = (ot.kind == SemTypeKind::Mat)
                    ? prog.types.makeMat(f.type, ot.dims.as_ref())
                    : prog.types.makeList(f.type);
                info.isLValue = false; // strided projection cannot be borrowed with '&'
                return info;
            }
        }
    }
    emitError(e->span, "nk:resolve:unknown_field",
              keel::format("Type '{}' has no field '{}'", prog.types.format(ownerTy), e->strVal).as_ref());
    return info;
}

ResolvedExprInfo ResolverCtx::resolveIndex(ModuleId modId, FnContext *fnCtx, Expr *e)
{
    ResolvedExprInfo info;
    const ResolvedExprInfo base = resolveExpr(modId, fnCtx, e->lhs.get());
    if (e->listMeta.hasAmbiguousGeneric) {
        keel::discard(resolveAmbiguousExprList(modId, fnCtx, e->indices, e->listMeta));
    }
    TypeId bty = base.type;
    if (prog.types.get(bty).kind == SemTypeKind::Ref || prog.types.get(bty).kind == SemTypeKind::Box)
        bty = prog.types.get(bty).elemType;
    const SemType &bt = prog.types.get(bty);

    if (bt.kind == SemTypeKind::Dict) {
        for (const auto &ix : e->indices) {
            if (ix && ix->kind == ExprKind::EndSentinel)
                emitError(ix->span, "nk:resolve:end_on_dict", "'end' is not valid when indexing a dict");
            keel::discard(resolveExpr(modId, fnCtx, ix.get(), bt.elemType));
        }
        info.type = bt.valType;
        info.indexMode = IndexMode::Scalar;
        info.isLValue = base.isLValue;
        return info;
    }

    const TypeId prevEndTy = fnCtx ? fnCtx->endContainerType : kTypeInvalid;
    if (fnCtx) { ++fnCtx->endIndexDepth; fnCtx->endContainerType = bty; }
    bool anySlice = false, anyDynamic = false;
    for (const auto &ix : e->indices) {
        if (!ix) continue;
        if (ix->kind == ExprKind::ColonAll || ix->kind == ExprKind::Range) {
            anySlice = true;
            if (ix->kind == ExprKind::Range) keel::discard(resolveExpr(modId, fnCtx, ix.get()));
            continue;
        }
        const ResolvedExprInfo ii = resolveExpr(modId, fnCtx, ix.get());
        const SemType &it = prog.types.get(ii.type);
        if (it.kind == SemTypeKind::Mat || it.kind == SemTypeKind::Range || it.kind == SemTypeKind::List)
            anySlice = true;
        else if (it.kind == SemTypeKind::Any)
            anyDynamic = true;
    }
    if (fnCtx) { --fnCtx->endIndexDepth; fnCtx->endContainerType = prevEndTy; }

    if (bt.kind == SemTypeKind::Str) {
        if (!anySlice && !anyDynamic) {
            emitError(e->span, "nk:resolve:str_scalar_index",
                      "Single-character indexing 's[i]' is forbidden on UTF-8 'str'; use s.chars(), s.charIndices() + s[pos:end], or s.bytes()[i]");
        }
        info.type = kTypeStr;
        info.indexMode = IndexMode::Slice;
        info.isLValue = false;
        return info;
    }
    if (bt.kind == SemTypeKind::Mat) {
        bool defND = false;
        const bool is1D = isMat1D(prog.types, bty, defND);
        if (e->indices.size() == 1u && defND) {
            const ResolvedExprInfo *i0 = findActiveExpr(modId, e->indices[0].get());
            const bool isBoolMask = i0 && prog.types.get(i0->type).kind == SemTypeKind::Mat
                && prog.types.get(i0->type).elemType == kTypeBool;
            const bool isColonAll = e->indices[0] && e->indices[0]->kind == ExprKind::ColonAll;
            if (!isBoolMask && !isColonAll) {
                emitError(e->span, "nk:resolve:nd_linear_index",
                          "Single-index access 'A[k]' on 2D/N-D matrix is forbidden; specify all axes 'A[i, j, ...]' or flatten with 'A[:][k]'");
            }
        }
        keel::discard(is1D);
        info.indexMode = anySlice ? IndexMode::Slice : (anyDynamic ? IndexMode::Dynamic : IndexMode::Scalar);
        info.type = (info.indexMode == IndexMode::Scalar) ? bt.elemType : prog.types.makeMat(bt.elemType, {});
        info.isLValue = base.isLValue || prog.types.get(base.type).kind == SemTypeKind::Ref
            || prog.types.get(base.type).kind == SemTypeKind::Box;
        return info;
    }
    if (bt.kind == SemTypeKind::List) {
        info.indexMode = anySlice ? IndexMode::Slice : IndexMode::Scalar;
        info.type = anySlice ? bty : bt.elemType;
        info.isLValue = !anySlice && base.isLValue;
        return info;
    }
    if (bt.kind == SemTypeKind::Range) {
        info.indexMode = anySlice ? IndexMode::Slice : IndexMode::Scalar;
        info.type = anySlice ? bty : bt.elemType;
        return info;
    }
    info.type = kTypeAny;
    info.indexMode = IndexMode::Dynamic;
    info.isLValue = base.isLValue;
    return info;
}

ResolvedExprInfo ResolverCtx::resolveMatLit(ModuleId modId, FnContext *fnCtx,
                                                Expr *e, TypeId expectedType)
{
    ResolvedExprInfo info;
    const SemType &et = prog.types.get(expectedType);
    const bool hasMatTarget = (et.kind == SemTypeKind::Mat);
    const TypeId elemTarget = hasMatTarget ? et.elemType : kTypeInvalid;

    if (e->matRows.empty()) {
        if (hasMatTarget) {
            bool allFixedPos = !et.dims.empty();
            keel::SmallArray<ShapeDim, 4> outDims;
            for (const auto &d : et.dims) {
                if (d.kind == ShapeDimKind::Dynamic) {
                    allFixedPos = false;
                    outDims.push_back({ShapeDimKind::Fixed, 0, 0u});
                } else {
                    if (d.kind == ShapeDimKind::Fixed && d.fixedVal == 0) allFixedPos = false;
                    outDims.push_back(d);
                }
            }
            if (allFixedPos) {
                emitError(e->span, "nk:resolve:empty_mat_fixed_shape",
                          keel::format("Cannot assign empty '[]' to fixed non-empty shape '{}'",
                                       prog.types.format(expectedType)).as_ref());
            }
            if (outDims.empty()) {
                outDims.push_back({ShapeDimKind::Fixed, 0, 0u});
                outDims.push_back({ShapeDimKind::Fixed, 0, 0u});
            }
            info.type = prog.types.makeMat(et.elemType, outDims.as_ref());
            return info;
        }
        ShapeDim d[2] = {{ShapeDimKind::Fixed, 0, 0u}, {ShapeDimKind::Fixed, 0, 0u}};
        info.type = prog.types.makeMat(kTypeF64, d);
        return info;
    }

    TypeId inferredElem = elemTarget;
    bool allDefaultIntOrI64 = true;
    keel::i64 rows = keel::as<keel::i64>(e->matRows.size());
    keel::i64 cols = -1;
    for (auto &mr : e->matRows) {
        if (mr.meta.hasAmbiguousGeneric)
            keel::discard(resolveAmbiguousExprList(modId, fnCtx, mr.elems, mr.meta));
        if (cols < 0) cols = keel::as<keel::i64>(mr.elems.size());
        for (auto &el : mr.elems) {
            const ResolvedExprInfo ei = resolveExpr(modId, fnCtx, el.get(), elemTarget);
            const TypeId bEl = (prog.types.get(ei.type).kind == SemTypeKind::Mat)
                ? prog.types.get(ei.type).elemType : ei.type;
            if (!hasMatTarget) {
                if (bEl != kTypeI64 && !ei.constVal.isAdaptableInt) allDefaultIntOrI64 = false;
                if (inferredElem == kTypeInvalid) inferredElem = bEl;
                else if (bEl != inferredElem) {
                    const TypeId num = commonNumericType(prog.types, inferredElem, bEl, nullptr, &ei.constVal);
                    if (num != kTypeInvalid) inferredElem = num;
                    else inferredElem = kTypeAny;
                }
            }
        }
    }
    if (!hasMatTarget) {
        if (allDefaultIntOrI64) inferredElem = kTypeF64; // [1, 2; 3, 4] -> mat<f64> by design (§2.5.1)
        if (inferredElem == kTypeInvalid) inferredElem = kTypeF64;
    }
    ShapeDim d[2] = {{ShapeDimKind::Fixed, rows, 0u}, {ShapeDimKind::Fixed, keel::max<keel::i64>(0, cols), 0u}};
    info.type = prog.types.makeMat(inferredElem, d);
    return info;
}

ResolvedExprInfo ResolverCtx::resolveStructLit(ModuleId modId, FnContext *fnCtx,
                                                   Expr *e, TypeId expectedType)
{
    ResolvedExprInfo info;
    const SemType &et = prog.types.get(expectedType);
    if (et.kind != SemTypeKind::Struct) {
        for (const auto &sf : e->structFields) keel::discard(resolveExpr(modId, fnCtx, sf.value.get()));
        info.type = (expectedType != kTypeInvalid) ? expectedType : kTypeAny;
        return info;
    }
    const auto &si = prog.types.structInfo(et.defIdx);
    for (const auto &sf : e->structFields) {
        TypeId ft = kTypeInvalid;
        for (const auto &f : si.fields) {
            if (f.name.as_ref() == sf.name.as_ref()) { ft = f.type; break; }
        }
        if (ft == kTypeInvalid) {
            emitError(sf.span, "nk:resolve:unknown_field",
                      keel::format("Struct '{}' has no field '{}'", si.name, sf.name).as_ref());
        }
        keel::discard(resolveExpr(modId, fnCtx, sf.value.get(), ft));
    }
    info.type = expectedType;
    return info;
}

ResolvedExprInfo ResolverCtx::resolveIfExpr(ModuleId modId, FnContext *fnCtx,
                                                Expr *e, TypeId expectedType)
{
    ResolvedExprInfo info;
    TypeId joined = kTypeNever;
    bool multiInit = false, multiOk = true;
    keel::SmallArray<TypeId, 2> multi;
    auto mergeMulti = [&](const Block &body) {
        if (!body.trailingExpr) { multiOk = false; return; }
        const ResolvedExprInfo *ti = findActiveExpr(modId, body.trailingExpr.get());
        if (!ti || ti->multiTypes.size() < 2u) { multiOk = false; return; }
        if (!multiInit) {
            multiInit = true;
            for (TypeId mt : ti->multiTypes) multi.push_back(mt);
        } else if (multi.size() != ti->multiTypes.size()) {
            multiOk = false;
        } else {
            for (keel::usize i = 0; i < multi.size(); ++i)
                multi[i] = joinTypes(prog.types, multi[i], ti->multiTypes[i]);
        }
    };
    const keel::usize nLoc = fnCtx ? fnCtx->locals.size() : 0u;
    keel::Array<TypeId> origFlow, accFlow;
    keel::Array<bool> flowInit;
    if (fnCtx) {
        origFlow.reserve(nLoc); accFlow.resize(nLoc, kTypeInvalid); flowInit.resize(nLoc, false);
        for (keel::usize i = 0; i < nLoc; ++i) origFlow.push_back(fnCtx->locals[i].flowType);
    }
    bool staticBranchTaken = false;
    keel::Array<NarrowSnapshot> priorNeg;
    for (auto &br : e->ifBranches) {
        if (fnCtx) for (keel::usize i = 0; i < nLoc; ++i) fnCtx->locals[i].flowType = origFlow[i];
        NarrowSnapshot brSnap;
        const ResolvedExprInfo ci = resolveExpr(modId, fnCtx, br.cond.get(), kTypeBool);
        if (ci.type != kTypeBool && ci.type != kTypeAny && ci.type != kTypeInvalid)
            emitError(br.cond->span, "nk:resolve:non_bool_cond", "Condition in 'if' must have scalar type 'bool'");
        if (activeMonomorphId != kInvalidId && ci.staticIsaKnown && !ci.staticIsaResult)
            continue;
        TypeId bt = kTypeVoid; bool div = false;
        if (fnCtx) {
            extractNarrowingFromCond(*this, modId, *fnCtx, br.cond.get(), false, brSnap);
            keel::discard(resolveBlock(modId, *fnCtx, br.body, true, expectedType, bt, div));
            if (!div) {
                for (keel::usize i = 0; i < nLoc; ++i) {
                    accFlow[i] = flowInit[i] ? joinTypes(prog.types, accFlow[i], fnCtx->locals[i].flowType)
                                             : fnCtx->locals[i].flowType;
                    flowInit[i] = true;
                }
            }
            restoreNarrowings(*this, *fnCtx, brSnap);
            if (activeMonomorphId != kInvalidId && ci.staticIsaKnown && ci.staticIsaResult) {
                staticBranchTaken = true;
                if (!div) { joined = joinTypes(prog.types, joined, bt); mergeMulti(br.body); }
                break;
            }
            NarrowSnapshot negSnap;
            extractNarrowingFromCond(*this, modId, *fnCtx, br.cond.get(), true, negSnap);
            priorNeg.push_back(keel::move(negSnap));
        }
        if (!div) { joined = joinTypes(prog.types, joined, bt); mergeMulti(br.body); }
        if (activeMonomorphId != kInvalidId && ci.staticIsaKnown && ci.staticIsaResult) {
            staticBranchTaken = true;
            break;
        }
    }
    if (e->hasElse && !staticBranchTaken) {
        if (fnCtx) for (keel::usize i = 0; i < nLoc; ++i) fnCtx->locals[i].flowType = origFlow[i];
        TypeId bt = kTypeVoid; bool div = false;
        if (fnCtx) {
            keel::discard(resolveBlock(modId, *fnCtx, e->elseBody, true, expectedType, bt, div));
            if (!div) {
                for (keel::usize i = 0; i < nLoc; ++i) {
                    accFlow[i] = flowInit[i] ? joinTypes(prog.types, accFlow[i], fnCtx->locals[i].flowType)
                                             : fnCtx->locals[i].flowType;
                    flowInit[i] = true;
                }
            }
        }
        if (!div) { joined = joinTypes(prog.types, joined, bt); mergeMulti(e->elseBody); }
    }
    if (fnCtx) {
        for (keel::usize i = priorNeg.size(); i > 0u; --i) restoreNarrowings(*this, *fnCtx, priorNeg[i - 1u]);
        for (keel::usize i = 0; i < nLoc; ++i)
            fnCtx->locals[i].flowType = flowInit[i] ? accFlow[i] : origFlow[i];
    }
    info.type = (joined == kTypeNever) ? kTypeNever : joined;
    if (multiInit && multiOk) for (TypeId mt : multi) info.multiTypes.push_back(mt);
    return info;
}

ResolvedExprInfo ResolverCtx::resolveMatchExpr(ModuleId modId, FnContext *fnCtx,
                                                   Expr *e, TypeId expectedType)
{
    ResolvedExprInfo info;
    const ResolvedExprInfo sc = resolveExpr(modId, fnCtx, e->lhs.get());
    bool coversAll = false;
    resolveMatchExhaustiveness(modId, sc.type, e->matchArms, true, e->span, coversAll);
    keel::discard(coversAll);
    TypeId joined = kTypeNever;
    bool multiInit = false, multiOk = true;
    keel::SmallArray<TypeId, 2> multi;
    const keel::usize nLoc = fnCtx ? fnCtx->locals.size() : 0u;
    keel::Array<TypeId> origFlow, accFlow;
    keel::Array<bool> flowInit;
    if (fnCtx) {
        origFlow.reserve(nLoc); accFlow.resize(nLoc, kTypeInvalid); flowInit.resize(nLoc, false);
        for (keel::usize i = 0; i < nLoc; ++i) origFlow.push_back(fnCtx->locals[i].flowType);
    }
    for (auto &arm : e->matchArms) {
        if (fnCtx) for (keel::usize i = 0; i < nLoc; ++i) fnCtx->locals[i].flowType = origFlow[i];
        NarrowSnapshot armSnap;
        TypeId bt = kTypeVoid; bool div = false;
        if (fnCtx) {
            applyMatchArmNarrowing(*this, *fnCtx, e->lhs.get(), sc.type, arm, armSnap);
            keel::discard(resolveBlock(modId, *fnCtx, arm.body, true, expectedType, bt, div));
            if (!div) {
                for (keel::usize i = 0; i < nLoc; ++i) {
                    accFlow[i] = flowInit[i] ? joinTypes(prog.types, accFlow[i], fnCtx->locals[i].flowType)
                                             : fnCtx->locals[i].flowType;
                    flowInit[i] = true;
                }
            }
            restoreNarrowings(*this, *fnCtx, armSnap);
        }
        if (!div) {
            joined = joinTypes(prog.types, joined, bt);
            const ResolvedExprInfo *ti = arm.body.trailingExpr
                ? findActiveExpr(modId, arm.body.trailingExpr.get()) : nullptr;
            if (!ti || ti->multiTypes.size() < 2u) { multiOk = false; }
            else if (!multiInit) { multiInit = true; for (TypeId mt : ti->multiTypes) multi.push_back(mt); }
            else if (multi.size() != ti->multiTypes.size()) { multiOk = false; }
            else { for (keel::usize i = 0; i < multi.size(); ++i) multi[i] = joinTypes(prog.types, multi[i], ti->multiTypes[i]); }
        }
    }
    if (fnCtx) {
        for (keel::usize i = 0; i < nLoc; ++i)
            fnCtx->locals[i].flowType = flowInit[i] ? accFlow[i] : origFlow[i];
    }
    info.type = joined;
    if (multiInit && multiOk) for (TypeId mt : multi) info.multiTypes.push_back(mt);
    return info;
}

ResolvedExprInfo ResolverCtx::resolveTryExpr(ModuleId modId, FnContext *fnCtx,
                                                 Expr *e, TypeId expectedType)
{
    ResolvedExprInfo info;
    TypeId bt1 = kTypeVoid, bt2 = kTypeVoid;
    bool div1 = false, div2 = false;
    if (fnCtx) {
        keel::discard(resolveBlock(modId, *fnCtx, e->body, true, expectedType, bt1, div1));
        fnCtx->scopeMarks.push_back(fnCtx->locals.size());
        if (!e->catchVar.empty() && e->catchVar.as_ref() != "_") {
            LocalBinding cb;
            cb.name = e->catchVar.clone(alloc);
            cb.kind = SymbolKind::CatchVar;
            cb.baseType = kTypeErrorStruct;
            cb.flowType = kTypeErrorStruct;
            cb.isAssigned = true;
            cb.scopeDepth = keel::as<keel::u32>(fnCtx->scopeMarks.size());
            cb.fnDepth = fnCtx->fnDepth;
            cb.span = e->span;
            fnCtx->locals.push_back(keel::move(cb));
        }
        keel::discard(resolveBlock(modId, *fnCtx, e->elseBody, true, expectedType, bt2, div2));
        fnCtx->locals.resize(fnCtx->scopeMarks.back());
        fnCtx->scopeMarks.pop_back();
    }
    info.type = (div1 && div2) ? kTypeNever : (div1 ? bt2 : (div2 ? bt1 : joinTypes(prog.types, bt1, bt2)));
    const ResolvedExprInfo *t1 = (!div1 && e->body.trailingExpr) ? findActiveExpr(modId, e->body.trailingExpr.get()) : nullptr;
    const ResolvedExprInfo *t2 = (!div2 && e->elseBody.trailingExpr) ? findActiveExpr(modId, e->elseBody.trailingExpr.get()) : nullptr;
    if (t1 && t2 && t1->multiTypes.size() >= 2u && t1->multiTypes.size() == t2->multiTypes.size()) {
        for (keel::usize i = 0; i < t1->multiTypes.size(); ++i)
            info.multiTypes.push_back(joinTypes(prog.types, t1->multiTypes[i], t2->multiTypes[i]));
    } else if (!div1 && div2 && t1 && t1->multiTypes.size() >= 2u) {
        for (TypeId mt : t1->multiTypes) info.multiTypes.push_back(mt);
    } else if (div1 && !div2 && t2 && t2->multiTypes.size() >= 2u) {
        for (TypeId mt : t2->multiTypes) info.multiTypes.push_back(mt);
    }
    return info;
}

ResolvedExprInfo ResolverCtx::resolveFnLit(ModuleId modId, FnContext *outerCtx,
                                               Expr *e, TypeId expectedType,
                                               bool isLocalRecGroup,
                                               const keel::HashMap<keel::String, keel::u8> *recGroupNames,
                                               bool forceTaskWorker)
{
    ResolvedExprInfo info;
    FnContext sub;
    sub.fnDepth = outerCtx ? (outerCtx->fnDepth + 1u) : 1u;
    sub.isNestedFn = (outerCtx != nullptr && !isLocalRecGroup);
    sub.isInTaskWorker = forceTaskWorker || (outerCtx ? outerCtx->isInTaskWorker : false);
    sub.currentFnDecl = nullptr;

    const SemType &et = prog.types.get(expectedType);
    const SemType *expFn = nullptr;
    if (et.kind == SemTypeKind::Fn && !et.isDynamicFn) expFn = &et;
    else if (et.kind == SemTypeKind::Ref && prog.types.get(et.elemType).kind == SemTypeKind::Fn
             && !prog.types.get(et.elemType).isDynamicFn) expFn = &prog.types.get(et.elemType);

    keel::Array<SemFnParam> fps;
    for (keel::usize i = 0; i < e->params.size(); ++i) {
        const auto &p = e->params[i];
        SemFnParam fp;
        fp.name = p.name.clone(alloc);
        fp.hasDefault = (p.defaultExpr != nullptr);
        if (p.type) {
            fp.type = resolveTypeAst(modId, p.type.get(), true, true, true);
        } else if (expFn && i < expFn->fnParams.size()) {
            fp.type = expFn->fnParams[i].type;
        } else {
            fp.type = kTypeAny;
        }
        if (p.defaultExpr) keel::discard(resolveExpr(modId, outerCtx, p.defaultExpr.get(), fp.type));
        if (p.name.as_ref() != "_") {
            if (isShadowingTypeParam(p.name.as_ref())) {
                emitError(p.span, "nk:resolve:forbidden_type_shadow",
                          keel::format("Parameter '{}' cannot shadow active template parameter", p.name).as_ref());
            }
            LocalBinding lb;
            lb.name = p.name.clone(alloc);
            lb.kind = SymbolKind::Param;
            lb.baseType = fp.type;
            lb.flowType = fp.type;
            lb.isAssigned = true;
            lb.isRead = true; // formal parameter names never emit unused warning (§3.2.4)
            lb.fnDepth = sub.fnDepth;
            lb.span = p.span;
            sub.locals.push_back(keel::move(lb));
        }
        fps.push_back(keel::move(fp));
    }

    for (const auto &r : e->returnTypes)
        sub.expectedReturns.push_back(resolveTypeAst(modId, r.get(), false, false, true));
    sub.hasExplicitReturn = !sub.expectedReturns.empty();

    keel::Array<keel::String> outerNames;
    if (outerCtx) {
        for (const auto &ol : outerCtx->locals) {
            if (ol.name.as_ref() == "_") continue;
            outerNames.push_back(ol.name.clone(alloc));
            if (ol.fnDepth == outerCtx->fnDepth)
                sub.deadShadowCandidates.put(ol.name.clone(alloc), ol.span);
            LocalBinding cap;
            cap.symId = ol.symId;
            cap.name = ol.name.clone(alloc);
            cap.kind = ol.kind;
            cap.baseType = ol.baseType;
            cap.flowType = ol.flowType;
            cap.isAssigned = ol.isAssigned;
            cap.isRead = true; // never emit duplicate unused warning for captured outer local
            cap.isImmutableRecFn = ol.isImmutableRecFn;
            cap.scopeDepth = 0u;
            cap.fnDepth = ol.fnDepth;
            cap.span = ol.span;
            cap.constVal = cloneConstVal(ol.constVal, alloc);
            sub.locals.push_back(keel::move(cap));
        }
    }
    keel::HashMap<keel::String, keel::u8> emptyRec;
    prescanSplitBinding(modId, sub, e, outerNames, recGroupNames ? *recGroupNames : emptyRec);

    TypeId unusedTrail = kTypeVoid;
    bool diverges = false;
    keel::discard(resolveBlock(modId, sub, e->body, false, kTypeInvalid, unusedTrail, diverges));

    if (sub.hasExplicitReturn && !diverges && !inUninstantiatedGeneric) {
        bool hasNonVoid = false;
        for (TypeId r : sub.expectedReturns) if (r != kTypeVoid) hasNonVoid = true;
        if (hasNonVoid) {
            emitError(e->span, "nk:resolve:missing_return",
                      "Function must return a value on all control-flow paths");
        }
    }

    if (forceTaskWorker) {
        for (const auto &kv : sub.splitUsedExterns) {
            if (kv.value != 1u) continue;
            if (outerCtx) {
                if (const LocalBinding *ol = findLocal(*outerCtx, kv.key.as_ref())) {
                    if (ol->kind != SymbolKind::LocalFn && ol->baseType != kTypeInvalid
                        && !prog.types.isSendable(ol->baseType)) {
                        emitError(e->span, "nk:resolve:not_sendable",
                                  keel::format("Captured variable '{}' of type '{}' is not Sendable in task worker",
                                               kv.key, prog.types.format(ol->baseType)).as_ref());
                    }
                    continue;
                }
            }
            if (const Symbol *ts = findTopSymbol(modId, kv.key.as_ref())) {
                if ((ts->kind == SymbolKind::ScriptVar || ts->kind == SymbolKind::ModuleConst)
                    && ts->type != kTypeInvalid && !prog.types.isSendable(ts->type)) {
                    emitError(e->span, "nk:resolve:not_sendable",
                              keel::format("Captured variable '{}' of type '{}' is not Sendable in task worker",
                                           kv.key, prog.types.format(ts->type)).as_ref());
                }
            }
        }
    }

    if (outerCtx) {
        for (const auto &kv : sub.splitUsedExterns) {
            if (kv.value != 1u) continue;
            if (LocalBinding *ol = findLocal(*outerCtx, kv.key.as_ref())) {
                ol->isRead = true;
                if (ol->fnDepth < outerCtx->fnDepth)
                    outerCtx->splitUsedExterns.put(ol->name.clone(alloc), keel::u8{1});
            }
        }
    }

    keel::SmallArray<TypeId, 2> rts;
    if (!sub.expectedReturns.empty()) {
        for (TypeId r : sub.expectedReturns) rts.push_back(r);
    } else if (sub.returnArityKnown && sub.returnArity > 0u) {
        for (keel::u32 i = 0; i < sub.returnArity; ++i) rts.push_back(kTypeAny);
    }
    info.type = prog.types.makeFn(fps.as_ref(), rts.as_ref(), false);
    return info;
}

} // namespace numkit::nk_lang
