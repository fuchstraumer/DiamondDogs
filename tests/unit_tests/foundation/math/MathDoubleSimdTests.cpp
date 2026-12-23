// A differential test of the SIMD double math (MathDouble.hpp) against plain double references. The same file builds
// twice: in foundation_tests (the AVX2 backend, /arch:AVX2) and in math_double_scalar_tests
// (DD_MATH_DOUBLE_FORCE_SCALAR), so both backends meet one reference.
#include "math/MathDouble.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>

namespace
{
    using math::Double3;
    using math::Double4;
    using math::DoubleMatrix;
    using math::DoubleVector;
    using Lanes = std::array<double, 4>;
    using Rows = std::array<std::array<double, 4>, 4>;
    using Double3x3Rows = std::array<Double3, 3>;

    constexpr int k_Trials = 4000;
    const double k_NaN = std::numeric_limits<double>::quiet_NaN();

    [[nodiscard]] const char* BackendName()
    {
        return DD_MATH_DOUBLE_BACKEND_AVX2 ? "AVX2" : "scalar";
    }

    class Random
    {
    public:
        explicit Random(uint64_t seed) : engine{ seed } {}

        [[nodiscard]] double Uniform(double low, double high)
        {
            return std::uniform_real_distribution<double>{ low, high }(engine);
        }

        // magnitudes from 1e-3 to 1e7, either sign: planet-scale and small values in one stream
        [[nodiscard]] double Wide()
        {
            const double magnitude = std::pow(10.0, Uniform(-3.0, 7.0));
            return (Uniform(0.0, 1.0) < 0.5) ? -magnitude : magnitude;
        }

        [[nodiscard]] Lanes WideLanes()
        {
            return Lanes{ Wide(), Wide(), Wide(), Wide() };
        }

        [[nodiscard]] Lanes UnitLanes()
        {
            return Lanes{ Uniform(-1.0, 1.0), Uniform(-1.0, 1.0), Uniform(-1.0, 1.0), Uniform(-1.0, 1.0) };
        }

        [[nodiscard]] Double3 Point(double scale)
        {
            return Double3{ Uniform(-scale, scale), Uniform(-scale, scale), Uniform(-scale, scale) };
        }

    private:
        std::mt19937_64 engine;
    };

    [[nodiscard]] DoubleVector Make(const Lanes& lanes)
    {
        return DoubleVector{ lanes[0], lanes[1], lanes[2], lanes[3] };
    }

    [[nodiscard]] Lanes Read(DoubleVector vector)
    {
        return Lanes{ vector.x(), vector.y(), vector.z(), vector.w() };
    }

    // Units in the last place between two doubles of the same sign; large when the signs differ
    [[nodiscard]] uint64_t UlpDistance(double a, double b)
    {
        const auto ordered = [](double value)
        {
            const int64_t bits = std::bit_cast<int64_t>(value);
            return (bits < 0) ? std::numeric_limits<int64_t>::min() - bits : bits;
        };

        const int64_t difference = ordered(a) - ordered(b);
        return static_cast<uint64_t>((difference < 0) ? -difference : difference);
    }

