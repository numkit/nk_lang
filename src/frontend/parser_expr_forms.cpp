#include "parser_internal.hpp"

namespace numkit::nk_lang {

bool ParserState::parseReturnTypes(keel::Array<TypePtr> &outTypes)
{
    const Token k0 = peek();
    if (k0.kind == TokenKind::Error && textOf(k0) == "->") {
        errorAt(k0, "nk:lex:arrow", "Arrow '->' does not exist in .nk; write return type directly after ')'");
        keel::discard(advance());
    } else if (k0.kind == TokenKind::Colon) {
        errorAt(k0, "nk:parse:colon_return_type",
                "Single return type is written directly after ')' without ':': 'fn(x) f64'");
        keel::discard(advance());
    }

    const Token t = peek();
    if (t.kind == TokenKind::LParen) {
        keel::discard(advance());
        for (;;) {
            TypePtr rt = parseType(true);
            if (!rt) {
                errorHere("nk:parse:expected_type", "Expected return type inside '(...)'");
                return false;
            }
            outTypes.push_back(keel::move(rt));
            if (!match(TokenKind::Comma))
                break;
            if (peekKind() == TokenKind::RParen)
                break;
        }
        keel::discard(expect(TokenKind::RParen, "nk:parse:expected_rparen", "Expected ')' to close return types"));
        if (outTypes.size() == 1u) {
            errorAt(t, "nk:parse:single_paren_return_type",
                    "Parentheses around return type are only for multi-return '(T1, T2)'; write 'fn(x) T'");
        }
        return true;
    }
    if (t.kind == TokenKind::Ident || t.kind == TokenKind::KwFn
        || t.kind == TokenKind::KwRef || t.kind == TokenKind::KwNone) {
        TypePtr rt = parseType(true);
        if (rt) outTypes.push_back(keel::move(rt));
        return true;
    }
    return true;
}

bool ParserState::parseParamList(keel::Array<Param> &outParams)
{
    if (!expect(TokenKind::LParen, "nk:parse:expected_lparen", "Expected '(' to start parameter list"))
        return false;
    if (match(TokenKind::RParen))
        return true;
    for (;;) {
        const Token nt = peek();
        if (nt.kind != TokenKind::Ident && nt.kind != TokenKind::Underscore) {
            errorHere("nk:parse:expected_param", "Expected parameter name or '_'");
            break;
        }
        keel::discard(advance());
        Param p;
        p.span = spanOf(nt);
        p.name = keel::String::from(textOf(nt), alloc);
        if (match(TokenKind::Colon)) {
            p.type = parseType(true);
            if (!p.type)
                errorHere("nk:parse:expected_type", "Expected parameter type after ':'");
        }
        if (match(TokenKind::Assign)) {
            p.defaultExpr = parseExpr();
        }
        outParams.push_back(keel::move(p));
        if (!match(TokenKind::Comma))
            break;
        if (peekKind() == TokenKind::RParen)
            break;
    }
    return expect(TokenKind::RParen, "nk:parse:expected_rparen", "Expected ')' to close parameter list");
}

ExprPtr ParserState::parseFnLit()
{
    const Token kw = advance(); // 'fn'
    ExprPtr e = make<Expr>();
    e->kind = ExprKind::FnLit;
    e->span = spanOf(kw);
    if (peekKind() == TokenKind::Ident) {
        errorHere("nk:parse:fn_named_decl",
                  "Named functions are declared as 'name = fn(...) { ... }', not 'fn name(...) { ... }'");
        keel::discard(advance());
    }
    keel::discard(parseParamList(e->params));
    keel::discard(parseReturnTypes(e->returnTypes));
    const keel::u32 savedIdxDepth = indexBracketDepth;
    indexBracketDepth = 0u; // `end` does not cross fn boundary.
    e->body = parseBlock(false);
    indexBracketDepth = savedIdxDepth;
    return e;
}

ExprPtr ParserState::parseIfExpr(bool requireElse)
{
    const Token kw = advance(); // 'if'
    ExprPtr e = make<Expr>();
    e->kind = ExprKind::IfExpr;
    e->span = spanOf(kw);
    IfBranch b;
    b.span = spanOf(kw);
    b.cond = parseExpr();
    b.body = parseBlock(true);
    e->ifBranches.push_back(keel::move(b));
    while (match(TokenKind::KwElse)) {
        if (peekKind() == TokenKind::KwIf) {
            const Token eikw = advance();
            IfBranch eb;
            eb.span = spanOf(eikw);
            eb.cond = parseExpr();
            eb.body = parseBlock(true);
            e->ifBranches.push_back(keel::move(eb));
        } else {
            e->hasElse = true;
            e->elseBody = parseBlock(true);
            return e;
        }
    }
    if (requireElse && !e->hasElse) {
        errorAt(kw, "nk:parse:if_expr_missing_else",
                "Expression 'if' requires an 'else' branch: 'if cond { a } else { b }'");
    }
    return e;
}

bool ParserState::parseMatchArm(MatchArm &outArm, bool isExpr)
{
    const Token start = peek();
    outArm.span = spanOf(start);
    if (peekKind() == TokenKind::Underscore) {
        keel::discard(advance());
        outArm.isWildcard = true;
        outArm.body = parseBlock(isExpr);
        return true;
    }
    for (;;) {
        const Token pt = peek();
        MatchPatItem item;
        item.span = spanOf(pt);
        if (pt.kind == TokenKind::KwNone) {
            keel::discard(advance());
            item.kind = MatchPatKind::NoneLit;
        } else if (pt.kind == TokenKind::KwTrue || pt.kind == TokenKind::KwFalse) {
            keel::discard(advance());
            item.kind = MatchPatKind::BoolLit;
            item.boolVal = (pt.kind == TokenKind::KwTrue);
        } else if (pt.kind == TokenKind::StringLit || pt.kind == TokenKind::RawStringLit) {
            keel::discard(advance());
            item.kind = MatchPatKind::StringLit;
            keel::String err(alloc);
            if (!decodeStringLiteral(pt, src, item.strVal, err, alloc))
                errorAt(pt, "nk:lex:invalid_escape", err.as_ref());
        } else if (pt.kind == TokenKind::IntLit
                   || ((pt.kind == TokenKind::Plus || pt.kind == TokenKind::Minus)
                       && peekKind(1u) == TokenKind::IntLit)) {
            if (pt.kind == TokenKind::Plus || pt.kind == TokenKind::Minus) {
                item.isNegative = (pt.kind == TokenKind::Minus);
                keel::discard(advance());
            }
            const Token num = advance();
            item.kind = MatchPatKind::IntLit;
            if (!parseIntLiteral(num, src, item.intBits))
                errorAt(num, "nk:parse:invalid_number", "Invalid integer literal in match pattern");
        } else if (pt.kind == TokenKind::Dot && isFieldIdent(peekKind(1u))) {
            keel::discard(advance());
            const Token vn = advance();
            item.kind = MatchPatKind::ShortVariant;
            item.path.push_back(keel::String::from(textOf(vn), alloc));
        } else if (pt.kind == TokenKind::Ident) {
            keel::discard(advance());
            item.kind = MatchPatKind::Path;
            item.path.push_back(keel::String::from(textOf(pt), alloc));
            while (peekKind() == TokenKind::Dot && isFieldIdent(peekKind(1u))) {
                keel::discard(advance());
                const Token seg = advance();
                item.path.push_back(keel::String::from(textOf(seg), alloc));
            }
        } else {
            if (pt.kind == TokenKind::Ident || textOf(pt) == "case")
                errorAt(pt, "nk:parse:switch_case", "Use 'match x { .A { expr } _ { fallback } }' without 'case' or '=>'");
            else
                errorAt(pt, "nk:parse:expected_pattern", "Expected match pattern item");
            return false;
        }
        outArm.items.push_back(keel::move(item));
        if (!match(TokenKind::Comma))
            break;
        if (peekKind() == TokenKind::LBrace)
            break;
    }
    if (peekKind() == TokenKind::Error && textOf(peek()) == "=>") {
        errorHere("nk:lex:fat_arrow", "Operator '=>' does not exist in .nk; write 'match x { .A { expr } }'");
        keel::discard(advance());
    }
    outArm.body = parseBlock(isExpr);
    return true;
}

ExprPtr ParserState::parseMatchExpr(bool requireArms)
{
    const Token kw = advance(); // 'match'
    ExprPtr e = make<Expr>();
    e->kind = ExprKind::MatchExpr;
    e->span = spanOf(kw);
    e->lhs = parseExpr();
    keel::discard(expect(TokenKind::LBrace, "nk:parse:expected_lbrace", "Expected '{' after match expression"));
    while (!atEnd() && peekKind() != TokenKind::RBrace) {
        MatchArm arm;
        if (!parseMatchArm(arm, true)) {
            syncToStmtEnd();
            continue;
        }
        e->matchArms.push_back(keel::move(arm));
    }
    keel::discard(expect(TokenKind::RBrace, "nk:parse:expected_rbrace", "Expected '}' to close match expression"));
    if (requireArms && e->matchArms.empty()) {
        errorAt(kw, "nk:parse:empty_match_expr",
                "Expression 'match' requires at least one pattern arm");
    }
    return e;
}

ExprPtr ParserState::parseTryExpr()
{
    const Token kw = advance(); // 'try'
    ExprPtr e = make<Expr>();
    e->kind = ExprKind::TryExpr;
    e->span = spanOf(kw);
    e->body = parseBlock(true);
    keel::discard(expect(TokenKind::KwCatch, "nk:parse:expected_catch", "Expected 'catch' after 'try' block"));
    const Token cv = peek();
    if (cv.kind == TokenKind::Ident || cv.kind == TokenKind::Underscore) {
        keel::discard(advance());
        e->catchVar = keel::String::from(textOf(cv), alloc);
    } else {
        errorHere("nk:parse:expected_catch_var", "Expected identifier or '_' after 'catch'");
    }
    e->elseBody = parseBlock(true);
    return e;
}

ExprPtr ParserState::parseMatLit()
{
    const Token lb = advance(); // '['
    ExprPtr e = make<Expr>();
    e->kind = ExprKind::MatLit;
    e->span = spanOf(lb);
    if (match(TokenKind::RBracket))
        return e;

    while (!atEnd() && peekKind() != TokenKind::RBracket) {
        MatRow row;
        const bool oldAmbig = activeAmbiguousGeneric;
        activeAmbiguousGeneric = false;
        row.meta.listStartToken = cur;
        for (;;) {
            if (peekKind() == TokenKind::RBracket || peekKind() == TokenKind::Semicolon)
                break;
            row.elems.push_back(parseExpr());
            if (match(TokenKind::Comma)) {
                if (peekKind() == TokenKind::RBracket || peekKind() == TokenKind::Semicolon)
                    break;
                continue;
            }
            if (peekKind() == TokenKind::RBracket || peekKind() == TokenKind::Semicolon || atEnd())
                break;
            errorHere("nk:parse:matrix_space_sep",
                      "Matrix row elements must be separated by ','; write '[1, 2, 3]'");
            if (peekKind() == TokenKind::RBracket) break;
        }
        row.meta.listEndToken = cur;
        row.meta.hasAmbiguousGeneric = activeAmbiguousGeneric;
        activeAmbiguousGeneric = oldAmbig;
        if (!row.elems.empty())
            e->matRows.push_back(keel::move(row));
        if (!match(TokenKind::Semicolon))
            break;
    }
    keel::discard(expect(TokenKind::RBracket, "nk:parse:expected_rbracket", "Expected ']' to close matrix literal"));
    return e;
}

} // namespace numkit::nk_lang
