#pragma once

#include <keel/memory.h>
#include <numkit/nk_lang/parser.hpp>

namespace numkit::nk_lang {

struct ParserState
{
    struct Checkpoint
    {
        keel::u32 cur = 0u;
        bool curIsSplitAssign = false;
        keel::usize diagCount = 0u;
    };

    keel::StringRef src;
    keel::ArrayRef<Token> toks;
    keel::Allocator *alloc = nullptr;
    keel::u32 cur = 0u;
    keel::u32 endTok = 0u;
    bool curIsSplitAssign = false;
    keel::u32 indexBracketDepth = 0u;
    bool speculative = false;
    bool inBlock = false;
    bool activeAmbiguousGeneric = false;
    keel::ArrayRef<keel::u32> rejectedLtTokens;
    keel::Array<Diagnostic> diags;
    Token eofTok{};

    ParserState(keel::StringRef s, keel::ArrayRef<Token> t, keel::u32 stopIdx,
                  keel::ArrayRef<keel::u32> rejected, keel::Allocator *a)
        : src(s)
        , toks(t)
        , alloc(a ? a : keel::default_allocator())
        , endTok(stopIdx)
        , rejectedLtTokens(rejected)
        , diags(alloc)
    {
        if (!toks.empty())
            eofTok = toks[toks.size() - 1u];
        eofTok.kind = TokenKind::EndOfFile;
        eofTok.length = 0u;
    }

    [[nodiscard]] Checkpoint save() const noexcept { return {cur, curIsSplitAssign, diags.size()}; }
    void restore(Checkpoint cp) noexcept
    {
        cur = cp.cur;
        curIsSplitAssign = cp.curIsSplitAssign;
        while (diags.size() > cp.diagCount)
            diags.pop_back();
    }

    [[nodiscard]] Token tokenAt(keel::u32 idx) const noexcept
    {
        return (idx < endTok && idx < toks.size()) ? toks[idx] : eofTok;
    }

    [[nodiscard]] Token peek(keel::u32 off = 0u) const noexcept
    {
        if (curIsSplitAssign) {
            if (off == 0u) {
                Token t = tokenAt(cur);
                t.kind = TokenKind::Assign;
                t.col += 1u;
                t.offset += 1u;
                t.length = 1u;
                return t;
            }
            return tokenAt(cur + off);
        }
        return tokenAt(cur + off);
    }

    [[nodiscard]] TokenKind peekKind(keel::u32 off = 0u) const noexcept { return peek(off).kind; }
    [[nodiscard]] bool atEnd() const noexcept { return !curIsSplitAssign && (cur >= endTok || tokenAt(cur).kind == TokenKind::EndOfFile); }
    [[nodiscard]] keel::StringRef textOf(const Token &t) const noexcept { return t.lexeme(src); }
    [[nodiscard]] Span spanOf(const Token &t) const noexcept { return {t.line, t.col, t.offset, t.length}; }

    Token advance() noexcept
    {
        if (curIsSplitAssign) {
            Token t = peek(0u);
            curIsSplitAssign = false;
            ++cur;
            return t;
        }
        if (cur >= endTok || cur >= toks.size())
            return eofTok;
        return toks[cur++];
    }

    bool match(TokenKind k) noexcept
    {
        if (peekKind() == k) {
            keel::discard(advance());
            return true;
        }
        return false;
    }

    bool isLtRejected(keel::u32 idx) const noexcept
    {
        for (keel::u32 r : rejectedLtTokens) {
            if (r == idx)
                return true;
        }
        return false;
    }

    bool consumeTypeCloseGt(bool allowSplitGe) noexcept
    {
        const Token t = peek();
        if (t.kind == TokenKind::Gt) {
            keel::discard(advance());
            return true;
        }
        if (allowSplitGe && t.kind == TokenKind::Ge && !curIsSplitAssign) {
            curIsSplitAssign = true;
            return true;
        }
        return false;
    }

    void errorAt(const Token &t, keel::StringRef code, keel::StringRef msg)
    {
        if (speculative)
            return;
        Diagnostic d;
        d.severity = DiagSeverity::Error;
        d.code = keel::String::from(code, alloc);
        d.message = keel::String::from(msg, alloc);
        d.line = t.line;
        d.col = t.col;
        d.offset = t.offset;
        d.length = t.length;
        diags.push_back(keel::move(d));
    }

    void errorHere(keel::StringRef code, keel::StringRef msg) { errorAt(peek(), code, msg); }

    bool expect(TokenKind k, keel::StringRef code, keel::StringRef msg)
    {
        if (peekKind() == k) {
            keel::discard(advance());
            return true;
        }
        errorHere(code, msg);
        return false;
    }

    [[nodiscard]] bool isFieldIdent(TokenKind k) const noexcept
    {
        return k == TokenKind::Ident || k == TokenKind::KwEnd;
    }

    [[nodiscard]] bool isStmtKeywordBoundary(TokenKind k) const noexcept
    {
        switch (k) {
        case TokenKind::KwPub:
        case TokenKind::KwReturn:
        case TokenKind::KwFor:
        case TokenKind::KwWhile:
        case TokenKind::KwDefer:
        case TokenKind::KwBreak:
        case TokenKind::KwContinue:
        case TokenKind::KwStruct:
        case TokenKind::KwEnum:
        case TokenKind::RBrace:
            return true;
        default:
            return false;
        }
    }

