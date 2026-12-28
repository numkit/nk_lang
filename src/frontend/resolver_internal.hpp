#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/hash.h>
#include <keel/hash_map.h>
#include <keel/small_array.h>
#include <keel/string.h>
#include <numkit/nk_lang/native_module.hpp>
#include <numkit/nk_lang/resolver.hpp>
#include "frontend/builtin_sigs.hpp"

namespace numkit::nk_lang {

inline constexpr keel::u64 kMaxExactF64Int = 9007199254740992ULL; // 2^53
inline constexpr keel::u64 kMaxExactF32Int = 16777216ULL;         // 2^24

[[nodiscard]] inline keel::u64 pairKey(keel::u32 a, keel::u32 b) noexcept
{
    return (keel::as<keel::u64>(a) << 32) | keel::as<keel::u64>(b);
}

[[nodiscard]] inline keel::u64 ptrKey(const void *p) noexcept
{
    return keel::as<keel::u64>(reinterpret_cast<keel::usize>(p));
}

[[nodiscard]] ConstVal cloneConstVal(const ConstVal &src, keel::Allocator *alloc = nullptr);
void copyDims(keel::SmallArray<ShapeDim, 4> &dst, keel::ArrayRef<ShapeDim> src);
[[nodiscard]] bool isTopLevelBorrowRootIdent(const Expr *e, keel::String &outName);

enum class AliasState : keel::u8 { Unresolved, Resolving, Resolved };

struct AliasInfo
{
    AliasState state = AliasState::Unresolved;
    TypeId resolvedType = kTypeInvalid;
    bool wasAssignOrAlias = false;
    bool isValueAlias = false;
    SymbolId valueSymId = kInvalidId;
    const Type *rhsAst = nullptr;
    const Stmt *declStmt = nullptr;
};

struct LocalBinding
{
    SymbolId symId = kInvalidId;
    keel::String name;
    SymbolKind kind = SymbolKind::LocalVar;
    TypeId baseType = kTypeInvalid;
    TypeId flowType = kTypeInvalid;
    bool isAssigned = false;
    bool isRead = false;
    bool isMutated = false;
    bool isImmutableRecFn = false;
    bool hasExplicitTypeAnn = false;
    bool isNarrowedFromOpt = false;
    bool isNarrowedFromAny = false;
    bool lostValueMutChecked = false;
    bool hasPendingValueMut = false;
    bool readSincePendingMut = false;
    keel::u32 scopeDepth = 0u;
    keel::u32 fnDepth = 0u;
    keel::u32 loopId = 0u;
    Span span;
    ConstVal constVal;
};

struct BorrowPath
{
    keel::String rootName;
    keel::SmallArray<keel::String, 3> fields;
    bool hasIndex = false;
    bool crossesBox = false;
    bool crossesNarrowedOpt = false;
    bool crossesStrMat = false;
    bool isMutable = false;
    bool isLocalBorrowVar = false;
    bool canPruneInSubblock = false;
    keel::String borrowVarName;
    keel::u32 borrowScopeDepth = 0u;
    keel::u32 borrowFnDepth = 0u;
    Span span;
};

struct FnContext
{
    keel::u32 fnDepth = 0u;
    bool isTrailingBlock = false;
    bool isModuleFn = false;
    bool isMethodByValueSelf = false;
    bool isInDefer = false;
    bool isInTaskWorker = false;
    bool hasExplicitReturn = false;
    bool sawReturn = false;
    bool returnArityKnown = false;
    keel::u32 returnArity = 0u;
    keel::u32 loopDepth = 0u;
    keel::u32 nextLoopId = 1u;
    keel::u32 endIndexDepth = 0u;
    TypeId endContainerType = kTypeInvalid;
    keel::Array<TypeId> expectedReturns;
    keel::Array<keel::String> typeParamNames;
    keel::Array<TypeId> typeParamIds;
    keel::Array<LocalBinding> locals;
    keel::Array<keel::usize> scopeMarks;
    keel::Array<BorrowPath> activeBorrows;
    keel::HashMap<keel::String, Span> deferLockedVars;
    keel::HashMap<keel::String, TypeId> narrowedFields;
    keel::HashMap<keel::String, Span> deadShadowCandidates;
    bool isNestedFn = false;
    bool isScriptMain = false;
    bool selfMutatedUnreturned = false;
    Span selfMutSpan;
    const Stmt *currentFnDecl = nullptr;
    keel::HashMap<keel::String, keel::u8> splitBoundLocals;
    keel::HashMap<keel::String, keel::u8> splitUsedExterns;
};

struct StructInfoTmp
{
    ModuleId modId = kInvalidId;
    keel::u32 stmtIdx = 0u;
    TypeId typeId = kTypeInvalid;
};

struct ResolverCtx
{
    ResolvedProgram &prog;
    const ResolveOptions &opts;
    keel::Allocator *alloc = nullptr;
    keel::HashMap<keel::String, ModuleId> loadedModules;
    keel::HashMap<keel::String, keel::u8> moduleLoadState;
    keel::Array<keel::String> importStack;
    keel::HashMap<keel::u64, AliasInfo> aliases;
    keel::HashMap<keel::u64, keel::u8> pureFnCache;
    keel::HashMap<keel::u64, keel::u8> mfileCallCache;
    keel::HashMap<keel::u64, keel::u8> mutTopVars;
    keel::HashMap<keel::u64, keel::u32> monomorphMap;
    keel::Array<keel::u32> currentTypeParamIds;
    keel::HashMap<keel::String, keel::u32> currentTypeParamMap;
    keel::u32 activeMonomorphId = kInvalidId;
    bool inUninstantiatedGeneric = false;
    keel::HashMap<keel::String, TypeId> concreteTypeParams;
    keel::HashMap<keel::String, ShapeDim> concreteDimParams;
    keel::HashMap<keel::String, keel::u8> usedAsValueDimParams;
    keel::u32 nextLoopCounter = 1u;

