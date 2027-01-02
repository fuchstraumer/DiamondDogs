// A differential test of the SIMD double math (MathDouble.hpp) against plain double references. The same file builds
// twice: in foundation_tests (the AVX2 backend, /arch:AVX2) and in math_double_scalar_tests
// (DD_MATH_BATCH_FORCE_SCALAR), so every backend meets one reference.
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

#if defined(_WIN32)
    #define WIN32_LEAN_AND_MEAN
    #include <windows.h>
#endif

namespace
{
    using math::Double3;
    using math::Double4;
    using math::DoubleMatrix;
    using math::DoubleVector;
    using math::IntVector4;
    using Lanes = std::array<double, 4>;
    using IntLanes = std::array<int32_t, 4>;
    using Rows = std::array<std::array<double, 4>, 4>;
    using Double3x3Rows = std::array<Double3, 3>;

    constexpr int k_Trials = 4000;
    const double k_NaN = std::numeric_limits<double>::quiet_NaN();

    [[nodiscard]] double MultiplyAdd(double a, double b, double c)
    {
        return math::k_FusesMultiplyAdd ? std::fma(a, b, c) : ((a * b) + c);
    }

    [[nodiscard]] const char* BackendName()
    {
        return DD_MATH_DOUBLE_BACKEND_AVX2 ? "AVX2" : (DD_MATH_DOUBLE_BACKEND_WASM ? "WASM" : "scalar");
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

        [[nodiscard]] uint64_t Raw()
        {
            return engine();
        }

        // any int32, with the edge values often
        [[nodiscard]] int32_t Int()
        {
            constexpr std::array<int32_t, 7> k_Edges{ 0, 1, -1, 31, 46341, INT32_MIN, INT32_MAX };
            const uint64_t raw = engine();

            if ((raw & 3u) == 0u)
            {
                return k_Edges[(raw >> 2) % k_Edges.size()];
            }

            return static_cast<int32_t>(static_cast<uint32_t>(raw >> 32));
        }

        [[nodiscard]] IntLanes Ints()
        {
            return IntLanes{ Int(), Int(), Int(), Int() };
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
#if defined(DD_MATH_BATCH_FORCE_SCALAR)
    EXPECT_EQ(DD_MATH_DOUBLE_BACKEND_AVX2 + DD_MATH_DOUBLE_BACKEND_WASM, 0);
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
            fused[lane] = MultiplyAdd(a[lane], b[lane], c[lane]);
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

namespace
{
    constexpr int k_UlpCalls = 262144; // 4 lanes each: a little over a million inputs

    [[nodiscard]] IntVector4 MakeInt(const IntLanes& lanes)
    {
        return IntVector4{ lanes[0], lanes[1], lanes[2], lanes[3] };
    }

    [[nodiscard]] IntLanes ReadInt(IntVector4 vector)
    {
        IntLanes lanes{};
        vector.Store(lanes.data());
        return lanes;
    }

    // the same bits, or both NaN
    [[nodiscard]] bool SameDouble(double a, double b)
    {
        if (std::isnan(a) || std::isnan(b))
        {
            return std::isnan(a) && std::isnan(b);
        }

        return std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b);
    }

    [[nodiscard]] double ReferenceLerp(double a, double b, double t) noexcept
    {
#ifdef _MSC_VER
        return std::lerp(a, b, t);
#else
        // libstdc++ std::lerp uses unfused a + t * (b - a), whereas math::Lerp matches MSVC std::lerp's std::fma.
        if ((a <= 0.0 && b >= 0.0) || (a >= 0.0 && b <= 0.0))
        {
            return (t * b) + ((1.0 - t) * a);
        }

        if (t >= 1.0)
        {
            return b;
        }

        const double along = std::fma(t, b - a, a);
        return (b > a) ? ((along > b) ? b : along) : ((b > along) ? b : along);
#endif
    }

    void ExpectLanesSame(const Lanes& actual, const Lanes& expected, const char* what)
    {
        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            EXPECT_TRUE(SameDouble(actual[lane], expected[lane]))
                << what << " lane " << lane << ": " << actual[lane] << " for " << expected[lane];
        }
    }

    [[nodiscard]] uint64_t ResultUlp(double actual, double expected)
    {
        if (std::isnan(actual) || std::isnan(expected))
        {
            return SameDouble(actual, expected) ? 0u : std::numeric_limits<uint64_t>::max();
        }

        return UlpDistance(actual, expected);
    }

    template <typename Sample, typename Simd, typename Reference>
    [[nodiscard]] uint64_t WorstUlp(Sample sample, Simd simd, Reference reference)
    {
        uint64_t worst = 0u;

        for (int call = 0; call < k_UlpCalls; ++call)
        {
            const Lanes input{ sample(), sample(), sample(), sample() };
            const Lanes actual = Read(simd(Make(input)));

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                worst = std::max(worst, ResultUlp(actual[lane], reference(input[lane])));
            }
        }

        return worst;
    }

