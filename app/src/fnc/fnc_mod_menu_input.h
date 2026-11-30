#pragma once
// fnc-nx (2026-12-01, mod menu): the menu's controller logic, pure so it can be tested on its own
// (app/tests/fnc_mod_menu_input_test.cpp). One Update per controller read: Back ("−" on the Switch) held 3 s opens the
// menu; while open the game gets a neutral pad and D-pad, A, B and Back act on their press edges. After a
// close the game stays neutral until every button is released, so the closing press never reaches it.
#include <cstdint>

namespace fnc_menu {

enum class Action : uint8_t { None, Up, Down, Left, Right, Activate, Back, Close };

struct Step {
  bool open = false;
  bool just_opened = false;
  bool neutral = false;
  Action action = Action::None;
};

class InputGate {
 public:
  static constexpr uint16_t kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kBack = 0x0020,
                            kA = 0x1000, kB = 0x2000;
  static constexpr uint64_t kHoldMs = 3000;

  Step Update(uint16_t buttons, uint64_t now_ms) {
    Step s;
    const uint16_t pressed = buttons & ~prev_;
    prev_ = buttons;
    if (!open_) {
      if (drain_) {
        if (buttons == 0)
          drain_ = false;
        s.neutral = drain_;
        if (s.neutral)
          return s;
      }
      if (buttons & kBack) {
        if (!holding_) {
          holding_ = true;
          hold_start_ = now_ms;
        } else if (hold_armed_ && now_ms - hold_start_ >= kHoldMs) {
          open_ = true;
          back_released_ = false;
          s.open = s.just_opened = s.neutral = true;
          return s;
        }
      } else {
        holding_ = false;
        hold_armed_ = true;
      }
      return s;
    }
    s.open = s.neutral = true;
    if (!(buttons & kBack))
      back_released_ = true;
    if (pressed & kUp)
      s.action = Action::Up;
    else if (pressed & kDown)
      s.action = Action::Down;
    else if (pressed & kLeft)
      s.action = Action::Left;
    else if (pressed & kRight)
      s.action = Action::Right;
    else if (pressed & kA)
      s.action = Action::Activate;
    else if ((pressed & kB) && b_is_back_)
      s.action = Action::Back;  // a page inside the menu (the guide) goes back; the menu stays open
    else if ((pressed & kB) || ((pressed & kBack) && back_released_))
      s.action = Action::Close;
    if (s.action == Action::Close) {
      CloseInternal(buttons);
      s.open = false;
    }
    return s;
  }

  bool open() const { return open_; }

  void Close() { CloseInternal(prev_); }

  // While a page inside the menu is shown (the guide), B is "back" (Action::Back) instead of closing the menu.
  void set_b_is_back(bool on) { b_is_back_ = on; }

 private:
  void CloseInternal(uint16_t buttons) {
    open_ = false;
    holding_ = false;
    hold_armed_ = false;  // Back must be released before a new 3 s hold counts
    b_is_back_ = false;
    drain_ = buttons != 0;
  }

  uint16_t prev_ = 0;
  bool open_ = false, holding_ = false, hold_armed_ = true, back_released_ = false, drain_ = false,
       b_is_back_ = false;
  uint64_t hold_start_ = 0;
};

}  // namespace fnc_menu
