#pragma once
// include/numkit/nk_lang/rt/containers.hpp
// Pinned COW List<T> and Dict<K, V> runtime containers for AOT .nk programs.

#include <keel/array.h>
#include <keel/hash_map.h>
#include <keel/rc.h>
#include <keel/smart_ptr.h>

namespace numkit::nk_lang::rt {

template <typename T>
struct ListBuf {
    keel::Array<T> items;
    keel::u32 borrowPinCount = 0u;
    ListBuf() noexcept = default;
    explicit ListBuf(keel::Array<T> d) noexcept : items(keel::move(d)), borrowPinCount(0u) {}
};

template <typename T>
struct List {
    keel::Arc<ListBuf<T>> buf;
    List() = default;
    List(const List &o) {
        if (o.buf && o.buf->borrowPinCount > 0u) buf = keel::Arc<ListBuf<T>>::make(o.buf->items.clone());
        else buf = o.buf;
    }
    List &operator=(const List &o) {
        if (this != &o) {
            if (o.buf && o.buf->borrowPinCount > 0u) buf = keel::Arc<ListBuf<T>>::make(o.buf->items.clone());
            else buf = o.buf;
        }
        return *this;
    }
    List(List &&) noexcept = default;
    List &operator=(List &&) noexcept = default;
    ~List() noexcept = default;

    void ensureOwned() {
        if (!buf) buf = keel::Arc<ListBuf<T>>::make();
        else if (buf.use_count() > 1u) buf = keel::Arc<ListBuf<T>>::make(buf->items.clone());
    }
    void ensureUnpinned() {
        if (buf && buf->borrowPinCount > 0u)
            raiseError("nk:pinned_container_mutation", "Cannot structurally mutate list while element borrow is active");
        ensureOwned();
    }
    void detachForBorrow() { ensureOwned(); }
    [[nodiscard]] keel::usize len() const noexcept { return buf ? buf->items.size() : 0u; }
    [[nodiscard]] keel::usize size() const noexcept { return len(); }
    [[nodiscard]] bool isEmpty() const noexcept { return len() == 0u; }
    void push(const T &v) { ensureUnpinned(); buf->items.push_back(cloneVal(v)); }
    void push(T &&v) { ensureUnpinned(); buf->items.push_back(keel::move(v)); }
    T pop() {
        ensureUnpinned();
        if (buf->items.empty()) raiseError("nk:index_out_of_bounds", "pop on empty list");
        T v = keel::move(buf->items.back());
        buf->items.pop_back();
        return v;
    }
    void clear() { ensureUnpinned(); buf->items.clear(); }
    void swapElems(keel::i64 i1, keel::i64 j1) {
        ensureOwned();
        const keel::usize a = checkIdx1Int(i1, len()), b = checkIdx1Int(j1, len());
        if (a != b) keel::swap(buf->items[a], buf->items[b]);
    }
    [[nodiscard]] const T &at1(keel::i64 i1) const {
        if (!buf) raiseError("nk:index_out_of_bounds", "list index out of bounds");
        return buf->items[checkIdx1Int(i1, buf->items.size())];
    }
    [[nodiscard]] T &at1Mut(keel::i64 i1) {
        ensureOwned();
        return buf->items[checkIdx1Int(i1, buf->items.size())];
    }
    [[nodiscard]] const T &operator[](keel::usize i0) const noexcept { return buf->items[i0]; }
    [[nodiscard]] T &operator[](keel::usize i0) noexcept { return buf->items[i0]; }
    [[nodiscard]] List clone() const { return *this; }
    [[nodiscard]] static List fromItems(keel::ArrayRef<T> src) {
        List out;
        out.buf = keel::Arc<ListBuf<T>>::make();
        out.buf->items.reserve(src.size());
        for (keel::usize i = 0u; i < src.size(); ++i) out.buf->items.push_back(cloneVal(src[i]));
        return out;
    }
    void nk_trace(keel::RcTraceVisitor &v) noexcept {
        if (buf) for (keel::usize i = 0u; i < buf->items.size(); ++i) v.trace_value(buf->items[i]);
    }
    [[nodiscard]] bool operator==(const List &o) const noexcept {
        if (len() != o.len()) return false;
        for (keel::usize i = 0u; i < len(); ++i) if (!((*this)[i] == o[i])) return false;
        return true;
    }
    [[nodiscard]] bool operator!=(const List &o) const noexcept { return !(*this == o); }
};

template <typename T>
struct ListPinGuard {
    List<T> *l = nullptr;
    explicit ListPinGuard(List<T> &ref) : l(&ref) {
        l->detachForBorrow();
        ++l->buf->borrowPinCount;
    }
    ListPinGuard(const ListPinGuard &) = delete;
    ListPinGuard &operator=(const ListPinGuard &) = delete;
    ~ListPinGuard() noexcept {
        if (l && l->buf && l->buf->borrowPinCount > 0u) --l->buf->borrowPinCount;
    }
};

template <typename K, typename V>
struct DictBuf {
    keel::HashMap<K, V> map;
    keel::u32 borrowPinCount = 0u;
    DictBuf() noexcept = default;
    explicit DictBuf(keel::HashMap<K, V> m) noexcept : map(keel::move(m)), borrowPinCount(0u) {}
};

template <typename K, typename V>
struct Dict {
    keel::Arc<DictBuf<K, V>> buf;
    Dict() = default;
    Dict(const Dict &o) {
        if (o.buf && o.buf->borrowPinCount > 0u) buf = keel::Arc<DictBuf<K, V>>::make(o.buf->map.clone());
        else buf = o.buf;
    }
    Dict &operator=(const Dict &o) {
        if (this != &o) {
            if (o.buf && o.buf->borrowPinCount > 0u) buf = keel::Arc<DictBuf<K, V>>::make(o.buf->map.clone());
            else buf = o.buf;
        }
        return *this;
    }
    Dict(Dict &&) noexcept = default;
    Dict &operator=(Dict &&) noexcept = default;
    ~Dict() noexcept = default;

