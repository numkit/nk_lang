#pragma once
// include/numkit/nk_lang/rt/task_spawn.hpp
// Pure-keel TaskHandle<T>, taskSpawn, taskEvery, and parMap over keel::parallel_for.

#include <keel/atomic.h>
#include <keel/smart_ptr.h>
#include <keel/sync.h>
#include <keel/thread.h>
#include <keel/thread_pool.h>
#include <keel/time.h>

namespace numkit::nk_lang::rt {

struct ActiveTaskReg {
    struct Entry {
        keel::Function<bool()> isDone;
        keel::Function<void()> cancelAndJoin;
    };
    keel::Mutex mtx;
    keel::Array<Entry> entries;
    void add(keel::Function<bool()> d, keel::Function<void()> cj) {
        keel::Array<keel::Function<void()>> reaped;
        {
            keel::LockGuard<keel::Mutex> lk(mtx);
            keel::usize w = 0u;
            for (keel::usize i = 0u; i < entries.size(); ++i) {
                if (entries[i].isDone && entries[i].isDone()) reaped.push_back(keel::move(entries[i].cancelAndJoin));
                else entries[w++] = keel::move(entries[i]);
            }
            entries.resize(w);
            entries.push_back(Entry{keel::move(d), keel::move(cj)});
        }
        for (auto &f : reaped) if (f) f();
    }
    void cancelAndJoinAll() noexcept {
        keel::Array<Entry> pending;
        { keel::LockGuard<keel::Mutex> lk(mtx); pending = keel::move(entries); entries.clear(); }
        for (auto &e : pending) if (e.cancelAndJoin) e.cancelAndJoin();
    }
};

inline ActiveTaskReg &globalTaskReg() noexcept { static ActiveTaskReg r; return r; }
inline void cancelAndJoinAllTasks() noexcept { globalTaskReg().cancelAndJoinAll(); }

template <typename T>
struct TaskShared {
    keel::Mutex mtx, joinMtx;
    keel::CondVar doneCv;
    keel::Atomic<bool> cancelFlag{false}, done{false};
    bool hasError = false, isTimer = false;
    Error err;
    T value{};
    keel::Thread thread;
    void joinThread() noexcept { keel::LockGuard<keel::Mutex> lk(joinMtx); if (thread.joinable()) thread.join(); }
    ~TaskShared() noexcept {
        cancelFlag.store(true, keel::MemoryOrder::Release);
        if (isTimer) joinThread();
        else { keel::LockGuard<keel::Mutex> lk(joinMtx); if (thread.joinable()) thread.detach(); }
    }
};

template <>
struct TaskShared<void> {
    keel::Mutex mtx, joinMtx;
    keel::CondVar doneCv;
    keel::Atomic<bool> cancelFlag{false}, done{false};
    bool hasError = false, isTimer = false;
    Error err;
    keel::Thread thread;
    void joinThread() noexcept { keel::LockGuard<keel::Mutex> lk(joinMtx); if (thread.joinable()) thread.join(); }
    ~TaskShared() noexcept {
        cancelFlag.store(true, keel::MemoryOrder::Release);
        if (isTimer) joinThread();
        else { keel::LockGuard<keel::Mutex> lk(joinMtx); if (thread.joinable()) thread.detach(); }
    }
};

template <typename T>
struct TaskHandle {
    keel::Arc<TaskShared<T>> shared;
    void cancel() noexcept { if (shared) shared->cancelFlag.store(true, keel::MemoryOrder::Release); }
    [[nodiscard]] bool isDone() const noexcept { return shared && shared->done.load(keel::MemoryOrder::Acquire); }
    T join() {
        shared->joinThread();
        keel::UniqueLock<keel::Mutex> lk(shared->mtx);
        while (!shared->done.load(keel::MemoryOrder::Acquire)) shared->doneCv.wait(lk);
        if (shared->hasError) {
            Error e = shared->err;
            if (!taskIsCancelled()) e.isCancelSignal = false;
#if KEEL_HAS_EXCEPTIONS
            throw e;
#else
            raiseError(e.id.as_ref(), e.message.as_ref());
#endif
        }
        return cloneVal(shared->value);
    }
};

template <>
struct TaskHandle<void> {
    keel::Arc<TaskShared<void>> shared;
    void cancel() noexcept { if (shared) shared->cancelFlag.store(true, keel::MemoryOrder::Release); }
    [[nodiscard]] bool isDone() const noexcept { return shared && shared->done.load(keel::MemoryOrder::Acquire); }
    void join() {
        shared->joinThread();
        keel::UniqueLock<keel::Mutex> lk(shared->mtx);
        while (!shared->done.load(keel::MemoryOrder::Acquire)) shared->doneCv.wait(lk);
        if (shared->hasError) {
            Error e = shared->err;
            if (!taskIsCancelled()) e.isCancelSignal = false;
#if KEEL_HAS_EXCEPTIONS
            throw e;
#else
            raiseError(e.id.as_ref(), e.message.as_ref());
#endif
        }
    }
};

template <typename Fn>
[[nodiscard]] inline auto taskSpawn(Fn &&fn) {
    using R = decltype(fn());
    auto shared = keel::make_arc<TaskShared<R>>();
    auto runTask = [f = keel::forward<Fn>(fn), shared]() mutable {
        CancelGuard cg(&shared->cancelFlag);
#if KEEL_HAS_EXCEPTIONS
        try {
            if constexpr (keel::IsSame<R, void>) {
                f();
            } else {
                R r = f();
                keel::LockGuard<keel::Mutex> lk(shared->mtx);
                shared->value = detachForSend(r);
            }
            keel::LockGuard<keel::Mutex> lk(shared->mtx);
            shared->hasError = false;
            shared->done.store(true, keel::MemoryOrder::Release);
        } catch (const Error &e) {
            keel::LockGuard<keel::Mutex> lk(shared->mtx);
            shared->err = e;
            shared->hasError = true;
            shared->done.store(true, keel::MemoryOrder::Release);
        } catch (const keel::Exception &e) {
            keel::LockGuard<keel::Mutex> lk(shared->mtx);
            shared->err = Error("nk:runtime_error", e.what());
            shared->hasError = true;
            shared->done.store(true, keel::MemoryOrder::Release);
        }
#else
        if constexpr (keel::IsSame<R, void>) { f(); }
        else { R r = f(); keel::LockGuard<keel::Mutex> lk(shared->mtx); shared->value = detachForSend(r); }
        shared->done.store(true, keel::MemoryOrder::Release);
#endif
        shared->doneCv.notify_all();
    };
#if defined(__wasi__) || (defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__))
    runTask();
#else
    auto th = keel::Thread::spawn(keel::move(runTask));
    if (!th.is_ok()) raiseError("task:spawn_failed", "Failed to spawn worker thread");
    shared->thread = keel::move(*th);
    globalTaskReg().add(
        [shared]() -> bool { return shared->done.load(keel::MemoryOrder::Acquire); },
        [shared]() { shared->cancelFlag.store(true, keel::MemoryOrder::Release); shared->joinThread(); });
#endif
    return TaskHandle<R>{shared};
}

template <typename Fn>
[[nodiscard]] inline TaskHandle<void> taskEvery(keel::f64 intervalSec, Fn &&fn) {
    if (keel::is_nan(intervalSec) || intervalSec <= 0.0)
        raiseError("task:invalid_timeout", "task.every intervalSec must be > 0");
    auto shared = keel::make_arc<TaskShared<void>>();
    shared->isTimer = true;
    const keel::u64 intervalNs = keel::max<keel::u64>(1000000ULL, keel::as<keel::u64>(intervalSec * 1.0e9));
    auto th = keel::Thread::spawn([f = keel::forward<Fn>(fn), shared, intervalNs]() mutable {
        CancelGuard cg(&shared->cancelFlag);
        while (!shared->cancelFlag.load(keel::MemoryOrder::Acquire)) {
            keel::u64 rem = intervalNs;
            constexpr keel::u64 kSlice = 5000000ULL;
            while (rem > 0u && !shared->cancelFlag.load(keel::MemoryOrder::Acquire)) {
                const keel::u64 st = rem < kSlice ? rem : kSlice;
                keel::sleep_ns(st);
                rem -= st;
            }
            if (shared->cancelFlag.load(keel::MemoryOrder::Acquire)) break;
#if KEEL_HAS_EXCEPTIONS
            try { f(); wakeUi(); } catch (...) { break; }
#else
            f(); wakeUi();
#endif
        }
        keel::LockGuard<keel::Mutex> lk(shared->mtx);
        shared->done.store(true, keel::MemoryOrder::Release);
        shared->doneCv.notify_all();
    });
    if (!th.is_ok()) raiseError("task:spawn_failed", "Failed to spawn timer thread");
    shared->thread = keel::move(*th);
    globalTaskReg().add(
        [shared]() -> bool { return shared->done.load(keel::MemoryOrder::Acquire); },
        [shared]() { shared->cancelFlag.store(true, keel::MemoryOrder::Release); shared->joinThread(); });
    return TaskHandle<void>{shared};
}

template <typename ElemGet, typename R, typename Fn>
inline void parMapExec(keel::usize n, ElemGet &&getEl, R *dst, Fn &&fn, keel::i64 maxWorkers) {
    if (n == 0u) return;
    keel::Atomic<bool> abortFlag{false};
    keel::Mutex errMtx;
    bool hasErr = false;
    keel::usize firstIdx = n;
    Error firstErr;
    keel::Atomic<bool> *parent = g_taskCancelFlag;
    auto runRange = [&](keel::usize begin, keel::usize end) {
        CancelGuard cg(&abortFlag);
        for (keel::usize i = begin; i < end; ++i) {
            if (abortFlag.load(keel::MemoryOrder::Acquire)) return;
            if (parent && parent->load(keel::MemoryOrder::Acquire)) {
                abortFlag.store(true, keel::MemoryOrder::Release);
                keel::LockGuard<keel::Mutex> lk(errMtx);
                if (!hasErr) { hasErr = true; firstIdx = i; firstErr = Error("task:cancelled", "Cancelled"); firstErr.isCancelSignal = true; }
                return;
            }
#if KEEL_HAS_EXCEPTIONS
            try {
                dst[i] = detachForSend(fn(getEl(i)));
            } catch (const Error &e) {
                abortFlag.store(true, keel::MemoryOrder::Release);
                keel::LockGuard<keel::Mutex> lk(errMtx);
                if (!hasErr || i < firstIdx) { hasErr = true; firstIdx = i; firstErr = e; }
                return;
            } catch (const keel::Exception &e) {
                abortFlag.store(true, keel::MemoryOrder::Release);
                keel::LockGuard<keel::Mutex> lk(errMtx);
                if (!hasErr || i < firstIdx) { hasErr = true; firstIdx = i; firstErr = Error("nk:runtime_error", e.what()); }
                return;
            }
#else
            dst[i] = detachForSend(fn(getEl(i)));
#endif
        }
    };
#if defined(__wasi__) || defined(__EMSCRIPTEN__)
    keel::unused(maxWorkers);
    runRange(0u, n);
#else
    const keel::usize mw = maxWorkers > 0 ? keel::as<keel::usize>(maxWorkers) : 0u;
    keel::parallel_for(n, 1u, runRange, mw);
#endif
    if (hasErr) {
        if (!taskIsCancelled()) firstErr.isCancelSignal = false;
#if KEEL_HAS_EXCEPTIONS
        throw firstErr;
#else
        raiseError(firstErr.id.as_ref(), firstErr.message.as_ref());
#endif
    }
}

template <typename T, typename Fn>
[[nodiscard]] inline auto parMap(const Tensor<T> &src, Fn &&fn, keel::i64 workers = 0) {
    using R = decltype(fn(src.raw()[0]));
    Tensor<T> det = detachForSend(src);
    const keel::usize n = det.numel();
    Tensor<R> out;
    out.dims = det.dims.clone();
    out.explicitRank = det.explicitRank;
    out.storage = keel::make_arc<TensorStorage<R>>();
    out.storage->data.resize(n);
    parMapExec(n, [&](keel::usize i) -> T { return cloneVal(det.raw()[i]); }, out.rawMut(), fn, workers);
    return out;
}

template <typename T, typename Fn>
[[nodiscard]] inline auto parMap(const Range<T> &src, Fn &&fn, keel::i64 workers = 0) {
    using R = decltype(fn(src.at0(0u)));
    const keel::usize n = src.numel();
    Tensor<R> out;
    out.dims.clear();
    out.dims.push_back(1u);
    out.dims.push_back(n);
    out.explicitRank = 2u;
    out.storage = keel::make_arc<TensorStorage<R>>();
    out.storage->data.resize(n);
    parMapExec(n, [&](keel::usize i) -> T { return src.at0(i); }, out.rawMut(), fn, workers);
    return out;
}

template <typename T, typename Fn>
[[nodiscard]] inline auto parMap(const List<T> &src, Fn &&fn, keel::i64 workers = 0) {
    using R = decltype(fn(src.storage->items[0]));
    List<T> det = detachForSend(src);
    const keel::usize n = det.len();
    List<R> out;
    out.storage->items.resize(n);
    parMapExec(n, [&](keel::usize i) -> T { return cloneVal(det.storage->items[i]); }, out.storage->items.data(), fn, workers);
    return out;
}

} // namespace numkit::nk_lang::rt
