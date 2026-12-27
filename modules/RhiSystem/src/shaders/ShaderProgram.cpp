#include "ShaderProgram.hpp"
#include "ShaderBinaryCache.hpp"
#include "content/HashSink.hpp"
#include "containers/SmallVector.hpp"
#include "containers/DenseHashMap.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiResult.hpp"
#include "RhiAssert.hpp"
#include "RhiDefines.hpp"
#include "RhiTypes.hpp"
#include "ShaderTypes.hpp"
#include "core/VulkanConversions.hpp"
#include "vulkan/vulkan_core.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <iterator>
#include <memory>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <cstring>
#include <type_traits>
#include <utility>
#include <vector>

#ifdef RHI_SYSTEM_USE_VULKAN
    #include <vulkan/vulkan.h>
#elif defined(RHI_SYSTEM_USE_DX12)
    #include <d3d12.h>
    #include <dxgi1_6.h>
#endif

namespace rhi
{
// very little shared code between impls per API, so doing top-level macro blocks
#ifdef RHI_SYSTEM_USE_VULKAN
    // Each program loads its own copy: programs are made on several threads at once, so nothing here is shared
    struct ShaderObjectFunctions
    {
        PFN_vkCreateShadersEXT CreateShaders{ nullptr };
        PFN_vkDestroyShaderEXT DestroyShader{ nullptr };
        PFN_vkCmdBindShadersEXT CmdBindShaders{ nullptr };
        PFN_vkGetShaderBinaryDataEXT GetShaderBinaryData{ nullptr };
    };

    [[nodiscard]] static ShaderObjectFunctions LoadShaderObjectFunctions(VkDevice device)
    {
        const ShaderObjectFunctions functions
        {
            .CreateShaders = reinterpret_cast<PFN_vkCreateShadersEXT>(vkGetDeviceProcAddr(device, "vkCreateShadersEXT")),
            .DestroyShader = reinterpret_cast<PFN_vkDestroyShaderEXT>(vkGetDeviceProcAddr(device, "vkDestroyShaderEXT")),
            .CmdBindShaders = reinterpret_cast<PFN_vkCmdBindShadersEXT>(vkGetDeviceProcAddr(device, "vkCmdBindShadersEXT")),
            .GetShaderBinaryData = reinterpret_cast<PFN_vkGetShaderBinaryDataEXT>(
                vkGetDeviceProcAddr(device, "vkGetShaderBinaryDataEXT")),
        };

        if (functions.CreateShaders == nullptr || functions.DestroyShader == nullptr ||
            functions.CmdBindShaders == nullptr || functions.GetShaderBinaryData == nullptr)
        {
            throw std::runtime_error("Failed to load Vulkan shader object extension functions");
        }

        return functions;
    }

    constexpr size_t FlattenStageFlagsToIndex(const ShaderStageFlags stage)
    {
        // we set each bit in the ShaderStageFlags to a unique index, assuming the flags are powers of two,
        // so we can simply use this switch table to ideally have constant-time lookups into tables
        switch (stage)
        {
        case ShaderStageFlags::Vertex: return 0;
        case ShaderStageFlags::TessellationControl: return 1;
        case ShaderStageFlags::TessellationEvaluation: return 2;
        case ShaderStageFlags::Geometry: return 3;
        case ShaderStageFlags::Fragment: return 4;
        case ShaderStageFlags::Compute: return 5;
        case ShaderStageFlags::RayGeneration: return 6;
        case ShaderStageFlags::AnyHit: return 7;
        case ShaderStageFlags::ClosestHit: return 8;
        case ShaderStageFlags::Miss: return 9;
        case ShaderStageFlags::Intersection: return 10;
        case ShaderStageFlags::Callable: return 11;
        case ShaderStageFlags::Task: return 12;
        case ShaderStageFlags::Mesh: return 13;
        default: throw std::runtime_error("Invalid ShaderStageFlags value");
        }
    }

    static const std::array<VkShaderStageFlagBits, 5> k_VulkanGraphicsStages
    {
        VK_SHADER_STAGE_VERTEX_BIT,
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
        VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
        VK_SHADER_STAGE_GEOMETRY_BIT,
        VK_SHADER_STAGE_FRAGMENT_BIT
    };

