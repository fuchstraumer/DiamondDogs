#include "WebInputSource.hpp"
#include "InputFrame.hpp"
#include "InputTypes.hpp"
#include "WebInputTranslation.hpp"

#include <emscripten/em_js.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace
{
    constexpr int32_t k_StagingCapacity = 512;
    constexpr int32_t k_MaxDomCodeLength = 28;
    constexpr double k_NanosecondsPerMillisecond = 1000000.0;

    enum class StagedEventKind : uint8_t
    {
        Invalid = 0,
        PointerDown = 1,
        PointerMove = 2,
        PointerUp = 3,
        PointerCancel = 4,
        Wheel = 5,
        KeyDown = 6,
        KeyUp = 7,
        FocusGained = 8,
        FocusLost = 9,
    };

    enum class StagedPointerType : uint8_t
    {
        Invalid = 0,
        Mouse = 1,
        Touch = 2,
        Pen = 3,
    };

    [[nodiscard]] int64_t TimestampNsFromMs(double timestamp_ms) noexcept;

    [[nodiscard]] input::DeviceKind DeviceFromStagedPointer(uint8_t pointer_type) noexcept;

    [[nodiscard]] web_platform::DomWheelDeltaMode WheelModeFromDom(int32_t dom_mode) noexcept;

    [[nodiscard]] input::InputEventKind EventKindFromStagedPointer(StagedEventKind kind) noexcept;

    void RegisterWebInputListeners(uintptr_t source_id, const char* canvas_selector, int32_t* write_count_ptr,
        int32_t* canvas_width_ptr, int32_t* canvas_height_ptr, uint8_t* focused_ptr, void* records_ptr,
        int32_t capacity, int32_t record_stride) noexcept;

    void UnregisterWebInputListeners(uintptr_t source_id) noexcept;
}

namespace web_platform
{
    struct WebInputSource::StagedEvent
    {
        double TimestampMs;
        float X;
        float Y;
        int32_t PointerId;
        int32_t ButtonOrMode;
        uint32_t CodePoint;
        uint32_t Modifiers;
        uint8_t Kind;
        uint8_t PointerType;
        uint8_t Flags;
        uint8_t CodeLength;
        std::array<char, k_MaxDomCodeLength> Code;
    };

    struct WebInputSource::StagingState
    {
        static_assert(sizeof(WebInputSource::StagedEvent) == 64);

        int32_t WriteCount{ 0 };
        int32_t CanvasWidth{ 0 };
        int32_t CanvasHeight{ 0 };
        uint8_t Focused{ 1 };
        uint8_t Padding[3]{};
        std::array<StagedEvent, k_StagingCapacity> Records{};
    };

    WebInputSource::WebInputSource(std::string_view canvas_selector) noexcept :
        staging{ std::make_unique<StagingState>() }
    {
        const std::string selectorCopy{ canvas_selector };

        RegisterWebInputListeners(
            reinterpret_cast<uintptr_t>(this),
            selectorCopy.c_str(),
            &staging->WriteCount,
            &staging->CanvasWidth,
            &staging->CanvasHeight,
            &staging->Focused,
            staging->Records.data(),
            k_StagingCapacity,
            static_cast<int32_t>(sizeof(StagedEvent)));
    }

    WebInputSource::~WebInputSource()
    {
        UnregisterWebInputListeners(reinterpret_cast<uintptr_t>(this));
    }

    void WebInputSource::SetAssembler(input::FrameAssembler* new_assembler) noexcept
    {
        assembler = new_assembler;

        if (assembler != nullptr && staging->Focused == 0u)
        {
            input::InputEvent focusLost{};
            focusLost.Kind = input::InputEventKind::FocusLost;
            focusLost.Flags = input::EventFlags::Synthesized;
            assembler->Append(focusLost);
        }
    }

