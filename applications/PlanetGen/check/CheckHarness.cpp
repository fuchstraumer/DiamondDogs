#include "CheckHarness.hpp"
#include "CommandBuffer.hpp"
#include "GpuBuffers.hpp"
#include "PlanetGpuErrors.hpp"
#include "PlanetSession.hpp"
#include "PlanetShaders.hpp"
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>

namespace planet
{
    bool AddZeroedBuffers(GpuBuffers& buffers, std::span<const ZeroBufferSpec> specs)
    {
        for (const ZeroBufferSpec& spec : specs)
        {
            if (buffers.AddZeroedStorage(spec.BufferName, spec.ByteSize, spec.Readable) != PlanetGpuError::Success)
            {
                return false;
            }
        }

        return true;
    }

    bool RunDispatches(PlanetSession& session,
                       const PlanetShaders& shaders,
                       const GpuBuffers& buffers,
                       std::span<const DispatchStage> stages)
    {
        const PlanetGpuResult<std::unique_ptr<PassBindings>> bindings = shaders.Bind(buffers.Bound());

        if (!bindings.has_value())
        {
            return false;
        }

        rhi::CommandBuffer commandBuffer = session.BeginCommands();

        for (int64_t index = 0; index < std::ssize(stages); ++index)
        {
            if (index > 0)
            {
                RecordComputeBarrier(commandBuffer);
            }

            const DispatchStage& stage = stages[static_cast<size_t>(index)];
            shaders.RecordDispatch(commandBuffer, **bindings, stage.EntryPoint, stage.ThreadCount);
        }

        buffers.RecordReadbackCopies(commandBuffer);
        return session.SubmitAndWait(commandBuffer);
    }
}
