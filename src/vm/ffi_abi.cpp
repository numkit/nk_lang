// src/vm/ffi_abi.cpp
// Cross-platform C-ABI layout calculation, call marshaller, and 64-slot callback dispatcher.
#include "vm/ffi_abi.hpp"
#include "vm/vm_ffi.hpp"

#include <keel/format.h>
#include <keel/sync.h>
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

namespace {

constexpr keel::usize kMaxCbSlots = 64u;

struct CbSlotEntry
{
    bool inUse = false;
    const TypePool *pool = nullptr;
    keel::Arc<FfiSignature> sig;
    keel::Arc<FfiCallbackInvoker> invoker;
};

keel::Mutex &cbMutex() noexcept
{
    static keel::Mutex m;
    return m;
}

CbSlotEntry (&cbSlots())[kMaxCbSlots]
{
    static CbSlotEntry s[kMaxCbSlots];
    return s;
}

keel::usize alignUp(keel::usize v, keel::usize a) noexcept
{
    return (a <= 1u) ? v : ((v + a - 1u) & ~(a - 1u));
}

FfiTypeDesc buildTypeDesc(const TypePool &pool, TypeId ty)
{
    FfiTypeDesc d;
    d.typeId = ty;
    const SemType &t = pool.get(ty);
    switch (t.kind) {
    case SemTypeKind::Void: d.kind = FfiArgKind::Void; d.size = 0u; d.align = 1u; return d;
    case SemTypeKind::Bool: d.kind = FfiArgKind::Bool; d.size = 1u; d.align = 1u; return d;
    case SemTypeKind::I8:   d.kind = FfiArgKind::I8;   d.size = 1u; d.align = 1u; return d;
    case SemTypeKind::U8:   d.kind = FfiArgKind::U8;   d.size = 1u; d.align = 1u; return d;
    case SemTypeKind::I16:  d.kind = FfiArgKind::I16;  d.size = 2u; d.align = 2u; return d;
    case SemTypeKind::U16:  d.kind = FfiArgKind::U16;  d.size = 2u; d.align = 2u; return d;
    case SemTypeKind::I32:  d.kind = FfiArgKind::I32;  d.size = 4u; d.align = 4u; return d;
    case SemTypeKind::U32:  d.kind = FfiArgKind::U32;  d.size = 4u; d.align = 4u; return d;
    case SemTypeKind::I64:  d.kind = FfiArgKind::I64;  d.size = 8u; d.align = 8u; return d;
    case SemTypeKind::U64:  d.kind = FfiArgKind::U64;  d.size = 8u; d.align = 8u; return d;
    case SemTypeKind::F32:  d.kind = FfiArgKind::F32;  d.size = 4u; d.align = 4u; return d;
    case SemTypeKind::F64:  d.kind = FfiArgKind::F64;  d.size = 8u; d.align = 8u; return d;
    case SemTypeKind::C32:  d.kind = FfiArgKind::C32;  d.size = 8u; d.align = 4u; return d;
    case SemTypeKind::C64:  d.kind = FfiArgKind::C64;  d.size = 16u; d.align = 8u; return d;
    case SemTypeKind::Enum: return buildTypeDesc(pool, pool.enumInfo(t.defIdx).underlyingIntType);
    case SemTypeKind::ExtHandle:
        if (t.handleTag.as_ref() == "ffi.Callback" && !t.typeArgs.empty()) {
            d.kind = FfiArgKind::Callback;
            d.size = sizeof(void *);
            d.align = alignof(void *);
            d.cbSig = buildFfiSignature(pool, t.typeArgs[0]);
            return d;
        }
        d.kind = FfiArgKind::Ptr;
        d.size = sizeof(void *);
        d.align = alignof(void *);
        return d;
    case SemTypeKind::Fn:
        d.kind = FfiArgKind::Callback;
        d.size = sizeof(void *);
        d.align = alignof(void *);
        d.cbSig = buildFfiSignature(pool, ty);
        return d;
    case SemTypeKind::Mat: {
        if (!pool.isCAbiCompatible(ty))
            throw Error(keel::format("Type '{}' is not C-ABI compatible", pool.format(ty)),
                        0, 0, "", "", "nk:not_c_abi");
        const FfiTypeDesc ed = buildTypeDesc(pool, t.elemType);
        keel::usize count = 1u;
        for (const auto &dm : t.dims) {
            d.matDims.push_back(keel::as<keel::usize>(dm.fixedVal));
            count *= keel::as<keel::usize>(dm.fixedVal);
        }
        d.kind = FfiArgKind::FixedMat;
        d.elemTypeId = t.elemType;
        d.elemKind = ed.kind;
        d.elemCount = count;
        d.elemSize = ed.size;
        d.size = count * ed.size;
        d.align = ed.align;
        return d;
    }
    case SemTypeKind::Struct: {
        d.kind = FfiArgKind::PodStruct;
        auto lay = keel::make_arc<FfiStructLayout>(computeFfiStructLayout(pool, ty));
        d.size = lay->size;
        d.align = lay->align;
        d.structLayout = keel::move(lay);
        return d;
    }
    default:
        throw Error(keel::format("Type '{}' is not C-ABI compatible", pool.format(ty)),
                    0, 0, "", "", "nk:not_c_abi");
    }
}

void writeScalarBytes(FfiArgKind k, const Value &v, keel::u8 *dst)
{
    switch (k) {
    case FfiArgKind::Bool: { const keel::u8 b = v.toBool() ? 1u : 0u; keel::mem_copy(dst, &b, 1u); break; }
    case FfiArgKind::I8:   { const keel::i8 x = keel::as<keel::i8>(readI64(v)); keel::mem_copy(dst, &x, 1u); break; }
    case FfiArgKind::U8:   { const keel::u8 x = keel::as<keel::u8>(readU64(v)); keel::mem_copy(dst, &x, 1u); break; }
    case FfiArgKind::I16:  { const keel::i16 x = keel::as<keel::i16>(readI64(v)); keel::mem_copy(dst, &x, 2u); break; }
    case FfiArgKind::U16:  { const keel::u16 x = keel::as<keel::u16>(readU64(v)); keel::mem_copy(dst, &x, 2u); break; }
    case FfiArgKind::I32:  { const keel::i32 x = keel::as<keel::i32>(readI64(v)); keel::mem_copy(dst, &x, 4u); break; }
    case FfiArgKind::U32:  { const keel::u32 x = keel::as<keel::u32>(readU64(v)); keel::mem_copy(dst, &x, 4u); break; }
    case FfiArgKind::I64:  { const keel::i64 x = readI64(v); keel::mem_copy(dst, &x, 8u); break; }
    case FfiArgKind::U64:  { const keel::u64 x = readU64(v); keel::mem_copy(dst, &x, 8u); break; }
    case FfiArgKind::F32:  { const keel::f32 x = readF32(v); keel::mem_copy(dst, &x, 4u); break; }
    case FfiArgKind::F64:  { const keel::f64 x = readF64(v); keel::mem_copy(dst, &x, 8u); break; }
    case FfiArgKind::C32:  { const keel::c32 x = readC32(v); keel::mem_copy(dst, &x, 8u); break; }
    case FfiArgKind::C64:  { const keel::c64 x = readC64(v); keel::mem_copy(dst, &x, 16u); break; }
    case FfiArgKind::Ptr:
    case FfiArgKind::Callback: {
        void *p = nullptr;
        if (!ffiExtractPtr(v, p)) {
            if (const auto *bp = tryPayload(v); bp && bp->tag() == PayloadTag::FfiCallback) {
                const auto *cb = static_cast<const FfiCallbackPayload *>(bp);
                p = (cb->state && !cb->state->closed.load(keel::MemoryOrder::Acquire)) ? cb->state->codePtr : nullptr;
            }
        }
        keel::mem_copy(dst, &p, sizeof(void *));
        break;
    }
    default: break;
    }
}

Value readScalarBytes(const FfiTypeDesc &d, const keel::u8 *src, const TypePool &pool)
{
    switch (d.kind) {
    case FfiArgKind::Void: return Value::none();
    case FfiArgKind::Bool: { keel::u8 b = 0u; keel::mem_copy(&b, src, 1u); return Value::logicalScalar(b != 0u); }
    case FfiArgKind::I8:   { keel::i8 x = 0; keel::mem_copy(&x, src, 1u); return Value::intScalar(x); }
    case FfiArgKind::U8:   { keel::u8 x = 0u; keel::mem_copy(&x, src, 1u); return Value::intScalar(x); }
    case FfiArgKind::I16:  { keel::i16 x = 0; keel::mem_copy(&x, src, 2u); return Value::intScalar(x); }
    case FfiArgKind::U16:  { keel::u16 x = 0u; keel::mem_copy(&x, src, 2u); return Value::intScalar(x); }
    case FfiArgKind::I32:  { keel::i32 x = 0; keel::mem_copy(&x, src, 4u); return Value::intScalar(x); }
    case FfiArgKind::U32:  { keel::u32 x = 0u; keel::mem_copy(&x, src, 4u); return Value::intScalar(x); }
    case FfiArgKind::I64:  { keel::i64 x = 0; keel::mem_copy(&x, src, 8u); return Value::intScalar(x); }
    case FfiArgKind::U64:  { keel::u64 x = 0u; keel::mem_copy(&x, src, 8u); return Value::intScalar(x); }
    case FfiArgKind::F32:  { keel::f32 x = 0.0f; keel::mem_copy(&x, src, 4u); return Value::singleScalar(x); }
    case FfiArgKind::F64:  { keel::f64 x = 0.0; keel::mem_copy(&x, src, 8u); return Value::scalar(x); }
    case FfiArgKind::C32:  { keel::c32 x{0.0f, 0.0f}; keel::mem_copy(&x, src, 8u); return Value::complexSingleScalar(x.re, x.im); }
    case FfiArgKind::C64:  { keel::c64 x{0.0, 0.0}; keel::mem_copy(&x, src, 16u); return Value::complexScalar(x.re, x.im); }
    case FfiArgKind::Ptr:  { void *p = nullptr; keel::mem_copy(&p, src, sizeof(void *)); return makeFfiPtr(p); }
    case FfiArgKind::PodStruct:
        if (d.structLayout) return unpackPodStruct(pool, *d.structLayout, src);
        return Value::none();
    default: return Value::none();
    }
}

[[maybe_unused]] keel::u64 packToU64(const FfiTypeDesc &d, const Value &v)
{
    keel::u64 bits = 0ULL;
    writeScalarBytes(d.kind, v, reinterpret_cast<keel::u8 *>(&bits));
    return bits;
}

[[maybe_unused]] keel::f64 packToXmm64(const FfiTypeDesc &d, const Value &v)
{
    keel::u64 bits = 0ULL;
    writeScalarBytes(d.kind, v, reinterpret_cast<keel::u8 *>(&bits));
    keel::f64 out = 0.0;
    keel::mem_copy(&out, &bits, 8u);
    return out;
}

[[maybe_unused]] Value unpackFromRegs(const FfiTypeDesc &d, keel::u64 gpr, keel::f64 xmm, const TypePool &pool)
{
    keel::u64 bits = (d.kind == FfiArgKind::F32 || d.kind == FfiArgKind::F64)
        ? [&]() { keel::u64 b = 0ULL; keel::mem_copy(&b, &xmm, 8u); return b; }()
        : gpr;
    return readScalarBytes(d, reinterpret_cast<const keel::u8 *>(&bits), pool);
}

[[maybe_unused]] bool isWin64Indirect(const FfiTypeDesc &d) noexcept
{
    if (d.kind == FfiArgKind::C64) return true;
    if (d.kind == FfiArgKind::PodStruct) {
        return d.size != 1u && d.size != 2u && d.size != 4u && d.size != 8u;
    }
    return false;
}

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))

