#pragma once

#include <numkit/nk_lang/types_ast.hpp>

namespace numkit::nk_lang {

enum class UnaryOp : keel::u8 {
    Neg, Pos, Not, Borrow, Deref, TransposeConj, TransposeNonConj,
};

enum class BinaryOp : keel::u8 {
    Add, Sub, Mul, Div, LeftDiv, ElemMul, ElemDiv, Pow, ElemPow,
    Eq, Ne, Lt, Le, Gt, Ge, ElemAnd, ElemOr, ShortAnd, ShortOr,
};

enum class CompoundOp : keel::u8 {
    AddEq, SubEq, MulEq, DivEq, ElemMulEq, ElemDivEq, ElemPowEq, AndEq, OrEq,
};

struct ExprListMeta
{
    bool hasAmbiguousGeneric = false;
    keel::u32 listStartToken = 0u;
    keel::u32 listEndToken = 0u;
};

struct CallArg
{
    Span span;
    keel::String name;
    ExprPtr value;
};

struct CallArgRow
{
    keel::Array<CallArg> args;
    ExprListMeta meta;
};

struct MatRow
{
    keel::Array<ExprPtr> elems;
    ExprListMeta meta;
};

struct Block
{
    Span span;
    keel::Array<StmtPtr> stmts;
    ExprPtr trailingExpr;
};

struct IfBranch
{
    Span span;
    ExprPtr cond;
    Block body;
};

struct MatchArm
{
    Span span;
    bool isWildcard = false;
    keel::Array<MatchPatItem> items;
    Block body;
};

struct Param
{
    Span span;
    keel::String name;
    TypePtr type;
    ExprPtr defaultExpr;
};

enum class ExprKind : keel::u8 {
    IntLit, FloatLit, ImagLit, StringLit, BoolLit, NoneLit, EndSentinel, ColonAll,
    Ident, ShortEnumLit, StructLit, Unary, Binary, Range, FieldAccess,
    Call, Index, MatLit, FnLit, IfExpr, MatchExpr, TryExpr, ErrorExpr,
};

struct Expr
{
    ExprKind kind = ExprKind::ErrorExpr;
    Span span;
    keel::u64 intBits = 0ULL;
    keel::f64 floatVal = 0.0;
    bool boolVal = false;
    keel::String strVal;
    UnaryOp unaryOp = UnaryOp::Neg;
    BinaryOp binaryOp = BinaryOp::Add;
    bool isBroadcast = false;
    bool hasTableSemicolon = false;
    bool hasElse = false;
    bool hasAmbiguousGeneric = false;
    keel::u32 genericLtToken = 0u;
    keel::Array<TypeOrDim> typeArgs;
    ExprPtr lhs;
    ExprPtr rhs;
    ExprPtr mid;
    keel::Array<CallArg> structFields;
    keel::Array<CallArgRow> argRows;
    keel::Array<ExprPtr> indices;
    ExprListMeta listMeta;
    keel::Array<MatRow> matRows;
    keel::Array<Param> params;
    keel::Array<TypePtr> returnTypes;
    Block body;
    keel::Array<IfBranch> ifBranches;
    Block elseBody;
    keel::Array<MatchArm> matchArms;
    keel::String catchVar;
};

enum class AssignTargetKind : keel::u8 { TypedVar, Discard, LValue };

struct AssignTarget
{
    AssignTargetKind kind = AssignTargetKind::Discard;
    Span span;
    keel::String varName;
    TypePtr varType;
    ExprPtr lvalue;
};

enum class StmtKind : keel::u8 {
    Empty, Use, StructDef, EnumDef, FnDef, TypeAlias, AssignOrAlias, PubConst,
    VarDecl, DeclOrRange, Assign, CompoundAssign, If, Match, For, While, Try,
    Defer, Return, Break, Continue, CallWithBlock, Expr,
};

struct Stmt
{
    StmtKind kind = StmtKind::Empty;
    Span span;
    bool isPub = false;
    bool isLocal = false;
    bool isBlock = false;
    keel::String name;
    keel::String var2;
    keel::String usePath;
    keel::Array<keel::String> useMemberPath;
    keel::Array<TypeParam> typeParams;
    TypePtr typeAnn;
    TypePtr enumBaseType;
    keel::Array<StructFieldDecl> structFields;
    keel::Array<StructMethodDecl> structMethods;
    keel::Array<EnumVariantDecl> enumVariants;
    keel::Array<AssignTarget> targets;
    keel::Array<ExprPtr> exprs;
    ExprListMeta listMeta;
    CompoundOp compoundOp = CompoundOp::AddEq;
    ExprPtr expr;
    ExprPtr iterExpr;
    keel::Array<IfBranch> ifBranches;
    Block block;
    Block elseBlock;
    keel::Array<MatchArm> matchArms;
    keel::String catchVar;
};

struct Module
{
    keel::Array<StmtPtr> items;
};

} // namespace numkit::nk_lang
