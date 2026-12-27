#pragma once

#include <keel/ref.h>
#include <numkit/nk_lang/ast.hpp>
#include <numkit/nk_lang/lexer.hpp>

namespace numkit::nk_lang {

struct ParseResult
{
    Module module;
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

[[nodiscard]] ParseResult parseModule(keel::StringRef source, keel::Allocator *alloc = nullptr);

[[nodiscard]] ParseResult parseTokens(keel::StringRef source,
                                          keel::Array<Token> &&tokens,
                                          keel::Array<Diagnostic> &&lexDiags,
                                          keel::Allocator *alloc = nullptr);

[[nodiscard]] bool reparseExprList(keel::StringRef source,
                                     keel::ArrayRef<Token> tokens,
                                     keel::u32 listStartToken,
                                     keel::u32 listEndToken,
                                     keel::ArrayRef<keel::u32> rejectedLtTokens,
                                     keel::Array<ExprPtr> &outExprs,
                                     keel::Array<Diagnostic> &outDiags,
                                     keel::Allocator *alloc = nullptr);

[[nodiscard]] bool reparseCallArgRow(keel::StringRef source,
                                       keel::ArrayRef<Token> tokens,
                                       keel::u32 listStartToken,
                                       keel::u32 listEndToken,
                                       keel::ArrayRef<keel::u32> rejectedLtTokens,
                                       keel::Array<CallArg> &outArgs,
                                       keel::Array<Diagnostic> &outDiags,
                                       keel::Allocator *alloc = nullptr);

} // namespace numkit::nk_lang
