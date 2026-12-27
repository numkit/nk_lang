#pragma once
// src/vm/nk_lang_backend.hpp
// Internal bridge exposing NkVm & NkUiHost owned by the registered NkLangBackend.

#include <keel/smart_ptr.h>
#include <numkit/engine/lang_backend.hpp>
#include <numkit/nk_lang/nk_lang.hpp>

namespace numkit {

class NkUiHost;
class NkVm;

class NkLangBackend final : public ILanguageBackend
{
public:
    explicit NkLangBackend(Engine &eng);
    ~NkLangBackend() override;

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

    NkVm &vm() noexcept { return *nkVm_; }
    const NkVm &vm() const noexcept { return *nkVm_; }
    NkUiHost *uiHost() const noexcept { return uiHost_; }
    void setUiHost(NkUiHost *h) noexcept { uiHost_ = h; }

private:
    Engine &eng_;
    keel::UniquePtr<NkVm> nkVm_;
    NkUiHost *uiHost_ = nullptr;
};

[[nodiscard]] NkLangBackend &nkBackendOf(Engine &engine);
[[nodiscard]] const NkLangBackend *findNkBackend(const Engine &engine) noexcept;

} // namespace numkit
