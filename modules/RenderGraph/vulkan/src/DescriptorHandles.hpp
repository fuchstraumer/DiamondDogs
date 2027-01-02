#pragma once
#ifndef DIAMOND_DOGS_LOOM_VULKAN_DESCRIPTOR_HANDLES_HPP
#define DIAMOND_DOGS_LOOM_VULKAN_DESCRIPTOR_HANDLES_HPP
#include <cstdint>

// DescriptorHandles.cpp: what Realize needs for shaders that read ResourceContext's descriptor table (the README,
// "Descriptor handles").
namespace loom
{

struct CompiledData;
struct RealizeInputs;
enum class RealizeError : uint8_t;

// Invalid when no pass reads the descriptor table, or when the context has one that serves the profile. Reports LM711 for
// each pass that reads a table that is not there.
[[nodiscard]] RealizeError CheckDescriptorTable(const CompiledData& data, const RealizeInputs& inputs);

}

#endif // !DIAMOND_DOGS_LOOM_VULKAN_DESCRIPTOR_HANDLES_HPP
