#include "GraphJson.hpp"
#include "ContentDiagnostic.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "SourceKind.hpp"
#include "SourceTable.hpp"
#include "content/JsonDecode.hpp"
#include "content/JsonSink.hpp"
#include "content/JsonWriter.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    using nlohmann::json;

    using NodeIndexMap = std::unordered_map<std::string, uint32_t>;

    struct SourceFiles
    {
        std::filesystem::path BaseDirectory;
        cc::SourceTable* Table{ nullptr };
    };

    [[nodiscard]] std::expected<cc::GraphFile, std::vector<cc::Diagnostic>> ReadGraph(std::string_view json_text,
                                                                                    const cc::KindRegistry& registry,
                                                                                    const SourceFiles& sources);

    [[nodiscard]] cc::Diagnostic MakeFileError(cc::DiagnosticCode code, std::string message);
    [[nodiscard]] cc::Diagnostic MakeNodeError(cc::DiagnosticCode code, uint32_t node, std::string message);

    void CheckMembers(const json& object, std::span<const std::string_view> known, std::string_view where,
                      std::vector<cc::Diagnostic>& diagnostics);
    [[nodiscard]] std::optional<std::string> ReadString(const json& object, std::string_view member,
                                                        std::string_view where,
                                                        std::vector<cc::Diagnostic>& diagnostics);
    [[nodiscard]] const json* ReadEnvelope(const json& root, std::vector<cc::Diagnostic>& diagnostics);

    void ReadNodes(const json& nodes, const cc::KindRegistry& registry, const SourceFiles& sources,
                   cc::GraphFile& file, NodeIndexMap& node_indices, std::vector<cc::Diagnostic>& diagnostics);
    void ReadNode(const json& node, uint32_t index, const cc::KindRegistry& registry, const SourceFiles& sources,
                  cc::GraphFile& file, NodeIndexMap& node_indices, std::vector<cc::Diagnostic>& diagnostics);
    void ReadSourceNode(const json& node, uint32_t index, const SourceFiles& sources, cc::GraphFile& file,
                        std::vector<cc::Diagnostic>& diagnostics);
    void ReadParams(const json* params, uint32_t index, const cc::KindOps& kind, cc::AuthoredNode& node,
                    std::vector<cc::Diagnostic>& diagnostics);

    void ReadEdges(const json& edges, const NodeIndexMap& node_indices, cc::GraphFile& file,
                   std::vector<cc::Diagnostic>& diagnostics);
    [[nodiscard]] std::optional<uint32_t> FindNode(const NodeIndexMap& node_indices, const std::string& name,
                                                   std::string_view where,
                                                   std::vector<cc::Diagnostic>& diagnostics);

    // Finds what the reader would refuse.
    void CheckBeforeWrite(const cc::GraphFile& file, std::vector<cc::Diagnostic>& diagnostics);
    [[nodiscard]] std::string_view SourcePathOf(const cc::GraphFile& file, size_t node);
    void WriteMember(foundation::content::JsonSink& sink, std::string_view member, std::string_view value);
    void WriteNode(foundation::content::JsonSink& sink, const cc::GraphFile& file, size_t node);
    void WriteEdge(foundation::content::JsonSink& sink, const cc::GraphFile& file, const cc::AuthoredEdge& edge);

    constexpr std::string_view k_EnvelopeMembers[]{ "schema", "version", "data" };
    constexpr std::string_view k_DataMembers[]{ "nodes", "edges" };
    constexpr std::string_view k_NodeMembers[]{ "name", "kind", "params" };
    constexpr std::string_view k_SourceNodeMembers[]{ "name", "kind", "file" };
    constexpr std::string_view k_EdgeMembers[]{ "from", "output", "to", "slot" };
}

namespace cc
{
    std::expected<GraphFile, std::vector<Diagnostic>> ReadGraphJson(std::string_view json_text,
                                                                    const KindRegistry& registry)
    {
        return ReadGraph(json_text, registry, SourceFiles{});
    }

    std::expected<GraphFile, std::vector<Diagnostic>> ReadGraphJson(std::string_view json_text,
                                                                    const KindRegistry& registry,
                                                                    const std::filesystem::path& base_directory,
                                                                    SourceTable& sources)
    {
        return ReadGraph(json_text, registry, SourceFiles{ .BaseDirectory = base_directory, .Table = &sources });
    }