    void ExpectLanesNear(const Lanes& actual, const Lanes& expected, double tolerance, const char* what)
    {
        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            EXPECT_NEAR(actual[lane], expected[lane], tolerance) << what << " lane " << lane;
        }
    }

    void ExpectLanesEqual(const Lanes& actual, const Lanes& expected, const char* what)
    {
        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            EXPECT_EQ(actual[lane], expected[lane]) << what << " lane " << lane;
        }
    }

    [[nodiscard]] uint32_t Bits(bool l0, bool l1, bool l2, bool l3)
    {
        return (l0 ? 1u : 0u) | (l1 ? 2u : 0u) | (l2 ? 4u : 0u) | (l3 ? 8u : 0u);
    }

    template <typename Predicate>
    [[nodiscard]] uint32_t ReferenceBits(const Lanes& a, const Lanes& b, Predicate predicate)
    {
        return Bits(predicate(a[0], b[0]), predicate(a[1], b[1]), predicate(a[2], b[2]), predicate(a[3], b[3]));
    }

    [[nodiscard]] Rows ReadMatrix(const DoubleMatrix& matrix)
    {
        Rows rows{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            rows[row] = Read(matrix.GetRow(row));
        }

        return rows;
    }

    [[nodiscard]] DoubleMatrix MakeMatrix(const Rows& rows)
    {
        return DoubleMatrix{ Make(rows[0]), Make(rows[1]), Make(rows[2]), Make(rows[3]) };
    }

    // A well-conditioned random matrix: uniform entries plus a strong diagonal
    [[nodiscard]] Rows RandomMatrix(Random& random)
    {
        Rows rows{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            rows[row] = random.UnitLanes();
            rows[row][row] += 4.0;
        }

        return rows;
    }

    [[nodiscard]] Rows Multiply(const Rows& a, const Rows& b)
    {
        Rows result{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            for (size_t column = 0u; column < 4u; ++column)
            {
                for (size_t k = 0u; k < 4u; ++k)
                {
                    result[row][column] += a[row][k] * b[k][column];
                }
            }
        }

        return result;
    }

    [[nodiscard]] double Determinant3(double a, double b, double c, double d, double e, double f, double g, double h, double i)
    {
        return a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    }

    // Laplace expansion along row 0
    [[nodiscard]] double Determinant(const Rows& m)
    {
        double result = 0.0;

        for (size_t column = 0u; column < 4u; ++column)
        {
            std::array<size_t, 3> others{};
            size_t next = 0u;

            for (size_t c = 0u; c < 4u; ++c)
            {
                if (c != column)
                {
                    others[next++] = c;
                }
            }

            const double minor = Determinant3(m[1][others[0]], m[1][others[1]], m[1][others[2]],
                                              m[2][others[0]], m[2][others[1]], m[2][others[2]],
                                              m[3][others[0]], m[3][others[1]], m[3][others[2]]);
            const double sign = ((column & 1u) == 0u) ? 1.0 : -1.0;
            result += sign * m[0][column] * minor;
        }

        return result;
    }

    void ExpectRowsNear(const Rows& actual, const Rows& expected, double tolerance, const char* what)
    {
        for (size_t row = 0u; row < 4u; ++row)
        {
            for (size_t column = 0u; column < 4u; ++column)
            {
                EXPECT_NEAR(actual[row][column], expected[row][column], tolerance) << what << " [" << row << "][" << column << "]";
            }
        }
    }

    [[nodiscard]] Double3 Cross(const Double3& a, const Double3& b)
    {
        return Double3{ a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    [[nodiscard]] Double3 Lane(const math::DoubleVector3x4& points, size_t lane)
    {
        return Double3{ Read(points.x)[lane], Read(points.y)[lane], Read(points.z)[lane] };
    }
}

TEST(MathDoubleSimd, ReportsBackend)
{
    std::cout << "MathDouble backend: " << BackendName() << ", FMA " << DD_MATH_DOUBLE_HAS_FMA << '\n';
#if defined(DD_MATH_DOUBLE_FORCE_SCALAR)
    EXPECT_EQ(DD_MATH_DOUBLE_BACKEND_AVX2, 0);
#endif
}

TEST(MathDoubleSimd, ConstructionAndAccess)
{
    const DoubleVector v{ 1.0, 2.0, 3.0, 4.0 };
    ExpectLanesEqual(Read(v), Lanes{ 1.0, 2.0, 3.0, 4.0 }, "ctor");
    ExpectLanesEqual(Read(DoubleVector{ 7.5 }), Lanes{ 7.5, 7.5, 7.5, 7.5 }, "splat ctor");
    ExpectLanesEqual(Read(DoubleVector::Replicate(-2.0)), Lanes{ -2.0, -2.0, -2.0, -2.0 }, "Replicate");
    ExpectLanesEqual(Read(DoubleVector::Zero()), Lanes{ 0.0, 0.0, 0.0, 0.0 }, "Zero");
    ExpectLanesEqual(Read(DoubleVector{}), Lanes{ 0.0, 0.0, 0.0, 0.0 }, "default");
    ExpectLanesEqual(Read(DoubleVector{ 1.0, 2.0, 3.0 }), Lanes{ 1.0, 2.0, 3.0, 0.0 }, "w default");
    ExpectLanesEqual(Read(v.SplatX()), Lanes{ 1.0, 1.0, 1.0, 1.0 }, "SplatX");
    ExpectLanesEqual(Read(v.SplatY()), Lanes{ 2.0, 2.0, 2.0, 2.0 }, "SplatY");
    ExpectLanesEqual(Read(v.SplatZ()), Lanes{ 3.0, 3.0, 3.0, 3.0 }, "SplatZ");
    ExpectLanesEqual(Read(v.SplatW()), Lanes{ 4.0, 4.0, 4.0, 4.0 }, "SplatW");

    const math::Float4 f = DoubleVector{ 1.0e7 + 0.3, -2.5, 1.0e-3, 4.0 }.ToFloat4();
    EXPECT_EQ(f.x, static_cast<float>(1.0e7 + 0.3));
    EXPECT_EQ(f.y, -2.5f);
    EXPECT_EQ(f.z, static_cast<float>(1.0e-3));
    EXPECT_EQ(f.w, 4.0f);
}

TEST(MathDoubleSimd, LoadAndStore)
{
    // An odd start and a guard element on each side: no alignment, and no write outside the four lanes.
    constexpr double k_Guard = -77.0;
    Random random{ 41u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Lanes lanes = random.WideLanes();
        const std::array<double, 6> doubles{ k_Guard, lanes[0], lanes[1], lanes[2], lanes[3], k_Guard };
        std::array<float, 6> floats{};
        Lanes widened{};

        for (size_t i = 0u; i < doubles.size(); ++i)
        {
            floats[i] = static_cast<float>(doubles[i]);
        }

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            widened[lane] = static_cast<double>(floats[lane + 1u]);
        }

        ExpectLanesEqual(Read(DoubleVector::Load(doubles.data() + 1)), lanes, "Load");
        ExpectLanesEqual(Read(DoubleVector::LoadFloat(floats.data() + 1)), widened, "LoadFloat");

        std::array<double, 6> storedDoubles{};
        std::array<float, 6> storedFloats{};
        std::array<int32_t, 6> storedInts{};
        storedDoubles.fill(k_Guard);
        storedFloats.fill(static_cast<float>(k_Guard));
        storedInts.fill(static_cast<int32_t>(k_Guard));
        Make(lanes).Store(storedDoubles.data() + 1);
        Make(lanes).StoreFloat(storedFloats.data() + 1);
        Make(lanes).StoreInt32(storedInts.data() + 1);

        for (size_t i = 0u; i < doubles.size(); ++i)
        {
            EXPECT_EQ(storedDoubles[i], doubles[i]);
            EXPECT_EQ(storedFloats[i], floats[i]);
            EXPECT_EQ(storedInts[i], static_cast<int32_t>(doubles[i]));
        }
    }
}

