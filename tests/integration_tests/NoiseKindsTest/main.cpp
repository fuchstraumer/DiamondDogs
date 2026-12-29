#include "Compile.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "DeviceStage.hpp"
#include "Executor.hpp"
#include "GpuBatch.hpp"
#include "GpuGraphBinder.hpp"
#include "GraphDocument.hpp"
#include "HeadlessBoot.hpp"
#include "KindRegistry.hpp"
#include "LiveGraph.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "NoiseKinds.hpp"
#include "NoiseReference.hpp"
#include "RecipeTable.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "async/Scheduler.hpp"
#include "reflect/ValueAccess.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#include <crtdbg.h>
#include <cstdlib>
#endif

// Every kind of modules/NoiseGraph on a real device, headless. One graph document has all nodes. The source
// nodes are compared with NoiseReference at every texel, and each value node with the same function of the
// images that it read.
// --gallery=<folder> also runs each source node with its defaults, and a small terrain, at 512 x 512. It
// writes each image as raw floats, with the size and the name in the file name.

namespace
{
    using graphdoc::NodeId;

    constexpr uint64_t k_TimeoutNs = 20'000'000'000ull;
    constexpr std::chrono::duration<double> k_DeltaTime{ 1.0 / 60.0 };

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = NOISE_KINDS_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // Not a multiple of the 8 x 8 groups, and with positions on both sides of 0. The spacing of 1 / 16 is
    // exact.
    constexpr noise::GridArea k_Grid
    {
        .Width = 100,
        .Height = 61,
        .OriginX = -2.5f,
        .OriginY = -1.75f,
        .Extent = 6.25f,
    };

    using Image = std::vector<float>;
    // The value that a texel must have.
    using Expected = std::function<double(size_t texel)>;

    struct Check
    {
        std::string Name;
        NodeId Node;
        Expected At;
        // The largest error that float arithmetic explains, with a margin.
        double Tolerance{ 0.0 };
    };

    int32_t Fail(std::string_view message)
    {
        std::cerr << message << "\n";

        return 1;
    }

    // One graph in cc, on the GPU.
    class NoiseSession
    {
    public:
        NoiseSession(ResourceContext& resources, cc::GpuBatch& batch, const cc::KindRegistry& registry) :
            resources{ &resources },
            batch{ &batch },
            executor{ scheduler, registry, recipes, cc::GpuSeam{ .Batch = &batch, .Owner = &batch } },
            binder{ batch, registry },
            live{ std::in_place, executor, recipes, &binder }
        {
        }

        ~NoiseSession()
        {
            live.reset();
            executor.Shutdown();

            while (!executor.Idle())
            {
                Tick();
                std::this_thread::yield();
            }

            scheduler.Tick();
        }

        NoiseSession(const NoiseSession&) = delete;
        NoiseSession& operator=(const NoiseSession&) = delete;

        // Runs the document until every node shows its result or has failed.
        bool Run(const graphdoc::GraphDocument& document)
        {
            const std::vector<cc::Diagnostic> refused = live->Update(document, cc::Transience::Committed);

            for (const cc::Diagnostic& problem : refused)
            {
                std::cerr << problem.Message << "\n";
            }

            const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

            while (refused.empty() && std::chrono::steady_clock::now() < deadline)
            {
                Tick();

                // Idle() is not enough: a run that waits for GPU memory has not started
                const auto hasEnded = [this](const graphdoc::DocumentNode& node)
                {
                    const cc::TargetState state = live->RootOf(node.Id)->View().State;

                    return state == cc::TargetState::Succeeded || state == cc::TargetState::Failed;
                };

                if (std::ranges::all_of(document.Nodes(), hasEnded))
                {
                    return true;
                }

                std::this_thread::yield();
            }

            return false;
        }

        // The text of a failure, or nothing.
        std::string FailureOf(NodeId node) const
        {
            const cc::RootView view = live->RootOf(node)->View();

            if (view.Error.Code == cc::ContentErrorCode::Invalid)
            {
                return {};
            }

            const std::span<const cc::Diagnostic> problems = executor.FailureDiagnostics(view.Error.Failure);

            return problems.empty() ? std::string{ "a failure with no text" } : problems.front().Message;
        }