    void WebInputSource::Flush() noexcept
    {
        int32_t count = staging->WriteCount;
        staging->WriteCount = 0;
        count = std::min(count, k_StagingCapacity);

        if (assembler == nullptr)
        {
            return;
        }

        for (int32_t index = 0; index < count; ++index)
        {
            const StagedEvent& record = staging->Records[static_cast<size_t>(index)];
            const StagedEventKind kind = static_cast<StagedEventKind>(record.Kind);
            const int64_t timestampNs = TimestampNsFromMs(record.TimestampMs);
            const input::ModifierFlags modifiers = ModifiersFromDomMask(record.Modifiers);

            if (kind == StagedEventKind::FocusGained || kind == StagedEventKind::FocusLost)
            {
                flushFocus(record, timestampNs, modifiers);
                continue;
            }

            if (kind == StagedEventKind::Wheel)
            {
                flushWheel(record, timestampNs, modifiers);
                continue;
            }

            if (kind == StagedEventKind::KeyDown || kind == StagedEventKind::KeyUp)
            {
                flushKey(record, timestampNs, modifiers);
                continue;
            }

            const input::DeviceKind device = DeviceFromStagedPointer(record.PointerType);

            if (device == input::DeviceKind::Mouse)
            {
                flushMousePointer(record, timestampNs, modifiers);
                continue;
            }

            if (device == input::DeviceKind::Touch || device == input::DeviceKind::Pen)
            {
                flushTouchPointer(record, device, timestampNs, modifiers);
            }
        }
    }

    int32_t WebInputSource::CanvasWidth() const noexcept
    {
        return staging->CanvasWidth;
    }

    int32_t WebInputSource::CanvasHeight() const noexcept
    {
        return staging->CanvasHeight;
    }

    void WebInputSource::flushFocus(const StagedEvent& record, int64_t timestamp_ns,
        input::ModifierFlags modifiers) noexcept
    {
        hasMouseBaseline = false;

        const StagedEventKind kind = static_cast<StagedEventKind>(record.Kind);
        input::InputEvent focusEvent{};
        focusEvent.TimestampNs = timestamp_ns;
        focusEvent.Kind = kind == StagedEventKind::FocusGained
            ? input::InputEventKind::FocusGained
            : input::InputEventKind::FocusLost;
        focusEvent.Modifiers = modifiers;
        assembler->Append(focusEvent);
    }

    void WebInputSource::flushWheel(const StagedEvent& record, int64_t timestamp_ns,
        input::ModifierFlags modifiers) noexcept
    {
        const DomWheelDeltaMode mode = WheelModeFromDom(record.ButtonOrMode);
        const float notchesX = WheelNotchesFromDom(record.X, mode, false);
        const float notchesY = WheelNotchesFromDom(record.Y, mode, true);

        if (notchesX != 0.0f)
        {
            input::InputEvent wheelX{};
            wheelX.TimestampNs = timestamp_ns;
            wheelX.Kind = input::InputEventKind::AxisDelta;
            wheelX.Control = input::ControlId::WheelX;
            wheelX.Device = input::DeviceKind::Mouse;
            wheelX.Modifiers = modifiers;
            wheelX.X = notchesX;
            assembler->Append(wheelX);
        }

        if (notchesY != 0.0f)
        {
            input::InputEvent wheelY{};
            wheelY.TimestampNs = timestamp_ns;
            wheelY.Kind = input::InputEventKind::AxisDelta;
            wheelY.Control = input::ControlId::WheelY;
            wheelY.Device = input::DeviceKind::Mouse;
            wheelY.Modifiers = modifiers;
            wheelY.X = notchesY;
            assembler->Append(wheelY);
        }
    }

    void WebInputSource::flushKey(const StagedEvent& record, int64_t timestamp_ns,
        input::ModifierFlags modifiers) noexcept
    {
        const StagedEventKind kind = static_cast<StagedEventKind>(record.Kind);
        const std::string_view domCode{ record.Code.data(), record.CodeLength };
        const input::ControlId control = ControlFromDomCode(domCode);

        if (control != input::ControlId::Invalid)
        {
            input::InputEvent keyEvent{};
            keyEvent.TimestampNs = timestamp_ns;
            keyEvent.Kind = kind == StagedEventKind::KeyDown
                ? input::InputEventKind::ButtonDown
                : input::InputEventKind::ButtonUp;
            keyEvent.Control = control;
            keyEvent.Device = input::DeviceKind::Keyboard;
            keyEvent.Modifiers = modifiers;
            assembler->Append(keyEvent);
        }

        if (kind == StagedEventKind::KeyDown && record.CodePoint != 0u)
        {
            input::InputEvent textEvent{};
            textEvent.TimestampNs = timestamp_ns;
            textEvent.Kind = input::InputEventKind::Text;
            textEvent.Device = input::DeviceKind::Keyboard;
            textEvent.Modifiers = modifiers;
            textEvent.CodePoint = record.CodePoint;
            assembler->Append(textEvent);
        }
    }

