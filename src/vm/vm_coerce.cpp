// src/vm/vm_coerce.cpp
// .nk scalar/matrix casts, implicit typed-boundary coercions, bitcast, and isa<T>.
#include "vm/vm.hpp"

#include <keel/format.h>
#include <keel/math.h>
#include <numkit/value/error.hpp>
#include <numkit/value/struct_ops.hpp>

namespace numkit::nk_lang {

namespace {

bool isDenseMatCoerce(const Value &v) noexcept
{
    if (v.isNone() || v.isObject() || v.isFuncHandle() || v.type() == ValueType::EMPTY) return false;
    if (v.isText() && !v.isRankedMatrix()) return false;
    return v.isRankedMatrix() || v.numel() > 1u || (v.dims().ndim() >= 2u && v.numel() == 0u);
}

keel::u8 rankOfCoerce(const Value &v) noexcept
{
    if (v.isRankedMatrix() && v.explicitRank() >= 2u) return v.explicitRank();
    return keel::max<keel::u8>(2u, keel::as<keel::u8>(v.dims().ndim()));
}

ValueType typeIdToVtCoerce(TypeId id) noexcept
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

bool isLosslessScalarWidening(ValueType src, TypeId dst) noexcept
{
    switch (dst) {
    case kTypeF64:
        return src == ValueType::INT8 || src == ValueType::INT16 || src == ValueType::INT32 || src == ValueType::INT64
            || src == ValueType::UINT8 || src == ValueType::UINT16 || src == ValueType::UINT32 || src == ValueType::UINT64
            || src == ValueType::SINGLE || src == ValueType::DOUBLE;
    case kTypeF32:
        return src == ValueType::INT8 || src == ValueType::INT16
            || src == ValueType::UINT8 || src == ValueType::UINT16
            || src == ValueType::SINGLE;
    case kTypeI16:
        return src == ValueType::INT8 || src == ValueType::UINT8 || src == ValueType::INT16;
    case kTypeI32:
        return src == ValueType::INT8 || src == ValueType::INT16 || src == ValueType::INT32
            || src == ValueType::UINT8 || src == ValueType::UINT16;
    case kTypeI64:
        return src == ValueType::INT8 || src == ValueType::INT16 || src == ValueType::INT32 || src == ValueType::INT64
            || src == ValueType::UINT8 || src == ValueType::UINT16 || src == ValueType::UINT32;
    case kTypeU16:
        return src == ValueType::UINT8 || src == ValueType::UINT16;
    case kTypeU32:
        return src == ValueType::UINT8 || src == ValueType::UINT16 || src == ValueType::UINT32;
    case kTypeU64:
        return src == ValueType::UINT8 || src == ValueType::UINT16 || src == ValueType::UINT32 || src == ValueType::UINT64;
    case kTypeC64:
        return src == ValueType::INT8 || src == ValueType::INT16 || src == ValueType::INT32 || src == ValueType::INT64
            || src == ValueType::UINT8 || src == ValueType::UINT16 || src == ValueType::UINT32 || src == ValueType::UINT64
            || src == ValueType::SINGLE || src == ValueType::DOUBLE
            || src == ValueType::COMPLEX_SINGLE || src == ValueType::COMPLEX;
    case kTypeC32:
        return src == ValueType::INT8 || src == ValueType::INT16
            || src == ValueType::UINT8 || src == ValueType::UINT16
            || src == ValueType::SINGLE || src == ValueType::COMPLEX_SINGLE;
    default:
        return false;
    }
}

bool isScalarTargetKind(SemTypeKind k) noexcept
{
    return k == SemTypeKind::Bool || k == SemTypeKind::Str
        || k == SemTypeKind::I8 || k == SemTypeKind::I16 || k == SemTypeKind::I32 || k == SemTypeKind::I64
        || k == SemTypeKind::U8 || k == SemTypeKind::U16 || k == SemTypeKind::U32 || k == SemTypeKind::U64
        || k == SemTypeKind::F32 || k == SemTypeKind::F64
        || k == SemTypeKind::C32 || k == SemTypeKind::C64;
}

} // namespace

Value Vm::evalCastScalar(const Value &v, TypeId targetTy) const
{
    if (targetTy == kTypeStr) return makeStr(formatValue(v, false));
    if (targetTy == kTypeBool) return Value::logicalScalar(v.toBool());
    if (isDenseMatCoerce(v)) {
        const ValueType vt = typeIdToVtCoerce(targetTy);
        Value out = Value::rankedMatrixUninit(v.dims(), vt, rankOfCoerce(v));
        for (keel::usize i = 0u; i < v.numel(); ++i)
            setElem(out, i, evalCastScalar(getElem(v, i), targetTy));
        return out;
    }
    if (const auto *ep = tryPayload(v); ep && ep->tag() == PayloadTag::Enum)
        return evalCastScalar(static_cast<const EnumPayload *>(ep)->underlyingValue(), targetTy);
    const keel::f64 d = readF64(v);
    auto checkInt = [&](keel::f64 lo, keel::f64 hi, keel::StringRef name) -> keel::f64 {
        if (!keel::is_finite(d))
            throw Error(keel::format("Cannot cast non-finite value to '{}'", name), 0, 0, "", "", "nk:cast_overflow");
        const keel::f64 t = keel::trunc(d);
        if (t < lo || t > hi)
            throw Error(keel::format("Value {} out of range for '{}'", t, name), 0, 0, "", "", "nk:cast_overflow");
        return t;
    };
    switch (targetTy) {
    case kTypeI8:  return Value::intScalar(keel::as<keel::i8>(checkInt(-128.0, 127.0, "i8")));
    case kTypeI16: return Value::intScalar(keel::as<keel::i16>(checkInt(-32768.0, 32767.0, "i16")));
    case kTypeI32: return Value::intScalar(keel::as<keel::i32>(checkInt(-2147483648.0, 2147483647.0, "i32")));
    case kTypeI64: return Value::intScalar(keel::as<keel::i64>(checkInt(-9223372036854775808.0, 9223372036854775807.0, "i64")));
    case kTypeU8:  return Value::intScalar(keel::as<keel::u8>(checkInt(0.0, 255.0, "u8")));
    case kTypeU16: return Value::intScalar(keel::as<keel::u16>(checkInt(0.0, 65535.0, "u16")));
    case kTypeU32: return Value::intScalar(keel::as<keel::u32>(checkInt(0.0, 4294967295.0, "u32")));
    case kTypeU64: return Value::intScalar(keel::as<keel::u64>(checkInt(0.0, 18446744073709551615.0, "u64")));
    case kTypeF32: return Value::singleScalar(keel::as<keel::f32>(d));
    case kTypeF64: return Value::scalar(d);
    case kTypeC32: { const keel::c64 z = readC64(v); return Value::complexSingleScalar(keel::as<keel::f32>(z.re), keel::as<keel::f32>(z.im)); }
    case kTypeC64: { const keel::c64 z = readC64(v); return Value::complexScalar(z.re, z.im); }
    default: return v;
    }
}

Value Vm::evalCoerceImplicit(const Value &v, TypeId targetTy) const
{
    if (!prog_ || targetTy == kTypeInvalid || targetTy == kTypeAny) return v;
    const SemType &t = prog_->types.get(targetTy);
    if (t.kind == SemTypeKind::Any || t.kind == SemTypeKind::TypeParam || t.kind == SemTypeKind::Ref)
        return v;
    if (t.kind == SemTypeKind::NoneType) {
        if (!v.isNone()) throw Error("Expected 'none'", 0, 0, "", "", "nk:type_mismatch");
        return v;
    }
    if (t.kind == SemTypeKind::Opt) {
        if (v.isNone()) return v;
        return evalCoerceImplicit(v, t.elemType);
    }
    if (isScalarTargetKind(t.kind)) {
        const auto *bp = tryPayload(v);
        if (bp && bp->tag() == PayloadTag::BoxedMat) {
            const auto *bm = static_cast<const BoxedMatPayload *>(bp);
            if (bm->numel() != 1u)
                throw Error("Cannot unpack non-1x1 matrix to scalar", 0, 0, "", "", "nk:shape_mismatch");
            return evalCoerceImplicit(bm->buf->elems[0], targetTy);
        }
        if (isDenseMatCoerce(v)) {
            if (v.numel() != 1u)
                throw Error("Cannot unpack non-1x1 matrix to scalar", 0, 0, "", "", "nk:shape_mismatch");
            return evalCoerceImplicit(getElem(v, 0u), targetTy);
        }
        if (evalIsaCheck(v, targetTy)) return v;
        if (t.kind == SemTypeKind::Str) {
            if (v.isText() && !v.isRankedMatrix()) return makeStr(v.toString());
            throw Error("Expected 'str' value at typed boundary", 0, 0, "", "", "nk:type_mismatch");
        }
        if (t.kind == SemTypeKind::Bool)
            throw Error("Expected 'bool' value at typed boundary", 0, 0, "", "", "nk:type_mismatch");
        if (isLosslessScalarWidening(v.type(), targetTy))
            return evalCastScalar(v, targetTy);
        throw Error(keel::format("Runtime type mismatch at scalar boundary (expected '{}')",
                                 prog_->types.format(targetTy)), 0, 0, "", "", "nk:type_mismatch");
    }
    if (t.kind == SemTypeKind::Struct) {
        if (evalIsaCheck(v, targetTy)) return v;
        if (v.isStruct() && v.numel() == 1u) {
            const auto &si = prog_->types.structInfo(t.defIdx);
            auto fnames = keel::make_arc<keel::Array<keel::String>>();
            keel::Array<Value> fvals;
            for (const auto &f : si.fields) {
                fnames->push_back(f.name.clone());
                const Value *fv = structs::tryField(v, f.name.as_ref());
                fvals.push_back(fv ? evalCoerceImplicit(*fv, f.type) : Value::none());
            }
            return makeStruct(targetTy, si.name.as_ref(), keel::move(fnames), keel::move(fvals));
        }
        throw Error(keel::format("Expected struct '{}' at typed boundary", prog_->types.format(targetTy)),
                    0, 0, "", "", "nk:type_mismatch");
    }
    if (t.kind == SemTypeKind::Mat) {
        const SemType &elemT = prog_->types.get(t.elemType);
        const keel::u8 targetRank = t.dims.empty()
            ? keel::max<keel::u8>(2u, keel::as<keel::u8>(v.dims().ndim()))
            : keel::as<keel::u8>(t.dims.size());
        if (elemT.kind == SemTypeKind::Struct && v.isStruct()) {
            const auto &si = prog_->types.structInfo(elemT.defIdx);
            const keel::usize n = v.numel();
            keel::SmallArray<keel::usize, 4> dims;
            for (keel::usize k = 0u; k < targetRank; ++k) dims.push_back(logicalDim(v.dims(), k));
            keel::Array<Value> elems;
            elems.reserve(n);
            for (keel::usize i = 0u; i < n; ++i) {
                auto fnames = keel::make_arc<keel::Array<keel::String>>();
                keel::Array<Value> fvals;
                const auto &elemMap = structs::arrayElem(v, i);
                for (const auto &f : si.fields) {
                    fnames->push_back(f.name.clone());
                    const Value *fv = elemMap.get(f.name.as_ref());
                    fvals.push_back(fv ? evalCoerceImplicit(*fv, f.type) : Value::none());
                }
                elems.push_back(makeStruct(t.elemType, si.name.as_ref(), keel::move(fnames), keel::move(fvals)));
            }
            Value bm = makeBoxedMat(t.elemType, si.name.as_ref(), dims.as_ref(), targetRank, keel::move(elems));
            if (!evalIsaCheck(bm, targetTy))
                throw Error(keel::format("Matrix shape mismatch at boundary (expected '{}')",
                                         prog_->types.format(targetTy)), 0, 0, "", "", "nk:shape_mismatch");
            return bm;
        }
        if (const auto *bp = tryPayload(v); bp && bp->tag() == PayloadTag::Range)
            return evalCoerceImplicit(static_cast<const RangePayload *>(bp)->toMat(), targetTy);
        if (!v.isNone() && !v.isObject() && !v.isFuncHandle()
            && !(v.isText() && !v.isRankedMatrix() && t.elemType != kTypeStr)) {
            if (!v.isRankedMatrix()) {
                if (!t.dims.empty() && keel::as<keel::usize>(v.dims().ndim()) > t.dims.size())
                    throw Error("Matrix rank exceeds target shape", 0, 0, "", "", "nk:shape_mismatch");
                Value cp = v;
                cp.stampRankedMatrix(targetRank);
                if (!evalIsaCheck(cp, targetTy))
                    throw Error(keel::format("Matrix shape/type mismatch at boundary (expected '{}')",
                                             prog_->types.format(targetTy)), 0, 0, "", "", "nk:shape_mismatch");
                return cp;
            }
        }
        if (!evalIsaCheck(v, targetTy))
            throw Error(keel::format("Matrix shape/type mismatch at boundary (expected '{}')",
                                     prog_->types.format(targetTy)), 0, 0, "", "", "nk:shape_mismatch");
        return v;
    }
    if (!evalIsaCheck(v, targetTy))
        throw Error(keel::format("Runtime type mismatch at boundary (expected '{}')",
                                 prog_->types.format(targetTy)), 0, 0, "", "", "nk:type_mismatch");
    return v;
}

Value Vm::evalBitcast(const Value &v, TypeId targetTy) const
{
    const ValueType dstVt = typeIdToVtCoerce(targetTy);
    const keel::usize dstW = elementSize(dstVt);
    if (!isDenseMatCoerce(v)) {
        const keel::usize srcW = elementSize(v.type());
        if (srcW != dstW || srcW == 0u || srcW > 8u)
            throw Error("bitcast<T> width mismatch", 0, 0, "", "", "nk:bitcast_width");
        keel::u64 bits = 0ULL;
        if (v.type() == ValueType::SINGLE) { const keel::f32 f = readF32(v); keel::mem_copy(&bits, &f, 4u); }
        else if (v.type() == ValueType::DOUBLE) { const keel::f64 f = readF64(v); keel::mem_copy(&bits, &f, 8u); }
        else bits = readU64(v);
        switch (targetTy) {
        case kTypeI8:  return Value::intScalar(keel::as<keel::i8>(keel::as<keel::u8>(bits)));
        case kTypeU8:  return Value::intScalar(keel::as<keel::u8>(bits));
        case kTypeI16: return Value::intScalar(keel::as<keel::i16>(keel::as<keel::u16>(bits)));
        case kTypeU16: return Value::intScalar(keel::as<keel::u16>(bits));
        case kTypeI32: return Value::intScalar(keel::as<keel::i32>(keel::as<keel::u32>(bits)));
        case kTypeU32: return Value::intScalar(keel::as<keel::u32>(bits));
        case kTypeI64: return Value::intScalar(keel::as<keel::i64>(bits));
        case kTypeU64: return Value::intScalar(bits);
        case kTypeF32: { keel::f32 f = 0.0f; keel::u32 u = keel::as<keel::u32>(bits); keel::mem_copy(&f, &u, 4u); return Value::singleScalar(f); }
        case kTypeF64: { keel::f64 f = 0.0; keel::mem_copy(&f, &bits, 8u); return Value::scalar(f); }
        default: break;
        }
    }
    return v;
}

bool Vm::evalIsaCheck(const Value &v, TypeId targetTy) const
{
    if (!prog_) return false;
    const SemType &t = prog_->types.get(targetTy);
    switch (t.kind) {
    case SemTypeKind::Any: return true;
    case SemTypeKind::NoneType: return v.isNone();
    case SemTypeKind::Opt: return v.isNone() || evalIsaCheck(v, t.elemType);
    case SemTypeKind::Bool: return !v.isRankedMatrix() && v.type() == ValueType::LOGICAL;
    case SemTypeKind::Str:  return !v.isRankedMatrix() && v.type() == ValueType::STRING;
    case SemTypeKind::I8:   return !v.isRankedMatrix() && v.type() == ValueType::INT8;
    case SemTypeKind::I16:  return !v.isRankedMatrix() && v.type() == ValueType::INT16;
    case SemTypeKind::I32:  return !v.isRankedMatrix() && v.type() == ValueType::INT32;
    case SemTypeKind::I64:  return !v.isRankedMatrix() && v.type() == ValueType::INT64;
    case SemTypeKind::U8:   return !v.isRankedMatrix() && v.type() == ValueType::UINT8;
    case SemTypeKind::U16:  return !v.isRankedMatrix() && v.type() == ValueType::UINT16;
    case SemTypeKind::U32:  return !v.isRankedMatrix() && v.type() == ValueType::UINT32;
    case SemTypeKind::U64:  return !v.isRankedMatrix() && v.type() == ValueType::UINT64;
    case SemTypeKind::F32:  return !v.isRankedMatrix() && v.type() == ValueType::SINGLE;
    case SemTypeKind::F64:  return !v.isRankedMatrix() && v.type() == ValueType::DOUBLE;
    case SemTypeKind::C32:  return !v.isRankedMatrix() && v.type() == ValueType::COMPLEX_SINGLE;
    case SemTypeKind::C64:  return !v.isRankedMatrix() && v.type() == ValueType::COMPLEX;
    case SemTypeKind::ErrorStruct: { const auto *p = tryPayload(v); return p && p->tag() == PayloadTag::ErrorVal; }
    case SemTypeKind::List:  { const auto *p = tryPayload(v); return p && p->tag() == PayloadTag::List; }
    case SemTypeKind::Dict:  { const auto *p = tryPayload(v); return p && p->tag() == PayloadTag::Dict; }
    case SemTypeKind::Range: { const auto *p = tryPayload(v); return p && p->tag() == PayloadTag::Range; }
    case SemTypeKind::Iter:  { const auto *p = tryPayload(v); return p && p->tag() == PayloadTag::Iter; }
    case SemTypeKind::Box:   { const auto *p = tryPayload(v); return p && p->tag() == PayloadTag::Box; }
    case SemTypeKind::Fn:    { const auto *p = tryPayload(v); return (p && p->tag() == PayloadTag::Closure) || v.isFuncHandle(); }
    case SemTypeKind::Struct: { const auto *p = tryPayload(v); return p && p->tag() == PayloadTag::Struct && static_cast<const StructInstancePayload *>(p)->typeId == targetTy; }
    case SemTypeKind::Enum:   { const auto *p = tryPayload(v); return p && p->tag() == PayloadTag::Enum && static_cast<const EnumPayload *>(p)->typeId == targetTy; }
    case SemTypeKind::ExtHandle: {
        const auto *p = tryPayload(v);
        if (!p) return false;
        if (p->tag() == PayloadTag::Struct &&
            static_cast<const StructInstancePayload *>(p)->structName == t.handleTag) {
            return true;
        }
        return p->concreteClassName() == t.handleTag.as_ref();
    }
    case SemTypeKind::Mat: {
        if (const auto *p = tryPayload(v); p && p->tag() == PayloadTag::BoxedMat) {
            const auto *bm = static_cast<const BoxedMatPayload *>(p);
            if (!t.dims.empty() && bm->explicitRank != t.dims.size()) return false;
            for (keel::usize k = 0u; k < t.dims.size(); ++k) {
                if (t.dims[k].kind == ShapeDimKind::Fixed && bm->dim(k) != keel::as<keel::usize>(t.dims[k].fixedVal))
                    return false;
            }
            return true;
        }
        if (!isDenseMatCoerce(v)) return false;
        if (t.elemType != kTypeAny && v.type() != typeIdToVtCoerce(t.elemType)) return false;
        if (!t.dims.empty()) {
            const keel::u8 r = rankOfCoerce(v);
            if (r != t.dims.size()) return false;
            for (keel::usize k = 0u; k < t.dims.size(); ++k) {
                if (t.dims[k].kind == ShapeDimKind::Fixed && logicalDim(v.dims(), k) != keel::as<keel::usize>(t.dims[k].fixedVal))
                    return false;
            }
        }
        return true;
    }
    default:
        return false;
    }
}

} // namespace numkit::nk_lang