    [[nodiscard]] bool isCallArgsStmtBoundary() const noexcept
    {
        const TokenKind k0 = peekKind(0u);
        if (isStmtKeywordBoundary(k0))
            return true;
        if (k0 == TokenKind::Ident && peekKind(1u) == TokenKind::Assign)
            return true;
        if (k0 == TokenKind::Ident && peekKind(1u) == TokenKind::Colon) {
            if (speculative)
                return false;
            Checkpoint cp = save();
            const_cast<ParserState *>(this)->speculative = true;
            const_cast<ParserState *>(this)->advance();
            const_cast<ParserState *>(this)->advance();
            TypePtr dummy = const_cast<ParserState *>(this)->parseType(false);
            const bool isDeclAssign = dummy && peekKind() == TokenKind::Assign;
            const_cast<ParserState *>(this)->restore(cp);
            const_cast<ParserState *>(this)->speculative = false;
            return isDeclAssign;
        }
        return false;
    }

    template <typename T>
    [[nodiscard]] keel::UniquePtr<T> make()
    {
        return keel::make_unique_in<T>(alloc);
    }

    [[nodiscard]] ExprPtr makeErrExpr(const Token &t)
    {
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::ErrorExpr;
        e->span = spanOf(t);
        return e;
    }

    // nk_parser_types.cpp
    [[nodiscard]] TypePtr parseType(bool allowSplitGe = true);
    [[nodiscard]] TypeOrDim parseTypeOrDim(bool allowSplitGe = true);
    [[nodiscard]] bool parseTypeParams(keel::Array<TypeParam> &out);
    [[nodiscard]] bool tryParseExprTypeArgs(keel::Array<TypeOrDim> &out, keel::u32 &outLtTok);
    [[nodiscard]] bool canContinueAfterTypeArgs(TokenKind k) const noexcept;
    [[nodiscard]] bool isCompoundAssignOp(TokenKind k, CompoundOp &outOp) const noexcept;

    // nk_parser_expr.cpp
    [[nodiscard]] ExprPtr parseExpr();
    [[nodiscard]] ExprPtr parseLogicOr();
    [[nodiscard]] ExprPtr parseLogicAnd();
    [[nodiscard]] ExprPtr parseElemOr();
    [[nodiscard]] ExprPtr parseElemAnd();
    [[nodiscard]] ExprPtr parseCompare();
    [[nodiscard]] ExprPtr parseRange();
    [[nodiscard]] ExprPtr parseAdd();
    [[nodiscard]] ExprPtr parseMul();
    [[nodiscard]] ExprPtr parseUnary();
    [[nodiscard]] ExprPtr parsePower();
    [[nodiscard]] ExprPtr parseDeref();
    [[nodiscard]] ExprPtr parsePostfix();
    [[nodiscard]] ExprPtr parsePrimary();
    [[nodiscard]] ExprPtr parseFnLit();
    [[nodiscard]] ExprPtr parseIfExpr(bool requireElse = true);
    [[nodiscard]] ExprPtr parseMatchExpr(bool requireArms = true);
    [[nodiscard]] ExprPtr parseTryExpr();
    [[nodiscard]] static bool isSyntacticLValue(const Expr *e) noexcept;
    [[nodiscard]] ExprPtr parseMatLit();
    [[nodiscard]] ExprPtr parseCallPostfix(ExprPtr callee, bool isBroadcast);
    [[nodiscard]] ExprPtr parseIndexPostfix(ExprPtr base);
    [[nodiscard]] bool parseCallArgRow(CallArgRow &outRow, bool &hitBoundary);
    [[nodiscard]] bool parseParamList(keel::Array<Param> &outParams);
    [[nodiscard]] bool parseReturnTypes(keel::Array<TypePtr> &outTypes);
    [[nodiscard]] bool parseMatchArm(MatchArm &outArm, bool isExpr);

    // nk_parser_stmt.cpp
    [[nodiscard]] Module parseModule();
    [[nodiscard]] StmtPtr parseModuleItem();
    [[nodiscard]] StmtPtr parseTopDefOrUse(bool isPub);
    [[nodiscard]] StmtPtr parseStructDef(bool isPub, const Token &nameTok, keel::Array<TypeParam> &&tparams);
    [[nodiscard]] StmtPtr parseEnumDef(bool isPub, const Token &nameTok);
    [[nodiscard]] StmtPtr parseStmt();
    [[nodiscard]] StmtPtr parseIfStmt();
    [[nodiscard]] StmtPtr parseMatchStmt();
    [[nodiscard]] StmtPtr parseForStmt();
    [[nodiscard]] StmtPtr parseWhileStmt();
    [[nodiscard]] StmtPtr parseTryStmt();
    [[nodiscard]] StmtPtr parseDeferStmt();
    [[nodiscard]] StmtPtr parseReturnStmt();
    [[nodiscard]] StmtPtr parseIdentLedStmt();
    [[nodiscard]] StmtPtr parseExprOrAssignStmt();
    [[nodiscard]] Block parseBlock(bool allowTrailingExpr);
    void syncToStmtEnd();
};

} // namespace numkit::nk_lang
