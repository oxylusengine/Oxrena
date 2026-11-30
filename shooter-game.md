# Oxrena: an arena shooter in native C++

Oxrena is a first-person arena shooter written entirely in C++ on top of Oxylus. It is a standalone Oxylus project
laid out like any other game: it pulls the engine from the oxylus xmake-repo instead of living inside the engine
repository. Most meshes, textures and materials are generated in code at startup; weapons, viewmodels, pickups and a
few environment pieces are `.glb` files cooked at build time.

## 1. Engine architecture, as the game uses it

### Build

- Xmake. The root `xmake.lua` adds the oxylus xmake-repo and requires the `oxylus` package (C# off, the game has no
  scripts), and `game/xmake.lua` defines the `Oxrena` binary that links it.
- The game uses the package's rules, the same ones every Oxylus game uses:
  - `@oxylus/install_resources` copies `Assets/` (UI, fonts, models and their `.oxasset` sidecars) next to the exe.
  - `@oxylus/install_shaders` copies the package's prebuilt `engine.oxpack` to `Assets/Shaders`. `Renderer::init`
    loads every pipeline from it. A game that only uses the engine's materials needs no shader code of its own.
  - `@oxylus/cook_assets` runs the package's `rcli` over `Assets/` and writes `Assets/.cooked` plus the
    `assets.oxmanifest` `AssetManager` registers at startup.
- The resource compiler is a build tool only. The game never links or includes it.
- Windows builds use the MSVC ABI only (`msvc` or `clang-cl`). The `vulkan-headers`, `shader-slang`, `vk-bootstrap`
  and `vir` dependencies all come from the oxylus xmake-repo, so the Vulkan SDK is not required. The loader
  (`vulkan-1.dll`) ships with the GPU driver.

### App and modules

- `ox::App` (`Core/App.hpp`) is assembled in `main()` with `with_*` builders. Modules are registered in dependency
  order:
  - `DefaultModules`: AudioEngine, AssetManager, Physics, Input, NetworkManager, Renderer, ImGuiRenderer, RmlUI.
  - `shooter::ShooterGame`.
- A module is any type with `MODULE_NAME`, `init()`, `deinit()` and an optional `update(const Timestep&)`.
  `module_dependencies` makes the registry fail fast if one is missing.
- `App::render_scene(scene, draw_ui)` renders a scene into an App-owned target, runs the ImGui frame through the
  `draw_ui` callback and presents. It does not tick the scene: the game calls `Scene::runtime_update` first.

### Scene / ECS

- `ox::Scene` owns a `flecs::world`, the GPU mirrors of transforms, mesh instances and lights, a `RendererInstance`
  and a Jolt `PhysicsSystem`.
- Observers registered in `Scene::init` keep those mirrors in sync with components:
  - `MeshComponent` + `TransformComponent` attach a mesh instance.
  - `RigidBodyComponent` + a collider create a Jolt body.
  - `CharacterControllerComponent` creates a `JPH::Character`.
- Per-frame systems:
  - `physics_step`, on a fixed 60 Hz accumulator.
  - `character_controller_update` / `character_interpolate`.
  - `camera_update`.
- The camera reads its own `TransformComponent`. Forward is `-Z`, and the projection is reversed-Z.

### Assets

- `AssetManager` maps UUIDs to typed payloads in slot maps and reference-counts them. `create_asset(type)`
  registers an empty entry, and `load_asset(uuid, LoadInfo)` loads it from an in-memory payload:
  - `ModelData`
  - `Material`
  - `TextureData`
- Ref counts are transitive (a model holds its materials, a material its textures). Components hold assets through
  `AssetHandle<T>`, which owns one ref: `AssetHandle<Model>::acquire(uuid)` loads and refs, and the handle gives the
  ref back when the component goes away.
- Procedural meshes go through the engine's `build_mesh` (`Asset/MeshBuilder.hpp`), which turns raw vertices and
  indices into GPU-ready `ModelData` (meshoptimizer remap, quantization, meshlets, LOD chain), the same way the cook
  handles an imported primitive. `Shooter/ProceduralMesh`'s `build_model` wraps it.
- `Texture::create(TextureData)` uploads whatever `vk_format` and mip chain it is given, so uncompressed RGBA8 sRGB
  with a CPU-built mip chain works.

### Physics

