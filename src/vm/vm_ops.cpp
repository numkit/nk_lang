// src/vm/vm_ops.cpp
// .nk arithmetic, two's-complement ints, real-domain closed math, N-D broadcasting,
// equality, casts, bitcast, isa<T>, and matrix literal construction.
#include "vm/vm.hpp"
#include "vm/vm_ffi.hpp"

#include <keel/format.h>
#include <keel/math.h>
#include <numkit/value/error.hpp>
#include <numkit/value/struct_ops.hpp>
#include <numkit/value/text_format.hpp>

namespace numkit::nk_lang {

namespace {

bool isDenseMat(const Value &v) noexcept
{
    if (v.isNone() || v.isObject() || v.isFuncHandle() || v.type() == ValueType::EMPTY) return false;
    if (v.isText() && !v.isRankedMatrix()) return false;
    return v.isRankedMatrix() || v.numel() > 1u || (v.dims().ndim() >= 2u && v.numel() == 0u);
}

bool is1x1Mat(const Value &v) noexcept
{
    return isDenseMat(v) && v.numel() == 1u;
}

keel::u8 rankOfValue(const Value &v) noexcept
{
    if (v.isRankedMatrix() && v.explicitRank() >= 2u) return v.explicitRank();
    return keel::max<keel::u8>(2u, keel::as<keel::u8>(v.dims().ndim()));
}

bool isIntVt(ValueType t) noexcept
{
    return isSignedIntegerType(t) || isUnsignedIntegerType(t);
}

ValueType commonElemVt(ValueType a, ValueType b, Op op) noexcept
{
    if (op == Op::BinDiv || op == Op::ElemDiv) {
        if (a == ValueType::COMPLEX || b == ValueType::COMPLEX) return ValueType::COMPLEX;
        if (a == ValueType::COMPLEX_SINGLE || b == ValueType::COMPLEX_SINGLE) return ValueType::COMPLEX_SINGLE;
        if (a == ValueType::SINGLE && b == ValueType::SINGLE) return ValueType::SINGLE;
        return ValueType::DOUBLE;
    }
    if (op == Op::BinPow || op == Op::ElemPow) {
        if (a == ValueType::COMPLEX || b == ValueType::COMPLEX) return ValueType::COMPLEX;
        if (a == ValueType::COMPLEX_SINGLE || b == ValueType::COMPLEX_SINGLE) return ValueType::COMPLEX_SINGLE;
        if (a == ValueType::SINGLE && b == ValueType::SINGLE) return ValueType::SINGLE;
        return ValueType::DOUBLE;
    }
    if (a == b && isIntVt(a)) return a;
    if (a == ValueType::COMPLEX || b == ValueType::COMPLEX) return ValueType::COMPLEX;
    if (a == ValueType::COMPLEX_SINGLE || b == ValueType::COMPLEX_SINGLE) return ValueType::COMPLEX_SINGLE;
    if (a == ValueType::DOUBLE || b == ValueType::DOUBLE) return ValueType::DOUBLE;
    if (a == ValueType::SINGLE || b == ValueType::SINGLE) return ValueType::SINGLE;
    return ValueType::DOUBLE;
}

template <typename U>
Value wrapIntBin(Op op, U ua, U ub, ValueType vt)
{
    U r = 0;
    if (op == Op::BinAdd) r = ua + ub;
    else if (op == Op::BinSub) r = ua - ub;
    else if (op == Op::BinMul || op == Op::ElemMul) r = ua * ub;
    else r = ua + ub;
    switch (vt) {
    case ValueType::INT8: return Value::intScalar(keel::as<keel::i8>(keel::as<keel::u8>(r)));
    case ValueType::UINT8: return Value::intScalar(keel::as<keel::u8>(r));
    case ValueType::INT16: return Value::intScalar(keel::as<keel::i16>(keel::as<keel::u16>(r)));
    case ValueType::UINT16: return Value::intScalar(keel::as<keel::u16>(r));
    case ValueType::INT32: return Value::intScalar(keel::as<keel::i32>(keel::as<keel::u32>(r)));
    case ValueType::UINT32: return Value::intScalar(keel::as<keel::u32>(r));
    case ValueType::INT64: return Value::intScalar(keel::as<keel::i64>(r));
    case ValueType::UINT64: return Value::intScalar(r);
    default: return Value::intScalar(keel::as<keel::i64>(r));
    }
}

keel::u64 readIntBits(const Value &v, ValueType /*vt*/) noexcept
{
    return readU64(v);
}

keel::c64 complexPow(keel::c64 base, keel::c64 exp) noexcept
{
    if (base.re == 0.0 && base.im == 0.0) {
        if (exp.re == 0.0 && exp.im == 0.0) return keel::c64{1.0, 0.0};
        return keel::c64{0.0, 0.0};
    }
    const keel::f64 r = keel::hypot(base.re, base.im);
    const keel::f64 theta = keel::atan2(base.im, base.re);
    const keel::f64 lr = keel::log(r);
    const keel::f64 wr = exp.re * lr - exp.im * theta;
    const keel::f64 wi = exp.re * theta + exp.im * lr;
    const keel::f64 m = keel::exp(wr);
    return keel::c64{m * keel::cos(wi), m * keel::sin(wi)};
}

keel::f64 realPowClosed(keel::f64 a, keel::f64 b) noexcept
{
    if (a < 0.0 && keel::floor(b) != b) return keel::kNaN;
    return keel::pow(a, b);
}

Value scalarArith(Op op, const Value &a, const Value &b, ValueType resVt)
{
    if (isIntVt(resVt) && a.type() == b.type() && isIntVt(a.type())) {
        return wrapIntBin<keel::u64>(op, readIntBits(a, resVt), readIntBits(b, resVt), resVt);
    }
    if (resVt == ValueType::COMPLEX || resVt == ValueType::COMPLEX_SINGLE) {
        const keel::c64 ca = readC64(a);
        const keel::c64 cb = readC64(b);
        keel::c64 r{0.0, 0.0};
        switch (op) {
        case Op::BinAdd: r = keel::c64{ca.re + cb.re, ca.im + cb.im}; break;
        case Op::BinSub: r = keel::c64{ca.re - cb.re, ca.im - cb.im}; break;
        case Op::BinMul: case Op::ElemMul:
            r = keel::c64{ca.re * cb.re - ca.im * cb.im, ca.re * cb.im + ca.im * cb.re}; break;
        case Op::BinDiv: case Op::ElemDiv: {
            const keel::f64 den = cb.re * cb.re + cb.im * cb.im;
            r = keel::c64{(ca.re * cb.re + ca.im * cb.im) / den, (ca.im * cb.re - ca.re * cb.im) / den};
            break;
        }
        case Op::BinPow: case Op::ElemPow: r = complexPow(ca, cb); break;
        default: break;
        }
        return (resVt == ValueType::COMPLEX_SINGLE)
            ? Value::complexSingleScalar(keel::as<keel::f32>(r.re), keel::as<keel::f32>(r.im))
            : Value::complexScalar(r.re, r.im);
    }
    const keel::f64 fa = readF64(a);
    const keel::f64 fb = readF64(b);
    keel::f64 r = 0.0;
    switch (op) {
    case Op::BinAdd: r = fa + fb; break;
    case Op::BinSub: r = fa - fb; break;
    case Op::BinMul: case Op::ElemMul: r = fa * fb; break;
    case Op::BinDiv: case Op::ElemDiv: r = fa / fb; break;
    case Op::BinPow: case Op::ElemPow: r = realPowClosed(fa, fb); break;
    default: break;
    }
    return (resVt == ValueType::SINGLE) ? Value::singleScalar(keel::as<keel::f32>(r)) : Value::scalar(r);
}

bool scalarCmp(Op op, const Value &a, const Value &b)
{
    if (op == Op::CmpEq) return valuesEqualScalar(a, b);
    if (op == Op::CmpNe) return !valuesEqualScalar(a, b);
    if (a.isText() && b.isText()) {
        const keel::String sa = a.toString();
        const keel::String sb = b.toString();
        if (op == Op::CmpLt) return sa < sb;
        if (op == Op::CmpLe) return sa <= sb;
        if (op == Op::CmpGt) return sa > sb;
        return sa >= sb;
    }
    const keel::f64 fa = readF64(a);
    const keel::f64 fb = readF64(b);
    if (op == Op::CmpLt) return fa < fb;
    if (op == Op::CmpLe) return fa <= fb;
    if (op == Op::CmpGt) return fa > fb;
    return fa >= fb;
}

bool broadcastShapeND(const Dims &da, keel::u8 ra, const Dims &db, keel::u8 rb,
                      keel::SmallArray<keel::usize, 4> &outDims, keel::u8 &outRank)
{
    outRank = keel::max<keel::u8>(2u, keel::max(ra, rb));
    outDims.clear();
    for (keel::usize k = 0u; k < outRank; ++k) {
        const keel::usize a = (k < keel::as<keel::usize>(da.ndim())) ? logicalDim(da, k) : 1u;
        const keel::usize b = (k < keel::as<keel::usize>(db.ndim())) ? logicalDim(db, k) : 1u;
        if (a == b) outDims.push_back(a);
        else if (a == 1u) outDims.push_back(b);
        else if (b == 1u) outDims.push_back(a);
        else return false;
    }
    return true;
}

keel::usize broadcastLinearIdx(const keel::SmallArray<keel::usize, 4> &outShape,
                               keel::usize outLin, const Dims &srcDims) noexcept
{
    keel::usize rem = outLin;
    keel::usize srcLin = 0u;
    keel::usize srcStride = 1u;
    for (keel::usize k = 0u; k < outShape.size(); ++k) {
        const keel::usize od = outShape[k];
        const keel::usize coord = (od > 0u) ? (rem % od) : 0u;
        if (od > 0u) rem /= od;
        const keel::usize sd = (k < keel::as<keel::usize>(srcDims.ndim())) ? logicalDim(srcDims, k) : 1u;
        if (sd > 1u) srcLin += coord * srcStride;
        srcStride *= sd;
    }
    return srcLin;
}

ValueType typeIdToVt(TypeId id) noexcept
{
    switch (id) {
    case kTypeBool: return ValueType::LOGICAL;
    case kTypeStr:  return ValueType::STRING;
    case kTypeI8:   return ValueType::INT8;
    case kTypeI16:  return ValueType::INT16;
    case kTypeI32:  return ValueType::INT32;
    case kTypeI64:  return ValueType::INT64;
    case kTypeU8:   return ValueType::UINT8;
    case kTypeU16:  return ValueType::UINT16;
    case kTypeU32:  return ValueType::UINT32;
    case kTypeU64:  return ValueType::UINT64;
    case kTypeF32:  return ValueType::SINGLE;
    case kTypeF64:  return ValueType::DOUBLE;
    case kTypeC32:  return ValueType::COMPLEX_SINGLE;
    case kTypeC64:  return ValueType::COMPLEX;
    default:          return ValueType::DOUBLE;
    }
}

bool vtIsDenseKind(ValueType vt) noexcept
{
    return vt != ValueType::OBJECT && vt != ValueType::CELL && vt != ValueType::STRUCT
        && vt != ValueType::FUNC_HANDLE && vt != ValueType::NONE && vt != ValueType::EMPTY;
}

} // namespace

Value Vm::evalBinaryOp(Op op, const Value &a, const Value &b, bool scalarEqOnly) const
{
    // Rule §2.6.2: `x == none` / `x != none` is ALWAYS scalar bool
    if ((op == Op::CmpEq || op == Op::CmpNe) && (a.isNone() || b.isNone())) {
        const bool eq = (a.isNone() == b.isNone());
        return Value::logicalScalar(op == Op::CmpEq ? eq : !eq);
    }
    if (const auto *bp = tryPayload(a); bp && bp->tag() == PayloadTag::FfiPtr) {
        if (op == Op::CmpEq) return Value::logicalScalar(ffiPtrEqual(a, b));
        if (op == Op::CmpNe) return Value::logicalScalar(!ffiPtrEqual(a, b));
    }
    if (const auto *bp = tryPayload(b); bp && bp->tag() == PayloadTag::FfiPtr) {
        if (op == Op::CmpEq) return Value::logicalScalar(ffiPtrEqual(a, b));
        if (op == Op::CmpNe) return Value::logicalScalar(!ffiPtrEqual(a, b));
    }
    if (scalarEqOnly && (op == Op::CmpEq || op == Op::CmpNe)) {
        const bool eq = valuesEqualScalar(a, b);
        return Value::logicalScalar(op == Op::CmpEq ? eq : !eq);
    }
    // String concatenation
    if (op == Op::BinAdd && a.isText() && b.isText() && !a.isRankedMatrix() && !b.isRankedMatrix()) {
        keel::String s = a.toString();
        s.append(b.toString());
        return makeStr(s);
    }
    // Range materialization on arithmetic
    if (const auto *ra = tryPayload(a); ra && ra->tag() == PayloadTag::Range)
        return evalBinaryOp(op, static_cast<const RangePayload *>(ra)->toMat(), b, scalarEqOnly);
    if (const auto *rb = tryPayload(b); rb && rb->tag() == PayloadTag::Range)
        return evalBinaryOp(op, a, static_cast<const RangePayload *>(rb)->toMat(), scalarEqOnly);

    const bool matA = isDenseMat(a);
    const bool matB = isDenseMat(b);
    if (!matA && !matB) {
        if (op == Op::CmpEq || op == Op::CmpNe || op == Op::CmpLt
            || op == Op::CmpLe || op == Op::CmpGt || op == Op::CmpGe) {
            return Value::logicalScalar(scalarCmp(op, a, b));
        }
        if (op == Op::ElemAnd) return Value::logicalScalar(a.toBool() && b.toBool());
        if (op == Op::ElemOr) return Value::logicalScalar(a.toBool() || b.toBool());
        return scalarArith(op, a, b, commonElemVt(a.type(), b.type(), op));
    }

    // Matrix multiplication (`mtimes`) with 1x1 scalar factor rule (§8.8.3)
    if (op == Op::BinMul && matA && matB && !is1x1Mat(a) && !is1x1Mat(b)) {
        const keel::usize m = a.dims().rows(), kA = a.dims().cols();
        const keel::usize kB = b.dims().rows(), n = b.dims().cols();
        if (kA != kB)
            throw Error(keel::format("Matrix multiply dimension mismatch: ({}x{}) * ({}x{})", m, kA, kB, n),
                        0, 0, "", "", "nk:shape_mismatch");
        const ValueType vt = commonElemVt(a.type(), b.type(), Op::BinMul);
        Value out = Value::rankedMatrixUninit(m, n, vt);
        for (keel::usize c = 0u; c < n; ++c) {
            for (keel::usize r = 0u; r < m; ++r) {
                if (vt == ValueType::COMPLEX || vt == ValueType::COMPLEX_SINGLE) {
                    keel::c64 acc{0.0, 0.0};
                    for (keel::usize k = 0u; k < kA; ++k) {
                        const keel::c64 xa = readC64(getElem(a, r + k * m));
                        const keel::c64 xb = readC64(getElem(b, k + c * kB));
                        acc.re += xa.re * xb.re - xa.im * xb.im;
                        acc.im += xa.re * xb.im + xa.im * xb.re;
                    }
                    setElem(out, r + c * m, (vt == ValueType::COMPLEX_SINGLE)
                        ? Value::complexSingleScalar(keel::as<keel::f32>(acc.re), keel::as<keel::f32>(acc.im))
                        : Value::complexScalar(acc.re, acc.im));
                } else {
                    keel::f64 acc = 0.0;
                    for (keel::usize k = 0u; k < kA; ++k)
                        acc += readF64(getElem(a, r + k * m)) * readF64(getElem(b, k + c * kB));
                    setElem(out, r + c * m, (vt == ValueType::SINGLE)
                        ? Value::singleScalar(keel::as<keel::f32>(acc)) : Value::scalar(acc));
                }
            }
        }
        return out;
    }

    // Matrix left division `A \ b` delegated to Engine external mldivide if registered
    if (op == Op::BinLeftDiv) {
        Value lhs = matA ? a : Value::rankedMatrix(1u, 1u, a.type());
        if (!matA) setElem(lhs, 0u, a);
        Value rhs = matB ? b : Value::rankedMatrix(1u, 1u, b.type());
        if (!matB) setElem(rhs, 0u, b);
        Value args[2] = {lhs, rhs};
        auto outs = const_cast<Vm *>(this)->invokeEngineExternal("mldivide", keel::ArrayRef<Value>(args, 2), 1u, true);
        if (!outs.empty()) { outs[0].stampRankedMatrix(2u); return outs[0]; }
    }

    // Elementwise N-D broadcast
    const Dims da = matA ? a.dims() : Dims(1u, 1u);
    const Dims db = matB ? b.dims() : Dims(1u, 1u);
    const keel::u8 ra = matA ? rankOfValue(a) : 2u;
    const keel::u8 rb = matB ? rankOfValue(b) : 2u;
    keel::SmallArray<keel::usize, 4> outShape;
    keel::u8 outRank = 2u;
    if (!broadcastShapeND(da, ra, db, rb, outShape, outRank))
        throw Error("Incompatible matrix dimensions for broadcast", 0, 0, "", "", "nk:broadcast_mismatch");
    const bool isCmp = (op == Op::CmpEq || op == Op::CmpNe || op == Op::CmpLt
                        || op == Op::CmpLe || op == Op::CmpGt || op == Op::CmpGe
                        || op == Op::ElemAnd || op == Op::ElemOr);
    const ValueType resVt = isCmp ? ValueType::LOGICAL : commonElemVt(a.type(), b.type(), op);
    Dims outDims = makeDims(outShape.as_ref());
    Value out = Value::rankedMatrixUninit(outDims, resVt, outRank);
    const keel::usize n = out.numel();
    for (keel::usize i = 0u; i < n; ++i) {
        const Value va = matA ? getElem(a, broadcastLinearIdx(outShape, i, da)) : a;
        const Value vb = matB ? getElem(b, broadcastLinearIdx(outShape, i, db)) : b;
        if (isCmp) {
            bool r = false;
            if (op == Op::ElemAnd) r = va.toBool() && vb.toBool();
            else if (op == Op::ElemOr) r = va.toBool() || vb.toBool();
            else r = scalarCmp(op, va, vb);
            setElem(out, i, Value::logicalScalar(r));
        } else {
            setElem(out, i, scalarArith(op, va, vb, resVt));
        }
    }
    return out;
}

Value Vm::evalUnaryOp(Op op, const Value &a) const
{
    if (op == Op::UnaryPos) return a;
    if (op == Op::UnaryNot) {
        if (isDenseMat(a)) {
            Value out = Value::likeUninit(a, ValueType::LOGICAL);
            for (keel::usize i = 0u; i < a.numel(); ++i) setElem(out, i, Value::logicalScalar(!getElem(a, i).toBool()));
            return out;
        }
        return Value::logicalScalar(!a.toBool());
    }
    if (op == Op::UnaryNeg) {
        if (isDenseMat(a)) {
            Value out = Value::likeUninit(a, a.type());
            for (keel::usize i = 0u; i < a.numel(); ++i) setElem(out, i, evalUnaryOp(Op::UnaryNeg, getElem(a, i)));
            return out;
        }
        if (isIntVt(a.type())) return wrapIntBin<keel::u64>(Op::BinSub, 0ULL, readIntBits(a, a.type()), a.type());
        if (a.type() == ValueType::COMPLEX_SINGLE) {
            const keel::c32 c = readC32(a);
            return Value::complexSingleScalar(-c.re, -c.im);
        }
        if (a.type() == ValueType::COMPLEX) {
            const keel::c64 c = readC64(a);
            return Value::complexScalar(-c.re, -c.im);
        }
        if (a.type() == ValueType::SINGLE) return Value::singleScalar(-readF32(a));
        return Value::scalar(-readF64(a));
    }
    if (op == Op::TransposeConj || op == Op::TransposeNonConj) {
        if (!isDenseMat(a)) {
            if (op == Op::TransposeConj && a.isComplex()) {
                const keel::c64 c = readC64(a);
                return a.type() == ValueType::COMPLEX_SINGLE
                    ? Value::complexSingleScalar(keel::as<keel::f32>(c.re), keel::as<keel::f32>(-c.im))
                    : Value::complexScalar(c.re, -c.im);
            }
            return a;
        }
        const keel::usize rows = a.dims().rows(), cols = a.dims().cols();
        Value out = Value::rankedMatrixUninit(cols, rows, a.type());
        for (keel::usize r = 0u; r < rows; ++r) {
            for (keel::usize c = 0u; c < cols; ++c) {
                Value el = getElem(a, r + c * rows);
                if (op == Op::TransposeConj && el.isComplex()) {
                    const keel::c64 z = readC64(el);
                    el = (el.type() == ValueType::COMPLEX_SINGLE)
                        ? Value::complexSingleScalar(keel::as<keel::f32>(z.re), keel::as<keel::f32>(-z.im))
                        : Value::complexScalar(z.re, -z.im);
                }
                setElem(out, c + r * cols, el);
            }
        }
        return out;
    }
    return a;
}

Value Vm::evalMakeMatLit(const MatLitDesc &desc, const Value *regs) const
{
    if (desc.rows.empty()) {
        const ValueType vt = typeIdToVt(desc.targetElemType);
        return vtIsDenseKind(vt) && desc.targetElemType != kTypeAny
            ? Value::rankedMatrix(0u, 0u, vt)
            : makeBoxedMat(desc.targetElemType, "any", {0u, 0u}, 2u, {});
    }
    // Check if any element is a struct/boxed/non-dense value or if target is boxed
    const ValueType vt = typeIdToVt(desc.targetElemType);
    bool useBoxed = !vtIsDenseKind(vt) || desc.targetElemType == kTypeAny;
    if (prog_) {
        const SemTypeKind ek = prog_->types.get(desc.targetElemType).kind;
        if (ek == SemTypeKind::Struct || ek == SemTypeKind::Enum || ek == SemTypeKind::Mat
            || ek == SemTypeKind::List || ek == SemTypeKind::Dict || ek == SemTypeKind::Opt
            || ek == SemTypeKind::Fn || ek == SemTypeKind::Box || ek == SemTypeKind::Any) {
            useBoxed = true;
        }
    }
    if (!useBoxed && desc.rows.size() > 0u) {
        for (const auto &row : desc.rows) {
            for (keel::u16 er : row.elemRegs) {
                if (tryPayload(regs[er]) != nullptr) { useBoxed = true; break; }
            }
            if (useBoxed) break;
        }
    }
    if (useBoxed) {
        const keel::usize nRows = desc.rows.size();
        const keel::usize nCols = desc.rows[0].elemRegs.size();
        keel::Array<Value> elems;
        elems.resize(nRows * nCols);
        for (keel::usize r = 0u; r < nRows; ++r) {
            for (keel::usize c = 0u; c < nCols; ++c)
                elems[r + c * nRows] = regs[desc.rows[r].elemRegs[c]];
        }
        const keel::usize d[2] = {nRows, nCols};
        return makeBoxedMat(desc.targetElemType, prog_ ? prog_->types.format(desc.targetElemType).as_ref() : "any",
                              keel::ArrayRef<keel::usize>(d, 2), 2u, keel::move(elems));
    }
    // Dense 2D concatenation `[a, b; c, d]` supporting nested matrices and ranges
    if (!desc.isTable) {
        keel::usize totalRows = 0u;
        keel::usize totalCols = 0u;
        keel::Array<keel::usize> rowHeights;
        for (keel::usize r = 0u; r < desc.rows.size(); ++r) {
            keel::usize rh = 1u, cw = 0u;
            for (keel::u16 er : desc.rows[r].elemRegs) {
                const Value &ev = regs[er];
                if (const auto *rp = tryPayload(ev); rp && rp->tag() == PayloadTag::Range) {
                    cw += keel::as<keel::usize>(static_cast<const RangePayload *>(rp)->len);
                } else if (isDenseMat(ev)) {
                    rh = keel::max(rh, ev.dims().rows());
                    cw += ev.dims().cols();
                } else {
                    cw += 1u;
                }
            }
            rowHeights.push_back(rh);
            totalRows += rh;
            if (r == 0u) totalCols = cw;
            else if (cw != totalCols)
                throw Error("Matrix row width mismatch", 0, 0, "", "", "nk:shape_mismatch");
        }
        Value out = Value::rankedMatrixUninit(totalRows, totalCols, vt);
        keel::usize rOff = 0u;
        for (keel::usize r = 0u; r < desc.rows.size(); ++r) {
            keel::usize cOff = 0u;
            for (keel::u16 er : desc.rows[r].elemRegs) {
                Value ev = regs[er];
                if (const auto *rp = tryPayload(ev); rp && rp->tag() == PayloadTag::Range)
                    ev = static_cast<const RangePayload *>(rp)->toMat();
                if (isDenseMat(ev)) {
                    const keel::usize eh = ev.dims().rows(), ew = ev.dims().cols();
                    for (keel::usize cc = 0u; cc < ew; ++cc)
                        for (keel::usize rr = 0u; rr < eh; ++rr)
                            setElem(out, (rOff + rr) + (cOff + cc) * totalRows, getElem(ev, rr + cc * eh));
                    cOff += ew;
                } else {
                    setElem(out, rOff + cOff * totalRows, evalCastScalar(ev, desc.targetElemType));
                    ++cOff;
                }
            }
            rOff += rowHeights[r];
        }
        return out;
    }
    const keel::usize nRows = desc.rows.size();
    const keel::usize nCols = desc.rows[0].elemRegs.size();
    Value out = Value::rankedMatrixUninit(nRows, nCols, vt);
    for (keel::usize r = 0u; r < nRows; ++r) {
        for (keel::usize c = 0u; c < nCols; ++c)
            setElem(out, r + c * nRows, evalCastScalar(regs[desc.rows[r].elemRegs[c]], desc.targetElemType));
    }
    return out;
}

keel::u8 Vm::effectiveRank(const Value &v) const noexcept
{
    if (const auto *bp = tryPayload(v); bp && bp->tag() == PayloadTag::BoxedMat)
        return static_cast<const BoxedMatPayload *>(bp)->explicitRank;
    return rankOfValue(v);
}

} // namespace numkit::nk_lang
