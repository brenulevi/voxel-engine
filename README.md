# Voxel Engine

A C++20 / OpenGL 4.6 voxel engine aimed at Teardown-style destructible worlds with realistic physics.

## Layout

```
engine/    Static library (Voxel::Engine). Knows nothing about any game: it provides capabilities
           (rendering, physics, destruction, terrain storage/streaming, cloud rendering), and
           the game decides what to make with them.
  include/voxel/core     Application, Window, Input, Log
  include/voxel/render   Shader, Camera, GL debug output, VoxelRenderer (raymarching)
  include/voxel/world    VoxelObject (voxel grid + palette + transform), Palette, Material, Scene,
                         TerrainMap / Terrain / TerrainStyle (heightfield storage, streaming, LOD)
  include/voxel/physics  PhysicsWorld (Jolt wrapper, voxel collision shapes)
  include/voxel/net      UDP sockets, byte serialization, NetSession (multiplayer sessions, replication)
  include/voxel/io       MagicaVoxel .vox load/save
  include/voxel/debug    ImGui layer (base for the in-game dev editor)
  assets/shaders         Engine shaders (voxel raymarcher, shadows, sky, ground; supports #include)
  vendor/glad            Generated GL 4.6 core loader
sandbox/   The game side (for now a test game). Owns its own assets/.
  src/vehicles  Airplane (flight model on a voxel body), the trainer model, nav lights
  src/world     NaturalTerrain (noise generator, look, runways), runway lights, weather presets
  src/net       Multiplayer (players' airplanes and blasts over NetSession)
  src/          MouseAimPilot, FighterHud, SandboxApp (the app)
           Gameplay code is the `game` library (namespace `game`), shared by the app and tools.
game/      (later) The actual game, linking Voxel::Engine the same way.
cmake/     Dependency setup (GLFW, GLM, Dear ImGui, Jolt Physics via FetchContent).
```

## Building

Needs CMake 3.24+, a C++20 compiler and a GPU/driver with OpenGL 4.6.

On Linux, GLFW needs the X11 and Wayland headers. On Debian/Ubuntu:

```
sudo apt install build-essential cmake git libx11-dev libxrandr-dev libxinerama-dev \
  libxcursor-dev libxi-dev libgl-dev libwayland-dev libxkbcommon-dev wayland-protocols libssl-dev
```

`libssl-dev` (OpenSSL's libcrypto) encrypts multiplayer traffic. On Windows, install OpenSSL (for example
`vcpkg install openssl`) and point CMake at it with `OPENSSL_ROOT_DIR` if it isn't found.

Then:

```
cmake --preset debug
cmake --build --preset debug -j
./build/debug/sandbox/sandbox
```

Use `release` instead of `debug` for an optimized build. Debug builds enable OpenGL debug output.

## Sandbox controls

The player is an airplane: it starts on a runway next to the start area (leveled and painted into
the terrain map when the map is ready), with a chase camera.

- Mouse aim (default, like War Thunder): move the mouse to put the circle where you want to go; the
  airplane banks, pulls and levels off to fly there (the cross is where its nose points, red when
  stalled). Hold C to look around without moving the aim. Scroll zooms the camera
- Shift/Ctrl throttle up/down, B or Space brakes, F flaps (up, half, full)
- W/S (or Up/Down) pitch, A/D (or Left/Right) roll, Q/E rudder: override the mouse on that axis
- M switches to direct keyboard flying with a chase camera that banks with the airplane
- H puts the airplane back on the runway, G spawns it in the air ahead of the camera
- V switches to the free fly camera (a debug mode; the controls below apply there) and back

Free fly camera:

- Mouse looks around all the time (cursor hidden). Tab frees the cursor to use the panels; then hold right mouse to look. Tab again goes back
- WASD move, Q/E down/up, Shift faster, scroll (while looking) changes speed
- Left click sets off a blast where you point (at the crosshair while looking around)
- F throws a crate, P pauses physics
- R rebuilds the scene
- Terrain editing: pick a brush in the panel's "Terrain map" section, then hold left mouse on the ground
- N toggles night, L places a point light where you point (color, intensity and range in the panel)
- F1 toggles the debug panel, F5 hot-reloads shaders, F11 toggles fullscreen, Esc quits

