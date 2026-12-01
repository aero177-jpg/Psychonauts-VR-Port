# Changelog

## 0.2.0

Changes since 0.1.0. (0.1.1 was never released on its own; its changes are here.)

### Install
- **Astralathe 2.1.1 is now included**, and the mod needs it: without its fixes, videos fill your
  view, screen effects sit in the wrong place and menus are stretched. The installer adds it unless
  you have it already.
- The installer has a window: it finds your game and checks the set-up before installing.
- **Non-Steam copies** are supported if their game code matches; the installer accepts a pasted path.

### New
- **First person in Raz's body**, in the right stick click view cycle: *Hands only* (the default) or
  *Full body*, with optional experimental IK arms. Raz turns to face where you look, and his
  fingers and thumb move with yours.
- **Hand gestures** in all three views: swats and a two-hand push for melee, a push down for the
  ground pound or Levitation, a raised hand to float, a tap on the headset to talk, a hand held at
  the headset for clairvoyance, an arm held out for Firestarting, both hands swept apart for the
  Psi Shield. Sensitivity and reach settings, and each gesture can be switched off.
- **Gestures are bonus power slots.** Levitation, Clairvoyance, Firestarting and the Psi Shield
  each have a fixed gesture that works without the power being on a button, so you can have most
  powers ready at once instead of only the three on buttons (once you have them, from the story
  or the *All powers* cheat).
- **Telekinesis aimed with your hand**, and psi blasts with no target go where you look.
- **Hands in classic and god mode:** Raz's gloves at your controllers, or an optional translucent
  hand model whose fingers follow the controller (Gestures tab, *Hands in other views*).
- **Power slots on the back of your hand** (right hand by default).
- **A controller pointer** for the game's menus and the settings overlay.
- **The game's Brightness setting** now works in the headset.
- **Level select:** jump to any world from your loaded save, keeping its progress, and add all
  powers or the global items. Back up your saves first: a save made afterwards keeps the changes
  for good. The game stops autosaving until you restart.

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
