# Level codes

For `Quick-Vr -Level <code>` / `Start-TestGame -Level <code>` (tools/README.md):
the Astralathe test mod calls `Global.levelScript:loadNewLevel('<code>')` when
the main menu level (STMU) starts, as the game's own scripts do at level exits.
No save and no story state: the level starts as if entered for the first time,
so story-dependent things (powers, enemies, cutscene flags) may differ from a
real save at that point. Tried: CARE (2026-11-28), Raz playable in Reception.

For players, Level select (the overlay's System tab) jumps from a loaded save to one
level per world (game_psy.cpp `kLevels`) with the save's progress, and turns
the autosave off first (docs/findings.md 2026-11-29, "Levels menu").

The codes are the level scripts' names in `native_assets\Scripts\<world>\`
(and the level meshes in `native_assets\levels\`). Area names are given only
where known; the rest are unchecked.

| World | Codes |
|---|---|
| Whispering Rock (ca) | CAGP (GPC & Wilderness), CARE (Reception Area), CABH (Boathouse and Beach), CAKC (Kids' Cabins), CAMA, CAJA, CALI, CASA, CABU |
| Asylum (as) | ASCO, ASGR, ASLB, ASRU, ASUP |
| Basic Braining (bb) | BBA1, BBA2, BBLT |
| Sasha's Shooting Gallery (sa) | SACU |
| Brain Tumbler / Nightmares (ni) | NIBA, NIMP |
| Lungfishopolis (lo) | LOMA, LOCB |
| Lungfish lair (ll) | LLLL |
| Milla's Dance Party (mi) | MIFL, MILL, MIMM |
| Milkman Conspiracy (mm) | MMI1, MMI2, MMDM |
| Gloria's Theater (th) | THCW, THFB, THMS |
| Waterloo World (ww) | WWMA |
| Black Velvetopia (bv) | BVES, BVMA, BVRB, BVWA, BVWC, BVWD, BVWE, BVWT |
| Meat Circus (mc) | MCTC (Tent City), MCBB |
| Main menu (st) | STMU |