struct Win64AbiFrame
{
    keel::u64 gpr[4];
    keel::f64 xmm[4];
    keel::u64 *stackArgs;
    keel::u64 retGpr;
    keel::f64 retXmm;
};

#  if defined(_MSC_VER) && !defined(__clang__)
extern "C" {
void nk_ffi_win64_call(void *fn, const keel::u64 *gpr4, const keel::f64 *xmm4,
                       const keel::u64 *stackArgs, keel::u64 stackCount,
                       keel::u64 *outRax, keel::f64 *outXmm0);
extern void *const nk_ffi_win64_cb_table[64];
}
#  else
void nk_ffi_win64_call(void *fn, const keel::u64 *gpr4, const keel::f64 *xmm4,
                       const keel::u64 *stackArgs, keel::u64 stackCount,
                       keel::u64 *outRax, keel::f64 *outXmm0)
{
    keel::u64 raxOut = 0ULL;
    keel::f64 xmmOut = 0.0;
    const keel::u64 g0 = gpr4[0], g1 = gpr4[1], g2 = gpr4[2], g3 = gpr4[3];
    const keel::f64 x0 = xmm4[0], x1 = xmm4[1], x2 = xmm4[2], x3 = xmm4[3];
    if (stackCount == 0u) {
        using Fn4 = keel::u64 (*)(keel::u64, keel::u64, keel::u64, keel::u64);
        keel::unused(x0, x1, x2, x3);
        __asm__ volatile(
            "movsd %[x0], %%xmm0\n\t"
            "movsd %[x1], %%xmm1\n\t"
            "movsd %[x2], %%xmm2\n\t"
            "movsd %[x3], %%xmm3\n\t"
            "call *%[fn]\n\t"
            "movsd %%xmm0, %[xo]\n\t"
            : "=a"(raxOut), [xo]"=m"(xmmOut)
            : [fn]"r"(fn), "c"(g0), "d"(g1), "S"(g2), "D"(g3),
              [x0]"m"(x0), [x1]"m"(x1), [x2]"m"(x2), [x3]"m"(x3)
            : "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3", "memory");
        keel::discard(static_cast<Fn4>(nullptr));
    } else {
        using Fn8 = keel::u64 (*)(keel::u64, keel::u64, keel::u64, keel::u64,
                                  keel::u64, keel::u64, keel::u64, keel::u64);
        keel::u64 s[8] = {};
        for (keel::usize i = 0u; i < keel::min<keel::usize>(stackCount, 8u); ++i) s[i] = stackArgs[i];
        keel::discard(x0, x1, x2, x3, s);
        raxOut = reinterpret_cast<Fn8>(fn)(g0, g1, g2, g3, s[0], s[1], s[2], s[3]);
    }
    if (outRax) *outRax = raxOut;
    if (outXmm0) *outXmm0 = xmmOut;
}
#  endif

