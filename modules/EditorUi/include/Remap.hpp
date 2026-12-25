#pragma once
#ifndef DIAMOND_DOGS_EDITOR_UI_REMAP_HPP
#define DIAMOND_DOGS_EDITOR_UI_REMAP_HPP
#include "EditProposal.hpp"
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dd::ui
{
    /** @brief One field that a remap sets: the field name in the edited struct, and its new value. */
    struct RemapWrite
    {
        std::string_view Field;
        double Value{ 0.0 };
    };

    inline constexpr int32_t k_MaxRemapWrites = 8;

    /** @brief How the Inspector draws a remap's control row. */
    struct RemapControl
    {
        std::string_view Label;
        std::string_view Doc;
        std::string_view Unit;
        std::string_view Format;
        // a data color name, as FieldUiMetadata::Tint
        std::string_view Tint;
        double Min{ 0.0 };
        double Max{ 1.0 };
    };

    /** @brief The seam between an artist's control and the fields that the reflection schema asks for. A remap
     *  reads its control value from the edited object, and turns a new control value plus the object into field
     *  writes. One control can set many fields. Remaps hold no state: the registry keeps a pointer. */
    class Remap
    {
    public:
        virtual ~Remap() = default;

        [[nodiscard]] virtual std::string_view Name() const noexcept = 0;
        [[nodiscard]] virtual RemapControl Control() const noexcept = 0;
        [[nodiscard]] virtual double Read(const void* object) const noexcept = 0;
        // fills writes from the front and returns how many it filled, at most k_MaxRemapWrites
        [[nodiscard]] virtual int32_t Write(double control_value,
                                            const void* object,
                                            std::span<RemapWrite> writes) const noexcept = 0;
    };

    /** @brief Remaps by the reflected type name that they edit, each drawn after one field of that type. */
    class RemapRegistry
    {
    public:
        struct Entry
        {
            std::string TypeName;
            // the Inspector draws the remap's row after this field, in that field's group
            std::string AfterField;
            const Remap* Target{ nullptr };
        };

        // a second registration with the same remap name replaces the first
        void Register(std::string_view type_name,
                      std::string_view after_field,
                      const Remap& remap);

        [[nodiscard]] const Remap* Find(std::string_view name) const noexcept;
        [[nodiscard]] std::span<const Entry> Entries() const noexcept;
        [[nodiscard]] int32_t Count() const noexcept;

    private:
        std::vector<Entry> entries;
    };

    /** @brief Turns one control value into SetScalar proposals. field_prefix is the path of the edited struct
     *  (empty at the root). Returns how many proposals it pushed. */
    int32_t ProposeRemap(const Remap& remap,
                         double control_value,
                         const void* object,
                         std::string_view field_prefix,
                         uint64_t target_id,
                         CommitKind commit,
                         EditProposalSink& proposals);
}

#endif // !DIAMOND_DOGS_EDITOR_UI_REMAP_HPP
