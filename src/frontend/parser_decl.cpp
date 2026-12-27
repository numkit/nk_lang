#include "parser_internal.hpp"

namespace numkit::nk_lang {

StmtPtr ParserState::parseStructDef(bool isPub, const Token &nameTok, keel::Array<TypeParam> &&tparams)
{
    keel::discard(advance()); // 'struct'
    StmtPtr st = make<Stmt>();
    st->kind = StmtKind::StructDef;
    st->span = spanOf(nameTok);
    st->isPub = isPub;
    st->name = keel::String::from(textOf(nameTok), alloc);
    st->typeParams = keel::move(tparams);

    keel::discard(expect(TokenKind::LBrace, "nk:parse:expected_lbrace", "Expected '{' to start struct body"));
    while (!atEnd() && peekKind() != TokenKind::RBrace) {
        if (match(TokenKind::Semicolon)) continue;
        if (peekKind() == TokenKind::KwPub) {
            errorHere("nk:parse:pub_in_struct",
                      "All struct fields and methods are open; remove 'pub' (allowed only at module top level)");
            keel::discard(advance());
            continue;
        }
        if (!isFieldIdent(peekKind())) {
            errorHere("nk:parse:expected_member", "Expected field or method name inside struct");
            syncToStmtEnd();
            continue;
        }
        const Token mt = advance();
        if (peekKind() == TokenKind::Colon) {
            keel::discard(advance());
            StructFieldDecl f;
            f.span = spanOf(mt);
            f.name = keel::String::from(textOf(mt), alloc);
            f.type = parseType(true);
            if (!f.type) errorHere("nk:parse:expected_type", "Expected field type after ':'");
            if (match(TokenKind::Assign)) {
                if (peekKind() == TokenKind::KwFn) {
                    errorHere("nk:parse:typed_fn_lit_in_struct",
                              "Remove ': fn(...)' to declare a method, or pass a named function as default callback");
                }
                f.defaultExpr = parseExpr();
            }
            keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon",
                                 "Expected ';' after struct field declaration"));
            st->structFields.push_back(keel::move(f));
        } else if (peekKind() == TokenKind::Lt || peekKind() == TokenKind::Assign) {
            StructMethodDecl m;
            m.span = spanOf(mt);
            m.name = keel::String::from(textOf(mt), alloc);
            if (peekKind() == TokenKind::Lt)
                keel::discard(parseTypeParams(m.typeParams));
            keel::discard(expect(TokenKind::Assign, "nk:parse:expected_assign", "Expected '=' in struct member"));
            if (peekKind() != TokenKind::KwFn) {
                errorHere("nk:parse:untyped_struct_field",
                          "Struct data fields require explicit type annotation ': Type'");
                keel::discard(parseExpr());
                keel::discard(match(TokenKind::Semicolon));
                continue;
            }
            m.fnLit = parseFnLit();
            keel::discard(match(TokenKind::Semicolon));
            st->structMethods.push_back(keel::move(m));
        } else {
            errorHere("nk:parse:expected_colon_or_assign", "Expected ': Type' or '= fn(...) { ... }' in struct");
            syncToStmtEnd();
        }
    }
    keel::discard(expect(TokenKind::RBrace, "nk:parse:expected_rbrace", "Expected '}' to close struct body"));
    keel::discard(match(TokenKind::Semicolon));
    return st;
}

