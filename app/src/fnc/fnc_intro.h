#pragma once
// fnc-nx (2026-12-11): FightingNX's intro (berio23 and the GitHub page), played full screen with its song before the
// game's own logos. The video and the song are app/intro/intro.fnxi (tools/make_intro.py), embedded in the build.
// cvar fnc_intro = false skips it.

namespace rex::ui {
class ImGuiDrawer;
}

namespace fnc_intro {

// UI thread, once the overlay drawer exists: starts the intro (a dialog that closes itself at its end).
void Install(rex::ui::ImGuiDrawer* drawer);

// Before the game starts (ReXApp::OnBeforeGuestStart, the module thread): waits while the intro plays, so the game's
// logos come after it. Returns at once when no intro plays. (Holding the game at its first Swap instead broke it:
// its audio callback calls a pointer its main thread sets after that frame.)
void WaitBeforeGuestStart();

}  // namespace fnc_intro
