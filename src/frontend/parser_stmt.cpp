#include "parser_internal.hpp"

namespace numkit::nk_lang {

void ParserState::syncToStmtEnd()
{
    while (!atEnd()) {
        const TokenKind k = peekKind();
        if (k == TokenKind::Semicolon) { keel::discard(advance()); return; }
        if (k == TokenKind::RBrace || isStmtKeywordBoundary(k)) return;
        keel::discard(advance());
    }
}

bool ParserState::isSyntacticLValue(const Expr *e) noexcept
{
    if (!e) return false;
    if (e->kind == ExprKind::Ident || e->kind == ExprKind::FieldAccess)
        return e->typeArgs.empty();
    if (e->kind == ExprKind::Index)
        return true;
    if (e->kind == ExprKind::Unary && e->unaryOp == UnaryOp::Deref)
        return true;
    return false;
}

Block ParserState::parseBlock(bool allowTrailingExpr)
{
    Block blk;
    const Token lb = peek();
    blk.span = spanOf(lb);
    if (!expect(TokenKind::LBrace, "nk:parse:expected_lbrace", "Expected '{' to start block"))
        return blk;

    const bool prevInBlock = inBlock;
    inBlock = true;
    while (!atEnd() && peekKind() != TokenKind::RBrace) {
        const TokenKind k = peekKind();
        if (allowTrailingExpr && (k == TokenKind::KwIf || k == TokenKind::KwMatch || k == TokenKind::KwTry)) {
            const Token kw = peek();
            ExprPtr expr = (k == TokenKind::KwIf)    ? parseIfExpr(false)
                           : (k == TokenKind::KwMatch) ? parseMatchExpr(false)
                                                         : parseTryExpr();
            const bool isTrailing = (peekKind() == TokenKind::RBrace)
                && (k != TokenKind::KwIf || expr->hasElse)
                && (k != TokenKind::KwMatch || !expr->matchArms.empty());
            if (isTrailing) {
                blk.trailingExpr = keel::move(expr);
                break;
            }
            StmtPtr st = make<Stmt>();
            st->span = spanOf(kw);
            if (k == TokenKind::KwIf) {
                st->kind = StmtKind::If;
                st->ifBranches = keel::move(expr->ifBranches);
                st->elseBlock = keel::move(expr->elseBody);
            } else if (k == TokenKind::KwMatch) {
                st->kind = StmtKind::Match;
                st->expr = keel::move(expr->lhs);
                st->matchArms = keel::move(expr->matchArms);
            } else {
                st->kind = StmtKind::Try;
                st->block = keel::move(expr->body);
                st->catchVar = keel::move(expr->catchVar);
                st->elseBlock = keel::move(expr->elseBody);
            }
            blk.stmts.push_back(keel::move(st));
            continue;
        }
        if (allowTrailingExpr && !isStmtKeywordBoundary(k)
            && k != TokenKind::KwIf && k != TokenKind::KwMatch && k != TokenKind::KwTry
            && k != TokenKind::Semicolon) {
            const Checkpoint cp = save();
            const bool oldSpec = speculative;
            speculative = true;
            ExprPtr trail = parseExpr();
            const bool atClose = (peekKind() == TokenKind::RBrace);
            speculative = oldSpec;
            if (atClose && trail && trail->kind != ExprKind::ErrorExpr) {
                blk.trailingExpr = keel::move(trail);
                break;
            }
            restore(cp);
        }
        StmtPtr st = parseStmt();
        if (st) blk.stmts.push_back(keel::move(st));
    }
    inBlock = prevInBlock;
    keel::discard(expect(TokenKind::RBrace, "nk:parse:expected_rbrace", "Expected '}' to close block"));
    return blk;
}

StmtPtr ParserState::parseIfStmt()
{
    const Token kw = advance();
    StmtPtr st = make<Stmt>();
    st->kind = StmtKind::If;
    st->span = spanOf(kw);
    IfBranch b;
    b.span = spanOf(kw);
    b.cond = parseExpr();
    b.body = parseBlock(false);
    st->ifBranches.push_back(keel::move(b));
    while (match(TokenKind::KwElse)) {
        if (peekKind() == TokenKind::KwIf) {
            const Token eikw = advance();
            IfBranch eb;
            eb.span = spanOf(eikw);
            eb.cond = parseExpr();
            eb.body = parseBlock(false);
            st->ifBranches.push_back(keel::move(eb));
        } else {
            st->elseBlock = parseBlock(false);
            break;
        }
    }
    return st;
}

StmtPtr ParserState::parseMatchStmt()
{
    const Token kw = advance();
    StmtPtr st = make<Stmt>();
    st->kind = StmtKind::Match;
    st->span = spanOf(kw);
    st->expr = parseExpr();
    keel::discard(expect(TokenKind::LBrace, "nk:parse:expected_lbrace", "Expected '{' after match expression"));
    while (!atEnd() && peekKind() != TokenKind::RBrace) {
        MatchArm arm;
        if (!parseMatchArm(arm, false)) { syncToStmtEnd(); continue; }
        st->matchArms.push_back(keel::move(arm));
    }
    keel::discard(expect(TokenKind::RBrace, "nk:parse:expected_rbrace", "Expected '}' to close match"));
    return st;
}

StmtPtr ParserState::parseForStmt()
{
    const Token kw = advance();
    StmtPtr st = make<Stmt>();
    st->kind = StmtKind::For;
    st->span = spanOf(kw);
    const Token v1 = peek();
    if (v1.kind == TokenKind::Ident || v1.kind == TokenKind::Underscore) {
        keel::discard(advance());
        st->name = keel::String::from(textOf(v1), alloc);
    } else {
        errorHere("nk:parse:expected_ident", "Expected loop variable or '_' in 'for'");
    }
    if (match(TokenKind::Comma)) {
        const Token v2 = peek();
        if (v2.kind == TokenKind::Ident || v2.kind == TokenKind::Underscore) {
            keel::discard(advance());
            st->var2 = keel::String::from(textOf(v2), alloc);
        } else {
            errorHere("nk:parse:expected_ident", "Expected second loop variable or '_' in 'for'");
        }
    }
    keel::discard(expect(TokenKind::KwIn, "nk:parse:expected_in", "Expected 'in' in 'for' loop"));
    st->iterExpr = parseExpr();
    st->block = parseBlock(false);
    return st;
}

StmtPtr ParserState::parseWhileStmt()
{
    const Token kw = advance();
    StmtPtr st = make<Stmt>();
    st->kind = StmtKind::While;
    st->span = spanOf(kw);
    st->expr = parseExpr();
    st->block = parseBlock(false);
    return st;
}

StmtPtr ParserState::parseTryStmt()
{
    const Token kw = advance();
    StmtPtr st = make<Stmt>();
    st->kind = StmtKind::Try;
    st->span = spanOf(kw);
    st->block = parseBlock(false);
    keel::discard(expect(TokenKind::KwCatch, "nk:parse:expected_catch", "Expected 'catch' after 'try' block"));
    const Token cv = peek();
    if (cv.kind == TokenKind::Ident || cv.kind == TokenKind::Underscore) {
        keel::discard(advance());
        st->catchVar = keel::String::from(textOf(cv), alloc);
    } else {
        errorHere("nk:parse:expected_catch_var", "Expected identifier or '_' after 'catch'");
    }
    st->elseBlock = parseBlock(false);
    return st;
}

StmtPtr ParserState::parseDeferStmt()
{
    const Token kw = advance();
    StmtPtr st = make<Stmt>();
    st->kind = StmtKind::Defer;
    st->span = spanOf(kw);
    if (peekKind() == TokenKind::LBrace) {
        st->isBlock = true;
        st->block = parseBlock(false);
    } else {
        st->expr = parsePostfix();
        keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon",
                             "Expected ';' after deferred call"));
    }
    return st;
}

