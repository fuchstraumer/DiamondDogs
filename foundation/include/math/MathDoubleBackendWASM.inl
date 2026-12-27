#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
    // so that clangd can parse this file by itself
    #include "math/MathDouble.hpp"
#endif

namespace math
{

[[nodiscard]] DoubleVector Select(VectorMaskD mask, DoubleVector when_clear, DoubleVector when_set) noexcept;

namespace detail
{
    // Keeps the low half of each 64-bit lane.
    [[nodiscard]] DD_MATH_FORCEINLINE VectorMaskD NarrowMask(v128_t low, v128_t high) noexcept
    {
        return VectorMaskD{ wasm_i32x4_shuffle(low, high, 0, 2, 4, 6) };
    }

    [[nodiscard]] DD_MATH_FORCEINLINE v128_t ToFloats(DoubleRegister value) noexcept
    {
        const v128_t low = wasm_f32x4_demote_f64x2_zero(value.Low);
        const v128_t high = wasm_f32x4_demote_f64x2_zero(value.High);
        return wasm_i64x2_shuffle(low, high, 0, 2);
    }

    // (y, z, x, w)
    [[nodiscard]] DD_MATH_FORCEINLINE DoubleVector RotateYzx(DoubleRegister value) noexcept
    {
        return DoubleVector{ DoubleRegister{ wasm_i64x2_shuffle(value.Low, value.High, 1, 2),
                                             wasm_i64x2_shuffle(value.Low, value.High, 0, 3) } };
    }
}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector() noexcept
    : data{ wasm_f64x2_const_splat(0.0), wasm_f64x2_const_splat(0.0) }
{
}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector(double x_val,
                                               double y_val,
                                               double z_val,
                                               double w_val) noexcept :
    data{ wasm_f64x2_make(x_val, y_val), wasm_f64x2_make(z_val, w_val) }
{
}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector(double scalar) noexcept
    : data{ wasm_f64x2_splat(scalar), wasm_f64x2_splat(scalar) }
{
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Zero() noexcept
{
    return DoubleVector{};
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Replicate(double scalar) noexcept
{
    return DoubleVector{ scalar };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Load(const double* ptr) noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_v128_load(ptr), wasm_v128_load(ptr + 2) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Load(const Double4& value) noexcept
{
    return Load(&value.x);
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::LoadFloat(const float* ptr) noexcept
{
    return DoubleVector{ detail::DoubleRegister{
        wasm_f64x2_promote_low_f32x4(wasm_v128_load64_zero(ptr)),
        wasm_f64x2_promote_low_f32x4(wasm_v128_load64_zero(ptr + 2)) } };
}

DD_MATH_FORCEINLINE void DoubleVector::Store(double* ptr) const noexcept
{
    wasm_v128_store(ptr, data.Low);
    wasm_v128_store(ptr + 2, data.High);
}

DD_MATH_FORCEINLINE void DoubleVector::Store(Double4& value) const noexcept
{
    Store(&value.x);
}

DD_MATH_FORCEINLINE void DoubleVector::StoreFloat(float* ptr) const noexcept
{
    wasm_v128_store(ptr, detail::ToFloats(data));
}

DD_MATH_FORCEINLINE Float4 DoubleVector::ToFloat4() const noexcept
{
    Float4 out;
    StoreFloat(&out.x);
    return out;
}

DD_MATH_FORCEINLINE void DoubleVector::StoreInt32(int32_t* ptr) const noexcept
{
    ToInt().Store(ptr);
}

DD_MATH_FORCEINLINE void DoubleVector::Scatter(double* base, IntVector4 index) const noexcept
{
    Double4 lanes;
    Int4 at;
    Store(lanes);
    index.Store(at);

    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        base[at[lane]] = lanes[lane];
    }
}

DD_MATH_FORCEINLINE void DoubleVector::ScatterFloat(float* base, IntVector4 index) const noexcept
{
    Double4 lanes;
    Int4 at;
    Store(lanes);
    index.Store(at);

    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        base[at[lane]] = static_cast<float>(lanes[lane]);
    }
}

DD_MATH_FORCEINLINE double DoubleVector::x() const noexcept
{
    return wasm_f64x2_extract_lane(data.Low, 0);
}

DD_MATH_FORCEINLINE double DoubleVector::y() const noexcept
{
    return wasm_f64x2_extract_lane(data.Low, 1);
}

DD_MATH_FORCEINLINE double DoubleVector::z() const noexcept
{
    return wasm_f64x2_extract_lane(data.High, 0);
}

DD_MATH_FORCEINLINE double DoubleVector::w() const noexcept
{
    return wasm_f64x2_extract_lane(data.High, 1);
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator+(DoubleVector rhs) const noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_add(data.Low, rhs.data.Low),
                                                 wasm_f64x2_add(data.High, rhs.data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator-(DoubleVector rhs) const noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_sub(data.Low, rhs.data.Low),
                                                 wasm_f64x2_sub(data.High, rhs.data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator*(DoubleVector rhs) const noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_mul(data.Low, rhs.data.Low),
                                                 wasm_f64x2_mul(data.High, rhs.data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator/(DoubleVector rhs) const noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_div(data.Low, rhs.data.Low),
                                                 wasm_f64x2_div(data.High, rhs.data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator*(double scalar) const noexcept
{
    return *this * DoubleVector{ scalar };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator/(double scalar) const noexcept
{
    return *this / DoubleVector{ scalar };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator-() const noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_neg(data.Low), wasm_f64x2_neg(data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::MultiplyAdd(DoubleVector factor,
                                                           DoubleVector addend) const noexcept
{
    // rounds twice, see k_FusesMultiplyAdd
    return (*this * factor) + addend;
}

DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator+=(DoubleVector rhs) noexcept
{
    *this = *this + rhs;
    return *this;
}

DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator-=(DoubleVector rhs) noexcept
{
    *this = *this - rhs;
    return *this;
}

DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator*=(DoubleVector rhs) noexcept
{
    *this = *this * rhs;
    return *this;
}

DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator*=(double scalar) noexcept
{
    *this = *this * scalar;
    return *this;
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatX() const noexcept
{
    const v128_t lane = wasm_i64x2_shuffle(data.Low, data.Low, 0, 0);
    return DoubleVector{ detail::DoubleRegister{ lane, lane } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatY() const noexcept
{
    const v128_t lane = wasm_i64x2_shuffle(data.Low, data.Low, 1, 1);
    return DoubleVector{ detail::DoubleRegister{ lane, lane } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatZ() const noexcept
{
    const v128_t lane = wasm_i64x2_shuffle(data.High, data.High, 0, 0);
    return DoubleVector{ detail::DoubleRegister{ lane, lane } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatW() const noexcept
{
    const v128_t lane = wasm_i64x2_shuffle(data.High, data.High, 1, 1);
    return DoubleVector{ detail::DoubleRegister{ lane, lane } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Cross(DoubleVector other) const noexcept
{
    const DoubleVector aYzx = detail::RotateYzx(data);
    const DoubleVector bYzx = detail::RotateYzx(other.data);
    const DoubleVector turned = (*this * bYzx) - (aYzx * other);
    const DoubleVector result = detail::RotateYzx(turned.data);
    return DoubleVector{ detail::DoubleRegister{ result.data.Low,
                                                 wasm_f64x2_replace_lane(result.data.High, 1, 0.0) } };
}

template <int N>
DD_MATH_FORCEINLINE double DoubleVector::Dot(DoubleVector other) const noexcept
{
    static_assert(N >= 2 && N <= 4, "DoubleVector::Dot<N> supports N in [2, 4]");
    const DoubleVector product = *this * other;

    if constexpr (N == 2)
    {
        return product.x() + product.y();
    }
    else if constexpr (N == 3)
    {
        return (product.x() + product.y()) + product.z();
    }
    else
    {
        return product.HorizontalSum();
    }
}

template <int N>
DD_MATH_FORCEINLINE DoubleVector DoubleVector::DotVec(DoubleVector other) const noexcept
{
    return DoubleVector{ Dot<N>(other) };
}

template <int N>
DD_MATH_FORCEINLINE double DoubleVector::LengthSq() const noexcept
{
    return Dot<N>(*this);
}

template <int N>
DD_MATH_FORCEINLINE double DoubleVector::Length() const noexcept
{
    return std::sqrt(Dot<N>(*this));
}

template <int N>
DD_MATH_FORCEINLINE DoubleVector DoubleVector::Normalize() const noexcept
{
    static_assert(N >= 2 && N <= 4, "DoubleVector::Normalize<N> supports N in [2, 4]");
    const double lengthSq = Dot<N>(*this);

    if (!(lengthSq > 0.0))
    {
        return Zero();
    }

    const DoubleVector unit = *this / std::sqrt(lengthSq);
    return DoubleVector{ unit.x(), unit.y(), (N >= 3) ? unit.z() : 0.0, (N == 4) ? unit.w() : 0.0 };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Sqrt() const noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_sqrt(data.Low), wasm_f64x2_sqrt(data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Abs() const noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_abs(data.Low), wasm_f64x2_abs(data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Floor() const noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_floor(data.Low), wasm_f64x2_floor(data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Truncate() const noexcept
{
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_trunc(data.Low), wasm_f64x2_trunc(data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Min(DoubleVector other) const noexcept
{
    // the operands are reversed so that other wins a tie, as in the AVX2 backend
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_pmin(other.data.Low, data.Low),
                                                 wasm_f64x2_pmin(other.data.High, data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Max(DoubleVector other) const noexcept
{
    // the operands are reversed so that other wins a tie, as in the AVX2 backend
    return DoubleVector{ detail::DoubleRegister{ wasm_f64x2_pmax(other.data.Low, data.Low),
                                                 wasm_f64x2_pmax(other.data.High, data.High) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Clamp(DoubleVector min_val,
                                                     DoubleVector max_val) const noexcept
{
    return Max(min_val).Min(max_val);
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareEqual(DoubleVector other) const noexcept
{
    return detail::NarrowMask(wasm_f64x2_eq(data.Low, other.data.Low),
                              wasm_f64x2_eq(data.High, other.data.High));
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareNotEqual(DoubleVector other) const noexcept
{
    return detail::NarrowMask(wasm_f64x2_ne(data.Low, other.data.Low),
                              wasm_f64x2_ne(data.High, other.data.High));
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareLess(DoubleVector other) const noexcept
{
    return detail::NarrowMask(wasm_f64x2_lt(data.Low, other.data.Low),
                              wasm_f64x2_lt(data.High, other.data.High));
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareLessOrEqual(DoubleVector other) const noexcept
{
    return detail::NarrowMask(wasm_f64x2_le(data.Low, other.data.Low),
                              wasm_f64x2_le(data.High, other.data.High));
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareGreater(DoubleVector other) const noexcept
{
    return detail::NarrowMask(wasm_f64x2_gt(data.Low, other.data.Low),
                              wasm_f64x2_gt(data.High, other.data.High));
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareGreaterOrEqual(DoubleVector other) const noexcept
{
    return detail::NarrowMask(wasm_f64x2_ge(data.Low, other.data.Low),
                              wasm_f64x2_ge(data.High, other.data.High));
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::IsNaN() const noexcept
{
    return CompareNotEqual(*this);
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::FromInt(IntVector4 value) noexcept
{
    return DoubleVector{ detail::DoubleRegister{
        wasm_f64x2_convert_low_i32x4(value.Data()),
        wasm_f64x2_convert_low_i32x4(wasm_i64x2_shuffle(value.Data(), value.Data(), 1, 1)) } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::FromUInt(IntVector4 value) noexcept
{
    return DoubleVector{ detail::DoubleRegister{
        wasm_f64x2_convert_low_u32x4(value.Data()),
        wasm_f64x2_convert_low_u32x4(wasm_i64x2_shuffle(value.Data(), value.Data(), 1, 1)) } };
}

DD_MATH_FORCEINLINE IntVector4 DoubleVector::ToInt() const noexcept
{
    // the conversion of WASM saturates, and gives 0 for NaN
    const VectorMaskD fits =
        CompareGreater(DoubleVector{ -2147483649.0 }) & CompareLess(DoubleVector{ 2147483648.0 });
    const v128_t low = wasm_i32x4_trunc_sat_f64x2_zero(data.Low);
    const v128_t high = wasm_i32x4_trunc_sat_f64x2_zero(data.High);
    return Select(fits, IntVector4::Replicate(INT32_MIN), IntVector4{ wasm_i64x2_shuffle(low, high, 0, 2) });
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Gather(const double* base, IntVector4 index) noexcept
{
    Int4 at;
    index.Store(at);
    return DoubleVector{ base[at.x], base[at.y], base[at.z], base[at.w] };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::GatherFloat(const float* base, IntVector4 index) noexcept
{
    Float4 lanes;
    Batch<float, 4>::Gather(base, index).Store(lanes);
    return LoadFloat(&lanes.x);
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::RoundHalfAway() const noexcept
{
    const DoubleVector whole = Truncate();
    // exact, so 0.49999999999999994 stays below a half
    const VectorMaskD goesAway = (*this - whole).Abs().CompareGreaterOrEqual(DoubleVector{ 0.5 });
    const v128_t signBit = wasm_f64x2_const_splat(-0.0);
    const v128_t one = wasm_f64x2_const_splat(1.0);
    const DoubleVector signedOne{ detail::DoubleRegister{ wasm_v128_bitselect(data.Low, one, signBit),
                                                          wasm_v128_bitselect(data.High, one, signBit) } };
    // a select and not add-of-zero, so that -0.0 keeps its sign
    return Select(goesAway, whole, whole + signedOne);
}

DD_MATH_FORCEINLINE double DoubleVector::HorizontalSum() const noexcept
{
    const v128_t pairs = wasm_f64x2_add(data.Low, data.High);
    return wasm_f64x2_extract_lane(pairs, 0) + wasm_f64x2_extract_lane(pairs, 1);
}

DD_MATH_FORCEINLINE double DoubleVector::HorizontalMin() const noexcept
{
    const v128_t pairs = wasm_f64x2_pmin(data.High, data.Low);
    const double xz = wasm_f64x2_extract_lane(pairs, 0);
    const double yw = wasm_f64x2_extract_lane(pairs, 1);
    return (xz < yw) ? xz : yw;
}

DD_MATH_FORCEINLINE double DoubleVector::HorizontalMax() const noexcept
{
    const v128_t pairs = wasm_f64x2_pmax(data.High, data.Low);
    const double xz = wasm_f64x2_extract_lane(pairs, 0);
    const double yw = wasm_f64x2_extract_lane(pairs, 1);
    return (xz > yw) ? xz : yw;
}

DD_MATH_FORCEINLINE DoubleVector Select(VectorMaskD mask,
                                        DoubleVector when_clear,
                                        DoubleVector when_set) noexcept
{
    const detail::DoubleRegister clear = when_clear.Data();
    const detail::DoubleRegister set = when_set.Data();
    const v128_t low = wasm_i64x2_extend_low_i32x4(mask.Data());
    const v128_t high = wasm_i64x2_extend_high_i32x4(mask.Data());
    return DoubleVector{ detail::DoubleRegister{ wasm_v128_bitselect(set.Low, clear.Low, low),
                                                 wasm_v128_bitselect(set.High, clear.High, high) } };
}

inline DoubleVector Lerp(DoubleVector from, DoubleVector to, DoubleVector t) noexcept
{
    const DoubleVector zero = DoubleVector::Zero();
    const DoubleVector one{ 1.0 };
    const DoubleVector along = from + (t * (to - from));
    const DoubleVector mixed = (t * to) + ((one - t) * from);

    // the branches of the library: past the end is the end, and t = 1 gives the end exactly
    const DoubleVector rising = Select(along.CompareGreater(to), along, to);
    const DoubleVector falling = Select(to.CompareGreater(along), along, to);
    const DoubleVector monotonic = Select(to.CompareGreater(from), falling, rising);
    const DoubleVector sameSign = Select(t.CompareGreaterOrEqual(one), monotonic, to);
    const VectorMaskD signsDiffer = (zero.CompareGreaterOrEqual(from) & to.CompareGreaterOrEqual(zero)) |
                                    (from.CompareGreaterOrEqual(zero) & zero.CompareGreaterOrEqual(to));
    return Select(signsDiffer, sameSign, mixed);
}

}
