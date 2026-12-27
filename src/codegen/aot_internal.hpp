#pragma once
// src/codegen/aot_internal.hpp — Shared analysis plan & emit context for .nk AOT.

#include <numkit/nk_lang/codegen/aot.hpp>
#include <keel/array.h>
#include <keel/hash_map.h>
#include <keel/hash_set.h>
#include <keel/string.h>
#include <numkit/nk_lang/resolver.hpp>

namespace numkit::nk_lang::codegen {

using numkit::codegen::ForeignArgSpec;
using numkit::codegen::ForeignAotModuleResult;
using numkit::codegen::IAotLanguageBackend;
using numkit::codegen::LowerMode;
using numkit::codegen::findAotBackendByExtension;
namespace aot = numkit::codegen::aot;

struct AotFnMeta {
    keel::String cppName;
    TypeId fnType = kTypeInvalid;
    bool isStaticInternal = false, isReachable = false;
    keel::u64 constRefMask = 0ULL;
    const ResolvedModule *mod = nullptr;
    const Expr *fnLit = nullptr;
    const MonomorphInst *mono = nullptr;
    TypeId ownerStruct = kTypeInvalid;
    bool takesSelf = false, takesSelfRef = false;
};

struct AotStructMeta {
    TypeId typeId = kTypeInvalid;
    keel::String cppName;
    bool isTraceable = false, isJson = false, isBinPod = false, hasEq = false;
    keel::usize estBytes = 0u;
};

struct AotEnumMeta {
    TypeId typeId = kTypeInvalid;
    keel::String cppName, baseCpp;
};

struct MFileCallInfo {
    ModuleId modId = kInvalidId;
    keel::String nsName, cppEntryName;
    keel::Array<ForeignArgSpec> argSpecs;
    bool requiresSdk = false;
};

struct AotPlan {
    ResolvedProgram *prog = nullptr;
    AotOptions opts;
    bool requiresSdk = false, requiresUi = false;
    bool usesJson = false, usesBin = false, usesDsp = false, usesTask = false, usesFfi = false, hasUiRun = false;
    keel::Array<AotEnumMeta> enums;
    keel::Array<AotStructMeta> structs;
    keel::HashMap<TypeId, keel::usize> structIdx, enumIdx;
    keel::HashMap<TypeId, bool> typeTraceable;
    keel::Array<AotFnMeta> fns;
    keel::HashMap<keel::u64, keel::usize> fnByModName, methodByStructName;
    keel::HashMap<keel::u32, keel::usize> fnByMonoId;
    keel::HashSet<keel::u64> reachableGlobals;
    keel::Array<MFileCallInfo> mfiles;
    keel::HashSet<keel::String> multiRetSeen, staticFfiStems;
    mutable keel::HashSet<const Expr *> staticOpenCalls;
    mutable keel::HashMap<const Expr *, keel::String> staticBindSyms;
};

struct LocalBinding {
    keel::String name, cppName;
    TypeId type = kTypeAny;
    bool isRef = false, isBorrowedCol = false, isConstRef = false, isMutable = true;
    keel::u32 depth = 0u;
};

struct EndCtx {
    keel::String baseExpr;
    keel::usize axis0 = 0u, totalAxes = 1u;
};

struct EmitCtx {
    const AotPlan &plan;
    const ResolvedModule *mod = nullptr;
    const MonomorphInst *mono = nullptr;
    keel::String out, uiHostExpr, selfCpp, curRetStructName;
    keel::usize indent = 0u, loopDeferBase = 0u;
    keel::u32 tmpSeq = 0u, scopeDepth = 0u;
    keel::Array<LocalBinding> locals;
    keel::Array<keel::String> deferScopes;
    keel::Array<EndCtx> endStack;
    bool inDefer = false, inTrailingBlock = false, inEntryScript = false, hasUiHost = false;
    TypeId curStruct = kTypeInvalid;
    keel::Array<TypeId> curRetTypes;

