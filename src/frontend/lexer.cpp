#include <numkit/nk_lang/lexer.hpp>

#include <keel/format.h>
#include <keel/number.h>

namespace numkit::nk_lang {
namespace {

[[nodiscard]] inline bool isAsciiAlpha(char c) noexcept
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

[[nodiscard]] inline bool isAsciiDigit(char c) noexcept
{
    return c >= '0' && c <= '9';
}

[[nodiscard]] inline bool isHexDigit(char c) noexcept
{
    return isAsciiDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

[[nodiscard]] inline bool isBinDigit(char c) noexcept
{
    return c == '0' || c == '1';
}

[[nodiscard]] inline bool isIdentStart(char c) noexcept
{
    return isAsciiAlpha(c) || c == '_';
}

[[nodiscard]] inline bool isIdentCont(char c) noexcept
{
    return isAsciiAlpha(c) || isAsciiDigit(c) || c == '_';
}

[[maybe_unused]] [[nodiscard]] inline keel::u32 hexVal(char c) noexcept
{
    if (c >= '0' && c <= '9') return keel::as<keel::u32>(c - '0');
    if (c >= 'a' && c <= 'f') return keel::as<keel::u32>(10 + (c - 'a'));
    return keel::as<keel::u32>(10 + (c - 'A'));
}

[[nodiscard]] inline bool allowsPostfixTranspose(TokenKind prev) noexcept
{
    switch (prev) {
    case TokenKind::Ident:
    case TokenKind::KwEnd:
    case TokenKind::IntLit:
    case TokenKind::FloatLit:
    case TokenKind::ImagLit:
    case TokenKind::RParen:
    case TokenKind::RBracket:
    case TokenKind::Apostrophe:
    case TokenKind::DotApostrophe:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] TokenKind keywordKind(keel::StringRef text) noexcept
{
    if (text == "_")        return TokenKind::Underscore;
    if (text == "pub")      return TokenKind::KwPub;
    if (text == "struct")   return TokenKind::KwStruct;
    if (text == "enum")     return TokenKind::KwEnum;
    if (text == "fn")       return TokenKind::KwFn;
    if (text == "ref")      return TokenKind::KwRef;
    if (text == "return")   return TokenKind::KwReturn;
    if (text == "if")       return TokenKind::KwIf;
    if (text == "else")     return TokenKind::KwElse;
    if (text == "match")    return TokenKind::KwMatch;
    if (text == "for")      return TokenKind::KwFor;
    if (text == "in")       return TokenKind::KwIn;
    if (text == "while")    return TokenKind::KwWhile;
    if (text == "break")    return TokenKind::KwBreak;
    if (text == "continue") return TokenKind::KwContinue;
    if (text == "try")      return TokenKind::KwTry;
    if (text == "catch")    return TokenKind::KwCatch;
    if (text == "defer")    return TokenKind::KwDefer;
    if (text == "true")     return TokenKind::KwTrue;
    if (text == "false")    return TokenKind::KwFalse;
    if (text == "none")     return TokenKind::KwNone;
    if (text == "end")      return TokenKind::KwEnd;
    return TokenKind::Ident;
}

void stripUnderscores(keel::StringRef raw, keel::SmallString<128> &out) noexcept
{
    out.clear();
    for (keel::usize i = 0u; i < raw.size(); ++i) {
        if (raw[i] != '_')
            out.push_back(raw[i]);
    }
}

struct Scanner
{
    keel::StringRef src;
    keel::Allocator *alloc = nullptr;
    keel::usize pos = 0u;
    keel::u32 line = 1u;
    keel::u32 col = 1u;
    TokenKind prevKind = TokenKind::EndOfFile;
    LexResult res;

    Scanner(keel::StringRef s, keel::Allocator *a)
        : src(s)
        , alloc(a ? a : keel::default_allocator())
        , res{keel::Array<Token>(alloc), keel::Array<Diagnostic>(alloc)}
    {}

    [[nodiscard]] bool atEnd() const noexcept { return pos >= src.size(); }
    [[nodiscard]] char peek(keel::usize off = 0u) const noexcept
    {
        return (pos + off < src.size()) ? src[pos + off] : '\0';
    }

    char advance() noexcept
    {
        if (pos >= src.size()) return '\0';
        const char c = src[pos++];
        if (c == '\n') {
            ++line;
            col = 1u;
        } else {
            ++col;
        }
        return c;
    }

    void pushDiag(keel::StringRef code, keel::StringRef msg,
                  keel::u32 ln, keel::u32 cl, keel::u32 off, keel::u32 len)
    {
        Diagnostic d;
        d.severity = DiagSeverity::Error;
        d.code = keel::String::from(code, alloc);
        d.message = keel::String::from(msg, alloc);
        d.line = ln;
        d.col = cl;
        d.offset = off;
        d.length = len;
        res.diagnostics.push_back(keel::move(d));
    }

    void emit(TokenKind kind, keel::u32 ln, keel::u32 cl, keel::u32 off)
    {
        Token tok;
        tok.kind = kind;
        tok.line = ln;
        tok.col = cl;
        tok.offset = off;
        tok.length = keel::as<keel::u32>(pos - off);
        res.tokens.push_back(tok);
        prevKind = kind;
    }

    void emitErr(keel::StringRef code, keel::StringRef msg,
                 keel::u32 ln, keel::u32 cl, keel::u32 off)
    {
        const keel::u32 len = keel::as<keel::u32>(pos - off);
        pushDiag(code, msg, ln, cl, off, len);
        emit(TokenKind::Error, ln, cl, off);
    }

    void skipWsAndComments()
    {
        for (;;) {
            if (atEnd()) return;
            const char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                keel::discard(advance());
                continue;
            }
            if (c == '/' && peek(1u) == '/') {
                while (!atEnd() && peek() != '\n')
                    keel::discard(advance());
                continue;
            }
            if (c == '/' && peek(1u) == '*') {
                const keel::u32 ln = line, cl = col, off = keel::as<keel::u32>(pos);
                keel::discard(advance());
                keel::discard(advance());
                bool closed = false;
                while (!atEnd()) {
                    if (peek() == '*' && peek(1u) == '/') {
                        keel::discard(advance());
                        keel::discard(advance());
                        closed = true;
                        break;
                    }
                    keel::discard(advance());
                }
                if (!closed) {
                    pushDiag("nk:lex:unterminated_comment",
                             "Unterminated block comment '/* ... */'",
                             ln, cl, off, keel::as<keel::u32>(pos - off));
                }
                continue;
            }
            return;
        }
    }

    template <typename DigitFn>
    bool scanDigitsWithUnderscore(DigitFn isDigit, bool &badUnderscore) noexcept
    {
        bool sawAny = false;
        while (!atEnd()) {
            const char c = peek();
            if (isDigit(c)) {
                sawAny = true;
                keel::discard(advance());
            } else if (c == '_') {
                if (!sawAny || !isDigit(peek(1u))) {
                    badUnderscore = true;
                    keel::discard(advance());
                } else {
                    keel::discard(advance());
                }
            } else {
                break;
            }
        }
        return sawAny;
    }

    void scanNumber(keel::u32 ln, keel::u32 cl, keel::u32 off)
    {
        bool badUnderscore = false;
        bool isFloat = false;
        bool isBasePrefix = false;
        keel::i32 base = 10;

        if (peek() == '0' && (peek(1u) == 'x' || peek(1u) == 'X' || peek(1u) == 'b' || peek(1u) == 'B')) {
            isBasePrefix = true;
            const char p = peek(1u);
            keel::discard(advance());
            keel::discard(advance());
            if (p == 'x' || p == 'X') {
                base = 16;
                if (!scanDigitsWithUnderscore(isHexDigit, badUnderscore)) {
                    emitErr("nk:lex:invalid_number", "Expected hexadecimal digits after '0x'", ln, cl, off);
                    return;
                }
            } else {
                base = 2;
                if (!scanDigitsWithUnderscore(isBinDigit, badUnderscore)) {
                    emitErr("nk:lex:invalid_number", "Expected binary digits after '0b'", ln, cl, off);
                    return;
                }
            }
        } else {
            keel::discard(scanDigitsWithUnderscore(isAsciiDigit, badUnderscore));
            if (peek() == '.') {
                const char n1 = peek(1u);
                if (isAsciiDigit(n1)) {
                    isFloat = true;
                    keel::discard(advance());
                    keel::discard(scanDigitsWithUnderscore(isAsciiDigit, badUnderscore));
                } else if (n1 != '*' && n1 != '/' && n1 != '^' && n1 != '\'' && n1 != '(' && n1 != '.') {
                    // Disallow trailing-dot float like `1.`
                    keel::discard(advance());
                    if (isIdentStart(peek())) {
                        while (!atEnd() && isIdentCont(peek())) keel::discard(advance());
                    }
                    emitErr("nk:lex:trailing_dot_number",
                            "Numeric literal cannot end with '.'; write '1.0' instead of '1.'",
                            ln, cl, off);
                    return;
                }
            }
            if (peek() == 'e' || peek() == 'E') {
                isFloat = true;
                keel::discard(advance());
                if (peek() == '+' || peek() == '-')
                    keel::discard(advance());
                if (!scanDigitsWithUnderscore(isAsciiDigit, badUnderscore)) {
                    emitErr("nk:lex:invalid_number", "Expected exponent digits in numeric literal", ln, cl, off);
                    return;
                }
            }
        }

        if (badUnderscore) {
            emitErr("nk:lex:bad_underscore",
                    "Digit separator '_' must appear strictly between two digits",
                    ln, cl, off);
            return;
        }

        // Trailing imaginary `i` (decimal only) or forbidden type suffix (`10i32`, `1.5f32`, `2j`).
        if (!isBasePrefix && peek() == 'i' && !isIdentCont(peek(1u))) {
            keel::discard(advance());
            emit(TokenKind::ImagLit, ln, cl, off);
            return;
        }
        if (isIdentStart(peek())) {
            const keel::StringRef numPart = src.substr(off, pos - off);
            const keel::usize sufOff = pos;
            while (!atEnd() && isIdentCont(peek()))
                keel::discard(advance());
            const keel::StringRef sufPart = src.substr(sufOff, pos - sufOff);
            if (sufPart == "j") {
                pushDiag("nk:lex:number_type_suffix",
                         keel::format_small<128>("Use 'i' for imaginary literals: write '{}i' instead of '{}j'",
                                                 numPart, numPart).c_str(),
                         ln, cl, off, keel::as<keel::u32>(pos - off));
            } else {
                pushDiag("nk:lex:number_type_suffix",
                         keel::format_small<160>("Numeric type suffixes are not used; write '{}({})' instead of '{}{}'",
                                                 sufPart, numPart, numPart, sufPart).c_str(),
                         ln, cl, off, keel::as<keel::u32>(pos - off));
            }
            emit(TokenKind::Error, ln, cl, off);
            return;
        }

        // Validate numeric range on clean literals.
        const keel::usize rawLen = pos - off;
        keel::SmallString<128> cleaned;
        const keel::StringRef raw = isBasePrefix ? src.substr(off + 2u, rawLen - 2u) : src.substr(off, rawLen);
        stripUnderscores(raw, cleaned);
        if (isFloat) {
            if (keel::parse_f64(cleaned.as_ref()).is_err()) {
                emitErr("nk:lex:number_overflow", "Floating-point literal is out of range", ln, cl, off);
                return;
            }
            emit(TokenKind::FloatLit, ln, cl, off);
        } else {
            if (keel::parse_u64(cleaned.as_ref(), base).is_err()) {
                emitErr("nk:lex:number_overflow", "Integer literal exceeds 64-bit unsigned range", ln, cl, off);
                return;
            }
            emit(TokenKind::IntLit, ln, cl, off);
        }
    }

    void scanDoubleQuotedString(keel::u32 ln, keel::u32 cl, keel::u32 off)
    {
        keel::discard(advance()); // opening '"'
        bool closed = false;
        while (!atEnd()) {
            const char c = peek();
            if (c == '"') {
                keel::discard(advance());
                closed = true;
                break;
            }
            if (c == '\n' || c == '\r')
                break;
            if (c == '\\') {
                keel::discard(advance());
                if (!atEnd() && peek() != '\n' && peek() != '\r')
                    keel::discard(advance());
                continue;
            }
            keel::discard(advance());
        }
        if (!closed) {
            emitErr("nk:lex:unterminated_string",
                    "Unterminated string literal; use backticks `...` for multiline raw strings",
                    ln, cl, off);
            return;
        }
        Token tok{TokenKind::StringLit, ln, cl, off, keel::as<keel::u32>(pos - off)};
        keel::String tmp(alloc), err(alloc);
        if (!decodeStringLiteral(tok, src, tmp, err, alloc)) {
            pushDiag("nk:lex:invalid_escape", err.as_ref(), ln, cl, off, tok.length);
            emit(TokenKind::Error, ln, cl, off);
            return;
        }
        res.tokens.push_back(tok);
        prevKind = TokenKind::StringLit;
    }

    void scanRawString(keel::u32 ln, keel::u32 cl, keel::u32 off)
    {
        keel::discard(advance()); // opening '`'
        bool closed = false;
        while (!atEnd()) {
            if (peek() == '`') {
                keel::discard(advance());
                if (peek() == '`') {
                    keel::discard(advance()); // doubled `` escape
                    continue;
                }
                closed = true;
                break;
            }
            keel::discard(advance());
        }
        if (!closed) {
            emitErr("nk:lex:unterminated_raw_string", "Unterminated raw string literal '`...`'", ln, cl, off);
            return;
        }
        emit(TokenKind::RawStringLit, ln, cl, off);
    }

    void scanSingleQuoteStringError(keel::u32 ln, keel::u32 cl, keel::u32 off)
    {
        keel::discard(advance()); // opening '\''
        while (!atEnd() && peek() != '\n' && peek() != '\r') {
            if (advance() == '\'')
                break;
        }
        emitErr("nk:lex:single_quote_string",
                "Strings in .nk use double quotes \"text\" or raw backticks `text`; '\'' is matrix transpose",
                ln, cl, off);
    }

    void scanToken()
    {
        const keel::u32 ln = line;
        const keel::u32 cl = col;
        const keel::u32 off = keel::as<keel::u32>(pos);
        const char c = peek();
        const char n1 = peek(1u);

        if (isIdentStart(c)) {
            while (!atEnd() && isIdentCont(peek())) keel::discard(advance());
            emit(keywordKind(src.substr(off, pos - off)), ln, cl, off);
            return;
        }
        if (isAsciiDigit(c)) {
            scanNumber(ln, cl, off);
            return;
        }
        if (c == '"') {
            scanDoubleQuotedString(ln, cl, off);
            return;
        }
        if (c == '`') {
            scanRawString(ln, cl, off);
            return;
        }
        if (c == '\'') {
            if (allowsPostfixTranspose(prevKind)) {
                keel::discard(advance());
                emit(TokenKind::Apostrophe, ln, cl, off);
            } else {
                scanSingleQuoteStringError(ln, cl, off);
            }
            return;
        }
        if (c == '#') {
            while (!atEnd() && peek() != '\n') keel::discard(advance());
            pushDiag("nk:lex:hash_comment",
                     "Comments in .nk start with '//' or '/*'; '$' interpolation is replaced by fmt(\"...\", x)",
                     ln, cl, off, keel::as<keel::u32>(pos - off));
            return;
        }
        if (c == '.') {
            if (isAsciiDigit(n1)) {
                keel::discard(advance());
                while (!atEnd() && (isAsciiDigit(peek()) || peek() == '_' || peek() == 'e' || peek() == 'E'))
                    keel::discard(advance());
                emitErr("nk:lex:leading_dot_number",
                        "Numeric literal cannot start with '.'; write '0.5' instead of '.5'",
                        ln, cl, off);
                return;
            }
            if (n1 == '.') {
                keel::discard(advance());
                keel::discard(advance());
                if (peek() == '.') {
                    keel::discard(advance());
                    emitErr("nk:lex:ellipsis",
                            "Line continuation '...' is not needed in .nk; expressions wrap freely across lines",
                            ln, cl, off);
                } else {
                    emitErr("nk:lex:dotdot",
                            "Ranges in .nk use ':' (e.g. '1:10'), not '..'",
                            ln, cl, off);
                }
                return;
            }
            if (n1 == '\\') {
                keel::discard(advance());
                keel::discard(advance());
                emitErr("nk:lex:dot_backslash",
                        "Element-wise left division '.\\' does not exist in .nk; write 'B ./ A'",
                        ln, cl, off);
                return;
            }
            if (n1 == '*') {
                keel::discard(advance()); keel::discard(advance());
                if (peek() == '=') { keel::discard(advance()); emit(TokenKind::DotStarEq, ln, cl, off); }
                else emit(TokenKind::DotStar, ln, cl, off);
                return;
            }
            if (n1 == '/') {
                keel::discard(advance()); keel::discard(advance());
                if (peek() == '=') { keel::discard(advance()); emit(TokenKind::DotSlashEq, ln, cl, off); }
                else emit(TokenKind::DotSlash, ln, cl, off);
                return;
            }
            if (n1 == '^') {
                keel::discard(advance()); keel::discard(advance());
                if (peek() == '=') { keel::discard(advance()); emit(TokenKind::DotCaretEq, ln, cl, off); }
                else emit(TokenKind::DotCaret, ln, cl, off);
                return;
            }
            if (n1 == '\'') {
                keel::discard(advance()); keel::discard(advance());
                emit(TokenKind::DotApostrophe, ln, cl, off);
                return;
            }
            if (n1 == '(') {
                keel::discard(advance()); keel::discard(advance());
                emit(TokenKind::DotLParen, ln, cl, off);
                return;
            }
            keel::discard(advance());
            emit(TokenKind::Dot, ln, cl, off);
            return;
        }

        keel::discard(advance());
        switch (c) {
        case '(': emit(TokenKind::LParen, ln, cl, off); return;
        case ')': emit(TokenKind::RParen, ln, cl, off); return;
        case '[': emit(TokenKind::LBracket, ln, cl, off); return;
        case ']': emit(TokenKind::RBracket, ln, cl, off); return;
        case '{': emit(TokenKind::LBrace, ln, cl, off); return;
        case '}': emit(TokenKind::RBrace, ln, cl, off); return;
        case ',': emit(TokenKind::Comma, ln, cl, off); return;
        case ';': emit(TokenKind::Semicolon, ln, cl, off); return;
        case '\\': emit(TokenKind::Backslash, ln, cl, off); return;
        case '^': emit(TokenKind::Caret, ln, cl, off); return;
        case ':':
            if (n1 == ':') {
                keel::discard(advance());
                emitErr("nk:lex:double_colon", "Use '.' instead of '::' (e.g. 'mod.Type')", ln, cl, off);
            } else if (n1 == '=') {
                keel::discard(advance());
                emitErr("nk:lex:walrus", "Operator ':=' does not exist in .nk; use 'x = 1;' or 'x: f64 = 1;'", ln, cl, off);
            } else {
                emit(TokenKind::Colon, ln, cl, off);
            }
            return;
        case '+':
            if (n1 == '+') {
                keel::discard(advance());
                emitErr("nk:lex:plus_plus", "Operator '++' does not exist in .nk; use 'i += 1;'", ln, cl, off);
            } else if (n1 == '=') {
                keel::discard(advance());
                emit(TokenKind::PlusEq, ln, cl, off);
            } else {
                emit(TokenKind::Plus, ln, cl, off);
            }
            return;
        case '-':
            if (n1 == '-') {
                keel::discard(advance());
                emitErr("nk:lex:minus_minus", "Operator '--' does not exist in .nk; use 'i -= 1;'", ln, cl, off);
            } else if (n1 == '>') {
                keel::discard(advance());
                emitErr("nk:lex:arrow", "Arrow '->' does not exist in .nk; write 'fn(x) f64' and 'p.field'", ln, cl, off);
            } else if (n1 == '=') {
                keel::discard(advance());
                emit(TokenKind::MinusEq, ln, cl, off);
            } else {
                emit(TokenKind::Minus, ln, cl, off);
            }
            return;
        case '*':
            if (n1 == '*') {
                keel::discard(advance());
                emitErr("nk:lex:star_star", "Operator '**' does not exist in .nk; use '^' or '.^' (or '*(*p)' for double deref)", ln, cl, off);
            } else if (n1 == '=') {
                keel::discard(advance());
                emit(TokenKind::StarEq, ln, cl, off);
            } else {
                emit(TokenKind::Star, ln, cl, off);
            }
            return;
        case '/':
            if (n1 == '=') { keel::discard(advance()); emit(TokenKind::SlashEq, ln, cl, off); }
            else emit(TokenKind::Slash, ln, cl, off);
            return;
        case '=':
            if (n1 == '=') { keel::discard(advance()); emit(TokenKind::EqEq, ln, cl, off); }
            else if (n1 == '>') {
                keel::discard(advance());
                emitErr("nk:lex:fat_arrow", "Operator '=>' does not exist in .nk; write 'match x { .A { expr } }'", ln, cl, off);
            } else emit(TokenKind::Assign, ln, cl, off);
            return;
        case '!':
            if (n1 == '=') { keel::discard(advance()); emit(TokenKind::BangEq, ln, cl, off); }
            else emit(TokenKind::Bang, ln, cl, off);
            return;
        case '<':
            if (n1 == '=') { keel::discard(advance()); emit(TokenKind::Le, ln, cl, off); }
            else emit(TokenKind::Lt, ln, cl, off);
            return;
        case '>':
            if (n1 == '=') { keel::discard(advance()); emit(TokenKind::Ge, ln, cl, off); }
            else emit(TokenKind::Gt, ln, cl, off);
            return;
        case '&':
            if (n1 == '&') { keel::discard(advance()); emit(TokenKind::AmpAmp, ln, cl, off); }
            else if (n1 == '=') { keel::discard(advance()); emit(TokenKind::AmpEq, ln, cl, off); }
            else emit(TokenKind::Amp, ln, cl, off);
            return;
        case '|':
            if (n1 == '|') { keel::discard(advance()); emit(TokenKind::PipePipe, ln, cl, off); }
            else if (n1 == '=') { keel::discard(advance()); emit(TokenKind::PipeEq, ln, cl, off); }
            else emit(TokenKind::Pipe, ln, cl, off);
            return;
        case '~':
            if (n1 == '=') {
                keel::discard(advance());
                emitErr("nk:lex:tilde_eq", "Operator '~=' is not used in .nk; write 'a != b'", ln, cl, off);
            } else {
                emitErr("nk:lex:tilde", "Tilde '~' is not used in .nk; write '!x', '_, i = max(x);', or 'bitnot(x)'", ln, cl, off);
            }
            return;
        case '@':
            emitErr("nk:lex:at_sign", "Symbol '@' is not used in .nk; closures are written 'fn(x) { return x ^ 2; }'", ln, cl, off);
            return;
        case '?':
            emitErr("nk:lex:question", "Ternary '?' is not used in .nk; use 'if cond { a } else { b }' or 'where(mask, a, b)'", ln, cl, off);
            return;
        case '$':
            emitErr("nk:lex:dollar", "Symbol '$' is not used in .nk; use fmt(\"...\", x) for formatting", ln, cl, off);
            return;
        default:
            emitErr("nk:lex:unexpected_char", "Unexpected character in .nk source", ln, cl, off);
            return;
        }
    }
};

} // namespace

LexResult lexSource(keel::StringRef source, keel::Allocator *alloc)
{
    Scanner sc(source, alloc);
    for (;;) {
        sc.skipWsAndComments();
        if (sc.atEnd())
            break;
        sc.scanToken();
    }
    Token eof;
    eof.kind = TokenKind::EndOfFile;
    eof.line = sc.line;
    eof.col = sc.col;
    eof.offset = keel::as<keel::u32>(sc.pos);
    eof.length = 0u;
    sc.res.tokens.push_back(eof);
    return keel::move(sc.res);
}

} // namespace numkit::nk_lang
