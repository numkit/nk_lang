// tests/stage2_json_bin_test.cpp
// Stage 2 tests for use("json"), use("bin"), and trailing-block ref mutations.
#include <gtest/gtest.h>

#include <keel/string.h>
#include <numkit/engine/engine.hpp>
#include <numkit/nk_lang/native_module.hpp>
#include <numkit/nk_lang/runtime.hpp>

namespace {

using namespace numkit;
using namespace numkit::nk_lang;

TEST(Stage2JsonBinTest, JsonRoundTripStructsEnumsOptsCollectionsAndMatrices)
{
    Engine eng;
    keel::String out;
    auto prev = eng.swapOutputFunc([&out](keel::StringRef s) { out.append(s); });
    const keel::StringRef src = R"(
        json = use("json");

        Mode = enum { Fast; Accurate; }

        Cfg = struct {
            name: str;
            count: i64 = 7;
            ratio: f64;
            ok: bool;
            mode: Mode;
            note: opt<str> = none;
            tags: list<str>;
            weights: mat<f64, 1, 3>;
            grid: mat<f64, 2, 2>;
        }

        c = Cfg(
            .name = "alpha",
            .ratio = 2.5,
            .ok = true,
            .mode = .Accurate,
            .tags = list("a", "b"),
            .weights = [1.0, 2.0, 3.0],
            .grid = [1.0, 2.0; 3.0, 4.0],
        );

        s = json.encode(c, .pretty = true);
        d = json.decode<Cfg>(s);
        print(d.name, d.count, d.ratio, d.ok, d.note == none, numel(d.tags), d.weights[2], d.grid[2, 1]);

        raw = `{"name":"beta","ratio":1.25,"ok":false,"mode":"Fast","tags":["x"],"weights":[4,5,6],"grid":{"dims":[2,2],"data":[1,3,2,4]}}`;
        d2 = json.decode<Cfg>(raw);
        print(d2.name, d2.count, d2.ratio, d2.ok, d2.grid[1, 2]);
    )";
    auto r = evalSourceSafe(eng, src);
    eng.setOutputFunc(keel::move(prev));
    ASSERT_TRUE(r.ok) << r.errorMessage.c_str();
    EXPECT_EQ(out, "alpha 7 2.5 true true 2 2 3\nbeta 7 1.25 false 2\n");
}

TEST(Stage2JsonBinTest, BinPackUnpackPodEndiannessAndAlignment)
{
    Engine eng;
    keel::String out;
    auto prev = eng.swapOutputFunc([&out](keel::StringRef s) { out.append(s); });
    const keel::StringRef src = R"(
        bin = use("bin");

        Kind = enum<u8> { Idle = 0; Run = 2; }

        Header = struct {
            tag: u8;
            val: u32;
            kind: Kind;
            flag: bool;
        }

        h = Header(.tag = u8(0xAA), .val = u32(0x01020304), .kind = .Run, .flag = true);
        pLittle = bin.pack(h, .endian = .Little, .align = .Packed);
        pBig = bin.pack(h, .endian = .Big, .align = .Packed);
        pC = bin.pack(h, .endian = .Little, .align = .C);

        h1, next1 = bin.unpack<Header>(pLittle, .endian = .Little, .align = .Packed, .offset = 1);
        h2, next2 = bin.unpack<Header>(pBig, .endian = .Big, .align = .Packed, .offset = 1);
        h3, next3 = bin.unpack<Header>(pC, .endian = .Little, .align = .C, .offset = 1);

        print(numel(pLittle), next1, numel(pC), next3);
        print(h1.tag == u8(0xAA), h1.val == u32(0x01020304), h1.flag);
        print(h2.tag == u8(0xAA), h2.val == u32(0x01020304), h2.flag);
        print(h3.tag == u8(0xAA), h3.val == u32(0x01020304), h3.flag);
        print(pLittle[2] == u8(0x04), pBig[2] == u8(0x01));
    )";
    auto r = evalSourceSafe(eng, src);
    eng.setOutputFunc(keel::move(prev));
    ASSERT_TRUE(r.ok) << r.errorMessage.c_str();
    EXPECT_EQ(out, "7 8 12 13\ntrue true true\ntrue true true\ntrue true true\ntrue true\n");
}

