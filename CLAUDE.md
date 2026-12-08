# RA3 Access: notes for working on the mod

NVDA screen-reader mod for the Steam copy of Command & Conquer: Red Alert 3. One C++ file,
`src/ra3access.cpp`, built into `build/winmm.dll`. Keys and install steps are in README.md.

## Rules

- **Never change the game's existing files.** The mod only adds `Data\winmm.dll` and `Data\RA3Access\`.
  `install.ps1` checks every other file in the game folder is unchanged afterwards. Keep it that way: no
  replacing game DLLs, no patching executables.
- The `.game` files' 4GB (large address) patch and their `.bak` copies were not made by this mod (probably
  C&C Online / Tacitus, which also owns `Data\dsound.dll`). Leave them alone.

## Build, install, test

- `build.cmd` (VS 2022 Build Tools, 32-bit). `tools\gen-proxy.ps1` regenerates `src\winmm.def` and
  `src\winmm_proxy.inc` from Windows' winmm.dll; build.cmd runs it if they're missing.
- `install.ps1` refuses while the game runs (close it first). `-Uninstall` removes the mod.
- Log: `%LOCALAPPDATA%\RA3 Access\ra3access.log` (the previous run is `ra3access-previous.log`). Useful
  lines: SCREEN, HEADER, SPOKEN, NAV, CLICK, CHANGE, SCROLL, BATTLE, CHECKBOX, CRASH. F11 in game writes
  the whole UI tree to the log; `build\dump-*.txt` are saved trees of the main menu and skirmish screens.
- The game speaks through the user's NVDA. After a change, install it and ask the user to try the
  screen, then read the log.

## How it works (short)

- APT (the game's Flash-like UI) accessors are exported by name from RA3_1.13.game; the mod walks the live
  display tree, finds clickable buttons and texts, and clicks by moving the mouse (SendInput).
- Controls are grouped by clip instance names: `listBoxEntity*` rows, `*Options`/`*Dropdown` dropdowns,
  `*checkbox`, `arrowTopMC`/`arrowBottomMC`, `slotMC_N` player slots. Skirmish sections come from
  `GroupOf` (rulesPanel, mapPanel, slotMC_N, back/play/load buttons).
- Text codes (`$X`, `APT:X`) resolve through the CSF in `Lang-English<N>.big` and the game's runtime
  string table.

## Status (2026-11-22, version 0.5)

Working, as seen in the user's log: main menu, welcome popup, versus menu, skirmish navigation.

Untested in game:
- Skirmish: Tab sections, Left/Right dropdown changes, hiding closed-slot controls, "selected" map rows.
- List auto-scroll at the end of the map list.
- Battles: the HUD should be skipped so arrows scroll the map (check BATTLE log lines).

Ideas not done yet:
- Tell which map is selected by default (rows have a `highlightMC`; its frame may show selection).
- Options screen sliders (their thumb and track buttons are skipped now).
- Text entry fields (profile names, online login).

## Snapshots

`snapshots\` holds zips of earlier versions' source, for going back if a change goes wrong (git isn't
installed on this machine).