TEST(MathDoubleSimd, LaneArithmetic)
{
    Random random{ 0x5EED0001u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Lanes a = random.WideLanes();
        const Lanes b = random.WideLanes();
        const Lanes c = random.WideLanes();
        const double s = random.Wide();
        Lanes sum{}, difference{}, product{}, quotient{}, scaled{}, divided{}, negated{}, fused{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            sum[lane] = a[lane] + b[lane];
            difference[lane] = a[lane] - b[lane];
            product[lane] = a[lane] * b[lane];
            quotient[lane] = a[lane] / b[lane];
            scaled[lane] = a[lane] * s;
            divided[lane] = a[lane] / s;
            negated[lane] = -a[lane];
            fused[lane] = std::fma(a[lane], b[lane], c[lane]);
        }

        // + - * / are correctly rounded in IEEE: both backends must match bit for bit
        ExpectLanesEqual(Read(Make(a) + Make(b)), sum, "+");
        ExpectLanesEqual(Read(Make(a) - Make(b)), difference, "-");
        ExpectLanesEqual(Read(Make(a) * Make(b)), product, "*");
        ExpectLanesEqual(Read(Make(a) / Make(b)), quotient, "/");
        ExpectLanesEqual(Read(Make(a) * s), scaled, "* scalar");
        ExpectLanesEqual(Read(s * Make(a)), scaled, "scalar *");
        ExpectLanesEqual(Read(Make(a) / s), divided, "/ scalar");
        ExpectLanesEqual(Read(-Make(a)), negated, "negate");

        // MultiplyAdd may be fused or not: allow one rounding of the product
        const Lanes fusedActual = Read(Make(a).MultiplyAdd(Make(b), Make(c)));

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const double tolerance = 2.0 * std::numeric_limits<double>::epsilon() *
                                     (std::abs(a[lane] * b[lane]) + std::abs(c[lane]));
            EXPECT_NEAR(fusedActual[lane], fused[lane], tolerance) << "MultiplyAdd lane " << lane;
        }

        DoubleVector compound = Make(a);
        compound += Make(b);
        ExpectLanesEqual(Read(compound), sum, "+=");
        compound = Make(a);
        compound -= Make(b);
        ExpectLanesEqual(Read(compound), difference, "-=");
        compound = Make(a);
        compound *= Make(b);
        ExpectLanesEqual(Read(compound), product, "*=");
        compound = Make(a);
        compound *= s;
        ExpectLanesEqual(Read(compound), scaled, "*= scalar");
    }
}

TEST(MathDoubleSimd, LaneFunctions)
{
    Random random{ 0x5EED0002u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Lanes a = random.WideLanes();
        const Lanes b = random.WideLanes();
        Lanes low = random.WideLanes();
        Lanes high = random.WideLanes();
        Lanes absolute{}, minimum{}, maximum{}, clamped{}, root{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            if (low[lane] > high[lane])
            {
                std::swap(low[lane], high[lane]);
            }

            absolute[lane] = std::abs(a[lane]);
            minimum[lane] = std::min(a[lane], b[lane]);
            maximum[lane] = std::max(a[lane], b[lane]);
            clamped[lane] = std::clamp(a[lane], low[lane], high[lane]);
            root[lane] = std::sqrt(absolute[lane]);
        }

        ExpectLanesEqual(Read(Make(a).Abs()), absolute, "Abs");
        ExpectLanesEqual(Read(Make(a).Min(Make(b))), minimum, "Min");
        ExpectLanesEqual(Read(Make(a).Max(Make(b))), maximum, "Max");
        ExpectLanesEqual(Read(Make(a).Clamp(Make(low), Make(high))), clamped, "Clamp");
        // sqrt is correctly rounded in IEEE
        ExpectLanesEqual(Read(Make(absolute).Sqrt()), root, "Sqrt");
    }
}

TEST(MathDoubleSimd, CompareMasksAndSelect)
{
    Random random{ 0x5EED0003u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        Lanes a = random.WideLanes();
        Lanes b = random.WideLanes();

        // force some equal lanes and some NaN lanes
        if ((trial % 3) == 0)
        {
            b[1] = a[1];
        }

        if ((trial % 7) == 0)
        {
            a[2] = k_NaN;
        }

        if ((trial % 11) == 0)
        {
            b[3] = k_NaN;
        }

        const DoubleVector va = Make(a);
        const DoubleVector vb = Make(b);
        const uint32_t less = ReferenceBits(a, b, [](double x, double y) { return x < y; });
        const uint32_t lessEqual = ReferenceBits(a, b, [](double x, double y) { return x <= y; });
        const uint32_t greater = ReferenceBits(a, b, [](double x, double y) { return x > y; });
        const uint32_t greaterEqual = ReferenceBits(a, b, [](double x, double y) { return x >= y; });
        const uint32_t equal = ReferenceBits(a, b, [](double x, double y) { return x == y; });
        const uint32_t notEqual = ReferenceBits(a, b, [](double x, double y) { return x != y; });
        const uint32_t nan = ReferenceBits(a, b, [](double x, double) { return std::isnan(x); });

        EXPECT_EQ(va.CompareLess(vb).LaneBits(), less);
        EXPECT_EQ(va.CompareLessOrEqual(vb).LaneBits(), lessEqual);
        EXPECT_EQ(va.CompareGreater(vb).LaneBits(), greater);
        EXPECT_EQ(va.CompareGreaterOrEqual(vb).LaneBits(), greaterEqual);
        EXPECT_EQ(va.CompareEqual(vb).LaneBits(), equal);
        EXPECT_EQ(va.CompareNotEqual(vb).LaneBits(), notEqual);
        EXPECT_EQ(va.IsNaN().LaneBits(), nan);

        const math::VectorMaskD lessMask = va.CompareLess(vb);
        const math::VectorMaskD equalMask = va.CompareEqual(vb);
        EXPECT_EQ((lessMask & equalMask).LaneBits(), less & equal);
        EXPECT_EQ((lessMask | equalMask).LaneBits(), less | equal);
        EXPECT_EQ((lessMask ^ equalMask).LaneBits(), less ^ equal);
        EXPECT_EQ((~lessMask).LaneBits(), (~less) & 0xFu);

        math::VectorMaskD compound = lessMask;
        compound &= equalMask;
        EXPECT_EQ(compound.LaneBits(), less & equal);
        compound = lessMask;
        compound |= equalMask;
        EXPECT_EQ(compound.LaneBits(), less | equal);
        compound = lessMask;
        compound ^= equalMask;
        EXPECT_EQ(compound.LaneBits(), less ^ equal);

        EXPECT_EQ(lessMask.AllTrue<4>(), less == 0xFu);
        EXPECT_EQ(lessMask.AnyTrue<4>(), less != 0u);
        EXPECT_EQ(lessMask.AllTrue<3>(), (less & 0x7u) == 0x7u);
        EXPECT_EQ(lessMask.AnyTrue<3>(), (less & 0x7u) != 0u);
        EXPECT_EQ(lessMask.AllTrue<1>(), (less & 0x1u) != 0u);
        EXPECT_EQ(lessMask.AnyTrue<2>(), (less & 0x3u) != 0u);

        // Select: set lanes take the second value
        const Lanes chosen = Read(math::Select(lessMask, va, vb));

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const double expected = ((less >> lane) & 1u) ? b[lane] : a[lane];

            if (std::isnan(expected))
            {
                EXPECT_TRUE(std::isnan(chosen[lane])) << "Select lane " << lane;
            }
            else
            {
                EXPECT_EQ(chosen[lane], expected) << "Select lane " << lane;
            }
        }
    }

    EXPECT_EQ(math::VectorMaskD::AllSet().LaneBits(), 0xFu);
    EXPECT_EQ(math::VectorMaskD::AllClear().LaneBits(), 0u);
    EXPECT_EQ(math::VectorMaskD{}.LaneBits(), 0u);
    EXPECT_TRUE(math::VectorMaskD::AllSet().AllTrue<4>());
    EXPECT_FALSE(math::VectorMaskD::AllClear().AnyTrue<4>());
}

