#pragma once
#ifndef DIAMOND_DOGS_LOOM_PASS_BUILDERS_HPP
#define DIAMOND_DOGS_LOOM_PASS_BUILDERS_HPP
#include "Declarations.hpp"
#include "LoomKeys.hpp"
#include "PassStatements.hpp"
#include "utility/Delegate.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <source_location>
#include <string>
#include <span>
#include <string_view>

namespace loom
{

    struct PassRecord;
    class GraphBuilder;
    class SequenceBuilder;
    class PathBuilder;

    // What every pass builder has: the record, and its place among the anchors. Every call records; none checks or
    // fails (Freeze judges). Only GraphBuilder and SequenceBuilder can make a builder, so a builder cannot exist
    // outside an Add* call.
    class PassBuilder
    {
    public:
        PassBuilder(const PassBuilder&) = delete;
        PassBuilder& operator=(const PassBuilder&) = delete;
        PassBuilder(PassBuilder&&) = delete;
        PassBuilder& operator=(PassBuilder&&) = delete;

        void After(AnchorKey anchor, std::source_location where = std::source_location::current());
        void Before(AnchorKey anchor, std::source_location where = std::source_location::current());

    protected:
        // Each final builder sets the record's PassKind in its own constructor.
        PassBuilder(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, std::source_location where);
        // Not virtual: nothing destroys a builder through a base pointer. Defined in the .cpp, where PassRecord is complete.
        ~PassBuilder();

        std::unique_ptr<PassRecord> record;

    private:
        friend class GraphBuilder;
        friend class SequenceBuilder;
        friend class PathBuilder;

        // Hands the finished record to the committer. The builder is empty afterwards.
        [[nodiscard]] std::unique_ptr<PassRecord> takeRecord() noexcept;
    };

    // What a pass with a shader adds: pins, binds and params. Dispatch and draw passes share these.
    class ShaderPassBuilder : public PassBuilder
    {
    public:
        // A pass pin refines a graph pin on the same axis (S9, G6).
        void Pin(std::string_view axis_name, AxisValue axis_value,
                 std::source_location where = std::source_location::current());

        void Bind(std::string_view binding_name, ResourceKey<Buffer> resource,
                  std::source_location where = std::source_location::current());
        void Bind(std::string_view binding_name, ResourceKey<Buffer> resource, AccessModifier access,
                  std::source_location where = std::source_location::current());
        void Bind(std::string_view binding_name, ResourceKey<Image> resource,
                  std::source_location where = std::source_location::current());
        void Bind(std::string_view binding_name, ResourceKey<Image> resource, AccessModifier access,
                  std::source_location where = std::source_location::current());
        void Bind(std::string_view binding_name, ResourceKey<Sampler> resource,
                  std::source_location where = std::source_location::current());

        // Binds a sampled texture array (Texture2D[N]) to one image per element; the element count must equal N
        // (LM312). The pass reads each element that is recordable. An element that is not (an import not supplied
        // yet, an image still in creation) gets the filler's descriptor and does not stop the pass. The filler is a
        // normal read: the pass waits for it. The elements and the filler are whole images (LM118 for a view).
        void BindArray(std::string_view binding_name, std::span<const ResourceKey<Image>> elements,
                       ResourceKey<Image> filler, std::source_location where = std::source_location::current());

        // Declares the graph images that the shader can find through descriptor handles in a buffer, which Loom cannot
        // see. Each one is a sampled read, so its writers run first and it has its barrier. An image that does not exist
        // yet does not stop the pass and gets no barrier: put its handle in the buffer only when Graph::ImageOf returns
        // it. A texture that no pass writes needs no declaration. Each image is whole (LM118 for a view), and has one
        // object for the life of the graph or of its Supply: no history ring, and no OfTarget extent (LM128).
        void ReadsByHandle(std::span<const ResourceKey<Image>> images,
                           std::source_location where = std::source_location::current());

        // Binds each name to the key named <prefix><name>, where the prefix is the sequence's
        // (SequenceBuilder::SetBindPrefix) and empty outside a sequence. Pass the generated ep::Bindings or
        // ep::SomeVariantsBindings, or a list. Freeze resolves the names, so declaration order does not matter: a name
        // with no key is LM103. An explicit Bind of the same binding wins, in either order; LM119 notes one that names
        // the key BindByName would have found.
        void BindByName(std::span<const std::string_view> binding_names,
                        std::source_location where = std::source_location::current());

