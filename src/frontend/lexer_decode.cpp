#include <numkit/nk_lang/lexer.hpp>

#include <keel/number.h>

namespace numkit::nk_lang {
namespace {

[[nodiscard]] inline bool isHexDigit(char c) noexcept
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

[[nodiscard]] inline keel::u32 hexVal(char c) noexcept
{
    if (c >= '0' && c <= '9') return keel::as<keel::u32>(c - '0');
    if (c >= 'a' && c <= 'f') return keel::as<keel::u32>(10 + (c - 'a'));
    return keel::as<keel::u32>(10 + (c - 'A'));
}

void appendUtf8(keel::String &out, keel::u32 cp)
{
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void stripUnderscores(keel::StringRef raw, keel::SmallString<128> &out) noexcept
{
    out.clear();
    for (keel::usize i = 0u; i < raw.size(); ++i) {
        if (raw[i] != '_')
            out.push_back(raw[i]);
    }
}

} // namespace

bool decodeStringLiteral(Token tok, keel::StringRef source,
                           keel::String &outUtf8, keel::String &outError,
                           keel::Allocator *alloc)
{
    keel::Allocator *a = alloc ? alloc : keel::default_allocator();
    outUtf8 = keel::String(a);
    outError = keel::String(a);
    const keel::StringRef raw = tok.lexeme(source);
    if (tok.kind == TokenKind::RawStringLit) {
        if (raw.size() < 2u || raw[0] != '`' || raw[raw.size() - 1u] != '`') {
            outError = keel::String::from("Invalid raw string token", a);
            return false;
        }
        const keel::StringRef body = raw.substr(1u, raw.size() - 2u);
        for (keel::usize i = 0u; i < body.size(); ++i) {
            const char c = body[i];
            if (c == '`' && i + 1u < body.size() && body[i + 1u] == '`') {
                outUtf8.push_back('`');
                ++i;
            } else if (c == '\r' && i + 1u < body.size() && body[i + 1u] == '\n') {
                outUtf8.push_back('\n');
                ++i;
            } else {
                outUtf8.push_back(c);
            }
        }
        return true;
    }
    if (raw.size() < 2u || raw[0] != '"' || raw[raw.size() - 1u] != '"') {
        outError = keel::String::from("Invalid string literal token", a);
        return false;
    }
    const keel::StringRef body = raw.substr(1u, raw.size() - 2u);
    for (keel::usize i = 0u; i < body.size(); ++i) {
        const char c = body[i];
        if (c != '\\') {
            outUtf8.push_back(c);
            continue;
        }
        if (++i >= body.size()) {
            outError = keel::String::from("Dangling escape at end of string literal", a);
            return false;
        }
        const char e = body[i];
        switch (e) {
        case '"':  outUtf8.push_back('"'); break;
        case '\\': outUtf8.push_back('\\'); break;
        case 'n':  outUtf8.push_back('\n'); break;
        case 'r':  outUtf8.push_back('\r'); break;
        case 't':  outUtf8.push_back('\t'); break;
        case '0':  outUtf8.push_back('\0'); break;
        case 'x': {
            if (i + 2u >= body.size() || !isHexDigit(body[i + 1u]) || !isHexDigit(body[i + 2u])) {
                outError = keel::String::from("Invalid '\\xHH' escape sequence", a);
                return false;
            }
            const keel::u32 b = (hexVal(body[i + 1u]) << 4) | hexVal(body[i + 2u]);
            outUtf8.push_back(static_cast<char>(b));
            i += 2u;
            break;
        }
        case 'u': {
            if (i + 1u >= body.size() || body[i + 1u] != '{') {
                outError = keel::String::from("Expected '{' after '\\u' in escape sequence", a);
                return false;
            }
            i += 2u;
            keel::u32 cp = 0u;
            keel::usize digits = 0u;
            bool ok = false;
            while (i < body.size()) {
                if (body[i] == '}') { ok = (digits > 0u); break; }
                if (!isHexDigit(body[i]) || digits >= 6u) break;
                cp = (cp << 4) | hexVal(body[i]);
                ++digits;
                ++i;
            }
            if (!ok || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
                outError = keel::String::from("Invalid Unicode code point in '\\u{...}' escape", a);
                return false;
            }
            appendUtf8(outUtf8, cp);
            break;
        }
        default:
            outError = keel::String::from("Unsupported escape sequence in string literal", a);
            return false;
        }
    }
    return true;
}

bool parseIntLiteral(Token tok, keel::StringRef source, keel::u64 &outBits) noexcept
{
    keel::StringRef raw = tok.lexeme(source);
    if (tok.kind == TokenKind::ImagLit && !raw.empty() && raw[raw.size() - 1u] == 'i')
        raw = raw.substr(0u, raw.size() - 1u);
    keel::i32 base = 10;
    if (raw.size() >= 2u && raw[0] == '0') {
        if (raw[1] == 'x' || raw[1] == 'X') { base = 16; raw = raw.substr(2u); }
        else if (raw[1] == 'b' || raw[1] == 'B') { base = 2; raw = raw.substr(2u); }
    }
    keel::SmallString<128> cleaned;
    stripUnderscores(raw, cleaned);
    auto r = keel::parse_u64(cleaned.as_ref(), base);
    if (r.is_err()) return false;
    outBits = r.value();
    return true;
}

bool parseFloatLiteral(Token tok, keel::StringRef source, keel::f64 &outVal) noexcept
{
    keel::StringRef raw = tok.lexeme(source);
    if (tok.kind == TokenKind::ImagLit && !raw.empty() && raw[raw.size() - 1u] == 'i')
        raw = raw.substr(0u, raw.size() - 1u);
    keel::SmallString<128> cleaned;
    stripUnderscores(raw, cleaned);
    auto r = keel::parse_f64(cleaned.as_ref());
    if (r.is_err()) return false;
    outVal = r.value();
    return true;
}

keel::StringRef tokenKindName(TokenKind k) noexcept
{
    switch (k) {
    case TokenKind::EndOfFile:     return "EOF";
    case TokenKind::Error:         return "ERROR";
    case TokenKind::IntLit:        return "INT";
    case TokenKind::FloatLit:      return "FLOAT";
    case TokenKind::ImagLit:       return "IMAG";
    case TokenKind::StringLit:     return "STRING";
    case TokenKind::RawStringLit:  return "RAW_STRING";
    case TokenKind::Ident:         return "IDENT";
    case TokenKind::Underscore:    return "_";
    case TokenKind::KwPub:         return "pub";
    case TokenKind::KwStruct:      return "struct";
    case TokenKind::KwEnum:        return "enum";
    case TokenKind::KwFn:          return "fn";
    case TokenKind::KwRef:         return "ref";
    case TokenKind::KwReturn:      return "return";
    case TokenKind::KwIf:          return "if";
    case TokenKind::KwElse:        return "else";
    case TokenKind::KwMatch:       return "match";
    case TokenKind::KwFor:         return "for";
    case TokenKind::KwIn:          return "in";
    case TokenKind::KwWhile:       return "while";
    case TokenKind::KwBreak:       return "break";
    case TokenKind::KwContinue:    return "continue";
    case TokenKind::KwTry:         return "try";
    case TokenKind::KwCatch:       return "catch";
    case TokenKind::KwDefer:       return "defer";
    case TokenKind::KwTrue:        return "true";
    case TokenKind::KwFalse:       return "false";
    case TokenKind::KwNone:        return "none";
    case TokenKind::KwEnd:         return "end";
    case TokenKind::LParen:        return "(";
    case TokenKind::RParen:        return ")";
    case TokenKind::LBracket:      return "[";
    case TokenKind::RBracket:      return "]";
    case TokenKind::LBrace:        return "{";
    case TokenKind::RBrace:        return "}";
    case TokenKind::Comma:         return ",";
    case TokenKind::Semicolon:     return ";";
    case TokenKind::Colon:         return ":";
    case TokenKind::Dot:           return ".";
    case TokenKind::DotLParen:     return ".(";
    case TokenKind::Plus:          return "+";
    case TokenKind::Minus:         return "-";
    case TokenKind::Star:          return "*";
    case TokenKind::Slash:         return "/";
    case TokenKind::Backslash:     return "\\";
    case TokenKind::Caret:         return "^";
    case TokenKind::DotStar:       return ".*";
    case TokenKind::DotSlash:      return "./";
    case TokenKind::DotCaret:      return ".^";
    case TokenKind::Apostrophe:    return "'";
    case TokenKind::DotApostrophe: return ".'";
    case TokenKind::Bang:          return "!";
    case TokenKind::Amp:           return "&";
    case TokenKind::Pipe:          return "|";
    case TokenKind::AmpAmp:        return "&&";
    case TokenKind::PipePipe:      return "||";
    case TokenKind::Assign:        return "=";
    case TokenKind::EqEq:          return "==";
    case TokenKind::BangEq:        return "!=";
    case TokenKind::Lt:            return "<";
    case TokenKind::Le:            return "<=";
    case TokenKind::Gt:            return ">";
    case TokenKind::Ge:            return ">=";
    case TokenKind::PlusEq:        return "+=";
    case TokenKind::MinusEq:       return "-=";
    case TokenKind::StarEq:        return "*=";
    case TokenKind::SlashEq:       return "/=";
    case TokenKind::DotStarEq:     return ".*=";
    case TokenKind::DotSlashEq:    return "./=";
    case TokenKind::DotCaretEq:    return ".^=";
    case TokenKind::AmpEq:         return "&=";
    case TokenKind::PipeEq:        return "|=";
    }
    return "?";
}

} // namespace numkit::nk_lang
