#include "Inspector.hpp"
#include "UiFrame.hpp"
#include "ImGuiModule.hpp"
#include "UiControls.hpp"
#include "UiLayout.hpp"
#include "UiText.hpp"
#include "Remap.hpp"
#include "Rotation.hpp"
#include "containers/SmallVector.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "reflect/Describe.hpp"
#include "reflect/ValueAccess.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace
{
    [[nodiscard]] bool HasActiveImGuiWindow() noexcept;
    [[nodiscard]] bool IsContextReadOnly(const dd::ui::DrawContext& context) noexcept;
    void PushPathId(std::string_view path) noexcept;
    void CopyNullTerminated(std::string_view source, foundation::SmallVector<char, 128>& out) noexcept;
    void CopySmallFormat(std::string_view source,
                         const char* fallback,
                         foundation::SmallVector<char, 64>& out) noexcept;
    [[nodiscard]] std::string_view LeafLabel(const dd::ui::DrawContext& context) noexcept;
    [[nodiscard]] std::string BuildChildPath(std::string_view prefix, std::string_view field_name);
    [[nodiscard]] std::string BuildIndexPath(std::string_view prefix, int64_t index);
    void EmitPathScalarProposal(const dd::ui::DrawContext& context,
                                std::string_view path,
                                dd::ui::OwnedScalarValue value,
                                dd::ui::CommitKind commit);

    struct NumericBounds
    {
        bool HasFiniteBounds{ false };
        double Min{ 0.0 };
        double Max{ 0.0 };
        bool HasClampBounds{ false };
        double ClampMin{ 0.0 };
        double ClampMax{ 0.0 };
        bool Logarithmic{ false };
    };

    [[nodiscard]] NumericBounds ResolveNumericBounds(
        const foundation::reflect::FieldMetadata* metadata) noexcept;
    [[nodiscard]] ImGuiDataType IntegerImGuiType(const foundation::reflect::TypeInfo& type) noexcept;
    [[nodiscard]] int64_t ReadInt64FromStorage(const foundation::reflect::TypeInfo& type,
                                               uint64_t storage) noexcept;
    [[nodiscard]] uint64_t WriteBitsToStorage(const foundation::reflect::TypeInfo& type,
                                              int64_t bits) noexcept;
    [[nodiscard]] dd::ui::OwnedScalarValue MakeOwnedInteger(const foundation::reflect::TypeInfo& type,
                                                            uint64_t storage) noexcept;
    void DrawFieldDecoration(const dd::ui::DrawContext& context, std::string_view path);

    template<typename Integer>
    [[nodiscard]] int64_t ReadTypedFromStorage(uint64_t storage) noexcept
    {
        Integer val = 0;
        std::memcpy(&val, &storage, sizeof(val));
        return static_cast<int64_t>(val);
    }

    template<typename Integer>
    [[nodiscard]] uint64_t WriteTypedToStorage(int64_t bits) noexcept
    {
        uint64_t storage = 0u;
        const Integer val = static_cast<Integer>(bits);
        std::memcpy(&storage, &val, sizeof(val));
        return storage;
    }

    template<typename EntryList>
    void UpsertRegistryEntry(EntryList& entries, std::string_view key, dd::ui::ErasedDrawerFn drawer)
    {
        if (key.empty())
        {
            return;
        }

        for (auto& entry : entries)
        {
            if (entry.Key == key)
            {
                entry.Drawer = drawer;
                return;
            }
        }

        entries.push_back(typename EntryList::value_type{ std::string{ key }, drawer });
    }

    template<typename EntryList>
    [[nodiscard]] dd::ui::ErasedDrawerFn FindRegistryEntry(const EntryList& entries,
                                                           std::string_view key) noexcept
    {
        if (key.empty())
        {
            return nullptr;
        }

        for (const auto& entry : entries)
        {
            if (entry.Key == key)
            {
                return entry.Drawer;
            }
        }

        return nullptr;
    }

    void DrawBool(const dd::ui::DrawContext& context,
                  const foundation::reflect::TypeInfo& type,
                  const void* value);
    void DrawInt(const dd::ui::DrawContext& context,
                 const foundation::reflect::TypeInfo& type,
                 const void* value);
    void DrawIntRow(const dd::ui::DrawContext& context,
                    const foundation::reflect::TypeInfo& type,
                    const void* value,
                    bool has_dice);
    void DrawWideUnsigned(const dd::ui::DrawContext& context,
                          const foundation::reflect::TypeInfo& type,
                          const void* value);
    void DrawFloat(const dd::ui::DrawContext& context,
                   const foundation::reflect::TypeInfo& type,
                   const void* value);
    void DrawString(const dd::ui::DrawContext& context,
                    const foundation::reflect::TypeInfo& type,
                    const void* value);
    void DrawEnum(const dd::ui::DrawContext& context,
                  const foundation::reflect::TypeInfo& type,
                  const void* value);
    void DrawStruct(const dd::ui::DrawContext& context,
                    const foundation::reflect::TypeInfo& type,
                    const void* value);
    void DrawStructFields(const dd::ui::DrawContext& context,
                          const foundation::reflect::TypeInfo& type,
                          const void* value);
    void DrawCompactSequenceScalar(const dd::ui::DrawContext& context,
                                   const foundation::reflect::TypeInfo& elem_type,
                                   const void* elem_value,
                                   int64_t index,
                                   bool read_only);
    // a struct of 2 to 4 floats, for example a point: a list of them takes one row for each
    [[nodiscard]] bool IsFloatTuple(const foundation::reflect::TypeInfo& type) noexcept;
    void DrawFloatTuple(const dd::ui::DrawContext& context,
                        const foundation::reflect::TypeInfo& type,
                        const void* value);
    void DrawElementCount(const dd::ui::DrawContext& context, int64_t count);
    void DrawSequence(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value);
    void DrawOptional(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value);
    void DrawVariant(const dd::ui::DrawContext& context,
                     const foundation::reflect::TypeInfo& type,
                     const void* value);

    void DrawAngleSliderTag(const dd::ui::DrawContext& context,
                            const foundation::reflect::TypeInfo& type,
                            const void* value);
    void DrawPercentTag(const dd::ui::DrawContext& context,
                        const foundation::reflect::TypeInfo& type,
                        const void* value);
    void DrawSeedTag(const dd::ui::DrawContext& context,
                     const foundation::reflect::TypeInfo& type,
                     const void* value);
    void DrawPowerOfTwoTag(const dd::ui::DrawContext& context,
                           const foundation::reflect::TypeInfo& type,
                           const void* value);
    struct FloatRowStyle;
    void DrawFloatTag(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value,
                      const FloatRowStyle& style);
    void DrawColorTag(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value,
                      bool has_alpha);
    void DrawColorRgbTag(const dd::ui::DrawContext& context,
                         const foundation::reflect::TypeInfo& type,
                         const void* value);
    void DrawColorRgbaTag(const dd::ui::DrawContext& context,
                          const foundation::reflect::TypeInfo& type,
                          const void* value);
    // a color that is a struct of three floats, linear in the data and shown in sRGB
    void DrawColorStruct(const dd::ui::DrawContext& context,
                         const foundation::reflect::TypeInfo& type,
                         const void* value);
    // four floats (x, y, z, w) shown as degrees
    void DrawQuaternionTag(const dd::ui::DrawContext& context,
                           const foundation::reflect::TypeInfo& type,
                           const void* value);
    // the IEC 61966-2-1 curve
    [[nodiscard]] float SrgbFromLinear(float linear) noexcept;
    [[nodiscard]] float LinearFromSrgb(float encoded) noexcept;
    // the thin bar that marks the axis of an x, y or z field. 0 for other names
    [[nodiscard]] uint32_t AxisColor(std::string_view name) noexcept;
    void DrawAxisMark(uint32_t color) noexcept;
    // the text of a type's name without its namespace, for example "Static mesh payload"
    [[nodiscard]] std::string TypeLabel(std::string_view type_name);
    void EmitJson(const dd::ui::DrawContext& context, std::string json, dd::ui::CommitKind commit);

    // how a float row shows its value: percent rows scale by 100, angle rows fall back to -180 to 180
    struct FloatRowStyle
    {
        double DisplayScale{ 1.0 };
        std::string_view Unit{};
        std::string_view Format{};
        bool HasFallbackBounds{ false };
        double FallbackMin{ 0.0 };
        double FallbackMax{ 0.0 };
    };

    [[nodiscard]] dd::ui::RowSpec MakeRowSpec(const dd::ui::DrawContext& context,
                                              const foundation::reflect::TypeInfo& type,
                                              const void* value,
                                              float height);
    [[nodiscard]] bool DiffersFromDefault(const foundation::reflect::TypeInfo& type,
                                          const void* value,
                                          const void* default_value) noexcept;
    [[nodiscard]] std::string CopyValueText(const foundation::reflect::TypeInfo& type, const void* value);
    [[nodiscard]] std::optional<dd::ui::OwnedScalarValue> DefaultScalar(const foundation::reflect::TypeInfo& type,
                                                                        const void* default_value);
    [[nodiscard]] bool DrawRowMenu(const dd::ui::DrawContext& context,
                                   const dd::ui::PropertyRow& row,
                                   std::string_view copy_text,
                                   bool can_reset);
    void EmitReset(const dd::ui::DrawContext& context, const foundation::reflect::TypeInfo& type);
    [[nodiscard]] uint32_t RowTint(std::string_view tint_name);
    void DrawFloatRow(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value,
                      const FloatRowStyle& style);
    [[nodiscard]] bool SkippedByInspector(const foundation::reflect::FieldInfo& field) noexcept;
    void DrawOneField(const dd::ui::DrawContext& context,
                      const foundation::reflect::FieldInfo& field,
                      const void* value);
    void DrawDecorationNotes(bool numeric, const dd::ui::FieldDecoration* decoration);
    void DrawRemapRow(const dd::ui::DrawContext& context, const dd::ui::Remap& remap, const void* object);
    void CopyUpperCase(std::string_view source, foundation::SmallVector<char, 128>& out) noexcept;
}

namespace dd::ui
{
    void DrawContext::DrawDefaultFields(const foundation::reflect::TypeInfo& type,
                                        const void* object,
                                        FieldDecorator decorator) const
    {
        if (object == nullptr || type.Kind != foundation::reflect::TypeKind::Struct)
        {
            return;
        }

        const DrawContext childContext
        {
            .Owner = Owner,
            .Proposals = Proposals,
            .TargetId = TargetId,
            .FieldPath = FieldPath,
            .Metadata = Metadata,
            .ReadOnly = ReadOnly,
            .Decorator = decorator,
            .Default = Default,
            .Decoration = nullptr,
        };
        DrawStructFields(childContext, type, object);
    }

