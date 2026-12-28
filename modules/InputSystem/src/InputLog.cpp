#include "InputLog.hpp"
#include "InputTypes.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
    constexpr int32_t k_NumberBufferSize = 32;
    constexpr int32_t k_ReservedBytesPerEvent = 128;
    constexpr int64_t k_MaxCodePoint = 0x10FFFF;

    void AppendInteger(std::string& out, int64_t value);

    void AppendFloat(std::string& out, float value);

    void AppendControl(std::string& out, input::ControlId control);

    void AppendEvent(std::string& out, const input::InputEvent& event);

    [[nodiscard]] std::optional<std::string_view> FindValue(std::string_view line, std::string_view key);

    [[nodiscard]] input::InputLogError ReadIntegerField(std::string_view line, std::string_view key, int64_t min_value,
        int64_t max_value, int64_t& out);

    [[nodiscard]] input::InputLogError ReadFloatField(std::string_view line, std::string_view key, float& out);

    [[nodiscard]] input::InputLogError ReadNameField(std::string_view line, std::string_view key,
        std::string_view& out);

    [[nodiscard]] input::InputLogError ReadControlField(std::string_view line, std::string_view key,
        input::ControlId& out);

    [[nodiscard]] input::InputLogResult<input::InputEvent> ParseLine(std::string_view line);

    [[nodiscard]] std::string_view TrimLine(std::string_view line);
}

namespace input
{
    std::string_view ToString(InputLogError error) noexcept
    {
        switch (error)
        {
        case InputLogError::Invalid: return "Invalid";
        case InputLogError::Success: return "Success";
        case InputLogError::MalformedLine: return "MalformedLine";
        case InputLogError::MissingKey: return "MissingKey";
        case InputLogError::UnknownControl: return "UnknownControl";
        case InputLogError::UnknownKind: return "UnknownKind";
        case InputLogError::UnknownDevice: return "UnknownDevice";
        case InputLogError::MalformedNumber: return "MalformedNumber";
        default: return "Unknown";
        }
    }

    std::string WriteInputLog(std::span<const InputEvent> events)
    {
        std::string text;
        text.reserve(events.size() * k_ReservedBytesPerEvent);

        for (const InputEvent& event : events)
        {
            AppendEvent(text, event);
        }

        return text;
    }

    InputLogResult<std::vector<InputEvent>> ReadInputLog(std::string_view text)
    {
        const std::ptrdiff_t lineCount = std::ranges::count(text, '\n') + 1;

        std::vector<InputEvent> events;
        events.reserve(static_cast<size_t>(lineCount));

        while (!text.empty())
        {
            const size_t lineEnd = text.find('\n');
            const std::string_view rawLine = text.substr(0, lineEnd);
            text.remove_prefix(lineEnd == std::string_view::npos ? text.size() : lineEnd + 1);

            const std::string_view line = TrimLine(rawLine);

            if (line.empty())
            {
                continue;
            }

            InputLogResult<InputEvent> parsed = ParseLine(line);

            if (!parsed)
            {
                return std::unexpected(parsed.error());
            }

            events.push_back(*parsed);
        }

        return events;
    }
}

namespace
{
    void AppendInteger(std::string& out, int64_t value)
    {
        std::array<char, k_NumberBufferSize> buffer{};
        const std::to_chars_result result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);