TEST(Stage2JsonBinTest, TrailingBlockMutatesOuterLocalsAndSelfRef)
{
    Engine eng;
    NativeFnDef boxDef;
    boxDef.name = keel::String::from("Box");
    boxDef.params.push_back({keel::String::from("gap"), keel::String::from("f64"), true, false});
    boxDef.returnTypeText = keel::String::from("void");
    boxDef.acceptsTrailingBlock = true;
    boxDef.contextCallback = [](NativeCallContext &ctx) -> Value {
        if (const Value *tb = ctx.trailingBlock())
            keel::discard(ctx.invokeClosure(*tb));
        return Value::none();
    };
    NativeFnDef actDef;
    actDef.name = keel::String::from("Action");
    actDef.params.push_back({keel::String::from("label"), keel::String::from("str"), false, false});
    actDef.returnTypeText = keel::String::from("bool");
    actDef.contextCallback = [](NativeCallContext &) -> Value {
        return Value::logicalScalar(true);
    };
    registerNativeModule(eng, NativeModuleBuilder("layout")
        .fnDef(keel::move(boxDef))
        .fnDef(keel::move(actDef))
        .build());

    keel::String out;
    auto prev = eng.swapOutputFunc([&out](keel::StringRef s) { out.append(s); });
    const keel::StringRef src = R"(
        lay = use("layout");

        Counter = struct {
            n: i64 = 0;
            step = fn(self: ref) {
                lay.Box(.gap = 4.0) {
                    if lay.Action("Inc") {
                        self.n += 1;
                    }
                }
            }
        }

        c = Counter();
        c.step();
        localCount = 10;
        lay.Box(.gap = 4.0) {
            localCount += 5;
        }
        print(c.n, localCount);
    )";
    auto r = evalSourceSafe(eng, src);
    eng.setOutputFunc(keel::move(prev));
    ASSERT_TRUE(r.ok) << r.errorMessage.c_str();
    EXPECT_EQ(out, "1 15\n");

    // Verify bare Engine with only nk_lang does NOT have built-in "ui"
    Engine bare;
    auto rBare = evalSourceSafe(bare, R"(u = use("ui");)");
    EXPECT_FALSE(rBare.ok);
}

TEST(Stage2JsonBinTest, NativeModuleOverloadsAndHandleMethodOverloads)
{
    struct BoxHandle final : NativeHandleObject {
        keel::String last;
        keel::StringRef typeTag() const noexcept override { return "ov.Sink"; }
    };

    Engine eng;
    NativeOpaqueTypeDef boxTy;
    boxTy.name = keel::String::from("Sink");
    {
        NativeFnDef m;
        m.name = keel::String::from("put");
        m.params.push_back({keel::String::from("v"), keel::String::from("i64"), false, false});
        m.returnTypeText = keel::String::from("str");
        m.contextCallback = [](NativeCallContext &ctx) -> Value {
            auto *h = static_cast<BoxHandle *>(tryNativeHandle(ctx.selfValue(), "ov.Sink"));
            h->last = keel::format("i:{}", ctx.readI64Value(ctx.args()[0]));
            return ctx.makeStringValue(h->last.as_ref());
        };
        boxTy.methods.push_back(keel::move(m));
    }
    {
        NativeFnDef m;
        m.name = keel::String::from("put");
        m.params.push_back({keel::String::from("v"), keel::String::from("str"), false, false});
        m.returnTypeText = keel::String::from("str");
        m.contextCallback = [](NativeCallContext &ctx) -> Value {
            auto *h = static_cast<BoxHandle *>(tryNativeHandle(ctx.selfValue(), "ov.Sink"));
            h->last = keel::format("s:{}", ctx.args()[0].toString());
            return ctx.makeStringValue(h->last.as_ref());
        };
        boxTy.methods.push_back(keel::move(m));
    }
    NativeFnDef tagI, tagF, tagS, mkSink;
    tagI.name = keel::String::from("tag");
    tagI.params.push_back({keel::String::from("x"), keel::String::from("i64"), false, false});
    tagI.returnTypeText = keel::String::from("str");
    tagI.contextCallback = [](NativeCallContext &ctx) -> Value {
        return ctx.makeStringValue(keel::format("i64:{}", ctx.readI64Value(ctx.args()[0])).as_ref());
    };
    tagF.name = keel::String::from("tag");
    tagF.params.push_back({keel::String::from("x"), keel::String::from("f64"), false, false});
    tagF.returnTypeText = keel::String::from("str");
    tagF.contextCallback = [](NativeCallContext &ctx) -> Value {
        return ctx.makeStringValue(keel::format("f64:{}", ctx.readF64Value(ctx.args()[0])).as_ref());
    };
    tagS.name = keel::String::from("tag");
    tagS.params.push_back({keel::String::from("x"), keel::String::from("str"), false, false});
    tagS.params.push_back({keel::String::from("prefix"), keel::String::from("str"), true, false});
    tagS.returnTypeText = keel::String::from("str");
    tagS.contextCallback = [](NativeCallContext &ctx) -> Value {
        const Value *pf = ctx.posOrNamedArg(1u, "prefix");
        const keel::String pfx = pf ? pf->toString() : keel::String{};
        return ctx.makeStringValue(keel::format("str:{}{}", pfx, ctx.args()[0].toString()).as_ref());
    };
    mkSink.name = keel::String::from("makeSink");
    mkSink.returnTypeText = keel::String::from("ov.Sink");
    mkSink.contextCallback = [](NativeCallContext &) -> Value {
        return makeNativeHandle("ov.Sink", keel::make_arc<BoxHandle>());
    };

    registerNativeModule(eng, NativeModuleBuilder("ov")
        .opaqueType(keel::move(boxTy))
        .fnDef(keel::move(tagI))
        .fnDef(keel::move(tagF))
        .fnDef(keel::move(tagS))
        .fnDef(keel::move(mkSink))
        .build());

    keel::String out;
    auto prev = eng.swapOutputFunc([&out](keel::StringRef s) { out.append(s); });
    const keel::StringRef src = R"(
        ov = use("ov");
        print(ov.tag(i64(7)), ov.tag(2.5), ov.tag("hi", .prefix = "p:"));
        sk = ov.makeSink();
        print(sk.put(i64(9)), sk.put("ok"));
    )";
    auto r = evalSourceSafe(eng, src);
    eng.setOutputFunc(keel::move(prev));
    ASSERT_TRUE(r.ok) << r.errorMessage.c_str();
    EXPECT_EQ(out, "i64:7 f64:2.5 str:p:hi\ni:9 s:ok\n");

    // Negative compile-time check: bool matches none of tag(i64), tag(f64), tag(str, .prefix?)
    auto rBad = evalSourceSafe(eng, R"(
        ov = use("ov");
        x = ov.tag(true);
    )");
    EXPECT_FALSE(rBad.ok);
}