## Airplanes

`game::Airplane` (sandbox/src/vehicles/Airplane.h) flies a dynamic voxel object. Every fixed
step it applies forces to the Jolt body; Jolt integrates them, and collisions are the voxels' own.

- **Lifting surfaces.** Each wing panel, the stabilizer and the fin is one blade element at its
  aerodynamic center: angle of attack from the local airflow (including rotation), lift from a
  finite-wing lift slope, induced drag from the aspect ratio, and past about 15 degrees a blend into
  flat-plate lift and drag (the stall). Controls shift a surface's angle of attack (ailerons,
  elevator, rudder, flaps; flaps also raise the stall limit and add drag). Because every force acts
  at its surface's position, stability comes from the layout: the tail behind the center of mass,
  wing dihedral, the fin. The tail sees part of the wing's angle taken away (downwash) and the
  propeller slipstream.
- **Engine.** Constant power through the propeller (thrust = efficiency x power / speed), capped by
  static thrust; air density falls with altitude.
- **Gear.** Raycast wheels (springs and dampers) with tire friction: rolling along, gripping across,
  brakes on the mains, nose wheel steered by the rudder.
- **Mass.** The voxels give the mass distribution (engine metal in the nose, light wings); the total
  is scaled to the airplane's real mass.
- **Damage.** Each surface and the engine know their voxels. Blasts that remove them take away
  lift or thrust in proportion, so a plane missing a wing rolls over and falls. Hard impacts blast
  the airplane and what it hit.

- **Mouse aim** (`game::MouseAimPilot`, sandbox/src/MouseAimPilot.h) sets the controls each fixed step
  like a pilot would: it rolls first, then pulls only once the bank is about right; in turns it banks
  in proportion to the heading error and pulls just enough to hold the nose at the aim's height (so
  a level aim gives a level turn); the rudder keeps the turn coordinated (cancels sideslip), and it
  never pulls past an angle of attack a bit under the stall. Held keys override it per axis.

`buildTrainerAirplane()` makes a 1000 kg, 300 hp low-wing sport trainer (8 m long, 10 m span). It
places the wing from the voxels' actual center of mass for a 12% static margin and sets the
stabilizer incidence that trims it hands-off near 50 m/s. It takes off after about 10 s, climbs
about 10 m/s (cloud base at 900 m in about 80 s) and turns 90 degrees in about 4 s with mouse aim.

`build/<preset>/sandbox/flighttest [trim|takeoff|stall|roll|damage|aim|turn|climb]` runs the flight model
without a window and prints the flight, for tuning (`aim`, `turn` and `climb` fly with the mouse-aim pilot).

## Engine loop

`Application::run()` uses a fixed timestep (60 Hz by default) for `onFixedUpdate`, where physics and
gameplay go, then calls `onUpdate` once per frame and `onRender(alpha)`, where `alpha` interpolates
between the last two fixed steps. The red bouncing cube in the sandbox shows this working.

## Voxel objects

Everything in the world is a `VoxelObject`: a dense grid of 8-bit palette indices (0 = empty) with a
position, rotation and voxel size (10 cm by default). Each object is uploaded to an R8UI 3D texture
and drawn by rasterizing its bounding box and stepping a ray through the grid in the fragment shader
(`engine/assets/shaders/voxel.frag`). Edits only re-upload the changed region.

Drop MagicaVoxel `.vox` files in `sandbox/assets/models/` and the sandbox loads them on start.
Multi-model files keep their scene-graph translations; model rotations aren't supported yet.

## Physics and destruction

`Scene` owns the voxel objects and their Jolt bodies. Each object's collision shape is a compound of
boxes built by greedily merging its voxels, rebuilt whenever voxels change. Body origin = grid center,
so `VoxelObject::position` always matches the body.

