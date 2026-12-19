# Changelog

## 1.3.0 (2026-12-19)

### New
- **GTA IV 1.0.7.0** is supported.
- **`FadeMode`**: set it to 1 and plants fade in with the game's own dithering at the edge of the radius instead of growing. `FadeWidth` sets the length of the transition.
- The INI can also be named `GTAIV.ProperGrass.ini`, so it sits next to the `.asi`. `ProperGrass.ini` still works.

### Fixed
- Without DXVK (Microsoft's Direct3D 9), the mod loaded but could not draw its plants. This also affected the new FusionFix builds.
- Plants popping in or staying invisible after loading a save or entering a new area, most visible with Props Restoration and Restored Vegetation.
- Plants and props wrongly given up as "cannot be instanced". Those that really cannot be instanced go back to the game instead of disappearing.
- Plants on slopes sinking into the ground.
- The size in `procedural.dat` is ignored for models flagged as dynamic, like in the game.
- A possible crash when the mod read a collision object that the game had already released.

### For developers
- The source was reorganised, and there are now unit tests, a test route inside the game with screenshots, and scripts that run it in Windows Sandbox. See `TESTING.md`.

### Updating
Replace `GTAIV.ProperGrass.asi`. The old INI keeps working; add `FadeMode=1` to it to use the new fade.

Earlier versions: see the [mod page](https://www.nexusmods.com/gta4/mods/1660).
