# Changelog

## 0.3.1

Changes since 0.3.0.

### First person
- **Melee swings follow Raz when you turn.** After turning round (with your body or the right
  stick), repeated swats and X presses kept going the way the first swing went. Every swing now
  goes where Raz faces, which turns with your head.

## 0.3.0

Changes since 0.2.0.

### First person
- **Lock-on and talking follow your eyes.** In Raz's body, what you lock on to, and who glows blue
  to talk to, is what you look at, not what his body faces. Holding lock-on and looking at another
  target moves the lock there (*Lock on follows gaze*, advanced).
- **Walking no longer spins Raz round.** He strafes and steps back as if lock-on were held, so he
  keeps facing where you look.
- **Melee swings go where your hands went:** a swat or push picks the target in the swing's
  direction and turns Raz to it.
- **Psi blasts start at your eyes**, not beside them.
- **Raz's height is on by default** (both presets): your eyes are in Raz's own head and the world
  is scaled to match, so you feel as tall as before but blasts and eye effects line up.
- **Full body has IK arms by default** (his arms reach for your controllers); no longer
  experimental. Untick *IK arms* for the game's own arm animation.
- The glow at Raz's eyes while he is invisible is hidden in this view (it sat in your face).

### Graphics
- **Quality / Performance** on the System tab. *Quality* (the default) gives the most detailed
  image: every mesh at its full level of detail however far away, sharp textures and lighting in
  the distance, no detail culling, and plants, lanterns and other small props that never fade out.
  *Performance* goes back to the game's own draw distances, culls and fades far things and skips
  the full-screen effects (no glow or telekinesis hand). It only helps an older CPU that cannot
  keep the headset's frame rate; otherwise keep *Quality*.
- **Videos play at the headset's frame rate** instead of dropping it to the video's 30 fps.
- **Vsync is off while VR runs**, so the monitor's refresh rate no longer holds the game back
  (`[graphics] vsync = -1` now means this; the game's own VSync setting still applies without VR).
- **No more flicker where things meet the ground** (rocks in sand, shore waves), mostly seen in
  first person.
- **Clairvoyance:** the picture of Raz you see through other eyes is half the size (it looked huge
  in the headset; `[vr] clairvoyance_raz_scale`).
- Applying the game's own graphics settings no longer leaves the HUD and menus stretched until a
  restart.

### Controls and gestures
- **SteamVR works**, including over Steam Link: set SteamVR as the OpenXR runtime.
- **Both stick clicks are a second pause button**; hold them for the settings overlay. This is for
  SteamVR over Steam Link, which keeps the left menu button for itself. Turn off *Both sticks:
  pause and settings* (Controls tab) and they recentre the view as before.
- **Swats and pushes are less touchy:** they no longer fire before the swing reaches the set speed,
  and the sensitivity steps are higher (swat Low / Medium / High 5.5 / 4.2 / 3.2 m/s, default
  Medium). Gesture speeds are steady on runtimes with uneven frames.
- In first person, Raz's hands no longer lag or jitter behind the view while he moves.

### Installer
- **HD texture packs:** drop the pack's `.7z` or folder on the installer's *HD texture packs* box
  and it puts it in place and turns it on (no `mod.json` needed). Installed packs are listed and
  can be switched off and on.
- **Skip the logo video when the game starts:** a new tick box; untick it or uninstall to get the
  video back.

### Settings overlay
- First person tab: *Raz's height* at the top; while it is on, the eye height shows Raz's own and
  the world scale shows the one in use. The two world scales say which view they are for.
- The Gestures tab is grouped: Attacks, Movement, Talk and powers, Aiming.
- Moved under advanced settings: *Horizon lock sky*, *Camera shake*, *First person in view
  switch*, *Raz turns with your head*.
- The controller guide calls the left trigger *Lock on*.

Updating with the installer resets your settings to the new defaults unless you untick *Reset VR
settings*.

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
