#include "fnc/fnc_mod_menu.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

#include <imgui.h>
#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/input/input_system.h>
#include <rex/input/read_hook.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/ui/imgui_dialog.h>

#include "fnc/fnc_intro.h"
#include "fnc/fnc_mod_menu_input.h"

REXCVAR_DECLARE(double, fnc_frame_rate);
REXCVAR_DECLARE(bool, fnc_crowd);
REXCVAR_DECLARE(bool, fnc_unlock_all);
REXCVAR_DECLARE(bool, fnc_overclock);
REXCVAR_DEFINE_BOOL(fnc_diag_core_hint, false, "Banjo/Diagnostics",
                    "Diagnostic: the mod menu shows its 3-core note even with 4 cores (to check how it looks)");

#if REX_PLATFORM_SWITCH
extern "C" void RexSwitchClockBoost(int on);           // sdk/src/ui/switch_apm.cpp
extern "C" uint32_t RexSwitchProcessCoreMask(void);   // sdk/src/core/threading_switch.cpp: 0xF with 4 cores
#endif

namespace {
// fnc-nx (2026-11-30): started from the Homebrew Menu the game gets 3 of the Switch's 4 cores; a HOME menu
// forwarder made with Sphaira gets all 4 (README, "4-core forwarder"). The menu says so when it has 3.
bool OnThreeCores() {
#if REX_PLATFORM_SWITCH
  static const bool three = (RexSwitchProcessCoreMask() & 0x8) == 0;
  return three || REXCVAR_GET(fnc_diag_core_hint);
#else
  return REXCVAR_GET(fnc_diag_core_hint);  // the PC has no core limit; the diagnostic still shows the note
#endif
}
}  // namespace

namespace fnc_settings {
void SaveSetting(const char* key, const std::string& value);
}

