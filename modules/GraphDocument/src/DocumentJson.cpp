#include "DocumentJson.hpp"
#include "ContentTypes.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "content/EncodeErased.hpp"
#include "content/JsonDecode.hpp"
#include "content/JsonSink.hpp"
#include "content/JsonWriter.hpp"
#include "reflect/TypeInfo.hpp"
#include "reflect/ValueAccess.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <set>
#include <span>
#include <system_error>
#include <utility>

namespace graphdoc
{

namespace
{
    using nlohmann::json;

    constexpr std::string_view k_FileMembers[]{ "schema", "version", "data" };
    constexpr std::string_view k_DataMembers[]{ "settings", "nodes" };
    constexpr std::string_view k_NodeMembers[]{ "id", "kind", "x", "y", "inputs", "params" };

    // Reads one file. Each function reports what it leaves out.
    class DocumentReader
    {
    public:
        DocumentReader(const cc::KindRegistry& _registry, const GraphSettings& _defaults);

        [[nodiscard]] DocumentRead Read(std::string_view json_text);

    private:
        // The inputs of a node are read after all nodes, because a wire can come from a later one.
        struct PendingInputs
        {
            NodeId Node;
            const json* Inputs{ nullptr };
        };

        [[nodiscard]] json parse(std::string_view json_text);
        // Null if the file is not one of ours.
        [[nodiscard]] const json* readEnvelope(const json& root);
        void readSettings(const json& data);
        void readNode(const json& node, size_t index);
        [[nodiscard]] float readCoordinate(const json& node, std::string_view member, NodeId id);
        void readInputs(const PendingInputs& pending);
        void readValues(const json& values, cc::ParamsBox& target, NodeId node, std::string_view owner);
        void checkMembers(const json& object, std::span<const std::string_view> known, NodeId node, std::string_view owner);
        void report(FileProblemKind kind, NodeId node, std::string message);

        const cc::KindRegistry* registry{ nullptr };
        const GraphSettings* defaults{ nullptr };
        GraphDocument document;
        std::vector<PendingInputs> pendingInputs;
        std::vector<FileProblem> problems;
    };

