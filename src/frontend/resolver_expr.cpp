#include "frontend/resolver_internal.hpp"

#include <keel/format.h>

namespace numkit::nk_lang {
namespace {

bool isGenericTargetForAmbig(ResolverCtx &ctx, ModuleId modId, FnContext *fnCtx, const Expr *e)
{
    if (!e || !e->hasAmbiguousGeneric || e->typeArgs.empty()) return true;
    if (e->kind == ExprKind::Ident) {
        const keel::StringRef nm = e->strVal.as_ref();
        if (fnCtx && ctx.findLocal(*fnCtx, nm)) return false;
        if (nm == "mat" || nm == "list" || nm == "dict" || nm == "range"
            || nm == "iter" || nm == "box" || nm == "opt" || nm == "isa" || nm == "bitcast")
            return true;
        if (const Symbol *sym = ctx.findTopSymbol(modId, nm)) {
            if (sym->kind == SymbolKind::TypeAlias && sym->declStmtIdx != kInvalidId) {
                const auto *st = ctx.prog.modules[modId].parse.module.items[sym->declStmtIdx].get();
                return st && !st->typeParams.empty();
            }
            if (sym->kind == SymbolKind::ModuleFn && sym->declStmtIdx != kInvalidId) {
                const auto *st = ctx.prog.modules[modId].parse.module.items[sym->declStmtIdx].get();
                return st && !st->typeParams.empty();
            }
            if (sym->kind == SymbolKind::StructType && sym->declStmtIdx != kInvalidId) {
                const auto *st = ctx.prog.modules[modId].parse.module.items[sym->declStmtIdx].get();
                return st && !st->typeParams.empty();
            }
            return false;
        }
        if (const auto *bf = findPreludeFn(nm)) return bf->genericParamCount > 0u;
        return false;
    }
    if (e->kind == ExprKind::FieldAccess && e->lhs) {
        const ResolvedExprInfo baseInfo = ctx.resolveExpr(modId, fnCtx, e->lhs.get(), kTypeInvalid);
        const SemType &bt = ctx.prog.types.get(baseInfo.type);
        if (bt.kind == SemTypeKind::Any || bt.kind == SemTypeKind::Invalid) return false;
        if (bt.kind == SemTypeKind::ModuleNs) {
            const auto &dep = ctx.prog.modules[bt.moduleId];
            if (dep.kind == ModuleKind::StdBuiltin) {
                if (const auto *fn = findStdModuleFn(dep.canonicalPath.as_ref(), e->strVal.as_ref()))
                    return fn->genericParamCount > 0u;
                return isStdModuleType(dep.canonicalPath.as_ref(), e->strVal.as_ref());
            }
            if (const SymbolId *es = dep.exports.get(e->strVal.as_ref())) {
                const Symbol &sym = dep.symbols[*es];
                if (sym.declStmtIdx != kInvalidId) {
                    const auto *st = dep.parse.module.items[sym.declStmtIdx].get();
                    return st && !st->typeParams.empty();
                }
            }
            return false;
        }
        if (bt.kind == SemTypeKind::Struct) {
            const auto &si = ctx.prog.types.structInfo(bt.defIdx);
            for (const auto &m : si.methods) {
                if (m.name.as_ref() == e->strVal.as_ref()) return m.isGeneric;
            }
            return false;
        }
        if (bt.kind == SemTypeKind::ExtHandle) {
            return bt.handleTag.as_ref() == "ffi.Lib" && e->strVal.as_ref() == "bind";
        }
        return false;
    }
    return true;
}

void collectAmbiguousLt(ResolverCtx &ctx, ModuleId modId, FnContext *fnCtx,
                        const Expr *e, keel::Array<keel::u32> &rejected)
{
    if (!e) return;
    if (e->hasAmbiguousGeneric && !isGenericTargetForAmbig(ctx, modId, fnCtx, e))
        rejected.push_back(e->genericLtToken);
    collectAmbiguousLt(ctx, modId, fnCtx, e->lhs.get(), rejected);
    collectAmbiguousLt(ctx, modId, fnCtx, e->rhs.get(), rejected);
    collectAmbiguousLt(ctx, modId, fnCtx, e->mid.get(), rejected);
    for (const auto &row : e->argRows)
        for (const auto &a : row.args) collectAmbiguousLt(ctx, modId, fnCtx, a.value.get(), rejected);
    for (const auto &ix : e->indices) collectAmbiguousLt(ctx, modId, fnCtx, ix.get(), rejected);
    for (const auto &mr : e->matRows)
        for (const auto &el : mr.elems) collectAmbiguousLt(ctx, modId, fnCtx, el.get(), rejected);
}

bool isNumericConst(const ConstVal &c) noexcept
{
    return c.kind == ConstKind::Int || c.kind == ConstKind::UInt
        || c.kind == ConstKind::Float || c.kind == ConstKind::Complex;
}

} // namespace

bool ResolverCtx::resolveAmbiguousExprList(ModuleId modId, FnContext *fnCtx,
                                             keel::Array<ExprPtr> &exprs, ExprListMeta &meta)
{
    if (!meta.hasAmbiguousGeneric) return false;
    keel::Array<keel::u32> rejected;
    for (const auto &e : exprs) collectAmbiguousLt(*this, modId, fnCtx, e.get(), rejected);
    if (rejected.empty()) { meta.hasAmbiguousGeneric = false; return false; }
    auto &mod = prog.modules[modId];
    keel::Array<ExprPtr> reparsed;
    keel::Array<Diagnostic> rdiags;
    if (reparseExprList(mod.source.as_ref(), mod.parse.tokens.as_ref(),
                          meta.listStartToken, meta.listEndToken, rejected.as_ref(),
                          reparsed, rdiags, alloc)) {
        exprs = keel::move(reparsed);
        meta.hasAmbiguousGeneric = false;
        return true;
    }
    meta.hasAmbiguousGeneric = false;
    return false;
}

bool ResolverCtx::resolveAmbiguousCallRow(ModuleId modId, FnContext *fnCtx, CallArgRow &row)
{
    if (!row.meta.hasAmbiguousGeneric) return false;
    keel::Array<keel::u32> rejected;
    for (const auto &a : row.args) collectAmbiguousLt(*this, modId, fnCtx, a.value.get(), rejected);
    if (rejected.empty()) { row.meta.hasAmbiguousGeneric = false; return false; }
    auto &mod = prog.modules[modId];
    keel::Array<CallArg> reparsed;
    keel::Array<Diagnostic> rdiags;
    if (reparseCallArgRow(mod.source.as_ref(), mod.parse.tokens.as_ref(),
                            row.meta.listStartToken, row.meta.listEndToken, rejected.as_ref(),
                            reparsed, rdiags, alloc)) {
        row.args = keel::move(reparsed);
        row.meta.hasAmbiguousGeneric = false;
        return true;
    }
    row.meta.hasAmbiguousGeneric = false;
    return false;
}

bool ResolverCtx::extractBorrowPath(const Expr *e, FnContext *fnCtx, BorrowPath &out) const
{
    out = BorrowPath{};
    if (!e) return false;
    const Expr *cur = e;
    if (cur->kind == ExprKind::Unary && cur->unaryOp == UnaryOp::Deref)
        cur = cur->lhs.get();
    keel::SmallArray<keel::String, 3> revFields;
    while (cur) {
        if (cur->kind == ExprKind::FieldAccess) {
            revFields.push_back(cur->strVal.clone());
            cur = cur->lhs.get();
        } else if (cur->kind == ExprKind::Index) {
            out.hasIndex = true;
            cur = cur->lhs.get();
        } else if (cur->kind == ExprKind::Unary && cur->unaryOp == UnaryOp::Deref) {
            out.crossesBox = true;
            cur = cur->lhs.get();
        } else if (cur->kind == ExprKind::Ident) {
            out.rootName = cur->strVal.clone();
            out.span = e->span;
            if (fnCtx) {
                if (const LocalBinding *lb = findLocal(*fnCtx, out.rootName.as_ref())) {
                    if (prog.types.get(lb->baseType).kind == SemTypeKind::Box) out.crossesBox = true;
                    if (lb->isNarrowedFromOpt) out.crossesNarrowedOpt = true;
                    if (prog.types.get(lb->flowType).kind == SemTypeKind::Mat
                        && prog.types.get(lb->flowType).elemType == kTypeStr)
                        out.crossesStrMat = true;
                }
                keel::String prefix = out.rootName.clone();
                for (keel::usize i = revFields.size(); i > 0u; --i) {
                    prefix.push_back('.');
                    prefix.append(revFields[i - 1u].as_ref());
                    if (fnCtx->narrowedFields.contains(prefix.as_ref()))
                        out.crossesNarrowedOpt = true;
                }
            }
            for (keel::usize i = revFields.size(); i > 0u; --i)
                out.fields.push_back(keel::move(revFields[i - 1u]));
            return true;
        } else {
            return false;
        }
    }
    return false;
}

ResolvedExprInfo ResolverCtx::resolveExpr(ModuleId modId, FnContext *fnCtx,
                                              Expr *e, TypeId expectedType)
{
    ResolvedExprInfo info;
    if (!e) return info;
    auto &mod = prog.modules[modId];
    switch (e->kind) {
    case ExprKind::IntLit: {
        info.constVal.isAdaptableInt = true;
        if (e->intBits <= 0x7FFFFFFFFFFFFFFFULL) {
            info.constVal.kind = ConstKind::Int;
            info.constVal.i64Val = keel::as<keel::i64>(e->intBits);
            info.type = kTypeI64;
        } else {
            info.constVal.kind = ConstKind::UInt;
            info.constVal.u64Bits = e->intBits;
            info.type = kTypeU64;
        }
        if (expectedType != kTypeInvalid && expectedType != kTypeAny) {
            const TypeId inner = (prog.types.get(expectedType).kind == SemTypeKind::Opt)
                ? prog.types.get(expectedType).elemType : expectedType;
            keel::String err;
            if (prog.types.isNumeric(inner)) {
                if (adaptConstLiteral(info.constVal, inner, prog.types, err))
                    info.type = inner;
                else if (!err.empty())
                    emitError(e->span, "nk:resolve:literal_out_of_range", err.as_ref());
            }
        }
        break;
    }
    case ExprKind::FloatLit: {
        info.constVal.kind = ConstKind::Float;
        info.constVal.isAdaptableFloat = true;
        info.constVal.f64Real = e->floatVal;
        info.type = kTypeF64;
        if (expectedType == kTypeF32 || expectedType == kTypeC32) {
            keel::String err;
            if (adaptConstLiteral(info.constVal, expectedType, prog.types, err))
                info.type = expectedType;
            else if (!err.empty())
                emitError(e->span, "nk:resolve:literal_out_of_range", err.as_ref());
        }
        break;
    }
    case ExprKind::ImagLit: {
        info.constVal.kind = ConstKind::Complex;
        info.constVal.isAdaptableComplex = true;
        info.constVal.f64Imag = e->floatVal;
        info.type = kTypeC64;
        if (expectedType == kTypeC32) {
            keel::String err;
            if (adaptConstLiteral(info.constVal, kTypeC32, prog.types, err))
                info.type = kTypeC32;
            else if (!err.empty())
                emitError(e->span, "nk:resolve:literal_out_of_range", err.as_ref());
        }
        break;
    }
    case ExprKind::StringLit:
        info.type = kTypeStr;
        info.constVal.kind = ConstKind::Str;
        info.constVal.strVal = e->strVal.clone(alloc);
        break;
    case ExprKind::BoolLit:
        info.type = kTypeBool;
        info.constVal.kind = ConstKind::Bool;
        info.constVal.boolVal = e->boolVal;
        break;
    case ExprKind::NoneLit:
        info.type = kTypeNone;
        break;
    case ExprKind::ColonAll:
        info.type = prog.types.makeRange(kTypeI64);
        break;
    case ExprKind::EndSentinel:
        if (!fnCtx || fnCtx->endIndexDepth == 0u) {
            emitError(e->span, "nk:resolve:end_outside_index",
                      "'end' is only valid inside '[...]' indexing expressions");
        }
        info.type = kTypeI64;
        break;
    case ExprKind::Ident: {
        const keel::StringRef nm = e->strVal.as_ref();
        if (const ShapeDim *cd = concreteDimParams.get(nm)) {
            if (cd->kind == ShapeDimKind::Fixed && cd->fixedVal >= 1) {
                info.type = kTypeI64;
                info.constVal.kind = ConstKind::Int;
                info.constVal.i64Val = cd->fixedVal;
            } else {
                emitError(e->span, "nk:resolve:dynamic_dim_as_value",
                          keel::format("Dimension parameter '{}' is used as a runtime value, requiring a statically known size >= 1 at call site",
                                       nm).as_ref());
                info.type = kTypeI64;
            }
            break;
        }
        if (inUninstantiatedGeneric && currentTypeParamMap.contains(nm)) {
            usedAsValueDimParams.put(keel::String::from(nm, alloc), keel::u8{1});
            info.type = kTypeI64;
            break;
        }
        if (fnCtx) {
            if (LocalBinding *lb = findLocal(*fnCtx, nm)) {
                if (!lb->isAssigned && lb->kind == SymbolKind::LocalVar) {
                    emitError(e->span, "nk:resolve:unassigned_var",
                              keel::format("Variable '{}' is used before definite assignment", nm).as_ref());
                }
                lb->isRead = true;
                if (lb->hasPendingValueMut) lb->readSincePendingMut = true;
                fnCtx->splitUsedExterns.put(lb->name.clone(alloc), keel::u8{0});
                info.type = (lb->flowType != kTypeInvalid) ? lb->flowType : lb->baseType;
                info.resolvedSym = lb->symId;
                info.isLValue = (lb->fnDepth == fnCtx->fnDepth);
                if (lb->fnDepth < fnCtx->fnDepth) {
                    fnCtx->splitUsedExterns.put(lb->name.clone(alloc), keel::u8{1});
                }
                BorrowPath bp;
                if (extractBorrowPath(e, fnCtx, bp)) checkBorrowConflictWithAccess(*fnCtx, bp, false, true);
                break;
            }
        }
        if (Symbol *sym = findTopSymbol(modId, nm)) {
            sym->isUsed = true;
            if (fnCtx) fnCtx->splitUsedExterns.put(sym->name.clone(alloc), keel::u8{1});
            if (sym->kind == SymbolKind::TypeAlias && sym->wasAssignOrAlias) {
                emitError(e->span, "nk:resolve:type_alias_as_value",
                          keel::format("'{}' is a type alias, not an instance; add '()' to call its constructor: '{}()'",
                                       nm, nm).as_ref());
                info.type = kTypeInvalid;
                break;
            }
            if (sym->kind == SymbolKind::StructType || sym->kind == SymbolKind::EnumType
                || sym->kind == SymbolKind::TypeAlias) {
                emitError(e->span, "nk:resolve:type_as_value",
                          keel::format("Type '{}' cannot be used as a value; use 'isa<{}>(x)' or call '{}()'",
                                       nm, nm, nm).as_ref());
                info.type = sym->type;
                break;
            }
            if (fnCtx && fnCtx->isModuleFn && sym->kind == SymbolKind::ScriptVar) {
                emitError(e->span, "nk:resolve:script_var_in_module_fn",
                          keel::format("Module function cannot access script variable '{}'", nm).as_ref());
            }
            info.type = sym->type;
            info.resolvedSym = sym->id;
            info.isLValue = (sym->kind == SymbolKind::ScriptVar);
            info.constVal = cloneConstVal(sym->constVal, alloc);
            if (sym->kind == SymbolKind::ModuleFn && !e->typeArgs.empty()) {
                keel::Array<TypeId> targs;
                keel::Array<ShapeDim> dargs;
                for (const auto &ta : e->typeArgs) {
                    if (ta.kind == TypeOrDimKind::Type)
                        targs.push_back(resolveTypeAst(modId, ta.typeArg.get(), false, false, true));
                    else if (ta.kind == TypeOrDimKind::IntDim)
                        dargs.push_back({ShapeDimKind::Fixed, keel::as<keel::i64>(ta.intDim), 0u});
                }
                info.monomorphId = recordMonomorph(modId, sym->id, targs.as_ref(), dargs.as_ref(), sym->type);
            }
            break;
        }
        if (const auto *pc = findPreludeConst(nm)) {
            info.type = pc->type;
            info.constVal.kind = ConstKind::Float;
            info.constVal.f64Real = pc->val;
            break;
        }
        if (findPreludeFn(nm)) {
            info.type = prog.types.makeFn({}, {}, true);
            break;
        }
        if (isBuiltinTypeName(nm)) {
            emitError(e->span, "nk:resolve:type_as_value",
                      keel::format("Built-in type '{}' cannot be used as a value; use 'isa<{}>(x)'", nm, nm).as_ref());
            info.type = kTypeInvalid;
            break;
        }
        emitError(e->span, "nk:resolve:unknown_ident",
                  keel::format("Undefined identifier '{}'", nm).as_ref());
        break;
    }
    case ExprKind::ShortEnumLit: {
        if (expectedType != kTypeInvalid) {
            const TypeId inner = (prog.types.get(expectedType).kind == SemTypeKind::Opt)
                ? prog.types.get(expectedType).elemType : expectedType;
            const SemType &et = prog.types.get(inner);
            if (et.kind == SemTypeKind::Enum) {
                const auto &ei = prog.types.enumInfo(et.defIdx);
                bool found = false;
                for (const auto &v : ei.variants) {
                    if (v.name.as_ref() == e->strVal.as_ref()) {
                        found = true;
                        info.type = inner;
                        info.constVal.kind = ConstKind::EnumVal;
                        info.constVal.enumType = inner;
                        info.constVal.i64Val = v.signedVal;
                        info.constVal.u64Bits = v.unsignedBits;
                        break;
                    }
                }
                if (!found)
                    emitError(e->span, "nk:resolve:unknown_enum_variant",
                              keel::format("Enum '{}' has no variant '{}'", ei.name, e->strVal).as_ref());
                break;
            }
        }
        info.type = kTypeAny;
        break;
    }
    case ExprKind::StructLit: info = resolveStructLit(modId, fnCtx, e, expectedType); break;
    case ExprKind::Unary: info = resolveUnary(modId, fnCtx, e); break;
    case ExprKind::Binary: info = resolveBinary(modId, fnCtx, e); break;
    case ExprKind::Range: {
        const ResolvedExprInfo a = resolveExpr(modId, fnCtx, e->lhs.get());
        const ResolvedExprInfo b = resolveExpr(modId, fnCtx, e->rhs.get());
        bool isFloat = prog.types.isFloat(a.type) || prog.types.isFloat(b.type);
        if (e->mid) {
            const ResolvedExprInfo st = resolveExpr(modId, fnCtx, e->mid.get());
            if (prog.types.isFloat(st.type)) isFloat = true;
        }
        info.type = prog.types.makeRange(isFloat ? kTypeF64 : kTypeI64);
        break;
    }
    case ExprKind::FieldAccess: info = resolveFieldAccess(modId, fnCtx, e); break;
    case ExprKind::Call: info = resolveCall(modId, fnCtx, e, expectedType); break;
    case ExprKind::Index: info = resolveIndex(modId, fnCtx, e); break;
    case ExprKind::MatLit: info = resolveMatLit(modId, fnCtx, e, expectedType); break;
    case ExprKind::FnLit: info = resolveFnLit(modId, fnCtx, e, expectedType, false); break;
    case ExprKind::IfExpr: info = resolveIfExpr(modId, fnCtx, e, expectedType); break;
    case ExprKind::MatchExpr: info = resolveMatchExpr(modId, fnCtx, e, expectedType); break;
    case ExprKind::TryExpr: info = resolveTryExpr(modId, fnCtx, e, expectedType); break;
    case ExprKind::ErrorExpr: info.type = kTypeInvalid; break;
    }
    recordExpr(mod, e, info);
    return info;
}

ResolvedExprInfo ResolverCtx::resolveUnary(ModuleId modId, FnContext *fnCtx, Expr *e)
{
    ResolvedExprInfo info;
    if (e->unaryOp == UnaryOp::Borrow) {
        if (!e->lhs) return info;
        if (fnCtx) {
            if (e->lhs->kind == ExprKind::Ident) {
                if (const LocalBinding *lb = findLocal(*fnCtx, e->lhs->strVal.as_ref())) {
                    if (lb->isNarrowedFromAny) {
                        emitError(e->span, "nk:resolve:borrow_narrowed_any",
                                  "Cannot take typed '&' borrow of 'any' narrowed with 'isa<T>'");
                    }
                    if (prog.types.get(lb->baseType).kind == SemTypeKind::Ref) {
                        emitError(e->span, "nk:resolve:nested_ref", "Cannot take '&' of a 'ref<T>'");
                    }
                }
            }
        }
        const ResolvedExprInfo inner = resolveExpr(modId, fnCtx, e->lhs.get());
        if (!inner.isLValue) {
            emitError(e->span, "nk:resolve:invalid_borrow",
                      "Cannot take '&' of a temporary value or strided vector projection");
        }
        BorrowPath bp;
        if (extractBorrowPath(e->lhs.get(), fnCtx, bp)) {
            if (bp.crossesBox && (bp.crossesNarrowedOpt || bp.crossesStrMat)) {
                emitError(e->span, "nk:resolve:box_writeback_borrow",
                          "Cannot take '&' simultaneously through 'box<...>' and a narrowed 'opt' field or 'mat<str>' cell");
            }
            if (bp.crossesNarrowedOpt) info.borrowSlot = BorrowSlotKind::WriteBackOptField;
            else if (bp.crossesStrMat) info.borrowSlot = BorrowSlotKind::WriteBackStrMat;
            else if (bp.hasIndex) info.borrowSlot = BorrowSlotKind::PinContainerElem;
        }
        info.type = prog.types.makeRef(inner.type, false);
        return info;
    }
    const ResolvedExprInfo sub = resolveExpr(modId, fnCtx, e->lhs.get());
    const SemType &st = prog.types.get(sub.type);
    if (e->unaryOp == UnaryOp::Deref) {
        if (st.kind == SemTypeKind::Ref || st.kind == SemTypeKind::Box) {
            info.type = st.elemType;
            info.isLValue = true;
            return info;
        }
        if (sub.type == kTypeAny) { info.type = kTypeAny; info.isLValue = true; return info; }
        emitError(e->span, "nk:resolve:invalid_deref",
                  keel::format("Cannot dereference non-reference type '{}'", prog.types.format(sub.type)).as_ref());
        return info;
    }
    if (e->unaryOp == UnaryOp::Not) {
        if (sub.type == kTypeBool || sub.type == kTypeAny) info.type = sub.type;
        else if (st.kind == SemTypeKind::Mat && st.elemType == kTypeBool) info.type = sub.type;
        else info.type = kTypeBool;
        if (sub.constVal.kind == ConstKind::Bool) {
            info.constVal.kind = ConstKind::Bool;
            info.constVal.boolVal = !sub.constVal.boolVal;
        }
        return info;
    }
    if (e->unaryOp == UnaryOp::TransposeConj || e->unaryOp == UnaryOp::TransposeNonConj) {
        if (st.kind == SemTypeKind::Mat && st.dims.size() == 2u) {
            ShapeDim d[2] = {st.dims[1], st.dims[0]};
            info.type = prog.types.makeMat(st.elemType, d);
            return info;
        }
        info.type = sub.type;
        return info;
    }
    info.type = sub.type;
    if (isNumericConst(sub.constVal) && e->unaryOp == UnaryOp::Neg) {
        info.constVal = cloneConstVal(sub.constVal, alloc);
        if (info.constVal.kind == ConstKind::Int) info.constVal.i64Val = -info.constVal.i64Val;
        else info.constVal.f64Real = -info.constVal.f64Real;
    }
    return info;
}

ResolvedExprInfo ResolverCtx::resolveBinary(ModuleId modId, FnContext *fnCtx, Expr *e)
{
    ResolvedExprInfo info;
    // Detect `x == []` / `x != []` (§10.3)
    const bool isEqOp = (e->binaryOp == BinaryOp::Eq || e->binaryOp == BinaryOp::Ne);
    auto isEmptyMatLit = [](const Expr *x) { return x && x->kind == ExprKind::MatLit && x->matRows.empty(); };
    if (isEqOp && (isEmptyMatLit(e->lhs.get()) || isEmptyMatLit(e->rhs.get()))) {
        emitError(e->span, "nk:resolve:compare_empty_mat",
                  "Operator '==' on matrices is elementwise; use 'isempty(x)' or '!isempty(x)'");
        info.type = kTypeBool;
        return info;
    }
    ResolvedExprInfo l = resolveExpr(modId, fnCtx, e->lhs.get());
    TypeId rhsHint = kTypeInvalid;
    if (isEqOp && l.type != kTypeInvalid && prog.types.get(l.type).kind == SemTypeKind::Enum)
        rhsHint = l.type;
    NarrowSnapshot scSnap;
    const bool isShortLogic = (e->binaryOp == BinaryOp::ShortAnd || e->binaryOp == BinaryOp::ShortOr);
    if (isShortLogic && fnCtx) {
        extractNarrowingFromCond(*this, modId, *fnCtx, e->lhs.get(),
                                   e->binaryOp == BinaryOp::ShortOr, scSnap);
    }
    ResolvedExprInfo r = resolveExpr(modId, fnCtx, e->rhs.get(), rhsHint);
    if (isShortLogic && fnCtx) restoreNarrowings(*this, *fnCtx, scSnap);
    if (isEqOp && r.type != kTypeInvalid && prog.types.get(r.type).kind == SemTypeKind::Enum
        && e->lhs && e->lhs->kind == ExprKind::ShortEnumLit) {
        l = resolveExpr(modId, fnCtx, e->lhs.get(), r.type);
    }

    const SemType &lt = prog.types.get(l.type);
    const SemType &rt = prog.types.get(r.type);

    if (e->binaryOp == BinaryOp::ShortAnd || e->binaryOp == BinaryOp::ShortOr) {
        if ((l.type != kTypeBool && l.type != kTypeAny && l.type != kTypeInvalid)
            || (r.type != kTypeBool && r.type != kTypeAny && r.type != kTypeInvalid)) {
            emitError(e->span, "nk:resolve:non_bool_short_logic",
                      "Operators '&&' and '||' require scalar 'bool' operands; use '&'/'|' for elementwise masks");
        }
        info.type = kTypeBool;
        return info;
    }
    if (e->binaryOp == BinaryOp::ElemAnd || e->binaryOp == BinaryOp::ElemOr) {
        if (lt.kind == SemTypeKind::Mat || rt.kind == SemTypeKind::Mat) {
            keel::SmallArray<ShapeDim, 4> dims;
            bool outerWarn = false;
            if (lt.kind == SemTypeKind::Mat && rt.kind == SemTypeKind::Mat) {
                keel::discard(broadcastDimsND(lt.dims.as_ref(), rt.dims.as_ref(), dims, outerWarn));
                if (outerWarn) emitWarn(e->span, "nk:resolve:outer_product_warn",
                                        "Implicit outer-product broadcast (1xN with Mx1); verify transpose \".'\" or use outer()");
            } else {
                copyDims(dims, (lt.kind == SemTypeKind::Mat) ? lt.dims.as_ref() : rt.dims.as_ref());
            }
            info.type = prog.types.makeMat(kTypeBool, dims.as_ref());
        } else {
            info.type = kTypeBool;
        }
        return info;
    }
    if (isEqOp) {
        if (l.type == kTypeNone || r.type == kTypeNone) {
            info.type = kTypeBool; // always scalar bool per §2.6.2
            return info;
        }
        if (l.type != kTypeAny && !prog.types.supportsEquality(l.type) && l.type != kTypeInvalid) {
            emitError(e->span, "nk:resolve:no_equality",
                      keel::format("Type '{}' does not support '=='/'!='", prog.types.format(l.type)).as_ref());
        }
        if (lt.kind == SemTypeKind::Mat || rt.kind == SemTypeKind::Mat) {
            keel::SmallArray<ShapeDim, 4> dims;
            bool outerWarn = false;
            if (lt.kind == SemTypeKind::Mat && rt.kind == SemTypeKind::Mat) {
                keel::discard(broadcastDimsND(lt.dims.as_ref(), rt.dims.as_ref(), dims, outerWarn));
            } else {
                copyDims(dims, (lt.kind == SemTypeKind::Mat) ? lt.dims.as_ref() : rt.dims.as_ref());
            }
            info.type = prog.types.makeMat(kTypeBool, dims.as_ref());
            return info;
        }
        info.type = kTypeBool;
        return info;
    }
    if (e->binaryOp == BinaryOp::Lt || e->binaryOp == BinaryOp::Le
        || e->binaryOp == BinaryOp::Gt || e->binaryOp == BinaryOp::Ge) {
        if (lt.kind == SemTypeKind::Mat || rt.kind == SemTypeKind::Mat) {
            keel::SmallArray<ShapeDim, 4> dims;
            bool outerWarn = false;
            if (lt.kind == SemTypeKind::Mat && rt.kind == SemTypeKind::Mat) {
                keel::discard(broadcastDimsND(lt.dims.as_ref(), rt.dims.as_ref(), dims, outerWarn));
                if (outerWarn) emitWarn(e->span, "nk:resolve:outer_product_warn",
                                        "Implicit outer-product broadcast (1xN with Mx1); verify transpose \".'\" or use outer()");
            } else {
                copyDims(dims, (lt.kind == SemTypeKind::Mat) ? lt.dims.as_ref() : rt.dims.as_ref());
            }
            info.type = prog.types.makeMat(kTypeBool, dims.as_ref());
            return info;
        }
        info.type = kTypeBool;
        return info;
    }
    // Arithmetic operators
    if (lt.kind == SemTypeKind::Struct || rt.kind == SemTypeKind::Struct) {
        emitError(e->span, "nk:resolve:struct_operator",
                  "Custom operator overloading on structs does not exist in .nk; call an explicit method (e.g. q1.mul(q2))");
        return info;
    }
    if (e->binaryOp == BinaryOp::Add && (l.type == kTypeStr || r.type == kTypeStr)) {
        if (l.type != r.type && l.type != kTypeAny && r.type != kTypeAny) {
            emitError(e->span, "nk:resolve:str_concat_non_str",
                      "String '+' requires both operands to be 'str'; use str(x) or fmt(...)");
        }
        info.type = kTypeStr;
        return info;
    }
    if (l.type == kTypeAny || r.type == kTypeAny) { info.type = kTypeAny; return info; }
    // Range arithmetic (§2.8.1)
    const bool lMat = (lt.kind == SemTypeKind::Mat || lt.kind == SemTypeKind::Range);
    const bool rMat = (rt.kind == SemTypeKind::Mat || rt.kind == SemTypeKind::Range);
    const TypeId le = lMat ? lt.elemType : l.type;
    const TypeId re = rMat ? rt.elemType : r.type;
    TypeId elem = kTypeInvalid;
    if (e->binaryOp == BinaryOp::Div || e->binaryOp == BinaryOp::ElemDiv) {
        elem = (le == kTypeF32 && re == kTypeF32) ? kTypeF32
             : (le == kTypeC32 || re == kTypeC32) ? kTypeC32
             : (le == kTypeC64 || re == kTypeC64) ? kTypeC64
             : kTypeF64;
    } else if (e->binaryOp == BinaryOp::Pow || e->binaryOp == BinaryOp::ElemPow) {
        elem = (le == kTypeC64 || re == kTypeC64) ? kTypeC64
             : (le == kTypeC32 || re == kTypeC32) ? kTypeC32
             : (le == kTypeF32 && re == kTypeF32) ? kTypeF32
             : kTypeF64;
    } else {
        elem = commonNumericType(prog.types, le, re, &l.constVal, &r.constVal);
        if (elem == kTypeInvalid) {
            emitError(e->span, "nk:resolve:type_mismatch",
                      keel::format("Incompatible operand types '{}' and '{}'",
                                   prog.types.format(l.type), prog.types.format(r.type)).as_ref());
            return info;
        }
    }
    if (lMat || rMat) {
        keel::SmallArray<ShapeDim, 4> dims;
        bool outerWarn = false;
        if (lt.kind == SemTypeKind::Mat && rt.kind == SemTypeKind::Mat) {
            if (e->binaryOp != BinaryOp::Mul && e->binaryOp != BinaryOp::LeftDiv) {
                if (!broadcastDimsND(lt.dims.as_ref(), rt.dims.as_ref(), dims, outerWarn)) {
                    emitError(e->span, "nk:resolve:shape_mismatch", "Incompatible matrix dimensions for broadcast");
                }
                if (outerWarn) {
                    emitWarn(e->span, "nk:resolve:outer_product_warn",
                             "Implicit outer-product broadcast (1xN with Mx1); verify transpose \".'\" or use outer()");
                }
            }
        } else if (lt.kind == SemTypeKind::Mat) {
            copyDims(dims, lt.dims.as_ref());
        } else if (rt.kind == SemTypeKind::Mat) {
            copyDims(dims, rt.dims.as_ref());
        } else {
            dims.push_back({ShapeDimKind::Fixed, 1, 0u});
            dims.push_back({ShapeDimKind::Dynamic, -1, 0u});
        }
        info.type = prog.types.makeMat(elem, dims.as_ref());
    } else {
        info.type = elem;
        keel::discard(evalCompileTimeConst(modId, e, info.constVal, false));
    }
    return info;
}

} // namespace numkit::nk_lang