        // Reads the history slot: last frame's contents (R4).
        void BindPrevious(std::string_view binding_name, ResourceKey<Buffer> resource,
                          std::source_location where = std::source_location::current());
        void BindPrevious(std::string_view binding_name, ResourceKey<Image> resource,
                          std::source_location where = std::source_location::current());

        // Reads the contents the resource has when the frame starts, before any pass of this frame writes it: the
        // read of an in-place update. Order puts this pass before every writer of the resource. The resource must
        // have contents at frame start: an import, an upload, or a writer whose run policy is not EveryFrame (LM506).
        void BindFrameStart(std::string_view binding_name, ResourceKey<Buffer> resource,
                            std::source_location where = std::source_location::current());
        void BindFrameStart(std::string_view binding_name, ResourceKey<Image> resource,
                            std::source_location where = std::source_location::current());

        // The entry point constants (G8). T's size and alignment go into the record for the LM305 and LM704 checks.
        template<typename T>
        void Params(ParamsKey<T> params, std::source_location where = std::source_location::current())
        {
            addParams(params.ToRef(), static_cast<uint32_t>(sizeof(T)), static_cast<uint32_t>(alignof(T)), where);
        }

        // Entry point constants that never change: Loom keeps a copy of `value` and writes it to the pass's constants,
        // with no Graph::Set. For the values that depend only on an AddIterated index (a jump step, a level). A pass
        // has either Params or StaticParams (LM113), and T must fit the constants as for Params (LM305).
        template<typename T>
        void StaticParams(const T& value, std::source_location where = std::source_location::current())
        {
            static_assert(std::is_trivially_copyable_v<T>, "StaticParams copies the bytes of its value");
            addStaticParams(std::as_bytes(std::span{ &value, 1u }), static_cast<uint32_t>(alignof(T)), where);
        }

        // The GPU runs the pass only when the 32-bit value at byte_offset in `predicate` matches `sense`, read when the
        // pass starts (Vulkan conditional rendering). An earlier pass of the frame writes the value, so the GPU decides
        // and the CPU never waits. The CPU still counts the pass as run: what a skipped pass would write keeps its old
        // contents. byte_offset is a multiple of 4 (LM109). One RunIf per pass, its own or a group's (LM113). The device
        // needs the ConditionalRendering capability.
        void RunIf(ResourceKey<Buffer> predicate, int64_t byte_offset, PredicateSense sense,
                   std::source_location where = std::source_location::current());

    protected:
        using PassBuilder::PassBuilder;
        ~ShaderPassBuilder() = default;

    private:
        friend class SequenceBuilder;

        void addParams(KeyRef params, uint32_t byte_size, uint32_t alignment, std::source_location where);
        void addStaticParams(std::span<const std::byte> bytes, uint32_t alignment, std::source_location where);

        std::string bindPrefix;
    };

    // The builder an AddDispatch lambda receives.
    class DispatchBuilder final : public ShaderPassBuilder
    {
    public:
        ~DispatchBuilder() = default;

        void Shader(std::string_view module_name, std::string_view entry_point,
                    std::source_location where = std::source_location::current());

        void DispatchThreadsOver(ResourceKey<Image> resource,
                                 std::source_location where = std::source_location::current());
        void DispatchThreads(int32_t x, int32_t y, int32_t z,
                             std::source_location where = std::source_location::current());
        void DispatchIndirect(ResourceKey<Buffer> arguments,
                              std::source_location where = std::source_location::current());
        // One argument buffer can hold several dispatches. byte_offset is a multiple of 4 (LM109).
        void DispatchIndirect(ResourceKey<Buffer> arguments, int64_t byte_offset,
                              std::source_location where = std::source_location::current());

    private:
        friend class GraphBuilder;
        friend class SequenceBuilder;
        friend class PathBuilder;

        DispatchBuilder(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, std::source_location where);
    };

    // The builder an AddDraw lambda receives. Color target formats come from the images; Layout checks them against
    // the fragment shader's outputs (LM602).
    class DrawBuilder final : public ShaderPassBuilder
    {
    public:
        ~DrawBuilder() = default;

        // An empty fragment entry point is a depth-only draw.
        void Shaders(std::string_view module_name, std::string_view vertex_entry_point,
                     std::string_view fragment_entry_point,
                     std::source_location where = std::source_location::current());
        // A mesh draw: an optional task stage (empty for none), a mesh stage, and a fragment stage (empty for a
        // depth-only draw). It takes one of the DrawMeshTasks forms, and no vertex or index buffer (LM123). The device
        // needs the MeshShader capability.
        void MeshShaders(std::string_view module_name, std::string_view task_entry_point,
                         std::string_view mesh_entry_point, std::string_view fragment_entry_point,
                         std::source_location where = std::source_location::current());