        Image ImageOf(NodeId node)
        {
            const cc::RootView view = live->RootOf(node)->View();

            if (view.Outputs.empty())
            {
                return {};
            }

            const cc::GpuArtifactFacts facts = batch->FactsOf(executor.Artifacts().Get(view.Outputs[0]).Gpu);
            const size_t bytes = size_t{ facts.Shape.Width } * facts.Shape.Height * sizeof(float);
            BufferCreateInfo readbackInfo{};
            readbackInfo.Domain = ResourceDomain::GPUToCPU;
            readbackInfo.Usage = BufferUsageBits::TransferDestination;
            readbackInfo.Size = bytes;
            rhi::ResourceFuture<GraphicsResource> readbackReply = resources->CreateBuffer(readbackInfo, {});

            if (resources->Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                return {};
            }

            const GraphicsResource readback = readbackReply.Get();
            const rhi::TransferWait afterGraph{ facts.Ready.Semaphore, facts.Ready.Value };
            const std::span<const rhi::TransferWait> waits{ &afterGraph, facts.Ready.Submitted ? 1u : 0u };
            const rhi::ImageUsageTransition usage{ .Before = ImageUsageBits::ComputeShaderUAV,
                                                   .After = ImageUsageBits::ComputeShaderUAV };
            rhi::OperationFuture copyReply = resources->CopyImageToBuffer(facts.Image, usage, readback, waits);
            rhi::ResourceFuture<void*> mapReply = resources->MapBuffer(readback, bytes, 0u);
            Image samples;

            if (resources->Wait(copyReply, k_TimeoutNs) == rhi::FutureState::Complete &&
                resources->Wait(mapReply, k_TimeoutNs) == rhi::FutureState::Complete)
            {
                samples.resize(bytes / sizeof(float));
                std::memcpy(samples.data(), mapReply.Get(), bytes);
            }

            rhi::OperationFuture unmapReply = resources->UnmapBuffer(readback, bytes, 0u);
            [[maybe_unused]] const rhi::FutureState unmapped = resources->Wait(unmapReply, k_TimeoutNs);
            [[maybe_unused]] const rhi::OperationFuture destroyed = resources->DestroyResource(readback);

            return samples;
        }

    private:
        void Tick()
        {
            scheduler.Tick();
            batch->Tick(k_DeltaTime);
            std::vector<ConsumerTimelineValue> pending;
            batch->AppendPendingValues(pending);
            resources->Tick(pending);
        }

        ResourceContext* resources{ nullptr };
        cc::GpuBatch* batch{ nullptr };
        foundation::Scheduler scheduler;
        cc::RecipeTable recipes;
        cc::Executor executor;
        graphdoc::GpuGraphBinder binder;
        std::optional<graphdoc::LiveGraph> live;
    };

    noiseref::Point PositionOf(size_t texel)
    {
        const double spacing = static_cast<double>(k_Grid.Extent) / k_Grid.Width;
        const double x = static_cast<double>(texel % k_Grid.Width) + 0.5;
        const double y = static_cast<double>(texel / k_Grid.Width) + 0.5;

        return { k_Grid.OriginX + x * spacing, k_Grid.OriginY + y * spacing, 0.0 };
    }

    // Builds the document and the list of checks together.
    class GraphOfAllNodes
    {
    public:
        explicit GraphOfAllNodes(const cc::KindRegistry& registry) : Document{ registry }
        {
            addSources();
            addValueNodes();
        }

        graphdoc::GraphDocument Document;
        std::vector<Check> Checks;
        // filled after the run
        std::map<NodeId, Image> Images;

    private:
        template<typename P>
        NodeId add(std::string_view kind, P params)
        {
            const NodeId node = Document.AddNode(kind, {}).value();

            if (Document.SetParams(node, cc::ParamsBox::Make(std::move(params))) !=
                graphdoc::EditResult::Success)
            {
                std::cerr << "SetParams refused " << kind << "\n";
            }

            return node;
        }

