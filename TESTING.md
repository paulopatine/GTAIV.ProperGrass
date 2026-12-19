# Testing

## Automated tests

- **Unit tests** (no game needed): `tests/run.sh` builds `build/unit_tests.exe` and runs it (natively on Windows/MSYS2,
  through Wine on Linux). It covers the pattern parser, random placement, edge keys, triangle heights, the view cone,
  EdgeMargin/EdgeSoft, slope alignment, the vertex shader patcher, procedural.dat parsing, the INI limits, and checks that
  `release/ProperGrass.ini` holds exactly the defaults of the code. CI runs it on every push (`test` job).
- **Version detection**: `tests/run.sh "<path>\GTAIV.exe" ...` (or `build\unit_tests.exe "<path>\GTAIV.exe" ...`) also
  runs the plugin's version detection on each executable; for 1.2.0.59 the byte patterns must resolve to the address table.
- **In-game smoke test** (Windows): `tests\smoke-test.ps1` installs a build in each game folder, starts the game and
  passes when the version is detected, the hooks are installed, `[perf]` lines show instanced plants and the game keeps
  running for a minute with no exception inside the mod. The original `.asi` and INI are put back afterwards
  (`-KeepBuild` leaves the build installed). Turn on Skip Menu (FusionFix or ZolikaPatch) so the game loads a save by itself.

      powershell -ExecutionPolicy Bypass -File tests\smoke-test.ps1 -Asi build\GTAIV.ProperGrass.asi -GameDir "<game folder>;<another>"

- **Route with screenshots**: add `-Route tests\route.txt`. The test runs with `release/ProperGrass.ini`, not with the settings of
  the install, so the results can be compared. The mod (INI `TestRoute`/`TestRun`, set by the script) takes the
  player to every point of the route at noon, clear weather, no traffic, waits `TestSettle` seconds and for the plant models to load, and saves five views
  (four directions and one looking down) as half-size BMPs. The script compares them with `tests\shots\<install>\baseline`:
  a view fails when the image differs by more than `-MaxDiff` percent (a `.diff.png` shows where) or the number of plants by
  more than `-MaxInstDiff` percent. The first run, or any run with `-UpdateBaseline`, is stored as the baseline: look at those
  screenshots before trusting them. To record new points: `TestRoute=ProperGrass.route.txt` and `TestRecordKey=0x79` (F10)
  in the INI, stand at the spot and press the key.
- The script starts a Steam install through Steam, and starts the game again when it crashes before the mod is loaded (the
  Complete Edition does that now and then). If the route stops moving for 45 seconds it closes the game and reports where.
  List the Complete Edition last: with the route on, 1.0.8.0 crashed at start-up whenever it ran right after it (cause unknown;
  not seen without the route).

## Release checklist

- [ ] Unit tests and the smoke test pass on every supported version
- [ ] Fresh start, new save, walk through Firefly Island, Meadows Park, Middle Park, airport highway
- [ ] Without DXVK (native D3D9)
- [ ] Without the DLSS-IV plugin
- [ ] Alt-tab, resolution change and windowed/fullscreen switch in game
- [ ] Episodes (TLAD / TBoGT): mod works or disables itself without crashing
- [ ] 30-60 minute session: missions, cutscenes, interiors, loading a save
- [ ] Look down, look at water, turn the camera quickly: no missing or translucent grass
- [ ] `ProperGrass.log` has no errors

## Without taking over the PC

- **Windows Sandbox** (`tests\sandbox-test.ps1 [-Route] [-UpdateBaseline]`): runs the smoke test or the route inside a
  Windows Sandbox. The installs are mapped read-only and mirrored inside (links to the big folders, copies of the game
  folder's files, `plugins\` and small folders), so nothing is copied on the host and the host install is never changed.
  DXVK and DLSS-IV stay out (Vulkan does not reach a Sandbox): the game runs on Microsoft's Direct3D 9 on the shared GPU.
  The Complete Edition is left out (it needs Steam). `tests\sandbox-local.cpp` is built and put in the mirrors only: the game
  refuses to start in the Sandbox's remote session. `-Overlay <folder in the repository>` tests another FusionFix build.
  Results: `build\sandbox\result.txt`, `inside.log`; screenshots:
  `tests\shots\sandbox`. Runtimes (DirectX June 2010, Visual C++) are downloaded once to `build\sandbox-cache`.
- **Nightly** (`tests\nightly.ps1`): build, unit tests, the route on the Complete Edition, then the Sandbox
  route of the other installs. Report in `build\nightly\`. Scheduled by `tests\setup-test-machine.cmd` (run once: turns on Windows
  Sandbox, needs administrator rights and a restart, and registers the task at 04:00, only when the PC is idle).
