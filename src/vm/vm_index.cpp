// src/vm/vm_index.cpp
// .nk indexing (INDEX_SCALAR vs INDEX_SLICE, 1D orientation, explicitRank propagation, UTF-8 slices),
// field access, strided mat<Struct>/list<Struct> projections, and borrows.
#include "vm/vm.hpp"

#include <keel/format.h>
#include <numkit/value/error.hpp>

namespace numkit::nk_lang {

namespace {

bool isDenseMatIdx(const Value &v) noexcept
{
    if (v.isNone() || v.isObject() || v.isFuncHandle() || v.type() == ValueType::EMPTY) return false;
    if (v.isText() && !v.isRankedMatrix()) return false;
    return v.isRankedMatrix() || v.numel() > 1u || (v.dims().ndim() >= 2u && v.numel() == 0u);
}

keel::u8 rankOfMatIdx(const Value &v) noexcept
{
    if (const auto *bp = tryPayload(v); bp && bp->tag() == PayloadTag::BoxedMat)
        return static_cast<const BoxedMatPayload *>(bp)->explicitRank;
    if (v.isRankedMatrix() && v.explicitRank() >= 2u) return v.explicitRank();
    return keel::max<keel::u8>(2u, keel::as<keel::u8>(v.dims().ndim()));
}

void resolveAxisIndices(const Value &idxVal, bool isColon, keel::usize dimLen,
                        keel::Array<keel::usize> &out, bool &outIsScalar)
{
    out.clear();
    if (isColon) {
        outIsScalar = false;
        out.reserve(dimLen);
        for (keel::usize i = 0u; i < dimLen; ++i) out.push_back(i);
        return;
    }
    if (const auto *rp = tryPayload(idxVal); rp && rp->tag() == PayloadTag::Range) {
        outIsScalar = false;
        const auto *r = static_cast<const RangePayload *>(rp);
        if (r->isFloat) throw Error("Matrix index range must be integer", 0, 0, "", "", "nk:index_type");
        out.reserve(keel::as<keel::usize>(keel::max<keel::i64>(0, r->len)));
        for (keel::i64 k = 1; k <= r->len; ++k) {
            const keel::i64 v = readI64(r->at1Based(k));
            if (v < 1 || keel::as<keel::usize>(v) > dimLen)
                throw Error(keel::format("Index {} out of bounds (size {})", v, dimLen), 0, 0, "", "", "nk:index_out_of_bounds");
            out.push_back(keel::as<keel::usize>(v - 1));
        }
        return;
    }
    if (isDenseMatIdx(idxVal)) {
        outIsScalar = false;
        if (idxVal.type() == ValueType::LOGICAL) {
            if (idxVal.numel() != dimLen)
                throw Error("Logical mask length does not match dimension", 0, 0, "", "", "nk:index_out_of_bounds");
            for (keel::usize i = 0u; i < dimLen; ++i)
                if (getElem(idxVal, i).toBool()) out.push_back(i);
            return;
        }
        for (keel::usize i = 0u; i < idxVal.numel(); ++i) {
            const keel::i64 v = requireI64Index(getElem(idxVal, i), "matrix");
            if (v < 1 || keel::as<keel::usize>(v) > dimLen)
                throw Error(keel::format("Index {} out of bounds (size {})", v, dimLen), 0, 0, "", "", "nk:index_out_of_bounds");
            out.push_back(keel::as<keel::usize>(v - 1));
        }
        return;
    }
    outIsScalar = true;
    const keel::i64 v = requireI64Index(idxVal, "matrix");
    if (v < 1 || keel::as<keel::usize>(v) > dimLen)
        throw Error(keel::format("Index {} out of bounds (size {})", v, dimLen), 0, 0, "", "", "nk:index_out_of_bounds");
    out.push_back(keel::as<keel::usize>(v - 1));
}

bool isUtf8Boundary(keel::StringRef s, keel::usize off) noexcept
{
    if (off == 0u || off == s.size()) return true;
    if (off > s.size()) return false;
    return (keel::as<keel::u8>(s[off]) & 0xC0u) != 0x80u;
}

struct RefHandlePayload final : BasePayload
{
    keel::Arc<RefCell> cell;
    PayloadTag tag() const noexcept override { return PayloadTag::Box; }
    keel::Arc<NativePayload> clone(keel::Allocator *) const override
    {
        auto cp = keel::make_arc<RefHandlePayload>();
        cp->cell = cell;
        return cp;
    }
};

} // namespace

Value Vm::evalEndLength(const Value &base, keel::u16 axis1) const
{
    if (const auto *bp = tryPayload(base)) {
        if (bp->tag() == PayloadTag::List) {
            const auto *lp = static_cast<const ListPayload *>(bp);
            return Value::intScalar(keel::as<keel::i64>(lp->storage ? lp->storage->items.size() : 0u));
        }
        if (bp->tag() == PayloadTag::Range)
            return Value::intScalar(static_cast<const RangePayload *>(bp)->len);
        if (bp->tag() == PayloadTag::BoxedMat) {
            const auto *bm = static_cast<const BoxedMatPayload *>(bp);
            return Value::intScalar(keel::as<keel::i64>(axis1 == 0u ? bm->numel() : bm->dim(axis1 - 1u)));
        }
    }
    if (base.isText() && !base.isRankedMatrix())
        return Value::intScalar(keel::as<keel::i64>(base.toString().size()));
    return Value::intScalar(keel::as<keel::i64>(axis1 == 0u ? base.numel() : logicalDim(base.dims(), axis1 - 1u)));
}

Value Vm::evalIndexGet(const Value &base, keel::ArrayRef<Value> idxs,
                         keel::ArrayRef<keel::u8> isColon, bool forceScalar, bool forceSlice) const
{
    if (idxs.empty()) return base;

    // Dict lookup d[key]
    if (const auto *bp = tryPayload(base)) {
        if (bp->tag() == PayloadTag::Dict)
            return static_cast<const DictPayload *>(bp)->getRequired(idxs[0]);
        if (bp->tag() == PayloadTag::List) {
            const auto *lp = static_cast<const ListPayload *>(bp);
            const keel::usize n = lp->storage ? lp->storage->items.size() : 0u;
            keel::Array<keel::usize> pos;
            bool isSc = false;
            resolveAxisIndices(idxs[0], isColon[0] != 0u, n, pos, isSc);
            if (isSc && !forceSlice) return lp->storage->items[pos[0]];
            keel::Array<Value> out;
            out.reserve(pos.size());
            for (keel::usize p : pos) out.push_back(lp->storage->items[p]);
            return makeList(lp->storage->elemType, keel::move(out));
        }
        if (bp->tag() == PayloadTag::Range) {
            const auto *rp = static_cast<const RangePayload *>(bp);
            if (isColon[0] != 0u) return rp->toMat();
            if (const auto *sub = tryPayload(idxs[0]); sub && sub->tag() == PayloadTag::Range)
                return rp->sliceByRange(*static_cast<const RangePayload *>(sub));
            return rp->at1Based(requireI64Index(idxs[0], "range"));
        }
    }

    // UTF-8 string byte-range slicing s[a:b]
    if (base.isText() && !base.isRankedMatrix()) {
        const keel::String s = base.toString();
        if (isColon[0] != 0u) return base;
        if (const auto *rp = tryPayload(idxs[0]); rp && rp->tag() == PayloadTag::Range) {
            const auto *r = static_cast<const RangePayload *>(rp);
            if (r->isFloat || r->iStep != 1)
                throw Error("String slice requires contiguous integer range a:b", 0, 0, "", "", "nk:utf8_slice");
            if (r->len == 0) return makeStr("");
            const keel::i64 start1 = r->iStart;
            const keel::i64 end1 = r->iStop;
            if (start1 < 1 || end1 > keel::as<keel::i64>(s.size()))
                throw Error("String slice index out of bounds", 0, 0, "", "", "nk:index_out_of_bounds");
            const keel::usize bStart = keel::as<keel::usize>(start1 - 1);
            const keel::usize bEnd = keel::as<keel::usize>(end1);
            if (!isUtf8Boundary(s.as_ref(), bStart) || !isUtf8Boundary(s.as_ref(), bEnd))
                throw Error("String slice does not land on UTF-8 codepoint boundaries", 0, 0, "", "", "nk:utf8_boundary");
            return makeStr(s.as_ref().substr(bStart, bEnd - bStart));
        }
        throw Error("Single-character indexing 's[i]' is forbidden on UTF-8 'str'", 0, 0, "", "", "nk:str_index");
    }

    // Matrix indexing (dense Value or BoxedMat)
    const bool isBoxed = (tryPayload(base) && tryPayload(base)->tag() == PayloadTag::BoxedMat);
    const BoxedMatPayload *bm = isBoxed ? static_cast<const BoxedMatPayload *>(tryPayload(base)) : nullptr;
    const keel::u8 srcRank = rankOfMatIdx(base);
    auto srcDim = [&](keel::usize k) -> keel::usize { return bm ? bm->dim(k) : logicalDim(base.dims(), k); };
    auto srcGet = [&](keel::usize lin) -> Value { return bm ? bm->buf->elems[lin] : getElem(base, lin); };
    const keel::usize srcNumel = bm ? bm->numel() : base.numel();

    // `A[:]` -> column vector numel x 1, explicitRank = 2
    if (idxs.size() == 1u && isColon[0] != 0u) {
        if (bm) {
            keel::Array<Value> elems;
            elems.reserve(srcNumel);
            for (keel::usize i = 0u; i < srcNumel; ++i) elems.push_back(srcGet(i));
            const keel::usize d[2] = {srcNumel, 1u};
            return makeBoxedMat(bm->elemType, bm->elemTypeName.as_ref(), keel::ArrayRef<keel::usize>(d, 2), 2u, keel::move(elems));
        }
        Value out = Value::rankedMatrixUninit(srcNumel, 1u, base.type());
        for (keel::usize i = 0u; i < srcNumel; ++i) setElem(out, i, getElem(base, i));
        return out;
    }

    // Single index into matrix: MUST be 1D (§2.3.3)
    if (idxs.size() == 1u) {
        const bool is1D = (srcRank == 2u) && (srcDim(0) == 1u || srcDim(1) == 1u);
        if (!is1D)
            throw Error("Single-index access requires a 1D vector or explicit 'A[:]'", 0, 0, "", "", "nk:nd_linear_index");
        keel::Array<keel::usize> pos;
        bool isSc = false;
        resolveAxisIndices(idxs[0], false, srcNumel, pos, isSc);
        if ((isSc || forceScalar) && !forceSlice) return srcGet(pos[0]);
        const bool isRow = (srcDim(0) == 1u);
        const keel::usize d[2] = {isRow ? 1u : pos.size(), isRow ? pos.size() : 1u};
        if (bm) {
            keel::Array<Value> elems;
            elems.reserve(pos.size());
            for (keel::usize p : pos) elems.push_back(srcGet(p));
            return makeBoxedMat(bm->elemType, bm->elemTypeName.as_ref(), keel::ArrayRef<keel::usize>(d, 2), 2u, keel::move(elems));
        }
        Value out = Value::rankedMatrixUninit(d[0], d[1], base.type());
        for (keel::usize i = 0u; i < pos.size(); ++i) setElem(out, i, getElem(base, pos[i]));
        return out;
    }

    // Multi-axis indexing
    const keel::usize nAx = idxs.size();
    keel::Array<keel::Array<keel::usize>> perDim;
    perDim.resize(nAx);
    bool allScalar = true;
    keel::u8 lastSliceAxis = 2u;
    for (keel::usize k = 0u; k < nAx; ++k) {
        bool isSc = false;
        resolveAxisIndices(idxs[k], isColon[k] != 0u, srcDim(k), perDim[k], isSc);
        if (!isSc) {
            allScalar = false;
            if (keel::as<keel::u8>(k + 1u) > lastSliceAxis) lastSliceAxis = keel::as<keel::u8>(k + 1u);
        }
    }
    if ((allScalar || forceScalar) && !forceSlice) {
        keel::usize lin = 0u, stride = 1u;
        for (keel::usize k = 0u; k < nAx; ++k) { lin += perDim[k][0] * stride; stride *= srcDim(k); }
        return srcGet(lin);
    }
    const keel::u8 outRank = keel::max<keel::u8>(2u, lastSliceAxis);
    keel::SmallArray<keel::usize, 4> outShape;
    keel::usize outNumel = 1u;
    for (keel::usize k = 0u; k < outRank; ++k) {
        const keel::usize dk = (k < nAx) ? perDim[k].size() : 1u;
        outShape.push_back(dk);
        outNumel *= dk;
    }
    keel::SmallArray<keel::usize, 4> srcStrides;
    keel::usize st = 1u;
    for (keel::usize k = 0u; k < nAx; ++k) { srcStrides.push_back(st); st *= srcDim(k); }
    auto mapOutToSrc = [&](keel::usize oi) -> keel::usize {
        keel::usize rem = oi, srcLin = 0u;
        for (keel::usize k = 0u; k < outRank; ++k) {
            const keel::usize coord = (outShape[k] > 0u) ? (rem % outShape[k]) : 0u;
            if (outShape[k] > 0u) rem /= outShape[k];
            if (k < nAx) srcLin += perDim[k][coord] * srcStrides[k];
        }
        return srcLin;
    };
    if (bm) {
        keel::Array<Value> elems;
        elems.reserve(outNumel);
        for (keel::usize oi = 0u; oi < outNumel; ++oi) elems.push_back(srcGet(mapOutToSrc(oi)));
        return makeBoxedMat(bm->elemType, bm->elemTypeName.as_ref(), outShape.as_ref(), outRank, keel::move(elems));
    }
    Dims outDims = makeDims(outShape.as_ref());
    Value out = Value::rankedMatrixUninit(outDims, base.type(), outRank);
    for (keel::usize oi = 0u; oi < outNumel; ++oi) setElem(out, oi, getElem(base, mapOutToSrc(oi)));
    return out;
}

void Vm::evalIndexSet(Value &base, keel::ArrayRef<Value> idxs,
                        keel::ArrayRef<keel::u8> isColon, const Value &rhs) const
{
    if (idxs.empty()) return;
    if (auto *bp = tryPayloadMut(base)) {
        if (bp->tag() == PayloadTag::Dict) {
            static_cast<DictPayload *>(bp)->set(idxs[0], rhs);
            return;
        }
        if (bp->tag() == PayloadTag::List) {
            auto *lp = static_cast<ListPayload *>(bp);
            const keel::usize n = lp->storage ? lp->storage->items.size() : 0u;
            keel::Array<keel::usize> pos;
            bool isSc = false;
            resolveAxisIndices(idxs[0], isColon[0] != 0u, n, pos, isSc);
            lp->detach();
            if (isSc) lp->storage->items[pos[0]] = rhs;
            else {
                for (keel::usize i = 0u; i < pos.size(); ++i) {
                    const Value rv = (tryPayload(rhs) && tryPayload(rhs)->tag() == PayloadTag::List)
                        ? static_cast<const ListPayload *>(tryPayload(rhs))->storage->items[i] : rhs;
                    lp->storage->items[pos[i]] = rv;
                }
            }
            return;
        }
        if (bp->tag() == PayloadTag::BoxedMat) {
            auto *bm = static_cast<BoxedMatPayload *>(bp);
            bm->detach();
            if (idxs.size() == 1u) {
                keel::Array<keel::usize> pos;
                bool isSc = false;
                resolveAxisIndices(idxs[0], isColon[0] != 0u, bm->numel(), pos, isSc);
                for (keel::usize i = 0u; i < pos.size(); ++i) bm->buf->elems[pos[i]] = rhs;
                return;
            }
            keel::usize lin = 0u, stride = 1u;
            for (keel::usize k = 0u; k < idxs.size(); ++k) {
                const keel::i64 v = requireI64Index(idxs[k], "matrix");
                lin += keel::as<keel::usize>(v - 1) * stride;
                stride *= bm->dim(k);
            }
            bm->buf->elems[lin] = rhs;
            return;
        }
    }
    // Dense matrix write
    const keel::usize nAx = idxs.size();
    keel::Array<keel::Array<keel::usize>> perDim;
    perDim.resize(nAx);
    if (nAx == 1u) {
        const keel::usize n = base.numel();
        bool isSc = false;
        resolveAxisIndices(idxs[0], isColon[0] != 0u, n, perDim[0], isSc);
        const bool rhsMat = isDenseMatIdx(rhs);
        for (keel::usize i = 0u; i < perDim[0].size(); ++i)
            setElem(base, perDim[0][i], rhsMat ? getElem(rhs, rhs.numel() == 1u ? 0u : i) : rhs);
        return;
    }
    keel::SmallArray<keel::usize, 4> strides;
    keel::usize st = 1u, total = 1u;
    for (keel::usize k = 0u; k < nAx; ++k) {
        bool isSc = false;
        resolveAxisIndices(idxs[k], isColon[k] != 0u, logicalDim(base.dims(), k), perDim[k], isSc);
        strides.push_back(st);
        st *= logicalDim(base.dims(), k);
        total *= perDim[k].size();
    }
    const bool rhsMat = isDenseMatIdx(rhs);
    for (keel::usize oi = 0u; oi < total; ++oi) {
        keel::usize rem = oi, lin = 0u;
        for (keel::usize k = 0u; k < nAx; ++k) {
            const keel::usize dk = perDim[k].size();
            const keel::usize coord = (dk > 0u) ? (rem % dk) : 0u;
            if (dk > 0u) rem /= dk;
            lin += perDim[k][coord] * strides[k];
        }
        setElem(base, lin, rhsMat ? getElem(rhs, rhs.numel() == 1u ? 0u : oi) : rhs);
    }
}

Value Vm::evalGetField(const Value &base, keel::StringRef field) const
{
    if (base.isObject() && objects::classNameRef(base) == "__nk_ref") {
        const auto *rp = static_cast<const RefHandlePayload *>(objects::stateConst(base)->native.get());
        if (rp && rp->cell) {
            Value target = const_cast<Vm *>(this)->readBorrow(base);
            return evalGetField(target, field);
        }
    }
    if (const auto *bp = tryPayload(base)) {
        if (bp->tag() == PayloadTag::Struct) return static_cast<const StructInstancePayload *>(bp)->getField(field);
        if (bp->tag() == PayloadTag::ErrorVal) {
            const auto *ep = static_cast<const ErrorPayload *>(bp);
            if (field == "id") return makeStr(ep->id);
            if (field == "message") return makeStr(ep->message);
            if (field == "file") return makeStr(ep->file);
            if (field == "line") return Value::intScalar(ep->line);
            if (field == "stack") return ep->stackList;
        }
        if (bp->tag() == PayloadTag::Box) {
            const auto *bx = static_cast<const BoxPayload *>(bp);
            return evalGetField(bx->cell->value, field);
        }
        // Strided field projection on mat<Struct> (§8.4.1)
        if (bp->tag() == PayloadTag::BoxedMat) {
            const auto *bm = static_cast<const BoxedMatPayload *>(bp);
            const keel::usize n = bm->numel();
            if (n == 0u) return Value::rankedMatrix(0u, 0u, ValueType::DOUBLE);
            const Value f0 = evalGetField(bm->buf->elems[0], field);
            if (!f0.isObject() && !f0.isNone()) {
                Dims outDims = makeDims(bm->dims.as_ref());
                Value out = Value::rankedMatrixUninit(outDims, f0.type(), bm->explicitRank);
                setElem(out, 0u, f0);
                for (keel::usize i = 1u; i < n; ++i) setElem(out, i, evalGetField(bm->buf->elems[i], field));
                return out;
            }
            keel::Array<Value> elems;
            elems.reserve(n);
            elems.push_back(f0);
            for (keel::usize i = 1u; i < n; ++i) elems.push_back(evalGetField(bm->buf->elems[i], field));
            return makeBoxedMat(kTypeAny, "any", bm->dims.as_ref(), bm->explicitRank, keel::move(elems));
        }
        // Strided field projection on list<Struct>
        if (bp->tag() == PayloadTag::List) {
            const auto *lp = static_cast<const ListPayload *>(bp);
            keel::Array<Value> out;
            out.reserve(lp->storage->items.size());
            for (const auto &it : lp->storage->items) out.push_back(evalGetField(it, field));
            return makeList(kTypeAny, keel::move(out));
        }
    }
    if (base.isObject()) {
        if (const ObjectState *st = objects::stateConst(base)) {
            if (const Value *pv = st->props.get(field)) return *pv;
        }
    }
    throw Error(keel::format("Cannot read field '{}' from value", field), 0, 0, "", "", "nk:unknown_field");
}

void Vm::evalSetField(Value &base, keel::StringRef field, const Value &val) const
{
    if (base.isObject() && objects::classNameRef(base) == "__nk_ref") {
        Value *tp = const_cast<Vm *>(this)->unwrapRefTarget(base);
        if (tp && tp != &base) {
            evalSetField(*tp, field, val);
            return;
        }
    }
    if (auto *bp = tryPayloadMut(base)) {
        if (bp->tag() == PayloadTag::Struct) {
            static_cast<StructInstancePayload *>(bp)->setField(field, val);
            return;
        }
        if (bp->tag() == PayloadTag::Box) {
            evalSetField(static_cast<BoxPayload *>(bp)->cell->value, field, val);
            return;
        }
        if (bp->tag() == PayloadTag::BoxedMat) {
            auto *bm = static_cast<BoxedMatPayload *>(bp);
            bm->detach();
            const keel::usize n = bm->numel();
            const bool valMat = isDenseMatIdx(val);
            for (keel::usize i = 0u; i < n; ++i) {
                const Value fv = valMat ? getElem(val, val.numel() == 1u ? 0u : i) : val;
                evalSetField(bm->buf->elems[i], field, fv);
            }
            return;
        }
    }
    throw Error(keel::format("Cannot assign field '{}' on value", field), 0, 0, "", "", "nk:unknown_field");
}

void Vm::pushBorrow(Frame &fr, const BorrowDesc &bd)
{
    auto cell = keel::make_arc<RefCell>();
    cell->steps = bd.steps.clone();
    Value *rootPtr = bd.rootIsGlobal
        ? &modGlobals_[bd.rootModId].slots[bd.rootGlobalSlot]
        : regPtr(fr, bd.rootReg);
    // Unwrap chained __nk_ref handles (e.g. &self.thresholdDb where self is ref<Struct>)
    keel::u32 unwrapGuard = 0u;
    while (rootPtr && rootPtr->isObject() && objects::classNameRef(*rootPtr) == "__nk_ref" && unwrapGuard++ < 16u) {
        Value *unwrapped = unwrapRefTarget(*rootPtr);
        if (!unwrapped || unwrapped == rootPtr) break;
        rootPtr = unwrapped;
    }
    // Track exact root slot so Direct / Field borrows write back directly
    recordCellDirectPtr(*cell, rootPtr);
    recordCellRootPtr(*cell, rootPtr);
    // Pin any traversed box handle (Rc Pinning, §5.3.3)
    Value *cur = rootPtr;
    for (keel::usize i = 0u; i < bd.steps.size(); ++i) {
        const auto &st = bd.steps[i];
        if (st.fieldName == "__deref__") {
            if (auto *bp = tryPayloadMut(*cur); bp && bp->tag() == PayloadTag::Box) {
                auto *bx = static_cast<BoxPayload *>(bp);
                ++bx->cell->borrowPinCount;
                cell->pinnedBox = bx->cell;
                cur = &bx->cell->value;
            }
            continue;
        }
        if (st.isIndex) {
            cell->stepIdxVals.push_back(st.idxReg);
            const Value &idxV = *regPtr(fr, st.idxReg);
            if (auto *bp = tryPayloadMut(*cur)) {
                if (bp->tag() == PayloadTag::List) {
                    auto *lp = static_cast<ListPayload *>(bp);
                    lp->detach();
                    const keel::i64 idx1 = requireI64Index(idxV, "list");
                    if (idx1 < 1 || idx1 > keel::as<keel::i64>(lp->storage->items.size()))
                        throw Error("List borrow index out of bounds", 0, 0, "", "", "nk:index_out_of_bounds");
                    ++lp->storage->borrowPinCount;
                    cell->pinnedList = lp->storage;
                    cur = &lp->storage->items[keel::as<keel::usize>(idx1 - 1)];
                    cell->kind = RefCell::Kind::PinListElem;
                    continue;
                }
                if (bp->tag() == PayloadTag::Dict) {
                    auto *dp = static_cast<DictPayload *>(bp);
                    dp->detach();
                    const keel::u64 h = hashValue(idxV);
                    const keel::i32 slot = dp->storage->findSlot(idxV, h);
                    if (slot < 0)
                        throw Error("Dict borrow key not found", 0, 0, "", "", "nk:key_not_found");
                    ++dp->storage->borrowPinCount;
                    cell->pinnedDict = dp->storage;
                    cell->dictKey = idxV;
                    cur = &dp->storage->entries[keel::as<keel::usize>(slot)].val;
                    cell->kind = RefCell::Kind::PinDictElem;
                    continue;
                }
                if (bp->tag() == PayloadTag::BoxedMat) {
                    auto *bm = static_cast<BoxedMatPayload *>(bp);
                    bm->detach();
                    const keel::i64 idx1 = requireI64Index(idxV, "matrix");
                    ++bm->buf->borrowPinCount;
                    cell->pinnedElemBuf = bm->buf;
                    cur = &bm->buf->elems[keel::as<keel::usize>(idx1 - 1)];
                    cell->kind = RefCell::Kind::PinListElem;
                    continue;
                }
            }
            // Dense matrix element borrow
            if (isDenseMatIdx(*cur)) {
                if (bd.slotKind != BorrowSlotKind::WriteBackStrMat && cur->type() != ValueType::STRING) {
                    DataBuffer *db = cur->detachForElementBorrow();
                    if (db) { Value::pinBorrowBuffer(db); cell->pinnedMatBuf = db; }
                }
                keel::usize lin = 0u, stride = 1u;
                keel::usize nIdx = 0u;
                while (i + nIdx < bd.steps.size() && bd.steps[i + nIdx].isIndex) {
                    const keel::i64 iv = requireI64Index(*regPtr(fr, bd.steps[i + nIdx].idxReg), "matrix");
                    lin += keel::as<keel::usize>(iv - 1) * stride;
                    stride *= logicalDim(cur->dims(), nIdx);
                    ++nIdx;
                }
                cell->matLinearIdx = lin;
                cell->kind = (bd.slotKind == BorrowSlotKind::WriteBackStrMat)
                    ? RefCell::Kind::WriteBackTemp : RefCell::Kind::PinMatElem;
                i += nIdx - 1u;
                break;
            }
        } else if (!st.fieldName.empty()) {
            if (auto *bp = tryPayloadMut(*cur); bp && bp->tag() == PayloadTag::Struct) {
                auto *sp = static_cast<StructInstancePayload *>(bp);
                sp->detach();
                const keel::i32 fi = sp->findFieldIndex(st.fieldName.as_ref());
                if (fi < 0)
                    throw Error(keel::format("Unknown field '{}' in borrow", st.fieldName), 0, 0, "", "", "nk:unknown_field");
                if (bd.slotKind != BorrowSlotKind::WriteBackOptField) {
                    ++sp->storage->borrowPinCount;
                    cell->pinnedStruct = sp->storage;
                }
                cur = &sp->storage->fields[keel::as<keel::usize>(fi)];
            }
        }
    }

    BorrowRecord rec;
    rec.depthId = keel::as<keel::u32>(fr.borrows.size() + 1u);
    rec.cell = cell;
    rec.tempSlotReg = bd.tempSlotReg;
    if (bd.slotKind == BorrowSlotKind::WriteBackOptField || bd.slotKind == BorrowSlotKind::WriteBackDynamicRef) {
        rec.isWriteBack = true;
        cell->kind = RefCell::Kind::WriteBackTemp;
        *regPtr(fr, bd.tempSlotReg) = *cur;
        recordCellDirectPtr(*cell, regPtr(fr, bd.tempSlotReg));
    } else if (bd.slotKind == BorrowSlotKind::WriteBackStrMat) {
        rec.isWriteBack = true;
        rec.isWriteBackStrMat = true;
        cell->kind = RefCell::Kind::WriteBackTemp;
        *regPtr(fr, bd.tempSlotReg) = getElem(*cur, cell->matLinearIdx);
        recordCellDirectPtr(*cell, regPtr(fr, bd.tempSlotReg));
    } else if (cell->kind == RefCell::Kind::PinMatElem) {
        recordCellDirectPtr(*cell, cur); // stores matrix Value*; read/write uses matLinearIdx
    } else {
        recordCellDirectPtr(*cell, cur);
    }
    fr.borrows.push_back(keel::move(rec));
    auto st = keel::make_arc<ObjectState>();
    st->className = keel::String::from("__nk_ref");
    auto rp = keel::make_arc<RefHandlePayload>();
    rp->cell = cell;
    st->native = rp;
    *regPtr(fr, bd.outRefReg) = objects::create("__nk_ref", keel::move(st), true);
}

Value Vm::readBorrow(const Value &refVal)
{
    if (refVal.isObject() && objects::classNameRef(refVal) == "__nk_ref") {
        const auto *rp = static_cast<const RefHandlePayload *>(objects::stateConst(refVal)->native.get());
        RefCell &c = *rp->cell;
        Value *dp = resolveCellDirectPtr(c);
        if (c.kind == RefCell::Kind::PinMatElem) return getElem(*dp, c.matLinearIdx);
        return *dp;
    }
    if (const auto *bp = tryPayload(refVal); bp && bp->tag() == PayloadTag::Box)
        return static_cast<const BoxPayload *>(bp)->cell->value;
    return refVal;
}

Value *Vm::unwrapRefTarget(Value &refVal) noexcept
{
    if (refVal.isObject() && objects::classNameRef(refVal) == "__nk_ref") {
        const auto *rp = static_cast<const RefHandlePayload *>(objects::stateConst(refVal)->native.get());
        if (rp && rp->cell && rp->cell->kind != RefCell::Kind::PinMatElem)
            return resolveCellDirectPtr(*rp->cell);
    }
    return &refVal;
}

void Vm::writeBorrow(Value &refVal, const Value &val)
{
    if (refVal.isObject() && objects::classNameRef(refVal) == "__nk_ref") {
        const auto *rp = static_cast<const RefHandlePayload *>(objects::stateConst(refVal)->native.get());
        RefCell &c = *rp->cell;
        Value *dp = resolveCellDirectPtr(c);
        if (c.kind == RefCell::Kind::PinMatElem) {
            if (!dp->hasUniquePinnedBuffer(c.pinnedMatBuf)) {
                if (c.pinnedMatBuf) Value::unpinBorrowBuffer(c.pinnedMatBuf);
                DataBuffer *db = dp->detachForElementBorrow();
                if (db) Value::pinBorrowBuffer(db);
                c.pinnedMatBuf = db;
            }
            if (void *raw = Value::pinnedBufferData(c.pinnedMatBuf))
                writePinnedElem(raw, dp->type(), c.matLinearIdx, val);
            return;
        }
        *dp = val;
        return;
    }
    if (auto *bp = tryPayloadMut(refVal); bp && bp->tag() == PayloadTag::Box) {
        static_cast<BoxPayload *>(bp)->cell->value = val;
        return;
    }
    refVal = val;
}

void Vm::commitBorrows(Frame &fr, keel::u32 targetDepth)
{
    while (fr.borrows.size() > targetDepth) {
        BorrowRecord rec = keel::move(fr.borrows.back());
        fr.borrows.pop_back();
        RefCell &c = *rec.cell;
        if (rec.isWriteBack) {
            // Transactional leaf write-back: ONLY if intermediate opt fields stayed != none
            const Value leafVal = *regPtr(fr, rec.tempSlotReg);
            Value *rp = resolveCellRootPtr(c);
            if (rec.isWriteBackStrMat) {
                if (rp && !rp->isNone())
                    setElem(*rp, c.matLinearIdx, leafVal);
            } else if (rp) {
                Value *cur = rp;
                bool ok = !cur->isNone();
                for (keel::usize i = 0u; ok && i + 1u < c.steps.size(); ++i) {
                    const auto &st = c.steps[i];
                    if (auto *bp = tryPayloadMut(*cur); bp && bp->tag() == PayloadTag::Struct) {
                        auto *sp = static_cast<StructInstancePayload *>(bp);
                        sp->detach();
                        const keel::i32 fi = sp->findFieldIndex(st.fieldName.as_ref());
                        if (fi < 0) { ok = false; break; }
                        cur = &sp->storage->fields[keel::as<keel::usize>(fi)];
                        if (cur->isNone()) { ok = false; break; }
                    } else { ok = false; break; }
                }
                if (ok && !c.steps.empty()) {
                    const auto &leaf = c.steps.back();
                    if (auto *bp = tryPayloadMut(*cur); bp && bp->tag() == PayloadTag::Struct)
                        static_cast<StructInstancePayload *>(bp)->setField(leaf.fieldName.as_ref(), leafVal);
                }
            }
        }
        if (c.pinnedMatBuf) { Value::unpinBorrowBuffer(c.pinnedMatBuf); c.pinnedMatBuf = nullptr; }
        if (c.pinnedStruct && c.pinnedStruct->borrowPinCount > 0u) --c.pinnedStruct->borrowPinCount;
        if (c.pinnedList && c.pinnedList->borrowPinCount > 0u) --c.pinnedList->borrowPinCount;
        if (c.pinnedDict && c.pinnedDict->borrowPinCount > 0u) --c.pinnedDict->borrowPinCount;
        if (c.pinnedElemBuf && c.pinnedElemBuf->borrowPinCount > 0u) --c.pinnedElemBuf->borrowPinCount;
        if (c.pinnedBox && c.pinnedBox->borrowPinCount > 0u) --c.pinnedBox->borrowPinCount;
    }
}

void Vm::abortBorrows(Frame &fr, keel::u32 targetDepth)
{
    while (fr.borrows.size() > targetDepth) {
        BorrowRecord rec = keel::move(fr.borrows.back());
        fr.borrows.pop_back();
        RefCell &c = *rec.cell;
        // Do NOT write back transactional temp slots on exception unwind!
        if (c.pinnedMatBuf) { Value::unpinBorrowBuffer(c.pinnedMatBuf); c.pinnedMatBuf = nullptr; }
        if (c.pinnedStruct && c.pinnedStruct->borrowPinCount > 0u) --c.pinnedStruct->borrowPinCount;
        if (c.pinnedList && c.pinnedList->borrowPinCount > 0u) --c.pinnedList->borrowPinCount;
        if (c.pinnedDict && c.pinnedDict->borrowPinCount > 0u) --c.pinnedDict->borrowPinCount;
        if (c.pinnedElemBuf && c.pinnedElemBuf->borrowPinCount > 0u) --c.pinnedElemBuf->borrowPinCount;
        if (c.pinnedBox && c.pinnedBox->borrowPinCount > 0u) --c.pinnedBox->borrowPinCount;
    }
}

Value makeRefHandle(keel::Arc<RefCell> cell)
{
    auto rp = keel::make_arc<RefHandlePayload>();
    rp->cell = keel::move(cell);
    auto st = keel::make_arc<ObjectState>();
    st->className = keel::String::from("__nk_ref");
    st->native = keel::move(rp);
    return objects::create("__nk_ref", keel::move(st), true);
}

} // namespace numkit::nk_lang
