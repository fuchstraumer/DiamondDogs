#include "NoiseReference.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <numbers>
#include <vector>

namespace noiseref
{
    namespace
    {
        using Matrix = std::array<Point, 3>;
        using Hash = std::array<uint32_t, 4>;

        struct Sample
        {
            double Value{ 0.0 };
            // with respect to the position before the rotation of the octave
            Point Gradient{};
        };

        constexpr double k_PerlinScale = 0.984766;
        constexpr double k_SimplexScale = 76.881376;

        // Jarzynski and Olano, "Hash Functions for GPU Rendering"
        Hash Pcg4d(Hash v)
        {
            const auto mix = [&v]()
            {
                v[0] += v[1] * v[3];
                v[1] += v[2] * v[0];
                v[2] += v[0] * v[1];
                v[3] += v[1] * v[2];
            };

            for (uint32_t& lane : v)
            {
                lane = lane * 1664525u + 1013904223u;
            }

            mix();

            for (uint32_t& lane : v)
            {
                lane ^= lane >> 16;
            }

            mix();

            return v;
        }

        Hash HashOf(int64_t x, int64_t y, int64_t z, uint32_t seed)
        {
            return Pcg4d(
                { static_cast<uint32_t>(x), static_cast<uint32_t>(y), static_cast<uint32_t>(z), seed });
        }

        double SignedUnit(uint32_t hash)
        {
            return 2.0 * (static_cast<double>(hash) / 4294967295.0) - 1.0;
        }

        // Perlin's 12 directions to the edges of a cube. For pick p, the zero is in z, y or x for p / 4 = 0,
        // 1, 2, and the low bits of p are the signs of the two others.
        double DotEdge(uint32_t hash, const Point& offset)
        {
            const uint32_t pick = ((hash >> 16) * 12) >> 16;
            const double first = (pick & 1) == 0 ? 1.0 : -1.0;
            const double second = (pick & 2) == 0 ? 1.0 : -1.0;

            switch (pick / 4)
            {
            case 0:
                return first * offset[0] + second * offset[1];
            case 1:
                return first * offset[0] + second * offset[2];
            default:
                return first * offset[1] + second * offset[2];
            }
        }

        double Lerp(double a, double b, double t)
        {
            return a + (b - a) * t;
        }

        double Fade(double t)
        {
            return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
        }

        // Interpolates a value at each corner of the lattice cell.
        template<typename Corner>
        double Trilinear(const Point& position, const Corner& corner)
        {
            const Point cell{ std::floor(position[0]), std::floor(position[1]), std::floor(position[2]) };
            const Point u{ Fade(position[0] - cell[0]),
                           Fade(position[1] - cell[1]),
                           Fade(position[2] - cell[2]) };
            std::array<double, 2> planes{};

            for (int32_t z = 0; z < 2; ++z)
            {
                std::array<double, 2> rows{};

                for (int32_t y = 0; y < 2; ++y)
                {
                    rows[y] = Lerp(corner(cell, 0, y, z), corner(cell, 1, y, z), u[0]);
                }

                planes[z] = Lerp(rows[0], rows[1], u[1]);
            }

            return Lerp(planes[0], planes[1], u[2]);
        }

        double Perlin(const Point& position, uint32_t seed)
        {
            const auto corner = [&position, seed](const Point& cell, int32_t x, int32_t y, int32_t z)
            {
                const Point at{ cell[0] + x, cell[1] + y, cell[2] + z };
                const Hash hash = HashOf(static_cast<int64_t>(at[0]), static_cast<int64_t>(at[1]),
                                         static_cast<int64_t>(at[2]), seed);

                return DotEdge(hash[0], { position[0] - at[0], position[1] - at[1], position[2] - at[2] });
            };

            return k_PerlinScale * Trilinear(position, corner);
        }