TEST(MathDoubleSimd, GeometryOnVectors)
{
    Random random{ 0x5EED0004u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Double3 a = random.Point(1.0e7);
        const Double3 b = random.Point(1.0e7);
        // lanes past N hold NaN: the N-lane functions must ignore them
        const DoubleVector va{ a.x, a.y, a.z, k_NaN };
        const DoubleVector vb{ b.x, b.y, b.z, k_NaN };
        const double dot = a.x * b.x + a.y * b.y + a.z * b.z;
        const double dotTolerance = 1.0e-15 * (a.Length() * b.Length());

        EXPECT_NEAR(va.Dot<3>(vb), dot, dotTolerance);
        ExpectLanesNear(Read(va.DotVec<3>(vb)), Lanes{ dot, dot, dot, dot }, dotTolerance, "DotVec<3>");
        EXPECT_NEAR(va.LengthSq<3>(), a.LengthSquared(), 1.0e-15 * a.LengthSquared());
        EXPECT_NEAR(va.Length<3>(), a.Length(), 1.0e-15 * a.Length());

        const Double3 n = a / a.Length();
        const Lanes normalized = Read(va.Normalize<3>());
        ExpectLanesNear(normalized, Lanes{ n.x, n.y, n.z, 0.0 }, 1.0e-15, "Normalize<3>");
        EXPECT_EQ(normalized[3], 0.0) << "Normalize<3> zeroes w";

        const Double4 a4{ a.x, a.y, a.z, random.Wide() };
        const Double4 b4{ b.x, b.y, b.z, random.Wide() };
        const DoubleVector v4a = math::ToDoubleVector(a4);
        EXPECT_NEAR(v4a.Dot<4>(math::ToDoubleVector(b4)), a4.Dot(b4),
                    1.0e-15 * (std::abs(a4.x * b4.x) + std::abs(a4.y * b4.y) + std::abs(a4.z * b4.z) + std::abs(a4.w * b4.w)));

        // Cross: finite w on input (the header requires it), w = 0 out
        const Double3 cross = Cross(a, b);
        const double crossTolerance = 4.0e-16 * a.Length() * b.Length();
        const Lanes crossActual = Read(DoubleVector{ a.x, a.y, a.z, 3.0 }.Cross(DoubleVector{ b.x, b.y, b.z, -5.0 }));
        ExpectLanesNear(crossActual, Lanes{ cross.x, cross.y, cross.z, 0.0 }, crossTolerance, "Cross");
        EXPECT_EQ(crossActual[3], 0.0) << "Cross w";
    }

    const Lanes zero = Read(DoubleVector{ 0.0, 0.0, 0.0, k_NaN }.Normalize<3>());
    ExpectLanesEqual(zero, Lanes{ 0.0, 0.0, 0.0, 0.0 }, "Normalize<3> of zero");
}