StmtPtr ParserState::parseEnumDef(bool isPub, const Token &nameTok)
{
    keel::discard(advance()); // 'enum'
    StmtPtr st = make<Stmt>();
    st->kind = StmtKind::EnumDef;
    st->span = spanOf(nameTok);
    st->isPub = isPub;
    st->name = keel::String::from(textOf(nameTok), alloc);
    if (match(TokenKind::Lt)) {
        st->enumBaseType = parseType(true);
        if (!st->enumBaseType) errorHere("nk:parse:expected_type", "Expected integer base type in 'enum<IntType>'");
        if (!consumeTypeCloseGt(true)) errorHere("nk:parse:expected_gt", "Expected '>' to close 'enum<...>'");
    }
    keel::discard(expect(TokenKind::LBrace, "nk:parse:expected_lbrace", "Expected '{' to start enum body"));
    while (!atEnd() && peekKind() != TokenKind::RBrace) {
        if (match(TokenKind::Semicolon)) continue;
        if (peekKind() == TokenKind::KwPub) {
            errorHere("nk:parse:pub_in_struct", "Remove 'pub' inside 'enum'");
            keel::discard(advance());
            continue;
        }
        if (!isFieldIdent(peekKind())) {
            errorHere("nk:parse:expected_variant", "Expected enum variant name");
            syncToStmtEnd();
            continue;
        }
        const Token vt = advance();
        EnumVariantDecl v;
        v.span = spanOf(vt);
        v.name = keel::String::from(textOf(vt), alloc);
        if (match(TokenKind::Assign)) {
            v.hasExplicitValue = true;
            if (peekKind() == TokenKind::Plus || peekKind() == TokenKind::Minus) {
                v.isNegative = (advance().kind == TokenKind::Minus);
            }
            const Token nt = peek();
            if (nt.kind == TokenKind::IntLit) {
                keel::discard(advance());
                if (!parseIntLiteral(nt, src, v.magnitudeBits))
                    errorAt(nt, "nk:parse:invalid_number", "Invalid enum discriminant integer");
            } else {
                errorHere("nk:parse:expected_int", "Expected integer literal for enum variant value");
            }
        }
        keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon",
                             "Expected ';' after enum variant"));
        st->enumVariants.push_back(keel::move(v));
    }
    keel::discard(expect(TokenKind::RBrace, "nk:parse:expected_rbrace", "Expected '}' to close enum body"));
    keel::discard(match(TokenKind::Semicolon));
    return st;
}