namespace fnc_menu {
namespace {

// Unlock all: the boxer lock check and the arena list are hooked in fnc_hooks.cpp (docs/fnc/unlock-all.md); the
// select screens read them when they open, so a change shows the next time Fight Now's roster opens.
enum LineId { kFrameRate, kCrowd, kUnlockAll, kOverclock, kGuide, kCredits, kClose, kLineCount };

// fnc-nx (2026-12-10): the credits. FightingNX is ported by berio23; copies of it keep saying so: at startup (the
// credit card at the bottom of the screen), in the menu's title and footer, on the Credits page and in the log.
constexpr const char* kPortedBy = "Switch port by berio23";
constexpr const char* kHome = "github.com/berio23/FightingNX";
std::atomic<bool> g_credits{false};  // the Credits page is shown instead of the menu's lines

// fnc-nx (2026-11-30): the 4-core guide, pages to click through (D-pad left / right or A, B back to the menu). Each
// page shows its steps as a row of chips: "@X" a controller button drawn as a round button, anything else a menu
// entry drawn as a box, arrows between them.
struct GuidePage {
  const char* title;
  const char* body;
  const char* path[6];
};
constexpr GuidePage kGuidePages[] = {
    {"Get all 4 CPU cores",
     "Started from the Homebrew Menu, FightingNX gets 3 of the Switch's 4 CPU cores. Started from its own icon on "
     "the HOME menu (a \"forwarder\"), it gets all 4: fewer stutters and audio dropouts in fights.\n\nYou make the "
     "icon once, in about a minute, with the app Sphaira. The FightingNX installer already copied it to your SD "
     "card. The next pages show every step.",
     {"Homebrew Menu", "Sphaira", "HOME menu icon"}},
    {"Step 1: close FightingNX",
     "Press HOME and close FightingNX (X, then Close).\n\nThen open the Homebrew Menu the usual way: hold R while you "
     "start any game.",
     {"@HOME", "@X", "Close", "hold @R", "start a game"}},
    {"Step 2: open Sphaira",
     "In the Homebrew Menu, select sphaira and press A.",
     {"Homebrew Menu", "sphaira", "@A"}},
    {"Step 3: allow installing",
     "In Sphaira, press Y for its menu. Go to Advanced, then Install options, and turn installing on for the system "
     "you use (emuMMC or sysMMC).\n\nPress B until you are back at Sphaira's list of apps.",
     {"@Y", "Advanced", "Install options", "On", "@B"}},
    {"Step 4: make the icon",
     "In Sphaira's list, select FightingNX and press X for its options. Choose Install forwarder and confirm.\n\n"
     "Wait until Sphaira says it is done.",
     {"FightingNX", "@X", "Install forwarder", "@A"}},
    {"Step 5: start it from the icon",
     "Press HOME: FightingNX now has its own icon. Start it from there from now on.\n\nTo check: hold - for 3 "
     "seconds to open this menu. When the game has all 4 cores, the orange 3-core note is gone.",
     {"@HOME", "FightingNX icon", "@A"}},
    {"If the icon does not start",
     "The icon only starts on custom firmware that accepts installed homebrew (signature patches). Without them, "
     "keep starting FightingNX from the Homebrew Menu: it works the same, with 3 cores.\n\nInstalling anything "
     "that is not from Nintendo can get a console banned if that system goes online. Do this on an emuMMC that "
     "you keep offline.",
     {}},
};
constexpr int kGuidePageCount = int(sizeof(kGuidePages) / sizeof(kGuidePages[0]));
std::atomic<int> g_guide_page{-1};  // -1: the menu's lines

std::mutex g_mutex;
InputGate g_gate;
std::atomic<bool> g_open{false};
std::atomic<int> g_selection{0};

uint64_t NowMs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

void Activate(int line) {
  switch (line) {
    case kFrameRate: {
      const bool sixty = REXCVAR_GET(fnc_frame_rate) >= 45.0;
      const char* value = sixty ? "30" : "60";
      rex::cvar::SetFlagByName("fnc_frame_rate", value);
      fnc_settings::SaveSetting("fnc_frame_rate", value);
      REXLOG_INFO("[mod menu] frame rate -> {}", value);
      break;
    }
    case kCrowd: {
      const char* value = REXCVAR_GET(fnc_crowd) ? "false" : "true";
      rex::cvar::SetFlagByName("fnc_crowd", value);
      fnc_settings::SaveSetting("fnc_crowd", value);
      REXLOG_INFO("[mod menu] crowd -> {}", value);
      break;
    }
    case kUnlockAll: {
      const char* value = REXCVAR_GET(fnc_unlock_all) ? "false" : "true";
      rex::cvar::SetFlagByName("fnc_unlock_all", value);
      fnc_settings::SaveSetting("fnc_unlock_all", value);
      REXLOG_INFO("[mod menu] unlock all -> {}", value);
      break;
    }
    case kOverclock: {
      const char* value = REXCVAR_GET(fnc_overclock) ? "false" : "true";
      rex::cvar::SetFlagByName("fnc_overclock", value);
      fnc_settings::SaveSetting("fnc_overclock", value);
#if REX_PLATFORM_SWITCH
      RexSwitchClockBoost(REXCVAR_GET(fnc_overclock) ? 1 : 0);
#endif
      REXLOG_INFO("[mod menu] overclock -> {}", value);
      break;
    }
    case kGuide:
      g_guide_page.store(0, std::memory_order_relaxed);
      g_gate.set_b_is_back(true);
      REXLOG_INFO("[mod menu] 4-core guide opened");
      break;
    case kCredits:
      g_credits.store(true, std::memory_order_relaxed);
      g_gate.set_b_is_back(true);
      REXLOG_INFO("[mod menu] credits opened");
      break;
    case kClose:
      g_gate.Close();
      g_open.store(false, std::memory_order_release);
      REXLOG_INFO("[mod menu] closed");
      break;
  }
}

void Filter(uint32_t user_index, rex::input::X_INPUT_STATE* state) {
  if (user_index != 0 || !state)
    return;
  std::lock_guard lock(g_mutex);
  Step s = g_gate.Update(uint16_t(state->gamepad.buttons), NowMs());
  if (s.just_opened) {
    g_selection.store(0, std::memory_order_relaxed);
    REXLOG_INFO("[mod menu] opened");
  }
  if (s.just_opened) {
    g_guide_page.store(-1, std::memory_order_relaxed);
    g_credits.store(false, std::memory_order_relaxed);
  }
  if (g_credits.load(std::memory_order_relaxed) && g_gate.open()) {
    // The Credits page: A or B goes back to the menu's lines.
    if (s.action == Action::Activate || s.action == Action::Back) {
      g_credits.store(false, std::memory_order_relaxed);
      g_gate.set_b_is_back(false);
    }
    s.action = Action::None;
  } else if (!g_gate.open()) {
    g_credits.store(false, std::memory_order_relaxed);
  }
  if (const int page = g_guide_page.load(std::memory_order_relaxed); page >= 0 && g_gate.open()) {
    switch (s.action) {
      case Action::Left:
      case Action::Up:
        g_guide_page.store(page > 0 ? page - 1 : 0, std::memory_order_relaxed);
        break;
      case Action::Right:
      case Action::Down:
      case Action::Activate:
        if (page + 1 < kGuidePageCount) {
          g_guide_page.store(page + 1, std::memory_order_relaxed);
        } else if (s.action == Action::Activate) {  // A on the last page: back to the menu
          g_guide_page.store(-1, std::memory_order_relaxed);
          g_gate.set_b_is_back(false);
        }
        break;
      case Action::Back:
        g_guide_page.store(-1, std::memory_order_relaxed);
        g_gate.set_b_is_back(false);
        break;
      default:
        break;
    }
    s.action = Action::None;
  } else if (!g_gate.open()) {
    g_guide_page.store(-1, std::memory_order_relaxed);
  }
  switch (s.action) {
    case Action::Up:
      g_selection.store((g_selection.load() + kLineCount - 1) % kLineCount);
      break;
    case Action::Down:
      g_selection.store((g_selection.load() + 1) % kLineCount);
      break;
    case Action::Activate:
      Activate(g_selection.load());
      break;
    case Action::Close:
      REXLOG_INFO("[mod menu] closed");
      break;
    case Action::Left:
    case Action::Right:
    case Action::Back:
    case Action::None:
      break;
  }
  g_open.store(g_gate.open(), std::memory_order_release);
  if (s.neutral) {
    state->gamepad.buttons = 0;
    state->gamepad.left_trigger = 0;
    state->gamepad.right_trigger = 0;
    state->gamepad.thumb_lx = 0;
    state->gamepad.thumb_ly = 0;
    state->gamepad.thumb_rx = 0;
    state->gamepad.thumb_ry = 0;
  }
}

}  // namespace

bool IsOpen() { return g_open.load(std::memory_order_acquire); }
int Selection() { return g_selection.load(std::memory_order_relaxed); }
int LineCount() { return kLineCount; }

Line GetLine(int i) {
  switch (i) {
    case kFrameRate:
      return {"Frame rate", REXCVAR_GET(fnc_frame_rate) >= 45.0 ? "60" : "30"};
    case kCrowd:
      return {"Crowd", REXCVAR_GET(fnc_crowd) ? "On" : "Off"};
    case kUnlockAll:
      return {"Unlock all", REXCVAR_GET(fnc_unlock_all) ? "On" : "Off"};
    case kOverclock:
      return {"Overclock", REXCVAR_GET(fnc_overclock) ? "On" : "Off"};
    case kGuide:
      return {"4-core guide", "(i)"};
    case kCredits:
      return {"Credits", "(i)"};
    default:
      return {"Close", ""};
  }
}

void PumpInput() {
  auto* ks = REX_KERNEL_STATE();
  if (!ks || !ks->emulator())
    return;
  auto* input = static_cast<rex::input::InputSystem*>(ks->emulator()->input_system());
  if (!input)
    return;
  rex::input::X_INPUT_STATE state{};
  input->GetState(0, &state);
}

void InstallInputFilter() { rex::input::SetStateFilter(&Filter); }

}  // namespace fnc_menu