        void connect(NodeId from, NodeId to, std::string_view slot)
        {
            const graphdoc::EditResult result = Document.Connect({ from, "Field", to, slot });

            if (result != graphdoc::EditResult::Success)
            {
                std::cerr << "Connect: " << slot << ": " << graphdoc::ToString(result) << "\n";
            }
        }

        template<typename P, typename Reference>
        NodeId addSource(
            std::string name, std::string_view kind, P params, double tolerance, Reference reference)
        {
            params.Grid = k_Grid;
            const NodeId node = add(kind, params);
            const auto expected = [params, reference](size_t texel)
            {
                return reference(params, PositionOf(texel));
            };
            Checks.push_back(Check{ std::move(name), node, expected, tolerance });

            return node;
        }

        // Compute gets the values that the node read, in the order of the slots.
        template<typename P, typename Compute>
        void addValue(std::string_view kind, P params, std::vector<std::pair<std::string_view, NodeId>> inputs,
                      double tolerance, Compute compute)
        {
            const NodeId node = add(kind, params);

            for (const auto& [slot, from] : inputs)
            {
                connect(from, node, slot);
            }

            const auto expected = [this, inputs, compute](size_t texel)
            {
                std::vector<double> values;

                for (const auto& [slot, from] : inputs)
                {
                    values.push_back(Images.at(from)[texel]);
                }

                return compute(values);
            };
            Checks.push_back(
                Check{ std::string{ kind.substr(kind.find('.') + 1) }, node, expected, tolerance });
        }