    ResolverCtx(ResolvedProgram &p, const ResolveOptions &o, keel::Allocator *a)
        : prog(p), opts(o), alloc(a ? a : keel::default_allocator())
    {}

    void emitDiag(DiagSeverity sev, const Span &sp, keel::StringRef code, keel::StringRef msg);
    void emitError(const Span &sp, keel::StringRef code, keel::StringRef msg)
    {
        emitDiag(DiagSeverity::Error, sp, code, msg);
    }
    void emitWarn(const Span &sp, keel::StringRef code, keel::StringRef msg)
    {
        emitDiag(opts.denyWarnings ? DiagSeverity::Error : DiagSeverity::Warning, sp, code, msg);
    }
    void recordExpr(ResolvedModule &mod, const Expr *e, const ResolvedExprInfo &info);
    [[nodiscard]] const ResolvedExprInfo *findActiveExpr(ModuleId modId, const Expr *e) const noexcept;

    // nk_resolver_modules.cpp
    [[nodiscard]] ModuleId loadStdModule(keel::StringRef name, const Span &sp);
    [[nodiscard]] ModuleId loadImport(ModuleId fromModId, keel::StringRef rawPath, const Span &sp);
    [[nodiscard]] ModuleId loadFileModule(keel::StringRef canonPath, keel::StringRef src, bool isEntry);
    [[nodiscard]] ModuleId loadMFileModule(keel::StringRef canonPath, keel::StringRef src);
    [[nodiscard]] bool readVirtualOrFs(keel::StringRef path, keel::String &outSrc) const;
    [[nodiscard]] bool resolveImportFile(keel::StringRef baseDir, keel::StringRef rawPath,
                                         keel::String &outCanon, keel::String &outSrc,
                                         bool &outIsMFile) const;
    [[nodiscard]] keel::String normalizeRelPath(keel::StringRef baseDir, keel::StringRef rel) const;