    [[nodiscard]] double LogUniformPositive(Random& random)
    {
        // any positive finite bit pattern, subnormals included
        return std::bit_cast<double>(random.Raw() % 0x7FF0000000000000ULL);
    }

    // [-1, 1] with extra weight next to the ends, next to zero and at the branch points
    [[nodiscard]] double ArcSample(Random& random)
    {
        const double sign = ((random.Raw() & 1u) == 0u) ? 1.0 : -1.0;

        switch (random.Raw() % 6u)
        {
        case 0u:
            return sign * (1.0 - std::pow(10.0, random.Uniform(-17.0, -1.0)));
        case 1u:
            return sign * std::pow(10.0, random.Uniform(-320.0, 0.0));
        case 2u:
            return sign * random.Uniform(0.49, 0.51);
        case 3u:
            return sign * random.Uniform(0.97, 0.98);
        default:
            return random.Uniform(-1.0, 1.0);
        }
    }

    // the edge values of the transcendentals, compared with std:: within the given ulp; zero and inf bit for
    // bit
    template <typename Simd, typename Reference>
    void ExpectSpecials(Simd simd, Reference reference, uint64_t bound, const char* what)
    {
        const double infinity = std::numeric_limits<double>::infinity();
        const double tiny = std::numeric_limits<double>::denorm_min();
        const double huge = std::numeric_limits<double>::max();
        const double threshold = 709.782712893384;
        const std::array<double, 24> inputs
        {
            0.0, -0.0, 1.0, -1.0, 0.5, -0.5,
            infinity, -infinity, k_NaN, tiny, -tiny, huge,
            -huge, threshold, std::nextafter(threshold, infinity), -708.5, -745.0, -746.0,
            std::nextafter(1.0, 2.0), std::nextafter(1.0, 0.0), std::nextafter(-1.0, -2.0),
            1.0e-310, 0.975, 2.0,
        };

        for (const double input : inputs)
        {
            const double actual = Read(simd(DoubleVector::Replicate(input)))[0];
            const double expected = reference(input);

            if (expected == 0.0 || std::isinf(expected))
            {
                EXPECT_TRUE(SameDouble(actual, expected)) << what << "(" << input << ") = " << actual;
            }
            else
            {
                EXPECT_LE(ResultUlp(actual, expected), bound) << what << "(" << input << ") = " << actual;
            }
        }
    }
}

TEST(MathDoubleSimd, IntVectorMemory)
{
    Random random{ 0x5EED0101u };
    std::array<int32_t, 64> table{};

    for (int32_t& value : table)
    {
        value = random.Int();
    }

    ExpectLanesEqual(Read(DoubleVector::FromInt(IntVector4{})), Lanes{ 0.0, 0.0, 0.0, 0.0 }, "default");
    EXPECT_EQ(ReadInt(IntVector4::Zero()), (IntLanes{ 0, 0, 0, 0 }));
    EXPECT_EQ(ReadInt(IntVector4::Replicate(INT32_MIN)),
              (IntLanes{ INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN }));

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const IntLanes lanes = random.Ints();
        const std::array<int32_t, 6> guarded{ -77, lanes[0], lanes[1], lanes[2], lanes[3], -77 };
        EXPECT_EQ(ReadInt(IntVector4::Load(guarded.data() + 1)), lanes);
        EXPECT_EQ(ReadInt(MakeInt(lanes)), lanes);

        std::array<int32_t, 6> stored{ -77, 0, 0, 0, 0, -77 };
        MakeInt(lanes).Store(stored.data() + 1);
        EXPECT_EQ(stored, guarded);

        std::array<uint8_t, 6> bytes{ 0xABu, 0u, 0u, 0u, 0u, 0xABu };
        MakeInt(lanes).StoreBytes(bytes.data() + 1);
        EXPECT_EQ(bytes[0], 0xABu);
        EXPECT_EQ(bytes[5], 0xABu);
        IntLanes widened{};
        IntLanes index{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            EXPECT_EQ(bytes[lane + 1u], static_cast<uint8_t>(lanes[lane]));
            widened[lane] = static_cast<int32_t>(bytes[lane + 1u]);
            index[lane] = static_cast<int32_t>(random.Raw() % table.size());
        }

        EXPECT_EQ(ReadInt(IntVector4::LoadBytes(bytes.data() + 1)), widened);

        const IntLanes gathered{ table[index[0]], table[index[1]], table[index[2]], table[index[3]] };
        EXPECT_EQ(ReadInt(IntVector4::Gather(table.data(), MakeInt(index))), gathered);

        // a byte mask with zeros in random places
        std::array<uint8_t, 4> flags{};

        for (uint8_t& flag : flags)
        {
            flag = ((random.Raw() & 1u) == 0u) ? uint8_t{ 0u } : static_cast<uint8_t>(random.Raw() | 1u);
        }

        const uint32_t expectedBits = Bits(flags[0] != 0u, flags[1] != 0u, flags[2] != 0u, flags[3] != 0u);
        EXPECT_EQ(math::VectorMaskD::LoadBytes(flags.data()).LaneBits(), expectedBits);
    }

    const std::array<uint8_t, 4> highBytes{ 0x80u, 0u, 0xFFu, 1u };
    EXPECT_EQ(math::VectorMaskD::LoadBytes(highBytes.data()).LaneBits(), 0xDu);
    EXPECT_EQ(ReadInt(IntVector4::LoadBytes(highBytes.data())), (IntLanes{ 128, 0, 255, 1 }));
}

