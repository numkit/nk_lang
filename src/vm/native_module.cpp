// src/vm/native_module.cpp
// Typed native C++ module builder, value constructors, and engine registration for `.nk`.
#include <numkit/nk_lang/native_module.hpp>
#include "vm/lang_backend.hpp"
#include "vm/payloads.hpp"

namespace numkit::nk_lang {

const NativeFnDef *NativeModuleDef::findFn(keel::StringRef fnName) const noexcept
{
    for (const auto &f : functions) {
        if (f.name.as_ref() == fnName)
            return &f;
    }
    return nullptr;
}

const NativeStructDef *NativeModuleDef::findStruct(keel::StringRef structName) const noexcept
{
    for (const auto &s : structs) {
        if (s.name.as_ref() == structName)
            return &s;
    }
    return nullptr;
}

Value makeNativeStruct(keel::StringRef structName,
                       keel::ArrayRef<NativeFieldValue> fields)
{
    auto names = keel::make_arc<keel::Array<keel::String>>();
    names->reserve(fields.size());
    keel::Array<Value> vals;
    vals.reserve(fields.size());
    for (const auto &f : fields) {
        names->push_back(keel::String::from(f.name));
        vals.push_back(f.value);
    }
    return makeStruct(kTypeInvalid, structName, keel::move(names), keel::move(vals));
}

Value makeNativeList(keel::Array<Value> items)
{
    return makeList(kTypeAny, keel::move(items));
}

Value makeNativeDict(keel::ArrayRef<NativeDictEntry> entries)
{
    Value dv = makeDict(kTypeAny, kTypeAny);
    if (BasePayload *bp = tryPayloadMut(dv); bp && bp->tag() == PayloadTag::Dict) {
        auto *dp = static_cast<DictPayload *>(bp);
        for (const auto &e : entries) {
            dp->set(e.key, e.value);
        }
    }
    return dv;
}

void stampNativeReturnType(const TypePool &types, Value &v, TypeId expectedTy) noexcept
{
    if (expectedTy == kTypeInvalid || expectedTy >= types.typeCount()) return;
    const SemType &st = types.get(expectedTy);
    switch (st.kind) {
    case SemTypeKind::Opt:
        if (!v.isNone()) stampNativeReturnType(types, v, st.elemType);
        return;
    case SemTypeKind::Struct: {
        BasePayload *bp = tryPayloadMut(v);
        if (!bp || bp->tag() != PayloadTag::Struct) return;
        auto *sp = static_cast<StructInstancePayload *>(bp);
        sp->typeId = expectedTy;
        if (sp->storage && sp->fieldNames && st.defIdx != kInvalidId) {
            const auto &si = types.structInfo(st.defIdx);
            const keel::usize n = keel::min(sp->fieldNames->size(), sp->storage->fields.size());
            for (keel::usize i = 0u; i < n; ++i) {
                const keel::StringRef fn = (*sp->fieldNames)[i].as_ref();
                for (const auto &sf : si.fields) {
                    if (sf.name.as_ref() == fn) {
                        stampNativeReturnType(types, sp->storage->fields[i], sf.type);
                        break;
                    }
                }
            }
        }
        return;
    }
    case SemTypeKind::List: {
        BasePayload *bp = tryPayloadMut(v);
        if (!bp || bp->tag() != PayloadTag::List) return;
        auto *lp = static_cast<ListPayload *>(bp);
        if (!lp->storage) return;
        lp->storage->elemType = st.elemType;
        for (auto &it : lp->storage->items) stampNativeReturnType(types, it, st.elemType);
        return;
    }
    case SemTypeKind::Dict: {
        BasePayload *bp = tryPayloadMut(v);
        if (!bp || bp->tag() != PayloadTag::Dict) return;
        auto *dp = static_cast<DictPayload *>(bp);
        if (!dp->storage) return;
        dp->storage->keyType = st.elemType;
        dp->storage->valType = st.valType;
        for (auto &en : dp->storage->entries) {
            if (!en.alive) continue;
            stampNativeReturnType(types, en.key, st.elemType);
            stampNativeReturnType(types, en.val, st.valType);
        }
        return;
    }
    case SemTypeKind::Box: {
        BasePayload *bp = tryPayloadMut(v);
        if (!bp || bp->tag() != PayloadTag::Box) return;
        auto *bx = static_cast<BoxPayload *>(bp);
        bx->innerType = st.elemType;
        if (bx->cell) stampNativeReturnType(types, bx->cell->value, st.elemType);
        return;
    }
    default:
        return;
    }
}

NativeModuleBuilder::NativeModuleBuilder(keel::StringRef moduleName)
{
    def_.name = keel::String::from(moduleName);
}

NativeModuleBuilder &NativeModuleBuilder::structType(keel::StringRef name,
                                                     keel::ArrayRef<NativeStructFieldDef> fields)
{
    NativeStructDef sd;
    sd.name = keel::String::from(name);
    sd.fields.reserve(fields.size());
    for (const auto &f : fields) {
        sd.fields.push_back(NativeStructFieldDef{f.name.clone(), f.typeText.clone()});
    }
    def_.structs.push_back(keel::move(sd));
    return *this;
}

NativeModuleBuilder &NativeModuleBuilder::fn(keel::StringRef name,
                                             keel::StringRef retTypeText,
                                             NativeModuleFn callback,
                                             bool isPure)
{
    return fnN(name, {}, retTypeText, keel::move(callback), isPure);
}

NativeModuleBuilder &NativeModuleBuilder::fn1(keel::StringRef name,
                                              keel::StringRef p0Name,
                                              keel::StringRef p0TypeText,
                                              keel::StringRef retTypeText,
                                              NativeModuleFn callback,
                                              bool isPure)
{
    NativeFnParam params[1]{
        NativeFnParam{keel::String::from(p0Name), keel::String::from(p0TypeText)}
    };
    return fnN(name, keel::ArrayRef<NativeFnParam>(params, 1u), retTypeText, keel::move(callback), isPure);
}

NativeModuleBuilder &NativeModuleBuilder::fn2(keel::StringRef name,
                                              keel::StringRef p0Name,
                                              keel::StringRef p0TypeText,
                                              keel::StringRef p1Name,
                                              keel::StringRef p1TypeText,
                                              keel::StringRef retTypeText,
                                              NativeModuleFn callback,
                                              bool isPure)
{
    NativeFnParam params[2]{
        NativeFnParam{keel::String::from(p0Name), keel::String::from(p0TypeText)},
        NativeFnParam{keel::String::from(p1Name), keel::String::from(p1TypeText)}
    };
    return fnN(name, keel::ArrayRef<NativeFnParam>(params, 2u), retTypeText, keel::move(callback), isPure);
}

NativeModuleBuilder &NativeModuleBuilder::fnN(keel::StringRef name,
                                              keel::ArrayRef<NativeFnParam> params,
                                              keel::StringRef retTypeText,
                                              NativeModuleFn callback,
                                              bool isPure)
{
    NativeFnDef f;
    f.name = keel::String::from(name);
    f.params.reserve(params.size());
    for (const auto &p : params) {
        f.params.push_back(NativeFnParam{p.name.clone(), p.typeText.clone()});
    }
    f.returnTypeText = keel::String::from(retTypeText);
    f.isPure = isPure;
    f.callback = keel::move(callback);
    def_.functions.push_back(keel::move(f));
    return *this;
}

NativeModuleDef NativeModuleBuilder::build()
{
    return keel::move(def_);
}

void registerNativeModule(Engine &engine, NativeModuleDef &&mod)
{
    backendOf(engine).registerNativeModule(keel::move(mod));
}

void unregisterNativeModule(Engine &engine, keel::StringRef moduleName)
{
    if (auto *lb = const_cast<LangBackend *>(findBackend(engine)))
        lb->unregisterNativeModule(moduleName);
}

} // namespace numkit::nk_lang