StmtPtr ParserState::parseTopDefOrUse(bool isPub)
{
    const Token nm = peek();
    if (nm.kind == TokenKind::KwFn || nm.kind == TokenKind::KwStruct || nm.kind == TokenKind::KwEnum) {
        errorAt(nm, "nk:parse:pub_keyword_order",
                "Put the name left of '=': write 'pub f = fn() { ... }', 'pub S = struct { ... }', 'pub E = enum { ... }'");
        keel::discard(advance());
        if (peekKind() == TokenKind::Ident) {
            const Token id = advance();
            if (nm.kind == TokenKind::KwStruct) return parseStructDef(isPub, id, keel::Array<TypeParam>(alloc));
            if (nm.kind == TokenKind::KwEnum) return parseEnumDef(isPub, id);
            StmtPtr st = make<Stmt>();
            st->kind = StmtKind::FnDef; st->isPub = isPub; st->span = spanOf(id);
            st->name = keel::String::from(textOf(id), alloc);
            keel::Array<Param> params(alloc);
            keel::discard(parseParamList(params));
            keel::Array<TypePtr> rts(alloc);
            keel::discard(parseReturnTypes(rts));
            keel::discard(parseBlock(false));
            return st;
        }
        syncToStmtEnd();
        return make<Stmt>();
    }
    if (nm.kind != TokenKind::Ident) {
        errorHere("nk:parse:expected_ident", "Expected symbol name after 'pub'");
        syncToStmtEnd();
        return make<Stmt>();
    }

    const Checkpoint cp = save();
    keel::discard(advance());
    keel::Array<TypeParam> tparams(alloc);
    const bool hasTp = (peekKind() == TokenKind::Lt);
    if (hasTp) {
        const bool oldSpec = speculative;
        speculative = true;
        const bool okTp = parseTypeParams(tparams) && peekKind() == TokenKind::Assign;
        speculative = oldSpec;
        if (!okTp) {
            restore(cp);
            return parseStmt();
        }
    }
    TypePtr typeAnn;
    if (!hasTp && peekKind() == TokenKind::Colon) {
        const bool oldSpec = speculative;
        speculative = true;
        keel::discard(advance());
        typeAnn = parseType(true);
        const bool okAnn = typeAnn && peekKind() == TokenKind::Assign;
        speculative = oldSpec;
        if (!okAnn) {
            restore(cp);
            return parseStmt();
        }
    }
    if (!match(TokenKind::Assign)) {
        restore(cp);
        return parseStmt();
    }

    if (peekKind() == TokenKind::KwStruct) return parseStructDef(isPub, nm, keel::move(tparams));
    if (peekKind() == TokenKind::KwEnum && !hasTp && !typeAnn) return parseEnumDef(isPub, nm);
    if (peekKind() == TokenKind::Ident && textOf(peek()) == "use"
        && peekKind(1u) == TokenKind::LParen && !hasTp && !typeAnn) {
        keel::discard(advance());
        keel::discard(advance());
        StmtPtr st = make<Stmt>();
        st->kind = StmtKind::Use;
        st->isPub = isPub;
        st->span = spanOf(nm);
        st->name = keel::String::from(textOf(nm), alloc);
        const Token pt = peek();
        if (pt.kind == TokenKind::StringLit || pt.kind == TokenKind::RawStringLit) {
            keel::discard(advance());
            keel::String err(alloc);
            if (!decodeStringLiteral(pt, src, st->usePath, err, alloc))
                errorAt(pt, "nk:lex:invalid_escape", err.as_ref());
        } else {
            errorHere("nk:parse:expected_string", "Expected string literal path in use(\"...\")");
        }
        keel::discard(expect(TokenKind::RParen, "nk:parse:expected_rparen", "Expected ')' to close use(...)"));
        while (peekKind() == TokenKind::Dot && isFieldIdent(peekKind(1u))) {
            keel::discard(advance());
            const Token seg = advance();
            st->useMemberPath.push_back(keel::String::from(textOf(seg), alloc));
        }
        keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon", "Expected ';' after use(...)"));
        return st;
    }
    if (peekKind() == TokenKind::KwFn && (hasTp || typeAnn || peekKind(1u) == TokenKind::LParen)) {
        const Checkpoint fnCp = save();
        const bool oldSpec = speculative;
        speculative = true;
        keel::discard(advance()); // 'fn'
        bool isLit = false;
        if (match(TokenKind::LParen)) {
            keel::i32 depth = 1;
            while (!atEnd() && depth > 0) {
                const TokenKind k = advance().kind;
                if (k == TokenKind::LParen) ++depth;
                else if (k == TokenKind::RParen) --depth;
            }
            keel::Array<TypePtr> dummyRt(alloc);
            keel::discard(parseReturnTypes(dummyRt));
            isLit = (peekKind() == TokenKind::LBrace);
        }
        restore(fnCp);
        speculative = oldSpec;
        if (isLit) {
            StmtPtr st = make<Stmt>();
            st->kind = StmtKind::FnDef;
            st->isPub = isPub;
            st->isLocal = false;
            st->span = spanOf(nm);
            st->name = keel::String::from(textOf(nm), alloc);
            st->typeParams = keel::move(tparams);
            st->typeAnn = keel::move(typeAnn);
            st->expr = parseFnLit();
            keel::discard(match(TokenKind::Semicolon));
            return st;
        }
    }

    if (!typeAnn) {
        const Checkpoint rhsCp = save();
        const bool oldSpec = speculative;
        speculative = true;
        TypePtr rhsTy = parseType(true);
        const bool isTypeEnd = rhsTy && peekKind() == TokenKind::Semicolon
            && (hasTp || rhsTy->kind != TypeKind::NoneType);
        speculative = oldSpec;
        if (isTypeEnd) {
            keel::discard(advance());
            const bool isPlainPath = (rhsTy->kind == TypeKind::Named && !hasTp);
            StmtPtr st = make<Stmt>();
            st->span = spanOf(nm);
            st->isPub = isPub;
            st->name = keel::String::from(textOf(nm), alloc);
            st->typeParams = keel::move(tparams);
            if (isPlainPath) {
                st->kind = StmtKind::AssignOrAlias;
                st->typeAnn = keel::move(rhsTy);
                restore(rhsCp);
                speculative = true;
                st->expr = parseExpr();
                speculative = oldSpec;
                keel::discard(match(TokenKind::Semicolon));
            } else {
                st->kind = StmtKind::TypeAlias;
                st->typeAnn = keel::move(rhsTy);
            }
            return st;
        }
        restore(rhsCp);
    }

    if (isPub) {
        StmtPtr st = make<Stmt>();
        st->kind = StmtKind::PubConst;
        st->isPub = true;
        st->span = spanOf(nm);
        st->name = keel::String::from(textOf(nm), alloc);
        st->typeAnn = keel::move(typeAnn);
        st->expr = parseExpr();
        keel::discard(expect(TokenKind::Semicolon, "nk:parse:expected_semicolon",
                             "Expected ';' after pub constant declaration"));
        return st;
    }

    restore(cp);
    return parseStmt();
}

