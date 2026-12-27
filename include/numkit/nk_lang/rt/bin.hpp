#pragma once
// include/numkit/nk_lang/rt/bin.hpp
// Pure-keel binary POD packer/unpacker for AOT .nk `use("bin")` (§4.5.2).

#include <keel/array.h>
#include <keel/core.h>
#include <numkit/nk_lang/rt/tensor.hpp>

namespace numkit::nk_lang::rt {

enum class BinEndian : keel::u8 { Little = 0u, Big = 1u };
enum class BinAlign  : keel::u8 { Packed = 0u, C = 1u };

inline bool hostIsLittleEndian() noexcept {
    const keel::u16 one = 1u;
    return (*reinterpret_cast<const keel::u8 *>(&one)) == 1u;
}

inline keel::usize binAlignUp(keel::usize off, keel::usize align) noexcept {
    if (align <= 1u) return off;
    const keel::usize rem = off % align;
    return rem == 0u ? off : (off + (align - rem));
}

inline void binWriteBits(keel::Array<keel::u8> &out, keel::u64 bits, keel::usize width, BinEndian endian) {
    if (endian == BinEndian::Little) {
        for (keel::usize i = 0u; i < width; ++i)
            out.push_back(keel::as<keel::u8>((bits >> (i * 8u)) & 0xFFULL));
    } else {
        for (keel::usize i = width; i > 0u; --i)
            out.push_back(keel::as<keel::u8>((bits >> ((i - 1u) * 8u)) & 0xFFULL));
    }
}

inline keel::u64 binReadBits(const keel::u8 *src, keel::usize len, keel::usize &off,
                               keel::usize width, BinEndian endian) {
    if (off > len || width > (len - off))
        raiseError("nk:bin_eof", "Unexpected end of buffer in bin.unpack");
    keel::u64 val = 0ULL;
    if (endian == BinEndian::Little) {
        for (keel::usize i = 0u; i < width; ++i) val |= keel::as<keel::u64>(src[off + i]) << (i * 8u);
    } else {
        for (keel::usize i = 0u; i < width; ++i) val = (val << 8u) | keel::as<keel::u64>(src[off + i]);
    }
    off += width;
    return val;
}

template <typename T> inline keel::usize binAlignOf(BinAlign al) noexcept {
    if (al == BinAlign::Packed) return 1u;
    if constexpr (requires { T::nk_bin_align_c(); }) return T::nk_bin_align_c();
    else if constexpr (isComplexV<T>) return sizeof(decltype(T{}.real()));
    else return alignof(T);
}

inline void binWrite(keel::Array<keel::u8> &out, bool v, BinEndian, BinAlign) { out.push_back(v ? 1u : 0u); }
inline void binWrite(keel::Array<keel::u8> &out, keel::i8 v, BinEndian e, BinAlign) { binWriteBits(out, keel::as<keel::u8>(v), 1u, e); }
inline void binWrite(keel::Array<keel::u8> &out, keel::u8 v, BinEndian e, BinAlign) { binWriteBits(out, v, 1u, e); }
inline void binWrite(keel::Array<keel::u8> &out, keel::i16 v, BinEndian e, BinAlign) { binWriteBits(out, keel::as<keel::u16>(v), 2u, e); }
inline void binWrite(keel::Array<keel::u8> &out, keel::u16 v, BinEndian e, BinAlign) { binWriteBits(out, v, 2u, e); }
inline void binWrite(keel::Array<keel::u8> &out, keel::i32 v, BinEndian e, BinAlign) { binWriteBits(out, keel::as<keel::u32>(v), 4u, e); }
inline void binWrite(keel::Array<keel::u8> &out, keel::u32 v, BinEndian e, BinAlign) { binWriteBits(out, v, 4u, e); }
inline void binWrite(keel::Array<keel::u8> &out, keel::i64 v, BinEndian e, BinAlign) { binWriteBits(out, keel::as<keel::u64>(v), 8u, e); }
inline void binWrite(keel::Array<keel::u8> &out, keel::u64 v, BinEndian e, BinAlign) { binWriteBits(out, v, 8u, e); }
inline void binWrite(keel::Array<keel::u8> &out, keel::f32 v, BinEndian e, BinAlign) {
    keel::u32 b = 0u; keel::mem_copy(&b, &v, sizeof(b)); binWriteBits(out, b, 4u, e);
}
inline void binWrite(keel::Array<keel::u8> &out, keel::f64 v, BinEndian e, BinAlign) {
    keel::u64 b = 0ULL; keel::mem_copy(&b, &v, sizeof(b)); binWriteBits(out, b, 8u, e);
}
inline void binWrite(keel::Array<keel::u8> &out, c64 v, BinEndian e, BinAlign al) {
    binWrite(out, v.real(), e, al); binWrite(out, v.imag(), e, al);
}
inline void binWrite(keel::Array<keel::u8> &out, c128 v, BinEndian e, BinAlign al) {
    binWrite(out, v.real(), e, al); binWrite(out, v.imag(), e, al);
}
template <typename T>
inline void binWrite(keel::Array<keel::u8> &out, const Tensor<T> &t, BinEndian e, BinAlign al) {
    for (keel::usize i = 0u; i < t.numel(); ++i) binWrite(out, t.raw()[i], e, al);
}
template <typename T>
requires (keel::IsEnum<T>)
inline void binWrite(keel::Array<keel::u8> &out, T v, BinEndian e, BinAlign al) {
    using U = keel::UnderlyingType<T>;
    binWrite(out, static_cast<U>(v), e, al);
}
template <typename T>
requires requires(keel::Array<keel::u8> &o, const T &x, BinEndian e, BinAlign a) { T::nk_bin_pack(o, x, e, a); }
inline void binWrite(keel::Array<keel::u8> &out, const T &x, BinEndian e, BinAlign al) {
    T::nk_bin_pack(out, x, e, al);
}

template <typename T> inline T binRead(const keel::u8 *src, keel::usize len, keel::usize &off, BinEndian e, BinAlign al);

template <> inline bool binRead<bool>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian, BinAlign) {
    if (o >= l) raiseError("nk:bin_eof", "Unexpected end of buffer in bin.unpack");
    const keel::u8 b = s[o++];
    if (b != 0u && b != 1u) raiseError("nk:bin_invalid_bool", "Invalid boolean byte in bin.unpack");
    return b == 1u;
}
template <> inline keel::i8  binRead<keel::i8>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign)  { return keel::as<keel::i8>(keel::as<keel::u8>(binReadBits(s, l, o, 1u, e))); }
template <> inline keel::u8  binRead<keel::u8>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign)  { return keel::as<keel::u8>(binReadBits(s, l, o, 1u, e)); }
template <> inline keel::i16 binRead<keel::i16>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign) { return keel::as<keel::i16>(keel::as<keel::u16>(binReadBits(s, l, o, 2u, e))); }
template <> inline keel::u16 binRead<keel::u16>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign) { return keel::as<keel::u16>(binReadBits(s, l, o, 2u, e)); }
template <> inline keel::i32 binRead<keel::i32>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign) { return keel::as<keel::i32>(keel::as<keel::u32>(binReadBits(s, l, o, 4u, e))); }
template <> inline keel::u32 binRead<keel::u32>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign) { return keel::as<keel::u32>(binReadBits(s, l, o, 4u, e)); }
template <> inline keel::i64 binRead<keel::i64>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign) { return keel::as<keel::i64>(binReadBits(s, l, o, 8u, e)); }
template <> inline keel::u64 binRead<keel::u64>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign) { return binReadBits(s, l, o, 8u, e); }
template <> inline keel::f32 binRead<keel::f32>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign) {
    const keel::u32 b = keel::as<keel::u32>(binReadBits(s, l, o, 4u, e));
    keel::f32 x = 0.0f; keel::mem_copy(&x, &b, sizeof(x)); return x;
}
template <> inline keel::f64 binRead<keel::f64>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign) {
    const keel::u64 b = binReadBits(s, l, o, 8u, e);
    keel::f64 x = 0.0; keel::mem_copy(&x, &b, sizeof(x)); return x;
}
template <> inline c64 binRead<c64>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign al) {
    const keel::f32 re = binRead<keel::f32>(s, l, o, e, al);
    const keel::f32 im = binRead<keel::f32>(s, l, o, e, al);
    return c64(re, im);
}
template <> inline c128 binRead<c128>(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign al) {
    const keel::f64 re = binRead<keel::f64>(s, l, o, e, al);
    const keel::f64 im = binRead<keel::f64>(s, l, o, e, al);
    return c128(re, im);
}