    void WebInputSource::flushMousePointer(const StagedEvent& record, int64_t timestamp_ns,
        input::ModifierFlags modifiers) noexcept
    {
        input::InputEvent cursorEvent{};
        cursorEvent.TimestampNs = timestamp_ns;
        cursorEvent.Kind = input::InputEventKind::CursorPosition;
        cursorEvent.Device = input::DeviceKind::Mouse;
        cursorEvent.Modifiers = modifiers;
        cursorEvent.X = record.X;
        cursorEvent.Y = record.Y;
        assembler->Append(cursorEvent);

        if (hasMouseBaseline)
        {
            const float deltaX = record.X - lastMouseX;
            const float deltaY = record.Y - lastMouseY;

            if (deltaX != 0.0f)
            {
                input::InputEvent moveX{};
                moveX.TimestampNs = timestamp_ns;
                moveX.Kind = input::InputEventKind::AxisDelta;
                moveX.Control = input::ControlId::MouseX;
                moveX.Device = input::DeviceKind::Mouse;
                moveX.Modifiers = modifiers;
                moveX.X = deltaX;
                assembler->Append(moveX);
            }

            if (deltaY != 0.0f)
            {
                input::InputEvent moveY{};
                moveY.TimestampNs = timestamp_ns;
                moveY.Kind = input::InputEventKind::AxisDelta;
                moveY.Control = input::ControlId::MouseY;
                moveY.Device = input::DeviceKind::Mouse;
                moveY.Modifiers = modifiers;
                moveY.X = deltaY;
                assembler->Append(moveY);
            }
        }

        lastMouseX = record.X;
        lastMouseY = record.Y;
        hasMouseBaseline = true;

        const StagedEventKind kind = static_cast<StagedEventKind>(record.Kind);

        if (kind != StagedEventKind::PointerDown && kind != StagedEventKind::PointerUp)
        {
            return;
        }

        const input::ControlId button = ControlFromDomMouseButton(record.ButtonOrMode);

        if (button != input::ControlId::Invalid)
        {
            input::InputEvent buttonEvent{};
            buttonEvent.TimestampNs = timestamp_ns;
            buttonEvent.Kind = kind == StagedEventKind::PointerDown
                ? input::InputEventKind::ButtonDown
                : input::InputEventKind::ButtonUp;
            buttonEvent.Control = button;
            buttonEvent.Device = input::DeviceKind::Mouse;
            buttonEvent.Modifiers = modifiers;
            assembler->Append(buttonEvent);
        }
    }

    void WebInputSource::flushTouchPointer(const StagedEvent& record, input::DeviceKind device, int64_t timestamp_ns,
        input::ModifierFlags modifiers) noexcept
    {
        const StagedEventKind kind = static_cast<StagedEventKind>(record.Kind);

        input::InputEvent pointerEvent{};
        pointerEvent.TimestampNs = timestamp_ns;
        pointerEvent.Kind = EventKindFromStagedPointer(kind);
        pointerEvent.Device = device;
        pointerEvent.PointerId = record.PointerId;
        pointerEvent.Modifiers = modifiers;
        pointerEvent.X = record.X;
        pointerEvent.Y = record.Y;
        assembler->Append(pointerEvent);
    }
}

