#include <gtest/gtest.h>

#include <numkit/engine/engine.hpp>
#include <numkit/nk_lang/lang.hpp>
#include <numkit/nk_lang/native_module.hpp>
#include <numkit/nk_lang/resolver.hpp>
#include <numkit/nk_lang/runtime.hpp>

namespace {

using namespace numkit;
using namespace numkit::nk_lang;

bool hasCode(const keel::Array<Diagnostic> &diags, keel::StringRef code)
{
    for (const auto &d : diags) {
        if (d.code.as_ref() == code) return true;
    }
    return false;
}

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

TEST(ResolverTest, ReferenceAnalyzerAppResolvesCleanly)
{
    const keel::StringRef src =
        "dsp = use(\"dsp\");\n"
        "ui  = use(\"layout\");\n"
        "pub SPECTRUM_BINS = 512;\n"
        "pub RangeConfig = struct {\n"
        "    minFreqHz: f64 = 10.0;\n"
        "    maxFreqHz: f64 = 500.0;\n"
        "    span = fn(self) f64 {\n"
        "        return self.maxFreqHz - self.minFreqHz;\n"
        "    }\n"
        "    clampToNyquist = fn(self: ref, sampleRate: f64) {\n"
        "        nyq = 0.5 * sampleRate;\n"
        "        if self.maxFreqHz > nyq {\n"
        "            self.maxFreqHz = nyq;\n"
        "        }\n"
        "    }\n"
        "}\n"
        "recomputeSpectrum = fn(app: ref<AnalyzerApp>) {\n"
        "    n = 1024;\n"
        "    t = (0 : n - 1) / app.sampleRate;\n"
        "    sig = sin(2.0 * pi * 120.0 * t) + 0.2 * randn(1, n);\n"
        "    spec = abs(dsp.fft(sig .* dsp.hann(n).'));\n"
        "    db = 20.0 * log10(spec[1:SPECTRUM_BINS] + 1e-12);\n"
        "    mutedBins = (db < app.thresholdDb) & (db > -120.0);\n"
        "    db[mutedBins] = -120.0;\n"
        "    app.spectrumDb = db;\n"
        "}\n"
        "pub AnalyzerApp = struct {\n"
        "    sampleRate:  f64;\n"
        "    cfg:         RangeConfig;\n"
        "    thresholdDb: f64 = -40.0;\n"
        "    spectrumDb:  mat<f64, 1, SPECTRUM_BINS>;\n"
        "    paused:      bool = false;\n"
        "    create = fn(sampleRate: f64) AnalyzerApp {\n"
        "        if sampleRate <= 0.0 {\n"
        "            error(\"dsp:invalid_sr\", \"sampleRate must be positive\");\n"
        "        }\n"
        "        cfg = RangeConfig(.minFreqHz = 20.0, .maxFreqHz = 1000.0);\n"
        "        cfg.clampToNyquist(sampleRate);\n"
        "        app = AnalyzerApp(\n"
        "            .sampleRate = sampleRate,\n"
        "            .cfg = cfg,\n"
        "            .spectrumDb = zeros(1, SPECTRUM_BINS),\n"
        "        );\n"
        "        recomputeSpectrum(&app);\n"
        "        return app;\n"
        "    }\n"
        "    view = fn(self: ref) {\n"
        "        ui.Card(.gap = 12.0, .padding = 16.0) {\n"
        "            ui.Heading(\"Spectrum Monitor\");\n"
        "            if ui.Slider(&self.thresholdDb, -100.0, 0.0, .format = \"{:.1f} dB\") {\n"
        "                recomputeSpectrum(self);\n"
        "            }\n"
        "            ui.SurfaceWidget(.height = 180.0, .draw = fn(canvas, rect) {\n"
        "                n = 64;\n"
        "                canvas.fillRoundedRect(rect, .radius = 6.0, .color = 0x111827FF);\n"
        "                canvas.strokePolyline(rect, self.spectrumDb, .gridDivs = n,\n"
        "                                      .minY = -120.0, .maxY = 0.0, .color = 0x38BDF8FF);\n"
        "            });\n"
        "            ui.Row(.gap = 8.0) {\n"
        "                if ui.Button(if self.paused { \"Resume\" } else { \"Pause\" }) {\n"
        "                    self.paused = !self.paused;\n"
        "                }\n"
        "                if ui.Button(\"Boost +3 dB\") {\n"
        "                    self.thresholdDb += 3.0;\n"
        "                    recomputeSpectrum(self);\n"
        "                }\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n";
    keel::HashMap<keel::String, NativeModuleDef> mockMods;
    NativeModuleDef layMod;
    layMod.name = keel::String::from("layout");
    NativeOpaqueTypeDef surfTy;
    surfTy.name = keel::String::from("Surface");
    {
        NativeFnDef m;
        m.name = keel::String::from("fillRoundedRect");
        m.params.push_back({keel::String::from("rect"), keel::String::from("layout.Bounds"), false, false});
        m.params.push_back({keel::String::from("radius"), keel::String::from("f64"), true, false});
        m.params.push_back({keel::String::from("color"), keel::String::from("u64"), true, false});
        m.returnTypeText = keel::String::from("void");
        surfTy.methods.push_back(keel::move(m));
    }
    {
        NativeFnDef m;
        m.name = keel::String::from("strokePolyline");
        m.params.push_back({keel::String::from("rect"), keel::String::from("layout.Bounds"), false, false});
        m.params.push_back({keel::String::from("data"), keel::String::from("any"), false, false});
        m.params.push_back({keel::String::from("gridDivs"), keel::String::from("i64"), true, false});
        m.params.push_back({keel::String::from("minY"), keel::String::from("f64"), true, false});
        m.params.push_back({keel::String::from("maxY"), keel::String::from("f64"), true, false});
        m.params.push_back({keel::String::from("color"), keel::String::from("u64"), true, false});
        m.returnTypeText = keel::String::from("void");
        surfTy.methods.push_back(keel::move(m));
    }
    layMod.opaqueTypes.push_back(keel::move(surfTy));
    NativeOpaqueTypeDef boundsTy;
    boundsTy.name = keel::String::from("Bounds");
    boundsTy.fields.push_back({keel::String::from("x"), keel::String::from("f64")});
    boundsTy.fields.push_back({keel::String::from("y"), keel::String::from("f64")});
    boundsTy.fields.push_back({keel::String::from("w"), keel::String::from("f64")});
    boundsTy.fields.push_back({keel::String::from("h"), keel::String::from("f64")});
    layMod.opaqueTypes.push_back(keel::move(boundsTy));
    auto addBox = [&](keel::StringRef nm) {
        NativeFnDef f; f.name = keel::String::from(nm);
        f.params.push_back({keel::String::from("gap"), keel::String::from("f64"), true, false});
        f.params.push_back({keel::String::from("padding"), keel::String::from("f64"), true, false});
        f.returnTypeText = keel::String::from("void");
        f.acceptsTrailingBlock = true;
        layMod.functions.push_back(keel::move(f));
    };
    addBox("Card"); addBox("Row");
    {
        NativeFnDef f; f.name = keel::String::from("Heading");
        f.params.push_back({keel::String::from("text"), keel::String::from("str"), false, false});
        f.returnTypeText = keel::String::from("void");
        layMod.functions.push_back(keel::move(f));
    }
    {
        NativeFnDef f; f.name = keel::String::from("Button");
        f.params.push_back({keel::String::from("label"), keel::String::from("str"), false, false});
        f.returnTypeText = keel::String::from("bool");
        layMod.functions.push_back(keel::move(f));
    }
    {
        NativeFnDef f; f.name = keel::String::from("Slider");
        f.params.push_back({keel::String::from("value"), keel::String::from("ref<any>"), false, false});
        f.params.push_back({keel::String::from("min"), keel::String::from("f64"), false, false});
        f.params.push_back({keel::String::from("max"), keel::String::from("f64"), false, false});
        f.params.push_back({keel::String::from("format"), keel::String::from("str"), true, false});
        f.returnTypeText = keel::String::from("bool");
        layMod.functions.push_back(keel::move(f));
    }
    {
        NativeFnDef f; f.name = keel::String::from("SurfaceWidget");
        f.params.push_back({keel::String::from("height"), keel::String::from("f64"), true, false});
        f.params.push_back({keel::String::from("draw"), keel::String::from("fn(layout.Surface, layout.Bounds) void"), true, false});
        f.returnTypeText = keel::String::from("void");
        layMod.functions.push_back(keel::move(f));
    }
    mockMods.put(keel::String::from("layout"), keel::move(layMod));
    ResolveOptions ro;
    ro.nativeModules = &mockMods;
    ro.externalInspector = [](ExternalQueryKind q, keel::StringRef mod, keel::StringRef fn,
                              ExternalFnSig &sig, void *) -> bool {
        if (mod != "dsp") return false;
        if (q == ExternalQueryKind::ModuleExists) return true;
        if (fn == "fft" || fn == "hann") {
            sig = ExternalFnSig{};
            sig.maxOutputs = 1;
            sig.minArgs = 1;
            sig.maxArgs = 3;
            return true;
        }
        return false;
    };
    ResolvedProgram prog = resolveSource(src, ro);
    EXPECT_TRUE(prog.ok()) << dumpDiags(prog.diagnostics).c_str();
}

TEST(ResolverTest, ModuleDagImportsReexportAndCycleDetection)
{
    VirtualSourceMap vfs;
    vfs.add("app/cfg.nk", "pub BINS = 64;\nsecret = 7;\n");
    vfs.add("app/mod.nk", "pub cfg = use(\"./cfg\");\npub gain = fn(x: f64) f64 { return x * 2.0; }\n");
    vfs.add("app/main.nk",
            "m = use(\"./mod\");\n"
            "c = use(\"./cfg\");\n"
            "y = m.gain(1.5) + c.BINS;\n");
    ResolveOptions opts;
    opts.virtualFiles = &vfs;
    ResolvedProgram okProg = resolveFile("app/main.nk", opts);
    EXPECT_TRUE(okProg.ok()) << dumpDiags(okProg.diagnostics).c_str();

    // Private symbol access rejected across modules.
    vfs.add("app/bad.nk", "c = use(\"./cfg\");\nv = c.secret;\n");
    ResolvedProgram privProg = resolveFile("app/bad.nk", opts);
    EXPECT_TRUE(hasErrorCode(privProg.diagnostics, "nk:resolve:private_symbol"))
        << dumpDiags(privProg.diagnostics).c_str();

    // REPL mode allows internal module access.
    opts.allowInternalModuleAccess = true;
    ResolvedProgram replProg = resolveFile("app/bad.nk", opts);
    EXPECT_TRUE(replProg.ok()) << dumpDiags(replProg.diagnostics).c_str();
    opts.allowInternalModuleAccess = false;

    // Circular import detection.
    vfs.add("app/a.nk", "b = use(\"./b\");\npub X = 1;\n");
    vfs.add("app/b.nk", "a = use(\"./a\");\npub Y = 2;\n");
    ResolvedProgram cycProg = resolveFile("app/a.nk", opts);
    EXPECT_TRUE(hasErrorCode(cycProg.diagnostics, "nk:resolve:import_cycle"))
        << dumpDiags(cycProg.diagnostics).c_str();
}

TEST(ResolverTest, MFileInteropFunctionAndClassdef)
{
    VirtualSourceMap vfs;
    vfs.add("radar/cfar.m",
            "function [det, thr] = cfar(sig, pfa, opts)\n"
            "    arguments\n"
            "        sig double\n"
            "        pfa double = 1e-4\n"
            "        opts.GuardCells double = 2\n"
            "    end\n"
            "    det = sig > pfa;\n"
            "    thr = pfa;\n"
            "end\n");
    vfs.add("radar/main.nk",
            "cfar = use(\"./cfar\");\n"
            "s = zeros(1, 16);\n"
            "det, thr = cfar(s, 1e-3, .GuardCells = 4);\n");
    ResolveOptions opts;
    opts.virtualFiles = &vfs;
    opts.foreignInspector = [](keel::StringRef, keel::StringRef stem, MFileSig &sig, void *) -> bool {
        if (stem == "cfar") {
            sig.primaryName = keel::String::from("cfar");
            sig.maxOutputs = 2;
            sig.paramNames.push_back(keel::String::from("sig"));
            sig.paramNames.push_back(keel::String::from("pfa"));
            sig.paramNames.push_back(keel::String::from("opts"));
            sig.argBlockFields.push_back(keel::String::from("GuardCells"));
            return true;
        }
        return false;
    };
    ResolvedProgram p = resolveFile("radar/main.nk", opts);
    EXPECT_TRUE(p.ok()) << dumpDiags(p.diagnostics).c_str();

    // Unknown named argument on fixed-arity .m function rejected.
    vfs.add("radar/bad.nk",
            "cfar = use(\"./cfar\");\n"
            "s = zeros(1, 16);\n"
            "det, thr = cfar(s, 1e-3, .NoSuchOpt = 1);\n");
    ResolvedProgram p2 = resolveFile("radar/bad.nk", opts);
    EXPECT_TRUE(hasErrorCode(p2.diagnostics, "nk:resolve:unknown_named_arg"))
        << dumpDiags(p2.diagnostics).c_str();
}

TEST(ResolverTest, TypeAliasesCyclesAndPrivateInPublic)
{
    ResolvedProgram cyc = resolveSource("A = B;\nB = A;\n");
    EXPECT_TRUE(hasErrorCode(cyc.diagnostics, "nk:resolve:type_alias_cycle"))
        << dumpDiags(cyc.diagnostics).c_str();

    ResolvedProgram unused = resolveSource("Unused<T> = f64;\npub x: Unused<i32> = 1.0;\n");
    EXPECT_TRUE(hasErrorCode(unused.diagnostics, "nk:resolve:unused_type_param"))
        << dumpDiags(unused.diagnostics).c_str();

    ResolvedProgram rec = resolveSource("Node = struct { val: i64; next: Node; }\n");
    EXPECT_TRUE(hasErrorCode(rec.diagnostics, "nk:resolve:recursive_struct_by_value"))
        << dumpDiags(rec.diagnostics).c_str();

    ResolvedProgram pip = resolveSource(
        "Secret = struct { x: f64; }\n"
        "pub make = fn(s: Secret) f64 { return s.x; }\n");
    EXPECT_TRUE(hasErrorCode(pip.diagnostics, "nk:resolve:private_in_public"))
        << dumpDiags(pip.diagnostics).c_str();
}

TEST(ResolverTest, AmbiguousGenericReparsingAndLiterals)
{
    const keel::StringRef src =
        "f = fn(a: bool, b: bool) bool { return a && b; }\n"
        "test = fn(a: i64, b: i64, c: i64) bool {\n"
        "    return f(a < b, c > -1);\n"
        "}\n"
        "gain: f32 = 0.5;\n"
        "z: c32 = 1.0 + 2.5i;\n"
        "pkt: u8 = 0xFF;\n"
        "M = [1, 2; 3, 4];\n"
        "row: mat<f64, 1, _> = [];\n";
    ResolvedProgram p = resolveSource(src);
    EXPECT_TRUE(p.ok()) << dumpDiags(p.diagnostics).c_str();

    // Check literal out of range & >2^53.
    ResolvedProgram oor = resolveSource("b: u8 = 300;\n");
    EXPECT_TRUE(hasErrorCode(oor.diagnostics, "nk:resolve:literal_out_of_range"))
        << dumpDiags(oor.diagnostics).c_str();

    ResolvedProgram prec = resolveSource("x: f64 = 9007199254740993;\n");
    EXPECT_TRUE(hasErrorCode(prec.diagnostics, "nk:resolve:literal_out_of_range"))
        << dumpDiags(prec.diagnostics).c_str();
}

TEST(ResolverTest, PureConstsFmtTaskSendableAndJsonBin)
{
    ResolvedProgram okFmt = resolveSource(
        "s = fmt(\"gain = {:.1f} dB, raw = {:?}\", 3.5, [1, 2]);\n");
    EXPECT_TRUE(okFmt.ok()) << dumpDiags(okFmt.diagnostics).c_str();

    ResolvedProgram badFmt = resolveSource("s = fmt(\"{:.2f}\", [1, 2]);\n");
    EXPECT_TRUE(hasErrorCode(badFmt.diagnostics, "nk:resolve:fmt_non_scalar"))
        << dumpDiags(badFmt.diagnostics).c_str();

    ResolvedProgram badTask = resolveSource(
        "task = use(\"task\");\n"
        "ch = task.Channel<box<i64>>();\n");
    EXPECT_TRUE(hasErrorCode(badTask.diagnostics, "nk:resolve:not_sendable"))
        << dumpDiags(badTask.diagnostics).c_str();

    ResolvedProgram badBin = resolveSource(
        "bin = use(\"bin\");\n"
        "S = struct { name: str; }\n"
        "b = bin.pack(S(.name = \"a\"));\n");
    EXPECT_TRUE(hasErrorCode(badBin.diagnostics, "nk:resolve:not_bin_pod"))
        << dumpDiags(badBin.diagnostics).c_str();

    ResolvedProgram badPure = resolveSource(
        "io = use(\"io\");\n"
        "pub DATA = io.readText(\"x.txt\");\n");
    EXPECT_TRUE(hasErrorCode(badPure.diagnostics, "nk:resolve:pure_init_violation"))
        << dumpDiags(badPure.diagnostics).c_str();

    // Return-only generic R=void via Mutex.withLock & Sendable task.Channel<i64>.
    ResolvedProgram okTask = resolveSource(
        "task = use(\"task\");\n"
        "m = task.Mutex<i64>(0);\n"
        "m.withLock(fn(v: ref<i64>) { *v = 42; });\n");
    EXPECT_TRUE(okTask.ok()) << dumpDiags(okTask.diagnostics).c_str();
}

TEST(ResolverTest, GenericDeductionTrailingBlockAndMultiReturnTry)
{
    const keel::StringRef genSrc =
        "clamp<T> = fn(x: T, lo: T, hi: T) T {\n"
        "    if x < lo { return lo; }\n"
        "    if x > hi { return hi; }\n"
        "    return x;\n"
        "}\n"
        "y = clamp(0.5, 0, 1);\n";
    ResolvedProgram gp = resolveSource(genSrc);
    EXPECT_TRUE(gp.ok()) << dumpDiags(gp.diagnostics).c_str();
    EXPECT_GE(gp.monomorphs.size(), 1u);

    // User trailing-block container taking ref<fn()>
    keel::HashMap<keel::String, NativeModuleDef> trailMods;
    {
        NativeModuleDef m; m.name = keel::String::from("layout");
        NativeFnDef box; box.name = keel::String::from("Card"); box.returnTypeText = keel::String::from("void"); box.acceptsTrailingBlock = true;
        NativeFnDef hdr; hdr.name = keel::String::from("Heading");
        hdr.params.push_back({keel::String::from("t"), keel::String::from("str"), false, false});
        hdr.returnTypeText = keel::String::from("void");
        m.functions.push_back(keel::move(box)); m.functions.push_back(keel::move(hdr));
        trailMods.put(keel::String::from("layout"), keel::move(m));
    }
    ResolveOptions trailRo;
    trailRo.nativeModules = &trailMods;
    ResolvedProgram trailOk = resolveSource(
        "ui = use(\"layout\");\n"
        "Section = fn(title: str, body: ref<fn()>) {\n"
        "    ui.Card() { ui.Heading(title); body(); }\n"
        "}\n"
        "render = fn() {\n"
        "    Section(\"Hi\") { ui.Heading(\"Body\"); }\n"
        "}\n", trailRo);
    EXPECT_TRUE(trailOk.ok()) << dumpDiags(trailOk.diagnostics).c_str();

    // Escaping fn() does NOT accept a trailing block.
    ResolvedProgram trailBad = resolveSource(
        "NotContainer = fn(body: fn()) { body(); }\n"
        "render = fn() { NotContainer() { print(1); } }\n");
    EXPECT_TRUE(hasErrorCode(trailBad.diagnostics, "nk:resolve:trailing_block_not_ref_fn"))
        << dumpDiags(trailBad.diagnostics).c_str();

    // Multi-return passthrough across try { ... } catch _ { return; }
    ResolvedProgram mrTry = resolveSource(
        "bin = use(\"bin\");\n"
        "decodeOne = fn(bytes: mat<u8, 1, _>) {\n"
        "    val, nextOff = try { bin.unpack<i32>(bytes) } catch _ { return; };\n"
        "    print(val, nextOff);\n"
        "}\n");
    EXPECT_TRUE(mrTry.ok()) << dumpDiags(mrTry.diagnostics).c_str();
}

TEST(ResolverTest, BareResolverAndBareEngineRejectUninstalledToolbox)
{
    ResolvedProgram rp = resolveSource("dsp = use(\"dsp\");\n");
    EXPECT_FALSE(rp.ok());
    EXPECT_TRUE(hasErrorCode(rp.diagnostics, "nk:resolve:module_not_found"))
        << dumpDiags(rp.diagnostics).c_str();

    Engine bareEng;
    nk_lang::install(bareEng);
    auto r = nk_lang::evalSourceSafe(bareEng, "dsp = use(\"dsp\");\n");
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.errorId, "nk:resolve:module_not_found") << r.errorMessage.c_str();
}

} // namespace