    void ensureOwned() {
        if (!buf) buf = keel::Arc<DictBuf<K, V>>::make();
        else if (buf.use_count() > 1u) buf = keel::Arc<DictBuf<K, V>>::make(buf->map.clone());
    }
    void detachForBorrow() { ensureOwned(); }
    [[nodiscard]] keel::usize len() const noexcept { return buf ? buf->map.size() : 0u; }
    [[nodiscard]] bool isEmpty() const noexcept { return len() == 0u; }
    [[nodiscard]] bool has(const K &k) const noexcept { return buf && buf->map.contains(k); }
    [[nodiscard]] Dict clone() const { return *this; }
    void set(const K &k, const V &v) {
        if (buf && buf->borrowPinCount > 0u && !buf->map.contains(k))
            raiseError("nk:pinned_container_mutation", "Cannot insert new dict key while element borrow is active");
        ensureOwned();
        buf->map.put(cloneVal(k), cloneVal(v));
    }
    [[nodiscard]] V get(const K &k) const {
        if (buf) { if (const V *p = buf->map.get(k)) return cloneVal(*p); }
        raiseError("nk:key_not_found", "Key not found in dict");
    }
    [[nodiscard]] Opt<V> tryGet(const K &k) const {
        if (buf) { if (const V *p = buf->map.get(k)) return Opt<V>(cloneVal(*p)); }
        return keel::kNullOpt;
    }
    [[nodiscard]] V &atMutExisting(const K &k) {
        ensureOwned();
        if (V *p = buf->map.get(k)) return *p;
        raiseError("nk:key_not_found", "Cannot borrow missing dict key");
    }
    void remove(const K &k) {
        if (buf && buf->borrowPinCount > 0u)
            raiseError("nk:pinned_container_mutation", "Cannot remove dict key while element borrow is active");
        ensureOwned();
        keel::discard(buf->map.remove(k));
    }
    void clear() {
        if (buf && buf->borrowPinCount > 0u)
            raiseError("nk:pinned_container_mutation", "Cannot clear dict while element borrow is active");
        ensureOwned();
        buf->map.clear();
    }
    void nk_trace(keel::RcTraceVisitor &v) noexcept {
        if (buf) for (auto &[k, val] : buf->map) { keel::unused(k); v.trace_value(val); }
    }
};

template <typename K, typename V>
struct DictPinGuard {
    Dict<K, V> *d = nullptr;
    explicit DictPinGuard(Dict<K, V> &ref) : d(&ref) {
        d->detachForBorrow();
        ++d->buf->borrowPinCount;
    }
    DictPinGuard(const DictPinGuard &) = delete;
    DictPinGuard &operator=(const DictPinGuard &) = delete;
    ~DictPinGuard() noexcept {
        if (d && d->buf && d->buf->borrowPinCount > 0u) --d->buf->borrowPinCount;
    }
};

} // namespace numkit::nk_lang::rt
