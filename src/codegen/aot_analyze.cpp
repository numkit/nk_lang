// src/codegen/aot_analyze.cpp — Reachability/DCE, cycle tracing, const-ref ABI, and feature scan.

#include "aot_internal.hpp"

#include <keel/format.h>
#include <keel/fs.h>
#include <keel/hash.h>

namespace numkit::nk_lang::codegen {

namespace {

keel::u64 keyModName(ModuleId m, keel::StringRef n) noexcept {
    return (keel::as<keel::u64>(m) << 32) | (keel::fnv1a64_chars(n.data(), n.size()) & 0xFFFFFFFFULL);
}

keel::usize estStructBytes(const TypePool &types, TypeId id, keel::HashSet<TypeId> &vis) noexcept {
    if (id == kTypeInvalid || id >= types.typeCount()) return 8u;
    const SemType &t = types.get(id);
    if (types.isScalar(id)) return keel::max<keel::u32>(1u, types.byteWidthOfScalar(id));
    if (t.kind == SemTypeKind::Bool) return 1u;
    if (t.kind == SemTypeKind::Str) return 32u;
    if (t.kind == SemTypeKind::Mat || t.kind == SemTypeKind::List || t.kind == SemTypeKind::Dict) return 64u;
    if (t.kind == SemTypeKind::Opt) return 8u + estStructBytes(types, t.elemType, vis);
    if (t.kind == SemTypeKind::Enum) return keel::max<keel::u32>(1u, types.byteWidthOfScalar(types.enumInfo(t.defIdx).underlyingIntType));
    if (t.kind == SemTypeKind::Struct) {
        if (vis.contains(id)) return 64u;
        vis.insert(id);
        keel::usize total = 0u;
        for (const auto &f : types.structInfo(t.defIdx).fields)
            total += estStructBytes(types, f.type, vis);
        return keel::max<keel::usize>(total, 8u);
    }
    return 16u;
}

bool fnBodyMutatesParam(const Block &blk, keel::StringRef pname) noexcept;

bool exprMutatesParam(const Expr *e, keel::StringRef pname) noexcept {
    if (!e) return false;
    if (e->kind == ExprKind::Unary && e->unaryOp == UnaryOp::Borrow && e->lhs) {
        const Expr *root = e->lhs.get();
        while (root && (root->kind == ExprKind::FieldAccess || root->kind == ExprKind::Index))
            root = root->lhs.get();
        if (root && root->kind == ExprKind::Ident && root->strVal == pname) return true;
    }
    if (exprMutatesParam(e->lhs.get(), pname) || exprMutatesParam(e->mid.get(), pname)
        || exprMutatesParam(e->rhs.get(), pname)) return true;
    for (const auto &br : e->ifBranches) if (fnBodyMutatesParam(br.body, pname)) return true;
    if (fnBodyMutatesParam(e->elseBody, pname)) return true;
    for (const auto &a : e->matchArms) if (fnBodyMutatesParam(a.body, pname)) return true;
    return fnBodyMutatesParam(e->body, pname);
}

bool stmtMutatesParam(const Stmt *s, keel::StringRef pname) noexcept {
    if (!s) return false;
    if (s->kind == StmtKind::CompoundAssign && s->expr) {
        const Expr *root = s->expr.get();
        while (root && (root->kind == ExprKind::FieldAccess || root->kind == ExprKind::Index))
            root = root->lhs.get();
        if (root && root->kind == ExprKind::Ident && root->strVal == pname) return true;
    }
    if (s->kind == StmtKind::Assign) {
        for (const auto &t : s->targets) {
            if (t.kind == AssignTargetKind::LValue && t.lvalue) {
                const Expr *root = t.lvalue.get();
                while (root && (root->kind == ExprKind::FieldAccess || root->kind == ExprKind::Index))
                    root = root->lhs.get();
                if (root && root->kind == ExprKind::Ident && root->strVal == pname) return true;
            }
        }
    }
    for (const auto &br : s->ifBranches) if (fnBodyMutatesParam(br.body, pname)) return true;
    for (const auto &a : s->matchArms) if (fnBodyMutatesParam(a.body, pname)) return true;
    return fnBodyMutatesParam(s->block, pname) || fnBodyMutatesParam(s->elseBlock, pname);
}

bool fnBodyMutatesParam(const Block &blk, keel::StringRef pname) noexcept {
    for (const auto &st : blk.stmts) if (stmtMutatesParam(st.get(), pname)) return true;
    return exprMutatesParam(blk.trailingExpr.get(), pname);
}

void scanFeaturesBlock(AotPlan &plan, const Block &blk);

void scanFeaturesExpr(AotPlan &plan, const Expr *e) {
    if (!e) return;
    if (e->kind == ExprKind::Call && e->lhs && e->lhs->kind == ExprKind::FieldAccess
        && e->lhs->lhs && e->lhs->lhs->kind == ExprKind::Ident) {
        const keel::StringRef modNm = e->lhs->lhs->strVal.as_ref();
        if (modNm == "ui" && e->lhs->strVal == "run") plan.hasUiRun = true;
    }
    scanFeaturesExpr(plan, e->lhs.get());
    scanFeaturesExpr(plan, e->mid.get());
    scanFeaturesExpr(plan, e->rhs.get());
    for (const auto &row : e->argRows) for (const auto &a : row.args) scanFeaturesExpr(plan, a.value.get());
    for (const auto &sf : e->structFields) scanFeaturesExpr(plan, sf.value.get());
    for (const auto &ix : e->indices) scanFeaturesExpr(plan, ix.get());
    for (const auto &mr : e->matRows) for (const auto &el : mr.elems) scanFeaturesExpr(plan, el.get());
    for (const auto &br : e->ifBranches) { scanFeaturesExpr(plan, br.cond.get()); scanFeaturesBlock(plan, br.body); }
    scanFeaturesBlock(plan, e->elseBody);
    for (const auto &a : e->matchArms) scanFeaturesBlock(plan, a.body);
    scanFeaturesBlock(plan, e->body);
}

void scanFeaturesStmt(AotPlan &plan, const Stmt *s) {
    if (!s) return;
    if (s->kind == StmtKind::Use) {
        if (s->usePath == "ui") plan.requiresUi = true;
        else if (s->usePath == "json") plan.usesJson = true;
        else if (s->usePath == "bin") plan.usesBin = true;
        else if (s->usePath == "dsp" || s->usePath == "signal") plan.usesDsp = true;
        else if (s->usePath == "task") plan.usesTask = true;
        else if (s->usePath == "ffi") plan.usesFfi = true;
    }
    scanFeaturesExpr(plan, s->expr.get());
    scanFeaturesExpr(plan, s->iterExpr.get());
    for (const auto &ex : s->exprs) scanFeaturesExpr(plan, ex.get());
    for (const auto &t : s->targets) scanFeaturesExpr(plan, t.lvalue.get());
    for (const auto &br : s->ifBranches) { scanFeaturesExpr(plan, br.cond.get()); scanFeaturesBlock(plan, br.body); }
    for (const auto &a : s->matchArms) scanFeaturesBlock(plan, a.body);
    scanFeaturesBlock(plan, s->block);
    scanFeaturesBlock(plan, s->elseBlock);
}

void scanFeaturesBlock(AotPlan &plan, const Block &blk) {
    for (const auto &st : blk.stmts) scanFeaturesStmt(plan, st.get());
    scanFeaturesExpr(plan, blk.trailingExpr.get());
}

void markFnReachable(AotPlan &plan, keel::usize idx, keel::Array<keel::usize> &work) {
    if (idx >= plan.fns.size() || plan.fns[idx].isReachable) return;
    plan.fns[idx].isReachable = true;
    work.push_back(idx);
}

void scanReachBlock(AotPlan &plan, const ResolvedModule &rm, const MonomorphInst *mono,
                    const Block &blk, keel::Array<keel::usize> &work);

void scanReachExpr(AotPlan &plan, const ResolvedModule &rm, const MonomorphInst *mono,
                   const Expr *e, keel::Array<keel::usize> &work) {
    if (!e) return;
    if (e->kind == ExprKind::Ident) {
        if (const keel::usize *fi = plan.fnByModName.get(keyModName(rm.id, e->strVal.as_ref())))
            markFnReachable(plan, *fi, work);
    }
    const ResolvedExprInfo *info = mono ? mono->findExpr(e) : rm.findExpr(e);
    if (info) {
        if (info->monomorphId != kInvalidId) {
            if (const keel::usize *mi = plan.fnByMonoId.get(info->monomorphId))
                markFnReachable(plan, *mi, work);
        }
        if (info->resolvedSym != kInvalidId && info->resolvedSym < rm.symbols.size()) {
            const Symbol &sym = rm.symbols[info->resolvedSym];
            if (sym.kind == SymbolKind::ModuleFn) {
                if (const keel::usize *fi = plan.fnByModName.get(keyModName(rm.id, sym.name.as_ref())))
                    markFnReachable(plan, *fi, work);
            } else if (sym.kind == SymbolKind::ModuleConst || sym.kind == SymbolKind::ScriptVar) {
                plan.reachableGlobals.insert(keyModName(rm.id, sym.name.as_ref()));
            }
        }
    }
    if (e->kind == ExprKind::Call && e->lhs && e->lhs->kind == ExprKind::Ident) {
        if (const SymbolId *sid = rm.allTopSymbols.get(e->lhs->strVal.as_ref())) {
            const Symbol &sym = rm.symbols[*sid];
            if (sym.kind == SymbolKind::ModuleImport) {
                for (auto &mf : plan.mfiles) {
                    if (mf.modId == sym.targetModuleId && mf.argSpecs.empty() && !e->argRows.empty()) {
                        for (const auto &a : e->argRows[0].args) {
                            const auto *ai = mono ? mono->findExpr(a.value.get()) : rm.findExpr(a.value.get());
                            ForeignArgSpec spec;
                            spec.elemType = ValueType::DOUBLE;
                            spec.isRowVector = (ai && plan.prog->types.get(ai->type).kind == SemTypeKind::Mat);
                            mf.argSpecs.push_back(spec);
                        }
                    }
                }
            }
        }
    }
    if (e->kind == ExprKind::Call && e->lhs && e->lhs->kind == ExprKind::FieldAccess) {
        const Expr *fa = e->lhs.get();
        // Handle `ui.run(&app, ...)` -> mark `app`'s `view` method reachable!
        if (fa->lhs && fa->lhs->kind == ExprKind::Ident && fa->lhs->strVal == "ui"
            && fa->strVal == "run" && !e->argRows.empty() && !e->argRows[0].args.empty()) {
            const Expr *a0 = e->argRows[0].args[0].value.get();
            if (a0 && a0->kind == ExprKind::Unary && a0->unaryOp == UnaryOp::Borrow) a0 = a0->lhs.get();
            if (const ResolvedExprInfo *ai = mono ? mono->findExpr(a0) : rm.findExpr(a0)) {
                TypeId aTy = ai->type;
                if (aTy != kTypeInvalid && aTy < plan.prog->types.typeCount()) {
                    const auto &at = plan.prog->types.get(aTy);
                    if (at.kind == SemTypeKind::Ref || at.kind == SemTypeKind::Box) aTy = at.elemType;
                    if (const keel::usize *fi = plan.methodByStructName.get(keyModName(aTy, "view")))
                        markFnReachable(plan, *fi, work);
                }
            }
        }
        // Handle static struct method calls: `StructName.method(...)`
        if (fa->lhs && fa->lhs->kind == ExprKind::Ident) {
            if (const SymbolId *sid = rm.allTopSymbols.get(fa->lhs->strVal.as_ref())) {
                const Symbol &sym = rm.symbols[*sid];
                if (sym.kind == SymbolKind::StructType && sym.type != kTypeInvalid) {
                    if (const keel::usize *fi = plan.methodByStructName.get(keyModName(sym.type, fa->strVal.as_ref())))
                        markFnReachable(plan, *fi, work);
                }
            }
        }
        if (const ResolvedExprInfo *bi = mono ? mono->findExpr(fa->lhs.get()) : rm.findExpr(fa->lhs.get())) {
            TypeId bTy = bi->type;
            if (bTy != kTypeInvalid && bTy < plan.prog->types.typeCount()) {
                const auto &bt = plan.prog->types.get(bTy);
                if (bt.kind == SemTypeKind::Ref || bt.kind == SemTypeKind::Box || bt.kind == SemTypeKind::Opt)
                    bTy = bt.elemType;
                if (bTy != kTypeInvalid && bTy < plan.prog->types.typeCount()
                    && plan.prog->types.get(bTy).kind == SemTypeKind::Struct) {
                    if (const keel::usize *fi = plan.methodByStructName.get(keyModName(bTy, fa->strVal.as_ref())))
                        markFnReachable(plan, *fi, work);
                }
            }
        }
    }
    scanReachExpr(plan, rm, mono, e->lhs.get(), work);
    scanReachExpr(plan, rm, mono, e->mid.get(), work);
    scanReachExpr(plan, rm, mono, e->rhs.get(), work);
    for (const auto &row : e->argRows) for (const auto &a : row.args) scanReachExpr(plan, rm, mono, a.value.get(), work);
    for (const auto &sf : e->structFields) scanReachExpr(plan, rm, mono, sf.value.get(), work);
    for (const auto &ix : e->indices) scanReachExpr(plan, rm, mono, ix.get(), work);
    for (const auto &mr : e->matRows) for (const auto &el : mr.elems) scanReachExpr(plan, rm, mono, el.get(), work);
    for (const auto &br : e->ifBranches) {
        scanReachExpr(plan, rm, mono, br.cond.get(), work);
        scanReachBlock(plan, rm, mono, br.body, work);
    }
    scanReachBlock(plan, rm, mono, e->elseBody, work);
    for (const auto &a : e->matchArms) scanReachBlock(plan, rm, mono, a.body, work);
    scanReachBlock(plan, rm, mono, e->body, work);
}

void scanReachBlock(AotPlan &plan, const ResolvedModule &rm, const MonomorphInst *mono,
                    const Block &blk, keel::Array<keel::usize> &work) {
    for (const auto &st : blk.stmts) {
        if (!st) continue;
        scanReachExpr(plan, rm, mono, st->expr.get(), work);
        scanReachExpr(plan, rm, mono, st->iterExpr.get(), work);
        for (const auto &ex : st->exprs) scanReachExpr(plan, rm, mono, ex.get(), work);
        for (const auto &t : st->targets) scanReachExpr(plan, rm, mono, t.lvalue.get(), work);
        for (const auto &br : st->ifBranches) {
            scanReachExpr(plan, rm, mono, br.cond.get(), work);
            scanReachBlock(plan, rm, mono, br.body, work);
        }
        for (const auto &a : st->matchArms) scanReachBlock(plan, rm, mono, a.body, work);
        scanReachBlock(plan, rm, mono, st->block, work);
        scanReachBlock(plan, rm, mono, st->elseBlock, work);
    }
    scanReachExpr(plan, rm, mono, blk.trailingExpr.get(), work);
}

} // namespace

keel::String sanitizeIdent(keel::StringRef s) {
    keel::String out;
    out.reserve(s.size() + 4u);
    for (keel::usize i = 0u; i < s.size(); ++i) {
        const char c = s[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                        || (c >= '0' && c <= '9') || c == '_';
        out.push_back(ok ? c : '_');
    }
    if (out.empty()) out.push_back('_');
    if (out[0u] >= '0' && out[0u] <= '9') out = keel::format("_{}", out);
    return out;
}

keel::String escapeStr(keel::StringRef s) {
    keel::String out;
    out.reserve(s.size() + 4u);
    out.push_back('"');
    for (keel::usize i = 0u; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '\\') out.append("\\\\");
        else if (c == '"') out.append("\\\"");
        else if (c == '\n') out.append("\\n");
        else if (c == '\r') out.append("\\r");
        else if (c == '\t') out.append("\\t");
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

keel::String cppScalar(TypeId id) noexcept {
    switch (id) {
    case kTypeBool: return keel::String::from("bool");
    case kTypeI8:   return keel::String::from("keel::i8");
    case kTypeI16:  return keel::String::from("keel::i16");
    case kTypeI32:  return keel::String::from("keel::i32");
    case kTypeI64:  return keel::String::from("keel::i64");
    case kTypeU8:   return keel::String::from("keel::u8");
    case kTypeU16:  return keel::String::from("keel::u16");
    case kTypeU32:  return keel::String::from("keel::u32");
    case kTypeU64:  return keel::String::from("keel::u64");
    case kTypeF32:  return keel::String::from("keel::f32");
    case kTypeF64:  return keel::String::from("keel::f64");
    case kTypeC32:  return keel::String::from("rt::c64");
    case kTypeC64:  return keel::String::from("rt::c128");
    default:          return keel::String::from("keel::f64");
    }
}

bool canTypeReachBoxOrFn(const TypePool &types, TypeId id, keel::HashSet<TypeId> &vis) {
    if (id == kTypeInvalid || id >= types.typeCount()) return false;
    const SemType &t = types.get(id);
    if (t.kind == SemTypeKind::Box || t.kind == SemTypeKind::Fn || t.kind == SemTypeKind::Any)
        return true;
    if (vis.contains(id)) return false;
    vis.insert(id);
    switch (t.kind) {
    case SemTypeKind::Opt:
    case SemTypeKind::List:
    case SemTypeKind::Iter:
    case SemTypeKind::Mat:
        return canTypeReachBoxOrFn(types, t.elemType, vis);
    case SemTypeKind::Dict:
        return canTypeReachBoxOrFn(types, t.elemType, vis)
               || canTypeReachBoxOrFn(types, t.valType, vis);
    case SemTypeKind::Struct:
        for (const auto &f : types.structInfo(t.defIdx).fields) {
            if (canTypeReachBoxOrFn(types, f.type, vis)) return true;
        }
        return false;
    default:
        return false;
    }
}

AotPlan analyzeProgram(ResolvedProgram &prog, const AotOptions &opts) {
    AotPlan plan;
    plan.prog = &prog;
    plan.opts = opts;
    for (const auto &lp : opts.ffiManifestLibs) {
        keel::String st = keel::String::from(keel::path_stem(keel::path_basename(lp.as_ref())));
        if (st.as_ref().ends_with(".dll") || st.as_ref().ends_with(".so") || st.as_ref().ends_with(".dylib"))
            st = keel::String::from(keel::path_stem(st.as_ref()));
        if (st.as_ref().starts_with("lib")) st = keel::String::from(st.as_ref().substr(3u));
        if (!st.empty()) plan.staticFfiStems.insert(keel::move(st));
    }
    const TypePool &types = prog.types;

    // Enumerate concrete enums and structs across all types.
    for (keel::u32 ti = 0u; ti < keel::as<keel::u32>(types.typeCount()); ++ti) {
        const SemType &t = types.get(ti);
        keel::HashSet<TypeId> vis;
        plan.typeTraceable.put(ti, canTypeReachBoxOrFn(types, ti, vis));
        if (t.kind == SemTypeKind::Enum) {
            const auto &ei = types.enumInfo(t.defIdx);
            AotEnumMeta em;
            em.typeId = ti;
            em.cppName = keel::format("Enum_{}_{}_{}", ei.moduleId, ti, sanitizeIdent(ei.name.as_ref()));
            em.baseCpp = cppScalar(ei.underlyingIntType);
            plan.enumIdx.put(ti, plan.enums.size());
            plan.enums.push_back(keel::move(em));
        } else if (t.kind == SemTypeKind::Struct && ti != kTypeErrorStruct) {
            const auto &si = types.structInfo(t.defIdx);
            if (si.isGenericTemplate) continue;
            AotStructMeta sm;
            sm.typeId = ti;
            sm.cppName = keel::format("Struct_{}_{}_{}", si.moduleId, ti, sanitizeIdent(si.name.as_ref()));
            sm.isTraceable = *plan.typeTraceable.get(ti);
            sm.isJson = types.isJsonSerializable(ti);
            sm.isBinPod = types.isBinPod(ti);
            sm.hasEq = types.supportsEquality(ti);
            keel::HashSet<TypeId> szVis;
            sm.estBytes = estStructBytes(types, ti, szVis);
            plan.structIdx.put(ti, plan.structs.size());
            plan.structs.push_back(keel::move(sm));
        }
    }

    // Collect functions, struct methods, monomorphs, and features.
    for (const auto &rm : prog.modules) {
        if (rm.kind == ModuleKind::MFileFunction) {
            MFileCallInfo mc;
            mc.modId = rm.id;
            mc.nsName = keel::format("nk_m_{}", rm.id);
            mc.cppEntryName = sanitizeIdent(rm.mfileSig.primaryName.as_ref());
            plan.mfiles.push_back(keel::move(mc));
            continue;
        }
        if (rm.kind != ModuleKind::Source) continue;
        for (const auto &item : rm.parse.module.items) {
            if (!item) continue;
            scanFeaturesStmt(plan, item.get());
            if (item->kind == StmtKind::FnDef && item->typeParams.empty() && item->expr) {
                AotFnMeta fm;
                fm.cppName = keel::format("nk_fn_m{}_{}", rm.id, sanitizeIdent(item->name.as_ref()));
                fm.isStaticInternal = !item->isPub;
                fm.mod = &rm;
                fm.fnLit = item->expr.get();
                if (const SymbolId *sid = rm.allTopSymbols.get(item->name.as_ref()))
                    fm.fnType = rm.symbols[*sid].type;
                plan.fnByModName.put(keyModName(rm.id, item->name.as_ref()), plan.fns.size());
                plan.fns.push_back(keel::move(fm));
            } else if (item->kind == StmtKind::StructDef && item->typeParams.empty()) {
                const TypeId sTy = types.lookupStruct(rm.id, item->name.as_ref());
                if (sTy == kTypeInvalid) continue;
                const auto &si = types.structInfo(types.get(sTy).defIdx);
                for (keel::usize mi = 0u; mi < item->structMethods.size(); ++mi) {
                    const auto &md = item->structMethods[mi];
                    if (!md.typeParams.empty() || !md.fnLit) continue;
                    AotFnMeta fm;
                    fm.cppName = keel::format("nk_meth_{}_{}", sanitizeIdent(item->name.as_ref()), sanitizeIdent(md.name.as_ref()));
                    fm.isStaticInternal = !item->isPub;
                    fm.mod = &rm;
                    fm.fnLit = md.fnLit.get();
                    fm.ownerStruct = sTy;
                    if (mi < si.methods.size()) {
                        fm.fnType = si.methods[mi].fnType;
                        fm.takesSelf = si.methods[mi].takesSelf;
                        fm.takesSelfRef = si.methods[mi].takesSelfRef;
                    }
                    plan.methodByStructName.put(keyModName(sTy, md.name.as_ref()), plan.fns.size());
                    plan.fns.push_back(keel::move(fm));
                }
            }
        }
    }

    for (const auto &mono : prog.monomorphs) {
        if (!mono.bodyResolved || mono.originModuleId >= prog.modules.size()) continue;
        const ResolvedModule &rm = prog.modules[mono.originModuleId];
        AotFnMeta fm;
        fm.cppName = keel::format("nk_mono_{}_{}", mono.instId, sanitizeIdent(mono.mangledName.as_ref()));
        fm.isStaticInternal = true;
        fm.mod = &rm;
        fm.mono = &mono;
        fm.fnType = mono.concreteFnType;
        if (mono.originMethodIdx != kInvalidId && mono.ownerStructType != kTypeInvalid) {
            const auto &si = types.structInfo(types.get(mono.ownerStructType).defIdx);
            if (si.defStmtIdx < rm.parse.module.items.size()) {
                const Stmt *sd = rm.parse.module.items[si.defStmtIdx].get();
                if (sd && mono.originMethodIdx < sd->structMethods.size()) {
                    fm.fnLit = sd->structMethods[mono.originMethodIdx].fnLit.get();
                    fm.ownerStruct = mono.ownerStructType;
                    if (mono.originMethodIdx < si.methods.size()) {
                        fm.takesSelf = si.methods[mono.originMethodIdx].takesSelf;
                        fm.takesSelfRef = si.methods[mono.originMethodIdx].takesSelfRef;
                    }
                }
            }
        } else if (mono.originSymId < rm.symbols.size()) {
            const auto &sym = rm.symbols[mono.originSymId];
            if (sym.declStmtIdx < rm.parse.module.items.size() && rm.parse.module.items[sym.declStmtIdx])
                fm.fnLit = rm.parse.module.items[sym.declStmtIdx]->expr.get();
        }
        if (fm.fnLit) {
            plan.fnByMonoId.put(mono.instId, plan.fns.size());
            if (fm.ownerStruct != kTypeInvalid && mono.originMethodIdx != kInvalidId) {
                const auto &si = types.structInfo(types.get(fm.ownerStruct).defIdx);
                if (mono.originMethodIdx < si.methods.size())
                    plan.methodByStructName.put(keyModName(fm.ownerStruct, si.methods[mono.originMethodIdx].name.as_ref()), plan.fns.size());
            }
            plan.fns.push_back(keel::move(fm));
        }
    }

    // Compute `as-if` const Struct& (> 16B) parameter mask per function (§14.1).
    for (auto &fm : plan.fns) {
        if (!fm.fnLit || fm.fnType == kTypeInvalid) continue;
        const SemType &ft = types.get(fm.fnType);
        if (ft.kind != SemTypeKind::Fn) continue;
        bool anyAliasRisk = false;
        for (const auto &p : ft.fnParams) {
            bool hRef = false, hBox = false, hFn = false;
            keel::discard(types.containsRefOrBoxOrFn(p.type, hRef, hBox, hFn));
            if (hRef || hBox || hFn || types.get(p.type).kind == SemTypeKind::Any) anyAliasRisk = true;
        }
        if (anyAliasRisk) continue;
        for (keel::usize i = 0u; i < ft.fnParams.size() && i < 64u && i < fm.fnLit->params.size(); ++i) {
            const TypeId pt = ft.fnParams[i].type;
            if (types.get(pt).kind != SemTypeKind::Struct) continue;
            if (const keel::usize *si = plan.structIdx.get(pt)) {
                if (plan.structs[*si].estBytes > 16u && types.isSendable(pt)
                    && !fnBodyMutatesParam(fm.fnLit->body, fm.fnLit->params[i].name.as_ref()))
                    fm.constRefMask |= (1ULL << i);
            }
        }
    }

    // Reachability worklist (DCE) from entry module main, const init, and pub exports.
    keel::Array<keel::usize> work;
    if (prog.entryModuleId < prog.modules.size()) {
        const ResolvedModule &entry = prog.modules[prog.entryModuleId];
        for (keel::u32 idx : entry.moduleConstInitOrder) {
            if (idx < entry.parse.module.items.size() && entry.parse.module.items[idx]) {
                const Stmt *s = entry.parse.module.items[idx].get();
                scanReachExpr(plan, entry, nullptr, s->expr.get(), work);
            }
        }
        for (keel::u32 idx : entry.scriptMainItems) {
            if (idx < entry.parse.module.items.size() && entry.parse.module.items[idx]) {
                const Stmt *s = entry.parse.module.items[idx].get();
                Block tmp;
                if (s->kind == StmtKind::If) {
                    for (const auto &br : s->ifBranches) { scanReachExpr(plan, entry, nullptr, br.cond.get(), work); scanReachBlock(plan, entry, nullptr, br.body, work); }
                    scanReachBlock(plan, entry, nullptr, s->elseBlock, work);
                } else {
                    scanReachExpr(plan, entry, nullptr, s->expr.get(), work);
                    scanReachExpr(plan, entry, nullptr, s->iterExpr.get(), work);
                    for (const auto &ex : s->exprs) scanReachExpr(plan, entry, nullptr, ex.get(), work);
                    scanReachBlock(plan, entry, nullptr, s->block, work);
                    scanReachBlock(plan, entry, nullptr, s->elseBlock, work);
                }
            }
        }
        if (opts.mode == LowerMode::Plugin) {
            for (const auto &[nm, sid] : entry.exports) {
                keel::unused(sid);
                if (const keel::usize *fi = plan.fnByModName.get(keyModName(entry.id, nm.as_ref())))
                    markFnReachable(plan, *fi, work);
            }
        }
    }
    while (!work.empty()) {
        const keel::usize idx = work.back();
        work.pop_back();
        const auto &fm = plan.fns[idx];
        if (fm.mod && fm.fnLit) scanReachBlock(plan, *fm.mod, fm.mono, fm.fnLit->body, work);
    }

    return plan;
}

} // namespace numkit::nk_lang::codegen
