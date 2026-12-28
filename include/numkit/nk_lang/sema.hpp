#pragma once

#include <numkit/nk_lang/lexer.hpp>
#include <numkit/nk_lang/sema_types.hpp>

namespace numkit::nk_lang {

enum class ConstKind : keel::u8 { None, Bool, Int, UInt, Float, Complex, Str, EnumVal };
struct ConstVal
{
    ConstKind kind = ConstKind::None;
    bool isAdaptableInt = false;
    bool isAdaptableFloat = false;
    bool isAdaptableComplex = false;
    bool boolVal = false;
    keel::i64 i64Val = 0;
    keel::u64 u64Bits = 0ULL;
    keel::f64 f64Real = 0.0;
    keel::f64 f64Imag = 0.0;
    keel::String strVal;
    TypeId enumType = kTypeInvalid;
};

enum class SymbolKind : keel::u8 {
    ModuleImport, StructType, EnumType, TypeAlias, ModuleFn, ModuleConst,
    ScriptVar, LocalVar, LocalFn, Param, ForVar, CatchVar,
    BuiltinFn, BuiltinConst, BuiltinType,
};
struct Symbol
{
    SymbolId id = kInvalidId;
    SymbolKind kind = SymbolKind::LocalVar;
    bool isPub = false;
    bool isMutable = false;
    bool isPure = false;
    bool wasAssignOrAlias = false;
    bool isUsed = false;
    bool isImmutableRecFn = false;
    bool isAliasToValue = false;
    bool isPreexistingReplVar = false;
    keel::String name;
    Span span;
    TypeId type = kTypeInvalid;
    ModuleId targetModuleId = kInvalidId;
    keel::u32 declStmtIdx = kInvalidId;
    ConstVal constVal;
};

enum class IndexMode : keel::u8 { None, Scalar, Slice, Dynamic };
enum class BorrowSlotKind : keel::u8 {
    Direct, PinContainerElem, WriteBackOptField, WriteBackStrMat, WriteBackDynamicRef,
};
struct ResolvedExprInfo
{
    TypeId type = kTypeInvalid;
    keel::SmallArray<TypeId, 2> multiTypes;
    SymbolId resolvedSym = kInvalidId;
    keel::u32 monomorphId = kInvalidId;
    IndexMode indexMode = IndexMode::None;
    BorrowSlotKind borrowSlot = BorrowSlotKind::Direct;
    bool isLValue = false;
    bool staticIsaKnown = false;
    bool staticIsaResult = false;
    keel::u64 unpackedArgMask = 0ULL;
    ConstVal constVal;
};

struct MonomorphInst
{
    keel::u32 instId = kInvalidId;
    ModuleId originModuleId = kInvalidId;
    SymbolId originSymId = kInvalidId;
    keel::u32 originMethodIdx = kInvalidId;
    TypeId ownerStructType = kTypeInvalid;
    bool bodyResolved = false;
    keel::String mangledName;
    keel::Array<TypeId> typeArgs;
    keel::Array<ShapeDim> dimArgs;
    TypeId concreteFnType = kTypeInvalid;
    keel::HashMap<keel::u64, ResolvedExprInfo> exprInfo;

    [[nodiscard]] const ResolvedExprInfo *findExpr(const Expr *e) const noexcept
    {
        if (!e) return nullptr;
        return exprInfo.get(keel::as<keel::u64>(reinterpret_cast<keel::usize>(e)));
    }
};

} // namespace numkit::nk_lang