    std::expected<std::string, std::vector<Diagnostic>> WriteGraphJson(const GraphFile& file)
    {
        std::vector<Diagnostic> diagnostics;
        CheckBeforeWrite(file, diagnostics);

        if (!diagnostics.empty())
        {
            return std::unexpected(std::move(diagnostics));
        }

        // JsonSink does not write the type name of a struct that is not in a variant
        foundation::content::JsonSink sink{ foundation::content::JsonStyle::Pretty };
        sink.BeginStruct({});
        WriteMember(sink, "schema", k_GraphFileSchema);
        sink.BeginField("version");
        sink.WriteInt(k_GraphFileVersion, sizeof(k_GraphFileVersion), true);
        sink.BeginField("data");
        sink.BeginStruct({});
        sink.BeginField("nodes");
        sink.BeginArray(file.Graph.Nodes.size());

        for (size_t node = 0; node < file.Graph.Nodes.size(); ++node)
        {
            WriteNode(sink, file, node);
        }

        sink.EndArray();
        sink.BeginField("edges");
        sink.BeginArray(file.Graph.Edges.size());

        for (const AuthoredEdge& edge : file.Graph.Edges)
        {
            WriteEdge(sink, file, edge);
        }

        sink.EndArray();
        sink.EndStruct();
        sink.EndStruct();
        foundation::content::JsonResult<std::string> text = sink.Finish();

        // the writer copies strings as they are, and the reader refuses a whole file for one byte that is not UTF-8
        if (!text.has_value() || !json::accept(*text))
        {
            diagnostics.push_back(MakeFileError(DiagnosticCode::GraphNotSaved,
                                                "a name or a parameter of the graph has text that is not UTF-8"));

            return std::unexpected(std::move(diagnostics));
        }

        return std::move(*text);
    }
}

namespace
{
    std::expected<cc::GraphFile, std::vector<cc::Diagnostic>> ReadGraph(std::string_view json_text,
                                                                        const cc::KindRegistry& registry,
                                                                        const SourceFiles& sources)
    {
        std::vector<cc::Diagnostic> diagnostics;

        // Non-throwing parse: invalid JSON yields a discarded value.
        const json root = json::parse(json_text, nullptr, false);

        if (root.is_discarded() || !root.is_object())
        {
            diagnostics.push_back(MakeFileError(cc::DiagnosticCode::MalformedGraphFile,
                                                "the file is not a JSON object"));

            return std::unexpected(std::move(diagnostics));
        }

        const json* data = ReadEnvelope(root, diagnostics);

        if (data == nullptr)
        {
            return std::unexpected(std::move(diagnostics));
        }

        CheckMembers(*data, k_DataMembers, "data", diagnostics);

        const auto nodes = data->find("nodes");
        const auto edges = data->find("edges");
        const bool hasNodes = nodes != data->end() && nodes->is_array();
        const bool hasEdges = edges != data->end() && edges->is_array();

        if (!hasNodes || !hasEdges)
        {
            diagnostics.push_back(MakeFileError(cc::DiagnosticCode::MalformedGraphFile,
                                                "data needs a \"nodes\" array and an \"edges\" array"));

            return std::unexpected(std::move(diagnostics));
        }

        cc::GraphFile file;
        NodeIndexMap nodeIndices;

        ReadNodes(*nodes, registry, sources, file, nodeIndices, diagnostics);
        ReadEdges(*edges, nodeIndices, file, diagnostics);

        if (!diagnostics.empty())
        {
            return std::unexpected(std::move(diagnostics));
        }

        return file;
    }

    cc::Diagnostic MakeFileError(cc::DiagnosticCode code, std::string message)
    {
        return cc::Diagnostic
        {
            .Level = cc::Severity::Error,
            .Code = code,
            .Message = std::move(message),
        };
    }

    cc::Diagnostic MakeNodeError(cc::DiagnosticCode code, uint32_t node, std::string message)
    {
        return cc::Diagnostic
        {
            .Level = cc::Severity::Error,
            .Code = code,
            .Nodes = { node },
            .Message = std::move(message),
        };
    }

    void CheckMembers(const json& object, std::span<const std::string_view> known, std::string_view where,
                      std::vector<cc::Diagnostic>& diagnostics)
    {
        for (const auto& item : object.items())
        {
            const std::string& member = item.key();

            if (std::ranges::find(known, member) == known.end())
            {
                diagnostics.push_back(MakeFileError(cc::DiagnosticCode::MalformedGraphFile,
                                                    std::format("{} has an unknown member \"{}\"", where, member)));
            }
        }
    }

    std::optional<std::string> ReadString(const json& object, std::string_view member, std::string_view where,
                                          std::vector<cc::Diagnostic>& diagnostics)
    {
        const auto found = object.find(std::string{ member });

        if (found == object.end() || !found->is_string())
        {
            diagnostics.push_back(MakeFileError(cc::DiagnosticCode::MalformedGraphFile,
                                                std::format("{} needs a string \"{}\"", where, member)));

            return std::nullopt;
        }

        return found->get<std::string>();
    }