    void DrawContext::EmitScalarProposal(OwnedScalarValue value, CommitKind commit) const
    {
        if (IsContextReadOnly(*this))
        {
            return;
        }

        Proposals.Push(EditProposal
        {
            .TargetId = TargetId,
            .Path = std::string{ FieldPath },
            .Op = ProposalOp::SetScalar,
            .Commit = commit,
            .Value = std::move(value),
            .IntArgument = 0,
        });
    }

    void DrawContext::EmitOpProposal(ProposalOp op, int64_t int_argument, CommitKind commit) const
    {
        if (IsContextReadOnly(*this))
        {
            return;
        }

        Proposals.Push(EditProposal
        {
            .TargetId = TargetId,
            .Path = std::string{ FieldPath },
            .Op = op,
            .Commit = commit,
            .Value = {},
            .IntArgument = int_argument,
        });
    }

    WidgetRegistry::WidgetRegistry() = default;
    WidgetRegistry::~WidgetRegistry() = default;

    void WidgetRegistry::RegisterTag(std::string_view tag, ErasedDrawerFn drawer)
    {
        UpsertRegistryEntry(tagDrawers, tag, drawer);
    }

    void WidgetRegistry::RegisterTypeName(std::string_view type_name, ErasedDrawerFn drawer)
    {
        UpsertRegistryEntry(typeNameDrawers, type_name, drawer);
    }

    void WidgetRegistry::RegisterBuiltins()
    {
        RegisterTag("AngleSlider", &DrawAngleSliderTag);
        RegisterTag("ColorRgb", &DrawColorRgbTag);
        RegisterTag("ColorRgba", &DrawColorRgbaTag);
        RegisterTag("Percent", &DrawPercentTag);
        RegisterTag("PowerOfTwo", &DrawPowerOfTwoTag);
        RegisterTag("Quaternion", &DrawQuaternionTag);
        RegisterTag("Seed", &DrawSeedTag);
    }

    RemapRegistry& WidgetRegistry::Remaps() noexcept
    {
        return remaps;
    }

    const RemapRegistry& WidgetRegistry::Remaps() const noexcept
    {
        return remaps;
    }

    ErasedDrawerFn WidgetRegistry::Resolve(const foundation::reflect::TypeInfo& type,
                                           const foundation::reflect::FieldMetadata* metadata) const noexcept
    {
        if (metadata != nullptr && !metadata->Ui.Widget.empty())
        {
            const ErasedDrawerFn tagDrawer = FindRegistryEntry(tagDrawers, metadata->Ui.Widget);

            if (tagDrawer != nullptr)
            {
                return tagDrawer;
            }
        }

        if (!type.UiWidget.empty())
        {
            const ErasedDrawerFn typeTagDrawer = FindRegistryEntry(tagDrawers, type.UiWidget);

            if (typeTagDrawer != nullptr)
            {
                return typeTagDrawer;
            }
        }

        if (!type.Name.empty())
        {
            const ErasedDrawerFn namedDrawer = FindRegistryEntry(typeNameDrawers, type.Name);

            if (namedDrawer != nullptr)
            {
                return namedDrawer;
            }
        }

        return ResolveKindFallback(type.Kind);
    }

    ErasedDrawerFn WidgetRegistry::ResolveKindFallback(foundation::reflect::TypeKind kind) const noexcept
    {
        switch (kind)
        {
        case foundation::reflect::TypeKind::Bool:
            return &DrawBool;
        case foundation::reflect::TypeKind::Int:
            return &DrawInt;
        case foundation::reflect::TypeKind::Float32:
        case foundation::reflect::TypeKind::Float64:
            return &DrawFloat;
        case foundation::reflect::TypeKind::String:
            return &DrawString;
        case foundation::reflect::TypeKind::Enum:
            return &DrawEnum;
        case foundation::reflect::TypeKind::Struct:
            return &DrawStruct;
        case foundation::reflect::TypeKind::Sequence:
            return &DrawSequence;
        case foundation::reflect::TypeKind::Optional:
            return &DrawOptional;
        case foundation::reflect::TypeKind::Variant:
            return &DrawVariant;
        case foundation::reflect::TypeKind::Invalid:
            return nullptr;
        }

        return nullptr;
    }

    Inspector::Inspector(const WidgetRegistry& registry) : registry{ registry }
    {}

    const WidgetRegistry& Inspector::Registry() const noexcept
    {
        return registry;
    }

    void Inspector::DrawErased(uint64_t target_id,
                               std::string_view root_label,
                               const foundation::reflect::TypeInfo& type,
                               const void* object,
                               const void* defaults,
                               EditProposalSink& proposals,
                               FieldDecorator decorator) const
    {
        if (object == nullptr || type.Kind == foundation::reflect::TypeKind::Invalid
            || !HasActiveImGuiWindow())
        {
            return;
        }

        if (!root_label.empty())
        {
            DrawSectionHeader(root_label);
        }

        const int rootIdSeed = static_cast<int>(target_id ^ (target_id >> 32));
        ImGui::PushID(rootIdSeed);

        if (!root_label.empty())
        {
            PushPathId(root_label);
        }

        const DrawContext rootContext
        {
            .Owner = *this,
            .Proposals = proposals,
            .TargetId = target_id,
            .FieldPath = std::string_view{},
            .Metadata = nullptr,
            .ReadOnly = false,
            .Decorator = decorator,
            .Default = defaults,
            .Decoration = nullptr,
        };

        const ErasedDrawerFn drawer = registry.Resolve(type, nullptr);

        if (drawer != nullptr)
        {
            drawer(rootContext, type, object);
        }

        if (!root_label.empty())
        {
            ImGui::PopID();
        }

        ImGui::PopID();
    }
}

namespace
{
    bool HasActiveImGuiWindow() noexcept
    {
        return ImGui::GetCurrentContext() != nullptr && ImGui::GetCurrentWindowRead() != nullptr;
    }

    bool IsContextReadOnly(const dd::ui::DrawContext& context) noexcept
    {
        return context.ReadOnly || (context.Metadata != nullptr && context.Metadata->ReadOnly);
    }

    void PushPathId(std::string_view path) noexcept
    {
        if (path.empty())
        {
            ImGui::PushID("##root");
            return;
        }

        ImGui::PushID(path.data(), path.data() + path.size());
    }

    void CopyNullTerminated(std::string_view source, foundation::SmallVector<char, 128>& out) noexcept
    {
        out.clear();
        const size_t maxChars = 127;
        const size_t count = std::min(source.size(), maxChars);
        out.resize(count + 1, '\0');

        if (count > 0)
        {
            std::memcpy(out.data(), source.data(), count);
        }

        out[count] = '\0';
    }

    void CopySmallFormat(std::string_view source,
                         const char* fallback,
                         foundation::SmallVector<char, 64>& out) noexcept
    {
        const std::string_view chosen = source.empty() ? std::string_view{ fallback } : source;
        out.clear();
        const size_t maxChars = 63;
        const size_t count = std::min(chosen.size(), maxChars);
        out.resize(count + 1, '\0');

        if (count > 0)
        {
            std::memcpy(out.data(), chosen.data(), count);
        }

        out[count] = '\0';
    }

    std::string_view LeafLabel(const dd::ui::DrawContext& context) noexcept
    {
        if (!context.Label.empty())
        {
            return context.Label;
        }

        if (!context.FieldPath.empty() && context.FieldPath.back() == ']')
        {
            const size_t openBracket = context.FieldPath.rfind('[');

            if (openBracket != std::string_view::npos)
            {
                return context.FieldPath.substr(openBracket);
            }
        }

        if (context.Metadata != nullptr && !context.Metadata->Ui.Label.empty())
        {
            return context.Metadata->Ui.Label;
        }

        const size_t dot = context.FieldPath.rfind('.');

        if (dot != std::string_view::npos)
        {
            return context.FieldPath.substr(dot + 1);
        }

        return context.FieldPath;
    }

    std::string BuildChildPath(std::string_view prefix, std::string_view field_name)
    {
        if (prefix.empty())
        {
            return std::string{ field_name };
        }

        return std::format("{}.{}", prefix, field_name);
    }

    std::string BuildIndexPath(std::string_view prefix, int64_t index)
    {
        return std::format("{}[{}]", prefix, index);
    }

    void EmitPathScalarProposal(const dd::ui::DrawContext& context,
                                std::string_view path,
                                dd::ui::OwnedScalarValue value,
                                dd::ui::CommitKind commit)
    {
        if (IsContextReadOnly(context))
        {
            return;
        }

        context.Proposals.Push(dd::ui::EditProposal
        {
            .TargetId = context.TargetId,
            .Path = std::string{ path },
            .Op = dd::ui::ProposalOp::SetScalar,
            .Commit = commit,
            .Value = std::move(value),
            .IntArgument = 0,
        });
    }

    NumericBounds ResolveNumericBounds(const foundation::reflect::FieldMetadata* metadata) noexcept
    {
        if (metadata == nullptr)
        {
            return NumericBounds{};
        }

        const bool isLogarithmic = metadata->Ui.Scale == foundation::reflect::UiScale::Logarithmic;
        bool hasRange = false;
        double rangeMin = 0.0;
        double rangeMax = 1.0;

        if (metadata->Range.has_value())
        {
            const double minVal = metadata->Range->Min;
            const double maxVal = metadata->Range->Max;

            if (std::isfinite(minVal) && std::isfinite(maxVal) && minVal < maxVal)
            {
                hasRange = true;
                rangeMin = minVal;
                rangeMax = maxVal;
            }
        }

        if (metadata->Ui.Slider.has_value())
        {
            const double minVal = metadata->Ui.Slider->Min;
            const double maxVal = metadata->Ui.Slider->Max;

            if (std::isfinite(minVal) && std::isfinite(maxVal) && minVal < maxVal)
            {
                return NumericBounds
                {
                    .HasFiniteBounds = true,
                    .Min = minVal,
                    .Max = maxVal,
                    .HasClampBounds = hasRange,
                    .ClampMin = rangeMin,
                    .ClampMax = rangeMax,
                    .Logarithmic = isLogarithmic,
                };
            }
        }

        if (hasRange)
        {
            return NumericBounds
            {
                .HasFiniteBounds = true,
                .Min = rangeMin,
                .Max = rangeMax,
                .HasClampBounds = true,
                .ClampMin = rangeMin,
                .ClampMax = rangeMax,
                .Logarithmic = isLogarithmic,
            };
        }

        return NumericBounds{};
    }

