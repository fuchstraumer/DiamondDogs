#pragma once
#ifndef DIAMOND_DOGS_CC_EXECUTOR_TYPES_HPP
#define DIAMOND_DOGS_CC_EXECUTOR_TYPES_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace foundation
{
    class WorkerThreads;
}

namespace cc
{
    class ArtifactTable;
    class SourceTable;
    // Defined in content_compiler_gpu; the CPU core passes this pointer through opaquely.
    class GpuBatch;

    struct GpuArtifactId
    {
        uint32_t Value{ 0 };

        [[nodiscard]] constexpr bool IsValid() const noexcept
        {
            return Value != 0;
        }

        friend constexpr bool operator==(const GpuArtifactId&, const GpuArtifactId&) noexcept = default;
    };

    // Callback interface used by ArtifactTable to release GPU resources without coupling the core to RHI/Loom.
    class GpuArtifactOwner
    {
    public:
        virtual void ReleaseGpuArtifact(GpuArtifactId artifact) = 0;

    protected:
        GpuArtifactOwner() = default;
        ~GpuArtifactOwner() = default;
        GpuArtifactOwner(const GpuArtifactOwner&) = default;
        GpuArtifactOwner& operator=(const GpuArtifactOwner&) = default;
        GpuArtifactOwner(GpuArtifactOwner&&) = default;
        GpuArtifactOwner& operator=(GpuArtifactOwner&&) = default;
    };

    struct GpuSeam
    {
        GpuBatch* Batch{ nullptr };
        GpuArtifactOwner* Owner{ nullptr };
    };

    // Generational handle into ArtifactTable; Generation 0 is invalid.
    struct ArtifactRef
    {
        uint32_t Slot{ 0 };
        uint32_t Generation{ 0 };

        [[nodiscard]] constexpr bool IsValid() const noexcept
        {
            return Generation != 0;
        }

        friend constexpr bool operator==(const ArtifactRef&, const ArtifactRef&) noexcept = default;
    };

    // CpuBytes uses either Bytes or Mapped; always read via ReadBytes(). GpuImage/GpuBuffer use Gpu.
    struct Artifact
    {
        ArtifactKind Kind{ ArtifactKind::Invalid };
        std::vector<std::byte> Bytes;
        GpuArtifactId Gpu;
        // Declared GPU byte footprint for Executor::SetTransientBudget accounting.
        uint64_t GpuByteSize{ 0 };
        std::span<const std::byte> Mapped;
        std::shared_ptr<const void> MappedOwner;

        [[nodiscard]] std::span<const std::byte> ReadBytes() const noexcept;
    };

    enum class ContentErrorCode : uint8_t
    {
        Invalid = 0,
        KindFailed,
        InputFailed,
        MissingOutput,
    };

    struct FailureId
    {
        uint32_t Value{ 0 };

        friend constexpr bool operator==(const FailureId&, const FailureId&) noexcept = default;
    };

    // Diagnostics live in the executor's failure memo under Failure.
    struct ContentError
    {
        ContentErrorCode Code{ ContentErrorCode::Invalid };
        // First upstream recipe that failed.
        RecipeId Origin;
        FailureId Failure;
    };

    enum class KindStatus : uint8_t
    {
        Invalid = 0,
        Succeeded,
        Failed,
        // Cooperative cancel after seeing StopRequested(); unrequested Stopped is treated as Failed.
        Stopped,
    };

    struct KindResult
    {
        KindStatus Status{ KindStatus::Invalid };

        [[nodiscard]] constexpr bool Succeeded() const noexcept
        {
            return Status == KindStatus::Succeeded;
        }
    };

    // Slot-ordered inputs for one run; unconnected optional slots have Has(slot) == false.
    class Inputs
    {
    public:
        Inputs(const ArtifactTable& table, std::span<const ArtifactRef> refs) noexcept;

        [[nodiscard]] int32_t Count() const noexcept;
        [[nodiscard]] bool Has(int32_t slot) const noexcept;
        // Returned reference stays valid until Run() completes.
        [[nodiscard]] const Artifact& Get(int32_t slot) const;

    private:
        const ArtifactTable* table{ nullptr };
        std::span<const ArtifactRef> refs;
    };

    struct RunServices
    {
        GpuBatch* Gpu{ nullptr };
        const SourceTable* Sources{ nullptr };
        foundation::WorkerThreads* Workers{ nullptr };
    };

    class Context
    {
    public:
        Context(Quality level, int32_t output_count, RecipeId recipe, const RunServices& services);

        // Asserts if the kind declared QualityUse::Ignored.
        [[nodiscard]] Quality Level() const noexcept;
        [[nodiscard]] RecipeId Recipe() const noexcept;
        [[nodiscard]] GpuBatch* Gpu() const noexcept;
        [[nodiscard]] const SourceTable* Sources() const noexcept;
        // Worker lambdas may read captured params/artifacts and call StopRequested()/SetProgress() only;
        // all other Context and Inputs methods belong to the executor thread.
        [[nodiscard]] foundation::WorkerThreads* Workers() const noexcept;

        void SetOutput(int32_t output, Artifact artifact);
        void Report(Diagnostic diagnostic);

        // Thread-safe. Sticky once true so a worker cannot exit partially and still cache Succeeded.
        [[nodiscard]] bool StopRequested() noexcept;
        // Thread-safe. Clamps to [0, 1]; NaN maps to 0.
        void SetProgress(float value) noexcept;

        void RequestStop() noexcept;
        // Retracts a pending stop request only if the run has not yet observed it.
        void WithdrawStop() noexcept;
        [[nodiscard]] float Progress() const noexcept;

        [[nodiscard]] bool SawStopRequest() const noexcept;
        [[nodiscard]] std::span<Artifact> Outputs() noexcept;
        [[nodiscard]] std::span<const Diagnostic> Diagnostics() const noexcept;

    private:
        enum class StopState : uint8_t
        {
            Invalid = 0,
            NotRequested,
            Requested,
            // Observed by the run; cannot be withdrawn.
            Seen,
        };

        Quality level{ Quality::Invalid };
        RecipeId recipe;
        RunServices services;
        // Unset outputs retain Kind == ArtifactKind::Invalid.
        std::vector<Artifact> outputs;
        std::vector<Diagnostic> diagnostics;
        std::atomic<StopState> stop{ StopState::NotRequested };
        std::atomic<float> progress{ 0.0f };
    };
}

#endif // !DIAMOND_DOGS_CC_EXECUTOR_TYPES_HPP
