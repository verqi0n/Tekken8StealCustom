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

## Every part while customizing

While you customize a character, every customization part is shown and can be equipped,
including the ones you have not unlocked or bought. Nothing is unlocked for real: the save data
is not changed, and as soon as you leave the editor the parts you do not own are locked again.
An outfit saved with such parts keeps them; see the sections below for how the mod tells you
about them, what it means for your save data and what other players see.

## Locked parts

While you customize a character, a panel in the top-right corner lists the parts of the slot
being edited that you do not own, named in the game's language. When you own every part, it
says so.

Names in Japanese, Chinese, Korean or Thai use the matching Windows fonts, which are loaded
when they are first needed. Arabic text is shown with the letters unjoined.

## Outfits with locked parts and your save data

**Read this before you save an outfit with parts you have not unlocked, or one copied from
another player.**

When TEKKEN 8 starts, it checks the customization data it has just read. If any slot holds a
part that is locked, the game says that the save data is damaged and only offers to recreate it,
which erases your outfits. Default parts and parts sold in the shop are not checked, so an
outfit with shop parts you never bought does not trigger this; parts that have to be earned do.

The mod skips that check, so with the mod loaded the game starts as usual and your outfits stay
as they are. The save files themselves are not changed. That means:

- If the game starts **without the mod** while a slot holds such an outfit, the message appears.
  This happens when you remove the mod or the ASI loader, and it can happen after a game update
  until the mod is updated too (`StealCustom.log` then says that the start-up checks are
  unavailable).
- If you see the message, **do not let the game recreate the save data**. Close the game
  (Alt+F4), put the mod back and start it again. The save files are not touched until you
  accept.
- Before you stop using the mod, open **Customization** with the mod loaded and, for every
  outfit the **Locked parts** panel complains about, take those parts off or delete the outfit,
  then save the slot.

The same check also fails when a shared slot and its owner do not agree, which can happen when
you overwrite a shared slot with the mod and never save it in **Customization**. The mod skips
that part of the check too.

## Outfits with locked parts in matches

When the outfit you take into an online match has parts you have not unlocked, other players get
your character's default costume instead. Your own match data is not touched, so you keep seeing
the outfit. Outfits whose parts are all unlocked are sent as they are, unless you ask for the
default costume every time (see below).

This covers every way the costume leaves the game for a match:

- Ranked and quick matches: the matchmaking request sent to the server.
- Player matches and online practice: the session player data sent to the server, and the
  message the host of the session sends to the other players when a match starts. That message
  also tells every player what they wear themselves, so when the host answers with the default
  costume, the mod puts your outfit back in your own match data.

Ghost data and the profile avatar are written by the same game function as the session player
data, so they carry the default costume as well.

Replays of those matches show the default costume as well.

The StealCustom window shows the last outfit that was replaced, and the locked-parts panel tells
you when the slot you are editing will be seen as the default costume. `StealCustom.log` lists
every replacement with the parts that caused it, and every time your outfit was kept after the
host of a session sent it back as the default costume.

### Tournaments without custom outfits

The StealCustom window has a checkbox, **Always send the default costume**, which is off unless
you turn it on. With it, other players get the default costume instead of any custom outfit,
also when you own every part of it, while you keep seeing your outfit. Preset costumes are sent
as they are. The choice is saved in `StealCustom.ini` (`ForceDefault`), so it is still on the
next time you start the game: turn it off again when the tournament is over.

## Files

Everything is stored next to the mod, in `plugins/StealCustom/`:

| Path | Content |
| --- | --- |
| `outfits/*.t8outfit` | Saved outfits. You can copy, rename, back up and share them. |
| `StealCustom.ini` | `ToggleKey` (virtual-key code, default `0x2D` = Insert), `UiScale` (`0` = automatic) and `ForceDefault` (`1` = always send the default costume; set by the checkbox). |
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

Every push to `main` is also built by GitHub Actions (`.github/workflows/build.yml`). The run
uploads `StealCustom.asi` as an artifact and signs a build provenance attestation for it. To
check that a downloaded file was built from this repository:

```bat
gh attestation verify StealCustom.asi --repo verqi0n/Tekken8StealCustom
```

## How it works

- `src/game.cpp` finds two globals with byte signatures: the customization manager, which holds
  10 slots of `0x66E0` bytes for each of the 64 characters, and the battle setup, which holds the
  character id and the customization slot of each player. Captures and writes are plain copies of
  that slot structure. Shared slots live in manager blocks 60-63; the character that owns each
  one is stored in the global save data, which is updated when a shared slot is overwritten.
- `src/render_hook.cpp` hooks `IDXGISwapChain::Present`/`Present1`/`ResizeBuffers` and
  `ID3D12CommandQueue::ExecuteCommandLists` with MinHook to draw the overlay. It draws through
  the command queue whose address is stored inside the game's swap chain, so direct queues that
  belong to other overlay mods are never used. Mouse and keyboard input is read with a detour of
  the game's window class procedure, which keeps working when other mods subclass the window.
- `src/parts.cpp` finds the customization editor (a global that exists only while editing),
  decodes the item ids of the slot being edited and asks the game's own lookup functions for
  each item's record and whether it is unlocked. Names are read from the game's text tables,
  keyed by a CRC32-based hash of the text key.
- `src/outbound.cpp` hooks the places where the player's costume leaves the game. Two of them
  write it as JSON (`costumeType` plus the item lists): the serializer of the matchmaking
  request, and the JSON writer used for session player data, ghost data and the profile avatar.
  That writer also produces JSON the game keeps for its own screens, so the hook only acts
  when one of those three senders calls it.
  The third builds the profile blobs of the message a session host sends when a match starts,
  which hold a raw copy of the costume. In all three a custom outfit (`costumeType` 50) with
  locked parts is replaced by a default costume entry (`costumeType` 0). A fourth hook, on the
  function that applies a received profile blob, puts the outfit back in the local match data
  when the blob describes the local player (same account id) and says "default costume".
  The three session hooks are installed together or not at all. With `ForceDefault`, every
  custom outfit is replaced, locked parts or not.
- `src/unlock.cpp` hooks the two game functions that read the unlock bits of the save data
  ("is it unlocked" and "lock state"). While the editor global is set they answer "unlocked"
  for the player's own table; otherwise they return what the game computed.
- `src/startup_check.cpp` hooks the two checks the game runs on the customization data right
  after reading its save files (locked parts in a slot, and shared slots against their owners)
  and makes them answer "fine". The game's own answer is only written to the log.
- `src/ui.cpp` contains the window. `src/outfit_store.cpp` reads and writes outfit files.
  `src/memory.cpp` has the SEH-protected reads and the signature scanner.

The offsets target the game build from 2026-11-20. If an update moves the structures, the
window shows a warning and `StealCustom.log` reports which signature failed.

## `.t8outfit` format

A 16-byte header (`"T8SC"`, version `1`, character id, data size `0x66E0`, all little-endian
32-bit) followed by the raw customization slot.