    void line(keel::StringRef s);
    keel::String fresh(keel::StringRef prefix = "_t");
    keel::String cppType(TypeId id, bool stripRef = false) const;
    TypeId resolveTypeAst(const Type *t) const;
    keel::String wrapShapeCheck(keel::StringRef expr, TypeId targetTy);
    const ResolvedExprInfo *exprInfo(const Expr *e) const noexcept;
    const LocalBinding *findLocal(keel::StringRef name) const noexcept;
    TypeId effectiveType(const Expr *e) const noexcept;
    bool isMatType(TypeId id) const noexcept;
    bool isBoolMatType(TypeId id) const noexcept;
    keel::String sanitize(keel::StringRef raw) const;
    keel::String globalCpp(ModuleId modId, keel::StringRef name) const;
    keel::String multiRetStructName(keel::ArrayRef<TypeId> rets);
    EmitCtx forkSubCtx() const;
    void pushLocal(keel::StringRef nm, keel::StringRef cpp, TypeId ty, bool isRef = false, bool isBorrowedCol = false, bool isConstRef = false, bool isMutable = true, keel::u32 d = 0u);
};

[[nodiscard]] AotPlan analyzeProgram(ResolvedProgram &prog, const AotOptions &opts);
[[nodiscard]] bool blockHasDirectDefer(const Block &blk) noexcept;
[[nodiscard]] keel::String cppScalar(TypeId id) noexcept;
[[nodiscard]] keel::String sanitizeIdent(keel::StringRef s);
[[nodiscard]] keel::String escapeStr(keel::StringRef s);
[[nodiscard]] bool canTypeReachBoxOrFn(const TypePool &types, TypeId id, keel::HashSet<TypeId> &vis);
[[nodiscard]] keel::String moduleEmit(const AotPlan &plan, const AotOptions &opts, AotResult &res);
void emitAllTypes(EmitCtx &ctx);
void emitStructMethodsDecl(EmitCtx &ctx);
void emitFnBody(EmitCtx &ctx, const AotFnMeta &fm, bool emitBody);
void emitBlock(EmitCtx &ctx, const Block &blk, bool emitTrailingExpr = false, keel::StringRef trailingTarget = {});
void emitStmt(EmitCtx &ctx, const Stmt *st);
bool emitLocalBorrowDecl(EmitCtx &ctx, keel::StringRef vName, TypeId ty, const Expr *rhs);
[[nodiscard]] keel::String emitExpr(EmitCtx &ctx, const Expr *e, TypeId expected = kTypeInvalid);
[[nodiscard]] keel::String emitCallOrBroadcast(EmitCtx &ctx, const Expr *e);
[[nodiscard]] keel::String emitIndexExpr(EmitCtx &ctx, const Expr *e);
[[nodiscard]] keel::String emitStructInit(EmitCtx &ctx, TypeId structTy, keel::ArrayRef<CallArg> args);
[[nodiscard]] bool tryEmitFusedAssign(EmitCtx &ctx, keel::StringRef targetVar, TypeId targetTy, const Expr *rhs);
[[nodiscard]] bool tryEmitFusedReduction(EmitCtx &ctx, keel::StringRef fnName, const Expr *arg, keel::String &outExpr);
[[nodiscard]] bool tryEmitZeroAllocFor(EmitCtx &ctx, const Stmt *st);
[[nodiscard]] keel::String emitStdCall(EmitCtx &ctx, keel::StringRef stdMod, keel::StringRef member, const Expr *callExpr);
[[nodiscard]] keel::String emitBuiltinCall(EmitCtx &ctx, keel::StringRef name, const Expr *callExpr);
[[nodiscard]] bool emitUiCall(EmitCtx &ctx, keel::StringRef member, const Expr *callExpr, const Block *trailBlk, keel::String &outExpr);
[[nodiscard]] bool emitCanvasCall(EmitCtx &ctx, keel::StringRef cvExpr, keel::StringRef member, const Expr *callExpr, keel::String &outExpr);
[[nodiscard]] keel::String emitExtHandleCppType(const EmitCtx &ctx, const SemType &t);
[[nodiscard]] bool emitTaskOrFfiCall(EmitCtx &ctx, keel::StringRef modNm, keel::StringRef member, const Expr *callExpr, keel::String &outExpr);
[[nodiscard]] bool emitTaskOrFfiMethod(EmitCtx &ctx, const SemType &ownerSem, keel::StringRef base, keel::StringRef meth, const Expr *callExpr, keel::String &outExpr);
void emitStructTaskFfiHooks(EmitCtx &ctx, const SemStructInfo &si, const AotStructMeta &sm);
void prepareAndEmitStaticFfi(EmitCtx &ctx);
void emitDeferCleanupRange(EmitCtx &ctx, keel::usize fromIdx);
void loadFfiManifestLibs(keel::StringRef entryDir, keel::Array<keel::String> &outLibs);

} // namespace numkit::nk_lang::codegen
