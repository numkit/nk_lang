// src/vm/payloads.hpp
// Runtime NativePayload representations for .nk types stored inside numkit::Value.
#pragma once

#include <keel/array.h>
#include <keel/core.h>
#include <keel/small_array.h>
#include <keel/smart_ptr.h>
#include <keel/hash_map.h>
#include <keel/io.h>
#include <keel/string.h>
#include <numkit/nk_lang/native_module.hpp>
#include <numkit/nk_lang/sema_types.hpp>
#include <numkit/engine/types.hpp>
#include <numkit/sys/vfs.hpp>
#include <numkit/value/error.hpp>
#include <numkit/value/object.hpp>
#include <numkit/value/value.hpp>

namespace numkit::nk_lang {

enum class PayloadTag : keel::u8 {
    Struct, Enum, ErrorVal, Range, List, Dict, Box, Iter, Closure, BoxedMat, IoFile, NativeHandle,
    TaskHandle, TaskChannel, TaskMutex, FfiLib, FfiPtr, FfiBoundFn, FfiCallback,
};

struct BasePayload : NativePayload
{
    [[nodiscard]] virtual PayloadTag tag() const noexcept = 0;
};

struct NativeHandlePayload final : BasePayload
{
    keel::String qualifiedTag;
    keel::Arc<NativeHandleObject> obj;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::NativeHandle; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *) const override
    {
        auto cp = keel::make_arc<NativeHandlePayload>();
        cp->qualifiedTag = qualifiedTag.clone();
        cp->obj = obj;
        return cp;
    }
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return qualifiedTag.as_ref(); }
};

[[nodiscard]] const BasePayload *tryPayload(const Value &v) noexcept;
[[nodiscard]] BasePayload *tryPayloadMut(Value &v) noexcept;
[[nodiscard]] PayloadTag payloadTag(const Value &v, bool &ok) noexcept;

// ── Struct (COW value semantics) ─────────────────────────────────────────
struct StructStorage
{
    keel::Array<Value> fields;
    keel::u32 borrowPinCount = 0u;
};

struct StructInstancePayload final : BasePayload
{
    TypeId typeId = kTypeInvalid;
    keel::String structName;
    keel::Arc<const keel::Array<keel::String>> fieldNames;
    keel::Arc<StructStorage> storage;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::Struct; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return structName.as_ref(); }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
    void detach(keel::Allocator *alloc = nullptr);
    [[nodiscard]] keel::i32 findFieldIndex(keel::StringRef name) const noexcept;
    [[nodiscard]] Value getField(keel::StringRef name) const;
    void setField(keel::StringRef name, const Value &val, keel::Allocator *alloc = nullptr);
};

[[nodiscard]] Value makeStruct(TypeId typeId, keel::StringRef name,
                                 keel::Arc<const keel::Array<keel::String>> fieldNames,
                                 keel::Array<Value> fields, keel::Allocator *alloc = nullptr);

// ── Enum<IntType> (immutable value) ──────────────────────────────────────
struct EnumPayload final : BasePayload
{
    TypeId typeId = kTypeInvalid;
    keel::String enumName;
    keel::String variantName;
    TypeId underlyingIntType = kTypeI32;
    keel::i64 signedVal = 0;
    keel::u64 unsignedBits = 0ULL;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::Enum; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return enumName.as_ref(); }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] Value underlyingValue() const;
};

[[nodiscard]] Value makeEnum(TypeId typeId, keel::StringRef enumName, keel::StringRef variantName,
                               TypeId intType, keel::i64 sVal, keel::u64 uBits, keel::Allocator *alloc = nullptr);

// ── Error struct (value) ─────────────────────────────────────────────────
struct ErrorPayload final : BasePayload
{
    keel::String id;
    keel::String message;
    keel::String file;
    keel::i64 line = 0;
    Value stackList;
    bool isCancelSignal = false;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::ErrorVal; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "Error"; }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
};

[[nodiscard]] Value makeErrorValue(const Error &err, keel::ArrayRef<CallStackFrame> stack,
                                     bool isCancel = false, keel::Allocator *alloc = nullptr);
[[nodiscard]] Error errorValueToException(const Value &errVal);

// ── Range<i64 | f64> (lazy 24-byte semantics) ────────────────────────────
struct RangePayload final : BasePayload
{
    bool isFloat = false;
    keel::i64 iStart = 0, iStep = 1, iStop = -1;
    keel::f64 fStart = 0.0, fStep = 1.0, fStop = -1.0;
    keel::i64 len = 0;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::Range; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "range"; }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] Value at1Based(keel::i64 k) const;
    [[nodiscard]] Value sliceByRange(const RangePayload &sub, keel::Allocator *alloc = nullptr) const;
    [[nodiscard]] Value toMat(keel::Allocator *alloc = nullptr) const;
};

