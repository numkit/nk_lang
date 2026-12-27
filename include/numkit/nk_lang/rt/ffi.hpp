#pragma once
// include/numkit/nk_lang/rt/ffi.hpp
// Pure-keel C-FFI runtime for AOT .nk programs (Arc<DynLib>, typed CPtr, static C-ABI callbacks).

#include <cstdlib> // keel-lint: ignore
#include <keel/dynlib.h>
#include <keel/format.h>
#include <keel/fs.h>
#include <keel/function.h>
#include <keel/smart_ptr.h>
#include <keel/string.h>
#include <keel/sync.h>
#include <numkit/nk_lang/rt/types.hpp>

namespace numkit::nk_lang::rt {

template <typename T> struct CPtr;

struct FfiPtr {
    void *raw = nullptr;
    FfiPtr() noexcept = default;
    explicit FfiPtr(void *p) noexcept : raw(p) {}
    template <typename T>
    FfiPtr(const CPtr<T> &p) noexcept;
    [[nodiscard]] bool operator==(const FfiPtr &o) const noexcept { return raw == o.raw; }
    [[nodiscard]] bool operator!=(const FfiPtr &o) const noexcept { return raw != o.raw; }
    operator void *() const noexcept { return raw; }
};

inline constexpr FfiPtr kFfiNull{};

template <typename T>
struct CPtr {
    T *raw = nullptr;
    keel::Arc<Tensor<T>> keepAlive;
    keel::String keepStr;