namespace fnc_menu {
namespace {
// Draws only while the menu is open; always registered, like the FPS counter (fnc_fps_overlay.cpp), so opening never
// waits for the UI thread. Not interactive: the input filter drives it.
class MenuDialog : public rex::ui::ImGuiDialog {
 public:
  explicit MenuDialog(rex::ui::ImGuiDrawer* drawer) : rex::ui::ImGuiDialog(drawer) {}

 protected:
  void OnDraw(ImGuiIO& io) override {
    if (!IsOpen())
      return;
    const int page = g_guide_page.load(std::memory_order_relaxed);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings;
    const ImVec2 centre(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
    ImGui::SetNextWindowPos(centre, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.92f);
    if (page >= 0 && page < kGuidePageCount) {
      ImGui::SetNextWindowSize(ImVec2(1040.0f, 560.0f));
      if (ImGui::Begin("FightingNX 4-core guide", nullptr, flags))
        DrawGuide(page);
      ImGui::End();
      return;
    }
    if (g_credits.load(std::memory_order_relaxed)) {
      ImGui::SetNextWindowSize(ImVec2(1040.0f, 560.0f));
      if (ImGui::Begin("FightingNX credits", nullptr, flags))
        DrawCredits();
      ImGui::End();
      return;
    }
    // Sized for the 720p handheld screen: the SDK's ImGui font is small, so everything is drawn at twice its size.
    if (ImGui::Begin("FightingNX mod menu", nullptr, flags | ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::SetWindowFontScale(2.4f);
      ImGui::TextColored(kGold, "FightingNX");
      ImGui::SetWindowFontScale(1.4f);
      ImGui::SameLine();
      ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "  %s", kPortedBy);
      ImGui::Separator();
      ImGui::SetWindowFontScale(2.0f);
      for (int i = 0; i < LineCount(); ++i) {
        const Line line = GetLine(i);
        const bool selected = i == Selection();
        const ImVec4 colour = selected ? kGold : ImVec4(0.92f, 0.92f, 0.92f, 1.0f);
        ImGui::TextColored(colour, "%s %-12s %s", selected ? ">" : " ", line.label, line.value);
      }
      ImGui::Separator();
      ImGui::SetWindowFontScale(1.4f);
      if (OnThreeCores()) {
        const ImVec4 hint(1.0f, 0.6f, 0.2f, 1.0f);
        ImGui::TextColored(hint, "Running on 3 of 4 CPU cores. For smoother fights, give it");
        ImGui::TextColored(hint, "all 4 with a HOME menu icon: open the 4-core guide above.");
        ImGui::Separator();
      }
      ImGui::TextUnformatted("D-pad: select    A: change    B: close");
      ImGui::TextColored(ImVec4(0.6f, 0.6f, 0.6f, 1.0f), "%s", kHome);
      ImGui::SetWindowFontScale(1.0f);
    }
    ImGui::End();
  }

 private:
  static constexpr ImVec4 kGold{1.0f, 0.85f, 0.2f, 1.0f};
  static constexpr ImVec4 kGrey{0.7f, 0.7f, 0.7f, 1.0f};

  static void DrawCredits() {
    const float wrap = ImGui::GetWindowWidth() - 24.0f;
    ImGui::SetWindowFontScale(2.5f);
    ImGui::TextColored(kGold, "FightingNX");
    ImGui::SetWindowFontScale(1.4f);
    ImGui::SameLine();
    ImGui::TextColored(kGrey, "  Fight Night Champion for Nintendo Switch");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetWindowFontScale(2.2f);
    ImGui::TextColored(kGold, "%s", kPortedBy);
    ImGui::SetWindowFontScale(1.6f);
    ImGui::PushTextWrapPos(wrap);
    ImGui::TextUnformatted("Fight Night Champion brought to the Switch: the port, its fixes, the performance and audio "
                           "work, this mod menu and the Windows installer.");
    ImGui::PopTextWrapPos();
    ImGui::TextColored(kGrey, "The original, free and open source: %s", kHome);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetWindowFontScale(1.6f);
    ImGui::TextColored(kGold, "Built on");
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextUnformatted("sa2-nx by ChanseyIsTheBest: the Switch SDK fork, tools and Renut integration");
    ImGui::TextUnformatted("FNC Reborn by Whompay: the game's function list, SDK patch and hooks");
    ImGui::TextUnformatted("ReXGlue SDK, reNut by masterspike52, plume, XenosRecomp, libmspack, Dear ImGui");
    ImGui::TextUnformatted("Sphaira by ITotalJustice: the HOME menu icon");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::SetWindowFontScale(1.3f);
    ImGui::PushTextWrapPos(wrap);
    ImGui::TextColored(kGrey, "Sharing FightingNX, a video or a build of it? Please credit berio23 and link %s.",
                       kHome);
    ImGui::TextColored(kGrey, "Fight Night Champion is a trademark of Electronic Arts. FightingNX is not affiliated "
                              "with or endorsed by Electronic Arts, Microsoft or Nintendo.");
    ImGui::PopTextWrapPos();

    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 44.0f);
    ImGui::Separator();
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextUnformatted("A or B: back to the menu");
    ImGui::SetWindowFontScale(1.0f);
  }