    const json* ReadEnvelope(const json& root, std::vector<cc::Diagnostic>& diagnostics)
    {
        CheckMembers(root, k_EnvelopeMembers, "the file", diagnostics);

        const std::optional<std::string> schema = ReadString(root, "schema", "the file", diagnostics);

        if (!schema.has_value())
        {
            return nullptr;
        }

        if (*schema != cc::k_GraphFileSchema)
        {
            diagnostics.push_back(MakeFileError(cc::DiagnosticCode::UnsupportedGraphFile,
                                                std::format("the schema is \"{}\", not \"{}\"", *schema,
                                                            cc::k_GraphFileSchema)));

            return nullptr;
        }

        const auto version = root.find("version");

        if (version == root.end() || !version->is_number_integer())
        {
            diagnostics.push_back(MakeFileError(cc::DiagnosticCode::MalformedGraphFile,
                                                "the file needs an integer \"version\""));

            return nullptr;
        }

        const int64_t versionNumber = version->get<int64_t>();

        if (versionNumber != cc::k_GraphFileVersion)
        {
            diagnostics.push_back(MakeFileError(cc::DiagnosticCode::UnsupportedGraphFile,
                                                std::format("version {} is not supported; this reader knows "
                                                            "version {}", versionNumber, cc::k_GraphFileVersion)));

            return nullptr;
        }

        const auto data = root.find("data");

        if (data == root.end() || !data->is_object())
        {
            diagnostics.push_back(MakeFileError(cc::DiagnosticCode::MalformedGraphFile,
                                                "the file needs a \"data\" object"));

            return nullptr;
        }

        return &*data;
    }

    void ReadNodes(const json& nodes, const cc::KindRegistry& registry, const SourceFiles& sources,
                   cc::GraphFile& file, NodeIndexMap& node_indices, std::vector<cc::Diagnostic>& diagnostics)
    {
        file.Graph.Nodes.resize(nodes.size());
        file.NodeNames.resize(nodes.size());
        file.NodeFiles.resize(nodes.size());

        for (size_t index = 0; index < nodes.size(); ++index)
        {
            ReadNode(nodes[index], static_cast<uint32_t>(index), registry, sources, file, node_indices, diagnostics);
        }
    }

    void ReadNode(const json& node, uint32_t index, const cc::KindRegistry& registry, const SourceFiles& sources,
                  cc::GraphFile& file, NodeIndexMap& node_indices, std::vector<cc::Diagnostic>& diagnostics)
    {
        const std::string where = std::format("node {}", index);

        if (!node.is_object())
        {
            diagnostics.push_back(MakeNodeError(cc::DiagnosticCode::MalformedGraphFile, index,
                                                std::format("{} is not an object", where)));

            return;
        }

        const auto kindMember = node.find("kind");
        const bool isSource = kindMember != node.end() && kindMember->is_string() &&
                              kindMember->get_ref<const std::string&>() == cc::SourceKind::Name;
        const std::span<const std::string_view> members = isSource ? std::span{ k_SourceNodeMembers }
                                                                   : std::span{ k_NodeMembers };
        CheckMembers(node, members, where, diagnostics);

        const std::optional<std::string> name = ReadString(node, "name", where, diagnostics);

        if (name.has_value())
        {
            const auto [existing, inserted] = node_indices.try_emplace(*name, index);

            if (!inserted)
            {
                diagnostics.push_back(cc::Diagnostic
                {
                    .Level = cc::Severity::Error,
                    .Code = cc::DiagnosticCode::DuplicateNodeName,
                    .Nodes = { existing->second, index },
                    .Message = std::format("nodes {} and {} are both named \"{}\"", existing->second, index, *name),
                });
            }

            file.NodeNames[index] = *name;
        }

        const std::optional<std::string> kindName = ReadString(node, "kind", where, diagnostics);

        if (!kindName.has_value())
        {
            return;
        }

        file.Graph.Nodes[index].KindName = *kindName;

        const std::optional<cc::KindId> kindId = registry.Find(*kindName);

        if (!kindId.has_value())
        {
            diagnostics.push_back(MakeNodeError(cc::DiagnosticCode::UnknownKind, index,
                                                std::format("{} has the kind \"{}\", which is not registered", where,
                                                            *kindName)));

            return;
        }

        if (isSource)
        {
            ReadSourceNode(node, index, sources, file, diagnostics);

            return;
        }

        const auto params = node.find("params");
        const json* paramsValue = params == node.end() ? nullptr : &*params;

        ReadParams(paramsValue, index, registry.Ops(*kindId), file.Graph.Nodes[index], diagnostics);
    }