    ImGuiDataType IntegerImGuiType(const foundation::reflect::TypeInfo& type) noexcept
    {
        switch (type.IntegerWidthBytes)
        {
        case 1:
            return type.IntegerIsSigned ? ImGuiDataType_S8 : ImGuiDataType_U8;
        case 2:
            return type.IntegerIsSigned ? ImGuiDataType_S16 : ImGuiDataType_U16;
        case 4:
            return type.IntegerIsSigned ? ImGuiDataType_S32 : ImGuiDataType_U32;
        default:
            return type.IntegerIsSigned ? ImGuiDataType_S64 : ImGuiDataType_U64;
        }
    }

    int64_t ReadInt64FromStorage(const foundation::reflect::TypeInfo& type, uint64_t storage) noexcept
    {
        switch (type.IntegerWidthBytes)
        {
        case 1:
            return type.IntegerIsSigned ? ReadTypedFromStorage<int8_t>(storage)
                                        : ReadTypedFromStorage<uint8_t>(storage);
        case 2:
            return type.IntegerIsSigned ? ReadTypedFromStorage<int16_t>(storage)
                                        : ReadTypedFromStorage<uint16_t>(storage);
        case 4:
            return type.IntegerIsSigned ? ReadTypedFromStorage<int32_t>(storage)
                                        : ReadTypedFromStorage<uint32_t>(storage);
        default:
            return ReadTypedFromStorage<int64_t>(storage);
        }
    }

    uint64_t WriteBitsToStorage(const foundation::reflect::TypeInfo& type, int64_t bits) noexcept
    {
        switch (type.IntegerWidthBytes)
        {
        case 1:
            return WriteTypedToStorage<uint8_t>(bits);
        case 2:
            return WriteTypedToStorage<uint16_t>(bits);
        case 4:
            return WriteTypedToStorage<uint32_t>(bits);
        default:
            return WriteTypedToStorage<uint64_t>(bits);
        }
    }

    dd::ui::OwnedScalarValue MakeOwnedInteger(const foundation::reflect::TypeInfo& type,
                                              uint64_t storage) noexcept
    {
        if (type.IntegerIsSigned)
        {
            return ReadInt64FromStorage(type, storage);
        }

        if (type.IntegerWidthBytes == 8)
        {
            return storage;
        }

        return static_cast<uint64_t>(ReadInt64FromStorage(type, storage));
    }

    void DrawFieldDecoration(const dd::ui::DrawContext& context, std::string_view path)
    {
        if (context.Decorator.Callback == nullptr)
        {
            return;
        }

        const std::optional<dd::ui::FieldDecoration> decoration =
            context.Decorator.Callback(path, context.Decorator.UserData);

        if (!decoration.has_value())
        {
            return;
        }

        if (!decoration->SecondaryText.empty())
        {
            dd::ui::DrawNote(decoration->SecondaryText);
        }

        if (!decoration->HintText.empty())
        {
            dd::ui::DrawNote(decoration->HintText);
        }
    }

    dd::ui::RowSpec MakeRowSpec(const dd::ui::DrawContext& context,
                                const foundation::reflect::TypeInfo& type,
                                const void* value,
                                float height)
    {
        return dd::ui::RowSpec
        {
            .Label = LeafLabel(context),
            .Doc = context.Metadata != nullptr ? context.Metadata->Doc : std::string_view{},
            .Badge = context.Metadata != nullptr ? context.Metadata->Ui.Badge : std::string_view{},
            .Height = height,
            .NonDefault = DiffersFromDefault(type, value, context.Default),
        };
    }

    bool DiffersFromDefault(const foundation::reflect::TypeInfo& type,
                            const void* value,
                            const void* default_value) noexcept
    {
        if (value == nullptr || default_value == nullptr)
        {
            return false;
        }

        switch (type.Kind)
        {
        case foundation::reflect::TypeKind::Bool:
            return *static_cast<const bool*>(value) != *static_cast<const bool*>(default_value);
        case foundation::reflect::TypeKind::Int:
        case foundation::reflect::TypeKind::Enum:
            return foundation::reflect::ReadIntegerBits(type, value)
                   != foundation::reflect::ReadIntegerBits(type, default_value);
        case foundation::reflect::TypeKind::Float32:
            return *static_cast<const float*>(value) != *static_cast<const float*>(default_value);
        case foundation::reflect::TypeKind::Float64:
            return *static_cast<const double*>(value) != *static_cast<const double*>(default_value);
        case foundation::reflect::TypeKind::String:
            return type.ReadString != nullptr && type.ReadString(value) != type.ReadString(default_value);
        default:
            return false;
        }
    }

    std::string CopyValueText(const foundation::reflect::TypeInfo& type, const void* value)
    {
        if (value == nullptr)
        {
            return {};
        }

        switch (type.Kind)
        {
        case foundation::reflect::TypeKind::Bool:
            return *static_cast<const bool*>(value) ? "true" : "false";
        case foundation::reflect::TypeKind::Int:
            return std::format("{}", foundation::reflect::ReadIntegerBits(type, value));
        case foundation::reflect::TypeKind::Enum:
        {
            const foundation::reflect::EnumCaseInfo* found =
                foundation::reflect::FindEnumCase(type, foundation::reflect::ReadIntegerBits(type, value));
            return found != nullptr ? std::string{ found->Name } : std::string{};
        }
        case foundation::reflect::TypeKind::Float32:
            // shortest text that reads back to the same float
            return std::format("{}", *static_cast<const float*>(value));
        case foundation::reflect::TypeKind::Float64:
            return std::format("{}", *static_cast<const double*>(value));
        case foundation::reflect::TypeKind::String:
            return type.ReadString != nullptr ? std::string{ type.ReadString(value) } : std::string{};
        default:
            return {};
        }
    }

    std::optional<dd::ui::OwnedScalarValue> DefaultScalar(const foundation::reflect::TypeInfo& type,
                                                         const void* default_value)
    {
        if (default_value == nullptr)
        {
            return std::nullopt;
        }

        switch (type.Kind)
        {
        case foundation::reflect::TypeKind::Bool:
            return dd::ui::OwnedScalarValue{ *static_cast<const bool*>(default_value) };
        case foundation::reflect::TypeKind::Int:
            return MakeOwnedInteger(type,
                                    WriteBitsToStorage(type, foundation::reflect::ReadIntegerBits(type, default_value)));
        case foundation::reflect::TypeKind::Enum:
        {
            const foundation::reflect::EnumCaseInfo* found =
                foundation::reflect::FindEnumCase(type, foundation::reflect::ReadIntegerBits(type, default_value));

            if (found == nullptr)
            {
                return std::nullopt;
            }

            return dd::ui::OwnedScalarValue{ std::string{ found->Name } };
        }
        case foundation::reflect::TypeKind::Float32:
            return dd::ui::OwnedScalarValue{ static_cast<double>(*static_cast<const float*>(default_value)) };
        case foundation::reflect::TypeKind::Float64:
            return dd::ui::OwnedScalarValue{ *static_cast<const double*>(default_value) };
        case foundation::reflect::TypeKind::String:
            if (type.ReadString == nullptr)
            {
                return std::nullopt;
            }

            return dd::ui::OwnedScalarValue{ std::string{ type.ReadString(default_value) } };
        default:
            return std::nullopt;
        }
    }

