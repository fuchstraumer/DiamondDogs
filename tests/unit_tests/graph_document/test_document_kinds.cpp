#include "test_document_kinds.hpp"
#include "async/Yield.hpp"
#include <gtest/gtest.h>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

namespace doctest
{
    namespace
    {
        constexpr int32_t k_MaxTicks = 12;

        cc::Artifact MakeNumber(int32_t value)
        {
            cc::Artifact artifact;
            artifact.Kind = cc::ArtifactKind::CpuBytes;
            artifact.Bytes.resize(sizeof(value));
            std::memcpy(artifact.Bytes.data(), &value, sizeof(value));

            return artifact;
        }

        constexpr int32_t Wrapped(int64_t value) noexcept
        {
            return static_cast<int32_t>(((value % k_Modulus) + k_Modulus) % k_Modulus);
        }

        int32_t TicksOf(int32_t result) noexcept
        {
            return result % k_MaxTicks;
        }

        foundation::Task<cc::KindResult> Finish(int32_t result, cc::Context& context)
        {
            for (int32_t tick = 0; tick < TicksOf(result); ++tick)
            {
                co_await foundation::Yield();
            }

            context.SetOutput(0, MakeNumber(result));

            co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
        }
    }

    int32_t NumberOf(const NumberParams& params) noexcept
    {
        return Wrapped(params.Value);
    }

    int32_t Scaled(const ScaleParams& params, int32_t source) noexcept
    {
        return Wrapped(int64_t{ params.Factor } * source + params.Bias);
    }

    int32_t Mixed(int32_t left, int32_t right) noexcept
    {
        return Wrapped(int64_t{ left } * 3 + int64_t{ right } * 5);
    }

    int32_t Extended(int32_t base, const int32_t* extra) noexcept
    {
        const int64_t ofBase = int64_t{ base } * 7;

        return extra == nullptr ? Wrapped(ofBase) : Wrapped(ofBase + int64_t{ *extra } * 11 + 1);
    }

    int32_t HighOf(int32_t source) noexcept
    {
        return source / 100;
    }

    int32_t LowOf(int32_t source) noexcept
    {
        return source % 100;
    }

    bool IsRefused(int32_t source) noexcept
    {
        return source % 5 == 0;
    }

    int32_t ReadNumber(const cc::Artifact& artifact)
    {
        const std::span<const std::byte> bytes = artifact.ReadBytes();
        int32_t value = -1;
        EXPECT_EQ(bytes.size(), sizeof(value));
        std::memcpy(&value, bytes.data(), sizeof(value));

        return value;
    }

    foundation::Task<cc::KindResult> NumberKind::Run(const Params& params, cc::Inputs, cc::Context& context)
    {
        return Finish(NumberOf(params), context);
    }

    foundation::Task<cc::KindResult> ScaleKind::Run(const Params& params, cc::Inputs inputs, cc::Context& context)
    {
        const int32_t result = Scaled(params, ReadNumber(inputs.Get(0)));

        for (int32_t tick = 0; tick < TicksOf(result); ++tick)
        {
            if (context.StopRequested())
            {
                co_return cc::KindResult{ .Status = cc::KindStatus::Stopped };
            }

            co_await foundation::Yield();
        }

        context.SetOutput(0, MakeNumber(result));

        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }

    foundation::Task<cc::KindResult> MixKind::Run(const Params&, cc::Inputs inputs, cc::Context& context)
    {
        return Finish(Mixed(ReadNumber(inputs.Get(0)), ReadNumber(inputs.Get(1))), context);
    }

    foundation::Task<cc::KindResult> ExtendKind::Run(const Params&, cc::Inputs inputs, cc::Context& context)
    {
        const int32_t base = ReadNumber(inputs.Get(0));

        if (!inputs.Has(1))
        {
            return Finish(Extended(base, nullptr), context);
        }

        const int32_t extra = ReadNumber(inputs.Get(1));

        return Finish(Extended(base, &extra), context);
    }

    foundation::Task<cc::KindResult> SplitKind::Run(const Params&, cc::Inputs inputs, cc::Context& context)
    {
        const int32_t source = ReadNumber(inputs.Get(0));
        context.SetOutput(1, MakeNumber(LowOf(source)));

        return Finish(HighOf(source), context);
    }

    foundation::Task<cc::KindResult> CheckKind::Run(const Params&, cc::Inputs inputs, cc::Context& context)
    {
        const int32_t source = ReadNumber(inputs.Get(0));
        co_await foundation::Yield();

        if (IsRefused(source))
        {
            co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
        }

        context.SetOutput(0, MakeNumber(source));

        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }

    foundation::Task<cc::KindResult> PickyKind::Run(const Params&, cc::Inputs, cc::Context& context)
    {
        return Finish(0, context);
    }

    void RegisterDocumentKinds(cc::KindRegistry& registry)
    {
        EXPECT_TRUE(registry.Register<NumberKind>().has_value());
        EXPECT_TRUE(registry.Register<ScaleKind>().has_value());
        EXPECT_TRUE(registry.Register<MixKind>().has_value());
        EXPECT_TRUE(registry.Register<ExtendKind>().has_value());
        EXPECT_TRUE(registry.Register<SplitKind>().has_value());
        EXPECT_TRUE(registry.Register<CheckKind>().has_value());
        EXPECT_TRUE(registry.Register<PickyKind>().has_value());
        registry.Freeze();
    }
}
