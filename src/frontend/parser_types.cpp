#include "parser_internal.hpp"

namespace numkit::nk_lang {

bool ParserState::isCompoundAssignOp(TokenKind k, CompoundOp &outOp) const noexcept
{
    switch (k) {
    case TokenKind::PlusEq:     outOp = CompoundOp::AddEq;     return true;
    case TokenKind::MinusEq:    outOp = CompoundOp::SubEq;     return true;
    case TokenKind::StarEq:     outOp = CompoundOp::MulEq;     return true;
    case TokenKind::SlashEq:    outOp = CompoundOp::DivEq;     return true;
    case TokenKind::DotStarEq:  outOp = CompoundOp::ElemMulEq; return true;
    case TokenKind::DotSlashEq: outOp = CompoundOp::ElemDivEq; return true;
    case TokenKind::DotCaretEq: outOp = CompoundOp::ElemPowEq; return true;
    case TokenKind::AmpEq:      outOp = CompoundOp::AndEq;     return true;
    case TokenKind::PipeEq:     outOp = CompoundOp::OrEq;      return true;
    default: return false;
    }
}

bool ParserState::canContinueAfterTypeArgs(TokenKind k) const noexcept
{
    switch (k) {
    case TokenKind::Dot:
    case TokenKind::LParen:
    case TokenKind::DotLParen:
    case TokenKind::LBracket:
    case TokenKind::Apostrophe:
    case TokenKind::DotApostrophe:
    case TokenKind::Star:
    case TokenKind::Slash:
    case TokenKind::Backslash:
    case TokenKind::DotStar:
    case TokenKind::DotSlash:
    case TokenKind::Caret:
    case TokenKind::DotCaret:
    case TokenKind::Plus:
    case TokenKind::Minus:
    case TokenKind::Colon:
    case TokenKind::Amp:
    case TokenKind::Pipe:
    case TokenKind::AmpAmp:
    case TokenKind::PipePipe:
    case TokenKind::EqEq:
    case TokenKind::BangEq:
    case TokenKind::Comma:
    case TokenKind::Semicolon:
    case TokenKind::RParen:
    case TokenKind::RBracket:
    case TokenKind::RBrace:
    case TokenKind::EndOfFile:
        return true;
    default:
        return false;
    }
}

TypeOrDim ParserState::parseTypeOrDim(bool allowSplitGe)
{
    TypeOrDim td;
    const Token t = peek();
    td.span = spanOf(t);
    if (t.kind == TokenKind::Underscore) {
        keel::discard(advance());
        td.kind = TypeOrDimKind::Wildcard;
        return td;
    }
    if (t.kind == TokenKind::IntLit) {
        keel::discard(advance());
        td.kind = TypeOrDimKind::IntDim;
        if (!parseIntLiteral(t, src, td.intDim))
            errorAt(t, "nk:parse:invalid_dim", "Invalid integer dimension in type argument");
        return td;
    }
    td.kind = TypeOrDimKind::Type;
    td.typeArg = parseType(allowSplitGe);
    return td;
}

TypePtr ParserState::parseType(bool allowSplitGe)
{
    const Token start = peek();
    if (start.kind == TokenKind::KwNone) {
        keel::discard(advance());
        TypePtr ty = make<Type>();
        ty->kind = TypeKind::NoneType;
        ty->span = spanOf(start);
        return ty;
    }
    if (start.kind == TokenKind::KwRef) {
        keel::discard(advance());
        TypePtr ty = make<Type>();
        ty->kind = TypeKind::Ref;
        ty->span = spanOf(start);
        if (match(TokenKind::Lt)) {
            ty->innerType = parseType(true);
            if (!ty->innerType)
                errorHere("nk:parse:expected_type", "Expected type inside 'ref<...>'");
            if (!consumeTypeCloseGt(allowSplitGe))
                errorHere("nk:parse:expected_gt", "Expected '>' to close 'ref<...>'");
        }
        return ty;
    }
    if (start.kind == TokenKind::KwFn) {
        keel::discard(advance());
        TypePtr ty = make<Type>();
        ty->kind = TypeKind::Fn;
        ty->span = spanOf(start);
        if (match(TokenKind::LParen)) {
            ty->hasExplicitParams = true;
            if (!match(TokenKind::RParen)) {
                for (;;) {
                    FnTypeParam p;
                    const Token pt = peek();
                    p.span = spanOf(pt);
                    if ((pt.kind == TokenKind::Ident || pt.kind == TokenKind::Underscore)
                        && peekKind(1u) == TokenKind::Colon) {
                        keel::discard(advance());
                        keel::discard(advance());
                        p.name = keel::String::from(textOf(pt), alloc);
                    }
                    p.type = parseType(true);
                    if (!p.type) {
                        errorHere("nk:parse:expected_type", "Expected parameter type in 'fn(...)'");
                        break;
                    }
                    ty->fnParams.push_back(keel::move(p));
                    if (!match(TokenKind::Comma))
                        break;
                    if (peekKind() == TokenKind::RParen)
                        break;
                }
                keel::discard(expect(TokenKind::RParen, "nk:parse:expected_rparen",
                                     "Expected ')' to close 'fn(...)' parameter list"));
            }
            keel::discard(parseReturnTypes(ty->returnTypes));
        }
        return ty;
    }
    if (start.kind == TokenKind::Ident) {
        keel::discard(advance());
        TypePtr ty = make<Type>();
        ty->kind = TypeKind::Named;
        ty->span = spanOf(start);
        ty->path.push_back(keel::String::from(textOf(start), alloc));
        while (peekKind() == TokenKind::Dot && isFieldIdent(peekKind(1u))) {
            keel::discard(advance());
            const Token seg = advance();
            ty->path.push_back(keel::String::from(textOf(seg), alloc));
        }
        if (match(TokenKind::Lt)) {
            if (consumeTypeCloseGt(allowSplitGe)) {
                errorHere("nk:parse:empty_type_args", "Type argument list '<...>' cannot be empty");
                return ty;
            }
            for (;;) {
                TypeOrDim arg = parseTypeOrDim(true);
                if (arg.kind == TypeOrDimKind::Type && !arg.typeArg) {
                    errorHere("nk:parse:expected_type_arg", "Expected type, integer dimension, or '_' in '<...>'");
                    break;
                }
                ty->args.push_back(keel::move(arg));
                if (!match(TokenKind::Comma))
                    break;
                if (peekKind() == TokenKind::Gt || (allowSplitGe && peekKind() == TokenKind::Ge))
                    break;
            }
            if (!consumeTypeCloseGt(allowSplitGe))
                errorHere("nk:parse:expected_gt", "Expected '>' to close type arguments");
        }
        return ty;
    }
    return {};
}

bool ParserState::parseTypeParams(keel::Array<TypeParam> &out)
{
    if (!match(TokenKind::Lt))
        return true;
    if (consumeTypeCloseGt(true)) {
        errorHere("nk:parse:empty_type_params", "Type parameter list '<...>' cannot be empty");
        return false;
    }
    for (;;) {
        const Token nt = peek();
        if (nt.kind != TokenKind::Ident) {
            errorHere("nk:parse:expected_type_param", "Expected type parameter name inside '<...>'");
            return false;
        }
        keel::discard(advance());
        TypeParam tp;
        tp.span = spanOf(nt);
        tp.name = keel::String::from(textOf(nt), alloc);
        if (match(TokenKind::Assign)) {
            tp.hasDefault = true;
            tp.defaultVal = parseTypeOrDim(true);
            if (tp.defaultVal.kind == TypeOrDimKind::Type && !tp.defaultVal.typeArg) {
                errorHere("nk:parse:expected_type_arg", "Expected default type or dimension after '='");
                return false;
            }
        }
        out.push_back(keel::move(tp));
        if (!match(TokenKind::Comma))
            break;
        if (peekKind() == TokenKind::Gt || peekKind() == TokenKind::Ge)
            break;
    }
    if (!consumeTypeCloseGt(true)) {
        errorHere("nk:parse:expected_gt", "Expected '>' to close type parameters");
        return false;
    }
    return true;
}

bool ParserState::tryParseExprTypeArgs(keel::Array<TypeOrDim> &out, keel::u32 &outLtTok)
{
    if (peekKind() != TokenKind::Lt || curIsSplitAssign)
        return false;
    const keel::u32 ltIdx = cur;
    if (isLtRejected(ltIdx))
        return false;

    const Checkpoint cp = save();
    const bool oldSpec = speculative;
    speculative = true;

    keel::discard(advance()); // '<'
    keel::Array<TypeOrDim> parsed(alloc);
    bool ok = true;
    if (peekKind() == TokenKind::Gt) {
        ok = false;
    } else {
        for (;;) {
            TypeOrDim td = parseTypeOrDim(true);
            if (td.kind == TypeOrDimKind::Type && !td.typeArg) {
                ok = false;
                break;
            }
            parsed.push_back(keel::move(td));
            if (!match(TokenKind::Comma))
                break;
            if (peekKind() == TokenKind::Gt)
                break;
        }
    }
    if (ok) {
        if (peekKind() == TokenKind::Gt) {
            keel::discard(advance());
            if (!canContinueAfterTypeArgs(peekKind()))
                ok = false;
        } else {
            ok = false; // Do NOT split outer `>=` in expression context.
        }
    }

    speculative = oldSpec;
    if (!ok || parsed.empty()) {
        restore(cp);
        return false;
    }
    out = keel::move(parsed);
    outLtTok = ltIdx;
    return true;
}

} // namespace numkit::nk_lang