- Jolt.
- Static geometry: `RigidBodyComponent{Static}` + `BoxColliderComponent` (half extents).
- Characters: `JPH::Character` capsules on the `MOVING` layer. The entity position is the capsule's foot, and body
  user data holds the flecs entity id.
- There is no engine C++ raycast that returns a hit entity, so the game queries the narrow phase directly. The C#
  `Physics.Raycast` bridge does the same.

### Input and UI

- `Input` exposes:
  - key and mouse state by `ScanCode` / `MouseCode`
  - per-frame mouse offsets
  - relative mouse mode for a captured FPS cursor
- The HUD is drawn with ImGui's foreground draw list inside `render_scene`'s `draw_ui` callback.

## 2. Layout

| File | What it does |
|---|---|
| `xmake.lua` | requires the `oxylus` package, compiler flags, `includes("game")` |
| `Oxrena.oxproj` | the project file the Oxylus editor opens |
| `Assets/` | UI documents and fonts, `.glb` models and their `.oxasset` sidecars; `Maps/` takes an optional `.bsp` |
| `game/xmake.lua` | the `Oxrena` binary and the `@oxylus/*` resource, shader and cook rules |
| `game/src/Main.cpp` | `App` + `DefaultModules` + `ShooterGame` |
| `Shooter/ProceduralMesh` | shape builders that return a `ProceduralMesh` (uvs in world meters / tile size) and `build_model`, which cooks one with the engine's `build_mesh` |
| `Shooter/ProceduralTexture` | 8 tileable RGBA8 patterns (tactical floor grid, concrete, riveted metal plate, military crate, woodland camo, hazard stripes, gun metal, spawn marker) built from periodic value noise, with a linear-space mip chain |
| `Shooter/AssetLibrary` | creates the textures and 11 materials at init, cooks and caches models by shape, and spawns mesh entities with the right asset refs |
| `Shooter/Arena` | the mirrored 40 x 56 m killhouse (99 pieces), spawn points, cover points and an 82-point nav graph linked with raycasts |
| `Shooter/Combat` | narrow-phase raycast that returns the hit entity, health and regen, headshots, character helpers on `JPH::Character` |
| `Shooter/PlayerController` | mouse look, WASD, sprint, jump, head bob |
| `Shooter/Weapon` | fire-state machine (Ready / Firing / Reloading / Empty), spread and bloom, recoil, ADS, viewmodel, muzzle flash, impact pool |
| `Shooter/Bot` | the opponent: Patrol / Engage / Search / Retreat / Dead, pathing over the nav graph, bursts, strafing |
| `Shooter/Hud` | ImGui foreground drawing: crosshair, hit marker, health, ammo, score, kill feed, damage direction, banners |
| `Shooter/ShooterGame` | the module: builds the scene, runs the frame, match rules (first to 10) |

### Frame order (`ShooterGame::update`)

1. Esc toggles mouse capture. While released, the whole match is paused.
2. Player look and movement, then the weapon decides whether a round fires this frame.
3. The bot thinks, moves and may fire.
4. `Scene::runtime_update`: physics at 60 Hz, character interpolation, scene systems.
5. The camera is placed at the player's interpolated eye position, and `Camera::update` runs right away so the frame
   has no lag.
6. Shots are resolved with hitscan rays from the camera or the bot's eye.
7. Viewmodel, HUD effects, regen, respawns.
8. `App::render_scene(scene, draw_hud)`.

## 3. Playing

| Input | Action |
|---|---|
| Mouse | look |
| W A S D | move |
| Shift | sprint (forward only, not while firing or aiming) |
| Space | jump |
| Left mouse | fire (full auto, 600 RPM, 30 + 120 rounds, 28 damage, 1.6x headshots) |
| Right mouse | aim down sights |
| R | reload |
| Esc | release / capture the mouse (pauses) |
| Enter | rematch after a round ends |

First to 10 kills wins. Health regenerates after 4 s without damage. Both sides respawn 3 s after dying.

- **Spawns:** each side has 3 spawn points: its spawn room and the two back corners. A respawn picks the one the enemy
  cannot see, farthest from the enemy. Every spawn gives 2 s of protection, which ends early when that side fires.
- **Ammo:** each kill adds one magazine (+30) to the reserve, capped at 180. The crate at the map center refills the
  reserve to 180, then comes back 20 s later. It isn't used up when the reserve is already full. The bot has unlimited
  reserve.

## 4. Building

```bash
xmake f -p windows -a x64 -m release --toolchain=clang-cl --runtimes=MT -y
xmake b Oxrena
xmake r Oxrena
```