extern "C" void nk_ffi_win64_cb_dispatch(keel::u64 slot, void *rawFrame)
{
    auto *fr = static_cast<Win64AbiFrame *>(rawFrame);
    if (slot >= kMaxCbSlots || !fr) return;
    keel::Arc<FfiSignature> sig;
    const TypePool *pool = nullptr;
    keel::Arc<FfiCallbackInvoker> inv;
    {
        keel::LockGuard<keel::Mutex> lk(cbMutex());
        auto &e = cbSlots()[slot];
        if (!e.inUse || !e.sig || !e.invoker) return;
        sig = e.sig;
        pool = e.pool;
        inv = e.invoker;
    }
    const bool sret = isWin64Indirect(sig->ret);
    keel::usize pos = sret ? 1u : 0u;
    void *sretPtr = sret ? reinterpret_cast<void *>(fr->gpr[0]) : nullptr;
    auto readArgSlot = [&](keel::usize idx) -> keel::u64 {
        return (idx < 4u) ? fr->gpr[idx] : fr->stackArgs[idx - 4u];
    };
    auto readXmmSlot = [&](keel::usize idx) -> keel::f64 {
        if (idx < 4u) return fr->xmm[idx];
        keel::f64 f = 0.0;
        keel::mem_copy(&f, &fr->stackArgs[idx - 4u], 8u);
        return f;
    };
    keel::Array<Value> args;
    args.reserve(sig->params.size());
    for (const auto &pd : sig->params) {
        if (isWin64Indirect(pd)) {
            const void *p = reinterpret_cast<const void *>(readArgSlot(pos));
            if (pd.kind == FfiArgKind::C64) {
                keel::c64 z{0.0, 0.0};
                if (p) keel::mem_copy(&z, p, 16u);
                args.push_back(Value::complexScalar(z.re, z.im));
            } else if (pd.structLayout && p && pool) {
                args.push_back(unpackPodStruct(*pool, *pd.structLayout,
                                                 static_cast<const keel::u8 *>(p)));
            } else {
                args.push_back(Value::none());
            }
        } else if (pd.kind == FfiArgKind::F32 || pd.kind == FfiArgKind::F64) {
            const keel::f64 xv = readXmmSlot(pos);
            keel::u64 bits = 0ULL;
            keel::mem_copy(&bits, &xv, 8u);
            args.push_back(readScalarBytes(pd, reinterpret_cast<const keel::u8 *>(&bits), *pool));
        } else {
            const keel::u64 gv = readArgSlot(pos);
            args.push_back(readScalarBytes(pd, reinterpret_cast<const keel::u8 *>(&gv), *pool));
        }
        ++pos;
    }
    Value rv = (*inv)(args.as_ref());
    if (sig->ret.kind == FfiArgKind::Void) return;
    if (sret && sretPtr) {
        if (sig->ret.kind == FfiArgKind::C64) {
            const keel::c64 z = readC64(rv);
            keel::mem_copy(sretPtr, &z, 16u);
        } else if (sig->ret.structLayout && pool) {
            packPodStruct(*pool, *sig->ret.structLayout, rv,
                            static_cast<keel::u8 *>(sretPtr));
        }
        fr->retGpr = reinterpret_cast<keel::u64>(sretPtr);
    } else if (sig->ret.kind == FfiArgKind::F32 || sig->ret.kind == FfiArgKind::F64) {
        fr->retXmm = packToXmm64(sig->ret, rv);
    } else {
        fr->retGpr = packToU64(sig->ret, rv);
    }
}