        void addSources()
        {
            constexpr noise::Basis k_Bases[]{ noise::Basis::Perlin,
                                              noise::Basis::Simplex,
                                              noise::Basis::Value };
            constexpr std::string_view k_BasisNames[]{ "Perlin", "Simplex", "Value" };

            for (size_t index = 0; index < std::size(k_Bases); ++index)
            {
                const std::string_view name = k_BasisNames[index];
                const noise::OctaveParams single{ .Basis = k_Bases[index],
                                                  .OctaveCount = 1,
                                                  .Seed = 5,
                                                  .RotateOctaves = false };
                const noise::OctaveParams octaves{ .Basis = k_Bases[index],
                                                   .Frequency = 0.7f,
                                                   .Lacunarity = 1.9f,
                                                   .OctaveCount = 5,
                                                   .Seed = 11 };
                addSource(std::format("{}One", name),
                          "noise.Fbm",
                          noise::FbmParams{ .Octaves = single },
                          1.0e-5,
                          noiseref::Fbm);
                const NodeId fbm = addSource(std::format("{}Fbm", name),
                                             "noise.Fbm",
                                             noise::FbmParams{ .Octaves = octaves, .Gain = 0.6f },
                                             1.0e-5,
                                             noiseref::Fbm);
                addSource(std::format("{}Billow", name), "noise.Billow",
                          noise::BillowParams{ .Octaves = octaves, .Gain = 0.4f }, 1.0e-5, noiseref::Billow);
                addSource(std::format("{}Ridged", name),
                          "noise.RidgedMulti",
                          noise::RidgedMultiParams{ .Octaves = octaves,
                                                    .Offset = 0.9f,
                                                    .Gain = 1.7f,
                                                    .SpectralExponent = 0.8f },
                          1.0e-5,
                          noiseref::RidgedMulti);
                addSource(std::format("{}Swiss", name),
                          "noise.Swiss",
                          noise::SwissParams{ .Octaves = octaves, .Gain = 0.55f, .WarpStrength = 0.12f },
                          1.0e-4,
                          noiseref::Swiss);
                addSource(std::format("{}Jordan", name),
                          "noise.Jordan",
                          noise::JordanParams{ .Octaves = octaves },
                          1.0e-4,
                          noiseref::Jordan);

                if (index == 0)
                {
                    first = fbm;
                }
                else if (index == 1)
                {
                    second = fbm;
                }
                else
                {
                    third = fbm;
                }
            }

            const noise::OctaveParams octaves{ .Basis = noise::Basis::Perlin, .OctaveCount = 6, .Seed = 3 };
            addSource(
                "SwissCompounding",
                "noise.Swiss",
                noise::SwissParams{ .Octaves = octaves, .WarpStrength = 0.02f, .CompoundingWarp = true },
                1.0e-4,
                noiseref::Swiss);
            addSource("SwissSmooth",
                      "noise.Swiss",
                      noise::SwissParams{ .Octaves = octaves, .WarpFalloff = true, .SmoothClamp = true },
                      1.0e-4,
                      noiseref::Swiss);
            addSource("JordanUneven",
                      "noise.Jordan",
                      noise::JordanParams{ .Octaves = octaves,
                                           .FirstGain = 0.7f,
                                           .Gain = 0.45f,
                                           .FirstWarp = 0.3f,
                                           .Warp = 0.2f,
                                           .FirstDamp = 0.9f,
                                           .Damp = 0.6f,
                                           .DampScale = 0.75f },
                      1.0e-4,
                      noiseref::Jordan);

            for (int32_t metric = 1; metric <= 5; ++metric)
            {
                addSource(std::format("CellularMetric{}", metric),
                          "noise.Cellular",
                          noise::CellularParams{ .Frequency = 1.5f,
                                                 .Metric = static_cast<noise::CellularMetric>(metric),
                                                 .MinkowskiExponent = 0.5f,
                                                 .Seed = 9 },
                          1.0e-5,
                          noiseref::Cellular);
            }

            for (int32_t output = 2; output <= 6; ++output)
            {
                addSource(std::format("CellularOutput{}", output),
                          "noise.Cellular",
                          noise::CellularParams{ .Frequency = 2.0f,
                                                 .Jitter = 0.8f,
                                                 .Density = 2.3f,
                                                 .Output = static_cast<noise::CellularOutput>(output),
                                                 .Seed = 4 },
                          1.0e-5,
                          noiseref::Cellular);
            }

            const auto constant = [](const noise::ConstantParams& params, const noiseref::Point&)
            {
                return static_cast<double>(params.Value);
            };
            addSource("Constant", "noise.Constant", noise::ConstantParams{ .Value = 0.375f }, 0.0, constant);
        }