namespace
{
    // clang-format off
    EM_JS(void, RegisterWebInputListenersJs, (
        uintptr_t source_id,
        const char* canvas_selector_ptr,
        int32_t* write_count_ptr,
        int32_t* canvas_width_ptr,
        int32_t* canvas_height_ptr,
        uint8_t* focused_ptr,
        void* records_ptr,
        int32_t capacity,
        int32_t record_stride),
    {
        if (typeof window === 'undefined' || typeof document === 'undefined')
        {
            return;
        }

        var selector = UTF8ToString(canvas_selector_ptr);
        var canvas = document['querySelector'](selector);
        if (!canvas)
        {
            return;
        }

        var registry = globalThis['__ddWebInputSources'];
        if (!registry)
        {
            registry = new Map();
            globalThis['__ddWebInputSources'] = registry;
        }

        canvas['style']['touchAction'] = 'none';

        var updateCanvasSize = function()
        {
            HEAP32[canvas_width_ptr >> 2] = canvas['width'] | 0;
            HEAP32[canvas_height_ptr >> 2] = canvas['height'] | 0;
        };
        updateCanvasSize();

        var encodeModifiers = function(e)
        {
            var mask = 0;
            if (e['shiftKey']) { mask |= 1; }
            if (e['ctrlKey']) { mask |= 2; }
            if (e['altKey']) { mask |= 4; }
            if (e['metaKey']) { mask |= 8; }
            if (typeof e['getModifierState'] === 'function')
            {
                if (e['getModifierState']('CapsLock')) { mask |= 16; }
                if (e['getModifierState']('NumLock')) { mask |= 32; }
            }
            return mask >>> 0;
        };

        var encodePointerType = function(pointerType)
        {
            if (pointerType === 'mouse') { return 1; }
            if (pointerType === 'touch') { return 2; }
            if (pointerType === 'pen') { return 3; }
            return 0;
        };

        var shouldPreventKey = function(code, mods)
        {
            if ((mods & (2 | 8)) !== 0)
            {
                return false;
            }
            switch (code)
            {
            case 'Space':
            case 'ArrowUp':
            case 'ArrowDown':
            case 'ArrowLeft':
            case 'ArrowRight':
            case 'PageUp':
            case 'PageDown':
            case 'Tab':
            case 'Backspace':
            case 'F1':
            case 'F2':
            case 'F3':
            case 'F4':
            case 'F5':
            case 'F6':
            case 'F7':
            case 'F8':
            case 'F9':
            case 'F10':
            case 'F11':
            case 'F12':
                return true;
            default:
                return false;
            }
        };

        var pushRecord = function(timestampMs, x, y, pointerId, buttonOrMode, codePoint, modifiers, kind, pointerType, flags, code)
        {
            var count = HEAP32[write_count_ptr >> 2];
            if (count >= capacity)
            {
                return;
            }
            var base = records_ptr + count * record_stride;
            HEAPF64[base >> 3] = timestampMs;
            HEAPF32[(base + 8) >> 2] = x;
            HEAPF32[(base + 12) >> 2] = y;
            HEAP32[(base + 16) >> 2] = pointerId | 0;
            HEAP32[(base + 20) >> 2] = buttonOrMode | 0;
            HEAPU32[(base + 24) >> 2] = codePoint >>> 0;
            HEAPU32[(base + 28) >> 2] = modifiers >>> 0;
            HEAPU8[base + 32] = kind & 255;
            HEAPU8[base + 33] = pointerType & 255;
            HEAPU8[base + 34] = flags & 255;

            var len = 0;
            if (code)
            {
                var maxLen = 28;
                len = code.length < maxLen ? code.length : maxLen;
                for (var i = 0; i < len; ++i)
                {
                    HEAPU8[base + 36 + i] = code.charCodeAt(i) & 127;
                }
            }
            HEAPU8[base + 35] = len & 255;
            HEAP32[write_count_ptr >> 2] = count + 1;
        };

        var toCanvasCoords = function(e)
        {
            var rect = canvas['getBoundingClientRect']();
            var scaleX = rect['width'] > 0 ? canvas['width'] / rect['width'] : 1;
            var scaleY = rect['height'] > 0 ? canvas['height'] / rect['height'] : 1;
            return [
                (e['clientX'] - rect['left']) * scaleX,
                (e['clientY'] - rect['top']) * scaleY
            ];
        };

        var onPointerDown = function(e)
        {
            updateCanvasSize();
            if (typeof canvas['setPointerCapture'] === 'function')
            {
                try
                {
                    canvas['setPointerCapture'](e['pointerId']);
                }
                catch (_err)
                {
                }
            }
            var coords = toCanvasCoords(e);
            pushRecord(
                e['timeStamp'],
                coords[0],
                coords[1],
                e['pointerId'],
                e['button'],
                0,
                encodeModifiers(e),
                1,
                encodePointerType(e['pointerType']),
                0,
                null);
        };

        var onPointerMove = function(e)
        {
            updateCanvasSize();
            var samples = (typeof e['getCoalescedEvents'] === 'function') ? e['getCoalescedEvents']() : null;
            if (!samples || samples.length === 0)
            {
                samples = [e];
            }
            var pType = encodePointerType(e['pointerType']);
            for (var i = 0; i < samples.length; ++i)
            {
                var sample = samples[i];
                var coords = toCanvasCoords(sample);
                pushRecord(
                    sample['timeStamp'],
                    coords[0],
                    coords[1],
                    sample['pointerId'],
                    sample['button'],
                    0,
                    encodeModifiers(sample),
                    2,
                    pType,
                    0,
                    null);
            }
        };

        var onPointerUp = function(e)
        {
            updateCanvasSize();
            var coords = toCanvasCoords(e);
            pushRecord(
                e['timeStamp'],
                coords[0],
                coords[1],
                e['pointerId'],
                e['button'],
                0,
                encodeModifiers(e),
                3,
                encodePointerType(e['pointerType']),
                0,
                null);
        };

        var onPointerCancel = function(e)
        {
            updateCanvasSize();
            var coords = toCanvasCoords(e);
            pushRecord(
                e['timeStamp'],
                coords[0],
                coords[1],
                e['pointerId'],
                e['button'],
                0,
                encodeModifiers(e),
                4,
                encodePointerType(e['pointerType']),
                0,
                null);
        };

        var onWheel = function(e)
        {
            e['preventDefault']();
            updateCanvasSize();
            pushRecord(
                e['timeStamp'],
                e['deltaX'],
                e['deltaY'],
                0,
                e['deltaMode'],
                0,
                encodeModifiers(e),
                5,
                1,
                0,
                null);
        };

        var onContextMenu = function(e)
        {
            e['preventDefault']();
        };

        var onKeyDown = function(e)
        {
            var mods = encodeModifiers(e);
            var code = e['code'] || "";
            if (shouldPreventKey(code, mods))
            {
                e['preventDefault']();
            }

            var codePoint = 0;
            var key = e['key'] || "";
            if ((mods & (2 | 4 | 8)) === 0 && key.length > 0)
            {
                var cp = key['codePointAt'](0);
                var expectedUnits = cp > 0xFFFF ? 2 : 1;
                if (key.length === expectedUnits && cp >= 0x20 && cp !== 0x7F)
                {
                    codePoint = cp;
                }
            }

            pushRecord(
                e['timeStamp'],
                0,
                0,
                0,
                0,
                codePoint,
                mods,
                6,
                0,
                e['repeat'] ? 1 : 0,
                code);
        };

        var onKeyUp = function(e)
        {
            var mods = encodeModifiers(e);
            var code = e['code'] || "";
            pushRecord(
                e['timeStamp'],
                0,
                0,
                0,
                0,
                0,
                mods,
                7,
                0,
                0,
                code);
        };

        var onFocus = function(e)
        {
            HEAPU8[focused_ptr] = 1;
            pushRecord(e['timeStamp'], 0, 0, 0, 0, 0, 0, 8, 0, 0, null);
        };

        var onBlur = function(e)
        {
            HEAPU8[focused_ptr] = 0;
            pushRecord(e['timeStamp'], 0, 0, 0, 0, 0, 0, 9, 0, 0, null);
        };

        canvas['addEventListener']('pointerdown', onPointerDown);
        canvas['addEventListener']('pointermove', onPointerMove);
        canvas['addEventListener']('pointerup', onPointerUp);
        canvas['addEventListener']('pointercancel', onPointerCancel);
        canvas['addEventListener']('wheel', onWheel, { 'passive': false });
        canvas['addEventListener']('contextmenu', onContextMenu);
        window['addEventListener']('keydown', onKeyDown);
        window['addEventListener']('keyup', onKeyUp);
        window['addEventListener']('focus', onFocus);
        window['addEventListener']('blur', onBlur);

        registry['set'](source_id, {
            'canvas': canvas,
            'onPointerDown': onPointerDown,
            'onPointerMove': onPointerMove,
            'onPointerUp': onPointerUp,
            'onPointerCancel': onPointerCancel,
            'onWheel': onWheel,
            'onContextMenu': onContextMenu,
            'onKeyDown': onKeyDown,
            'onKeyUp': onKeyUp,
            'onFocus': onFocus,
            'onBlur': onBlur
        });
    });

