// src/vm/vm_bin.cpp
// Pure-keel binary POD packer/unpacker for .nk `use("bin")` (§4.5.2).
#include "vm/vm.hpp"

#include <keel/array.h>
#include <keel/format.h>
#include <keel/string.h>
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

namespace {

enum class BinEndian : keel::u8 { Little, Big };
enum class BinAlign : keel::u8 { Packed, C };

struct PodLayout
{
    keel::usize size = 0u;
    keel::usize align = 1u;
};

[[nodiscard]] bool isHostLittleEndian() noexcept
{
    const keel::u16 one = 1u;
    return (*reinterpret_cast<const keel::u8 *>(&one)) == 1u;
}

[[nodiscard]] keel::usize alignUp(keel::usize off, keel::usize align) noexcept
{
    if (align <= 1u) return off;
    const keel::usize rem = off % align;
    return rem == 0u ? off : (off + (align - rem));
}

[[nodiscard]] BinEndian parseEndianArg(const Value &v)
{
    keel::String name;
    if (const auto *bp = tryPayload(v); bp && bp->tag() == PayloadTag::Enum)
        name = static_cast<const EnumPayload *>(bp)->variantName.clone();
    else
        name = v.toString();
    if (name == "Little") return BinEndian::Little;
    if (name == "Big") return BinEndian::Big;
    if (name == "Native") return isHostLittleEndian() ? BinEndian::Little : BinEndian::Big;
    throw Error(keel::format("Invalid bin endian option '{}'", name), 0, 0, "", "", "nk:bin_invalid_option");
}

[[nodiscard]] BinAlign parseAlignArg(const Value &v)
{
    keel::String name;
    if (const auto *bp = tryPayload(v); bp && bp->tag() == PayloadTag::Enum)
        name = static_cast<const EnumPayload *>(bp)->variantName.clone();
    else
        name = v.toString();
    if (name == "Packed") return BinAlign::Packed;
    if (name == "C") return BinAlign::C;
    throw Error(keel::format("Invalid bin align option '{}'", name), 0, 0, "", "", "nk:bin_invalid_option");
}

PodLayout computePodLayout(const TypePool &types, TypeId ty, BinAlign alignMode)
{
    const SemType &t = types.get(ty);
    auto wrap = [&](keel::usize sz, keel::usize al) -> PodLayout {
        return PodLayout{sz, alignMode == BinAlign::C ? al : 1u};
    };
    switch (t.kind) {
    case SemTypeKind::I8: case SemTypeKind::U8: case SemTypeKind::Bool:
        return wrap(1u, 1u);
    case SemTypeKind::I16: case SemTypeKind::U16:
        return wrap(2u, 2u);
    case SemTypeKind::I32: case SemTypeKind::U32: case SemTypeKind::F32:
        return wrap(4u, 4u);
    case SemTypeKind::I64: case SemTypeKind::U64: case SemTypeKind::F64:
        return wrap(8u, alignof(keel::f64));
    case SemTypeKind::C32:
        return wrap(8u, 4u);
    case SemTypeKind::C64:
        return wrap(16u, alignof(keel::f64));
    case SemTypeKind::Enum:
        return computePodLayout(types, types.enumInfo(t.defIdx).underlyingIntType, alignMode);
    case SemTypeKind::Mat: {
        if (t.dims.empty())
            throw Error("bin requires fixed static matrix shape", 0, 0, "", "", "nk:not_bin_pod");
        keel::usize count = 1u;
        for (const auto &d : t.dims) {
            if (d.kind != ShapeDimKind::Fixed || d.fixedVal < 0)
                throw Error("bin requires fixed static matrix shape", 0, 0, "", "", "nk:not_bin_pod");
            count *= keel::as<keel::usize>(d.fixedVal);
        }
        const PodLayout el = computePodLayout(types, t.elemType, alignMode);
        return PodLayout{count * el.size, el.align};
    }
    case SemTypeKind::Struct: {
        const auto &si = types.structInfo(t.defIdx);
        keel::usize off = 0u;
        keel::usize maxAl = 1u;
        for (const auto &f : si.fields) {
            const PodLayout fl = computePodLayout(types, f.type, alignMode);
            if (alignMode == BinAlign::C) {
                off = alignUp(off, fl.align);
                if (fl.align > maxAl) maxAl = fl.align;
            }
            off += fl.size;
        }
        if (alignMode == BinAlign::C) off = alignUp(off, maxAl);
        return PodLayout{off, maxAl};
    }
    default:
        throw Error("Type is not a fixed-size POD type for bin.pack/unpack", 0, 0, "", "", "nk:not_bin_pod");
    }
}

void writeScalarBytes(keel::Array<keel::u8> &out, keel::u64 rawBits, keel::usize width, BinEndian endian)
{
    if (endian == BinEndian::Little) {
        for (keel::usize i = 0u; i < width; ++i)
            out.push_back(keel::as<keel::u8>((rawBits >> (i * 8u)) & 0xFFULL));
    } else {
        for (keel::usize i = width; i > 0u; --i)
            out.push_back(keel::as<keel::u8>((rawBits >> ((i - 1u) * 8u)) & 0xFFULL));
    }
}

keel::u64 readScalarBytes(const keel::u8 *src, keel::usize width, BinEndian endian) noexcept
{
    keel::u64 val = 0ULL;
    if (endian == BinEndian::Little) {
        for (keel::usize i = 0u; i < width; ++i)
            val |= keel::as<keel::u64>(src[i]) << (i * 8u);
    } else {
        for (keel::usize i = 0u; i < width; ++i)
            val = (val << 8u) | keel::as<keel::u64>(src[i]);
    }
    return val;
}

keel::u32 f32ToBits(keel::f32 x) noexcept
{
    keel::u32 b = 0u;
    keel::mem_copy(&b, &x, sizeof(b));
    return b;
}

keel::f32 bitsToF32(keel::u32 b) noexcept
{
    keel::f32 x = 0.0f;
    keel::mem_copy(&x, &b, sizeof(x));
    return x;
}

keel::u64 f64ToBits(keel::f64 x) noexcept
{
    keel::u64 b = 0ULL;
    keel::mem_copy(&b, &x, sizeof(b));
    return b;
}

keel::f64 bitsToF64(keel::u64 b) noexcept
{
    keel::f64 x = 0.0;
    keel::mem_copy(&x, &b, sizeof(x));
    return x;
}

void packValue(const TypePool &types, const Value &v, TypeId ty,
               BinEndian endian, BinAlign alignMode, keel::Array<keel::u8> &out)
{
    const SemType &t = types.get(ty);
    switch (t.kind) {
    case SemTypeKind::Bool: out.push_back(v.toBool() ? 1u : 0u); return;
    case SemTypeKind::I8:   writeScalarBytes(out, keel::as<keel::u8>(readI64(v)), 1u, endian); return;
    case SemTypeKind::U8:   writeScalarBytes(out, readU64(v) & 0xFFULL, 1u, endian); return;
    case SemTypeKind::I16:  writeScalarBytes(out, keel::as<keel::u16>(readI64(v)), 2u, endian); return;
    case SemTypeKind::U16:  writeScalarBytes(out, readU64(v) & 0xFFFFULL, 2u, endian); return;
    case SemTypeKind::I32:  writeScalarBytes(out, keel::as<keel::u32>(readI64(v)), 4u, endian); return;
    case SemTypeKind::U32:  writeScalarBytes(out, readU64(v) & 0xFFFFFFFFULL, 4u, endian); return;
    case SemTypeKind::I64:  writeScalarBytes(out, keel::as<keel::u64>(readI64(v)), 8u, endian); return;
    case SemTypeKind::U64:  writeScalarBytes(out, readU64(v), 8u, endian); return;
    case SemTypeKind::F32:  writeScalarBytes(out, f32ToBits(readF32(v)), 4u, endian); return;
    case SemTypeKind::F64:  writeScalarBytes(out, f64ToBits(readF64(v)), 8u, endian); return;
    case SemTypeKind::C32: {
        const keel::c32 z = readC32(v);
        writeScalarBytes(out, f32ToBits(z.re), 4u, endian);
        writeScalarBytes(out, f32ToBits(z.im), 4u, endian);
        return;
    }
    case SemTypeKind::C64: {
        const keel::c64 z = readC64(v);
        writeScalarBytes(out, f64ToBits(z.re), 8u, endian);
        writeScalarBytes(out, f64ToBits(z.im), 8u, endian);
        return;
    }
    case SemTypeKind::Enum: {
        const auto *bp = tryPayload(v);
        const TypeId intTy = types.enumInfo(t.defIdx).underlyingIntType;
        if (bp && bp->tag() == PayloadTag::Enum) {
            packValue(types, static_cast<const EnumPayload *>(bp)->underlyingValue(), intTy, endian, alignMode, out);
        } else {
            packValue(types, v, intTy, endian, alignMode, out);
        }
        return;
    }
    case SemTypeKind::Mat: {
        keel::usize expected = 1u;
        for (const auto &d : t.dims) expected *= keel::as<keel::usize>(d.fixedVal);
        const auto *bm = (tryPayload(v) && tryPayload(v)->tag() == PayloadTag::BoxedMat)
            ? static_cast<const BoxedMatPayload *>(tryPayload(v)) : nullptr;
        const keel::usize got = bm ? bm->numel() : v.numel();
        if (got != expected)
            throw Error("Matrix size mismatch in bin.pack", 0, 0, "", "", "nk:shape_mismatch");
        for (keel::usize i = 0u; i < expected; ++i) {
            const Value el = bm ? bm->buf->elems[i] : getElem(v, i);
            packValue(types, el, t.elemType, endian, alignMode, out);
        }
        return;
    }
    case SemTypeKind::Struct: {
        const auto *bp = tryPayload(v);
        if (!bp || bp->tag() != PayloadTag::Struct)
            throw Error("Expected struct value in bin.pack", 0, 0, "", "", "nk:type_mismatch");
        const auto *sp = static_cast<const StructInstancePayload *>(bp);
        const auto &si = types.structInfo(t.defIdx);
        const keel::usize baseOff = out.size();
        keel::usize relOff = 0u;
        keel::usize maxAl = 1u;
        for (keel::usize fi = 0u; fi < si.fields.size(); ++fi) {
            const auto &f = si.fields[fi];
            const PodLayout fl = computePodLayout(types, f.type, alignMode);
            if (alignMode == BinAlign::C) {
                const keel::usize aligned = alignUp(relOff, fl.align);
                while (relOff < aligned) { out.push_back(0u); ++relOff; }
                if (fl.align > maxAl) maxAl = fl.align;
            }
            packValue(types, sp->getField(f.name.as_ref()), f.type, endian, alignMode, out);
            relOff = out.size() - baseOff;
        }
        if (alignMode == BinAlign::C) {
            const keel::usize tail = alignUp(relOff, maxAl);
            while (relOff < tail) { out.push_back(0u); ++relOff; }
        }
        return;
    }
    default:
        throw Error("Type is not a fixed-size POD type for bin.pack", 0, 0, "", "", "nk:not_bin_pod");
    }
}

ValueType scalarVtForBin(TypeId id) noexcept
{
    switch (id) {
    case kTypeBool: return ValueType::LOGICAL;
    case kTypeI8:   return ValueType::INT8;
    case kTypeI16:  return ValueType::INT16;
    case kTypeI32:  return ValueType::INT32;
    case kTypeI64:  return ValueType::INT64;
    case kTypeU8:   return ValueType::UINT8;
    case kTypeU16:  return ValueType::UINT16;
    case kTypeU32:  return ValueType::UINT32;
    case kTypeU64:  return ValueType::UINT64;
    case kTypeF32:  return ValueType::SINGLE;
    case kTypeC32:  return ValueType::COMPLEX_SINGLE;
    case kTypeC64:  return ValueType::COMPLEX;
    default:          return ValueType::DOUBLE;
    }
}

Value unpackValue(const TypePool &types, const keel::u8 *buf, keel::usize len,
                  keel::usize &off, TypeId ty, BinEndian endian, BinAlign alignMode)
{
    const SemType &t = types.get(ty);
    auto need = [&](keel::usize n) {
        if (off + n > len)
            throw Error("Unexpected end of buffer in bin.unpack", 0, 0, "", "", "nk:bin_eof");
    };
    switch (t.kind) {
    case SemTypeKind::Bool: {
        need(1u);
        const keel::u8 b = buf[off++];
        if (b != 0u && b != 1u)
            throw Error("Invalid boolean byte in bin.unpack (expected 0 or 1)", 0, 0, "", "", "nk:bin_invalid_bool");
        return Value::logicalScalar(b == 1u);
    }
    case SemTypeKind::I8:  need(1u); return Value::intScalar(keel::as<keel::i8>(keel::as<keel::u8>(readScalarBytes(buf + (off += 1u) - 1u, 1u, endian))));
    case SemTypeKind::U8:  need(1u); return Value::intScalar(keel::as<keel::u8>(readScalarBytes(buf + (off += 1u) - 1u, 1u, endian)));
    case SemTypeKind::I16: need(2u); return Value::intScalar(keel::as<keel::i16>(keel::as<keel::u16>(readScalarBytes(buf + (off += 2u) - 2u, 2u, endian))));
    case SemTypeKind::U16: need(2u); return Value::intScalar(keel::as<keel::u16>(readScalarBytes(buf + (off += 2u) - 2u, 2u, endian)));
    case SemTypeKind::I32: need(4u); return Value::intScalar(keel::as<keel::i32>(keel::as<keel::u32>(readScalarBytes(buf + (off += 4u) - 4u, 4u, endian))));
    case SemTypeKind::U32: need(4u); return Value::intScalar(keel::as<keel::u32>(readScalarBytes(buf + (off += 4u) - 4u, 4u, endian)));
    case SemTypeKind::I64: need(8u); return Value::intScalar(keel::as<keel::i64>(readScalarBytes(buf + (off += 8u) - 8u, 8u, endian)));
    case SemTypeKind::U64: need(8u); return Value::intScalar(readScalarBytes(buf + (off += 8u) - 8u, 8u, endian));
    case SemTypeKind::F32: need(4u); return Value::singleScalar(bitsToF32(keel::as<keel::u32>(readScalarBytes(buf + (off += 4u) - 4u, 4u, endian))));
    case SemTypeKind::F64: need(8u); return Value::scalar(bitsToF64(readScalarBytes(buf + (off += 8u) - 8u, 8u, endian)));
    case SemTypeKind::C32: {
        need(8u);
        const keel::f32 re = bitsToF32(keel::as<keel::u32>(readScalarBytes(buf + off, 4u, endian))); off += 4u;
        const keel::f32 im = bitsToF32(keel::as<keel::u32>(readScalarBytes(buf + off, 4u, endian))); off += 4u;
        return Value::complexSingleScalar(re, im);
    }
    case SemTypeKind::C64: {
        need(16u);
        const keel::f64 re = bitsToF64(readScalarBytes(buf + off, 8u, endian)); off += 8u;
        const keel::f64 im = bitsToF64(readScalarBytes(buf + off, 8u, endian)); off += 8u;
        return Value::complexScalar(re, im);
    }
    case SemTypeKind::Enum: {
        const auto &ei = types.enumInfo(t.defIdx);
        const Value raw = unpackValue(types, buf, len, off, ei.underlyingIntType, endian, alignMode);
        const bool isUns = types.isUnsignedInt(ei.underlyingIntType);
        const keel::i64 sv = isUns ? 0 : readI64(raw);
        const keel::u64 uv = isUns ? readU64(raw) : keel::as<keel::u64>(sv);
        for (const auto &ev : ei.variants) {
            if ((isUns && ev.unsignedBits == uv) || (!isUns && ev.signedVal == sv))
                return makeEnum(ty, ei.name.as_ref(), ev.name.as_ref(), ei.underlyingIntType, ev.signedVal, ev.unsignedBits);
        }
        throw Error(keel::format("Invalid enum discriminant for '{}'", ei.name), 0, 0, "", "", "nk:bin_invalid_enum");
    }
    case SemTypeKind::Mat: {
        keel::SmallArray<keel::usize, 4> shape;
        keel::usize count = 1u;
        for (const auto &d : t.dims) {
            shape.push_back(keel::as<keel::usize>(d.fixedVal));
            count *= keel::as<keel::usize>(d.fixedVal);
        }
        const keel::u8 rank = keel::as<keel::u8>(shape.size());
        const bool dense = types.isNumeric(t.elemType) || t.elemType == kTypeBool;
        if (dense) {
            Dims d = makeDims(shape.as_ref());
            Value m = Value::rankedMatrixUninit(d, scalarVtForBin(t.elemType), rank);
            for (keel::usize i = 0u; i < count; ++i)
                setElem(m, i, unpackValue(types, buf, len, off, t.elemType, endian, alignMode));
            return m;
        }
        keel::Array<Value> elems;
        elems.reserve(count);
        for (keel::usize i = 0u; i < count; ++i)
            elems.push_back(unpackValue(types, buf, len, off, t.elemType, endian, alignMode));
        return makeBoxedMat(t.elemType, types.format(t.elemType).as_ref(), shape.as_ref(), rank, keel::move(elems));
    }
    case SemTypeKind::Struct: {
        const auto &si = types.structInfo(t.defIdx);
        const keel::usize baseOff = off;
        keel::usize maxAl = 1u;
        auto fnames = keel::make_arc<keel::Array<keel::String>>();
        keel::Array<Value> fvals;
        fnames->reserve(si.fields.size());
        fvals.reserve(si.fields.size());
        for (const auto &f : si.fields) {
            const PodLayout fl = computePodLayout(types, f.type, alignMode);
            if (alignMode == BinAlign::C) {
                const keel::usize aligned = baseOff + alignUp(off - baseOff, fl.align);
                need(aligned - off);
                off = aligned;
                if (fl.align > maxAl) maxAl = fl.align;
            }
            fnames->push_back(f.name.clone());
            fvals.push_back(unpackValue(types, buf, len, off, f.type, endian, alignMode));
        }
        if (alignMode == BinAlign::C) {
            const keel::usize tail = baseOff + alignUp(off - baseOff, maxAl);
            need(tail - off);
            off = tail;
        }
        return makeStruct(ty, si.name.as_ref(), keel::move(fnames), keel::move(fvals));
    }
    default:
        throw Error("Type is not a fixed-size POD type for bin.unpack", 0, 0, "", "", "nk:not_bin_pod");
    }
}

} // namespace