After a blast, every changed object is flood-filled. For static objects, voxels connected to the
bottom layer of the grid (resting on the ground) stay; any island not connected breaks off as a new
dynamic object. Dynamic objects keep their largest piece. Islands under `minDebrisVoxels` vanish as dust.
Rendering interpolates between fixed steps, so motion is smooth at any frame rate.

`BodyType::Kinematic` objects are moved by the game, not by forces: `Scene::moveKinematic()` gets one
to a transform by the end of the next step, pushing dynamic bodies out of the way (remote players'
vehicles in multiplayer are kinematic). Blasts carve them but don't push them.

`Scene::explode()` reaches only the terrain tiles that are loaded as voxels (near the camera).
`Terrain::addCrater()` remembers a blast so every voxel tile made later gets it too, for blasts on
ground that isn't loaded here (another player's, a replay).

### Internal chunks

Each object's grid is split into 16³ chunks internally. They are bookkeeping only: the object is
still one free rigid body at any position and angle. A blast only re-uploads, re-collides and
re-labels the chunks it touched:

- Rendering uploads just the dirty chunks to the 3D texture.
- Collision is a Jolt `MutableCompoundShape` with one sub-shape per non-empty chunk.
- Connectivity labels components inside each chunk, then stitches them across chunk faces with a
  union-find, so finding loose pieces doesn't flood-fill the whole object.

A blast on the house costs about 0.6 ms in a release build (about 5 ms in debug).

## Lighting

`VoxelRenderer` draws each frame in four passes:

1. **Cascaded sun shadows.** Four orthographic depth maps (2048² each by default) cover the view out
   to `shadowDistance` (150 m), with splits weighted toward the camera. Each cascade is fitted to a
   bounding sphere of its slice of the view and snapped to texels, so edges don't shimmer as you move.
   Objects are raymarched from the light with parallel rays (`voxel_shadow.frag`), so shadows are
   exact voxel shapes. Objects outside a cascade are culled from it, and neighboring cascades blend at
   their edges.
2. **Scene buffers.** Voxel objects, ground and sky render into offscreen targets: direct light
   (sun, specular, emission), ambient light (sky/ground hemisphere with per-voxel corner AO), normals
   and depth.
3. **SSAO.** Screen-space AO from depth and normals gives contact darkening between separate objects
   and the ground. It's blurred along depth edges and only darkens the ambient light.
4. **Composite.** `direct + ambient * AO`, then distance fog and ACES tone mapping, into the window.

All of it can be adjusted from the sandbox's Rendering panel. "Show cascades" and "Show AO" help
with debugging. Still to come: bounce light.

### Point lights and emissive voxels

Pass your own lights to `render()` as a span of `voxel::PointLight` (position, color, intensity,
range, castShadows). Voxels with the Light material also become lights on their own: each 16³ chunk
that holds light voxels adds one light at their centroid, pushed one voxel out of the surface it faces,
with an intensity that grows with the voxel count. Blow a lamp up and its light goes away, because the
clusters are rebuilt from the dirty chunks.

Every frame the renderer gathers your lights and the emissive ones, drops those out of reach, keeps the
1024 most important and uploads them to an SSBO. The top `maxShadowedLights` (4 by default, up to 8)
get cube shadow maps, which are raymarched from the light like the sun shadows, so they are exact
voxel shapes too. Falloff is inverse-square, windowed to reach zero at `range`.

**Clustered lighting.** The view frustum is cut into 16 x 9 x 24 clusters, with depth slices that get
thicker with distance (`lights.glsl`). A compute shader (`light_cluster.comp`) lists the lights that
reach each cluster once per frame, up to 128 per cluster, and each pixel only loops over its own
cluster's list. "Clustered" in the panel turns it off for comparison (the image is the same, just
slower). "Scatter 200 lights" is a quick stress test.

### Light through glass

