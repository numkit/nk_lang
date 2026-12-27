#include "frontend/builtin_sigs.hpp"

#include <keel/math.h>

namespace numkit::nk_lang {
namespace {

constexpr BuiltinConstSpec kPreludeConsts[] = {
    {"pi", kTypeF64, keel::kPi},
    {"inf", kTypeF64, keel::kInf},
    {"nan", kTypeF64, keel::kNaN},
};

constexpr BuiltinFnSpec kPreludeFns[] = {
    // Elementary & complex math (pure, real-domain closed per 8.5.2)
    {"sin", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"cos", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"tan", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"asin", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"acos", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"atan", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"atan2", BuiltinKind::ElemMathBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"y", "x"}, 2},
    {"sinh", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"cosh", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"tanh", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"exp", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"log", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"log2", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"log10", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"sqrt", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"cbrt", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"hypot", BuiltinKind::ElemMathBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"abs", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"sign", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"floor", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"ceil", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"round", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"trunc", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"real", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"z"}, 1},
    {"imag", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"z"}, 1},
    {"conj", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"z"}, 1},
    {"angle", BuiltinKind::ElemMathUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"z"}, 1},
    // Integer & saturating math
    {"idiv", BuiltinKind::IntMathBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"mod", BuiltinKind::IntMathBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"satadd", BuiltinKind::IntMathBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"satsub", BuiltinKind::IntMathBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"satmul", BuiltinKind::IntMathBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    // Bitwise
    {"bitand", BuiltinKind::BitBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"bitor", BuiltinKind::BitBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"bitxor", BuiltinKind::BitBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"bitnot", BuiltinKind::BitUnary, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"bitshl", BuiltinKind::BitBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "k"}, 2},
    {"bitshr", BuiltinKind::BitBinary, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "k"}, 2},
    // Matrix creation & geometry
    {"zeros", BuiltinKind::MatFactory, true, true, false, false, false, false, 0, -1, kTypeInvalid, kTypeInvalid, false, false, 1, {}, 0},
    {"ones", BuiltinKind::MatFactory, true, true, false, false, false, false, 0, -1, kTypeInvalid, kTypeInvalid, false, false, 1, {}, 0},
    {"eye", BuiltinKind::MatFactory, true, true, false, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 1, {}, 0},
    {"rand", BuiltinKind::MatFactory, false, true, false, false, false, false, 0, -1, kTypeInvalid, kTypeInvalid, false, false, 1, {}, 0},
    {"randn", BuiltinKind::MatFactory, false, true, false, false, false, false, 0, -1, kTypeInvalid, kTypeInvalid, false, false, 1, {}, 0},
    {"randi", BuiltinKind::MatFactory, false, true, false, false, false, false, 1, -1, kTypeInvalid, kTypeInvalid, false, false, 1, {}, 0},
    {"linspace", BuiltinKind::MatShape, true, false, false, false, false, false, 2, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"x1", "x2", "n"}, 3},
    {"logspace", BuiltinKind::MatShape, true, false, false, false, false, false, 2, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"x1", "x2", "n"}, 3},
    {"reshape", BuiltinKind::MatShape, true, true, false, false, false, false, 2, -1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"repmat", BuiltinKind::MatShape, true, true, false, false, false, false, 2, -1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"transpose", BuiltinKind::MatShape, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"outer", BuiltinKind::MatShape, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"dot", BuiltinKind::MatReduction, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2},
    {"scalar", BuiltinKind::MatReduction, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"sum", BuiltinKind::MatReduction, true, false, true, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "dim"}, 2},
    {"mean", BuiltinKind::MatReduction, true, false, true, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "dim"}, 2},
    {"min", BuiltinKind::MatReduction, true, false, true, false, false, true, 1, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "y", "dim"}, 3},
    {"max", BuiltinKind::MatReduction, true, false, true, false, false, true, 1, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "y", "dim"}, 3},
    {"size", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "dim"}, 2},
    {"length", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 1, kTypeI64, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"numel", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 1, kTypeI64, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"ndims", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 1, kTypeI64, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"isempty", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 1, kTypeBool, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"anyof", BuiltinKind::MatReduction, true, false, true, false, false, false, 1, 2, kTypeBool, kTypeInvalid, false, false, 0, {"mask", "dim"}, 2},
    {"allof", BuiltinKind::MatReduction, true, false, true, false, false, false, 1, 2, kTypeBool, kTypeInvalid, false, false, 0, {"mask", "dim"}, 2},
    {"isequal", BuiltinKind::MatPred, true, true, false, false, false, false, 2, -1, kTypeBool, kTypeInvalid, false, false, 0, {}, 0},
    {"isequaln", BuiltinKind::MatPred, true, true, false, false, false, false, 2, -1, kTypeBool, kTypeInvalid, false, false, 0, {}, 0},
    {"isnone", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 1, kTypeBool, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"isnan", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"isinf", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"isfinite", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"find", BuiltinKind::MatShape, true, false, false, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"mask", "k"}, 2},
    {"nnz", BuiltinKind::MatPred, true, false, false, false, false, false, 1, 1, kTypeI64, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"where", BuiltinKind::ControlFlow, true, false, false, false, false, false, 3, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"mask", "a", "b"}, 3},
    {"swapelems", BuiltinKind::SwapElems, false, false, false, false, true, false, 3, 3, kTypeVoid, kTypeInvalid, false, false, 0, {"arr", "i", "j"}, 3},
    {"droprows", BuiltinKind::MatShape, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "idx"}, 2},
    {"dropcols", BuiltinKind::MatShape, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "idx"}, 2},
    {"eachrow", BuiltinKind::IterFactory, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"eachcol", BuiltinKind::IterFactory, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    {"eachslice", BuiltinKind::IterFactory, true, false, true, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "dim"}, 2},
    {"stack", BuiltinKind::MatShape, true, false, true, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "dim"}, 2},
    {"blockmat", BuiltinKind::MatShape, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1},
    // Type/utility intrinsics
    {"isa", BuiltinKind::TypeIntrinsic, true, false, false, false, false, false, 1, 1, kTypeBool, kTypeInvalid, false, false, 1, {"x"}, 1},
    {"unwrapOr", BuiltinKind::TypeIntrinsic, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "fallback"}, 2},
    {"bitcast", BuiltinKind::TypeIntrinsic, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 1, {"x"}, 1},
    {"fmt", BuiltinKind::Fmt, true, true, false, false, false, false, 1, -1, kTypeStr, kTypeInvalid, false, false, 0, {}, 0},
    {"print", BuiltinKind::IoPrint, false, true, false, false, true, false, 0, -1, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0},
    {"error", BuiltinKind::ErrorFn, false, false, false, true, false, false, 1, 2, kTypeNever, kTypeInvalid, false, false, 0, {}, 0},
    {"assert", BuiltinKind::AssertFn, false, false, true, false, true, false, 1, 2, kTypeVoid, kTypeInvalid, false, false, 0, {"cond", "message"}, 2},
};