Value Vm::evalBinPack(TypeId staticTy, keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames)
{
    if (args.empty()) throw Error("bin.pack requires a POD value argument", 0, 0, "", "", "nk:missing_arg");
    if (!prog_) throw Error("No active .nk program for bin.pack", 0, 0, "", "", "nk:internal");
    BinEndian endian = BinEndian::Little;
    BinAlign alignMode = BinAlign::Packed;
    keel::usize pos = 0u;
    for (keel::usize i = 0u; i < args.size(); ++i) {
        const keel::StringRef nm = (i < argNames.size()) ? argNames[i].as_ref() : keel::StringRef{};
        if (nm == "endian") endian = parseEndianArg(args[i]);
        else if (nm == "align") alignMode = parseAlignArg(args[i]);
        else if (nm.empty()) {
            if (pos == 1u) endian = parseEndianArg(args[i]);
            else if (pos == 2u) alignMode = parseAlignArg(args[i]);
            ++pos;
        }
    }
    const PodLayout lay = computePodLayout(prog_->types, staticTy, alignMode);
    keel::Array<keel::u8> bytes;
    bytes.reserve(lay.size);
    packValue(prog_->types, args[0], staticTy, endian, alignMode, bytes);
    Value m = Value::rankedMatrixUninit(1u, bytes.size(), ValueType::UINT8);
    if (!bytes.empty()) {
        keel::u8 *dst = m.dataMut<keel::u8>();
        if (dst != nullptr) {
            keel::mem_copy(dst, bytes.data(), bytes.size());
        }
    }
    return m;
}