TEST(MathDoubleSimd, SinCosMatchesStdWithinUlps)
{
    Random random{ 0x5EED0005u };
    uint64_t worstSin = 0u;
    uint64_t worstCos = 0u;
    double worstAbsolute = 0.0;

    const auto check = [&](const Lanes& angles)
    {
        const math::DoubleSinCosResult result = math::SinCos(Make(angles));
        const Lanes sines = Read(result.Sin);
        const Lanes cosines = Read(result.Cos);

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const double expectedSin = std::sin(angles[lane]);
            const double expectedCos = std::cos(angles[lane]);
            const double absolute = std::max(std::abs(sines[lane] - expectedSin), std::abs(cosines[lane] - expectedCos));
            worstAbsolute = std::max(worstAbsolute, absolute);

            // near a zero of the function, ULPs of the tiny result measure the argument reduction, not the method;
            // there the absolute error must stay within 4 ulp of 1
            const bool sinTiny = std::abs(expectedSin) < 1.0e-3;
            const bool cosTiny = std::abs(expectedCos) < 1.0e-3;

            if (!sinTiny)
            {
                worstSin = std::max(worstSin, UlpDistance(sines[lane], expectedSin));
            }

            if (!cosTiny)
            {
                worstCos = std::max(worstCos, UlpDistance(cosines[lane], expectedCos));
            }

            EXPECT_LE(absolute, 4.0 * std::numeric_limits<double>::epsilon()) << "angle " << angles[lane];
        }
    };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        check(Lanes{ random.Uniform(-3.5, 3.5), random.Uniform(-100.0, 100.0), random.Uniform(-1.0e4, 1.0e4),
                     random.Uniform(-1.5e6, 1.5e6) });
    }

    // exact points, the quadrant edges and tiny angles
    const double pi = 3.141592653589793;
    check(Lanes{ 0.0, -0.0, 1.0e-300, -1.0e-12 });
    check(Lanes{ pi * 0.5, pi, pi * 1.5, 2.0 * pi });
    check(Lanes{ -pi * 0.5, -pi, pi * 0.25, -pi * 0.75 });
    check(Lanes{ 1.0e6, -1.0e6, 1.5e6, 1.59e6 });

    std::cout << BackendName() << " SinCos: worst " << worstSin << " ulp sin, " << worstCos << " ulp cos, worst absolute "
              << worstAbsolute << '\n';
    EXPECT_LE(worstSin, 2u);
    EXPECT_LE(worstCos, 2u);
}

TEST(MathDoubleSimd, SoaPoints)
{
    Random random{ 0x5EED0006u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        std::array<Double3, 4> p{ random.Point(1.0e7), random.Point(1.0e7), random.Point(1.0e7), random.Point(1.0e7) };
        std::array<Double3, 4> q{ random.Point(1.0e7), random.Point(1.0e7), random.Point(1.0e7), random.Point(1.0e7) };
        const Lanes laneScale = random.WideLanes();
        const double scalar = random.Wide();

        // a zero point in one lane checks the safe normalize
        if ((trial % 5) == 0)
        {
            p[trial % 4] = Double3{ 0.0, 0.0, 0.0 };
        }

        const math::DoubleVector3x4 sp = math::DoubleVector3x4::Load4(p[0], p[1], p[2], p[3]);
        const math::DoubleVector3x4 contiguous = math::DoubleVector3x4::Load4Contiguous(p.data());
        const math::DoubleVector3x4 sq = math::DoubleVector3x4::Load4(q[0], q[1], q[2], q[3]);
        const math::DoubleVector3x4 replicated = math::DoubleVector3x4::Replicate(q[2]);
        const Lanes dots = Read(sp.Dot(sq));
        const Lanes lengthsSq = Read(sp.LengthSq());
        const Lanes lengths = Read(sp.Length());
        const math::DoubleVector3x4 normalized = sp.Normalize();

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            EXPECT_EQ(Lane(sp, lane), p[lane]) << "Load4 lane " << lane;
            EXPECT_EQ(Lane(contiguous, lane), p[lane]) << "Load4Contiguous lane " << lane;
            EXPECT_EQ(Lane(replicated, lane), q[2]) << "Replicate lane " << lane;
            EXPECT_EQ(Lane(sp + sq, lane), p[lane] + q[lane]) << "+ lane " << lane;
            EXPECT_EQ(Lane(sp - sq, lane), p[lane] - q[lane]) << "- lane " << lane;
            EXPECT_EQ(Lane(-sp, lane), -p[lane]) << "negate lane " << lane;
            EXPECT_EQ(Lane(sp * scalar, lane), p[lane] * scalar) << "* scalar lane " << lane;
            EXPECT_EQ(Lane(scalar * sp, lane), p[lane] * scalar) << "scalar * lane " << lane;
            EXPECT_EQ(Lane(sp * Make(laneScale), lane), p[lane] * laneScale[lane]) << "* lanes lane " << lane;
            EXPECT_EQ(Lane(Make(laneScale) * sp, lane), p[lane] * laneScale[lane]) << "lanes * lane " << lane;

            const double magnitude = p[lane].Length() * q[lane].Length();
            EXPECT_NEAR(dots[lane], p[lane].Dot(q[lane]), 1.0e-15 * magnitude) << "Dot lane " << lane;
            EXPECT_NEAR(lengthsSq[lane], p[lane].LengthSquared(), 1.0e-15 * p[lane].LengthSquared()) << "LengthSq lane " << lane;
            EXPECT_NEAR(lengths[lane], p[lane].Length(), 1.0e-15 * p[lane].Length()) << "Length lane " << lane;

            const Double3 n = Lane(normalized, lane);

            if (p[lane].LengthSquared() == 0.0)
            {
                EXPECT_EQ(n, (Double3{ 0.0, 0.0, 0.0 })) << "Normalize zero lane " << lane;
            }
            else
            {
                const Double3 expected = p[lane] / p[lane].Length();
                EXPECT_NEAR(n.x, expected.x, 1.0e-15) << "Normalize lane " << lane;
                EXPECT_NEAR(n.y, expected.y, 1.0e-15) << "Normalize lane " << lane;
                EXPECT_NEAR(n.z, expected.z, 1.0e-15) << "Normalize lane " << lane;
            }

            // MultiplyAdd: the 3x4 factor form and the lane-scale form, fused or not
            const Double3 fused = Lane(sp.MultiplyAdd(sq, replicated), lane);
            const Double3 fusedLanes = Lane(sp.MultiplyAdd(Make(laneScale), replicated), lane);
            const double tolerance = 4.0e-16 * (p[lane].Length() * q[lane].Length() + q[2].Length());
            const double laneTolerance = 4.0e-16 * (p[lane].Length() * std::abs(laneScale[lane]) + q[2].Length());
            EXPECT_NEAR(fused.x, p[lane].x * q[lane].x + q[2].x, tolerance);
            EXPECT_NEAR(fused.y, p[lane].y * q[lane].y + q[2].y, tolerance);
            EXPECT_NEAR(fused.z, p[lane].z * q[lane].z + q[2].z, tolerance);
            EXPECT_NEAR(fusedLanes.x, p[lane].x * laneScale[lane] + q[2].x, laneTolerance);
            EXPECT_NEAR(fusedLanes.y, p[lane].y * laneScale[lane] + q[2].y, laneTolerance);
            EXPECT_NEAR(fusedLanes.z, p[lane].z * laneScale[lane] + q[2].z, laneTolerance);
        }

        // StoreRelativeFloat4: subtract in double, then round once
        const Double3 origin = random.Point(1.0e7);
        const Lanes w = random.UnitLanes();
        std::array<math::Float4, 4> scattered{};
        std::array<math::Float4, 4> packed{};
        std::array<math::Float4, 4> zeroW{};
        sp.StoreRelativeFloat4(origin, scattered[0], scattered[1], scattered[2], scattered[3], Make(w));
        sp.StoreRelativeFloat4Contiguous(origin, packed.data(), Make(w));
        sp.StoreRelativeFloat4Contiguous(origin, zeroW.data());

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const Double3 relative = p[lane] - origin;
            const math::Float4 expected{ static_cast<float>(relative.x), static_cast<float>(relative.y),
                                         static_cast<float>(relative.z), static_cast<float>(w[lane]) };

            for (const math::Float4* out : { &scattered[lane], &packed[lane] })
            {
                EXPECT_EQ(out->x, expected.x) << "StoreRelative lane " << lane;
                EXPECT_EQ(out->y, expected.y) << "StoreRelative lane " << lane;
                EXPECT_EQ(out->z, expected.z) << "StoreRelative lane " << lane;
                EXPECT_EQ(out->w, expected.w) << "StoreRelative lane " << lane;
            }

            EXPECT_EQ(zeroW[lane].x, expected.x);
            EXPECT_EQ(zeroW[lane].w, 0.0f) << "StoreRelative default w";
        }
    }
}

