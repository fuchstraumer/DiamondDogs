#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BATCH_DOUBLE_HPP
#define DIAMONDDOGS_FOUNDATION_MATH_BATCH_DOUBLE_HPP
#include "math/Batch.hpp"
#include "math/MathDouble.hpp"

// Four doubles as four items side by side, with the interface of the other batches. It has the lanes of a
// DoubleVector, and that conversion is explicit in both directions.
namespace math
{

template <>
struct Batch<double, 4>
{
public:
    static constexpr int32_t k_Lanes = 4;
    using Mask = BatchMask<4>;
    using Index = Batch<int32_t, 4>;
    using Stored = Double4;

    Batch() noexcept = default;
    Batch(double x, double y, double z, double w) noexcept;
    explicit Batch(DoubleVector value) noexcept;
    [[nodiscard]] DoubleVector ToVector() const noexcept;

    [[nodiscard]] static Batch Zero() noexcept;
    [[nodiscard]] static Batch Replicate(double scalar) noexcept;
    // Lane i is first + i.
    [[nodiscard]] static Batch Ramp(double first) noexcept;
    // No alignment requirement. The float forms convert.
    [[nodiscard]] static Batch Load(const double* ptr) noexcept;
    [[nodiscard]] static Batch Load(const Stored& value) noexcept;
    [[nodiscard]] static Batch LoadFloat(const float* ptr) noexcept;
    // Lane i reads base[index lane i].
    [[nodiscard]] static Batch Gather(const double* base, Index index) noexcept;
    [[nodiscard]] static Batch GatherFloat(const float* base, Index index) noexcept;
    void Store(double* ptr) const noexcept;
    void Store(Stored& value) const noexcept;
    void StoreFloat(float* ptr) const noexcept;
    // In lane order: the highest lane wins when two lanes have one index. Not usable for +=.
    void Scatter(double* base, Index index) const noexcept;
    void ScatterFloat(float* base, Index index) const noexcept;

    [[nodiscard]] static Batch FromInt(Index value) noexcept;
    // Each lane is read as a uint32_t. The conversion is exact.
    [[nodiscard]] static Batch FromUInt(Index value) noexcept;
    // Truncates toward zero. A NaN, or a value outside the int32_t range, gives INT32_MIN.
    [[nodiscard]] Index ToInt() const noexcept;

    [[nodiscard]] Batch operator+(Batch rhs) const noexcept;
    [[nodiscard]] Batch operator-(Batch rhs) const noexcept;
    [[nodiscard]] Batch operator*(Batch rhs) const noexcept;
    [[nodiscard]] Batch operator/(Batch rhs) const noexcept;
    [[nodiscard]] Batch operator-() const noexcept;
    // (this * factor) + addend. See k_FusesMultiplyAdd.
    [[nodiscard]] Batch MultiplyAdd(Batch factor, Batch addend) const noexcept;
    // std::min(*this, other) and std::max(*this, other), lane by lane: *this wins a tie, as in every batch.
    // In DoubleVector::Min and Max the other operand wins.
    [[nodiscard]] Batch Min(Batch other) const noexcept;
    [[nodiscard]] Batch Max(Batch other) const noexcept;
    [[nodiscard]] Batch Sqrt() const noexcept;
    [[nodiscard]] Batch Abs() const noexcept;
    [[nodiscard]] Batch Truncate() const noexcept;
    [[nodiscard]] Batch Floor() const noexcept;
    // std::round: halfway cases go away from zero.
    [[nodiscard]] Batch RoundHalfAway() const noexcept;

    // NaN operands compare false, except in CompareNotEqual.
    [[nodiscard]] Mask CompareEqual(Batch other) const noexcept;
    [[nodiscard]] Mask CompareNotEqual(Batch other) const noexcept;
    [[nodiscard]] Mask CompareLess(Batch other) const noexcept;
    [[nodiscard]] Mask CompareLessOrEqual(Batch other) const noexcept;
    [[nodiscard]] Mask CompareGreater(Batch other) const noexcept;
    [[nodiscard]] Mask CompareGreaterOrEqual(Batch other) const noexcept;

    // (l0 + l2) + (l1 + l3), and the same pairs for the other two.
    [[nodiscard]] double HorizontalSum() const noexcept;
    [[nodiscard]] double HorizontalMin() const noexcept;
    [[nodiscard]] double HorizontalMax() const noexcept;

private:
    DoubleVector lanes;
};

[[nodiscard]] Batch<double, 4> Select(BatchMask<4> mask,
                                      Batch<double, 4> when_clear,
                                      Batch<double, 4> when_set) noexcept;

struct BatchSinCos
{
    Batch<double, 4> Sin;
    Batch<double, 4> Cos;
};

// The functions of MathDouble.hpp, with their accuracy
[[nodiscard]] BatchSinCos SinCos(Batch<double, 4> radians) noexcept;
[[nodiscard]] Batch<double, 4> Exp(Batch<double, 4> value) noexcept;
[[nodiscard]] Batch<double, 4> Log(Batch<double, 4> value) noexcept;
[[nodiscard]] Batch<double, 4> Pow(Batch<double, 4> base, Batch<double, 4> exponent) noexcept;
[[nodiscard]] Batch<double, 4> ACos(Batch<double, 4> value) noexcept;
[[nodiscard]] Batch<double, 4> ASin(Batch<double, 4> value) noexcept;
[[nodiscard]] Batch<double, 4> ATan2(Batch<double, 4> y, Batch<double, 4> x) noexcept;
[[nodiscard]] Batch<double, 4> Lerp(Batch<double, 4> from, Batch<double, 4> to, Batch<double, 4> t) noexcept;

}

#include "math/BatchDouble.inl"

#endif // !DIAMONDDOGS_FOUNDATION_MATH_BATCH_DOUBLE_HPP
