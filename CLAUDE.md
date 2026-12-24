# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

make sure to follow the instructions from @AGENTS.md

NEVER report a task as complete or claim a build is successful without first running the project's build script (./run-bodyslide.sh) and confirming it passes. ALWAYS include the build output in your verification step.

NEVER reference or hard-code any local file path. Neither in the code nor in any comment. NEVER share any information about the local development machine, installed mods or any other installed software or configuration.

## Build & run

* `./run-bodyslide.sh` — canonical build: configures CMake into `Release/` (`-DCMAKE_BUILD_TYPE=Release`), builds all targets, copies `res/` and the `OutfitStudio` binary into the BodySlide data dir, then launches `Release/BodySlide`. The data dir is `WX_BODYSLIDE_DATA_DIR`, set in `local.env` (ignored by git, read by both scripts; also the place for other settings of this machine) or in the environment; without it the scripts stop before building.
* `./run-llview.sh` — same build, then launches the standalone `Release/LeveledListViewer`.
* Both scripts end by starting the GUI in the foreground and don't return until its window is closed, so run them in the background and judge the build by the CMake/make output. With `set -eu`, a failed build exits before the launch.
* Build only (no launch): `cmake --build Release -j` (or `make -C Release <target>` for one of `BodySlide`, `OutfitStudio`, `LeveledListViewer`).
* Don't use the `build/` or `build-mingw/` folders for verification; use `Release/`.
* Unit tests exist only for the Leveled List Viewer's Placement Plan code: the doctest target `LeveledListViewerTests` (`tests/`, CMake only). Run them with `cmake --build Release --target LeveledListViewerTests && ctest --test-dir Release`. Everything else is verified by building and running the app, then checking the log file (see AGENTS.md → Logging; the install location is in `skyrim-paths.md`). `lib/nlohmann` (JSON) and `lib/doctest` are vendored single-header libraries.
* Dependencies (see `Readme-linux.txt`): wxWidgets ≥ 3.1.3, GLEW, OpenGL, FBX SDK (OutfitStudio only, at `../fbxsdk` relative to the repo). Bullet is built from `lib/bullet3` with FSMP's patch (`src/fsmp/fsmp.cmake`, needs CMake ≥ 3.25), not taken from the system. Optional: CBPC's source archive (Nexus mod 21224) unpacked into `lib/CBPC` (ignored by git, its license doesn't allow uploading it); without it the previewer is built without CBPC. Only `lib/nifly` is registered in `.gitmodules`: `lib/bullet3` and `lib/hdtSMP64` are gitlinks without an entry, so `git submodule` commands fail on them ("no submodule mapping found"). Check them out by hand at the recorded commits; `src/components/agents.md` says which Bullet version FSMP needs. At runtime the executables need `res/` (XRC layouts, icons) next to them or reachable via `WX_BODYSLIDE_DATA_DIR` / `WX_OUTFITSTUDIO_DATA_DIR`.

## Architecture

Three executables are built from one shared source set (`commonsources` in `CMakeLists.txt`): nifly (NIF I/O, git submodule in `lib/nifly`), FSEngine (BSA/BA2), the slider/morph data model, the OpenGL renderer and ESP read/write.

* **BodySlide** (`src/program/BodySlideApp.*`) — builds outfit/body meshes from slider presets. It also hosts the Leveled List Previewer (`ShowLeveledListPreviewer()`) and the `PreviewWindow`.
* **OutfitStudio** (`src/program/OutfitStudio.*`, `OutfitProject.*`) — mesh/slider editor. The **Modularizer** (`OnModularizeShapes`) lives here; spec in `docs/modularizer.md`.
* **LeveledListViewer** (`src/program/LeveledListApp.*`) — a standalone wrapper around the same `LeveledListPreviewer` that BodySlide uses. Changes to `LeveledListPreviewer.cpp` / `LeveledListData.cpp` affect both binaries. Spec and invariants in `docs/leveled-list-viewer.md`.

Fork-specific subsystems (not in upstream BodySlide):

* `src/components/LeveledListData.*` — plugin/record layer on top of `src/files/ESPReader.*`. It loads the active load order (`Plugins.txt`, `LoadLoadOrder()`; `LoadESP()` puts a generated ESP on top), caches RACE/ARMO/ARMA/TXST/OTFT/LVLI/NPC_ records, builds the NPC list from them, remaps FormIDs across master spaces and resolves NPC default outfits and skin chains.
* `src/components/PlacementPlan.*` + `src/components/PlanOutfit.*` + `src/components/PlanOrder.*`: MoLLi's Placement Plan (JSON, `lib/nlohmann`), its Outfits as the previewer shows them, and the order of its plugins. They are free of wx, so the test target covers them; the Outfits box shows the plan while one is loaded. Rules in `docs/leveled-list-viewer.md` → Placement Plan.
* `src/files/ESPEditor.*` + `src/components/LeveledListEdit.cpp` + `src/program/NpcSkinDialog.*` — plugin editing in the viewer: everything goes into one output mod (a folder laid out like Data, installed by the user's mod manager, read as a layer on top of Data): an NPC's body textures as a new skin with the NPC's override in the output plugin, its head textures as a FaceGen NIF copy. `esp::PluginEditor` writes untouched groups and records back byte for byte; `esp::VisitFormIds()` knows the FormID fields of TXST/ARMA/ARMO/OTFT/NPC_ for remapping copied records and renumbering a plugin that gets masters. Rules in `docs/leveled-list-viewer.md` → Editing plugins.
* `src/program/LeveledListPreviewer.*` — the wx UI with the NPCs / Outfits / Wigs selection boxes. It renders NPC head (FaceGen NIF + preset morphs from `.tri`), race body parts, skin textures and outfit pieces through `GLSurface`.
* `src/fsmp/` — FSMP (`lib/hdtSMP64`, compiled unmodified, static library `fsmp` built as C++23) with the patched Bullet (`fsmp_bullet`), stand-in game headers and `FsmpScene`, the engine emulation around FSMP. Read `src/components/agents.md` before touching it (it also describes how FSMP updates are kept cheap). `FsmpScene.h` is the only header the rest of the code includes; it is free of FSMP and Bullet.
* `src/cbpc/` — CBPC (from `lib/CBPC`, compiled from configure-time copies with Visual C++ syntax rewritten, `src/cbpc/cbpc.cmake`) with stand-in SKSE headers (`include/CbpcGame.h`) and `CbpcScene`, the engine emulation around CBPC. `CbpcScene.h` is the only header the rest of the code includes; it is free of CBPC and the stand-ins. Read `src/components/agents.md` before touching it.
* `src/components/GameSky.*` + `src/components/CommunityShaders.*` + `src/render/GameLighting.*` + `src/render/ContactShadows.*` — the previewer's lighting as in game outdoors: the sun (direction from Community Shaders' Sky Sync, colors from the weather record) with its shadow map and Community Shaders' screen-space contact shadows (GLSL port of its compute shader, `lib/bend_sss` unmodified), the weather's directional ambient light, hooked into `GLSurface` through `preRenderMeshes` / `setupMeshShader`, drawn by the previewer's own shader `res/shaders/game_lighting.*`. Rules in `docs/leveled-list-viewer.md` → Lighting and shadows.
* `src/components/ActorAnimation.*` + `src/files/HkxFile.*` — the previewer's actor in motion: Havok packfile reader (skeleton, spline-compressed clips, behavior project / character strings), CBPC's frame update, the chosen animation (default: the idle) posing the FSMP scene's skeleton, FSMP physics and CPU skinning of the displayed meshes. Rules in `docs/leveled-list-viewer.md` → Animation, SMP and CBPC physics.

Other layers: `src/render/` (GL surface, shaders, materials), `src/files/` (TRI, OBJ, FBX, DDS, material, ESP formats), `src/utils/` (logging via `Log.*`, config, platform helpers), `src/ui/` (custom wx widgets), `res/xrc/` (dialog layouts loaded at runtime, not compiled in).

## Conventions & gotchas

* Code style is in `.clang-format` (tabs, `{` on the same line). `CONTRIBUTING.md` asks for spaces, but `.clang-format` and all the code, upstream and fork, use tabs; follow the code. When touching upstream files, match the local style exactly and keep diffs minimal (see AGENTS.md).
* The language level is C++17 (`CMAKE_CXX_STANDARD` and every `.vcxproj`). Only the `fsmp` target (FSMP's sources plus `src/fsmp/*.cpp`) is compiled as C++23. `FsmpScene.h` is included by C++17 code, so it must stay C++17.
* Errors go to the log through wx logging (`wxLogError` / `wxLogWarning` / `wxLogMessage`), which `src/utils/Log.*` sends to the log files named in AGENTS.md. The status bar alone isn't enough.
* New source files must be added to the right source list in `CMakeLists.txt`. The Windows `.vcxproj`/`.filters` files are maintained separately: `LeveledListViewer.vcxproj` contains the fork's components but `BodySlide.vcxproj` currently does not, so Windows builds of BodySlide need those files added. Neither project builds FSMP and its patched Bullet (`src/fsmp/fsmp.cmake`) or CBPC (`src/cbpc/cbpc.cmake`); use CMake for that.
* Game file lookups must be case-insensitive. Linux filesystems are case-sensitive, but game data and plugins assume Windows semantics.
* A PostToolUse hook (`.claude/hooks/check-local-refs.sh`) rejects edits that add absolute local paths or non-vanilla plugin names to source/doc files.
* Each module's behavioral rules live in `docs/*.md`. When the user asks for a new feature or a strategy change, update the matching doc.

## Agent skills

### Issue tracker

GitHub Issues on the fork `orgi/BodySlide-and-Outfit-Studio` via `gh`, never upstream. Issues are public. See `docs/agents/issue-tracker.md`.

### Triage labels

The five default label names: `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`. See `docs/agents/triage-labels.md`.

### Domain docs

Single-context. The glossary is shared: `GLOSSARY.md` in the `orgi/modular-leveled-lists` repo. ADRs go in `docs/adr/`, created when first needed. See `docs/agents/domain.md`.