TEST(MathDoubleSimd, FrustumSpheres)
{
    Random random{ 0x5EED0007u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        std::array<Double4, 6> planes{};

        for (Double4& plane : planes)
        {
            const Double3 normal = random.Point(1.0).Normalized();
            plane = Double4{ normal, random.Uniform(-2.0, 2.0) };
        }

        const math::DoubleFrustumSoA frustum = math::DoubleFrustumSoA::FromPlanes(planes);
        const std::array<Double3, 4> centres{ random.Point(4.0), random.Point(4.0), random.Point(4.0), random.Point(4.0) };
        const Lanes radii{ random.Uniform(0.0, 1.5), random.Uniform(0.0, 1.5), random.Uniform(0.0, 1.5), random.Uniform(0.0, 1.5) };
        const math::DoubleVector3x4 points = math::DoubleVector3x4::Load4(centres[0], centres[1], centres[2], centres[3]);

        const auto reference = [&](size_t plane_count)
        {
            uint32_t bits = 0u;

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                for (size_t plane = 0u; plane < plane_count; ++plane)
                {
                    if (planes[plane].XYZ().Dot(centres[lane]) + planes[plane].w < -radii[lane])
                    {
                        bits |= 1u << lane;
                    }
                }
            }

            return bits;
        };

        EXPECT_EQ(frustum.SpheresOutside<6u>(points, Make(radii)).LaneBits(), reference(6u));
        EXPECT_EQ(frustum.SpheresOutside<5u>(points, Make(radii)).LaneBits(), reference(5u));
    }
}

TEST(MathDoubleSimd, MatrixOperations)
{
    Random random{ 0x5EED0008u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Rows a = RandomMatrix(random);
        const Rows b = RandomMatrix(random);
        const DoubleMatrix ma = MakeMatrix(a);
        const DoubleMatrix mb = MakeMatrix(b);

        ExpectRowsNear(ReadMatrix(ma), a, 0.0, "rows ctor");
        ExpectRowsNear(ReadMatrix(ma * mb), Multiply(a, b), 1.0e-13, "matrix *");

        Rows transposed{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            for (size_t column = 0u; column < 4u; ++column)
            {
                transposed[row][column] = a[column][row];
            }
        }

        ExpectRowsNear(ReadMatrix(ma.Transpose()), transposed, 0.0, "Transpose");

        const double determinant = Determinant(a);
        EXPECT_NEAR(ma.Determinant(), determinant, 1.0e-12 * std::abs(determinant));

        const Rows identity = ReadMatrix(DoubleMatrix::Identity());
        ExpectRowsNear(Multiply(a, ReadMatrix(ma.Inverse())), identity, 1.0e-13, "M * Inverse");
        ExpectRowsNear(Multiply(ReadMatrix(ma.Inverse()), a), identity, 1.0e-13, "Inverse * M");

        const Lanes v = random.UnitLanes();
        Lanes transformed{}, rotated{}, rotatedTransposed{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            for (size_t k = 0u; k < 4u; ++k)
            {
                transformed[row] += a[row][k] * v[k];
            }
        }

        for (size_t row = 0u; row < 3u; ++row)
        {
            for (size_t k = 0u; k < 3u; ++k)
            {
                rotated[row] += a[row][k] * v[k];
                rotatedTransposed[row] += a[k][row] * v[k];
            }
        }

        ExpectLanesNear(Read(ma * Make(v)), transformed, 1.0e-14, "M * v");
        ExpectLanesNear(Read(ma.Rotate3(Make(v))), rotated, 1.0e-14, "Rotate3");
        ExpectLanesNear(Read(ma.Rotate3Transposed(Make(v))), rotatedTransposed, 1.0e-14, "Rotate3Transposed");

        DoubleMatrix edited = ma;
        edited.SetRow(2u, Make(v));
        Rows editedExpected = a;
        editedExpected[2] = v;
        ExpectRowsNear(ReadMatrix(edited), editedExpected, 0.0, "SetRow");
    }

    const Rows identity = ReadMatrix(DoubleMatrix::Identity());

    for (size_t row = 0u; row < 4u; ++row)
    {
        for (size_t column = 0u; column < 4u; ++column)
        {
            EXPECT_EQ(identity[row][column], (row == column) ? 1.0 : 0.0);
        }
    }
}

