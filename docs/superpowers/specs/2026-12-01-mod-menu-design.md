# FightingNX mod menu: design

Date: 2026-12-01. Status: approved by the user.

## Goal

An in-game menu, opened by holding the "−" button for 3 seconds, with:

- **Frame rate: 30 / 60**, switched instantly while playing.
- **Crowd: on / off** (cosmetic: hiding it saves about 1.4 ms of GPU time per frame but no frame rate, since fights
  are CPU-bound; measured 2026-11-30).
- **Unlock all: on / off**, every boxer and arena available while on; the save file is never written.
- **Close.**

The game pauses while the menu is open. Choices persist across restarts.

## Approach

The menu is a window in Renut's existing Dear ImGui overlay (`app/src/renut_engine/gpu/overlay`), which already draws
on top of every presented frame on the PC and on deko3d. Input is intercepted in the SDK's input path. Each setting
acts on the port's own code. Rejected: a tab in the game's Settings screen (only reachable there, no hold gesture), an
external Tesla overlay (a second program and an IPC channel for no gain).

## Components

### 1. Input gate (SDK input path)

- Watches the controller's Back button ("−" on the Switch).
- Short presses reach the game unchanged (the game also sees Back held while the 3 seconds run).
- After 3.0 s held: the menu opens; from then on the game sees a neutral controller (no buttons, sticks centred,
  triggers 0) until the menu closes.
- While open: D-pad up/down moves the selection, A activates or toggles, B or "−" closes. Each button acts on its
  press edge; "−" must be released and pressed again to close (the press that opened it does not close it).
- Lives where both the PC and the Switch input reach the guest (`XamInputGetState` path in the SDK), so the PC can
  test it with a gamepad and the input script.

### 2. Menu UI

- An `overlay::Dialog` with four lines: Frame rate (30/60), Crowd (on/off), Unlock all (on/off), Close.
- Drawn only while open; legible at 720p handheld; current values shown on each line.
- The overlay must draw on the Switch build (verify; enable it there if it is PC-only today).

### 3. Pause

- While the menu is open, the fight simulation timer (sub_827C6380 mode 0, ticked through sub_827C6180) issues no
  ticks; the frame timer keeps running, so the game keeps presenting the frozen scene and the menu updates.
- Closing resumes without a catch-up burst: the simulation accumulator does not count the paused time (the game
  clamps its accumulator to one period; verify, and reset it on resume if needed).
- Fallback if this misbehaves: the menu opens the game's own pause menu instead.

### 4. Live frame rate

- At construction (existing hook of sub_827C6380 in `app/src/fnc/fnc_hooks.cpp`), the frame timer object (mode 1) is
  remembered.
- A switch sets the timer's rate (float at +64) and its period (u64 at +72 = round(1e9 / rate), as sub_827C5E60
  computes it) on the game's thread at a safe point (the next tick of that timer), and updates `fnc_frame_rate` so the
  frame pacing (`sa2_renut_pacing.cpp`) follows.
- Only 30 and 60 are offered.

### 5. Crowd toggle

- A runtime flag read by the render thread; while off, draws whose vertex shader is one of the six crowd shaders
  (crowd / nearcrowd / farcrowd instancing: 0187E94958B7C375, 35FD9FBB99AC7554, 4B78AF153F510D54, 72D9AEC5555ED870,
  98E96E61D6E14A58, F1873B2099944364) are dropped before their state is prepared.

### 6. Unlock all (research first)

- Find the game functions that answer whether a boxer or venue is unlocked (or the data they read) and, while the
  flag is on, make them answer "unlocked". Nothing is written to the save.
- If no reliable hook point is found, this line ships in a later step; the user is told.

### 7. Persistence

- The three values are written to `FNCReborn.toml` (the writer in `app/src/fnc/fnc_settings_menu.cpp`) and read at
  start: `fnc_frame_rate`, `fnc_crowd`, `fnc_unlock_all`.

## Testing

- PC: open the menu (hold Back 3 s via the input script or a pad), toggle each line, screenshots of the menu, the
  paused fight, the crowd off and on, the frame rate switching (log: frame timer rate and fps), the unlocked roster.
- Switch: the same over Wi-Fi with sys-botbase (`press MINUS`, wait 3 s, `release MINUS`, D-pad and A clicks), with
  screenshots and the log.
- Regressions: short Back presses still work in the game's menus; closing the menu resumes the fight; the 30/60 switch
  does not change the game's speed (round clock check).