TEST(MathDoubleSimd, IntVectorArithmetic)
{
    Random random{ 0x5EED0102u };
    constexpr std::array<int32_t, 9> k_Counts{ 0, 1, 7, 30, 31, 32, 33, -1, INT32_MIN };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const IntLanes a = random.Ints();
        const IntLanes b = ((trial % 8) == 0) ? a : random.Ints();
        const int32_t count = k_Counts[static_cast<size_t>(trial) % k_Counts.size()];
        const uint32_t shift = static_cast<uint32_t>(count);
        IntLanes sum{}, difference{}, product{}, both{}, either{}, exclusive{}, inverted{};
        IntLanes left{}, right{}, rightLogical{}, lower{}, higher{}, picked{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const uint32_t ua = static_cast<uint32_t>(a[lane]);
            const uint32_t ub = static_cast<uint32_t>(b[lane]);
            sum[lane] = static_cast<int32_t>(ua + ub);
            difference[lane] = static_cast<int32_t>(ua - ub);
            product[lane] = static_cast<int32_t>(static_cast<uint64_t>(ua) * ub);
            both[lane] = static_cast<int32_t>(ua & ub);
            either[lane] = static_cast<int32_t>(ua | ub);
            exclusive[lane] = static_cast<int32_t>(ua ^ ub);
            inverted[lane] = static_cast<int32_t>(~ua);
            left[lane] = (shift < 32u) ? static_cast<int32_t>(ua << shift) : 0;
            rightLogical[lane] = (shift < 32u) ? static_cast<int32_t>(ua >> shift) : 0;
            right[lane] = static_cast<int32_t>(static_cast<int64_t>(a[lane]) >> std::min(shift, 32u));
            lower[lane] = std::min(a[lane], b[lane]);
            higher[lane] = std::max(a[lane], b[lane]);
        }

        const IntVector4 va = MakeInt(a);
        const IntVector4 vb = MakeInt(b);
        EXPECT_EQ(ReadInt(va + vb), sum);
        EXPECT_EQ(ReadInt(va - vb), difference);
        EXPECT_EQ(ReadInt(va * vb), product);
        EXPECT_EQ(ReadInt(va & vb), both);
        EXPECT_EQ(ReadInt(va | vb), either);
        EXPECT_EQ(ReadInt(va ^ vb), exclusive);
        EXPECT_EQ(ReadInt(~va), inverted);
        EXPECT_EQ(ReadInt(va.ShiftLeft(count)), left) << count;
        EXPECT_EQ(ReadInt(va.ShiftRight(count)), right) << count;
        EXPECT_EQ(ReadInt(va.ShiftRightLogical(count)), rightLogical) << count;
        EXPECT_EQ(ReadInt(va.Min(vb)), lower);
        EXPECT_EQ(ReadInt(va.Max(vb)), higher);

        const uint32_t equal = Bits(a[0] == b[0], a[1] == b[1], a[2] == b[2], a[3] == b[3]);
        const uint32_t greater = Bits(a[0] > b[0], a[1] > b[1], a[2] > b[2], a[3] > b[3]);
        const uint32_t less = Bits(a[0] < b[0], a[1] < b[1], a[2] < b[2], a[3] < b[3]);
        EXPECT_EQ(va.CompareEqual(vb).LaneBits(), equal);
        EXPECT_EQ(va.CompareNotEqual(vb).LaneBits(), equal ^ 0xFu);
        EXPECT_EQ(va.CompareGreater(vb).LaneBits(), greater);
        EXPECT_EQ(va.CompareLess(vb).LaneBits(), less);

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            picked[lane] = (a[lane] > b[lane]) ? b[lane] : a[lane];
        }

        EXPECT_EQ(ReadInt(math::Select(va.CompareGreater(vb), va, vb)), picked);

        const uint32_t total = static_cast<uint32_t>(a[0]) + static_cast<uint32_t>(a[1])
                             + static_cast<uint32_t>(a[2]) + static_cast<uint32_t>(a[3]);
        EXPECT_EQ(va.HorizontalSum(), static_cast<int32_t>(total));
        EXPECT_EQ(va.HorizontalMin(), std::min({ a[0], a[1], a[2], a[3] }));
        EXPECT_EQ(va.HorizontalMax(), std::max({ a[0], a[1], a[2], a[3] }));
    }
}