  // One chip of a page's path: "@X" a controller button (round; HOME a pill), "word @X" a word then a button,
  // anything else a menu entry (a box). Returns the width drawn.
  static float DrawChip(ImDrawList* dl, ImVec2 pos, const char* chip, float h) {
    const char* at = std::strchr(chip, '@');
    float x = pos.x;
    const ImU32 white = IM_COL32(240, 240, 240, 255);
    if (!at) {  // a menu entry
      const ImVec2 t = ImGui::CalcTextSize(chip);
      const float w = t.x + h * 0.8f;
      dl->AddRectFilled(ImVec2(x, pos.y), ImVec2(x + w, pos.y + h), IM_COL32(40, 70, 110, 255), h * 0.2f);
      dl->AddRect(ImVec2(x, pos.y), ImVec2(x + w, pos.y + h), IM_COL32(120, 170, 230, 255), h * 0.2f, 0, 2.0f);
      dl->AddText(ImVec2(x + h * 0.4f, pos.y + (h - t.y) * 0.5f), white, chip);
      return w;
    }
    if (at != chip) {  // a word before the button ("hold")
      const std::string word(chip, at);
      const ImVec2 t = ImGui::CalcTextSize(word.c_str());
      dl->AddText(ImVec2(x, pos.y + (h - t.y) * 0.5f), white, word.c_str());
      x += t.x + h * 0.15f;
    }
    const char* label = at + 1;
    const ImVec2 t = ImGui::CalcTextSize(label);
    const ImU32 face = IM_COL32(60, 60, 64, 255), rim = IM_COL32(200, 200, 205, 255);
    float w;
    if (std::strlen(label) == 1) {  // A, B, X, Y, R: a round button
      w = h;
      const ImVec2 c(x + h * 0.5f, pos.y + h * 0.5f);
      dl->AddCircleFilled(c, h * 0.5f, face, 32);
      dl->AddCircle(c, h * 0.5f, rim, 32, 2.0f);
    } else {  // HOME: a pill
      w = t.x + h * 0.8f;
      dl->AddRectFilled(ImVec2(x, pos.y), ImVec2(x + w, pos.y + h), face, h * 0.5f);
      dl->AddRect(ImVec2(x, pos.y), ImVec2(x + w, pos.y + h), rim, h * 0.5f, 0, 2.0f);
    }
    dl->AddText(ImVec2(x + (w - t.x) * 0.5f, pos.y + (h - t.y) * 0.5f), white, label);
    return x - pos.x + w;
  }