#endif

bool mapDenseElemValueType(const TypePool &pool, TypeId ty, ValueType &outVt) noexcept
{
    switch (pool.get(ty).kind) {
    case SemTypeKind::Bool: outVt = ValueType::LOGICAL; return true;
    case SemTypeKind::I8:   outVt = ValueType::INT8; return true;
    case SemTypeKind::U8:   outVt = ValueType::UINT8; return true;
    case SemTypeKind::I16:  outVt = ValueType::INT16; return true;
    case SemTypeKind::U16:  outVt = ValueType::UINT16; return true;
    case SemTypeKind::I32:  outVt = ValueType::INT32; return true;
    case SemTypeKind::U32:  outVt = ValueType::UINT32; return true;
    case SemTypeKind::I64:  outVt = ValueType::INT64; return true;
    case SemTypeKind::U64:  outVt = ValueType::UINT64; return true;
    case SemTypeKind::F32:  outVt = ValueType::SINGLE; return true;
    case SemTypeKind::F64:  outVt = ValueType::DOUBLE; return true;
    case SemTypeKind::C32:  outVt = ValueType::COMPLEX_SINGLE; return true;
    case SemTypeKind::C64:  outVt = ValueType::COMPLEX; return true;
    default: return false;
    }
}

} // namespace

void ffiWriteScalarBytes(FfiArgKind k, const Value &v, keel::u8 *dst) { writeScalarBytes(k, v, dst); }
Value ffiReadScalarBytes(const FfiTypeDesc &d, const keel::u8 *src, const TypePool &pool) { return readScalarBytes(d, src, pool); }

