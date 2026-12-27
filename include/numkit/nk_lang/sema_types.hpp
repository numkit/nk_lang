#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/hash_map.h>
#include <keel/small_array.h>
#include <keel/string.h>
#include <numkit/nk_lang/types_ast.hpp>

namespace numkit::nk_lang {

using TypeId = keel::u32;
using SymbolId = keel::u32;
using ModuleId = keel::u32;
inline constexpr keel::u32 kInvalidId = 0xFFFFFFFFu;

enum class ShapeDimKind : keel::u8 { Dynamic, Fixed, Param };
struct ShapeDim
{
    ShapeDimKind kind = ShapeDimKind::Dynamic;
    keel::i64 fixedVal = -1;
    keel::u32 paramIdx = 0u;
    [[nodiscard]] bool operator==(const ShapeDim &o) const noexcept
    {
        return kind == o.kind && fixedVal == o.fixedVal && paramIdx == o.paramIdx;
    }
    [[nodiscard]] bool operator!=(const ShapeDim &o) const noexcept { return !(*this == o); }
};

enum class SemTypeKind : keel::u8 {
    Invalid, Void, Never, Any, NoneType, Bool, Str,
    I8, I16, I32, I64, U8, U16, U32, U64, F32, F64, C32, C64,
    ErrorStruct, Mat, List, Dict, Range, Iter, Opt, Ref, Box, Fn,
    Struct, Enum, ModuleNs, TypeParam, ExtHandle,
};

inline constexpr TypeId kTypeInvalid = 0u;
inline constexpr TypeId kTypeVoid = 1u;
inline constexpr TypeId kTypeNever = 2u;
inline constexpr TypeId kTypeAny = 3u;
inline constexpr TypeId kTypeNone = 4u;
inline constexpr TypeId kTypeBool = 5u;
inline constexpr TypeId kTypeStr = 6u;
inline constexpr TypeId kTypeI8 = 7u;
inline constexpr TypeId kTypeI16 = 8u;
inline constexpr TypeId kTypeI32 = 9u;
inline constexpr TypeId kTypeI64 = 10u;
inline constexpr TypeId kTypeU8 = 11u;
inline constexpr TypeId kTypeU16 = 12u;
inline constexpr TypeId kTypeU32 = 13u;
inline constexpr TypeId kTypeU64 = 14u;
inline constexpr TypeId kTypeF32 = 15u;
inline constexpr TypeId kTypeF64 = 16u;
inline constexpr TypeId kTypeC32 = 17u;
inline constexpr TypeId kTypeC64 = 18u;
inline constexpr TypeId kTypeErrorStruct = 19u;

struct SemFnParam
{
    keel::String name;
    TypeId type = kTypeInvalid;
    bool hasDefault = false;
};

struct SemStructField
{
    keel::String name;
    TypeId type = kTypeInvalid;
    bool hasDefault = false;
    bool isCallbackField = false;
};

struct SemStructMethod
{
    keel::String name;
    SymbolId methodSymId = kInvalidId;
    TypeId fnType = kTypeInvalid;
    bool takesSelf = false;
    bool takesSelfRef = false;
    bool isGeneric = false;
};

struct SemStructInfo
{
    ModuleId moduleId = kInvalidId;
    keel::u32 defStmtIdx = kInvalidId;
    bool isPub = false;
    keel::String name;
    keel::Array<TypeId> typeArgs;
    keel::Array<ShapeDim> dimArgs;
    keel::Array<SemStructField> fields;
    keel::Array<SemStructMethod> methods;
    bool isGenericTemplate = false;
    keel::u32 templateSymId = kInvalidId;
};

struct SemEnumVariant
{
    keel::String name;
    keel::i64 signedVal = 0;
    keel::u64 unsignedBits = 0ULL;
};

struct SemEnumInfo
{
    ModuleId moduleId = kInvalidId;
    keel::u32 defStmtIdx = kInvalidId;
    bool isPub = false;
    keel::String name;
    TypeId underlyingIntType = kTypeI32;
    keel::Array<SemEnumVariant> variants;
};

struct SemType
{
    SemTypeKind kind = SemTypeKind::Invalid;
    TypeId elemType = kTypeInvalid;
    TypeId valType = kTypeInvalid;
    keel::SmallArray<ShapeDim, 4> dims;
    bool isDynamicFn = false;
    bool isDynamicRef = false;
    keel::Array<SemFnParam> fnParams;
    keel::SmallArray<TypeId, 2> returnTypes;
    ModuleId moduleId = kInvalidId;
    keel::u32 defIdx = kInvalidId;
    keel::u32 paramIdx = 0u;
    bool isDimParam = false;
    keel::String handleTag;
    keel::Array<TypeId> typeArgs;
};

class TypePool
{
public:
    TypePool();
    [[nodiscard]] TypeId makeMat(TypeId elem, keel::ArrayRef<ShapeDim> dims);
    [[nodiscard]] TypeId makeList(TypeId elem);
    [[nodiscard]] TypeId makeDict(TypeId key, TypeId val);
    [[nodiscard]] TypeId makeRange(TypeId elem);
    [[nodiscard]] TypeId makeIter(TypeId elem);
    [[nodiscard]] TypeId makeOpt(TypeId inner);
    [[nodiscard]] TypeId makeRef(TypeId inner, bool isDynamic = false);
    [[nodiscard]] TypeId makeBox(TypeId inner);
    [[nodiscard]] TypeId makeFn(keel::ArrayRef<SemFnParam> params,
                                  keel::ArrayRef<TypeId> rets, bool isDynamic = false);
    [[nodiscard]] TypeId makeModuleNs(ModuleId modId);
    [[nodiscard]] TypeId makeTypeParam(keel::u32 paramIdx, bool isDim = false);
    [[nodiscard]] TypeId makeExtHandle(keel::StringRef tag, keel::ArrayRef<TypeId> args = {});
    [[nodiscard]] TypeId registerStruct(SemStructInfo &&info);
    [[nodiscard]] TypeId registerEnum(SemEnumInfo &&info);
    [[nodiscard]] TypeId lookupStruct(ModuleId modId, keel::StringRef name,
                                        keel::ArrayRef<TypeId> typeArgs = {},
                                        keel::ArrayRef<ShapeDim> dimArgs = {}) const noexcept;
    [[nodiscard]] const SemType &get(TypeId id) const noexcept;
    [[nodiscard]] SemStructInfo &structInfoMut(keel::u32 idx) noexcept { return structs_[idx]; }
    [[nodiscard]] const SemStructInfo &structInfo(keel::u32 idx) const noexcept { return structs_[idx]; }
    [[nodiscard]] const SemEnumInfo &enumInfo(keel::u32 idx) const noexcept { return enums_[idx]; }
    [[nodiscard]] keel::usize typeCount() const noexcept { return types_.size(); }
    [[nodiscard]] keel::String format(TypeId id) const;
    [[nodiscard]] bool isSignedInt(TypeId id) const noexcept;
    [[nodiscard]] bool isUnsignedInt(TypeId id) const noexcept;
    [[nodiscard]] bool isInt(TypeId id) const noexcept;
    [[nodiscard]] bool isFloat(TypeId id) const noexcept;
    [[nodiscard]] bool isComplex(TypeId id) const noexcept;
    [[nodiscard]] bool isNumeric(TypeId id) const noexcept;
    [[nodiscard]] bool isScalar(TypeId id) const noexcept;
    [[nodiscard]] bool isHashableKey(TypeId id) const noexcept;
    [[nodiscard]] bool isSendable(TypeId id) const noexcept;
    [[nodiscard]] bool isJsonSerializable(TypeId id) const noexcept;
    [[nodiscard]] bool isBinPod(TypeId id) const noexcept;
    [[nodiscard]] bool isCAbiCompatible(TypeId id) const noexcept;
    [[nodiscard]] bool supportsEquality(TypeId id) const noexcept;
    [[nodiscard]] keel::u32 byteWidthOfScalar(TypeId id) const noexcept;
    [[nodiscard]] bool containsRefOrBoxOrFn(TypeId id, bool &hasRef, bool &hasBox, bool &hasFn) const noexcept;

private:
    [[nodiscard]] TypeId intern(SemType &&ty, keel::u64 h);
    keel::Array<SemType> types_;
    keel::Array<SemStructInfo> structs_;
    keel::Array<SemEnumInfo> enums_;
    keel::HashMap<keel::u64, keel::SmallArray<TypeId, 2>> internBuckets_;
};

} // namespace numkit::nk_lang
