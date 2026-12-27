#include <gtest/gtest.h>

#include <numkit/nk_lang/lexer.hpp>
#include <numkit/nk_lang/parser.hpp>

namespace {

using namespace numkit;
using namespace numkit::nk_lang;

bool hasDiagCode(const keel::Array<Diagnostic> &diags, keel::StringRef code)
{
    for (const auto &d : diags) {
        if (d.code.as_ref() == code)
            return true;
    }
    return false;
}

TEST(FrontendTest, LexerLiteralsStringsAndTranspose)
{
    const keel::StringRef src =
        "a = 1_000_000; b = 0xFF_00; c = 0b1010_0101; d = 2.5e-3; z = 1.5i;\n"
        "s = \"hi\\n\\x41\\u{03B1}\";\n"
        "r = `line1\nline2 ``q`` \\n`;\n"
        "w = 1./x + 2.*y + 2.^n + A' + B.' + M[1:end]';\n"
        "t: mat<mat<f64>>= [];\n";
    LexResult lr = lexSource(src);
    ASSERT_TRUE(lr.ok()) << (lr.diagnostics.empty() ? "" : lr.diagnostics[0].message.c_str());

    // Decode normal UTF-8 string escape and raw multiline string.
    bool sawStr = false, sawRaw = false;
    keel::i32 gtCount = 0;
    for (const auto &tok : lr.tokens) {
        if (tok.kind == TokenKind::StringLit) {
            keel::String out, err;
            ASSERT_TRUE(decodeStringLiteral(tok, src, out, err));
            EXPECT_EQ(out.as_ref(), "hi\nA\xCE\xB1");
            sawStr = true;
        } else if (tok.kind == TokenKind::RawStringLit) {
            keel::String out, err;
            ASSERT_TRUE(decodeStringLiteral(tok, src, out, err));
            EXPECT_EQ(out.as_ref(), "line1\nline2 `q` \\n");
            sawRaw = true;
        } else if (tok.kind == TokenKind::Gt) {
            ++gtCount;
        }
    }
    EXPECT_TRUE(sawStr);
    EXPECT_TRUE(sawRaw);
    EXPECT_EQ(gtCount, 1); // mat<mat<f64>>= emits '>' then '>='

    keel::u64 iv = 0ULL;
    ASSERT_TRUE(parseIntLiteral(lr.tokens[2], src, iv));
    EXPECT_EQ(iv, 1000000ULL);
    ASSERT_TRUE(parseIntLiteral(lr.tokens[6], src, iv));
    EXPECT_EQ(iv, 0xFF00ULL);
    ASSERT_TRUE(parseIntLiteral(lr.tokens[10], src, iv));
    EXPECT_EQ(iv, 0xA5ULL);
}

TEST(FrontendTest, ParserAnalyzerAppParsesCleanly)
{
    const keel::StringRef src =
        "ui = use(\"ui\");\n"
        "dsp = use(\"dsp\");\n"
        "pub SPECTRUM_BINS = 512;\n"
        "pub RangeConfig = struct {\n"
        "    minFreqHz: f64 = 10.0;\n"
        "    maxFreqHz: f64 = 500.0;\n"
        "    clampToNyquist = fn(self: ref, sr: f64) {\n"
        "        nyq = 0.5 * sr;\n"
        "        self.maxFreqHz = min(self.maxFreqHz, nyq);\n"
        "    }\n"
        "}\n"
        "recomputeSpectrum = fn(app: ref<AnalyzerApp>) {\n"
        "    db = 20.0 * log10(spec[1:SPECTRUM_BINS] + 1e-12);\n"
        "    muted = (db < app.thresholdDb) & (db > -120.0);\n"
        "    db[muted] = -120.0;\n"
        "    app.spectrumDb = db;\n"
        "}\n"
        "pub AnalyzerApp = struct {\n"
        "    sampleRate: f64;\n"
        "    cfg: RangeConfig;\n"
        "    thresholdDb: f64 = -40.0;\n"
        "    spectrumDb: mat<f64, 1, SPECTRUM_BINS>;\n"
        "    paused: bool = false;\n"
        "    view = fn(self: ref) {\n"
        "        ui.Card(.gap = 12.0, .padding = 16.0) {\n"
        "            ui.Heading(\"Spectrum Monitor\");\n"
        "            if ui.Slider(&self.thresholdDb, -100.0, 0.0, .format = \"{:.1f} dB\") {\n"
        "                recomputeSpectrum(self);\n"
        "            }\n"
        "            ui.Button(if self.paused { \"Resume\" } else { \"Pause\" });\n"
        "        }\n"
        "    }\n"
        "}\n";
    ParseResult pr = parseModule(src);
    ASSERT_TRUE(pr.ok()) << (pr.diagnostics.empty() ? "" : pr.diagnostics[0].message.c_str());
    ASSERT_EQ(pr.module.items.size(), 6u);
    EXPECT_EQ(pr.module.items[0]->kind, StmtKind::Use);
    EXPECT_EQ(pr.module.items[2]->kind, StmtKind::PubConst);
    EXPECT_EQ(pr.module.items[3]->kind, StmtKind::StructDef);
    EXPECT_EQ(pr.module.items[4]->kind, StmtKind::FnDef);
    EXPECT_EQ(pr.module.items[5]->kind, StmtKind::StructDef);
}

TEST(FrontendTest, ParserGeSplitGenericLookaheadAndReparse)
{
    const keel::StringRef src =
        "x: opt<f64>= none;\n"
        "m: mat<mat<f64>>= [];\n"
        "check(x < lo, x > hi);\n"
        "flags = [a < b, c > 0];\n"
        "f(a < b, c > -1);\n"
        "g(convert<f32, f64>, x);\n"
        "s = M[x < hi, y > (lo)];\n"
        "y = if c { 1 } else { 2 };\n"
        "z = -2^2 + 2^-*p + *val^2;\n"
        "if c { foo(); }\n"
        "-x;\n"
        "a: mod.b;\n"
        "Vec3 = mat<f64, 3, 1>;\n"
        "Cfg = dsp.RangeConfig;\n"
        "Row<T, N = _> = mat<T, 1, N>;\n"
        "Mask(1, 0; 0, 1);\n";
    ParseResult pr = parseModule(src);
    ASSERT_TRUE(pr.ok()) << (pr.diagnostics.empty() ? "" : pr.diagnostics[0].message.c_str());

    // `f(a < b, c > -1)` is marked ambiguous generic and reparses cleanly to 2 binary comparisons.
    const Stmt *fStmt = pr.module.items[4].get();
    ASSERT_EQ(fStmt->kind, StmtKind::Expr);
    ASSERT_EQ(fStmt->expr->kind, ExprKind::Call);
    ASSERT_EQ(fStmt->expr->argRows.size(), 1u);
    EXPECT_TRUE(fStmt->expr->argRows[0].meta.hasAmbiguousGeneric);
    const Expr *firstArgVal = fStmt->expr->argRows[0].args[0].value.get();
    ASSERT_EQ(firstArgVal->kind, ExprKind::Binary);
    ASSERT_TRUE(firstArgVal->lhs->hasAmbiguousGeneric);
    const keel::u32 rej[1] = {firstArgVal->lhs->genericLtToken};
    keel::Array<CallArg> reparsedArgs;
    keel::Array<Diagnostic> repDiags;
    ASSERT_TRUE(reparseCallArgRow(
        src, pr.tokens.as_ref(),
        fStmt->expr->argRows[0].meta.listStartToken,
        fStmt->expr->argRows[0].meta.listEndToken,
        keel::ArrayRef<keel::u32>(rej, 1u), reparsedArgs, repDiags));
    EXPECT_TRUE(repDiags.empty());
    ASSERT_EQ(reparsedArgs.size(), 2u);
    EXPECT_EQ(reparsedArgs[0].value->kind, ExprKind::Binary);
    EXPECT_EQ(reparsedArgs[0].value->binaryOp, BinaryOp::Lt);
    EXPECT_EQ(reparsedArgs[1].value->kind, ExprKind::Binary);
    EXPECT_EQ(reparsedArgs[1].value->binaryOp, BinaryOp::Gt);

    // `M[x < hi, y > (lo)]` reparses to 2 index comparisons.
    const Stmt *sStmt = pr.module.items[6].get();
    ASSERT_EQ(sStmt->kind, StmtKind::Assign);
    const Expr *idxExpr = sStmt->exprs[0].get();
    ASSERT_EQ(idxExpr->kind, ExprKind::Index);
    EXPECT_TRUE(idxExpr->listMeta.hasAmbiguousGeneric);
    ASSERT_EQ(idxExpr->indices[0]->kind, ExprKind::Call);
    ASSERT_TRUE(idxExpr->indices[0]->lhs->hasAmbiguousGeneric);
    const keel::u32 rejIdx[1] = {idxExpr->indices[0]->lhs->genericLtToken};
    keel::Array<ExprPtr> repIdx;
    ASSERT_TRUE(reparseExprList(
        src, pr.tokens.as_ref(),
        idxExpr->listMeta.listStartToken,
        idxExpr->listMeta.listEndToken,
        keel::ArrayRef<keel::u32>(rejIdx, 1u), repIdx, repDiags));
    ASSERT_EQ(repIdx.size(), 2u);
    EXPECT_EQ(repIdx[0]->binaryOp, BinaryOp::Lt);
    EXPECT_EQ(repIdx[1]->binaryOp, BinaryOp::Gt);

    // Precedence: `-2^2` is `-(2^2)`, `*val^2` is `(*val)^2`.
    const Expr *zExpr = pr.module.items[8]->exprs[0].get();
    ASSERT_EQ(zExpr->kind, ExprKind::Binary);
    EXPECT_EQ(zExpr->rhs->kind, ExprKind::Binary);
    EXPECT_EQ(zExpr->rhs->binaryOp, BinaryOp::Pow);
    EXPECT_EQ(zExpr->rhs->lhs->unaryOp, UnaryOp::Deref);

    // `a: mod.b;` -> DeclOrRange, `Vec3 = mat<...>;` & `Cfg = dsp.RangeConfig;` -> AssignOrAlias,
    // `Row<T, N = _> = mat<T, 1, N>;` -> TypeAlias.
    EXPECT_EQ(pr.module.items[11]->kind, StmtKind::DeclOrRange);
    EXPECT_EQ(pr.module.items[12]->kind, StmtKind::AssignOrAlias);
    EXPECT_EQ(pr.module.items[13]->kind, StmtKind::AssignOrAlias);
    EXPECT_EQ(pr.module.items[14]->kind, StmtKind::TypeAlias);
    EXPECT_TRUE(pr.module.items[15]->expr->hasTableSemicolon);
}

TEST(FrontendTest, DiagnosticsSection10_3Coverage)
{
    struct Case { keel::StringRef src; keel::StringRef code; };
    const Case cases[] = {
        {"s = 'hello';",              "nk:lex:single_quote_string"},
        {"x = 1.;",                   "nk:lex:trailing_dot_number"},
        {"x = .5;",                   "nk:lex:leading_dot_number"},
        {"x = 10i32;",                "nk:lex:number_type_suffix"},
        {"z = 2j;",                   "nk:lex:number_type_suffix"},
        {"i++;",                      "nk:lex:plus_plus"},
        {"i--;",                      "nk:lex:minus_minus"},
        {"x = a ** b;",               "nk:lex:star_star"},
        {"x = A .\\ B;",              "nk:lex:dot_backslash"},
        {"x = ~y;",                   "nk:lex:tilde"},
        {"b = a ~= c;",               "nk:lex:tilde_eq"},
        {"f = @(x) x;",               "nk:lex:at_sign"},
        {"# comment\nx = 1;",         "nk:lex:hash_comment"},
        {"s = $var;",                 "nk:lex:dollar"},
        {"x = c ? a : b;",            "nk:lex:question"},
        {"x = mod::Type;",            "nk:lex:double_colon"},
        {"x = 1..10;",                "nk:lex:dotdot"},
        {"x = a + ...;",              "nk:lex:ellipsis"},
        {"x := 1;",                   "nk:lex:walrus"},
        {"f: fn(x) -> f64;",          "nk:lex:arrow"},
        {"match x { .A => 1 }",       "nk:lex:fat_arrow"},
        {"disp 'text';",              "nk:parse:command_syntax"},
        {"hold on;",                  "nk:parse:command_syntax"},
        {"let x = 1;",                "nk:parse:let_var"},
        {"var x = 1;",                "nk:parse:let_var"},
        {"type Vec3 = mat<f64, 3, 1>;", "nk:parse:type_keyword"},
        {"f: fn(x): f64;",            "nk:parse:colon_return_type"},
        {"f: fn(x) (f64);",           "nk:parse:single_paren_return_type"},
        {"pub fn f() { }",            "nk:parse:pub_keyword_order"},
        {"pub S = struct { pub x: f64; }", "nk:parse:pub_in_struct"},
        {"pub S = struct { x = 1; }", "nk:parse:untyped_struct_field"},
        {"pub S = struct { m: fn() = fn() {}; }", "nk:parse:typed_fn_lit_in_struct"},
        {"x = end;",                  "nk:parse:end_outside_index"},
        {"x = mat<f64>[1, 2];",       "nk:parse:constructor_parens"},
        {"x = list[1, 2];",           "nk:parse:constructor_parens"},
        {"x = dict{\"k\": 1};",       "nk:parse:constructor_parens"},
        {"v = [1 2 3];",              "nk:parse:matrix_space_sep"},
        {"b = 0 < x < 1;",            "nk:parse:chained_comparison"},
        {"p = a ^ b ^ c;",            "nk:parse:nonassoc_power"},
        {"switch x { }",              "nk:parse:switch_case"},
        {"x = a << 2;",               "nk:parse:bitshift_operator"},
        {"x = a >> 2;",               "nk:parse:bitshift_operator"},
        {"b = x is f64;",             "nk:parse:is_operator"},
        {"foo(a, b\nx = 1;",          "nk:parse:unclosed_call_paren"},
    };
    for (const auto &c : cases) {
        ParseResult pr = parseModule(c.src);
        EXPECT_TRUE(hasDiagCode(pr.diagnostics, c.code))
            << "Missing diagnostic '" << c.code.data() << "' for source: " << c.src.data();
    }
}

TEST(FrontendTest, Wave1AAuditEdgeCases)
{
    // 1. Statement-level RangeExpr starting with IDENT `:` rolls back cleanly.
    {
        const keel::StringRef src = "a : 10;\nlo : step : hi;\na : b + 1;\n";
        ParseResult pr = parseModule(src);
        ASSERT_TRUE(pr.ok()) << (pr.diagnostics.empty() ? "" : pr.diagnostics[0].message.c_str());
        ASSERT_EQ(pr.module.items.size(), 3u);
        for (const auto &it : pr.module.items) {
            EXPECT_EQ(it->kind, StmtKind::Expr);
            ASSERT_NE(it->expr.get(), nullptr);
            EXPECT_EQ(it->expr->kind, ExprKind::Range);
        }
    }

    // 2. Top-level `x = none;` / `pub X = none;` parse as value none, not TypeAlias.
    {
        const keel::StringRef src = "x = none;\npub X = none;\n";
        ParseResult pr = parseModule(src);
        ASSERT_TRUE(pr.ok()) << (pr.diagnostics.empty() ? "" : pr.diagnostics[0].message.c_str());
        ASSERT_EQ(pr.module.items.size(), 2u);
        EXPECT_EQ(pr.module.items[0]->kind, StmtKind::Assign);
        ASSERT_EQ(pr.module.items[0]->exprs.size(), 1u);
        EXPECT_EQ(pr.module.items[0]->exprs[0]->kind, ExprKind::NoneLit);
        EXPECT_EQ(pr.module.items[1]->kind, StmtKind::PubConst);
        ASSERT_NE(pr.module.items[1]->expr.get(), nullptr);
        EXPECT_EQ(pr.module.items[1]->expr->kind, ExprKind::NoneLit);
    }

    // 3. Multi-sign power exponent and non-associative range chain.
    {
        const keel::StringRef src = "a = 2 ^ - -3;\nb = 2 ^ -+*p;\n";
        ParseResult pr = parseModule(src);
        ASSERT_TRUE(pr.ok()) << (pr.diagnostics.empty() ? "" : pr.diagnostics[0].message.c_str());
        ASSERT_EQ(pr.module.items.size(), 2u);
        ParseResult badRange = parseModule("r = 1 : 2 : 3 : 4;");
        EXPECT_TRUE(hasDiagCode(badRange.diagnostics, "nk:parse:invalid_range"));
    }

    // 4. IfExpr requires else; empty MatchExpr rejected; nested if-stmt inside ExprBlock ok.
    {
        EXPECT_TRUE(hasDiagCode(parseModule("x = if c { 1 };").diagnostics, "nk:parse:if_expr_missing_else"));
        EXPECT_TRUE(hasDiagCode(parseModule("x = match v {};").diagnostics, "nk:parse:empty_match_expr"));
        ParseResult okBlock = parseModule("x = if c { if d { foo(); } 1 } else { 2 };");
        EXPECT_TRUE(okBlock.ok()) << (okBlock.diagnostics.empty() ? "" : okBlock.diagnostics[0].message.c_str());
    }

    // 5. Invalid LValues and bracket multi-assign.
    {
        EXPECT_TRUE(hasDiagCode(parseModule("a + b = 1;").diagnostics, "nk:parse:invalid_lvalue"));
        EXPECT_TRUE(hasDiagCode(parseModule("-x = 1;").diagnostics, "nk:parse:invalid_lvalue"));
        EXPECT_TRUE(hasDiagCode(parseModule("1 = 2;").diagnostics, "nk:parse:invalid_lvalue"));
        EXPECT_TRUE(hasDiagCode(parseModule("f() += 1;").diagnostics, "nk:parse:invalid_lvalue"));
        EXPECT_TRUE(hasDiagCode(parseModule("[a, b] = max(x);").diagnostics, "nk:parse:bracket_multi_assign"));
    }

    // 6. Misplaced top-level definitions inside function blocks.
    const keel::StringRef misplaced[] = {
        "f = fn() { S = struct { a: f64; } }",
        "f = fn() { E = enum { A; } }",
        "f = fn() { m = use(\"dsp\"); }",
        "f = fn() { F = fn(f64) f64; }",
        "f = fn() { Row<T> = mat<T, 1, 4>; }",
        "f = fn() { pub x = 1; }",
    };
    for (keel::StringRef src : misplaced) {
        ParseResult pr = parseModule(src);
        EXPECT_TRUE(hasDiagCode(pr.diagnostics, "nk:parse:top_level_only")) << "Source: " << src.data();
    }

    // 7. Numeric/quoted command syntax vs valid postfix transpose.
    {
        EXPECT_TRUE(hasDiagCode(parseModule("figure 1;").diagnostics, "nk:parse:command_syntax"));
        EXPECT_TRUE(hasDiagCode(parseModule("pause 0.5;").diagnostics, "nk:parse:command_syntax"));
        EXPECT_TRUE(hasDiagCode(parseModule("disp '123';").diagnostics, "nk:parse:command_syntax"));
        EXPECT_TRUE(parseModule("y = A' + B';\nA';\n").ok());
    }
}

} // namespace
