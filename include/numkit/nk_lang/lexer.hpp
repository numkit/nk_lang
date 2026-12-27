#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/string.h>

namespace numkit::nk_lang {

enum class DiagSeverity : keel::u8 { Error = 0, Warning = 1 };

struct Diagnostic
{
    DiagSeverity severity = DiagSeverity::Error;
    keel::String code;
    keel::String message;
    keel::u32 line = 1u;
    keel::u32 col = 1u;
    keel::u32 offset = 0u;
    keel::u32 length = 0u;
};

enum class TokenKind : keel::u8 {
    EndOfFile,
    Error,
    IntLit,
    FloatLit,
    ImagLit,
    StringLit,
    RawStringLit,
    Ident,
    Underscore,
    KwPub,
    KwStruct,
    KwEnum,
    KwFn,
    KwRef,
    KwReturn,
    KwIf,
    KwElse,
    KwMatch,
    KwFor,
    KwIn,
    KwWhile,
    KwBreak,
    KwContinue,
    KwTry,
    KwCatch,
    KwDefer,
    KwTrue,
    KwFalse,
    KwNone,
    KwEnd,
    LParen,
    RParen,
    LBracket,
    RBracket,
    LBrace,
    RBrace,
    Comma,
    Semicolon,
    Colon,
    Dot,
    DotLParen,
    Plus,
    Minus,
    Star,
    Slash,
    Backslash,
    Caret,
    DotStar,
    DotSlash,
    DotCaret,
    Apostrophe,
    DotApostrophe,
    Bang,
    Amp,
    Pipe,
    AmpAmp,
    PipePipe,
    Assign,
    EqEq,
    BangEq,
    Lt,
    Le,
    Gt,
    Ge,
    PlusEq,
    MinusEq,
    StarEq,
    SlashEq,
    DotStarEq,
    DotSlashEq,
    DotCaretEq,
    AmpEq,
    PipeEq,
};

struct Token
{
    TokenKind kind = TokenKind::EndOfFile;
    keel::u32 line = 1u;
    keel::u32 col = 1u;
    keel::u32 offset = 0u;
    keel::u32 length = 0u;

    [[nodiscard]] keel::StringRef lexeme(keel::StringRef src) const noexcept
    {
        if (offset >= src.size())
            return {};
        const keel::usize n = keel::min<keel::usize>(length, src.size() - offset);
        return src.substr(offset, n);
    }
};

static_assert(sizeof(Token) == 20u);

struct LexResult
{
    keel::Array<Token> tokens;
    keel::Array<Diagnostic> diagnostics;

    [[nodiscard]] bool hasErrors() const noexcept
    {
        for (const auto &d : diagnostics) {
            if (d.severity == DiagSeverity::Error)
                return true;
        }
        return false;
    }
    [[nodiscard]] bool ok() const noexcept { return !hasErrors(); }
};

[[nodiscard]] LexResult lexSource(keel::StringRef source, keel::Allocator *alloc = nullptr);

[[nodiscard]] bool decodeStringLiteral(Token tok, keel::StringRef source,
                                         keel::String &outUtf8, keel::String &outError,
                                         keel::Allocator *alloc = nullptr);

[[nodiscard]] bool parseIntLiteral(Token tok, keel::StringRef source, keel::u64 &outBits) noexcept;

[[nodiscard]] bool parseFloatLiteral(Token tok, keel::StringRef source, keel::f64 &outVal) noexcept;

[[nodiscard]] keel::StringRef tokenKindName(TokenKind k) noexcept;

} // namespace numkit::nk_lang