[[nodiscard]] Value makeIntRange(keel::i64 start, keel::i64 step, keel::i64 stop, keel::Allocator *alloc = nullptr);
[[nodiscard]] Value makeFloatRange(keel::f64 start, keel::f64 step, keel::f64 stop, keel::Allocator *alloc = nullptr);

// ── List<T> (COW 1D array with borrowPinCount) ───────────────────────────
struct ListStorage
{
    TypeId elemType = kTypeAny;
    keel::Array<Value> items;
    keel::u32 borrowPinCount = 0u;
};

struct ListPayload final : BasePayload
{
    keel::Arc<ListStorage> storage;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::List; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "list"; }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
    void detach(keel::Allocator *alloc = nullptr);
    void ensureUnpinned(keel::StringRef op) const;
    void push(const Value &v, keel::Allocator *alloc = nullptr);
    Value pop(keel::Allocator *alloc = nullptr);
    void insert(keel::i64 idx1, const Value &v, keel::Allocator *alloc = nullptr);
    Value removeAt(keel::i64 idx1, keel::Allocator *alloc = nullptr);
    void swap(keel::i64 i1, keel::i64 j1, keel::Allocator *alloc = nullptr);
    void clear(keel::Allocator *alloc = nullptr);
};

[[nodiscard]] Value makeList(TypeId elemType, keel::Array<Value> items, keel::Allocator *alloc = nullptr);

// ── Dict<K, V> (COW insertion-ordered map with borrowPinCount) ───────────
struct DictEntry
{
    Value key;
    Value val;
    keel::u64 hash = 0ULL;
    bool alive = false;
};

struct DictStorage
{
    TypeId keyType = kTypeAny;
    TypeId valType = kTypeAny;
    keel::u32 borrowPinCount = 0u;
    keel::usize liveCount = 0u;
    keel::Array<DictEntry> entries;
    keel::HashMap<keel::u64, keel::SmallArray<keel::u32, 2>> buckets;

    [[nodiscard]] keel::i32 findSlot(const Value &key, keel::u64 h) const;
    void rebuildBuckets();
};

struct DictPayload final : BasePayload
{
    keel::Arc<DictStorage> storage;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::Dict; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "dict"; }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
    void detach(keel::Allocator *alloc = nullptr);
    [[nodiscard]] bool has(const Value &key) const;
    [[nodiscard]] Value getOpt(const Value &key) const;
    [[nodiscard]] Value getRequired(const Value &key) const;
    void set(const Value &key, const Value &val, keel::Allocator *alloc = nullptr);
    bool remove(const Value &key, keel::Allocator *alloc = nullptr);
    void clear(keel::Allocator *alloc = nullptr);
    [[nodiscard]] Value keys(keel::Allocator *alloc = nullptr) const;
    [[nodiscard]] Value values(keel::Allocator *alloc = nullptr) const;
};

[[nodiscard]] Value makeDict(TypeId keyType, TypeId valType, keel::Allocator *alloc = nullptr);

// ── Box<T> (single-threaded shared mutable cell) ─────────────────────────
struct BoxCell
{
    Value value;
    keel::u32 borrowPinCount = 0u;
};

struct BoxPayload final : BasePayload
{
    TypeId innerType = kTypeAny;
    keel::Arc<BoxCell> cell;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::Box; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "box"; }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
};

[[nodiscard]] Value makeBox(TypeId innerType, const Value &initial, keel::Allocator *alloc = nullptr);

// ── BoxedMat (mat<Struct>, mat<any>, mat<mat<T>>, ...) ───────────────────
struct ElemBuffer
{
    keel::Array<Value> elems;
    keel::u32 borrowPinCount = 0u;
};

struct BoxedMatPayload final : BasePayload
{
    TypeId elemType = kTypeAny;
    keel::String elemTypeName;
    keel::SmallArray<keel::usize, 4> dims;
    keel::u8 explicitRank = 2u;
    keel::Arc<ElemBuffer> buf;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::BoxedMat; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "nk_mat"; }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
    void detach(keel::Allocator *alloc = nullptr);
    [[nodiscard]] keel::usize numel() const noexcept;
    [[nodiscard]] keel::usize dim(keel::usize axis0) const noexcept;
};