    bool DrawRowMenu(const dd::ui::DrawContext& context,
                     const dd::ui::PropertyRow& row,
                     std::string_view copy_text,
                     bool can_reset)
    {
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right) || row.LabelRightClicked())
        {
            ImGui::OpenPopup("##row_menu");
        }

        bool reset = false;

        if (ImGui::BeginPopup("##row_menu"))
        {
            if (ImGui::MenuItem("Reset to default", nullptr, false, can_reset && !IsContextReadOnly(context)))
            {
                reset = true;
            }

            if (ImGui::MenuItem("Copy value", nullptr, false, !copy_text.empty()))
            {
                const std::string text{ copy_text };
                ImGui::SetClipboardText(text.c_str());
            }

            if (ImGui::MenuItem("Copy field path", nullptr, false, !context.FieldPath.empty()))
            {
                const std::string path{ context.FieldPath };
                ImGui::SetClipboardText(path.c_str());
            }

            ImGui::EndPopup();
        }

        return reset;
    }

    void EmitReset(const dd::ui::DrawContext& context, const foundation::reflect::TypeInfo& type)
    {
        std::optional<dd::ui::OwnedScalarValue> value = DefaultScalar(type, context.Default);

        if (value.has_value())
        {
            context.EmitScalarProposal(std::move(*value), dd::ui::CommitKind::Commit);
        }
    }

    uint32_t RowTint(std::string_view tint_name)
    {
        return tint_name.empty() ? 0u : dd::ui::DataColor(tint_name);
    }

    void DrawFloatRow(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value,
                      const FloatRowStyle& style)
    {
        if (value == nullptr)
        {
            return;
        }

        const bool readOnly = IsContextReadOnly(context);
        const bool isFloat32 = type.Kind == foundation::reflect::TypeKind::Float32;
        const double current = isFloat32 ? static_cast<double>(*static_cast<const float*>(value))
                                         : *static_cast<const double*>(value);
        const NumericBounds bounds = ResolveNumericBounds(context.Metadata);
        const bool hasBounds = bounds.HasFiniteBounds || style.HasFallbackBounds;
        const double minValue = bounds.HasFiniteBounds ? bounds.Min : style.FallbackMin;
        const double maxValue = bounds.HasFiniteBounds ? bounds.Max : style.FallbackMax;
        const std::string_view metadataFormat =
            context.Metadata != nullptr ? context.Metadata->Ui.Format : std::string_view{};
        const std::string_view metadataUnit =
            context.Metadata != nullptr ? context.Metadata->Unit : std::string_view{};
        const double step = context.Metadata != nullptr ? context.Metadata->Ui.Step : 0.0;

        double edited = current * style.DisplayScale;
        bool changed = false;
        bool deactivated = false;
        bool reset = false;

        PushPathId(context.FieldPath);

        {
            const dd::ui::PropertyRow row(MakeRowSpec(context, type, value, 0.0f));
            const dd::ui::LitDragParams params
            {
                .Id = "##float",
                .Format = style.Format.empty() ? metadataFormat : style.Format,
                .Unit = style.Unit.empty() ? metadataUnit : style.Unit,
                .Secondary = context.Decoration != nullptr ? std::string_view{ context.Decoration->SecondaryText }
                                                           : std::string_view{},
                .Tint = RowTint(context.Metadata != nullptr ? context.Metadata->Ui.Tint : std::string_view{}),
                .Min = minValue * style.DisplayScale,
                .Max = maxValue * style.DisplayScale,
                .HasBounds = hasBounds,
                .ClampMin = bounds.ClampMin * style.DisplayScale,
                .ClampMax = bounds.ClampMax * style.DisplayScale,
                .HasClamp = bounds.HasClampBounds,
                .Logarithmic = bounds.Logarithmic,
                .Speed = step * style.DisplayScale,
            };

            ImGui::BeginDisabled(readOnly);
            changed = dd::ui::DrawLitDrag(params, &edited);
            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::EndDisabled();
            reset = DrawRowMenu(context, row, CopyValueText(type, value), context.Default != nullptr);
        }

        ImGui::PopID();

        if (reset)
        {
            EmitReset(context, type);
            return;
        }

        if ((changed || deactivated) && !readOnly)
        {
            const dd::ui::CommitKind commit =
                deactivated ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview;
            context.EmitScalarProposal(edited / style.DisplayScale, commit);
        }
    }

    void DrawBool(const dd::ui::DrawContext& context,
                  const foundation::reflect::TypeInfo& type,
                  const void* value)
    {
        if (value == nullptr)
        {
            return;
        }

        const bool readOnly = IsContextReadOnly(context);
        bool editedValue = *static_cast<const bool*>(value);
        bool changed = false;
        bool reset = false;

        PushPathId(context.FieldPath);

        {
            const dd::ui::PropertyRow row(
                MakeRowSpec(context, type, value, dd::ui::CurrentTheme().Spacing.OptionHeight));
            ImGui::BeginDisabled(readOnly);
            changed = dd::ui::DrawTelemetryToggle("##bool",
                                                  "",
                                                  "Off",
                                                  "On",
                                                  &editedValue);
            ImGui::EndDisabled();
            reset = DrawRowMenu(context, row, CopyValueText(type, value), context.Default != nullptr);
        }

        ImGui::PopID();

        if (reset)
        {
            EmitReset(context, type);
            return;
        }

        if (changed && !readOnly)
        {
            context.EmitScalarProposal(editedValue, dd::ui::CommitKind::Commit);
        }
    }

    void DrawInt(const dd::ui::DrawContext& context,
                 const foundation::reflect::TypeInfo& type,
                 const void* value)
    {
        DrawIntRow(context, type, value, false);
    }

    void DrawIntRow(const dd::ui::DrawContext& context,
                    const foundation::reflect::TypeInfo& type,
                    const void* value,
                    bool has_dice)
    {
        if (value == nullptr)
        {
            return;
        }

        // the lit field edits an int64
        if (type.IntegerWidthBytes == 8 && !type.IntegerIsSigned)
        {
            DrawWideUnsigned(context, type, value);

            return;
        }

        const dd::ui::UiSpacing& spacing = dd::ui::CurrentTheme().Spacing;
        const bool readOnly = IsContextReadOnly(context);
        const NumericBounds bounds = ResolveNumericBounds(context.Metadata);
        const int32_t bits = 8 * type.IntegerWidthBytes;
        const int64_t largest = type.IntegerIsSigned ? std::numeric_limits<int64_t>::max() >> (64 - bits)
                                                     : (int64_t{ 1 } << bits) - 1;
        const int64_t smallest = type.IntegerIsSigned ? -largest - 1 : 0;
        int64_t edited = foundation::reflect::ReadIntegerBits(type, value);
        bool changed = false;
        bool deactivated = false;
        bool reset = false;
        bool rolled = false;

        const double typeMin = static_cast<double>(smallest);
        const double typeMax = static_cast<double>(largest);
        const double clampMin = bounds.HasClampBounds ? std::max(bounds.ClampMin, typeMin)
                                                      : bounds.HasFiniteBounds ? std::max(bounds.Min, typeMin)
                                                                               : typeMin;
        const double clampMax = bounds.HasClampBounds ? std::min(bounds.ClampMax, typeMax)
                                                      : bounds.HasFiniteBounds ? std::min(bounds.Max, typeMax)
                                                                               : typeMax;

        PushPathId(context.FieldPath);

        {
            const dd::ui::PropertyRow row(MakeRowSpec(context, type, value, 0.0f));
            const dd::ui::LitDragParams params
            {
                .Id = "##int",
                .Unit = context.Metadata != nullptr ? context.Metadata->Unit : std::string_view{},
                .Tint = RowTint(context.Metadata != nullptr ? context.Metadata->Ui.Tint : std::string_view{}),
                .Min = bounds.Min,
                .Max = bounds.Max,
                .HasBounds = bounds.HasFiniteBounds,
                .ClampMin = clampMin,
                .ClampMax = clampMax,
                .HasClamp = clampMax > clampMin,
                .Logarithmic = bounds.Logarithmic,
                .Speed = context.Metadata != nullptr ? context.Metadata->Ui.Step : 0.0,
            };
            const float diceWidth = has_dice ? dd::ui::Px(spacing.ControlHeight + spacing.Space1) : 0.0f;
            ImGui::BeginDisabled(readOnly);
            ImGui::PushItemWidth(std::max(ImGui::CalcItemWidth() - diceWidth, 1.0f));
            changed = dd::ui::DrawLitDragInt(params, &edited);
            ImGui::PopItemWidth();
            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            edited = std::clamp(edited, smallest, largest);
            reset = DrawRowMenu(context, row, CopyValueText(type, value), context.Default != nullptr);

            if (has_dice)
            {
                ImGui::SameLine(0.0f, dd::ui::Px(spacing.Space1));
                rolled = dd::ui::DrawButton(dd::ui::ButtonParams
                {
                    .Id = "##dice",
                    .Icon = dd::ui::IconKind::Dice,
                    .Width = spacing.ControlHeight,
                    .Tooltip = "Another seed",
                });
            }

            ImGui::EndDisabled();
        }

        ImGui::PopID();

        if (reset)
        {
            EmitReset(context, type);

            return;
        }

        if (rolled)
        {
            // The next seed depends only on this one, so no state is needed. Short numbers are easy to write down.
            constexpr uint64_t k_SeedCount = 100'000;
            uint64_t mixed = static_cast<uint64_t>(edited) + 0x9E3779B97F4A7C15ull;
            mixed = (mixed ^ (mixed >> 30)) * 0xBF58476D1CE4E5B9ull;
            mixed = (mixed ^ (mixed >> 27)) * 0x94D049BB133111EBull;
            edited = std::min(static_cast<int64_t>((mixed ^ (mixed >> 31)) % k_SeedCount), largest);
        }

        if ((changed || deactivated || rolled) && !readOnly)
        {
            const dd::ui::CommitKind commit =
                deactivated || rolled ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview;
            context.EmitScalarProposal(MakeOwnedInteger(type, WriteBitsToStorage(type, edited)), commit);
        }
    }

    void DrawWideUnsigned(const dd::ui::DrawContext& context,
                          const foundation::reflect::TypeInfo& type,
                          const void* value)
    {
        if (value == nullptr)
        {
            return;
        }

        const bool readOnly = IsContextReadOnly(context);
        const int64_t bits = foundation::reflect::ReadIntegerBits(type, value);
        uint64_t storage = WriteBitsToStorage(type, bits);
        const ImGuiDataType dataType = IntegerImGuiType(type);
        const NumericBounds bounds = ResolveNumericBounds(context.Metadata);

        foundation::SmallVector<char, 64> formatBuf;
        const std::string_view uiFormat =
            context.Metadata != nullptr ? context.Metadata->Ui.Format : std::string_view{};
        CopySmallFormat(uiFormat, type.IntegerIsSigned ? "%lld" : "%llu", formatBuf);
        const char* fmtPtr = uiFormat.empty() ? nullptr : formatBuf.data();

        bool changed = false;
        bool deactivated = false;
        bool reset = false;

        PushPathId(context.FieldPath);

        {
            const dd::ui::PropertyRow row(MakeRowSpec(context, type, value, 0.0f));
            ImGui::BeginDisabled(readOnly);

            if (bounds.HasFiniteBounds)
            {
                const int64_t minInt = static_cast<int64_t>(std::llround(bounds.Min));
                const int64_t maxInt = static_cast<int64_t>(std::llround(bounds.Max));
                const uint64_t minStorage = WriteBitsToStorage(type, minInt);
                const uint64_t maxStorage = WriteBitsToStorage(type, maxInt);
                const ImGuiSliderFlags flags = ImGuiSliderFlags_AlwaysClamp
                    | (bounds.Logarithmic ? ImGuiSliderFlags_Logarithmic : 0);
                changed = ImGui::DragScalar("##int",
                                            dataType,
                                            &storage,
                                            1.0f,
                                            &minStorage,
                                            &maxStorage,
                                            fmtPtr,
                                            flags);
            }
            else
            {
                const uint64_t stepOne = WriteBitsToStorage(type, 1);
                const uint64_t stepTen = WriteBitsToStorage(type, 10);
                changed = ImGui::InputScalar("##int",
                                             dataType,
                                             &storage,
                                             &stepOne,
                                             &stepTen,
                                             fmtPtr,
                                             ImGuiInputTextFlags_None);
            }

            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::EndDisabled();
            reset = DrawRowMenu(context, row, CopyValueText(type, value), context.Default != nullptr);
        }

        ImGui::PopID();

        if (reset)
        {
            EmitReset(context, type);
            return;
        }

        if ((changed || deactivated) && !readOnly)
        {
            const dd::ui::CommitKind commit =
                deactivated ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview;
            context.EmitScalarProposal(MakeOwnedInteger(type, storage), commit);
        }
    }

    void DrawFloat(const dd::ui::DrawContext& context,
                   const foundation::reflect::TypeInfo& type,
                   const void* value)
    {
        DrawFloatRow(context, type, value, FloatRowStyle{});
    }

    void DrawString(const dd::ui::DrawContext& context,
                    const foundation::reflect::TypeInfo& type,
                    const void* value)
    {
        if (value == nullptr || type.ReadString == nullptr)
        {
            return;
        }

        const bool readOnly = IsContextReadOnly(context) || type.WriteString == nullptr;
        const std::string_view current = type.ReadString(value);

        foundation::SmallVector<char, 256> textBuffer;
        textBuffer.resize(256, '\0');
        const size_t copyLen = std::min(current.size(), textBuffer.size() - 1);

        if (copyLen > 0)
        {
            std::memcpy(textBuffer.data(), current.data(), copyLen);
        }

        textBuffer[copyLen] = '\0';

        bool changed = false;
        bool deactivated = false;
        bool reset = false;

        PushPathId(context.FieldPath);

        {
            const dd::ui::PropertyRow row(MakeRowSpec(context, type, value, 0.0f));
            ImGui::BeginDisabled(readOnly);
            const ImGuiInputTextFlags flags =
                readOnly ? ImGuiInputTextFlags_ReadOnly : ImGuiInputTextFlags_None;
            changed = ImGui::InputText("##string",
                                       textBuffer.data(),
                                       textBuffer.size(),
                                       flags,
                                       nullptr,
                                       nullptr);
            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::EndDisabled();
            reset = DrawRowMenu(context, row, CopyValueText(type, value), context.Default != nullptr);
        }

        ImGui::PopID();

        if (reset)
        {
            EmitReset(context, type);
            return;
        }

        if ((changed || deactivated) && !readOnly)
        {
            const dd::ui::CommitKind commit =
                deactivated ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview;
            context.EmitScalarProposal(std::string{ textBuffer.data() }, commit);
        }
    }

    void DrawEnum(const dd::ui::DrawContext& context,
                  const foundation::reflect::TypeInfo& type,
                  const void* value)
    {
        if (value == nullptr || type.Cases.empty())
        {
            return;
        }

        const bool readOnly = IsContextReadOnly(context);
        const int64_t bits = foundation::reflect::ReadIntegerBits(type, value);
        const int32_t caseCount = static_cast<int32_t>(std::ssize(type.Cases));
        int32_t selectedIndex = -1;

        for (int32_t index = 0; index < caseCount; ++index)
        {
            if (type.Cases[static_cast<size_t>(index)].Value == bits)
            {
                selectedIndex = index;
                break;
            }
        }

        int32_t chosenIndex = -1;
        bool reset = false;
        foundation::SmallVector<std::string, 8> labels;
        foundation::SmallVector<std::string_view, 8> options;
        labels.reserve(type.Cases.size());
        options.reserve(type.Cases.size());

        for (const foundation::reflect::EnumCaseInfo& enumCase : type.Cases)
        {
            labels.push_back(dd::ui::LabelFromName(enumCase.Name));
            options.push_back(labels.back());
        }

        PushPathId(context.FieldPath);

        if (caseCount <= 4)
        {
            int32_t editedIndex = selectedIndex;

            {
                const dd::ui::PropertyRow row(
                    MakeRowSpec(context, type, value, dd::ui::CurrentTheme().Spacing.OptionHeight));
                ImGui::BeginDisabled(readOnly);

                if (dd::ui::DrawSegmentedSelector("##enum_seg", options, editedIndex, caseCount))
                {
                    chosenIndex = editedIndex;
                }

                ImGui::EndDisabled();
                reset = DrawRowMenu(context, row, CopyValueText(type, value), context.Default != nullptr);
            }
        }
        else
        {
            const dd::ui::PropertyRow row(MakeRowSpec(context, type, value, 0.0f));
            int32_t editedIndex = selectedIndex;
            ImGui::BeginDisabled(readOnly);

            if (dd::ui::DrawChoice("##enum", options, selectedIndex < 0 ? "<invalid>" : "", editedIndex))
            {
                chosenIndex = editedIndex;
            }

            ImGui::EndDisabled();
            reset = DrawRowMenu(context, row, CopyValueText(type, value), context.Default != nullptr);
        }

        ImGui::PopID();

        if (reset)
        {
            EmitReset(context, type);
            return;
        }

        if (chosenIndex >= 0 && chosenIndex < caseCount && !readOnly)
        {
            context.EmitScalarProposal(std::string{ type.Cases[static_cast<size_t>(chosenIndex)].Name },
                                       dd::ui::CommitKind::Commit);
        }
    }

    void DrawStruct(const dd::ui::DrawContext& context,
                    const foundation::reflect::TypeInfo& type,
                    const void* value)
    {
        if (value == nullptr)
        {
            return;
        }

        const std::string_view label = LeafLabel(context);

        if (label.empty())
        {
            DrawStructFields(context, type, value);
            return;
        }

        if (IsFloatTuple(type))
        {
            DrawFloatTuple(context, type, value);
            return;
        }

        // a nested struct is a heading, not a fold: only groups fold, so a fold is at most one level deep
        foundation::SmallVector<char, 128> headerBuf;
        CopyUpperCase(label, headerBuf);
        dd::ui::DrawSectionHeader(std::string_view{ headerBuf.data() });
        PushPathId(context.FieldPath);
        DrawStructFields(context, type, value);
        ImGui::PopID();
    }

    bool SkippedByInspector(const foundation::reflect::FieldInfo& field) noexcept
    {
        return field.Metadata.Hidden || field.Metadata.Ui.NotInInspector;
    }

    void DrawOneField(const dd::ui::DrawContext& context,
                      const foundation::reflect::FieldInfo& field,
                      const void* value)
    {
        const std::string childPath = BuildChildPath(context.FieldPath, field.Name);
        const foundation::reflect::TypeInfo& fieldType = field.Type();
        const void* fieldPtr = foundation::reflect::FieldAddress(field, value);
        const void* fieldDefault =
            context.Default != nullptr ? foundation::reflect::FieldAddress(field, context.Default) : nullptr;

        std::optional<dd::ui::FieldDecoration> decoration{};

        if (context.Decorator.Callback != nullptr)
        {
            decoration = context.Decorator.Callback(childPath, context.Decorator.UserData);
        }

        const std::string label = field.Metadata.Ui.Label.empty() ? dd::ui::LabelFromName(field.Name)
                                                                  : std::string{ field.Metadata.Ui.Label };
        const dd::ui::DrawContext fieldContext
        {
            .Owner = context.Owner,
            .Proposals = context.Proposals,
            .TargetId = context.TargetId,
            .FieldPath = childPath,
            .Metadata = &field.Metadata,
            .ReadOnly = context.ReadOnly || field.Metadata.ReadOnly || field.Metadata.Ui.Locked,
            .Decorator = context.Decorator,
            .Default = fieldDefault,
            .Decoration = decoration.has_value() ? &*decoration : nullptr,
            .Label = label,
        };

        const dd::ui::ErasedDrawerFn drawer = context.Owner.Registry().Resolve(fieldType, &field.Metadata);

        if (drawer != nullptr)
        {
            drawer(fieldContext, fieldType, fieldPtr);
        }

        const bool numeric = fieldType.Kind == foundation::reflect::TypeKind::Float32
                             || fieldType.Kind == foundation::reflect::TypeKind::Float64;
        DrawDecorationNotes(numeric, fieldContext.Decoration);
    }

    void DrawDecorationNotes(bool numeric, const dd::ui::FieldDecoration* decoration)
    {
        if (decoration == nullptr)
        {
            return;
        }

        // a numeric row shows the secondary text in its field
        if (!numeric && !decoration->SecondaryText.empty())
        {
            dd::ui::DrawNote(decoration->SecondaryText);
        }

        if (!decoration->HintText.empty())
        {
            if (decoration->HintIsWarning)
            {
                dd::ui::DrawWarning(decoration->HintText);
            }
            else
            {
                dd::ui::DrawNote(decoration->HintText);
            }
        }
    }

    void DrawRemapRow(const dd::ui::DrawContext& context, const dd::ui::Remap& remap, const void* object)
    {
        const dd::ui::RemapControl control = remap.Control();
        const std::string_view name = remap.Name();
        const bool readOnly = IsContextReadOnly(context);

        std::optional<dd::ui::FieldDecoration> decoration{};

        if (context.Decorator.Callback != nullptr)
        {
            decoration = context.Decorator.Callback(name, context.Decorator.UserData);
        }

        const double current = remap.Read(object);
        const bool hasDefault = context.Default != nullptr;
        const double defaultValue = hasDefault ? remap.Read(context.Default) : current;
        double edited = current;
        bool changed = false;
        bool deactivated = false;
        bool reset = false;

        PushPathId(name);

        {
            const dd::ui::PropertyRow row(dd::ui::RowSpec
            {
                .Label = control.Label,
                .Doc = control.Doc,
                .Badge = "REMAP",
                .Height = 0.0f,
                .NonDefault = hasDefault && std::abs(current - defaultValue) > 1.0e-9,
            });
            const dd::ui::LitDragParams params
            {
                .Id = "##remap",
                .Format = control.Format,
                .Unit = control.Unit,
                .Secondary = decoration.has_value() ? std::string_view{ decoration->SecondaryText } : std::string_view{},
                .Tint = RowTint(control.Tint),
                .Min = control.Min,
                .Max = control.Max,
                .HasBounds = control.Max > control.Min,
                .Logarithmic = false,
                .Speed = 0.0,
            };

            ImGui::BeginDisabled(readOnly);
            changed = dd::ui::DrawLitDrag(params, &edited);
            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::EndDisabled();
            reset = DrawRowMenu(context, row, std::format("{}", current), hasDefault);
        }

        ImGui::PopID();

        if (decoration.has_value())
        {
            DrawDecorationNotes(true, &*decoration);
        }

        if (readOnly)
        {
            return;
        }

        if (reset)
        {
            (void)dd::ui::ProposeRemap(remap,
                                       defaultValue,
                                       object,
                                       context.FieldPath,
                                       context.TargetId,
                                       dd::ui::CommitKind::Commit,
                                       context.Proposals);
            return;
        }

        if (changed || deactivated)
        {
            const dd::ui::CommitKind commit =
                deactivated ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview;
            (void)dd::ui::ProposeRemap(remap, edited, object, context.FieldPath, context.TargetId, commit,
                                       context.Proposals);
        }
    }

    void DrawStructFields(const dd::ui::DrawContext& context,
                          const foundation::reflect::TypeInfo& type,
                          const void* value)
    {
        if (value == nullptr)
        {
            return;
        }

        struct GroupEntry
        {
            std::string_view Name;
            bool Folded{ false };
        };

        // groups in the order of their first field; folded groups after the open ones
        foundation::SmallVector<GroupEntry, 16> groups;

        for (const foundation::reflect::FieldInfo& field : type.Fields)
        {
            if (SkippedByInspector(field))
            {
                continue;
            }

            const std::string_view groupName = field.Metadata.Ui.Group;
            GroupEntry* found = nullptr;

            for (GroupEntry& entry : groups)
            {
                if (entry.Name == groupName)
                {
                    found = &entry;
                    break;
                }
            }

            if (found == nullptr)
            {
                groups.push_back(GroupEntry{ groupName, field.Metadata.Ui.Folded });
            }
            else
            {
                found->Folded = found->Folded || field.Metadata.Ui.Folded;
            }
        }

        foundation::SmallVector<GroupEntry, 16> ordered;

        for (const bool foldedPass : { false, true })
        {
            for (const GroupEntry& entry : groups)
            {
                if (entry.Folded == foldedPass)
                {
                    ordered.push_back(entry);
                }
            }
        }

        const std::span<const dd::ui::RemapRegistry::Entry> remaps = context.Owner.Registry().Remaps().Entries();
        foundation::SmallVector<char, 128> groupLabelBuf;

        for (const GroupEntry& group : ordered)
        {
            bool open = true;

            if (!group.Name.empty())
            {
                ImGui::PushID(group.Name.data(), group.Name.data() + group.Name.size());
                CopyUpperCase(group.Name, groupLabelBuf);
                open = dd::ui::DrawSectionFold(std::string_view{ groupLabelBuf.data() }, !group.Folded);
            }

            if (open)
            {
                for (const foundation::reflect::FieldInfo& field : type.Fields)
                {
                    if (SkippedByInspector(field) || field.Metadata.Ui.Group != group.Name)
                    {
                        continue;
                    }

                    DrawOneField(context, field, value);

                    if (type.Name.empty())
                    {
                        continue;
                    }

                    for (const dd::ui::RemapRegistry::Entry& entry : remaps)
                    {
                        if (entry.Target != nullptr && entry.TypeName == type.Name && entry.AfterField == field.Name)
                        {
                            DrawRemapRow(context, *entry.Target, value);
                        }
                    }
                }
            }

            if (!group.Name.empty())
            {
                ImGui::PopID();
            }
        }
    }

    void CopyUpperCase(std::string_view source, foundation::SmallVector<char, 128>& out) noexcept
    {
        CopyNullTerminated(source, out);

        for (char& character : out)
        {
            if (character >= 'a' && character <= 'z')
            {
                character = static_cast<char>(character - 'a' + 'A');
            }
        }
    }

    void DrawCompactSequenceScalar(const dd::ui::DrawContext& context,
                                   const foundation::reflect::TypeInfo& elem_type,
                                   const void* elem_value,
                                   int64_t index,
                                   bool read_only)
    {
        if (elem_value == nullptr)
        {
            return;
        }

        const NumericBounds bounds = ResolveNumericBounds(context.Metadata);
        bool changed = false;
        bool deactivated = false;
        dd::ui::OwnedScalarValue emittedValue{};

        if (elem_type.Kind == foundation::reflect::TypeKind::Int)
        {
            const int64_t bits = foundation::reflect::ReadIntegerBits(elem_type, elem_value);
            uint64_t storage = WriteBitsToStorage(elem_type, bits);
            const ImGuiDataType dataType = IntegerImGuiType(elem_type);
            const int64_t minInt = static_cast<int64_t>(std::llround(bounds.Min));
            const int64_t maxInt = static_cast<int64_t>(std::llround(bounds.Max));
            const uint64_t minStorage = WriteBitsToStorage(elem_type, minInt);
            const uint64_t maxStorage = WriteBitsToStorage(elem_type, maxInt);
            const void* minPtr = bounds.HasFiniteBounds ? &minStorage : nullptr;
            const void* maxPtr = bounds.HasFiniteBounds ? &maxStorage : nullptr;
            const ImGuiSliderFlags flags = bounds.HasFiniteBounds ? ImGuiSliderFlags_AlwaysClamp : 0;
            changed = ImGui::DragScalar("##elem",
                                        dataType,
                                        &storage,
                                        1.0f,
                                        minPtr,
                                        maxPtr,
                                        nullptr,
                                        flags);
            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            emittedValue = MakeOwnedInteger(elem_type, storage);
        }
        else if (elem_type.Kind == foundation::reflect::TypeKind::Float32)
        {
            float editVal = *static_cast<const float*>(elem_value);
            const float minVal = static_cast<float>(bounds.Min);
            const float maxVal = static_cast<float>(bounds.Max);
            const float* minPtr = bounds.HasFiniteBounds ? &minVal : nullptr;
            const float* maxPtr = bounds.HasFiniteBounds ? &maxVal : nullptr;
            const ImGuiSliderFlags flags = bounds.HasFiniteBounds ? ImGuiSliderFlags_AlwaysClamp : 0;
            changed = ImGui::DragScalar("##elem",
                                        ImGuiDataType_Float,
                                        &editVal,
                                        0.05f,
                                        minPtr,
                                        maxPtr,
                                        "%.3g",
                                        flags);
            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            emittedValue = static_cast<double>(editVal);
        }
        else
        {
            double editVal = *static_cast<const double*>(elem_value);
            const double* minPtr = bounds.HasFiniteBounds ? &bounds.Min : nullptr;
            const double* maxPtr = bounds.HasFiniteBounds ? &bounds.Max : nullptr;
            const ImGuiSliderFlags flags = bounds.HasFiniteBounds ? ImGuiSliderFlags_AlwaysClamp : 0;
            changed = ImGui::DragScalar("##elem",
                                        ImGuiDataType_Double,
                                        &editVal,
                                        0.05f,
                                        minPtr,
                                        maxPtr,
                                        "%.3g",
                                        flags);
            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            emittedValue = editVal;
        }

        if ((changed || deactivated) && !read_only)
        {
            const std::string elemPath = BuildIndexPath(context.FieldPath, index);
            const dd::ui::CommitKind commit =
                deactivated ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview;
            EmitPathScalarProposal(context, elemPath, std::move(emittedValue), commit);
        }
    }

    bool IsFloatTuple(const foundation::reflect::TypeInfo& type) noexcept
    {
        const auto isPlainFloat = [](const foundation::reflect::FieldInfo& field)
        {
            const foundation::reflect::TypeKind kind = field.Type().Kind;
            return (kind == foundation::reflect::TypeKind::Float32 || kind == foundation::reflect::TypeKind::Float64)
                   && !SkippedByInspector(field) && field.Metadata.Ui.Widget.empty();
        };

        return type.Kind == foundation::reflect::TypeKind::Struct && type.Fields.size() >= 2 && type.Fields.size() <= 4
               && std::ranges::all_of(type.Fields, isPlainFloat);
    }

    void DrawFloatTuple(const dd::ui::DrawContext& context,
                        const foundation::reflect::TypeInfo& type,
                        const void* value)
    {
        const bool readOnly = IsContextReadOnly(context);
        bool reset = false;
        PushPathId(context.FieldPath);

        {
            const dd::ui::PropertyRow row(LeafLabel(context), 0.0f);
            ImGui::BeginDisabled(readOnly);

            {
                foundation::SmallVector<dd::ui::SizeSpec, 4> columns;
                columns.resize(type.Fields.size(), dd::ui::SizeSpec::FillEqual());
                dd::ui::BoxStyle boxStyle{};
                boxStyle.Gap = dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1);
                dd::ui::HBox hbox(row.ValueRect(), columns, boxStyle);

                for (const foundation::reflect::FieldInfo& field : type.Fields)
                {
                    [[maybe_unused]] const dd::ui::Rect cell = hbox.Next();
                    const NumericBounds bounds = ResolveNumericBounds(&field.Metadata);
                    const std::string label = field.Metadata.Ui.Label.empty() ? dd::ui::LabelFromName(field.Name)
                                                                              : std::string{ field.Metadata.Ui.Label };
                    const bool isDouble = field.Type().Kind == foundation::reflect::TypeKind::Float64;
                    const void* address = foundation::reflect::FieldAddress(field, value);
                    double edited = isDouble ? *static_cast<const double*>(address)
                                             : static_cast<double>(*static_cast<const float*>(address));
                    PushPathId(field.Name);
                    const bool changed = dd::ui::DrawLitDrag(dd::ui::LitDragParams
                    {
                        .Id = "##cell",
                        .Format = field.Metadata.Ui.Format,
                        .Unit = field.Metadata.Unit,
                        .Secondary = label,
                        .Tint = RowTint(field.Metadata.Ui.Tint),
                        .Min = bounds.Min,
                        .Max = bounds.Max,
                        .HasBounds = bounds.HasFiniteBounds,
                        .ClampMin = bounds.ClampMin,
                        .ClampMax = bounds.ClampMax,
                        .HasClamp = bounds.HasClampBounds,
                        .Logarithmic = bounds.Logarithmic,
                        .Speed = field.Metadata.Ui.Step,
                    }, &edited);
                    const bool deactivated = ImGui::IsItemDeactivatedAfterEdit();
                    DrawAxisMark(AxisColor(field.Name));
                    ImGui::PopID();

                    if (changed || deactivated)
                    {
                        EmitPathScalarProposal(context, BuildChildPath(context.FieldPath, field.Name), edited,
                                               deactivated ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview);
                    }
                }
            }

            ImGui::EndDisabled();
            reset = DrawRowMenu(context, row, std::string_view{}, context.Default != nullptr);
        }

        ImGui::PopID();

        if (reset && context.Default != nullptr && !readOnly)
        {
            for (const foundation::reflect::FieldInfo& field : type.Fields)
            {
                const void* address = foundation::reflect::FieldAddress(field, context.Default);
                const double defaultValue =
                    field.Type().Kind == foundation::reflect::TypeKind::Float64
                        ? *static_cast<const double*>(address)
                        : static_cast<double>(*static_cast<const float*>(address));
                EmitPathScalarProposal(context, BuildChildPath(context.FieldPath, field.Name), defaultValue,
                                       dd::ui::CommitKind::Commit);
            }
        }
    }

    void DrawElementCount(const dd::ui::DrawContext& context, int64_t count)
    {
        const std::optional<foundation::reflect::FieldRange> limits =
            context.Metadata != nullptr ? context.Metadata->Ui.ElementCount : std::nullopt;
        const double fewest = limits.has_value() ? limits->Min : 0.0;
        const double most = limits.has_value() ? limits->Max : std::numeric_limits<double>::infinity();
        const float size = dd::ui::CurrentTheme().Spacing.ControlHeight;

        ImGui::BeginDisabled(static_cast<double>(count) <= fewest);

        if (dd::ui::DrawButton(dd::ui::ButtonParams{ .Id = "##remove", .Icon = dd::ui::IconKind::Minus, .Width = size,
                                                     .Tooltip = "Remove the last one" }))
        {
            context.EmitOpProposal(dd::ui::ProposalOp::ResizeSequence, count - 1, dd::ui::CommitKind::Commit);
        }

        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1));
        ImGui::BeginDisabled(static_cast<double>(count) >= most);

        if (dd::ui::DrawButton(dd::ui::ButtonParams{ .Id = "##add", .Icon = dd::ui::IconKind::Plus, .Width = size,
                                                     .Tooltip = "Add one" }))
        {
            context.EmitOpProposal(dd::ui::ProposalOp::ResizeSequence, count + 1, dd::ui::CommitKind::Commit);
        }

        ImGui::EndDisabled();
    }

    void DrawSequence(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value)
    {
        if (value == nullptr || type.ElementCount == nullptr || type.ElementAt == nullptr
            || type.Element == nullptr)
        {
            return;
        }

        const bool readOnly = IsContextReadOnly(context);
        const int64_t count = type.ElementCount(value);
        const foundation::reflect::TypeInfo& elemType = type.Element();
        const std::string_view label = LeafLabel(context);

        const bool isCompactNumeric = type.FixedElementCount >= 2 && type.FixedElementCount <= 4
            && count == type.FixedElementCount
            && (elemType.Kind == foundation::reflect::TypeKind::Float32
                || elemType.Kind == foundation::reflect::TypeKind::Float64
                || elemType.Kind == foundation::reflect::TypeKind::Int);

        if (isCompactNumeric)
        {
            const bool elemReadOnly = readOnly || !type.ElementsAreWritable;
            dd::ui::PropertyRow row(label, 0.0f);
            PushPathId(context.FieldPath);
            ImGui::BeginDisabled(elemReadOnly);

            foundation::SmallVector<dd::ui::SizeSpec, 4> columns;

            for (int64_t index = 0; index < count; ++index)
            {
                columns.push_back(dd::ui::SizeSpec::FillEqual());
            }

            dd::ui::BoxStyle boxStyle{};
            boxStyle.Gap = dd::ui::CurrentTheme().Spacing.Space1;
            dd::ui::HBox hbox(row.ValueRect(), columns, boxStyle);

            for (int64_t index = 0; index < count; ++index)
            {
                const dd::ui::Rect cellRect = hbox.Next();

                if (cellRect.IsEmpty())
                {
                    continue;
                }

                ImGui::PushID(static_cast<int>(index));
                DrawCompactSequenceScalar(context,
                                          elemType,
                                          type.ElementAt(value, index),
                                          index,
                                          elemReadOnly);
                ImGui::PopID();
            }

            ImGui::EndDisabled();
            ImGui::PopID();
            return;
        }

        const std::string_view title = label.empty() ? std::string_view{ "Items" } : label;
        const std::string headerText = std::format("{} ({})", title, count);

        PushPathId(context.FieldPath);
        const bool open = dd::ui::DrawSectionFold(headerText, true);

        if (open)
        {
            if (type.ResizeSequence != nullptr && !readOnly)
            {
                DrawElementCount(context, count);
            }

            for (int64_t index = 0; index < count; ++index)
            {
                const void* elemPtr = type.ElementAt(value, index);
                const std::string elemPath = BuildIndexPath(context.FieldPath, index);
                const std::string elemLabel = std::format("{}", index + 1);
                const dd::ui::DrawContext elemContext
                {
                    .Owner = context.Owner,
                    .Proposals = context.Proposals,
                    .TargetId = context.TargetId,
                    .FieldPath = elemPath,
                    .Metadata = context.Metadata,
                    .ReadOnly = readOnly || !type.ElementsAreWritable,
                    .Decorator = context.Decorator,
                    .Label = elemLabel,
                };
                const dd::ui::ErasedDrawerFn elemDrawer =
                    context.Owner.Registry().Resolve(elemType, context.Metadata);
                const bool hasOwnDrawer =
                    elemDrawer != context.Owner.Registry().ResolveKindFallback(elemType.Kind);

                if (!hasOwnDrawer && IsFloatTuple(elemType))
                {
                    DrawFloatTuple(elemContext, elemType, elemPtr);
                }
                else if (elemDrawer != nullptr)
                {
                    elemDrawer(elemContext, elemType, elemPtr);
                }

                DrawFieldDecoration(context, elemPath);
            }
        }

        ImGui::PopID();
    }

    void DrawOptional(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value)
    {
        if (value == nullptr || type.OptionalValue == nullptr || type.Element == nullptr)
        {
            return;
        }

        const bool readOnly = IsContextReadOnly(context);
        const void* contained = type.OptionalValue(value);
        bool present = contained != nullptr;
        const std::string_view label = LeafLabel(context);
        bool toggled = false;

        PushPathId(context.FieldPath);

        {
            dd::ui::PropertyRow row(label, 0.0f);
            ImGui::BeginDisabled(readOnly);
            toggled = ImGui::Checkbox("##present", &present);
            ImGui::EndDisabled();
        }

        if (toggled && !readOnly)
        {
            const dd::ui::ProposalOp op =
                present ? dd::ui::ProposalOp::EmplaceOptional : dd::ui::ProposalOp::ResetOptional;
            context.EmitOpProposal(op, 0, dd::ui::CommitKind::Commit);
        }

        if (contained != nullptr)
        {
            const foundation::reflect::TypeInfo& elemType = type.Element();
            const dd::ui::ErasedDrawerFn elemDrawer =
                context.Owner.Registry().Resolve(elemType, context.Metadata);

            if (elemDrawer != nullptr)
            {
                elemDrawer(context, elemType, contained);
            }
        }

        ImGui::PopID();
    }

    void DrawVariant(const dd::ui::DrawContext& context,
                     const foundation::reflect::TypeInfo& type,
                     const void* value)
    {
        if (value == nullptr || type.ActiveIndex == nullptr || type.ActiveValue == nullptr)
        {
            return;
        }

        const bool readOnly = IsContextReadOnly(context);
        const int32_t activeIndex = type.ActiveIndex(value);
        const void* activeValue = type.ActiveValue(value);
        const int32_t altCount = static_cast<int32_t>(std::ssize(type.Alternatives));
        const std::string_view label = LeafLabel(context);
        const std::string_view preview =
            (activeIndex >= 0 && activeIndex < altCount)
                ? type.Alternatives[static_cast<size_t>(activeIndex)]().Name
                : std::string_view{ "<empty>" };

        const std::string previewLabel = TypeLabel(preview);
        foundation::SmallVector<char, 128> previewBuf;
        CopyNullTerminated(previewLabel, previewBuf);
        int32_t chosenIndex = -1;

        PushPathId(context.FieldPath);

        {
            dd::ui::PropertyRow row(label, 0.0f);
            ImGui::BeginDisabled(readOnly);

            if (ImGui::BeginCombo("##variant", previewBuf.data(), 0))
            {
                foundation::SmallVector<char, 128> altBuf;

                for (int32_t index = 0; index < altCount; ++index)
                {
                    const foundation::reflect::TypeInfo& altType =
                        type.Alternatives[static_cast<size_t>(index)]();
                    CopyNullTerminated(TypeLabel(altType.Name), altBuf);
                    const bool isSelected = index == activeIndex;

                    if (ImGui::Selectable(altBuf.data(), isSelected) && index != activeIndex)
                    {
                        chosenIndex = index;
                    }

                    if (isSelected)
                    {
                        ImGui::SetItemDefaultFocus();
                    }
                }

                ImGui::EndCombo();
            }

            ImGui::EndDisabled();
        }

        if (chosenIndex >= 0 && !readOnly)
        {
            context.EmitOpProposal(dd::ui::ProposalOp::SetVariantIndex,
                                   chosenIndex,
                                   dd::ui::CommitKind::Commit);
        }

        if (activeIndex >= 0 && activeIndex < altCount && activeValue != nullptr)
        {
            const foundation::reflect::TypeInfo& activeType =
                type.Alternatives[static_cast<size_t>(activeIndex)]();
            const dd::ui::ErasedDrawerFn activeDrawer = context.Owner.Registry().Resolve(activeType, nullptr);

            if (activeDrawer != nullptr)
            {
                activeDrawer(context, activeType, activeValue);
            }
        }

        ImGui::PopID();
    }

    void DrawFloatTag(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value,
                      const FloatRowStyle& style)
    {
        if (value == nullptr)
        {
            return;
        }

        if (type.Kind != foundation::reflect::TypeKind::Float32
            && type.Kind != foundation::reflect::TypeKind::Float64)
        {
            const dd::ui::ErasedDrawerFn fallback = context.Owner.Registry().ResolveKindFallback(type.Kind);

            if (fallback != nullptr)
            {
                fallback(context, type, value);
            }

            return;
        }

        DrawFloatRow(context, type, value, style);
    }

    void DrawAngleSliderTag(const dd::ui::DrawContext& context,
                            const foundation::reflect::TypeInfo& type,
                            const void* value)
    {
        DrawFloatTag(context,
                     type,
                     value,
                     FloatRowStyle{ .DisplayScale = 1.0,
                                    .Unit = {},
                                    .Format = {},
                                    .HasFallbackBounds = true,
                                    .FallbackMin = -180.0,
                                    .FallbackMax = 180.0 });
    }

    void DrawPercentTag(const dd::ui::DrawContext& context,
                        const foundation::reflect::TypeInfo& type,
                        const void* value)
    {
        DrawFloatTag(context,
                     type,
                     value,
                     FloatRowStyle{ .DisplayScale = 100.0,
                                    .Unit = "%",
                                    .Format = "%.0f",
                                    .HasFallbackBounds = true,
                                    .FallbackMin = 0.0,
                                    .FallbackMax = 1.0 });
    }

    void DrawSeedTag(const dd::ui::DrawContext& context,
                     const foundation::reflect::TypeInfo& type,
                     const void* value)
    {
        if (type.Kind == foundation::reflect::TypeKind::Int)
        {
            DrawIntRow(context, type, value, true);
        }
    }

    void DrawPowerOfTwoTag(const dd::ui::DrawContext& context,
                           const foundation::reflect::TypeInfo& type,
                           const void* value)
    {
        if (value == nullptr || type.Kind != foundation::reflect::TypeKind::Int)
        {
            return;
        }

        // without a range, the list ends at a size that a texture can have
        constexpr int64_t k_LargestDefault = 16384;
        constexpr int64_t k_SmallestShown = 16;
        const std::optional<foundation::reflect::FieldRange> range =
            context.Metadata != nullptr ? context.Metadata->Range : std::nullopt;
        const double smallest = range.has_value() ? range->Min : 1.0;
        const double largest = std::min(range.has_value() ? range->Max : static_cast<double>(k_LargestDefault),
                                        static_cast<double>(k_LargestDefault));
        const int64_t current = foundation::reflect::ReadIntegerBits(type, value);
        const std::string_view unit = context.Metadata != nullptr ? context.Metadata->Unit : std::string_view{};
        const auto textOf = [unit](int64_t number)
        {
            return unit.empty() ? std::format("{}", number) : std::format("{} {}", number, unit);
        };
        foundation::SmallVector<int64_t, 16> sizes;
        foundation::SmallVector<std::string, 16> labels;
        foundation::SmallVector<std::string_view, 16> options;

        for (int64_t size = k_SmallestShown; static_cast<double>(size) <= largest; size *= 2)
        {
            if (static_cast<double>(size) >= smallest)
            {
                sizes.push_back(size);
                labels.push_back(textOf(size));
            }
        }

        options.reserve(labels.size());

        for (const std::string& label : labels)
        {
            options.push_back(label);
        }
        const auto found = std::ranges::find(sizes, current);
        int32_t selected = found == sizes.end() ? -1 : static_cast<int32_t>(found - sizes.begin());
        const std::string preview = textOf(current);
        const bool readOnly = IsContextReadOnly(context);
        bool changed = false;
        bool reset = false;

        PushPathId(context.FieldPath);

        {
            const dd::ui::PropertyRow row(MakeRowSpec(context, type, value, 0.0f));
            ImGui::BeginDisabled(readOnly);
            changed = dd::ui::DrawChoice("##size", options, preview, selected);
            ImGui::EndDisabled();
            reset = DrawRowMenu(context, row, CopyValueText(type, value), context.Default != nullptr);
        }

        ImGui::PopID();

        if (reset)
        {
            EmitReset(context, type);
        }
        else if (changed)
        {
            const uint64_t storage = WriteBitsToStorage(type, sizes[static_cast<size_t>(selected)]);
            context.EmitScalarProposal(MakeOwnedInteger(type, storage), dd::ui::CommitKind::Commit);
        }
    }

    float SrgbFromLinear(float linear) noexcept
    {
        return linear <= 0.0031308f ? linear * 12.92f : (1.055f * std::pow(linear, 1.0f / 2.4f)) - 0.055f;
    }

    float LinearFromSrgb(float encoded) noexcept
    {
        return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
    }

    uint32_t AxisColor(std::string_view name) noexcept
    {
        if (name == "x" || name == "X")
        {
            return IM_COL32(240, 82, 90, 255);
        }

        if (name == "y" || name == "Y")
        {
            return IM_COL32(84, 214, 107, 255);
        }

        if (name == "z" || name == "Z")
        {
            return IM_COL32(77, 148, 245, 255);
        }

        return 0u;
    }

    void DrawAxisMark(uint32_t color) noexcept
    {
        if (color == 0u)
        {
            return;
        }

        const ImVec2 low = ImGui::GetItemRectMin();
        const ImVec2 high = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRectFilled(low, ImVec2{ low.x + dd::ui::Px(2.0f), high.y }, color);
    }

    std::string TypeLabel(std::string_view type_name)
    {
        const size_t dot = type_name.rfind('.');
        return dd::ui::LabelFromName(dot == std::string_view::npos ? type_name : type_name.substr(dot + 1));
    }

    void EmitJson(const dd::ui::DrawContext& context, std::string json, dd::ui::CommitKind commit)
    {
        context.Proposals.Push(dd::ui::EditProposal
        {
            .TargetId = context.TargetId,
            .Path = std::string{ context.FieldPath },
            .Op = dd::ui::ProposalOp::SetValueJson,
            .Commit = commit,
            .Value = std::move(json),
            .IntArgument = 0,
        });
    }

    void DrawColorStruct(const dd::ui::DrawContext& context,
                         const foundation::reflect::TypeInfo& type,
                         const void* value)
    {
        const bool readOnly = IsContextReadOnly(context);
        std::array<float, 3> shown{};

        for (size_t channel = 0; channel < shown.size(); ++channel)
        {
            const float linear =
                *static_cast<const float*>(foundation::reflect::FieldAddress(type.Fields[channel], value));
            shown[channel] = SrgbFromLinear(linear);
        }

        bool changed = false;
        bool deactivated = false;
        PushPathId(context.FieldPath);

        {
            const dd::ui::PropertyRow row(LeafLabel(context), 0.0f);
            ImGui::BeginDisabled(readOnly);
            changed = ImGui::ColorEdit3("##color", shown.data(), ImGuiColorEditFlags_DisplayHex);
            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::EndDisabled();
        }

        ImGui::PopID();

        if ((changed || deactivated) && !readOnly)
        {
            std::string json{ "{" };

            for (size_t channel = 0; channel < shown.size(); ++channel)
            {
                std::format_to(std::back_inserter(json), "{}\"{}\":{}", channel == 0 ? "" : ",",
                               type.Fields[channel].Name, LinearFromSrgb(shown[channel]));
            }

            json += "}";
            EmitJson(context, std::move(json),
                     deactivated ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview);
        }
    }

    void DrawQuaternionTag(const dd::ui::DrawContext& context,
                           const foundation::reflect::TypeInfo& type,
                           const void* value)
    {
        const bool isQuaternion = value != nullptr && type.Kind == foundation::reflect::TypeKind::Sequence
            && type.Element != nullptr && type.Element().Kind == foundation::reflect::TypeKind::Float32
            && type.ElementCount != nullptr && type.ElementAt != nullptr && type.ElementCount(value) == 4;

        if (!isQuaternion)
        {
            const dd::ui::ErasedDrawerFn fallback = context.Owner.Registry().ResolveKindFallback(type.Kind);

            if (fallback != nullptr)
            {
                fallback(context, type, value);
            }

            return;
        }

        std::array<double, 4> quaternion{};

        for (int64_t index = 0; index < 4; ++index)
        {
            quaternion[static_cast<size_t>(index)] = *static_cast<const float*>(type.ElementAt(value, index));
        }

        std::array<double, 3> degrees = dd::ui::EulerDegreesFromQuaternion(quaternion);
        const bool readOnly = IsContextReadOnly(context);
        PushPathId(context.FieldPath);

        // while a field is held the angles come from here, so that they do not jump between equal rotations
        ImGuiStorage* storage = ImGui::GetStateStorage();
        const std::array<ImGuiID, 3> keys{ ImGui::GetID("x"), ImGui::GetID("y"), ImGui::GetID("z") };
        const ImGuiID heldKey = ImGui::GetID("held");

        if (storage->GetBool(heldKey, false))
        {
            for (size_t axis = 0; axis < degrees.size(); ++axis)
            {
                degrees[axis] = storage->GetFloat(keys[axis], static_cast<float>(degrees[axis]));
            }
        }

        bool changed = false;
        bool deactivated = false;
        bool active = false;

        {
            const dd::ui::PropertyRow row(LeafLabel(context), 0.0f);
            ImGui::BeginDisabled(readOnly);

            {
                foundation::SmallVector<dd::ui::SizeSpec, 4> columns;
                columns.resize(degrees.size(), dd::ui::SizeSpec::FillEqual());
                dd::ui::BoxStyle boxStyle{};
                boxStyle.Gap = dd::ui::Px(dd::ui::CurrentTheme().Spacing.Space1);
                dd::ui::HBox hbox(row.ValueRect(), columns, boxStyle);
                constexpr std::array<const char*, 3> k_Axes{ "x", "y", "z" };

                for (size_t axis = 0; axis < degrees.size(); ++axis)
                {
                    [[maybe_unused]] const dd::ui::Rect cell = hbox.Next();
                    ImGui::PushID(k_Axes[axis]);
                    changed |= dd::ui::DrawLitDrag(dd::ui::LitDragParams
                    {
                        .Id = "##angle",
                        .Format = "%.1f",
                        .Speed = 0.5,
                    }, &degrees[axis]);
                    deactivated |= ImGui::IsItemDeactivatedAfterEdit();
                    active |= ImGui::IsItemActive();
                    DrawAxisMark(AxisColor(k_Axes[axis]));
                    ImGui::PopID();
                }
            }

            ImGui::EndDisabled();
        }

        storage->SetBool(heldKey, active);

        for (size_t axis = 0; axis < degrees.size(); ++axis)
        {
            storage->SetFloat(keys[axis], static_cast<float>(degrees[axis]));
        }

        ImGui::PopID();

        if ((changed || deactivated) && !readOnly)
        {
            const std::array<double, 4> result = dd::ui::QuaternionFromEulerDegrees(degrees);
            EmitJson(context,
                     std::format("[{},{},{},{}]", static_cast<float>(result[0]), static_cast<float>(result[1]),
                                 static_cast<float>(result[2]), static_cast<float>(result[3])),
                     deactivated ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview);
        }
    }

    void DrawColorTag(const dd::ui::DrawContext& context,
                      const foundation::reflect::TypeInfo& type,
                      const void* value,
                      bool has_alpha)
    {
        if (value == nullptr)
        {
            return;
        }

        if (!has_alpha && IsFloatTuple(type) && type.Fields.size() == 3)
        {
            DrawColorStruct(context, type, value);
            return;
        }

        const int64_t expectedCount = has_alpha ? 4 : 3;
        const bool validSequence = type.Kind == foundation::reflect::TypeKind::Sequence
            && type.Element != nullptr
            && type.Element().Kind == foundation::reflect::TypeKind::Float32
            && type.ElementCount != nullptr
            && type.ElementAt != nullptr
            && type.ElementCount(value) == expectedCount;

        if (!validSequence)
        {
            const dd::ui::ErasedDrawerFn fallback = context.Owner.Registry().ResolveKindFallback(type.Kind);

            if (fallback != nullptr)
            {
                fallback(context, type, value);
            }

            return;
        }

        const bool readOnly = IsContextReadOnly(context) || !type.ElementsAreWritable;
        foundation::SmallVector<float, 4> color;
        color.resize(static_cast<size_t>(expectedCount), 0.0f);

        for (int64_t index = 0; index < expectedCount; ++index)
        {
            const void* elemPtr = type.ElementAt(value, index);
            color[static_cast<size_t>(index)] = *static_cast<const float*>(elemPtr);
        }

        const std::string_view label = LeafLabel(context);
        bool changed = false;
        bool deactivated = false;

        {
            dd::ui::PropertyRow row(label, 0.0f);
            PushPathId(context.FieldPath);
            ImGui::BeginDisabled(readOnly);
            changed = has_alpha ? ImGui::ColorEdit4("##color", color.data(), ImGuiColorEditFlags_None)
                                : ImGui::ColorEdit3("##color", color.data(), ImGuiColorEditFlags_None);
            deactivated = ImGui::IsItemDeactivatedAfterEdit();
            ImGui::EndDisabled();
            ImGui::PopID();
        }

        if ((changed || deactivated) && !readOnly)
        {
            const dd::ui::CommitKind commit =
                deactivated ? dd::ui::CommitKind::Commit : dd::ui::CommitKind::Preview;

            for (int64_t index = 0; index < expectedCount; ++index)
            {
                const std::string elemPath = BuildIndexPath(context.FieldPath, index);
                EmitPathScalarProposal(context,
                                       elemPath,
                                       static_cast<double>(color[static_cast<size_t>(index)]),
                                       commit);
            }
        }
    }

    void DrawColorRgbTag(const dd::ui::DrawContext& context,
                         const foundation::reflect::TypeInfo& type,
                         const void* value)
    {
        DrawColorTag(context, type, value, false);
    }

    void DrawColorRgbaTag(const dd::ui::DrawContext& context,
                          const foundation::reflect::TypeInfo& type,
                          const void* value)
    {
        DrawColorTag(context, type, value, true);
    }
}