FfiStructLayout computeFfiStructLayout(const TypePool &pool, TypeId structTy)
{
    FfiStructLayout lay;
    lay.typeId = structTy;
    const SemType &st = pool.get(structTy);
    if (st.kind != SemTypeKind::Struct) return lay;
    const auto &si = pool.structInfo(st.defIdx);
    keel::usize off = 0u;
    keel::usize maxAlign = 1u;
    for (const auto &f : si.fields) {
        const FfiTypeDesc fd = buildTypeDesc(pool, f.type);
        off = alignUp(off, fd.align);
        FfiStructFieldLayout fl;
        fl.name = f.name.clone();
        fl.typeId = f.type;
        fl.kind = fd.kind;
        fl.offset = off;
        fl.size = fd.size;
        fl.align = fd.align;
        fl.elemTypeId = fd.elemTypeId;
        fl.elemKind = fd.elemKind;
        fl.elemCount = fd.elemCount;
        fl.elemSize = fd.elemSize;
        for (keel::usize d : fd.matDims) fl.matDims.push_back(d);
        lay.fields.push_back(keel::move(fl));
        off += fd.size;
        if (fd.align > maxAlign) maxAlign = fd.align;
    }
    lay.align = maxAlign;
    lay.size = alignUp(off, maxAlign);
    return lay;
}