    void ReadSourceNode(const json& node, uint32_t index, const SourceFiles& sources, cc::GraphFile& file,
                        std::vector<cc::Diagnostic>& diagnostics)
    {
        const std::optional<std::string> path = ReadString(node, "file", std::format("node {}", index), diagnostics);

        if (!path.has_value())
        {
            return;
        }

        if (sources.Table == nullptr)
        {
            diagnostics.push_back(MakeNodeError(cc::DiagnosticCode::SourceFileNotReadable, index,
                                                std::format("node {} reads the file \"{}\", and the caller gave no "
                                                            "source table", index, *path)));

            return;
        }

        // JSON text is UTF-8
        const std::filesystem::path relative{ std::u8string{ path->begin(), path->end() } };
        const std::expected<foundation::content::BlobKey, cc::Diagnostic> contents =
            sources.Table->Add(sources.BaseDirectory / relative);

        if (!contents.has_value())
        {
            cc::Diagnostic unreadable = contents.error();
            unreadable.Nodes = { index };
            diagnostics.push_back(std::move(unreadable));

            return;
        }

        file.Graph.Nodes[index] = cc::MakeSourceNode(*contents);
        file.NodeFiles[index] = *path;
    }

    void ReadParams(const json* params, uint32_t index, const cc::KindOps& kind, cc::AuthoredNode& node,
                    std::vector<cc::Diagnostic>& diagnostics)
    {
        // Omitted params still route through DecodeParams("{}") to produce default-initialized ParamsBox.
        std::string paramsText{ "{}" };

        if (params != nullptr)
        {
            if (!params->is_object())
            {
                diagnostics.push_back(MakeNodeError(cc::DiagnosticCode::MalformedGraphFile, index,
                                                    std::format("node {}: \"params\" is not an object", index)));

                return;
            }

            paramsText = params->dump(-1, ' ', false, json::error_handler_t::replace);
        }

        // Strict decoding catches misspelled fields instead of silently falling back to defaults. A saved NaN must not
        // keep the whole graph from opening: Ingest() refuses it, and names the field.
        constexpr foundation::content::DecodeOptions k_Options
        {
            .IgnoreUnknownFields = false,
            .ClampOutOfRange = false,
            .AcceptNonFinite = true,
        };
        cc::ParamsDecode decoded = kind.DecodeParams(paramsText, k_Options);

        // Treat decode warnings as errors so authored graph files must match schema exactly.
        const std::vector<foundation::content::DecodeIssue>* issueLists[]{ &decoded.Issues.Errors,
                                                                          &decoded.Issues.Warnings };

        bool hasIssue = false;

        for (const std::vector<foundation::content::DecodeIssue>* issues : issueLists)
        {
            for (const foundation::content::DecodeIssue& issue : *issues)
            {
                hasIssue = true;

                diagnostics.push_back(cc::Diagnostic
                {
                    .Level = cc::Severity::Error,
                    .Code = cc::DiagnosticCode::InvalidParams,
                    .Nodes = { index },
                    .FieldPath = issue.Path,
                    .Message = std::format("node {} ({}): {}: {}", index, kind.Name,
                                           foundation::content::ToString(issue.Kind), issue.Message),
                });
            }
        }

        if (!hasIssue)
        {
            node.Params = std::move(decoded.Params);
        }
    }

    void ReadEdges(const json& edges, const NodeIndexMap& node_indices, cc::GraphFile& file,
                   std::vector<cc::Diagnostic>& diagnostics)
    {
        for (size_t index = 0; index < edges.size(); ++index)
        {
            const json& edge = edges[index];
            const std::string where = std::format("edge {}", index);

            if (!edge.is_object())
            {
                diagnostics.push_back(MakeFileError(cc::DiagnosticCode::MalformedGraphFile,
                                                    std::format("{} is not an object", where)));

                continue;
            }

            CheckMembers(edge, k_EdgeMembers, where, diagnostics);

            const std::optional<std::string> from = ReadString(edge, "from", where, diagnostics);
            const std::optional<std::string> output = ReadString(edge, "output", where, diagnostics);
            const std::optional<std::string> to = ReadString(edge, "to", where, diagnostics);
            const std::optional<std::string> slot = ReadString(edge, "slot", where, diagnostics);
            const bool isComplete = from.has_value() && output.has_value() && to.has_value() && slot.has_value();

            if (!isComplete)
            {
                continue;
            }

            const std::optional<uint32_t> fromNode = FindNode(node_indices, *from, where, diagnostics);
            const std::optional<uint32_t> toNode = FindNode(node_indices, *to, where, diagnostics);

            if (!fromNode.has_value() || !toNode.has_value())
            {
                continue;
            }

            file.Graph.Edges.push_back(cc::AuthoredEdge
            {
                .FromNode = *fromNode,
                .FromOutput = *output,
                .ToNode = *toNode,
                .ToSlot = *slot,
            });
        }
    }

