#pragma once
// Settings from psyvr.ini, next to the game executable.
//
// release\psyvr.sample.ini describes every key. Keys missing from a player's
// file are added to it, with their defaults, when it is read.

#include <windows.h>
#include <cstdint>

namespace psyvr
{
    // A physical control on the VR controllers, as named in psyvr.ini.
    enum ControlSource
    {
        SrcNone,
        SrcRightPrimary,    // right_a   (A on Touch / Index)
        SrcRightSecondary,  // right_b
        SrcLeftPrimary,     // left_x
        SrcLeftSecondary,   // left_y
        SrcLeftMenu,        // left_menu
        SrcRightMenu,       // right_menu (WMR / Index; Touch reserves it)
        SrcLeftStick,       // left_stick  (click)
        SrcRightStick,      // right_stick (click)
        SrcLeftGrip,        // left_grip
        SrcRightGrip,       // right_grip
        SrcLeftTrigger,     // left_trigger  (as a button)
        SrcRightTrigger,    // right_trigger (as a button)
    };

    // [controls]: which control presses each button of the virtual Xbox
    // pad. The sticks and triggers are always the sticks and triggers.
    struct ControlMap
    {
        bool enabled = true;
        ControlSource a = SrcRightPrimary;
        ControlSource b = SrcRightSecondary;
        ControlSource x = SrcLeftPrimary;
        ControlSource y = SrcLeftSecondary;
        ControlSource start = SrcLeftMenu;
        ControlSource back = SrcRightMenu;
        ControlSource lb = SrcLeftGrip;
        ControlSource rb = SrcRightGrip;
        ControlSource l3 = SrcLeftStick;
        ControlSource r3 = SrcRightStick;
        // Touch has no D-pad or Back: a click of this arms the left stick as
        // the D-pad (dpad_gesture.h), and while armed `start` presses Back.
        ControlSource dpad_modifier = SrcLeftStick;
        float rumble = 1.0f;            // 0 = no vibration
        // The control that presses R3 (the right stick click), as in the
        // Underworld mod (vr_pad.h): held this many seconds it switches the
        // view (classic -> god -> first person -> classic); a quicker tap is
        // a short R3. 0 = no switching.
        float god_toggle_hold = 0.4f;
        // [controls] first_person_in_cycle (live): the first-person look is
        // one of the views the hold switches through.
        bool first_person_in_cycle = true;
        // [controls] sticks_menu (live): both stick clicks together are a
        // second pause button: a quick press pauses the game, held
        // [overlay] vr_open_hold it opens the settings overlay, as the menu
        // button does. For runtimes that keep the menu button (SteamVR over
        // Steam Link). Off: both stick clicks recentre the view instead.
        bool sticks_menu = true;
        // [controls] first_person_body (live): first person in the switch is
        // in Raz's body (his head hidden, the eyes in it, the game's chase
        // camera underneath) instead of the game's own first-person look,
        // which does not draw him. The [body] presets turn it on.
        bool first_person_body = true;
        // [controls] view_transition_seconds (live): seconds the eyes glide
        // from one view to the next (god_frame.cpp). 0 = a cut.
        float view_transition_seconds = 0.3f;
    };

    struct Config
    {
        // [proxy]
        // auto = d3d9_dxvk.dll beside the game if present, else the system
        // d3d9; dxvk; system; or a full path to any d3d9.dll.
        wchar_t backend[MAX_PATH] = L"auto";
        bool logging = true;

        // [window]
        // The game only offers exclusive fullscreen, which a VR compositor
        // and alt-tab both fight. A window is forced instead.
        bool force_windowed = true;
        int window_width = 0;          // 0 = two thirds of the monitor
        int window_height = 0;
        bool window_borderless = false;
        bool release_cursor_unfocused = true;
        // [window] pause_when_unfocused: the game's own pause when its window
        // is not in front. Off by default: the VR runtime's window takes focus.
        bool pause_when_unfocused = false;

