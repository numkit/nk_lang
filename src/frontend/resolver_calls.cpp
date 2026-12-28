#include "frontend/resolver_internal.hpp"
#include <numkit/nk_lang/native_module.hpp>

#include <keel/format.h>

namespace numkit::nk_lang {
namespace {

bool isMatOrDictTargetName(ResolverCtx &ctx, ModuleId modId, const Expr *callee,
                           bool &outIsDict, TypeId &outType)
{
    outIsDict = false;
    outType = kTypeInvalid;
    if (!callee || callee->kind != ExprKind::Ident) return false;
    const keel::StringRef nm = callee->strVal.as_ref();
    if (nm == "mat") {
        outIsDict = false;
        outType = ctx.prog.types.makeMat(kTypeAny, {});
        return true;
    }
    if (nm == "dict") {
        outIsDict = true;
        outType = ctx.prog.types.makeDict(kTypeAny, kTypeAny);
        return true;
    }
    if (const Symbol *sym = ctx.findTopSymbol(modId, nm)) {
        if (sym->kind == SymbolKind::TypeAlias) {
            const SemType &t = ctx.prog.types.get(sym->type);
            if (t.kind == SemTypeKind::Mat) { outIsDict = false; outType = sym->type; return true; }
            if (t.kind == SemTypeKind::Dict) { outIsDict = true; outType = sym->type; return true; }
        }
    }
    return false;
}

} // namespace


ResolvedExprInfo ResolverCtx::resolveMatOrDictCtor(ModuleId modId, FnContext *fnCtx,
                                                       Expr *e, bool isDict, TypeId targetType)
{
    ResolvedExprInfo info;
    TypeId elemHint = kTypeInvalid, valHint = kTypeInvalid;
    const SemType &tt = prog.types.get(targetType);
    if (!e->lhs->typeArgs.empty()) {
        elemHint = (e->lhs->typeArgs[0].kind == TypeOrDimKind::Type)
            ? resolveTypeAst(modId, e->lhs->typeArgs[0].typeArg.get(), false, false, true)
            : kTypeAny;
        if (isDict) {
            valHint = (e->lhs->typeArgs.size() >= 2u && e->lhs->typeArgs[1].kind == TypeOrDimKind::Type)
                ? resolveTypeAst(modId, e->lhs->typeArgs[1].typeArg.get(), false, false, true)
                : kTypeAny;
        }
    } else if (tt.kind == SemTypeKind::Mat) {
        elemHint = tt.elemType;
    } else if (tt.kind == SemTypeKind::Dict) {
        elemHint = tt.elemType;
        valHint = tt.valType;
    }

    if (e->argRows.empty()) {
        if (isDict) {
            const TypeId k = (elemHint != kTypeInvalid) ? elemHint : kTypeAny;
            const TypeId v = (valHint != kTypeInvalid) ? valHint : kTypeAny;
            info.type = prog.types.makeDict(k, v);
        } else {
            const TypeId el = (elemHint != kTypeInvalid) ? elemHint : kTypeAny;
            ShapeDim d[2] = {{ShapeDimKind::Fixed, 0, 0u}, {ShapeDimKind::Fixed, 0, 0u}};
            info.type = prog.types.makeMat(el, d);
        }
        return info;
    }

    // Reject mat<i32>(M) on a matrix M (§2.5.1)
    if (!isDict && e->argRows.size() == 1u && e->argRows[0].args.size() == 1u && !e->lhs->typeArgs.empty()) {
        const ResolvedExprInfo a0 = resolveExpr(modId, fnCtx, e->argRows[0].args[0].value.get());
        if (prog.types.get(a0.type).kind == SemTypeKind::Mat && prog.types.isNumeric(elemHint)) {
            emitError(e->span, "nk:resolve:mat_cast_constructor",
                      keel::format("'mat<{}>(M)' is not an elementwise cast; write '{}(M)'",
                                   prog.types.format(elemHint), prog.types.format(elemHint)).as_ref());
        }
    }

    keel::i64 expectedCols = -1;
    TypeId inferredEl = kTypeInvalid;
    TypeId inferredVal = kTypeInvalid;
    bool allDefaultIntOrI64 = true;
    for (auto &row : e->argRows) {
        if (row.meta.hasAmbiguousGeneric) keel::discard(resolveAmbiguousCallRow(modId, fnCtx, row));
        const keel::i64 rc = keel::as<keel::i64>(row.args.size());
        if (isDict && rc != 2) {
            emitError(e->span, "nk:resolve:dict_pair_arity", "Each row in 'dict(...)' must contain exactly 2 entries: key, value");
        }
        if (expectedCols < 0) expectedCols = rc;
        else if (rc != expectedCols)
            emitError(e->span, "nk:resolve:table_row_mismatch", "All rows in table constructor must have the same number of columns");
        for (keel::usize ci = 0; ci < row.args.size(); ++ci) {
            const TypeId hint = (isDict && ci == 1u) ? valHint : elemHint;
            const ResolvedExprInfo ai = resolveExpr(modId, fnCtx, row.args[ci].value.get(), hint);
            if (isDict && ci == 0u) {
                if (ai.type != kTypeAny && !prog.types.isHashableKey(ai.type) && ai.type != kTypeInvalid) {
                    emitError(row.args[ci].span, "nk:resolve:unhashable_key",
                              keel::format("Type '{}' cannot be used as a dict key", prog.types.format(ai.type)).as_ref());
                }
                inferredEl = (inferredEl == kTypeInvalid) ? ai.type : joinTypes(prog.types, inferredEl, ai.type);
            } else if (isDict && ci == 1u) {
                inferredVal = (inferredVal == kTypeInvalid) ? ai.type : joinTypes(prog.types, inferredVal, ai.type);
            } else {
                if (ai.type != kTypeI64 && !ai.constVal.isAdaptableInt) allDefaultIntOrI64 = false;
                inferredEl = (inferredEl == kTypeInvalid) ? ai.type : joinTypes(prog.types, inferredEl, ai.type);
            }
        }
    }
    if (isDict) {
        const TypeId k = (elemHint != kTypeInvalid && elemHint != kTypeAny) ? elemHint
            : (inferredEl != kTypeInvalid ? inferredEl : kTypeAny);
        const TypeId v = (valHint != kTypeInvalid && valHint != kTypeAny) ? valHint
            : (inferredVal != kTypeInvalid ? inferredVal : kTypeAny);
        info.type = prog.types.makeDict(k, v);
    } else {
        if (tt.kind == SemTypeKind::Mat && tt.dims.size() > 2u) {
            emitError(e->span, "nk:resolve:mat_table_nd",
                      "Table constructor 'mat(...)' only supports 2D shapes; use zeros/reshape/stack for N-D");
        }
        const TypeId el = (elemHint != kTypeInvalid && elemHint != kTypeAny) ? elemHint
            : (allDefaultIntOrI64 ? kTypeF64 : (inferredEl != kTypeInvalid ? inferredEl : kTypeAny));
        const keel::i64 rows = keel::as<keel::i64>(e->argRows.size());
        ShapeDim d[2] = {{ShapeDimKind::Fixed, rows, 0u}, {ShapeDimKind::Fixed, keel::max<keel::i64>(0, expectedCols), 0u}};
        if (tt.kind == SemTypeKind::Mat && tt.dims.size() == 2u) {
            if (tt.dims[0].kind == ShapeDimKind::Fixed && tt.dims[0].fixedVal != rows)
                emitError(e->span, "nk:resolve:shape_mismatch", "Table constructor row count does not match fixed axis");
            if (tt.dims[1].kind == ShapeDimKind::Fixed && tt.dims[1].fixedVal != expectedCols)
                emitError(e->span, "nk:resolve:shape_mismatch", "Table constructor column count does not match fixed axis");
        }
        info.type = prog.types.makeMat(el, d);
    }
    return info;
}

ResolvedExprInfo ResolverCtx::resolveMFileCall(ModuleId modId, FnContext *fnCtx,
                                                   Expr *e, ModuleId mModId,
                                                   keel::StringRef /*fnName*/)
{
    ResolvedExprInfo info;
    if (fnCtx && fnCtx->isInTaskWorker) {
        emitError(e->span, "nk:resolve:mfile_in_task",
                  "Calling .m code inside 'task.spawn' or 'task.parMap' is forbidden in v1.0");
    }
    const MFileSig &sig = prog.modules[mModId].mfileSig;
    if (!e->argRows.empty()) {
        auto &row = e->argRows[0];
        if (row.meta.hasAmbiguousGeneric) keel::discard(resolveAmbiguousCallRow(modId, fnCtx, row));
        for (const auto &arg : row.args) {
            const ResolvedExprInfo ai = resolveExpr(modId, fnCtx, arg.value.get());
            if (!arg.name.empty() && !sig.hasVarargin) {
                bool known = false;
                for (const auto &pn : sig.paramNames) if (pn.as_ref() == arg.name.as_ref()) known = true;
                for (const auto &af : sig.argBlockFields) if (af.as_ref() == arg.name.as_ref()) known = true;
                if (!known) {
                    emitError(arg.span, "nk:resolve:unknown_named_arg",
                              keel::format("Unknown named argument '.{}' for .m function '{}'",
                                           arg.name, sig.primaryName).as_ref());
                }
            }
            keel::discard(ai);
        }
    }
    info.type = kTypeAny;
    const keel::i32 nout = keel::max<keel::i32>(1, sig.maxOutputs);
    for (keel::i32 i = 0; i < nout; ++i) info.multiTypes.push_back(kTypeAny);
    return info;
}


ResolvedExprInfo ResolverCtx::resolveCall(ModuleId modId, FnContext *fnCtx,
                                              Expr *e, TypeId expectedType,
                                              bool hasTrailingBlock)
{
    ResolvedExprInfo info;
    if (!e->lhs) return info;

    // Detect misplaced unshadowed use(...) outside top-level UseStmt (§9.1.1)
    if (e->lhs->kind == ExprKind::Ident && e->lhs->strVal.as_ref() == "use"
        && (!fnCtx || !findLocal(*fnCtx, "use")) && !findTopSymbol(modId, "use")) {
        emitError(e->span, "nk:resolve:misplaced_use",
                  "'use(\"...\")' is only allowed at module top level: write '[pub] name = use(\"...\");'");
        info.type = kTypeInvalid;
        return info;
    }
    // Detect ifelse(...) (§10.3)
    if (e->lhs->kind == ExprKind::Ident && e->lhs->strVal.as_ref() == "ifelse"
        && (!fnCtx || !findLocal(*fnCtx, "ifelse")) && !findTopSymbol(modId, "ifelse")) {
        emitError(e->span, "nk:resolve:ifelse_builtin",
                  "Use 'if cond { a } else { b }' for bool or 'where(mask, a, b)' for mat<bool>");
        info.type = kTypeInvalid;
        return info;
    }

    // Table `;` validation (§10.3)
    bool isDictTbl = false;
    TypeId tblType = kTypeInvalid;
    const bool isMatOrDict = isMatOrDictTargetName(*this, modId, e->lhs.get(), isDictTbl, tblType);
    if (e->hasTableSemicolon && !isMatOrDict) {
        emitError(e->span, "nk:resolve:table_semicolon",
                  "Semicolon ';' inside '(...)' is only valid in 'mat' and 'dict' constructors (check for unclosed ')')");
    }
    if (isMatOrDict) {
        const TypeId tgt = (expectedType != kTypeInvalid && expectedType != kTypeAny)
            ? expectedType : tblType;
        return resolveMatOrDictCtor(modId, fnCtx, e, isDictTbl, tgt);
    }

    // Scalar casts (f32(x), i64(M), str(x), i64([id1, id2]), list(...), box(...))
    if (e->lhs->kind == ExprKind::Ident && (!fnCtx || !findLocal(*fnCtx, e->lhs->strVal.as_ref()))) {
        const keel::StringRef nm = e->lhs->strVal.as_ref();
        TypeId scTy = lookupBuiltinScalarType(nm);
        if (scTy == kTypeInvalid) {
            if (const Symbol *ts = findTopSymbol(modId, nm);
                ts && ts->kind == SymbolKind::TypeAlias && prog.types.isNumeric(ts->type)) {
                scTy = ts->type;
            }
        }
        if (scTy != kTypeInvalid) {
            if (!e->argRows.empty() && !e->argRows[0].args.empty()) {
                Expr *a0 = e->argRows[0].args[0].value.get();
                // Direct explicit elementwise cast T([e1, e2; ...]) without intermediate mat<f64> (§2.5.1).
                if (e->argRows.size() == 1u && e->argRows[0].args.size() == 1u
                    && a0 && a0->kind == ExprKind::MatLit && prog.types.isNumeric(scTy)) {
                    const keel::i64 rows = keel::as<keel::i64>(a0->matRows.size());
                    keel::i64 cols = -1;
                    for (auto &mr : a0->matRows) {
                        if (mr.meta.hasAmbiguousGeneric)
                            keel::discard(resolveAmbiguousExprList(modId, fnCtx, mr.elems, mr.meta));
                        if (cols < 0) cols = keel::as<keel::i64>(mr.elems.size());
                        for (auto &el : mr.elems) {
                            const ResolvedExprInfo ei = resolveExpr(modId, fnCtx, el.get(), kTypeInvalid);
                            const SemType &et = prog.types.get(ei.type);
                            const TypeId bEl = (et.kind == SemTypeKind::Mat) ? et.elemType : ei.type;
                            if (bEl != kTypeAny && bEl != kTypeInvalid
                                && !prog.types.isNumeric(bEl) && bEl != kTypeBool
                                && prog.types.get(bEl).kind != SemTypeKind::Enum) {
                                emitError(el->span, "nk:resolve:type_mismatch",
                                          keel::format("Cannot cast element of type '{}' to '{}'",
                                                       prog.types.format(ei.type), prog.types.format(scTy)).as_ref());
                            }
                        }
                    }
                    ShapeDim d[2] = {
                        {ShapeDimKind::Fixed, rows, 0u},
                        {ShapeDimKind::Fixed, keel::max<keel::i64>(0, cols), 0u},
                    };
                    const TypeId outTy = prog.types.makeMat(scTy, d);
                    ResolvedExprInfo mlInfo; mlInfo.type = outTy;
                    recordExpr(prog.modules[modId], a0, mlInfo);
                    info.type = outTy;
                    return info;
                }
                const ResolvedExprInfo ai = resolveExpr(modId, fnCtx, a0);
                if (nm == "str" && ai.type != kTypeAny && ai.type != kTypeInvalid && !prog.types.isScalar(ai.type)) {
                    emitError(e->span, "nk:resolve:str_non_scalar",
                              "str(x) accepts only scalars; use str.(M) for matrices or fmt(\"{}\", x)");
                }
                if (prog.types.get(ai.type).kind == SemTypeKind::Mat && prog.types.isNumeric(scTy)) {
                    info.type = prog.types.makeMat(scTy, prog.types.get(ai.type).dims.as_ref());
                    return info;
                }
            }
            info.type = scTy;
            return info;
        }
        if (nm == "list") {
            TypeId elemHint = (e->lhs->typeArgs.empty()) ? kTypeInvalid
                : resolveTypeAst(modId, e->lhs->typeArgs[0].typeArg.get(), false, false, true);
            if (elemHint == kTypeInvalid && prog.types.get(expectedType).kind == SemTypeKind::List)
                elemHint = prog.types.get(expectedType).elemType;
            TypeId inf = kTypeInvalid;
            if (!e->argRows.empty()) {
                for (auto &arg : e->argRows[0].args) {
                    const ResolvedExprInfo ai = resolveExpr(modId, fnCtx, arg.value.get(), elemHint);
                    inf = (inf == kTypeInvalid) ? ai.type : joinTypes(prog.types, inf, ai.type);
                }
            }
            const TypeId finalEl = (elemHint != kTypeInvalid && elemHint != kTypeAny) ? elemHint
                : (inf != kTypeInvalid ? inf : kTypeAny);
            info.type = prog.types.makeList(finalEl);
            return info;
        }
        if (nm == "box") {
            TypeId el = (!e->lhs->typeArgs.empty())
                ? resolveTypeAst(modId, e->lhs->typeArgs[0].typeArg.get(), false, false, true)
                : kTypeInvalid;
            if (!e->argRows.empty() && !e->argRows[0].args.empty()) {
                const ResolvedExprInfo ai = resolveExpr(modId, fnCtx, e->argRows[0].args[0].value.get(), el);
                if (el == kTypeInvalid) el = ai.type;
            }
            info.type = prog.types.makeBox(el != kTypeInvalid ? el : kTypeAny);
            return info;
        }
        // Struct constructor or direct Prelude builtin
        if (Symbol *sym = findTopSymbol(modId, nm)) {
            sym->isUsed = true;
            if (sym->kind == SymbolKind::StructType) return resolveStructCtor(modId, fnCtx, e, sym->type);
            if (sym->kind == SymbolKind::TypeAlias) {
                const SemType &at = prog.types.get(sym->type);
                if (at.kind == SemTypeKind::Struct) return resolveStructCtor(modId, fnCtx, e, sym->type);
                if (prog.types.isScalar(sym->type)) {
                    if (!e->argRows.empty() && !e->argRows[0].args.empty())
                        keel::discard(resolveExpr(modId, fnCtx, e->argRows[0].args[0].value.get()));
                    info.type = sym->type;
                    return info;
                }
            }
            if (sym->kind == SymbolKind::ModuleImport && sym->targetModuleId != kInvalidId) {
                const auto &dep = prog.modules[sym->targetModuleId];
                if (dep.kind == ModuleKind::MFileFunction || dep.kind == ModuleKind::MFileClass)
                    return resolveMFileCall(modId, fnCtx, e, sym->targetModuleId, nm);
            }
            if (sym->kind == SymbolKind::ModuleFn) {
                return bindAndResolveFnCall(modId, fnCtx, e, sym->type, modId, sym->id,
                                            kInvalidId, kTypeInvalid, false, hasTrailingBlock);
            }
            if (sym->kind == SymbolKind::BuiltinFn && !sym->constVal.strVal.empty()) {
                const keel::StringRef q = sym->constVal.strVal.as_ref();
                const keel::usize dot = q.find('.');
                if (dot != keel::kInvalidIndex) {
                    const keel::StringRef mn = q.substr(0u, dot);
                    const keel::StringRef fnNm = q.substr(dot + 1u);
                    if (const NativeModuleDef *nmDef = opts.nativeModules ? opts.nativeModules->get(mn) : nullptr) {
                        if (const NativeFnDef *nf = nmDef->findFn(fnNm))
                            return resolveNativeModuleCall(modId, fnCtx, e, loadStdModule(mn, e->span), *nf, mn, fnNm, hasTrailingBlock);
                    }
                    ExternalFnSig extSig;
                    if (opts.externalInspector && opts.externalInspector(ExternalQueryKind::FunctionSig, mn, fnNm, extSig, opts.externalInspectorCtx))
                        return resolveExternalModuleCall(modId, fnCtx, e, mn, fnNm, extSig, hasTrailingBlock);
                }
            }
        } else if (const auto *bf = findPreludeFn(nm)) {
            if (hasTrailingBlock && !bf->isTrailingBlockContainer)
                emitError(e->span, "nk:resolve:trailing_block_not_ref_fn",
                          "Trailing block requires the last parameter to have type 'ref<fn()>'");
            return resolveBuiltinCall(modId, fnCtx, e, bf, {}, expectedType);
        }
    }

    // Qualified call: mod.fn(...), obj.method(...), Type.static(...)
    if (e->lhs->kind == ExprKind::FieldAccess && e->lhs->lhs) {
        const keel::StringRef member = e->lhs->strVal.as_ref();
        if (e->lhs->lhs->kind == ExprKind::Ident && (!fnCtx || !findLocal(*fnCtx, e->lhs->lhs->strVal.as_ref()))) {
            const keel::StringRef head = e->lhs->lhs->strVal.as_ref();
            if (Symbol *ms = findTopSymbol(modId, head)) {
                ms->isUsed = true;
                if (ms->kind == SymbolKind::ModuleImport && ms->targetModuleId != kInvalidId) {
                    const auto &dep = prog.modules[ms->targetModuleId];
                    if (dep.kind == ModuleKind::StdBuiltin) {
                        if (const auto *bf = findStdModuleFn(dep.canonicalPath.as_ref(), member)) {
                            if (hasTrailingBlock && !bf->isTrailingBlockContainer)
                                emitError(e->span, "nk:resolve:trailing_block_not_ref_fn",
                                          "Trailing block requires the last parameter to have type 'ref<fn()>'");
                            return resolveBuiltinCall(modId, fnCtx, e, bf, dep.canonicalPath.as_ref(), expectedType);
                        }
                        if (const NativeModuleDef *nmDef = opts.nativeModules ? opts.nativeModules->get(dep.canonicalPath.as_ref()) : nullptr) {
                            if (const NativeFnDef *nf = nmDef->findFn(member))
                                return resolveNativeModuleCall(modId, fnCtx, e, ms->targetModuleId, *nf, dep.canonicalPath.as_ref(), member, hasTrailingBlock);
                        }
                        if (ExternalFnSig extSig; opts.externalInspector && opts.externalInspector(ExternalQueryKind::FunctionSig, dep.canonicalPath.as_ref(), member, extSig, opts.externalInspectorCtx))
                            return resolveExternalModuleCall(modId, fnCtx, e, dep.canonicalPath.as_ref(), member, extSig, hasTrailingBlock);
                        emitError(e->span, "nk:resolve:unknown_member",
                                  keel::format("Module '{}' has no function '{}'", dep.canonicalPath, member).as_ref());
                        return info;
                    }
                    if (dep.kind == ModuleKind::MFileFunction || dep.kind == ModuleKind::MFileClass)
                        return resolveMFileCall(modId, fnCtx, e, ms->targetModuleId, member);
                    if (dep.kind == ModuleKind::Source) {
                        if (Symbol *es = findExportSymbol(ms->targetModuleId, member, e->span, true)) {
                            if (es->kind == SymbolKind::StructType)
                                return resolveStructCtor(modId, fnCtx, e, es->type);
                            if (es->kind == SymbolKind::ModuleFn)
                                return bindAndResolveFnCall(modId, fnCtx, e, es->type, ms->targetModuleId,
                                                            es->id, kInvalidId, kTypeInvalid, false, hasTrailingBlock);
                            return bindAndResolveFnCall(modId, fnCtx, e, es->type, ms->targetModuleId,
                                                        es->id, kInvalidId, kTypeInvalid, false, hasTrailingBlock);
                        }
                        return info;
                    }
                }
                if (ms->kind == SymbolKind::StructType) {
                    TypeId stTy = ms->type;
                    const auto &baseSi = prog.types.structInfo(prog.types.get(stTy).defIdx);
                    if (baseSi.isGenericTemplate && e->lhs->lhs && !e->lhs->lhs->typeArgs.empty()) {
                        stTy = instantiateStruct(baseSi.moduleId, baseSi.templateSymId,
                                                 e->lhs->lhs->typeArgs.as_ref(), modId, e->span, true);
                    }
                    const auto &si = prog.types.structInfo(prog.types.get(stTy).defIdx);
                    for (keel::usize mi = 0; mi < si.methods.size(); ++mi) {
                        const auto &m = si.methods[mi];
                        if (m.name.as_ref() == member) {
                            return bindAndResolveFnCall(modId, fnCtx, e, m.fnType, si.moduleId,
                                                        si.templateSymId, keel::as<keel::u32>(mi),
                                                        stTy, m.takesSelf, hasTrailingBlock);
                        }
                    }
                    emitError(e->span, "nk:resolve:unknown_member",
                              keel::format("Struct '{}' has no static method '{}'", si.name, member).as_ref());
                    return info;
                }
            }
            // Static core methods: str.fromUtf8, str.join, f64.parse, i64.parse, mat.fill/row/col, list.from
            const TypeId sc = lookupBuiltinScalarType(head);
            const SemTypeKind sk = (sc != kTypeInvalid) ? prog.types.get(sc).kind
                : (head == "mat" ? SemTypeKind::Mat : (head == "list" ? SemTypeKind::List : SemTypeKind::Invalid));
            if (const auto *cm = findCoreMethod(sk, member, true)) {
                if (!e->argRows.empty()) {
                    for (auto &arg : e->argRows[0].args)
                        keel::discard(resolveExpr(modId, fnCtx, arg.value.get()));
                }
                if (cm->fixedRet != kTypeInvalid) info.type = cm->fixedRet;
                else if (head == "f64") info.type = prog.types.makeOpt(kTypeF64);
                else if (head == "i64") info.type = prog.types.makeOpt(kTypeI64);
                else info.type = kTypeAny;
                return info;
            }
        }
        // Instance method call: obj.method(...) or obj.method.(...)
        const ResolvedExprInfo objInfo = resolveExpr(modId, fnCtx, e->lhs->lhs.get());
        TypeId ownerTy = objInfo.type;
        if (prog.types.get(ownerTy).kind == SemTypeKind::Ref
            || prog.types.get(ownerTy).kind == SemTypeKind::Box)
            ownerTy = prog.types.get(ownerTy).elemType;
        const SemType &ot = prog.types.get(ownerTy);
        if (ot.kind == SemTypeKind::ExtHandle) {
            if (const auto *hm = findHandleMethod(ot.handleTag.as_ref(), member)) {
                const keel::i32 totalArgs = e->argRows.empty() ? 0 : keel::as<keel::i32>(e->argRows[0].args.size());
                if (totalArgs < hm->minArgs)
                    emitError(e->span, "nk:resolve:missing_arg", keel::format("Too few arguments to '{}': expected >= {}, got {}", member, hm->minArgs, totalArgs).as_ref());
                if (hm->maxArgs >= 0 && totalArgs > hm->maxArgs)
                    emitError(e->span, "nk:resolve:too_many_args", keel::format("Too many arguments to '{}': expected <= {}, got {}", member, hm->maxArgs, totalArgs).as_ref());
                if (!e->argRows.empty()) {
                    bool seenN = false;
                    keel::HashMap<keel::String, keel::u8> seenH;
                    for (auto &arg : e->argRows[0].args) {
                        if (!arg.name.empty()) {
                            seenN = true;
                            if (seenH.contains(arg.name.as_ref()))
                                emitError(arg.span, "nk:resolve:duplicate_arg", keel::format("Duplicate named argument '.{}'", arg.name).as_ref());
                            else seenH.put(arg.name.clone(), keel::u8{1});
                            if (hm->paramCount > 0u) {
                                bool ok = false;
                                for (keel::u8 pi = 0u; pi < hm->paramCount; ++pi) if (hm->paramNames[pi] == arg.name.as_ref()) ok = true;
                                if (!ok) emitError(arg.span, "nk:resolve:unknown_named_arg", keel::format("Unknown named argument '.{}' for '{}'", arg.name, member).as_ref());
                            }
                        } else if (seenN) emitError(arg.span, "nk:resolve:pos_after_named", "Positional argument cannot follow a named argument");
                    }
                }
                if (ot.handleTag.as_ref() == "task.Channel" && !ot.typeArgs.empty()
                    && (member == "send" || member == "trySend" || member == "sendTimeout") && !e->argRows.empty() && !e->argRows[0].args.empty()) {
                    const TypeId elemTy = ot.typeArgs[0];
                    const ResolvedExprInfo vi = resolveExpr(modId, fnCtx, e->argRows[0].args[0].value.get(), elemTy);
                    if (!canImplicitlyConvert(prog.types, vi.type, elemTy, &vi.constVal))
                        emitError(e->argRows[0].args[0].span, "nk:resolve:type_mismatch", keel::format("Cannot send '{}' into task.Channel<{}>", prog.types.format(vi.type), prog.types.format(elemTy)).as_ref());
                    if (member == "sendTimeout" && e->argRows[0].args.size() >= 2u) {
                        const ResolvedExprInfo ti = resolveExpr(modId, fnCtx, e->argRows[0].args[1].value.get(), kTypeF64);
                        if (!canImplicitlyConvert(prog.types, ti.type, kTypeF64, &ti.constVal))
                            emitError(e->argRows[0].args[1].span, "nk:resolve:type_mismatch", "sendTimeout timeout must be numeric (f64)");
                    }
                    info.type = hm->fixedRet != kTypeInvalid ? hm->fixedRet : kTypeVoid;
                    return info;
                }
                if (ot.handleTag.as_ref() == "task.Channel" && member == "recvTimeout" && !e->argRows.empty() && !e->argRows[0].args.empty()) {
                    const ResolvedExprInfo ti = resolveExpr(modId, fnCtx, e->argRows[0].args[0].value.get(), kTypeF64);
                    if (!canImplicitlyConvert(prog.types, ti.type, kTypeF64, &ti.constVal))
                        emitError(e->argRows[0].args[0].span, "nk:resolve:type_mismatch", "recvTimeout timeout must be numeric (f64)");
                    info.type = ot.typeArgs.empty() ? kTypeAny : prog.types.makeOpt(ot.typeArgs[0]);
                    return info;
                }
                if (ot.handleTag.as_ref() == "task.Mutex" && member == "withLock" && !ot.typeArgs.empty() && !e->argRows.empty() && !e->argRows[0].args.empty()) {
                    const TypeId innerTy = ot.typeArgs[0];
                    keel::Array<SemFnParam> expParams;
                    expParams.push_back({keel::String::from("state", alloc), prog.types.makeRef(innerTy, false), false});
                    const TypeId expCb = prog.types.makeFn(expParams.as_ref(), {}, false);
                    Expr *cbArg = e->argRows[0].args[0].value.get();
                    const ResolvedExprInfo cbi = (cbArg && cbArg->kind == ExprKind::FnLit) ? resolveFnLit(modId, fnCtx, cbArg, expCb, false) : resolveExpr(modId, fnCtx, cbArg, expCb);
                    const SemType &cft = prog.types.get(cbi.type);
                    const TypeId ret = (cft.kind == SemTypeKind::Fn && !cft.returnTypes.empty()) ? cft.returnTypes[0] : kTypeVoid;
                    if (cft.kind != SemTypeKind::Fn || cft.fnParams.size() != 1u || (cft.fnParams[0].type != expParams[0].type && cft.fnParams[0].type != kTypeAny && !canImplicitlyConvert(prog.types, expParams[0].type, cft.fnParams[0].type, nullptr)))
                        emitError(e->argRows[0].args[0].span, "nk:resolve:type_mismatch", keel::format("Mutex.withLock expects fn(ref<{}>) R", prog.types.format(innerTy)).as_ref());
                    if (prog.types.get(ret).kind == SemTypeKind::Ref) emitError(e->span, "nk:resolve:ref_escape", "Reference borrowed inside Mutex.withLock cannot escape the lock scope");
                    info.type = ret;
                    return info;
                }
                if (ot.handleTag.as_ref() == "ffi.Lib" && member == "bind") {
                    if (!e->argRows.empty() && !e->argRows[0].args.empty()) {
                        const ResolvedExprInfo si = resolveExpr(modId, fnCtx, e->argRows[0].args[0].value.get(), kTypeStr);
                        if (!canImplicitlyConvert(prog.types, si.type, kTypeStr, &si.constVal))
                            emitError(e->argRows[0].args[0].span, "nk:resolve:type_mismatch", "ffi.Lib.bind symbol name must be a string");
                    }
                    if (e->lhs->typeArgs.empty() || !e->lhs->typeArgs[0].typeArg) { emitError(e->span, "nk:resolve:missing_type_arg", "ffi.Lib.bind<Fn>(symbol) requires an explicit C-ABI function type argument"); return info; }
                    const TypeId fnTy = resolveTypeAst(modId, e->lhs->typeArgs[0].typeArg.get(), false, false, true);
                    validateCAbiFnType(fnTy, e->span, "ffi.Lib.bind");
                    info.type = fnTy;
                    return info;
                }
                if (!e->argRows.empty()) for (auto &arg : e->argRows[0].args) keel::discard(resolveExpr(modId, fnCtx, arg.value.get()));
                info.type = (hm->fixedRet != kTypeInvalid) ? hm->fixedRet
                    : (ot.handleTag.as_ref() == "io.File" && member == "lines" ? prog.types.makeIter(kTypeStr)
                    : (ot.handleTag.as_ref() == "task.Handle" && !ot.typeArgs.empty() ? ot.typeArgs[0]
                    : (ot.handleTag.as_ref() == "task.Channel" && !ot.typeArgs.empty() ? prog.types.makeOpt(ot.typeArgs[0]) : kTypeAny)));
                return info;
            }
        }
        if (const auto *cm = findCoreMethod(ot.kind, member, false)) {
            if (!e->argRows.empty()) {
                for (auto &arg : e->argRows[0].args)
                    keel::discard(resolveExpr(modId, fnCtx, arg.value.get()));
            }
            if (cm->fixedRet != kTypeInvalid) info.type = cm->fixedRet;
            else if (ot.kind == SemTypeKind::Str && member == "bytes") info.type = prog.types.makeMat(kTypeU8, {});
            else if (ot.kind == SemTypeKind::Str && member == "chars") info.type = prog.types.makeIter(kTypeStr);
            else if (ot.kind == SemTypeKind::Str && member == "charIndices") info.type = prog.types.makeIter(kTypeI64);
            else if (ot.kind == SemTypeKind::Str && member == "split") info.type = prog.types.makeList(kTypeStr);
            else if (ot.kind == SemTypeKind::Str) info.type = prog.types.makeOpt(kTypeI64);
            else if (ot.kind == SemTypeKind::List) info.type = ot.elemType;
            else if (ot.kind == SemTypeKind::Dict && member == "get") info.type = prog.types.makeOpt(ot.valType);
            else if (ot.kind == SemTypeKind::Dict && member == "getOr") info.type = ot.valType;
            else if (ot.kind == SemTypeKind::Dict && member == "keys") info.type = prog.types.makeList(ot.elemType);
            else if (ot.kind == SemTypeKind::Dict && member == "values") info.type = prog.types.makeList(ot.valType);
            else if (ot.kind == SemTypeKind::Range && member == "toMat") info.type = prog.types.makeMat(ot.elemType, {});
            else if (ot.kind == SemTypeKind::Iter && member == "next") info.type = prog.types.makeOpt(ot.elemType);
            else info.type = kTypeAny;
            return info;
        }
        // Detect calling scalar struct method without '.(' on mat<Struct> (§10.3)
        if (!e->isBroadcast && (ot.kind == SemTypeKind::Mat || ot.kind == SemTypeKind::List)
            && prog.types.get(ot.elemType).kind == SemTypeKind::Struct) {
            const auto &si = prog.types.structInfo(prog.types.get(ot.elemType).defIdx);
            for (const auto &m : si.methods) {
                if (m.name.as_ref() == member) {
                    emitError(e->span, "nk:resolve:missing_broadcast_dot",
                              keel::format("Method '{}.{}' expects a single element; use '.{}.(...)' for elementwise broadcast",
                                           si.name, member, member).as_ref());
                    return info;
                }
            }
        }
        if (ot.kind == SemTypeKind::Struct) {
            const auto &si = prog.types.structInfo(ot.defIdx);
            for (keel::usize mi = 0; mi < si.methods.size(); ++mi) {
                const auto &m = si.methods[mi];
                if (m.name.as_ref() == member) {
                    if (m.takesSelfRef && !objInfo.isLValue
                        && prog.types.get(objInfo.type).kind != SemTypeKind::Ref
                        && prog.types.get(objInfo.type).kind != SemTypeKind::Box) {
                        emitError(e->span, "nk:resolve:invalid_borrow",
                                  keel::format("Cannot call 'self: ref' method '{}' on a temporary value", member).as_ref());
                    }
                    return bindAndResolveFnCall(modId, fnCtx, e, m.fnType, si.moduleId,
                                                si.templateSymId, keel::as<keel::u32>(mi),
                                                ownerTy, m.takesSelf, hasTrailingBlock);
                }
            }
        }
    }

    // General callable expression: f(args) or f.(args)
    const ResolvedExprInfo calleeInfo = resolveExpr(modId, fnCtx, e->lhs.get());
    const SemType &ct = prog.types.get(calleeInfo.type);
    if (ct.kind == SemTypeKind::Fn && !ct.isDynamicFn) {
        return bindAndResolveFnCall(modId, fnCtx, e, calleeInfo.type, kInvalidId,
                                    kInvalidId, kInvalidId, kTypeInvalid,
                                    false, hasTrailingBlock);
    }
    keel::Array<BorrowPath> borrowPaths;
    bool anyUnpacked = false;
    bool sawListUnpack = false, sawMatUnpack = false;
    keel::usize unpackedIdx = 0u;
    if (!e->argRows.empty()) {
        auto &row = e->argRows[0];
        if (row.meta.hasAmbiguousGeneric) keel::discard(resolveAmbiguousCallRow(modId, fnCtx, row));
        for (keel::usize ai = 0; ai < row.args.size(); ++ai) {
            TypeId paramTy = kTypeInvalid;
            if (ct.kind == SemTypeKind::Fn && !ct.isDynamicFn && ai < ct.fnParams.size())
                paramTy = ct.fnParams[ai].type;
            const ResolvedExprInfo argInfo = resolveExpr(modId, fnCtx, row.args[ai].value.get(), paramTy);
            if (row.args[ai].value && row.args[ai].value->kind == ExprKind::Unary
                && row.args[ai].value->unaryOp == UnaryOp::Borrow) {
                BorrowPath bp;
                if (extractBorrowPath(row.args[ai].value->lhs.get(), fnCtx, bp)) {
                    bp.isMutable = true;
                    borrowPaths.push_back(keel::move(bp));
                }
            } else {
                BorrowPath bp;
                if (extractBorrowPath(row.args[ai].value.get(), fnCtx, bp)) {
                    bp.isMutable = false;
                    borrowPaths.push_back(keel::move(bp));
                }
            }
            const SemType &at = prog.types.get(argInfo.type);
            if (e->isBroadcast && (at.kind == SemTypeKind::Mat || at.kind == SemTypeKind::List || at.kind == SemTypeKind::Range)) {
                const bool elemFits = (paramTy == kTypeInvalid || paramTy == kTypeAny
                    || canImplicitlyConvert(prog.types, at.elemType, paramTy, nullptr));
                const bool wholeFits = (paramTy != kTypeInvalid && paramTy != kTypeAny
                    && canImplicitlyConvert(prog.types, argInfo.type, paramTy, nullptr));
                if (elemFits && (!wholeFits || at.elemType == paramTy)) {
                    anyUnpacked = true;
                    info.unpackedArgMask |= (1ULL << (ai < 63u ? ai : 63u));
                    unpackedIdx = ai;
                    if (at.kind == SemTypeKind::List) sawListUnpack = true;
                    else sawMatUnpack = true;
                }
            } else if (!e->isBroadcast && paramTy != kTypeInvalid && paramTy != kTypeAny
                       && (at.kind == SemTypeKind::Mat || at.kind == SemTypeKind::List)
                       && prog.types.get(paramTy).kind != SemTypeKind::Mat
                       && prog.types.get(paramTy).kind != SemTypeKind::List
                       && prog.types.get(paramTy).kind != SemTypeKind::Any
                       && prog.types.get(paramTy).kind != SemTypeKind::Ref
                       && canImplicitlyConvert(prog.types, at.elemType, paramTy, nullptr)) {
                emitError(e->span, "nk:resolve:missing_broadcast_dot",
                          "Function expects a single element; use 'f.(vec)' for elementwise broadcast");
            }
        }
    }
    if (e->isBroadcast && !anyUnpacked) {
        emitError(e->span, "nk:resolve:unnecessary_broadcast_dot",
                  "Broadcast call 'f.(...)' has no unpacked collection argument; remove the '.'");
    }
    if (sawListUnpack && sawMatUnpack) {
        emitError(e->span, "nk:resolve:mixed_broadcast_axes",
                  "Cannot mix 'list' and 'mat' unpacked axes in a single '.(' call; use mat.row/mat.col");
    }
    if (hasTrailingBlock) {
        bool okTrail = ct.isDynamicFn || calleeInfo.type == kTypeAny || calleeInfo.type == kTypeInvalid;
        if (ct.kind == SemTypeKind::Fn && !ct.isDynamicFn && !ct.fnParams.empty()) {
            const SemType &lastP = prog.types.get(ct.fnParams.back().type);
            if (lastP.kind == SemTypeKind::Ref && !lastP.isDynamicRef) {
                const SemType &inner = prog.types.get(lastP.elemType);
                if (inner.kind == SemTypeKind::Fn && !inner.isDynamicFn && inner.fnParams.empty())
                    okTrail = true;
            }
        }
        if (!okTrail) {
            emitError(e->span, "nk:resolve:trailing_block_not_ref_fn",
                      "Trailing block requires the last parameter to have type 'ref<fn()>'");
        }
    }
    if (borrowPaths.size() >= 2u) checkDisjointBorrows(borrowPaths, e->span);

    TypeId baseRet = (ct.kind == SemTypeKind::Fn && !ct.isDynamicFn)
        ? (ct.returnTypes.empty() ? kTypeVoid : ct.returnTypes[0])
        : kTypeAny;
    if (e->isBroadcast && anyUnpacked) {
        keel::discard(unpackedIdx);
        info.type = sawListUnpack ? prog.types.makeList(baseRet) : prog.types.makeMat(baseRet, {});
    } else {
        info.type = baseRet;
        if (ct.kind == SemTypeKind::Fn && !ct.isDynamicFn) {
            for (TypeId r : ct.returnTypes) info.multiTypes.push_back(r);
        }
    }
    return info;
}

ResolvedExprInfo ResolverCtx::resolveCallWithBlock(ModuleId modId, FnContext *fnCtx, Stmt *st)
{
    ResolvedExprInfo info;
    if (st->expr) info = resolveCall(modId, fnCtx, st->expr.get(), kTypeInvalid, true);
    if (fnCtx) {
        if (st->expr && st->expr->kind == ExprKind::Call && !st->expr->argRows.empty()) {
            keel::Array<BorrowPath> paths;
            for (const auto &a : st->expr->argRows[0].args) {
                if (a.value && a.value->kind == ExprKind::Unary && a.value->unaryOp == UnaryOp::Borrow) {
                    BorrowPath bp;
                    if (extractBorrowPath(a.value->lhs.get(), fnCtx, bp)) {
                        bp.isMutable = true; paths.push_back(keel::move(bp));
                    }
                }
            }
            if (!paths.empty()) {
                collectBlockRootPaths(st->block, *fnCtx, paths);
                checkDisjointBorrows(paths, st->span);
            }
        }
        // Trailing blocks execute 0..N times: restore pre-existing Definite Assignment afterward (§3.2.1).
        const keel::usize nLoc = fnCtx->locals.size();
        keel::Array<bool> origAssigned; origAssigned.reserve(nLoc);
        for (keel::usize i = 0; i < nLoc; ++i) origAssigned.push_back(fnCtx->locals[i].isAssigned);
        const bool prevTrail = fnCtx->isTrailingBlock;
        fnCtx->isTrailingBlock = true;
        TypeId unusedTrail = kTypeVoid;
        bool div = false;
        keel::discard(resolveBlock(modId, *fnCtx, st->block, false, kTypeInvalid, unusedTrail, div));
        fnCtx->isTrailingBlock = prevTrail;
        for (keel::usize i = 0; i < nLoc && i < fnCtx->locals.size(); ++i)
            fnCtx->locals[i].isAssigned = origAssigned[i];
    }
    return info;
}

} // namespace numkit::nk_lang