The first configure builds the engine package and its dependencies from source and takes a while. To build against
a local engine checkout, set `OXYLUS_SOURCE_DIR` to its absolute path before configuring.

## 5. Engine issue found while building this (fixed)

Rotated colliders used to come out mirrored in Jolt queries: the body reported the right `GetRotation()`, but ray,
point and shape queries saw the shape rotated the other way. Jolt's CMake build uses `/fp:fast` on MSVC, and MSVC
14.52 folds the `-0.0f` sign masks in `Vec4::FlipSign` to `+0.0f`, so `Quat::Conjugated()` returned its input and
every inverse rotation inside the Jolt library was the forward one. `xmake/packages.lua` now builds Jolt with
`cross_platform_deterministic`, which switches it to `/fp:precise`. `Oxylus/tests/Physics/TestPhysics.cpp` covers it.

## 6. LAN multiplayer (1v1 by IP)

The start menu offers **Play vs Bot**, **Host LAN Game** and **Join LAN Game**. The host screen lists the machine's
IPv4 addresses and the port (27015 by default). The join form remembers the last address and port in
`lan_settings.txt` next to the executable. Esc during a match opens the pause menu (Resume / Leave match / Quit), with
the ping in LAN matches. For testing, `--host [port]` and `--join <address[:port]>` skip the menu.

- **Transport:** the engine's `NetServer` / `NetClient` (ENet, dual-stack, so IPv4 LAN addresses work). `LanSession`
  ticks them every frame. Each game message in `NetProtocol.hpp` is one RPC carrying the struct's bytes, and both sides
  must run the same build (`LAN_PROTOCOL_VERSION`).
- **Opponent:** the bot's slot holds a network puppet in LAN mode. It renders 100 ms behind the newest `StateMsg`
  (30 Hz, unreliable), interpolated, with its physics capsule following so local raycasts hit it.
- **Authority:**
  - Each player moves itself.
  - The shooter detects its own hits and sends `HitMsg`. The victim applies the damage to its own health and announces
    its death with `DiedMsg`, so both sides score from the same events.
  - The host owns item spawners: the client requests a pickup, the host grants it with `ItemTakenMsg`.
  - Jump and speed pads stay local.
- **Firewall:** the first time a machine hosts, Windows asks to allow the game on private networks; allow it.
- **Alt-tab:** two Vulkan windows on one GPU starve the unfocused one to a few frames per second. A player who alt-tabs
  mid-match will stutter for the opponent.

## 7. Movement: Quake 3 strafe jumping

`PlayerController.cpp` ports the movement math of Quake III Arena's `bg_pmove.c` (GPLv2). The algorithm and constants
were reimplemented from scratch, because GPL code can't be pasted into this Apache 2.0 project. The HUD's UPS readout
is 40 units per meter.

| Quake 3 | value | here |
|---|---|---|
| `g_speed` | 320 | `RUN_SPEED` 8 m/s |
| `pm_accelerate` | 10 | `GROUND_ACCELERATION` |
| `pm_airaccelerate` | 1 | `AIR_ACCELERATION` |
| `pm_friction` / `pm_stopspeed` | 6 / 100 | `GROUND_FRICTION` / `STOP_SPEED` 2.5 m/s |
| `JUMP_VELOCITY` | 270 | `JUMP_SPEED` 6.75 m/s |
| `g_gravity` | 800 | `ARENA_GRAVITY` 20 m/s² (jump pads solve against it) |

- **`apply_friction`** (`PM_Friction`): ground only; nothing in the air.
- **`accelerate`** (the q2 style `PM_Accelerate` that Quake 3 ships with): only the velocity projected on the wish
  direction is capped at 320 units, so speed carried off that direction is never clamped.
- **`air_accelerate`** (`PM_AirMove`): the same function with `pm_airaccelerate` 1 and the full 320 wish speed, with no
  30 unit cap as in GoldSrc. Hold W plus A or D and turn the mouse toward the strafe key so the wish direction leads
  the velocity by a small angle: every frame adds speed.
- **`player_physics_update`** (`PM_CheckJump` + `PM_WalkMove` / `PM_AirMove`): a jump needs the button down and the
  `PMF_JUMP_HELD` latch clear, so each hop needs a new press. A press made in the air and held through the landing
  jumps on the landing frame. That frame runs as air movement, so no friction applies and 100% of the speed carries
  over. A mouse wheel down tick counts as holding jump for 100 ms, and only wheel up cycles weapons.

