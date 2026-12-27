#include "parser_internal.hpp"

namespace numkit::nk_lang {

bool ParserState::parseCallArgRow(CallArgRow &outRow, bool &hitBoundary)
{
    hitBoundary = false;
    const bool oldAmbig = activeAmbiguousGeneric;
    activeAmbiguousGeneric = false;
    outRow.meta.listStartToken = cur;

    while (!atEnd() && peekKind() != TokenKind::RParen && peekKind() != TokenKind::Semicolon) {
        if (isCallArgsStmtBoundary()) {
            errorHere("nk:parse:unclosed_call_paren",
                      "Unclosed '(' in call arguments before start of next statement");
            hitBoundary = true;
            break;
        }
        CallArg arg;
        const Token t0 = peek();
        arg.span = spanOf(t0);
        if (t0.kind == TokenKind::Dot && isFieldIdent(peekKind(1u)) && peekKind(2u) == TokenKind::Assign) {
            keel::discard(advance());
            const Token nm = advance();
            keel::discard(advance()); // '='
            arg.name = keel::String::from(textOf(nm), alloc);
            arg.value = parseExpr();
        } else {
            arg.value = parseExpr();
        }
        outRow.args.push_back(keel::move(arg));
        if (!match(TokenKind::Comma))
            break;
        if (peekKind() == TokenKind::RParen || peekKind() == TokenKind::Semicolon)
            break;
    }

    outRow.meta.listEndToken = cur;
    outRow.meta.hasAmbiguousGeneric = activeAmbiguousGeneric;
    activeAmbiguousGeneric = oldAmbig;
    return !hitBoundary;
}

ExprPtr ParserState::parseCallPostfix(ExprPtr callee, bool isBroadcast)
{
    const Token lp = advance(); // '(' or '.('
    ExprPtr e = make<Expr>();
    e->kind = ExprKind::Call;
    e->span = spanOf(lp);
    e->lhs = keel::move(callee);
    e->isBroadcast = isBroadcast;

    if (!match(TokenKind::RParen)) {
        bool hitBoundary = false;
        for (;;) {
            if (peekKind() == TokenKind::RParen)
                break;
            CallArgRow row;
            keel::discard(parseCallArgRow(row, hitBoundary));
            if (!row.args.empty())
                e->argRows.push_back(keel::move(row));
            if (hitBoundary)
                break;
            if (!match(TokenKind::Semicolon)) {
                if (isCallArgsStmtBoundary()) {
                    errorHere("nk:parse:unclosed_call_paren",
                              "Unclosed '(' in call arguments before start of next statement");
                    hitBoundary = true;
                }
                break;
            }
            if (peekKind() == TokenKind::RParen)
                break;
            e->hasTableSemicolon = true;
        }
        if (!hitBoundary) {
            keel::discard(expect(TokenKind::RParen, "nk:parse:expected_rparen",
                                 "Expected ')' to close call arguments"));
        }
    }
    return e;
}

ExprPtr ParserState::parseIndexPostfix(ExprPtr base)
{
    const Token lb = advance(); // '['
    ExprPtr e = make<Expr>();
    e->kind = ExprKind::Index;
    e->span = spanOf(lb);
    e->lhs = keel::move(base);
    ++indexBracketDepth;

    const bool oldAmbig = activeAmbiguousGeneric;
    activeAmbiguousGeneric = false;
    e->listMeta.listStartToken = cur;

    if (peekKind() != TokenKind::RBracket) {
        for (;;) {
            if (peekKind() == TokenKind::Colon) {
                const Token ct = advance();
                ExprPtr c = make<Expr>();
                c->kind = ExprKind::ColonAll;
                c->span = spanOf(ct);
                e->indices.push_back(keel::move(c));
            } else {
                e->indices.push_back(parseExpr());
            }
            if (!match(TokenKind::Comma))
                break;
            if (peekKind() == TokenKind::RBracket)
                break;
        }
    }
    e->listMeta.listEndToken = cur;
    e->listMeta.hasAmbiguousGeneric = activeAmbiguousGeneric;
    activeAmbiguousGeneric = oldAmbig;
    --indexBracketDepth;
    keel::discard(expect(TokenKind::RBracket, "nk:parse:expected_rbracket", "Expected ']' to close index"));
    return e;
}

ExprPtr ParserState::parsePrimary()
{
    const Token t = peek();
    switch (t.kind) {
    case TokenKind::IntLit: {
        keel::discard(advance());
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::IntLit;
        e->span = spanOf(t);
        keel::discard(parseIntLiteral(t, src, e->intBits));
        return e;
    }
    case TokenKind::FloatLit: {
        keel::discard(advance());
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::FloatLit;
        e->span = spanOf(t);
        keel::discard(parseFloatLiteral(t, src, e->floatVal));
        return e;
    }
    case TokenKind::ImagLit: {
        keel::discard(advance());
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::ImagLit;
        e->span = spanOf(t);
        keel::discard(parseFloatLiteral(t, src, e->floatVal));
        return e;
    }
    case TokenKind::StringLit:
    case TokenKind::RawStringLit: {
        keel::discard(advance());
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::StringLit;
        e->span = spanOf(t);
        keel::String err(alloc);
        if (!decodeStringLiteral(t, src, e->strVal, err, alloc))
            errorAt(t, "nk:lex:invalid_escape", err.as_ref());
        return e;
    }
    case TokenKind::KwTrue:
    case TokenKind::KwFalse: {
        keel::discard(advance());
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::BoolLit;
        e->span = spanOf(t);
        e->boolVal = (t.kind == TokenKind::KwTrue);
        return e;
    }
    case TokenKind::KwNone: {
        keel::discard(advance());
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::NoneLit;
        e->span = spanOf(t);
        return e;
    }
    case TokenKind::KwEnd: {
        keel::discard(advance());
        if (indexBracketDepth == 0u)
            errorAt(t, "nk:parse:end_outside_index",
                    "Blocks in .nk close with '}'; 'end' is only allowed inside '[...]'");
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::EndSentinel;
        e->span = spanOf(t);
        return e;
    }
    case TokenKind::KwFn:    return parseFnLit();
    case TokenKind::KwIf:    return parseIfExpr();
    case TokenKind::KwMatch: return parseMatchExpr();
    case TokenKind::KwTry:   return parseTryExpr();
    case TokenKind::LBracket:return parseMatLit();
    case TokenKind::Dot:
        if (isFieldIdent(peekKind(1u))) {
            keel::discard(advance());
            const Token vn = advance();
            ExprPtr e = make<Expr>();
            e->kind = ExprKind::ShortEnumLit;
            e->span = spanOf(t);
            e->strVal = keel::String::from(textOf(vn), alloc);
            return e;
        }
        break;
    case TokenKind::LParen: {
        keel::discard(advance());
        if (peekKind() == TokenKind::Dot && isFieldIdent(peekKind(1u))
            && peekKind(2u) == TokenKind::Assign) {
            ExprPtr e = make<Expr>();
            e->kind = ExprKind::StructLit;
            e->span = spanOf(t);
            while (!atEnd() && peekKind() != TokenKind::RParen) {
                if (peekKind() != TokenKind::Dot || !isFieldIdent(peekKind(1u))
                    || peekKind(2u) != TokenKind::Assign) {
                    errorHere("nk:parse:expected_named_field", "Expected '.field = expr' in struct literal");
                    break;
                }
                const Token dt = advance();
                const Token nm = advance();
                keel::discard(advance());
                CallArg f;
                f.span = spanOf(dt);
                f.name = keel::String::from(textOf(nm), alloc);
                f.value = parseExpr();
                e->structFields.push_back(keel::move(f));
                if (!match(TokenKind::Comma))
                    break;
                if (peekKind() == TokenKind::RParen)
                    break;
            }
            keel::discard(expect(TokenKind::RParen, "nk:parse:expected_rparen", "Expected ')' to close struct literal"));
            return e;
        }
        ExprPtr inner = parseExpr();
        keel::discard(expect(TokenKind::RParen, "nk:parse:expected_rparen", "Expected ')' to close expression"));
        return inner;
    }
    case TokenKind::Ident: {
        keel::discard(advance());
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::Ident;
        e->span = spanOf(t);
        e->strVal = keel::String::from(textOf(t), alloc);
        keel::u32 ltTok = 0u;
        if (tryParseExprTypeArgs(e->typeArgs, ltTok)) {
            e->genericLtToken = ltTok;
            if (e->typeArgs.size() >= 2u) {
                e->hasAmbiguousGeneric = true;
                activeAmbiguousGeneric = true;
            }
        }
        return e;
    }
    default:
        break;
    }
    const Token bad = advance();
    if (bad.kind != TokenKind::Error)
        errorAt(bad, "nk:parse:expected_expr", "Expected expression");
    return makeErrExpr(bad);
} // namespace

ExprPtr ParserState::parsePostfix()
{
    ExprPtr expr = parsePrimary();
    for (;;) {
        const Token t = peek();
        if (t.kind == TokenKind::Dot && isFieldIdent(peekKind(1u))) {
            keel::discard(advance());
            const Token nm = advance();
            ExprPtr fa = make<Expr>();
            fa->kind = ExprKind::FieldAccess;
            fa->span = spanOf(nm);
            fa->lhs = keel::move(expr);
            fa->strVal = keel::String::from(textOf(nm), alloc);
            keel::u32 ltTok = 0u;
            if (tryParseExprTypeArgs(fa->typeArgs, ltTok)) {
                fa->genericLtToken = ltTok;
                if (fa->typeArgs.size() >= 2u) {
                    fa->hasAmbiguousGeneric = true;
                    activeAmbiguousGeneric = true;
                }
            }
            expr = keel::move(fa);
            continue;
        }
        if (t.kind == TokenKind::LParen) {
            expr = parseCallPostfix(keel::move(expr), false);
            continue;
        }
        if (t.kind == TokenKind::DotLParen) {
            expr = parseCallPostfix(keel::move(expr), true);
            continue;
        }
        if (t.kind == TokenKind::LBracket) {
            if (expr && ((expr->kind == ExprKind::Ident || expr->kind == ExprKind::FieldAccess)
                         && !expr->typeArgs.empty())) {
                errorAt(t, "nk:parse:constructor_parens",
                        "Constructors always use parentheses: write 'mat<f64>(1, 2)' or 'list(1, 2)'");
            } else if (expr && expr->kind == ExprKind::Ident && expr->strVal.as_ref() == "list") {
                errorAt(t, "nk:parse:constructor_parens",
                        "Constructors always use parentheses: write 'list(1, 2)' instead of 'list[1, 2]'");
            }
            expr = parseIndexPostfix(keel::move(expr));
            continue;
        }
        if (t.kind == TokenKind::LBrace && expr && expr->kind == ExprKind::Ident
            && expr->strVal.as_ref() == "dict") {
            errorAt(t, "nk:parse:constructor_parens",
                    "Constructors always use parentheses: write 'dict(\"k\", 1)' instead of 'dict{\"k\": 1}'");
            break;
        }
        if (t.kind == TokenKind::Apostrophe || t.kind == TokenKind::DotApostrophe) {
            keel::discard(advance());
            ExprPtr u = make<Expr>();
            u->kind = ExprKind::Unary;
            u->span = spanOf(t);
            u->unaryOp = (t.kind == TokenKind::Apostrophe) ? UnaryOp::TransposeConj : UnaryOp::TransposeNonConj;
            u->lhs = keel::move(expr);
            expr = keel::move(u);
            continue;
        }
        break;
    }
    return expr;
}

ExprPtr ParserState::parseDeref()
{
    if (peekKind() == TokenKind::Star) {
        const Token op = advance();
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::Unary;
        e->span = spanOf(op);
        e->unaryOp = UnaryOp::Deref;
        e->lhs = parseDeref();
        return e;
    }
    return parsePostfix();
}

ExprPtr ParserState::parsePower()
{
    ExprPtr base = parseDeref();
    const TokenKind k = peekKind();
    if (k == TokenKind::Caret || k == TokenKind::DotCaret) {
        const Token op = advance();
        auto parseSignedDeref = [&](auto &self) -> ExprPtr {
            if (peekKind() == TokenKind::Minus || peekKind() == TokenKind::Plus) {
                const Token sg = advance();
                ExprPtr u = make<Expr>();
                u->kind = ExprKind::Unary;
                u->span = spanOf(sg);
                u->unaryOp = (sg.kind == TokenKind::Minus) ? UnaryOp::Neg : UnaryOp::Pos;
                u->lhs = self(self);
                return u;
            }
            return parseDeref();
        };
        ExprPtr rhs = parseSignedDeref(parseSignedDeref);
        ExprPtr b = make<Expr>();
        b->kind = ExprKind::Binary;
        b->span = spanOf(op);
        b->binaryOp = (k == TokenKind::Caret) ? BinaryOp::Pow : BinaryOp::ElemPow;
        b->lhs = keel::move(base);
        b->rhs = keel::move(rhs);
        if (peekKind() == TokenKind::Caret || peekKind() == TokenKind::DotCaret) {
            errorHere("nk:parse:nonassoc_power",
                      "Power operator is non-associative; add parentheses '(a ^ b) ^ c' or 'a ^ (b ^ c)'");
        }
        return b;
    }
    return base;
}

ExprPtr ParserState::parseUnary()
{
    const TokenKind k = peekKind();
    if (k == TokenKind::Minus || k == TokenKind::Plus
        || k == TokenKind::Bang || k == TokenKind::Amp) {
        const Token op = advance();
        ExprPtr e = make<Expr>();
        e->kind = ExprKind::Unary;
        e->span = spanOf(op);
        e->unaryOp = (k == TokenKind::Minus) ? UnaryOp::Neg
                   : (k == TokenKind::Plus)  ? UnaryOp::Pos
                   : (k == TokenKind::Bang)  ? UnaryOp::Not
                                               : UnaryOp::Borrow;
        e->lhs = parseUnary();
        return e;
    }
    return parsePower();
}

ExprPtr ParserState::parseMul()
{
    ExprPtr lhs = parseUnary();
    for (;;) {
        const TokenKind k = peekKind();
        BinaryOp op = BinaryOp::Mul;
        if (k == TokenKind::Star) op = BinaryOp::Mul;
        else if (k == TokenKind::Slash) op = BinaryOp::Div;
        else if (k == TokenKind::Backslash) op = BinaryOp::LeftDiv;
        else if (k == TokenKind::DotStar) op = BinaryOp::ElemMul;
        else if (k == TokenKind::DotSlash) op = BinaryOp::ElemDiv;
        else break;
        const Token ot = advance();
        ExprPtr b = make<Expr>();
        b->kind = ExprKind::Binary;
        b->span = spanOf(ot);
        b->binaryOp = op;
        b->lhs = keel::move(lhs);
        b->rhs = parseUnary();
        lhs = keel::move(b);
    }
    return lhs;
}

ExprPtr ParserState::parseAdd()
{
    ExprPtr lhs = parseMul();
    for (;;) {
        const TokenKind k = peekKind();
        if (k != TokenKind::Plus && k != TokenKind::Minus)
            break;
        const Token ot = advance();
        ExprPtr b = make<Expr>();
        b->kind = ExprKind::Binary;
        b->span = spanOf(ot);
        b->binaryOp = (k == TokenKind::Plus) ? BinaryOp::Add : BinaryOp::Sub;
        b->lhs = keel::move(lhs);
        b->rhs = parseMul();
        lhs = keel::move(b);
    }
    return lhs;
}

ExprPtr ParserState::parseRange()
{
    ExprPtr start = parseAdd();
    if (peekKind() != TokenKind::Colon)
        return start;
    const Token c1 = advance();
    ExprPtr second = parseAdd();
    ExprPtr r = make<Expr>();
    r->kind = ExprKind::Range;
    r->span = spanOf(c1);
    r->lhs = keel::move(start);
    if (peekKind() == TokenKind::Colon) {
        keel::discard(advance());
        r->mid = keel::move(second);
        r->rhs = parseAdd();
    } else {
        r->rhs = keel::move(second);
    }
    if (peekKind() == TokenKind::Colon) {
        errorHere("nk:parse:invalid_range",
                  "Range expression allows at most two ':' separators ('start:stop' or 'start:step:stop')");
        while (match(TokenKind::Colon))
            keel::discard(parseAdd());
    }
    return r;
}

ExprPtr ParserState::parseCompare()
{
    ExprPtr lhs = parseRange();
    const TokenKind k = peekKind();
    if ((k == TokenKind::Lt && peekKind(1u) == TokenKind::Lt)
        || (k == TokenKind::Gt && peekKind(1u) == TokenKind::Gt)) {
        const Token op = advance();
        const bool isLeft = (k == TokenKind::Lt);
        keel::discard(advance());
        errorAt(op, "nk:parse:bitshift_operator",
                isLeft ? "Bitshift '<<' does not exist in .nk; use 'bitshl(x, k)'"
                       : "Bitshift '>>' does not exist in .nk; use 'bitshr(x, k)'");
        ExprPtr rhs = parseRange();
        ExprPtr b = make<Expr>();
        b->kind = ExprKind::ErrorExpr;
        b->span = spanOf(op);
        b->lhs = keel::move(lhs);
        b->rhs = keel::move(rhs);
        return b;
    }
    if (k == TokenKind::Ident && textOf(peek()) == "is") {
        const Token op = advance();
        errorAt(op, "nk:parse:is_operator", "Use 'isa<T>(x)' instead of 'x is T'");
        keel::discard(parseRange());
        return makeErrExpr(op);
    }
    BinaryOp op = BinaryOp::Eq;
    if (k == TokenKind::Lt) op = BinaryOp::Lt;
    else if (k == TokenKind::Le) op = BinaryOp::Le;
    else if (k == TokenKind::Gt) op = BinaryOp::Gt;
    else if (k == TokenKind::Ge) op = BinaryOp::Ge;
    else if (k == TokenKind::EqEq) op = BinaryOp::Eq;
    else if (k == TokenKind::BangEq) op = BinaryOp::Ne;
    else return lhs;
    const Token ot = advance();
    ExprPtr b = make<Expr>();
    b->kind = ExprKind::Binary;
    b->span = spanOf(ot);
    b->binaryOp = op;
    b->lhs = keel::move(lhs);
    b->rhs = parseRange();
    const TokenKind k2 = peekKind();
    if (k2 == TokenKind::Lt || k2 == TokenKind::Le || k2 == TokenKind::Gt
        || k2 == TokenKind::Ge || k2 == TokenKind::EqEq || k2 == TokenKind::BangEq) {
        errorHere("nk:parse:chained_comparison",
                  "Comparison operators are non-associative; write '0 < x & x < 1' or '0 < x && x < 1'");
    }
    return b;
}

ExprPtr ParserState::parseElemAnd()
{
    ExprPtr lhs = parseCompare();
    while (peekKind() == TokenKind::Amp) {
        const Token ot = advance();
        ExprPtr b = make<Expr>();
        b->kind = ExprKind::Binary;
        b->span = spanOf(ot);
        b->binaryOp = BinaryOp::ElemAnd;
        b->lhs = keel::move(lhs);
        b->rhs = parseCompare();
        lhs = keel::move(b);
    }
    return lhs;
}

ExprPtr ParserState::parseElemOr()
{
    ExprPtr lhs = parseElemAnd();
    while (peekKind() == TokenKind::Pipe) {
        const Token ot = advance();
        ExprPtr b = make<Expr>();
        b->kind = ExprKind::Binary;
        b->span = spanOf(ot);
        b->binaryOp = BinaryOp::ElemOr;
        b->lhs = keel::move(lhs);
        b->rhs = parseElemAnd();
        lhs = keel::move(b);
    }
    return lhs;
}

ExprPtr ParserState::parseLogicAnd()
{
    ExprPtr lhs = parseElemOr();
    while (peekKind() == TokenKind::AmpAmp) {
        const Token ot = advance();
        ExprPtr b = make<Expr>();
        b->kind = ExprKind::Binary;
        b->span = spanOf(ot);
        b->binaryOp = BinaryOp::ShortAnd;
        b->lhs = keel::move(lhs);
        b->rhs = parseElemOr();
        lhs = keel::move(b);
    }
    return lhs;
}

ExprPtr ParserState::parseLogicOr()
{
    ExprPtr lhs = parseLogicAnd();
    while (peekKind() == TokenKind::PipePipe) {
        const Token ot = advance();
        ExprPtr b = make<Expr>();
        b->kind = ExprKind::Binary;
        b->span = spanOf(ot);
        b->binaryOp = BinaryOp::ShortOr;
        b->lhs = keel::move(lhs);
        b->rhs = parseLogicAnd();
        lhs = keel::move(b);
    }
    return lhs;
}

ExprPtr ParserState::parseExpr()
{
    return parseLogicOr();
}

} // namespace numkit::nk_lang