Shadow maps (sun cascades and point light cubes) are drawn in two passes. The first writes the depth
of the first *opaque* voxel, so glass doesn't block light. The second draws only objects with glass:
it is depth-tested against the first and multiplies the color of the light that made it through the
glass into a tint texture next to the depth map. Lighting multiplies the shadow by that tint, so
light through a window takes the glass color. The tint follows the hue of the glass color, and is
weighted by the distance travelled inside the glass, so thick or slanted glass tints more.

### Seeing through glass

The opaque pass marches straight through glass voxels, so walls and rooms behind windows get drawn.
Then a glass pass (`voxel_glass.frag`) draws only objects with glass. It finds the first glass voxel
in front of the scene depth and writes two buffers: the light the glass adds (sky reflection with
Fresnel, sun and lamp highlights, a little haze) and how much of the scene shows through (the glass
tint along the whole path, times 1 - Fresnel). The composite pass computes
`scene * transmittance + glassLight`. Light added and transmittance multiplied don't depend on
order, so overlapping glass objects need no sorting. Glass also no longer darkens neighbours in the
voxel AO.

**Refraction.** The glass shader bends the view ray where it enters glass (Snell's law, index 1.5),
follows it voxel by voxel through the glass, and bends it again where it leaves. A ray that hits a
face too steeply reflects back inside (total internal reflection), up to 4 times. Absorption is
taken along that real path. The shader then guesses where the bent ray meets the scene (as far
again as the scene straight behind) and writes that screen position. The composite reads the scene
there instead, unless something in front of the glass is at that spot. Flat window panes barely
bend the view, as in reality; thick glass like the sandbox's glass block bends it a lot.

Limits: it's screen space, so it can only show what's on screen. SSAO and fog come from the refracted
scene point.

## Materials

Every palette entry has a `Material` (`engine/include/voxel/world/Material.h`): generic, concrete,
brick, wood, metal, glass, foliage, dirt, light, stone or bedrock (never breaks). The material table sets:

- **Density.** Mass comes from the real volume of each material, since collision boxes never mix materials.
- **Hardness.** A blast of strength `s` and radius `r` breaks a voxel at distance `d` when
  `d <= r * (1 - hardness / s)`. Wood (0.15) clears almost to the full radius, concrete (0.5) to
  half, and metal (0.85) barely dents. Glass also shatters out to twice the radius.
- **Shading.** Roughness, metalness (specular color, sky reflections) and emission (light voxels glow).

`.vox` files map MagicaVoxel's MATL types: metal to Metal, glass/blend to Glass, emit to Light. Set the
other materials on the palette after loading with `palette.set(index, color, material)`.

## Terrain maps

Maps are finite heightmaps, authored in the sandbox and saved as `.terrain` files.

- **`TerrainMap`** (`world/TerrainMap.h`) holds a heightmap plus a paint layer (one byte per sample,
  whose meaning is the game's), centered on the world origin. Heights are 16-bit, in 1/32 m steps
  (-1024..+1024 m), so a sample costs 3 bytes. Pick the spacing per map:

  | Map | Spacing | Samples | Memory | File | Generate (4 cores) |
  |---|---|---|---|---|---|
  | 512 m | 0.4 m | 1281² | 5 MB | 1.6 MB | 0.1 s |
  | 8 x 8 km | 1 m | 8193² | 192 MB | 64 MB | 4 s |
  | 20 x 20 km (sandbox default) | 2 m | 10001² | 300 MB (+12 MB water) | – | 16 s (12 cores, with rivers) |

  Up to 16385 samples a side. Generating or loading a big map takes seconds, so do it on a worker
  thread; both take an optional `std::atomic<float>*` for progress. The sandbox does this.
- **Water.** A second, coarser layer (one sample every 4 height cells) holds the water surface, or
  none. Where it's above the ground, `Terrain` fills the columns with water voxels (the style's
  `water()` palette entry, `Material::Water`) in near and far tiles alike. The surface may slope
  (rivers); shores come from the fine heightmap. Water voxels are see-through (drawn by the glass
  pass, with refraction and depth color), take no part in collision or connectivity, and never
  break; blast holes below the surface fill with water. `waterLevel(x, z)` / `waterDepth(x, z)` let
  the game query it. `generateWater(levelAt)` fills it; the layout is the game's.
- **Past the map edge.** `TerrainSettings::beyondMap` builds tiles that far outside the map too,
  continuing its edge (heights and water clamp): a sea at the border reaches the horizon.
- **Look (`TerrainStyle`).** The game gives the map a style: the palette, which voxels each column
  gets (from its height, slope, paint and LOD level) and fine detail added between samples. The
  default is plain grey ground.
- **Generation.** `generate(heightAt)` fills every sample from a function on all cores; the game
  decides what that is. The sandbox's `game::generateNaturalTerrain` uses layered Perlin noise
  (continental shapes, hills, bumps, ridged mountains, domain warp, an optional flat middle) and
  saves its settings in the map's user data. On top of that `game::WorldLayout` puts a sea around
  the map's border, digs lake basins, and finds rivers from the land itself: a priority flood from
  the sea gives every 40 m cell the way its water leaves, cells draining more than `riverArea`
  become river, and channels and banks are carved along them (their surface only ever goes down).
  `mappreview [size] [out.ppm] [seed]` writes a top-down picture of a generated map and checks the
  file round trip. `editRegion()` changes heights and paint in an area
  (the sandbox builds its runway with it).
- **Brushes.** `applyBrush()` raises, lowers, smooths, flattens (to the height you clicked) or
  paints, with a soft falloff. Call it every frame while the mouse is held.
- **The sandbox's look** (`game::NaturalTerrainStyle`): unpainted ground picks grass, stone on
  slopes steeper than about 48 degrees, snow above about 45 m, and sand in basins below -3 m. Under
  the surface it's dirt, then stone, with a bedrock layer at the bottom.
- **Files.** `save(path)` / `TerrainMap::load(path)`. The binary format is described in
  `TerrainMap.cpp`: magic `VXTR`, version, size, the game's user data (up to 4 KB), then delta-coded heights and
  run-length paint, then the water layer (version 3). Version 2 files (no water) and version 1 files
  (float heights) still load.

**Streaming (`Terrain`).** An 8 km map at 10 cm would be trillions of voxels, so only the
ground within `nearRadius` (40 m, counting height above the ground) of the camera is voxels:
- **Voxel tiles.** These are 6.4 m square static `VoxelObject`s that hold the voxels from 3 m below
  their lowest point up to their highest. They're lit, collide and blow up like everything else.
  Damage is remembered when a tile streams out and back in. It isn't saved to the map file.
- **Background work.** Tiles are generated on background threads. Adding one (connectivity and
  physics shape) costs about 5-7 ms on the main thread in release, and at most 2 are added per frame.
- **Far voxels (voxel LOD).** Beyond the near tiles the ground is still voxels, just bigger:
  a quadtree of draw-only tiles, each 64 x 64 columns, whose voxel size doubles each level
  (20 cm at level 1, 1.6 m at level 4, 6.4 m at level 6). A tile splits when the camera is closer
  than `lodDetail` (1.5) times its size, so far voxels are about 1/100 of their distance across
  (1 m voxels at ~100 m). Height above the ground counts as distance. About 300 tiles cover an
  8 km map. They aren't in the Scene (no physics); the renderer draws them from
  `Terrain::lodObjects()` with the same shading and sun shadows, and skips ones off screen.
  Old tiles stay until all their replacements are ready, so there are no holes while you move.
- **Craters at a distance.** Far tiles are built from the map plus any damaged near tiles: a big
  voxel is solid if at least half of the 10 cm voxels inside it still are. Damage rebuilds the far
  tiles over it (at most ten times a second). Coming back close restores the full 10 cm crater.
- **Near-to-far blend.** Over the last 8 m of the near area (`fadeWidth`) the near voxels drop out
  pixel by pixel (dithered) and the far voxels under them show through. Far tiles hide where near
  tiles are fully shown, using a mask of loaded near tiles.
- **Editing.** When the map changes, voxel tiles under the edit are removed at once, so the mesh
  previews the new shape. They're rebuilt once you pause for 0.35 s.
- **Smooth shading (off by default).** `TerrainSettings::smoothShading` sets `VoxelObject::smoothNormals`
  on terrain tiles. It shades with the local
  slope instead of the cube faces, so the 10 cm steps of a gentle hill don't show up as dark stripes.

**Rendering at distance.** The camera uses reversed-Z depth (depth 1 near, 0 far, with
`glClipControl(GL_ZERO_TO_ONE)` and a float depth buffer), so hills kilometers away don't flicker
against each other with a 0.05 m near plane and a 20 km far plane. Shaders that read scene depth
treat bigger as nearer. Fog is exponential height fog (`fogDensity` at y = 0, `fogHeightFalloff`),
light enough to see across the map and thinner from high up.

Limits: no undo yet, damage isn't saved in the map file, and dynamic objects resting
on ground you are brushing can drop until the tiles are rebuilt.

## Sun lens flare

`LensFlareRenderer` (`render/LensFlare.h`) draws a lens flare for the sun over the finished frame,
after the clouds. A tiny pass measures how much of the sun is visible: it samples the scene depth
over a small disc around the sun (hills and the airplane hide it, a half-hidden sun gives half a
flare) and multiplies in the clouds' transmittance at the sun (`CloudRenderer::transmittanceTexture()`),
then eases toward the new value over `responseTime`, all on the GPU (no readback). The flare also
fades as the sun nears the edge of the screen or the horizon, and with the sun's brightness (none
at night).