At the ideal angle, speed reaches about 720 UPS by the third hop and keeps growing (about 960 at hop 6, 1320 at
hop 12). A wish direction that turns too little gains nothing. The only limit is a 50 m/s (2000 UPS) safety cap.

## 8. Pickup items: models, animation and emissive pulse

There is no `assets/materials/` folder: every material is generated in `AssetLibrary.cpp`, and pickups are built
from procedural parts in `ItemVisuals.cpp`. Each visual root carries an `ItemAnimationComponent`, which
`ItemAnimationSystem.cpp` drives every frame from one clock.

| Item | Look | Pulse |
|---|---|---|
| Health +25 / +50 / Mega | obsidian heart orb with a `VitalFluid` crimson core in a bone/chitin rib cage, crimson motes. Mega adds bronze outer rings, a 3.4 m crimson light shaft and a beating point light | heartbeat |
| Armor shard / Heavy armor | tilted basalt and obsidian plates with `ArmorVein` seams. Heavy is a stack of 6 plates with an obelisk crown and rings | slow breath |
| Weapons | the first-person weapon model (`build_weapon_model`) at 1.8x, motes in the weapon's colour | none |

Motion: 0.1 m bob at 0.5 Hz (desynced per item), and spin at 25°/s for health, 18°/s for armor, 10°/s for heavy
armor and 30°/s for weapons.

Emissive pulse parameters (top of `ItemAnimationSystem.cpp`). The two shared materials are updated through
`AssetManager::set_material` at most twice per frame, and only while an item using them is visible:

| Constant | Value | Meaning |
|---|---|---|
| `HEARTBEAT_BPM` | 70 | beats per minute |
| `LUB_CENTER` / `LUB_WIDTH` / `LUB_STRENGTH` | 0.05 / 0.04 / 1.0 | first beat, a gaussian within the cycle |
| `DUB_CENTER` / `DUB_WIDTH` / `DUB_STRENGTH` | 0.28 / 0.05 / 0.7 | second beat |
| `HEART_SCALE_AMPLITUDE` | 0.12 | core scale swell at full beat; Mega multiplies it by `STRONG_HEARTBEAT_GAIN` 1.5 |
| `VITAL_COLOR`, `VITAL_EMISSIVE_MIN` .. `MAX` | (1.0, 0.08, 0.06), 2.5 .. 8 | crimson emissive, follows the heartbeat |
| `VEIN_COLOR`, `VEIN_EMISSIVE_MIN` .. `MAX` | (1.0, 0.35, 0.08), 4 .. 9 | amber-red veins |
| `VEIN_BREATH_HZ` | 0.4 | armor breathing rate |
| `LIGHT_REST_FRACTION` | 0.5 | Mega light intensity between beats |

The emissive values sit above the bloom threshold, so the pulse reads as glow. Raising `VITAL_EMISSIVE_MAX` much
past 8 burns the pedestal rings to white.

## 9. LAN Free-for-all (up to 8 players)

- **Setup:** Host -> pick Duel or Free-for-all, max players (2-8), frag limit (default 20) and time limit (default 10
  min, 0 = none). The lobby lists connected players with their pings, and the host presses **Start match**. Players
  can also join a match in progress. Test flags: `--host --ffa --name <n>` and `--join <ip> --name <n>`.
- **Topology:** star through the host, protocol v3. Every player has a `PlayerSlot` (host 0, clients 1-7), and every
  message carries its source/target slot. The host applies each client message for itself and relays it:
  State/Fire/Respawned/Died go to everyone else, and a Hit goes only to its target. The host drops messages whose
  slot doesn't match the sending peer.
- **Scoring:** the victim announces `Died{victim, killer}`. The killer gets +1, the victim +1 death, and a suicide or
  hazard costs -1. The host broadcasts the authoritative scoreboard every 2 s and after each death, checks the frag and
  time limits, and sends `MatchEnd`. Only the host can start the rematch.
- **Spawns:** the first spawn is the slot's own point. Respawns pick the point no enemy can see and that is farthest
  from the nearest enemy.
- **HUD:** your frags, the leader's frags and the time left; hold Tab for the scoreboard (rank, name, frags, deaths,
  ping); name tags over visible players; named kill feed.
- **Duel** is the same code path with 2 players, 10 frags and no timer. Vs Bot is unchanged.
