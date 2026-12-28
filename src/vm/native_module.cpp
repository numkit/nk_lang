// src/vm/native_module.cpp
// Typed native C++ module builder, opaque handles, NativeCallContext, and VM dispatch for `.nk`.
#include <numkit/nk_lang/native_module.hpp>
#include "vm/lang_backend.hpp"
#include "vm/payloads.hpp"
#include "vm/vm.hpp"
#include <numkit/engine/spi/engine_impl.hpp>
#include <numkit/value/error.hpp>

#include <keel/format.h>
#include <keel/hash.h>

namespace numkit::nk_lang {

class NativeCallContext::Impl
{
public:
    Vm &vm;
    Value self;
    keel::ArrayRef<Value> args;
    keel::ArrayRef<keel::String> argNames;
    bool cachedSite = false;
    keel::u64 siteId = 0u;

    Impl(Vm &v, Value s, keel::ArrayRef<Value> a, keel::ArrayRef<keel::String> n) noexcept
        : vm(v), self(keel::move(s)), args(a), argNames(n)
    {}
};

const NativeFnDef *NativeOpaqueTypeDef::findMethod(keel::StringRef methodName) const noexcept
{
    for (const auto &m : methods) {
        if (m.name.as_ref() == methodName) return &m;
    }
    return nullptr;
}

const NativeFnDef *NativeModuleDef::findFn(keel::StringRef fnName) const noexcept
{
    for (const auto &f : functions) {
        if (f.name.as_ref() == fnName) return &f;
    }
    return nullptr;
}

keel::Array<const NativeFnDef *> NativeModuleDef::findFns(keel::StringRef fnName) const
{
    keel::Array<const NativeFnDef *> out;
    for (const auto &f : functions) {
        if (f.name.as_ref() == fnName) out.push_back(&f);
    }
    return out;
}

const NativeStructDef *NativeModuleDef::findStruct(keel::StringRef structName) const noexcept
{
    for (const auto &s : structs) {
        if (s.name.as_ref() == structName) return &s;
    }
    return nullptr;
}

const NativeOpaqueTypeDef *NativeModuleDef::findOpaqueType(keel::StringRef typeName) const noexcept
{
    for (const auto &t : opaqueTypes) {
        if (t.name.as_ref() == typeName) return &t;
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

Value makeNativeHandle(keel::StringRef qualifiedTag,
                       keel::Arc<NativeHandleObject> obj)
{
    auto p = keel::make_arc<NativeHandlePayload>();
    p->qualifiedTag = keel::String::from(qualifiedTag);
    p->obj = keel::move(obj);
    const keel::String clsName = keel::format("__nk_native:{}", qualifiedTag);
    auto st = keel::make_arc<ObjectState>();
    st->className = clsName.clone();
    st->native = keel::move(p);
    return objects::create(clsName.as_ref(), keel::move(st), true);
}

NativeHandleObject *tryNativeHandle(const Value &v,
                                    keel::StringRef expectedTag) noexcept
{
    const BasePayload *bp = tryPayload(v);
    if (!bp || bp->tag() != PayloadTag::NativeHandle) return nullptr;
    const auto *hp = static_cast<const NativeHandlePayload *>(bp);
    if (!expectedTag.empty() && hp->qualifiedTag.as_ref() != expectedTag) return nullptr;
    return hp->obj.get();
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
        for (const auto &e : entries) dp->set(e.key, e.value);
    }
    return dv;
}

Engine &NativeCallContext::engine() noexcept { return impl_->vm.engineImplRef().facade; }

keel::u64 NativeCallContext::callSiteId()
{
    if (!impl_->cachedSite) {
        impl_->siteId = impl_->vm.nextCallSiteId();
        impl_->cachedSite = true;
    }
    return impl_->siteId;
}

void NativeCallContext::resetCallSiteCounters() noexcept { impl_->vm.resetCallSiteCounters(); }
Value NativeCallContext::selfValue() const noexcept { return impl_->self; }
keel::usize NativeCallContext::argCount() const noexcept { return impl_->args.size(); }
keel::ArrayRef<Value> NativeCallContext::args() const noexcept { return impl_->args; }
keel::ArrayRef<keel::String> NativeCallContext::argNames() const noexcept { return impl_->argNames; }

const Value *NativeCallContext::findNamedArg(keel::StringRef name) const noexcept
{
    for (keel::usize i = 0u; i < impl_->args.size(); ++i) {
        if (i < impl_->argNames.size() && impl_->argNames[i].as_ref() == name)
            return &impl_->args[i];
    }
    return nullptr;
}

const Value *NativeCallContext::posOrNamedArg(keel::usize posIdx, keel::StringRef name) const noexcept
{
    keel::usize pos = 0u;
    for (keel::usize i = 0u; i < impl_->args.size(); ++i) {
        const keel::StringRef nm = (i < impl_->argNames.size()) ? impl_->argNames[i].as_ref() : keel::StringRef{};
        if (!name.empty() && nm == name) return &impl_->args[i];
        if (nm.empty()) {
            if (pos == posIdx) return &impl_->args[i];
            ++pos;
        }
    }
    return nullptr;
}

const Value *NativeCallContext::trailingBlock() const noexcept
{
    if (impl_->args.empty()) return nullptr;
    const keel::usize last = impl_->args.size() - 1u;
    const keel::StringRef nm = (last < impl_->argNames.size()) ? impl_->argNames[last].as_ref() : keel::StringRef{};
    if (!nm.empty()) return nullptr;
    return isCallableValue(impl_->args[last]) ? &impl_->args[last] : nullptr;
}

bool NativeCallContext::isCallableValue(const Value &v) const noexcept
{
    if (const auto *bp = tryPayload(v); bp && bp->tag() == PayloadTag::Closure) return true;
    return v.isFuncHandle();
}

Value NativeCallContext::invokeClosure(const Value &fnVal, keel::ArrayRef<Value> cbArgs)
{
    auto outs = impl_->vm.invokeValueSync(fnVal, cbArgs, 1u);
    return outs.empty() ? Value::none() : outs[0];
}

bool NativeCallContext::isBorrowRef(const Value &v) const noexcept
{
    return v.isObject() && objects::classNameRef(v) == "__nk_ref";
}

Value NativeCallContext::readBorrow(const Value &refOrVal) const
{
    return impl_->vm.readBorrow(refOrVal);
}

void NativeCallContext::writeBorrow(const Value &refVal, Value newVal)
{
    Value rv = refVal;
    impl_->vm.writeBorrow(rv, newVal);
}

bool NativeCallContext::isStructValue(const Value &v) const noexcept
{
    const auto *bp = tryPayload(v);
    return bp && bp->tag() == PayloadTag::Struct;
}

bool NativeCallContext::hasStructField(const Value &v, keel::StringRef fieldName) const noexcept
{
    const auto *bp = tryPayload(v);
    if (!bp || bp->tag() != PayloadTag::Struct) return false;
    return static_cast<const StructInstancePayload *>(bp)->findFieldIndex(fieldName) >= 0;
}

bool NativeCallContext::tryReadStructField(const Value &v, keel::StringRef fieldName, Value &outVal) const
{
    const auto *bp = tryPayload(v);
    if (!bp || bp->tag() != PayloadTag::Struct) return false;
    const auto *sp = static_cast<const StructInstancePayload *>(bp);
    if (sp->findFieldIndex(fieldName) < 0) return false;
    outVal = sp->getField(fieldName);
    return true;
}

bool NativeCallContext::hasStructMethod(const Value &targetOrRef, keel::StringRef methodName) const noexcept
{
    const CompiledProgram *prog = impl_->vm.compiledProg();
    if (!prog) return false;
    const Value v = const_cast<Vm &>(impl_->vm).readBorrow(targetOrRef);
    const auto *bp = tryPayload(v);
    if (!bp || bp->tag() != PayloadTag::Struct) return false;
    const auto *sp = static_cast<const StructInstancePayload *>(bp);
    const keel::u64 key = (keel::as<keel::u64>(sp->typeId) << 32)
        | (keel::fnv1a64_chars(methodName.data(), methodName.size()) & 0xFFFFFFFFULL);
    return prog->methodChunks.get(key) != nullptr;
}

Value NativeCallContext::invokeStructMethod(const Value &targetOrRef, keel::StringRef methodName,
                                            keel::ArrayRef<Value> mArgs)
{
    const CompiledProgram *prog = impl_->vm.compiledProg();
    if (!prog) return Value::none();
    const Value v = impl_->vm.readBorrow(targetOrRef);
    const auto *bp = tryPayload(v);
    if (!bp || bp->tag() != PayloadTag::Struct)
        throw Error("Expected struct instance for method call", 0, 0, "", "", "nk:type_mismatch");
    const auto *sp = static_cast<const StructInstancePayload *>(bp);
    const keel::u64 key = (keel::as<keel::u64>(sp->typeId) << 32)
        | (keel::fnv1a64_chars(methodName.data(), methodName.size()) & 0xFFFFFFFFULL);
    const keel::u32 *cid = prog->methodChunks.get(key);
    if (!cid)
        throw Error(keel::format("Struct '{}' has no method '{}'", sp->structName, methodName),
                    0, 0, "", "", "nk:unknown_method");
    keel::Array<Value> fullArgs;
    fullArgs.reserve(1u + mArgs.size());
    fullArgs.push_back(targetOrRef);
    for (const auto &a : mArgs) fullArgs.push_back(a);
    auto outs = impl_->vm.invokeChunkSync(*prog, *cid, fullArgs.as_ref(), 1u);
    return outs.empty() ? Value::none() : outs[0];
}

keel::StringRef NativeCallContext::tryEnumVariantName(const Value &v) const noexcept
{
    if (const auto *bp = tryPayload(v); bp && bp->tag() == PayloadTag::Enum)
        return static_cast<const EnumPayload *>(bp)->variantName.as_ref();
    return {};
}

keel::String NativeCallContext::extractOptName(const Value &v) const
{
    const keel::StringRef en = tryEnumVariantName(v);
    if (!en.empty()) return keel::String::from(en);
    return v.toString();
}

keel::f64 NativeCallContext::readF64Value(const Value &v) const { return readF64(v); }
keel::i64 NativeCallContext::readI64Value(const Value &v) const { return readI64(v); }
keel::u64 NativeCallContext::readU64Value(const Value &v) const { return readU64(v); }
keel::usize NativeCallContext::sequenceLength(const Value &seq) const noexcept
{
    if (const auto *bp = tryPayload(seq)) {
        if (bp->tag() == PayloadTag::List) {
            const auto *lp = static_cast<const ListPayload *>(bp);
            return lp->storage ? lp->storage->items.size() : 0u;
        }
        if (bp->tag() == PayloadTag::BoxedMat) {
            const auto *bm = static_cast<const BoxedMatPayload *>(bp);
            return bm->buf ? bm->buf->elems.size() : 0u;
        }
    }
    return seq.numel();
}

Value NativeCallContext::getElement(const Value &seq, keel::usize idx0) const
{
    if (const auto *bp = tryPayload(seq)) {
        if (bp->tag() == PayloadTag::List) {
            const auto *lp = static_cast<const ListPayload *>(bp);
            if (lp->storage && idx0 < lp->storage->items.size())
                return lp->storage->items[idx0];
            return Value::none();
        }
        if (bp->tag() == PayloadTag::BoxedMat) {
            const auto *bm = static_cast<const BoxedMatPayload *>(bp);
            if (bm->buf && idx0 < bm->buf->elems.size())
                return bm->buf->elems[idx0];
            return Value::none();
        }
    }
    return getElem(seq, idx0);
}
Value NativeCallContext::makeStringValue(keel::StringRef s) const { return makeStr(s); }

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

namespace {

bool isIntValueType(ValueType vt) noexcept
{
    switch (vt) {
    case ValueType::INT8: case ValueType::INT16: case ValueType::INT32: case ValueType::INT64:
    case ValueType::UINT8: case ValueType::UINT16: case ValueType::UINT32: case ValueType::UINT64:
        return true;
    default:
        return false;
    }
}

bool matchExactIntType(keel::StringRef s, ValueType vt) noexcept
{
    if (s == "i8") return vt == ValueType::INT8;   if (s == "i16") return vt == ValueType::INT16;
    if (s == "i32") return vt == ValueType::INT32; if (s == "i64") return vt == ValueType::INT64;
    if (s == "u8") return vt == ValueType::UINT8;  if (s == "u16") return vt == ValueType::UINT16;
    if (s == "u32") return vt == ValueType::UINT32;if (s == "u64") return vt == ValueType::UINT64;
    return false;
}

keel::i32 scoreRuntimeArg(const Value &v, keel::StringRef typeText) noexcept
{
    const keel::StringRef tr = typeText.trim();
    if (tr.empty() || tr == "any") return 1;
    if (tr.starts_with("opt<") && tr.back() == '>')
        return v.isNone() ? 15 : scoreRuntimeArg(v, tr.substr(4u, tr.size() - 5u));
    if (tr.starts_with("ref<") && tr.back() == '>')
        return (v.isObject() && objects::classNameRef(v) == "__nk_ref") ? 20
            : scoreRuntimeArg(v, tr.substr(4u, tr.size() - 5u));
    if (tr == "str") return v.isText() ? 30 : -1;
    if (tr == "bool") return v.isLogical() ? 30 : -1;
    if (tr == "i8" || tr == "i16" || tr == "i32" || tr == "i64"
        || tr == "u8" || tr == "u16" || tr == "u32" || tr == "u64") {
        if (!isIntValueType(v.type())) return -1;
        return matchExactIntType(tr, v.type()) ? 30 : 20;
    }
    if (tr == "f32" || tr == "f64") {
        if (v.type() == ValueType::DOUBLE) return (tr == "f64") ? 30 : 25;
        if (v.type() == ValueType::SINGLE) return (tr == "f32") ? 30 : 25;
        return isIntValueType(v.type()) ? 10 : -1;
    }
    if (tr.starts_with("list<") && tr.back() == '>') {
        const auto *bp = tryPayload(v);
        return (bp && bp->tag() == PayloadTag::List) ? 25 : -1;
    }
    if (tr.starts_with("fn(")) {
        const auto *bp = tryPayload(v);
        return ((bp && bp->tag() == PayloadTag::Closure) || v.isFuncHandle()) ? 25 : -1;
    }
    if (tryNativeHandle(v, tr) != nullptr) return 30;
    if (const auto *bp = tryPayload(v); bp && bp->tag() == PayloadTag::Struct) {
        const auto *sp = static_cast<const StructInstancePayload *>(bp);
        const keel::usize dot = tr.find('.');
        const keel::StringRef shortNm = (dot == keel::kInvalidIndex) ? tr : tr.substr(dot + 1u);
        return (sp->structName.as_ref() == shortNm) ? 30 : -1;
    }
    return -1;
}

const NativeFnDef *selectNativeOverload(keel::ArrayRef<const NativeFnDef *> cands,
                                        keel::ArrayRef<Value> args,
                                        keel::ArrayRef<keel::String> argNames)
{
    if (cands.empty()) return nullptr;
    if (cands.size() == 1u) return cands[0];
    const NativeFnDef *best = nullptr;
    keel::i32 bestScore = -1;
    for (const NativeFnDef *cand : cands) {
        if (!cand) continue;
        const keel::usize nParams = cand->params.size();
        keel::Array<bool> bound;
        bound.resize(nParams, false);
        bool ok = true;
        keel::usize pos = 0u;
        keel::i32 score = 0;
        for (keel::usize i = 0u; i < args.size(); ++i) {
            const keel::StringRef nm = (i < argNames.size()) ? argNames[i].as_ref() : keel::StringRef{};
            keel::usize tp = nParams;
            if (!nm.empty()) {
                for (keel::usize p = 0u; p < nParams; ++p) {
                    if (cand->params[p].name.as_ref() == nm) { tp = p; break; }
                }
                if (tp >= nParams) {
                    if (cand->acceptsOpenNamedOpts) { score += 1; continue; }
                    ok = false; break;
                }
            } else {
                if (pos >= nParams) { ok = false; break; }
                tp = pos++;
            }
            if (bound[tp]) { ok = false; break; }
            bound[tp] = true;
            const auto &prm = cand->params[tp];
            if (prm.allowShortEnumTag) {
                if (const auto *bp = tryPayload(args[i]); bp && bp->tag() == PayloadTag::Enum) {
                    score += 20; continue;
                }
            }
            const keel::i32 s = scoreRuntimeArg(args[i], prm.typeText.as_ref());
            if (s < 0) { ok = false; break; }
            score += s;
        }
        if (ok) {
            for (keel::usize p = 0u; p < nParams; ++p) {
                if (!cand->params[p].optional && !bound[p]) { ok = false; break; }
            }
        }
        if (ok && score > bestScore) { bestScore = score; best = cand; }
    }
    return best ? best : cands[0];
}

Value dispatchNativeFn(Vm &vm, const NativeFnDef &nf, Value selfVal,
                       keel::ArrayRef<Value> args, keel::ArrayRef<keel::String> argNames)
{
    if (nf.contextCallback) {
        NativeCallContext::Impl impl(vm, keel::move(selfVal), args, argNames);
        NativeCallContext ctx(impl);
        return nf.contextCallback(ctx);
    }
    bool hasNamed = false;
    for (keel::usize i = 0u; i < argNames.size(); ++i) {
        if (!argNames[i].empty()) { hasNamed = true; break; }
    }
    if (hasNamed && !nf.params.empty()) {
        keel::Array<Value> ordered;
        ordered.resize(nf.params.size(), Value::none());
        keel::usize pos = 0u;
        for (keel::usize i = 0u; i < args.size(); ++i) {
            const keel::StringRef nmArg = (i < argNames.size()) ? argNames[i].as_ref() : keel::StringRef{};
            if (!nmArg.empty()) {
                for (keel::usize p = 0u; p < nf.params.size(); ++p) {
                    if (nf.params[p].name.as_ref() == nmArg) {
                        ordered[p] = args[i];
                        break;
                    }
                }
            } else if (pos < nf.params.size()) {
                ordered[pos++] = args[i];
            }
        }
        return nf.callback ? nf.callback(ordered.as_ref()) : Value::none();
    }
    return nf.callback ? nf.callback(args) : Value::none();
}

} // namespace

keel::u64 Vm::nextCallSiteId()
{
    keel::u64 rawSite = 0x12345678ULL;
    if (!frames_.empty() && frames_.back().chunk) {
        const Frame &fr = frames_.back();
        rawSite = keel::hash_combine(keel::as<keel::u64>(fr.chunk->id), keel::as<keel::u64>(fr.pc));
    }
    keel::u32 hitIdx = 0u;
    if (keel::u32 *cnt = callSiteHits_.get(rawSite)) { hitIdx = *cnt; ++(*cnt); }
    else callSiteHits_.put(rawSite, 1u);
    return keel::hash_combine(rawSite, keel::as<keel::u64>(hitIdx));
}

keel::Array<Value> Vm::callNativeModuleFn(const NativeModuleDef &nm, keel::StringRef modName,
                                          keel::StringRef fnName, keel::ArrayRef<Value> args,
                                          keel::ArrayRef<keel::String> argNames,
                                          keel::u32 nRequested, TypeId retType)
{
    const auto cands = nm.findFns(fnName);
    const NativeFnDef *nf = selectNativeOverload(cands.as_ref(), args, argNames);
    if (!nf)
        throw Error(keel::format("Module '{}' has no function '{}'", modName, fnName),
                    0, 0, "", "", "nk:unknown_member");
    Value v = dispatchNativeFn(*this, *nf, Value{}, args, argNames);
    if (prog_ && retType != kTypeInvalid) stampNativeReturnType(prog_->types, v, retType);
    keel::Array<Value> out;
    if (nRequested > 0u) out.push_back(keel::move(v));
    return out;
}

keel::Array<Value> Vm::callNativeHandleMethod(Value &self, keel::StringRef method,
                                              keel::ArrayRef<Value> args,
                                              keel::ArrayRef<keel::String> argNames,
                                              keel::u32 nRequested, TypeId retType)
{
    const auto *hp = static_cast<const NativeHandlePayload *>(tryPayload(self));
    if (!hp) throw Error("Invalid native handle", 0, 0, "", "", "nk:internal");
    const keel::StringRef tag = hp->qualifiedTag.as_ref();
    const keel::usize dot = tag.find('.');
    if (dot == keel::kInvalidIndex)
        throw Error(keel::format("Invalid native handle tag '{}'", tag), 0, 0, "", "", "nk:internal");
    const keel::StringRef modNm = tag.substr(0u, dot);
    const keel::StringRef typeNm = tag.substr(dot + 1u);
    const LangBackend *lb = findBackend(eng_.facade);
    const NativeModuleDef *nm = lb ? lb->findNativeModule(modNm) : nullptr;
    const NativeOpaqueTypeDef *ot = nm ? nm->findOpaqueType(typeNm) : nullptr;
    keel::Array<const NativeFnDef *> cands;
    if (ot) {
        for (const auto &m : ot->methods) {
            if (m.name.as_ref() == method) cands.push_back(&m);
        }
    }
    const NativeFnDef *mf = selectNativeOverload(cands.as_ref(), args, argNames);
    if (!mf)
        throw Error(keel::format("Unknown {} method '{}'", tag, method),
                    0, 0, "", "", "nk:unknown_method");
    Value v = dispatchNativeFn(*this, *mf, self, args, argNames);
    if (prog_ && retType != kTypeInvalid) stampNativeReturnType(prog_->types, v, retType);
    keel::Array<Value> out;
    if (nRequested > 0u) out.push_back(keel::move(v));
    return out;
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
    for (const auto &f : fields)
        sd.fields.push_back(NativeStructFieldDef{f.name.clone(), f.typeText.clone()});
    def_.structs.push_back(keel::move(sd));
    return *this;
}

NativeModuleBuilder &NativeModuleBuilder::opaqueType(NativeOpaqueTypeDef &&def)
{
    def_.opaqueTypes.push_back(keel::move(def));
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
    for (const auto &p : params)
        f.params.push_back(NativeFnParam{p.name.clone(), p.typeText.clone(), p.optional, p.allowShortEnumTag});
    f.returnTypeText = keel::String::from(retTypeText);
    f.isPure = isPure;
    f.callback = keel::move(callback);
    def_.functions.push_back(keel::move(f));
    return *this;
}

NativeModuleBuilder &NativeModuleBuilder::fnDef(NativeFnDef &&def)
{
    def_.functions.push_back(keel::move(def));
    return *this;
}

NativeModuleDef NativeModuleBuilder::build() { return keel::move(def_); }

void registerNativeModule(Engine &engine, NativeModuleDef &&mod)
{
    backendOf(engine).registerNativeModule(keel::move(mod));
}

void unregisterNativeModule(Engine &engine, keel::StringRef moduleName)
{
    if (auto *lb = const_cast<LangBackend *>(findBackend(engine)))
        lb->unregisterNativeModule(moduleName);
}

const keel::HashMap<keel::String, NativeModuleDef> *registeredNativeModules(const Engine &engine) noexcept
{
    const auto *lb = findBackend(engine);
    return lb ? &lb->nativeModules() : nullptr;
}

} // namespace numkit::nk_lang