    EM_JS(void, UnregisterWebInputListenersJs, (uintptr_t source_id), {
        var registry = globalThis['__ddWebInputSources'];
        if (!registry)
        {
            return;
        }
        var entry = registry['get'](source_id);
        if (!entry)
        {
            return;
        }
        var canvas = entry['canvas'];
        canvas['removeEventListener']('pointerdown', entry['onPointerDown']);
        canvas['removeEventListener']('pointermove', entry['onPointerMove']);
        canvas['removeEventListener']('pointerup', entry['onPointerUp']);
        canvas['removeEventListener']('pointercancel', entry['onPointerCancel']);
        canvas['removeEventListener']('wheel', entry['onWheel']);
        canvas['removeEventListener']('contextmenu', entry['onContextMenu']);
        window['removeEventListener']('keydown', entry['onKeyDown']);
        window['removeEventListener']('keyup', entry['onKeyUp']);
        window['removeEventListener']('focus', entry['onFocus']);
        window['removeEventListener']('blur', entry['onBlur']);
        registry['delete'](source_id);
    });
    // clang-format on

    int64_t TimestampNsFromMs(double timestamp_ms) noexcept
    {
        return static_cast<int64_t>(timestamp_ms * k_NanosecondsPerMillisecond);
    }

    input::DeviceKind DeviceFromStagedPointer(uint8_t pointer_type) noexcept
    {
        switch (static_cast<StagedPointerType>(pointer_type))
        {
        case StagedPointerType::Mouse:
            return input::DeviceKind::Mouse;
        case StagedPointerType::Touch:
            return input::DeviceKind::Touch;
        case StagedPointerType::Pen:
            return input::DeviceKind::Pen;
        default:
            return input::DeviceKind::Invalid;
        }
    }

