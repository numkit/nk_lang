// src/vm/vm_ffi.hpp
// Runtime use("ffi") payloads (Lib, Ptr, CPtr, BoundFn, Callback) retaining Arc<DynLib>.
#pragma once

#include <keel/dynlib.h>
#include <keel/sync.h>
#include "vm/payloads.hpp"
#include "vm/ffi_abi.hpp"

namespace numkit::nk_lang {

struct DynLibHolder
{
    keel::Mutex mtx;
    keel::DynLib lib;
    bool open = false;
    keel::String path;
};

struct FfiLibPayload final : BasePayload
{
    keel::Arc<DynLibHolder> holder;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::FfiLib; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "ffi.Lib"; }
};

struct FfiPtrPayload final : BasePayload
{
    void *ptr = nullptr;
    TypeId pointeeTy = kTypeInvalid;
    bool isConst = false;
    Value keepAliveVal;
    keel::String keepAliveStr;
    keel::Array<keel::u8> tempBytes;
    bool hasStructWriteBack = false;
    TypeId structElemTy = kTypeInvalid;
    keel::Arc<ElemBuffer> writeBackBuf;
    keel::Arc<FfiStructLayout> writeBackLayout;

    void syncWriteBack(const TypePool *pool) const;
    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::FfiPtr; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "ffi.Ptr"; }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
};

struct FfiBoundFnPayload final : BasePayload
{
    keel::Arc<DynLibHolder> libHolder;
    void *fnPtr = nullptr;
    keel::String symbol;
    keel::Arc<FfiSignature> sig;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::FfiBoundFn; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "ffi.BoundFn"; }
};

struct FfiCallbackState
{
    keel::u32 slotIndex = 0xFFFFFFFFu;
    void *codePtr = nullptr;
    keel::Atomic<bool> closed{false};
    void close() noexcept;
    ~FfiCallbackState() noexcept { close(); }
};

struct FfiCallbackPayload final : BasePayload
{
    TypeId fnTypeId = kTypeInvalid;
    keel::Arc<FfiCallbackState> state;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::FfiCallback; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "ffi.Callback"; }
};

[[nodiscard]] Value makeFfiPtr(void *ptr, TypeId pointeeTy = kTypeInvalid, bool isConst = false);
[[nodiscard]] bool ffiExtractPtr(const Value &v, void *&outPtr) noexcept;
[[nodiscard]] bool ffiPtrEqual(const Value &a, const Value &b) noexcept;
[[nodiscard]] bool isHeapDense(const Value &v) noexcept;
[[nodiscard]] bool denseNeedsFfiCopy(const Value &v) noexcept;
void detachDenseValue(Value &v);

} // namespace numkit::nk_lang