    void WriteNode(foundation::content::JsonSink& sink, const GraphDocument& document, const DocumentNode& node);
    void WriteParams(foundation::content::JsonSink& sink, const cc::ParamsBox& params, std::string_view replaced_field);
    // replaced_field is GraphSettings::ReplacedField.
    [[nodiscard]] bool HasStoredFields(const foundation::reflect::TypeInfo& type, std::string_view replaced_field);
    void WriteText(foundation::content::JsonSink& sink, std::string_view member, std::string_view value);
    // "4.Field": the wire comes from the output Field of node 4. One line for each wire, so a file is easy to compare.
    struct WireSource
    {
        NodeId Node;
        std::string_view Output;
    };
    [[nodiscard]] std::optional<WireSource> ParseWireSource(std::string_view text) noexcept;
    [[nodiscard]] std::string_view ReasonOf(EditResult result) noexcept;
}

std::string_view ToString(FileProblemKind kind) noexcept
{
    switch (kind)
    {
    case FileProblemKind::Invalid:
        return "Invalid";
    case FileProblemKind::NotADocument:
        return "NotADocument";
    case FileProblemKind::NewerVersion:
        return "NewerVersion";
    case FileProblemKind::Malformed:
        return "Malformed";
    case FileProblemKind::UnknownKind:
        return "UnknownKind";
    case FileProblemKind::BadNodeId:
        return "BadNodeId";
    case FileProblemKind::BadValue:
        return "BadValue";
    case FileProblemKind::RefusedWire:
        return "RefusedWire";
    case FileProblemKind::NotReadable:
        return "NotReadable";
    case FileProblemKind::NotWritten:
        return "NotWritten";
    }

    return "Invalid";
}

std::expected<std::string, FileProblem> WriteDocumentJson(const GraphDocument& document)
{
    // JsonSink does not write the type name of a struct that is not in a variant
    foundation::content::JsonSink sink{ foundation::content::JsonStyle::Pretty };
    sink.BeginStruct({});
    WriteText(sink, "schema", k_DocumentSchema);
    sink.BeginField("version");
    sink.WriteInt(k_DocumentVersion, sizeof(k_DocumentVersion), true);
    sink.BeginField("data");
    sink.BeginStruct({});

    if (!document.Settings().IsEmpty())
    {
        sink.BeginField("settings");
        document.Settings().Encode(sink);
    }

    sink.BeginField("nodes");
    sink.BeginArray(document.Nodes().size());

    for (const DocumentNode& node : document.Nodes())
    {
        WriteNode(sink, document, node);
    }

    sink.EndArray();
    sink.EndStruct();
    sink.EndStruct();
    foundation::content::JsonResult<std::string> text = sink.Finish();

    // the writer copies strings as they are, and a reader refuses the whole file for one byte that is not UTF-8
    if (!text.has_value() || !json::accept(*text))
    {
        return std::unexpected(FileProblem
        {
            .Kind = FileProblemKind::NotWritten,
            .Node = {},
            .Message = "A value of the graph has text that is not UTF-8.",
        });
    }

    text->push_back('\n');

    return std::move(*text);
}

DocumentRead ReadDocumentJson(std::string_view json_text, const cc::KindRegistry& registry, const GraphSettings& defaults)
{
    return DocumentReader{ registry, defaults }.Read(json_text);
}

GraphDocument MakeDocument(const cc::KindRegistry& registry, const GraphSettings& settings)
{
    return settings.Value.IsEmpty() ? GraphDocument{ registry } : GraphDocument{ registry, settings };
}

namespace
{
    DocumentReader::DocumentReader(const cc::KindRegistry& _registry, const GraphSettings& _defaults) :
        registry{ &_registry },
        defaults{ &_defaults },
        document{ MakeDocument(_registry, _defaults) }
    {
    }

    DocumentRead DocumentReader::Read(std::string_view json_text)
    {
        const json root = parse(json_text);
        const json* const data = readEnvelope(root);

        if (data == nullptr)
        {
            return DocumentRead{ .Document = std::nullopt, .Problems = std::move(problems) };
        }

        const auto nodes = data->find("nodes");

        if (nodes == data->end() || !nodes->is_array())
        {
            report(FileProblemKind::Malformed, {}, "The file has no list of nodes.");

            return DocumentRead{ .Document = std::nullopt, .Problems = std::move(problems) };
        }

        checkMembers(*data, k_DataMembers, {}, "The graph");
        readSettings(*data);

        for (size_t index = 0; index < nodes->size(); ++index)
        {
            readNode((*nodes)[index], index);
        }

        for (const PendingInputs& pending : pendingInputs)
        {
            readInputs(pending);
        }

        // the caller takes the content of this document, and no history
        GraphDocument result = MakeDocument(*registry, *defaults);
        result.ReplaceWith(std::move(document));

        return DocumentRead{ .Document = std::move(result), .Problems = std::move(problems) };
    }

    json DocumentReader::parse(std::string_view json_text)
    {
        // nlohmann keeps only the last of two equal members, for example after a merge by hand
        std::vector<std::set<std::string>> openObjects;
        const auto findRepeated = [this, &openObjects](int, json::parse_event_t event, json& parsed)
        {
            if (event == json::parse_event_t::object_start)
            {
                openObjects.emplace_back();
            }
            else if (event == json::parse_event_t::object_end)
            {
                openObjects.pop_back();
            }
            else if (event == json::parse_event_t::key)
            {
                const std::string& member = parsed.get_ref<const std::string&>();

                if (!openObjects.back().insert(member).second)
                {
                    report(FileProblemKind::Malformed, {},
                           std::format("The member \"{}\" is there twice in one place. The last one was used.", member));
                }
            }

            return true;
        };

        return json::parse(json_text, findRepeated, false);
    }

