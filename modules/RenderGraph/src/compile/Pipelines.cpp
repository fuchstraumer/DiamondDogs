#include "ShaderManifestFormat.hpp"
#include "bind/Layout.hpp"
#include "compile/Pipelines.hpp"
#include "resolve/ResolvedGraph.hpp"
#include "compile/CompiledData.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifestLayout.hpp"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <functional>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Copies each pipeline's code out of the bundle (G4), with the facts a backend needs to build its layouts: the
// workgroup and the push constant range. A pipeline's descriptor layout comes from the slots of its first pass.
namespace loom::compile
{

namespace
{

    int32_t FirstPassOf(const CompiledData& data, int32_t pipeline)
    {
        for (int32_t pass = 0; pass < static_cast<int32_t>(data.LaidOut.Passes.size()); ++pass)
        {
            if (data.LaidOut.Passes[pass].Pipeline == pipeline)
            {
                return pass;
            }
        }

        return -1;
    }

    // A draw's instances are the vertex (or mesh) one, the fragment one, then a mesh draw's task one
    // (bind::PassInstances), so the stage names the entry point
    const std::string& EntryPointNameOf(const FrozenPass& pass, lodestone::ShaderStageKind stage)
    {
        switch (stage)
        {
        case lodestone::ShaderStageKind::Fragment:
            return pass.Shader.FragmentEntryPoint;
        case lodestone::ShaderStageKind::Task:
            [[fallthrough]];
        case lodestone::ShaderStageKind::Amplification:
            return pass.Shader.TaskEntryPoint;
        default:
            break;
        }

        return pass.Shader.EntryPoint;
    }

    // A stage's place in the graphics pipeline. Compute is alone in its pipeline
    int32_t PipelineOrderOf(const CompiledStage& stage)
    {
        switch (stage.Stage)
        {
        case lodestone::ShaderStageKind::Task:
            [[fallthrough]];
        case lodestone::ShaderStageKind::Amplification:
            return 0;
        case lodestone::ShaderStageKind::Fragment:
            return 2;
        default:
            break;
        }

        return 1;
    }

    // True when the code declares a variable in `descriptor_set`. A shader that finds its handles in a buffer has no
    // binding that says so, so only the code can tell.
    bool DeclaresSet(std::span<const uint32_t> spirv_words, int32_t descriptor_set)
    {
        constexpr size_t k_HeaderWords = 5u;
        constexpr uint32_t k_OpDecorate = 71u;
        constexpr uint32_t k_DecorationDescriptorSet = 34u;
        constexpr size_t k_DecorateWords = 4u;
        size_t at = k_HeaderWords;

        while (at < spirv_words.size())
        {
            const uint32_t opcode = spirv_words[at] & 0xFFFFu;
            const size_t wordCount = spirv_words[at] >> 16u;

            // no instruction has zero words: the code is broken, and the driver will refuse it
            if (wordCount == 0u || at + wordCount > spirv_words.size())
            {
                return false;
            }

            const bool setsGroup = opcode == k_OpDecorate && wordCount == k_DecorateWords &&
                                   spirv_words[at + 2u] == k_DecorationDescriptorSet;

            if (setsGroup && std::cmp_equal(spirv_words[at + 3u], descriptor_set))
            {
                return true;
            }

            at += wordCount;
        }

        return false;
    }

}

    void CopyPipelines(const ResolvedGraph& resolved, CompiledData& data)
    {
        const bool spirv = data.CodeFormat == lodestone::ShaderCodeFormat::Spirv;
        const bool wgsl = data.CodeFormat == lodestone::ShaderCodeFormat::Wgsl;
        data.Pipelines.resize(data.LaidOut.Pipelines.size());

        for (int32_t pipelineIndex = 0; pipelineIndex < static_cast<int32_t>(data.Pipelines.size()); ++pipelineIndex)
        {
            CompiledPipeline& pipeline = data.Pipelines[pipelineIndex];
            pipeline.LayoutPass = FirstPassOf(data, pipelineIndex);

            if (pipeline.LayoutPass < 0)
            {
                continue;
            }

            const FrozenPass& pass = data.Frozen.Passes[pipeline.LayoutPass];
            const bind::PassInstanceList instances =
                bind::PassInstances(resolved.Passes[pipeline.LayoutPass]);

            for (size_t instanceIndex = 0u; instanceIndex < instances.size(); ++instanceIndex)
            {
                const lodestone::manifest::EntryPointInstanceView& instance = instances[instanceIndex];
                CompiledStage& stage = pipeline.Stages.emplace_back();
                stage.Stage = instance.Stage();
                stage.EntryPoint = EntryPointNameOf(pass, instance.Stage());
                assert((spirv && !wgsl) || (!spirv && wgsl));

                if (spirv)
                {
                    const std::span<const uint32_t> words = instance.SpirvWords();
                    const std::span<const std::byte> bytes = std::as_bytes(words);
                    stage.ShaderCode.assign(bytes.begin(), bytes.end());
                    pipeline.ReadsDescriptorTable = pipeline.ReadsDescriptorTable ||
                                                    (data.DescriptorTableSet >= 0 && DeclaresSet(words, data.DescriptorTableSet));
                }
                else if (wgsl)
                {
                    const std::string_view text = instance.Source();
                    const std::span<const std::byte> bytes = std::as_bytes(std::span{ text.data(), text.size() });
                    stage.ShaderCode.assign(bytes.begin(), bytes.end());
                }
            }

            // the stages in pipeline order (task, then vertex or mesh, then fragment): a shader object's nextStage is
            // the stage after it in this list
            std::ranges::stable_sort(pipeline.Stages, std::less{}, &PipelineOrderOf);

            if (instances.empty())
            {
                continue;
            }

            pipeline.Workgroup = instances.front().Workgroup();

            // Bind merged these instances already, so the merge succeeds here
            const lodestone::manifest::ManifestResult<lodestone::manifest::MergedLayoutView> merged =
                lodestone::manifest::MergedLayoutView::Merge(instances);

            if (!merged.has_value())
            {
                continue;
            }

            const std::optional<lodestone::manifest::MergedPushConstants> pushConstants = merged->PushConstants();

            if (pushConstants.has_value())
            {
                pipeline.PushConstantStages = pushConstants->Stages;
                pipeline.PushConstantBytes = pushConstants->Constants.ByteSize();
                pipeline.ConstantsDelivery = lodestone::EntryPointConstantsDelivery::PushConstant;
                pipeline.ConstantsBytes = pushConstants->Constants.ByteSize();
            }
            else
            {
                const lodestone::manifest::EntryPointInstanceView* const instance = bind::FindUniformConstants(instances);

                if (instance != nullptr)
                {
                    const lodestone::manifest::EntryPointConstantsView constants = instance->Constants();
                    const lodestone::manifest::ResolvedResource constantResource =
                        instance->Layout()[constants.BindingPosition()];
                    pipeline.ConstantsDelivery = lodestone::EntryPointConstantsDelivery::UniformBuffer;
                    pipeline.ConstantsBytes = constants.ByteSize();
                    pipeline.ConstantsGroup = constantResource.PlacementValue().Word0;
                    pipeline.ConstantsBinding = constantResource.PlacementValue().Word1;
                }
            }
        }
    }

}