template <typename T>
inline T binReadAny(const keel::u8 *s, keel::usize l, keel::usize &o, BinEndian e, BinAlign al) {
    if constexpr (requires { T::nk_bin_unpack(s, l, o, e, al); }) {
        return T::nk_bin_unpack(s, l, o, e, al);
    } else if constexpr (keel::IsEnum<T>) {
        using U = keel::UnderlyingType<T>;
        const U raw = binRead<U>(s, l, o, e, al);
        return EnumMeta<T>::fromInt(raw);
    } else {
        return binRead<T>(s, l, o, e, al);
    }
}

template <typename T>
inline Tensor<keel::u8> binPack(const T &val, BinEndian endian = BinEndian::Little,
                                  BinAlign align = BinAlign::Packed) {
    keel::Array<keel::u8> buf;
    binWrite(buf, val, endian, align);
    const keel::usize sh[2] = {1u, buf.size()};
    Tensor<keel::u8> out = Tensor<keel::u8>::uninitNd(keel::ArrayRef<keel::usize>(sh, 2u));
    if (!buf.empty()) keel::mem_copy(out.rawMut(), buf.data(), buf.size());
    return stampRank(keel::move(out), 2u);
}

template <typename T>
struct BinUnpackResult {
    T out0{};
    keel::i64 out1 = 1;
};

template <typename T>
inline BinUnpackResult<T> binUnpack(const Tensor<keel::u8> &bytes, keel::i64 offset1 = 1,
                                        BinEndian endian = BinEndian::Little,
                                        BinAlign align = BinAlign::Packed) {
    if (offset1 < 1) raiseError("nk:index_out_of_bounds", "bin.unpack offset must be >= 1");
    const keel::usize start0 = keel::as<keel::usize>(offset1 - 1);
    if (start0 > bytes.numel()) raiseError("nk:bin_eof", "bin.unpack offset past end of buffer");
    keel::usize cursor = start0;
    T val = binReadAny<T>(bytes.raw(), bytes.numel(), cursor, endian, align);
    return BinUnpackResult<T>{keel::move(val), keel::as<keel::i64>(cursor + 1u)};
}

} // namespace numkit::nk_lang::rt
