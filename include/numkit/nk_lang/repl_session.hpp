#pragma once
// include/numkit/nk_lang/repl_session.hpp
//
// Stateful, AST-driven, type-preserving REPL session for `.nk`.

#include <keel/array.h>
#include <keel/core.h>
#include <keel/hash_map.h>
#include <keel/ref.h>
#include <keel/string.h>
#include <numkit/nk_lang/resolver.hpp>
#include <numkit/value/text_format.hpp>
#include <numkit/value/value.hpp>

namespace numkit {
class Engine;
} // namespace numkit

namespace numkit::nk_lang {

/// Returns true when `source` has unclosed brackets/braces/parens or an unterminated block comment.
[[nodiscard]] bool isIncompleteReplInput(keel::StringRef source) noexcept;

/// Safe, human-readable formatter for REPL values (handles inline-tagged scalars without `data<T>()`).
[[nodiscard]] keel::String formatReplValue(const Value &v,
                                           DisplayFormat fmt = DisplayFormat{
                                               NumericDisplayStyle::Short,
                                               DisplayLineSpacing::Compact
                                           });

struct ReplEvalResult
{
    bool ok = true;
    bool incomplete = false;
    keel::String printedOutput;
    keel::String displayValue;
    keel::String combinedOutput;
    keel::String errorMessage;
    keel::String errorId;
    keel::i32 errorLine = 0;
    keel::i32 errorCol = 0;
};

/// Persistent `.nk` REPL session preserving imports, declarations, and statically typed variables.
class ReplSession
{
public:
    explicit ReplSession(Engine &engine, keel::StringRef virtualEntryPath = "<repl>.nk");
    ~ReplSession() noexcept = default;

    ReplSession(const ReplSession &) = delete;
    ReplSession &operator=(const ReplSession &) = delete;

    void setVirtualEntryPath(keel::StringRef path);
    void setPackageSearchPaths(keel::ArrayRef<keel::String> paths);

    [[nodiscard]] ReplEvalResult eval(keel::StringRef input);
    void reset();

    [[nodiscard]] keel::ArrayRef<ReplVarSpec> variables() const noexcept { return vars_.as_ref(); }

private:
    Engine &engine_;
    keel::String virtualEntryPath_;
    keel::Array<keel::String> packageSearchPaths_;
    keel::Array<keel::String> useOrder_;
    keel::HashMap<keel::String, keel::String> usesByName_;
    keel::Array<keel::String> defOrder_;
    keel::HashMap<keel::String, keel::String> defsByName_;
    keel::Array<ReplVarSpec> vars_;
};

} // namespace numkit::nk_lang