    // a mesh program also binds null to the vertex pipeline stages, so this list holds both kinds
    static const std::array<VkShaderStageFlagBits, 7> k_VulkanMeshStages
    {
        VK_SHADER_STAGE_VERTEX_BIT,
        VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
        VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
        VK_SHADER_STAGE_GEOMETRY_BIT,
        VK_SHADER_STAGE_FRAGMENT_BIT,
        VK_SHADER_STAGE_TASK_BIT_EXT,
        VK_SHADER_STAGE_MESH_BIT_EXT
    };

    static const std::array<VkShaderStageFlagBits, 2> k_VulkanMeshOnlyStages
    {
        VK_SHADER_STAGE_TASK_BIT_EXT,
        VK_SHADER_STAGE_MESH_BIT_EXT
    };

    // True when the device was created with VK_EXT_mesh_shader: the device returns its commands only then
    [[nodiscard]] static bool MeshStagesEnabled(const DeviceHandle& device) noexcept
    {
        return vkGetDeviceProcAddr(device.As<VkDevice>(), "vkCmdDrawMeshTasksEXT") != nullptr;
    }

    // Raise this when the key starts or stops reading an input, so that old entries miss
    constexpr uint32_t k_ShaderBinaryKeyVersion = 1u;

    // A shader binary must start on a 16-byte boundary (VUID-VkShaderCreateInfoEXT-pCode-08492)
    constexpr uintptr_t k_ShaderBinaryAlignment = 16u;

    template<typename T>
    void HashValue(foundation::content::HashSink& sink, const T& value) noexcept
    {
        static_assert(std::is_trivially_copyable_v<T>);
        sink.WriteRawBytes(std::as_bytes(std::span{ &value, 1u }));
    }

    void HashBytes(foundation::content::HashSink& sink, const void* data, size_t size) noexcept
    {
        HashValue(sink, static_cast<uint64_t>(size));
        sink.WriteRawBytes(std::span{ static_cast<const std::byte*>(data), size });
    }

    // The specialization info and the pNext chain are hashed although no caller sets them today, so that a new input
    // cannot reuse an old entry
    void HashSpecialization(foundation::content::HashSink& sink, const VkSpecializationInfo* info) noexcept
    {
        HashValue(sink, info != nullptr);

        if (info == nullptr)
        {
            return;
        }

        HashValue(sink, info->mapEntryCount);

        for (const VkSpecializationMapEntry& entry : std::span{ info->pMapEntries, info->mapEntryCount })
        {
            HashValue(sink, entry.constantID);
            HashValue(sink, entry.offset);
            HashValue(sink, static_cast<uint64_t>(entry.size));
        }

        HashBytes(sink, info->pData, info->dataSize);
    }

    void HashChain(foundation::content::HashSink& sink, const void* next) noexcept
    {
        for (const auto* link = static_cast<const VkBaseInStructure*>(next); link != nullptr; link = link->pNext)
        {
            HashValue(sink, link->sType);

            if (link->sType == VK_STRUCTURE_TYPE_SHADER_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT)
            {
                HashValue(sink, reinterpret_cast<const VkShaderRequiredSubgroupSizeCreateInfoEXT*>(link)->requiredSubgroupSize);
            }
        }
    }

    // Everything that the create call reads, per stage. The set layouts come from LayoutBindings, because a handle
    // cannot give back its bindings
    [[nodiscard]] ShaderBinaryKey KeyOf(std::span<const VkShaderCreateInfoEXT> infos,
                                        std::span<const ShaderBinaryOptions> options) noexcept
    {
        foundation::content::HashSink sink;
        HashValue(sink, k_ShaderBinaryKeyVersion);
        HashValue(sink, static_cast<uint64_t>(infos.size()));

        for (auto&& [info, option] : std::views::zip(infos, options))
        {
            HashValue(sink, info.flags);
            HashValue(sink, info.stage);
            HashValue(sink, info.nextStage);
            HashValue(sink, info.codeType);
            HashBytes(sink, info.pCode, info.codeSize);
            HashBytes(sink, info.pName, std::strlen(info.pName));
            HashValue(sink, info.setLayoutCount);
            HashValue(sink, info.pushConstantRangeCount);

            for (const VkPushConstantRange& range : std::span{ info.pPushConstantRanges, info.pushConstantRangeCount })
            {
                HashValue(sink, range);
            }

            HashSpecialization(sink, info.pSpecializationInfo);
            HashChain(sink, info.pNext);
            HashValue(sink, static_cast<uint64_t>(option.LayoutBindings.size()));

            for (const DescriptorBindingDescription& binding : option.LayoutBindings)
            {
                HashValue(sink, binding);
            }
        }

        const foundation::content::Hash128 hash = sink.Finish();
        return ShaderBinaryKey{ hash.Low, hash.High };
    }