        void addValueNodes()
        {
            using Values = const std::vector<double>&;
            const noise::NoParams none;
            const std::vector<std::pair<std::string_view, NodeId>> source{ { "Source", first } };
            const std::vector<std::pair<std::string_view, NodeId>> pair{ { "Left", first },
                                                                         { "Right", second } };

            addValue("noise.ScaleBias", noise::ScaleBiasParams{ .Scale = -1.75f, .Bias = 0.3f }, source, 1.0e-6,
                     [](Values v) { return v[0] * -1.75f + 0.3f; });
            addValue("noise.Abs", none, source, 0.0, [](Values v) { return std::abs(v[0]); });
            addValue("noise.Invert", none, source, 0.0, [](Values v) { return -v[0]; });
            addValue("noise.Clamp", noise::ClampParams{ .Lower = -0.125f, .Upper = 0.25f }, source, 0.0,
                     [](Values v) { return std::clamp(v[0], -0.125, 0.25); });
            addValue("noise.Exponent", noise::ExponentParams{ .Exponent = 2.5f }, source, 1.0e-5,
                     [](Values v) { return 2.0 * std::pow(std::max((v[0] + 1.0) / 2.0, 0.0), 2.5) - 1.0; });
            addValue("noise.Add", none, pair, 1.0e-6, [](Values v) { return v[0] + v[1]; });
            addValue("noise.Multiply", none, pair, 1.0e-6, [](Values v) { return v[0] * v[1]; });
            addValue("noise.Min", none, pair, 0.0, [](Values v) { return std::min(v[0], v[1]); });
            addValue("noise.Max", none, pair, 0.0, [](Values v) { return std::max(v[0], v[1]); });

            const NodeId exponent =
                add("noise.ScaleBias", noise::ScaleBiasParams{ .Scale = 0.5f, .Bias = 1.5f });
            connect(second, exponent, "Source");
            Checks.push_back(Check{ "PowerExponent",
                                    exponent,
                                    [this](size_t texel)
                                    {
                                        return Images.at(second)[texel] * 0.5 + 1.5;
                                    },
                                    1.0e-6 });
            addValue("noise.Power", none, { { "Base", first }, { "Exponent", exponent } }, 1.0e-5,
                     [](Values v) { return std::copysign(std::pow(std::abs(v[0]), v[1]), v[0]); });
            addValue("noise.Blend",
                     none,
                     { { "Left", first }, { "Right", second }, { "Control", third } },
                     1.0e-6,
                     [](Values v)
                     {
                         return v[0] + (v[1] - v[0]) * std::clamp(v[2], 0.0, 1.0);
                     });

            const noise::SelectParams select{ .Lower = -0.2f, .Upper = 0.15f, .Falloff = 0.1f };
            addValue("noise.Select",
                     select,
                     { { "Inside", first }, { "Outside", second }, { "Control", third } },
                     1.0e-5,
                     [select](Values v)
                     {
                         return noiseref::Select(select, v[0], v[1], v[2]);
                     });

            // The input leaves the points on both sides, so the end segments must continue.
            const noise::CurveParams curve{
                .Points = { { -0.3f, 0.5f },
                            { -0.1f, -0.4f },
                            { 0.0f, 0.2f },
                            { 0.12f, 0.9f },
                            { 0.2f, -0.7f } },
            };
            addValue("noise.Curve", curve, source, 1.0e-4,
                     [curve](Values v) { return noiseref::Curve(curve.Points, v[0]); });

            for (const bool invert : { false, true })
            {
                const noise::TerraceParams terrace{ .Levels = { -0.3f, -0.1f, 0.05f, 0.3f }, .Invert = invert };
                addValue("noise.Terrace",
                         terrace,
                         source,
                         1.0e-5,
                         [terrace](Values v)
                         {
                             return noiseref::Terrace(terrace.Levels, terrace.Invert, v[0]);
                         });
            }

            // the most points that a node takes
            noise::CurveParams full;
            full.Points.clear();

            for (size_t point = 0; point < noise::k_MaxControlPoints; ++point)
            {
                const float at = -0.44f + 0.08f * static_cast<float>(point);
                full.Points.push_back({ at, std::sin(9.0f * at) });
            }

            addValue("noise.Curve", full, source, 1.0e-4,
                     [full](Values v) { return noiseref::Curve(full.Points, v[0]); });
        }

        NodeId first;
        NodeId second;
        NodeId third;
    };

    struct LargestError
    {
        double Error{ 0.0 };
        size_t Texel{ 0 };
    };

    LargestError FindLargestError(const Check& check, const Image& image)
    {
        LargestError largest;

        for (size_t texel = 0; texel < image.size(); ++texel)
        {
            const double error = std::abs(image[texel] - check.At(texel));

            // also true for a NaN
            if (!(error <= largest.Error))
            {
                largest = LargestError{ .Error = error, .Texel = texel };
            }
        }

        return largest;
    }

    int32_t CompareImage(const Check& check, const Image& image, const LargestError& largest)
    {
        if (image.size() != size_t{ k_Grid.Width } * k_Grid.Height)
        {
            return Fail(std::format("{}: the image has {} samples", check.Name, image.size()));
        }

        const auto [low, high] = std::ranges::minmax(image);
        std::cout << std::format("{:18} error {:.1e} of {:.0e}, values {:7.3f} to {:7.3f}\n",
                                 check.Name,
                                 largest.Error,
                                 check.Tolerance,
                                 low,
                                 high);

        // A flat image would agree with a reference that is as wrong.
        if (low == high && check.Name != "Constant")
        {
            return Fail(std::format("{}: every sample is {}", check.Name, low));
        }

        if (!(largest.Error <= check.Tolerance))
        {
            return Fail(std::format("{}: texel {} is {}, and the reference is {}", check.Name, largest.Texel,
                                    image[largest.Texel], check.At(largest.Texel)));
        }

        return 0;
    }

