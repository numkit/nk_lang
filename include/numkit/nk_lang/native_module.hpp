#pragma once
// include/numkit/nk_lang/native_module.hpp
//
// First-class typed native C++ module registration for `.nk` `use("<name>")`.

#include <keel/array.h>
#include <keel/core.h>
#include <keel/function.h>
#include <keel/hash_map.h>
#include <keel/ref.h>
#include <keel/smart_ptr.h>
#include <keel/string.h>
#include <numkit/value/value.hpp>

namespace numkit {
class Engine;
} // namespace numkit

namespace numkit::nk_lang {

class TypePool;
using TypeId = keel::u32;

using NativeModuleFn = keel::Function<Value(keel::ArrayRef<Value> args)>;

class NativeCallContext;
using NativeContextFn = keel::Function<Value(NativeCallContext &ctx)>;

using NativeArgCheckFn = keel::String (*)(const TypePool &types, keel::ArrayRef<TypeId> boundParamTypes);

/// Base class for opaque native handle objects exposed by pluggable `.nk` libraries.
class NativeHandleObject
{
public:
    virtual ~NativeHandleObject() = default;
    [[nodiscard]] virtual keel::StringRef typeTag() const noexcept = 0;
};

struct NativeStructFieldDef
{
    keel::String name;
    keel::String typeText;
};

struct NativeStructDef
{
    keel::String name;
    keel::Array<NativeStructFieldDef> fields;
};

struct NativeFnParam
{
    keel::String name;
    keel::String typeText;
    bool optional = false;
    bool allowShortEnumTag = false;
};

struct NativeFnDef
{
    keel::String name;
    keel::Array<NativeFnParam> params;
    keel::String returnTypeText;
    bool isPure = false;
    bool acceptsTrailingBlock = false;
    bool acceptsOpenNamedOpts = false;
    NativeArgCheckFn argCheck = nullptr;
    NativeModuleFn callback;
    NativeContextFn contextCallback;
};

struct NativeOpaqueTypeDef
{
    keel::String name;
    keel::Array<NativeStructFieldDef> fields;
    keel::Array<NativeFnDef> methods;

    [[nodiscard]] const NativeFnDef *findMethod(keel::StringRef methodName) const noexcept;
};

struct NativeModuleDef
{
    keel::String name;
    keel::Array<NativeStructDef> structs;
    keel::Array<NativeOpaqueTypeDef> opaqueTypes;
    keel::Array<NativeFnDef> functions;

    [[nodiscard]] const NativeFnDef *findFn(keel::StringRef fnName) const noexcept;
    [[nodiscard]] keel::Array<const NativeFnDef *> findFns(keel::StringRef fnName) const;
    [[nodiscard]] const NativeStructDef *findStruct(keel::StringRef structName) const noexcept;
    [[nodiscard]] const NativeOpaqueTypeDef *findOpaqueType(keel::StringRef typeName) const noexcept;
};

struct NativeFieldValue
{
    keel::StringRef name;
    Value value;
};

struct NativeDictEntry
{
    Value key;
    Value value;
};

/// Construct a `.nk` struct instance value from named field values.
[[nodiscard]] Value makeNativeStruct(keel::StringRef structName,
                                     keel::ArrayRef<NativeFieldValue> fields);

/// Construct a `.nk` opaque handle value backed by a `NativeHandleObject`.
[[nodiscard]] Value makeNativeHandle(keel::StringRef qualifiedTag,
                                     keel::Arc<NativeHandleObject> obj);

/// Extract the underlying `NativeHandleObject` from `v`, or `nullptr` if tag mismatches.
[[nodiscard]] NativeHandleObject *tryNativeHandle(const Value &v,
                                                  keel::StringRef expectedTag = {}) noexcept;

/// Construct a `.nk` `list<T>` value from owned elements.
[[nodiscard]] Value makeNativeList(keel::Array<Value> items);

/// Construct a `.nk` `dict<K, V>` value from key/value pairs.
[[nodiscard]] Value makeNativeDict(keel::ArrayRef<NativeDictEntry> entries);

/// Rich VM call context passed to `NativeContextFn` callbacks without exposing private VM headers.
class NativeCallContext
{
public:
    class Impl;
    explicit NativeCallContext(Impl &impl) noexcept : impl_(&impl) {}

    [[nodiscard]] Engine &engine() noexcept;
    [[nodiscard]] keel::u64 callSiteId();
    void resetCallSiteCounters() noexcept;

