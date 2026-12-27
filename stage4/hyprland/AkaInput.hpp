#pragma once

#include "aka_wm.h"
#include <aquamarine/backend/Backend.hpp>
#include <aquamarine/input/Input.hpp>
#include <bitset>
#include <linux/input-event-codes.h>

namespace Aquamarine {
    class CAkaKeyboard final : public IKeyboard {
      public:
        const std::string& getName() override {
            static const std::string name = "AkaOS keyboard";
            return name;
        }
    };

    class CAkaPointer final : public IPointer {
      public:
        const std::string& getName() override {
            static const std::string name = "AkaOS pointer";
            return name;
        }
    };

    class CAkaInput {
      public:
        void announce(CBackend& backend) {
            backend.events.newKeyboard.emit(keyboard);
            backend.events.newPointer.emit(pointer);
        }

        void frame(const aka_input_frame& input) {
            const auto time = input.time_ms;
            Hyprutils::Math::Vector2D delta{};
            bool pointerFrame = false;
            for (uint32_t i = 0; i < input.count; ++i) {
                const auto [type, code, value] = input.events[i];
                if (type == EV_REL) {
                    if (code == REL_X) delta.x = value;
                    if (code == REL_Y) delta.y = value;
                    if (code == REL_WHEEL)
                        pointer->events.axis.emit(IPointer::SAxisEvent{.timeMs = time, .delta = -10.0 * value, .discrete = -120.0 * value});
                    pointerFrame = true;
                } else if (type == EV_KEY) {
                    // Wayland clients repeat held keys. Another make would unbalance XKB.
                    if (value == 2) continue;
                    if (delta.x || delta.y) {
                        pointer->events.move.emit(IPointer::SMoveEvent{time, delta, delta});
                        delta = {};
                    }
                    pointerFrame |= key(time, code, value != 0);
                } else if (type == EV_SYN && code == SYN_DROPPED) {
                    for (uint32_t keycode = 0; keycode < held.size(); ++keycode)
                        if (held[keycode]) pointerFrame |= key(time, keycode, false);
                } else if (type == EV_SYN && code == SYN_REPORT) {
                    if (delta.x || delta.y)
                        pointer->events.move.emit(IPointer::SMoveEvent{time, delta, delta});
                    if (pointerFrame) pointer->events.frame.emit();
                }
            }
        }

      private:
        bool key(uint32_t time, uint32_t code, bool pressed) {
            if (code >= held.size()) return false;
            held[code] = pressed;
            if (code >= BTN_MOUSE && code < BTN_JOYSTICK) {
                pointer->events.button.emit(IPointer::SButtonEvent{time, code, pressed});
                return true;
            }
            keyboard->events.key.emit(IKeyboard::SKeyEvent{time, code, pressed});
            return false;
        }

        std::bitset<KEY_CNT> held;
        Hyprutils::Memory::CSharedPointer<CAkaKeyboard> keyboard = Hyprutils::Memory::makeShared<CAkaKeyboard>();
        Hyprutils::Memory::CSharedPointer<CAkaPointer>  pointer  = Hyprutils::Memory::makeShared<CAkaPointer>();
    };
}
