// src/vm/ffi_abi_sysv64.cpp
// SysV AMD64 dynamic FFI call trampoline and 64-slot callback pool (Linux/macOS x86_64).
#include "vm/ffi_abi.hpp"

#include <keel/sync.h>
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

#if defined(__x86_64__) && !defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))

namespace {

enum class SysVClass : keel::u8 { NoClass = 0u, Integer = 1u, Sse = 2u, Memory = 3u };

constexpr keel::usize kSysVMaxCbSlots = 64u;

struct SysVCbEntry {
    bool inUse = false;
    const TypePool *pool = nullptr;
    keel::Arc<FfiSignature> sig;
    keel::Arc<FfiCallbackInvoker> invoker;
};

keel::Mutex &sysvCbMutex() noexcept { static keel::Mutex m; return m; }
SysVCbEntry (&sysvCbSlots())[kSysVMaxCbSlots] { static SysVCbEntry s[kSysVMaxCbSlots]; return s; }

SysVClass mergeClass(SysVClass a, SysVClass b) noexcept {
    if (a == b) return a;
    if (a == SysVClass::NoClass) return b;
    if (b == SysVClass::NoClass) return a;
    if (a == SysVClass::Memory || b == SysVClass::Memory) return SysVClass::Memory;
    if (a == SysVClass::Integer || b == SysVClass::Integer) return SysVClass::Integer;
    return SysVClass::Sse;
}

void classifyStructBytes(const TypePool &pool, const FfiStructLayout &lay,
                         keel::usize baseOff, SysVClass cls[2]) noexcept {
    for (const auto &fl : lay.fields) {
        if (fl.kind == FfiArgKind::PodStruct) {
            const FfiStructLayout sub = computeFfiStructLayout(pool, fl.typeId);
            classifyStructBytes(pool, sub, baseOff + fl.offset, cls);
        } else if (fl.kind == FfiArgKind::FixedMat) {
            const SysVClass ec = (fl.elemKind == FfiArgKind::F32 || fl.elemKind == FfiArgKind::F64
                                  || fl.elemKind == FfiArgKind::C32 || fl.elemKind == FfiArgKind::C64)
                ? SysVClass::Sse : SysVClass::Integer;
            for (keel::usize i = 0u; i < fl.elemCount; ++i) {
                const keel::usize eb = (baseOff + fl.offset + i * fl.elemSize) / 8u;
                if (eb < 2u) cls[eb] = mergeClass(cls[eb], ec);
            }
        } else {
            const SysVClass fc = (fl.kind == FfiArgKind::F32 || fl.kind == FfiArgKind::F64
                                  || fl.kind == FfiArgKind::C32 || fl.kind == FfiArgKind::C64)
                ? SysVClass::Sse : SysVClass::Integer;
            const keel::usize eb0 = (baseOff + fl.offset) / 8u;
            const keel::usize eb1 = (baseOff + fl.offset + (fl.size > 0u ? fl.size - 1u : 0u)) / 8u;
            if (eb0 < 2u) cls[eb0] = mergeClass(cls[eb0], fc);
            if (eb1 < 2u && eb1 != eb0) cls[eb1] = mergeClass(cls[eb1], fc);
        }
    }
}

struct SysVArgClass {
    keel::u8 nEight = 0u;
    SysVClass cls[2] = {SysVClass::NoClass, SysVClass::NoClass};
    bool isMem = false;
};

SysVArgClass classifyType(const TypePool &pool, const FfiTypeDesc &d) noexcept {
    SysVArgClass out;
    if (d.kind == FfiArgKind::Void) return out;
    if (d.size > 16u) { out.isMem = true; return out; }
    if (d.kind == FfiArgKind::F32 || d.kind == FfiArgKind::F64 || d.kind == FfiArgKind::C32) {
        out.nEight = 1u; out.cls[0] = SysVClass::Sse; return out;
    }
    if (d.kind == FfiArgKind::C64) {
        out.nEight = 2u; out.cls[0] = SysVClass::Sse; out.cls[1] = SysVClass::Sse; return out;
    }
    if (d.kind == FfiArgKind::PodStruct && d.structLayout) {
        out.nEight = d.size <= 8u ? 1u : 2u;
        classifyStructBytes(pool, *d.structLayout, 0u, out.cls);
        if (out.cls[0] == SysVClass::Memory || out.cls[1] == SysVClass::Memory) out.isMem = true;
        return out;
    }
    out.nEight = 1u; out.cls[0] = SysVClass::Integer;
    return out;
}

struct SysVAbiFrame {
    keel::u64 gpr[6];
    keel::f64 xmm[8];
    keel::u64 *stackArgs;
    keel::u64 retGpr[2];
    keel::f64 retXmm[2];
};

extern "C" void nk_ffi_sysv64_call_asm(void *fn, const keel::u64 *gpr6, const keel::f64 *xmm8,
                                       const keel::u64 *stackArgs, keel::u64 stackCount,
                                       keel::u64 *outGpr2, keel::f64 *outXmm2) {
    keel::u64 r0 = 0ULL, r1 = 0ULL;
    keel::f64 x0 = 0.0, x1 = 0.0;
    const keel::u64 alignedCnt = (stackCount + 1ULL) & ~1ULL;
    __asm__ volatile(
        "subq %[spBytes], %%rsp\n\t"
        "testq %[cnt], %[cnt]\n\t"
        "jz 2f\n\t"
        "xorq %%r11, %%r11\n\t"
        "1:\n\t"
        "movq (%[sa], %%r11, 8), %%r10\n\t"
        "movq %%r10, (%%rsp, %%r11, 8)\n\t"
        "incq %%r11\n\t"
        "cmpq %[cnt], %%r11\n\t"
        "jb 1b\n\t"
        "2:\n\t"
        "movsd 0(%[xp]), %%xmm0\n\t"
        "movsd 8(%[xp]), %%xmm1\n\t"
        "movsd 16(%[xp]), %%xmm2\n\t"
        "movsd 24(%[xp]), %%xmm3\n\t"
        "movsd 32(%[xp]), %%xmm4\n\t"
        "movsd 40(%[xp]), %%xmm5\n\t"
        "movsd 48(%[xp]), %%xmm6\n\t"
        "movsd 56(%[xp]), %%xmm7\n\t"
        "movq 0(%[gp]), %%rdi\n\t"
        "movq 8(%[gp]), %%rsi\n\t"
        "movq 16(%[gp]), %%rdx\n\t"
        "movq 24(%[gp]), %%rcx\n\t"
        "movq 32(%[gp]), %%r8\n\t"
        "movq 40(%[gp]), %%r9\n\t"
        "movl $8, %%eax\n\t"
        "call *%[fn]\n\t"
        "addq %[spBytes], %%rsp\n\t"
        "movq %%rax, %[r0]\n\t"
        "movq %%rdx, %[r1]\n\t"
        "movsd %%xmm0, %[x0]\n\t"
        "movsd %%xmm1, %[x1]\n\t"
        : [r0]"=m"(r0), [r1]"=m"(r1), [x0]"=m"(x0), [x1]"=m"(x1)
        : [fn]"r"(fn), [gp]"r"(gpr6), [xp]"r"(xmm8), [sa]"r"(stackArgs),
          [cnt]"r"(stackCount), [spBytes]"r"(alignedCnt * 8ULL)
        : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11",
          "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "cc", "memory");
    outGpr2[0] = r0; outGpr2[1] = r1;
    outXmm2[0] = x0; outXmm2[1] = x1;
}

extern "C" void nk_ffi_sysv64_cb_dispatch(keel::u64 slot, void *rawFr) {
    auto *fr = static_cast<SysVAbiFrame *>(rawFr);
    if (slot >= kSysVMaxCbSlots || !fr) return;
    keel::Arc<FfiSignature> sig;
    const TypePool *pool = nullptr;
    keel::Arc<FfiCallbackInvoker> inv;
    {
        keel::LockGuard<keel::Mutex> lk(sysvCbMutex());
        auto &e = sysvCbSlots()[slot];
        if (!e.inUse || !e.sig || !e.invoker) return;
        sig = e.sig; pool = e.pool; inv = e.invoker;
    }
    keel::usize gi = 0u, xi = 0u, si = 0u;
    const SysVArgClass retCls = classifyType(*pool, sig->ret);
    void *sretPtr = retCls.isMem ? reinterpret_cast<void *>(fr->gpr[gi++]) : nullptr;
    keel::Array<Value> args;
    args.reserve(sig->params.size());
    for (const auto &pd : sig->params) {
        const SysVArgClass pc = classifyType(*pool, pd);
        keel::u8 buf[16] = {};
        if (pc.isMem) {
            const keel::u8 *src = reinterpret_cast<const keel::u8 *>(&fr->stackArgs[si]);
            si += (pd.size + 7u) / 8u;
            if (pd.kind == FfiArgKind::PodStruct && pd.structLayout)
                args.push_back(unpackPodStruct(*pool, *pd.structLayout, src));
            else
                args.push_back(ffiReadScalarBytes(pd, src, *pool));
            continue;
        }
        keel::u8 needG = 0u, needX = 0u;
        for (keel::u8 k = 0u; k < pc.nEight; ++k) {
            if (pc.cls[k] == SysVClass::Sse) ++needX; else ++needG;
        }
        if (gi + needG <= 6u && xi + needX <= 8u) {
            for (keel::u8 k = 0u; k < pc.nEight; ++k) {
                if (pc.cls[k] == SysVClass::Sse) keel::mem_copy(buf + k * 8u, &fr->xmm[xi++], 8u);
                else keel::mem_copy(buf + k * 8u, &fr->gpr[gi++], 8u);
            }
        } else {
            for (keel::u8 k = 0u; k < pc.nEight; ++k)
                keel::mem_copy(buf + k * 8u, &fr->stackArgs[si++], 8u);
        }
        if (pd.kind == FfiArgKind::PodStruct && pd.structLayout)
            args.push_back(unpackPodStruct(*pool, *pd.structLayout, buf));
        else
            args.push_back(ffiReadScalarBytes(pd, buf, *pool));
    }
    Value rv = (*inv)(args.as_ref());
    if (sig->ret.kind == FfiArgKind::Void) return;
    if (retCls.isMem && sretPtr) {
        if (sig->ret.structLayout) packPodStruct(*pool, *sig->ret.structLayout, rv, static_cast<keel::u8 *>(sretPtr));
        fr->retGpr[0] = reinterpret_cast<keel::u64>(sretPtr);
        return;
    }
    keel::u8 rbuf[16] = {};
    if (sig->ret.kind == FfiArgKind::PodStruct && sig->ret.structLayout)
        packPodStruct(*pool, *sig->ret.structLayout, rv, rbuf);
    else
        ffiWriteScalarBytes(sig->ret.kind, rv, rbuf);
    keel::usize rg = 0u, rx = 0u;
    for (keel::u8 k = 0u; k < retCls.nEight; ++k) {
        if (retCls.cls[k] == SysVClass::Sse) keel::mem_copy(&fr->retXmm[rx++], rbuf + k * 8u, 8u);
        else keel::mem_copy(&fr->retGpr[rg++], rbuf + k * 8u, 8u);
    }
}

extern "C" void nk_ffi_sysv64_cb_common() __attribute__((naked));
extern "C" void nk_ffi_sysv64_cb_common() {
    __asm__ volatile(
        "leaq 16(%%rsp), %%r11\n\t"
        "subq $144, %%rsp\n\t"
        "movq %%rdi, 0(%%rsp)\n\t"
        "movq %%rsi, 8(%%rsp)\n\t"
        "movq %%rdx, 16(%%rsp)\n\t"
        "movq %%rcx, 24(%%rsp)\n\t"
        "movq %%r8, 32(%%rsp)\n\t"
        "movq %%r9, 40(%%rsp)\n\t"
        "movsd %%xmm0, 48(%%rsp)\n\t"
        "movsd %%xmm1, 56(%%rsp)\n\t"
        "movsd %%xmm2, 64(%%rsp)\n\t"
        "movsd %%xmm3, 72(%%rsp)\n\t"
        "movsd %%xmm4, 80(%%rsp)\n\t"
        "movsd %%xmm5, 88(%%rsp)\n\t"
        "movsd %%xmm6, 96(%%rsp)\n\t"
        "movsd %%xmm7, 104(%%rsp)\n\t"
        "movq %%r11, 112(%%rsp)\n\t"
        "movq $0, 120(%%rsp)\n\t"
        "movq $0, 128(%%rsp)\n\t"
        "movq %%r10, %%rdi\n\t"
        "movq %%rsp, %%rsi\n\t"
        "call nk_ffi_sysv64_cb_dispatch\n\t"
        "movq 120(%%rsp), %%rax\n\t"
        "movq 128(%%rsp), %%rdx\n\t"
        "movsd 136(%%rsp), %%xmm0\n\t"
        "addq $144, %%rsp\n\t"
        "popq %%r10\n\t"
        "ret\n\t"
        ::: "memory");
}

template <keel::usize I>
void sysVCbStub() __attribute__((naked));

template <keel::usize I>
void sysVCbStub() {
    __asm__ volatile(
        "pushq %%r10\n\t"
        "movq %0, %%r10\n\t"
        "jmp nk_ffi_sysv64_cb_common\n\t"
        :: "i"(I) : "memory");
}

void *sysvCbStubPtr(keel::usize i) noexcept {
    static void (*const kTbl[64])() = {
        &sysVCbStub<0>, &sysVCbStub<1>, &sysVCbStub<2>, &sysVCbStub<3>,
        &sysVCbStub<4>, &sysVCbStub<5>, &sysVCbStub<6>, &sysVCbStub<7>,
        &sysVCbStub<8>, &sysVCbStub<9>, &sysVCbStub<10>, &sysVCbStub<11>,
        &sysVCbStub<12>, &sysVCbStub<13>, &sysVCbStub<14>, &sysVCbStub<15>,
        &sysVCbStub<16>, &sysVCbStub<17>, &sysVCbStub<18>, &sysVCbStub<19>,
        &sysVCbStub<20>, &sysVCbStub<21>, &sysVCbStub<22>, &sysVCbStub<23>,
        &sysVCbStub<24>, &sysVCbStub<25>, &sysVCbStub<26>, &sysVCbStub<27>,
        &sysVCbStub<28>, &sysVCbStub<29>, &sysVCbStub<30>, &sysVCbStub<31>,
        &sysVCbStub<32>, &sysVCbStub<33>, &sysVCbStub<34>, &sysVCbStub<35>,
        &sysVCbStub<36>, &sysVCbStub<37>, &sysVCbStub<38>, &sysVCbStub<39>,
        &sysVCbStub<40>, &sysVCbStub<41>, &sysVCbStub<42>, &sysVCbStub<43>,
        &sysVCbStub<44>, &sysVCbStub<45>, &sysVCbStub<46>, &sysVCbStub<47>,
        &sysVCbStub<48>, &sysVCbStub<49>, &sysVCbStub<50>, &sysVCbStub<51>,
        &sysVCbStub<52>, &sysVCbStub<53>, &sysVCbStub<54>, &sysVCbStub<55>,
        &sysVCbStub<56>, &sysVCbStub<57>, &sysVCbStub<58>, &sysVCbStub<59>,
        &sysVCbStub<60>, &sysVCbStub<61>, &sysVCbStub<62>, &sysVCbStub<63>,
    };
    return reinterpret_cast<void *>(kTbl[i]);
}

} // namespace

Value ffiCallSysV64(const FfiSignature &sig, void *fnPtr,
                      keel::ArrayRef<Value> args, const TypePool &pool) {
    keel::u64 gpr[6] = {};
    keel::f64 xmm[8] = {};
    keel::Array<keel::u64> stackArgs;
    keel::usize gi = 0u, xi = 0u;
    const SysVArgClass retCls = classifyType(pool, sig.ret);
    keel::Array<keel::u8> sretBuf;
    if (retCls.isMem) {
        sretBuf.resize(sig.ret.size, 0u);
        gpr[gi++] = reinterpret_cast<keel::u64>(sretBuf.data());
    }
    for (keel::usize i = 0u; i < sig.params.size(); ++i) {
        const FfiTypeDesc &pd = sig.params[i];
        const Value &av = (i < args.size()) ? args[i] : Value::none();
        const SysVArgClass pc = classifyType(pool, pd);
        keel::Array<keel::u8> buf;
        buf.resize(keel::max<keel::usize>(16u, pd.size), 0u);
        if (pd.kind == FfiArgKind::PodStruct && pd.structLayout)
            packPodStruct(pool, *pd.structLayout, av, buf.data());
        else
            ffiWriteScalarBytes(pd.kind, av, buf.data());
        if (pc.isMem) {
            const keel::usize nq = (pd.size + 7u) / 8u;
            for (keel::usize q = 0u; q < nq; ++q) {
                keel::u64 w = 0ULL;
                keel::mem_copy(&w, buf.data() + q * 8u, 8u);
                stackArgs.push_back(w);
            }
            continue;
        }
        keel::u8 needG = 0u, needX = 0u;
        for (keel::u8 k = 0u; k < pc.nEight; ++k) {
            if (pc.cls[k] == SysVClass::Sse) ++needX; else ++needG;
        }
        if (gi + needG <= 6u && xi + needX <= 8u) {
            for (keel::u8 k = 0u; k < pc.nEight; ++k) {
                if (pc.cls[k] == SysVClass::Sse) keel::mem_copy(&xmm[xi++], buf.data() + k * 8u, 8u);
                else keel::mem_copy(&gpr[gi++], buf.data() + k * 8u, 8u);
            }
        } else {
            for (keel::u8 k = 0u; k < pc.nEight; ++k) {
                keel::u64 w = 0ULL;
                keel::mem_copy(&w, buf.data() + k * 8u, 8u);
                stackArgs.push_back(w);
            }
        }
    }
    keel::u64 outGpr[2] = {};
    keel::f64 outXmm[2] = {};
    nk_ffi_sysv64_call_asm(fnPtr, gpr, xmm, stackArgs.data(), stackArgs.size(), outGpr, outXmm);
    if (sig.ret.kind == FfiArgKind::Void) return Value::none();
    if (retCls.isMem) return unpackPodStruct(pool, *sig.ret.structLayout, sretBuf.data());
    keel::u8 rbuf[16] = {};
    keel::usize rg = 0u, rx = 0u;
    for (keel::u8 k = 0u; k < retCls.nEight; ++k) {
        if (retCls.cls[k] == SysVClass::Sse) keel::mem_copy(rbuf + k * 8u, &outXmm[rx++], 8u);
        else keel::mem_copy(rbuf + k * 8u, &outGpr[rg++], 8u);
    }
    if (sig.ret.kind == FfiArgKind::PodStruct && sig.ret.structLayout)
        return unpackPodStruct(pool, *sig.ret.structLayout, rbuf);
    return ffiReadScalarBytes(sig.ret, rbuf, pool);
}

FfiCallbackSlot ffiAllocSysV64Callback(keel::Arc<FfiSignature> sig,
                                           const TypePool *pool,
                                           FfiCallbackInvoker invoker) {
    keel::LockGuard<keel::Mutex> lk(sysvCbMutex());
    for (keel::usize i = 0u; i < kSysVMaxCbSlots; ++i) {
        if (!sysvCbSlots()[i].inUse) {
            sysvCbSlots()[i].inUse = true;
            sysvCbSlots()[i].pool = pool;
            sysvCbSlots()[i].sig = keel::move(sig);
            sysvCbSlots()[i].invoker = keel::make_arc<FfiCallbackInvoker>(keel::move(invoker));
            return FfiCallbackSlot{keel::as<keel::u32>(i), sysvCbStubPtr(i)};
        }
    }
    throw Error("Exhausted all 64 SysV AMD64 ffi.callback slots", 0, 0, "", "", "ffi:callback_pool_full");
}

void ffiReleaseSysV64Callback(keel::u32 slotIndex) noexcept {
    if (slotIndex >= kSysVMaxCbSlots) return;
    keel::LockGuard<keel::Mutex> lk(sysvCbMutex());
    sysvCbSlots()[slotIndex].inUse = false;
    sysvCbSlots()[slotIndex].pool = nullptr;
    sysvCbSlots()[slotIndex].sig.reset();
    sysvCbSlots()[slotIndex].invoker.reset();
}

#else

Value ffiCallSysV64(const FfiSignature &, void *, keel::ArrayRef<Value>, const TypePool &) {
    throw Error("SysV AMD64 FFI trampoline is unavailable on this platform", 0, 0, "", "", "ffi:unsupported_abi");
}

FfiCallbackSlot ffiAllocSysV64Callback(keel::Arc<FfiSignature>, const TypePool *, FfiCallbackInvoker) {
    throw Error("SysV AMD64 ffi.callback is unavailable on this platform", 0, 0, "", "", "ffi:unsupported_abi");
}

void ffiReleaseSysV64Callback(keel::u32) noexcept {}

#endif

} // namespace numkit::nk_lang