The look is a list of `FlareElement`s: glow, starburst, anamorphic streak and rainbow halo on the
sun, and ghosts (discs, rings, aperture polygons with a chromatic fringe) along the line from the
sun through the screen center, plus a faint veiling glare. The engine has a default list; the
sandbox's own is `game::sunLensFlare()` (sandbox/src/world/SunFlare.cpp), tunable in the debug
panel's "Sun lens flare" section.

The sky and the fog unproject the view without the camera's translation, so the sun stays steady
(and round) far from the world origin.

## Clouds

`CloudRenderer` draws three layers of voxel clouds: stratus (a low sheet, off by default),
cumulus with cumulonimbus towers, and cirrus. Each layer is a grid of big voxels (40-60 m) that repeats in x and z
and drifts with the wind. Hand it to the renderer with `VoxelRenderer::setClouds()`: after the scene and glass
passes it is raymarched at half resolution against the scene depth (DDA, skipping empty 8x8x8 bricks), and the
composite upsamples it with depth-aware weights. The ray is split at the nearest glass (the glass pass writes its
depth), so the composite can layer it right: scene, clouds behind the glass, the glass, clouds in front of it. A
canopy, a window or the sea stays visible with clouds behind it, and clouds between you and the sea still cover
it. `transmittanceTexture()` gives how much shows through the clouds, for distant lights and the lens flare. Sunlight through every voxel is baked by a compute shader when the
sun or the clouds change. Clouds also shade the sunlight on everything below them: `sunShadow()` in
`lighting.glsl` multiplies in `cloudShadow()`, so call `CloudRenderer::prepare()` before `VoxelRenderer::render()`.
Which layers are out and how they look is the game's choice: the sandbox's weather presets
(`game::applyWeather`, sandbox/src/world/Weather.h) set them. The sandbox's debug panel (F1) has a
Clouds section with every setting.

