// src/codegen/aot_emit_task_ffi.cpp — Pure-keel AOT codegen for use("task") and use("ffi").

#include "aot_internal.hpp"

#include <keel/format.h>
#include <keel/fs.h>

namespace numkit::nk_lang::codegen {

namespace {

const Expr *tfArgNode(const Expr *call, keel::usize pos, keel::StringRef named = {}) {
    if (!call || call->argRows.empty()) return nullptr;
    const auto &args = call->argRows[0].args;
    if (!named.empty()) {
        for (const auto &a : args) if (a.name == named) return a.value.get();
    }
    keel::usize p = 0u;
    for (const auto &a : args) {
        if (a.name.empty()) {
            if (p == pos) return a.value.get();
            ++p;
        }
    }
    return nullptr;
}

keel::String tfArgExpr(EmitCtx &ctx, const Expr *call, keel::usize pos, keel::StringRef named = {}) {
    const Expr *n = tfArgNode(call, pos, named);
    return n ? emitExpr(ctx, n) : keel::String{};
}

keel::String emitRawFnSig(EmitCtx &ctx, TypeId fnTy) {
    const TypePool &types = ctx.plan.prog->types;
    const SemType &ft = types.get(fnTy);
    if (ft.kind != SemTypeKind::Fn) return keel::String::from("void()");
    keel::String ret = ft.returnTypes.empty() ? keel::String::from("void") : ctx.cppType(ft.returnTypes[0]);
    keel::String ps;
    for (keel::usize i = 0u; i < ft.fnParams.size(); ++i) {
        if (i > 0u) ps.append(", ");
        ps.append(ctx.cppType(ft.fnParams[i].type).as_ref());
    }
    return keel::format("{}({})", ret, ps);
}

} // namespace

keel::String emitExtHandleCppType(const EmitCtx &ctx, const SemType &t) {
    const keel::StringRef tag = t.handleTag.as_ref();
    if (tag == "task.Handle") {
        const keel::String inner = t.typeArgs.empty() ? keel::String::from("void") : ctx.cppType(t.typeArgs[0]);
        return keel::format("nk_rt::TaskHandle<{}>", inner);
    }
    if (tag == "task.Channel") {
        const keel::String inner = t.typeArgs.empty() ? keel::String::from("keel::f64") : ctx.cppType(t.typeArgs[0]);
        return keel::format("nk_rt::Channel<{}>", inner);
    }
    if (tag == "task.Mutex") {
        const keel::String inner = t.typeArgs.empty() ? keel::String::from("keel::f64") : ctx.cppType(t.typeArgs[0]);
        return keel::format("nk_rt::Mutex<{}>", inner);
    }
    if (tag == "ffi.Lib") return keel::String::from("nk_rt::FfiLib");
    if (tag == "ffi.Ptr") return keel::String::from("nk_rt::FfiPtr");
    if (tag == "ffi.CPtr") {
        const keel::String inner = t.typeArgs.empty() ? keel::String::from("keel::u8") : ctx.cppType(t.typeArgs[0]);
        return keel::format("nk_rt::CPtr<{}>", inner);
    }
    if (tag == "ffi.Callback" && !t.typeArgs.empty()) {
        return keel::format("nk_rt::FfiCallback<{}>", emitRawFnSig(const_cast<EmitCtx &>(ctx), t.typeArgs[0]));
    }
    return keel::String::from("keel::f64");
}

bool emitTaskOrFfiCall(EmitCtx &ctx, keel::StringRef modNm, keel::StringRef member,
                         const Expr *callExpr, keel::String &outExpr) {
    const auto *info = ctx.exprInfo(callExpr);
    if (modNm == "task") {
        if (member == "Channel") {
            TypeId elTy = kTypeF64;
            if (info && info->type < ctx.plan.prog->types.typeCount()) {
                const auto &ht = ctx.plan.prog->types.get(info->type);
                if (ht.kind == SemTypeKind::ExtHandle && !ht.typeArgs.empty()) elTy = ht.typeArgs[0];
            }
            const keel::String cap = tfArgExpr(ctx, callExpr, 0u, "capacity");
            outExpr = keel::format("nk_rt::Channel<{}>(keel::as<keel::i64>({}))", ctx.cppType(elTy),
                                   cap.empty() ? keel::StringRef("0") : cap.as_ref());
            return true;
        }
        if (member == "Mutex") {
            TypeId inTy = kTypeF64;
            if (info && info->type < ctx.plan.prog->types.typeCount()) {
                const auto &ht = ctx.plan.prog->types.get(info->type);
                if (ht.kind == SemTypeKind::ExtHandle && !ht.typeArgs.empty()) inTy = ht.typeArgs[0];
            }
            outExpr = keel::format("nk_rt::Mutex<{}>({})", ctx.cppType(inTy), tfArgExpr(ctx, callExpr, 0u, "initial"));
            return true;
        }
        if (member == "spawn") {
            outExpr = keel::format("nk_rt::taskSpawn({})", tfArgExpr(ctx, callExpr, 0u, "fn"));
            return true;
        }
        if (member == "parMap") {
            const keel::String w = tfArgExpr(ctx, callExpr, 2u, "workers");
            outExpr = keel::format("nk_rt::parMap({}, {}, keel::as<keel::i64>({}))",
                                   tfArgExpr(ctx, callExpr, 0u, "src"),
                                   tfArgExpr(ctx, callExpr, 1u, "fn"),
                                   w.empty() ? keel::StringRef("0") : w.as_ref());
            return true;
        }
        if (member == "every") {
            outExpr = keel::format("nk_rt::taskEvery(keel::as<keel::f64>({}), {})",
                                   tfArgExpr(ctx, callExpr, 0u, "intervalSec"),
                                   tfArgExpr(ctx, callExpr, 1u, "cb"));
            return true;
        }
        if (member == "sleep") {
            outExpr = keel::format("nk_rt::taskSleep(keel::as<keel::f64>({}))", tfArgExpr(ctx, callExpr, 0u, "seconds"));
            return true;
        }
        if (member == "isCancelled") { outExpr = keel::String::from("nk_rt::taskIsCancelled()"); return true; }
        if (member == "checkCancel") { outExpr = keel::String::from("nk_rt::taskCheckCancel()"); return true; }
    }
    if (modNm == "ffi") {
        if (member == "open") {
            if (ctx.plan.staticOpenCalls.contains(callExpr))
                outExpr = keel::format("nk_rt::FfiLib::openStatic({})", tfArgExpr(ctx, callExpr, 0u, "path"));
            else
                outExpr = keel::format("nk_rt::FfiLib::open({})", tfArgExpr(ctx, callExpr, 0u, "path"));
            return true;
        }
        if (member == "ptr") { outExpr = keel::format("nk_rt::ffiPtr({})", tfArgExpr(ctx, callExpr, 0u, "mat")); return true; }
        if (member == "mutPtr") {
            const Expr *a0 = tfArgNode(callExpr, 0u, "mat");
            if (a0 && a0->kind == ExprKind::Unary && a0->unaryOp == UnaryOp::Borrow)
                outExpr = keel::format("nk_rt::ffiMutPtr({})", emitExpr(ctx, a0->lhs.get()));
            else
                outExpr = keel::format("nk_rt::ffiMutPtr({})", tfArgExpr(ctx, callExpr, 0u, "mat"));
            return true;
        }
        if (member == "cstr") { outExpr = keel::format("nk_rt::ffiCStr({})", tfArgExpr(ctx, callExpr, 0u, "s")); return true; }
        if (member == "free") { outExpr = keel::format("nk_rt::ffiFree({})", tfArgExpr(ctx, callExpr, 0u, "p")); return true; }
        if (member == "callback") {
            TypeId fnTy = kTypeInvalid;
            if (info && info->type < ctx.plan.prog->types.typeCount()) {
                const auto &ht = ctx.plan.prog->types.get(info->type);
                if (ht.kind == SemTypeKind::ExtHandle && !ht.typeArgs.empty()) fnTy = ht.typeArgs[0];
            }
            outExpr = keel::format("nk_rt::FfiCallback<{}>({})", emitRawFnSig(ctx, fnTy), tfArgExpr(ctx, callExpr, 0u, "fn"));
            return true;
        }
    }
    return false;
}

bool emitTaskOrFfiMethod(EmitCtx &ctx, const SemType &ownerSem, keel::StringRef base,
                           keel::StringRef meth, const Expr *callExpr, keel::String &outExpr) {
    if (ownerSem.kind != SemTypeKind::ExtHandle) return false;
    const keel::StringRef tag = ownerSem.handleTag.as_ref();
    if (tag == "task.Handle") {
        if (meth == "join")   { outExpr = keel::format("{}.join()", base); return true; }
        if (meth == "cancel") { outExpr = keel::format("{}.cancel()", base); return true; }
        if (meth == "isDone") { outExpr = keel::format("{}.isDone()", base); return true; }
    }
    if (tag == "task.Channel") {
        if (meth == "send")        { outExpr = keel::format("{}.send({})", base, tfArgExpr(ctx, callExpr, 0u, "val")); return true; }
        if (meth == "trySend")     { outExpr = keel::format("{}.trySend({})", base, tfArgExpr(ctx, callExpr, 0u, "val")); return true; }
        if (meth == "sendTimeout") { outExpr = keel::format("{}.sendTimeout({}, keel::as<keel::f64>({}))", base, tfArgExpr(ctx, callExpr, 0u, "val"), tfArgExpr(ctx, callExpr, 1u, "seconds")); return true; }
        if (meth == "recv")        { outExpr = keel::format("{}.recv()", base); return true; }
        if (meth == "tryRecv")     { outExpr = keel::format("{}.tryRecv()", base); return true; }
        if (meth == "recvTimeout") { outExpr = keel::format("{}.recvTimeout(keel::as<keel::f64>({}))", base, tfArgExpr(ctx, callExpr, 0u, "seconds")); return true; }
        if (meth == "close")       { outExpr = keel::format("{}.close()", base); return true; }
        if (meth == "isClosed")    { outExpr = keel::format("{}.isClosed()", base); return true; }
    }
    if (tag == "task.Mutex" && meth == "withLock") {
        outExpr = keel::format("{}.withLock({})", base, tfArgExpr(ctx, callExpr, 0u, "cb"));
        return true;
    }
    if (tag == "ffi.Lib") {
        if (meth == "close") { outExpr = keel::format("{}.close()", base); return true; }
        if (meth == "bind") {
            const auto *info = ctx.exprInfo(callExpr);
            const TypeId fnTy = info ? info->type : kTypeInvalid;
            if (const keel::String *sym = ctx.plan.staticBindSyms.get(callExpr)) {
                outExpr = keel::format("{}.bindStatic<{}>({}, reinterpret_cast<void *>(&{}))",
                                       base, emitRawFnSig(ctx, fnTy), escapeStr(sym->as_ref()), *sym);
                return true;
            }
            outExpr = keel::format("{}.bind<{}>({})", base, emitRawFnSig(ctx, fnTy), tfArgExpr(ctx, callExpr, 0u, "symbol"));
            return true;
        }
    }
    if (tag == "ffi.Callback" && meth == "close") {
        outExpr = keel::format("{}.close()", base);
        return true;
    }
    return false;
}

static bool structNeedsCAbiWrapper(const TypePool &types, TypeId id, keel::HashSet<TypeId> &vis) noexcept {
    if (id == kTypeInvalid || id >= types.typeCount()) return false;
    const SemType &t = types.get(id);
    if (t.kind == SemTypeKind::Mat) return true;
    if (t.kind == SemTypeKind::Struct) {
        if (!vis.insert(id)) return false;
        for (const auto &f : types.structInfo(t.defIdx).fields)
            if (structNeedsCAbiWrapper(types, f.type, vis)) return true;
    }
    return false;
}

void emitStructTaskFfiHooks(EmitCtx &ctx, const SemStructInfo &si, const AotStructMeta &sm) {
    const TypePool &types = ctx.plan.prog->types;
    if (ctx.plan.usesTask && types.isSendable(sm.typeId)) {
        ctx.line(keel::format("{} nk_detach_send() const {{", sm.cppName));
        ++ctx.indent;
        ctx.line(keel::format("{} _d{{}};", sm.cppName));
        for (const auto &f : si.fields) {
            const keel::String fn = sanitizeIdent(f.name.as_ref());
            ctx.line(keel::format("_d.{} = nk_rt::detachForSend({});", fn, fn));
        }
        ctx.line("return _d;");
        --ctx.indent;
        ctx.line("}");
    }
    keel::HashSet<TypeId> vis;
    if (ctx.plan.usesFfi && types.isCAbiCompatible(sm.typeId) && structNeedsCAbiWrapper(types, sm.typeId, vis)) {
        ctx.line("struct nk_c_abi_type {");
        ++ctx.indent;
        for (const auto &f : si.fields) {
            const keel::String fn = sanitizeIdent(f.name.as_ref());
            const SemType &ft = types.get(f.type);
            if (ft.kind == SemTypeKind::Mat) {
                keel::usize cnt = 1u;
                for (const auto &dm : ft.dims) cnt *= keel::as<keel::usize>(dm.fixedVal);
                ctx.line(keel::format("nk_rt::FfiCType<{}> {}[{}u];", ctx.cppType(ft.elemType), fn, cnt));
            } else {
                ctx.line(keel::format("nk_rt::FfiCType<{}> {};", ctx.cppType(f.type), fn));
            }
        }
        --ctx.indent;
        ctx.line("};");
        ctx.line("nk_c_abi_type nk_to_cabi() const {");
        ++ctx.indent;
        ctx.line("nk_c_abi_type _c{};");
        for (const auto &f : si.fields) {
            const keel::String fn = sanitizeIdent(f.name.as_ref());
            const SemType &ft = types.get(f.type);
            if (ft.kind == SemTypeKind::Mat) {
                keel::usize cnt = 1u;
                for (const auto &dm : ft.dims) cnt *= keel::as<keel::usize>(dm.fixedVal);
                ctx.line(keel::format("for (keel::usize _i = 0u; _i < {}u; ++_i) _c.{}[_i] = nk_rt::FfiCAbiTrait<{}>::toC({}.raw()[_i]);",
                                      cnt, fn, ctx.cppType(ft.elemType), fn));
            } else {
                ctx.line(keel::format("_c.{} = nk_rt::FfiCAbiTrait<{}>::toC({});", fn, ctx.cppType(f.type), fn));
            }
        }
        ctx.line("return _c;");
        --ctx.indent;
        ctx.line("}");
        ctx.line(keel::format("static {} nk_from_cabi(const nk_c_abi_type &_c) {{", sm.cppName));
        ++ctx.indent;
        ctx.line(keel::format("{} _o{{}};", sm.cppName));
        for (const auto &f : si.fields) {
            const keel::String fn = sanitizeIdent(f.name.as_ref());
            const SemType &ft = types.get(f.type);
            if (ft.kind == SemTypeKind::Mat) {
                keel::usize cnt = 1u;
                for (const auto &dm : ft.dims) cnt *= keel::as<keel::usize>(dm.fixedVal);
                const keel::String elCpp = ctx.cppType(ft.elemType);
                ctx.line(keel::format("_o.{}.dims.clear();", fn));
                for (const auto &dm : ft.dims) ctx.line(keel::format("_o.{}.dims.push_back({}u);", fn, keel::as<keel::usize>(dm.fixedVal)));
                ctx.line(keel::format("_o.{}.explicitRank = {}u;", fn, keel::max<keel::usize>(2u, ft.dims.size())));
                ctx.line(keel::format("_o.{}.storage = keel::make_arc<rt::TensorStorage<{}>>();", fn, elCpp));
                ctx.line(keel::format("_o.{}.storage->data.reserve({}u);", fn, cnt));
                ctx.line(keel::format("for (keel::usize _i = 0u; _i < {}u; ++_i) _o.{}.storage->data.push_back(nk_rt::FfiCAbiTrait<{}>::fromC(_c.{}[_i]));",
                                      cnt, fn, elCpp, fn));
            } else {
                ctx.line(keel::format("_o.{} = nk_rt::FfiCAbiTrait<{}>::fromC(_c.{});", fn, ctx.cppType(f.type), fn));
            }
        }
        ctx.line("return _o;");
        --ctx.indent;
        ctx.line("}");
    }
}

void emitDeferCleanupRange(EmitCtx &ctx, keel::usize fromIdx) {
    for (keel::usize i = ctx.deferScopes.size(); i > fromIdx; --i) {
        ctx.line(keel::format("{}.runNormal();", ctx.deferScopes[i - 1u]));
    }
}

static keel::String normLibStem(keel::StringRef raw) {
    keel::StringRef base = keel::path_basename(raw);
    keel::String st = keel::String::from(keel::path_stem(base));
    if (st.as_ref().ends_with(".dll") || st.as_ref().ends_with(".so") || st.as_ref().ends_with(".dylib"))
        st = keel::String::from(keel::path_stem(st.as_ref()));
    if (st.as_ref().starts_with("lib")) st = keel::String::from(st.as_ref().substr(3u));
    return st;
}

static keel::String emitStaticCSig(EmitCtx &ctx, TypeId fnTy, keel::StringRef sym) {
    const TypePool &types = ctx.plan.prog->types;
    const SemType &ft = types.get(fnTy);
    if (ft.kind != SemTypeKind::Fn) return {};
    auto cTypeOf = [&](TypeId id) -> keel::String {
        const SemType &t = types.get(id);
        if (t.kind == SemTypeKind::Void) return keel::String::from("void");
        if (t.kind == SemTypeKind::ExtHandle) {
            if (t.handleTag == "ffi.Ptr") return keel::String::from("void *");
            if (t.handleTag == "ffi.CPtr" && !t.typeArgs.empty()) return keel::format("{} *", ctx.cppType(t.typeArgs[0]));
            if (t.handleTag == "ffi.Callback" && !t.typeArgs.empty()) return keel::format("nk_rt::FfiCType<nk_rt::FfiCallback<{}>>", emitRawFnSig(ctx, t.typeArgs[0]));
        }
        return keel::format("nk_rt::FfiCType<{}>", ctx.cppType(id));
    };
    const keel::String ret = ft.returnTypes.empty() ? keel::String::from("void") : cTypeOf(ft.returnTypes[0]);
    keel::String ps;
    for (keel::usize i = 0u; i < ft.fnParams.size(); ++i) {
        if (i > 0u) ps.append(", ");
        ps.append(cTypeOf(ft.fnParams[i].type).as_ref());
    }
    return keel::format("extern \"C\" {} {}({});", ret, sym, ps);
}

static void scanStaticFfiBlock(EmitCtx &ctx, const ResolvedModule &rm, const Block &blk,
                               keel::HashSet<keel::String> &staticVars, keel::HashSet<keel::String> &emittedSyms);

static void scanStaticFfiExpr(EmitCtx &ctx, const ResolvedModule &rm, const Expr *e,
                              keel::HashSet<keel::String> &staticVars, keel::HashSet<keel::String> &emittedSyms) {
    if (!e) return;
    if (e->kind == ExprKind::Call && e->lhs && e->lhs->kind == ExprKind::FieldAccess) {
        const keel::StringRef meth = e->lhs->strVal.as_ref();
        const Expr *recv = e->lhs->lhs.get();
        if (meth == "open" && recv && recv->kind == ExprKind::Ident) {
            const Expr *a0 = tfArgNode(e, 0u, "path");
            if (a0 && a0->kind == ExprKind::StringLit) {
                const keel::String st = normLibStem(a0->strVal.as_ref());
                if (ctx.plan.staticFfiStems.contains(st.as_ref())) ctx.plan.staticOpenCalls.insert(e);
            }
        } else if (meth == "bind" && recv) {
            const bool isStaticRecv = (recv->kind == ExprKind::Ident && staticVars.contains(recv->strVal.as_ref()))
                || ctx.plan.staticOpenCalls.contains(recv);
            const Expr *a0 = tfArgNode(e, 0u, "symbol");
            if (isStaticRecv && a0 && a0->kind == ExprKind::StringLit) {
                const keel::String sym = a0->strVal.clone();
                const auto *info = rm.findExpr(e);
                if (info && info->type != kTypeInvalid) {
                    ctx.plan.staticBindSyms.put(e, sym.clone());
                    if (emittedSyms.insert(sym.clone())) {
                        const keel::String decl = emitStaticCSig(ctx, info->type, sym.as_ref());
                        if (!decl.empty()) ctx.line(decl.as_ref());
                    }
                }
            }
        }
    }
    scanStaticFfiExpr(ctx, rm, e->lhs.get(), staticVars, emittedSyms);
    scanStaticFfiExpr(ctx, rm, e->mid.get(), staticVars, emittedSyms);
    scanStaticFfiExpr(ctx, rm, e->rhs.get(), staticVars, emittedSyms);
    for (const auto &row : e->argRows) for (const auto &a : row.args) scanStaticFfiExpr(ctx, rm, a.value.get(), staticVars, emittedSyms);
    for (const auto &sf : e->structFields) scanStaticFfiExpr(ctx, rm, sf.value.get(), staticVars, emittedSyms);
    for (const auto &ix : e->indices) scanStaticFfiExpr(ctx, rm, ix.get(), staticVars, emittedSyms);
    for (const auto &mr : e->matRows) for (const auto &el : mr.elems) scanStaticFfiExpr(ctx, rm, el.get(), staticVars, emittedSyms);
    for (const auto &br : e->ifBranches) { scanStaticFfiExpr(ctx, rm, br.cond.get(), staticVars, emittedSyms); scanStaticFfiBlock(ctx, rm, br.body, staticVars, emittedSyms); }
    scanStaticFfiBlock(ctx, rm, e->elseBody, staticVars, emittedSyms);
    for (const auto &a : e->matchArms) scanStaticFfiBlock(ctx, rm, a.body, staticVars, emittedSyms);
    scanStaticFfiBlock(ctx, rm, e->body, staticVars, emittedSyms);
}

static void scanStaticFfiStmt(EmitCtx &ctx, const ResolvedModule &rm, const Stmt *s,
                              keel::HashSet<keel::String> &staticVars, keel::HashSet<keel::String> &emittedSyms) {
    if (!s) return;
    scanStaticFfiExpr(ctx, rm, s->expr.get(), staticVars, emittedSyms);
    scanStaticFfiExpr(ctx, rm, s->iterExpr.get(), staticVars, emittedSyms);
    for (const auto &ex : s->exprs) scanStaticFfiExpr(ctx, rm, ex.get(), staticVars, emittedSyms);
    if (s->kind == StmtKind::Assign && s->targets.size() == 1u && s->exprs.size() == 1u
        && ctx.plan.staticOpenCalls.contains(s->exprs[0].get())) {
        const auto &t = s->targets[0];
        if (t.kind == AssignTargetKind::TypedVar) staticVars.insert(t.varName.clone());
        else if (t.kind == AssignTargetKind::LValue && t.lvalue && t.lvalue->kind == ExprKind::Ident)
            staticVars.insert(t.lvalue->strVal.clone());
    }
    if ((s->kind == StmtKind::VarDecl || s->kind == StmtKind::PubConst) && s->expr
        && ctx.plan.staticOpenCalls.contains(s->expr.get()))
        staticVars.insert(s->name.clone());
    for (const auto &br : s->ifBranches) { scanStaticFfiExpr(ctx, rm, br.cond.get(), staticVars, emittedSyms); scanStaticFfiBlock(ctx, rm, br.body, staticVars, emittedSyms); }
    for (const auto &a : s->matchArms) scanStaticFfiBlock(ctx, rm, a.body, staticVars, emittedSyms);
    for (const auto &md : s->structMethods) if (md.fnLit) scanStaticFfiBlock(ctx, rm, md.fnLit->body, staticVars, emittedSyms);
    scanStaticFfiBlock(ctx, rm, s->block, staticVars, emittedSyms);
    scanStaticFfiBlock(ctx, rm, s->elseBlock, staticVars, emittedSyms);
}

static void scanStaticFfiBlock(EmitCtx &ctx, const ResolvedModule &rm, const Block &blk,
                               keel::HashSet<keel::String> &staticVars, keel::HashSet<keel::String> &emittedSyms) {
    for (const auto &st : blk.stmts) scanStaticFfiStmt(ctx, rm, st.get(), staticVars, emittedSyms);
    scanStaticFfiExpr(ctx, rm, blk.trailingExpr.get(), staticVars, emittedSyms);
}

void prepareAndEmitStaticFfi(EmitCtx &ctx) {
    if (ctx.plan.staticFfiStems.empty() || !ctx.plan.prog) return;
    keel::HashSet<keel::String> emittedSyms;
    for (const auto &rm : ctx.plan.prog->modules) {
        if (rm.kind != ModuleKind::Source) continue;
        keel::HashSet<keel::String> staticVars;
        for (const auto &it : rm.parse.module.items) scanStaticFfiStmt(ctx, rm, it.get(), staticVars, emittedSyms);
    }
}

void loadFfiManifestLibs(keel::StringRef entryDir, keel::Array<keel::String> &outLibs) {
    if (entryDir.empty()) return;
    const keel::String tomlPath = keel::format("{}/numkit.toml", entryDir);
    auto txt = keel::fs_read_text(tomlPath.as_ref());
    if (!txt.is_ok()) return;
    bool inFfi = false;
    keel::Array<keel::String> libDirs;
    keel::Array<keel::String> libNames;
    libDirs.push_back(keel::String::from(entryDir));
    keel::usize pos = 0u;
    const keel::StringRef s = txt.value().as_ref();
    while (pos < s.size()) {
        const keel::usize nl = s.find('\n', pos);
        keel::StringRef line = (nl == keel::kInvalidIndex) ? s.substr(pos) : s.substr(pos, nl - pos);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line = line.substr(1u);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line = line.substr(0u, line.size() - 1u);
        if (line.starts_with("[")) { inFfi = (line == "[ffi]"); }
        else if (inFfi && (line.starts_with("libs") || line.starts_with("lib_dirs"))) {
            const bool isDirs = line.starts_with("lib_dirs");
            const keel::usize lb = line.find('[');
            const keel::usize rb = line.find(']');
            if (lb != keel::kInvalidIndex && rb != keel::kInvalidIndex && rb > lb) {
                keel::usize p = lb + 1u;
                while (p < rb) {
                    const keel::usize q1 = line.find('"', p);
                    if (q1 == keel::kInvalidIndex || q1 >= rb) break;
                    const keel::usize q2 = line.find('"', q1 + 1u);
                    if (q2 == keel::kInvalidIndex || q2 >= rb) break;
                    keel::String item = keel::String::from(line.substr(q1 + 1u, q2 - q1 - 1u));
                    if (isDirs) {
                        if (keel::path_is_absolute(item.as_ref())) libDirs.push_back(keel::move(item));
                        else libDirs.push_back(keel::path_join(entryDir, item.as_ref()));
                    } else {
                        libNames.push_back(keel::move(item));
                    }
                    p = q2 + 1u;
                }
            }
        }
        if (nl == keel::kInvalidIndex) break;
        pos = nl + 1u;
    }
    const keel::StringRef kExts[] = {"", ".lib", ".a", ".obj", ".o"};
    for (const auto &nm : libNames) {
        bool found = false;
        if (keel::fs_exists(nm.as_ref())) { outLibs.push_back(nm.clone()); found = true; }
        for (const auto &d : libDirs) {
            if (found) break;
            for (keel::StringRef ext : kExts) {
                const keel::String c1 = keel::format("{}/{}{}", d, nm, ext);
                if (keel::fs_exists(c1.as_ref())) { outLibs.push_back(c1.clone()); found = true; break; }
                const keel::String c2 = keel::format("{}/lib{}{}", d, nm, ext);
                if (keel::fs_exists(c2.as_ref())) { outLibs.push_back(c2.clone()); found = true; break; }
            }
        }
        if (!found) outLibs.push_back(nm.clone());
    }
}

} // namespace numkit::nk_lang::codegen