TEST(MathDoubleSimd, IntConversionsAndGather)
{
    Random random{ 0x5EED0103u };
    std::array<double, 32> doubles{};
    std::array<float, 32> floats{};

    for (size_t i = 0u; i < doubles.size(); ++i)
    {
        doubles[i] = random.Wide();
        floats[i] = static_cast<float>(random.Wide());
    }

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const IntLanes a = random.Ints();
        IntLanes index{};
        Lanes asSigned{}, asUnsigned{}, gathered{}, gatheredFloat{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            index[lane] = static_cast<int32_t>(random.Raw() % doubles.size());
            asSigned[lane] = static_cast<double>(a[lane]);
            asUnsigned[lane] = static_cast<double>(static_cast<uint32_t>(a[lane]));
            gathered[lane] = doubles[index[lane]];
            gatheredFloat[lane] = static_cast<double>(floats[index[lane]]);
        }

        ExpectLanesSame(Read(DoubleVector::FromInt(MakeInt(a))), asSigned, "FromInt");
        ExpectLanesSame(Read(DoubleVector::FromUInt(MakeInt(a))), asUnsigned, "FromUInt");
        ExpectLanesSame(Read(DoubleVector::Gather(doubles.data(), MakeInt(index))), gathered, "Gather");
        ExpectLanesSame(Read(DoubleVector::GatherFloat(floats.data(), MakeInt(index))),
                        gatheredFloat,
                        "GatherFloat");

        const Lanes wide = random.WideLanes();
        const IntLanes truncated{ static_cast<int32_t>(wide[0]), static_cast<int32_t>(wide[1]),
                                  static_cast<int32_t>(wide[2]), static_cast<int32_t>(wide[3]) };
        EXPECT_EQ(ReadInt(Make(wide).ToInt()), truncated);
    }

    EXPECT_EQ(ReadInt(Make(Lanes{ 2147483647.9, -2147483648.9, -0.9, -1.5 }).ToInt()),
              (IntLanes{ INT32_MAX, INT32_MIN, 0, -1 }));
    EXPECT_EQ(ReadInt(Make(Lanes{ 2147483648.0, -2147483649.0, k_NaN, 1.0e300 }).ToInt()),
              (IntLanes{ INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN }));
}

