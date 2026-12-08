# RA3 Access

Speaks the menus of Command & Conquer: Red Alert 3 (Steam) through NVDA, or the Windows voice when NVDA
isn't running.

## Install

Close the game, then run:

```powershell
powershell -ExecutionPolicy Bypass -File install.ps1
```

The mod never changes the game's own files. It adds only:

- `Data\winmm.dll`: the mod. The game has no winmm.dll of its own, and every call is passed on to Windows' copy.
- `Data\RA3Access\`: the NVDA client.

After copying, the installer checks that every other file in the game folder is exactly as it was. Run it
with `-Uninstall` to remove both again. Versions 0.3 and earlier replaced the game's `xinput1_3.dll`; the
installer puts the original back.

The log is in `%LOCALAPPDATA%\RA3 Access\ra3access.log`.

## Keys (in menus)

| Key | Does |
| --- | --- |
| Up / Down | Next or previous button. In an open dropdown, only its choices. At the end of a list, it scrolls the list. |
| Home / End | First or last button. |
| Enter | Press the selected button. On a list row (a map), it says "selected". |
| Left / Right | On a dropdown: change it to the previous or next choice without opening it yourself. |
| Tab / Shift+Tab, Page Down / Page Up | Next or previous section (skirmish: Rules, Map, Player 1 to 6, then Back, Load and Begin). |
| F9 | Read the screen's title, message and other text, then the selected button. |
| Scroll Lock | Turn the mod's menu keys off or on (for screens where the game needs the arrows). |
| F11 | Write the screen's layout to the log (for fixing the mod). |

In skirmish setup, a closed or open player slot shows only its slot dropdown, and your own slot has no
computer opponent dropdown. Moving into a section says its name ("Player 2, army: Soviets, dropdown, 2 of 4").

A screen's title and a popup's message are read when they appear. During a battle the HUD is left alone,
so the arrow keys keep scrolling the map. Only a popup or menu over the battle takes them.

## Build

`build.cmd` (needs Visual Studio 2022 Build Tools). `tools\gen-proxy.ps1` regenerates the winmm exports.
