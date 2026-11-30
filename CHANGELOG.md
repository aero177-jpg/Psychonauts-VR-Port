# Changelog

## 0.2.0

### New
- **First person in Raz's body**, in the right stick click view cycle: *Hands only* (the default) or
  *Full body*, with optional experimental IK arms. Raz turns to face where you look, and his
  fingers and thumb move with yours.
- **Hand gestures** in all three views: swats and a two-hand push for melee, a push down for the
  ground pound or Levitation, a raised hand to float, a tap on the headset to talk, a hand held at
  the headset for clairvoyance, an arm held out for Firestarting. Sensitivity and reach settings,
  and each gesture can be switched off.
- **Telekinesis aimed with your hand**, and psi blasts with no target go where you look.
- **Your gloves in classic and god mode.**
- **Power slots on the back of your hand** (right hand by default).
- **A controller pointer** for the game's menus and the settings overlay.
- **The game's Brightness setting** now works in the headset.
- **Level select:** jump to any world from your loaded save, keeping its progress, and add all
  powers or the global items. Back up your saves first: a save made afterwards keeps the changes
  for good. The game stops autosaving until you restart.
- **Non-Steam copies** are supported if their game code matches; the installer accepts a pasted path.

### Settings overlay
- Rebuilt in tabs (View, First person, Gestures, God mode, HUD, Controls, System), with a
  description bar at the bottom.
- The cinema screen is switched with Off / Cutscenes / Always buttons on the View tab.
- Fine tuning is hidden until *Show advanced settings* is on.

### New defaults
- First person is *Hands only*.
- The in-game HUD is closer and wider (1.23 m, 81°).
- Fast fades are off.

Updating with the installer resets your settings to these unless you untick *Reset VR settings*.
If you keep your `psyvr.ini`, your old values stay and new settings get the new defaults.

### Fixes
- The game's Options pages, made for a mouse, can be reached with the pointer.
- God mode and first person follow Raz's gravity in levels with their own gravity; no more
  sideways views or stick drift there. The sky stays steady in those levels.
- Sasha's Shooting Gallery uses the game's own camera angle; the Milkman Conspiracy is levelled to
  Raz's gravity.
- Loading screens and videos always show on the floating screen; the main menu's loading screen
  and level-load skies have the right shape.
- *Play Psychonauts UNMODDED* no longer leaves the mod's camera changes (wide field of view, no
  camera shake) on.
- Camera shake, resolution scale and MSAA can now be changed in the settings overlay.
- The release zip now includes the licences of all the libraries built into the mod.
- Installer layout fixes.

## 0.1.1

First public release with Astralathe bundled and the installer window.