    void DestroyShaders(const ShaderObjectFunctions& functions, VkDevice device, std::span<VkShaderEXT> shaders) noexcept
    {
        for (VkShaderEXT& shader : shaders)
        {
            if (shader != VK_NULL_HANDLE)
            {
                functions.DestroyShader(device, shader, nullptr);
                shader = VK_NULL_HANDLE;
            }
        }
    }

    // Any result but VK_SUCCESS (VK_INCOMPATIBLE_SHADER_BINARY_EXT among them) is a miss, and leaves no shader behind
    [[nodiscard]] bool CreateFromCachedBinaries(const ShaderObjectFunctions& functions, VkDevice device,
                                                std::span<const VkShaderCreateInfoEXT> infos,
                                                std::span<const std::vector<std::byte>> binaries,
                                                std::span<VkShaderEXT> out_shaders)
    {
        foundation::SmallVector<VkShaderCreateInfoEXT, 4> binaryInfos;
        binaryInfos.append_range(infos);

        for (auto&& [info, binary] : std::views::zip(binaryInfos, binaries))
        {
            if (reinterpret_cast<uintptr_t>(binary.data()) % k_ShaderBinaryAlignment != 0u)
            {
                return false;
            }

            info.codeType = VK_SHADER_CODE_TYPE_BINARY_EXT;
            info.codeSize = binary.size();
            info.pCode = binary.data();
        }

        const VkResult created = functions.CreateShaders(device,
                                                         static_cast<uint32_t>(binaryInfos.size()),
                                                         binaryInfos.data(),
                                                         nullptr,
                                                         out_shaders.data());

        if (created != VK_SUCCESS)
        {
            DestroyShaders(functions, device, out_shaders);
            return false;
        }

        return true;
    }

    [[nodiscard]] bool ReadBinaries(const ShaderObjectFunctions& functions, VkDevice device,
                                    std::span<const VkShaderEXT> shaders,
                                    std::vector<std::vector<std::byte>>& out_binaries)
    {
        out_binaries.clear();
        out_binaries.resize(shaders.size());

        for (auto&& [shader, binary] : std::views::zip(shaders, out_binaries))
        {
            size_t size = 0u;

            if (functions.GetShaderBinaryData(device, shader, &size, nullptr) != VK_SUCCESS || size == 0u)
            {
                return false;
            }

            binary.resize(size);

            if (functions.GetShaderBinaryData(device, shader, &size, binary.data()) != VK_SUCCESS)
            {
                return false;
            }

            binary.resize(size);
        }

        return true;
    }

    // One program's create call. With a cache: a valid entry makes the shaders from binaries; anything else is a miss,
    // which makes them from SPIR-V and writes a new entry
    [[nodiscard]] Result CreateShaders(const ShaderObjectFunctions& functions, VkDevice device,
                                       std::span<const VkShaderCreateInfoEXT> infos,
                                       std::span<const ShaderBinaryOptions> options, ShaderBinaryCache* cache,
                                       std::span<VkShaderEXT> out_shaders)
    {
        if (cache == nullptr)
        {
            return functions.CreateShaders(device, static_cast<uint32_t>(infos.size()), infos.data(), nullptr,
                                           out_shaders.data());
        }

        const ShaderBinaryKey key = KeyOf(infos, options);
        std::vector<std::vector<std::byte>> binaries;

        if (cache->Load(key, infos.size(), binaries) && CreateFromCachedBinaries(functions, device, infos, binaries, out_shaders))
        {
            cache->CountHit();
            return Result::Success();
        }

        cache->CountMiss();
        const VkResult created = functions.CreateShaders(device, static_cast<uint32_t>(infos.size()), infos.data(),
                                                         nullptr, out_shaders.data());

        if (created == VK_SUCCESS && ReadBinaries(functions, device, out_shaders, binaries))
        {
            cache->Store(key, binaries);
        }

        return created;
    }

    struct ShaderProgramImpl
    {
        // In order to later discriminate how to handle unbound shader stages during binding, we need to be cognizant
        // of the broader "type" of program represented here
        enum class ProgramType : uint8_t
        {
            Invalid = 0,
            Graphics,
            Compute,
            Mesh
        };

