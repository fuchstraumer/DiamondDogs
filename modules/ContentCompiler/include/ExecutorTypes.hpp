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
#include <string>
#include <vector>

namespace foundation
{
    class WorkerThreads;
}

namespace cc
{
    class ArtifactTable;
    class ScratchFolder;
    class SourceTable;
    class ToolTable;
    struct ChildProcessRules;
    // Defined in content_compiler_gpu; the CPU core passes this pointer through opaquely.
    class GpuBatch;

    // The GPU side uses a Value again after the artifact is gone, with another Generation.
    struct GpuArtifactId
    {
        uint32_t Value{ 0 };
        uint32_t Generation{ 0 };

        [[nodiscard]] constexpr bool IsValid() const noexcept
        {
            return Value != 0;
        }

        friend constexpr bool operator==(const GpuArtifactId&, const GpuArtifactId&) noexcept = default;
    };

    // Hears what became of each run that returned KindStatus::Recorded. The Executor implements it.
    class GpuRunListener
    {
    public:
        // The GPU has the work, or will never get it: then problems says why. Report a run after the runs it reads from.
        virtual void OnRecordedRunEnded(RecipeId recipe, bool submitted, std::span<const Diagnostic> problems) = 0;
        // The GPU has finished the work of a submitted run, so the memory that the run stated is free again.
        virtual void OnGpuWorkFinished(RecipeId recipe) = 0;

    protected:
        GpuRunListener() = default;
        ~GpuRunListener() = default;
        GpuRunListener(const GpuRunListener&) = default;
        GpuRunListener& operator=(const GpuRunListener&) = default;
        GpuRunListener(GpuRunListener&&) = default;
        GpuRunListener& operator=(GpuRunListener&&) = default;
    };

    // The GPU side as the core sees it, so that the core needs no RHI and no Loom.
    class GpuArtifactOwner
    {
    public:
        virtual void ReleaseGpuArtifact(GpuArtifactId artifact) = 0;
        // The recipe was freed. Its id is never used again.
        virtual void ForgetRecipe(RecipeId recipe) = 0;
        // Called with null before the listener goes.
        virtual void ReportRunsTo(GpuRunListener* listener) = 0;
        // The GPU memory that runs may use together now, or 0 if nobody knows.
        [[nodiscard]] virtual uint64_t AvailableGpuBytes() const = 0;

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
        // The run was refused: see Executor::ResetBrokenKind(). All refused rows of a kind share one Failure.
        KindBroken,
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
        // Every output is set, and the GPU does not have the work yet. The GPU side reports the end of the run.
        Recorded,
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
        const ToolTable* Tools{ nullptr };
        ScratchFolder* Scratch{ nullptr };
        // Null when the kind starts no child process.
        const ChildProcessRules* ChildProcess{ nullptr };
        // What RamBytes() of the kind returned for this run.
        uint64_t StatedRamBytes{ 0 };
        // Set by the executor, and read by workers. Null when the kind starts no child process.
        const std::atomic<bool>* KindIsBroken{ nullptr };
    };

    class Context
    {
    public:
        Context(int32_t output_count, RecipeId recipe, const RunServices& services);

        [[nodiscard]] RecipeId Recipe() const noexcept;
        [[nodiscard]] GpuBatch* Gpu() const noexcept;
        [[nodiscard]] const SourceTable* Sources() const noexcept;
        // Worker lambdas may read captured params/artifacts and call StopRequested()/SetProgress() only;
        // all other Context and Inputs methods belong to the executor thread.
        [[nodiscard]] foundation::WorkerThreads* Workers() const noexcept;
        [[nodiscard]] const ToolTable* Tools() const noexcept;
        [[nodiscard]] const RunServices& Services() const noexcept;

        void SetOutput(int32_t output, Artifact artifact);
        void Report(Diagnostic diagnostic);

        // Thread-safe. Sticky once true so a worker cannot exit partially and still cache Succeeded.
        [[nodiscard]] bool StopRequested() noexcept;
        // Thread-safe. Clamps to [0, 1]; NaN maps to 0.
        void SetProgress(float value) noexcept;

        // RunTool() calls these two on the executor thread. A refused run fails with ContentErrorCode::KindBroken.
        void NoteChildCrash() noexcept;
        void NoteRefusal() noexcept;
        [[nodiscard]] bool SawChildCrash() const noexcept;
        [[nodiscard]] bool WasRefused() const noexcept;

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

        RecipeId recipe;
        RunServices services;
        // Unset outputs retain Kind == ArtifactKind::Invalid.
        std::vector<Artifact> outputs;
        std::vector<Diagnostic> diagnostics;
        std::atomic<StopState> stop{ StopState::NotRequested };
        std::atomic<float> progress{ 0.0f };
        bool sawChildCrash{ false };
        bool wasRefused{ false };
    };

    /** @brief Reports an error diagnostic on context and returns KindStatus::Failed. */
    [[nodiscard]] KindResult FailRun(Context& context, std::string message);

    /** @brief Reports a coded error diagnostic with field path on context and returns KindStatus::Failed. */
    [[nodiscard]] KindResult FailRun(Context& context,
                                     DiagnosticCode code,
                                     std::string field_path,
                                     std::string message);

    /** @brief Returns KindStatus::Succeeded. */
    [[nodiscard]] constexpr KindResult SucceedRun() noexcept
    {
        return KindResult{ .Status = KindStatus::Succeeded };
    }
}

#endif // !DIAMOND_DOGS_CC_EXECUTOR_TYPES_HPP