struct StdModEntry { keel::StringRef mod; BuiltinFnSpec spec; };
constexpr StdModEntry kStdModFns[] = {
    {"dsp", {"fft", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "n", "dim"}, 3}},
    {"dsp", {"ifft", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"x", "n", "dim"}, 3}},
    {"dsp", {"hann", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"n"}, 1}},
    {"dsp", {"hamming", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"n"}, 1}},
    {"dsp", {"blackman", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"n"}, 1}},
    {"dsp", {"window", BuiltinKind::ModuleFn, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"kind", "n"}, 2}},
    {"dsp", {"rms", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 2, kTypeF64, kTypeInvalid, false, false, 0, {"x", "dim"}, 2}},
    {"dsp", {"db2mag", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"db"}, 1}},
    {"dsp", {"mag2db", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"x"}, 1}},
    {"signal", {"butter", BuiltinKind::ModuleFn, true, false, false, false, false, true, 2, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"n", "wn"}, 2}},
    {"signal", {"fir1", BuiltinKind::ModuleFn, true, true, false, false, false, false, 2, -1, kTypeInvalid, kTypeInvalid, false, false, 0, {"n", "wn"}, 2}},
    {"signal", {"filtfilt", BuiltinKind::ModuleFn, true, false, false, false, false, false, 3, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"b", "a", "x"}, 3}},
    {"signal", {"filter", BuiltinKind::ModuleFn, true, false, false, false, false, false, 3, 4, kTypeInvalid, kTypeInvalid, false, false, 0, {"b", "a", "x"}, 3}},
    {"signal", {"freqz", BuiltinKind::ModuleFn, true, true, false, false, false, true, 2, -1, kTypeInvalid, kTypeInvalid, false, false, 0, {}, 0}},
    {"signal", {"welch", BuiltinKind::ModuleFn, true, true, true, false, false, true, 1, -1, kTypeInvalid, kTypeInvalid, false, false, 0, {}, 0}},
    {"signal", {"xcorr", BuiltinKind::ModuleFn, true, true, false, false, false, true, 1, -1, kTypeInvalid, kTypeInvalid, false, false, 0, {}, 0}},
    {"linalg", {"inv", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"a"}, 1}},
    {"linalg", {"pinv", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "tol"}, 2}},
    {"linalg", {"svd", BuiltinKind::ModuleFn, true, false, false, false, false, true, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a"}, 1}},
    {"linalg", {"eig", BuiltinKind::ModuleFn, true, false, false, false, false, true, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a"}, 1}},
    {"linalg", {"qr", BuiltinKind::ModuleFn, true, false, false, false, false, true, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a"}, 1}},
    {"linalg", {"chol", BuiltinKind::ModuleFn, true, false, false, false, false, true, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a"}, 1}},
    {"linalg", {"lu", BuiltinKind::ModuleFn, true, false, false, false, false, true, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a"}, 1}},
    {"linalg", {"norm", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 2, kTypeF64, kTypeInvalid, false, false, 0, {"a", "p"}, 2}},
    {"linalg", {"cond", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 2, kTypeF64, kTypeInvalid, false, false, 0, {"a"}, 1}},
    {"linalg", {"rank", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 2, kTypeI64, kTypeInvalid, false, false, 0, {"a"}, 1}},
    {"linalg", {"det", BuiltinKind::ModuleFn, true, false, false, false, false, false, 1, 1, kTypeF64, kTypeInvalid, false, false, 0, {"a"}, 1}},
    {"linalg", {"solve", BuiltinKind::ModuleFn, true, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"a", "b"}, 2}},
    {"ode", {"ode45", BuiltinKind::ModuleFn, false, false, true, false, false, true, 3, 4, kTypeInvalid, kTypeInvalid, false, false, 0, {"fn", "tspan", "y0"}, 3}},
    {"ode", {"ode23", BuiltinKind::ModuleFn, false, false, true, false, false, true, 3, 4, kTypeInvalid, kTypeInvalid, false, false, 0, {"fn", "tspan", "y0"}, 3}},
    {"ode", {"ode15s", BuiltinKind::ModuleFn, false, false, true, false, false, true, 3, 4, kTypeInvalid, kTypeInvalid, false, false, 0, {"fn", "tspan", "y0"}, 3}},
    {"optim", {"fminsearch", BuiltinKind::ModuleFn, false, false, true, false, false, true, 2, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"fn", "x0"}, 2}},
    {"optim", {"fminbnd", BuiltinKind::ModuleFn, false, false, true, false, false, true, 3, 4, kTypeInvalid, kTypeInvalid, false, false, 0, {"fn", "x1", "x2"}, 3}},
    {"optim", {"fmincon", BuiltinKind::ModuleFn, false, true, true, false, false, true, 2, -1, kTypeInvalid, kTypeInvalid, false, false, 0, {}, 0}},
    {"optim", {"lsqnonlin", BuiltinKind::ModuleFn, false, true, true, false, false, true, 2, -1, kTypeInvalid, kTypeInvalid, false, false, 0, {}, 0}},
    {"plot", {"plot", BuiltinKind::ModuleFn, false, true, true, false, true, false, 1, -1, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"plot", {"stem", BuiltinKind::ModuleFn, false, true, true, false, true, false, 1, -1, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"plot", {"scatter", BuiltinKind::ModuleFn, false, true, true, false, true, false, 2, -1, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"plot", {"figure", BuiltinKind::ModuleFn, false, true, true, false, false, false, 0, -1, kTypeI64, kTypeInvalid, false, false, 0, {}, 0}},
    {"plot", {"title", BuiltinKind::ModuleFn, false, false, true, false, true, false, 1, -1, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"plot", {"xlabel", BuiltinKind::ModuleFn, false, false, true, false, true, false, 1, -1, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"plot", {"ylabel", BuiltinKind::ModuleFn, false, false, true, false, true, false, 1, -1, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"plot", {"grid", BuiltinKind::ModuleFn, false, false, false, false, true, false, 0, 1, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"plot", {"legend", BuiltinKind::ModuleFn, false, true, true, false, true, false, 0, -1, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"io", {"open", BuiltinKind::ModuleFn, false, false, false, false, false, false, 1, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"path", "mode"}, 2}},
    {"io", {"readText", BuiltinKind::ModuleFn, false, false, false, false, false, false, 1, 1, kTypeStr, kTypeInvalid, false, false, 0, {"path"}, 1}},
    {"io", {"writeText", BuiltinKind::ModuleFn, false, false, false, false, true, false, 2, 2, kTypeVoid, kTypeInvalid, false, false, 0, {"path", "text"}, 2}},
    {"io", {"readBytes", BuiltinKind::ModuleFn, false, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"path"}, 1}},
    {"io", {"writeBytes", BuiltinKind::ModuleFn, false, false, false, false, true, false, 2, 2, kTypeVoid, kTypeInvalid, false, false, 0, {"path", "bytes"}, 2}},
    {"io", {"exists", BuiltinKind::ModuleFn, false, false, false, false, false, false, 1, 1, kTypeBool, kTypeInvalid, false, false, 0, {"path"}, 1}},
    {"json", {"encode", BuiltinKind::GenericBuiltin, true, false, true, false, false, false, 1, 3, kTypeStr, kTypeInvalid, false, false, 0, {"val", "pretty", "allowNonFinite"}, 3}},
    {"json", {"decode", BuiltinKind::GenericBuiltin, true, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 1, {"text"}, 1}},
    {"bin", {"pack", BuiltinKind::GenericBuiltin, true, false, true, false, false, false, 1, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"val", "endian", "align"}, 3}},
    {"bin", {"unpack", BuiltinKind::GenericBuiltin, true, false, true, false, false, true, 1, 4, kTypeInvalid, kTypeI64, false, false, 1, {"bytes", "offset", "endian", "align"}, 4}},
    // ui containers (trailing ref<fn()>) & controls
    {"ui", {"Card", BuiltinKind::ModuleFn, false, false, true, false, true, false, 0, 1, kTypeVoid, kTypeInvalid, true, false, 0, {"gap", "padding", "border"}, 3}},
    {"ui", {"Row", BuiltinKind::ModuleFn, false, false, true, false, true, false, 0, 1, kTypeVoid, kTypeInvalid, true, false, 0, {"gap", "padding"}, 2}},
    {"ui", {"Column", BuiltinKind::ModuleFn, false, false, true, false, true, false, 0, 1, kTypeVoid, kTypeInvalid, true, false, 0, {"gap", "padding"}, 2}},
    {"ui", {"SplitView", BuiltinKind::ModuleFn, false, false, true, false, true, false, 0, 2, kTypeVoid, kTypeInvalid, true, false, 0, {"ratio", "vertical"}, 2}},
    {"ui", {"TabBar", BuiltinKind::ModuleFn, false, false, true, false, true, false, 0, 1, kTypeVoid, kTypeInvalid, true, false, 0, {}, 0}},
    {"ui", {"Tab", BuiltinKind::ModuleFn, false, false, true, false, true, false, 1, 2, kTypeVoid, kTypeInvalid, true, false, 0, {"title"}, 1}},
    {"ui", {"Modal", BuiltinKind::ModuleFn, false, false, true, false, true, false, 0, 1, kTypeVoid, kTypeInvalid, true, false, 0, {"title", "onClose"}, 2}},
    {"ui", {"ScrollArea", BuiltinKind::ModuleFn, false, false, true, false, true, false, 0, 4, kTypeVoid, kTypeInvalid, true, false, 0, {"gap", "padding", "height", "maxHeight"}, 4}},
    {"ui", {"Heading", BuiltinKind::ModuleFn, false, false, true, false, true, false, 1, 2, kTypeVoid, kTypeInvalid, false, false, 0, {"text", "level"}, 2}},
    {"ui", {"Label", BuiltinKind::ModuleFn, false, false, true, false, true, false, 1, 1, kTypeVoid, kTypeInvalid, false, false, 0, {"text"}, 1}},
    {"ui", {"Button", BuiltinKind::ModuleFn, false, false, true, false, false, false, 1, 3, kTypeBool, kTypeInvalid, false, false, 0, {"label", "icon", "variant"}, 3}},
    {"ui", {"Slider", BuiltinKind::ModuleFn, false, false, true, false, false, false, 3, 4, kTypeBool, kTypeInvalid, false, false, 0, {"value", "min", "max", "format"}, 4}},
    {"ui", {"StepSlider", BuiltinKind::ModuleFn, false, false, true, false, false, false, 3, 5, kTypeBool, kTypeInvalid, false, false, 0, {"value", "min", "max", "step", "format"}, 5}},
    {"ui", {"Switch", BuiltinKind::ModuleFn, false, false, true, false, false, false, 1, 2, kTypeBool, kTypeInvalid, false, false, 0, {"value", "label"}, 2}},
    {"ui", {"Checkbox", BuiltinKind::ModuleFn, false, false, true, false, false, false, 1, 2, kTypeBool, kTypeInvalid, false, false, 0, {"value", "label"}, 2}},
    {"ui", {"InputField", BuiltinKind::ModuleFn, false, false, true, false, false, false, 1, 2, kTypeBool, kTypeInvalid, false, false, 0, {"value", "placeholder"}, 2}},
    {"ui", {"Select", BuiltinKind::ModuleFn, false, false, true, false, false, false, 2, 3, kTypeBool, kTypeInvalid, false, false, 0, {"value", "items", "placeholder"}, 3}},
    {"ui", {"CanvasWidget", BuiltinKind::ModuleFn, false, false, true, false, true, false, 0, 2, kTypeVoid, kTypeInvalid, false, false, 0, {"height", "width", "draw"}, 3}},
    {"ui", {"run", BuiltinKind::ModuleFn, false, false, true, false, true, false, 1, 5, kTypeVoid, kTypeInvalid, false, false, 0, {"app", "title", "width", "height", "maxFrames"}, 5}},
    {"ui", {"wake", BuiltinKind::ModuleFn, false, false, false, false, true, false, 0, 0, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"ui", {"toast", BuiltinKind::ModuleFn, false, false, true, false, true, false, 1, 2, kTypeVoid, kTypeInvalid, false, false, 0, {"message", "variant"}, 2}},
    // task
    {"task", {"spawn", BuiltinKind::GenericBuiltin, false, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"fn"}, 1}},
    {"task", {"parMap", BuiltinKind::GenericBuiltin, false, false, false, false, false, false, 2, 3, kTypeInvalid, kTypeInvalid, false, false, 0, {"src", "fn", "workers"}, 3}},
    {"task", {"Channel", BuiltinKind::GenericBuiltin, false, false, false, false, false, false, 0, 1, kTypeInvalid, kTypeInvalid, false, true, 1, {"capacity"}, 1}},
    {"task", {"Mutex", BuiltinKind::GenericBuiltin, false, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, true, 1, {"initial"}, 1}},
    {"task", {"isCancelled", BuiltinKind::ModuleFn, false, false, false, false, false, false, 0, 0, kTypeBool, kTypeInvalid, false, false, 0, {}, 0}},
    {"task", {"checkCancel", BuiltinKind::ModuleFn, false, false, false, false, true, false, 0, 0, kTypeVoid, kTypeInvalid, false, false, 0, {}, 0}},
    {"task", {"sleep", BuiltinKind::ModuleFn, false, false, false, false, true, false, 1, 1, kTypeVoid, kTypeInvalid, false, false, 0, {"seconds"}, 1}},
    {"task", {"every", BuiltinKind::ModuleFn, false, false, false, false, false, false, 2, 2, kTypeInvalid, kTypeInvalid, false, false, 0, {"intervalSec", "cb"}, 2}},
    // ffi
    {"ffi", {"open", BuiltinKind::ModuleFn, false, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"path"}, 1}},
    {"ffi", {"ptr", BuiltinKind::GenericBuiltin, false, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"mat"}, 1}},
    {"ffi", {"mutPtr", BuiltinKind::GenericBuiltin, false, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"mat"}, 1}},
    {"ffi", {"cstr", BuiltinKind::ModuleFn, false, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 0, {"s"}, 1}},
    {"ffi", {"callback", BuiltinKind::GenericBuiltin, false, false, false, false, false, false, 1, 1, kTypeInvalid, kTypeInvalid, false, false, 1, {"fn"}, 1}},
    {"ffi", {"free", BuiltinKind::ModuleFn, false, false, false, false, true, false, 1, 1, kTypeVoid, kTypeInvalid, false, false, 0, {"p"}, 1}},
};

struct CoreMethodEntry { SemTypeKind owner; bool isStatic; StdMethodSpec spec; };
constexpr CoreMethodEntry kCoreMethods[] = {
    {SemTypeKind::Str, false, {"byteLen", true, false, true, 0, 0, kTypeI64, false, false, {}, 0}},
    {SemTypeKind::Str, false, {"charLen", true, false, true, 0, 0, kTypeI64, false, false, {}, 0}},
    {SemTypeKind::Str, false, {"bytes", true, false, true, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {SemTypeKind::Str, false, {"chars", true, false, true, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {SemTypeKind::Str, false, {"charIndices", true, false, true, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {SemTypeKind::Str, false, {"indexOf", true, false, true, 1, 2, kTypeInvalid, true, false, {"sub", "fromByte"}, 2}},
    {SemTypeKind::Str, false, {"lastIndexOf", true, false, true, 1, 1, kTypeInvalid, false, false, {"sub"}, 1}},
    {SemTypeKind::Str, false, {"trim", true, false, true, 0, 0, kTypeStr, false, false, {}, 0}},
    {SemTypeKind::Str, false, {"split", true, false, true, 1, 1, kTypeInvalid, false, false, {"sep"}, 1}},
    {SemTypeKind::Str, false, {"contains", true, false, true, 1, 1, kTypeBool, false, false, {"sub"}, 1}},
    {SemTypeKind::Str, false, {"startsWith", true, false, true, 1, 1, kTypeBool, false, false, {"prefix"}, 1}},
    {SemTypeKind::Str, false, {"endsWith", true, false, true, 1, 1, kTypeBool, false, false, {"suffix"}, 1}},
    {SemTypeKind::Str, false, {"replace", true, false, true, 2, 2, kTypeStr, false, false, {"old", "newStr"}, 2}},
    {SemTypeKind::Str, false, {"toLower", true, false, true, 0, 0, kTypeStr, false, false, {}, 0}},
    {SemTypeKind::Str, false, {"toUpper", true, false, true, 0, 0, kTypeStr, false, false, {}, 0}},
    {SemTypeKind::Str, true, {"fromUtf8", false, false, true, 1, 1, kTypeStr, false, false, {"bytes"}, 1}},
    {SemTypeKind::Str, true, {"join", false, false, true, 2, 2, kTypeStr, false, false, {"items", "sep"}, 2}},
    {SemTypeKind::F64, true, {"parse", false, false, true, 1, 1, kTypeInvalid, false, false, {"s"}, 1}},
    {SemTypeKind::I64, true, {"parse", false, false, true, 1, 2, kTypeInvalid, true, false, {"s", "base"}, 2}},
    {SemTypeKind::Mat, true, {"fill", false, false, true, 3, 3, kTypeInvalid, false, false, {"rows", "cols", "cb"}, 3}},
    {SemTypeKind::Mat, true, {"row", false, false, true, 1, 1, kTypeInvalid, false, false, {"items"}, 1}},
    {SemTypeKind::Mat, true, {"col", false, false, true, 1, 1, kTypeInvalid, false, false, {"items"}, 1}},
    {SemTypeKind::List, false, {"push", true, true, false, 1, 1, kTypeVoid, false, false, {"val"}, 1}},
    {SemTypeKind::List, false, {"pop", true, true, false, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {SemTypeKind::List, false, {"insert", true, true, false, 2, 2, kTypeVoid, false, false, {"idx", "val"}, 2}},
    {SemTypeKind::List, false, {"removeAt", true, true, false, 1, 1, kTypeInvalid, false, false, {"idx"}, 1}},
    {SemTypeKind::List, false, {"swap", true, true, false, 2, 2, kTypeVoid, false, false, {"i", "j"}, 2}},
    {SemTypeKind::List, false, {"clear", true, true, false, 0, 0, kTypeVoid, false, false, {}, 0}},
    {SemTypeKind::List, true, {"from", false, false, true, 1, 1, kTypeInvalid, false, false, {"src"}, 1}},
    {SemTypeKind::Dict, false, {"get", true, false, true, 1, 1, kTypeInvalid, false, false, {"key"}, 1}},
    {SemTypeKind::Dict, false, {"getOr", true, false, true, 2, 2, kTypeInvalid, false, false, {"key", "defaultVal"}, 2}},
    {SemTypeKind::Dict, false, {"has", true, false, true, 1, 1, kTypeBool, false, false, {"key"}, 1}},
    {SemTypeKind::Dict, false, {"remove", true, true, false, 1, 1, kTypeBool, false, false, {"key"}, 1}},
    {SemTypeKind::Dict, false, {"clear", true, true, false, 0, 0, kTypeVoid, false, false, {}, 0}},
    {SemTypeKind::Dict, false, {"keys", true, false, true, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {SemTypeKind::Dict, false, {"values", true, false, true, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {SemTypeKind::Range, false, {"toMat", true, false, true, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {SemTypeKind::Iter, false, {"next", true, false, false, 0, 0, kTypeInvalid, false, false, {}, 0}},
};

struct HandleMethodEntry { keel::StringRef tag; StdMethodSpec spec; };
constexpr HandleMethodEntry kHandleMethods[] = {
    {"io.File", {"close", true, false, false, 0, 0, kTypeVoid, false, false, {}, 0}},
    {"io.File", {"read", true, false, false, 0, 1, kTypeInvalid, false, false, {}, 0}},
    {"io.File", {"write", true, false, false, 1, 1, kTypeVoid, false, false, {"data"}, 1}},
    {"io.File", {"flush", true, false, false, 0, 0, kTypeVoid, false, false, {}, 0}},
    {"io.File", {"lines", true, false, false, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {"ui.Canvas", {"fillRoundedRect", true, false, false, 1, 3, kTypeVoid, true, false, {"rect", "radius", "color"}, 3}},
    {"ui.Canvas", {"strokePolyline", true, false, false, 2, 7, kTypeVoid, true, false, {"rect", "data", "gridDivs", "minY", "maxY", "color", "lineWidth"}, 7}},
    {"ui.Canvas", {"drawText", true, false, false, 2, 5, kTypeVoid, true, false, {"rect", "text", "color", "fontSize", "align"}, 5}},
    {"ui.Canvas", {"fillRect", true, false, false, 1, 2, kTypeVoid, true, false, {"rect", "color"}, 2}},
    {"task.Handle", {"join", true, false, false, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {"task.Handle", {"cancel", true, false, false, 0, 0, kTypeVoid, false, false, {}, 0}},
    {"task.Handle", {"isDone", true, false, false, 0, 0, kTypeBool, false, false, {}, 0}},
    {"task.Channel", {"send", true, false, false, 1, 1, kTypeVoid, false, false, {"val"}, 1}},
    {"task.Channel", {"trySend", true, false, false, 1, 1, kTypeBool, false, false, {"val"}, 1}},
    {"task.Channel", {"sendTimeout", true, false, false, 2, 2, kTypeBool, false, false, {"val", "seconds"}, 2}},
    {"task.Channel", {"recv", true, false, false, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {"task.Channel", {"tryRecv", true, false, false, 0, 0, kTypeInvalid, false, false, {}, 0}},
    {"task.Channel", {"recvTimeout", true, false, false, 1, 1, kTypeInvalid, false, false, {"seconds"}, 1}},
    {"task.Channel", {"close", true, false, false, 0, 0, kTypeVoid, false, false, {}, 0}},
    {"task.Channel", {"isClosed", true, false, false, 0, 0, kTypeBool, false, false, {}, 0}},
    {"task.Mutex", {"withLock", true, false, false, 1, 1, kTypeInvalid, false, false, {"cb"}, 1}},
    {"ffi.Lib", {"close", true, false, false, 0, 0, kTypeVoid, false, false, {}, 0}},
    {"ffi.Lib", {"bind", true, false, false, 1, 1, kTypeInvalid, false, false, {"symbol"}, 1}},
    {"ffi.Callback", {"close", true, false, false, 0, 0, kTypeVoid, false, false, {}, 0}},
};

} // namespace

TypeId lookupBuiltinScalarType(keel::StringRef name) noexcept
{
    if (name == "bool") return kTypeBool;
    if (name == "str")  return kTypeStr;
    if (name == "i8")   return kTypeI8;
    if (name == "i16")  return kTypeI16;
    if (name == "i32")  return kTypeI32;
    if (name == "i64")  return kTypeI64;
    if (name == "u8")   return kTypeU8;
    if (name == "u16")  return kTypeU16;
    if (name == "u32")  return kTypeU32;
    if (name == "u64")  return kTypeU64;
    if (name == "f32")  return kTypeF32;
    if (name == "f64")  return kTypeF64;
    if (name == "c32")  return kTypeC32;
    if (name == "c64")  return kTypeC64;
    if (name == "any")  return kTypeAny;
    if (name == "none") return kTypeNone;
    if (name == "Error") return kTypeErrorStruct;
    return kTypeInvalid;
}

bool isBuiltinTypeName(keel::StringRef name) noexcept
{
    if (lookupBuiltinScalarType(name) != kTypeInvalid) return true;
    return name == "mat" || name == "list" || name == "dict" || name == "range"
        || name == "iter" || name == "ref" || name == "box" || name == "opt" || name == "fn";
}

const BuiltinConstSpec *findPreludeConst(keel::StringRef name) noexcept
{
    for (const auto &c : kPreludeConsts) {
        if (c.name == name) return &c;
    }
    return nullptr;
}

const BuiltinFnSpec *findPreludeFn(keel::StringRef name) noexcept
{
    for (const auto &f : kPreludeFns) {
        if (f.name == name) return &f;
    }
    return nullptr;
}

bool isStdModuleName(keel::StringRef name) noexcept
{
    static constexpr keel::StringRef kMods[] = {
        "dsp", "signal", "linalg", "ode", "optim", "plot", "io", "json", "bin", "ui", "task", "ffi",
    };
    for (keel::StringRef m : kMods) {
        if (m == name) return true;
    }
    return false;
}

const BuiltinFnSpec *findStdModuleFn(keel::StringRef modName, keel::StringRef fnName) noexcept
{
    for (const auto &e : kStdModFns) {
        if (e.mod == modName && e.spec.name == fnName) return &e.spec;
    }
    return nullptr;
}

bool isStdModuleType(keel::StringRef modName, keel::StringRef typeName) noexcept
{
    if (modName == "io") return typeName == "File";
    if (modName == "ui") return typeName == "Canvas" || typeName == "Rect";
    if (modName == "task") return typeName == "Handle" || typeName == "Channel" || typeName == "Mutex";
    if (modName == "ffi") return typeName == "Lib" || typeName == "Ptr" || typeName == "CPtr" || typeName == "Callback";
    return false;
}

const BuiltinConstSpec *findStdModuleConst(keel::StringRef modName, keel::StringRef name) noexcept
{
    static constexpr BuiltinConstSpec kFfiNull{"null", kTypeInvalid, 0.0};
    if (modName == "ffi" && name == "null") return &kFfiNull;
    return nullptr;
}

const StdMethodSpec *findCoreMethod(SemTypeKind ownerKind, keel::StringRef methodName,
                                        bool isStatic) noexcept
{
    for (const auto &e : kCoreMethods) {
        if (e.owner == ownerKind && e.isStatic == isStatic && e.spec.name == methodName)
            return &e.spec;
    }
    return nullptr;
}

const StdMethodSpec *findHandleMethod(keel::StringRef handleTag, keel::StringRef methodName) noexcept
{
    for (const auto &e : kHandleMethods) {
        if (e.tag == handleTag && e.spec.name == methodName)
            return &e.spec;
    }
    return nullptr;
}

} // namespace numkit::nk_lang