        out.append(buffer.data(), result.ptr);
    }

    void AppendFloat(std::string& out, float value)
    {
        std::array<char, k_NumberBufferSize> buffer{};
        const std::to_chars_result result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);

        out.append(buffer.data(), result.ptr);
    }

    void AppendControl(std::string& out, input::ControlId control)
    {
        // a nonzero control with no name makes ToString return "Invalid", which ParseControlId maps to zero
        const bool hasName = input::ParseControlId(input::ToString(control)) == control;

        if (hasName)
        {
            out += '"';
            out += input::ToString(control);
            out += '"';
            return;
        }

        AppendInteger(out, static_cast<int64_t>(control));
    }

    void AppendEvent(std::string& out, const input::InputEvent& event)
    {
        out += "{\"t\":";
        AppendInteger(out, event.TimestampNs);
        out += ",\"kind\":\"";
        out += input::ToString(event.Kind);
        out += "\",\"control\":";
        AppendControl(out, event.Control);
        out += ",\"device\":\"";
        out += input::ToString(event.Device);
        out += "\",\"index\":";
        AppendInteger(out, event.DeviceIndex);
        out += ",\"mods\":";
        AppendInteger(out, static_cast<int64_t>(event.Modifiers));
        out += ",\"flags\":";
        AppendInteger(out, static_cast<int64_t>(event.Flags));
        out += ",\"x\":";
        AppendFloat(out, event.X);
        out += ",\"y\":";
        AppendFloat(out, event.Y);
        out += ",\"cp\":";
        AppendInteger(out, event.CodePoint);
        out += ",\"pid\":";
        AppendInteger(out, event.PointerId);
        out += "}\n";
    }

    std::optional<std::string_view> FindValue(std::string_view line, std::string_view key)
    {
        size_t searchStart = 0;

        while (true)
        {
            const size_t keyStart = line.find(key, searchStart);

            if (keyStart == std::string_view::npos)
            {
                return std::nullopt;
            }

            searchStart = keyStart + 1;

            const size_t afterKey = keyStart + key.size();
            const bool quotedBefore = keyStart > 0 && line[keyStart - 1] == '"';
            const bool colonAfter = line.substr(afterKey, 2) == "\":";

            if (!quotedBefore || !colonAfter)
            {
                continue;
            }

            const std::string_view rest = line.substr(afterKey + 2);
            const size_t valueEnd = rest.find_first_of(",}");

            return rest.substr(0, valueEnd);
        }
    }

    input::InputLogError ReadIntegerField(std::string_view line, std::string_view key, int64_t min_value,
        int64_t max_value, int64_t& out)
    {
        const std::optional<std::string_view> token = FindValue(line, key);

        if (!token)
        {
            return input::InputLogError::MissingKey;
        }

        int64_t value = 0;
        const char* tokenEnd = token->data() + token->size();
        const std::from_chars_result result = std::from_chars(token->data(), tokenEnd, value);
        const bool wholeToken = result.ec == std::errc{} && result.ptr == tokenEnd;

        if (!wholeToken || value < min_value || value > max_value)
        {
            return input::InputLogError::MalformedNumber;
        }

        out = value;

        return input::InputLogError::Success;
    }

    input::InputLogError ReadFloatField(std::string_view line, std::string_view key, float& out)
    {
        const std::optional<std::string_view> token = FindValue(line, key);

        if (!token)
        {
            return input::InputLogError::MissingKey;
        }

        float value = 0.0f;
        const char* tokenEnd = token->data() + token->size();
        const std::from_chars_result result = std::from_chars(token->data(), tokenEnd, value);
        const bool wholeToken = result.ec == std::errc{} && result.ptr == tokenEnd;

        if (!wholeToken)
        {
            return input::InputLogError::MalformedNumber;
        }

        out = value;

        return input::InputLogError::Success;
    }

    input::InputLogError ReadNameField(std::string_view line, std::string_view key, std::string_view& out)
    {
        const std::optional<std::string_view> token = FindValue(line, key);

        if (!token)
        {
            return input::InputLogError::MissingKey;
        }

        const bool quoted = token->size() >= 2 && token->front() == '"' && token->back() == '"';

        if (!quoted)
        {
            return input::InputLogError::MalformedLine;
        }

        out = token->substr(1, token->size() - 2);

        return input::InputLogError::Success;
    }

    input::InputLogError ReadControlField(std::string_view line, std::string_view key, input::ControlId& out)
    {
        const std::optional<std::string_view> token = FindValue(line, key);

        if (!token)
        {
            return input::InputLogError::MissingKey;
        }

        const bool quoted = token->size() >= 2 && token->front() == '"' && token->back() == '"';

        if (quoted)
        {
            const std::string_view name = token->substr(1, token->size() - 2);
            const std::optional<input::ControlId> control = input::ParseControlId(name);

            if (!control)
            {
                return input::InputLogError::UnknownControl;
            }

            out = *control;

            return input::InputLogError::Success;
        }

        // an unquoted token must be a number, so a bare word is a malformed line and not a malformed number
        const unsigned char firstChar = token->empty() ? 0 : static_cast<unsigned char>(token->front());
        const bool startsLikeNumber = std::isdigit(firstChar) != 0 || firstChar == '-';

        if (!startsLikeNumber)
        {
            return input::InputLogError::MalformedLine;
        }

        int64_t value = 0;
        const input::InputLogError error = ReadIntegerField(line, key, 0, input::k_ControlCount - 1, value);

        if (error != input::InputLogError::Success)
        {
            return error;
        }

        out = static_cast<input::ControlId>(value);

        return input::InputLogError::Success;
    }

    input::InputLogResult<input::InputEvent> ParseLine(std::string_view line)
    {
        if (line.front() != '{' || line.back() != '}')
        {
            return std::unexpected(input::InputLogError::MalformedLine);
        }

        input::InputEvent event{};
        int64_t timestamp = 0;
        int64_t deviceIndex = 0;
        int64_t modifiers = 0;
        int64_t flags = 0;
        int64_t codePoint = 0;
        int64_t pointerId = 0;
        std::string_view kindName;
        input::ControlId control = input::ControlId::Invalid;
        std::string_view deviceName;

        input::InputLogError error = ReadIntegerField(line, "t", INT64_MIN, INT64_MAX, timestamp);

        if (error == input::InputLogError::Success)
        {
            error = ReadNameField(line, "kind", kindName);
        }

        if (error == input::InputLogError::Success)
        {
            error = ReadControlField(line, "control", control);
        }

        if (error == input::InputLogError::Success)
        {
            error = ReadNameField(line, "device", deviceName);
        }

        if (error == input::InputLogError::Success)
        {
            error = ReadIntegerField(line, "index", 0, UINT8_MAX, deviceIndex);
        }

        if (error == input::InputLogError::Success)
        {
            error = ReadIntegerField(line, "mods", 0, UINT8_MAX, modifiers);
        }

        if (error == input::InputLogError::Success)
        {
            error = ReadIntegerField(line, "flags", 0, UINT8_MAX, flags);
        }

        if (error == input::InputLogError::Success)
        {
            error = ReadFloatField(line, "x", event.X);
        }

        if (error == input::InputLogError::Success)
        {
            error = ReadFloatField(line, "y", event.Y);
        }

        if (error == input::InputLogError::Success)
        {
            error = ReadIntegerField(line, "cp", 0, k_MaxCodePoint, codePoint);
        }

        if (error == input::InputLogError::Success)
        {
            const input::InputLogError pointerIdError = ReadIntegerField(line, "pid", INT32_MIN, INT32_MAX, pointerId);

            // legacy logs omit "pid", so treat a missing key as pointer ID 0
            if (pointerIdError != input::InputLogError::Success && pointerIdError != input::InputLogError::MissingKey)
            {
                error = pointerIdError;
            }
        }

        if (error != input::InputLogError::Success)
        {
            return std::unexpected(error);
        }

        const std::optional<input::InputEventKind> kind = input::ParseInputEventKind(kindName);

        if (!kind)
        {
            return std::unexpected(input::InputLogError::UnknownKind);
        }

        const std::optional<input::DeviceKind> device = input::ParseDeviceKind(deviceName);

        if (!device)
        {
            return std::unexpected(input::InputLogError::UnknownDevice);
        }

        event.TimestampNs = timestamp;
        event.CodePoint = static_cast<uint32_t>(codePoint);
        event.PointerId = static_cast<int32_t>(pointerId);
        event.Control = control;
        event.Kind = *kind;
        event.Device = *device;
        event.DeviceIndex = static_cast<uint8_t>(deviceIndex);
        event.Modifiers = static_cast<input::ModifierFlags>(modifiers);
        event.Flags = static_cast<input::EventFlags>(flags);

        return event;
    }

    std::string_view TrimLine(std::string_view line)
    {
        constexpr std::string_view k_Whitespace = " \t\r";
        const size_t first = line.find_first_not_of(k_Whitespace);

        if (first == std::string_view::npos)
        {
            return std::string_view{};
        }

        const size_t last = line.find_last_not_of(k_Whitespace);

        return line.substr(first, last - first + 1);
    }
}
