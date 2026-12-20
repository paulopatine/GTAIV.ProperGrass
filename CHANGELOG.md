# Changelog

## 1.3.1 (2026-12-20)

### Fixed
- a possible crash while plants were being drawn: the game could unload a plant's model while the mod was still using it, most likely with little streaming memory left. The mod now reserves the model until the frame is drawn, like the game does for its own objects.

### Updating
Replace `GTAIV.ProperGrass.asi`. The INI did not change.

## 1.3.0 (2026-12-19)

### New
- support for GTA IV 1.0.7.0.
- `FadeMode` option (default 0) - set it to 1 and plants fade in with the game's own dithering at the edge of the radius instead of growing. `FadeWidth` sets the length of the transition.
- the INI can also be named `GTAIV.ProperGrass.ini`, so it sits next to the `.asi`. `ProperGrass.ini` still works.

### Fixed
- without DXVK (Microsoft's Direct3D 9), the mod loaded but could not draw its plants. This also affected the new FusionFix builds.
- plants popping in or staying invisible after loading a save or entering a new area, most visible with Props Restoration and Restored Vegetation.
- some plants and props were wrongly given up as "cannot be instanced". Those that really cannot be instanced go back to the game instead of disappearing.
- plants on slopes sinking into the ground.
- the size in `procedural.dat` is ignored for models flagged as dynamic, like in the game.
- a possible crash when the mod read a collision object that the game had already released.

### Changed
- the source was reorganised and now has unit tests and a test route inside the game. See `TESTING.md` on GitHub.

### Updating
Replace `GTAIV.ProperGrass.asi`. The old INI keeps working; add `FadeMode=1` to it to use the new fade.

Earlier versions: see the [mod page](https://www.nexusmods.com/gta4/mods/1660).
