#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_RASTER_RECORDING_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_RASTER_RECORDING_HPP
#include <vulkan/vulkan_core.h>
#include <cstdint>

// RasterRecording.cpp: the raw Vulkan that rhi::CommandBuffer has no call for yet (step 7, her yes): the dynamic state
// that shader objects need, the indirect draws, the draw itself, and conditional rendering for RunIf. Each gap is listed in the Loom agent's handbook
// for the RhiSystem agent, so it can move behind RhiSystem later.
namespace loom
{
    struct PipelineDescription;
    struct FrozenPass;

    // The VK_EXT_extended_dynamic_state3 and VK_EXT_vertex_input_dynamic_state entry points, which the loader does not
    // export. ColorPipe's FullscreenDrawState loads the same set.
    struct RasterFunctions
    {
        PFN_vkCmdSetVertexInputEXT SetVertexInput{ nullptr };
        PFN_vkCmdSetDepthClampEnableEXT SetDepthClampEnable{ nullptr };
        PFN_vkCmdSetPolygonModeEXT SetPolygonMode{ nullptr };
        PFN_vkCmdSetRasterizationSamplesEXT SetRasterizationSamples{ nullptr };
        PFN_vkCmdSetSampleMaskEXT SetSampleMask{ nullptr };
        PFN_vkCmdSetAlphaToCoverageEnableEXT SetAlphaToCoverageEnable{ nullptr };
        PFN_vkCmdSetAlphaToOneEnableEXT SetAlphaToOneEnable{ nullptr };
        PFN_vkCmdSetColorBlendEnableEXT SetColorBlendEnable{ nullptr };
        PFN_vkCmdSetColorBlendEquationEXT SetColorBlendEquation{ nullptr };
        PFN_vkCmdSetColorWriteMaskEXT SetColorWriteMask{ nullptr };
        PFN_vkCmdSetLogicOpEnableEXT SetLogicOpEnable{ nullptr };
        // null when the device has no line rasterization state to set
        PFN_vkCmdSetLineRasterizationModeEXT SetLineRasterizationMode{ nullptr };
        PFN_vkCmdSetLineStippleEnableEXT SetLineStippleEnable{ nullptr };
    };

    // False when the device lacks one of them
    [[nodiscard]] bool LoadRasterFunctions(VkDevice device, RasterFunctions& functions) noexcept;

    // The VK_EXT_conditional_rendering entry points, for RunIf passes
    struct PredicateFunctions
    {
        PFN_vkCmdBeginConditionalRenderingEXT Begin{ nullptr };
        PFN_vkCmdEndConditionalRenderingEXT End{ nullptr };
    };

    // False when the device was created without the extension
    [[nodiscard]] bool LoadPredicateFunctions(VkDevice device, PredicateFunctions& functions) noexcept;

    // Starts the pass's conditional rendering block: the commands up to RecordPredicateEnd run only when the value at
    // the predicate's offset in `predicate` matches its sense
    void RecordPredicateBegin(const PredicateFunctions& functions, VkCommandBuffer command_buffer, const FrozenPass& pass,
                              VkBuffer predicate) noexcept;
    void RecordPredicateEnd(const PredicateFunctions& functions, VkCommandBuffer command_buffer) noexcept;

    // The VK_EXT_mesh_shader draw entry points, for MeshShaders passes
    struct MeshFunctions
    {
        PFN_vkCmdDrawMeshTasksEXT Draw{ nullptr };
        PFN_vkCmdDrawMeshTasksIndirectEXT DrawIndirect{ nullptr };
        PFN_vkCmdDrawMeshTasksIndirectCountEXT DrawIndirectCount{ nullptr };
    };

    // False when the device was created without the extension
    [[nodiscard]] bool LoadMeshFunctions(VkDevice device, MeshFunctions& functions) noexcept;

    // Every piece of graphics state that a shader-object draw needs, from the pass's static description (step 7 Q2):
    // topology, polygon mode, cull, front face, depth test, write and compare, blend per color slot. Vertices are
    // pulled, so the vertex input is empty. A mesh draw sets no vertex input, topology or primitive restart: the mesh
    // stage states its own primitives. color_slots is the highest color slot + 1.
    void RecordDrawState(const RasterFunctions& functions, VkCommandBuffer command_buffer,
                         const PipelineDescription& description, uint32_t color_slots) noexcept;

    // The buffers of a draw command: the rows' objects. Arguments and count for the indirect forms, and the index
    // buffer when the pass has one (RecordDrawCommand binds it).
    struct DrawBuffers
    {
        VkBuffer Arguments{ VK_NULL_HANDLE };
        VkBuffer Count{ VK_NULL_HANDLE };
        VkBuffer Indices{ VK_NULL_HANDLE };
    };

    // The pass's one draw command
    void RecordDrawCommand(const MeshFunctions& mesh, VkCommandBuffer command_buffer, const FrozenPass& pass,
                           const DrawBuffers& buffers) noexcept;

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_RASTER_RECORDING_HPP
