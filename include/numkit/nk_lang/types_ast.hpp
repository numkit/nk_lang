#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/smart_ptr.h>
#include <keel/string.h>

namespace numkit::nk_lang {

struct Span
{
    keel::u32 line = 1u;
    keel::u32 col = 1u;
    keel::u32 offset = 0u;
    keel::u32 length = 0u;
};

struct Type;
struct Expr;
struct Stmt;

using TypePtr = keel::UniquePtr<Type>;
using ExprPtr = keel::UniquePtr<Expr>;
using StmtPtr = keel::UniquePtr<Stmt>;

enum class TypeOrDimKind : keel::u8 { Type, IntDim, Wildcard };

struct TypeOrDim
{
    TypeOrDimKind kind = TypeOrDimKind::Type;
    Span span;
    TypePtr typeArg;
    keel::u64 intDim = 0ULL;
};

struct TypeParam
{
    Span span;
    keel::String name;
    bool hasDefault = false;
    TypeOrDim defaultVal;
};

struct FnTypeParam
{
    Span span;
    keel::String name;
    TypePtr type;
};

enum class TypeKind : keel::u8 { Named, Fn, Ref, NoneType };

struct Type
{
    TypeKind kind = TypeKind::Named;
    Span span;
    keel::Array<keel::String> path;
    keel::Array<TypeOrDim> args;
    bool hasExplicitParams = false;
    keel::Array<FnTypeParam> fnParams;
    keel::Array<TypePtr> returnTypes;
    TypePtr innerType;
};

enum class MatchPatKind : keel::u8 {
    Wildcard,
    NoneLit,
    ShortVariant,
    Path,
    IntLit,
    StringLit,
    BoolLit,
};

struct MatchPatItem
{
    MatchPatKind kind = MatchPatKind::Wildcard;
    Span span;
    keel::Array<keel::String> path;
    bool isNegative = false;
    keel::u64 intBits = 0ULL;
    keel::String strVal;
    bool boolVal = false;
};

struct StructFieldDecl
{
    Span span;
    keel::String name;
    TypePtr type;
    ExprPtr defaultExpr;
};

struct StructMethodDecl
{
    Span span;
    keel::String name;
    keel::Array<TypeParam> typeParams;
    ExprPtr fnLit;
};

struct EnumVariantDecl
{
    Span span;
    keel::String name;
    bool hasExplicitValue = false;
    bool isNegative = false;
    keel::u64 magnitudeBits = 0ULL;
};

} // namespace numkit::nk_lang