    std::optional<uint32_t> FindNode(const NodeIndexMap& node_indices, const std::string& name,
                                     std::string_view where, std::vector<cc::Diagnostic>& diagnostics)
    {
        const auto found = node_indices.find(name);

        if (found == node_indices.end())
        {
            diagnostics.push_back(MakeFileError(cc::DiagnosticCode::UnknownNodeName,
                                                std::format("{} names the node \"{}\", which the file does not "
                                                            "have", where, name)));

            return std::nullopt;
        }

        return found->second;
    }

    void CheckBeforeWrite(const cc::GraphFile& file, std::vector<cc::Diagnostic>& diagnostics)
    {
        const size_t nodeCount = file.Graph.Nodes.size();

        if (file.NodeNames.size() != nodeCount)
        {
            diagnostics.push_back(MakeFileError(cc::DiagnosticCode::GraphNotSaved,
                                                std::format("the graph has {} nodes and {} names", nodeCount,
                                                            file.NodeNames.size())));

            return;
        }

        NodeIndexMap nodeIndices;

        for (size_t node = 0; node < nodeCount; ++node)
        {
            const uint32_t index = static_cast<uint32_t>(node);
            const std::string& name = file.NodeNames[node];
            const auto [existing, inserted] = nodeIndices.try_emplace(name, index);

            if (!inserted)
            {
                diagnostics.push_back(cc::Diagnostic
                {
                    .Level = cc::Severity::Error,
                    .Code = cc::DiagnosticCode::DuplicateNodeName,
                    .Nodes = { existing->second, index },
                    .Message = std::format("nodes {} and {} are both named \"{}\"", existing->second, index, name),
                });
            }

            const bool isSource = file.Graph.Nodes[node].KindName == cc::SourceKind::Name;

            if (isSource && SourcePathOf(file, node).empty())
            {
                diagnostics.push_back(MakeNodeError(cc::DiagnosticCode::GraphNotSaved, index,
                                                    std::format("node \"{}\" reads a file, and its path is not known", name)));
            }
        }

        for (size_t index = 0; index < file.Graph.Edges.size(); ++index)
        {
            const cc::AuthoredEdge& edge = file.Graph.Edges[index];

            if (edge.FromNode >= nodeCount || edge.ToNode >= nodeCount)
            {
                diagnostics.push_back(MakeFileError(cc::DiagnosticCode::DanglingEdge,
                                                    std::format("edge {} runs from node {} to node {}, and the graph has {} nodes",
                                                                index, edge.FromNode, edge.ToNode, nodeCount)));
            }
        }
    }

    std::string_view SourcePathOf(const cc::GraphFile& file, size_t node)
    {
        return node < file.NodeFiles.size() ? std::string_view{ file.NodeFiles[node] } : std::string_view{};
    }

    void WriteMember(foundation::content::JsonSink& sink, std::string_view member, std::string_view value)
    {
        sink.BeginField(member);
        sink.WriteString(value);
    }

    void WriteNode(foundation::content::JsonSink& sink, const cc::GraphFile& file, size_t node)
    {
        const cc::AuthoredNode& authored = file.Graph.Nodes[node];
        sink.BeginStruct({});
        WriteMember(sink, "name", file.NodeNames[node]);
        WriteMember(sink, "kind", authored.KindName);

        if (authored.KindName == cc::SourceKind::Name)
        {
            WriteMember(sink, "file", SourcePathOf(file, node));
        }
        else if (!authored.Params.IsEmpty())
        {
            sink.BeginField("params");
            authored.Params.Encode(sink);
        }

        sink.EndStruct();
    }

    void WriteEdge(foundation::content::JsonSink& sink, const cc::GraphFile& file, const cc::AuthoredEdge& edge)
    {
        sink.BeginStruct({});
        WriteMember(sink, "from", file.NodeNames[edge.FromNode]);
        WriteMember(sink, "output", edge.FromOutput);
        WriteMember(sink, "to", file.NodeNames[edge.ToNode]);
        WriteMember(sink, "slot", edge.ToSlot);
        sink.EndStruct();
    }
}
