// src/frontend/resolver_native.cpp
// Resolver support for typed native modules, opaque handles, trailing blocks, and REPL var seeding.
#include "frontend/resolver_internal.hpp"

#include <keel/format.h>
#include <numkit/nk_lang/parser.hpp>

namespace numkit::nk_lang {

namespace {

keel::Array<keel::StringRef> splitTopLevelCommas(keel::StringRef s)
{
    keel::Array<keel::StringRef> out;
    keel::i32 depth = 0;
    keel::usize start = 0u;
    for (keel::usize i = 0u; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '<' || c == '(' || c == '[') ++depth;
        else if ((c == '>' || c == ')' || c == ']') && depth > 0) --depth;
        else if (c == ',' && depth == 0) {
            out.push_back(s.substr(start, i - start).trim());
            start = i + 1u;
        }
    }
    const keel::StringRef tail = s.substr(start).trim();
    if (!tail.empty()) out.push_back(tail);
    return out;
}

} // namespace

TypeId ResolverCtx::parseAndResolveTypeText(ModuleId modId, keel::StringRef typeText)
{
    keel::StringRef tr = typeText.trim();
    if (tr.empty() || tr == "any") return kTypeAny;
    if (tr == "void") return kTypeVoid;
    if (tr == "none") return kTypeNone;
    const TypeId sc = lookupBuiltinScalarType(tr);
    if (sc != kTypeInvalid) return sc;

    if (tr.starts_with("ref<") && tr.back() == '>') {
        const TypeId inner = parseAndResolveTypeText(modId, tr.substr(4u, tr.size() - 5u));
        return prog.types.makeRef(inner, false);
    }
    if (tr.starts_with("opt<") && tr.back() == '>') {
        const TypeId inner = parseAndResolveTypeText(modId, tr.substr(4u, tr.size() - 5u));
        return prog.types.makeOpt(inner);
    }
    if (tr.starts_with("list<") && tr.back() == '>') {
        const TypeId inner = parseAndResolveTypeText(modId, tr.substr(5u, tr.size() - 6u));
        return prog.types.makeList(inner);
    }
    if (tr.starts_with("fn(")) {
        keel::i32 depth = 0;
        keel::usize closeIdx = keel::kInvalidIndex;
        for (keel::usize i = 2u; i < tr.size(); ++i) {
            if (tr[i] == '(') ++depth;
            else if (tr[i] == ')') {
                --depth;
                if (depth == 0) { closeIdx = i; break; }
            }
        }
        if (closeIdx != keel::kInvalidIndex) {
            keel::Array<SemFnParam> fps;
            const keel::StringRef inside = tr.substr(3u, closeIdx - 3u).trim();
            if (!inside.empty()) {
                for (const keel::StringRef p : splitTopLevelCommas(inside)) {
                    fps.push_back({{}, parseAndResolveTypeText(modId, p), false});
                }
            }
            keel::SmallArray<TypeId, 2> rts;
            const keel::StringRef retPart = tr.substr(closeIdx + 1u).trim();
            if (!retPart.empty() && retPart != "void") {
                rts.push_back(parseAndResolveTypeText(modId, retPart));
            }
            return prog.types.makeFn(fps.as_ref(), rts.as_ref(), false);
        }
    }
    const keel::usize dot = tr.find('.');
    if (dot != keel::kInvalidIndex && opts.nativeModules) {
        const keel::StringRef mn = tr.substr(0u, dot);
        const keel::StringRef tn = tr.substr(dot + 1u);
        if (const NativeModuleDef *nmDef = opts.nativeModules->get(mn)) {
            if (nmDef->findOpaqueType(tn) != nullptr)
                return prog.types.makeExtHandle(tr);
            if (const NativeStructDef *sd = nmDef->findStruct(tn); sd != nullptr) {
                keel::discard(sd);
                return prog.types.makeExtHandle(tr);
            }
        }
    }
    if (modId != kInvalidId) {
        const keel::String stub = keel::format("__nk_ty_probe = fn() {} {{}}", tr);
        ParseResult pr = parseModule(stub.as_ref(), alloc);
        if (pr.ok() && !pr.module.items.empty() && pr.module.items[0]
            && pr.module.items[0]->expr && !pr.module.items[0]->expr->returnTypes.empty()) {
            const TypeId ty = resolveTypeAst(modId, pr.module.items[0]->expr->returnTypes[0].get(), true, false, false);
            if (ty != kTypeInvalid) return ty;
        }
    }
    return kTypeAny;
}

