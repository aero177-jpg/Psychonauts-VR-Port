# Psychonauts VR mod

A VR mod for Psychonauts (2005), Steam and non-Steam copies: stereo rendering with 6DoF head tracking,
your VR controllers as the game's pad, and the HUD and menus on a floating screen.

**Version:** 0.1.1. Tested with the Steam copy and the itch.io copy. If something looks wrong, it
may come from one of the performance options (all can be switched off in the settings overlay), or
simply from this being an old game with its own original optimisations.

## Features

- Head-tracked stereo, with a level horizon and head look
- Three views on the right stick click: classic chase camera, tabletop "god mode", first person
- HUD, menus and loading screens on a floating screen; a 3D lock-on reticle
- Cutscenes on a floating theatre screen (adjustable shape)
- In-game settings overlay (Insert, or hold the left menu button) with a Quest 3 button guide
- A controller pointer for the game's menus and the overlay: point and pull the trigger (the
  game's Options pages are made for a mouse)
- The game's own Brightness setting works in the headset
- Jump to any world from your loaded save, keeping its progress, in the overlay's Levels
  section (with all powers and the global items on request; autosave turns off so no save
  is replaced)

## Quick start

You need Psychonauts for Windows (from Steam or elsewhere), a Vulkan-capable GPU, and a headset
with a 32-bit OpenXR runtime.

1. Download the zip from [Releases](../../releases) (not the source code) and extract all of it.
2. Run `Install.bat`. A window looks for the game. **Non-Steam copy not found?** Paste the path to
   its `Psychonauts.exe` (or its folder) into the window and click *Use this path* (or use
   Browse). It checks your set-up and installs the mod and
   [Astralathe](https://gitlab.com/scrunguscrungus/astralathe), which it needs. `Uninstall.bat`
   removes them again. Updating resets your VR settings unless you untick that box (the old
   `psyvr.ini` is kept as a backup).
3. Connect your headset and start the game as you usually do (or with `Play Psychonauts VR.bat` in the
   game folder).

`READ ME FIRST.txt` in the zip ([copy](release/READ%20ME%20FIRST.txt)) has the controls, settings
and troubleshooting. Settings live in `psyvr.ini` beside the game; the full list with comments is
[`release/psyvr.sample.ini`](release/psyvr.sample.ini).

## Astralathe (included)

The zip includes [Astralathe](https://gitlab.com/scrunguscrungus/astralathe) 2.1.1 by
scrunguscrungus, unmodified (GPL-3.0-or-later; its licence and source link are in the zip's
`Licences` folder, and its source archive is attached to the release). The VR mod relies on its
engine fixes: without it, videos fill the view instead of playing on the theatre screen, screen
effects such as glow are misplaced, and menus are stretched. The installer leaves an Astralathe you
already have alone, and the mod hides Astralathe's console window once the game is up.

## HD texture packs (optional)

Packs such as *Shibanauts HD Mod* are loaded by Astralathe. The pack is not included. Packs need
Astralathe's one-time unpack of the game's files (about 420 MB): tick the box in the installer, or
run it again later and click *Unpack for texture packs*. The pack ships without the `mod.json`
Astralathe needs; the steps are in `READ ME FIRST.txt` under *HD texture packs*.

- A pack this size (about 10 GB unpacked) leaves the 32-bit game little spare memory. If it crashes
  after a while, lower `resolution_scale` or MSAA.
- Some effects are recognised by texture size, which packs change. `texture_pack_compat` (on by
  default, in the overlay's Performance section) allows for that; turn it off if a pack makes
  something look wrong.

## Settings worth knowing

| Key | Default | Meaning |
|---|---|---|
| `[vr] resolution_scale` | `1` | Each eye's render size. Lower is faster. |
| `[graphics] msaa` | `2` | `4` is sharper and slower, `0` is off. |
| `[graphics] fast_fades` | `0` | `1` = cheaper fading of distant things. |
| `[vr] cull_fov_degrees` | `99` | How wide the game draws. Raise it if things pop out at the edges. |
| `[camera] chase_radius_scale` | `0.756` | Camera distance behind Raz. |
| `[theatre] mode` | `1` | `0` off, `1` cutscenes on a screen, `2` always. |
| `[god] raz_height_cm` | `15` | How tall Raz looks in god mode. |

Most settings apply live: edit `psyvr.ini`, then create an empty file named `reload.flag` in the
game folder. The overlay changes the same settings while you play.

## Caveats

- **Non-Steam copies work**: paste the path in the installer if it does not find yours. The mod does
  not need Steam, only the same game code as the Steam build (`Psychonauts.exe` stamp
  `0x568C5772`); the installer and `psyvr.log` check it at eleven places and say what they found.
  The itch.io copy's `Psychonauts.exe` is identical to Steam's (installing, loading and saving were
  tested there in the OpenXR simulator). On a copy whose code differs the installer warns: patches
  that do not match are skipped, so features may be missing or VR may not work.
- **It is a `d3d9.dll`.** ReShade and other d3d9 mods are moved aside on install and put back on
  uninstall.
- **It changes `DisplaySettings.ini`** (the game's resolution is set to the headset's); your copy is
  restored on uninstall. Do not change the resolution while the game runs.
- **Astralathe is required** and installed with the mod (see above).
- Less tested: god mode (the seat can pass through walls), the theatre's window style, the lock-on
  reticle.

## For developers

Build instructions, how it works, source layout, tests and diagnostics:
[`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md). The reverse-engineering log is
[`docs/findings.md`](docs/findings.md).

## Licence

Apache-2.0 (see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE)). Third-party code keeps its own
licence: see [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md). Psychonauts is a trademark of its
owners; this is an unofficial fan modification and contains no game code or data.