StmtPtr ParserState::parseReturnStmt()
{
    const Token kw = advance();
    StmtPtr st = make<Stmt>();
    st->kind = StmtKind::Return;
    st->span = spanOf(kw);
    if (!match(TokenKind::Semicolon)) {
        const bool oldAmbig = activeAmbiguousGeneric;
        activeAmbiguousGeneric = false;
        st->listMeta.listStartToken = cur;
        for (;;) {
            st->exprs.push_back(parseExpr());
            if (!match(TokenKind::Comma))
                break;
        }
        st->listMeta.listEndToken = cur;
        st->listMeta.hasAmbiguousGeneric = activeAmbiguousGeneric;
        activeAmbiguousGeneric = oldAmbig;
        keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon",
                             "Expected ';' after return statement"));
    }
    return st;
}

StmtPtr ParserState::parseExprOrAssignStmt()
{
    const Token start = peek();
    const TokenKind k1 = peekKind(1u);
    const TokenKind k2 = peekKind(2u);
    if ((start.kind == TokenKind::Ident)
        && ((k1 == TokenKind::Ident && textOf(start) != "return")
            || k1 == TokenKind::StringLit || k1 == TokenKind::RawStringLit
            || k1 == TokenKind::IntLit || k1 == TokenKind::FloatLit || k1 == TokenKind::ImagLit
            || (k1 == TokenKind::Apostrophe
                && (k2 == TokenKind::Ident || k2 == TokenKind::IntLit || k2 == TokenKind::FloatLit
                    || k2 == TokenKind::ImagLit || k2 == TokenKind::Apostrophe || k2 == TokenKind::Error))
            || (k1 == TokenKind::Error && textOf(peek(1u)).size() > 0u
                && textOf(peek(1u))[0] == '\''))) {
        const keel::StringRef s0 = textOf(start);
        if (s0 == "let" || s0 == "var") {
            errorAt(start, "nk:parse:let_var",
                    "In .nk there is no 'let'/'var'; use 'x = 1;' or 'x: f64 = 1;'");
            keel::discard(advance());
            return parseStmt();
        }
        if (s0 == "type" || s0 == "typedef") {
            errorAt(start, "nk:parse:type_keyword",
                    "No 'type'/'typedef' keyword in .nk; write 'Vec3 = mat<f64, 3, 1>;'");
            keel::discard(advance());
            return parseTopDefOrUse(false);
        }
        if (s0 == "switch") {
            errorAt(start, "nk:parse:switch_case",
                    "Use 'match x { .A { expr } _ { fallback } }' instead of 'switch'");
            keel::discard(advance());
            keel::discard(parseExpr());
            keel::discard(parseBlock(false));
            return make<Stmt>();
        }
        if (s0 == "private") {
            errorAt(start, "nk:parse:access_modifier",
                    "Module symbols are private by default; remove 'private'");
            keel::discard(advance());
            return parseTopDefOrUse(false);
        }
        errorAt(start, "nk:parse:command_syntax",
                "Command-syntax calls without parentheses are forbidden; write 'fn(\"arg\")'");
        syncToStmtEnd();
        return make<Stmt>();
    }

    // Diagnose misplaced top-level definitions inside `{ ... }` blocks.
    if (inBlock && start.kind == TokenKind::Ident) {
        if (k1 == TokenKind::Assign && k2 == TokenKind::Ident && textOf(peek(2u)) == "use"
            && peekKind(3u) == TokenKind::LParen) {
            errorAt(start, "nk:parse:top_level_only",
                    "'use(\"...\")' imports are only allowed at module top level");
            syncToStmtEnd();
            return make<Stmt>();
        }
        if (k1 == TokenKind::Assign && k2 == TokenKind::KwStruct) {
            errorAt(start, "nk:parse:top_level_only",
                    "Type aliases, structs, enums, and generic definitions are only allowed at module top level");
            const Token nm = advance();
            keel::discard(advance());
            keel::discard(parseStructDef(false, nm, keel::Array<TypeParam>(alloc)));
            return make<Stmt>();
        }
        if (k1 == TokenKind::Assign && k2 == TokenKind::KwEnum) {
            errorAt(start, "nk:parse:top_level_only",
                    "Type aliases, structs, enums, and generic definitions are only allowed at module top level");
            const Token nm = advance();
            keel::discard(advance());
            keel::discard(parseEnumDef(false, nm));
            return make<Stmt>();
        }
        if (k1 == TokenKind::Lt) {
            const Checkpoint cpTop = save();
            const bool oldSpec = speculative;
            speculative = true;
            keel::discard(advance());
            keel::Array<TypeParam> dummyTp(alloc);
            const bool isTopGen = parseTypeParams(dummyTp) && peekKind() == TokenKind::Assign;
            restore(cpTop);
            speculative = oldSpec;
            if (isTopGen) {
                errorAt(start, "nk:parse:top_level_only",
                        "Type aliases, structs, enums, and generic definitions are only allowed at module top level");
                keel::discard(parseTopDefOrUse(false));
                return make<Stmt>();
            }
        }
        if (k1 == TokenKind::Assign && (k2 == TokenKind::KwFn || k2 == TokenKind::KwRef)) {
            const Checkpoint cpTop = save();
            const bool oldSpec = speculative;
            speculative = true;
            keel::discard(advance());
            keel::discard(advance());
            TypePtr rhsTy = parseType(true);
            const bool isAlias = rhsTy && peekKind() == TokenKind::Semicolon
                && ((rhsTy->kind == TypeKind::Fn && rhsTy->hasExplicitParams)
                    || rhsTy->kind == TypeKind::Ref);
            restore(cpTop);
            speculative = oldSpec;
            if (isAlias) {
                errorAt(start, "nk:parse:top_level_only",
                        "Type aliases, structs, enums, and generic definitions are only allowed at module top level");
                keel::discard(parseTopDefOrUse(false));
                return make<Stmt>();
            }
        }
    }

    // Fast path for LocalFnStmt: `IDENT (":" Type)? "=" FnLit ";"?`
    if (start.kind == TokenKind::Ident && peekKind(1u) == TokenKind::Assign
        && peekKind(2u) == TokenKind::KwFn) {
        const Token nm = advance();
        keel::discard(advance());
        StmtPtr st = make<Stmt>();
        st->kind = StmtKind::FnDef;
        st->isLocal = true;
        st->span = spanOf(nm);
        st->name = keel::String::from(textOf(nm), alloc);
        st->expr = parseFnLit();
        keel::discard(match(TokenKind::Semicolon));
        return st;
    }

    // Check DeclOrRange / VarDecl / Typed Assign / Multi-Assign.
    if (start.kind == TokenKind::Ident && peekKind(1u) == TokenKind::Colon) {
        const Checkpoint cp = save();
        const bool oldSpec = speculative;
        speculative = true;
        keel::discard(advance()); // name
        keel::discard(advance()); // ':'
        TypePtr probeTy = parseType(true);
        const TokenKind after = peekKind();
        speculative = oldSpec;
        restore(cp);

        if (probeTy && (after == TokenKind::Semicolon
                        || (after == TokenKind::Assign && probeTy->kind == TypeKind::Fn))) {
            const Token nm = advance();
            keel::discard(advance()); // ':'
            TypePtr ty = parseType(true);
            if (after == TokenKind::Assign && peekKind(1u) == TokenKind::KwFn) {
                keel::discard(advance());
                StmtPtr st = make<Stmt>();
                st->kind = StmtKind::FnDef;
                st->isLocal = true;
                st->span = spanOf(nm);
                st->name = keel::String::from(textOf(nm), alloc);
                st->typeAnn = keel::move(ty);
                st->expr = parseFnLit();
                keel::discard(match(TokenKind::Semicolon));
                return st;
            }
            if (match(TokenKind::Semicolon)) {
                StmtPtr st = make<Stmt>();
                st->span = spanOf(nm);
                st->name = keel::String::from(textOf(nm), alloc);
                if (ty && ty->kind == TypeKind::Named && ty->args.empty()) {
                    st->kind = StmtKind::DeclOrRange;
                    st->typeAnn = keel::move(ty);
                    restore(cp);
                    speculative = true;
                    st->expr = parseRange();
                    speculative = oldSpec;
                    keel::discard(match(TokenKind::Semicolon));
                } else {
                    st->kind = StmtKind::VarDecl;
                    st->typeAnn = keel::move(ty);
                }
                return st;
            }
        }
    }

    // Try target list followed by '=' (multi-assign or single assign).
    auto validateTargets = [&](const keel::Array<AssignTarget> &tgts) {
        for (const auto &t : tgts) {
            if (t.kind != AssignTargetKind::LValue)
                continue;
            if (isSyntacticLValue(t.lvalue.get()))
                continue;
            Token tok{TokenKind::Error, t.span.line, t.span.col, t.span.offset, t.span.length};
            if (t.lvalue && t.lvalue->kind == ExprKind::MatLit) {
                errorAt(tok, "nk:parse:bracket_multi_assign",
                        "Multi-return assignment in .nk does not use '[...]'; write 'a, b = f(...);'");
            } else {
                errorAt(tok, "nk:parse:invalid_lvalue",
                        "Invalid assignment target; expected variable, field, index, or '*ptr'");
            }
        }
    };

    auto tryParseTarget = [&](AssignTarget &tgt) -> bool {
        const Token t0 = peek();
        tgt.span = spanOf(t0);
        if (t0.kind == TokenKind::Underscore
            && (peekKind(1u) == TokenKind::Assign || peekKind(1u) == TokenKind::Comma)) {
            keel::discard(advance());
            tgt.kind = AssignTargetKind::Discard;
            return true;
        }
        if (t0.kind == TokenKind::Ident && peekKind(1u) == TokenKind::Colon) {
            const Checkpoint tcp = save();
            const bool oldSpec = speculative;
            speculative = true;
            keel::discard(advance());
            keel::discard(advance());
            TypePtr probeTy = parseType(true);
            const TokenKind after = peekKind();
            speculative = oldSpec;
            restore(tcp);
            if (probeTy && (after == TokenKind::Assign || after == TokenKind::Comma)) {
                const Token nm = advance();
                keel::discard(advance());
                TypePtr ty = parseType(true);
                if (!ty) return false;
                tgt.kind = AssignTargetKind::TypedVar;
                tgt.varName = keel::String::from(textOf(nm), alloc);
                tgt.varType = keel::move(ty);
                return true;
            }
        }
        ExprPtr lv = parseExpr();
        if (!lv) return false;
        tgt.kind = AssignTargetKind::LValue;
        tgt.lvalue = keel::move(lv);
        return true;
    };

    const Checkpoint cp = save();
    keel::Array<AssignTarget> targets(alloc);
    AssignTarget first;
    const bool firstOk = tryParseTarget(first);
    if (firstOk && peekKind() == TokenKind::Comma) {
        targets.push_back(keel::move(first));
        while (match(TokenKind::Comma)) {
            AssignTarget next;
            if (!tryParseTarget(next)) break;
            targets.push_back(keel::move(next));
        }
        if (match(TokenKind::Assign)) {
            validateTargets(targets);
            StmtPtr st = make<Stmt>();
            st->kind = StmtKind::Assign;
            st->span = spanOf(start);
            st->targets = keel::move(targets);
            const bool oldAmbig = activeAmbiguousGeneric;
            activeAmbiguousGeneric = false;
            st->listMeta.listStartToken = cur;
            for (;;) {
                st->exprs.push_back(parseExpr());
                if (!match(TokenKind::Comma)) break;
            }
            st->listMeta.listEndToken = cur;
            st->listMeta.hasAmbiguousGeneric = activeAmbiguousGeneric;
            activeAmbiguousGeneric = oldAmbig;
            keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon",
                                 "Expected ';' after assignment"));
            return st;
        }
        restore(cp);
    } else if (firstOk && match(TokenKind::Assign)) {
        targets.push_back(keel::move(first));
        validateTargets(targets);
        StmtPtr st = make<Stmt>();
        st->kind = StmtKind::Assign;
        st->span = spanOf(start);
        st->targets = keel::move(targets);
        const bool oldAmbig = activeAmbiguousGeneric;
        activeAmbiguousGeneric = false;
        st->listMeta.listStartToken = cur;
        for (;;) {
            st->exprs.push_back(parseExpr());
            if (!match(TokenKind::Comma)) break;
        }
        st->listMeta.listEndToken = cur;
        st->listMeta.hasAmbiguousGeneric = activeAmbiguousGeneric;
        activeAmbiguousGeneric = oldAmbig;
        keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon",
                             "Expected ';' after assignment"));
        return st;
    } else {
        CompoundOp cop = CompoundOp::AddEq;
        if (firstOk && first.kind == AssignTargetKind::LValue && isCompoundAssignOp(peekKind(), cop)) {
            keel::discard(advance());
            if (!isSyntacticLValue(first.lvalue.get())) {
                Token tok{TokenKind::Error, first.span.line, first.span.col, first.span.offset, first.span.length};
                errorAt(tok, "nk:parse:invalid_lvalue",
                        "Invalid assignment target; expected variable, field, index, or '*ptr'");
            }
            StmtPtr st = make<Stmt>();
            st->kind = StmtKind::CompoundAssign;
            st->span = spanOf(start);
            st->compoundOp = cop;
            st->expr = keel::move(first.lvalue);
            st->iterExpr = parseExpr();
            keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon",
                                 "Expected ';' after compound assignment"));
            return st;
        }
        if (firstOk && first.kind == AssignTargetKind::LValue) {
            ExprPtr expr = keel::move(first.lvalue);
            if (expr && expr->kind == ExprKind::Call && peekKind() == TokenKind::LBrace) {
                StmtPtr st = make<Stmt>();
                st->kind = StmtKind::CallWithBlock;
                st->span = spanOf(start);
                st->expr = keel::move(expr);
                st->block = parseBlock(false);
                return st;
            }
            StmtPtr st = make<Stmt>();
            st->kind = StmtKind::Expr;
            st->span = spanOf(start);
            st->expr = keel::move(expr);
            if (!match(TokenKind::Semicolon)) {
                errorHere("nk:parse:expected_semicolon", "Expected ';' after expression statement");
                syncToStmtEnd();
            }
            return st;
        }
        restore(cp);
    }
    const Token bad = advance();
    if (bad.kind != TokenKind::Error)
        errorAt(bad, "nk:parse:expected_stmt", "Expected statement");
    syncToStmtEnd();
    return make<Stmt>();
}