        void Color(int32_t slot, ResourceKey<Image> target, ColorLoad load, AttachmentStore store, BlendMode blend,
                   std::source_location where = std::source_location::current());
        void Color(int32_t slot, FrameTargetKey target, ColorLoad load, AttachmentStore store, BlendMode blend,
                   std::source_location where = std::source_location::current());
        // Compare Always with DepthWrite::Disabled turns the depth test off.
        void Depth(ResourceKey<Image> target, DepthLoad load, AttachmentStore store, CompareOp compare,
                   DepthWrite write, std::source_location where = std::source_location::current());
        // Optional: without it, the draw uses RasterState's defaults.
        void Raster(const RasterState& state, std::source_location where = std::source_location::current());

        void VertexBuffer(int32_t slot, ResourceKey<Buffer> buffer,
                          std::source_location where = std::source_location::current());
        void IndexBuffer(ResourceKey<Buffer> buffer, IndexType type,
                         std::source_location where = std::source_location::current());

        void Draw(int32_t vertex_count, int32_t instance_count, int32_t first_vertex, int32_t first_instance,
                  std::source_location where = std::source_location::current());
        void DrawIndexed(int32_t index_count, int32_t instance_count, int32_t first_index, int32_t vertex_offset,
                         int32_t first_instance, std::source_location where = std::source_location::current());
        // Indexed when the pass has an IndexBuffer statement. One draw: 16 bytes of arguments, or 20 when indexed.
        void DrawIndirect(ResourceKey<Buffer> arguments,
                          std::source_location where = std::source_location::current());
        // One argument buffer can hold several draws. byte_offset is a multiple of 4 (LM109).
        void DrawIndirect(ResourceKey<Buffer> arguments, int64_t byte_offset,
                          std::source_location where = std::source_location::current());
        // Up to max_draws draws, packed tightly from byte_offset; the GPU reads the real count, a uint32, from `count`
        // at count_offset (GPU-driven culling writes it). Both offsets are multiples of 4, and max_draws is at least 1
        // (LM109). A device without drawIndirectCount falls back through a path list (step 7 Q5).
        void DrawIndirectCount(ResourceKey<Buffer> arguments, int64_t byte_offset, ResourceKey<Buffer> count,
                               int64_t count_offset, int32_t max_draws,
                               std::source_location where = std::source_location::current());

        // The mesh draw forms, for MeshShaders only. The counts are workgroups of the first stage: the task stage, or
        // the mesh stage when there is none. Layout checks them against the device (LM601).
        void DrawMeshTasks(int32_t group_count_x, int32_t group_count_y, int32_t group_count_z,
                           std::source_location where = std::source_location::current());
        // 12 bytes of arguments per draw (three uint32 group counts). byte_offset is a multiple of 4 (LM109).
        void DrawMeshTasksIndirect(ResourceKey<Buffer> arguments, int64_t byte_offset,
                                   std::source_location where = std::source_location::current());
        // As DrawIndirectCount, with 12-byte arguments
        void DrawMeshTasksIndirectCount(ResourceKey<Buffer> arguments, int64_t byte_offset, ResourceKey<Buffer> count,
                                        int64_t count_offset, int32_t max_draws,
                                        std::source_location where = std::source_location::current());

    private:
        friend class GraphBuilder;
        friend class SequenceBuilder;
        friend class PathBuilder;

        DrawBuilder(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, std::source_location where);
    };

    // The builder an AddRecord lambda receives. Loom cannot see into the callback, so every resource it touches must be
    // a Uses statement: Order computes the pass's hazards from those alone (Q1).
    class RecordBuilder final : public PassBuilder
    {
    public:
        ~RecordBuilder() = default;

        void Uses(ResourceKey<Buffer> resource, ResourceAccess access, BufferUse use,
                  std::source_location where = std::source_location::current());
        void Uses(ResourceKey<Image> resource, ResourceAccess access, ImageUse use,
                  std::source_location where = std::source_location::current());
        void Uses(FrameTargetKey target, ResourceAccess access, ImageUse use,
                  std::source_location where = std::source_location::current());

        // The delegate does not own its object, so the object must outlive the compiled graph.
        void Record(Delegate<void(RecordContext&)> callback,
                    std::source_location where = std::source_location::current());

    private:
        friend class GraphBuilder;
        friend class SequenceBuilder;
        friend class PathBuilder;

        RecordBuilder(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, std::source_location where);
    };

}

#endif // !DIAMOND_DOGS_LOOM_PASS_BUILDERS_HPP