TEST(MathDoubleSimd, Rounding)
{
    const double infinity = std::numeric_limits<double>::infinity();
    const std::array<double, 28> edges
    {
        0.0, -0.0, 0.3, -0.3, 0.5, -0.5, 0.49999999999999994,
        -0.49999999999999994, 0.7, -0.7, 1.5, -1.5, 2.5, -2.5,
        4503599627370495.5, -4503599627370495.5, 4503599627370497.0, -4503599627370497.0,
        9007199254740993.0, 1.0e300,
        -1.0e300, infinity, -infinity, k_NaN, 2147483647.5, -2147483648.5,
        std::numeric_limits<double>::denorm_min(), -std::numeric_limits<double>::denorm_min(),
    };

    const auto check = [](const Lanes& a)
    {
        const Lanes floors{ std::floor(a[0]), std::floor(a[1]), std::floor(a[2]), std::floor(a[3]) };
        const Lanes truncated{ std::trunc(a[0]), std::trunc(a[1]), std::trunc(a[2]), std::trunc(a[3]) };
        const Lanes rounded{ std::round(a[0]), std::round(a[1]), std::round(a[2]), std::round(a[3]) };
        ExpectLanesSame(Read(Make(a).Floor()), floors, "Floor");
        ExpectLanesSame(Read(Make(a).Truncate()), truncated, "Truncate");
        ExpectLanesSame(Read(Make(a).RoundHalfAway()), rounded, "RoundHalfAway");
    };

    for (size_t i = 0u; i < edges.size(); i += 4u)
    {
        check(Lanes{ edges[i], edges[i + 1u], edges[i + 2u], edges[i + 3u] });
    }

    Random random{ 0x5EED0104u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        check(random.WideLanes());

        // exact halves, and their neighbours
        const double half = std::floor(random.Wide()) + 0.5;
        check(Lanes{ half,
                     std::nextafter(half, 0.0),
                     std::nextafter(half, infinity),
                     std::nextafter(half, -infinity) });
    }
}

TEST(MathDoubleSimd, HorizontalAndSoaCross)
{
    Random random{ 0x5EED0105u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Lanes a = random.WideLanes();
        const double sum = (a[0] + a[2]) + (a[1] + a[3]);
        EXPECT_EQ(Make(a).HorizontalSum(), sum);
#if DD_MATH_DOUBLE_BACKEND_AVX2
        EXPECT_EQ(Make(a).HorizontalSum(), Make(a).Dot<4>(DoubleVector::Replicate(1.0)));
#endif
        EXPECT_EQ(Make(a).HorizontalMin(), std::min({ a[0], a[1], a[2], a[3] }));
        EXPECT_EQ(Make(a).HorizontalMax(), std::max({ a[0], a[1], a[2], a[3] }));

        const std::array<Lanes, 6> c
        {
            random.WideLanes(), random.WideLanes(), random.WideLanes(),
            random.WideLanes(), random.WideLanes(), random.WideLanes(),
        };
        const math::DoubleVector3x4 left{ Make(c[0]), Make(c[1]), Make(c[2]) };
        const math::DoubleVector3x4 right{ Make(c[3]), Make(c[4]), Make(c[5]) };
        const math::DoubleVector3x4 cross = left.Cross(right);
        Lanes x{}, y{}, z{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const double zy = c[2][lane] * c[4][lane];
            const double xz = c[0][lane] * c[5][lane];
            const double yx = c[1][lane] * c[3][lane];
            x[lane] = MultiplyAdd(c[1][lane], c[5][lane], -zy);
            y[lane] = MultiplyAdd(c[2][lane], c[3][lane], -xz);
            z[lane] = MultiplyAdd(c[0][lane], c[4][lane], -yx);
        }

        ExpectLanesSame(Read(cross.x), x, "Cross x");
        ExpectLanesSame(Read(cross.y), y, "Cross y");
        ExpectLanesSame(Read(cross.z), z, "Cross z");
    }

    // signed zeros follow the lane order in both backends
    EXPECT_TRUE(SameDouble(Make(Lanes{ 0.0, 0.0, -0.0, 0.0 }).HorizontalMin(), 0.0));
    EXPECT_TRUE(SameDouble(Make(Lanes{ -0.0, -0.0, -0.0, -0.0 }).HorizontalSum(), -0.0));
}

TEST(MathDoubleSimd, ExpMatchesStdWithinUlps)
{
    Random random{ 0x5EED0106u };
    const auto sample = [&random]()
    {
        switch (random.Raw() % 4u)
        {
        case 0u:
            return random.Uniform(-1.0, 1.0);
        case 1u:
            return random.Uniform(-746.0, -707.0);
        case 2u:
            return random.Uniform(700.0, 709.78);
        default:
            return random.Uniform(-745.0, 709.78);
        }
    };
    const auto simd = [](DoubleVector value) { return math::Exp(value); };
    const auto reference = [](double value) { return std::exp(value); };

    const uint64_t worst = WorstUlp(sample, simd, reference);
    std::cout << BackendName() << " Exp: worst " << worst << " ulp\n";
    EXPECT_LE(worst, 3u);
    ExpectSpecials(simd, reference, 3u, "Exp");
}

