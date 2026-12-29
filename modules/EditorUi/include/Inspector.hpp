#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_INSPECTOR_HPP
#define DIAMOND_DOGS_EDITOR_UI_INSPECTOR_HPP
#include "EditProposal.hpp"
#include "Remap.hpp"
#include "UiTheme.hpp"
#include "reflect/TypeInfo.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>


namespace dd::ui
{
    struct FieldDecoration
    {
        // a numeric row shows it inside its field, right-aligned; other rows show it as a note
        std::string SecondaryText;
        std::string HintText;
        // the hint is a warning, in the warning color
        bool HintIsWarning{ false };
    };

    using FieldDecoratorFn = std::optional<FieldDecoration> (*)(std::string_view field_path,
                                                                const void* user_data);

    struct FieldDecorator
    {
        FieldDecoratorFn Callback{ nullptr };
        const void* UserData{ nullptr };
    };

    inline constexpr FieldDecorator k_NoDecorator{};

    class Inspector;

    struct DrawContext
    {
        const Inspector& Owner;
        EditProposalSink& Proposals;
        uint64_t TargetId{ 0u };
        std::string_view FieldPath;
        const foundation::reflect::FieldMetadata* Metadata{ nullptr };
        bool ReadOnly{ false };
        FieldDecorator Decorator{};
        // the same field in a default-constructed root object, for reset and the non-default mark. Null when
        // the Inspector has no default (inside sequences, optionals and variants)
        const void* Default{ nullptr };
        // what the decorator returned for this field, or null
        const FieldDecoration* Decoration{ nullptr };
        // what the author reads beside the value. Empty means the metadata's label, or the name in sentence case
        std::string_view Label;

        void DrawDefaultFields(const foundation::reflect::TypeInfo& type,
                               const void* object,
                               FieldDecorator decorator) const;
        void EmitScalarProposal(OwnedScalarValue value, CommitKind commit) const;
        void EmitOpProposal(ProposalOp op, int64_t int_argument, CommitKind commit) const;
    };

    using ErasedDrawerFn = void (*)(const DrawContext& context,
                                    const foundation::reflect::TypeInfo& type,
                                    const void* value);

    /** @brief Maps UI widget tags and reflected type names to immediate-mode drawers. */
    class WidgetRegistry
    {
    public:
        WidgetRegistry();
        ~WidgetRegistry();

        void RegisterTag(std::string_view tag, ErasedDrawerFn drawer);
        void RegisterTypeName(std::string_view type_name, ErasedDrawerFn drawer);
        void RegisterBuiltins();

        [[nodiscard]] RemapRegistry& Remaps() noexcept;
        [[nodiscard]] const RemapRegistry& Remaps() const noexcept;

        [[nodiscard]] ErasedDrawerFn Resolve(const foundation::reflect::TypeInfo& type,
                                             const foundation::reflect::FieldMetadata* metadata) const noexcept;
        [[nodiscard]] ErasedDrawerFn ResolveKindFallback(
            foundation::reflect::TypeKind kind) const noexcept;

    private:
        struct Entry
        {
            std::string Key;
            ErasedDrawerFn Drawer{ nullptr };
        };

        std::vector<Entry> tagDrawers;
        std::vector<Entry> typeNameDrawers;
        RemapRegistry remaps;
    };

    /** @brief Walks reflected values read-only and emits deferred EditProposal records on edits. */
    class Inspector
    {
    public:
        explicit Inspector(const WidgetRegistry& registry);

        [[nodiscard]] const WidgetRegistry& Registry() const noexcept;

        void DrawErased(uint64_t target_id,
                        std::string_view root_label,
                        const foundation::reflect::TypeInfo& type,
                        const void* object,
                        const void* defaults,
                        EditProposalSink& proposals,
                        FieldDecorator decorator) const;

        /** @brief Draws object. Reset and the non-default mark compare with a value-initialized T. */
        template<typename T>
        void Draw(uint64_t target_id,
                  std::string_view root_label,
                  const T& object,
                  EditProposalSink& proposals,
                  FieldDecorator decorator) const
        {
            const void* defaults = nullptr;

            if constexpr (std::is_default_constructible_v<T>)
            {
                static const T k_Defaults{};
                defaults = &k_Defaults;
            }

            DrawErased(target_id,
                       root_label,
                       foundation::reflect::GetTypeInfo<T>(),
                       &object,
                       defaults,
                       proposals,
                       decorator);
        }

    private:
        const WidgetRegistry& registry;
    };
}

#endif // !DIAMOND_DOGS_EDITOR_UI_INSPECTOR_HPP
