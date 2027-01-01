#include "frontend/resolver_internal.hpp"

#include <keel/format.h>
#include <keel/math.h>

namespace numkit::nk_lang {
namespace {

bool dimsEqual(keel::ArrayRef<ShapeDim> a, keel::ArrayRef<ShapeDim> b) noexcept
{
    if (a.size() != b.size()) return false;
    for (keel::usize i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

bool typesStructurallyEqual(const SemType &a, const SemType &b) noexcept
{
    if (a.kind != b.kind) return false;
    if (a.elemType != b.elemType || a.valType != b.valType) return false;
    if (a.isDynamicFn != b.isDynamicFn || a.isDynamicRef != b.isDynamicRef) return false;
    if (a.moduleId != b.moduleId || a.defIdx != b.defIdx) return false;
    if (a.paramIdx != b.paramIdx || a.isDimParam != b.isDimParam) return false;
    if (a.handleTag.as_ref() != b.handleTag.as_ref()) return false;
    if (!dimsEqual(a.dims.as_ref(), b.dims.as_ref())) return false;
    if (a.typeArgs.size() != b.typeArgs.size()) return false;
    for (keel::usize i = 0; i < a.typeArgs.size(); ++i) {
        if (a.typeArgs[i] != b.typeArgs[i]) return false;
    }
    if (a.fnParams.size() != b.fnParams.size()) return false;
    for (keel::usize i = 0; i < a.fnParams.size(); ++i) {
        if (a.fnParams[i].type != b.fnParams[i].type
            || a.fnParams[i].hasDefault != b.fnParams[i].hasDefault
            || a.fnParams[i].name.as_ref() != b.fnParams[i].name.as_ref())
            return false;
    }
    if (a.returnTypes.size() != b.returnTypes.size()) return false;
    for (keel::usize i = 0; i < a.returnTypes.size(); ++i) {
        if (a.returnTypes[i] != b.returnTypes[i]) return false;
    }
    return true;
}

keel::u64 hashDim(keel::u64 h, const ShapeDim &d) noexcept
{
    h = keel::hash_combine(h, keel::as<keel::u64>(d.kind));
    h = keel::hash_combine(h, keel::as<keel::u64>(d.fixedVal));
    return keel::hash_combine(h, keel::as<keel::u64>(d.paramIdx));
}

[[maybe_unused]] bool isFiniteF32(keel::f64 v) noexcept
{
    if (!keel::is_finite(v)) return false;
    const keel::f32 fv = keel::as<keel::f32>(v);
    return keel::is_finite(keel::as<keel::f64>(fv));
}

} // namespace

TypePool::TypePool()
{
    const SemTypeKind fixed[] = {
        SemTypeKind::Invalid, SemTypeKind::Void, SemTypeKind::Never,
        SemTypeKind::Any, SemTypeKind::NoneType, SemTypeKind::Bool, SemTypeKind::Str,
        SemTypeKind::I8, SemTypeKind::I16, SemTypeKind::I32, SemTypeKind::I64,
        SemTypeKind::U8, SemTypeKind::U16, SemTypeKind::U32, SemTypeKind::U64,
        SemTypeKind::F32, SemTypeKind::F64, SemTypeKind::C32, SemTypeKind::C64,
        SemTypeKind::ErrorStruct,
    };
    types_.reserve(64u);
    for (SemTypeKind k : fixed) {
        SemType t;
        t.kind = k;
        types_.push_back(keel::move(t));
    }
}

TypeId TypePool::intern(SemType &&ty, keel::u64 h)
{
    if (auto *bucket = internBuckets_.get(h)) {
        for (TypeId id : *bucket) {
            if (typesStructurallyEqual(types_[id], ty))
                return id;
        }
        const TypeId id = keel::as<TypeId>(types_.size());
        types_.push_back(keel::move(ty));
        bucket->push_back(id);
        return id;
    }
    const TypeId id = keel::as<TypeId>(types_.size());
    types_.push_back(keel::move(ty));
    keel::SmallArray<TypeId, 2> bucket;
    bucket.push_back(id);
    internBuckets_.put(h, keel::move(bucket));
    return id;
}

TypeId TypePool::makeMat(TypeId elem, keel::ArrayRef<ShapeDim> dims)
{
    SemType t;
    t.kind = SemTypeKind::Mat;
    t.elemType = elem;
    keel::u64 h = keel::hash_combine(keel::as<keel::u64>(t.kind), elem);
    for (const auto &d : dims) {
        t.dims.push_back(d);
        h = hashDim(h, d);
    }
    return intern(keel::move(t), h);
}

TypeId TypePool::makeList(TypeId elem)
{
    SemType t; t.kind = SemTypeKind::List; t.elemType = elem;
    return intern(keel::move(t), keel::hash_combine(keel::as<keel::u64>(SemTypeKind::List), elem));
}

TypeId TypePool::makeDict(TypeId key, TypeId val)
{
    SemType t; t.kind = SemTypeKind::Dict; t.elemType = key; t.valType = val;
    keel::u64 h = keel::hash_combine(keel::as<keel::u64>(SemTypeKind::Dict), key);
    return intern(keel::move(t), keel::hash_combine(h, val));
}

TypeId TypePool::makeRange(TypeId elem)
{
    SemType t; t.kind = SemTypeKind::Range; t.elemType = elem;
    return intern(keel::move(t), keel::hash_combine(keel::as<keel::u64>(SemTypeKind::Range), elem));
}

TypeId TypePool::makeIter(TypeId elem)
{
    SemType t; t.kind = SemTypeKind::Iter; t.elemType = elem;
    return intern(keel::move(t), keel::hash_combine(keel::as<keel::u64>(SemTypeKind::Iter), elem));
}

TypeId TypePool::makeOpt(TypeId inner)
{
    SemType t; t.kind = SemTypeKind::Opt; t.elemType = inner;
    return intern(keel::move(t), keel::hash_combine(keel::as<keel::u64>(SemTypeKind::Opt), inner));
}

TypeId TypePool::makeRef(TypeId inner, bool isDynamic)
{
    SemType t; t.kind = SemTypeKind::Ref; t.elemType = inner; t.isDynamicRef = isDynamic;
    keel::u64 h = keel::hash_combine(keel::as<keel::u64>(SemTypeKind::Ref), inner);
    return intern(keel::move(t), keel::hash_combine(h, isDynamic ? 1ULL : 0ULL));
}

TypeId TypePool::makeBox(TypeId inner)
{
    SemType t; t.kind = SemTypeKind::Box; t.elemType = inner;
    return intern(keel::move(t), keel::hash_combine(keel::as<keel::u64>(SemTypeKind::Box), inner));
}

TypeId TypePool::makeFn(keel::ArrayRef<SemFnParam> params,
                            keel::ArrayRef<TypeId> rets, bool isDynamic)
{
    SemType t;
    t.kind = SemTypeKind::Fn;
    t.isDynamicFn = isDynamic;
    keel::u64 h = keel::hash_combine(keel::as<keel::u64>(SemTypeKind::Fn), isDynamic ? 1ULL : 0ULL);
    for (const auto &p : params) {
        SemFnParam cp;
        cp.name = p.name.clone();
        cp.type = p.type;
        cp.hasDefault = p.hasDefault;
        h = keel::hash_combine(h, cp.type);
        h = keel::hash_combine(h, cp.hasDefault ? 1ULL : 0ULL);
        h = keel::hash_combine(h, keel::fnv1a64_bytes(cp.name.data(), cp.name.size()));
        t.fnParams.push_back(keel::move(cp));
    }
    for (TypeId r : rets) {
        t.returnTypes.push_back(r);
        h = keel::hash_combine(h, r);
    }
    return intern(keel::move(t), h);
}

TypeId TypePool::makeModuleNs(ModuleId modId)
{
    SemType t; t.kind = SemTypeKind::ModuleNs; t.moduleId = modId;
    return intern(keel::move(t), keel::hash_combine(keel::as<keel::u64>(SemTypeKind::ModuleNs), modId));
}

TypeId TypePool::makeTypeParam(keel::u32 paramIdx, bool isDim)
{
    SemType t; t.kind = SemTypeKind::TypeParam; t.paramIdx = paramIdx; t.isDimParam = isDim;
    keel::u64 h = keel::hash_combine(keel::as<keel::u64>(SemTypeKind::TypeParam), paramIdx);
    return intern(keel::move(t), keel::hash_combine(h, isDim ? 1ULL : 0ULL));
}

TypeId TypePool::makeExtHandle(keel::StringRef tag, keel::ArrayRef<TypeId> args)
{
    SemType t;
    t.kind = SemTypeKind::ExtHandle;
    t.handleTag = keel::String::from(tag);
    keel::u64 h = keel::hash_combine(keel::as<keel::u64>(SemTypeKind::ExtHandle),
                                     keel::fnv1a64_bytes(tag.data(), tag.size()));
    for (TypeId a : args) {
        t.typeArgs.push_back(a);
        h = keel::hash_combine(h, a);
    }
    return intern(keel::move(t), h);
}

TypeId TypePool::registerStruct(SemStructInfo &&info)
{
    const keel::u32 idx = keel::as<keel::u32>(structs_.size());
    SemType t;
    t.kind = SemTypeKind::Struct;
    t.moduleId = info.moduleId;
    t.defIdx = idx;
    for (TypeId a : info.typeArgs) t.typeArgs.push_back(a);
    structs_.push_back(keel::move(info));
    const TypeId id = keel::as<TypeId>(types_.size());
    types_.push_back(keel::move(t));
    return id;
}

TypeId TypePool::registerEnum(SemEnumInfo &&info)
{
    const keel::u32 idx = keel::as<keel::u32>(enums_.size());
    SemType t;
    t.kind = SemTypeKind::Enum;
    t.moduleId = info.moduleId;
    t.defIdx = idx;
    enums_.push_back(keel::move(info));
    const TypeId id = keel::as<TypeId>(types_.size());
    types_.push_back(keel::move(t));
    return id;
}

TypeId TypePool::lookupStruct(ModuleId modId, keel::StringRef name,
                                  keel::ArrayRef<TypeId> typeArgs,
                                  keel::ArrayRef<ShapeDim> dimArgs) const noexcept
{
    const bool wantInst = !typeArgs.empty() || !dimArgs.empty();
    for (keel::usize i = 0; i < structs_.size(); ++i) {
        const auto &s = structs_[i];
        if (s.moduleId != modId || s.name.as_ref() != name)
            continue;
        if (wantInst && s.isGenericTemplate)
            continue;
        if (s.typeArgs.size() != typeArgs.size() || s.dimArgs.size() != dimArgs.size())
            continue;
        bool eq = true;
        for (keel::usize j = 0; j < typeArgs.size(); ++j) {
            if (s.typeArgs[j] != typeArgs[j]) { eq = false; break; }
        }
        if (!eq) continue;
        for (keel::usize j = 0; j < dimArgs.size(); ++j) {
            if (s.dimArgs[j] != dimArgs[j]) { eq = false; break; }
        }
        if (!eq) continue;
        for (keel::usize ti = 0; ti < types_.size(); ++ti) {
            if (types_[ti].kind == SemTypeKind::Struct && types_[ti].defIdx == keel::as<keel::u32>(i))
                return keel::as<TypeId>(ti);
        }
    }
    return kTypeInvalid;
}

const SemType &TypePool::get(TypeId id) const noexcept
{
    if (id < types_.size()) return types_[id];
    return types_[kTypeInvalid];
}

keel::String TypePool::format(TypeId id) const
{
    const SemType &t = get(id);
    switch (t.kind) {
    case SemTypeKind::Invalid: return keel::String::from("<error>");
    case SemTypeKind::Void: return keel::String::from("void");
    case SemTypeKind::Never: return keel::String::from("never");
    case SemTypeKind::Any: return keel::String::from("any");
    case SemTypeKind::NoneType: return keel::String::from("none");
    case SemTypeKind::Bool: return keel::String::from("bool");
    case SemTypeKind::Str: return keel::String::from("str");
    case SemTypeKind::I8: return keel::String::from("i8");
    case SemTypeKind::I16: return keel::String::from("i16");
    case SemTypeKind::I32: return keel::String::from("i32");
    case SemTypeKind::I64: return keel::String::from("i64");
    case SemTypeKind::U8: return keel::String::from("u8");
    case SemTypeKind::U16: return keel::String::from("u16");
    case SemTypeKind::U32: return keel::String::from("u32");
    case SemTypeKind::U64: return keel::String::from("u64");
    case SemTypeKind::F32: return keel::String::from("f32");
    case SemTypeKind::F64: return keel::String::from("f64");
    case SemTypeKind::C32: return keel::String::from("c32");
    case SemTypeKind::C64: return keel::String::from("c64");
    case SemTypeKind::ErrorStruct: return keel::String::from("Error");
    case SemTypeKind::Mat: {
        keel::String s = keel::String::from("mat<");
        s.append(format(t.elemType).as_ref());
        for (const auto &d : t.dims) {
            s.append(", ");
            if (d.kind == ShapeDimKind::Dynamic) s.append("_");
            else if (d.kind == ShapeDimKind::Fixed) s.append(keel::format("{}", d.fixedVal).as_ref());
            else s.append(keel::format("N{}", d.paramIdx).as_ref());
        }
        s.append(">");
        return s;
    }
    case SemTypeKind::List: return keel::format("list<{}>", format(t.elemType));
    case SemTypeKind::Dict: return keel::format("dict<{}, {}>", format(t.elemType), format(t.valType));
    case SemTypeKind::Range: return keel::format("range<{}>", format(t.elemType));
    case SemTypeKind::Iter: return keel::format("iter<{}>", format(t.elemType));
    case SemTypeKind::Opt: return keel::format("opt<{}>", format(t.elemType));
    case SemTypeKind::Ref: return t.isDynamicRef ? keel::String::from("ref") : keel::format("ref<{}>", format(t.elemType));
    case SemTypeKind::Box: return keel::format("box<{}>", format(t.elemType));
    case SemTypeKind::Fn: {
        if (t.isDynamicFn) return keel::String::from("fn");
        keel::String s = keel::String::from("fn(");
        for (keel::usize i = 0; i < t.fnParams.size(); ++i) {
            if (i > 0u) s.append(", ");
            if (!t.fnParams[i].name.empty()) { s.append(t.fnParams[i].name.as_ref()); s.append(": "); }
            s.append(format(t.fnParams[i].type).as_ref());
        }
        s.append(")");
        if (t.returnTypes.size() == 1u && t.returnTypes[0] != kTypeVoid) {
            s.append(" "); s.append(format(t.returnTypes[0]).as_ref());
        } else if (t.returnTypes.size() > 1u) {
            s.append(" (");
            for (keel::usize i = 0; i < t.returnTypes.size(); ++i) {
                if (i > 0u) s.append(", ");
                s.append(format(t.returnTypes[i]).as_ref());
            }
            s.append(")");
        }
        return s;
    }
    case SemTypeKind::Struct: {
        const auto &si = structs_[t.defIdx];
        if (si.typeArgs.empty() && si.dimArgs.empty()) return si.name.clone();
        keel::String s = si.name.clone();
        s.append("<");
        bool first = true;
        for (TypeId a : si.typeArgs) {
            if (!first) s.append(", ");
            first = false;
            s.append(format(a).as_ref());
        }
        for (const auto &d : si.dimArgs) {
            if (!first) s.append(", ");
            first = false;
            if (d.kind == ShapeDimKind::Fixed) s.append(keel::format("{}", d.fixedVal).as_ref());
            else if (d.kind == ShapeDimKind::Dynamic) s.append("_");
            else s.append(keel::format("N{}", d.paramIdx).as_ref());
        }
        s.append(">");
        return s;
    }
    case SemTypeKind::Enum: return enums_[t.defIdx].name.clone();
    case SemTypeKind::ModuleNs: return keel::String::from("<module>");
    case SemTypeKind::TypeParam: return keel::format("T{}", t.paramIdx);
    case SemTypeKind::ExtHandle: {
        if (t.typeArgs.empty()) return t.handleTag.clone();
        keel::String s = t.handleTag.clone();
        s.append("<");
        for (keel::usize i = 0; i < t.typeArgs.size(); ++i) {
            if (i > 0u) s.append(", ");
            s.append(format(t.typeArgs[i]).as_ref());
        }
        s.append(">");
        return s;
    }
    }
    return keel::String::from("<unknown>");
}

bool TypePool::isSignedInt(TypeId id) const noexcept
{
    const auto k = get(id).kind;
    return k == SemTypeKind::I8 || k == SemTypeKind::I16 || k == SemTypeKind::I32 || k == SemTypeKind::I64;
}
bool TypePool::isUnsignedInt(TypeId id) const noexcept
{
    const auto k = get(id).kind;
    return k == SemTypeKind::U8 || k == SemTypeKind::U16 || k == SemTypeKind::U32 || k == SemTypeKind::U64;
}
bool TypePool::isInt(TypeId id) const noexcept { return isSignedInt(id) || isUnsignedInt(id); }
bool TypePool::isFloat(TypeId id) const noexcept
{
    const auto k = get(id).kind;
    return k == SemTypeKind::F32 || k == SemTypeKind::F64;
}
bool TypePool::isComplex(TypeId id) const noexcept
{
    const auto k = get(id).kind;
    return k == SemTypeKind::C32 || k == SemTypeKind::C64;
}
bool TypePool::isNumeric(TypeId id) const noexcept { return isInt(id) || isFloat(id) || isComplex(id); }
bool TypePool::isScalar(TypeId id) const noexcept
{
    const auto k = get(id).kind;
    return isNumeric(id) || k == SemTypeKind::Bool || k == SemTypeKind::Str || k == SemTypeKind::Enum;
}

keel::u32 TypePool::byteWidthOfScalar(TypeId id) const noexcept
{
    switch (get(id).kind) {
    case SemTypeKind::I8: case SemTypeKind::U8: case SemTypeKind::Bool: return 1u;
    case SemTypeKind::I16: case SemTypeKind::U16: return 2u;
    case SemTypeKind::I32: case SemTypeKind::U32: case SemTypeKind::F32: return 4u;
    case SemTypeKind::I64: case SemTypeKind::U64: case SemTypeKind::F64: case SemTypeKind::C32: return 8u;
    case SemTypeKind::C64: return 16u;
    case SemTypeKind::Enum: return byteWidthOfScalar(enums_[get(id).defIdx].underlyingIntType);
    default: return 0u;
    }
}

bool TypePool::isHashableKey(TypeId id) const noexcept
{
    const auto &t = get(id);
    if (isInt(id) || t.kind == SemTypeKind::Bool || t.kind == SemTypeKind::Str || t.kind == SemTypeKind::Enum)
        return true;
    if (t.kind == SemTypeKind::Struct) {
        const auto &si = structs_[t.defIdx];
        for (const auto &f : si.fields) {
            if (!isHashableKey(f.type)) return false;
        }
        return true;
    }
    return false;
}

bool TypePool::isSendable(TypeId id) const noexcept
{
    const auto &t = get(id);
    switch (t.kind) {
    case SemTypeKind::Bool: case SemTypeKind::Str: case SemTypeKind::Enum:
    case SemTypeKind::Void: case SemTypeKind::Never: case SemTypeKind::NoneType:
    case SemTypeKind::ErrorStruct:
        return true;
    case SemTypeKind::I8: case SemTypeKind::I16: case SemTypeKind::I32: case SemTypeKind::I64:
    case SemTypeKind::U8: case SemTypeKind::U16: case SemTypeKind::U32: case SemTypeKind::U64:
    case SemTypeKind::F32: case SemTypeKind::F64: case SemTypeKind::C32: case SemTypeKind::C64:
        return true;
    case SemTypeKind::Mat: case SemTypeKind::List: case SemTypeKind::Opt: case SemTypeKind::Range:
        return isSendable(t.elemType);
    case SemTypeKind::Dict:
        return isSendable(t.elemType) && isSendable(t.valType);
    case SemTypeKind::Struct:
        for (const auto &f : structs_[t.defIdx].fields) {
            if (!isSendable(f.type)) return false;
        }
        return true;
    case SemTypeKind::ExtHandle:
        if (t.handleTag.as_ref() == "task.Channel" || t.handleTag.as_ref() == "task.Mutex") {
            for (TypeId a : t.typeArgs) {
                if (!isSendable(a)) return false;
            }
            return true;
        }
        return false;
    default:
        return false; // Ref, Box, Iter, Fn, Any, ModuleNs, UI/FFI handles
    }
}

bool TypePool::isJsonSerializable(TypeId id) const noexcept
{
    const auto &t = get(id);
    if (isNumeric(id) || t.kind == SemTypeKind::Bool || t.kind == SemTypeKind::Str
        || t.kind == SemTypeKind::Enum || t.kind == SemTypeKind::NoneType
        || t.kind == SemTypeKind::Any || t.kind == SemTypeKind::ErrorStruct)
        return true;
    if (t.kind == SemTypeKind::Opt || t.kind == SemTypeKind::List || t.kind == SemTypeKind::Mat)
        return isJsonSerializable(t.elemType);
    if (t.kind == SemTypeKind::Dict)
        return t.elemType == kTypeStr && isJsonSerializable(t.valType);
    if (t.kind == SemTypeKind::Struct) {
        for (const auto &f : structs_[t.defIdx].fields) {
            if (!isJsonSerializable(f.type)) return false;
        }
        return true;
    }
    return false;
}

bool TypePool::isBinPod(TypeId id) const noexcept
{
    const auto &t = get(id);
    if (isNumeric(id) || t.kind == SemTypeKind::Bool || t.kind == SemTypeKind::Enum)
        return true;
    if (t.kind == SemTypeKind::Mat) {
        if (t.dims.empty() || !isBinPod(t.elemType)) return false;
        for (const auto &d : t.dims) {
            if (d.kind != ShapeDimKind::Fixed || d.fixedVal < 0) return false;
        }
        return true;
    }
    if (t.kind == SemTypeKind::Struct) {
        for (const auto &f : structs_[t.defIdx].fields) {
            if (!isBinPod(f.type)) return false;
        }
        return true;
    }
    return false;
}

bool TypePool::isCAbiCompatible(TypeId id) const noexcept
{
    const auto &t = get(id);
    if (isNumeric(id) || t.kind == SemTypeKind::Bool || t.kind == SemTypeKind::Enum
        || t.kind == SemTypeKind::Void)
        return true;
    if (t.kind == SemTypeKind::ExtHandle)
        return t.handleTag.as_ref() == "ffi.Ptr" || t.handleTag.as_ref() == "ffi.CPtr"
            || t.handleTag.as_ref() == "ffi.Callback";
    if (t.kind == SemTypeKind::Mat) {
        if (t.dims.empty() || !isCAbiCompatible(t.elemType)) return false;
        for (const auto &d : t.dims) {
            if (d.kind != ShapeDimKind::Fixed || d.fixedVal <= 0) return false;
        }
        return true;
    }
    if (t.kind == SemTypeKind::Struct) {
        for (const auto &f : structs_[t.defIdx].fields) {
            if (!isCAbiCompatible(f.type)) return false;
        }
        return true;
    }
    return false;
}

bool TypePool::supportsEquality(TypeId id) const noexcept
{
    bool hasRef = false, hasBox = false, hasFn = false;
    const auto &t = get(id);
    if (t.kind == SemTypeKind::Iter || t.kind == SemTypeKind::Fn || t.kind == SemTypeKind::Ref)
        return false;
    if (t.kind == SemTypeKind::Box) return true; // identity comparison
    keel::discard(containsRefOrBoxOrFn(id, hasRef, hasBox, hasFn));
    if (hasRef || hasFn) return false;
    if (t.kind == SemTypeKind::Struct) {
        for (const auto &f : structs_[t.defIdx].fields) {
            if (!supportsEquality(f.type)) return false;
        }
    }
    return true;
}

bool TypePool::containsRefOrBoxOrFn(TypeId id, bool &hasRef, bool &hasBox, bool &hasFn) const noexcept
{
    const auto &t = get(id);
    switch (t.kind) {
    case SemTypeKind::Ref: hasRef = true; return true;
    case SemTypeKind::Box: hasBox = true; return true;
    case SemTypeKind::Fn: hasFn = true; return true;
    case SemTypeKind::Mat: case SemTypeKind::List: case SemTypeKind::Opt: case SemTypeKind::Range:
    case SemTypeKind::Iter:
        return containsRefOrBoxOrFn(t.elemType, hasRef, hasBox, hasFn);
    case SemTypeKind::Dict: {
        const bool a = containsRefOrBoxOrFn(t.elemType, hasRef, hasBox, hasFn);
        const bool b = containsRefOrBoxOrFn(t.valType, hasRef, hasBox, hasFn);
        return a || b;
    }
    case SemTypeKind::Struct: {
        bool any = false;
        for (const auto &f : structs_[t.defIdx].fields) {
            if (containsRefOrBoxOrFn(f.type, hasRef, hasBox, hasFn)) any = true;
        }
        return any;
    }
    default:
        return false;
    }
}

} // namespace numkit::nk_lang