keel::Arc<FfiSignature> buildFfiSignature(const TypePool &pool, TypeId fnTy)
{
    auto sig = keel::make_arc<FfiSignature>();
    sig->fnTypeId = fnTy;
    const SemType &ft = pool.get(fnTy);
    if (ft.returnTypes.empty()) sig->ret = buildTypeDesc(pool, kTypeVoid);
    else sig->ret = buildTypeDesc(pool, ft.returnTypes[0]);
    for (const auto &p : ft.fnParams) sig->params.push_back(buildTypeDesc(pool, p.type));
    return sig;
}

void packPodStruct(const TypePool &pool, const FfiStructLayout &layout,
                     const Value &val, keel::u8 *dst)
{
    keel::mem_set(dst, 0u, layout.size);
    const BasePayload *bp = tryPayload(val);
    if (!bp || bp->tag() != PayloadTag::Struct) return;
    const auto *sp = static_cast<const StructInstancePayload *>(bp);
    for (const auto &fl : layout.fields) {
        const Value fv = sp->getField(fl.name.as_ref());
        if (fl.kind == FfiArgKind::PodStruct) {
            const FfiStructLayout sub = computeFfiStructLayout(pool, fl.typeId);
            packPodStruct(pool, sub, fv, dst + fl.offset);
        } else if (fl.kind == FfiArgKind::FixedMat) {
            const BasePayload *fbp = tryPayload(fv);
            const auto *bm = (fbp && fbp->tag() == PayloadTag::BoxedMat)
                ? static_cast<const BoxedMatPayload *>(fbp) : nullptr;
            const FfiStructLayout subLay = (fl.elemKind == FfiArgKind::PodStruct)
                ? computeFfiStructLayout(pool, fl.elemTypeId) : FfiStructLayout{};
            for (keel::usize i = 0u; i < fl.elemCount; ++i) {
                Value ev = Value::none();
                if (bm && bm->buf && i < bm->buf->elems.size()) ev = bm->buf->elems[i];
                else if (i < fv.numel()) ev = getElem(fv, i);
                if (fl.elemKind == FfiArgKind::PodStruct)
                    packPodStruct(pool, subLay, ev, dst + fl.offset + i * fl.elemSize);
                else
                    writeScalarBytes(fl.elemKind, ev, dst + fl.offset + i * fl.elemSize);
            }
        } else {
            writeScalarBytes(fl.kind, fv, dst + fl.offset);
        }
    }
}

