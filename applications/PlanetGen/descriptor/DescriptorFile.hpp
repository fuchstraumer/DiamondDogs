#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_DESCRIPTOR_FILE_HPP
#define DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_DESCRIPTOR_FILE_HPP
#include "PlanetDescriptor.hpp"
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace planet
{
enum class DescriptorIssueKind : uint8_t
{
    Invalid = 0,
    FileNotReadable,
    BadDocument,
    NotAQuantity,
    MissingValue,
    MissingUnits,
    UnknownUnits,
    UnknownCase,
    OutOfRange,
    Contradiction,
};

[[nodiscard]] std::string_view ToString(DescriptorIssueKind kind) noexcept;

struct DescriptorIssue
{
    DescriptorIssueKind Kind{ DescriptorIssueKind::Invalid };
    // for example "Body.Radius". Empty when the issue concerns the whole file
    std::string Field;
    std::string Message;
};

struct DescriptorResult
{
    PlanetDescriptor Descriptor;
    // the fields that the file does not contain, so they have the value of Earth
    std::vector<std::string> EarthFields;
    // every problem of the file, not only the first one
    std::vector<DescriptorIssue> Issues;

    [[nodiscard]] bool Succeeded() const noexcept;
};

/** @brief Reads one world from JSON text and checks every unit and limit. */
[[nodiscard]] DescriptorResult ParsePlanetDescriptor(std::string_view json_text);

[[nodiscard]] DescriptorResult LoadPlanetDescriptor(const std::filesystem::path& file_path);

/** @brief Checks the limits and contradictions of a descriptor that did not come from a file, such as one
 *  that an editor changed. */
[[nodiscard]] std::vector<DescriptorIssue> FindDescriptorIssues(const PlanetDescriptor& descriptor);

/** @brief Returns the JSON text of a valid descriptor, with each quantity on one line. */
[[nodiscard]] std::string WritePlanetDescriptor(const PlanetDescriptor& descriptor);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_DESCRIPTOR_DESCRIPTOR_FILE_HPP
