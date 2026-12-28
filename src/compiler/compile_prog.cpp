// src/compiler/compile_prog.cpp
// Top-level .nk program compiler: module DAG order, globals, functions, methods, monomorphs.
#include "compiler/compile.hpp"
#include "compiler/compile_internal.hpp"
#include "vm/payloads.hpp"

#include <keel/format.h>

namespace numkit::nk_lang {

namespace {

void topoSortModules(const ResolvedProgram &resolved, keel::Array<keel::u32> &order)
{
    const keel::usize n = resolved.modules.size();
    keel::Array<keel::u8> state;
    state.resize(n, 0u);
    auto dfs = [&](auto &&self, keel::u32 id) -> void {
        if (id >= n || state[id] != 0u) return;
        state[id] = 1u;
        for (const auto &sym : resolved.modules[id].symbols) {
            if (sym.kind == SymbolKind::ModuleImport && sym.targetModuleId < n)
                self(self, sym.targetModuleId);
        }
        state[id] = 2u;
        order.push_back(id);
    };
    for (keel::u32 i = 0u; i < keel::as<keel::u32>(n); ++i) dfs(dfs, i);
}

bool stmtHasUninstantiatedGenerics(const Stmt *st) noexcept
{
    return st && !st->typeParams.empty();
}

} // namespace

keel::u32 CompileCtx::allocChunk(ModuleId modId, keel::StringRef name, keel::StringRef filePath)
{
    const keel::u32 id = keel::as<keel::u32>(out.chunks.size());
    Chunk ch;
    ch.id = id;
    ch.moduleId = modId;
    ch.name = keel::String::from(name, alloc);
    ch.filePath = keel::String::from(filePath, alloc);
    out.chunks.push_back(keel::move(ch));
    return id;
}

TypeId CompileCtx::lowerTypeAst(const ChunkBuildState &st, const Type *t)
{
    if (!t) return kTypeInvalid;
    if (t->kind == TypeKind::NoneType) return kTypeNone;
    if (t->kind == TypeKind::Ref) {
        const TypeId inner = lowerTypeAst(st, t->innerType.get());
        return inner != kTypeInvalid ? out.types.makeRef(inner, false) : kTypeInvalid;
    }
    if (t->kind == TypeKind::Fn) {
        keel::Array<SemFnParam> fps;
        for (const auto &p : t->fnParams) {
            SemFnParam fp;
            fp.name = p.name.clone(alloc);
            fp.type = lowerTypeAst(st, p.type.get());
            fps.push_back(keel::move(fp));
        }
        keel::SmallArray<TypeId, 2> rts;
        for (const auto &r : t->returnTypes) rts.push_back(lowerTypeAst(st, r.get()));
        return out.types.makeFn(fps.as_ref(), rts.as_ref(), !t->hasExplicitParams);
    }
    if (t->path.empty()) return kTypeInvalid;
    if (t->path.size() == 2u) {
        if (const Symbol *ms = findTopSymbol(st.modId, t->path[0].as_ref());
            ms && ms->kind == SymbolKind::ModuleImport && ms->targetModuleId != kInvalidId) {
            const ResolvedModule &dep = resolved.modules[ms->targetModuleId];
            if (const SymbolId *es = dep.exports.get(t->path[1].as_ref())) {
                const Symbol &sym = dep.symbols[*es];
                if (sym.kind == SymbolKind::StructType || sym.kind == SymbolKind::EnumType || sym.kind == SymbolKind::TypeAlias)
                    return sym.type;
            }
        }
        return kTypeInvalid;
    }
    const keel::StringRef nm = t->path[0].as_ref();
    if (nm == "any") return kTypeAny;
    if (nm == "Error") return kTypeErrorStruct;
    const TypeId sc = lookupBuiltinScalarType(nm);
    if (sc != kTypeInvalid) return sc;
    if (nm == "opt" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = lowerTypeAst(st, t->args[0].typeArg.get());
        return el != kTypeInvalid ? out.types.makeOpt(el) : kTypeInvalid;
    }
    if (nm == "list" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = lowerTypeAst(st, t->args[0].typeArg.get());
        return el != kTypeInvalid ? out.types.makeList(el) : kTypeInvalid;
    }
    if (nm == "dict" && t->args.size() >= 2u
        && t->args[0].kind == TypeOrDimKind::Type && t->args[1].kind == TypeOrDimKind::Type) {
        const TypeId k = lowerTypeAst(st, t->args[0].typeArg.get());
        const TypeId v = lowerTypeAst(st, t->args[1].typeArg.get());
        return (k != kTypeInvalid && v != kTypeInvalid) ? out.types.makeDict(k, v) : kTypeInvalid;
    }
    if (nm == "box" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = lowerTypeAst(st, t->args[0].typeArg.get());
        return el != kTypeInvalid ? out.types.makeBox(el) : kTypeInvalid;
    }
    if (nm == "range" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = lowerTypeAst(st, t->args[0].typeArg.get());
        return el != kTypeInvalid ? out.types.makeRange(el) : kTypeInvalid;
    }
    if (nm == "iter" && !t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
        const TypeId el = lowerTypeAst(st, t->args[0].typeArg.get());
        return el != kTypeInvalid ? out.types.makeIter(el) : kTypeInvalid;
    }
    if (nm == "mat") {
        TypeId el = kTypeAny;
        if (!t->args.empty() && t->args[0].kind == TypeOrDimKind::Type) {
            const TypeId parsedEl = lowerTypeAst(st, t->args[0].typeArg.get());
            if (parsedEl != kTypeInvalid) el = parsedEl;
        }
        keel::SmallArray<ShapeDim, 4> dims;
        for (keel::usize i = 1u; i < t->args.size(); ++i) {
            const auto &a = t->args[i];
            if (a.kind == TypeOrDimKind::IntDim)
                dims.push_back({ShapeDimKind::Fixed, keel::as<keel::i64>(a.intDim), 0u});
            else if (a.kind == TypeOrDimKind::Wildcard)
                dims.push_back({ShapeDimKind::Dynamic, -1, 0u});
            else if (a.kind == TypeOrDimKind::Type && a.typeArg && a.typeArg->kind == TypeKind::Named && a.typeArg->path.size() == 1u) {
                const Symbol *cs = findTopSymbol(st.modId, a.typeArg->path[0].as_ref());
                if (cs && cs->kind == SymbolKind::ModuleConst && cs->constVal.kind == ConstKind::Int && cs->constVal.i64Val >= 0)
                    dims.push_back({ShapeDimKind::Fixed, cs->constVal.i64Val, 0u});
                else
                    dims.push_back({ShapeDimKind::Dynamic, -1, 0u});
            } else {
                dims.push_back({ShapeDimKind::Dynamic, -1, 0u});
            }
        }
        return out.types.makeMat(el, dims.as_ref());
    }
    if (const Symbol *sym = findTopSymbol(st.modId, nm)) {
        if (sym->kind == SymbolKind::StructType || sym->kind == SymbolKind::EnumType || sym->kind == SymbolKind::TypeAlias)
            return sym->type;
    }
    return kTypeInvalid;
}

void CompileCtx::emitCoerceIfNeeded(ChunkBuildState &st, keel::u16 reg, TypeId targetTy)
{
    if (targetTy == kTypeInvalid || targetTy == kTypeAny) return;
    const SemTypeKind tk = out.types.get(targetTy).kind;
    if (tk == SemTypeKind::Any || tk == SemTypeKind::Ref || tk == SemTypeKind::TypeParam || tk == SemTypeKind::Invalid)
        return;
    st.emit(Op::CoerceImplicit, reg, reg, 0u, targetTy);
}

keel::u32 CompileCtx::compileFnBody(ModuleId modId, keel::StringRef name, const Expr *fnLit,
                                      TypeId ownerStructTy, bool takesSelf, bool takesSelfRef,
                                      const MonomorphInst *mono, ChunkBuildState *parent,
                                      keel::Array<CaptureBinding> *outCaptures,
                                      TypeId fnSemType)
{
    const ResolvedModule &rm = resolved.modules[modId];
    const keel::u32 cid = allocChunk(modId, name, rm.canonicalPath.as_ref());
    ChunkBuildState st;
    st.chunkId = cid;
    st.chunk = &out.chunks[cid];
    st.modId = modId;
    st.ownerStructTy = ownerStructTy;
    st.activeMono = mono;
    st.parent = parent;
    st.curLine = fnLit ? fnLit->span.line : 1u;
    st.curCol = fnLit ? fnLit->span.col : 1u;
    const SemType *fnSem = (fnSemType != kTypeInvalid && out.types.get(fnSemType).kind == SemTypeKind::Fn)
        ? &out.types.get(fnSemType) : nullptr;
    if (fnLit) {
        keel::u16 pIdx = 0u;
        for (const auto &p : fnLit->params) {
            const keel::u16 reg = st.allocReg();
            const bool isRef = (pIdx == 0u && takesSelf && takesSelfRef)
                || (p.type && p.type->kind == TypeKind::Ref);
            TypeId pTy = kTypeAny;
            if (pIdx == 0u && takesSelf && ownerStructTy != kTypeInvalid) {
                pTy = isRef ? out.types.makeRef(ownerStructTy, false) : ownerStructTy;
            } else {
                const keel::usize semIdx = takesSelf ? (keel::as<keel::usize>(pIdx) - 1u) : keel::as<keel::usize>(pIdx);
                if (fnSem && semIdx < fnSem->fnParams.size() && fnSem->fnParams[semIdx].type != kTypeInvalid)
                    pTy = fnSem->fnParams[semIdx].type;
                else if (p.type && !isRef) {
                    const TypeId lt = lowerTypeAst(st, p.type.get());
                    if (lt != kTypeInvalid) pTy = lt;
                }
            }
            st.chunk->paramNames.push_back(p.name.clone(alloc));
            st.chunk->paramTypes.push_back(pTy);
            st.chunk->paramIsRef.push_back(isRef ? keel::u8{1} : keel::u8{0});
            st.bindLocal(p.name.as_ref(), pTy, isRef, false, reg);
            ++pIdx;
        }
        st.chunk->numParams = pIdx;
        if (fnSem && !fnSem->returnTypes.empty()) {
            for (TypeId rt : fnSem->returnTypes) st.chunk->returnTypes.push_back(rt);
        } else {
            for (const auto &rt : fnLit->returnTypes) {
                const TypeId lt = lowerTypeAst(st, rt.get());
                st.chunk->returnTypes.push_back(lt != kTypeInvalid ? lt : kTypeAny);
            }
        }
        // Compile default parameter initializers when caller passed unset
        for (keel::usize i = 0u; i < fnLit->params.size(); ++i) {
            const auto &p = fnLit->params[i];
            if (!p.defaultExpr) continue;
            const keel::u16 pr = keel::as<keel::u16>(i);
            const keel::u32 jSkip = st.emitFlags(Op::JumpIfFalse, 2u, pr, 0u, 0u, 0u);
            compileExprInto(st, p.defaultExpr.get(), pr, 1u);
            st.patchJump(jSkip, st.curPc());
        }
        // Enforce runtime boundary coercion/shape checks on typed non-ref parameters
        for (keel::usize i = 0u; i < st.chunk->paramTypes.size(); ++i) {
            if (!st.chunk->paramIsRef[i])
                emitCoerceIfNeeded(st, keel::as<keel::u16>(i), st.chunk->paramTypes[i]);
        }
        const bool hasRet = !fnLit->returnTypes.empty();
        const keel::u32 retCnt = hasRet ? keel::as<keel::u32>(fnLit->returnTypes.size()) : 1u;
        const keel::u16 trailReg = hasRet ? st.allocReg() : 0u;
        if (hasRet) {
            for (keel::u32 r = 1u; r < retCnt; ++r) keel::discard(st.allocReg());
        }
        compileBlock(st, fnLit->body, hasRet, trailReg, retCnt);
        st.emit(Op::RunDefersToDepth, 0u, 0u, 0u, 0u);
        st.emit(Op::CommitBorrow, 0u, 0u, 0u, 0u);
        if (hasRet && fnLit->body.trailingExpr) {
            for (keel::u32 i = 0u; i < keel::min<keel::u32>(retCnt, keel::as<keel::u32>(st.chunk->returnTypes.size())); ++i)
                emitCoerceIfNeeded(st, keel::as<keel::u16>(trailReg + i), st.chunk->returnTypes[i]);
            st.emit(Op::Return, trailReg, 0u, 0u, retCnt);
        } else {
            st.emit(Op::Return, 0u, 0u, 0u, 0u);
        }
    } else {
        st.emit(Op::Return, 0u, 0u, 0u, 0u);
    }
    if (outCaptures) *outCaptures = keel::move(st.parentCaptures);
    return cid;
}

void CompileCtx::compileModulePrologue(ModuleId modId, ChunkBuildState &st,
                                         keel::ArrayRef<keel::u32> itemIndices)
{
    const ResolvedModule &rm = resolved.modules[modId];
    for (keel::u32 idx : itemIndices) {
        if (idx >= rm.parse.module.items.size()) continue;
        const Stmt *item = rm.parse.module.items[idx].get();
        if (!item) continue;
        if (item->kind == StmtKind::FnDef || item->kind == StmtKind::StructDef
            || item->kind == StmtKind::EnumDef || item->kind == StmtKind::TypeAlias
            || item->kind == StmtKind::Use || item->kind == StmtKind::Empty) {
            continue;
        }
        compileStmt(st, item);
    }
}

CompiledProgram compileProgram(ResolvedProgram &&resolved, keel::Allocator *alloc)
{
    keel::Allocator *a = alloc ? alloc : keel::default_allocator();
    CompiledProgram out;
    out.types = keel::move(resolved.types);
    out.entryModuleId = resolved.entryModuleId;
    topoSortModules(resolved, out.initOrder);

    // Phase 1: create compiled module descriptors & global slots
    out.modules.reserve(resolved.modules.size());
    for (keel::u32 mi = 0u; mi < keel::as<keel::u32>(resolved.modules.size()); ++mi) {
        const ResolvedModule &rm = resolved.modules[mi];
        CompiledModule cm;
        cm.moduleId = mi;
        cm.kind = rm.kind;
        cm.canonicalPath = rm.canonicalPath.clone(a);
        cm.mfileSig.primaryName = rm.mfileSig.primaryName.clone(a);
        cm.mfileSig.isClassDef = rm.mfileSig.isClassDef;
        cm.mfileSig.hasVarargin = rm.mfileSig.hasVarargin;
        cm.mfileSig.maxOutputs = rm.mfileSig.maxOutputs;
        for (const auto &pn : rm.mfileSig.paramNames) cm.mfileSig.paramNames.push_back(pn.clone(a));
        for (const auto &af : rm.mfileSig.argBlockFields) cm.mfileSig.argBlockFields.push_back(af.clone(a));
        for (const auto &sm : rm.mfileSig.staticMethods) cm.mfileSig.staticMethods.push_back(sm.clone(a));
        for (const auto &sym : rm.symbols) {
            if (sym.kind == SymbolKind::ModuleConst || sym.kind == SymbolKind::ScriptVar) {
                if (!cm.globalSlots.contains(sym.name.as_ref())) {
                    const keel::u32 slot = cm.numGlobals++;
                    cm.globalSlots.put(sym.name.clone(a), slot);
                    cm.globalIsPub.put(sym.name.clone(a), sym.isPub);
                }
            }
        }
        out.modules.push_back(keel::move(cm));
    }

    CompileCtx ctx(resolved, out, a);

    // Phase 2: compile non-generic module functions & struct methods
    for (keel::u32 mi = 0u; mi < keel::as<keel::u32>(resolved.modules.size()); ++mi) {
        const ResolvedModule &rm = resolved.modules[mi];
        if (rm.kind != ModuleKind::Source) continue;
        for (keel::u32 si = 0u; si < keel::as<keel::u32>(rm.parse.module.items.size()); ++si) {
            const Stmt *st = rm.parse.module.items[si].get();
            if (!st) continue;
            if (st->kind == StmtKind::FnDef && !stmtHasUninstantiatedGenerics(st) && st->expr) {
                const Symbol *fs = ctx.findTopSymbol(mi, st->name.as_ref());
                const keel::u32 cid = ctx.compileFnBody(mi, st->name.as_ref(), st->expr.get(),
                                                        kTypeInvalid, false, false, nullptr, nullptr, nullptr,
                                                        fs ? fs->type : kTypeInvalid);
                out.modules[mi].fnChunks.put(st->name.clone(a), cid);
                out.modules[mi].fnIsPub.put(st->name.clone(a), st->isPub);
            } else if (st->kind == StmtKind::StructDef && !stmtHasUninstantiatedGenerics(st)) {
                const TypeId sTy = out.types.lookupStruct(mi, st->name.as_ref());
                if (sTy == kTypeInvalid) continue;
                const auto &sinfo = out.types.structInfo(out.types.get(sTy).defIdx);
                for (keel::usize fi = 0u; fi < st->structFields.size(); ++fi) {
                    const auto &sf = st->structFields[fi];
                    if (!sf.defaultExpr) continue;
                    const keel::String dq = keel::format("{}.__def_{}", st->name, sf.name);
                    const keel::u32 dcid = ctx.allocChunk(mi, dq.as_ref(), rm.canonicalPath.as_ref());
                    ChunkBuildState dst;
                    dst.chunkId = dcid;
                    dst.chunk = &out.chunks[dcid];
                    dst.modId = mi;
                    dst.curLine = sf.span.line;
                    dst.curCol = sf.span.col;
                    const keel::u16 dr = dst.allocReg();
                    ctx.compileExprInto(dst, sf.defaultExpr.get(), dr, 1u);
                    if (fi < sinfo.fields.size()) ctx.emitCoerceIfNeeded(dst, dr, sinfo.fields[fi].type);
                    dst.emit(Op::Return, dr, 0u, 0u, 1u);
                    const keel::u64 fkey = (keel::as<keel::u64>(sTy) << 32) | keel::as<keel::u64>(fi);
                    out.structFieldDefaultChunks.put(fkey, dcid);
                }
                for (keel::usize mdIdx = 0u; mdIdx < st->structMethods.size(); ++mdIdx) {
                    const auto &md = st->structMethods[mdIdx];
                    if (!md.typeParams.empty() || !md.fnLit) continue;
                    const bool takesSelf = (mdIdx < sinfo.methods.size()) ? sinfo.methods[mdIdx].takesSelf : false;
                    const bool takesSelfRef = (mdIdx < sinfo.methods.size()) ? sinfo.methods[mdIdx].takesSelfRef : false;
                    const TypeId mFnTy = (mdIdx < sinfo.methods.size()) ? sinfo.methods[mdIdx].fnType : kTypeInvalid;
                    const keel::String fq = keel::format("{}.{}", st->name, md.name);
                    const keel::u32 cid = ctx.compileFnBody(mi, fq.as_ref(), md.fnLit.get(),
                                                            sTy, takesSelf, takesSelfRef, nullptr, nullptr, nullptr, mFnTy);
                    out.methodChunks.put(methodKey(sTy, md.name.as_ref()), cid);
                }
            }
        }
    }

    // Phase 3: compile monomorphized generic functions & methods
    for (keel::u32 ti = 0u; ti < keel::as<keel::u32>(out.types.typeCount()); ++ti) {
        const SemType &stSem = out.types.get(ti);
        if (stSem.kind != SemTypeKind::Struct) continue;
        const auto &si = out.types.structInfo(stSem.defIdx);
        if (si.isGenericTemplate || (si.typeArgs.empty() && si.dimArgs.empty())) continue;
        if (si.moduleId >= resolved.modules.size()) continue;
        const ResolvedModule &rm = resolved.modules[si.moduleId];
        if (si.defStmtIdx >= rm.parse.module.items.size()) continue;
        const Stmt *sd = rm.parse.module.items[si.defStmtIdx].get();
        if (!sd) continue;
        for (keel::usize fi = 0u; fi < sd->structFields.size(); ++fi) {
            const auto &sf = sd->structFields[fi];
            if (!sf.defaultExpr) continue;
            const keel::u64 fkey = (keel::as<keel::u64>(ti) << 32) | keel::as<keel::u64>(fi);
            if (out.structFieldDefaultChunks.contains(fkey)) continue;
            const keel::String dq = keel::format("{}.__def_{}", si.name, sf.name);
            const keel::u32 dcid = ctx.allocChunk(si.moduleId, dq.as_ref(), rm.canonicalPath.as_ref());
            ChunkBuildState dst;
            dst.chunkId = dcid;
            dst.chunk = &out.chunks[dcid];
            dst.modId = si.moduleId;
            dst.curLine = sf.span.line;
            dst.curCol = sf.span.col;
            const keel::u16 dr = dst.allocReg();
            ctx.compileExprInto(dst, sf.defaultExpr.get(), dr, 1u);
            if (fi < si.fields.size()) ctx.emitCoerceIfNeeded(dst, dr, si.fields[fi].type);
            dst.emit(Op::Return, dr, 0u, 0u, 1u);
            out.structFieldDefaultChunks.put(fkey, dcid);
        }
    }
    for (const auto &mono : resolved.monomorphs) {
        if (!mono.bodyResolved || mono.originModuleId >= resolved.modules.size()) continue;
        const ResolvedModule &rm = resolved.modules[mono.originModuleId];
        if (mono.originMethodIdx != kInvalidId && mono.ownerStructType != kTypeInvalid) {
            const auto &stTy = out.types.get(mono.ownerStructType);
            if (stTy.kind != SemTypeKind::Struct) continue;
            const auto &si = out.types.structInfo(stTy.defIdx);
            if (si.defStmtIdx >= rm.parse.module.items.size()) continue;
            const Stmt *sd = rm.parse.module.items[si.defStmtIdx].get();
            if (!sd || mono.originMethodIdx >= sd->structMethods.size()) continue;
            const auto &md = sd->structMethods[mono.originMethodIdx];
            if (!md.fnLit) continue;
            const bool takesSelf = (mono.originMethodIdx < si.methods.size()) ? si.methods[mono.originMethodIdx].takesSelf : false;
            const bool takesSelfRef = (mono.originMethodIdx < si.methods.size()) ? si.methods[mono.originMethodIdx].takesSelfRef : false;
            const keel::u32 cid = ctx.compileFnBody(mono.originModuleId, mono.mangledName.as_ref(), md.fnLit.get(),
                                                    mono.ownerStructType, takesSelf, takesSelfRef, &mono, nullptr, nullptr,
                                                    mono.concreteFnType);
            out.monoChunks.put(keel::as<keel::u64>(mono.instId), cid);
            out.methodChunks.put(methodKey(mono.ownerStructType, md.name.as_ref()), cid);
        } else if (mono.originSymId < rm.symbols.size()) {
            const Symbol &sym = rm.symbols[mono.originSymId];
            if (sym.declStmtIdx >= rm.parse.module.items.size()) continue;
            const Stmt *fd = rm.parse.module.items[sym.declStmtIdx].get();
            if (!fd || !fd->expr) continue;
            const keel::u32 cid = ctx.compileFnBody(mono.originModuleId, mono.mangledName.as_ref(), fd->expr.get(),
                                                    kTypeInvalid, false, false, &mono, nullptr, nullptr,
                                                    mono.concreteFnType);
            out.monoChunks.put(keel::as<keel::u64>(mono.instId), cid);
        }
    }

    // Phase 4: compile moduleConstInitOrder for every module & scriptMainItems ONLY for entryModuleId
    for (keel::u32 mi : out.initOrder) {
        const ResolvedModule &rm = resolved.modules[mi];
        if (rm.kind != ModuleKind::Source) continue;
        if (!rm.moduleConstInitOrder.empty()) {
            const keel::u32 cid = ctx.allocChunk(mi, "__nk_init", rm.canonicalPath.as_ref());
            ChunkBuildState st;
            st.chunkId = cid;
            st.chunk = &out.chunks[cid];
            st.modId = mi;
            ctx.compileModulePrologue(mi, st, rm.moduleConstInitOrder.as_ref());
            st.emit(Op::RunDefersToDepth, 0u, 0u, 0u, 0u);
            st.emit(Op::CommitBorrow, 0u, 0u, 0u, 0u);
            st.emit(Op::Return, 0u, 0u, 0u, 0u);
            out.modules[mi].initChunkId = cid;
        }
        if (mi == resolved.entryModuleId && !rm.scriptMainItems.empty()) {
            const keel::u32 cid = ctx.allocChunk(mi, "__nk_main", rm.canonicalPath.as_ref());
            ChunkBuildState st;
            st.chunkId = cid;
            st.chunk = &out.chunks[cid];
            st.modId = mi;
            for (const auto &sym : rm.symbols) {
                if (!sym.isPreexistingReplVar) continue;
                out.replSeedGlobals.push_back(sym.name.clone(a));
                const keel::u16 r = st.bindLocal(sym.name.as_ref(), sym.type);
                if (const keel::u32 *gSlot = out.modules[mi].globalSlots.get(sym.name.as_ref()))
                    st.emit(Op::LoadGlobal, r, 0u, keel::as<keel::u16>(mi), *gSlot);
            }
            ctx.compileModulePrologue(mi, st, rm.scriptMainItems.as_ref());
            st.emit(Op::RunDefersToDepth, 0u, 0u, 0u, 0u);
            st.emit(Op::CommitBorrow, 0u, 0u, 0u, 0u);
            for (const auto &loc : st.locals) {
                if (!loc.isRef && loc.scopeDepth == 0u) {
                    if (const keel::u32 *gSlot = out.modules[mi].globalSlots.get(loc.name.as_ref()))
                        st.emit(Op::StoreGlobal, loc.reg, 0u, keel::as<keel::u16>(mi), *gSlot);
                }
            }
            st.emit(Op::Return, 0u, 0u, 0u, 0u);
            out.modules[mi].mainChunkId = cid;
        }
    }
    return out;
}

} // namespace numkit::nk_lang