Value unpackPodStruct(const TypePool &pool, const FfiStructLayout &layout,
                        const keel::u8 *src)
{
    keel::String name = keel::String::from("Struct");
    if (pool.get(layout.typeId).kind == SemTypeKind::Struct)
        name = pool.structInfo(pool.get(layout.typeId).defIdx).name.clone();
    auto fnames = keel::make_arc<keel::Array<keel::String>>();
    keel::Array<Value> vals;
    for (const auto &fl : layout.fields) {
        fnames->push_back(fl.name.clone());
        if (fl.kind == FfiArgKind::PodStruct) {
            const FfiStructLayout sub = computeFfiStructLayout(pool, fl.typeId);
            vals.push_back(unpackPodStruct(pool, sub, src + fl.offset));
        } else if (fl.kind == FfiArgKind::FixedMat) {
            const keel::u8 rank = keel::max<keel::u8>(2u, keel::as<keel::u8>(fl.matDims.size()));
            ValueType vt = ValueType::DOUBLE;
            if (mapDenseElemValueType(pool, fl.elemTypeId, vt)) {
                Dims dims = makeDims(fl.matDims.as_ref());
                Value mat = Value::rankedMatrixUninit(dims, vt, rank);
                FfiTypeDesc ed;
                ed.kind = fl.elemKind; ed.typeId = fl.elemTypeId; ed.size = fl.elemSize;
                for (keel::usize i = 0u; i < fl.elemCount; ++i)
                    setElem(mat, i, readScalarBytes(ed, src + fl.offset + i * fl.elemSize, pool));
                vals.push_back(keel::move(mat));
            } else {
                keel::Array<Value> elems;
                elems.reserve(fl.elemCount);
                const FfiStructLayout subLay = (fl.elemKind == FfiArgKind::PodStruct)
                    ? computeFfiStructLayout(pool, fl.elemTypeId) : FfiStructLayout{};
                FfiTypeDesc ed;
                ed.kind = fl.elemKind; ed.typeId = fl.elemTypeId; ed.size = fl.elemSize;
                for (keel::usize i = 0u; i < fl.elemCount; ++i) {
                    if (fl.elemKind == FfiArgKind::PodStruct)
                        elems.push_back(unpackPodStruct(pool, subLay, src + fl.offset + i * fl.elemSize));
                    else
                        elems.push_back(readScalarBytes(ed, src + fl.offset + i * fl.elemSize, pool));
                }
                vals.push_back(makeBoxedMat(fl.elemTypeId, pool.format(fl.elemTypeId).as_ref(),
                                              fl.matDims.as_ref(), rank, keel::move(elems)));
            }
        } else {
            FfiTypeDesc td;
            td.kind = fl.kind;
            td.typeId = fl.typeId;
            td.size = fl.size;
            td.align = fl.align;
            vals.push_back(readScalarBytes(td, src + fl.offset, pool));
        }
    }
    return makeStruct(layout.typeId, name.as_ref(), keel::move(fnames), keel::move(vals));
}

Value ffiCallNative(const FfiSignature &sig, void *fnPtr,
                      keel::ArrayRef<Value> args, const TypePool &pool)
{
    if (!fnPtr) throw Error("Cannot call null FFI symbol", 0, 0, "", "", "ffi:null_symbol");
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    keel::u64 gpr[4] = {};
    keel::f64 xmm[4] = {};
    keel::Array<keel::u64> stackArgs;
    keel::Array<keel::Array<keel::u8>> tempBufs;

    const bool sret = isWin64Indirect(sig.ret);
    keel::Array<keel::u8> sretBuf;
    keel::usize slot = 0u;
    if (sret) {
        sretBuf.resize(sig.ret.size, 0u);
        gpr[slot++] = reinterpret_cast<keel::u64>(sretBuf.data());
    }
    auto pushArgSlot = [&](keel::u64 gv, keel::f64 xv) {
        if (slot < 4u) { gpr[slot] = gv; xmm[slot] = xv; }
        else stackArgs.push_back(gv);
        ++slot;
    };
    for (keel::usize i = 0u; i < sig.params.size(); ++i) {
        const FfiTypeDesc &pd = sig.params[i];
        const Value &av = (i < args.size()) ? args[i] : Value::none();
        if (isWin64Indirect(pd)) {
            keel::Array<keel::u8> buf;
            buf.resize(pd.size, 0u);
            if (pd.kind == FfiArgKind::C64) {
                const keel::c64 z = readC64(av);
                keel::mem_copy(buf.data(), &z, 16u);
            } else if (pd.structLayout) {
                packPodStruct(pool, *pd.structLayout, av, buf.data());
            }
            const keel::u64 ptrBits = reinterpret_cast<keel::u64>(buf.data());
            pushArgSlot(ptrBits, 0.0);
            tempBufs.push_back(keel::move(buf));
        } else if (pd.kind == FfiArgKind::PodStruct && pd.structLayout) {
            keel::u64 bits = 0ULL;
            packPodStruct(pool, *pd.structLayout, av, reinterpret_cast<keel::u8 *>(&bits));
            pushArgSlot(bits, 0.0);
        } else if (pd.kind == FfiArgKind::F32 || pd.kind == FfiArgKind::F64) {
            const keel::f64 xv = packToXmm64(pd, av);
            keel::u64 gv = 0ULL;
            keel::mem_copy(&gv, &xv, 8u);
            pushArgSlot(gv, xv);
        } else {
            const keel::u64 gv = packToU64(pd, av);
            pushArgSlot(gv, 0.0);
        }
    }
    keel::u64 raxOut = 0ULL;
    keel::f64 xmmOut = 0.0;
    nk_ffi_win64_call(fnPtr, gpr, xmm, stackArgs.data(), stackArgs.size(), &raxOut, &xmmOut);
    if (sig.ret.kind == FfiArgKind::Void) return Value::none();
    if (sret) {
        if (sig.ret.kind == FfiArgKind::C64) {
            keel::c64 z{0.0, 0.0};
            keel::mem_copy(&z, sretBuf.data(), 16u);
            return Value::complexScalar(z.re, z.im);
        }
        return unpackPodStruct(pool, *sig.ret.structLayout, sretBuf.data());
    }
    if (sig.ret.kind == FfiArgKind::PodStruct && sig.ret.structLayout) {
        return unpackPodStruct(pool, *sig.ret.structLayout, reinterpret_cast<const keel::u8 *>(&raxOut));
    }
    return unpackFromRegs(sig.ret, raxOut, xmmOut, pool);
#elif defined(__x86_64__) && !defined(_WIN32)
    return ffiCallSysV64(sig, fnPtr, args, pool);
#else
    keel::discard(sig); keel::discard(fnPtr); keel::discard(args); keel::discard(pool);
    throw Error("Dynamic FFI calls require x86_64 ABI", 0, 0, "", "", "ffi:unsupported_abi");
#endif
}