    CPtr() noexcept = default;
    explicit CPtr(T *p) noexcept : raw(p) {}
    CPtr(const FfiPtr &p) noexcept : raw(static_cast<T *>(p.raw)) {}
    CPtr(const CPtr &o) : raw(o.raw), keepAlive(o.keepAlive), keepStr(o.keepStr.clone()) {}
    CPtr &operator=(const CPtr &o) {
        if (this != &o) { raw = o.raw; keepAlive = o.keepAlive; keepStr = o.keepStr.clone(); }
        return *this;
    }
    CPtr(CPtr &&) noexcept = default;
    CPtr &operator=(CPtr &&) noexcept = default;
    operator T *() const noexcept { return raw; }
    operator const T *() const noexcept { return raw; }
    [[nodiscard]] bool operator==(const FfiPtr &o) const noexcept { return static_cast<const void *>(raw) == o.raw; }
    [[nodiscard]] bool operator!=(const FfiPtr &o) const noexcept { return !(*this == o); }
    [[nodiscard]] bool operator==(const CPtr &o) const noexcept { return raw == o.raw; }
    [[nodiscard]] bool operator!=(const CPtr &o) const noexcept { return raw != o.raw; }
};

template <typename T>
inline FfiPtr::FfiPtr(const CPtr<T> &p) noexcept : raw(static_cast<void *>(p.raw)) {}

inline void ffiFree(FfiPtr p) noexcept {
    if (p.raw) ::free(p.raw); // keel-lint: ignore
}

template <typename T>
[[nodiscard]] inline CPtr<T> ffiPtr(const Tensor<T> &t) {
    CPtr<T> out;
    if (t.storage && t.viewPtr == nullptr) {
        out.raw = const_cast<T *>(t.raw());
        return out;
    }
    auto owned = keel::make_arc<Tensor<T>>();
    owned->dims = t.dims.clone();
    owned->explicitRank = t.explicitRank;
    owned->storage = keel::make_arc<TensorStorage<T>>();
    const keel::usize n = t.numel();
    owned->storage->data.reserve(n);
    for (keel::usize i = 0u; i < n; ++i) owned->storage->data.push_back(cloneVal(t.raw()[i]));
    out.raw = owned->rawMut();
    out.keepAlive = owned;
    return out;
}

template <typename T>
[[nodiscard]] inline CPtr<T> ffiMutPtr(Tensor<T> &t) {
    t.detachForBorrow();
    CPtr<T> out;
    out.raw = t.rawMut();
    return out;
}

[[nodiscard]] inline CPtr<keel::u8> ffiCStr(const keel::String &s) {
    CPtr<keel::u8> out;
    out.keepStr = s.clone();
    out.raw = const_cast<keel::u8 *>(reinterpret_cast<const keel::u8 *>(out.keepStr.c_str()));
    return out;
}

// ── C-ABI Type Conversion Trait (handles fixed-shape mat fields in POD structs) ─
template <typename T>
struct FfiCAbiTrait {
    using CType = T;
    static T toC(const T &v) noexcept { return v; }
    static T fromC(const T &v) noexcept { return v; }
};

template <typename T>
    requires requires { typename T::nk_c_abi_type; }
struct FfiCAbiTrait<T> {
    using CType = typename T::nk_c_abi_type;
    static CType toC(const T &v) { return v.nk_to_cabi(); }
    static T fromC(const CType &c) { return T::nk_from_cabi(c); }
};

template <> struct FfiCAbiTrait<void> { using CType = void; };
template <> struct FfiCAbiTrait<FfiPtr> {
    using CType = void *;
    static void *toC(const FfiPtr &p) noexcept { return p.raw; }
    static FfiPtr fromC(void *p) noexcept { return FfiPtr(p); }
};
template <typename T> struct FfiCAbiTrait<CPtr<T>> {
    using CType = T *;
    static T *toC(const CPtr<T> &p) noexcept { return p.raw; }
    static CPtr<T> fromC(T *p) noexcept { return CPtr<T>(p); }
};
template <typename Sig> struct FfiCallback;
template <typename R, typename... A> struct FfiCAbiTrait<FfiCallback<R(A...)>> {
    using CType = typename FfiCAbiTrait<R>::CType (*)(typename FfiCAbiTrait<A>::CType...);
    static CType toC(const FfiCallback<R(A...)> &c) noexcept { return c.raw(); }
};

template <typename T>
using FfiCType = typename FfiCAbiTrait<T>::CType;

// ── Static C-ABI Callback Trampoline Pool (zero asm, works on Wasm32 too) ───
template <typename Sig>
struct CallbackPool;

template <typename R, typename... Args>
struct CallbackPool<R(Args...)> {
    static constexpr keel::usize kSlots = 32u;
    struct Slot { bool used = false; keel::Arc<keel::Function<R(Args...)>> fn; };
    static keel::Mutex &mtx() noexcept { static keel::Mutex m; return m; }
    static Slot (&slots())[kSlots] { static Slot s[kSlots]; return s; }

    template <keel::usize I>
    static FfiCType<R> thunk(FfiCType<Args>... args) {
        keel::Arc<keel::Function<R(Args...)>> f;
        { keel::LockGuard<keel::Mutex> lk(mtx()); if (slots()[I].used) f = slots()[I].fn; }
        if constexpr (keel::IsSame<R, void>) {
            if (f && *f) (*f)(FfiCAbiTrait<Args>::fromC(args)...);
        } else {
            return (f && *f) ? FfiCAbiTrait<R>::toC((*f)(FfiCAbiTrait<Args>::fromC(args)...)) : FfiCType<R>{};
        }
    }

