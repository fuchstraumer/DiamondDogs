#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
    #include "math/MathDouble.hpp"
#endif

namespace math
{

// ============================================================================
// DoubleVector (Scalar)
// ============================================================================

inline DoubleVector::DoubleVector() noexcept : data{ 0.0, 0.0, 0.0, 0.0 } {}

inline DoubleVector::DoubleVector(double x_val, double y_val, double z_val, double w_val) noexcept
    : data{ x_val, y_val, z_val, w_val }
{
}

inline DoubleVector::DoubleVector(double scalar) noexcept : data{ scalar, scalar, scalar, scalar } {}

inline double DoubleVector::x() const noexcept
{
    return data[0];
}

inline double DoubleVector::y() const noexcept
{
    return data[1];
}

inline double DoubleVector::z() const noexcept
{
    return data[2];
}

inline double DoubleVector::w() const noexcept
{
    return data[3];
}

inline DoubleVector DoubleVector::operator+(DoubleVector rhs) const noexcept
{
    return { data[0] + rhs.data[0], data[1] + rhs.data[1], data[2] + rhs.data[2], data[3] + rhs.data[3] };
}

inline DoubleVector DoubleVector::operator-(DoubleVector rhs) const noexcept
{
    return { data[0] - rhs.data[0], data[1] - rhs.data[1], data[2] - rhs.data[2], data[3] - rhs.data[3] };
}

inline DoubleVector DoubleVector::operator*(DoubleVector rhs) const noexcept
{
    return { data[0] * rhs.data[0], data[1] * rhs.data[1], data[2] * rhs.data[2], data[3] * rhs.data[3] };
}

inline DoubleVector DoubleVector::operator/(DoubleVector rhs) const noexcept
{
    return { data[0] / rhs.data[0], data[1] / rhs.data[1], data[2] / rhs.data[2], data[3] / rhs.data[3] };
}

inline DoubleVector DoubleVector::operator*(double scalar) const noexcept
{
    return { data[0] * scalar, data[1] * scalar, data[2] * scalar, data[3] * scalar };
}

inline DoubleVector DoubleVector::operator/(double scalar) const noexcept
{
    return { data[0] / scalar, data[1] / scalar, data[2] / scalar, data[3] / scalar };
}

inline DoubleVector DoubleVector::operator-() const noexcept
{
    return { -data[0], -data[1], -data[2], -data[3] };
}

inline DoubleVector DoubleVector::MultiplyAdd(DoubleVector factor, DoubleVector addend) const noexcept
{
    return {
        std::fma(data[0], factor.data[0], addend.data[0]),
        std::fma(data[1], factor.data[1], addend.data[1]),
        std::fma(data[2], factor.data[2], addend.data[2]),
        std::fma(data[3], factor.data[3], addend.data[3])
    };
}

inline DoubleVector& DoubleVector::operator+=(DoubleVector rhs) noexcept { *this = *this + rhs; return *this; }
inline DoubleVector& DoubleVector::operator-=(DoubleVector rhs) noexcept { *this = *this - rhs; return *this; }
inline DoubleVector& DoubleVector::operator*=(DoubleVector rhs) noexcept { *this = *this * rhs; return *this; }
inline DoubleVector& DoubleVector::operator*=(double scalar) noexcept { *this = *this * scalar; return *this; }

inline DoubleVector DoubleVector::SplatX() const noexcept { return DoubleVector{ data[0] }; }
inline DoubleVector DoubleVector::SplatY() const noexcept { return DoubleVector{ data[1] }; }
inline DoubleVector DoubleVector::SplatZ() const noexcept { return DoubleVector{ data[2] }; }
inline DoubleVector DoubleVector::SplatW() const noexcept { return DoubleVector{ data[3] }; }

inline DoubleVector DoubleVector::Cross(DoubleVector other) const noexcept
{
    return DoubleVector{
        (data[1] * other.data[2]) - (data[2] * other.data[1]),
        (data[2] * other.data[0]) - (data[0] * other.data[2]),
        (data[0] * other.data[1]) - (data[1] * other.data[0]),
        0.0
    };
}

template <int N>
inline double DoubleVector::Dot(DoubleVector other) const noexcept
{
    static_assert(N >= 2 && N <= 4, "DoubleVector::Dot<N> supports N in [2, 4]");
    double sum = (data[0] * other.data[0]) + (data[1] * other.data[1]);
    if constexpr (N >= 3)
    {
        sum += data[2] * other.data[2];
    }
    if constexpr (N == 4)
    {
        sum += data[3] * other.data[3];
    }
    return sum;
}

template <int N>
inline DoubleVector DoubleVector::DotVec(DoubleVector other) const noexcept
{
    return DoubleVector{ Dot<N>(other) };
}

template <int N>
inline double DoubleVector::LengthSq() const noexcept
{
    return Dot<N>(*this);
}

template <int N>
inline double DoubleVector::Length() const noexcept
{
    return std::sqrt(Dot<N>(*this));
}

template <int N>
inline DoubleVector DoubleVector::Normalize() const noexcept
{
    static_assert(N >= 2 && N <= 4, "DoubleVector::Normalize<N> supports N in [2, 4]");
    const double len_sq = Dot<N>(*this);
    if (!(len_sq > 0.0))
    {
        return Zero();
    }

    const double inv_len = 1.0 / std::sqrt(len_sq);
    return DoubleVector{
        data[0] * inv_len,
        data[1] * inv_len,
        (N >= 3) ? (data[2] * inv_len) : 0.0,
        (N == 4) ? (data[3] * inv_len) : 0.0
    };
}

inline Float4 DoubleVector::ToFloat4() const noexcept
{
    return Float4{
        static_cast<float>(data[0]),
        static_cast<float>(data[1]),
        static_cast<float>(data[2]),
        static_cast<float>(data[3])
    };
}

inline DoubleVector DoubleVector::Zero() noexcept { return DoubleVector{}; }
inline DoubleVector DoubleVector::Replicate(double scalar) noexcept { return DoubleVector{ scalar }; }

// ============================================================================
// DoubleMatrix (Scalar)
// ============================================================================

inline DoubleMatrix::DoubleMatrix() noexcept : data{} {}

inline DoubleMatrix::DoubleMatrix(
    DoubleVector row0,
    DoubleVector row1,
    DoubleVector row2,
    DoubleVector row3) noexcept
    : data{ row0.Data(), row1.Data(), row2.Data(), row3.Data() }
{
}

inline DoubleVector DoubleMatrix::GetRow(size_t index) const noexcept
{
    assert(index < 4u);
    return DoubleVector{ data[index] };
}

inline void DoubleMatrix::SetRow(size_t index, DoubleVector row) noexcept
{
    assert(index < 4u);
    data[index] = row.Data();
}

inline DoubleMatrix DoubleMatrix::operator*(const DoubleMatrix& rhs) const noexcept
{
    DoubleMatrix out{};
    for (size_t r = 0u; r < 4u; ++r)
    {
        for (size_t c = 0u; c < 4u; ++c)
        {
            out.data[r][c] = (data[r][0] * rhs.data[0][c])
                           + (data[r][1] * rhs.data[1][c])
                           + (data[r][2] * rhs.data[2][c])
                           + (data[r][3] * rhs.data[3][c]);
        }
    }
    return out;
}

inline DoubleVector DoubleMatrix::operator*(DoubleVector vec) const noexcept
{
    return DoubleVector{
        GetRow(0u).Dot<4>(vec),
        GetRow(1u).Dot<4>(vec),
        GetRow(2u).Dot<4>(vec),
        GetRow(3u).Dot<4>(vec)
    };
}

inline DoubleVector DoubleMatrix::Rotate3(DoubleVector vec) const noexcept
{
    return DoubleVector{
        GetRow(0u).Dot<3>(vec),
        GetRow(1u).Dot<3>(vec),
        GetRow(2u).Dot<3>(vec),
        0.0
    };
}

inline DoubleVector DoubleMatrix::Rotate3Transposed(DoubleVector vec) const noexcept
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

inline DoubleMatrix DoubleMatrix::Identity() noexcept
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
// Conversions & Pipeline Helpers (Scalar)
// ============================================================================

inline DoubleVector ToDoubleVector(const Double2& storage, double z, double w) noexcept
{
    return DoubleVector{ storage.x, storage.y, z, w };
}

inline DoubleVector ToDoubleVector(const Double3& storage, double w) noexcept
{
    return DoubleVector{ storage.x, storage.y, storage.z, w };
}

inline DoubleVector ToDoubleVector(const Double4& storage) noexcept
{
    return DoubleVector{ storage.x, storage.y, storage.z, storage.w };
}

inline DoubleMatrix ToDoubleMatrix(const Double3x3& storage) noexcept
{
    return DoubleMatrix{
        ToDoubleVector(storage.rows[0], 0.0),
        ToDoubleVector(storage.rows[1], 0.0),
        ToDoubleVector(storage.rows[2], 0.0),
        DoubleVector{ 0.0, 0.0, 0.0, 1.0 }
    };
}

inline DoubleMatrix ToDoubleMatrix(const Double4x4& storage) noexcept
{
    return DoubleMatrix{
        ToDoubleVector(storage.rows[0]),
        ToDoubleVector(storage.rows[1]),
        ToDoubleVector(storage.rows[2]),
        ToDoubleVector(storage.rows[3])
    };
}

template <>
inline Double2 FromDoubleVector<Double2>(DoubleVector vec) noexcept { return Double2{ vec.x(), vec.y() }; }

template <>
inline Double3 FromDoubleVector<Double3>(DoubleVector vec) noexcept { return Double3{ vec.x(), vec.y(), vec.z() }; }

template <>
inline Double4 FromDoubleVector<Double4>(DoubleVector vec) noexcept
{
    return Double4{ vec.x(), vec.y(), vec.z(), vec.w() };
}

template <>
inline Double3x3 FromDoubleMatrix<Double3x3>(const DoubleMatrix& mat) noexcept
{
    return Double3x3{
        FromDoubleVector<Double3>(mat.GetRow(0u)),
        FromDoubleVector<Double3>(mat.GetRow(1u)),
        FromDoubleVector<Double3>(mat.GetRow(2u))
    };
}

template <>
inline Double4x4 FromDoubleMatrix<Double4x4>(const DoubleMatrix& mat) noexcept
{
    return Double4x4{
        FromDoubleVector<Double4>(mat.GetRow(0u)),
        FromDoubleVector<Double4>(mat.GetRow(1u)),
        FromDoubleVector<Double4>(mat.GetRow(2u)),
        FromDoubleVector<Double4>(mat.GetRow(3u))
    };
}

inline Double3 Rotate(const Double3x3& rows, const Double3& value) noexcept
{
    return Double3{
        rows.rows[0].Dot(value),
        rows.rows[1].Dot(value),
        rows.rows[2].Dot(value)
    };
}

inline Double3 RotateTransposed(const Double3x3& rows, const Double3& value) noexcept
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
inline void WriteRows(Rows& rows, const DoubleMatrix& matrix) noexcept
{
    for (size_t row = 0u; row < 4u; ++row)
    {
        rows[row] = matrix.GetRow(row).ToFloat4();
    }
}

template <typename Rows>
inline void WriteRows(Rows& rows, const Double4x4& matrix) noexcept
{
    for (size_t row = 0u; row < 4u; ++row)
    {
        rows[row] = matrix.rows[row].ToFloat4();
    }
}

} // namespace math