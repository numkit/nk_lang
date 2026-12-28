// src/compiler/bytecode.hpp
// Register bytecode IR for the .nk language VM (shared by compiler, VM, and debugger).
#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/hash_map.h>
#include <keel/small_array.h>
#include <keel/string.h>
#include <numkit/nk_lang/resolver.hpp>
#include <numkit/value/value.hpp>

namespace numkit::nk_lang {

enum class Op : keel::u8 {
    Nop,
    LoadConst, LoadNone, LoadUnset, LoadBool, LoadI64Imm, Move, CloneValue,
    LoadGlobal, StoreGlobal, LoadCapture, InitRecCapture,
    CastScalar, CoerceImplicit, CheckMatType, IsaCheck, UnwrapOr, Bitcast,
    UnaryNeg, UnaryPos, UnaryNot, TransposeConj, TransposeNonConj,
    BinAdd, BinSub, BinMul, BinDiv, BinLeftDiv, ElemMul, ElemDiv, BinPow, ElemPow,
    CmpEq, CmpNe, CmpLt, CmpLe, CmpGt, CmpGe, ElemAnd, ElemOr,
    MakeRange2, MakeRange3, MakeColonAll, MakeMatLit, MakeMatTable,
    MakeList, MakeDict, MakeStruct, MakeEnum, MakeBox, MakeClosure,
    EndLength, IndexScalar, IndexSlice, IndexDynamic, IndexSet, GetField, SetField,
    MarkBorrow, CommitBorrow, AbortBorrow,
    MakeBorrowDirect, MakeBorrowField, MakeBorrowPinElem, MakeBorrowWriteBack,
    DerefRead, DerefWrite,
    CallChunk, CallValue, CallMethod, CallBuiltin, CallStdMod, CallMFile, CallBroadcast,
    Jump, JumpIfFalse, JumpIfTrue, JumpIfNone, JumpIfNotNone,
    ForFastInit, ForFastStep, ForIterNext,
    PushDefer, RunDefersToDepth, EndDefer,
    EnterTry, LeaveTry,
    Return,
};

struct Ins
{
    Op op = Op::Nop;
    keel::u8 flags = 0u;
    keel::u16 a = 0u;
    keel::u16 b = 0u;
    keel::u16 c = 0u;
    keel::u32 imm = 0u; // jump target, const idx, side-table idx, or typeId
};

struct SourceLoc
{
    keel::u32 line = 0u;
    keel::u32 col = 0u;
};

struct DebugLocalInfo
{
    keel::String name;
    keel::u16 reg = 0u;
    keel::u32 startPc = 0u;
    keel::u32 endPc = 0xFFFFFFFFu;
};

struct CallDesc
{
    keel::u32 targetId = kInvalidId; // chunkId, builtinIdx, stdModIdx, mfileModId
    keel::u32 dstBase = 0u;
    keel::u32 nRequested = 1u;
    keel::u32 typeArg = kTypeInvalid;
    keel::u32 retType = kTypeInvalid;
    keel::u64 unpackedMask = 0ULL;
    keel::String name;
    keel::String modName;
    keel::Array<keel::u16> argRegs;
    keel::Array<keel::String> argNames;
    keel::Array<keel::u16> borrowArgFlags; // 1 = pass ref<T> to callee
};

struct FieldPathStep
{
    keel::String fieldName;
    bool isOpt = false;
    bool isIndex = false;
    keel::u16 idxReg = 0u;