    static FfiCType<R> (*table(keel::usize i))(FfiCType<Args>...) {
        using RawFn = FfiCType<R> (*)(FfiCType<Args>...);
        static const RawFn kTbl[kSlots] = {
            &thunk<0u>,  &thunk<1u>,  &thunk<2u>,  &thunk<3u>,  &thunk<4u>,  &thunk<5u>,  &thunk<6u>,  &thunk<7u>,
            &thunk<8u>,  &thunk<9u>,  &thunk<10u>, &thunk<11u>, &thunk<12u>, &thunk<13u>, &thunk<14u>, &thunk<15u>,
            &thunk<16u>, &thunk<17u>, &thunk<18u>, &thunk<19u>, &thunk<20u>, &thunk<21u>, &thunk<22u>, &thunk<23u>,
            &thunk<24u>, &thunk<25u>, &thunk<26u>, &thunk<27u>, &thunk<28u>, &thunk<29u>, &thunk<30u>, &thunk<31u>,
        };
        return kTbl[i];
    }
};

template <typename Sig>
struct FfiCallback;

template <typename R, typename... Args>
struct FfiCallback<R(Args...)> {
    using RawFn = FfiCType<R> (*)(FfiCType<Args>...);
    struct State {
        keel::usize slot = 0xFFFFFFFFu;
        RawFn fnPtr = nullptr;
        keel::Atomic<bool> closed{false};
        void close() noexcept {
            if (!closed.exchange(true, keel::MemoryOrder::AcqRel) && slot < 32u) {
                keel::LockGuard<keel::Mutex> lk(CallbackPool<R(Args...)>::mtx());
                CallbackPool<R(Args...)>::slots()[slot].used = false;
                CallbackPool<R(Args...)>::slots()[slot].fn.reset();
                slot = 0xFFFFFFFFu;
                fnPtr = nullptr;
            }
        }
        ~State() noexcept { close(); }
    };
    keel::Arc<State> state;

    FfiCallback() noexcept = default;
    explicit FfiCallback(keel::Function<R(Args...)> cb) : state(keel::make_arc<State>()) {
        auto &pool = CallbackPool<R(Args...)>::slots();
        keel::LockGuard<keel::Mutex> lk(CallbackPool<R(Args...)>::mtx());
        for (keel::usize i = 0u; i < 32u; ++i) {
            if (!pool[i].used) {
                pool[i].used = true;
                pool[i].fn = keel::make_arc<keel::Function<R(Args...)>>(keel::move(cb));
                state->slot = i;
                state->fnPtr = CallbackPool<R(Args...)>::table(i);
                return;
            }
        }
        raiseError("ffi:callback_pool_full", "Exhausted all 32 AOT ffi.callback slots for this signature");
    }
    void close() noexcept { if (state) state->close(); }
    [[nodiscard]] RawFn raw() const noexcept { return state ? state->fnPtr : nullptr; }
    operator RawFn() const noexcept { return raw(); }
};

// ── Dynamic Library Handle with Arc Keep-Alive ──────────────────────────────
struct DynLibState {
    keel::Mutex mtx;
    keel::DynLib lib;
    bool open = false;
    keel::String path;
};

template <typename T> struct FfiArgConv { using CType = T; static T toC(const T &v) noexcept { return v; } };
template <> struct FfiArgConv<FfiPtr> { using CType = void *; static void *toC(const FfiPtr &p) noexcept { return p.raw; } };
template <typename T> struct FfiArgConv<CPtr<T>> { using CType = T *; static T *toC(const CPtr<T> &p) noexcept { return p.raw; } };
template <typename R, typename... A> struct FfiArgConv<FfiCallback<R(A...)>> {
    using CType = R (*)(A...);
    static CType toC(const FfiCallback<R(A...)> &c) noexcept { return c.raw(); }
};

template <typename Sig> struct FfiBoundFn;

template <typename R, typename... Args>
struct FfiBoundFn<R(Args...)> {
    using RawFn = FfiCType<R> (*)(FfiCType<Args>...);
    keel::Arc<DynLibState> lib;
    RawFn fn = nullptr;

    template <typename... CallArgs>
    R operator()(CallArgs &&...args) const {
        if (!fn) raiseError("ffi:null_symbol", "Cannot call null FFI symbol");
        if constexpr (keel::IsSame<R, void>) {
            fn(FfiCAbiTrait<Args>::toC(static_cast<Args>(args))...);
        } else {
            return FfiCAbiTrait<R>::fromC(fn(FfiCAbiTrait<Args>::toC(static_cast<Args>(args))...));
        }
    }
};

struct FfiLib {
    keel::Arc<DynLibState> state;

