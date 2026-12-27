#include <gtest/gtest.h>

#include <numkit/nk_lang/resolver.hpp>

namespace {

using namespace numkit;
using namespace numkit::nk_lang;

bool hasErrorCode(const keel::Array<Diagnostic> &diags, keel::StringRef code)
{
    for (const auto &d : diags) {
        if (d.severity == DiagSeverity::Error && d.code.as_ref() == code) return true;
    }
    return false;
}

keel::String dumpDiags(const keel::Array<Diagnostic> &diags)
{
    keel::String out;
    for (const auto &d : diags) {
        out.append(d.code.as_ref());
        out.append(": ");
        out.append(d.message.as_ref());
        out.append("\n");
    }
    return out;
}

TEST(ResolverReferenceTest, MonomorphizationGenericStructMethodIsaAndDimValue)
{
    // Generic struct with default dim, generic method, static isa<T>, and dim N used as value.
    const keel::StringRef okSrc =
        "RingBuf<T, N = 8> = struct {\n"
        "    data: mat<T, 1, N>;\n"
        "    head: i64 = 1;\n"
        "    getHead = fn(self) i64 { return self.head; }\n"
        "    convert<U> = fn(self, x: U) U { return x; }\n"
        "}\n"
        "makeRow<T, N> = fn(v: mat<T, 1, N>) mat<T, 1, N> {\n"
        "    if isa<f32>(T) {\n"
        "        return zeros<f32>(1, N);\n"
        "    }\n"
        "    return zeros<T>(1, N);\n"
        "}\n"
        "run = fn() {\n"
        "    rb: RingBuf<f64, 16> = RingBuf<f64, 16>(.data = zeros(1, 16));\n"
        "    h = rb.getHead();\n"
        "    c = rb.convert<i32>(i32(h));\n"
        "    r = makeRow(zeros<f32>(1, 4));\n"
        "    r2 = makeRow(zeros<f64>(1, 4));\n"
        "    print(c, r, r2);\n"
        "}\n";
    ResolvedProgram okProg = resolveSource(okSrc);
    EXPECT_TRUE(okProg.ok()) << dumpDiags(okProg.diagnostics).c_str();
    EXPECT_GE(okProg.monomorphs.size(), 3u);

    // Verify concrete monomorphization records both isa<f32>(T) == true and isa<f32>(T) == false
    // and prunes the dead branch for makeRow<f64, 4> without type_mismatch.
    bool sawIsaTrue = false;
    bool sawIsaFalse = false;
    for (const auto &mi : okProg.monomorphs) {
        for (const auto &kv : mi.exprInfo) {
            if (kv.value.staticIsaKnown && kv.value.staticIsaResult) sawIsaTrue = true;
            if (kv.value.staticIsaKnown && !kv.value.staticIsaResult) sawIsaFalse = true;
        }
    }
    EXPECT_TRUE(sawIsaTrue);
    EXPECT_TRUE(sawIsaFalse);

    // Dynamic dim `_` passed where `<N>` is used as a runtime value must fail.
    const keel::StringRef dynDimSrc =
        "allocLike<T, N> = fn(v: mat<T, 1, N>) mat<T, 1, N> {\n"
        "    return zeros<T>(1, N);\n"
        "}\n"
        "run = fn(v: mat<f64, 1, _>) {\n"
        "    y = allocLike(v);\n"
        "    print(y);\n"
        "}\n";
    ResolvedProgram dynProg = resolveSource(dynDimSrc);
    EXPECT_TRUE(hasErrorCode(dynProg.diagnostics, "nk:resolve:dynamic_dim_as_value"))
        << dumpDiags(dynProg.diagnostics).c_str();

    // Generic body type error caught during concrete monomorphization.
    const keel::StringRef badBodySrc =
        "addOne<T> = fn(x: T) T {\n"
        "    return x + 1;\n"
        "}\n"
        "run = fn() {\n"
        "    s = addOne(\"hi\");\n"
        "    print(s);\n"
        "}\n";
    ResolvedProgram badBody = resolveSource(badBodySrc);
    EXPECT_TRUE(hasErrorCode(badBody.diagnostics, "nk:resolve:str_concat_non_str"))
        << dumpDiags(badBody.diagnostics).c_str();
}

TEST(ResolverReferenceTest, CrossModulePrivateInPublicAndDefaultTemplateArg)
{
    // Private default type parameter on a pub struct must be rejected.
    ResolvedProgram defPriv = resolveSource(
        "Hidden = struct { x: f64; }\n"
        "pub Holder<T = Hidden> = struct { val: T; }\n");
    EXPECT_TRUE(hasErrorCode(defPriv.diagnostics, "nk:resolve:private_in_public"))
        << dumpDiags(defPriv.diagnostics).c_str();

    // Cross-module private nominal inside pub task.Handle<T> return type rejected.
    ResolvedProgram handlePriv = resolveSource(
        "task = use(\"task\");\n"
        "Secret = struct { v: i64; }\n"
        "pub launch = fn() task.Handle<Secret> {\n"
        "    return task.spawn(fn() Secret { return Secret(1); });\n"
        "}\n");
    EXPECT_TRUE(hasErrorCode(handlePriv.diagnostics, "nk:resolve:private_in_public"))
        << dumpDiags(handlePriv.diagnostics).c_str();
}

TEST(ResolverReferenceTest, TaskSpawnParMapSendableCapturesAndTransitiveMFile)
{
    VirtualSourceMap vfs;
    vfs.add("wrk/legacy.m",
            "function y = legacy(x)\n"
            "    y = x + 1;\n"
            "end\n");
    vfs.add("wrk/mid.nk",
            "leg = use(\"./legacy\");\n"
            "pub step = fn(x: f64) f64 { return leg(x); }\n");
    vfs.add("wrk/bad_spawn.nk",
            "task = use(\"task\");\n"
            "mid = use(\"./mid\");\n"
            "run = fn() {\n"
            "    h = task.spawn(fn() f64 { return mid.step(2.0); });\n"
            "    print(h.join());\n"
            "}\n");
    ResolveOptions opts;
    opts.virtualFiles = &vfs;
    ResolvedProgram transProg = resolveFile("wrk/bad_spawn.nk", opts);
    EXPECT_TRUE(hasErrorCode(transProg.diagnostics, "nk:resolve:mfile_in_task"))
        << dumpDiags(transProg.diagnostics).c_str();

    // Capturing non-Sendable box<i64> inside task.spawn rejected.
    ResolvedProgram badCap = resolveSource(
        "task = use(\"task\");\n"
        "run = fn() {\n"
        "    b = box(1);\n"
        "    h = task.spawn(fn() i64 { return *b; });\n"
        "    print(h.join());\n"
        "}\n");
    EXPECT_TRUE(hasErrorCode(badCap.diagnostics, "nk:resolve:not_sendable"))
        << dumpDiags(badCap.diagnostics).c_str();

    // task.parMap with Sendable input and output resolves cleanly.
    ResolvedProgram okPar = resolveSource(
        "task = use(\"task\");\n"
        "run = fn() {\n"
        "    xs = zeros(1, 16);\n"
        "    ys: mat<f64, 1, 16> = task.parMap(xs, fn(x) f64 { return x * 2.0; });\n"
        "    print(ys);\n"
        "}\n");
    EXPECT_TRUE(okPar.ok()) << dumpDiags(okPar.diagnostics).c_str();

    // task.parMap calling .m function rejected.
    vfs.add("wrk/bad_par.nk",
            "task = use(\"task\");\n"
            "mid = use(\"./mid\");\n"
            "run = fn() {\n"
            "    xs = zeros(1, 4);\n"
            "    ys = task.parMap(xs, fn(x) f64 { return mid.step(x); });\n"
            "    print(ys);\n"
            "}\n");
    ResolvedProgram badParM = resolveFile("wrk/bad_par.nk", opts);
    EXPECT_TRUE(hasErrorCode(badParM.diagnostics, "nk:resolve:mfile_in_task"))
        << dumpDiags(badParM.diagnostics).c_str();
}

TEST(ResolverReferenceTest, UnifiedNamedArgsArityCrossModuleAndDirectMatCast)
{
    VirtualSourceMap vfs;
    vfs.add("lib/mathx.nk",
            "pub blend = fn(a: f64, b: f64, w: f64 = 0.5) (f64, f64) {\n"
            "    return a * (1.0 - w) + b * w, b - a;\n"
            "}\n");
    vfs.add("lib/main.nk",
            "mx = use(\"./mathx\");\n"
            "run = fn() {\n"
            "    v, d = mx.blend(.w = 0.25, .b = 10.0, .a = 2.0);\n"
            "    cb: fn(x: f64, y: f64) f64 = fn(p: f64, q: f64) f64 { return p + q; };\n"
            "    s = cb(.y = 3.0, .x = 4.0);\n"
            "    print(v, d, s);\n"
            "}\n");
    ResolveOptions opts;
    opts.virtualFiles = &vfs;
    ResolvedProgram okProg = resolveFile("lib/main.nk", opts);
    EXPECT_TRUE(okProg.ok()) << dumpDiags(okProg.diagnostics).c_str();

    // Unknown named arg & missing required arg rejected.
    vfs.add("lib/bad.nk",
            "mx = use(\"./mathx\");\n"
            "run = fn() {\n"
            "    v = mx.blend(1.0, .nope = 2.0);\n"
            "    print(v);\n"
            "}\n");
    ResolvedProgram badProg = resolveFile("lib/bad.nk", opts);
    EXPECT_TRUE(hasErrorCode(badProg.diagnostics, "nk:resolve:unknown_named_arg"))
        << dumpDiags(badProg.diagnostics).c_str();
    EXPECT_TRUE(hasErrorCode(badProg.diagnostics, "nk:resolve:missing_arg"))
        << dumpDiags(badProg.diagnostics).c_str();

    // Direct cast i64([big, 2]) does NOT trigger f64 > 2^53 precision error.
    ResolvedProgram castOk = resolveSource(
        "run = fn() {\n"
        "    big: i64 = 9007199254740993;\n"
        "    ids: mat<i64, 1, 2> = i64([big, 2]);\n"
        "    m: mat<u8, 1, 3> = bitand([1, 2, 3], u8(1));\n"
        "    print(ids, m);\n"
        "}\n");
    EXPECT_TRUE(castOk.ok()) << dumpDiags(castOk.diagnostics).c_str();
}

TEST(ResolverReferenceTest, FlowSensitiveShapeRefInvalidationAndFieldSmartCast)
{
    // Unannotated &M bound to ref<mat<f64, 1, _>> allowed and updates flow shape;
    // explicitly annotated M: mat<f64, 1, 4> remains strictly invariant.
    ResolvedProgram refShapeOk = resolveSource(
        "shrink = fn(v: ref<mat<f64, 1, _>>) { }\n"
        "run = fn() {\n"
        "    m = zeros(1, 4);\n"
        "    shrink(&m);\n"
        "    m = zeros(1, 8);\n"
        "    print(m);\n"
        "}\n");
    EXPECT_TRUE(refShapeOk.ok()) << dumpDiags(refShapeOk.diagnostics).c_str();

    ResolvedProgram refShapeBad = resolveSource(
        "shrink = fn(v: ref<mat<f64, 1, _>>) { }\n"
        "run = fn() {\n"
        "    m: mat<f64, 1, 4> = zeros(1, 4);\n"
        "    shrink(&m);\n"
        "}\n");
    EXPECT_TRUE(hasErrorCode(refShapeBad.diagnostics, "nk:resolve:type_mismatch"))
        << dumpDiags(refShapeBad.diagnostics).c_str();

    // Field-path Smart Cast: self.cutoff != none allows passing self.cutoff as f64.
    ResolvedProgram fieldCastOk = resolveSource(
        "App = struct {\n"
        "    cutoff: opt<f64> = none;\n"
        "    useCutoff = fn(self, x: f64) f64 { return x * 2.0; }\n"
        "    check = fn(self) f64 {\n"
        "        if self.cutoff != none {\n"
        "            return self.useCutoff(self.cutoff);\n"
        "        }\n"
        "        return 0.0;\n"
        "    }\n"
        "}\n");
    EXPECT_TRUE(fieldCastOk.ok()) << dumpDiags(fieldCastOk.diagnostics).c_str();

    // Field-path Smart Cast invalidated after mutating method call on self.
    ResolvedProgram fieldCastInv = resolveSource(
        "App = struct {\n"
        "    cutoff: opt<f64> = none;\n"
        "    reset = fn(self: ref) { self.cutoff = none; }\n"
        "    useCutoff = fn(self, x: f64) f64 { return x; }\n"
        "    check = fn(self: ref) f64 {\n"
        "        if self.cutoff != none {\n"
        "            self.reset();\n"
        "            return self.useCutoff(self.cutoff);\n"
        "        }\n"
        "        return 0.0;\n"
        "    }\n"
        "}\n");
    EXPECT_TRUE(hasErrorCode(fieldCastInv.diagnostics, "nk:resolve:type_mismatch"))
        << dumpDiags(fieldCastInv.diagnostics).c_str();
}

TEST(ResolverReferenceTest, LoopAndBranchBorrowCfgLiveness)
{
    // Borrow declared INSIDE a loop body ends after its last use in that iteration.
    ResolvedProgram loopOk = resolveSource(
        "run = fn(n: i64) {\n"
        "    items = list(1.0, 2.0);\n"
        "    for _ in 1:n {\n"
        "        elem = &items[1];\n"
        "        *elem = 5.0;\n"
        "        items.push(3.0);\n"
        "    }\n"
        "}\n");
    EXPECT_TRUE(loopOk.ok()) << dumpDiags(loopOk.diagnostics).c_str();

    // Borrow declared OUTSIDE a loop and used inside stays live across loop body.
    ResolvedProgram loopBad = resolveSource(
        "run = fn(n: i64) {\n"
        "    items = list(1.0, 2.0);\n"
        "    elem = &items[1];\n"
        "    for _ in 1:n {\n"
        "        items.push(3.0);\n"
        "        print(*elem);\n"
        "    }\n"
        "}\n");
    EXPECT_TRUE(hasErrorCode(loopBad.diagnostics, "nk:resolve:live_borrow_conflict"))
        << dumpDiags(loopBad.diagnostics).c_str();
}

TEST(ResolverReferenceTest, FfiCAbiValidationMissingReturnAndCompoundAssign)
{
    ResolvedProgram badBind = resolveSource(
        "ffi = use(\"ffi\");\n"
        "run = fn() {\n"
        "    lib = ffi.open(\"mylib\");\n"
        "    f = lib.bind<fn(str) i32>(\"foo\");\n"
        "    print(f);\n"
        "}\n");
    EXPECT_TRUE(hasErrorCode(badBind.diagnostics, "nk:resolve:not_c_abi"))
        << dumpDiags(badBind.diagnostics).c_str();

    ResolvedProgram badCb = resolveSource(
        "ffi = use(\"ffi\");\n"
        "run = fn() {\n"
        "    cb = ffi.callback<fn(mat<f64>) void>(fn(m: mat<f64>) { });\n"
        "    print(cb);\n"
        "}\n");
    EXPECT_TRUE(hasErrorCode(badCb.diagnostics, "nk:resolve:not_c_abi"))
        << dumpDiags(badCb.diagnostics).c_str();

    ResolvedProgram missRet = resolveSource(
        "f = fn(c: bool) i64 {\n"
        "    if c { return 1; }\n"
        "}\n");
    EXPECT_TRUE(hasErrorCode(missRet.diagnostics, "nk:resolve:missing_return"))
        << dumpDiags(missRet.diagnostics).c_str();

    ResolvedProgram allRetIf = resolveSource(
        "f = fn(c: bool) i64 {\n"
        "    if c { return 1; } else { return 2; }\n"
        "}\n");
    EXPECT_TRUE(allRetIf.ok()) << dumpDiags(allRetIf.diagnostics).c_str();

    ResolvedProgram allRetMatch = resolveSource(
        "Color = enum { Red; Green; }\n"
        "f = fn(c: Color) i64 {\n"
        "    match c {\n"
        "        .Red { return 1; }\n"
        "        .Green { return 2; }\n"
        "    }\n"
        "}\n");
    EXPECT_TRUE(allRetMatch.ok()) << dumpDiags(allRetMatch.diagnostics).c_str();

    ResolvedProgram badDivEq = resolveSource(
        "run = fn() {\n"
        "    k: i64 = 10;\n"
        "    k /= 2;\n"
        "}\n");
    EXPECT_TRUE(hasErrorCode(badDivEq.diagnostics, "nk:resolve:type_mismatch"))
        << dumpDiags(badDivEq.diagnostics).c_str();
}

TEST(ResolverReferenceTest, ScriptHelperLocalFnGroupAfterScriptVars)
{
    const keel::StringRef src =
        "io = use(\"io\");\n"
        "raw = io.readText(\"data.txt\");\n"
        "helper = fn() str {\n"
        "    return raw;\n"
        "}\n"
        "out = helper();\n"
        "print(out);\n";
    ResolvedProgram prog = resolveSource(src);
    EXPECT_TRUE(prog.ok()) << dumpDiags(prog.diagnostics).c_str();
}

} // namespace