        // [graphics]
        // Highest MSAA sample count the game may use (it asks for 8x).
        // 0 or 1 turns multisampling off.
        int msaa = 2;   // 2026-10-21: the game asks for 4x; at a Quest 3's 5376x2304 that costs too much
        // Frame-rate cap applied inside DXVK: 0 = unlocked, N = N fps,
        // -N = N fps with vsync-style pacing as DXVK defines it. DXVK's own
        // profile may cap the rate; this overrides it. Some reports
        // say the game is unstable at very high frame rates, hence a setting.
        int max_frame_rate = 0;
        // [graphics] fast_fades (live): things fading in or out are drawn
        // only where they are, not through two passes over the whole frame
        // each (stereo.cpp, "Fading objects"). Off by default; 0 = the
        // game's own way.
        bool fast_fades = false;
        // [graphics] reduce_underwater_effects (live, default on): the Lair
        // of the Lungfish's underwater warp (stereo.cpp, plan_underwater_warp)
        // laid over at kWarpReducedOpacity with the camera outside the
        // bubble and at kWarpInsideAlpha of its alpha inside it. Off:
        // kWarpOpacity outside, the game's own inside.
        bool reduce_underwater = true;
        // [graphics] texture_pack_compat (live): allow for texture packs that
        // replace the game's textures with larger ones (Shibanauts HD), where
        // the mod recognises a draw by its texture's size. Each such rule says
        // so where it is (search for texture_pack_compat). Off = the game's
        // own sizes only, in case a rule picks up the wrong texture.
        bool texture_pack_compat = true;
        // [graphics] game_brightness (live): the game's own Brightness
        // (Options -> Graphics) in the headset. The game sets it as a gamma
        // ramp (SetGammaRamp), which only ever reached the desktop window;
        // the mod applies it to the eye images instead (brightness.cpp).
        bool game_brightness = true;
        // Present interval: -1 = auto: off while VR runs (the headset paces
        // the frames), the game's own vsync setting when it runs flat;
        // 0 = always off (immediate), 1 = always on (src/proxy/vsync.h).
        int vsync = -1;
        // Video memory DXVK reports to the game, in MB (0 = DXVK's own 4096).
        // The game sizes its texture cache from it, and DXVK keeps a
        // system-memory copy of managed textures inside the 32-bit game's
        // 2 GB address space, so less here means less address space used.
        int video_memory_mb = 0;

