#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BATCH_DOUBLE_HPP
    // so that clangd can parse this file by itself
    #include "math/BatchDouble.hpp"
#endif

namespace math
{

DD_MATH_FORCEINLINE Batch<double, 4>::Batch(double x, double y, double z, double w) noexcept :
    lanes{ x, y, z, w }
{
}

DD_MATH_FORCEINLINE Batch<double, 4>::Batch(DoubleVector value) noexcept :
    lanes{ value }
{
}

DD_MATH_FORCEINLINE DoubleVector Batch<double, 4>::ToVector() const noexcept
{
    return lanes;
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Zero() noexcept
{
    return Batch{};
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Replicate(double scalar) noexcept
{
    return Batch{ DoubleVector::Replicate(scalar) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Ramp(double first) noexcept
{
    return Batch{ DoubleVector::Replicate(first) + DoubleVector{ 0.0, 1.0, 2.0, 3.0 } };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Load(const double* ptr) noexcept
{
    return Batch{ DoubleVector::Load(ptr) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Load(const Stored& value) noexcept
{
    return Batch{ DoubleVector::Load(value) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::LoadFloat(const float* ptr) noexcept
{
    return Batch{ DoubleVector::LoadFloat(ptr) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Gather(const double* base, Index index) noexcept
{
    return Batch{ DoubleVector::Gather(base, index) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::GatherFloat(const float* base, Index index) noexcept
{
    return Batch{ DoubleVector::GatherFloat(base, index) };
}

DD_MATH_FORCEINLINE void Batch<double, 4>::Store(double* ptr) const noexcept
{
    lanes.Store(ptr);
}

DD_MATH_FORCEINLINE void Batch<double, 4>::Store(Stored& value) const noexcept
{
    lanes.Store(value);
}

DD_MATH_FORCEINLINE void Batch<double, 4>::StoreFloat(float* ptr) const noexcept
{
    lanes.StoreFloat(ptr);
}

DD_MATH_FORCEINLINE void Batch<double, 4>::Scatter(double* base, Index index) const noexcept
{
    lanes.Scatter(base, index);
}

DD_MATH_FORCEINLINE void Batch<double, 4>::ScatterFloat(float* base, Index index) const noexcept
{
    lanes.ScatterFloat(base, index);
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::FromInt(Index value) noexcept
{
    return Batch{ DoubleVector::FromInt(value) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::FromUInt(Index value) noexcept
{
    return Batch{ DoubleVector::FromUInt(value) };
}

DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<double, 4>::ToInt() const noexcept
{
    return lanes.ToInt();
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::operator+(Batch rhs) const noexcept
{
    return Batch{ lanes + rhs.lanes };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::operator-(Batch rhs) const noexcept
{
    return Batch{ lanes - rhs.lanes };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::operator*(Batch rhs) const noexcept
{
    return Batch{ lanes * rhs.lanes };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::operator/(Batch rhs) const noexcept
{
    return Batch{ lanes / rhs.lanes };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::operator-() const noexcept
{
    return Batch{ -lanes };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::MultiplyAdd(Batch factor, Batch addend) const noexcept
{
    return Batch{ lanes.MultiplyAdd(factor.lanes, addend.lanes) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Min(Batch other) const noexcept
{
    return Batch{ other.lanes.Min(lanes) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Max(Batch other) const noexcept
{
    return Batch{ other.lanes.Max(lanes) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Sqrt() const noexcept
{
    return Batch{ lanes.Sqrt() };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Abs() const noexcept
{
    return Batch{ lanes.Abs() };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Truncate() const noexcept
{
    return Batch{ lanes.Truncate() };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::Floor() const noexcept
{
    return Batch{ lanes.Floor() };
}

DD_MATH_FORCEINLINE Batch<double, 4> Batch<double, 4>::RoundHalfAway() const noexcept
{
    return Batch{ lanes.RoundHalfAway() };
}

DD_MATH_FORCEINLINE BatchMask<4> Batch<double, 4>::CompareEqual(Batch other) const noexcept
{
    return lanes.CompareEqual(other.lanes);
}

DD_MATH_FORCEINLINE BatchMask<4> Batch<double, 4>::CompareNotEqual(Batch other) const noexcept
{
    return lanes.CompareNotEqual(other.lanes);
}

DD_MATH_FORCEINLINE BatchMask<4> Batch<double, 4>::CompareLess(Batch other) const noexcept
{
    return lanes.CompareLess(other.lanes);
}

DD_MATH_FORCEINLINE BatchMask<4> Batch<double, 4>::CompareLessOrEqual(Batch other) const noexcept
{
    return lanes.CompareLessOrEqual(other.lanes);
}

DD_MATH_FORCEINLINE BatchMask<4> Batch<double, 4>::CompareGreater(Batch other) const noexcept
{
    return lanes.CompareGreater(other.lanes);
}

DD_MATH_FORCEINLINE BatchMask<4> Batch<double, 4>::CompareGreaterOrEqual(Batch other) const noexcept
{
    return lanes.CompareGreaterOrEqual(other.lanes);
}

DD_MATH_FORCEINLINE double Batch<double, 4>::HorizontalSum() const noexcept
{
    return lanes.HorizontalSum();
}

DD_MATH_FORCEINLINE double Batch<double, 4>::HorizontalMin() const noexcept
{
    return lanes.HorizontalMin();
}

DD_MATH_FORCEINLINE double Batch<double, 4>::HorizontalMax() const noexcept
{
    return lanes.HorizontalMax();
}

DD_MATH_FORCEINLINE Batch<double, 4> Select(BatchMask<4> mask,
                                            Batch<double, 4> when_clear,
                                            Batch<double, 4> when_set) noexcept
{
    return Batch<double, 4>{ Select(mask, when_clear.ToVector(), when_set.ToVector()) };
}

DD_MATH_FORCEINLINE BatchSinCos SinCos(Batch<double, 4> radians) noexcept
{
    const DoubleSinCosResult both = SinCos(radians.ToVector());
    return BatchSinCos{ Batch<double, 4>{ both.Sin }, Batch<double, 4>{ both.Cos } };
}

DD_MATH_FORCEINLINE Batch<double, 4> Exp(Batch<double, 4> value) noexcept
{
    return Batch<double, 4>{ Exp(value.ToVector()) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Log(Batch<double, 4> value) noexcept
{
    return Batch<double, 4>{ Log(value.ToVector()) };
}

DD_MATH_FORCEINLINE Batch<double, 4> ACos(Batch<double, 4> value) noexcept
{
    return Batch<double, 4>{ ACos(value.ToVector()) };
}

DD_MATH_FORCEINLINE Batch<double, 4> ASin(Batch<double, 4> value) noexcept
{
    return Batch<double, 4>{ ASin(value.ToVector()) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Pow(Batch<double, 4> base, Batch<double, 4> exponent) noexcept
{
    return Batch<double, 4>{ Pow(base.ToVector(), exponent.ToVector()) };
}

DD_MATH_FORCEINLINE Batch<double, 4> ATan2(Batch<double, 4> y, Batch<double, 4> x) noexcept
{
    return Batch<double, 4>{ ATan2(y.ToVector(), x.ToVector()) };
}

DD_MATH_FORCEINLINE Batch<double, 4> Lerp(Batch<double, 4> from,
                                          Batch<double, 4> to,
                                          Batch<double, 4> t) noexcept
{
    return Batch<double, 4>{ Lerp(from.ToVector(), to.ToVector(), t.ToVector()) };
}

}
