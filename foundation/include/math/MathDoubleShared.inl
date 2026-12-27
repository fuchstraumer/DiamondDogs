#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
    // so that clangd can parse this file by itself
    #include "math/MathDouble.hpp"
#endif
#include <cassert>

// What the scalar and the WASM backend share: std:: calls per lane, and the types made of DoubleVector
namespace math
{

namespace detail
{
    template <typename Function>
    [[nodiscard]] DD_MATH_FORCEINLINE DoubleVector ForEachLane(DoubleVector value,
                                                               const Function& function) noexcept
    {
        Double4 v;
        value.Store(v);
        return DoubleVector{ function(v.x), function(v.y), function(v.z), function(v.w) };
    }

    template <typename Function>
    [[nodiscard]] DD_MATH_FORCEINLINE DoubleVector ForEachLane(DoubleVector first,
                                                               DoubleVector second,
                                                               const Function& function) noexcept
    {
        Double4 a;
        Double4 b;
        first.Store(a);
        second.Store(b);
        return DoubleVector{ function(a.x, b.x), function(a.y, b.y), function(a.z, b.z), function(a.w, b.w) };
    }
}

inline DoubleSinCosResult SinCos(DoubleVector radians) noexcept
{
    return DoubleSinCosResult
    {
        .Sin = detail::ForEachLane(radians, [](double x) { return std::sin(x); }),
        .Cos = detail::ForEachLane(radians, [](double x) { return std::cos(x); }),
    };
}

inline DoubleVector Exp(DoubleVector value) noexcept
{
    return detail::ForEachLane(value, [](double x) { return std::exp(x); });
}

inline DoubleVector Log(DoubleVector value) noexcept
{
    return detail::ForEachLane(value, [](double x) { return std::log(x); });
}

inline DoubleVector ACos(DoubleVector value) noexcept
{
    return detail::ForEachLane(value, [](double x) { return std::acos(x); });
}

inline DoubleVector ASin(DoubleVector value) noexcept
{
    return detail::ForEachLane(value, [](double x) { return std::asin(x); });
}

inline DoubleVector Pow(DoubleVector base, DoubleVector exponent) noexcept
{
    return detail::ForEachLane(base, exponent, [](double b, double e) { return std::pow(b, e); });
}

inline DoubleVector ATan2(DoubleVector y, DoubleVector x) noexcept
{
    return detail::ForEachLane(y, x, [](double a, double b) { return std::atan2(a, b); });
}

// ============================================================================
// DoubleVector3x4 & DoubleFrustumSoA
// ============================================================================

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Replicate(const Double3& point) noexcept
{
    return DoubleVector3x4{
        DoubleVector::Replicate(point.x),
        DoubleVector::Replicate(point.y),
        DoubleVector::Replicate(point.z)
    };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Load4(
    const Double3& p0,
    const Double3& p1,
    const Double3& p2,
    const Double3& p3) noexcept
{
    return DoubleVector3x4{
        DoubleVector{ p0.x, p1.x, p2.x, p3.x },
        DoubleVector{ p0.y, p1.y, p2.y, p3.y },
        DoubleVector{ p0.z, p1.z, p2.z, p3.z }
    };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Load4Contiguous(const Double3* points) noexcept
{
    return Load4(points[0], points[1], points[2], points[3]);
}

DD_MATH_FORCEINLINE void DoubleVector3x4::StoreRelativeFloat4(
    const Double3& origin,
    Float4& out0,
    Float4& out1,
    Float4& out2,
    Float4& out3,
    DoubleVector w_lanes) const noexcept
{
    const DoubleVector relativeX = x - DoubleVector::Replicate(origin.x);
    const DoubleVector relativeY = y - DoubleVector::Replicate(origin.y);
    const DoubleVector relativeZ = z - DoubleVector::Replicate(origin.z);
    const Float4 xs = relativeX.ToFloat4();
    const Float4 ys = relativeY.ToFloat4();
    const Float4 zs = relativeZ.ToFloat4();
    const Float4 ws = w_lanes.ToFloat4();

    out0 = Float4{ xs.x, ys.x, zs.x, ws.x };
    out1 = Float4{ xs.y, ys.y, zs.y, ws.y };
    out2 = Float4{ xs.z, ys.z, zs.z, ws.z };
    out3 = Float4{ xs.w, ys.w, zs.w, ws.w };
}

DD_MATH_FORCEINLINE void DoubleVector3x4::StoreRelativeFloat4Contiguous(
    const Double3& origin,
    Float4* out_points,
    DoubleVector w_lanes) const noexcept
{
    StoreRelativeFloat4(origin, out_points[0], out_points[1], out_points[2], out_points[3], w_lanes);
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator+(const DoubleVector3x4& rhs) const noexcept
{
    return DoubleVector3x4{ x + rhs.x, y + rhs.y, z + rhs.z };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator-(const DoubleVector3x4& rhs) const noexcept
{
    return DoubleVector3x4{ x - rhs.x, y - rhs.y, z - rhs.z };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator-() const noexcept
{
    return DoubleVector3x4{ -x, -y, -z };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator*(double scalar) const noexcept
{
    return DoubleVector3x4{ x * scalar, y * scalar, z * scalar };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator*(DoubleVector lane_scale) const noexcept
{
    return DoubleVector3x4{ x * lane_scale, y * lane_scale, z * lane_scale };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::MultiplyAdd(
    const DoubleVector3x4& factor,
    const DoubleVector3x4& addend) const noexcept
{
    return DoubleVector3x4{
        x.MultiplyAdd(factor.x, addend.x),
        y.MultiplyAdd(factor.y, addend.y),
        z.MultiplyAdd(factor.z, addend.z)
    };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::MultiplyAdd(
    DoubleVector lane_scale,
    const DoubleVector3x4& addend) const noexcept
{
    return DoubleVector3x4{
        x.MultiplyAdd(lane_scale, addend.x),
        y.MultiplyAdd(lane_scale, addend.y),
        z.MultiplyAdd(lane_scale, addend.z)
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector3x4::Dot(const DoubleVector3x4& other) const noexcept
{
    return z.MultiplyAdd(other.z, y.MultiplyAdd(other.y, x * other.x));
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Cross(const DoubleVector3x4& other) const noexcept
{
    const DoubleVector negatedZy = -(z * other.y);
    const DoubleVector negatedXz = -(x * other.z);
    const DoubleVector negatedYx = -(y * other.x);
    return DoubleVector3x4{
        y.MultiplyAdd(other.z, negatedZy),
        z.MultiplyAdd(other.x, negatedXz),
        x.MultiplyAdd(other.y, negatedYx)
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector3x4::LengthSq() const noexcept
{
    return Dot(*this);
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector3x4::Length() const noexcept
{
    return LengthSq().Sqrt();
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Normalize() const noexcept
{
    const DoubleVector len_sq = LengthSq();
    const VectorMaskD nonzero = len_sq.CompareGreater(DoubleVector::Zero());
    const DoubleVector inv_len = Select(nonzero,
                                        DoubleVector::Zero(),
                                        DoubleVector::Replicate(1.0) / len_sq.Sqrt());
    return DoubleVector3x4{ x * inv_len, y * inv_len, z * inv_len };
}

template <size_t PlaneCount>
DD_MATH_FORCEINLINE VectorMaskD DoubleFrustumSoA::SpheresOutside(
    const DoubleVector3x4& centers,
    DoubleVector radii) const noexcept
{
    static_assert(PlaneCount >= 1u && PlaneCount <= 6u, "PlaneCount must be in [1, 6]");
    const DoubleVector neg_radii = -radii;
    VectorMaskD outside = VectorMaskD::AllClear();

    for (size_t i = 0u; i < PlaneCount; ++i)
    {
        const DoubleVector dist = centers.z.MultiplyAdd(
            DoubleVector::Replicate(nz[i]),
            centers.y.MultiplyAdd(
                DoubleVector::Replicate(ny[i]),
                centers.x.MultiplyAdd(DoubleVector::Replicate(nx[i]), DoubleVector::Replicate(w[i]))));

        outside |= dist.CompareLess(neg_radii);
    }

    return outside;
}

// ============================================================================
// DoubleMatrix
// ============================================================================

DD_MATH_FORCEINLINE DoubleMatrix::DoubleMatrix() noexcept : data{} {}

DD_MATH_FORCEINLINE DoubleMatrix::DoubleMatrix(
    DoubleVector row0,
    DoubleVector row1,
    DoubleVector row2,
    DoubleVector row3) noexcept
    : data{}
{
    row0.Store(data[0].data());
    row1.Store(data[1].data());
    row2.Store(data[2].data());
    row3.Store(data[3].data());
}

DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::GetRow(size_t index) const noexcept
{
    assert(index < 4u);
    return DoubleVector::Load(data[index].data());
}

DD_MATH_FORCEINLINE void DoubleMatrix::SetRow(size_t index, DoubleVector row) noexcept
{
    assert(index < 4u);
    row.Store(data[index].data());
}

DD_MATH_FORCEINLINE DoubleMatrix DoubleMatrix::operator*(const DoubleMatrix& rhs) const noexcept
{
    DoubleMatrix out{};

    for (size_t row = 0u; row < 4u; ++row)
    {
        const DoubleVector sum = (rhs.GetRow(0u) * data[row][0]) + (rhs.GetRow(1u) * data[row][1])
                               + (rhs.GetRow(2u) * data[row][2]) + (rhs.GetRow(3u) * data[row][3]);
        out.SetRow(row, sum);
    }

    return out;
}

DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::operator*(DoubleVector vec) const noexcept
{
    return DoubleVector{
        GetRow(0u).Dot<4>(vec),
        GetRow(1u).Dot<4>(vec),
        GetRow(2u).Dot<4>(vec),
        GetRow(3u).Dot<4>(vec)
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::Rotate3(DoubleVector vec) const noexcept
{
    return DoubleVector{
        GetRow(0u).Dot<3>(vec),
        GetRow(1u).Dot<3>(vec),
        GetRow(2u).Dot<3>(vec),
        0.0
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::Rotate3Transposed(DoubleVector vec) const noexcept
{
    const double vx = vec.x();
    const double vy = vec.y();
    const double vz = vec.z();
    return DoubleVector{
        (data[0][0] * vx) + (data[1][0] * vy) + (data[2][0] * vz),
        (data[0][1] * vx) + (data[1][1] * vy) + (data[2][1] * vz),
        (data[0][2] * vx) + (data[1][2] * vy) + (data[2][2] * vz),
        0.0
    };
}

inline DoubleMatrix DoubleMatrix::Transpose() const noexcept
{
    DoubleMatrix out{};
    for (size_t r = 0u; r < 4u; ++r)
    {
        for (size_t c = 0u; c < 4u; ++c)
        {
            out.data[r][c] = data[c][r];
        }
    }
    return out;
}

inline DoubleMatrix DoubleMatrix::Inverse() const noexcept
{
    // 2x2 sub-determinants (Laplace expansion)
    const double s0 = (data[0][0] * data[1][1]) - (data[1][0] * data[0][1]);
    const double s1 = (data[0][0] * data[1][2]) - (data[1][0] * data[0][2]);
    const double s2 = (data[0][0] * data[1][3]) - (data[1][0] * data[0][3]);
    const double s3 = (data[0][1] * data[1][2]) - (data[1][1] * data[0][2]);
    const double s4 = (data[0][1] * data[1][3]) - (data[1][1] * data[0][3]);
    const double s5 = (data[0][2] * data[1][3]) - (data[1][2] * data[0][3]);

    const double c5 = (data[2][2] * data[3][3]) - (data[3][2] * data[2][3]);
    const double c4 = (data[2][1] * data[3][3]) - (data[3][1] * data[2][3]);
    const double c3 = (data[2][1] * data[3][2]) - (data[3][1] * data[2][2]);
    const double c2 = (data[2][0] * data[3][3]) - (data[3][0] * data[2][3]);
    const double c1 = (data[2][0] * data[3][2]) - (data[3][0] * data[2][2]);
    const double c0 = (data[2][0] * data[3][1]) - (data[3][0] * data[2][1]);

    const double inv_det = 1.0 / ((s0 * c5) - (s1 * c4) + (s2 * c3) + (s3 * c2) - (s4 * c1) + (s5 * c0));

    return DoubleMatrix{
        DoubleVector{
            (( data[1][1] * c5) - (data[1][2] * c4) + (data[1][3] * c3)) * inv_det,
            ((-data[0][1] * c5) + (data[0][2] * c4) - (data[0][3] * c3)) * inv_det,
            (( data[3][1] * s5) - (data[3][2] * s4) + (data[3][3] * s3)) * inv_det,
            ((-data[2][1] * s5) + (data[2][2] * s4) - (data[2][3] * s3)) * inv_det
        },
        DoubleVector{
            ((-data[1][0] * c5) + (data[1][2] * c2) - (data[1][3] * c1)) * inv_det,
            (( data[0][0] * c5) - (data[0][2] * c2) + (data[0][3] * c1)) * inv_det,
            ((-data[3][0] * s5) + (data[3][2] * s2) - (data[3][3] * s1)) * inv_det,
            (( data[2][0] * s5) - (data[2][2] * s2) + (data[2][3] * s1)) * inv_det
        },
        DoubleVector{
            (( data[1][0] * c4) - (data[1][1] * c2) + (data[1][3] * c0)) * inv_det,
            ((-data[0][0] * c4) + (data[0][1] * c2) - (data[0][3] * c0)) * inv_det,
            (( data[3][0] * s4) - (data[3][1] * s2) + (data[3][3] * s0)) * inv_det,
            ((-data[2][0] * s4) + (data[2][1] * s2) - (data[2][3] * s0)) * inv_det
        },
        DoubleVector{
            ((-data[1][0] * c3) + (data[1][1] * c1) - (data[1][2] * c0)) * inv_det,
            (( data[0][0] * c3) - (data[0][1] * c1) + (data[0][2] * c0)) * inv_det,
            ((-data[3][0] * s3) + (data[3][1] * s1) - (data[3][2] * s0)) * inv_det,
            (( data[2][0] * s3) - (data[2][1] * s1) + (data[2][2] * s0)) * inv_det
        }
    };
}

inline double DoubleMatrix::Determinant() const noexcept
{
    const double s0 = (data[0][0] * data[1][1]) - (data[1][0] * data[0][1]);
    const double s1 = (data[0][0] * data[1][2]) - (data[1][0] * data[0][2]);
    const double s2 = (data[0][0] * data[1][3]) - (data[1][0] * data[0][3]);
    const double s3 = (data[0][1] * data[1][2]) - (data[1][1] * data[0][2]);
    const double s4 = (data[0][1] * data[1][3]) - (data[1][1] * data[0][3]);
    const double s5 = (data[0][2] * data[1][3]) - (data[1][2] * data[0][3]);

    const double c5 = (data[2][2] * data[3][3]) - (data[3][2] * data[2][3]);
    const double c4 = (data[2][1] * data[3][3]) - (data[3][1] * data[2][3]);
    const double c3 = (data[2][1] * data[3][2]) - (data[3][1] * data[2][2]);
    const double c2 = (data[2][0] * data[3][3]) - (data[3][0] * data[2][3]);
    const double c1 = (data[2][0] * data[3][2]) - (data[3][0] * data[2][2]);
    const double c0 = (data[2][0] * data[3][1]) - (data[3][0] * data[2][1]);

    return (s0 * c5) - (s1 * c4) + (s2 * c3) + (s3 * c2) - (s4 * c1) + (s5 * c0);
}

DD_MATH_FORCEINLINE DoubleMatrix DoubleMatrix::Identity() noexcept
{
    return DoubleMatrix{
        DoubleVector{ 1.0, 0.0, 0.0, 0.0 },
        DoubleVector{ 0.0, 1.0, 0.0, 0.0 },
        DoubleVector{ 0.0, 0.0, 1.0, 0.0 },
        DoubleVector{ 0.0, 0.0, 0.0, 1.0 }
    };
}

inline DoubleMatrix DoubleMatrix::ViewBasisRH(DoubleVector forward, DoubleVector world_up) noexcept
{
    const DoubleVector fwd = forward.Normalize<3>();
    DoubleVector right_raw = fwd.Cross(world_up);

    if (right_raw.LengthSq<3>() < 1e-16)
    {
        const DoubleVector fallback_up = (std::abs(fwd.y()) < 0.9)
            ? DoubleVector{ 0.0, 1.0, 0.0, 0.0 }
            : DoubleVector{ 1.0, 0.0, 0.0, 0.0 };
        right_raw = fwd.Cross(fallback_up);
    }

    const DoubleVector right = right_raw.Normalize<3>();
    const DoubleVector up = right.Cross(fwd);
    const DoubleVector back = -fwd;

    return DoubleMatrix{
        right,
        up,
        back,
        DoubleVector{ 0.0, 0.0, 0.0, 1.0 }
    };
}

// ============================================================================
// Conversions & Pipeline Helpers
// ============================================================================

DD_MATH_FORCEINLINE DoubleVector ToDoubleVector(const Double2& storage, double z, double w) noexcept
{
    return DoubleVector{ storage.x, storage.y, z, w };
}

DD_MATH_FORCEINLINE DoubleVector ToDoubleVector(const Double3& storage, double w) noexcept
{
    return DoubleVector{ storage.x, storage.y, storage.z, w };
}

DD_MATH_FORCEINLINE DoubleVector ToDoubleVector(const Double4& storage) noexcept
{
    return DoubleVector{ storage.x, storage.y, storage.z, storage.w };
}

DD_MATH_FORCEINLINE DoubleMatrix ToDoubleMatrix(const Double3x3& storage) noexcept
{
    return DoubleMatrix{
        ToDoubleVector(storage.rows[0], 0.0),
        ToDoubleVector(storage.rows[1], 0.0),
        ToDoubleVector(storage.rows[2], 0.0),
        DoubleVector{ 0.0, 0.0, 0.0, 1.0 }
    };
}

DD_MATH_FORCEINLINE DoubleMatrix ToDoubleMatrix(const Double4x4& storage) noexcept
{
    return DoubleMatrix{
        ToDoubleVector(storage.rows[0]),
        ToDoubleVector(storage.rows[1]),
        ToDoubleVector(storage.rows[2]),
        ToDoubleVector(storage.rows[3])
    };
}

template <>
DD_MATH_FORCEINLINE Double2 FromDoubleVector<Double2>(DoubleVector vec) noexcept
{
    return Double2{ vec.x(), vec.y() };
}

template <>
DD_MATH_FORCEINLINE Double3 FromDoubleVector<Double3>(DoubleVector vec) noexcept
{
    return Double3{ vec.x(), vec.y(), vec.z() };
}

template <>
DD_MATH_FORCEINLINE Double4 FromDoubleVector<Double4>(DoubleVector vec) noexcept
{
    return Double4{ vec.x(), vec.y(), vec.z(), vec.w() };
}

template <>
DD_MATH_FORCEINLINE Double3x3 FromDoubleMatrix<Double3x3>(const DoubleMatrix& mat) noexcept
{
    return Double3x3{
        FromDoubleVector<Double3>(mat.GetRow(0u)),
        FromDoubleVector<Double3>(mat.GetRow(1u)),
        FromDoubleVector<Double3>(mat.GetRow(2u))
    };
}

template <>
DD_MATH_FORCEINLINE Double4x4 FromDoubleMatrix<Double4x4>(const DoubleMatrix& mat) noexcept
{
    return Double4x4{
        FromDoubleVector<Double4>(mat.GetRow(0u)),
        FromDoubleVector<Double4>(mat.GetRow(1u)),
        FromDoubleVector<Double4>(mat.GetRow(2u)),
        FromDoubleVector<Double4>(mat.GetRow(3u))
    };
}

DD_MATH_FORCEINLINE Double3 Rotate(const Double3x3& rows, const Double3& value) noexcept
{
    return Double3{
        rows.rows[0].Dot(value),
        rows.rows[1].Dot(value),
        rows.rows[2].Dot(value)
    };
}

DD_MATH_FORCEINLINE Double3 RotateTransposed(const Double3x3& rows, const Double3& value) noexcept
{
    return (rows.rows[0] * value.x) + (rows.rows[1] * value.y) + (rows.rows[2] * value.z);
}

inline Double3x3 BuildViewBasisRH(const Double3& forward, const Double3& world_up) noexcept
{
    return FromDoubleMatrix<Double3x3>(
        DoubleMatrix::ViewBasisRH(ToDoubleVector(forward, 0.0), ToDoubleVector(world_up, 0.0)));
}

inline DoubleMatrix CurrentToPreviousClipSIMD(
    const DoubleViewFrame& current,
    const DoubleViewFrame& previous,
    const DoubleMatrix& previous_view_projection) noexcept
{
    const DoubleVector shift = ToDoubleVector(current.Origin, 1.0) - ToDoubleVector(previous.Origin, 0.0);
    const DoubleMatrix rp = ToDoubleMatrix(previous.Rotation);
    const DoubleMatrix rc_and_shift{
        ToDoubleVector(current.Rotation.rows[0], 0.0),
        ToDoubleVector(current.Rotation.rows[1], 0.0),
        ToDoubleVector(current.Rotation.rows[2], 0.0),
        shift
    };

    return previous_view_projection * (rp * rc_and_shift.Transpose());
}

template <typename Rows>
DD_MATH_FORCEINLINE void WriteRows(Rows& rows, const DoubleMatrix& matrix) noexcept
{
    for (size_t row = 0u; row < 4u; ++row)
    {
        rows[row] = matrix.GetRow(row).ToFloat4();
    }
}

template <typename Rows>
DD_MATH_FORCEINLINE void WriteRows(Rows& rows, const Double4x4& matrix) noexcept
{
    for (size_t row = 0u; row < 4u; ++row)
    {
        rows[row] = matrix.rows[row].ToFloat4();
    }
}

}