    static FfiLib openStatic(const keel::String &rawPath) {
        auto st = keel::make_arc<DynLibState>();
        if (auto r = keel::DynLib::open_self(); r.is_ok()) st->lib = keel::move(*r);
        st->open = true; st->path = rawPath.clone();
        return FfiLib{keel::move(st)};
    }
    static FfiLib open(const keel::String &rawPath) {
        auto st = keel::make_arc<DynLibState>();
        if (rawPath.empty() || rawPath == "@self") {
            if (auto r = keel::DynLib::open_self(); r.is_ok()) {
                st->lib = keel::move(*r); st->open = true; st->path = keel::String::from("@self");
                return FfiLib{keel::move(st)};
            }
            raiseError("ffi:open_failed", "Cannot open current process symbol table");
        }
        if (auto r = keel::DynLib::open(rawPath.as_ref()); r.is_ok()) {
            st->lib = keel::move(*r); st->open = true; st->path = rawPath.clone();
            return FfiLib{keel::move(st)};
        }
        const keel::StringRef ext = keel::dynlib_extension();
        const keel::StringRef pfx = keel::dynlib_prefix();
        const keel::StringRef dir = keel::path_dirname(rawPath.as_ref());
        const keel::StringRef base = keel::path_basename(rawPath.as_ref());
        keel::Array<keel::String> cands;
        cands.push_back(keel::format("{}{}", rawPath, ext));
        if (!pfx.empty() && !base.starts_with(pfx)) {
            if (dir.empty()) cands.push_back(keel::format("{}{}{}", pfx, base, ext));
            else cands.push_back(keel::format("{}/{}{}{}", dir, pfx, base, ext));
        }
        for (const auto &c : cands) {
            if (auto r = keel::DynLib::open(c.as_ref()); r.is_ok()) {
                st->lib = keel::move(*r); st->open = true; st->path = c.clone();
                return FfiLib{keel::move(st)};
            }
        }
        raiseError("ffi:open_failed", keel::format("Cannot open dynamic library '{}'", rawPath).as_ref());
    }
    void close() noexcept {
        if (!state) return;
        keel::LockGuard<keel::Mutex> lk(state->mtx);
        state->open = false;
    }
    template <typename Sig>
    [[nodiscard]] FfiBoundFn<Sig> bindStatic(keel::StringRef sym, void *addr) const {
        if (!state) raiseError("ffi:lib_closed", "ffi.Lib handle is null");
        {
            keel::LockGuard<keel::Mutex> lk(state->mtx);
            if (!state->open) raiseError("ffi:lib_closed", "Cannot bind symbol on closed ffi.Lib");
        }
        if (!addr) raiseError("ffi:symbol_not_found", keel::format("Static symbol '{}' is null", sym).as_ref());
        FfiBoundFn<Sig> out;
        out.lib = state;
        out.fn = reinterpret_cast<typename FfiBoundFn<Sig>::RawFn>(addr);
        return out;
    }
    template <typename Sig>
    [[nodiscard]] FfiBoundFn<Sig> bind(const keel::String &sym) const {
        if (!state) raiseError("ffi:lib_closed", "ffi.Lib handle is null");
        void *addr = nullptr;
        {
            keel::LockGuard<keel::Mutex> lk(state->mtx);
            if (!state->open) raiseError("ffi:lib_closed", "Cannot bind symbol on closed ffi.Lib");
            addr = state->lib.symbol_raw(sym.as_ref());
            if (addr == nullptr)
                raiseError("ffi:symbol_not_found", keel::format("Symbol '{}' not found in '{}'", sym, state->path).as_ref());
        }
        FfiBoundFn<Sig> out;
        out.lib = state; // Retains Arc<DynLib> even after lib.close()
        out.fn = reinterpret_cast<typename FfiBoundFn<Sig>::RawFn>(addr);
        return out;
    }
};

} // namespace numkit::nk_lang::rt