        // [vr]
        // Off = the proxy is a plain windowed-mode shim.
        bool vr_enabled = true;
        // A specific runtime manifest for this game only (sets
        // XR_RUNTIME_JSON for the process); empty = the registered runtime.
        wchar_t xr_runtime_json[MAX_PATH] = L"";
        // Each eye's render size as a fraction of what the runtime asks for
        // (Virtual Desktop can ask for 3072x2612 an eye). Lower = faster and
        // less memory; the runtime scales the image up.
        float resolution_scale = 1.0f;
        // Game units per metre (Raz is 125 units tall: 100 = life size).
        float world_scale = 100.0f;    // Psychonauts units look like centimetres (camera target height 110)
        // The vertical field of view the game culls with, in degrees (its
        // own is 45, far narrower than a headset). 0 = leave it alone.
        float cull_fov_degrees = 99.0f;
        // [vr] detail_culling (live): the game's DetailCulling flag (game +
        // 0xA7), held every frame in VR. Off = far small things never fade out.
        bool detail_culling = false;
        // [vr] lod_distance (live): the distances at which meshes switch to
        // their simpler versions (the game's own: 10 to 20 m for many props
        // and characters), times this. 1 = the game's own; 0 = always the
        // full mesh. Patched into the LOD picker (FUN_00437A70).
        float lod_distance = 0.0f;
        // [vr] prop_distance (live): the radius round the game camera within
        // which a level's streamed props (plants, lanterns, crates; 52 m on
        // the lake shore) are loaded, times this; they fade out over its last
        // 15 % and are unloaded past it. 1 = the game's own; 0 = never
        // unloaded. Applied round the streaming update (FUN_004273D0).
        float prop_distance = 0.0f;
        // [vr] full_detail (live): holds the game camera's detail
        // switch off (camera + 0x15C, which cutscene cameras have off): every
        // object's detail level stays 1 (close-up textures and lighting), far
        // critters keep animating (the 2400-unit gate) and the per-object
        // distance / size fade is skipped (not the prop streaming fade).
        bool full_detail = true;
        // [vr] loading_screens (live): the game's loading screens are drawn
        // and presented by a loader thread (docs/findings.md, "Present moves
        // between threads"). 0 = the headset keeps its last frame meanwhile;
        // 1 = they go to the headset too; 2 = auto: 1, except on the OpenXR
        // Simulator, whose window makes the loader thread's submit deadlock.
        int loading_screens = 2;
        // [vr] live_popups (live, on by default since 2026-12-08): under the
        // game's popups (item and tutorial boxes, menus over a paused game)
        // the world keeps being drawn, frozen, instead of the game's flat
        // copy of the last frame (which the mod shows as black): the head
        // still looks round.
        bool live_popups = true;
        // [vr] horizon_lock: the eyes keep the game camera's position and yaw;
        // its pitch and roll are dropped (the head supplies them). In the ini
        // "off", "auto" or "on" (or 0, 1, 2; the old 1 = on reads as auto).
        // Auto = on except in horizon_lock_off_levels; on = everywhere.
        enum HorizonLock { HorizonOff = 0, HorizonAuto = 1, HorizonOn = 2 };
        int horizon_lock = HorizonAuto;
        // [vr] horizon_lock_off_levels (live): levels where horizon lock
        // "auto" is off, by name or the start of one (the game's names: STMU = the start
        // menu, SACU = Sasha's Shooting Gallery, MMI1 / MMI2 / MMDM = the Milkman
        // Conspiracy), separated by spaces or commas. A level also in
        // horizon_lock_gravity_levels keeps the lock.
        wchar_t horizon_lock_off_levels[128] = L"STMU SACU MM";
        // [vr] horizon_lock_gravity_levels (live):
        // levels where "auto" keeps the lock, levelled against Raz's own
        // gravity (his up, eased) instead of world up; the sky stays held
        // (sky_lock) as with the lock off. Wins over horizon_lock_off_levels.
        // The Milkman's roads play well with it; Sasha's cube and the start
        // menu feel better with the lock off. Empty = none.
        wchar_t horizon_lock_gravity_levels[128] = L"MM";
        // [vr] horizon_lock_gravity_hold (live, degrees 0..180): in those
        // levels the lock holds the up Raz had at the last door, load or
        // view reset while his own up stays within this many degrees of it,
        // and takes his up again past it (god_frame.cpp update_gravity).
        // 0 = follow his up all the time (smoothed); 180 = hold until the
        // next door, load or reset.
        float horizon_lock_gravity_hold = 50.0f;
        // [vr] sky_lock (live): where horizon lock is off (levels with their
        // own gravity), the sky keeps its own heading: it turns as the view
        // turns left / right, not with the camera's pitch, roll or gravity
        // (game_psy.cpp, sky_frame).
        bool sky_lock = true;
        // [vr] clairvoyance_raz_scale (live): the size of the flat picture of
        // Raz seen through another character's eyes, scaled about its bottom
        // edge so he still stands on the ground (stereo.cpp,
        // clairvoyance_card). 1 = the game's own size (0.1 .. 1).
        float clairvoyance_raz_scale = 0.5f;
        // [theatre] (live): the game as in the flat game, on a screen in a dark
        // room, in stereo (psy_theatre.h). mode: 0 = off, 1 = cutscenes,
        // 2 = always (horizon lock and god mode then show the game's own camera).
        // Loading screens and videos show on it in every mode (game_psy.cpp).
        int theatre_mode = 1;
        int theatre_style = 0;              // 0 = screen, 1 = window (psy_theatre.h TheatreStyle)
        float theatre_depth = 1.0f;         // the eyes' separation in the game, x this
        float theatre_distance = 1.93f;     // metres
        float theatre_width_degrees = 57.0f;
        float theatre_aspect = 1.333f;      // width / height
        // Keyboard key that recentres the view (desktop testing; the
        // controllers' both-stick-click works too). A virtual-key code,
        // read from a name: F1..F24, A..Z, 0..9 or none.
        int recenter_vk = 0x77;             // F8

        // [camera] (held every frame, game_psy.cpp; also set at level start through
        // the optional PsyVR Astralathe mod)
        float chase_radius_scale = 0.756f;   // the chase camera's distance from Raz, x this
        bool camera_shake = false;         // the game's camera shakes
        // [camera] first_person_stays (live): the first-person look is not
        // left when Raz moves (the jump at 0x4DBDFB, game_psy.cpp).
        bool first_person_stays = true;
        bool zoom_input = true;            // D-pad up/down and the VR right stick zoom live
        // [camera] start_menu_zoom (live): in the start menu (level STMU) the
        // view is moved this many metres forward, nearer the menu's 3D scene.
        float start_menu_zoom = 0.0f;
        // [camera] start_menu_near_limit (live): in the start menu, metres
        // (as seen) no 3D draw comes nearer than: its eyes are moved back
        // until its centre is this far away (the floating layers between
        // the game camera and the brain). 0 = off.
        float start_menu_near_limit = 2.0f;

