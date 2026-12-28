// src/frontend/resolver_native.cpp
// Resolver support for typed native modules, native structs, named args, and REPL var seeding.
#include "frontend/resolver_internal.hpp"

#include <keel/format.h>
#include <numkit/nk_lang/parser.hpp>

namespace numkit::nk_lang {

TypeId ResolverCtx::parseAndResolveTypeText(ModuleId modId, keel::StringRef typeText)
{
    keel::StringRef tr = typeText.trim();
    if (tr.empty() || tr == "any") return kTypeAny;
    if (tr == "void") return kTypeVoid;
    if (tr == "none") return kTypeNone;
    const TypeId sc = lookupBuiltinScalarType(tr);
    if (sc != kTypeInvalid) return sc;
    const keel::String stub = keel::format("__nk_ty_probe = fn() {} {{}}", tr);
    ParseResult pr = parseModule(stub.as_ref(), alloc);
    if (pr.ok() && !pr.module.items.empty() && pr.module.items[0]
        && pr.module.items[0]->expr && !pr.module.items[0]->expr->returnTypes.empty()) {
        const TypeId ty = resolveTypeAst(modId, pr.module.items[0]->expr->returnTypes[0].get(), true, false, false);
        if (ty != kTypeInvalid) return ty;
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

ResolvedExprInfo ResolverCtx::resolveNativeModuleCall(ModuleId modId, FnContext *fnCtx, const Expr *e,
                                                      ModuleId nativeModId, const NativeFnDef &nf,
                                                      keel::StringRef modName, keel::StringRef fnName,
                                                      bool hasTrailingBlock)
{
    ResolvedExprInfo info;
    if (hasTrailingBlock) {
        emitError(e->span, "nk:resolve:trailing_block_not_ref_fn",
                  "Trailing block is not supported for native module functions");
    }

    const keel::usize nParams = nf.params.size();
    keel::Array<bool> bound;
    bound.resize(nParams, false);
    bool seenNamed = false;
    keel::usize posIdx = 0u;
    keel::usize totalArgs = 0u;

    if (!e->argRows.empty()) {
        const auto &args = e->argRows[0].args;
        totalArgs = args.size();
        for (keel::usize i = 0u; i < args.size(); ++i) {
            const auto &arg = args[i];
            const ResolvedExprInfo ari = resolveExpr(modId, fnCtx, arg.value.get());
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
                    emitError(arg.span, "nk:resolve:unknown_named_arg",
                              keel::format("Unknown named argument '.{}' for '{}.{}'",
                                           arg.name, modName, fnName).as_ref());
                    continue;
                }
            } else {
                if (seenNamed) {
                    emitError(arg.span, "nk:resolve:pos_after_named",
                              "Positional argument cannot follow a named argument");
                    continue;
                }
                targetParam = posIdx++;
                if (targetParam >= nParams) {
                    continue;
                }
            }
            if (bound[targetParam]) {
                emitError(arg.span, "nk:resolve:duplicate_arg",
                          keel::format("Duplicate argument for parameter '{}' of '{}.{}'",
                                       nf.params[targetParam].name, modName, fnName).as_ref());
                continue;
            }
            bound[targetParam] = true;
            const TypeId pTy = parseAndResolveTypeText(nativeModId, nf.params[targetParam].typeText.as_ref());
            if (pTy != kTypeAny && ari.type != kTypeAny && ari.type != kTypeInvalid
                && !canImplicitlyConvert(prog.types, ari.type, pTy, &ari.constVal)) {
                emitError(arg.value ? arg.value->span : arg.span, "nk:resolve:type_mismatch",
                          keel::format("Argument '{}' to '{}.{}' expects '{}', got '{}'",
                                       nf.params[targetParam].name, modName, fnName,
                                       prog.types.format(pTy), prog.types.format(ari.type)).as_ref());
            }
        }
    }

    bool allBound = (totalArgs == nParams);
    for (keel::usize p = 0u; p < nParams; ++p) {
        if (!bound[p]) allBound = false;
    }
    if (!allBound) {
        emitError(e->span, "nk:resolve:arity_mismatch",
                  keel::format("'{}.{}' expects {} argument(s), got {}",
                               modName, fnName, nParams, totalArgs).as_ref());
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