  static void DrawGuide(int page) {
    const GuidePage& g = kGuidePages[page];
    ImGui::SetWindowFontScale(2.5f);
    ImGui::TextColored(kGold, "%s", g.title);
    ImGui::SetWindowFontScale(1.4f);
    ImGui::SameLine(ImGui::GetWindowWidth() - 160.0f);
    ImGui::TextColored(ImVec4(0.7f, 0.7f, 0.7f, 1.0f), "page %d / %d", page + 1, kGuidePageCount);
    ImGui::Separator();
    ImGui::Spacing();

    // The path, as a picture: chips joined by arrows.
    ImGui::SetWindowFontScale(2.0f);
    if (g.path[0]) {
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const float h = ImGui::GetFontSize() * 1.6f, gap = h * 0.8f;
      ImVec2 pos = ImGui::GetCursorScreenPos();
      pos.x += 8.0f;
      for (int i = 0; i < 6 && g.path[i]; ++i) {
        if (i) {  // an arrow from the previous chip
          const float y = pos.y + h * 0.5f, x0 = pos.x + gap * 0.15f, x1 = pos.x + gap * 0.85f;
          dl->AddLine(ImVec2(x0, y), ImVec2(x1 - 6.0f, y), IM_COL32(255, 217, 51, 255), 3.0f);
          dl->AddTriangleFilled(ImVec2(x1, y), ImVec2(x1 - 10.0f, y - 7.0f), ImVec2(x1 - 10.0f, y + 7.0f),
                                IM_COL32(255, 217, 51, 255));
          pos.x += gap;
        }
        pos.x += DrawChip(dl, pos, g.path[i], h);
      }
      ImGui::Dummy(ImVec2(0.0f, h + 14.0f));
    }

    ImGui::SetWindowFontScale(2.0f);
    ImGui::PushTextWrapPos(ImGui::GetWindowWidth() - 24.0f);
    ImGui::TextUnformatted(g.body);
    ImGui::PopTextWrapPos();

    // The footer at the bottom of the window: page dots and the buttons.
    ImGui::SetCursorPosY(ImGui::GetWindowHeight() - 62.0f);
    ImGui::Separator();
    ImGui::SetWindowFontScale(1.4f);
    {
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const ImVec2 p = ImGui::GetCursorScreenPos();
      for (int i = 0; i < kGuidePageCount; ++i)
        dl->AddCircleFilled(ImVec2(p.x + 10.0f + i * 22.0f, p.y + 12.0f), i == page ? 7.0f : 5.0f,
                            i == page ? IM_COL32(255, 217, 51, 255) : IM_COL32(120, 120, 120, 255));
      ImGui::Dummy(ImVec2(kGuidePageCount * 22.0f + 20.0f, 24.0f));
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(page + 1 < kGuidePageCount ? "D-pad left / right: page    A: next    B: back to the menu"
                                                      : "D-pad left: previous    A or B: back to the menu");
    ImGui::SetWindowFontScale(1.0f);
  }
};
std::unique_ptr<MenuDialog> g_dialog;

}  // namespace

void InstallDialog(rex::ui::ImGuiDrawer* drawer) {
  if (!g_dialog) {
    REXLOG_INFO("FightingNX: {} (https://{})", kPortedBy, kHome);
    g_dialog = std::make_unique<MenuDialog>(drawer);
    fnc_intro::Install(drawer);  // fnc-nx (2026-12-11): the studio intro, before the game's logos
  }
}
}  // namespace fnc_menu