    // resolver_native.cpp
    [[nodiscard]] TypeId parseAndResolveTypeText(ModuleId modId, keel::StringRef typeText);
    void seedReplVars(ModuleId modId);
    void registerNativeModuleStructs(ModuleId modId, const NativeModuleDef &nmDef);
    [[nodiscard]] ResolvedExprInfo resolveNativeModuleCall(ModuleId modId, FnContext *fnCtx, const Expr *e,
                                                           ModuleId nativeModId, const NativeFnDef &nf,
                                                           keel::StringRef modName, keel::StringRef fnName,
                                                           bool hasTrailingBlock);
    [[nodiscard]] ResolvedExprInfo resolveNativeModuleOverloads(ModuleId modId, FnContext *fnCtx, const Expr *e,
                                                                ModuleId nativeModId,
                                                                keel::ArrayRef<const NativeFnDef *> cands,
                                                                keel::StringRef modName, keel::StringRef fnName,
                                                                bool hasTrailingBlock);
    [[nodiscard]] bool tryResolveNativeHandleMethod(ModuleId modId, FnContext *fnCtx, const Expr *e,
                                                    keel::StringRef handleTag, keel::StringRef member,
                                                    bool hasTrailingBlock, ResolvedExprInfo &outInfo);
    [[nodiscard]] bool tryResolveNativeModuleFn(ModuleId modId, FnContext *fnCtx, const Expr *e,
                                                ModuleId nativeModId, keel::StringRef modName,
                                                keel::StringRef fnName, bool hasTrailingBlock,
                                                ResolvedExprInfo &outInfo);

    // resolver_decls.cpp
    void resolveModuleDecls(ModuleId modId);
    [[nodiscard]] TypeId resolveTypeAst(ModuleId modId, const Type *tyAst, bool allowRef = true,
                                          bool allowDynamicRef = false, bool reportErrors = true);
    [[nodiscard]] TypeId expandAlias(ModuleId modId, SymbolId symId,
                                       keel::ArrayRef<TypeOrDim> args, const Span &sp);
    [[nodiscard]] bool evalCompileTimeConst(ModuleId modId, const Expr *e, ConstVal &out,
                                            bool reportErr = false);
    [[nodiscard]] bool checkPureInitExpr(ModuleId modId, const Expr *e, keel::u32 declIdx,
                                         bool reportErr);
    [[nodiscard]] bool isModuleFnPure(ModuleId modId, SymbolId symId);
    [[nodiscard]] bool doesFnCallMFile(ModuleId modId, SymbolId symId);
    [[nodiscard]] bool doesFnLitCallMFile(ModuleId modId, const Expr *fnLit);
    void checkPrivateInPublic(ModuleId modId);
    void checkStructValueCycles(ModuleId modId);
    [[nodiscard]] bool isShadowingTypeParam(keel::StringRef name) const noexcept;

    // nk_resolver_generics.cpp
    [[nodiscard]] bool unifyType(TypeId pattern, TypeId actual, keel::HashMap<keel::u32, TypeId> &typeSubst,
                                 keel::HashMap<keel::u32, ShapeDim> &dimSubst, const ConstVal *actualConst = nullptr);
    [[nodiscard]] TypeId substituteType(TypeId ty, const keel::HashMap<keel::u32, TypeId> &typeSubst,
                                          const keel::HashMap<keel::u32, ShapeDim> &dimSubst);
    [[nodiscard]] keel::u32 recordMonomorph(ModuleId modId, SymbolId symId, keel::ArrayRef<TypeId> targs,
                                            keel::ArrayRef<ShapeDim> dargs, TypeId concreteFnType);
    [[nodiscard]] keel::u32 recordMethodMonomorph(ModuleId modId, SymbolId structSymId, keel::u32 methodIdx,
                                                  TypeId ownerStructTy, keel::ArrayRef<TypeId> targs,
                                                  keel::ArrayRef<ShapeDim> dargs, TypeId concreteFnType);
    [[nodiscard]] TypeId instantiateStruct(ModuleId defModId, SymbolId structSymId, keel::ArrayRef<TypeOrDim> astArgs,
                                             ModuleId callerModId, const Span &sp, bool reportErrors);
    [[nodiscard]] TypeId instantiateStructResolved(ModuleId defModId, keel::u32 baseDefIdx,
                                                     keel::ArrayRef<TypeId> targs, keel::ArrayRef<ShapeDim> dargs);
    void instantiatePendingMonomorphs();
    [[nodiscard]] bool evalStaticIsa(TypeId valType, TypeId targetType, bool &outResult) const noexcept;