## Multiplayer

The engine's networking (`voxel/net`) is a small UDP layer with no dependencies:

- `NetSession` is a listen server: one player hosts (peer 0), the others join it and get peer ids
  from 1. Clients only talk to the host, which relays what is meant for everyone. Peers that stop
  answering time out.
- Game messages are a type byte and a payload (`ByteWriter` / `ByteReader`), sent reliable
  (delivered once, in order per sender, resent until acknowledged) or unreliable (latest wins). Many
  messages share one packet; every packet acknowledges the other side's last 33.
- Entities are replicated things (a vehicle, a projectile), each owned by the peer that spawned it.
  The owner sets its state (position, rotation, velocities, optional extra bytes) every tick; the
  others get it 30 times a second and sample it a little in the past (Hermite position, slerped
  rotation), so remote motion stays smooth through jitter and loss. Each entity's delay adapts to how
  late its states arrive (more for one relayed through the host). Late joiners get every entity.
- `time()` is the host's clock on every peer (clients estimate the offset from pings), so states
  from anyone line up.
- `NetSettings::simulatedLoss/Latency/Jitter/Duplicate/Corruption` make a bad network on purpose, for testing.

Security. Only what the game sends travels (positions, game messages): nothing on the network can
read files or run anything. On top of that:

- Everything after the handshake is encrypted and authenticated: an X25519 key exchange gives each
  connection its own keys, and every packet is sealed with ChaCha20-Poly1305 under a counter that is
  never reused. Changed, forged or replayed packets are dropped unread.