        // [god] (live): god mode. The world is shown small, Raz a few
        // centimetres tall, seen from a seat above and behind him on a
        // leash. "Table metres" are metres at the shown (small) scale.
        bool god_mode = false;
        float god_raz_height_cm = 15.0f;    // how tall Raz looks
        float god_distance = 0.6f;          // table metres back from the centre
        float god_height = 0.35f;           // table metres up
        float god_leash = 0.35f;            // table metres Raz walks from the centre before it follows; 0 = always on him
        float god_leash_height = 0.1f;      // the same, up and down
        float god_turn_speed = 90.0f;       // degrees/second at full right stick, turning the view round Raz
        bool god_steer_camera = true;       // the game's chase camera is moved onto the seat's line, so it culls from there
        bool god_aim_with_head = true;      // ...and aimed where the head looks (with the head's offset), so it culls for that
        // Pick-up (experimental, 2026-12-08): grip near Raz's head to pick him
        // up (he really moves, gravity off), let go to drop him, let go while
        // moving the hand to throw him (the game flies and lands him).
        bool god_pickup = false;
        float god_pickup_zone = 0.65f;      // metres at Raz's size: the grab column's radius round his body
        float god_throw_scale = 1.0f;       // the throw's speed times this
        float god_ragdoll = 0.41f;          // 0 = his own animation, 1 = limbs fully limp (held and thrown)
        float god_throw_spin = 2.0f;        // a throw's tumble, rad/s per real m/s of the throw across
        bool god_pickup_show_zone = false;  // draw the grab zone as a ring
        // Grab zone gates (debug buttons in the God mode tab): each a world
        // scale (times smaller than life; 0 = not set) and the zone there
        // (metres at Raz's size). Set ones are interpolated by scale (log),
        // held past the ends; none set: god_pickup_zone everywhere.
        // Defaults: the user's gates (2026-12-09).
        float god_zone_gate_scale[3] = { 79.49f, 16.01f, 4.845f };   // small, medium, large
        float god_zone_gate_m[3] = { 0.65f, 0.3f, 0.1f };
        bool god_palm = true;               // he can stand on an upturned open palm
        float god_palm_tip_deg = 35.0f;     // the palm tilted past this (degrees from level) tips him off
        float god_head_wiggle = 3.7f;       // his head's sway with the hand while held (0 = none; ini only)
        float god_palm_lift_cm = 2.5f;      // his feet this far (real cm) above the palm's centre, along its normal