StmtPtr ParserState::parseModuleItem()
{
    if (match(TokenKind::Semicolon)) return make<Stmt>();
    if (match(TokenKind::KwPub)) return parseTopDefOrUse(true);
    if (peekKind() == TokenKind::Ident) return parseTopDefOrUse(false);
    return parseStmt();
}

Module ParserState::parseModule()
{
    Module m;
    while (!atEnd()) {
        StmtPtr it = parseModuleItem();
        if (it && it->kind != StmtKind::Empty)
            m.items.push_back(keel::move(it));
    }
    return m;
}

ParseResult parseTokens(keel::StringRef source, keel::Array<Token> &&tokens,
                            keel::Array<Diagnostic> &&lexDiags, keel::Allocator *alloc)
{
    keel::Allocator *a = alloc ? alloc : keel::default_allocator();
    ParseResult res;
    res.tokens = keel::move(tokens);
    const keel::u32 stop = res.tokens.empty() ? 0u : keel::as<keel::u32>(res.tokens.size() - 1u);
    ParserState st(source, res.tokens.as_ref(), stop, keel::ArrayRef<keel::u32>{}, a);
    res.module = st.parseModule();
    res.diagnostics = keel::move(lexDiags);
    for (auto &d : st.diags)
        res.diagnostics.push_back(keel::move(d));
    return res;
}

ParseResult parseModule(keel::StringRef source, keel::Allocator *alloc)
{
    LexResult lr = lexSource(source, alloc);
    return parseTokens(source, keel::move(lr.tokens), keel::move(lr.diagnostics), alloc);
}

bool reparseExprList(keel::StringRef source, keel::ArrayRef<Token> tokens,
                       keel::u32 listStartToken, keel::u32 listEndToken,
                       keel::ArrayRef<keel::u32> rejectedLtTokens,
                       keel::Array<ExprPtr> &outExprs,
                       keel::Array<Diagnostic> &outDiags,
                       keel::Allocator *alloc)
{
    keel::Allocator *a = alloc ? alloc : keel::default_allocator();
    outExprs = keel::Array<ExprPtr>(a);
    outDiags = keel::Array<Diagnostic>(a);
    const keel::u32 stop = keel::min<keel::u32>(listEndToken, keel::as<keel::u32>(tokens.size()));
    ParserState st(source, tokens, stop, rejectedLtTokens, a);
    st.cur = keel::min<keel::u32>(listStartToken, stop);
    while (!st.atEnd()) {
        if (st.peekKind() == TokenKind::Colon) {
            const Token ct = st.advance();
            ExprPtr c = st.make<Expr>();
            c->kind = ExprKind::ColonAll;
            c->span = st.spanOf(ct);
            outExprs.push_back(keel::move(c));
        } else {
            outExprs.push_back(st.parseExpr());
        }
        if (!st.match(TokenKind::Comma))
            break;
    }
    outDiags = keel::move(st.diags);
    return outDiags.empty();
}

bool reparseCallArgRow(keel::StringRef source, keel::ArrayRef<Token> tokens,
                         keel::u32 listStartToken, keel::u32 listEndToken,
                         keel::ArrayRef<keel::u32> rejectedLtTokens,
                         keel::Array<CallArg> &outArgs,
                         keel::Array<Diagnostic> &outDiags,
                         keel::Allocator *alloc)
{
    keel::Allocator *a = alloc ? alloc : keel::default_allocator();
    outArgs = keel::Array<CallArg>(a);
    outDiags = keel::Array<Diagnostic>(a);
    const keel::u32 stop = keel::min<keel::u32>(listEndToken, keel::as<keel::u32>(tokens.size()));
    ParserState st(source, tokens, stop, rejectedLtTokens, a);
    st.cur = keel::min<keel::u32>(listStartToken, stop);
    CallArgRow row;
    bool hitBoundary = false;
    keel::discard(st.parseCallArgRow(row, hitBoundary));
    outArgs = keel::move(row.args);
    outDiags = keel::move(st.diags);
    return outDiags.empty() && !hitBoundary;
}

} // namespace numkit::nk_lang