    web_platform::DomWheelDeltaMode WheelModeFromDom(int32_t dom_mode) noexcept
    {
        switch (dom_mode)
        {
        case 0:
            return web_platform::DomWheelDeltaMode::Pixel;
        case 1:
            return web_platform::DomWheelDeltaMode::Line;
        case 2:
            return web_platform::DomWheelDeltaMode::Page;
        default:
            return web_platform::DomWheelDeltaMode::Invalid;
        }
    }

    input::InputEventKind EventKindFromStagedPointer(StagedEventKind kind) noexcept
    {
        switch (kind)
        {
        case StagedEventKind::PointerDown:
            return input::InputEventKind::PointerDown;
        case StagedEventKind::PointerMove:
            return input::InputEventKind::PointerMove;
        case StagedEventKind::PointerUp:
            return input::InputEventKind::PointerUp;
        case StagedEventKind::PointerCancel:
            return input::InputEventKind::PointerCancel;
        default:
            return input::InputEventKind::Invalid;
        }
    }

    void RegisterWebInputListeners(uintptr_t source_id, const char* canvas_selector, int32_t* write_count_ptr,
        int32_t* canvas_width_ptr, int32_t* canvas_height_ptr, uint8_t* focused_ptr, void* records_ptr,
        int32_t capacity, int32_t record_stride) noexcept
    {
        RegisterWebInputListenersJs(
            source_id,
            canvas_selector,
            write_count_ptr,
            canvas_width_ptr,
            canvas_height_ptr,
            focused_ptr,
            records_ptr,
            capacity,
            record_stride);
    }

    void UnregisterWebInputListeners(uintptr_t source_id) noexcept
    {
        UnregisterWebInputListenersJs(source_id);
    }
}