void ResolverCtx::seedReplVars(ModuleId modId)
{
    if (modId != prog.entryModuleId || opts.replVars.empty()) return;
    auto &mod = prog.modules[modId];
    for (const auto &rv : opts.replVars) {
        if (rv.name.empty() || mod.allTopSymbols.contains(rv.name.as_ref())) continue;
        Symbol sym;
        sym.id = keel::as<SymbolId>(mod.symbols.size());
        sym.kind = SymbolKind::ScriptVar;
        sym.name = rv.name.clone(alloc);
        sym.type = parseAndResolveTypeText(modId, rv.typeText.as_ref());
        sym.isUsed = true;
        sym.isMutable = true;
        sym.isPreexistingReplVar = true;
        mod.allTopSymbols.put(sym.name.clone(alloc), sym.id);
        mod.symbols.push_back(keel::move(sym));
    }
}

void ResolverCtx::registerNativeModuleStructs(ModuleId modId, const NativeModuleDef &nmDef)
{
    if (nmDef.structs.empty()) return;
    keel::Array<TypeId> structIds;
    structIds.reserve(nmDef.structs.size());
    for (const auto &sd : nmDef.structs) {
        SemStructInfo si;
        si.moduleId = modId;
        si.isPub = true;
        si.name = sd.name.clone(alloc);
        const TypeId stTy = prog.types.registerStruct(keel::move(si));
        structIds.push_back(stTy);

        Symbol sym;
        sym.id = keel::as<SymbolId>(prog.modules[modId].symbols.size());
        sym.kind = SymbolKind::StructType;
        sym.isPub = true;
        sym.isPure = true;
        sym.name = sd.name.clone(alloc);
        sym.type = stTy;
        prog.modules[modId].allTopSymbols.put(sym.name.clone(alloc), sym.id);
        prog.modules[modId].exports.put(sym.name.clone(alloc), sym.id);
        prog.modules[modId].symbols.push_back(keel::move(sym));
    }
    for (keel::usize i = 0u; i < nmDef.structs.size(); ++i) {
        const auto &sd = nmDef.structs[i];
        const keel::u32 defIdx = prog.types.get(structIds[i]).defIdx;
        keel::Array<SemStructField> resolvedFields;
        resolvedFields.reserve(sd.fields.size());
        for (const auto &fd : sd.fields) {
            SemStructField sf;
            sf.name = fd.name.clone(alloc);
            sf.type = parseAndResolveTypeText(modId, fd.typeText.as_ref());
            resolvedFields.push_back(keel::move(sf));
        }
        prog.types.structInfoMut(defIdx).fields = keel::move(resolvedFields);
    }
}

bool ResolverCtx::tryResolveNativeModuleFn(ModuleId modId, FnContext *fnCtx, const Expr *e,
                                           ModuleId nativeModId, keel::StringRef modName,
                                           keel::StringRef fnName, bool hasTrailingBlock,
                                           ResolvedExprInfo &outInfo)
{
    const NativeModuleDef *nmDef = opts.nativeModules ? opts.nativeModules->get(modName) : nullptr;
    if (!nmDef) return false;
    const auto cands = nmDef->findFns(fnName);
    if (cands.empty()) return false;
    const ModuleId effMod = (nativeModId != kInvalidId) ? nativeModId : loadStdModule(modName, e->span);
    outInfo = resolveNativeModuleOverloads(modId, fnCtx, e, effMod, cands.as_ref(), modName, fnName, hasTrailingBlock);
    return true;
}