        // 3 covers mesh shaders well, but 2 is more common in 99.9% of cases
        foundation::SmallVector<VkShaderEXT, 2> Shaders;
        foundation::SmallVector<std::string, 2> EntryPointNames;
        foundation::SmallVector<VkShaderStageFlagBits, 2> UsedStages;
        foundation::SmallVector<VkShaderStageFlagBits, 6> UnusedStages;
        // what BindShaders passes: UsedStages then UnusedStages, and Shaders then one VK_NULL_HANDLE per unused stage
        foundation::SmallVector<VkShaderStageFlagBits, 8> BindStages;
        foundation::SmallVector<VkShaderEXT, 8> BindHandles;
        DeviceHandle ParentDevice;
        ShaderObjectFunctions Functions;
        ProgramType Type{ ProgramType::Invalid };

        ShaderProgramImpl(const DeviceHandle& device) :
            ParentDevice{ device },
            Functions{ LoadShaderObjectFunctions(device.As<VkDevice>()) }
        {
        }

        ~ShaderProgramImpl()
        {
            for (VkShaderEXT shader : Shaders)
            {
                if (shader != VK_NULL_HANDLE)
                {
                    Functions.DestroyShader(ParentDevice.As<VkDevice>(), shader, nullptr);
                }
            }
        }

        static VkPushConstantRange ConvertPushConstantRange(const PushConstantRange& range)
        {
            return VkPushConstantRange{ vk::ToVulkanStages(range.StageFlags), range.Offset, range.Size };
        }