TEST(MathDoubleSimd, ViewBasis)
{
    Random random{ 0x5EED0009u };

    const auto expectBasis = [](const Double3x3Rows& basis, const Double3& forward, const Double3& world_up, const char* what)
    {
        (void)world_up;
        const Double3 right = basis[0];
        const Double3 up = basis[1];
        const Double3 back = basis[2];

        EXPECT_NEAR(right.Length(), 1.0, 1.0e-14) << what;
        EXPECT_NEAR(up.Length(), 1.0, 1.0e-14) << what;
        EXPECT_NEAR(back.Length(), 1.0, 1.0e-14) << what;
        EXPECT_NEAR(right.Dot(up), 0.0, 1.0e-14) << what;
        EXPECT_NEAR(right.Dot(back), 0.0, 1.0e-14) << what;
        EXPECT_NEAR(up.Dot(back), 0.0, 1.0e-14) << what;
        // right-handed: right x up = back
        const Double3 handed = Cross(right, up);
        EXPECT_NEAR(handed.x, back.x, 1.0e-14) << what;
        EXPECT_NEAR(handed.y, back.y, 1.0e-14) << what;
        EXPECT_NEAR(handed.z, back.z, 1.0e-14) << what;

        const Double3 f = forward / forward.Length();
        EXPECT_NEAR(back.x, -f.x, 1.0e-14) << what << ": back = -forward";
        EXPECT_NEAR(back.y, -f.y, 1.0e-14) << what << ": back = -forward";
        EXPECT_NEAR(back.z, -f.z, 1.0e-14) << what << ": back = -forward";
    };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Double3 forward = random.Point(1.0e3);
        const Double3 worldUp = random.Point(1.0);

        if (std::abs(forward.Normalized().Dot(worldUp.Normalized())) > 0.999)
        {
            continue;
        }

        const DoubleMatrix simd = DoubleMatrix::ViewBasisRH(math::ToDoubleVector(forward, 0.0), math::ToDoubleVector(worldUp, 0.0));
        const Rows rows = ReadMatrix(simd);
        const Double3x3Rows basis{ Double3{ rows[0][0], rows[0][1], rows[0][2] }, Double3{ rows[1][0], rows[1][1], rows[1][2] },
                                   Double3{ rows[2][0], rows[2][1], rows[2][2] } };
        expectBasis(basis, forward, worldUp, "ViewBasisRH");
        // up stays on world up's side, and right is perpendicular to world up
        EXPECT_GT(basis[1].Dot(worldUp), 0.0);
        EXPECT_NEAR(basis[0].Dot(worldUp.Normalized()), 0.0, 1.0e-14);
        ExpectLanesNear(rows[3], Lanes{ 0.0, 0.0, 0.0, 1.0 }, 0.0, "ViewBasisRH row 3");

        const math::Double3x3 storage = math::BuildViewBasisRH(forward, worldUp);

        for (size_t row = 0u; row < 3u; ++row)
        {
            EXPECT_NEAR(storage[row].x, basis[row].x, 1.0e-15);
            EXPECT_NEAR(storage[row].y, basis[row].y, 1.0e-15);
            EXPECT_NEAR(storage[row].z, basis[row].z, 1.0e-15);
        }
    }

    // the fallback: forward parallel to world up must still give an orthonormal right-handed basis
    for (const Double3& forward : { Double3{ 0.0, 1.0, 0.0 }, Double3{ 0.0, -3.0, 0.0 } })
    {
        const Rows rows = ReadMatrix(DoubleMatrix::ViewBasisRH(math::ToDoubleVector(forward, 0.0), DoubleVector{ 0.0, 1.0, 0.0, 0.0 }));
        const Double3x3Rows basis{ Double3{ rows[0][0], rows[0][1], rows[0][2] }, Double3{ rows[1][0], rows[1][1], rows[1][2] },
                                   Double3{ rows[2][0], rows[2][1], rows[2][2] } };
        EXPECT_FALSE(std::isnan(basis[0].x) || std::isnan(basis[1].x) || std::isnan(basis[2].x));
        expectBasis(basis, forward, Double3{ 0.0, 1.0, 0.0 }, "ViewBasisRH fallback");
    }
}