- Joining takes two round trips. The host first answers with a token bound to the newcomer's address
  (an HMAC, good for 10-20 s) and keeps no state until it comes back, so packets with faked sender
  addresses can't take player slots, and join requests are padded so the host's answer is never bigger
  (no traffic amplification).
- `NetSettings::password`: only players who know it can join, and it also proves to them that the host
  is the real one (it is mixed into the session keys; it never goes over the network, and it's
  stretched with PBKDF2 so guessing is slow). Without a password anyone who can reach the port can
  join, and someone in the middle of the connection could pose as the host.
- Limits: packets per second from each connection, join handshakes per second, queued reliable
  messages and entities per player. A peer over the queue limits is dropped. Entity states with
  nonsense values (NaN, absurd positions, far off the clock) are ignored.

The engine doesn't make game rules. The sandbox's `game::Multiplayer` (sandbox/src/net) does:
every player flies their own airplane and sees the others' (built from the same model, added as
kinematic bodies with nav lights). Blasts (clicks, `PROFILE_BLAST`, airplane crashes) go through the
host, which applies them and tells everyone, so all players carve the same craters in the same order.
The host keeps them and sends them to players who join later, and each player's terrain remembers
them (`addCrater`) for tiles it loads later. Players spawn 30 m apart down the runway.

```
NET_HOST=27015 ./build/release/sandbox/sandbox            # host
NET_JOIN=127.0.0.1:27015 ./build/release/sandbox/sandbox  # another player (same map settings)
```

`NET_PASSWORD=...` (on everyone) keeps strangers out. The host also limits each player to a few
blasts a second and ignores blasts with nonsense positions.

The F1 panel has a Multiplayer section too (host, join, password, simulated loss and latency, stats).
`NET_LOSS=0.1 NET_LATENCY=80 NET_JITTER=20` try a bad network. Everyone needs the same map (the
generator is deterministic, so the same `MAP_SIZE` or the same `MAP_LOAD` file).
`build/<preset>/sandbox/nettest [loss] [latency_ms] [jitter_ms]` checks the session headlessly: a host
and three clients on loopback, the shared clock, reliable ordering through the relay, interpolation
error against a known path, late join and leaving, with some packets duplicated and corrupted on the
way. Then the security checks: wrong, missing and right passwords, and an attacker throwing ~10,000
junk packets (random bytes, made-up headers, corrupted and truncated copies of real ones) and a join
flood at the host and a client while reliable messages keep flowing. Building it with
`-fsanitize=address,undefined` checks the packet handling for memory errors too.

Not yet: client-side prediction of shared physics objects (crates and debris are simulated by each
player on their own), voxel damage on remote airplanes isn't sent, no NAT traversal (the host
forwards a UDP port to play over the internet), no host identity without a password, and the Windows
socket code is untested.