bool ResolverCtx::tryResolveNativeHandleMethod(ModuleId modId, FnContext *fnCtx, const Expr *e,
                                               keel::StringRef handleTag, keel::StringRef member,
                                               bool hasTrailingBlock, ResolvedExprInfo &outInfo)
{
    if (!opts.nativeModules) return false;
    const keel::usize dot = handleTag.find('.');
    if (dot == keel::kInvalidIndex) return false;
    const NativeModuleDef *nmDef = opts.nativeModules->get(handleTag.substr(0u, dot));
    const NativeOpaqueTypeDef *otDef = nmDef ? nmDef->findOpaqueType(handleTag.substr(dot + 1u)) : nullptr;
    if (!otDef) return false;
    keel::Array<const NativeFnDef *> cands;
    for (const auto &m : otDef->methods) {
        if (m.name.as_ref() == member) cands.push_back(&m);
    }
    if (!cands.empty()) {
        outInfo = resolveNativeModuleOverloads(modId, fnCtx, e, kInvalidId, cands.as_ref(), handleTag, member, hasTrailingBlock);
        return true;
    }
    emitError(e->span, "nk:resolve:unknown_member",
              keel::format("Type '{}' has no method '{}'", handleTag, member).as_ref());
    return true;
}

ResolvedExprInfo ResolverCtx::resolveNativeModuleOverloads(ModuleId modId, FnContext *fnCtx, const Expr *e,
                                                           ModuleId nativeModId,
                                                           keel::ArrayRef<const NativeFnDef *> cands,
                                                           keel::StringRef modName, keel::StringRef fnName,
                                                           bool hasTrailingBlock)
{
    if (cands.empty()) return {};
    if (cands.size() == 1u)
        return resolveNativeModuleCall(modId, fnCtx, e, nativeModId, *cands[0], modName, fnName, hasTrailingBlock);

    struct PreArg {
        keel::StringRef name;
        bool isShortEnum = false;
        bool isFnLit = false;
        TypeId type = kTypeInvalid;
        ConstVal constVal;
    };
    keel::Array<PreArg> preArgs;
    if (!e->argRows.empty()) {
        const auto &args = e->argRows[0].args;
        preArgs.reserve(args.size());
        const keel::usize savedDiags = prog.diagnostics.size();
        for (const auto &arg : args) {
            PreArg pa;
            pa.name = arg.name.as_ref();
            if (arg.value && arg.value->kind == ExprKind::ShortEnumLit) {
                pa.isShortEnum = true;
            } else if (arg.value && arg.value->kind == ExprKind::FnLit) {
                pa.isFnLit = true;
            } else if (arg.value) {
                ResolvedExprInfo ari = resolveExpr(modId, fnCtx, arg.value.get(), kTypeInvalid);
                pa.type = ari.type;
                pa.constVal = keel::move(ari.constVal);
            }
            preArgs.push_back(keel::move(pa));
        }
        while (prog.diagnostics.size() > savedDiags) prog.diagnostics.pop_back();
    }

    const NativeFnDef *best = cands[0];
    keel::i32 bestScore = -1;
    for (const NativeFnDef *cand : cands) {
        if (!cand || (hasTrailingBlock && !cand->acceptsTrailingBlock)) continue;
        const keel::usize nParams = cand->params.size();
        keel::Array<TypeId> paramTypes;
        paramTypes.reserve(nParams);
        for (keel::usize p = 0u; p < nParams; ++p)
            paramTypes.push_back(parseAndResolveTypeText(nativeModId, cand->params[p].typeText.as_ref()));

        keel::Array<bool> bound;
        bound.resize(nParams, false);
        keel::Array<TypeId> boundTypes;
        boundTypes.resize(nParams, kTypeInvalid);
        bool seenNamed = false, ok = true;
        keel::usize posIdx = 0u;
        keel::i32 score = 0;

        for (const auto &pa : preArgs) {
            keel::usize tp = nParams;
            if (!pa.name.empty()) {
                seenNamed = true;
                for (keel::usize p = 0u; p < nParams; ++p) {
                    if (cand->params[p].name.as_ref() == pa.name) { tp = p; break; }
                }
                if (tp >= nParams) {
                    if (cand->acceptsOpenNamedOpts) { score += 1; continue; }
                    ok = false; break;
                }
            } else {
                if (seenNamed || posIdx >= nParams) { ok = false; break; }
                tp = posIdx++;
            }
            if (bound[tp]) { ok = false; break; }
            bound[tp] = true;
            const TypeId pTy = paramTypes[tp];
            if (pa.isShortEnum) {
                if (!cand->params[tp].allowShortEnumTag) { ok = false; break; }
                score += 20;
                boundTypes[tp] = pTy;
                continue;
            }
            if (pa.isFnLit) {
                if (pTy != kTypeInvalid && prog.types.get(pTy).kind == SemTypeKind::Fn) score += 15;
                else if (pTy == kTypeAny) score += 5;
                else { ok = false; break; }
                boundTypes[tp] = pTy;
                continue;
            }
            boundTypes[tp] = pa.type;
            if (pa.type == kTypeInvalid) { ok = false; break; }
            if (pTy == pa.type && pTy != kTypeAny) {
                score += 30;
            } else if (pTy == kTypeAny || pa.type == kTypeAny) {
                score += 1;
            } else {
                const SemType &pt = prog.types.get(pTy);
                const SemType &at = prog.types.get(pa.type);
                if (pt.kind == SemTypeKind::Ref && at.kind == SemTypeKind::Ref) {
                    if (pt.elemType == at.elemType && pt.elemType != kTypeAny) score += 25;
                    else if (pt.elemType == kTypeAny || at.elemType == kTypeAny) score += 5;
                    else if (canImplicitlyConvert(prog.types, at.elemType, pt.elemType, nullptr)) score += 15;
                    else { ok = false; break; }
                } else if (canImplicitlyConvert(prog.types, pa.type, pTy, &pa.constVal)) {
                    score += 10;
                } else {
                    ok = false; break;
                }
            }
        }
        if (ok) {
            for (keel::usize p = 0u; p < nParams; ++p) {
                if (!cand->params[p].optional && !bound[p]) { ok = false; break; }
            }
        }
        if (ok && cand->argCheck != nullptr) {
            if (!cand->argCheck(prog.types, boundTypes.as_ref()).empty()) ok = false;
        }
        if (ok && score > bestScore) {
            bestScore = score;
            best = cand;
        }
    }
    return resolveNativeModuleCall(modId, fnCtx, e, nativeModId, *best, modName, fnName, hasTrailingBlock);
}