TEST(MathDoubleSimd, LogMatchesStdWithinUlps)
{
    Random random{ 0x5EED0107u };
    const auto sample = [&random]()
    {
        switch (random.Raw() % 3u)
        {
        case 0u:
            return random.Uniform(0.5, 2.0);
        case 1u:
            return 1.0 + random.Uniform(-1.0e-6, 1.0e-6);
        default:
            return LogUniformPositive(random);
        }
    };
    const auto simd = [](DoubleVector value) { return math::Log(value); };
    const auto reference = [](double value) { return std::log(value); };

    const uint64_t worst = WorstUlp(sample, simd, reference);
    std::cout << BackendName() << " Log: worst " << worst << " ulp\n";
    EXPECT_LE(worst, 3u);
    ExpectSpecials(simd, reference, 3u, "Log");
}

TEST(MathDoubleSimd, PowMatchesStd)
{
    // the bound of the relative error follows |exponent * ln(base)|, so sweep it in three ranges
    Random random{ 0x5EED0108u };
    constexpr std::array<double, 3> k_Reach{ 1.0, 20.0, 700.0 };
    constexpr std::array<uint64_t, 3> k_Bound{ 4u, 48u, 1500u };

    for (size_t range = 0u; range < k_Reach.size(); ++range)
    {
        uint64_t worst = 0u;

        for (int call = 0; call < k_UlpCalls / 2; ++call)
        {
            Lanes base{}, exponent{};

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                base[lane] = std::pow(10.0, random.Uniform(-6.0, 6.0));
                exponent[lane] = random.Uniform(-k_Reach[range], k_Reach[range]) / std::log(base[lane]);
            }

            const Lanes actual = Read(math::Pow(Make(base), Make(exponent)));

            for (size_t lane = 0u; lane < 4u; ++lane)
            {
                worst = std::max(worst, ResultUlp(actual[lane], std::pow(base[lane], exponent[lane])));
            }
        }

        std::cout << BackendName() << " Pow, |y ln x| <= " << k_Reach[range] << ": worst " << worst
                  << " ulp\n";
        EXPECT_LE(worst, k_Bound[range]);
    }

    ExpectLanesSame(Read(math::Pow(Make(Lanes{ 2.0, 1.0, 7.5, 4.0 }), Make(Lanes{ 0.0, 1.0e9, 0.0, 0.0 }))),
                    Lanes{ 1.0, 1.0, 1.0, 1.0 }, "Pow of one");
}

TEST(MathDoubleSimd, ArcSinCosMatchStdWithinUlps)
{
    Random random{ 0x5EED0109u };
    const auto sample = [&random]() { return ArcSample(random); };
    const auto simdSin = [](DoubleVector value) { return math::ASin(value); };
    const auto simdCos = [](DoubleVector value) { return math::ACos(value); };
    const auto referenceSin = [](double value) { return std::asin(value); };
    const auto referenceCos = [](double value) { return std::acos(value); };

    const uint64_t worstSin = WorstUlp(sample, simdSin, referenceSin);
    const uint64_t worstCos = WorstUlp(sample, simdCos, referenceCos);
    std::cout << BackendName() << " ASin: worst " << worstSin << " ulp, ACos: worst " << worstCos << " ulp\n";
    EXPECT_LE(worstSin, 3u);
    EXPECT_LE(worstCos, 3u);
    ExpectSpecials(simdSin, referenceSin, 3u, "ASin");
    ExpectSpecials(simdCos, referenceCos, 3u, "ACos");
}