        // [body] (live) first person in Raz's body ([controls] first_person_body).
        // The world is shown body_scale times smaller than life (eyes and head
        // movement scaled up): his eyes are at about 1.07 m, so at 1 the world
        // and his body feel large. Eye height and forward in game units (100 =
        // 1 m at his size) above his feet and in front of his neck. The drawn
        // body turns to the head's heading once it is off by more than the
        // deadzone (catching up with this time constant) and slides under the
        // head when you lean (body_follow_lean), so the head never leaves it;
        // only the drawing moves, not Raz.
        float body_scale = 2.01f;
        float body_eye_height = 176.0f;
        // Your eyes in Raz's own head (kRazEyeHeight up) instead of
        // eye_height, with the world scale and hand size lowered by
        // kRazEyeHeight / eye_height so you feel the same height: what sits at
        // his head (psi blast, eye glow, the levitation ball) is where you are.
        bool body_raz_height = true;
        // Hands only at eye_height: Raz's hidden head raised to your eyes,
        // so the psi blast starts there (its bone positions only).
        bool body_raise_head = true;
        // The invisibility eye glow hidden while the eyes are in Raz's head.
        bool body_hide_eye_glow = true;
        float body_eye_forward = 16.0f;
        float body_turn_deadzone = 10.0f;   // degrees
        float body_turn_seconds = 0.15f;
        bool body_follow_lean = false;      // the body slides under the head as you lean (off: it stays at Raz's place)
        // [body] turn_raz (live): standing still, Raz himself (his facing,
        // which melee and lock-on use) turns with the drawn body, so after
        // the deadzone he faces where you look. Off = only the drawing turns.
        bool body_turn_raz = true;
        // His arms: 0 animated, 1 hands only (each hand at its controller,
        // the arms folded away), 2 the whole arm by IK (body_ik.cpp; the Full
        // body preset's). The [body] defaults are the Hands only preset's.
        int body_arms = 1;
        float body_hand_scale = 1.28f;      // the hands' size, about the wrist (0.4 .. 2)
        bool body_finger_curl = true;       // fingers curl: index with the trigger, the rest with the grip
        float body_thumb_up = 0.5f;         // a thumb off the controller (Touch, Index) straightens this much past rest (0 .. 1)
        // Hands at the controllers in the other views (classic, god mode):
        // 0 none, 1 Raz's gloves (a second draw of his hands), 2 ghost hands
        // (the mod's own translucent hand model, vr_hands.cpp).
        int show_hands = 1;
        float show_hands_scale = 0.48f;     // Raz's gloves' size there, times hand_scale (0.2 .. 1)
        float ghost_hands_opacity = 0.25f;  // ghost hands: how solid (0.05 .. 1)
        bool body_hide_wrists = true;       // hands only: the wrist segment folded into the hand (just the gloves)
        // A swat: the right hand swung inward (toward the left) faster than
        // swat_speed (m/s), within swat_cone degrees of straight inward
        // (level), presses X (melee) for swat_press seconds; not again for
        // swat_cooldown seconds. Gestures work in every view, in gameplay.
        bool swat_melee = true;
        bool swat_left = true;              // the left hand swung inward (toward the right): the combo's left chop
        bool push_melee = true;             // both hands pushed forward faster than push_speed: the combo's push
        bool pound_melee = true;            // both hands pushed down faster than push_speed: X, in the air only (a ground pound)
        // The right hand raised above the head holds the left trigger (the
        // game's LockOn/Float) while Raz is in the air: he floats down.
        bool raise_float = true;
        bool tap_interact = true;           // the left hand tapping the headset presses Y
        float tap_distance = 0.20f;         // m from the head's centre to the palm (grip) that counts as a tap
        bool tap_clairvoyance = true;       // the right hand held at the headset tap_hold_seconds toggles clairvoyance
        float tap_hold_seconds = 0.5f;
        bool fire_outstretch = true;        // the left arm held out, locked on: Firestarting, mounted or not
        bool shield_spread = true;          // both hands swept apart faster than push_speed: Shield, held while they stay apart
        float fire_reach = 0.50f;           // m, level, from the head to the left hand that counts as held out
        // A psi blast with no target goes where the head looks (in the views
        // with a seat: first person in his body, god mode, and under horizon
        // lock, the classic view too), not along Raz's last walking direction.
        bool blast_with_head = true;
        // In first person in his body, the game's target picks (lock-on, the
        // blue glow of who you would talk to) weigh where the head looks,
        // not Raz's body facing (game_psy.cpp, pick_target_detour).
        bool target_with_head = true;
        // Degrees from the view's centre: candidates outside are dropped and
        // those inside count for less the further out they are, when any is
        // inside (0 = no cone: only the head's direction).
        float target_cone = 15.0f;
        // A held lock-on moves to the target looked at (needs target_with_head;
        // game_psy.cpp, lock_follow_frame).
        bool lock_follows_gaze = true;
        bool levitate_push = true;          // both hands pushed down on the ground: Levitation, mounted or not; again: off (a toggle)
        float push_speed = 3.5f;
        bool melee_force_step = true;       // each gesture plays its own combo step (Lua hook, needs Astralathe)
        // A gesture's attack strikes this many ms after the gesture: its
        // wind-up plays faster (Lua hook, needs Astralathe). 0 = the game's
        // own timing (the strike 150-280 ms after the gesture).
        float melee_strike_ms = 80.0f;
        float swat_speed = 4.2f;
        float swat_cone = 50.0f;
        float swat_palm_cone = 60.0f;       // a swat counts with the palm within this many degrees of inward (180 = any)
        float swat_cooldown = 0.5f;
        float swat_press = 0.12f;
        // Telekinesis aimed by hand: while Raz holds an object with it (the
        // game's throw aim), the hand's level offset from the neck places the
        // aim: its direction round Raz, its length the throw's distance, the
        // game's shortest at tk_aim_near metres and its longest at
        // tk_aim_far. The aim glides there over tk_aim_smooth seconds.
        // tk_aim_hand: 0 left, 1 right. Works in every view.
        bool tk_hand_aim = true;
        int tk_aim_hand = 1;
        float tk_aim_near = 0.15f;
        float tk_aim_far = 0.55f;
        float tk_aim_smooth = 0.05f;