ResolvedExprInfo ResolverCtx::resolveNativeModuleCall(ModuleId modId, FnContext *fnCtx, const Expr *e,
                                                      ModuleId nativeModId, const NativeFnDef &nf,
                                                      keel::StringRef modName, keel::StringRef fnName,
                                                      bool hasTrailingBlock)
{
    ResolvedExprInfo info;
    if (hasTrailingBlock && !nf.acceptsTrailingBlock) {
        emitError(e->span, "nk:resolve:trailing_block_not_ref_fn",
                  "Trailing block is not supported for native module functions");
    }

    const keel::usize nParams = nf.params.size();
    keel::Array<TypeId> paramTypes;
    paramTypes.reserve(nParams);
    for (keel::usize p = 0u; p < nParams; ++p)
        paramTypes.push_back(parseAndResolveTypeText(nativeModId, nf.params[p].typeText.as_ref()));

    keel::Array<bool> bound;
    bound.resize(nParams, false);
    keel::Array<TypeId> boundTypes;
    boundTypes.resize(nParams, kTypeInvalid);
    keel::Array<BorrowPath> borrowPaths;
    bool seenNamed = false;
    keel::usize posIdx = 0u;
    keel::usize totalArgs = 0u;

    if (!e->argRows.empty()) {
        const auto &args = e->argRows[0].args;
        totalArgs = args.size();
        for (keel::usize i = 0u; i < args.size(); ++i) {
            const auto &arg = args[i];
            keel::usize targetParam = nParams;
            if (!arg.name.empty()) {
                seenNamed = true;
                for (keel::usize p = 0u; p < nParams; ++p) {
                    if (nf.params[p].name.as_ref() == arg.name.as_ref()) {
                        targetParam = p;
                        break;
                    }
                }
                if (targetParam >= nParams) {
                    if (nf.acceptsOpenNamedOpts) {
                        keel::discard(resolveExpr(modId, fnCtx, arg.value.get()));
                        continue;
                    }
                    emitError(arg.span, "nk:resolve:unknown_named_arg",
                              keel::format("Unknown named argument '.{}' for '{}.{}'",
                                           arg.name, modName, fnName).as_ref());
                    keel::discard(resolveExpr(modId, fnCtx, arg.value.get()));
                    continue;
                }
            } else {
                if (seenNamed) {
                    emitError(arg.span, "nk:resolve:pos_after_named",
                              "Positional argument cannot follow a named argument");
                    keel::discard(resolveExpr(modId, fnCtx, arg.value.get()));
                    continue;
                }
                targetParam = posIdx++;
                if (targetParam >= nParams) {
                    keel::discard(resolveExpr(modId, fnCtx, arg.value.get()));
                    continue;
                }
            }
            if (bound[targetParam]) {
                emitError(arg.span, "nk:resolve:duplicate_arg",
                          keel::format("Duplicate argument for parameter '{}' of '{}.{}'",
                                       nf.params[targetParam].name, modName, fnName).as_ref());
                keel::discard(resolveExpr(modId, fnCtx, arg.value.get()));
                continue;
            }
            bound[targetParam] = true;

            const TypeId pTy = paramTypes[targetParam];
            const bool shortTagOk = nf.params[targetParam].allowShortEnumTag
                && arg.value && arg.value->kind == ExprKind::ShortEnumLit;
            const TypeId expArg = (pTy == kTypeAny || shortTagOk) ? kTypeInvalid : pTy;
            const ResolvedExprInfo ari = (arg.value && arg.value->kind == ExprKind::FnLit
                                          && pTy != kTypeInvalid && prog.types.get(pTy).kind == SemTypeKind::Fn)
                ? resolveFnLit(modId, fnCtx, arg.value.get(), pTy, false)
                : resolveExpr(modId, fnCtx, arg.value.get(), expArg);
            boundTypes[targetParam] = ari.type;

            if (arg.value && arg.value->kind == ExprKind::Unary && arg.value->unaryOp == UnaryOp::Borrow) {
                BorrowPath bp;
                if (extractBorrowPath(arg.value->lhs.get(), fnCtx, bp)) {
                    bp.isMutable = true;
                    borrowPaths.push_back(keel::move(bp));
                }
            }

            if (!shortTagOk && pTy != kTypeAny && ari.type != kTypeAny && ari.type != kTypeInvalid) {
                const SemType &pt = prog.types.get(pTy);
                const SemType &at = prog.types.get(ari.type);
                bool refOk = false;
                if (pt.kind == SemTypeKind::Ref && at.kind == SemTypeKind::Ref) {
                    if (pt.elemType == kTypeAny || at.elemType == kTypeAny || pt.elemType == at.elemType)
                        refOk = true;
                    else
                        refOk = canImplicitlyConvert(prog.types, at.elemType, pt.elemType, nullptr);
                }
                if (!refOk && !canImplicitlyConvert(prog.types, ari.type, pTy, &ari.constVal)) {
                    emitError(arg.value ? arg.value->span : arg.span, "nk:resolve:type_mismatch",
                              keel::format("Argument '{}' to '{}.{}' expects '{}', got '{}'",
                                           nf.params[targetParam].name, modName, fnName,
                                           prog.types.format(pTy), prog.types.format(ari.type)).as_ref());
                }
            }
        }
    }

    if (fnCtx) {
        for (const auto &bp : borrowPaths)
            invalidateNarrowedFieldsForRoot(*fnCtx, bp.rootName.as_ref());
        if (!nf.isPure)
            invalidateNarrowedFieldsForRoot(*fnCtx, {}, {}, true);
    }
    if (borrowPaths.size() >= 2u) checkDisjointBorrows(borrowPaths, e->span);

    keel::usize requiredCount = 0u;
    bool missingRequired = false;
    for (keel::usize p = 0u; p < nParams; ++p) {
        if (!nf.params[p].optional) {
            ++requiredCount;
            if (!bound[p]) missingRequired = true;
        }
    }
    const bool tooManyPos = (!nf.acceptsOpenNamedOpts && posIdx > nParams);
    if (missingRequired || tooManyPos) {
        emitError(e->span, "nk:resolve:arity_mismatch",
                  keel::format("'{}.{}' expects {} required argument(s) (max {}), got {}",
                               modName, fnName, requiredCount, nParams, totalArgs).as_ref());
    }

    if (nf.argCheck != nullptr) {
        const keel::String errMsg = nf.argCheck(prog.types, boundTypes.as_ref());
        if (!errMsg.empty())
            emitError(e->span, "nk:resolve:type_mismatch", errMsg.as_ref());
    }

    info.type = parseAndResolveTypeText(nativeModId, nf.returnTypeText.as_ref());
    recordExpr(prog.modules[modId], e, info);
    return info;
}

