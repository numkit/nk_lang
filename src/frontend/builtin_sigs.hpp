#pragma once

#include <keel/core.h>
#include <keel/string.h>
#include <numkit/nk_lang/sema.hpp>

namespace numkit::nk_lang {

enum class BuiltinKind : keel::u8 {
    ElemMathUnary,
    ElemMathBinary,
    IntMathBinary,
    BitUnary,
    BitBinary,
    MatFactory,
    MatReduction,
    MatPred,
    MatShape,
    ControlFlow,
    TypeIntrinsic,
    IoPrint,
    Fmt,
    ErrorFn,
    AssertFn,
    IterFactory,
    SwapElems,
    GenericBuiltin,
    ModuleFn,
};

struct BuiltinParamSpec
{
    keel::StringRef name;
    bool optional = false;
    bool isRef = false;
    bool isCallback = false;
    bool isScalarOnly = false;
    bool variadicRest = false;
    TypeId fixedType = kTypeInvalid;
};

struct BuiltinFnSpec
{
    keel::StringRef name;
    BuiltinKind kind = BuiltinKind::ModuleFn;
    bool isPure = false;
    bool isVariadic = false;
    bool acceptsNamedOpts = false;
    bool returnsNever = false;
    bool returnsVoid = false;
    bool returnsMulti = false;
    keel::i32 minArgs = 0;
    keel::i32 maxArgs = -1; // -1 = unlimited
    TypeId fixedRet = kTypeInvalid;
    TypeId fixedRet2 = kTypeInvalid;
    bool isTrailingBlockContainer = false;
    bool isGenericTypeCtor = false;
    keel::u32 genericParamCount = 0u;
    keel::StringRef paramNames[8];
    keel::u8 paramCount = 0u;
};

struct BuiltinConstSpec
{
    keel::StringRef name;
    TypeId type = kTypeF64;
    keel::f64 val = 0.0;
};

struct StdMethodSpec
{
    keel::StringRef name;
    bool takesSelf = true;
    bool takesSelfRef = false;
    bool isPure = true;
    keel::i32 minArgs = 0;
    keel::i32 maxArgs = -1;
    TypeId fixedRet = kTypeInvalid;
    bool acceptsNamedOpts = false;
    bool isTrailingBlock = false;
    keel::StringRef paramNames[8];
    keel::u8 paramCount = 0u;
};

[[nodiscard]] bool isBuiltinTypeName(keel::StringRef name) noexcept;
[[nodiscard]] TypeId lookupBuiltinScalarType(keel::StringRef name) noexcept;
[[nodiscard]] const BuiltinConstSpec *findPreludeConst(keel::StringRef name) noexcept;
[[nodiscard]] const BuiltinFnSpec *findPreludeFn(keel::StringRef name) noexcept;
[[nodiscard]] bool isStdModuleName(keel::StringRef name) noexcept;
[[nodiscard]] const BuiltinFnSpec *findStdModuleFn(keel::StringRef modName, keel::StringRef fnName) noexcept;
[[nodiscard]] bool isStdModuleType(keel::StringRef modName, keel::StringRef typeName) noexcept;
[[nodiscard]] const BuiltinConstSpec *findStdModuleConst(keel::StringRef modName, keel::StringRef name) noexcept;
[[nodiscard]] const StdMethodSpec *findCoreMethod(SemTypeKind ownerKind, keel::StringRef methodName,
                                                      bool isStatic = false) noexcept;
[[nodiscard]] const StdMethodSpec *findHandleMethod(keel::StringRef handleTag, keel::StringRef methodName) noexcept;

} // namespace numkit::nk_lang