        Result CreateShaderObjects(std::span<ShaderBinaryOptions> stages_to_create, ShaderBinaryCache* cache)
        {
            if (stages_to_create.front().Stage == ShaderStageFlags::Compute)
            {
                constexpr static VkShaderCreateInfoEXT k_ComputeCreateInfo
                {
                    VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT,
                    nullptr,
                    0, // flags
                    VK_SHADER_STAGE_COMPUTE_BIT, // stage
                    0, // nextStage
                    VK_SHADER_CODE_TYPE_SPIRV_EXT, // codeType
                    0, // codeSize
                    nullptr, // pCode
                    "main", // pName
                    0, // setLayoutCount
                    nullptr, // pSetLayouts
                    0, // pushConstantRangeCount
                    nullptr, // pPushConstantRanges
                    nullptr // pSpecializationInfo
                };

                Type = ProgramType::Compute;
                const ShaderBinaryOptions& computeOptions = stages_to_create.front();
                foundation::SmallVector<VkPushConstantRange, 2> pushConstantRanges;
                pushConstantRanges.reserve(computeOptions.PushConstants.size());
                for (const PushConstantRange& range : computeOptions.PushConstants)
                {
                    pushConstantRanges.emplace_back(ConvertPushConstantRange(range));
                }

                // ensure that the cast we're about to do is still valid
                static_assert(sizeof(DescriptorSetLayoutHandle) == sizeof(VkDescriptorSetLayout) &&
                              alignof(DescriptorSetLayoutHandle) == alignof(VkDescriptorSetLayout));

                VkShaderCreateInfoEXT createInfo = k_ComputeCreateInfo;
                createInfo.codeSize = computeOptions.Bytecode.size() * sizeof(uint32_t);
                createInfo.pCode = computeOptions.Bytecode.data();
                createInfo.pName = computeOptions.EntryPointName.c_str();
                createInfo.setLayoutCount = static_cast<uint32_t>(computeOptions.DescriptorLayouts.size());
                createInfo.pSetLayouts = reinterpret_cast<const VkDescriptorSetLayout*>(computeOptions.DescriptorLayouts.data());
                createInfo.pushConstantRangeCount = static_cast<uint32_t>(pushConstantRanges.size());
                createInfo.pPushConstantRanges = pushConstantRanges.data();

                // full subgroups are opt-in again: only shaders that rely on lane == local thread index ask for them
                if (computeOptions.RequireFullSubgroups)
                {
                    createInfo.flags |= VK_SHADER_CREATE_REQUIRE_FULL_SUBGROUPS_BIT_EXT;
                }

                const VkShaderRequiredSubgroupSizeCreateInfoEXT requiredSubgroupSize
                {
                    VK_STRUCTURE_TYPE_SHADER_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT,
                    nullptr,
                    computeOptions.RequiredSubgroupSize
                };

                if (computeOptions.RequiredSubgroupSize != 0u)
                {
                    createInfo.pNext = &requiredSubgroupSize;
                }

                VkShaderEXT createdShader = VK_NULL_HANDLE;

                Result result = CreateShaders(Functions,
                                              ParentDevice.As<VkDevice>(),
                                              std::span{ &createInfo, 1u },
                                              stages_to_create,
                                              cache,
                                              std::span{ &createdShader, 1u });
                RhiAssert(result);

                Shaders.emplace_back(createdShader);
                UsedStages.emplace_back(createInfo.stage);
                EntryPointNames.emplace_back(createInfo.pName);
                // one stage: no unused stages to bind null
                BindStages.append_range(UsedStages);
                BindHandles.append_range(Shaders);
                return result;
            }
            else
            {
                constexpr static VkShaderCreateInfoEXT k_GraphicsCreateInfo
                {
                    VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT,
                    nullptr,
                    VK_SHADER_CREATE_LINK_STAGE_BIT_EXT,
                    VkShaderStageFlagBits(0), // stage
                    0, // nextStage
                    VK_SHADER_CODE_TYPE_SPIRV_EXT, // codeType
                    0, // codeSize
                    nullptr, // pCode
                    "main", // pName
                    0, // setLayoutCount
                    nullptr, // pSetLayouts
                    0, // pushConstantRangeCount
                    nullptr, // pPushConstantRanges
                    nullptr // pSpecializationInfo
                };

                // need to convert from input format of push constant and descriptor layout info that's RHI-level and agnostic, to Vulkan format
                // and then ensure they persist in storage until shade creation is done. yay
                using PushConstantsVec = foundation::SmallVector<VkPushConstantRange, 2>;
                foundation::SmallVector<PushConstantsVec, 4> stagePushConstants(stages_to_create.size());
                foundation::SmallVector<VkShaderCreateInfoEXT, 4> createInfos(stages_to_create.size(), k_GraphicsCreateInfo);
                foundation::SmallVector<VkShaderEXT, 4> createdShaders(stages_to_create.size(), VK_NULL_HANDLE);

                for (auto&& [stageOptions, createInfo, pushConstantRanges] : std::views::zip(stages_to_create, createInfos, stagePushConstants))
                {
                    createInfo.stage = static_cast<VkShaderStageFlagBits>(vk::ToVulkanStages(stageOptions.Stage));
                    createInfo.codeSize = stageOptions.Bytecode.size() * sizeof(uint32_t);
                    createInfo.pCode = stageOptions.Bytecode.data();
                    EntryPointNames.emplace_back(stageOptions.EntryPointName);
                    createInfo.pName = stageOptions.EntryPointName.c_str();

                    if (!stageOptions.PushConstants.empty())
                    {
                        pushConstantRanges.reserve(stageOptions.PushConstants.size());
                        for (const PushConstantRange& range : stageOptions.PushConstants)
                        {
                            pushConstantRanges.emplace_back(ConvertPushConstantRange(range));
                        }
                        createInfo.pushConstantRangeCount = static_cast<uint32_t>(pushConstantRanges.size());
                        createInfo.pPushConstantRanges = pushConstantRanges.data();
                    }

                    createInfo.setLayoutCount = static_cast<uint32_t>(stageOptions.DescriptorLayouts.size());
                    createInfo.pSetLayouts = reinterpret_cast<const VkDescriptorSetLayout*>(stageOptions.DescriptorLayouts.data());
                }

                // every stage but the last links to the stage after it, and zip stops at the shorter range
                for (auto&& [createInfo, nextStageOptions] : std::views::zip(createInfos, stages_to_create | std::views::drop(1)))
                {
                    createInfo.nextStage = vk::ToVulkanStages(nextStageOptions.Stage);
                }

                // a mesh stage with no task stage must say so, or a draw without a bound task shader is invalid (VUID 08694)
                const auto isTaskStage = [](const VkShaderCreateInfoEXT& info)
                {
                    return info.stage == VK_SHADER_STAGE_TASK_BIT_EXT;
                };
                const bool hasTaskStage = std::ranges::any_of(createInfos, isTaskStage);

                for (VkShaderCreateInfoEXT& createInfo : createInfos)
                {
                    if (createInfo.stage == VK_SHADER_STAGE_MESH_BIT_EXT && !hasTaskStage)
                    {
                        createInfo.flags |= VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT;
                    }
                }

                Result result = CreateShaders(Functions,
                                              ParentDevice.As<VkDevice>(),
                                              createInfos,
                                              stages_to_create,
                                              cache,
                                              createdShaders);
                RhiAssert(result);

                
                Shaders.append_range(createdShaders);
                UsedStages.append_range(createInfos | std::views::transform(&VkShaderCreateInfoEXT::stage));

                // now the sort of annoying meta-information layer: we need to figure out what kind of program this is based on the used set of stages,
                // and then fill the unused stages based on that
                // TODO: Identify if we can't pare down the device features to disable unused stages like geoemetry and tesselation, bc they're rarely used
                const auto usesAnyStageOf = [this](const std::span<const VkShaderStageFlagBits>& stages)
                {
                    return std::ranges::find_first_of(stages, UsedStages) != stages.end();
                };

                // set_difference needs both ranges sorted, and the caller may list stages in any order
                // UsedStages stays in creation order, beside Shaders, so the sorted copy is a separate stack buffer
                decltype(UsedStages) sortedUsedStages;
                sortedUsedStages.append_range(UsedStages);
                std::ranges::sort(sortedUsedStages);

                // mesh first: a mesh program has a fragment stage too, so the graphics test would match it
                if (usesAnyStageOf(k_VulkanMeshOnlyStages))
                {
                    Type = ProgramType::Mesh;
                    std::ranges::set_difference(k_VulkanMeshStages, sortedUsedStages, std::back_inserter(UnusedStages));
                }
                else if (usesAnyStageOf(k_VulkanGraphicsStages))
                {
                    Type = ProgramType::Graphics;
                    std::ranges::set_difference(k_VulkanGraphicsStages, sortedUsedStages, std::back_inserter(UnusedStages));

                    // with VK_EXT_mesh_shader enabled, a classic draw must bind null to the task and mesh stages too.
                    // Without the extension, those stage bits must not appear in the bind at all
                    if (MeshStagesEnabled(ParentDevice))
                    {
                        UnusedStages.append_range(k_VulkanMeshOnlyStages);
                    }
                }
                else
                {
                    // if it's not one of the well-known "types", then we'll just consider it a custom combination and not worry about unused stages
                    Type = ProgramType::Invalid;
                }

                // one bind for both: the used stages with their shaders, then the unused ones with VK_NULL_HANDLE
                BindStages.append_range(UsedStages);
                BindStages.append_range(UnusedStages);
                BindHandles.append_range(Shaders);
                BindHandles.insert(BindHandles.end(), UnusedStages.size(), VK_NULL_HANDLE);

                return result;
            }
        }