    // nk_resolver_expr.cpp
    [[nodiscard]] ResolvedExprInfo resolveExpr(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId expectedType = kTypeInvalid);
    [[nodiscard]] bool resolveAmbiguousExprList(ModuleId modId, FnContext *fnCtx, keel::Array<ExprPtr> &exprs, ExprListMeta &meta);
    [[nodiscard]] bool resolveAmbiguousCallRow(ModuleId modId, FnContext *fnCtx, CallArgRow &row);
    [[nodiscard]] ResolvedExprInfo resolveBinary(ModuleId modId, FnContext *fnCtx, Expr *e);
    [[nodiscard]] ResolvedExprInfo resolveUnary(ModuleId modId, FnContext *fnCtx, Expr *e);
    [[nodiscard]] ResolvedExprInfo resolveFieldAccess(ModuleId modId, FnContext *fnCtx, Expr *e);
    [[nodiscard]] ResolvedExprInfo resolveIndex(ModuleId modId, FnContext *fnCtx, Expr *e);
    [[nodiscard]] ResolvedExprInfo resolveMatLit(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId expectedType);
    [[nodiscard]] ResolvedExprInfo resolveStructLit(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId expectedType);
    [[nodiscard]] ResolvedExprInfo resolveFnLit(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId expectedType,
                                                  bool isLocalRecGroup = false, const keel::HashMap<keel::String, keel::u8> *recGroupNames = nullptr,
                                                  bool forceTaskWorker = false);
    [[nodiscard]] ResolvedExprInfo resolveIfExpr(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId expectedType);
    [[nodiscard]] ResolvedExprInfo resolveMatchExpr(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId expectedType);
    [[nodiscard]] ResolvedExprInfo resolveTryExpr(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId expectedType);
    [[nodiscard]] bool extractBorrowPath(const Expr *e, FnContext *fnCtx, BorrowPath &out) const;

    // nk_resolver_calls.cpp
    [[nodiscard]] ResolvedExprInfo resolveCall(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId expectedType, bool hasTrailingBlock = false);
    [[nodiscard]] ResolvedExprInfo resolveCallWithBlock(ModuleId modId, FnContext *fnCtx, Stmt *st);
    [[nodiscard]] ResolvedExprInfo resolveMatOrDictCtor(ModuleId modId, FnContext *fnCtx, Expr *e, bool isDict, TypeId targetType);
    [[nodiscard]] ResolvedExprInfo resolveBuiltinCall(ModuleId modId, FnContext *fnCtx, Expr *e, const BuiltinFnSpec *spec,
                                                        keel::StringRef modName, TypeId expectedType);
    [[nodiscard]] ResolvedExprInfo resolveStructCtor(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId structType);
    [[nodiscard]] ResolvedExprInfo resolveExternalModuleCall(ModuleId modId, FnContext *fnCtx, Expr *e, keel::StringRef modName, keel::StringRef fnName, const ExternalFnSig &sig, bool hasTrailingBlock);
    [[nodiscard]] ResolvedExprInfo resolveMFileCall(ModuleId modId, FnContext *fnCtx, Expr *e, ModuleId mModId, keel::StringRef fnName);
    [[nodiscard]] ResolvedExprInfo bindAndResolveFnCall(ModuleId modId, FnContext *fnCtx, Expr *e, TypeId calleeFnTy,
                                                          ModuleId declModId, SymbolId declSymId, keel::u32 methodIdx,
                                                          TypeId ownerStructTy, bool takesSelf, bool hasTrailingBlock);
    void validateCAbiFnType(TypeId fnTy, const Span &sp, keel::StringRef apiName);
    void checkFmtString(keel::StringRef fmtStr, const Span &sp, keel::ArrayRef<TypeId> argTypes);
    void resolveCompoundAssignStmt(ModuleId modId, FnContext &fnCtx, Stmt *st);
    void invalidateNarrowedFieldsForRoot(FnContext &fnCtx, keel::StringRef root, keel::StringRef fullPath = {}, bool isImpureCall = false);