        // [hud]
        // The game's 2D (HUD, menus) on a screen floating in front of the
        // head. Off = drawn into each eye as the game laid it out.
        bool hud_enabled = true;
        float hud_distance = 1.23f;         // metres
        float hud_width_degrees = 81.0f;    // how wide it looks (in-game HUD, visible part)
        // The screen that shows menus and loading screens (2D with no 3D
        // scene behind it).
        float hud_menu_distance = 4.64f;         // metres, 0.1..100
        float hud_menu_width_degrees = 67.0f;   // visible part, 2..179
        float hud_menu_aspect = 1.97f;        // 0 = whole screen, or 1..4
        // [hud] aspect: the gameplay HUD's visible part, likewise. Psychonauts
        // lays its 2D out 640x480 (4:3) centred in the wider screen.
        float hud_aspect = 1.65f;
        // Menus and loading screens are placed in the room in front of you
        // when they appear (and at a recentre) and left there; off = fixed
        // to the head.
        bool hud_world_locked = true;
        // [hud] body_locked: the gameplay HUD keeps its place as you turn
        // your head (it stays straight ahead of the room's forward, which a
        // recentre sets) but moves with the head's position. Off = fixed to
        // the head (the aiming reticle then always marks where you look).
        bool hud_body_locked = true;
        // [hud] lock_reticle: while locked on, the game's lock-on reticle is
        // drawn on the target in 3D (both eyes) instead of on the HUD screen.
        // lock_reticle_height: metres above the target's feet (its position).
        bool hud_lock_reticle = true;
        float hud_lock_reticle_height = 0.6f;
        // [hud] lock_reticle_scale: its size against the HUD's (1 = as big
        // as it would look on the HUD screen).
        float hud_lock_reticle_scale = 2.0f;
        // [hud] screen_fades / screen_flashes: the game's full-screen tints
        // (stereo.cpp: fades to black between areas; colour flashes such as
        // the ground pound's). 0 = on the HUD screen, as the game drew them;
        // 1 = over the whole view, in both eyes; 2 = left out.
        int hud_screen_fades = 1;
        int hud_screen_flashes = 2;
        // [hud] power_slots: where the game's power slots (the button slots
        // at the bottom right, with their powers, cool-downs and ammo) are
        // shown: 0 = on the HUD screen, as the game drew them; 1 = on the
        // back of the left hand, 2 = of the right hand (stereo.cpp moves
        // their draws to a texture of their own; hud.cpp puts it there).
        // power_slots_width: the panel's width there, metres.
        // power_slots_glance: shown only while the back of that hand faces
        // you (like a watch); off = always.
        int hud_power_slots = 2;
        float hud_power_slots_width = 0.10f;
        bool hud_power_slots_glance = true;

        // [overlay] The settings overlay (Insert) as a panel in the headset:
        // placed in the room in front of you when it opens (and at a
        // recentre), this far away and this wide, this many degrees left of
        // and above straight ahead. Holding the pause button opens it.
        float overlay_vr_distance = 1.0f;       // metres, 0.3..5
        float overlay_vr_width_degrees = 38.0f; // 10..120
        float overlay_vr_yaw_degrees = 15.0f;   // -90..90, positive = left
        float overlay_vr_pitch_degrees = -10.0f; // -60..60, positive = up
        float overlay_vr_open_hold = 0.6f;      // seconds Start is held, 0 = off, 0..3
        // [overlay] show_advanced (live): the window shows every setting (fine
        // tuning, experiments); off = only the everyday ones. Hidden settings
        // keep their values.
        bool overlay_show_advanced = false;

        // [pointer] (live): a controller points at the game's menus and this
        // settings window (menu_pointer.h): the game's mouse cursor (or this
        // window's) follows where it points, and its trigger clicks.
        bool pointer_enabled = true;
        int pointer_hand = 1;                   // 0 = left, 1 = right

        // [controls]
        ControlMap controls;

