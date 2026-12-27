// src/codegen/aot_emit_types.cpp — EmitCtx helpers, enums, structs, trace/json/bin hooks.

#include "aot_internal.hpp"

#include <keel/format.h>

namespace numkit::nk_lang::codegen {

void EmitCtx::line(keel::StringRef s) {
    if (!s.empty()) {
        for (keel::usize i = 0u; i < indent; ++i) out.append("    ");
        out.append(s);
    }
    out.push_back('\n');
}

keel::String EmitCtx::fresh(keel::StringRef prefix) {
    return keel::format("{}_{}", prefix, tmpSeq++);
}

const ResolvedExprInfo *EmitCtx::exprInfo(const Expr *e) const noexcept {
    if (!e) return nullptr;
    if (mono) return mono->findExpr(e);
    return mod ? mod->findExpr(e) : nullptr;
}

const LocalBinding *EmitCtx::findLocal(keel::StringRef name) const noexcept {
    for (keel::usize i = locals.size(); i > 0u; --i) {
        if (locals[i - 1u].name == name) return &locals[i - 1u];
    }
    return nullptr;
}

keel::String EmitCtx::sanitize(keel::StringRef raw) const {
    return keel::format("_v_{}", sanitizeIdent(raw));
}

keel::String EmitCtx::globalCpp(ModuleId modId, keel::StringRef name) const {
    return keel::format("nk_g_m{}_{}", modId, sanitizeIdent(name));
}

keel::String EmitCtx::multiRetStructName(keel::ArrayRef<TypeId> rets) {
    keel::String key = keel::String::from("Ret");
    for (TypeId rt : rets) keel::format_into(key, "_{}", rt);
    return key;
}

EmitCtx EmitCtx::forkSubCtx() const {
    EmitCtx sub{plan};
    sub.mod = mod;
    sub.mono = mono;
    sub.indent = indent;
    sub.loopDeferBase = loopDeferBase;
    sub.tmpSeq = tmpSeq;
    sub.scopeDepth = scopeDepth;
    sub.locals.reserve(locals.size());
    for (const auto &lb : locals) {
        sub.pushLocal(lb.name.as_ref(), lb.cppName.as_ref(), lb.type,
                      lb.isRef, lb.isBorrowedCol, lb.isConstRef, lb.isMutable, lb.depth);
    }
    sub.inDefer = inDefer;
    sub.inTrailingBlock = inTrailingBlock;
    sub.inEntryScript = inEntryScript;
    sub.hasUiHost = hasUiHost;
    sub.uiHostExpr = uiHostExpr.clone();
    sub.selfCpp = selfCpp.clone();
    sub.curStruct = curStruct;
    sub.curRetTypes = curRetTypes.clone();
    sub.curRetStructName = curRetStructName.clone();
    sub.deferScopes = deferScopes.clone();
    for (const auto &ec : endStack) {
        sub.endStack.push_back(EndCtx{ec.baseExpr.clone(), ec.axis0, ec.totalAxes});
    }
    return sub;
}

void EmitCtx::pushLocal(keel::StringRef nm, keel::StringRef cpp, TypeId ty,
                          bool isRef, bool isBorrowedCol, bool isConstRef,
                          bool isMutable, keel::u32 d) {
    LocalBinding lb;
    lb.name = keel::String::from(nm);
    lb.cppName = keel::String::from(cpp);
    lb.type = ty;
    lb.isRef = isRef;
    lb.isBorrowedCol = isBorrowedCol;
    lb.isConstRef = isConstRef;
    lb.isMutable = isMutable;
    lb.depth = d;
    locals.push_back(keel::move(lb));
}

static constexpr TypeId kEffMatF64  = 0xFFFFFF01u;
static constexpr TypeId kEffMatC64  = 0xFFFFFF02u;
static constexpr TypeId kEffMatBool = 0xFFFFFF03u;

bool EmitCtx::isMatType(TypeId id) const noexcept {
    if (id == kEffMatF64 || id == kEffMatC64 || id == kEffMatBool) return true;
    return id != kTypeInvalid && plan.prog && id < plan.prog->types.typeCount()
           && plan.prog->types.get(id).kind == SemTypeKind::Mat;
}

bool EmitCtx::isBoolMatType(TypeId id) const noexcept {
    if (id == kEffMatBool) return true;
    return id != kTypeInvalid && plan.prog && id < plan.prog->types.typeCount()
           && plan.prog->types.get(id).kind == SemTypeKind::Mat
           && plan.prog->types.get(id).elemType == kTypeBool;
}

TypeId EmitCtx::effectiveType(const Expr *e) const noexcept {
    if (!e) return kTypeInvalid;
    if (e->kind == ExprKind::Ident) {
        if (const auto *loc = findLocal(e->strVal.as_ref())) {
            if (loc->type != kTypeInvalid && loc->type != kTypeAny) return loc->type;
        }
    }
    if (e->kind == ExprKind::Range) return kEffMatF64;
    if (e->kind == ExprKind::Index && e->indices.size() == 1u && e->indices[0] && e->indices[0]->kind == ExprKind::Range) {
        if (isMatType(effectiveType(e->lhs.get()))) return kEffMatF64;
    }
    if (e->kind == ExprKind::Unary) {
        if (e->unaryOp == UnaryOp::TransposeConj || e->unaryOp == UnaryOp::TransposeNonConj
            || e->unaryOp == UnaryOp::Neg || e->unaryOp == UnaryOp::Pos) {
            const TypeId sub = effectiveType(e->lhs.get());
            if (isMatType(sub)) return sub;
        }
        if (e->unaryOp == UnaryOp::Not && isMatType(effectiveType(e->lhs.get()))) return kEffMatBool;
    }
    if (e->kind == ExprKind::Binary) {
        const TypeId lt = effectiveType(e->lhs.get());
        const TypeId rt = effectiveType(e->rhs.get());
        if (isMatType(lt) || isMatType(rt)) {
            switch (e->binaryOp) {
            case BinaryOp::Eq: case BinaryOp::Ne: case BinaryOp::Lt: case BinaryOp::Le:
            case BinaryOp::Gt: case BinaryOp::Ge: case BinaryOp::ElemAnd: case BinaryOp::ElemOr:
                return kEffMatBool;
            default:
                return (lt == kEffMatC64 || rt == kEffMatC64) ? kEffMatC64 : kEffMatF64;
            }
        }
    }
    if (e->kind == ExprKind::Call && e->lhs) {
        if (e->lhs->kind == ExprKind::FieldAccess && e->lhs->lhs && e->lhs->lhs->kind == ExprKind::Ident) {
            const keel::StringRef mn = e->lhs->lhs->strVal.as_ref();
            const keel::StringRef fn = e->lhs->strVal.as_ref();
            if (mn == "dsp" || mn == "signal") {
                if (fn == "fft" || fn == "ifft") return kEffMatC64;
                if (fn == "hann" || fn == "hamming" || fn == "blackman" || fn == "bartlett" || fn == "flattopwin" || fn == "kaiser")
                    return kEffMatF64;
            }
        }
        if (e->lhs->kind == ExprKind::Ident) {
            const keel::StringRef fn = e->lhs->strVal.as_ref();
            if (fn == "zeros" || fn == "ones" || fn == "rand" || fn == "randn" || fn == "eye") return kEffMatF64;
            if (!e->argRows.empty() && !e->argRows[0].args.empty()) {
                const TypeId a0 = effectiveType(e->argRows[0].args[0].value.get());
                if (isMatType(a0) && (fn == "sin" || fn == "cos" || fn == "tan" || fn == "exp" || fn == "log"
                    || fn == "log2" || fn == "log10" || fn == "sqrt" || fn == "abs"
                    || fn == "floor" || fn == "ceil" || fn == "round" || fn == "real" || fn == "imag"))
                    return kEffMatF64;
            }
        }
    }
    const auto *info = exprInfo(e);
    return (info && info->type != kTypeInvalid) ? info->type : kTypeAny;
}

keel::String EmitCtx::cppType(TypeId id, bool stripRef) const {
    if (id == kEffMatF64)  return keel::String::from("rt::Tensor<keel::f64>");
    if (id == kEffMatC64)  return keel::String::from("rt::Tensor<rt::c128>");
    if (id == kEffMatBool) return keel::String::from("rt::Tensor<bool>");
    if (id == kTypeInvalid || !plan.prog) return keel::String::from("keel::f64");
    const TypePool &types = plan.prog->types;
    const SemType &t = types.get(id);
    switch (t.kind) {
    case SemTypeKind::Void:  return keel::String::from("void");
    case SemTypeKind::Never: return keel::String::from("void");
    case SemTypeKind::Bool:  return keel::String::from("bool");
    case SemTypeKind::Str:   return keel::String::from("keel::String");
    case SemTypeKind::I8: case SemTypeKind::I16: case SemTypeKind::I32: case SemTypeKind::I64:
    case SemTypeKind::U8: case SemTypeKind::U16: case SemTypeKind::U32: case SemTypeKind::U64:
    case SemTypeKind::F32: case SemTypeKind::F64: case SemTypeKind::C32: case SemTypeKind::C64:
        return cppScalar(id);
    case SemTypeKind::ErrorStruct: return keel::String::from("nk_rt::Error");
    case SemTypeKind::Mat: {
        const keel::String el = (t.elemType == kTypeInvalid || t.elemType == kTypeAny)
            ? keel::String::from("keel::f64") : cppType(t.elemType);
        return keel::format("rt::Tensor<{}>", el);
    }
    case SemTypeKind::List:  return keel::format("nk_rt::List<{}>", cppType(t.elemType));
    case SemTypeKind::Dict:  return keel::format("nk_rt::Dict<{}, {}>", cppType(t.elemType), cppType(t.valType));
    case SemTypeKind::Range: return keel::format("nk_rt::Range<{}>", cppType(t.elemType));
    case SemTypeKind::Opt:   return keel::format("nk_rt::Opt<{}>", cppType(t.elemType));
    case SemTypeKind::Ref: {
        const SemType &in = types.get(t.elemType);
        if (in.kind == SemTypeKind::Fn) {
            keel::String ret = in.returnTypes.empty() ? keel::String::from("void")
                             : (in.returnTypes.size() == 1u ? cppType(in.returnTypes[0])
                                                            : const_cast<EmitCtx *>(this)->multiRetStructName(in.returnTypes.as_ref()));
            keel::String ps;
            for (keel::usize i = 0u; i < in.fnParams.size(); ++i) {
                if (i > 0u) ps.append(", ");
                ps.append(cppType(in.fnParams[i].type).as_ref());
            }
            return keel::format("keel::FunctionRef<{}({})>", ret, ps);
        }
        const keel::String inner = cppType(t.elemType);
        return stripRef ? inner.clone() : keel::format("{} &", inner);
    }
    case SemTypeKind::Box: {
        const bool *tr = plan.typeTraceable.get(t.elemType);
        const keel::String inner = cppType(t.elemType);
        return (tr && *tr) ? keel::format("keel::TraceableRc<{}>", inner)
                           : keel::format("keel::Rc<{}>", inner);
    }
    case SemTypeKind::Fn: {
        keel::String ret = t.returnTypes.empty() ? keel::String::from("void")
                         : (t.returnTypes.size() == 1u ? cppType(t.returnTypes[0])
                                                        : const_cast<EmitCtx *>(this)->multiRetStructName(t.returnTypes.as_ref()));
        keel::String ps;
        for (keel::usize i = 0u; i < t.fnParams.size(); ++i) {
            if (i > 0u) ps.append(", ");
            ps.append(cppType(t.fnParams[i].type).as_ref());
        }
        return keel::format("keel::Function<{}({})>", ret, ps);
    }
    case SemTypeKind::Enum:
        if (const keel::usize *ei = plan.enumIdx.get(id)) return plan.enums[*ei].cppName.clone();
        return keel::String::from("keel::i32");
    case SemTypeKind::Struct:
        if (const keel::usize *si = plan.structIdx.get(id)) return plan.structs[*si].cppName.clone();
        return keel::String::from("nk_rt::Error");
    case SemTypeKind::ExtHandle:
        return emitExtHandleCppType(*this, t);
    default:
        return keel::String::from("keel::f64");
    }
}

static TypeId lookupScalarTypeName(keel::StringRef nm) noexcept {
    if (nm == "bool") return kTypeBool;
    if (nm == "str")  return kTypeStr;
    if (nm == "i8")   return kTypeI8;
    if (nm == "i16")  return kTypeI16;
    if (nm == "i32")  return kTypeI32;
    if (nm == "i64")  return kTypeI64;
    if (nm == "u8")   return kTypeU8;
    if (nm == "u16")  return kTypeU16;
    if (nm == "u32")  return kTypeU32;
    if (nm == "u64")  return kTypeU64;
    if (nm == "f32")  return kTypeF32;
    if (nm == "f64")  return kTypeF64;
    if (nm == "c32")  return kTypeC32;
    if (nm == "c64")  return kTypeC64;
    return kTypeInvalid;
}

static bool lookupMonoTypeOrDim(const ResolvedProgram &prog, const MonomorphInst *mono,
                                keel::StringRef nm, TypeId &outTy, ShapeDim &outDim,
                                bool &isDim) noexcept {
    isDim = false;
    if (!mono || mono->originModuleId >= prog.modules.size()) return false;
    const auto &om = prog.modules[mono->originModuleId];
    const keel::Array<TypeParam> *ownerTp = nullptr;
    const keel::Array<TypeParam> *fnTp = nullptr;
    if (mono->originMethodIdx != kInvalidId && mono->ownerStructType != kTypeInvalid) {
        const auto &si = prog.types.structInfo(prog.types.get(mono->ownerStructType).defIdx);
        if (si.defStmtIdx < om.parse.module.items.size() && om.parse.module.items[si.defStmtIdx]) {
            const Stmt *sd = om.parse.module.items[si.defStmtIdx].get();
            ownerTp = &sd->typeParams;
            if (mono->originMethodIdx < sd->structMethods.size())
                fnTp = &sd->structMethods[mono->originMethodIdx].typeParams;
        }
    } else if (mono->originSymId < om.symbols.size()) {
        const auto &sym = om.symbols[mono->originSymId];
        if (sym.declStmtIdx < om.parse.module.items.size() && om.parse.module.items[sym.declStmtIdx])
            fnTp = &om.parse.module.items[sym.declStmtIdx]->typeParams;
    }
    const keel::usize ownerN = ownerTp ? ownerTp->size() : 0u;
    if (ownerTp) {
        for (keel::usize i = 0u; i < ownerTp->size(); ++i) {
            if ((*ownerTp)[i].name == nm) {
                if (i < mono->typeArgs.size() && mono->typeArgs[i] != kTypeInvalid) {
                    outTy = mono->typeArgs[i];
                    return true;
                }
                if (i < mono->dimArgs.size()) {
                    outDim = mono->dimArgs[i];
                    isDim = true;
                    return true;
                }
            }
        }
    }
    if (fnTp) {
        for (keel::usize i = 0u; i < fnTp->size(); ++i) {
            if ((*fnTp)[i].name == nm) {
                const keel::usize idx = ownerN + i;
                if (idx < mono->typeArgs.size() && mono->typeArgs[idx] != kTypeInvalid) {
                    outTy = mono->typeArgs[idx];
                    return true;
                }
                if (idx < mono->dimArgs.size()) {
                    outDim = mono->dimArgs[idx];
                    isDim = true;
                    return true;
                }
            }
        }
    }
    return false;
}

TypeId EmitCtx::resolveTypeAst(const Type *t) const {
    if (!t || !plan.prog) return kTypeInvalid;
    TypePool &types = plan.prog->types;
    if (t->kind == TypeKind::NoneType) return kTypeNone;
    if (t->kind == TypeKind::Ref) {
        const TypeId inner = resolveTypeAst(t->innerType.get());
        return inner != kTypeInvalid ? types.makeRef(inner, false) : kTypeInvalid;
    }
    if (t->kind == TypeKind::Fn) {
        keel::Array<SemFnParam> fps;
        for (const auto &p : t->fnParams) {
            SemFnParam fp;
            fp.name = p.name.clone();
            fp.type = resolveTypeAst(p.type.get());
            fps.push_back(keel::move(fp));
        }
        keel::SmallArray<TypeId, 2> rts;
        for (const auto &r : t->returnTypes) rts.push_back(resolveTypeAst(r.get()));
        return types.makeFn(fps.as_ref(), rts.as_ref(), !t->hasExplicitParams);
    }
    if (t->path.empty()) return kTypeInvalid;
    if (t->path.size() == 2u && mod) {
        if (const SymbolId *msid = mod->allTopSymbols.get(t->path[0].as_ref());
            msid && *msid < mod->symbols.size()) {
            const Symbol &ms = mod->symbols[*msid];
            if (ms.kind == SymbolKind::ModuleImport && ms.targetModuleId < plan.prog->modules.size()) {
                const ResolvedModule &dep = plan.prog->modules[ms.targetModuleId];
                if (const SymbolId *es = dep.exports.get(t->path[1].as_ref());
                    es && *es < dep.symbols.size()) {
                    return dep.symbols[*es].type;
                }
            }
        }
        return kTypeInvalid;
    }
    const keel::StringRef nm = t->path[0].as_ref();
    if (mono) {
        TypeId mTy = kTypeInvalid;
        ShapeDim mDim{};
        bool isDim = false;
        if (lookupMonoTypeOrDim(*plan.prog, mono, nm, mTy, mDim, isDim) && !isDim)
            return mTy;
    }
    if (nm == "any")   return kTypeAny;
    if (nm == "void")  return kTypeVoid;
    if (nm == "Error") return kTypeErrorStruct;
    const TypeId sc = lookupScalarTypeName(nm);
    if (sc != kTypeInvalid) return sc;
    if (nm == "opt" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = resolveTypeAst(t->args[0].typeArg.get());
        return el != kTypeInvalid ? types.makeOpt(el) : kTypeInvalid;
    }
    if (nm == "list" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = resolveTypeAst(t->args[0].typeArg.get());
        return el != kTypeInvalid ? types.makeList(el) : kTypeInvalid;
    }
    if (nm == "dict" && t->args.size() >= 2u
        && t->args[0].kind == TypeOrDimKind::Type && t->args[1].kind == TypeOrDimKind::Type) {
        const TypeId k = resolveTypeAst(t->args[0].typeArg.get());
        const TypeId v = resolveTypeAst(t->args[1].typeArg.get());
        return (k != kTypeInvalid && v != kTypeInvalid) ? types.makeDict(k, v) : kTypeInvalid;
    }
    if (nm == "box" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = resolveTypeAst(t->args[0].typeArg.get());
        return el != kTypeInvalid ? types.makeBox(el) : kTypeInvalid;
    }
    if (nm == "range" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = resolveTypeAst(t->args[0].typeArg.get());
        return el != kTypeInvalid ? types.makeRange(el) : kTypeInvalid;
    }
    if (nm == "iter" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = resolveTypeAst(t->args[0].typeArg.get());
        return el != kTypeInvalid ? types.makeIter(el) : kTypeInvalid;
    }
    if (nm == "mat") {
        TypeId el = kTypeAny;
        if (!t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
            const TypeId pel = resolveTypeAst(t->args[0].typeArg.get());
            if (pel != kTypeInvalid) el = pel;
        }
        keel::SmallArray<ShapeDim, 4> dims;
        for (keel::usize i = 1u; i < t->args.size(); ++i) {
            const auto &a = t->args[i];
            if (a.kind == TypeOrDimKind::IntDim) {
                dims.push_back({ShapeDimKind::Fixed, keel::as<keel::i64>(a.intDim), 0u});
            } else if (a.kind == TypeOrDimKind::Wildcard) {
                dims.push_back({ShapeDimKind::Dynamic, -1, 0u});
            } else if (a.kind == TypeOrDimKind::Type && a.typeArg && a.typeArg->kind == TypeKind::Named
                       && a.typeArg->path.size() == 1u) {
                const keel::StringRef dnm = a.typeArg->path[0].as_ref();
                TypeId mTy = kTypeInvalid;
                ShapeDim mDim{};
                bool isDim = false;
                if (mono && lookupMonoTypeOrDim(*plan.prog, mono, dnm, mTy, mDim, isDim) && isDim) {
                    dims.push_back(mDim);
                } else if (mod) {
                    if (const SymbolId *csid = mod->allTopSymbols.get(dnm);
                        csid && *csid < mod->symbols.size()) {
                        const Symbol &cs = mod->symbols[*csid];
                        if (cs.kind == SymbolKind::ModuleConst && cs.constVal.kind == ConstKind::Int
                            && cs.constVal.i64Val >= 0) {
                            dims.push_back({ShapeDimKind::Fixed, cs.constVal.i64Val, 0u});
                        } else {
                            dims.push_back({ShapeDimKind::Dynamic, -1, 0u});
                        }
                    } else {
                        dims.push_back({ShapeDimKind::Dynamic, -1, 0u});
                    }
                } else {
                    dims.push_back({ShapeDimKind::Dynamic, -1, 0u});
                }
            } else {
                dims.push_back({ShapeDimKind::Dynamic, -1, 0u});
            }
        }
        return types.makeMat(el, dims.as_ref());
    }
    if (mod) {
        if (const SymbolId *sid = mod->allTopSymbols.get(nm); sid && *sid < mod->symbols.size()) {
            const Symbol &sym = mod->symbols[*sid];
            if (sym.kind == SymbolKind::StructType || sym.kind == SymbolKind::EnumType
                || sym.kind == SymbolKind::TypeAlias) {
                return sym.type;
            }
        }
    }
    return kTypeInvalid;
}

keel::String EmitCtx::wrapShapeCheck(keel::StringRef expr, TypeId targetTy) {
    if (!plan.prog || targetTy == kTypeInvalid || targetTy >= plan.prog->types.typeCount())
        return keel::String::from(expr);
    const SemType &t = plan.prog->types.get(targetTy);
    if (t.kind != SemTypeKind::Mat || t.dims.size() < 2u)
        return keel::String::from(expr);
    bool needsCheck = (t.dims.size() >= 3u);
    keel::String dimsCsv;
    for (keel::usize k = 0u; k < t.dims.size(); ++k) {
        if (k > 0u) dimsCsv.append(", ");
        if (t.dims[k].kind == ShapeDimKind::Fixed && t.dims[k].fixedVal >= 0) {
            needsCheck = true;
            keel::format_into(dimsCsv, "{}LL", t.dims[k].fixedVal);
        } else {
            dimsCsv.append("-1LL");
        }
    }
    if (!needsCheck) return keel::String::from(expr);
    return keel::format(
        "[&]() {{ auto _sc = {}; const keel::i64 _ed[] = {{{}}}; nk_rt::checkShape(_sc, {}u, _ed); return _sc; }}()",
        expr, dimsCsv, t.dims.size());
}

void emitAllTypes(EmitCtx &ctx) {
    const TypePool &types = ctx.plan.prog->types;

    // 1. Enums + EnumMeta specializations in numkit::nk_lang::rt
    for (const auto &em : ctx.plan.enums) {
        const auto &ei = types.enumInfo(types.get(em.typeId).defIdx);
        const bool isUns = types.isUnsignedInt(ei.underlyingIntType);
        ctx.line(keel::format("enum class {} : {} {{", em.cppName, em.baseCpp));
        ++ctx.indent;
        for (const auto &ev : ei.variants) {
            const keel::String vn = sanitizeIdent(ev.name.as_ref());
            if (isUns) ctx.line(keel::format("{} = {}ULL,", vn, ev.unsignedBits));
            else ctx.line(keel::format("{} = {},", vn, ev.signedVal));
        }
        --ctx.indent;
        ctx.line("};");
    }
    if (!ctx.plan.enums.empty()) {
        ctx.line("namespace numkit::nk_lang::rt {");
        for (const auto &em : ctx.plan.enums) {
            const auto &ei = types.enumInfo(types.get(em.typeId).defIdx);
            const bool isUns = types.isUnsignedInt(ei.underlyingIntType);
            ctx.line(keel::format("template <> struct EnumMeta<{}> {{", em.cppName));
            ++ctx.indent;
            ctx.line(keel::format("static keel::StringRef toName({} v) noexcept {{", em.cppName));
            ++ctx.indent;
            ctx.line("switch (v) {");
            for (const auto &ev : ei.variants)
                ctx.line(keel::format("case {}::{}: return {};", em.cppName, sanitizeIdent(ev.name.as_ref()), escapeStr(ev.name.as_ref())));
            ctx.line("} return {};");
            --ctx.indent;
            ctx.line("}");
            ctx.line(keel::format("static {} fromName(keel::StringRef s) {{", em.cppName));
            ++ctx.indent;
            for (const auto &ev : ei.variants)
                ctx.line(keel::format("if (s == {}) return {}::{};", escapeStr(ev.name.as_ref()), em.cppName, sanitizeIdent(ev.name.as_ref())));
            ctx.line("raiseError(\"nk:json_invalid_enum\", \"Unknown enum variant\");");
            --ctx.indent;
            ctx.line("}");
            ctx.line(keel::format("static {} fromInt({} raw) {{", em.cppName, em.baseCpp));
            ++ctx.indent;
            for (const auto &ev : ei.variants) {
                if (isUns) ctx.line(keel::format("if (raw == {}ULL) return {}::{};", ev.unsignedBits, em.cppName, sanitizeIdent(ev.name.as_ref())));
                else ctx.line(keel::format("if (raw == {}) return {}::{};", ev.signedVal, em.cppName, sanitizeIdent(ev.name.as_ref())));
            }
            ctx.line("raiseError(\"nk:bin_invalid_enum\", \"Invalid enum discriminant\");");
            --ctx.indent;
            ctx.line("}");
            --ctx.indent;
            ctx.line("};");
        }
        ctx.line("}");
    }

    // 2. Struct forward declarations
    for (const auto &sm : ctx.plan.structs) ctx.line(keel::format("struct {};", sm.cppName));

    // 3. Struct definitions with fields, equality, trace, json, and bin hooks
    for (const auto &sm : ctx.plan.structs) {
        const auto &si = types.structInfo(types.get(sm.typeId).defIdx);
        const Stmt *defStmt = nullptr;
        if (si.moduleId < ctx.plan.prog->modules.size()) {
            const auto &rm = ctx.plan.prog->modules[si.moduleId];
            if (si.defStmtIdx < rm.parse.module.items.size()) defStmt = rm.parse.module.items[si.defStmtIdx].get();
        }
        ctx.line(keel::format("struct {} {{", sm.cppName));
        ++ctx.indent;
        for (keel::usize fi = 0u; fi < si.fields.size(); ++fi) {
            const auto &f = si.fields[fi];
            keel::String defInit;
            if (defStmt && fi < defStmt->structFields.size() && defStmt->structFields[fi].defaultExpr) {
                const Expr *de = defStmt->structFields[fi].defaultExpr.get();
                if (de->kind == ExprKind::IntLit || de->kind == ExprKind::FloatLit
                    || de->kind == ExprKind::BoolLit || de->kind == ExprKind::StringLit
                    || de->kind == ExprKind::NoneLit
                    || (de->kind == ExprKind::Unary && de->lhs
                        && (de->lhs->kind == ExprKind::IntLit || de->lhs->kind == ExprKind::FloatLit))) {
                    defInit = keel::format(" = {}", emitExpr(ctx, de));
                }
            }
            ctx.line(keel::format("{} {}{};", ctx.cppType(f.type), sanitizeIdent(f.name.as_ref()), defInit));
        }
        if (sm.hasEq) {
            ctx.line(keel::format("bool operator==(const {} &_o) const noexcept {{", sm.cppName));
            ++ctx.indent;
            if (si.fields.empty()) {
                ctx.line("keel::unused(_o); return true;");
            } else {
                keel::String cond;
                for (keel::usize i = 0u; i < si.fields.size(); ++i) {
                    if (i > 0u) cond.append(" && ");
                    const keel::String fn = sanitizeIdent(si.fields[i].name.as_ref());
                    keel::format_into(cond, "nk_rt::valEq({}, _o.{})", fn, fn);
                }
                ctx.line(keel::format("return {};", cond));
            }
            --ctx.indent;
            ctx.line("}");
            ctx.line(keel::format("bool operator!=(const {} &_o) const noexcept {{ return !(*this == _o); }}", sm.cppName));
        }
        if (sm.isTraceable) {
            ctx.line("void nk_trace(keel::RcTraceVisitor &_v) noexcept {");
            ++ctx.indent;
            for (const auto &f : si.fields)
                ctx.line(keel::format("_v.trace_value({});", sanitizeIdent(f.name.as_ref())));
            --ctx.indent;
            ctx.line("}");
        }
        if (sm.isJson && ctx.plan.usesJson) {
            ctx.line(keel::format("static void nk_json_write(nk_rt::JsonWriteCtx &_jc, const {} &_x) {{", sm.cppName));
            ++ctx.indent;
            ctx.line("_jc.w.begin_object();");
            for (const auto &f : si.fields) {
                const keel::String fn = sanitizeIdent(f.name.as_ref());
                ctx.line(keel::format("_jc.w.key({}); nk_rt::jsonWrite(_jc, _x.{});", escapeStr(f.name.as_ref()), fn));
            }
            ctx.line("_jc.w.end_object();");
            --ctx.indent;
            ctx.line("}");
            ctx.line(keel::format("static {} nk_json_read(keel::json::ValueView _jv) {{", sm.cppName));
            ++ctx.indent;
            ctx.line("if (!_jv.is_object()) nk_rt::raiseError(\"nk:json_type_mismatch\", \"Expected JSON object\");");
            ctx.line(keel::format("{} _out{{}};", sm.cppName));
            for (const auto &f : si.fields) {
                const keel::String fn = sanitizeIdent(f.name.as_ref());
                const keel::String ft = ctx.cppType(f.type);
                const bool isOpt = (types.get(f.type).kind == SemTypeKind::Opt);
                ctx.line(keel::format("if (const auto _m = _jv[{}]; _m.exists()) _out.{} = nk_rt::JsonReader<{}>::read(_m);",
                                      escapeStr(f.name.as_ref()), fn, ft));
                if (!isOpt && !f.hasDefault)
                    ctx.line(keel::format("else nk_rt::raiseError(\"nk:json_missing_field\", {});",
                                          escapeStr(keel::format("Missing JSON field '{}'", f.name))));
            }
            ctx.line("return _out;");
            --ctx.indent;
            ctx.line("}");
        }
        if (sm.isBinPod && ctx.plan.usesBin) {
            ctx.line("static keel::usize nk_bin_align_c() noexcept {");
            ++ctx.indent;
            ctx.line("keel::usize _ma = 1u;");
            for (const auto &f : si.fields)
                ctx.line(keel::format("{ const keel::usize _fa = nk_rt::binAlignOf<{}>(nk_rt::BinAlign::C); if (_fa > _ma) _ma = _fa; }", ctx.cppType(f.type)));
            ctx.line("return _ma;");
            --ctx.indent;
            ctx.line("}");
            ctx.line(keel::format("static void nk_bin_pack(keel::Array<keel::u8> &_bo, const {} &_x, nk_rt::BinEndian _e, nk_rt::BinAlign _a) {{", sm.cppName));
            ++ctx.indent;
            ctx.line("const keel::usize _base = _bo.size(); keel::usize _ma = 1u;");
            for (const auto &f : si.fields) {
                const keel::String fn = sanitizeIdent(f.name.as_ref());
                const keel::String ft = ctx.cppType(f.type);
                ctx.line(keel::format("if (_a == nk_rt::BinAlign::C) {{ const keel::usize _fa = nk_rt::binAlignOf<{}>(_a); if (_fa > _ma) _ma = _fa; const keel::usize _al = _base + nk_rt::binAlignUp(_bo.size() - _base, _fa); while (_bo.size() < _al) _bo.push_back(0u); }}", ft));
                ctx.line(keel::format("nk_rt::binWrite(_bo, _x.{}, _e, _a);", fn));
            }
            ctx.line("if (_a == nk_rt::BinAlign::C) { const keel::usize _tl = _base + nk_rt::binAlignUp(_bo.size() - _base, _ma); while (_bo.size() < _tl) _bo.push_back(0u); }");
            --ctx.indent;
            ctx.line("}");
            ctx.line(keel::format("static {} nk_bin_unpack(const keel::u8 *_bs, keel::usize _bl, keel::usize &_bo, nk_rt::BinEndian _e, nk_rt::BinAlign _a) {{", sm.cppName));
            ++ctx.indent;
            ctx.line(keel::format("{} _out{{}}; const keel::usize _base = _bo; keel::usize _ma = 1u;", sm.cppName));
            for (const auto &f : si.fields) {
                const keel::String fn = sanitizeIdent(f.name.as_ref());
                const keel::String ft = ctx.cppType(f.type);
                ctx.line(keel::format("if (_a == nk_rt::BinAlign::C) {{ const keel::usize _fa = nk_rt::binAlignOf<{}>(_a); if (_fa > _ma) _ma = _fa; const keel::usize _al = _base + nk_rt::binAlignUp(_bo - _base, _fa); if (_al > _bl) nk_rt::raiseError(\"nk:bin_eof\", \"Unexpected EOF in padding\"); _bo = _al; }}", ft));
                ctx.line(keel::format("_out.{} = nk_rt::binReadAny<{}>(_bs, _bl, _bo, _e, _a);", fn, ft));
            }
            ctx.line("if (_a == nk_rt::BinAlign::C) { const keel::usize _tl = _base + nk_rt::binAlignUp(_bo - _base, _ma); if (_tl > _bl) nk_rt::raiseError(\"nk:bin_eof\", \"Unexpected EOF in tail padding\"); _bo = _tl; }");
            ctx.line("return _out;");
            --ctx.indent;
            ctx.line("}");
        }
        emitStructTaskFfiHooks(ctx, si, sm);
        --ctx.indent;
        ctx.line("};");
    }
}

void emitStructMethodsDecl(EmitCtx &ctx) {
    for (const auto &fm : ctx.plan.fns) {
        if (!fm.isReachable) continue;
        emitFnBody(ctx, fm, false);
    }
}

} // namespace numkit::nk_lang::codegen
