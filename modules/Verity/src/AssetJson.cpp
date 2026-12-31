#include "AssetJson.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vy::detail
{
namespace
{
    using Json = nlohmann::json;

    constexpr std::string_view k_HeaderKeyOrder[] =
    {
        "vy", "type", "schema", "id", "name", "tags", "prototype", "in", "sortKey", "data", "links",
    };

    void AppendIndent(std::string& out, int32_t depth)
    {
        out.append(static_cast<size_t>(depth) * 4u, ' ');
    }

    void AppendString(std::string& out, const std::string& text)
    {
        const bool isPlain = std::ranges::all_of(text, [](char ch)
        {
            const unsigned char byte = static_cast<unsigned char>(ch);
            return byte >= 0x20u && byte < 0x7Fu && ch != '"' && ch != '\\';
        });

        if (isPlain)
        {
            out += '"';
            out += text;
            out += '"';
            return;
        }

        out += Json(text).dump(-1, ' ', false, Json::error_handler_t::replace);
    }

    void AppendFloat(std::string& out, double value)
    {
        if (!std::isfinite(value))
        {
            out += "null";

            return;
        }

        char buffer[64];
        const std::to_chars_result converted = std::to_chars(buffer, buffer + sizeof(buffer), value);
        const std::string_view text{ buffer, static_cast<size_t>(converted.ptr - buffer) };

        out += text;

        // keep a float a float when the text is read again
        if (text.find_first_of(".eE") == std::string_view::npos)
        {
            out += ".0";
        }
    }

    template<typename Integer>
    void AppendInteger(std::string& out, Integer value)
    {
        char buffer[32];
        const std::to_chars_result converted = std::to_chars(buffer, buffer + sizeof(buffer), value);

        out.append(buffer, static_cast<size_t>(converted.ptr - buffer));
    }

    void WriteValue(std::string& out, const Json& value, int32_t depth, bool pretty, bool header_order);

    void AppendNewline(std::string& out, int32_t depth, bool pretty)
    {
        if (pretty)
        {
            out += '\n';
            AppendIndent(out, depth);
        }
    }

    void WriteMember(std::string& out,
                     const std::string& key,
                     const Json& value,
                     int32_t depth,
                     bool pretty,
                     bool header_order,
                     bool first)
    {
        if (!first)
        {
            out += ',';
        }

        AppendNewline(out, depth + 1, pretty);
        AppendString(out, key);
        out += pretty ? ": " : ":";
        // only the top-level object has the header order, and its "data" and "links" members sort normally
        WriteValue(out, value, depth + 1, pretty, false);
        static_cast<void>(header_order);
    }

    void WriteObject(std::string& out, const Json& value, int32_t depth, bool pretty, bool header_order)
    {
        if (value.empty())
        {
            out += "{}";

            return;
        }

        out += '{';
        bool first = true;

        if (header_order)
        {
            for (const std::string_view key : k_HeaderKeyOrder)
            {
                const auto found = value.find(std::string{ key });

                if (found != value.end())
                {
                    WriteMember(out, found.key(), found.value(), depth, pretty, header_order, first);
                    first = false;
                }
            }
        }

        for (auto member = value.begin(); member != value.end(); ++member)
        {
            bool already_written = false;

            if (header_order)
            {
                for (const std::string_view key : k_HeaderKeyOrder)
                {
                    already_written = already_written || member.key() == key;
                }
            }

            if (!already_written)
            {
                WriteMember(out, member.key(), member.value(), depth, pretty, header_order, first);
                first = false;
            }
        }

        AppendNewline(out, depth, pretty);
        out += '}';
    }

    void WriteArray(std::string& out, const Json& value, int32_t depth, bool pretty)
    {
        if (value.empty())
        {
            out += "[]";

            return;
        }

        out += '[';
        bool first = true;

        for (const Json& element : value)
        {
            if (!first)
            {
                out += ',';
            }

            first = false;
            AppendNewline(out, depth + 1, pretty);
            WriteValue(out, element, depth + 1, pretty, false);
        }

        AppendNewline(out, depth, pretty);
        out += ']';
    }

    void WriteValue(std::string& out, const Json& value, int32_t depth, bool pretty, bool header_order)
    {
        if (value.is_object())
        {
            WriteObject(out, value, depth, pretty, header_order);
        }
        else if (value.is_array())
        {
            WriteArray(out, value, depth, pretty);
        }
        else if (value.is_string())
        {
            AppendString(out, value.get_ref<const std::string&>());
        }
        else if (value.is_boolean())
        {
            out += value.get<bool>() ? "true" : "false";
        }
        else if (value.is_number_unsigned())
        {
            AppendInteger(out, value.get<uint64_t>());
        }
        else if (value.is_number_integer())
        {
            AppendInteger(out, value.get<int64_t>());
        }
        else if (value.is_number_float())
        {
            AppendFloat(out, value.get<double>());
        }
        else
        {
            out += "null";
        }
    }
}

std::string FormatAssetJson(const nlohmann::json& asset)
{
    std::string out;
    WriteValue(out, asset, 0, true, true);
    out += '\n';

    return out;
}

std::string FormatCompactJson(const nlohmann::json& value)
{
    std::string out;
    WriteValue(out, value, 0, false, false);

    return out;
}
} // namespace vy::detail