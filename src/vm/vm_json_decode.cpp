// src/vm/vm_json_decode.cpp
// Typed JSON decoder for .nk `use("json")` (`json.decode<T>`).
#include "vm/vm.hpp"
#include "vm/vm_json.hpp"

#include <keel/array.h>
#include <keel/format.h>
#include <keel/math.h>
#include <keel/string.h>
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

namespace {

using json_detail::JsonDoc;
using json_detail::JsonKind;
using json_detail::JsonNode;

keel::f64 nodeToF64(const JsonNode &n)
{
    if (n.kind == JsonKind::Float) return n.f;
    if (n.kind == JsonKind::Int) return keel::as<keel::f64>(n.i);
    if (n.kind == JsonKind::UInt) return keel::as<keel::f64>(n.u);
    if (n.kind == JsonKind::Str) {
        if (n.s == "NaN") return keel::kNaN;
        if (n.s == "Infinity") return keel::kInf;
        if (n.s == "-Infinity") return -keel::kInf;
    }
    throw Error("Expected JSON number", 0, 0, "", "", "nk:json_type_mismatch");
}

keel::i64 nodeToSigned(const JsonNode &n, keel::i64 lo, keel::i64 hi)
{
    keel::i64 val = 0;
    if (n.kind == JsonKind::Int) val = n.i;
    else if (n.kind == JsonKind::UInt && n.u <= 0x7FFFFFFFFFFFFFFFULL) val = keel::as<keel::i64>(n.u);
    else if (n.kind == JsonKind::Float && keel::is_finite(n.f) && keel::floor(n.f) == n.f) val = keel::as<keel::i64>(n.f);
    else throw Error("Expected exact JSON integer", 0, 0, "", "", "nk:json_type_mismatch");
    if (val < lo || val > hi)
        throw Error("JSON integer out of range for target type", 0, 0, "", "", "nk:json_out_of_range");
    return val;
}

keel::u64 nodeToUnsigned(const JsonNode &n, keel::u64 hi)
{
    keel::u64 val = 0ULL;
    if (n.kind == JsonKind::UInt) val = n.u;
    else if (n.kind == JsonKind::Int && n.i >= 0) val = keel::as<keel::u64>(n.i);
    else if (n.kind == JsonKind::Float && keel::is_finite(n.f) && n.f >= 0.0 && keel::floor(n.f) == n.f) val = keel::as<keel::u64>(n.f);
    else throw Error("Expected non-negative JSON integer", 0, 0, "", "", "nk:json_type_mismatch");
    if (val > hi)
        throw Error("JSON unsigned integer out of range for target type", 0, 0, "", "", "nk:json_out_of_range");
    return val;
}

ValueType scalarVtForJson(TypeId id) noexcept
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
    case kTypeF64:  return ValueType::DOUBLE;
    case kTypeC32:  return ValueType::COMPLEX_SINGLE;
    case kTypeC64:  return ValueType::COMPLEX;
    case kTypeStr:  return ValueType::STRING;
    default:          return ValueType::DOUBLE;
    }
}

bool isDenseMatElem(const TypePool &types, TypeId el) noexcept
{
    return types.isNumeric(el) || el == kTypeBool;
}