    [[nodiscard]] FieldPathStep clone(keel::Allocator *alloc = nullptr) const
    {
        return FieldPathStep{fieldName.clone(alloc), isOpt, isIndex, idxReg};
    }
};

struct BorrowDesc
{
    keel::u16 rootReg = 0u;
    keel::u16 outRefReg = 0u;
    keel::u16 tempSlotReg = 0u;
    BorrowSlotKind slotKind = BorrowSlotKind::Direct;
    bool rootIsGlobal = false;
    ModuleId rootModId = kInvalidId;
    keel::u32 rootGlobalSlot = 0u;
    keel::Array<FieldPathStep> steps;
    keel::Array<keel::u16> indexRegs;
};

struct MatLitRowDesc
{
    keel::Array<keel::u16> elemRegs;
};

struct MatLitDesc
{
    TypeId targetElemType = kTypeInvalid;
    bool isTable = false;
    keel::Array<MatLitRowDesc> rows;
};

struct StructLitDesc
{
    TypeId typeId = kTypeInvalid;
    keel::String structName;
    keel::Array<keel::String> fieldNames;
    keel::Array<keel::u16> fieldRegs;
};

struct EnumLitDesc
{
    TypeId typeId = kTypeInvalid;
    keel::String enumName;
    keel::String variantName;
    TypeId underlyingIntType = kTypeI32;
    keel::i64 signedVal = 0;
    keel::u64 unsignedBits = 0ULL;
};

struct ClosureDesc
{
    keel::u32 chunkId = kInvalidId;
    TypeId fnTypeId = kTypeInvalid;
    keel::String debugName;
    keel::Array<keel::u16> captureRegs;
    keel::Array<bool> captureIsRecSlot;
    keel::Array<bool> captureIsRefSnapshot;
};

struct IndexDesc
{
    keel::u16 baseReg = 0u;
    keel::u16 valReg = 0u;
    keel::Array<keel::u16> idxRegs;
    keel::Array<keel::u8> isColon;
};

struct ForFastDesc
{
    enum class Kind : keel::u8 { Range, Mat1D, List, Dict, MatCol, MatRow, MatSlice, Utf8Chars, Utf8CharIndices, Channel };
    Kind kind = Kind::Range;
    keel::u16 srcReg = 0u;
    keel::u16 stepStateReg = 0u; // internal state reg (index/bytePos)
    keel::u16 lenStateReg = 0u;  // internal len/stop reg
    keel::u16 auxReg = 0u;       // sliceDim or range step
    keel::u16 var1Reg = 0u;
    keel::u16 var2Reg = 0xFFFFu;
    keel::u32 exitPc = 0u;
};

struct Chunk
{
    keel::u32 id = 0u;
    ModuleId moduleId = 0u;
    keel::String name;
    keel::String filePath;
    keel::u16 numRegs = 0u;
    keel::u16 numParams = 0u;
    keel::Array<keel::String> paramNames;
    keel::Array<TypeId> paramTypes;
    keel::Array<TypeId> returnTypes;
    keel::Array<keel::u8> paramIsRef;
    keel::Array<Ins> code;
    keel::Array<SourceLoc> sourceMap;
    keel::Array<keel::u8> isStmtBoundary;
    keel::Array<Value> consts;
    keel::Array<CallDesc> callDescs;
    keel::Array<BorrowDesc> borrowDescs;
    keel::Array<MatLitDesc> matDescs;
    keel::Array<StructLitDesc> structDescs;
    keel::Array<EnumLitDesc> enumDescs;
    keel::Array<ClosureDesc> closureDescs;
    keel::Array<IndexDesc> indexDescs;
    keel::Array<ForFastDesc> forDescs;
    keel::Array<DebugLocalInfo> debugLocals;
};

struct CompiledModule
{
    ModuleId moduleId = 0u;
    ModuleKind kind = ModuleKind::Source;
    keel::String canonicalPath;
    MFileSig mfileSig;
    keel::u32 initChunkId = kInvalidId;
    keel::u32 mainChunkId = kInvalidId;
    keel::u32 numGlobals = 0u;
    keel::HashMap<keel::String, keel::u32> globalSlots;
    keel::HashMap<keel::String, bool> globalIsPub;
    keel::HashMap<keel::String, keel::u32> fnChunks;
    keel::HashMap<keel::String, bool> fnIsPub;
};

struct CompiledProgram
{
    TypePool types;
    keel::Array<CompiledModule> modules;
    keel::Array<Chunk> chunks;
    keel::Array<keel::u32> initOrder; // topological moduleIds
    ModuleId entryModuleId = 0u;
    keel::HashMap<keel::u64, keel::u32> methodChunks; // (structTypeId << 32) | hash(name) -> chunkId
    keel::HashMap<keel::u64, keel::u32> monoChunks;   // instId -> chunkId
    keel::HashMap<keel::u64, keel::u32> structFieldDefaultChunks; // (structTypeId << 32) | fieldIdx -> chunkId
    keel::Array<keel::String> replSeedGlobals;
};

} // namespace numkit::nk_lang