    int32_t CheckAllNodes(NoiseSession& session, const cc::KindRegistry& registry)
    {
        GraphOfAllNodes graph{ registry };

        if (!session.Run(graph.Document))
        {
            return Fail("the graph of all nodes did not run");
        }

        int32_t failures = 0;

        for (const Check& check : graph.Checks)
        {
            const std::string problem = session.FailureOf(check.Node);

            if (!problem.empty())
            {
                return Fail(std::format("{} failed: {}", check.Name, problem));
            }

            graph.Images[check.Node] = session.ImageOf(check.Node);
        }

        // The reference is slow: it finds each gradient from 12 values, and each simplex value from 64
        // lattice points.
        std::vector<std::future<LargestError>> errors;

        for (const Check& check : graph.Checks)
        {
            const Image& image = graph.Images.at(check.Node);
            errors.push_back(
                std::async(std::launch::async, &FindLargestError, std::cref(check), std::cref(image)));
        }

        for (size_t index = 0; index < graph.Checks.size(); ++index)
        {
            const Check& check = graph.Checks[index];
            const Image& image = graph.Images.at(check.Node);
            failures += CompareImage(check, image, errors[index].get());
        }

        for (size_t kind = 1; kind <= registry.Count(); ++kind)
        {
            const auto isOfKind = [kind](const graphdoc::DocumentNode& node)
            {
                return node.Kind.Value == kind;
            };

            if (std::ranges::none_of(graph.Document.Nodes(), isOfKind))
            {
                failures += Fail(std::format("no check for {}",
                                             registry.Ops(cc::KindId{ static_cast<uint32_t>(kind) }).Name));
            }
        }

        return failures;
    }

    // Parameters that no single range can refuse. Each node must fail with a text that its author understands.
    // WithGridArea() must reach every kind whose parameters have a grid, and leave the others unchanged.
    int32_t CheckGridArea(const cc::KindRegistry& registry)
    {
        const cc::ParamsBox area = cc::ParamsBox::Make(noise::GridArea{ .Width = 64, .Height = 32, .Extent = 7.0f });
        int32_t failures = 0;
        int32_t sources = 0;

        for (uint32_t value = 1; value <= registry.Count(); ++value)
        {
            const cc::KindOps& ops = registry.Ops(cc::KindId{ value });
            const cc::ParamsBox params = noise::WithGridArea(ops.DecodeParams("{}", {}).Params, area);
            const auto grid = foundation::reflect::ResolvePath(params.Type(), params.Data(), "Grid");
            const bool isSource = ops.Slots.empty();
            sources += isSource ? 1 : 0;

            if (grid.has_value() != isSource)
            {
                failures += Fail(std::format("{}: only a source has a grid", ops.Name));
            }
            else if (isSource && static_cast<const noise::GridArea*>(grid->Address)->Extent != 7.0f)
            {
                failures += Fail(std::format("{} did not get the area of the graph", ops.Name));
            }
        }

        return sources > 0 ? failures : Fail("no source kind is registered");
    }