TEST(MathDoubleSimd, ConversionsAndPlanetHelpers)
{
    Random random{ 0x5EED000Au };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Double3 p = random.Point(1.0e7);
        const Double4 q{ random.Wide(), random.Wide(), random.Wide(), random.Wide() };
        const math::Double2 d2{ random.Wide(), random.Wide() };

        ExpectLanesEqual(Read(math::ToDoubleVector(d2, 3.0, 4.0)), Lanes{ d2.x, d2.y, 3.0, 4.0 }, "ToDoubleVector Double2");
        ExpectLanesEqual(Read(math::ToDoubleVector(p, 5.0)), Lanes{ p.x, p.y, p.z, 5.0 }, "ToDoubleVector Double3");
        ExpectLanesEqual(Read(math::ToDoubleVector(q)), Lanes{ q.x, q.y, q.z, q.w }, "ToDoubleVector Double4");
        EXPECT_EQ(math::FromDoubleVector<Double3>(math::ToDoubleVector(p, 5.0)), p);
        EXPECT_EQ(math::FromDoubleVector<Double4>(math::ToDoubleVector(q)), q);
        EXPECT_EQ(math::FromDoubleVector<math::Double2>(math::ToDoubleVector(d2, 0.0, 0.0)), d2);

        const Rows a = RandomMatrix(random);
        math::Double4x4 storage4{};
        math::Double3x3 storage3{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            storage4[row] = Double4{ a[row][0], a[row][1], a[row][2], a[row][3] };
        }

        for (size_t row = 0u; row < 3u; ++row)
        {
            storage3[row] = Double3{ a[row][0], a[row][1], a[row][2] };
        }

        ExpectRowsNear(ReadMatrix(math::ToDoubleMatrix(storage4)), a, 0.0, "ToDoubleMatrix 4x4");
        EXPECT_EQ(math::FromDoubleMatrix<math::Double4x4>(math::ToDoubleMatrix(storage4)), storage4);
        EXPECT_EQ(math::FromDoubleMatrix<math::Double3x3>(math::ToDoubleMatrix(storage3)), storage3);

        // Rotate and RotateTransposed against the storage dot products
        const Double3 rotated = math::Rotate(storage3, p);
        const Double3 rotatedTransposed = math::RotateTransposed(storage3, p);
        const Double3 expectedRotated{ storage3[0].Dot(p), storage3[1].Dot(p), storage3[2].Dot(p) };
        const Double3 expectedTransposed = storage3[0] * p.x + storage3[1] * p.y + storage3[2] * p.z;
        const double tolerance = 1.0e-15 * 6.0 * p.Length();
        EXPECT_NEAR(rotated.x, expectedRotated.x, tolerance);
        EXPECT_NEAR(rotated.y, expectedRotated.y, tolerance);
        EXPECT_NEAR(rotated.z, expectedRotated.z, tolerance);
        EXPECT_NEAR(rotatedTransposed.x, expectedTransposed.x, tolerance);
        EXPECT_NEAR(rotatedTransposed.y, expectedTransposed.y, tolerance);
        EXPECT_NEAR(rotatedTransposed.z, expectedTransposed.z, tolerance);

        // WriteRows: each element rounded to float once
        std::array<math::Float4, 4> written{};
        std::array<math::Float4, 4> writtenStorage{};
        math::WriteRows(written, math::ToDoubleMatrix(storage4));
        math::WriteRows(writtenStorage, storage4);

        for (size_t row = 0u; row < 4u; ++row)
        {
            for (size_t column = 0u; column < 4u; ++column)
            {
                const float expected = static_cast<float>(a[row][column]);
                EXPECT_EQ((&written[row].x)[column], expected);
                EXPECT_EQ((&writtenStorage[row].x)[column], expected);
            }
        }
    }
}

TEST(MathDoubleSimd, CurrentToPreviousClip)
{
    Random random{ 0x5EED000Bu };

    for (int trial = 0; trial < 500; ++trial)
    {
        const auto randomFrame = [&random]()
        {
            Double3 forward = random.Point(1.0);
            Double3 up = random.Point(1.0);

            while (std::abs(forward.Normalized().Dot(up.Normalized())) > 0.99)
            {
                up = random.Point(1.0);
            }

            return math::DoubleViewFrame{ .Rotation = math::BuildViewBasisRH(forward, up), .Origin = random.Point(6.4e6) };
        };

        const math::DoubleViewFrame current = randomFrame();
        math::DoubleViewFrame previous = randomFrame();
        // a previous frame near the current one, as in real use
        previous.Origin = current.Origin + random.Point(100.0);

        math::Double4x4 viewProjection{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            const Lanes lanes = random.UnitLanes();
            viewProjection[row] = Double4{ lanes[0], lanes[1], lanes[2], lanes[3] };
        }

        // the scalar reference: p_prev = Rp Rc^T p + Rp (Oc - Op), then the previous view-projection
        Rows toPrevious{};
        const Double3 shift = current.Origin - previous.Origin;

        for (size_t row = 0u; row < 3u; ++row)
        {
            for (size_t column = 0u; column < 3u; ++column)
            {
                toPrevious[row][column] = previous.Rotation[row].Dot(current.Rotation[column]);
            }

            toPrevious[row][3] = previous.Rotation[row].Dot(shift);
        }

        toPrevious[3] = Lanes{ 0.0, 0.0, 0.0, 1.0 };

        Rows vp{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            vp[row] = Lanes{ viewProjection[row].x, viewProjection[row].y, viewProjection[row].z, viewProjection[row].w };
        }

        const Rows expected = Multiply(vp, toPrevious);
        const math::Double4x4 actual = math::CurrentToPreviousClip(current, previous, viewProjection);
        Rows actualRows{};

        for (size_t row = 0u; row < 4u; ++row)
        {
            actualRows[row] = Lanes{ actual[row].x, actual[row].y, actual[row].z, actual[row].w };
        }

        // the translation column is about 100 m; everything else is order 1
        ExpectRowsNear(actualRows, expected, 1.0e-11, "CurrentToPreviousClip");
    }
}