StmtPtr ParserState::parseStmt()
{
    switch (peekKind()) {
    case TokenKind::Semicolon:  keel::discard(advance()); return make<Stmt>();
    case TokenKind::KwIf:       return parseIfStmt();
    case TokenKind::KwMatch:    return parseMatchStmt();
    case TokenKind::KwFor:      return parseForStmt();
    case TokenKind::KwWhile:    return parseWhileStmt();
    case TokenKind::KwTry:      return parseTryStmt();
    case TokenKind::KwDefer:    return parseDeferStmt();
    case TokenKind::KwReturn:   return parseReturnStmt();
    case TokenKind::KwBreak: {
        const Token t = advance();
        keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon", "Expected ';' after 'break'"));
        StmtPtr st = make<Stmt>(); st->kind = StmtKind::Break; st->span = spanOf(t); return st;
    }
    case TokenKind::KwContinue: {
        const Token t = advance();
        keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon", "Expected ';' after 'continue'"));
        StmtPtr st = make<Stmt>(); st->kind = StmtKind::Continue; st->span = spanOf(t); return st;
    }
    case TokenKind::KwPub: {
        errorHere("nk:parse:top_level_only",
                  "'pub' is only allowed at module top level");
        keel::discard(advance());
        return parseStmt();
    }
    case TokenKind::KwStruct:
    case TokenKind::KwEnum: {
        errorHere("nk:parse:top_level_only",
                  "'pub', 'struct', 'enum', and 'use(...)' are only allowed at module top level");
        keel::discard(advance());
        syncToStmtEnd();
        return make<Stmt>();
    }
    default:
        return parseExprOrAssignStmt();
    }
}

} // namespace numkit::nk_lang