    int32_t CheckRefusals(NoiseSession& session, const cc::KindRegistry& registry)
    {
        graphdoc::GraphDocument document{ registry };
        const auto add = [&document](std::string_view kind, cc::ParamsBox params)
        {
            const NodeId node = document.AddNode(kind, {}).value();
            [[maybe_unused]] const graphdoc::EditResult result = document.SetParams(node, std::move(params));

            return node;
        };
        const noise::GridArea small{ .Width = 8, .Height = 8 };
        const NodeId source =
            add("noise.Constant", cc::ParamsBox::Make(noise::ConstantParams{ .Grid = small }));
        const NodeId other =
            add("noise.Constant", cc::ParamsBox::Make(noise::ConstantParams{ .Grid = k_Grid }));

        struct Refusal
        {
            NodeId Node;
            std::string_view Text;
        };

        const Refusal refusals[]{
            { add("noise.Constant", cc::ParamsBox::Make(noise::ConstantParams{ .Grid = { .Width = 0 } })),
              "is not a size" },
            { add("noise.Clamp", cc::ParamsBox::Make(noise::ClampParams{ .Lower = 1.0f, .Upper = 0.0f })),
              "is above Upper" },
            { add("noise.Select", cc::ParamsBox::Make(noise::SelectParams{ .Lower = 1.0f, .Upper = 0.0f })),
              "is above Upper" },
            { add("noise.Curve", cc::ParamsBox::Make(noise::CurveParams{ .Points = { { 0.0f, 0.0f } } })),
              "4 to 12 points" },
            { add("noise.Curve",
                  cc::ParamsBox::Make(noise::CurveParams{ .Points = std::vector<noise::ControlPoint>(13) })),
              "4 to 12 points" },
            { add("noise.Curve",
                  cc::ParamsBox::Make(noise::CurveParams{ .Points = std::vector<noise::ControlPoint>(4) })),
              "larger than the one before" },
            { add("noise.Terrace", cc::ParamsBox::Make(noise::TerraceParams{ .Levels = { 0.0f } })),
              "2 to 12 levels" },
            { add("noise.Terrace", cc::ParamsBox::Make(noise::TerraceParams{ .Levels = { 1.0f, 0.0f } })),
              "larger than the one before" },
            { add("noise.Add", cc::ParamsBox::Make(noise::NoParams{})), "the sizes must be equal" },
        };

        for (const Refusal& refusal : refusals)
        {
            for (const cc::Slot& slot : registry.Ops(document.Find(refusal.Node)->Kind).Slots)
            {
                const NodeId from = slot.Name == "Right" ? other : source;
                [[maybe_unused]] const graphdoc::EditResult result =
                    document.Connect({ from, "Field", refusal.Node, slot.Name });
            }
        }

        if (!session.Run(document))
        {
            return Fail("the graph of refusals did not run");
        }

        int32_t failures = 0;

        for (const Refusal& refusal : refusals)
        {
            const std::string text = session.FailureOf(refusal.Node);

            if (text.find(refusal.Text) == std::string::npos)
            {
                failures += Fail(std::format("a refusal says \"{}\" and not \"{}\"", text, refusal.Text));
            }
        }

        std::cout << std::format("{} bad parameters were refused, for example: {}\n", std::size(refusals),
                                 session.FailureOf(refusals[1].Node));

        return failures;
    }