TEST(MathDoubleSimd, ATan2MatchesStdWithinUlps)
{
    Random random{ 0x5EED010Au };
    uint64_t worst = 0u;

    for (int call = 0; call < k_UlpCalls; ++call)
    {
        Lanes y{}, x{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            const double signY = ((random.Raw() & 1u) == 0u) ? 1.0 : -1.0;
            const double signX = ((random.Raw() & 1u) == 0u) ? 1.0 : -1.0;
            x[lane] = signX * random.Uniform(1.0e-3, 1.0);
            y[lane] = signY * random.Uniform(1.0e-3, 1.0);

            switch (random.Raw() % 5u)
            {
            case 0u:
                x[lane] = signX * LogUniformPositive(random);
                y[lane] = signY * LogUniformPositive(random);
                break;
            case 1u:
                // next to the reduction point
                y[lane] = signY * std::abs(x[lane]) * random.Uniform(0.40, 0.46);
                break;
            case 2u:
                // next to the diagonal, and the swapped reduction point
                y[lane] = signY * std::abs(x[lane]) * random.Uniform(0.99, 2.5);
                break;
            case 3u:
                x[lane] = random.Wide();
                y[lane] = random.Wide();
                break;
            default:
                break;
            }
        }

        const Lanes actual = Read(math::ATan2(Make(y), Make(x)));

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            worst = std::max(worst, ResultUlp(actual[lane], std::atan2(y[lane], x[lane])));
        }
    }

    std::cout << BackendName() << " ATan2: worst " << worst << " ulp\n";
    EXPECT_LE(worst, 3u);

    const double infinity = std::numeric_limits<double>::infinity();
    const double huge = std::numeric_limits<double>::max();
    const double tiny = std::numeric_limits<double>::denorm_min();
    const std::array<double, 13> edges{ 0.0, -0.0, 1.0, -1.0, infinity, -infinity, k_NaN, huge, -huge,
                                        tiny, -tiny,
                                        0.41421356237309503, 1.0e-300 };

    for (const double y : edges)
    {
        for (const double x : edges)
        {
            const double actual =
                Read(math::ATan2(DoubleVector::Replicate(y), DoubleVector::Replicate(x)))[0];
            const double expected = std::atan2(y, x);

            if (expected == 0.0)
            {
                EXPECT_TRUE(SameDouble(actual, expected)) << "ATan2(" << y << ", " << x << ") = " << actual;
            }
            else
            {
                EXPECT_LE(ResultUlp(actual, expected), 3u) << "ATan2(" << y << ", " << x << ") = " << actual;
                EXPECT_EQ(std::signbit(actual), std::signbit(expected)) << "ATan2(" << y << ", " << x << ")";
            }
        }
    }
}

TEST(MathDoubleSimd, StorageOverloads)
{
    Random random{ 0x5EED0201u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Lanes lanes = random.WideLanes();
        const Double4 doubles{ lanes[0], lanes[1], lanes[2], lanes[3] };
        ExpectLanesSame(Read(DoubleVector::Load(doubles)), lanes, "Load(Double4)");

        Double4 storedDoubles{};
        Make(lanes).Store(storedDoubles);
        EXPECT_EQ(storedDoubles, doubles);

        const IntLanes ints = random.Ints();
        const math::Int4 packed{ ints[0], ints[1], ints[2], ints[3] };
        EXPECT_EQ(ReadInt(IntVector4::Load(packed)), ints);

        math::Int4 storedInts{};
        MakeInt(ints).Store(storedInts);
        EXPECT_EQ((IntLanes{ storedInts.x, storedInts.y, storedInts.z, storedInts.w }), ints);
    }

    const Lanes edges{ -0.0, k_NaN, std::numeric_limits<double>::infinity(), -1.0e308 };
    Double4 stored{};
    DoubleVector::Load(Double4{ edges[0], edges[1], edges[2], edges[3] }).Store(stored);
    ExpectLanesSame(Lanes{ stored.x, stored.y, stored.z, stored.w }, edges, "Double4 round trip");
}

TEST(MathDoubleSimd, GatherBytes)
{
    Random random{ 0x5EED0202u };
    std::array<uint8_t, 64> table{};

    for (uint8_t& value : table)
    {
        value = static_cast<uint8_t>(random.Raw());
    }

    table[0] = 0u;
    table[1] = 0xFFu;
    table[2] = 0x80u;
    const uint8_t* middle = table.data() + 32;

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        IntLanes index{};
        IntLanes expected{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            index[lane] = static_cast<int32_t>(random.Raw() % table.size()) - 32;
            expected[lane] = static_cast<int32_t>(middle[index[lane]]);
        }

        EXPECT_EQ(ReadInt(IntVector4::GatherBytes(middle, MakeInt(index))), expected);
    }

    EXPECT_EQ(ReadInt(IntVector4::GatherBytes(table.data(), IntVector4{ 1, 2, 0, 1 })),
              (IntLanes{ 255, 128, 0, 255 }));
}

