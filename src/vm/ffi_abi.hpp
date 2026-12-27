// src/vm/ffi_abi.hpp
// Cross-platform C-ABI layout calculator, native call trampoline, and callback slots (no libffi / no RWX).
#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/function.h>
#include <keel/smart_ptr.h>
#include <numkit/nk_lang/sema_types.hpp>
#include <numkit/value/value.hpp>

namespace numkit::nk_lang {

enum class FfiArgKind : keel::u8 {
    Void, Bool, I8, I16, I32, I64, U8, U16, U32, U64,
    F32, F64, C32, C64, Ptr, Callback, PodStruct, FixedMat,
};

struct FfiStructFieldLayout
{
    keel::String name;
    TypeId typeId = kTypeInvalid;
    FfiArgKind kind = FfiArgKind::Void;
    keel::usize offset = 0u;
    keel::usize size = 0u;
    keel::usize align = 1u;
    TypeId elemTypeId = kTypeInvalid;
    FfiArgKind elemKind = FfiArgKind::Void;
    keel::usize elemCount = 0u;
    keel::usize elemSize = 0u;
    keel::SmallArray<keel::usize, 4> matDims;
};

struct FfiStructLayout
{
    TypeId typeId = kTypeInvalid;
    keel::usize size = 0u;
    keel::usize align = 1u;
    keel::Array<FfiStructFieldLayout> fields;
};

struct FfiTypeDesc
{
    FfiArgKind kind = FfiArgKind::Void;
    TypeId typeId = kTypeInvalid;
    keel::usize size = 0u;
    keel::usize align = 1u;
    keel::Arc<FfiStructLayout> structLayout;
    keel::Arc<struct FfiSignature> cbSig;
    TypeId elemTypeId = kTypeInvalid;
    FfiArgKind elemKind = FfiArgKind::Void;
    keel::usize elemCount = 0u;
    keel::usize elemSize = 0u;
    keel::SmallArray<keel::usize, 4> matDims;
};

struct FfiSignature
{
    TypeId fnTypeId = kTypeInvalid;
    FfiTypeDesc ret;
    keel::Array<FfiTypeDesc> params;
};

using FfiCallbackInvoker = keel::Function<Value(keel::ArrayRef<Value>)>;

[[nodiscard]] FfiStructLayout computeFfiStructLayout(const TypePool &pool, TypeId structTy);
[[nodiscard]] keel::Arc<FfiSignature> buildFfiSignature(const TypePool &pool, TypeId fnTy);

void packPodStruct(const TypePool &pool, const FfiStructLayout &layout,
                     const Value &val, keel::u8 *dst);
[[nodiscard]] Value unpackPodStruct(const TypePool &pool, const FfiStructLayout &layout,
                                      const keel::u8 *src);

[[nodiscard]] Value ffiCallNative(const FfiSignature &sig, void *fnPtr,
                                    keel::ArrayRef<Value> args, const TypePool &pool);

struct FfiCallbackSlot
{
    keel::u32 index = 0xFFFFFFFFu;
    void *codePtr = nullptr;
};

[[nodiscard]] FfiCallbackSlot ffiAllocCallbackSlot(keel::Arc<FfiSignature> sig,
                                                       const TypePool *pool,
                                                       FfiCallbackInvoker invoker);
void ffiReleaseCallbackSlot(keel::u32 slotIndex) noexcept;

// Internal helpers shared with nk_ffi_abi_sysv64.cpp
void ffiWriteScalarBytes(FfiArgKind k, const Value &v, keel::u8 *dst);
[[nodiscard]] Value ffiReadScalarBytes(const FfiTypeDesc &d, const keel::u8 *src, const TypePool &pool);
[[nodiscard]] Value ffiCallSysV64(const FfiSignature &sig, void *fnPtr,
                                    keel::ArrayRef<Value> args, const TypePool &pool);
[[nodiscard]] FfiCallbackSlot ffiAllocSysV64Callback(keel::Arc<FfiSignature> sig,
                                                         const TypePool *pool,
                                                         FfiCallbackInvoker invoker);
void ffiReleaseSysV64Callback(keel::u32 slotIndex) noexcept;

} // namespace numkit::nk_lang