    const json* DocumentReader::readEnvelope(const json& root)
    {
        const auto fail = [this](FileProblemKind kind, std::string message) -> const json*
        {
            // what the parser found in a file that is not ours is of no use
            problems.clear();
            report(kind, {}, std::move(message));

            return nullptr;
        };

        if (root.is_discarded() || !root.is_object())
        {
            return fail(FileProblemKind::NotADocument, "The file is not complete JSON.");
        }

        const auto schema = root.find("schema");

        if (schema == root.end() || !schema->is_string() || schema->get_ref<const std::string&>() != k_DocumentSchema)
        {
            return fail(FileProblemKind::NotADocument, "The file is not a node graph.");
        }

        const auto version = root.find("version");

        if (version == root.end() || !version->is_number_integer() || version->get<int64_t>() < 1)
        {
            return fail(FileProblemKind::NotADocument, "The file has no valid version number.");
        }

        if (const int64_t number = version->get<int64_t>(); number > k_DocumentVersion)
        {
            return fail(FileProblemKind::NewerVersion,
                        std::format("A newer program wrote this file (version {}). This one reads version {}.", number,
                                    k_DocumentVersion));
        }

        const auto data = root.find("data");

        if (data == root.end() || !data->is_object())
        {
            return fail(FileProblemKind::NotADocument, "The file has no graph in it.");
        }

        checkMembers(root, k_FileMembers, {}, "The file");

        return &*data;
    }

    void DocumentReader::readSettings(const json& data)
    {
        const auto settings = data.find("settings");
        const bool isExpected = !defaults->Value.IsEmpty();

        if (settings == data.end() || !settings->is_object() || !isExpected)
        {
            if (isExpected || settings != data.end())
            {
                report(FileProblemKind::Malformed, {}, isExpected ? "The settings of the graph are missing. The defaults were used."
                                                                  : "The file has settings that this program does not know.");
            }

            return;
        }

        cc::ParamsBox values = defaults->Value;
        readValues(*settings, values, {}, "The graph");
        [[maybe_unused]] const EditResult result = document.SetSettings(std::move(values));
    }

    void DocumentReader::readNode(const json& node, size_t index)
    {
        if (!node.is_object())
        {
            report(FileProblemKind::Malformed, {}, std::format("Entry {} of the node list is not a node.", index + 1));

            return;
        }

        const auto idMember = node.find("id");
        const bool hasId = idMember != node.end() && idMember->is_number_unsigned() &&
                           idMember->get<uint64_t>() <= k_MaxRestoredId && idMember->get<uint64_t>() > 0u;

        if (!hasId)
        {
            report(FileProblemKind::BadNodeId, {},
                   std::format("Entry {} of the node list has no valid id. The node was left out.", index + 1));

            return;
        }

        const NodeId id{ idMember->get<uint32_t>() };
        const auto kindMember = node.find("kind");

        if (kindMember == node.end() || !kindMember->is_string())
        {
            report(FileProblemKind::Malformed, id, std::format("Node {} has no kind. It was left out.", id.Value));

            return;
        }

        const std::string& kindName = kindMember->get_ref<const std::string&>();
        const std::optional<cc::KindId> kind = registry->Find(kindName);

        if (!kind.has_value())
        {
            report(FileProblemKind::UnknownKind, id,
                   std::format("Node {} is a \"{}\", which this program does not have. It was left out.", id.Value, kindName));

            return;
        }

        const std::string owner = std::format("Node {} ({})", id.Value, kindName);
        checkMembers(node, k_NodeMembers, id, owner);
        cc::ParamsBox params = registry->Ops(*kind).DecodeParams("{}", foundation::content::DecodeOptions{}).Params;

        if (const auto values = node.find("params"); values != node.end())
        {
            readValues(*values, params, id, owner);
        }
        else if (HasStoredFields(params.Type(), defaults->ReplacedField))
        {
            report(FileProblemKind::Malformed, id, std::format("{} has no values. The defaults were used.", owner));
        }

        const CanvasPosition position{ .X = readCoordinate(node, "x", id), .Y = readCoordinate(node, "y", id) };

        if (document.RestoreNode(id, kindName, std::move(params), position) != EditResult::Success)
        {
            report(FileProblemKind::BadNodeId, id,
                   std::format("The id {} is there twice. The second node, a \"{}\", was left out.", id.Value, kindName));

            return;
        }

        if (const auto inputs = node.find("inputs"); inputs != node.end())
        {
            pendingInputs.push_back(PendingInputs{ .Node = id, .Inputs = &*inputs });
        }
    }

