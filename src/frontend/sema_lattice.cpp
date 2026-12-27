#include "frontend/resolver_internal.hpp"

#include <keel/format.h>
#include <keel/math.h>

namespace numkit::nk_lang {

ConstVal cloneConstVal(const ConstVal &src, keel::Allocator *alloc)
{
    ConstVal c;
    c.kind = src.kind;
    c.isAdaptableInt = src.isAdaptableInt;
    c.isAdaptableFloat = src.isAdaptableFloat;
    c.isAdaptableComplex = src.isAdaptableComplex;
    c.boolVal = src.boolVal;
    c.i64Val = src.i64Val;
    c.u64Bits = src.u64Bits;
    c.f64Real = src.f64Real;
    c.f64Imag = src.f64Imag;
    c.strVal = src.strVal.clone(alloc);
    c.enumType = src.enumType;
    return c;
}

void copyDims(keel::SmallArray<ShapeDim, 4> &dst, keel::ArrayRef<ShapeDim> src)
{
    dst.clear();
    for (const auto &d : src) dst.push_back(d);
}

bool isTopLevelBorrowRootIdent(const Expr *e, keel::String &outName)
{
    const Expr *cur = e;
    while (cur && (cur->kind == ExprKind::FieldAccess || cur->kind == ExprKind::Index))
        cur = cur->lhs.get();
    if (cur && cur->kind == ExprKind::Ident) {
        outName = cur->strVal.clone();
        return true;
    }
    return false;
}

namespace {
bool isFiniteF32(keel::f64 v) noexcept
{
    if (!keel::is_finite(v)) return false;
    const keel::f32 fv = keel::as<keel::f32>(v);
    return keel::is_finite(keel::as<keel::f64>(fv));
}
} // namespace

bool intRangeOf(TypeId intTy, bool &isSigned, keel::i64 &sMin, keel::i64 &sMax,
                  keel::u64 &uMax) noexcept
{
    switch (intTy) {
    case kTypeI8:  isSigned = true;  sMin = -128; sMax = 127; uMax = 0ULL; return true;
    case kTypeI16: isSigned = true;  sMin = -32768; sMax = 32767; uMax = 0ULL; return true;
    case kTypeI32: isSigned = true;  sMin = -2147483647LL - 1LL; sMax = 2147483647LL; uMax = 0ULL; return true;
    case kTypeI64: isSigned = true;  sMin = (-9223372036854775807LL - 1LL); sMax = 9223372036854775807LL; uMax = 0ULL; return true;
    case kTypeU8:  isSigned = false; sMin = 0; sMax = 0; uMax = 255ULL; return true;
    case kTypeU16: isSigned = false; sMin = 0; sMax = 0; uMax = 65535ULL; return true;
    case kTypeU32: isSigned = false; sMin = 0; sMax = 0; uMax = 4294967295ULL; return true;
    case kTypeU64: isSigned = false; sMin = 0; sMax = 0; uMax = 0xFFFFFFFFFFFFFFFFULL; return true;
    default: return false;
    }
}

bool adaptConstLiteral(const ConstVal &cv, TypeId target, const TypePool &pool, keel::String &outErr)
{
    if (target == kTypeAny) return true;
    if (cv.isAdaptableInt && (cv.kind == ConstKind::Int || cv.kind == ConstKind::UInt)) {
        bool isSigned = false; keel::i64 sMin = 0, sMax = 0; keel::u64 uMax = 0ULL;
        if (intRangeOf(target, isSigned, sMin, sMax, uMax)) {
            if (cv.kind == ConstKind::Int) {
                if (isSigned) {
                    if (cv.i64Val < sMin || cv.i64Val > sMax) {
                        outErr = keel::format("Integer literal {} is out of range for '{}'", cv.i64Val, pool.format(target));
                        return false;
                    }
                    return true;
                }
                if (cv.i64Val < 0 || keel::as<keel::u64>(cv.i64Val) > uMax) {
                    outErr = keel::format("Integer literal {} is out of range for '{}'", cv.i64Val, pool.format(target));
                    return false;
                }
                return true;
            }
            if (isSigned) {
                if (cv.u64Bits > keel::as<keel::u64>(sMax)) {
                    outErr = keel::format("Integer literal {} is out of range for '{}'", cv.u64Bits, pool.format(target));
                    return false;
                }
                return true;
            }
            if (cv.u64Bits > uMax) {
                outErr = keel::format("Integer literal {} is out of range for '{}'", cv.u64Bits, pool.format(target));
                return false;
            }
            return true;
        }
        if (target == kTypeF64 || target == kTypeC64) {
            const keel::u64 mag = (cv.kind == ConstKind::UInt) ? cv.u64Bits
                : (cv.i64Val < 0 ? (keel::as<keel::u64>(-(cv.i64Val + 1)) + 1ULL) : keel::as<keel::u64>(cv.i64Val));
            if (mag > kMaxExactF64Int) {
                outErr = keel::String::from("Integer literal exceeds exact IEEE-754 f64 range (2^53); use explicit mat<i64>(...) or i64(...)") ;
                return false;
            }
            return true;
        }
        if (target == kTypeF32 || target == kTypeC32) {
            const keel::u64 mag = (cv.kind == ConstKind::UInt) ? cv.u64Bits
                : (cv.i64Val < 0 ? (keel::as<keel::u64>(-(cv.i64Val + 1)) + 1ULL) : keel::as<keel::u64>(cv.i64Val));
            if (mag > kMaxExactF32Int) {
                outErr = keel::String::from("Integer literal exceeds exact IEEE-754 f32 range (2^24)");
                return false;
            }
            return true;
        }
    }
    if (cv.isAdaptableFloat && cv.kind == ConstKind::Float) {
        if (target == kTypeF32 || target == kTypeC32) {
            if (!isFiniteF32(cv.f64Real)) {
                outErr = keel::String::from("Float literal overflows IEEE-754 f32 range");
                return false;
            }
            return true;
        }
        if (target == kTypeF64 || target == kTypeC64) return true;
    }
    if (cv.isAdaptableComplex && cv.kind == ConstKind::Complex) {
        if (target == kTypeC32) {
            if (!isFiniteF32(cv.f64Real) || !isFiniteF32(cv.f64Imag)) {
                outErr = keel::String::from("Complex literal overflows IEEE-754 c32 range");
                return false;
            }
            return true;
        }
        if (target == kTypeC64) return true;
    }
    return false;
}

bool canImplicitlyConvert(const TypePool &pool, TypeId from, TypeId to,
                            const ConstVal *fromConst)
{
    if (from == to) return true;
    if (from == kTypeInvalid || to == kTypeInvalid) return true;
    if (from == kTypeNever) return true;
    if (to == kTypeAny || from == kTypeAny) return true;
    const auto &ft = pool.get(from);
    const auto &tt = pool.get(to);
    if (ft.kind == SemTypeKind::TypeParam || tt.kind == SemTypeKind::TypeParam) return true;
    if (from == kTypeNone) return tt.kind == SemTypeKind::Opt;
    if (tt.kind == SemTypeKind::Opt) {
        return canImplicitlyConvert(pool, from, tt.elemType, fromConst);
    }
    if (fromConst && (fromConst->isAdaptableInt || fromConst->isAdaptableFloat || fromConst->isAdaptableComplex)) {
        keel::String err;
        if (adaptConstLiteral(*fromConst, to, pool, err)) return true;
    }
    // Strict invariance for box<T> and ref<T> (except fn -> ref<fn> and ref -> dynamic ref)
    if (tt.kind == SemTypeKind::Box) return from == to;
    if (tt.kind == SemTypeKind::Ref) {
        if (tt.isDynamicRef) return ft.kind == SemTypeKind::Ref;
        if (ft.kind == SemTypeKind::Ref) return ft.elemType == tt.elemType;
        if (ft.kind == SemTypeKind::Fn && pool.get(tt.elemType).kind == SemTypeKind::Fn)
            return canImplicitlyConvert(pool, from, tt.elemType, nullptr);
        return false;
    }
    if (ft.kind == SemTypeKind::Ref) return false;
    // Safe scalar numeric widening (never distinct int <-> int, never mat<Int> -> mat<f64>)
    if (pool.isScalar(from) && pool.isScalar(to)) {
        if (from == kTypeF32 && (to == kTypeF64 || to == kTypeC64 || to == kTypeC32)) return true;
        if (from == kTypeF64 && to == kTypeC64) return true;
        if (from == kTypeC32 && to == kTypeC64) return true;
        if (pool.isInt(from) && (to == kTypeF64 || to == kTypeC64)) return true;
        if ((from == kTypeI8 || from == kTypeI16 || from == kTypeU8 || from == kTypeU16)
            && (to == kTypeF32 || to == kTypeC32))
            return true;
    }
    // Gradual shape compatibility for mat<T, ...>
    if (ft.kind == SemTypeKind::Mat && tt.kind == SemTypeKind::Mat) {
        const bool elIsParam = (pool.get(ft.elemType).kind == SemTypeKind::TypeParam
            || pool.get(tt.elemType).kind == SemTypeKind::TypeParam);
        if (!elIsParam && tt.elemType != kTypeAny && ft.elemType != kTypeAny && ft.elemType != tt.elemType)
            return false;
        if (tt.dims.empty() || ft.dims.empty()) return true;
        if (ft.dims.size() != tt.dims.size()) return false;
        for (keel::usize i = 0; i < ft.dims.size(); ++i) {
            if (ft.dims[i].kind == ShapeDimKind::Fixed && tt.dims[i].kind == ShapeDimKind::Fixed
                && ft.dims[i].fixedVal != tt.dims[i].fixedVal)
                return false;
        }
        return true;
    }
    // mat<T, 1, 1> unpacks to scalar T on scalar boundary
    if (ft.kind == SemTypeKind::Mat && pool.isScalar(to)) {
        const bool is1x1 = (ft.dims.size() == 2u
            && ft.dims[0].kind == ShapeDimKind::Fixed && ft.dims[0].fixedVal == 1
            && ft.dims[1].kind == ShapeDimKind::Fixed && ft.dims[1].fixedVal == 1);
        if (is1x1 && canImplicitlyConvert(pool, ft.elemType, to, nullptr)) return true;
    }
    if (ft.kind == SemTypeKind::Fn && tt.kind == SemTypeKind::Fn) {
        if (tt.isDynamicFn || ft.isDynamicFn) return true;
        if (ft.fnParams.size() < tt.fnParams.size()) return false;
        for (keel::usize i = tt.fnParams.size(); i < ft.fnParams.size(); ++i) {
            if (!ft.fnParams[i].hasDefault) return false;
        }
        for (keel::usize i = 0; i < tt.fnParams.size(); ++i) {
            if (ft.fnParams[i].type != tt.fnParams[i].type
                && ft.fnParams[i].type != kTypeAny && tt.fnParams[i].type != kTypeAny)
                return false;
        }
        if (ft.returnTypes.size() != tt.returnTypes.size()) return false;
        for (keel::usize i = 0; i < ft.returnTypes.size(); ++i) {
            if (!canImplicitlyConvert(pool, ft.returnTypes[i], tt.returnTypes[i], nullptr))
                return false;
        }
        return true;
    }
    if (ft.kind == SemTypeKind::Struct && tt.kind == SemTypeKind::Struct)
        return ft.defIdx == tt.defIdx;
    if (ft.kind == SemTypeKind::Enum && tt.kind == SemTypeKind::Enum)
        return ft.defIdx == tt.defIdx;
    if (ft.kind == SemTypeKind::ExtHandle && tt.kind == SemTypeKind::ExtHandle) {
        if (ft.handleTag.as_ref() == tt.handleTag.as_ref()) {
            if (ft.typeArgs.size() != tt.typeArgs.size()) return false;
            for (keel::usize i = 0u; i < ft.typeArgs.size(); ++i) {
                if (ft.typeArgs[i] != tt.typeArgs[i]
                    && ft.typeArgs[i] != kTypeAny && tt.typeArgs[i] != kTypeAny)
                    return false;
            }
            return true;
        }
        if ((ft.handleTag.as_ref() == "ffi.CPtr" && tt.handleTag.as_ref() == "ffi.Ptr")
            || (ft.handleTag.as_ref() == "ffi.Ptr" && tt.handleTag.as_ref() == "ffi.CPtr"))
            return true;
        return false;
    }
    if (ft.kind == SemTypeKind::ExtHandle && ft.handleTag.as_ref() == "ffi.Callback"
        && tt.kind == SemTypeKind::Fn && !ft.typeArgs.empty()) {
        return canImplicitlyConvert(pool, ft.typeArgs[0], to, nullptr);
    }
    return false;
}

TypeId commonNumericType(const TypePool &pool, TypeId a, TypeId b,
                             const ConstVal *ca, const ConstVal *cb)
{
    if (a == b) return a;
    if (a == kTypeAny || b == kTypeAny) return kTypeAny;
    if (pool.get(a).kind == SemTypeKind::TypeParam) return a;
    if (pool.get(b).kind == SemTypeKind::TypeParam) return b;
    if (!pool.isNumeric(a) || !pool.isNumeric(b)) return kTypeInvalid;
    // Adaptable literal yields to typed peer
    keel::String err;
    if (ca && (ca->isAdaptableInt || ca->isAdaptableFloat || ca->isAdaptableComplex)
        && !(cb && (cb->isAdaptableInt || cb->isAdaptableFloat || cb->isAdaptableComplex))) {
        if (adaptConstLiteral(*ca, b, pool, err)) return b;
    }
    if (cb && (cb->isAdaptableInt || cb->isAdaptableFloat || cb->isAdaptableComplex)
        && !(ca && (ca->isAdaptableInt || ca->isAdaptableFloat || ca->isAdaptableComplex))) {
        if (adaptConstLiteral(*cb, a, pool, err)) return a;
    }
    if (pool.isInt(a) && pool.isInt(b)) return kTypeInvalid; // distinct ints forbidden
    if (a == kTypeC64 || b == kTypeC64) return kTypeC64;
    if (a == kTypeC32 || b == kTypeC32) {
        return (a == kTypeF64 || b == kTypeF64) ? kTypeC64 : kTypeC32;
    }
    if (a == kTypeF64 || b == kTypeF64) return kTypeF64;
    if (a == kTypeF32 || b == kTypeF32) {
        const TypeId other = (a == kTypeF32) ? b : a;
        if (other == kTypeI8 || other == kTypeI16 || other == kTypeU8 || other == kTypeU16)
            return kTypeF32;
        return kTypeF64;
    }
    return kTypeInvalid;
}

TypeId joinTypes(TypePool &pool, TypeId a, TypeId b)
{
    if (a == kTypeNever) return b;
    if (b == kTypeNever) return a;
    if (a == b) return a;
    if (a == kTypeInvalid || b == kTypeInvalid) return kTypeInvalid;
    if (a == kTypeAny || b == kTypeAny) return kTypeAny;
    if (pool.get(a).kind == SemTypeKind::TypeParam || pool.get(b).kind == SemTypeKind::TypeParam)
        return pool.get(a).kind == SemTypeKind::TypeParam ? a : b;
    if (a == kTypeNone) return pool.get(b).kind == SemTypeKind::Opt ? b : pool.makeOpt(b);
    if (b == kTypeNone) return pool.get(a).kind == SemTypeKind::Opt ? a : pool.makeOpt(a);
    const auto &ta = pool.get(a);
    const auto &tb = pool.get(b);
    if (ta.kind == SemTypeKind::Opt || tb.kind == SemTypeKind::Opt) {
        const TypeId ia = (ta.kind == SemTypeKind::Opt) ? ta.elemType : a;
        const TypeId ib = (tb.kind == SemTypeKind::Opt) ? tb.elemType : b;
        const TypeId j = joinTypes(pool, ia, ib);
        return (j == kTypeAny) ? kTypeAny : pool.makeOpt(j);
    }
    if (ta.kind == SemTypeKind::Mat && tb.kind == SemTypeKind::Mat) {
        if (ta.elemType == tb.elemType) {
            keel::SmallArray<ShapeDim, 4> dims;
            if (joinShapes(ta.dims.as_ref(), tb.dims.as_ref(), dims))
                return pool.makeMat(ta.elemType, dims.as_ref());
            return pool.makeMat(ta.elemType, {});
        }
        return kTypeAny;
    }
    const TypeId num = commonNumericType(pool, a, b);
    if (num != kTypeInvalid) return num;
    return kTypeAny;
}

bool broadcastDimsND(keel::ArrayRef<ShapeDim> a, keel::ArrayRef<ShapeDim> b,
                       keel::SmallArray<ShapeDim, 4> &out, bool &outOuterWarn)
{
    out.clear();
    outOuterWarn = false;
    if (a.empty() || b.empty()) return true;
    const keel::usize n = keel::max(a.size(), b.size());
    for (keel::usize i = 0; i < n; ++i) {
        const ShapeDim da = (i < a.size()) ? a[i] : ShapeDim{ShapeDimKind::Fixed, 1, 0u};
        const ShapeDim db = (i < b.size()) ? b[i] : ShapeDim{ShapeDimKind::Fixed, 1, 0u};
        if (da.kind == ShapeDimKind::Fixed && db.kind == ShapeDimKind::Fixed) {
            if (da.fixedVal == db.fixedVal) out.push_back(da);
            else if (da.fixedVal == 1) out.push_back(db);
            else if (db.fixedVal == 1) out.push_back(da);
            else if ((da.fixedVal == 0 && db.fixedVal <= 1) || (db.fixedVal == 0 && da.fixedVal <= 1))
                out.push_back({ShapeDimKind::Fixed, 0, 0u});
            else return false;
        } else {
            out.push_back({ShapeDimKind::Dynamic, -1, 0u});
        }
    }
    if (a.size() == 2u && b.size() == 2u
        && a[0].kind == ShapeDimKind::Fixed && a[1].kind == ShapeDimKind::Fixed
        && b[0].kind == ShapeDimKind::Fixed && b[1].kind == ShapeDimKind::Fixed) {
        const bool aRow = (a[0].fixedVal == 1 && a[1].fixedVal > 1);
        const bool aCol = (a[0].fixedVal > 1 && a[1].fixedVal == 1);
        const bool bRow = (b[0].fixedVal == 1 && b[1].fixedVal > 1);
        const bool bCol = (b[0].fixedVal > 1 && b[1].fixedVal == 1);
        if ((aRow && bCol) || (aCol && bRow)) outOuterWarn = true;
    }
    return true;
}

bool joinShapes(keel::ArrayRef<ShapeDim> a, keel::ArrayRef<ShapeDim> b,
                  keel::SmallArray<ShapeDim, 4> &out)
{
    out.clear();
    if (a.empty() || b.empty() || a.size() != b.size()) return false;
    for (keel::usize i = 0; i < a.size(); ++i) {
        if (a[i] == b[i]) out.push_back(a[i]);
        else out.push_back({ShapeDimKind::Dynamic, -1, 0u});
    }
    return true;
}

bool isMat1D(const TypePool &pool, TypeId ty, bool &outDefinitelyND)
{
    outDefinitelyND = false;
    const auto &t = pool.get(ty);
    if (t.kind != SemTypeKind::Mat) return false;
    if (t.dims.empty()) return true; // dynamic: check at runtime
    if (t.dims.size() > 2u) { outDefinitelyND = true; return false; }
    if (t.dims.size() == 2u
        && t.dims[0].kind == ShapeDimKind::Fixed && t.dims[1].kind == ShapeDimKind::Fixed) {
        if (t.dims[0].fixedVal > 1 && t.dims[1].fixedVal > 1) {
            outDefinitelyND = true;
            return false;
        }
    }
    return true;
}

bool isPureBuiltinCall(keel::StringRef modName, keel::StringRef fnName) noexcept
{
    if (modName.empty()) {
        const auto *f = findPreludeFn(fnName);
        return f && f->isPure;
    }
    const auto *f = findStdModuleFn(modName, fnName);
    return f && f->isPure;
}

} // namespace numkit::nk_lang
