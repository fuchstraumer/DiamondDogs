#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_READBACK_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_READBACK_HPP

#include "SphereTypes.hpp"
#include <cstdint>
#include <string_view>
#include <vector>

class ResourceContext;

namespace loom
{
    class Graph;
}

namespace continuum::sphere
{

struct SurfaceFields;

/** Reads SurfaceFields from the GPU in two parts. The GPU waits only for the copies (CopyOnGpu). The memory copies into
 * the fields come later (Collect), on the thread that owns the fields then. The staging buffers stay mapped. */
class SurfaceReadback final
{
public:
    explicit SurfaceReadback(ResourceContext& _resources) noexcept;
    ~SurfaceReadback();
    SurfaceReadback(const SurfaceReadback&) = delete;
    SurfaceReadback& operator=(const SurfaceReadback&) = delete;

    /** Makes a staging buffer for each field that is not empty. */
    [[nodiscard]] bool Create(const SimBuffers& bufs, SurfaceFields& fields);
    /** Sends all copies at once and waits for them. After it, passes can write the sources again. */
    [[nodiscard]] bool CopyOnGpu(const loom::Graph& graph, bool is_slow, bool wants_rifts);
    /** Fills the fields from the last CopyOnGpu. */
    void Collect() noexcept;

private:
    enum class Need : uint8_t
    {
        Invalid = 0,
        Always,
        SlowProcesses,
        Rifts,
    };

    struct Field
    {
        GraphicsResource Source;
        MappedBuffer Staging;
        std::vector<float>* Values;
        Need When;
        bool IsCopied;
    };

    [[nodiscard]] bool add(GraphicsResource source, std::string_view name, Need when, std::vector<float>& values);

    ResourceContext& resources;
    std::vector<Field> copies;
};

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_READBACK_HPP
