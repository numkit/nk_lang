#include "frontend/resolver_internal.hpp"
#include <numkit/nk_lang/native_module.hpp>

#include <keel/atomic.h>
#include <keel/format.h>
#include <keel/fs.h>
#include <numkit/sys/fs_context.hpp>

namespace numkit::nk_lang {
namespace {

keel::String normalizeSlashesAndDots(keel::StringRef path)
{
    keel::Array<keel::String> parts;
    keel::String cur;
    const bool isAbs = (!path.empty() && (path[0] == '/' || path[0] == '\\'))
        || (path.size() >= 2u && path[1] == ':');
    keel::String drive;
    keel::usize i = 0u;
    if (path.size() >= 2u && path[1] == ':') {
        drive.push_back(path[0]);
        drive.push_back(':');
        i = 2u;
    }
    auto flush = [&]() {
        if (cur.empty()) return;
        if (cur.as_ref() == ".") {
            cur.clear();
            return;
        }
        if (cur.as_ref() == "..") {
            if (!parts.empty() && parts.back().as_ref() != "..") {
                parts.pop_back();
            } else if (!isAbs) {
                parts.push_back(cur.clone());
            }
            cur.clear();
            return;
        }
        parts.push_back(keel::move(cur));
        cur = keel::String();
    };
    for (; i < path.size(); ++i) {
        const char ch = path[i];
        if (ch == '/' || ch == '\\') flush();
        else cur.push_back(ch);
    }
    flush();

    keel::String out;
    if (!drive.empty()) out.append(drive.as_ref());
    if (isAbs) out.push_back('/');
    for (keel::usize k = 0; k < parts.size(); ++k) {
        if (k > 0u) out.push_back('/');
        out.append(parts[k].as_ref());
    }
    if (out.empty()) out.assign(".");
    return out;
}

keel::Atomic<ForeignModuleInspector> gDefaultForeignInspector{nullptr};
keel::Atomic<void *> gDefaultForeignInspectorCtx{nullptr};

void extractMFileSig(keel::StringRef src, keel::StringRef stem, MFileSig &sig,
                     ForeignModuleInspector optFn, void *optCtx)
{
    sig.primaryName = keel::String::from(stem);
    sig.maxOutputs = 1;
    ForeignModuleInspector fn = optFn ? optFn : gDefaultForeignInspector.load(keel::MemoryOrder::Acquire);
    void *ctx = optFn ? optCtx : gDefaultForeignInspectorCtx.load(keel::MemoryOrder::Acquire);
    if (fn && fn(src, stem, sig, ctx))
        return;
    sig.hasVarargin = true;
}

} // namespace

void setDefaultForeignModuleInspector(ForeignModuleInspector fn, void *ctx) noexcept
{
    gDefaultForeignInspectorCtx.store(ctx, keel::MemoryOrder::Release);
    gDefaultForeignInspector.store(fn, keel::MemoryOrder::Release);
}

void ResolverCtx::emitDiag(DiagSeverity sev, const Span &sp,
                             keel::StringRef code, keel::StringRef msg)
{
    Diagnostic d;
    d.severity = sev;
    d.code = keel::String::from(code, alloc);
    d.message = keel::String::from(msg, alloc);
    d.line = sp.line;
    d.col = sp.col;
    d.offset = sp.offset;
    d.length = sp.length;
    prog.diagnostics.push_back(keel::move(d));
}

void ResolverCtx::recordExpr(ResolvedModule &mod, const Expr *e,
                               const ResolvedExprInfo &info)
{
    if (!e) return;
    ResolvedExprInfo cp;
    cp.type = info.type;
    for (TypeId mt : info.multiTypes) cp.multiTypes.push_back(mt);
    cp.resolvedSym = info.resolvedSym;
    cp.monomorphId = info.monomorphId;
    cp.indexMode = info.indexMode;
    cp.borrowSlot = info.borrowSlot;
    cp.isLValue = info.isLValue;
    cp.staticIsaKnown = info.staticIsaKnown;
    cp.staticIsaResult = info.staticIsaResult;
    cp.unpackedArgMask = info.unpackedArgMask;
    cp.constVal.kind = info.constVal.kind;
    cp.constVal.isAdaptableInt = info.constVal.isAdaptableInt;
    cp.constVal.isAdaptableFloat = info.constVal.isAdaptableFloat;
    cp.constVal.isAdaptableComplex = info.constVal.isAdaptableComplex;
    cp.constVal.boolVal = info.constVal.boolVal;
    cp.constVal.i64Val = info.constVal.i64Val;
    cp.constVal.u64Bits = info.constVal.u64Bits;
    cp.constVal.f64Real = info.constVal.f64Real;
    cp.constVal.f64Imag = info.constVal.f64Imag;
    cp.constVal.strVal = info.constVal.strVal.clone(alloc);
    cp.constVal.enumType = info.constVal.enumType;
    const keel::u64 key = ptrKey(e);
    if (activeMonomorphId != kInvalidId && activeMonomorphId < prog.monomorphs.size()) {
        if (!mod.exprInfo.contains(key)) {
            ResolvedExprInfo mc;
            mc.type = cp.type;
            for (TypeId mt : cp.multiTypes) mc.multiTypes.push_back(mt);
            mc.resolvedSym = cp.resolvedSym;
            mc.monomorphId = cp.monomorphId;
            mc.indexMode = cp.indexMode;
            mc.borrowSlot = cp.borrowSlot;
            mc.isLValue = cp.isLValue;
            mc.staticIsaKnown = cp.staticIsaKnown;
            mc.staticIsaResult = cp.staticIsaResult;
            mc.unpackedArgMask = cp.unpackedArgMask;
            mc.constVal = cloneConstVal(cp.constVal, alloc);
            mod.exprInfo.put(key, keel::move(mc));
        }
        prog.monomorphs[activeMonomorphId].exprInfo.put(key, keel::move(cp));
        return;
    }
    mod.exprInfo.put(key, keel::move(cp));
}

const ResolvedExprInfo *ResolverCtx::findActiveExpr(ModuleId modId, const Expr *e) const noexcept
{
    if (!e) return nullptr;
    if (activeMonomorphId != kInvalidId && activeMonomorphId < prog.monomorphs.size()) {
        if (const ResolvedExprInfo *mi = prog.monomorphs[activeMonomorphId].findExpr(e))
            return mi;
    }
    if (modId < prog.modules.size()) return prog.modules[modId].findExpr(e);
    return nullptr;
}

keel::String ResolverCtx::normalizeRelPath(keel::StringRef baseDir, keel::StringRef rel) const
{
    if (rel.size() >= 2u && rel[1] == ':') return normalizeSlashesAndDots(rel);
    if (!rel.empty() && (rel[0] == '/' || rel[0] == '\\')) return normalizeSlashesAndDots(rel);
    if (baseDir.empty() || baseDir == ".") return normalizeSlashesAndDots(rel);
    keel::String joined = keel::String::from(baseDir);
    if (joined.back() != '/' && joined.back() != '\\') joined.push_back('/');
    joined.append(rel);
    return normalizeSlashesAndDots(joined.as_ref());
}

bool ResolverCtx::readVirtualOrFs(keel::StringRef path, keel::String &outSrc) const
{
    const keel::String norm = normalizeSlashesAndDots(path);
    if (opts.virtualFiles) {
        if (const keel::String *vs = opts.virtualFiles->find(norm.as_ref())) {
            outSrc = vs->clone(alloc);
            return true;
        }
        if (const keel::String *vs = opts.virtualFiles->find(path)) {
            outSrc = vs->clone(alloc);
            return true;
        }
    }
    const sys::FsContext *fs = opts.fs;
    if (fs) {
        const auto rp = fs->resolvePath(norm.as_ref());
        if (rp.fs && rp.fs->exists(rp.path.as_ref())) {
            try {
                outSrc = rp.fs->readFile(rp.path.as_ref());
                return true;
            } catch (...) {
                return false;
            }
        }
    }
    return false;
}

bool ResolverCtx::resolveImportFile(keel::StringRef baseDir, keel::StringRef rawPath,
                                      keel::String &outCanon, keel::String &outSrc,
                                      bool &outIsMFile) const
{
    outIsMFile = false;
    const keel::String base = normalizeRelPath(baseDir, rawPath);
    const keel::StringRef ext = keel::path_extension(base.as_ref());
    if (ext == ".nk" || ext == ".m") {
        if (readVirtualOrFs(base.as_ref(), outSrc)) {
            outCanon = base.clone();
            outIsMFile = (ext == ".m");
            return true;
        }
        return false;
    }
    const keel::String cNk = keel::format("{}.nk", base);
    if (readVirtualOrFs(cNk.as_ref(), outSrc)) {
        outCanon = cNk.clone();
        return true;
    }
    const keel::String cMod = keel::format("{}/mod.nk", base);
    if (readVirtualOrFs(cMod.as_ref(), outSrc)) {
        outCanon = cMod.clone();
        return true;
    }
    const keel::String cM = keel::format("{}.m", base);
    if (readVirtualOrFs(cM.as_ref(), outSrc)) {
        outCanon = cM.clone();
        outIsMFile = true;
        return true;
    }
    return false;
}

ModuleId ResolverCtx::loadStdModule(keel::StringRef name, const Span & /*sp*/)
{
    const keel::String key = keel::format("std:{}", name);
    if (const ModuleId *ex = loadedModules.get(key.as_ref()))
        return *ex;
    const ModuleId id = keel::as<ModuleId>(prog.modules.size());
    ResolvedModule m;
    m.id = id;
    m.kind = ModuleKind::StdBuiltin;
    m.canonicalPath = keel::String::from(name, alloc);
    prog.modules.push_back(keel::move(m));
    loadedModules.put(key.clone(), id);
    moduleLoadState.put(key.clone(), keel::u8{2});
    if (opts.nativeModules) {
        if (const NativeModuleDef *nmDef = opts.nativeModules->get(name)) {
            registerNativeModuleStructs(id, *nmDef);
            for (const auto &ot : nmDef->opaqueTypes) {
                Symbol sym;
                sym.id = keel::as<SymbolId>(prog.modules[id].symbols.size());
                sym.kind = SymbolKind::StructType;
                sym.isPub = true;
                sym.isPure = true;
                sym.name = ot.name.clone(alloc);
                sym.type = prog.types.makeExtHandle(keel::format("{}.{}", name, ot.name));
                prog.modules[id].allTopSymbols.put(sym.name.clone(alloc), sym.id);
                prog.modules[id].exports.put(sym.name.clone(alloc), sym.id);
                prog.modules[id].symbols.push_back(keel::move(sym));
            }
        }
    }
    return id;
}

ModuleId ResolverCtx::loadMFileModule(keel::StringRef canonPath, keel::StringRef src)
{
    if (const ModuleId *ex = loadedModules.get(canonPath))
        return *ex;
    const ModuleId id = keel::as<ModuleId>(prog.modules.size());
    ResolvedModule m;
    m.id = id;
    m.source = keel::String::from(src, alloc);
    m.canonicalPath = keel::String::from(canonPath, alloc);
    const keel::StringRef stem = keel::path_stem(canonPath);
    extractMFileSig(src, stem, m.mfileSig, opts.foreignInspector, opts.foreignInspectorCtx);
    m.kind = m.mfileSig.isClassDef ? ModuleKind::MFileClass : ModuleKind::MFileFunction;
    prog.modules.push_back(keel::move(m));
    loadedModules.put(keel::String::from(canonPath), id);
    moduleLoadState.put(keel::String::from(canonPath), keel::u8{2});
    return id;
}

ModuleId ResolverCtx::loadFileModule(keel::StringRef canonPath, keel::StringRef src, bool isEntry)
{
    const keel::String norm = normalizeSlashesAndDots(canonPath);
    if (const keel::u8 *st = moduleLoadState.get(norm.as_ref())) {
        if (*st == 1u) {
            keel::String chain;
            for (const auto &s : importStack) {
                if (!chain.empty()) chain.append(" -> ");
                chain.append(s.as_ref());
            }
            if (!chain.empty()) chain.append(" -> ");
            chain.append(norm.as_ref());
            emitError({}, "nk:resolve:import_cycle",
                      keel::format("Circular module import detected: {}", chain).as_ref());
            return kInvalidId;
        }
        if (const ModuleId *ex = loadedModules.get(norm.as_ref()))
            return *ex;
    }

    moduleLoadState.put(norm.clone(), keel::u8{1});
    importStack.push_back(norm.clone());

    const ModuleId id = keel::as<ModuleId>(prog.modules.size());
    ResolvedModule m;
    m.id = id;
    m.kind = ModuleKind::Source;
    m.canonicalPath = norm.clone(alloc);
    m.source = keel::String::from(src, alloc);
    m.parse = parseModule(m.source.as_ref(), alloc);
    for (const auto &d : m.parse.diagnostics) {
        prog.diagnostics.push_back({d.severity, d.code.clone(alloc), d.message.clone(alloc),
                                    d.line, d.col, d.offset, d.length});
    }
    prog.modules.push_back(keel::move(m));
    loadedModules.put(norm.clone(), id);

    // First load all top-level use("...") dependencies (DAG order).
    const keel::usize itemCount = prog.modules[id].parse.module.items.size();
    for (keel::usize i = 0; i < itemCount; ++i) {
        const Stmt *it = prog.modules[id].parse.module.items[i].get();
        if (!it || it->kind != StmtKind::Use) continue;
        const ModuleId depId = loadImport(id, it->usePath.as_ref(), it->span);
        if (depId == kInvalidId) continue;
        // Record import symbol right away (Phase 1A may also inspect it).
        keel::String symName = it->name.clone(alloc);
        Symbol sym;
        sym.id = keel::as<SymbolId>(prog.modules[id].symbols.size());
        sym.kind = SymbolKind::ModuleImport;
        sym.isPub = it->isPub;
        sym.name = symName.clone(alloc);
        sym.span = it->span;
        sym.targetModuleId = depId;
        sym.declStmtIdx = keel::as<keel::u32>(i);
        sym.type = prog.types.makeModuleNs(depId);
        // Resolve optional member projection: foo = use("./mod").foo;
        if (!it->useMemberPath.empty()) {
            const ResolvedModule &dep = prog.modules[depId];
            const keel::StringRef mem0 = it->useMemberPath[0].as_ref();
            if (dep.kind == ModuleKind::StdBuiltin) {
                if (isStdModuleType(dep.canonicalPath.as_ref(), mem0)) {
                    sym.kind = SymbolKind::StructType;
                    sym.type = prog.types.makeExtHandle(keel::format("{}.{}", dep.canonicalPath, mem0));
                } else if (const auto *fn = findStdModuleFn(dep.canonicalPath.as_ref(), mem0)) {
                    sym.kind = SymbolKind::BuiltinFn;
                    sym.isPure = fn->isPure;
                    sym.type = prog.types.makeFn({}, {}, true);
                    sym.name = symName.clone(alloc);
                    sym.constVal.strVal = keel::format("{}.{}", dep.canonicalPath, mem0);
                } else if (const auto *cs = findStdModuleConst(dep.canonicalPath.as_ref(), mem0)) {
                    sym.kind = SymbolKind::ModuleConst;
                    sym.isPure = true;
                    sym.type = (cs->type != kTypeInvalid) ? cs->type
                                                            : prog.types.makeExtHandle("ffi.Ptr");
                } else if (const NativeModuleDef *nm = opts.nativeModules ? opts.nativeModules->get(dep.canonicalPath.as_ref()) : nullptr) {
                    if (const NativeOpaqueTypeDef *ot = nm->findOpaqueType(mem0)) {
                        sym.kind = SymbolKind::StructType;
                        sym.isPure = true;
                        sym.type = prog.types.makeExtHandle(keel::format("{}.{}", dep.canonicalPath, mem0));
                    } else if (const NativeFnDef *nf = nm->findFn(mem0)) {
                        sym.kind = SymbolKind::BuiltinFn;
                        sym.isPure = nf->isPure;
                        keel::Array<SemFnParam> fps;
                        for (const auto &p : nf->params) {
                            SemFnParam fp;
                            fp.name = p.name.clone(alloc);
                            fp.type = parseAndResolveTypeText(id, p.typeText.as_ref());
                            fps.push_back(keel::move(fp));
                        }
                        keel::SmallArray<TypeId, 2> rts;
                        rts.push_back(parseAndResolveTypeText(id, nf->returnTypeText.as_ref()));
                        sym.type = prog.types.makeFn(fps.as_ref(), rts.as_ref(), false);
                        sym.constVal.strVal = keel::format("{}.{}", dep.canonicalPath, mem0);
                    } else if (const SymbolId *es = dep.exports.get(mem0)) {
                        const Symbol &srcSym = dep.symbols[*es];
                        sym.kind = srcSym.kind;
                        sym.type = srcSym.type;
                        sym.isPure = srcSym.isPure;
                    } else {
                        emitError(it->span, "nk:resolve:unknown_member",
                                  keel::format("Module '{}' has no exported member '{}'",
                                               dep.canonicalPath, mem0).as_ref());
                    }
                } else if (ExternalFnSig extSig;
                           opts.externalInspector
                           && opts.externalInspector(ExternalQueryKind::FunctionSig,
                                                     dep.canonicalPath.as_ref(), mem0,
                                                     extSig, opts.externalInspectorCtx)) {
                    sym.kind = SymbolKind::BuiltinFn;
                    sym.isPure = false;
                    sym.type = prog.types.makeFn({}, {}, true);
                    sym.constVal.strVal = keel::format("{}.{}", dep.canonicalPath, mem0);
                } else {
                    emitError(it->span, "nk:resolve:unknown_member",
                              keel::format("Module '{}' has no exported member '{}'",
                                           dep.canonicalPath, mem0).as_ref());
                }
            } else if (dep.kind == ModuleKind::Source) {
                if (const SymbolId *es = dep.exports.get(mem0)) {
                    const Symbol &srcSym = dep.symbols[*es];
                    sym.kind = srcSym.kind;
                    sym.type = srcSym.type;
                    sym.isPure = srcSym.isPure;
                    sym.targetModuleId = srcSym.targetModuleId;
                    sym.constVal.kind = srcSym.constVal.kind;
                    sym.constVal.i64Val = srcSym.constVal.i64Val;
                    sym.constVal.u64Bits = srcSym.constVal.u64Bits;
                    sym.constVal.f64Real = srcSym.constVal.f64Real;
                    sym.constVal.f64Imag = srcSym.constVal.f64Imag;
                    sym.constVal.boolVal = srcSym.constVal.boolVal;
                    sym.constVal.strVal = srcSym.constVal.strVal.clone(alloc);
                    sym.constVal.enumType = srcSym.constVal.enumType;
                    sym.constVal.isAdaptableInt = srcSym.constVal.isAdaptableInt;
                    sym.constVal.isAdaptableFloat = srcSym.constVal.isAdaptableFloat;
                    sym.constVal.isAdaptableComplex = srcSym.constVal.isAdaptableComplex;
                } else if (dep.allTopSymbols.contains(mem0) && !opts.allowInternalModuleAccess) {
                    emitError(it->span, "nk:resolve:private_symbol",
                              keel::format("Member '{}' of module '{}' is private; add 'pub' in target module",
                                           mem0, dep.canonicalPath).as_ref());
                } else {
                    emitError(it->span, "nk:resolve:unknown_member",
                              keel::format("Module '{}' has no exported member '{}'",
                                           dep.canonicalPath, mem0).as_ref());
                }
            }
        }
        prog.modules[id].allTopSymbols.put(sym.name.clone(alloc), sym.id);
        if (sym.isPub) prog.modules[id].exports.put(sym.name.clone(alloc), sym.id);
        prog.modules[id].symbols.push_back(keel::move(sym));
    }

    resolveModuleDecls(id);
    if (isEntry || opts.isEntryScript || true) {
        // Resolve bodies of all modules in the DAG so semantic errors and monomorphs are complete.
        resolveModuleBodies(id);
    }
    instantiatePendingMonomorphs();
    checkUnusedSymbols(id);

    importStack.pop_back();
    moduleLoadState.put(norm.clone(), keel::u8{2});
    return id;
}

ModuleId ResolverCtx::loadImport(ModuleId fromModId, keel::StringRef rawPath, const Span &sp)
{
    const bool isRel = rawPath.starts_with("./") || rawPath.starts_with("../")
        || rawPath.starts_with(".\\") || rawPath.starts_with("..\\");
    ExternalFnSig extSig;
    if (!isRel && (isStdModuleName(rawPath)
                   || (opts.nativeModules && opts.nativeModules->contains(rawPath))
                   || (opts.externalInspector
                       && opts.externalInspector(ExternalQueryKind::ModuleExists, rawPath, {},
                                                 extSig, opts.externalInspectorCtx)))) {
        return loadStdModule(rawPath, sp);
    }
    const keel::StringRef fromPath = prog.modules[fromModId].canonicalPath.as_ref();
    const keel::StringRef baseDir = keel::path_dirname(fromPath);
    keel::String canon, src;
    bool isM = false;
    if (resolveImportFile(baseDir, rawPath, canon, src, isM)) {
        if (isM) return loadMFileModule(canon.as_ref(), src.as_ref());
        return loadFileModule(canon.as_ref(), src.as_ref(), false);
    }
    if (!isRel) {
        for (const auto &pkgDir : opts.packageSearchPaths) {
            if (pkgDir.empty()) continue;
            if (resolveImportFile(pkgDir.as_ref(), rawPath, canon, src, isM)) {
                if (isM) return loadMFileModule(canon.as_ref(), src.as_ref());
                return loadFileModule(canon.as_ref(), src.as_ref(), false);
            }
        }
    }
    emitError(sp, "nk:resolve:module_not_found",
              keel::format("Cannot find module '{}'", rawPath).as_ref());
    return kInvalidId;
}

ResolvedProgram resolveSource(keel::StringRef source, const ResolveOptions &opts,
                                  keel::Allocator *alloc)
{
    ResolvedProgram prog;
    ResolverCtx ctx(prog, opts, alloc);
    const keel::StringRef entryPath = opts.entryVirtualPath.empty()
        ? keel::StringRef("<main>.nk")
        : opts.entryVirtualPath.as_ref();
    prog.entryModuleId = ctx.loadFileModule(entryPath, source, true);
    return prog;
}

ResolvedProgram resolveFile(keel::StringRef entryPath, const ResolveOptions &opts,
                                keel::Allocator *alloc)
{
    ResolvedProgram prog;
    ResolverCtx ctx(prog, opts, alloc);
    keel::String src;
    if (!ctx.readVirtualOrFs(entryPath, src)) {
        ctx.emitError({}, "nk:resolve:module_not_found",
                      keel::format("Cannot open entry file '{}'", entryPath).as_ref());
        return prog;
    }
    prog.entryModuleId = ctx.loadFileModule(entryPath, src.as_ref(), true);
    return prog;
}

} // namespace numkit::nk_lang