        double ValueNoise(const Point& position, uint32_t seed)
        {
            const auto corner = [seed](const Point& cell, int32_t x, int32_t y, int32_t z)
            {
                return SignedUnit(HashOf(static_cast<int64_t>(cell[0]) + x, static_cast<int64_t>(cell[1]) + y,
                                         static_cast<int64_t>(cell[2]) + z, seed)[1]);
            };

            return Trilinear(position, corner);
        }

        // Every lattice point whose kernel reaches the position adds to the sum. The usual code finds the
        // simplex and adds its four corners; this one tries all the points around, so that it does not depend
        // on the corner order.
        double Simplex(const Point& position, uint32_t seed)
        {
            const double skew = (position[0] + position[1] + position[2]) / 3.0;
            const std::array<int64_t, 3> base
            {
                static_cast<int64_t>(std::floor(position[0] + skew)),
                static_cast<int64_t>(std::floor(position[1] + skew)),
                static_cast<int64_t>(std::floor(position[2] + skew)),
            };
            double sum = 0.0;

            for (int64_t i = base[0] - 1; i <= base[0] + 2; ++i)
            {
                for (int64_t j = base[1] - 1; j <= base[1] + 2; ++j)
                {
                    for (int64_t k = base[2] - 1; k <= base[2] + 2; ++k)
                    {
                        const double unskew = static_cast<double>(i + j + k) / 6.0;
                        const Point offset
                        {
                            position[0] - (static_cast<double>(i) - unskew),
                            position[1] - (static_cast<double>(j) - unskew),
                            position[2] - (static_cast<double>(k) - unskew),
                        };
                        const double falloff =
                            0.5 - (offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]);

                        if (falloff > 0.0)
                        {
                            sum += std::pow(falloff, 4.0) * DotEdge(HashOf(i, j, k, seed)[0], offset);
                        }
                    }
                }
            }

            return k_SimplexScale * sum;
        }

        // The rotation by the golden angle about (0.36, 0.48, 0.8), by Rodrigues' formula.
        Matrix OctaveRotation()
        {
            const double angle = std::numbers::pi * (3.0 - std::sqrt(5.0));
            const Point axis{ 0.36, 0.48, 0.8 };
            const double c = std::cos(angle);
            const double s = std::sin(angle);
            Matrix rotation{};

            for (size_t row = 0; row < 3; ++row)
            {
                for (size_t column = 0; column < 3; ++column)
                {
                    rotation[row][column] = axis[row] * axis[column] * (1.0 - c) + (row == column ? c : 0.0);
                }
            }

            rotation[0][1] -= axis[2] * s;
            rotation[0][2] += axis[1] * s;
            rotation[1][0] += axis[2] * s;
            rotation[1][2] -= axis[0] * s;
            rotation[2][0] -= axis[1] * s;
            rotation[2][1] += axis[0] * s;

            return rotation;
        }

        // The library has row vectors.
        Point Rotated(const Point& position, const Matrix& rotation, int32_t times)
        {
            Point result = position;

            for (int32_t turn = 0; turn < times; ++turn)
            {
                const Point before = result;

                for (size_t column = 0; column < 3; ++column)
                {
                    result[column] = before[0] * rotation[0][column] + before[1] * rotation[1][column] +
                                     before[2] * rotation[2][column];
                }
            }

            return result;
        }

        // One octave at a position that has the frequency and the warp of the rule already.
        Sample SampleOctave(const noise::OctaveParams& octaves, const Point& scaled, int32_t octave)
        {
            static const Matrix k_Rotation = OctaveRotation();
            const auto valueAt = [&octaves, octave](const Point& at)
            {
                return BasisValue(octaves.Basis,
                                  Rotated(at, k_Rotation, octaves.RotateOctaves ? octave + 1 : 0),
                                  octaves.Seed + static_cast<uint32_t>(octave));
            };
            constexpr double k_Step = 1.0e-3;
            Sample sample{ .Value = valueAt(scaled) };

            for (size_t axis = 0; axis < 3; ++axis)
            {
                const auto along = [&scaled, &valueAt, axis](double distance)
                {
                    Point moved = scaled;
                    moved[axis] += distance;

                    return valueAt(moved);
                };
                // fourth order
                sample.Gradient[axis] = (8.0 * (along(k_Step) - along(-k_Step)) -
                                         (along(2.0 * k_Step) - along(-2.0 * k_Step))) / (12.0 * k_Step);
            }

            return sample;
        }

