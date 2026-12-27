#pragma once
#ifndef DIAMOND_DOGS_CC_GRAPH_JSON_HPP
#define DIAMOND_DOGS_CC_GRAPH_JSON_HPP
#include "ContentDiagnostic.hpp"
#include "Ingest.hpp"
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace cc
{
    class KindRegistry;
    class SourceTable;

    inline constexpr std::string_view k_GraphFileSchema{ "cc.AuthoredGraph" };
    inline constexpr int64_t k_GraphFileVersion{ 1 };

    struct GraphFile
    {
        AuthoredGraph Graph;
        // Parallel to Graph.Nodes so Ingest diagnostics can resolve node indices back to authored names.
        std::vector<std::string> NodeNames;
    };

    // Parses schema v1 graph JSON and decodes node params; validates file structure only (Ingest validates the DAG).
    // This overload rejects cc.Source nodes.
    [[nodiscard]] std::expected<GraphFile, std::vector<Diagnostic>> ReadGraphJson(std::string_view json_text,
                                                                                const KindRegistry& registry);
    // Resolves cc.Source paths relative to base_directory and registers them in sources.
    [[nodiscard]] std::expected<GraphFile, std::vector<Diagnostic>> ReadGraphJson(
        std::string_view json_text, const KindRegistry& registry, const std::filesystem::path& base_directory,
        SourceTable& sources);
}

#endif // !DIAMOND_DOGS_CC_GRAPH_JSON_HPP