[[nodiscard]] Value makeBoxedMat(TypeId elemType, keel::StringRef elemName,
                                   keel::ArrayRef<keel::usize> dims, keel::u8 explicitRank,
                                   keel::Array<Value> elems, keel::Allocator *alloc = nullptr);

// ── Iter<T> (single-pass shared cursor) ──────────────────────────────────
enum class IterKind : keel::u8 {
    Range, List, Mat1D, MatCol, MatRow, MatSlice, Utf8Chars, Utf8CharIndices, FileLines,
};

struct IterCursor
{
    IterKind kind = IterKind::Range;
    Value source;
    keel::i64 pos = 0;
    keel::i64 total = 0;
    keel::usize sliceDim = 1u;
    keel::usize bytePos = 0u;
    keel::String text;
    [[nodiscard]] Value next(keel::Allocator *alloc = nullptr);
};

struct IterPayload final : BasePayload
{
    TypeId elemType = kTypeAny;
    keel::Arc<IterCursor> cursor;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::Iter; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "iter"; }
};

[[nodiscard]] Value makeIter(TypeId elemType, keel::Arc<IterCursor> cursor, keel::Allocator *alloc = nullptr);

// ── Closure / first-class .nk fn value ───────────────────────────────────
struct CaptureSlot { Value value; };

struct ClosurePayload final : BasePayload
{
    keel::u32 chunkId = kInvalidId;
    TypeId fnTypeId = kTypeInvalid;
    keel::String debugName;
    keel::Array<keel::Arc<CaptureSlot>> captures;

    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::Closure; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "fn"; }
    [[nodiscard]] keel::String formatDisplay(keel::Allocator *alloc = nullptr) const override;
};

[[nodiscard]] Value makeClosure(keel::u32 chunkId, TypeId fnTypeId, keel::StringRef name,
                                  keel::Array<keel::Arc<CaptureSlot>> captures, keel::Allocator *alloc = nullptr);

// ── io.File handle ───────────────────────────────────────────────────────
struct IoFileState
{
    bool isOpen = false;
    bool writable = false;
    bool binary = false;
    bool appendMode = false;
    bool dirty = false;
    sys::VirtualFS *vfs = nullptr;
    keel::String path;
    keel::String mode;
    keel::String readBuf;
    keel::usize readPos = 0u;
    keel::String writeBuf;
    void flushToDisk();
    void close();
};

struct IoFilePayload final : BasePayload
{
    keel::Arc<IoFileState> file;
    [[nodiscard]] PayloadTag tag() const noexcept override { return PayloadTag::IoFile; }
    [[nodiscard]] keel::Arc<NativePayload> clone(keel::Allocator *alloc = nullptr) const override;
    [[nodiscard]] keel::StringRef concreteClassName() const noexcept override { return "io.File"; }
};

[[nodiscard]] Value makeIoFile(keel::Arc<IoFileState> st, keel::Allocator *alloc = nullptr);

// ── Shared hashing & structural equality helpers ─────────────────────────
[[nodiscard]] keel::u64 hashValue(const Value &v);
[[nodiscard]] bool valuesEqualScalar(const Value &a, const Value &b);
[[nodiscard]] bool valuesEqualNaN(const Value &a, const Value &b);
[[nodiscard]] keel::String formatValue(const Value &v, bool debugRepr = false);
[[nodiscard]] keel::i64 requireI64Index(const Value &v, keel::StringRef ctx);

// ── Typed Value element/scalar helpers (nk_value_helpers.cpp) ────────────
[[nodiscard]] Dims makeDims(keel::ArrayRef<keel::usize> shape) noexcept;
[[nodiscard]] keel::usize logicalDim(const Dims &d, keel::usize axis0) noexcept;
[[nodiscard]] bool isDouble(const Value &v) noexcept;
[[nodiscard]] bool isSingle(const Value &v) noexcept;
[[nodiscard]] keel::f64 readF64(const Value &v);
[[nodiscard]] keel::f32 readF32(const Value &v);
[[nodiscard]] keel::c64 readC64(const Value &v);
[[nodiscard]] keel::c32 readC32(const Value &v);
[[nodiscard]] keel::i64 readI64(const Value &v);
[[nodiscard]] keel::u64 readU64(const Value &v);
[[nodiscard]] Value makeStr(keel::StringRef s, keel::Allocator *alloc = nullptr);
[[nodiscard]] Value getElem(const Value &v, keel::usize i);
void setElem(Value &v, keel::usize i, const Value &elem);
void writePinnedElem(void *rawBuf, ValueType vt, keel::usize i, const Value &elem);

} // namespace numkit::nk_lang