        [[nodiscard]] Result BindShaders(const CommandBufferHandle& cmd_buffer) const
        {
            // If device was created with the tesselation and geometry shader features on, in order to use shader objects we have to 
            // bind null shaders for the unused stages after binding the actual stages we want to use

            // So first, we'll find all the stages that are actually used and bind them - accumulating the used stage bits into a bitmask,
            // which we then invert to find the unused stages, and bind null shaders for those stages (also collect handles into a local vector)
            // Shaders and UsedStages are appended together, so they already line up one to one
            // VK_EXT_shader_object allows VK_NULL_HANDLE in pShaders: it unbinds that stage
            Functions.CmdBindShaders(cmd_buffer.As<VkCommandBuffer>(),
                                     static_cast<uint32_t>(BindStages.size()),
                                     BindStages.data(),
                                     BindHandles.data());

            return Result::Success();
        }

        [[nodiscard]] ShaderStageFlags GetStages() const
        {
            ShaderStageFlags flags = ShaderStageFlags::None;
            for (VkShaderStageFlagBits stage : UsedStages)
            {
                switch (stage)
                {
                    case VK_SHADER_STAGE_VERTEX_BIT:
                        flags |= ShaderStageFlags::Vertex;
                        break;
                    case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT:
                        flags |= ShaderStageFlags::TessellationControl;
                        break;
                    case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT:
                        flags |= ShaderStageFlags::TessellationEvaluation;
                        break;
                    case VK_SHADER_STAGE_GEOMETRY_BIT:
                        flags |= ShaderStageFlags::Geometry;
                        break;
                    case VK_SHADER_STAGE_FRAGMENT_BIT:
                        flags |= ShaderStageFlags::Fragment;
                        break;
                    case VK_SHADER_STAGE_COMPUTE_BIT:
                        flags |= ShaderStageFlags::Compute;
                        break;
                    case VK_SHADER_STAGE_RAYGEN_BIT_KHR:
                        flags |= ShaderStageFlags::RayGeneration;
                        break;
                    case VK_SHADER_STAGE_ANY_HIT_BIT_KHR:
                        flags |= ShaderStageFlags::AnyHit;
                        break;
                    case VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR:
                        flags |= ShaderStageFlags::ClosestHit;
                        break;
                    case VK_SHADER_STAGE_MISS_BIT_KHR:
                        flags |= ShaderStageFlags::Miss;
                        break;
                    case VK_SHADER_STAGE_INTERSECTION_BIT_KHR:
                        flags |= ShaderStageFlags::Intersection;
                        break;
                    case VK_SHADER_STAGE_CALLABLE_BIT_KHR:
                        flags |= ShaderStageFlags::Callable;
                        break;
                    case VK_SHADER_STAGE_TASK_BIT_EXT:
                        flags |= ShaderStageFlags::Task;
                        break;
                    case VK_SHADER_STAGE_MESH_BIT_EXT:
                        flags |= ShaderStageFlags::Mesh;
                        break;
                    default:
                        std::unreachable();
                }
            }
            return flags;
        }


    };

#endif // RHI_SYSTEM_USE_VULKAN

#if defined(RHI_SYSTEM_USE_DX12)
    // DX12 implementation would go here
    struct ShaderProgramImpl
    {
        ShaderProgramImpl(const DeviceHandle& device) :
            ParentDevice{ device }
        {
            // DX12 shader object implementation
            throw std::runtime_error("DX12 ShaderObject implementation not yet available");
        }

