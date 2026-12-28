// src/vm/vm_task.hpp
// Thread-safe use("task") payloads (Channel, Mutex, Handle) and worker helpers.
#pragma once

#include <keel/atomic.h>
#include <keel/mpmc_ring.h>
#include <keel/sync.h>
#include <keel/thread.h>
#include "vm/payloads.hpp"
#include <numkit/nk_lang/lang.hpp>

namespace numkit::nk_lang {

struct CompiledProgram;

struct TaskChannelState
{
    keel::i64 capacity = 0;
    keel::MpmcRing<Value> ring;
    keel::Atomic<bool> closed{false};
    keel::Atomic<keel::u32> waitingSenders{0u};
    keel::Atomic<keel::u32> waitingReceivers{0u};
    keel::Mutex waitMtx;
    keel::CondVar notEmptyCv;
    keel::CondVar notFullCv;
    // Rendezvous state (used only when capacity == 0)
    bool hasRendezvousItem = false;
    bool rendezvousTaken = false;
    Value rendezvousVal;
    keel::u32 rdvWaitReceivers = 0u;
    keel::u32 rdvWaitSenders = 0u;
    keel::CondVar rdvTakenCv;
    EventWakeFn wakeFn = nullptr;
    void *wakeCtx = nullptr;

    explicit TaskChannelState(keel::i64 cap, EventWakeFn wfn, void *wctx);
    void send(const Value &v);
    bool trySend(const Value &v);
    bool sendTimeout(const Value &v, keel::f64 seconds);
    Value recv();
    Value tryRecv();
    Value recvTimeout(keel::f64 seconds);
    void close() noexcept;
    [[nodiscard]] bool isClosed() const noexcept { return closed.load(keel::MemoryOrder::Acquire); }
};

struct TaskChannelPayload final : BasePayload
{
    TypeId elemType = kTypeAny;
    keel::Arc<TaskChannelState> state;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::TaskChannel; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "task.Channel"; }
};

struct TaskMutexState
{
    keel::Mutex mtx;
    Value value;
};

struct TaskMutexPayload final : BasePayload
{
    TypeId innerType = kTypeAny;
    keel::Arc<TaskMutexState> state;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::TaskMutex; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "task.Mutex"; }
};

struct TaskShared
{
    keel::Mutex mtx;
    keel::Mutex joinMtx;
    keel::CondVar doneCv;
    keel::Atomic<bool> cancelFlag{false};
    keel::Atomic<bool> done{false};
    bool joined = false;
    bool hasError = false;
    bool isTimer = false;
    Value resultOrErr;
    keel::Arc<const CompiledProgram> progKeepAlive;
    keel::Thread thread;

    ~TaskShared() noexcept;
    void cancel() noexcept;
    void joinThread() noexcept;
    Value join();
};

struct TaskRegistry
{
    keel::Mutex mtx;
    keel::Array<keel::Arc<TaskShared>> active;

    void track(keel::Arc<TaskShared> shared);
    void cancelAndJoinAll() noexcept;
};

struct TaskHandlePayload final : BasePayload
{
    TypeId retType = kTypeVoid;
    keel::Arc<TaskShared> shared;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::TaskHandle; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "task.Handle"; }
};

[[nodiscard]] Value makeTaskChannel(TypeId elemType, keel::i64 capacity, EventWakeFn wakeFn, void *wakeCtx);
[[nodiscard]] Value makeTaskMutex(TypeId innerType, const Value &initial);
[[nodiscard]] Value makeTaskHandle(TypeId retType, keel::Arc<TaskShared> shared);
[[nodiscard]] Value detachValueForSend(const Value &v, keel::Allocator *alloc = nullptr);
[[nodiscard]] bool denseNeedsSendDetach(const Value &v) noexcept;

[[nodiscard]] keel::Atomic<bool> *currentWorkerCancelFlag() noexcept;
[[nodiscard]] bool currentWorkerIsCancelled() noexcept;
void markInFlightCancelSignal(bool active) noexcept;
[[nodiscard]] bool consumeInFlightCancelSignal() noexcept;
void setInFlightErrorValue(const Value &errVal, bool isCancel) noexcept;
[[nodiscard]] bool consumeInFlightErrorValue(Value &outErrVal, bool &outIsCancel) noexcept;
void clearInFlightErrorState() noexcept;
void checkWorkerCancel();
keel::Mutex &globalOutputMutex() noexcept;
keel::Mutex &globalCallbackMutex() noexcept;

struct WorkerCancelGuard
{
    keel::Atomic<bool> *prev = nullptr;
    explicit WorkerCancelGuard(keel::Atomic<bool> *flag) noexcept;
    ~WorkerCancelGuard() noexcept;
};

} // namespace numkit::nk_lang
