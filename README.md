# StealCustom

An ASI mod for TEKKEN 8 that copies the custom outfits worn in a match (for example a replay)
and lets you write them into one of your own customization slots. It uses an in-game
Dear ImGui window.

## Usage

1. Start the game and open a replay. A hint in the top-left corner confirms that the mod loaded.
2. Press **Insert** to open the StealCustom window.
3. Under **Current match**, click **Save outfit** next to P1 or P2 and give it a name.
4. Under **Saved outfits**, select an outfit.
5. Under **Customization slots**, pick a character and a slot, then click **Overwrite**.
   The slot list contains the character's 10 own slots and the 40 shared slots.
   If the slot already holds a custom outfit, it is saved first as a `Backup - ...` outfit,
   so you can put it back the same way.
6. Open **Customization**, select that character and slot, and save it. This makes the game
   write the slot to its save file. Until you do this, the change only lives in memory.

**Backup** (next to **Overwrite**) saves the selected slot, own or shared, as an outfit in the
list, without changing anything in the game.

A character's own slots only accept outfits of that character, because every character uses
different customization items. Shared slots accept an outfit of any character; the slot then
belongs to that character.

## Locked parts

While you customize a character, a panel in the top-right corner lists the parts of the slot
being edited that you have not unlocked yet, named in the game's language. When every part is
unlocked, it says so. Set `ShowLockedParts=0` in `StealCustom.ini` to hide it.

Names in Japanese, Chinese, Korean or Thai use the matching Windows fonts, which are loaded
when they are first needed. Arabic text is shown with the letters unjoined.

## Files

Everything is stored next to the mod, in `plugins/StealCustom/`:

| Path | Content |
| --- | --- |
| `outfits/*.t8outfit` | Saved outfits. You can copy, rename, back up and share them. |
| `StealCustom.ini` | `ToggleKey` (virtual-key code, default `0x2D` = Insert), `UiScale` (`0` = automatic) and `ShowLockedParts` (`1`/`0`). |
| `StealCustom.log` | Diagnostic log. |
| `imgui.ini` | Window position and size. |

## Building

Requirements: Visual Studio 2022 or newer with the C++ x64 tools, CMake 3.24+ and Ninja.
Dear ImGui and MinHook are downloaded automatically by CMake.

```bat
build.bat            :: builds build\StealCustom.asi
build.bat install    :: builds and copies it into the game's plugins folder (close the game first)
```

An ASI loader (such as Ultimate ASI Loader as `dinput8.dll`) must be installed in
`TEKKEN 8\Polaris\Binaries\Win64`.

## How it works

- `src/game.cpp` finds two globals with byte signatures: the customization manager, which holds
  10 slots of `0x66E0` bytes for each of the 64 characters, and the battle setup, which holds the
  character id and the customization slot of each player. Captures and writes are plain copies of
  that slot structure. Shared slots live in manager blocks 60-63; the character that owns each
  one is stored in the global save data, which is updated when a shared slot is overwritten.
- `src/render_hook.cpp` hooks `IDXGISwapChain::Present`/`Present1`/`ResizeBuffers` and
  `ID3D12CommandQueue::ExecuteCommandLists` with MinHook to draw the overlay.
- `src/parts.cpp` finds the customization editor (a global that exists only while editing),
  decodes the item ids of the slot being edited and asks the game's own lookup functions for
  each item's record and whether it is unlocked. Names are read from the game's text tables,
  keyed by a CRC32-based hash of the text key.
- `src/ui.cpp` contains the window. `src/outfit_store.cpp` reads and writes outfit files.
  `src/memory.cpp` has the SEH-protected reads and the signature scanner.

The offsets target the game build from 2026-11-20. If an update moves the structures, the
window shows a warning and `StealCustom.log` reports which signature failed.

## `.t8outfit` format

A 16-byte header (`"T8SC"`, version `1`, character id, data size `0x66E0`, all little-endian
32-bit) followed by the raw customization slot.