keel::Array<Value> Vm::evalBinUnpack(TypeId targetTy, keel::ArrayRef<Value> args,
                                       keel::ArrayRef<keel::String> argNames, keel::u32 /*nRequested*/)
{
    if (args.empty()) throw Error("bin.unpack requires a u8 byte buffer argument", 0, 0, "", "", "nk:missing_arg");
    if (!prog_) throw Error("No active .nk program for bin.unpack", 0, 0, "", "", "nk:internal");
    keel::i64 offset1 = 1;
    BinEndian endian = BinEndian::Little;
    BinAlign alignMode = BinAlign::Packed;
    keel::usize pos = 0u;
    for (keel::usize i = 0u; i < args.size(); ++i) {
        const keel::StringRef nm = (i < argNames.size()) ? argNames[i].as_ref() : keel::StringRef{};
        if (nm == "offset") offset1 = requireI64Index(args[i], "bin.unpack");
        else if (nm == "endian") endian = parseEndianArg(args[i]);
        else if (nm == "align") alignMode = parseAlignArg(args[i]);
        else if (nm.empty()) {
            if (pos == 1u) offset1 = requireI64Index(args[i], "bin.unpack");
            else if (pos == 2u) endian = parseEndianArg(args[i]);
            else if (pos == 3u) alignMode = parseAlignArg(args[i]);
            ++pos;
        }
    }
    if (offset1 < 1) throw Error("bin.unpack offset must be >= 1", 0, 0, "", "", "nk:index_out_of_bounds");
    const Value &src = args[0];
    if (src.type() != ValueType::UINT8 && src.numel() > 0u)
        throw Error("bin.unpack expects a u8 byte matrix", 0, 0, "", "", "nk:type_mismatch");
    const keel::usize total = src.numel();
    const keel::usize start0 = keel::as<keel::usize>(offset1 - 1);
    const PodLayout lay = computePodLayout(prog_->types, targetTy, alignMode);
    if (start0 > total || lay.size > (total - start0))
        throw Error("Unexpected end of buffer in bin.unpack", 0, 0, "", "", "nk:bin_eof");
    keel::Array<keel::u8> rawFallback;
    const keel::u8 *bufPtr = nullptr;
    if (lay.size > 0u) {
        if (src.type() == ValueType::UINT8 && src.rawData() != nullptr) {
            bufPtr = src.data<keel::u8>() + start0;
        } else {
            rawFallback.reserve(lay.size);
            for (keel::usize i = 0u; i < lay.size; ++i)
                rawFallback.push_back(keel::as<keel::u8>(readU64(getElem(src, start0 + i))));
            bufPtr = rawFallback.data();
        }
    }
    keel::usize cursor = 0u;
    Value decoded = unpackValue(prog_->types, bufPtr, lay.size, cursor, targetTy, endian, alignMode);
    keel::Array<Value> outs;
    outs.push_back(keel::move(decoded));
    outs.push_back(Value::intScalar<keel::i64>(offset1 + keel::as<keel::i64>(cursor)));
    return outs;
}

} // namespace numkit::nk_lang