    // nk_resolver_flow.cpp
    void resolveModuleBodies(ModuleId modId);
    [[nodiscard]] bool resolveBlock(ModuleId modId, FnContext &fnCtx, Block &blk, bool allowTrailing,
                                    TypeId expectedTrail, TypeId &outTrailType, bool &outDiverges);
    void resolveStmt(ModuleId modId, FnContext &fnCtx, Stmt *st, bool &outDiverges);
    void resolveAssignStmt(ModuleId modId, FnContext &fnCtx, Stmt *st);
    void resolveMatchExhaustiveness(ModuleId modId, TypeId scrutType, const keel::Array<MatchArm> &arms,
                                    bool isExpr, const Span &sp, bool &outCoversAll);
    [[nodiscard]] LocalBinding *findLocal(FnContext &fnCtx, keel::StringRef name) noexcept;
    [[nodiscard]] const LocalBinding *findLocal(const FnContext &fnCtx, keel::StringRef name) const noexcept;
    [[nodiscard]] Symbol *findTopSymbol(ModuleId modId, keel::StringRef name) noexcept;
    [[nodiscard]] Symbol *findExportSymbol(ModuleId modId, keel::StringRef name, const Span &sp, bool reportPrivate);
    void prescanSplitBinding(ModuleId modId, FnContext &fnCtx, const Expr *fnLit,
                             const keel::Array<keel::String> &outerNames, const keel::HashMap<keel::String, keel::u8> &recGroupNames);
    void checkDisjointBorrows(const keel::Array<BorrowPath> &paths, const Span &callSp);
    void checkBorrowConflictWithAccess(FnContext &fnCtx, const BorrowPath &access, bool isWrite, bool isRead);
    void checkUnusedSymbols(ModuleId modId);
};

// Semantic type conversion & lattice helpers (nk_sema_lattice.cpp)
[[nodiscard]] bool adaptConstLiteral(const ConstVal &cv, TypeId target, const TypePool &pool, keel::String &outErr);
[[nodiscard]] bool canImplicitlyConvert(const TypePool &pool, TypeId from, TypeId to, const ConstVal *fromConst = nullptr);
[[nodiscard]] TypeId commonNumericType(const TypePool &pool, TypeId a, TypeId b, const ConstVal *ca = nullptr, const ConstVal *cb = nullptr);
[[nodiscard]] TypeId joinTypes(TypePool &pool, TypeId a, TypeId b);
[[nodiscard]] bool broadcastDimsND(keel::ArrayRef<ShapeDim> a, keel::ArrayRef<ShapeDim> b, keel::SmallArray<ShapeDim, 4> &out, bool &outOuterWarn);
[[nodiscard]] bool joinShapes(keel::ArrayRef<ShapeDim> a, keel::ArrayRef<ShapeDim> b, keel::SmallArray<ShapeDim, 4> &out);
[[nodiscard]] bool isMat1D(const TypePool &pool, TypeId ty, bool &outDefinitelyND);
[[nodiscard]] bool intRangeOf(TypeId intTy, bool &isSigned, keel::i64 &sMin, keel::i64 &sMax, keel::u64 &uMax) noexcept;
[[nodiscard]] bool isPureBuiltinCall(keel::StringRef modName, keel::StringRef fnName) noexcept;
[[nodiscard]] bool blockUsesIdentFrom(const Block &blk, keel::usize startStmtIdx, keel::StringRef name) noexcept;
void collectBlockRootPaths(const Block &blk, const FnContext &fnCtx, keel::Array<BorrowPath> &out);

struct NarrowSnapshot
{
    keel::Array<keel::String> varNames;
    keel::Array<TypeId> varTypes;
    keel::Array<bool> varOpts;
    keel::Array<bool> varAnys;
    keel::Array<keel::String> fieldKeys;
    keel::Array<bool> fieldExisted;
    keel::Array<TypeId> fieldOldTypes;
};

[[nodiscard]] bool extractFieldPathKey(const Expr *e, keel::String &outKey, keel::String &outRoot);
void extractNarrowingFromCond(ResolverCtx &ctx, ModuleId modId, FnContext &fnCtx, const Expr *cond, bool negate, NarrowSnapshot &snap);
void applyMatchArmNarrowing(ResolverCtx &ctx, FnContext &fnCtx, const Expr *scrut, TypeId scrutType, const MatchArm &arm, NarrowSnapshot &snap);
void restoreNarrowings(ResolverCtx &ctx, FnContext &fnCtx, const NarrowSnapshot &snap);
void widenLoopMutatedMats(ResolverCtx &ctx, FnContext &fnCtx, const Block &blk, keel::usize nLoc);
void resolveLocalFnGroupHelper(ResolverCtx &ctx, ModuleId modId, FnContext &fnCtx, Stmt *const *stmts, keel::usize count, keel::u32 curDepth);

} // namespace numkit::nk_lang
