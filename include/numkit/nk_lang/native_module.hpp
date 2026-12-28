#pragma once
// include/numkit/nk_lang/native_module.hpp
//
// First-class typed native C++ module registration for `.nk` `use("<name>")`.

#include <keel/array.h>
#include <keel/core.h>
#include <keel/function.h>
#include <keel/ref.h>
#include <keel/string.h>
#include <numkit/value/value.hpp>

namespace numkit {
class Engine;
} // namespace numkit

namespace numkit::nk_lang {

using NativeModuleFn = keel::Function<Value(keel::ArrayRef<Value> args)>;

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
};

struct NativeFnDef
{
    keel::String name;
    keel::Array<NativeFnParam> params;
    keel::String returnTypeText;
    bool isPure = false;
    NativeModuleFn callback;
};

struct NativeModuleDef
{
    keel::String name;
    keel::Array<NativeStructDef> structs;
    keel::Array<NativeFnDef> functions;

    [[nodiscard]] const NativeFnDef *findFn(keel::StringRef fnName) const noexcept;
    [[nodiscard]] const NativeStructDef *findStruct(keel::StringRef structName) const noexcept;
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

/// Construct a `.nk` struct instance value from named field values for a native module return value.
[[nodiscard]] Value makeNativeStruct(keel::StringRef structName,
                                     keel::ArrayRef<NativeFieldValue> fields);

/// Construct a `.nk` `list<T>` value from owned elements for a native module return value.
[[nodiscard]] Value makeNativeList(keel::Array<Value> items);

/// Construct a `.nk` `dict<K, V>` value from key/value pairs for a native module return value.
[[nodiscard]] Value makeNativeDict(keel::ArrayRef<NativeDictEntry> entries);

/// Fluent builder for registering typed host modules consumed via `m = use("<name>")`.
class NativeModuleBuilder
{
public:
    explicit NativeModuleBuilder(keel::StringRef moduleName);

    NativeModuleBuilder &structType(keel::StringRef name,
                                    keel::ArrayRef<NativeStructFieldDef> fields);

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

    [[nodiscard]] NativeModuleDef build();

private:
    NativeModuleDef def_;
};

/// Register (or replace) a typed native module on `engine`.
void registerNativeModule(Engine &engine, NativeModuleDef &&mod);

/// Remove a previously registered typed native module from `engine`.
void unregisterNativeModule(Engine &engine, keel::StringRef moduleName);

} // namespace numkit::nk_lang
