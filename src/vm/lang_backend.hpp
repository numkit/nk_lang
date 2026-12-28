#pragma once
// src/vm/lang_backend.hpp
// Internal bridge exposing Vm & event wake hook owned by the registered LangBackend.

#include <keel/hash_map.h>
#include <keel/smart_ptr.h>
#include <keel/string.h>
#include <numkit/engine/lang_backend.hpp>
#include <numkit/nk_lang/lang.hpp>
#include <numkit/nk_lang/native_module.hpp>

namespace numkit::nk_lang {

struct ResolveOptions;
class Vm;

class LangBackend final : public ILanguageBackend
{
public:
    explicit LangBackend(Engine &eng);
    ~LangBackend() override;

    keel::StringRef langId() const noexcept override { return "nk"; }
    bool handlesExtension(keel::StringRef ext) const noexcept override
    {
        return ext == ".nk" || ext == ".NK";
    }
    void collectFileExtensions(keel::Array<keel::StringRef> &out) const override
    {
        out.push_back(".nk");
    }

    void shutdown() noexcept override;
    BackendEvalResult evalSafe(keel::StringRef code) override;
    Value eval(keel::StringRef code, Environment *scope, bool suppressTopLevelDisplay) override;
    Value callFunctionHandle(const Value &handle, keel::ArrayRef<Value> args, Environment *env) override;
    keel::Array<Value> callFunctionHandleMulti(const Value &handle, keel::ArrayRef<Value> args,
                                               keel::usize nout, Environment *env) override;
    keel::UniquePtr<IDebugSessionBackend> createDebugSessionBackend(Engine &engine) override;

    Vm &vm() noexcept { return *vm_; }
    const Vm &vm() const noexcept { return *vm_; }
    EventWakeFn wakeFn() const noexcept { return wakeFn_; }
    void *wakeCtx() const noexcept { return wakeCtx_; }
    void setEventWakeHook(EventWakeFn fn, void *ctx) noexcept { wakeFn_ = fn; wakeCtx_ = ctx; }
    void triggerWake() const noexcept { if (wakeFn_) wakeFn_(wakeCtx_); }

    void registerNativeModule(NativeModuleDef &&mod);
    void unregisterNativeModule(keel::StringRef name);
    [[nodiscard]] const NativeModuleDef *findNativeModule(keel::StringRef name) const noexcept;
    [[nodiscard]] const keel::HashMap<keel::String, NativeModuleDef> &nativeModules() const noexcept
    {
        return nativeModules_;
    }

private:
    Engine &eng_;
    keel::UniquePtr<Vm> vm_;
    EventWakeFn wakeFn_ = nullptr;
    void *wakeCtx_ = nullptr;
    keel::HashMap<keel::String, NativeModuleDef> nativeModules_;
};

[[nodiscard]] LangBackend &backendOf(Engine &engine);
[[nodiscard]] const LangBackend *findBackend(const Engine &engine) noexcept;
void bindEngineResolveOptions(Engine &engine, ResolveOptions &ro);

} // namespace numkit::nk_lang
