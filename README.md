# Psychonauts VR mod

A VR mod for Psychonauts (2005), Steam and non-Steam copies: stereo rendering with 6DoF head tracking,
first person in Raz's body, hand gestures for his moves and powers, your VR controllers as the game's
pad, and the HUD and menus on a floating screen.

**Version:** 0.4.0 ([what's new](CHANGELOG.md)). Tested with the Steam copy and the itch.io copy. If
something looks wrong, check that the settings overlay's System tab is on *Quality* (the default),
or it may simply be this old game's own original optimisations.

## Features

**Three views**, switched by holding the right stick click:
- **Classic:** the game's chase camera, life size, with a level horizon.
- **God mode:** a tabletop view, Raz a few centimetres tall, seen from a seat above and behind him.
  You can pick him up with your hand (grip while touching him), stand him on your palm, and drop or
  throw him.
- **First person, in Raz's body:** *Hands only* (his gloves at your controllers; the default) or
  *Full body* (you see him below you, his arms reaching for your controllers). He turns to face where
  you look, strafes instead of turning round when you walk, and locks on to (or talks to) what you
  look at.

**In your hands**
- Gestures for Raz's attacks and powers ([below](#gestures)); each can be switched off.
- Raz's gloves at your controllers in classic and god mode too, or an optional translucent hand
  model whose fingers follow your controller (Settings, View: Hands).
- Telekinesis throws aimed with your hand; psi blasts aimed with your head.
- Your power slots on the back of your right hand: look at it like a watch (or keep them on the HUD).

**Screens and menus**
- HUD, menus and loading screens on a floating screen; a 3D lock-on reticle.
- A controller pointer for the game's menus (its Options pages are made for a mouse).
- The world stays visible behind item and tutorial popups and the pause notebook, so you can look
  round while one is open.
- Cutscenes play on a cinema screen, still in 3D (or put the whole game on it, or turn it off).
  Videos and loading screens always play on it.
- The game's own Brightness setting works in the headset.

**Settings overlay** (Insert, or hold the left menu button, or hold both stick clicks)
- Tabs: View, First person, Gestures, God mode, HUD, Controls (with a Quest 3 button guide) and
  System. Fine tuning is hidden until you tick *Show advanced settings* at the top.
- **Level select** (System tab): jump to a world from your loaded save, keeping its progress,
  and add all powers or the global items. **Back up your saves first** (copy the `profiles`
  folder in the game folder). The game stops autosaving until you restart, so your saves change
  only if you save; a save made afterwards keeps the changes for good.

## Gestures

They work in all three views during gameplay (not in menus, cutscenes on the cinema screen, or with
the settings overlay open). Tapping the headset works at any time. Powers work once Raz has learned
them, whether or not they are on a button.

| Do this | Raz |
|---|---|
| Swat a hand inward, across you (right or left) | Melee attack |
| Push both hands forward | Two-hand push |
| Push both hands down, mid double jump | Ground pound |
| Push both hands down, on the ground | Gets on the Levitation ball (again to get off) |
| Raise your right hand above your head, in the air | Floats down |
| Tap the side of your headset with your left hand | Talk / interact (Y) |
| Locked on, hold your right hand at your headset for half a second | Clairvoyance (again to stop) |
| Locked on, hold your left arm out in front of you | Firestarting, while your arm is out |
| Sweep both hands apart, out to your sides | Psi Shield, while your hands stay apart |
| Holding something with telekinesis, move your right hand | Aims the throw: further out = further |
| Fire a psi blast with no target | It goes where you look |

The Gestures tab has Low / Medium / High sensitivity for swats and pushes and reach settings for
fire and telekinesis. The psi blast follows your head wherever horizon lock is on, and always in
god mode.

## Quick start

You need Psychonauts for Windows (from Steam or elsewhere), a Vulkan-capable GPU, and a headset
with a 32-bit OpenXR runtime (Virtual Desktop's is found automatically; for SteamVR, including
Steam Link, set SteamVR as the OpenXR runtime in its settings).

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

The installer's *Skip the logo video when the game starts* box renames the Double Fine logo video so
the game starts straight at the title screen; untick it (or uninstall) to get it back.

## Astralathe (included)

The zip includes [Astralathe](https://gitlab.com/scrunguscrungus/astralathe) 2.1.1 by
scrunguscrungus, unmodified (GPL-3.0-or-later; its licence and source link are in the zip's
`Licences` folder, and its source archive is attached to the release). The VR mod relies on its
engine fixes: without it, videos fill the view instead of playing on the theatre screen, screen
effects such as glow are misplaced, and menus are stretched. Some gestures also need it. The
installer keeps an Astralathe you already have (it only switches on the fixes the mod needs), and
the mod hides Astralathe's console window once the game is up.

## HD texture packs (optional)

Packs are loaded by Astralathe. The one tested is
[Shibanauts HD Mod](https://www.nexusmods.com/psychonauts/mods/21) by ShibaINK (not included: get
it from its page). Download it, run `Install.bat`, and drop the `.7z` (or the folder it extracts
to) on the installer's *HD texture packs* box: it finds the pack inside, puts it in `ModResource`,
replaces an older copy and turns it on in Astralathe's mod list. Tick *Prepare the game for texture
packs* for Astralathe's one-time unpack of the game's files (about 420 MB), which packs need.
Once installed, a pack shows in the box's list: untick it to turn it off (its files stay), tick it
to turn it back on.

*Patch broken HD textures* (on by default) is a temporary fix until the pack is updated: two of
Shibanauts HD Mod's Asylum sky textures were saved without an alpha channel and turn the sky bright
purple (in the flat game too). The installer gives such textures a solid alpha channel; unticking
puts them back exactly as the pack has them.

- A pack this size (about 10 GB unpacked) leaves the 32-bit game little spare memory. If it crashes
  after a while, lower `resolution_scale` or MSAA.
- Some effects are recognised by texture size, which packs change. `texture_pack_compat` (on by
  default; *Texture pack support* on the overlay's System tab, advanced) allows for that; turn it
  off if a pack makes something look wrong.

## Settings worth knowing

| Key | Default | Meaning |
|---|---|---|
| `[vr] resolution_scale` | `1` | Each eye's render size. Lower is faster. |
| `[graphics] msaa` | `2` | `4` is sharper and slower, `0` is off. |
| `[graphics] fast_fades` | `0` | `1` = cheaper fading of distant things. |
| `[vr] cull_fov_degrees` | `99` | How wide the game draws. Raise it if things pop out at the edges. |
| `[vr] lod_distance` | `0` | How far props and characters keep their full shape, times the game's own; `0` = always. |
| `[vr] prop_distance` | `0` | How far plants, lanterns and other small props stay before fading out, times the game's own; `0` = always. |
| `[vr] horizon_lock` | `auto` | Keeps the horizon level; `off`, `auto` or `on`. |
| `[vr] live_popups` | `1` | `1` = the world stays drawn behind popups and the pause notebook; `0` = the game's black backdrop. |
| `[god] pickup` | `1` | God mode: pick Raz up with your hand, drop or throw him; `0` = off. |
| `[camera] chase_radius_scale` | `0.756` | Camera distance behind Raz. |
| `[body] arms` | `1` | First person: `1` Hands only, `2` Full body (`0`: Full body with the game's own arm animation). |
| `[body] raz_height` | `1` | First person: your eyes in Raz's own head, the world scaled to match; `0` = set your own eye height. |
| `[hud] power_slots` | `2` | Power slots on the HUD (`0`), left (`1`) or right hand (`2`). |
| `[theatre] mode` | `1` | `0` off, `1` cutscenes on a screen, `2` always. |
| `[god] raz_height_cm` | `15` | How tall Raz looks in god mode. |

Most settings apply live: edit `psyvr.ini`, then create an empty file named `reload.flag` in the
game folder. The overlay changes the same settings while you play.

## Performance

Psychonauts is heavily CPU-dependent: on an older processor it may not keep up with the headset
whatever the graphics settings. The System tab has *Resolution scale*, *MSAA* and a **Quality** /
**Performance** choice:

- **Quality** (the default) gives the most detailed image: every mesh at its full level of detail
  however far away, sharp textures and lighting in the distance, no detail culling, and props that
  never fade out.
- **Performance** uses the game's own draw distances and culls tiny far things, which makes far
  props pop in. Screen effects (glow, the telekinesis hand) stay on. It only helps an older CPU that
  is holding the frame rate well below the headset's; otherwise don't use it.

Each of the settings behind those two can also be set on its own in `psyvr.ini`. Resolution scale
and MSAA mostly save graphics-card time.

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
- Tuned on one headset (Quest 3) and one set of Touch controllers.
- Less tested: the gestures with other people's arms and habits (use the sensitivity and reach
  settings), god mode (the seat can pass through walls), the theatre's window style, the lock-on
  reticle.

## For developers

Build instructions, how it works, source layout, tests and diagnostics:
[`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md). The reverse-engineering log is
[`docs/findings.md`](docs/findings.md).

## Licence

Apache-2.0 (see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE)). Third-party code keeps its own
licence: see [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md). Psychonauts is a trademark of its
owners; this is an unofficial fan modification and contains no game code or data.
