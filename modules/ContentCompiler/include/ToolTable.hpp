#pragma once
#ifndef DIAMOND_DOGS_CC_TOOL_TABLE_HPP
#define DIAMOND_DOGS_CC_TOOL_TABLE_HPP
#include "ContentDiagnostic.hpp"
#include "SourceTable.hpp"
#include "content/Key.hpp"
#include <expected>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace cc
{
    // An outside program and every file that it loads from its own folder. A file that is missing from this list is not a
    // part of the key, and cc cannot find out.
    struct ToolDescription
    {
        std::filesystem::path Folder;
        // UTF-8, relative to Folder.
        std::string Program;
        std::vector<std::string> OtherFiles;
    };

    // Registry of outside programs. The key is the hash of the names and the contents of the files, so a moved folder
    // keeps it. Keeps the files open until destruction, so nobody can replace a program whose key is in use.
    class ToolTable
    {
    public:
        [[nodiscard]] std::expected<foundation::content::BlobKey, Diagnostic> Add(const ToolDescription& tool);
        // Returns the path of the program, or null for an unknown tool.
        [[nodiscard]] const std::filesystem::path* FindProgram(const foundation::content::BlobKey& tool) const;

    private:
        SourceTable files;
        std::unordered_map<foundation::content::BlobKey, std::filesystem::path,
                           foundation::content::KeyHasher<foundation::content::BlobTag>> programs;
    };
}

#endif // !DIAMOND_DOGS_CC_TOOL_TABLE_HPP
