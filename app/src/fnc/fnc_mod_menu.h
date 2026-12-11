#pragma once
// fnc-nx (2026-12-01): the mod menu. Hold Back ("−") 3 s: Frame rate 30/60, Crowd, Unlock all, Close. The fight
// pauses while it is open (fnc_hooks.cpp reads IsOpen). Design: docs/superpowers/specs/2026-12-01-mod-menu-design.md.
// InstallDialog also starts the studio intro (fnc_intro.h, 2026-12-11); the menu has a Credits page.
namespace rex::ui {
class ImGuiDrawer;
}

namespace fnc_menu {
void InstallDialog(rex::ui::ImGuiDrawer* drawer);
bool IsOpen();
// Reads pad 0 through the input system (its state filter drives the menu): the paused simulation thread, which is
// the game's own reader, keeps the menu responsive this way (fnc_hooks.cpp).
void PumpInput();
int Selection();
void InstallInputFilter();
struct Line {
  const char* label;
  const char* value;
};
int LineCount();
Line GetLine(int i);
}  // namespace fnc_menu
