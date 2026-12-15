# Unlock all (mod menu), 2026-12-01

The mod menu's "Unlock all" line (`fnc_unlock_all`, saved in `FNCReborn.toml`) makes every boxer and arena of the
game's data selectable in Fight Now. Nothing is written to the game's save or database: two read paths are answered
differently while the flag is on (`app/src/fnc/fnc_hooks.cpp`). The select screens read them when they open, so a
change applies the next time the roster or arena list opens.

## Boxers

`sub_82D9B338(id)` is the game's boxer lock check (traced at run time with `--fnc_diag_db_fields=true` while the
roster opens). It reads the boxer table's `Unlocked` column (`sub_82D959B8(id, column)`, -1 when the boxer has no row)
and, for career boxers (IDs 2500..2699) or rows without the column, the career achievement unlock
(`sub_82D5F2A8(id)`: `boxer_unlockable WHERE BoxerID = id AND Unlocked = 1`). It answers 1 unlocked, 0 locked,
-1 not present.

The hook turns 0 into 1 and leaves -1 alone. A first version answered the two reads below it instead, which also
turned -1 into "unlocked": the roster then listed boxers that have no data (DLC whose content is not installed) with a
stand-in model. With the seed save, 17 boxers are locked (27, 2506, 2514, 2516, 2520, 2540, 2545, 2555, 2560, 2565,
2570, 2580, 2585, 2590, 2595, 2600, 2605), among them George Foreman (85 OVR, padlocked).

## Arenas

`sub_82D992E8(list, mode)` builds the arena list from the `venues` table (pointer block 0x82F8F1E8: `venues`, `ID`,
`Unlocked`, `IsDLC`, `IsTraining`, `DisplayOrder`, `Capacity`, `RingGirlBodyType`, `SecCharVenueName`, `AllowOnline`).
Fight Now uses mode 2: `Unlocked > 0 AND DisplayOrder ...`. Locked arenas are left out of the list, not padlocked.
While the function runs with the flag on, the column name it asks `sub_82E7A0D0` for is swapped from `Unlocked`
(0x821F8410) to `ID` (0x821F840C), always > 0, so every row is listed. With the seed save this adds North Philly Gym
(19 arenas instead of 18).

## Tests (PC, `tools/win/fight_test.ps1 -Script`, seed save)

- Off: Foreman shows a padlock; the arena list has 18 arenas (Boardwalk Hall ... Azteca).
- On: no padlock on Foreman; Foreman (3 DOWNs from Tyson) selected, fight vs Ali at Carisi's and at Azteca ran;
  the arena list wraps after North Philly Gym (19 arenas); the roster lists no stand-in boxers.

## DLC packages (2026-12-13, issue #13)

Independent of the flag, installed packages unlock what they are licensed for. `dlc_license_map` ties a store item
(`LicenseID`) to boxers, venues and gear; `sub_82D66E30(LicenseID)` unlocks an item, `sub_82D3C0B8` calls it for every
owned item of the store once a profile is loaded. None is marked as owned there, so the hook adds the items of the
installed packages (`sa2::dlc::InstalledLicenses`). The item IDs and their `licenseBits` come from the store catalog on
the disc (`dimecfg.xml`).

- "All Champion Mode Boxers": bits 0..13 of the license mask are the 14 boxers (item 10102570 = boxer 2570).
- "Fight Night Legends Pack" (`E40F674A98DA244CD018C51ACA9815966328CED345`, item 0CCF0901): no rows in the disc's
  `dlc_license_map` table, and nothing in the disc's executable (version 3, no title update) reads `GameModeID`. Its
  5 Heavyweight Legends (boxers `802..806`: Jack Johnson, Marciano, Dempsey, Joe Louis, Floyd Patterson) unlock
  automatically via `sa2::dlc::IsLicensedBoxer` when the package is installed with a non-zero license mask; Bare
  Knuckles Mode still requires Title Update #2 (`default.xexp`).

Tested on the PC with an empty stand-in package and the seed save: mask 00003FFF unlocks all 14, 00000018 only 2545 and
2560, no package nothing.

## Not unlock: see-through trunks

Some fighters' trunks render see-through at times (Haye with the flag off; Foreman at Carisi's but not at Azteca):
a renderer issue of the gear compositor path (stage3.md, Issue 1), independent of this flag.

## Research leftovers

- The Fight Now select object's natives `IsCharacterLocked` / `IsVenueLocked` (manager 0x8304AAE0, vtable +12 / +20)
  are not called while browsing.
- `--fnc_diag_db_fields=true` logs query parts 30 s after boot (3000 lines) and, at any time, each reader of a lock
  column once (`[db reader] column X from sub_Y (latest query on T)`).