    int32_t WriteGallery(NoiseSession& session,
                         const cc::KindRegistry& registry,
                         const std::filesystem::path& folder)
    {
        graphdoc::GraphDocument document{ registry };
        std::vector<std::pair<std::string, NodeId>> shown;
        const auto add = [&document](std::string_view kind)
        {
            return document.AddNode(kind, {}).value();
        };
        const auto addWith = [&document, &add]<typename P>(std::string_view kind, P params)
        {
            const NodeId node = add(kind);
            [[maybe_unused]] const graphdoc::EditResult result =
                document.SetParams(node, cc::ParamsBox::Make(std::move(params)));

            return node;
        };
        const auto connect = [&document](NodeId from, NodeId to, std::string_view slot)
        {
            [[maybe_unused]] const graphdoc::EditResult result = document.Connect({ from, "Field", to, slot });
        };

        for (const std::string_view name : { "Fbm", "Billow", "RidgedMulti", "Swiss", "Jordan", "Cellular" })
        {
            shown.emplace_back(name, add(std::format("noise.{}", name)));
        }

        // mountains where the mask is high, plains elsewhere, and terraces on all of it
        const NodeId mountains = add("noise.Swiss");
        const NodeId hills =
            addWith("noise.Fbm",
                    noise::FbmParams{ .Octaves = { .Basis = noise::Basis::Perlin, .Seed = 21 } });
        const NodeId plains =
            addWith("noise.ScaleBias", noise::ScaleBiasParams{ .Scale = 0.3f, .Bias = -0.6f });
        const NodeId mask =
            addWith("noise.Fbm",
                    noise::FbmParams{ .Octaves = { .Frequency = 0.5f, .OctaveCount = 3, .Seed = 8 } });
        const NodeId land =
            addWith("noise.Select", noise::SelectParams{ .Lower = 0.0f, .Upper = 2.0f, .Falloff = 0.25f });
        const NodeId terraced =
            addWith("noise.Terrace",
                    noise::TerraceParams{ .Levels = { -1.0f, -0.6f, -0.2f, 0.2f, 0.6f, 1.0f } });
        connect(hills, plains, "Source");
        connect(mountains, land, "Inside");
        connect(plains, land, "Outside");
        connect(mask, land, "Control");
        connect(land, terraced, "Source");
        shown.emplace_back("Mask", mask);
        shown.emplace_back("Select", land);
        shown.emplace_back("Terrace", terraced);

        if (!session.Run(document))
        {
            return Fail("the gallery did not run");
        }

        const noise::GridArea grid;

        for (const auto& [name, node] : shown)
        {
            const Image image = session.ImageOf(node);
            std::ofstream file{ folder / std::format("{}x{}_{}.f32", grid.Width, grid.Height, name),
                                std::ios::binary };
            file.write(reinterpret_cast<const char*>(image.data()),
                       static_cast<std::streamsize>(image.size() * sizeof(float)));
        }

        return 0;
    }

    int32_t RunTest(HeadlessBoot& boot, const std::filesystem::path& gallery)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();
        loom::CollectingSink loomSink;
        const loom::CompileInputs compileInputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
        };
        cc::GpuBatch batch{ resources, device, compileInputs, loomSink };
        cc::KindRegistry registry;

        for (const cc::Diagnostic& problem : noise::RegisterNoiseKinds(batch, registry))
        {
            return Fail(problem.Message);
        }

        registry.Freeze();
        int32_t failures = 0;

        {
            NoiseSession session{ resources, batch, registry };
            failures += CheckAllNodes(session, registry);
        }

        {
            NoiseSession session{ resources, batch, registry };
            failures += CheckRefusals(session, registry);
            failures += CheckGridArea(registry);
        }

        if (!gallery.empty())
        {
            NoiseSession session{ resources, batch, registry };
            failures += WriteGallery(session, registry, gallery);
        }

        if (loomSink.ErrorCount() > 0)
        {
            for (const loom::Diagnostic& diagnostic : loomSink.Diagnostics())
            {
                std::cerr << std::format("Loom {}: {}\n",
                                         loom::ToString(diagnostic.Code),
                                         loom::SummaryOf(diagnostic.Code));
            }

            ++failures;
        }

        return failures;
    }
}

int main(int argc, char* argv[])
{
#if defined(_MSC_VER)
    // a Debug assert prints to stderr and aborts: a dialog would block an unattended run
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_error_mode(_OUT_TO_STDERR);
#endif

    constexpr std::string_view k_GalleryArgument{ "--gallery=" };
    std::filesystem::path gallery;
    std::vector<char*> bootArguments;

    for (int index = 0; index < argc; ++index)
    {
        const std::string_view argument{ argv[index] };

        if (argument.starts_with(k_GalleryArgument))
        {
            gallery = argument.substr(k_GalleryArgument.size());
            std::filesystem::create_directories(gallery);
        }
        else
        {
            bootArguments.push_back(argv[index]);
        }
    }

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "NoiseKindsTest",
    };
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, bootArguments, k_Bundles, bootstrap::ShaderObjectNeeds(), config))
    {
        return 1;
    }

    const int32_t failures = RunTest(boot, gallery);

    if (failures != 0)
    {
        std::cerr << std::format("NoiseKindsTest: {} failure(s)\n", failures);

        return 1;
    }

    std::cout << "NoiseKindsTest: every noise node matches the reference\n";

    return 0;
}
