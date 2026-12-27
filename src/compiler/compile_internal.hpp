// src/compiler/compile_internal.hpp
// Internal state shared across .nk bytecode compiler translation units.
#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/hash.h>
#include <keel/hash_map.h>
#include <keel/string.h>
#include "compiler/bytecode.hpp"
#include "frontend/builtin_sigs.hpp"
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

[[nodiscard]] inline keel::u64 methodKey(TypeId structTy, keel::StringRef name) noexcept
{
    return (keel::as<keel::u64>(structTy) << 32) | (keel::fnv1a64_chars(name.data(), name.size()) & 0xFFFFFFFFULL);
}

struct LocalSlot
{
    keel::String name;
    keel::u16 reg = 0u;
    TypeId type = kTypeAny;
    bool isRef = false;
    bool isRecFnSlot = false;
    keel::u32 scopeDepth = 0u;
    keel::usize debugIdx = 0u;
};

struct LoopCtx
{
    keel::u32 outerScopeDepth = 0u;
    keel::u32 iterScopeDepth = 0u;
    keel::u32 outerBorrowDepth = 0u;
    keel::u32 iterBorrowDepth = 0u;
    keel::u32 continuePc = 0u;
    keel::Array<keel::u32> breakPatches;
    keel::Array<keel::u32> continuePatches;
};

struct CaptureBinding
{
    keel::String name;
    keel::u16 outerReg = 0u;
    bool isRecSlot = false;
    bool isBorrowRef = false;
    bool snapshotRefValue = false;
};

struct ChunkBuildState
{
    Chunk *chunk = nullptr;
    keel::u32 chunkId = 0u;
    ModuleId modId = 0u;
    TypeId ownerStructTy = kTypeInvalid;
    const MonomorphInst *activeMono = nullptr;
    keel::u16 nextReg = 0u;
    keel::u32 scopeDepth = 0u;
    keel::u32 borrowDepth = 0u;
    keel::u32 curLine = 0u;
    keel::u32 curCol = 0u;
    bool nextStmtBoundary = false;
    bool isTrailingBlock = false;
    keel::Array<LocalSlot> locals;
    keel::Array<LoopCtx> loops;
    keel::Array<keel::u32> scopeBorrowMarks;
    keel::Array<keel::u32> scopeDeferMarks;
    keel::Array<keel::Pair<keel::u16, keel::u16>> endStack; // (baseReg, axis1Based)
    keel::HashMap<keel::String, keel::u16> captureIndexMap;
    keel::Array<CaptureBinding> parentCaptures;
    ChunkBuildState *parent = nullptr;

    [[nodiscard]] keel::u16 allocReg()
    {
        if (nextReg >= 65500u)
            throw Error("Too many registers in .nk function", keel::as<keel::i32>(curLine),
                        keel::as<keel::i32>(curCol), "", "", "nk:reg_overflow");
        const keel::u16 r = nextReg++;
        if (nextReg > chunk->numRegs) chunk->numRegs = nextReg;
        return r;
    }

    keel::u32 emit(Op op, keel::u16 a = 0u, keel::u16 b = 0u, keel::u16 c = 0u, keel::u32 imm = 0u)
    {
        const keel::u32 pc = keel::as<keel::u32>(chunk->code.size());
        chunk->code.push_back(Ins{op, 0u, a, b, c, imm});
        chunk->sourceMap.push_back(SourceLoc{curLine, curCol});
        chunk->isStmtBoundary.push_back(nextStmtBoundary ? keel::u8{1} : keel::u8{0});
        nextStmtBoundary = false;
        return pc;
    }

    keel::u32 emitFlags(Op op, keel::u8 flags, keel::u16 a = 0u, keel::u16 b = 0u, keel::u16 c = 0u, keel::u32 imm = 0u)
    {
        const keel::u32 pc = emit(op, a, b, c, imm);
        chunk->code[pc].flags = flags;
        return pc;
    }

    void patchJump(keel::u32 pc, keel::u32 targetPc) noexcept { chunk->code[pc].imm = targetPc; }
    [[nodiscard]] keel::u32 curPc() const noexcept { return keel::as<keel::u32>(chunk->code.size()); }

    keel::u32 addConst(const Value &v)
    {
        const keel::u32 idx = keel::as<keel::u32>(chunk->consts.size());
        chunk->consts.push_back(v);
        return idx;
    }

    void setSpan(const Span &sp, bool stmtBoundary = false) noexcept
    {
        if (sp.line > 0u) { curLine = sp.line; curCol = sp.col; }
        if (stmtBoundary) nextStmtBoundary = true;
    }

    [[nodiscard]] LocalSlot *findLocal(keel::StringRef nm) noexcept
    {
        for (keel::usize i = locals.size(); i > 0u; --i) {
            if (locals[i - 1u].name.as_ref() == nm) return &locals[i - 1u];
        }
        return nullptr;
    }

    keel::u16 bindLocal(keel::StringRef nm, TypeId ty, bool isRef = false, bool isRecFn = false,
                        keel::u16 existingReg = 0xFFFFu)
    {
        const keel::u16 r = (existingReg != 0xFFFFu) ? existingReg : allocReg();
        const keel::usize dbgIdx = chunk->debugLocals.size();
        chunk->debugLocals.push_back(DebugLocalInfo{keel::String::from(nm), r, curPc(), 0xFFFFFFFFu});
        locals.push_back(LocalSlot{keel::String::from(nm), r, ty, isRef, isRecFn, scopeDepth, dbgIdx});
        return r;
    }

