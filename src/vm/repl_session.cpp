// src/vm/repl_session.cpp
// Stateful, AST-driven, type-preserving `.nk` REPL session.
#include <numkit/nk_lang/repl_session.hpp>

#include "compiler/compile.hpp"
#include "vm/lang_backend.hpp"
#include "vm/payloads.hpp"
#include "vm/vm.hpp"
#include <keel/exception.h>
#include <keel/format.h>
#include <keel/hash_set.h>
#include <numkit/engine/engine.hpp>
#include <numkit/engine/plugin_loader.hpp>
#include <numkit/engine/spi/engine_impl.hpp>
#include <numkit/engine/spi/session_context.hpp>
#include <numkit/nk_lang/lexer.hpp>
#include <numkit/nk_lang/parser.hpp>
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

namespace {

constexpr keel::StringRef kReplAnsName = "__nk_repl_ans";

[[nodiscard]] bool isPureDefKind(StmtKind k) noexcept
{
    return k == StmtKind::StructDef
        || k == StmtKind::EnumDef
        || k == StmtKind::FnDef
        || k == StmtKind::TypeAlias
        || k == StmtKind::PubConst;
}

void upsertOrdered(keel::Array<keel::String> &order,
                   keel::HashMap<keel::String, keel::String> &map,
                   keel::StringRef name,
                   keel::StringRef src)
{
    if (!map.contains(name)) {
        order.push_back(keel::String::from(name));
    }
    map.put(keel::String::from(name), keel::String::from(src));
}

[[nodiscard]] keel::String sliceStmtSource(keel::StringRef fullSrc,
                                           const keel::Array<StmtPtr> &items,
                                           keel::usize idx)
{
    if (items.size() == 1u) {
        return keel::String::from(fullSrc.trim());
    }
    const keel::usize start = (items[idx] && items[idx]->span.offset <= fullSrc.size())
        ? keel::as<keel::usize>(items[idx]->span.offset)
        : 0u;
    keel::usize end = fullSrc.size();
    if (idx + 1u < items.size() && items[idx + 1u]
        && items[idx + 1u]->span.offset > start
        && items[idx + 1u]->span.offset <= fullSrc.size()) {
        end = keel::as<keel::usize>(items[idx + 1u]->span.offset);
    }
    return keel::String::from(fullSrc.substr(start, end - start).trim());
}

[[nodiscard]] bool isVoidAssignDiag(const keel::Array<Diagnostic> &diags) noexcept
{
    for (const auto &d : diags) {
        if (d.severity != DiagSeverity::Error) continue;
        if (d.message.as_ref().find("void") != keel::kInvalidIndex
            || d.message.as_ref().find("Void") != keel::kInvalidIndex) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] keel::StringRef extractSingleAssignLhs(const Stmt *st) noexcept
{
    if (!st) return {};
    if (st->kind == StmtKind::AssignOrAlias && !st->name.empty()) {
        return st->name.as_ref();
    }
    if (st->kind == StmtKind::Assign && st->targets.size() == 1u
        && st->targets[0].kind == AssignTargetKind::LValue
        && st->targets[0].lvalue && st->targets[0].lvalue->kind == ExprKind::Ident) {
        return st->targets[0].lvalue->strVal.as_ref();
    }
    if (st->kind == StmtKind::Assign && st->targets.size() == 1u
        && st->targets[0].kind == AssignTargetKind::TypedVar
        && !st->targets[0].varName.empty()) {
        return st->targets[0].varName.as_ref();
    }
    if (st->kind == StmtKind::CompoundAssign && st->expr && st->expr->kind == ExprKind::Ident) {
        return st->expr->strVal.as_ref();
    }
    return {};
}

[[nodiscard]] keel::String findImportAliasForModule(const ResolvedModule &entryMod, ModuleId targetModId)
{
    for (const auto &sym : entryMod.symbols) {
        if (sym.kind == SymbolKind::ModuleImport && sym.targetModuleId == targetModId && !sym.name.empty()) {
            return sym.name.clone();
        }
    }
    return {};
}

[[nodiscard]] keel::String formatReplVarType(const ResolvedProgram &prog,
                                             const ResolvedModule &entryMod,
                                             TypeId ty)
{
    if (ty == kTypeInvalid || ty >= prog.types.typeCount()) return keel::String::from("any");
    const SemType &st = prog.types.get(ty);
    switch (st.kind) {
    case SemTypeKind::Struct: {
        const auto &si = prog.types.structInfo(st.defIdx);
        if (si.moduleId != entryMod.id) {
            const keel::String alias = findImportAliasForModule(entryMod, si.moduleId);
            if (!alias.empty()) return keel::format("{}.{}", alias, si.name);
        }
        return si.name.clone();
    }
    case SemTypeKind::Enum: {
        const auto &ei = prog.types.enumInfo(st.defIdx);
        if (ei.moduleId != entryMod.id) {
            const keel::String alias = findImportAliasForModule(entryMod, ei.moduleId);
            if (!alias.empty()) return keel::format("{}.{}", alias, ei.name);
        }
        return ei.name.clone();
    }
    case SemTypeKind::List:
        return keel::format("list<{}>", formatReplVarType(prog, entryMod, st.elemType));
    case SemTypeKind::Opt:
        return keel::format("opt<{}>", formatReplVarType(prog, entryMod, st.elemType));
    case SemTypeKind::Box:
        return keel::format("box<{}>", formatReplVarType(prog, entryMod, st.elemType));
    case SemTypeKind::Dict:
        return keel::format("dict<{}, {}>",
                            formatReplVarType(prog, entryMod, st.elemType),
                            formatReplVarType(prog, entryMod, st.valType));
    default:
        return prog.types.format(ty);
    }
}

[[nodiscard]] bool endsWithSemicolonToken(keel::StringRef source) noexcept
{
    try {
        const LexResult lr = lexSource(source);
        for (keel::usize i = lr.tokens.size(); i > 0u; --i) {
            const TokenKind k = lr.tokens[i - 1u].kind;
            if (k == TokenKind::EndOfFile) continue;
            return k == TokenKind::Semicolon;
        }
    } catch (...) {
        return source.trim().ends_with(";");
    }
    return false;
}

} // namespace

bool isIncompleteReplInput(keel::StringRef source) noexcept
{
    const keel::StringRef trimmed = source.trim();
    if (trimmed.empty()) return false;
    try {
        const LexResult lr = lexSource(trimmed);
        keel::i32 parens = 0;
        keel::i32 brackets = 0;
        keel::i32 braces = 0;
        for (const auto &tok : lr.tokens) {
            switch (tok.kind) {
            case TokenKind::LParen: ++parens; break;
            case TokenKind::RParen: if (parens > 0) --parens; break;
            case TokenKind::LBracket: ++brackets; break;
            case TokenKind::RBracket: if (brackets > 0) --brackets; break;
            case TokenKind::LBrace: ++braces; break;
            case TokenKind::RBrace: if (braces > 0) --braces; break;
            default: break;
            }
        }
        if (parens > 0 || brackets > 0 || braces > 0) return true;
        for (const auto &d : lr.diagnostics) {
            if (d.message.as_ref().find("Unterminated block comment") != keel::kInvalidIndex
                || d.message.as_ref().find("unterminated block comment") != keel::kInvalidIndex) {
                return true;
            }
        }
    } catch (...) {
        return false;
    }
    return false;
}

keel::String formatReplValue(const Value &v, DisplayFormat fmt)
{
    try {
        if (v.isNone()) return {};
        if (const BasePayload *bp = tryPayload(v)) {
            return bp->formatDisplay();
        }
        if (v.isText() && !v.isRankedMatrix()) return v.toString();
        if (v.isLogical() && v.numel() == 1u && !v.isRankedMatrix()) {
            return keel::String::from(v.toBool() ? "true" : "false");
        }
        const keel::String disp = formatDisplay(v, "", fmt);
        keel::StringRef view = disp.as_ref();
        while (!view.empty() && (view.back() == '\r' || view.back() == '\n'
                                 || view.back() == ' ' || view.back() == '\t')) {
            view = view.substr(0u, view.size() - 1u);
        }
        if (view.find('\n') == keel::kInvalidIndex) {
            while (!view.empty() && (view.front() == ' ' || view.front() == '\t' || view.front() == '\r')) {
                view = view.substr(1u, view.size() - 1u);
            }
        }
        return keel::String::from(view);
    } catch (...) {
        try {
            return debugString(v);
        } catch (...) {
            return keel::String::from("<value>");
        }
    }
}

ReplSession::ReplSession(Engine &engine, keel::StringRef virtualEntryPath)
    : engine_(engine)
    , virtualEntryPath_(keel::String::from(virtualEntryPath.empty() ? keel::StringRef("<repl>.nk") : virtualEntryPath))
{}

void ReplSession::setVirtualEntryPath(keel::StringRef path)
{
    if (!path.empty()) virtualEntryPath_ = keel::String::from(path);
}

void ReplSession::setPackageSearchPaths(keel::ArrayRef<keel::String> paths)
{
    packageSearchPaths_.clear();
    for (const auto &p : paths) {
        if (!p.empty()) packageSearchPaths_.push_back(p.clone());
    }
}

void ReplSession::reset()
{
    for (const auto &rv : vars_) {
        keel::discard(engine_.removeVariable(rv.name.as_ref()));
    }
    keel::discard(engine_.removeVariable(kReplAnsName));
    useOrder_.clear();
    usesByName_.clear();
    defOrder_.clear();
    defsByName_.clear();
    vars_.clear();
}

ReplEvalResult ReplSession::eval(keel::StringRef input)
{
    ReplEvalResult result;
    const keel::StringRef trimmed = input.trim();
    if (trimmed.empty()) return result;

    if (isIncompleteReplInput(trimmed)) {
        result.ok = false;
        result.incomplete = true;
        result.errorMessage = keel::String::from("Incomplete input");
        return result;
    }

    const bool suppressEcho = endsWithSemicolonToken(trimmed);
    keel::String userSrc = keel::String::from(trimmed);
    ParseResult pr = parseModule(userSrc.as_ref());
    if (!pr.ok() && !suppressEcho && !trimmed.ends_with("}")) {
        keel::String withSemi = keel::format("{};", trimmed);
        ParseResult pr2 = parseModule(withSemi.as_ref());
        if (pr2.ok()) {
            userSrc = keel::move(withSemi);
            pr = keel::move(pr2);
        }
    }
    if (!pr.ok()) {
        result.ok = false;
        for (const auto &d : pr.diagnostics) {
            if (d.severity == DiagSeverity::Error) {
                result.errorMessage = d.message.clone();
                result.errorId = d.code.clone();
                result.errorLine = keel::as<keel::i32>(d.line);
                result.errorCol = keel::as<keel::i32>(d.col);
                break;
            }
        }
        if (result.errorMessage.empty()) result.errorMessage = keel::String::from("Syntax error");
        return result;
    }

    if (pr.module.items.empty()) return result;

    keel::HashSet<keel::String> redefinedUses;
    keel::HashSet<keel::String> redefinedDefs;
    for (const auto &it : pr.module.items) {
        if (!it) continue;
        if (it->kind == StmtKind::Use && !it->name.empty()) {
            redefinedUses.insert(it->name.clone());
        } else if (isPureDefKind(it->kind) && !it->name.empty()) {
            redefinedDefs.insert(it->name.clone());
        }
    }

    const bool isSingleExpr = (pr.module.items.size() == 1u)
        && pr.module.items[0] && pr.module.items[0]->kind == StmtKind::Expr;
    const keel::StringRef singleAssignLhs = (pr.module.items.size() == 1u)
        ? extractSingleAssignLhs(pr.module.items[0].get())
        : keel::StringRef{};

    auto buildModuleSource = [&](bool wrapAns) -> keel::String {
        keel::String src;
        for (const auto &un : useOrder_) {
            if (redefinedUses.contains(un.as_ref())) continue;
            if (const keel::String *uSrc = usesByName_.get(un.as_ref())) {
                src.append(uSrc->as_ref());
                if (!uSrc->as_ref().ends_with(";")) src.push_back(';');
                src.push_back('\n');
            }
        }
        for (const auto &dn : defOrder_) {
            if (redefinedDefs.contains(dn.as_ref())) continue;
            if (const keel::String *dSrc = defsByName_.get(dn.as_ref())) {
                src.append(dSrc->as_ref());
                src.push_back('\n');
            }
        }
        if (wrapAns) {
            keel::StringRef exprNoSemi = userSrc.as_ref();
            while (!exprNoSemi.empty() && exprNoSemi.back() == ';') exprNoSemi.remove_suffix(1u);
            keel::format_into(src, "{} = {};\n", kReplAnsName, exprNoSemi);
        } else {
            src.append(userSrc.as_ref());
            src.push_back('\n');
        }
        return src;
    };

    auto makeResolveOpts = [&]() -> ResolveOptions {
        ResolveOptions ro;
        ro.isEntryScript = true;
        ro.isRepl = true;
        ro.entryVirtualPath = virtualEntryPath_.clone();
        for (const auto &p : packageSearchPaths_) ro.packageSearchPaths.push_back(p.clone());
        bindEngineResolveOptions(engine_, ro);
        for (const auto &rv : vars_) {
            if (rv.name.as_ref() == kReplAnsName) continue;
            if (redefinedUses.contains(rv.name.as_ref()) || redefinedDefs.contains(rv.name.as_ref())) continue;
            ro.replVars.push_back(ReplVarSpec{rv.name.clone(), rv.typeText.clone()});
        }
        return ro;
    };

    bool capturedAns = isSingleExpr && !suppressEcho;
    keel::String fullSrc = buildModuleSource(capturedAns);
    auto &ei = engineImpl(engine_);
    ResolveOptions ro = makeResolveOpts();
    ResolvedProgram resolved = resolveSource(fullSrc.as_ref(), ro, ei.mr);

    // If the single expression has type `void` (e.g. `print(...)`), retry without `__nk_repl_ans =`.
    if (capturedAns && resolved.hasErrors() && isVoidAssignDiag(resolved.diagnostics)) {
        capturedAns = false;
        fullSrc = buildModuleSource(false);
        ro = makeResolveOpts();
        resolved = resolveSource(fullSrc.as_ref(), ro, ei.mr);
    }

    if (resolved.hasErrors()) {
        result.ok = false;
        for (const auto &d : resolved.diagnostics) {
            if (d.severity == DiagSeverity::Error) {
                result.errorMessage = d.message.clone();
                result.errorId = d.code.clone();
                result.errorLine = keel::as<keel::i32>(d.line);
                result.errorCol = keel::as<keel::i32>(d.col);
                break;
            }
        }
        return result;
    }

    // Snapshot entry variable types before `resolved` is moved into `compileProgram`.
    keel::Array<ReplVarSpec> nextVars;
    if (resolved.entryModuleId < resolved.modules.size()) {
        const auto &entryMod = resolved.modules[resolved.entryModuleId];
        for (const auto &sym : entryMod.symbols) {
            if (sym.name.as_ref() == kReplAnsName) continue;
            if (sym.kind == SymbolKind::ScriptVar
                || (sym.kind == SymbolKind::ModuleConst && !sym.isPub)) {
                if (!redefinedUses.contains(sym.name.as_ref()) && !redefinedDefs.contains(sym.name.as_ref())) {
                    nextVars.push_back(ReplVarSpec{sym.name.clone(), formatReplVarType(resolved, entryMod, sym.type)});
                }
            }
        }
    }

    keel::String printed;
    auto prevOut = engine_.swapOutputFunc([&printed](keel::StringRef s) { printed.append(s); });
    bool execOk = true;
    try {
        auto compiled = keel::make_arc<CompiledProgram>(compileProgram(keel::move(resolved), ei.mr));
        Vm &nkVm = backendOf(engine_).vm();
        keel::discard(nkVm.executeProgram(compiled, false));
        nkVm.syncEntryGlobalsToWorkspace();
    } catch (const Error &e) {
        execOk = false;
        result.ok = false;
        result.errorMessage = keel::String::from(e.what());
        result.errorId = keel::String::from(e.identifier().as_ref());
        result.errorLine = e.line();
        result.errorCol = e.col();
    } catch (const keel::Exception &e) {
        execOk = false;
        result.ok = false;
        result.errorMessage = keel::String::from(e.what());
    }
    engine_.swapOutputFunc(keel::move(prevOut));
    result.printedOutput = printed.clone();

    if (!execOk) {
        keel::discard(engine_.removeVariable(kReplAnsName));
        result.combinedOutput = printed.clone();
        return result;
    }

    // Commit new/updated imports, pure declarations, and typed variable bindings.
    for (keel::usize i = 0u; i < pr.module.items.size(); ++i) {
        const Stmt *it = pr.module.items[i].get();
        if (!it || it->name.empty()) continue;
        if (it->kind == StmtKind::Use) {
            keel::String s = sliceStmtSource(userSrc.as_ref(), pr.module.items, i);
            if (!s.as_ref().ends_with(";")) s.push_back(';');
            upsertOrdered(useOrder_, usesByName_, it->name.as_ref(), s.as_ref());
        } else if (isPureDefKind(it->kind)) {
            keel::String s = sliceStmtSource(userSrc.as_ref(), pr.module.items, i);
            upsertOrdered(defOrder_, defsByName_, it->name.as_ref(), s.as_ref());
        }
    }
    vars_ = keel::move(nextVars);

    if (capturedAns) {
        if (Value *ans = engine_.getVariable(kReplAnsName)) {
            result.displayValue = formatReplValue(*ans);
            keel::discard(engine_.removeVariable(kReplAnsName));
        }
    } else if (!suppressEcho && !singleAssignLhs.empty()) {
        if (Value *vp = engine_.getVariable(singleAssignLhs)) {
            const keel::String vs = formatReplValue(*vp);
            if (!vs.empty()) {
                result.displayValue = keel::format("{} = {}", singleAssignLhs, vs);
            }
        }
    }

    if (!result.printedOutput.empty() && !result.displayValue.empty()) {
        result.combinedOutput = result.printedOutput.clone();
        if (result.combinedOutput.back() != '\n') result.combinedOutput.push_back('\n');
        result.combinedOutput.append(result.displayValue.as_ref());
    } else if (!result.printedOutput.empty()) {
        result.combinedOutput = result.printedOutput.clone();
    } else {
        result.combinedOutput = result.displayValue.clone();
    }
    return result;
}

} // namespace numkit::nk_lang