ResolvedExprInfo ResolverCtx::resolveExternalModuleCall(ModuleId modId, FnContext *fnCtx, Expr *e,
                                                        keel::StringRef modName, keel::StringRef fnName,
                                                        const ExternalFnSig &sig, bool hasTrailingBlock)
{
    ResolvedExprInfo info;
    if (hasTrailingBlock) {
        emitError(e->span, "nk:resolve:trailing_block_not_ref_fn",
                  "Trailing block is not supported for external module functions");
    }
    if (!e->argRows.empty()) {
        auto &row = e->argRows[0];
        if (row.meta.hasAmbiguousGeneric) keel::discard(resolveAmbiguousCallRow(modId, fnCtx, row));
        bool seenNamed = false;
        keel::HashMap<keel::String, keel::u8> seenNames;
        keel::Array<BorrowPath> borrowPaths;
        for (const auto &arg : row.args) {
            if (!arg.name.empty()) {
                seenNamed = true;
                if (seenNames.contains(arg.name.as_ref())) {
                    emitError(arg.span, "nk:resolve:duplicate_arg",
                              keel::format("Duplicate named argument '.{}'", arg.name).as_ref());
                } else {
                    seenNames.put(arg.name.clone(), keel::u8{1});
                }
            } else if (seenNamed) {
                emitError(arg.span, "nk:resolve:pos_after_named",
                          "Positional argument cannot follow a named argument");
            }
            keel::discard(resolveExpr(modId, fnCtx, arg.value.get()));
            if (arg.value && arg.value->kind == ExprKind::Unary && arg.value->unaryOp == UnaryOp::Borrow) {
                BorrowPath bp;
                if (extractBorrowPath(arg.value->lhs.get(), fnCtx, bp)) {
                    bp.isMutable = true;
                    borrowPaths.push_back(keel::move(bp));
                }
            } else {
                BorrowPath bp;
                if (extractBorrowPath(arg.value.get(), fnCtx, bp)) {
                    bp.isMutable = false;
                    borrowPaths.push_back(keel::move(bp));
                }
            }
        }
        if (borrowPaths.size() >= 2u) checkDisjointBorrows(borrowPaths, e->span);
        const keel::i32 totalArgs = keel::as<keel::i32>(row.args.size());
        if (!sig.acceptsNamedOpts) {
            if (sig.maxArgs >= 0 && totalArgs > sig.maxArgs) {
                emitError(e->span, "nk:resolve:too_many_args",
                          keel::format("Too many arguments to '{}.{}': expected at most {}, got {}",
                                       modName, fnName, sig.maxArgs, totalArgs).as_ref());
            }
            if (totalArgs < sig.minArgs) {
                emitError(e->span, "nk:resolve:missing_arg",
                          keel::format("Too few arguments to '{}.{}': expected at least {}, got {}",
                                       modName, fnName, sig.minArgs, totalArgs).as_ref());
            }
        }
    } else if (!sig.acceptsNamedOpts && sig.minArgs > 0) {
        emitError(e->span, "nk:resolve:missing_arg",
                  keel::format("Too few arguments to '{}.{}': expected at least {}, got 0",
                               modName, fnName, sig.minArgs).as_ref());
    }
    info.type = sig.returnsVoid ? kTypeVoid : kTypeAny;
    if (!sig.returnsVoid) {
        const keel::i32 nout = (sig.maxOutputs > 0) ? sig.maxOutputs : 8;
        for (keel::i32 i = 0; i < nout; ++i) info.multiTypes.push_back(kTypeAny);
    }
    recordExpr(prog.modules[modId], e, info);
    return info;
}

} // namespace numkit::nk_lang