    void pushScope()
    {
        ++scopeDepth;
        scopeBorrowMarks.push_back(borrowDepth);
        scopeDeferMarks.push_back(0u);
    }

    void popScopeMetadataOnly()
    {
        while (!locals.empty() && locals.back().scopeDepth == scopeDepth) {
            chunk->debugLocals[locals.back().debugIdx].endPc = curPc();
            locals.pop_back();
        }
        if (!scopeBorrowMarks.empty()) scopeBorrowMarks.pop_back();
        if (!scopeDeferMarks.empty()) scopeDeferMarks.pop_back();
        if (scopeDepth > 0u) --scopeDepth;
    }
};

struct CompileCtx
{
    const ResolvedProgram &resolved;
    CompiledProgram &out;
    keel::Allocator *alloc = nullptr;

    CompileCtx(const ResolvedProgram &r, CompiledProgram &o, keel::Allocator *a)
        : resolved(r), out(o), alloc(a ? a : keel::default_allocator())
    {}

    [[nodiscard]] const ResolvedExprInfo *exprInfo(const ChunkBuildState &st, const Expr *e) const noexcept
    {
        if (!e) return nullptr;
        if (st.activeMono) {
            if (const ResolvedExprInfo *mi = st.activeMono->findExpr(e)) return mi;
        }
        return resolved.modules[st.modId].findExpr(e);
    }

    [[nodiscard]] TypeId exprType(const ChunkBuildState &st, const Expr *e) const noexcept
    {
        const ResolvedExprInfo *info = exprInfo(st, e);
        return info ? info->type : kTypeAny;
    }

    [[nodiscard]] const Symbol *findTopSymbol(ModuleId modId, keel::StringRef nm) const noexcept
    {
        const auto &m = resolved.modules[modId];
        if (const SymbolId *id = m.allTopSymbols.get(nm)) {
            if (*id < m.symbols.size()) return &m.symbols[*id];
        }
        return nullptr;
    }

    [[nodiscard]] TypeId lowerTypeAst(const ChunkBuildState &st, const Type *t);
    void emitCoerceIfNeeded(ChunkBuildState &st, keel::u16 reg, TypeId targetTy);
    [[nodiscard]] keel::u32 allocChunk(ModuleId modId, keel::StringRef name, keel::StringRef filePath);
    [[nodiscard]] keel::u32 compileFnBody(ModuleId modId, keel::StringRef name, const Expr *fnLit,
                                          TypeId ownerStructTy, bool takesSelf, bool takesSelfRef,
                                          const MonomorphInst *mono, ChunkBuildState *parent,
                                          keel::Array<CaptureBinding> *outCaptures,
                                          TypeId fnSemType = kTypeInvalid);
    void compileModulePrologue(ModuleId modId, ChunkBuildState &st, keel::ArrayRef<keel::u32> itemIndices);
    void compileBlock(ChunkBuildState &st, const Block &blk, bool needTrail, keel::u16 dstReg,
                      keel::u32 nRequested = 1u);
    void compileStmt(ChunkBuildState &st, const Stmt *s);
    void compileAssign(ChunkBuildState &st, const Stmt *s);
    void compileCompoundAssign(ChunkBuildState &st, const Stmt *s);
    void compileFor(ChunkBuildState &st, const Stmt *s);
    void compileMatch(ChunkBuildState &st, const Stmt *s, bool isExpr, keel::u16 dstReg, keel::u32 nReq);
    void compileDefer(ChunkBuildState &st, const Stmt *s);
    void compileLocalFnGroup(ChunkBuildState &st, const Block &blk, keel::usize startIdx, keel::usize endIdx);
    void compileExprInto(ChunkBuildState &st, const Expr *e, keel::u16 dstReg, keel::u32 nRequested = 1u);
    [[nodiscard]] keel::u16 compileExpr(ChunkBuildState &st, const Expr *e);
    void compileCallInto(ChunkBuildState &st, const Expr *e, const Block *trailingBlk,
                         keel::u16 dstReg, keel::u32 nRequested);
    void compileBorrowInto(ChunkBuildState &st, const Expr *lvalExpr, BorrowSlotKind slotKind,
                           keel::u16 outRefReg);
    void compileStructInitWithDefaults(ChunkBuildState &st, TypeId structTy,
                                       keel::ArrayRef<keel::String> argNames,
                                       keel::ArrayRef<keel::u16> argRegs,
                                       keel::u16 dstReg);
    void compileWriteLValue(ChunkBuildState &st, const Expr *lv, keel::u16 valReg,
                            const keel::Array<keel::u16> &frozenBaseIdxRegs, keel::usize &cursor);
    void freezeLValueSubexprs(ChunkBuildState &st, const Expr *lv, keel::Array<keel::u16> &frozen);
    void compileReadFrozenLValue(ChunkBuildState &st, const Expr *lv, keel::u16 dstReg,
                                 const keel::Array<keel::u16> &frozen, keel::usize &cursor);
    [[nodiscard]] keel::u16 resolveOrCaptureIdent(ChunkBuildState &st, keel::StringRef nm,
                                                  bool &outIsGlobal, ModuleId &outMod, keel::u32 &outSlot);
};

} // namespace numkit::nk_lang
