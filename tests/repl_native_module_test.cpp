// tests/repl_native_module_test.cpp
// Unit tests for typed NativeModuleBuilder, packageSearchPaths, and AST-based ReplSession.
#include <gtest/gtest.h>

#include <keel/fs.h>
#include <numkit/engine/engine.hpp>
#include <numkit/engine/plugin_loader.hpp>
#include <numkit/nk_lang/lang.hpp>
#include <numkit/nk_lang/native_module.hpp>
#include <numkit/nk_lang/repl_session.hpp>
#include <numkit/nk_lang/runtime.hpp>

using namespace numkit;
using namespace numkit::nk_lang;

TEST(NkReplNativeModuleTest, TypedNativeModuleAndStaticChecking)
{
    Engine eng;
    install(eng);

    bool hasTemp = true;
    registerNativeModule(eng,
        NativeModuleBuilder("os_test")
            .fn("uname", "str", [](keel::ArrayRef<Value>) -> Value {
                return Value::fromString("cmdeck-unit");
            })
            .fn("tempC", "opt<i64>", [&hasTemp](keel::ArrayRef<Value>) -> Value {
                return hasTemp ? Value::intScalar(42) : Value::none();
            })
            .fn1("doubleIt", "n", "i64", "i64", [](keel::ArrayRef<Value> args) -> Value {
                return Value::intScalar(keel::as<keel::i64>(args[0].toScalar()) * 2);
            })
            .build());

    ReplSession repl(eng);
    auto r0 = repl.eval("os = use(\"os_test\")");
    ASSERT_TRUE(r0.ok) << r0.errorMessage.c_str();

    auto r1 = repl.eval("os.uname()");
    ASSERT_TRUE(r1.ok) << r1.errorMessage.c_str();
    EXPECT_EQ(r1.displayValue.as_ref(), "cmdeck-unit");

    auto r2 = repl.eval("os.tempC()");
    ASSERT_TRUE(r2.ok) << r2.errorMessage.c_str();
    EXPECT_EQ(r2.displayValue.as_ref(), "42");

    hasTemp = false;
    auto r3 = repl.eval("os.tempC() == none");
    ASSERT_TRUE(r3.ok) << r3.errorMessage.c_str();
    EXPECT_EQ(r3.displayValue.as_ref(), "true");

    auto r4 = repl.eval("os.doubleIt(21)");
    ASSERT_TRUE(r4.ok) << r4.errorMessage.c_str();
    EXPECT_EQ(r4.displayValue.as_ref(), "42");

    // Static type check must reject wrong argument type for typed native module fn.
    auto rBad = repl.eval("os.doubleIt(\"oops\")");
    EXPECT_FALSE(rBad.ok);
    EXPECT_EQ(rBad.errorId.as_ref(), "nk:resolve:type_mismatch");
}

TEST(NkReplNativeModuleTest, TypedStructAndReTypingAcrossReplLines)
{
    Engine eng;
    install(eng);
    ReplSession repl(eng);

    EXPECT_TRUE(isIncompleteReplInput("Pt = struct { x: f64;"));
    EXPECT_FALSE(isIncompleteReplInput("x = 21"));

    auto d0 = repl.eval("Pt = struct { x: f64; y: f64; sum = fn(self) f64 { return self.x + self.y; } }");
    ASSERT_TRUE(d0.ok) << d0.errorMessage.c_str();

    auto d1 = repl.eval("p = Pt(10.0, 32.0)");
    ASSERT_TRUE(d1.ok) << d1.errorMessage.c_str();

    auto d2 = repl.eval("p.sum()");
    ASSERT_TRUE(d2.ok) << d2.errorMessage.c_str();
    EXPECT_EQ(d2.displayValue.as_ref(), "42");

    // Re-typing an untyped variable in REPL should succeed.
    auto v1 = repl.eval("x = 21");
    ASSERT_TRUE(v1.ok) << v1.errorMessage.c_str();
    EXPECT_EQ(v1.displayValue.as_ref(), "x = 21");

    auto v2 = repl.eval("x * 2");
    ASSERT_TRUE(v2.ok) << v2.errorMessage.c_str();
    EXPECT_EQ(v2.displayValue.as_ref(), "42");

    auto v3 = repl.eval("x = \"retyped\"");
    ASSERT_TRUE(v3.ok) << v3.errorMessage.c_str();
    EXPECT_EQ(v3.displayValue.as_ref(), "x = retyped");

    // Void expression (`print(...)`) must work without `__nk_repl_ans` error.
    auto vp = repl.eval("print(\"hi\")");
    ASSERT_TRUE(vp.ok) << vp.errorMessage.c_str();
    EXPECT_EQ(vp.printedOutput.as_ref(), "hi\n");

    repl.reset();
    auto afterReset = repl.eval("x + 1");
    EXPECT_FALSE(afterReset.ok);
}

TEST(NkReplNativeModuleTest, BarePackageResolvedFromPluginSearchPaths)
{
    auto tmp = keel::fs_create_temp_dir("nk_pkg_search_");
    ASSERT_TRUE(tmp.is_ok());
    const keel::String pkgDir = keel::path_join(tmp.value().as_ref(), "demo_pkg");
    keel::discard(keel::fs_create_dirs(pkgDir.as_ref()));
    const keel::String modPath = keel::path_join(pkgDir.as_ref(), "mod.nk");
    keel::discard(keel::fs_write_text(modPath.as_ref(),
        "pub answer = fn() i64 { return 42; }\n"));

    Engine eng;
    install(eng);
    eng.pluginLoader().addSearchPath(tmp.value().as_ref());

    ExecOptions opts;
    opts.entryVirtualPath = keel::String::from("/elsewhere/main.nk");
    auto res = evalSourceSafe(eng, "p = use(\"demo_pkg\");\nprint(p.answer());\n", opts);
    keel::discard(keel::fs_remove_all(tmp.value().as_ref()));
    ASSERT_TRUE(res.ok) << res.errorMessage.c_str();
}