    float DocumentReader::readCoordinate(const json& node, std::string_view member, NodeId id)
    {
        const auto found = node.find(member);

        if (found != node.end() && found->is_number())
        {
            const double value = found->get<double>();

            if (std::abs(value) <= std::numeric_limits<float>::max())
            {
                return static_cast<float>(value);
            }
        }

        report(FileProblemKind::Malformed, id, std::format("Node {} has no valid \"{}\" position. It is at 0.", id.Value, member));

        return 0.0f;
    }

    void DocumentReader::readInputs(const PendingInputs& pending)
    {
        const uint32_t id = pending.Node.Value;

        if (!pending.Inputs->is_object())
        {
            report(FileProblemKind::Malformed, pending.Node, std::format("The inputs of node {} are not readable.", id));

            return;
        }

        for (const auto& [slot, value] : pending.Inputs->items())
        {
            const std::optional<WireSource> source =
                value.is_string() ? ParseWireSource(value.get_ref<const std::string&>()) : std::nullopt;

            if (!source.has_value())
            {
                report(FileProblemKind::Malformed, pending.Node,
                       std::format("The wire into \"{}\" of node {} is not readable. It was left out.", slot, id));

                continue;
            }

            const EditResult result = document.Connect({ source->Node, source->Output, pending.Node, slot });

            if (result != EditResult::Success)
            {
                report(FileProblemKind::RefusedWire, pending.Node,
                       std::format("The wire from node {} into \"{}\" of node {} was left out: {}.", source->Node.Value, slot,
                                   id, ReasonOf(result)));
            }
        }
    }

    void DocumentReader::readValues(const json& values, cc::ParamsBox& target, NodeId node, std::string_view owner)
    {
        // A value outside of its range is moved into it, and reported. A NaN was saved as the author left it.
        constexpr foundation::content::DecodeOptions k_Options
        {
            .IgnoreUnknownFields = false,
            .ClampOutOfRange = true,
            .AcceptNonFinite = true,
        };
        const std::string text = values.dump(-1, ' ', false, json::error_handler_t::replace);
        const foundation::content::DecodeResult decoded =
            foundation::content::DecodeJsonErased(target.Type(), target.MutableData(), text, k_Options);

        for (const std::vector<foundation::content::DecodeIssue>* const issues : { &decoded.Errors, &decoded.Warnings })
        {
            for (const foundation::content::DecodeIssue& issue : *issues)
            {
                const bool isDefault = issues == &decoded.Errors &&
                                       issue.Kind != foundation::content::DecodeIssueKind::UnknownField;
                report(FileProblemKind::BadValue, node,
                       std::format("{}{}{}: {}.{}", owner, issue.Path.empty() ? "" : ", ", issue.Path, issue.Message,
                                   isDefault ? " The default was used." : ""));
            }
        }
    }

    void DocumentReader::checkMembers(const json& object, std::span<const std::string_view> known, NodeId node,
                                      std::string_view owner)
    {
        for (const auto& item : object.items())
        {
            if (!std::ranges::contains(known, item.key()))
            {
                report(FileProblemKind::Malformed, node,
                       std::format("{} has the member \"{}\", which this program does not know.", owner, item.key()));
            }
        }
    }