        bool CreateShaderObjects(std::span<ShaderBinaryOptions> stagesToCreate)
        {
            // DX12 shader object creation logic would go here
            static_assert(false, "DX12 ShaderObject creation not yet implemented");
        }

        DeviceHandle ParentDevice;
        // DX12 shader object members would go here
    };
#endif

    // ShaderObject implementation
    ShaderProgram::ShaderProgram(std::unique_ptr<ShaderProgramImpl>&& impl) noexcept :
        impl{ std::move(impl) }
    {
    }

    ShaderProgram::ShaderProgram(ShaderProgram&& other) noexcept :
        impl{ std::move(other.impl) }
    {
    }

    ShaderProgram& ShaderProgram::operator=(ShaderProgram&& other) noexcept
    {
        if (this != &other)
        {
            impl = std::move(other.impl);
        }
        return *this;
    }

    ShaderProgram::~ShaderProgram()
    {
    }

    void ShaderProgram::Destroy() noexcept
    {
        impl.reset();
    }

    Result ShaderProgram::BindShaders(const CommandBufferHandle& cmd_buffer) const
    {
        // Binding logic has to go through the impl, as it contains API-specific code and functionality
        return impl->BindShaders(cmd_buffer);
    }

    bool ShaderProgram::IsSingleStage() const noexcept
    {
        return impl->UsedStages.size() == 1;
    }

    ShaderStageFlags ShaderProgram::GetStages() const noexcept
    {
        // dispatch to impl since it'll change per backend
        return impl->GetStages();
    }

    std::span<std::string> ShaderProgram::GetEntryPointNames() const noexcept
    {
        if (impl)
        {
            return std::span<std::string>{impl->EntryPointNames.data(), impl->EntryPointNames.size()};
        }

        return std::span<std::string>{};
    }

    const std::vector<SpecializationConstantReflection>& ShaderProgram::GetSpecializationConstants() const noexcept
    {
        static const std::vector<SpecializationConstantReflection> empty;
        return empty;
    }

    Result ShaderProgram::CreateFromBinary(
        const DeviceHandle& device,
        std::span<ShaderBinaryOptions> binary_options,
        ShaderBinaryCache* cache,
        std::unique_ptr<ShaderProgram>& out_program)
    {
        try
        {
            auto impl = std::make_unique<ShaderProgramImpl>(device);
            Result result = impl->CreateShaderObjects(binary_options, cache);
            if (result.IsFailure())
            {
                return result;
            }
            else
            {
                out_program = std::make_unique<ShaderProgram>(std::move(impl));
                return Result::Success();
            }
        }
        catch (const std::exception& e)
        {
            std::cerr << "Error creating ShaderProgram from binary options: " << e.what() << std::endl;
            return Result::Failure();
        }
    }

}