        // [debug]
        // [debug] hang_exit_seconds: end the process when a frame has been
        // stuck this long (0 = never). For unattended test runs.
        float debug_hang_exit = 0.0f;
        // [debug] skip_fullscreen_passes (live): leave out the full-screen
        // Sprite.vsh passes (and the scene-copy blends drawn the same way), to
        // measure what they cost and see what they draw.
        bool debug_skip_fullscreen = false;
        // psyvr_logic.dll is swapped for a rebuilt one while the game runs
        // (logic_host.h). Read by the shim every 30 frames.
        bool debug_hot_reload = false;
        // [debug] show_targets (live): markers over the view for the head's
        // target picks (hud.cpp, hud_target_debug).
        bool debug_show_targets = false;
        // A named pipe ("psyvr" in the pipe namespace) takes test commands while
        // the game runs (control.h). Start-up only.
        bool debug_control_pipe = false;
        // Astralathe's console window ("Astralathe Output") stays open
        // instead of being hidden once the game has started. Start-up only.
        bool debug_astralathe_console = false;
        // [debug] autosave: the game's autosave at each level load (it always
        // writes the profile's slot 0). 0 = never, for test runs, which use
        // the player's profile. Start-up only.
        bool debug_autosave = true;
        // [debug] break_body: reproduces a first-person body that fails on
        // a player's machine (eyes in Raz's head, head drawn, arms still).
        // 1 = the entity update hook refused (another mod patched it first),
        // 2 = Raz's skeleton not recognised (a model mod). 0 = off. Start-up only.
        // 3 = the game does not rebuild Raz's bones in his update (as in a
        // player's camp: his bones are put back as they were before it);
        // 4 = the same without our restore of the bones (the old failure).
        int debug_break_body = 0;
    };

    // Raz's eyes above his feet, in game units ([body] raz_height).
    const float kRazEyeHeight = 107.0f;

    const Config& config();

    // psyvr.ini as last read, including the settings that wait for a restart
    // (config() keeps what the game is running with). The overlay shows these.
    const Config& config_saved();

    // The two first-person setups the overlay offers as buttons. A preset is
    // seven [body] keys (world_scale, turn_deadzone, eye_height, hand_scale,
    // follow_lean, arms, raz_height); which one is in use follows from [body] arms
    // (1 = hands only). Each keeps the player's changes: the keys of the one
    // being left go to [body_full] / [body_hands] and come back with it.
    enum BodyPreset { BodyPresetFull = 0, BodyPresetHands = 1 };
    BodyPreset config_body_preset(int body_arms);
    // Switches to a preset (and turns [controls] first_person_body on).
    // Writes psyvr.ini and asks for a live reload.
    void config_select_body_preset(BodyPreset preset);
    // The preset in use back to the mod's values.
    void config_reset_body_preset();

    // The overlay's Quality / Performance buttons: four keys ([vr]
    // lod_distance, prop_distance, full_detail, detail_culling). Quality, the
    // default, shows everything; Performance is the game's own distances and
    // its detail culling. Both also turn fast fades off and the full-screen
    // passes on ([graphics] fast_fades = 0, [debug] skip_fullscreen_passes =
    // 0), which the preset otherwise ignores. Nothing else records the
    // choice: any other mix of the four is Custom. Resolution scale and MSAA are not
    // part of it.
    enum GraphicsPreset { GraphicsQuality = 0, GraphicsPerformance = 1, GraphicsCustom = 2 };
    GraphicsPreset config_graphics_preset(const Config& c);
    // Writes the keys (Custom writes nothing) and asks for a live reload.
    void config_select_graphics_preset(GraphicsPreset preset);

    // Reads psyvr.ini, writing any missing keys back with their defaults so
    // the file documents itself.
    void load_config();

    // Re-reads psyvr.ini and applies only the settings that are safe to
    // change while the game runs (view, HUD, controls, debug); returns true
    // if any changed. Start-up-only ones keep their values.
    bool config_reload_live();

    // The settings overlay's way in: writes one value to psyvr.ini (the file
    // may be ANSI or UTF-16; the profile API copes with both), and asks for
    // config_reload_live() to run at the next frame boundary on the game
    // thread. The Config itself is never written from the overlay.
    void config_save_setting(const wchar_t* section, const wchar_t* key,
                             const wchar_t* value);

    // True once per request; the frame boundary calls it.
    bool config_take_reload_request();

    // After the log is open: writes what load_config noticed (a first-run
    // file, values that were out of range and were clamped).
    void config_flush_warnings();

    // How many keys load_config had to add, for the log.
    unsigned config_defaults_added();
}