    void DocumentReader::report(FileProblemKind kind, NodeId node, std::string message)
    {
        problems.push_back(FileProblem{ .Kind = kind, .Node = node, .Message = std::move(message) });
    }

    void WriteNode(foundation::content::JsonSink& sink, const GraphDocument& document, const DocumentNode& node)
    {
        const cc::KindOps& kind = document.Kinds().Ops(node.Kind);
        sink.BeginStruct({});
        sink.BeginField("id");
        sink.WriteInt(int64_t{ node.Id.Value }, sizeof(node.Id.Value), false);
        WriteText(sink, "kind", kind.Name);
        sink.BeginField("x");
        sink.WriteFloat32(node.Position.X);
        sink.BeginField("y");
        sink.WriteFloat32(node.Position.Y);
        bool hasInputs = false;

        for (const cc::Slot& slot : kind.Slots)
        {
            const auto isInSlot = [&node, &slot](const Wire& wire)
            {
                return wire.To == node.Id && wire.Slot == slot.Name;
            };
            const auto wire = std::ranges::find_if(document.Wires(), isInSlot);

            if (wire == document.Wires().end())
            {
                continue;
            }

            if (!hasInputs)
            {
                sink.BeginField("inputs");
                sink.BeginStruct({});
                hasInputs = true;
            }

            WriteText(sink, slot.Name, std::format("{}.{}", wire->From.Value, wire->Output));
        }

        if (hasInputs)
        {
            sink.EndStruct();
        }

        WriteParams(sink, node.Params, document.ReplacedField());
        sink.EndStruct();
    }

    void WriteParams(foundation::content::JsonSink& sink, const cc::ParamsBox& params, std::string_view replaced_field)
    {
        const foundation::reflect::TypeInfo& type = params.Type();

        if (!HasStoredFields(type, replaced_field))
        {
            return;
        }

        sink.BeginField("params");
        sink.BeginStruct({});

        for (const foundation::reflect::FieldInfo& field : type.Fields)
        {
            if (field.Name != replaced_field)
            {
                sink.BeginField(field.Name);
                foundation::content::EncodeErased(field.Type(), foundation::reflect::FieldAddress(field, params.Data()), sink);
            }
        }

        sink.EndStruct();
    }

    bool HasStoredFields(const foundation::reflect::TypeInfo& type, std::string_view replaced_field)
    {
        return std::ranges::any_of(type.Fields, [replaced_field](const foundation::reflect::FieldInfo& field)
        {
            return field.Name != replaced_field;
        });
    }

    void WriteText(foundation::content::JsonSink& sink, std::string_view member, std::string_view value)
    {
        sink.BeginField(member);
        sink.WriteString(value);
    }

    std::optional<WireSource> ParseWireSource(std::string_view text) noexcept
    {
        WireSource source;
        const char* const end = text.data() + text.size();
        const std::from_chars_result parsed = std::from_chars(text.data(), end, source.Node.Value);

        if (parsed.ec != std::errc{} || parsed.ptr == end || *parsed.ptr != '.')
        {
            return std::nullopt;
        }

        source.Output = std::string_view{ parsed.ptr + 1, end };

        return source;
    }

    std::string_view ReasonOf(EditResult result) noexcept
    {
        switch (result)
        {
        case EditResult::UnknownNode:
            return "that node is not there";
        case EditResult::UnknownOutput:
            return "that node has no such output";
        case EditResult::UnknownSlot:
            return "this node has no such input";
        case EditResult::ArtifactsDiffer:
        case EditResult::PayloadsDiffer:
            return "the input takes another type";
        case EditResult::WouldMakeCycle:
            return "it would make a loop";
        default:
            return ToString(result);
        }
    }
}

}