        Point AtFrequency(const noise::OctaveParams& octaves,
                          const Point& position,
                          int32_t octave,
                          const Point& offset)
        {
            const double frequency = octaves.Frequency * std::pow(octaves.Lacunarity, octave);

            return { position[0] * frequency + offset[0], position[1] * frequency + offset[1],
                     position[2] * frequency + offset[2] };
        }

        void AddTo(Point& sum, const Point& term, double weight)
        {
            for (size_t axis = 0; axis < 3; ++axis)
            {
                sum[axis] += term[axis] * weight;
            }
        }

        // sum of gain^i * shape(n_i), divided by the sum of gain^i
        template<typename Shape>
        double PlainFractal(const noise::OctaveParams& octaves,
                            double gain,
                            const Point& position,
                            const Shape& shape)
        {
            double sum = 0.0;
            double range = 0.0;

            for (int32_t octave = 0; octave < octaves.OctaveCount; ++octave)
            {
                const double weight = std::pow(gain, octave);
                sum += weight *
                       shape(SampleOctave(octaves, AtFrequency(octaves, position, octave, {}), octave).Value);
                range += weight;
            }

            return sum / range;
        }

        double Distance(noise::CellularMetric metric, double exponent, const Point& offset)
        {
            const double x = std::abs(offset[0]);
            const double y = std::abs(offset[1]);
            const double z = std::abs(offset[2]);

            switch (metric)
            {
            case noise::CellularMetric::EuclideanSquared:
                return x * x + y * y + z * z;
            case noise::CellularMetric::Manhattan:
                return x + y + z;
            case noise::CellularMetric::Chebyshev:
                return std::max({ x, y, z });
            case noise::CellularMetric::Minkowski:
                return std::pow(std::pow(x, exponent) + std::pow(y, exponent) + std::pow(z, exponent),
                                1.0 / exponent);
            default:
                return std::sqrt(x * x + y * y + z * z);
            }
        }

