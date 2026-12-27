#pragma once
// include/numkit/nk_lang/rt/types.hpp
// Pure-keel runtime value primitives for AOT-compiled .nk programs.

#include <keel/array.h>
#include <keel/core.h>
#include <keel/exception.h>
#include <keel/format.h>
#include <keel/function.h>
#include <keel/hash_map.h>
#include <keel/math.h>
#include <keel/optional.h>
#include <keel/rc.h>
#include <keel/smart_ptr.h>
#include <keel/string.h>
#include <numkit/codegen/rt_keel.hpp>

namespace numkit::nk_lang::rt {

using numkit::codegen::rt::Tensor;
using numkit::codegen::rt::TensorStorage;
using numkit::codegen::rt::c64;
using numkit::codegen::rt::c128;
using numkit::codegen::rt::checkIdx1Int;
using numkit::codegen::rt::rtThrow;

struct Error
#if KEEL_HAS_EXCEPTIONS
    : keel::Exception
#endif
{
    keel::String id;
    keel::String message;
    keel::String file;
    keel::i64 line = 0;
    keel::Array<keel::String> stack;
    bool isCancelSignal = false;

#if KEEL_HAS_EXCEPTIONS
    Error() : keel::Exception("Error"), id(keel::String::from("nk:error")), message(keel::String::from("Error")) {}
    Error(keel::StringRef errId, keel::StringRef msg, keel::StringRef f = {}, keel::i64 ln = 0)
        : keel::Exception(msg.data() ? keel::String::from(msg).c_str() : "Error")
        , id(keel::String::from(errId))
        , message(keel::String::from(msg))
        , file(keel::String::from(f))
        , line(ln)
    {}
    Error(const Error &o)
        : keel::Exception(o.message.c_str())
        , id(o.id.clone()), message(o.message.clone()), file(o.file.clone())
        , line(o.line), stack(o.stack.clone()), isCancelSignal(o.isCancelSignal)
    {}
    ~Error() noexcept override = default;
    [[nodiscard]] const char *what() const noexcept override { return message.c_str(); }
#else
    Error() : id(keel::String::from("nk:error")), message(keel::String::from("Error")) {}
    Error(keel::StringRef errId, keel::StringRef msg, keel::StringRef f = {}, keel::i64 ln = 0)
        : id(keel::String::from(errId)), message(keel::String::from(msg)), file(keel::String::from(f)), line(ln)
    {}
    Error(const Error &o)
        : id(o.id.clone()), message(o.message.clone()), file(o.file.clone())
        , line(o.line), stack(o.stack.clone()), isCancelSignal(o.isCancelSignal)
    {}
    ~Error() noexcept = default;
    [[nodiscard]] keel::StringRef whatRef() const noexcept { return message.as_ref(); }
#endif
    Error &operator=(const Error &o) {
        if (this != &o) {
            id = o.id.clone(); message = o.message.clone(); file = o.file.clone();
            line = o.line; stack = o.stack.clone(); isCancelSignal = o.isCancelSignal;
        }
        return *this;
    }
    Error(Error &&) noexcept = default;
    Error &operator=(Error &&) noexcept = default;
};

[[noreturn]] inline void raiseError(keel::StringRef id, keel::StringRef msg,
                                 keel::StringRef file = {}, keel::i64 line = 0) {
#if KEEL_HAS_EXCEPTIONS
    throw Error(id, msg, file, line);
#else
    keel::unused(file, line);
    keel::eprintln("Error [{}]: {}", id, msg);
#if defined(_MSC_VER)
    __debugbreak();
    for (;;) {}
#else
    __builtin_trap();
#endif
#endif
}

template <typename T>
struct Range {
    T start = T{};
    T step = T(1);
    T stop = T{};