TEST(Stage2JsonBinTest, JsonEdgeCasesNonFiniteComplexColumnAndAny)
{
    {
        Engine eng;
        const keel::StringRef src = R"(
            json = use("json");
            s = json.encode(nan);
        )";
        auto r = evalSourceSafe(eng, src);
        EXPECT_FALSE(r.ok);
    }
    {
        Engine eng;
        keel::String out;
        auto prev = eng.swapOutputFunc([&out](keel::StringRef s) { out.append(s); });
        const keel::StringRef src = R"(
            json = use("json");
            sNaN = json.encode(nan, .allowNonFinite = true);
            sInf = json.encode(inf, .allowNonFinite = true);
            print(sNaN, sInf);

            z = [1.0 + 2.0i, 3.0 - 4.0i; -5.0 + 0.5i, 6.0 + 0.0i];
            zs = json.encode(z);
            zd = json.decode<mat<c64, 2, 2>>(zs);
            print(real(zd[1, 2]), imag(zd[1, 2]), real(zd[2, 1]), imag(zd[2, 1]));

            col = json.decode<mat<f64, 4, 1>>(`[10, 20, 30, 40]`);
            print(col[1, 1], col[4, 1]);

            a = json.decode<any>(`{"k":42,"v":[1,2]}`);
            print(a["k"], numel(a["v"]));
        )";
        auto r = evalSourceSafe(eng, src);
        eng.setOutputFunc(keel::move(prev));
        ASSERT_TRUE(r.ok) << r.errorMessage.c_str();
        EXPECT_EQ(out, "\"NaN\" \"Infinity\"\n3 -4 -5 0.5\n10 40\n42 2\n");
    }
}

TEST(Stage2JsonBinTest, BinUnpackValidationEofAndTryMultiReturn)
{
    Engine eng;
    keel::String out;
    auto prev = eng.swapOutputFunc([&out](keel::StringRef s) { out.append(s); });
    const keel::StringRef src = R"(
        bin = use("bin");

        Kind = enum<u8> { Idle = 0; Run = 2; }
        Header = struct {
            tag: u8;
            val: u32;
            kind: Kind;
            flag: bool;
        }

        h0 = Header(.tag = u8(0x5A), .val = u32(0x11223344), .kind = .Run, .flag = true);
        pLittle = bin.pack(h0, .endian = .Little, .align = .Packed);

        badBool = pLittle;
        badBool[7] = u8(2);
        gotBadBool = false;
        try {
            bin.unpack<Header>(badBool, .offset = 1);
        } catch e {
            gotBadBool = (e.id == "nk:bin_invalid_bool");
        }

        badEnum = pLittle;
        badEnum[6] = u8(9);
        gotBadEnum = false;
        try {
            bin.unpack<Header>(badEnum, .offset = 1);
        } catch e {
            gotBadEnum = (e.id == "nk:bin_invalid_enum");
        }

        shortBuf = [u8(1), u8(2), u8(3)];
        gotEof = false;
        try {
            bin.unpack<Header>(shortBuf, .offset = 1);
        } catch e {
            gotEof = (e.id == "nk:bin_eof");
        }

        h, next = try {
            bin.unpack<Header>(pLittle, .offset = 1)
        } catch _ {
            return;
        };
        print(gotBadBool, gotBadEnum, gotEof, h.tag == u8(0x5A), h.val == u32(0x11223344), next);
    )";
    auto r = evalSourceSafe(eng, src);
    eng.setOutputFunc(keel::move(prev));
    ASSERT_TRUE(r.ok) << r.errorMessage.c_str();
    EXPECT_EQ(out, "true true true true true 8\n");
}

} // namespace