    [[nodiscard]] Value selfValue() const noexcept;
    [[nodiscard]] keel::usize argCount() const noexcept;
    [[nodiscard]] keel::ArrayRef<Value> args() const noexcept;
    [[nodiscard]] keel::ArrayRef<keel::String> argNames() const noexcept;
    [[nodiscard]] const Value *findNamedArg(keel::StringRef name) const noexcept;
    [[nodiscard]] const Value *posOrNamedArg(keel::usize posIdx, keel::StringRef name) const noexcept;
    [[nodiscard]] const Value *trailingBlock() const noexcept;

    [[nodiscard]] bool isCallableValue(const Value &v) const noexcept;
    Value invokeClosure(const Value &fnVal, keel::ArrayRef<Value> cbArgs = {});

    [[nodiscard]] bool isBorrowRef(const Value &v) const noexcept;
    [[nodiscard]] Value readBorrow(const Value &refOrVal) const;
    void writeBorrow(const Value &refVal, Value newVal);

    [[nodiscard]] bool isStructValue(const Value &v) const noexcept;
    [[nodiscard]] bool hasStructField(const Value &v, keel::StringRef fieldName) const noexcept;
    [[nodiscard]] bool tryReadStructField(const Value &v, keel::StringRef fieldName, Value &outVal) const;
    [[nodiscard]] bool hasStructMethod(const Value &targetOrRef, keel::StringRef methodName) const noexcept;
    Value invokeStructMethod(const Value &targetOrRef, keel::StringRef methodName,
                             keel::ArrayRef<Value> mArgs = {});

    [[nodiscard]] keel::StringRef tryEnumVariantName(const Value &v) const noexcept;
    [[nodiscard]] keel::String extractOptName(const Value &v) const;
    [[nodiscard]] keel::f64 readF64Value(const Value &v) const;
    [[nodiscard]] keel::i64 readI64Value(const Value &v) const;
    [[nodiscard]] keel::u64 readU64Value(const Value &v) const;
    [[nodiscard]] keel::usize sequenceLength(const Value &seq) const noexcept;
    [[nodiscard]] Value getElement(const Value &seq, keel::usize idx0) const;
    [[nodiscard]] Value makeStringValue(keel::StringRef s) const;

private:
    Impl *impl_ = nullptr;
};

/// Fluent builder for registering typed host modules consumed via `m = use("<name>")`.
class NativeModuleBuilder
{
public:
    explicit NativeModuleBuilder(keel::StringRef moduleName);

    NativeModuleBuilder &structType(keel::StringRef name,
                                    keel::ArrayRef<NativeStructFieldDef> fields);

    NativeModuleBuilder &opaqueType(NativeOpaqueTypeDef &&def);

    NativeModuleBuilder &fn(keel::StringRef name,
                            keel::StringRef retTypeText,
                            NativeModuleFn callback,
                            bool isPure = false);

    NativeModuleBuilder &fn1(keel::StringRef name,
                             keel::StringRef p0Name,
                             keel::StringRef p0TypeText,
                             keel::StringRef retTypeText,
                             NativeModuleFn callback,
                             bool isPure = false);

    NativeModuleBuilder &fn2(keel::StringRef name,
                             keel::StringRef p0Name,
                             keel::StringRef p0TypeText,
                             keel::StringRef p1Name,
                             keel::StringRef p1TypeText,
                             keel::StringRef retTypeText,
                             NativeModuleFn callback,
                             bool isPure = false);

    NativeModuleBuilder &fnN(keel::StringRef name,
                             keel::ArrayRef<NativeFnParam> params,
                             keel::StringRef retTypeText,
                             NativeModuleFn callback,
                             bool isPure = false);

    NativeModuleBuilder &fnDef(NativeFnDef &&def);

    [[nodiscard]] NativeModuleDef build();

private:
    NativeModuleDef def_;
};

/// Register (or replace) a typed native module on `engine`.
void registerNativeModule(Engine &engine, NativeModuleDef &&mod);

/// Remove a previously registered typed native module from `engine`.
void unregisterNativeModule(Engine &engine, keel::StringRef moduleName);

/// Return pointer to the per-`Engine` native module registry (or `nullptr` if backend not installed).
[[nodiscard]] const keel::HashMap<keel::String, NativeModuleDef> *registeredNativeModules(const Engine &engine) noexcept;

} // namespace numkit::nk_lang