FfiCallbackSlot ffiAllocCallbackSlot(keel::Arc<FfiSignature> sig,
                                         const TypePool *pool,
                                         FfiCallbackInvoker invoker)
{
    [[maybe_unused]] FfiCallbackSlot res;
#if defined(_WIN32) && defined(_MSC_VER) && defined(_M_X64) && !defined(__clang__)
    keel::LockGuard<keel::Mutex> lk(cbMutex());
    for (keel::usize i = 0u; i < kMaxCbSlots; ++i) {
        if (!cbSlots()[i].inUse) {
            cbSlots()[i].inUse = true;
            cbSlots()[i].pool = pool;
            cbSlots()[i].sig = keel::move(sig);
            cbSlots()[i].invoker = keel::make_arc<FfiCallbackInvoker>(keel::move(invoker));
            res.index = keel::as<keel::u32>(i);
            res.codePtr = nk_ffi_win64_cb_table[i];
            return res;
        }
    }
    throw Error("Exhausted all 64 dynamic ffi.callback slots", 0, 0, "", "", "ffi:callback_pool_full");
#elif defined(__x86_64__) && !defined(_WIN32)
    return ffiAllocSysV64Callback(keel::move(sig), pool, keel::move(invoker));
#else
    keel::discard(sig); keel::discard(pool); keel::discard(invoker);
    throw Error("Dynamic ffi.callback requires Win64 MSVC x64 or SysV AMD64 or AOT mode", 0, 0, "", "", "ffi:unsupported_abi");
#endif
}

void ffiReleaseCallbackSlot(keel::u32 slotIndex) noexcept
{
#if defined(__x86_64__) && !defined(_WIN32)
    ffiReleaseSysV64Callback(slotIndex);
#else
    if (slotIndex >= kMaxCbSlots) return;
    keel::LockGuard<keel::Mutex> lk(cbMutex());
    cbSlots()[slotIndex].inUse = false;
    cbSlots()[slotIndex].pool = nullptr;
    cbSlots()[slotIndex].sig.reset();
    cbSlots()[slotIndex].invoker.reset();
#endif
}

} // namespace numkit::nk_lang