#if defined(_WIN32)
// a read of one byte past the last one faults
TEST(MathDoubleSimd, GatherBytesReadsOnlyTheIndexedBytes)
{
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const size_t page = system.dwPageSize;
    void* memory = VirtualAlloc(nullptr, page * 3u, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    ASSERT_NE(memory, nullptr);

    uint8_t* first = static_cast<uint8_t*>(memory) + page;
    uint8_t* last = first + page - 1u;
    DWORD previous = 0u;
    ASSERT_NE(VirtualProtect(memory, page, PAGE_NOACCESS, &previous), 0);
    ASSERT_NE(VirtualProtect(first + page, page, PAGE_NOACCESS, &previous), 0);
    *first = 7u;
    *last = 9u;

    EXPECT_EQ(ReadInt(IntVector4::GatherBytes(last, IntVector4::Zero())), (IntLanes{ 9, 9, 9, 9 }));
    EXPECT_EQ(ReadInt(IntVector4::GatherBytes(first, IntVector4::Zero())), (IntLanes{ 7, 7, 7, 7 }));
    VirtualFree(memory, 0u, MEM_RELEASE);
}
#endif

TEST(MathDoubleSimd, LerpMatchesStd)
{
    Random random{ 0x5EED0301u };

    const auto check = [](const Lanes& from, const Lanes& to, const Lanes& part)
    {
        Lanes expected{};

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            expected[lane] = ReferenceLerp(from[lane], to[lane], part[lane]);
        }

        ExpectLanesSame(Read(math::Lerp(Make(from), Make(to), Make(part))), expected, "Lerp");
    };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        const Lanes from = random.WideLanes();
        const Lanes part{ random.Uniform(0.0, 1.0), random.Uniform(0.0, 1.0e-3), random.Uniform(0.999, 1.0), 1.0 };
        check(from, random.WideLanes(), part);
        // neighbours: here a plain lerp passes the end
        check(from, Lanes{ from[0] * 1.0000000000000002, from[1] * 0.9999999999999999, from[2], from[3] }, part);
    }

    check(Lanes{ 0.0, -0.0, 0.0, -0.0 }, Lanes{ -0.0, 0.0, 0.0, -0.0 }, Lanes{ 0.0, 0.5, 1.0, 1.0 });
    check(Lanes{ -3.0, 3.0, 0.0, 5.0 }, Lanes{ 3.0, -3.0, 7.0, 0.0 }, Lanes{ 0.5, 0.5, 0.0, 1.0 });
}

TEST(MathDoubleSimd, Scatter)
{
    Random random{ 0x5EED0203u };

    for (int trial = 0; trial < k_Trials; ++trial)
    {
        // a small range, so that lanes often share an index
        IntLanes index{};

        for (int32_t& entry : index)
        {
            entry = static_cast<int32_t>(random.Raw() % 6u) - 3;
        }

        const Lanes lanes = random.WideLanes();
        std::array<double, 8> expected{};
        std::array<float, 8> expectedFloats{};
        expected.fill(-77.0);
        expectedFloats.fill(-77.0f);
        std::array<double, 8> actual = expected;
        std::array<float, 8> actualFloats = expectedFloats;

        for (size_t lane = 0u; lane < 4u; ++lane)
        {
            expected[index[lane] + 4] = lanes[lane];
            expectedFloats[index[lane] + 4] = static_cast<float>(lanes[lane]);
        }

        Make(lanes).Scatter(actual.data() + 4, MakeInt(index));
        Make(lanes).ScatterFloat(actualFloats.data() + 4, MakeInt(index));
        EXPECT_EQ(actual, expected);
        EXPECT_EQ(actualFloats, expectedFloats);
    }

    std::array<double, 4> ordered{};
    const Lanes counting{ 1.0, 2.0, 3.0, 4.0 };
    Make(counting).Scatter(ordered.data(), IntVector4{ 2, 2, 2, 2 });
    EXPECT_EQ(ordered, (std::array<double, 4>{ 0.0, 0.0, 4.0, 0.0 }));

    const Lanes edges{ -0.0, k_NaN, -std::numeric_limits<double>::infinity(), 0.1 };
    std::array<double, 4> doubles{};
    std::array<float, 4> floats{};
    Make(edges).Scatter(doubles.data(), IntVector4{ 3, 2, 1, 0 });
    Make(edges).ScatterFloat(floats.data(), IntVector4{ 3, 2, 1, 0 });
    ExpectLanesSame(Lanes{ doubles[3], doubles[2], doubles[1], doubles[0] }, edges, "Scatter edges");

    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        const float expected = static_cast<float>(edges[lane]);
        const float actual = floats[3u - lane];

        if (std::isnan(expected))
        {
            EXPECT_TRUE(std::isnan(actual));
        }
        else
        {
            EXPECT_EQ(std::bit_cast<uint32_t>(actual), std::bit_cast<uint32_t>(expected)) << lane;
        }
    }
}
