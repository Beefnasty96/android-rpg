# Android RPG

A Morrowind-style first-person RPG for Android, on a custom C++ / Vulkan engine.
The world is an original island continent about the size of Michigan (~250,000 km² of land).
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

## Current state

- Vulkan renderer: sky, terrain with distance-based detail levels, animated water,
  Morrowind-style distance fog.
- The island continent (`tools/island/`), streamed in 7.68 km tiles at 30 m detail: arctic north,
  the Greyspine Mountains down the west, Elderwood forest, the Sunmeadows plains, the Sporehollow
  mushroom forest in a sunken crater, the Murkfen swamp, the Saltwaste desert and the jungles of
  the Verdant Wilds, with lakes, rivers and ocean all around.
- Roads (`tools/island/roads/`, `tools/island/roads.json`): paved Crown roads between the 20
  regional seats, gravel regional roads and mountain passes, dirt tracks to villages, with shallow
  fords at rivers and causeways over flooded ground. Trees are cleared at the 490 spots where the
  capital, seats, towns and villages will be built. You start on the road outside Mossbridge.
- First-person walking, jumping, swimming, steep-slope blocking.
- Painted ground textures (grass, dry meadow, forest floor, dirt, rock, sand, snow, mud, fungal
  moss) chosen per region (`engine/biome.cpp`, `engine/textures.cpp`, `engine/shaders/terrain.frag`).
- 48 tree species: five or six native to each biome (giant fungi in the mushroom forest) plus
  the wayside oak, wanderer pine and dead snags that grow everywhere. Each species grows in
  loose groves and biome borders blend. Meshes are built at startup in three detail levels
  (`engine/prop_meshes.cpp`); which species grow where is in `engine/vegetation.cpp`. Bushes
  and rocks follow the same region rules. Plants sway in the wind,
  fade in at about 2 km, and block walking (trunks, stalks and big boulders).

## Layout

- `engine/` platform-independent C++ engine (renderer, terrain, game logic, shaders)
- `app/` Android app (NativeActivity, input, swapchain)
- `desktop/` headless screenshot tool for testing the engine on a PC
- `tools/` data pipeline and shader compiler scripts

## Developer notes

- Shaders: edit `engine/shaders/*`, then run `tools/compile_shaders.sh` (needs glslangValidator).
- World design: `tools/island/layout.py` sets the continent's shape, mountain ranges and regions;
  `python3 tools/island/continent_map.py tools/island/layout.py OUT_DIR` draws the flat map.
- World data: `python3 tools/island/build_island.py island-v4.mwp` builds the full 30 m pack
  (about 25 minutes on 4 cores; `--tiles x0,z0,x1,z1` builds a few tiles for testing). The
  "Build world data" workflow does this on GitHub and publishes the `island-v4` release, which the
  app downloads on first launch.
- Screenshots without a GPU: build `desktop/` with CMake and run
  `rpg_screenshot <island-v4.mwp> <out_prefix>` with a Vulkan driver such as lavapipe.