TEST(NkReplNativeModuleTest, NativeStructsNamedArgsAndTrailingCommentEcho)
{
    Engine eng;
    install(eng);

    NativeStructFieldDef memFields[2]{
        {keel::String::from("usedMib"), keel::String::from("i64")},
        {keel::String::from("totalMib"), keel::String::from("i64")},
    };
    NativeStructFieldDef procFields[2]{
        {keel::String::from("pid"), keel::String::from("i64")},
        {keel::String::from("name"), keel::String::from("str")},
    };
    NativeModuleBuilder b("sys_demo");
    b.structType("MemInfo", keel::ArrayRef<NativeStructFieldDef>(memFields, 2u));
    b.structType("ProcInfo", keel::ArrayRef<NativeStructFieldDef>(procFields, 2u));
    b.fn("mem", "MemInfo", [](keel::ArrayRef<Value>) -> Value {
        NativeFieldValue fv[2]{
            {"usedMib", Value::intScalar(128)},
            {"totalMib", Value::intScalar(1024)},
        };
        return makeNativeStruct("MemInfo", keel::ArrayRef<NativeFieldValue>(fv, 2u));
    });
    b.fn("procs", "list<ProcInfo>", [](keel::ArrayRef<Value>) -> Value {
        keel::Array<Value> items;
        NativeFieldValue f0[2]{{"pid", Value::intScalar(10)}, {"name", Value::fromString("init")}};
        NativeFieldValue f1[2]{{"pid", Value::intScalar(20)}, {"name", Value::fromString("shell")}};
        items.push_back(makeNativeStruct("ProcInfo", keel::ArrayRef<NativeFieldValue>(f0, 2u)));
        items.push_back(makeNativeStruct("ProcInfo", keel::ArrayRef<NativeFieldValue>(f1, 2u)));
        return makeNativeList(keel::move(items));
    });
    b.fn2("sub", "a", "i64", "b", "i64", "i64", [](keel::ArrayRef<Value> args) -> Value {
        return Value::intScalar(keel::as<keel::i64>(args[0].toScalar()) - keel::as<keel::i64>(args[1].toScalar()));
    });
    registerNativeModule(eng, b.build());

    ReplSession repl(eng);
    ASSERT_TRUE(repl.eval("s = use(\"sys_demo\")").ok);

    // Semicolon followed by trailing comment must still suppress echo.
    auto rSil = repl.eval("q = 7; // quiet comment");
    ASSERT_TRUE(rSil.ok) << rSil.errorMessage.c_str();
    EXPECT_TRUE(rSil.displayValue.empty());

    // Persist native struct and list<Struct> across REPL lines.
    auto rm = repl.eval("m = s.mem()");
    ASSERT_TRUE(rm.ok) << rm.errorMessage.c_str();
    auto rm2 = repl.eval("m.totalMib - m.usedMib");
    ASSERT_TRUE(rm2.ok) << rm2.errorMessage.c_str();
    EXPECT_EQ(rm2.displayValue.as_ref(), "896");

    auto rp = repl.eval("ps = s.procs()");
    ASSERT_TRUE(rp.ok) << rp.errorMessage.c_str();
    auto rp2 = repl.eval("ps[2].name");
    ASSERT_TRUE(rp2.ok) << rp2.errorMessage.c_str();
    EXPECT_EQ(rp2.displayValue.as_ref(), "shell");

    // Runtime TypeId stamping enables `isa<...>` and accurate cross-struct equality.
    auto rIsa = evalSourceSafe(eng,
        "s = use(\"sys_demo\");\n"
        "Other = struct { usedMib: i64; totalMib: i64; }\n"
        "m = s.mem();\n"
        "ps = s.procs();\n"
        "checkMem = fn(v: any) bool { return isa<s.MemInfo>(v); }\n"
        "checkProc = fn(v: any) bool { return isa<s.ProcInfo>(v); }\n"
        "eqAny = fn(a: any, b: any) bool { return a == b; }\n"
        "r1 = checkMem(m);\n"
        "r2 = checkProc(m);\n"
        "r3 = checkProc(ps[1]);\n"
        "r4 = eqAny(m, Other(128, 1024));\n");
    ASSERT_TRUE(rIsa.ok) << rIsa.errorMessage.c_str();
    EXPECT_TRUE(eng.getVariable("r1") && eng.getVariable("r1")->toBool());
    EXPECT_TRUE(eng.getVariable("r2") && !eng.getVariable("r2")->toBool());
    EXPECT_TRUE(eng.getVariable("r3") && eng.getVariable("r3")->toBool());
    EXPECT_TRUE(eng.getVariable("r4") && !eng.getVariable("r4")->toBool());

    // Named argument reordering (.b first, .a second).
    auto rn = repl.eval("s.sub(.b = 8, .a = 50)");
    ASSERT_TRUE(rn.ok) << rn.errorMessage.c_str();
    EXPECT_EQ(rn.displayValue.as_ref(), "42");

    // Unknown named argument rejected at compile time.
    auto rBadName = repl.eval("s.sub(.nope = 1, .b = 2)");
    EXPECT_FALSE(rBadName.ok);
    EXPECT_EQ(rBadName.errorId.as_ref(), "nk:resolve:unknown_named_arg");
}