    [[nodiscard]] constexpr keel::usize numel() const noexcept {
        if constexpr (keel::IsSame<T, keel::f64> || keel::IsSame<T, keel::f32>) {
            return sliceCount(keel::as<keel::f64>(start), keel::as<keel::f64>(step), keel::as<keel::f64>(stop));
        } else {
            if (step == T{0}) return 0u;
            if (step > T{0}) {
                if (start > stop) return 0u;
                const keel::u64 diff = keel::as<keel::u64>(stop) - keel::as<keel::u64>(start);
                return keel::as<keel::usize>(diff / keel::as<keel::u64>(step)) + 1u;
            }
            if (start < stop) return 0u;
            const keel::u64 diff = keel::as<keel::u64>(start) - keel::as<keel::u64>(stop);
            const keel::u64 ustep = keel::u64{0u} - keel::as<keel::u64>(step);
            return keel::as<keel::usize>(diff / ustep) + 1u;
        }
    }
    [[nodiscard]] constexpr T at0(keel::usize i) const noexcept {
        if constexpr (keel::IsSame<T, keel::f64> || keel::IsSame<T, keel::f32>)
            return start + keel::as<T>(i) * step;
        else return keel::as<T>(keel::as<keel::i64>(start) + keel::as<keel::i64>(i) * keel::as<keel::i64>(step));
    }
    [[nodiscard]] constexpr bool operator==(const Range &o) const noexcept {
        return start == o.start && step == o.step && stop == o.stop;
    }
    [[nodiscard]] constexpr bool operator!=(const Range &o) const noexcept { return !(*this == o); }
};

template <typename T> using Opt = keel::Optional<T>;

template <typename T>
inline bool valEq(const T &a, const T &b) noexcept {
    return a == b;
}

template <typename T>
inline bool valEq(const Tensor<T> &a, const Tensor<T> &b) noexcept {
    if (a.dims.size() != b.dims.size()) return false;
    for (keel::usize k = 0u; k < a.dims.size(); ++k)
        if (a.dims[k] != b.dims[k]) return false;
    const keel::usize n = a.numel();
    const T *ap = a.raw(), *bp = b.raw();
    for (keel::usize i = 0u; i < n; ++i)
        if (!(ap[i] == bp[i])) return false;
    return true;
}

template <typename T>
[[nodiscard]] inline T cloneVal(const T &v) {
    if constexpr (requires { v.clone(); }) return v.clone();
    else return v;
}

template <typename T>
[[nodiscard]] inline T unwrapOr(const Opt<T> &opt, const T &fallback) {
    return opt.has_value() ? cloneVal(*opt) : cloneVal(fallback);
}

template <typename T>
struct TensorPinGuard {
    Tensor<T> *t = nullptr;
    explicit TensorPinGuard(Tensor<T> &ref) : t(&ref) {
        t->detachForBorrow();
        ++t->storage->borrowPinCount;
    }
    TensorPinGuard(const TensorPinGuard &) = delete;
    TensorPinGuard &operator=(const TensorPinGuard &) = delete;
    ~TensorPinGuard() noexcept {
        if (t && t->storage && t->storage->borrowPinCount > 0u) --t->storage->borrowPinCount;
    }
};

template <typename T>
struct EnumMeta;

inline thread_local keel::u32 g_deferDepth = 0u;
inline thread_local bool g_cancelUnwind = false;

struct DeferDepthGuard {
    DeferDepthGuard() noexcept { ++g_deferDepth; }
    ~DeferDepthGuard() noexcept { --g_deferDepth; }
};

struct DeferScope {
    keel::Array<keel::Function<void()>> fns;
    void push(keel::Function<void()> fn) { fns.push_back(keel::move(fn)); }
    void runUnwind(Error &active) noexcept {
        DeferDepthGuard dg;
        while (!fns.empty()) {
            auto fn = keel::move(fns.back());
            fns.pop_back();
#if KEEL_HAS_EXCEPTIONS
            try {
                if (fn) fn();
            } catch (Error &sec) {
                sec.stack.push_back(keel::format("suppressed [{}]: {}", active.id, active.message));
                if (active.isCancelSignal) sec.isCancelSignal = true;
                active = keel::move(sec);
            } catch (const keel::Exception &ke) {
                Error sec("nk:runtime_error", ke.what());
                sec.stack.push_back(keel::format("suppressed [{}]: {}", active.id, active.message));
                if (active.isCancelSignal) sec.isCancelSignal = true;
                active = keel::move(sec);
            } catch (...) {}
#else
            if (fn) fn();
#endif
        }
    }
    void runNormal() {
#if KEEL_HAS_EXCEPTIONS
        bool hasErr = false;
        Error active;
        {
            DeferDepthGuard dg;
            while (!fns.empty()) {
                auto fn = keel::move(fns.back());
                fns.pop_back();
                try {
                    if (fn) fn();
                } catch (Error &e) {
                    if (hasErr) {
                        e.stack.push_back(keel::format("suppressed [{}]: {}", active.id, active.message));
                        if (active.isCancelSignal) e.isCancelSignal = true;
                    }
                    active = keel::move(e);
                    hasErr = true;
                } catch (const keel::Exception &ke) {
                    Error e("nk:runtime_error", ke.what());
                    if (hasErr) {
                        e.stack.push_back(keel::format("suppressed [{}]: {}", active.id, active.message));
                        if (active.isCancelSignal) e.isCancelSignal = true;
                    }
                    active = keel::move(e);
                    hasErr = true;
                }
            }
        }
        if (hasErr) throw active;
#else
        DeferDepthGuard dg;
        while (!fns.empty()) {
            auto fn = keel::move(fns.back());
            fns.pop_back();
            if (fn) fn();
        }
#endif
    }
    ~DeferScope() noexcept {
        DeferDepthGuard dg;
        while (!fns.empty()) {
            auto fn = keel::move(fns.back());
            fns.pop_back();
#if KEEL_HAS_EXCEPTIONS
            try { if (fn) fn(); } catch (...) {}
#else
            if (fn) fn();
#endif
        }
    }
};

} // namespace numkit::nk_lang::rt

#include <numkit/nk_lang/rt/containers.hpp>
