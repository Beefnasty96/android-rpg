# Android RPG

A Morrowind-style first-person RPG for Android, on a custom C++ / Vulkan engine.
The world is built from real elevation and water data for Michigan, USA.
Target devices: AYN Thor and Samsung Galaxy S25 Ultra. Two-player co-op is planned.

## Install on your phone

Every push to `main` builds the app automatically. Open the
[latest release](../../releases/latest) on the phone, tap the `.apk` file and allow
installs from your browser if Android asks. New builds install over the old one.

## Controls

| Action | Gamepad (AYN Thor) | Touch (S25 Ultra) |
|---|---|---|
| Move | Left stick | Drag on the left half of the screen |
| Look | Right stick | Drag on the right half |
| Jump | A | Quick tap on the right half |
| Sprint | L1, L2 or click left stick | Push the touch stick all the way out |
| Fast travel (testing) | R1 or R2 | n/a |

## Current state (step 1: engine core)

- Vulkan renderer: sky, terrain with distance-based detail levels, animated water,
  Morrowind-style distance fog.
- One 28 x 28 km real-world tile around Sleeping Bear Dunes on Lake Michigan
  (`tools/make_tile.py`, data from AWS Terrain Tiles / USGS).
- First-person walking, jumping, swimming, steep-slope blocking.
- Painted ground textures (grass, dry meadow, forest floor, dirt, rock, sand, snow) blended
  by slope, height and shoreline (`engine/textures.cpp`, `engine/shaders/terrain.frag`).
- Forests of pines and broadleaf trees, bushes and rocks, placed from shared biome rules
  (`engine/biome.cpp`, `engine/vegetation.cpp`). Trees sway in the wind, fade in at about
  2 km, and block walking (trunks and big boulders).

## Layout

- `engine/` platform-independent C++ engine (renderer, terrain, game logic, shaders)
- `app/` Android app (NativeActivity, input, swapchain)
- `desktop/` headless screenshot tool for testing the engine on a PC
- `tools/` data pipeline and shader compiler scripts

## Developer notes

- Shaders: edit `engine/shaders/*`, then run `tools/compile_shaders.sh` (needs glslangValidator).
- World data: `python3 tools/build_world.py --work /tmp/w --nhd NHD_H_Michigan_State_GPKG.zip michigan-v1.mwp`
  builds the whole-state pack. The "Build world data" workflow does this on GitHub and publishes
  the `world-v1` release, which the app downloads on first launch.
- Screenshots without a GPU: build `desktop/` with CMake and run
  `rpg_screenshot <michigan-v1.mwp> <out_prefix>` with a Vulkan driver such as lavapipe.