        double SmoothStep(double low, double high, double x)
        {
            const double t = std::clamp((x - low) / (high - low), 0.0, 1.0);

            return t * t * (3.0 - 2.0 * t);
        }
    }

    double BasisValue(noise::Basis basis, const Point& position, uint32_t seed)
    {
        switch (basis)
        {
        case noise::Basis::Perlin:
            return Perlin(position, seed);
        case noise::Basis::Simplex:
            return Simplex(position, seed);
        default:
            return ValueNoise(position, seed);
        }
    }

    double Fbm(const noise::FbmParams& params, const Point& position)
    {
        const auto shape = [](double n)
        {
            return n;
        };

        return PlainFractal(params.Octaves, params.Gain, position, shape);
    }

    double Billow(const noise::BillowParams& params, const Point& position)
    {
        const auto shape = [](double n)
        {
            return 2.0 * std::abs(n) - 1.0;
        };

        return PlainFractal(params.Octaves, params.Gain, position, shape);
    }

    // Musgrave: signal_i = (offset - |n_i|)^2 * weight_i, weight_(i+1) = saturate(signal_i * gain)
    double RidgedMulti(const noise::RidgedMultiParams& params, const Point& position)
    {
        const double largest = std::max<double>(std::abs(params.Offset), std::abs(params.Offset - 1.0));
        double sum = 0.0;
        double range = 0.0;
        double weight = 1.0;

        for (int32_t octave = 0; octave < params.Octaves.OctaveCount; ++octave)
        {
            const double n =
                SampleOctave(params.Octaves, AtFrequency(params.Octaves, position, octave, {}), octave).Value;
            const double spectral = std::pow(params.Octaves.Lacunarity, -params.SpectralExponent * octave);
            const double signal = std::pow(params.Offset - std::abs(n), 2.0) * weight;
            sum += signal * spectral;
            range += largest * largest * spectral;
            weight = std::clamp(signal * params.Gain, 0.0, 1.0);
        }

        return 2.0 * sum / range - 1.0;
    }

    // de Carpentier: octave i samples at (p + warp * dsum) * f_i, with dsum += amp * gradient * -n
    double Swiss(const noise::SwissParams& params, const Point& position)
    {
        const double lacunarity = params.Octaves.Lacunarity;
        double sum = 0.0;
        double range = 0.0;
        double amplitude = 1.0;
        Point warp{};
        Point offset{};

        for (int32_t octave = 0; octave < params.Octaves.OctaveCount; ++octave)
        {
            const Sample sample =
                SampleOctave(params.Octaves, AtFrequency(params.Octaves, position, octave, offset), octave);
            sum += amplitude * (1.0 - std::abs(sample.Value));
            range += std::pow(params.Gain, octave);
            const double falloff = params.WarpFalloff ? std::pow(lacunarity, -octave) : 1.0;
            AddTo(warp, sample.Gradient, -sample.Value * amplitude * falloff);

            Point next{};

            if (params.CompoundingWarp)
            {
                AddTo(next, offset, lacunarity);
                AddTo(next, warp, params.WarpStrength);
            }
            else
            {
                AddTo(next, warp, params.WarpStrength * std::pow(lacunarity, octave + 1));
            }

            offset = next;

            // Quilez's polynomial smooth minimum of the sum and 1, with k = 0.25
            const double h = std::max(0.25 - std::abs(sum - 1.0), 0.0) / 0.25;
            const double smooth = std::min(sum, 1.0) - h * h * 0.25 * 0.25;
            amplitude *= params.Gain * (params.SmoothClamp ? smooth : std::clamp(sum, 0.0, 1.0));
        }

        return 2.0 * sum / range - 1.0;
    }

    double Jordan(const noise::JordanParams& params, const Point& position)
    {
        double sum = 0.0;
        double range = 0.0;
        double envelope = params.FirstGain;
        double amplitude = 1.0;
        Point warp{};
        Point damp{};

        for (int32_t octave = 0; octave < params.Octaves.OctaveCount; ++octave)
        {
            const Sample sample =
                SampleOctave(params.Octaves, AtFrequency(params.Octaves, position, octave, warp), octave);
            const bool isFirst = octave == 0;
            sum += amplitude * sample.Value * sample.Value;
            // The undamped amplitudes. In de Carpentier's loop, the second and the third octave have the same
            // one.
            range += isFirst ? 1.0 : params.FirstGain * std::pow(params.Gain, std::max(octave - 1, 1));
            AddTo(warp, sample.Gradient, sample.Value * (isFirst ? params.FirstWarp : params.Warp));
            AddTo(damp, sample.Gradient, sample.Value * (isFirst ? params.FirstDamp : params.Damp));

            if (isFirst)
            {
                amplitude = params.FirstGain * params.Gain;
                continue;
            }

            envelope *= params.Gain;
            const double damping = damp[0] * damp[0] + damp[1] * damp[1] + damp[2] * damp[2];
            amplitude = envelope * (1.0 - params.DampScale / (1.0 + damping));
        }

        return 2.0 * sum / range - 1.0;
    }

    double Cellular(const noise::CellularParams& params, const Point& position)
    {
        struct Site
        {
            double Distance{ 0.0 };
            uint32_t Id{ 0 };
        };

        const Point scaled{ position[0] * params.Frequency,
                            position[1] * params.Frequency,
                            position[2] * params.Frequency };
        std::vector<Site> sites;

        for (int32_t neighbor = 0; neighbor < 27; ++neighbor)
        {
            const int64_t x = static_cast<int64_t>(std::floor(scaled[0])) + neighbor % 3 - 1;
            const int64_t y = static_cast<int64_t>(std::floor(scaled[1])) + neighbor / 3 % 3 - 1;
            const int64_t z = static_cast<int64_t>(std::floor(scaled[2])) + neighbor / 9 - 1;
            const double draw = (HashOf(x, y, z, params.Seed ^ 0x68E31DA4u)[0] >> 8) / 16777216.0;
            const int32_t count = std::clamp(static_cast<int32_t>(std::floor(params.Density + draw)), 1, 4);

            for (int32_t site = 0; site < count; ++site)
            {
                const Hash hash = HashOf(x, y, z, params.Seed + static_cast<uint32_t>(site + 1) * 0x9E3779B9u);
                const auto place = [&hash, &params](int64_t cell, size_t axis)
                {
                    return static_cast<double>(cell) + 0.5 +
                           params.Jitter * ((hash[axis] >> 8) / 16777216.0 - 0.5);
                };
                const Point offset{ place(x, 0) - scaled[0], place(y, 1) - scaled[1], place(z, 2) - scaled[2] };
                sites.push_back({ Distance(params.Metric, params.MinkowskiExponent, offset), hash[3] });
            }
        }

        std::ranges::partial_sort(sites, sites.begin() + 2, {}, &Site::Distance);
        const double scale = std::cbrt(static_cast<double>(params.Density));
        const double nearest = sites[0].Distance * scale;
        const double second = sites[1].Distance * scale;

        switch (params.Output)
        {
        case noise::CellularOutput::F2:
            return second;
        case noise::CellularOutput::F2MinusF1:
            return second - nearest;
        case noise::CellularOutput::F1PlusF2:
            return 0.5 * (nearest + second);
        case noise::CellularOutput::F1TimesF2:
            return nearest * second;
        case noise::CellularOutput::CellValue:
            return SignedUnit(sites[0].Id);
        default:
            return nearest;
        }
    }

    double Select(const noise::SelectParams& params, double inside, double outside, double control)
    {
        const double halfWidth = std::max<double>(params.Falloff, 1.0e-6);
        const double above = SmoothStep(params.Lower - halfWidth, params.Lower + halfWidth, control);
        const double below = 1.0 - SmoothStep(params.Upper - halfWidth, params.Upper + halfWidth, control);

        return Lerp(outside, inside, above * below);
    }

    // Catmull-Rom, as a cubic Hermite with tangents of half the difference of the neighbors.
    double Curve(std::span<const noise::ControlPoint> points, double source)
    {
        size_t segment = 0;

        while (segment + 2 < points.size() && source >= points[segment + 1].Input)
        {
            ++segment;
        }

        const noise::ControlPoint& from = points[segment];
        const noise::ControlPoint& to = points[segment + 1];
        const double before = points[segment == 0 ? 0 : segment - 1].Output;
        const double after = points[std::min(segment + 2, points.size() - 1)].Output;
        const double t = (source - from.Input) / (static_cast<double>(to.Input) - from.Input);
        const double startSlope = 0.5 * (to.Output - before);
        const double endSlope = 0.5 * (after - from.Output);
        const double t2 = t * t;
        const double t3 = t2 * t;

        return (2.0 * t3 - 3.0 * t2 + 1.0) * from.Output + (t3 - 2.0 * t2 + t) * startSlope +
               (3.0 * t2 - 2.0 * t3) * to.Output + (t3 - t2) * endSlope;
    }

    double Terrace(std::span<const float> levels, bool invert, double source)
    {
        size_t segment = 0;

        while (segment + 2 < levels.size() && source >= levels[segment + 1])
        {
            ++segment;
        }

        const double low = levels[segment];
        const double high = levels[segment + 1];
        const double t = std::clamp((source - low) / (high - low), 0.0, 1.0);

        return invert ? high - (high - low) * (1.0 - t) * (1.0 - t) : low + (high - low) * t * t;
    }
}