Value decodeJsonToType(Vm &vm, const CompiledProgram &prog, const JsonDoc &doc, const JsonNode &n, TypeId targetTy)
{
    if (targetTy == kTypeInvalid || targetTy == kTypeAny) {
        switch (n.kind) {
        case JsonKind::Null: return Value::none();
        case JsonKind::Bool: return Value::logicalScalar(n.b);
        case JsonKind::Int: return Value::intScalar(n.i);
        case JsonKind::UInt: return Value::intScalar(n.u);
        case JsonKind::Float: return Value::scalar(n.f);
        case JsonKind::Str: return makeStr(n.s.as_ref());
        case JsonKind::Array: {
            keel::Array<Value> items;
            items.reserve(n.arr.size());
            for (const keel::u32 elId : n.arr) items.push_back(decodeJsonToType(vm, prog, doc, doc.get(elId), kTypeAny));
            return makeList(kTypeAny, keel::move(items));
        }
        case JsonKind::Object: {
            Value d = makeDict(kTypeStr, kTypeAny);
            auto *dp = static_cast<DictPayload *>(tryPayloadMut(d));
            for (const auto &kv : n.obj) dp->set(makeStr(kv.first.as_ref()), decodeJsonToType(vm, prog, doc, doc.get(kv.second), kTypeAny));
            return d;
        }
        }
    }

    const SemType &t = prog.types.get(targetTy);
    if (t.kind == SemTypeKind::Opt) {
        if (n.kind == JsonKind::Null) return Value::none();
        return decodeJsonToType(vm, prog, doc, n, t.elemType);
    }
    if (t.kind == SemTypeKind::Bool) {
        if (n.kind != JsonKind::Bool) throw Error("Expected JSON boolean", 0, 0, "", "", "nk:json_type_mismatch");
        return Value::logicalScalar(n.b);
    }
    if (t.kind == SemTypeKind::Str) {
        if (n.kind != JsonKind::Str) throw Error("Expected JSON string", 0, 0, "", "", "nk:json_type_mismatch");
        return makeStr(n.s.as_ref());
    }
    if (t.kind == SemTypeKind::I8)  return Value::intScalar(keel::as<keel::i8>(nodeToSigned(n, -128, 127)));
    if (t.kind == SemTypeKind::I16) return Value::intScalar(keel::as<keel::i16>(nodeToSigned(n, -32768, 32767)));
    if (t.kind == SemTypeKind::I32) return Value::intScalar(keel::as<keel::i32>(nodeToSigned(n, -2147483648LL, 2147483647LL)));
    if (t.kind == SemTypeKind::I64) return Value::intScalar(nodeToSigned(n, keel::Limits<keel::i64>::kMin, keel::Limits<keel::i64>::kMax));
    if (t.kind == SemTypeKind::U8)  return Value::intScalar(keel::as<keel::u8>(nodeToUnsigned(n, 255ULL)));
    if (t.kind == SemTypeKind::U16) return Value::intScalar(keel::as<keel::u16>(nodeToUnsigned(n, 65535ULL)));
    if (t.kind == SemTypeKind::U32) return Value::intScalar(keel::as<keel::u32>(nodeToUnsigned(n, 4294967295ULL)));
    if (t.kind == SemTypeKind::U64) return Value::intScalar(nodeToUnsigned(n, keel::Limits<keel::u64>::kMax));
    if (t.kind == SemTypeKind::F32) return Value::singleScalar(keel::as<keel::f32>(nodeToF64(n)));
    if (t.kind == SemTypeKind::F64) return Value::scalar(nodeToF64(n));
    if (t.kind == SemTypeKind::C32 || t.kind == SemTypeKind::C64) {
        keel::f64 re = 0.0, im = 0.0;
        if (n.kind == JsonKind::Object) {
            const JsonNode *rn = doc.find(n, "re");
            const JsonNode *in = doc.find(n, "im");
            if (!rn) throw Error("Complex JSON object missing 're' field", 0, 0, "", "", "nk:json_missing_field");
            re = nodeToF64(*rn);
            im = in ? nodeToF64(*in) : 0.0;
        } else {
            re = nodeToF64(n);
        }
        return (t.kind == SemTypeKind::C32)
            ? Value::complexSingleScalar(keel::as<keel::f32>(re), keel::as<keel::f32>(im))
            : Value::complexScalar(re, im);
    }
    if (t.kind == SemTypeKind::Enum) {
        if (n.kind != JsonKind::Str) throw Error("Expected JSON string for enum", 0, 0, "", "", "nk:json_type_mismatch");
        const auto &ei = prog.types.enumInfo(t.defIdx);
        for (const auto &v : ei.variants) {
            if (v.name.as_ref() == n.s.as_ref())
                return makeEnum(targetTy, ei.name.as_ref(), v.name.as_ref(), ei.underlyingIntType, v.signedVal, v.unsignedBits);
        }
        throw Error(keel::format("Invalid enum variant '{}' for '{}'", n.s, ei.name), 0, 0, "", "", "nk:json_invalid_enum");
    }
    if (t.kind == SemTypeKind::List) {
        if (n.kind != JsonKind::Array) throw Error("Expected JSON array for list", 0, 0, "", "", "nk:json_type_mismatch");
        keel::Array<Value> items;
        items.reserve(n.arr.size());
        for (const keel::u32 elId : n.arr) items.push_back(decodeJsonToType(vm, prog, doc, doc.get(elId), t.elemType));
        return makeList(t.elemType, keel::move(items));
    }
    if (t.kind == SemTypeKind::Dict) {
        if (n.kind != JsonKind::Object) throw Error("Expected JSON object for dict", 0, 0, "", "", "nk:json_type_mismatch");
        Value d = makeDict(t.elemType, t.valType);
        auto *dp = static_cast<DictPayload *>(tryPayloadMut(d));
        for (const auto &kv : n.obj) dp->set(makeStr(kv.first.as_ref()), decodeJsonToType(vm, prog, doc, doc.get(kv.second), t.valType));
        return d;
    }
    if (t.kind == SemTypeKind::Mat) {
        const TypeId elTy = t.elemType;
        keel::SmallArray<keel::usize, 4> shape;
        const JsonNode *dataArr = nullptr;
        const JsonNode *imagArr = nullptr;
        if (n.kind == JsonKind::Object) {
            const JsonNode *dimsNode = doc.find(n, "dims");
            dataArr = doc.find(n, "data");
            imagArr = doc.find(n, "imag");
            if (!dimsNode || dimsNode->kind != JsonKind::Array || !dataArr || dataArr->kind != JsonKind::Array)
                throw Error("Matrix JSON object must have 'dims' and 'data' arrays", 0, 0, "", "", "nk:json_type_mismatch");
            keel::usize prod = 1u;
            for (const keel::u32 dnId : dimsNode->arr) {
                const keel::i64 dv = nodeToSigned(doc.get(dnId), 0, 1000000000LL);
                shape.push_back(keel::as<keel::usize>(dv));
                prod *= keel::as<keel::usize>(dv);
            }
            if (shape.size() < 2u || prod != dataArr->arr.size())
                throw Error("Matrix JSON 'dims' product does not match 'data' length", 0, 0, "", "", "nk:shape_mismatch");
            if (imagArr && (imagArr->kind != JsonKind::Array || imagArr->arr.size() != dataArr->arr.size()))
                throw Error("Matrix JSON 'imag' length mismatch", 0, 0, "", "", "nk:shape_mismatch");
        } else if (n.kind == JsonKind::Array) {
            dataArr = &n;
            const keel::usize len = n.arr.size();
            if (t.dims.size() == 2u) {
                const auto &d0 = t.dims[0];
                const auto &d1 = t.dims[1];
                if (d1.kind == ShapeDimKind::Fixed && d1.fixedVal == 1) {
                    shape.push_back(len); shape.push_back(1u);
                } else if (d0.kind == ShapeDimKind::Fixed && d1.kind == ShapeDimKind::Fixed
                           && keel::as<keel::usize>(d0.fixedVal * d1.fixedVal) == len) {
                    shape.push_back(keel::as<keel::usize>(d0.fixedVal));
                    shape.push_back(keel::as<keel::usize>(d1.fixedVal));
                } else {
                    shape.push_back(1u); shape.push_back(len);
                }
            } else {
                shape.push_back(1u); shape.push_back(len);
            }
        } else {
            throw Error("Expected JSON array or dims/data object for matrix", 0, 0, "", "", "nk:json_type_mismatch");
        }
        if (!t.dims.empty()) {
            if (t.dims.size() != shape.size())
                throw Error("Decoded matrix rank does not match target type", 0, 0, "", "", "nk:shape_mismatch");
            for (keel::usize k = 0u; k < t.dims.size(); ++k) {
                if (t.dims[k].kind == ShapeDimKind::Fixed && keel::as<keel::usize>(t.dims[k].fixedVal) != shape[k])
                    throw Error("Decoded matrix shape does not match fixed axis", 0, 0, "", "", "nk:shape_mismatch");
            }
        }
        const keel::u8 rank = keel::as<keel::u8>(shape.size());
        if (isDenseMatElem(prog.types, elTy)) {
            const ValueType vt = scalarVtForJson(elTy);
            Dims d = makeDims(shape.as_ref());
            Value m = Value::rankedMatrixUninit(d, vt, rank);
            for (keel::usize i = 0u; i < dataArr->arr.size(); ++i) {
                if (imagArr && (elTy == kTypeC64 || elTy == kTypeC32)) {
                    const keel::f64 re = nodeToF64(doc.get(dataArr->arr[i]));
                    const keel::f64 im = nodeToF64(doc.get(imagArr->arr[i]));
                    setElem(m, i, elTy == kTypeC32
                        ? Value::complexSingleScalar(keel::as<keel::f32>(re), keel::as<keel::f32>(im))
                        : Value::complexScalar(re, im));
                } else {
                    setElem(m, i, decodeJsonToType(vm, prog, doc, doc.get(dataArr->arr[i]), elTy));
                }
            }
            return m;
        }
        keel::Array<Value> elems;
        elems.reserve(dataArr->arr.size());
        for (const keel::u32 elId : dataArr->arr) elems.push_back(decodeJsonToType(vm, prog, doc, doc.get(elId), elTy));
        return makeBoxedMat(elTy, prog.types.format(elTy).as_ref(), shape.as_ref(), rank, keel::move(elems));
    }
    if (t.kind == SemTypeKind::Struct) {
        if (n.kind != JsonKind::Object) throw Error("Expected JSON object for struct", 0, 0, "", "", "nk:json_type_mismatch");
        const auto &si = prog.types.structInfo(t.defIdx);
        auto fnames = keel::make_arc<keel::Array<keel::String>>();
        keel::Array<Value> fvals;
        fnames->reserve(si.fields.size());
        fvals.reserve(si.fields.size());
        for (keel::usize fi = 0u; fi < si.fields.size(); ++fi) {
            const auto &f = si.fields[fi];
            fnames->push_back(f.name.clone());
            if (const JsonNode *fn = doc.find(n, f.name.as_ref())) {
                fvals.push_back(decodeJsonToType(vm, prog, doc, *fn, f.type));
            } else if (f.hasDefault) {
                const keel::u64 fkey = (keel::as<keel::u64>(targetTy) << 32) | keel::as<keel::u64>(fi);
                const keel::u32 *defCid = prog.structFieldDefaultChunks.get(fkey);
                if (defCid) {
                    auto defOut = vm.invokeChunkSync(prog, *defCid, {}, 1u);
                    fvals.push_back(defOut.empty() ? Value::none() : defOut[0]);
                } else {
                    fvals.push_back(Value::none());
                }
            } else {
                throw Error(keel::format("Missing required JSON field '{}' for struct '{}'", f.name, si.name),
                            0, 0, "", "", "nk:json_missing_field");
            }
        }
        return makeStruct(targetTy, si.name.as_ref(), keel::move(fnames), keel::move(fvals));
    }
    throw Error("Target type is not JSON-serializable", 0, 0, "", "", "nk:json_not_serializable");
}

} // namespace

Value Vm::evalJsonDecode(TypeId targetTy, keel::ArrayRef<Value> args)
{
    if (args.empty()) throw Error("json.decode requires a JSON string argument", 0, 0, "", "", "nk:missing_arg");
    if (!prog_) throw Error("No active .nk program for json.decode", 0, 0, "", "", "nk:internal");
    const keel::String text = args[0].toString();
    const JsonDoc doc = json_detail::parseJsonDom(text.as_ref());
    return decodeJsonToType(*this, *prog_, doc, doc.get(doc.root), targetTy);
}

} // namespace numkit::nk_lang
