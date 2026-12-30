# Release notes

A release is a git tag (docs/versioning-and-toolchain.md §1). Before 1.0 the
MINOR number is a named milestone; PATCH counts the work in
between. Each milestone gets a section here, newest first.



## 0.4.387, 2026-12-30: files on Windows, and the full test suite there

- **File names, arguments and environment variables are UTF-8 on Windows**, as on other systems.
  "Kesä.txt" was written to the disk under another name.
- **A file that is open can be renamed, moved or deleted on Windows**, as on other systems. A move
  answered `noPermission` while the file browser was reading the file.
- lib/Files works on Windows: copying, moving, links, volumes and drive letters. It has no Trash
  there yet, and folders are looked at every 2 s instead of watched. lib/DeviceInfo answers on
  Windows, and text draws color emoji there (Segoe UI Emoji).
- **A file browser's search is not run again every 2 s where its folder is not watched** (Windows,
  or more than 32 folders shown): what was found never had its folder's time, so each look at the
  folder took it as changed (case 1628).
- **`HiZCull` (off by default, `RAE_HIZ=1`) is given every level of its depth pyramid.** It was given
  only the first: on Windows the levels above read as 0 and nothing was culled. On macOS it culled
  all the same.
- A list of optional tasks and a function returning an optional Any compile to valid C.
- **The test suite runs to its end on Windows** (AGENTS.md "Testing"), and on every system a case
  that runs over its time limit now fails: it was counted as passed. The suite needs Python 3.

## 0.4.386, 2026-12-30: free space on an external disk

- **`Sys.freeSpace` gives the free space of an external exFAT disk on macOS**, not 0. Apple's
  capacity for important use, which it read, is 0 on such a volume (223 GB free said 0), so a
  program checking for room before a large write refused. When that value is 0 or missing it now
  takes the volume's available capacity, then statfs' free blocks. The fallback order is Rae
  (lib/Sys.rae); the runtime has one call per value (rae_ext_rae_sys_volume_capacity, and
  rae_ext_rae_sys_free_space is statvfs on Apple too). compiler/tools/test-free-space-exfat.sh
  checks it on a 64 MB exFAT disk image (hdiutil), in every full run on macOS.

## 0.4.385, 2026-12-30: an app's own knockdown, and small lines over a world label

- `WalkerPhysics knockdownSpeed`: how hard a bump between two walkers must be to knock one over
  (the speed they close at, m/s; 3.5 by default, `knockdownClosingSpeed`). `knockdownOf`,
  `resolveCharacterContact`, `resolveRemoteContact`, `bumpLocalWithCopy` and `bumpMovers` take it
  as `knockSpeed`, the default as before.
- `WalkerPhysics crowdDownSeconds`: how long a walker not driven by this player lies, knocked
  over, before it gets up (15 s by default, `walkerCrowdDownSeconds`, which moves to
  app3d/WalkerPhysics).
- `WorldLabel captions`: small lines over a label's text (a role, a state: "Leader" over a name),
  the first nearest it, each `worldLabelCaptionScale` (0.62) of its size and in its own color
  (`WorldLabelCaption`). `captionsAbove` says how far over the text's baseline the first one is,
  in the text's size (0.95), so an app can leave room for what it draws just over the text.

## 0.4.384, 2026-12-30: a module's own const, and the copy warning per package

- **A module's own const is not taken over by another module's function of the same name.** A
  program declaring `func peekBytes(...)` made lib/ui/fileBrowser/TextPeekThread's own
  `const peekBytes` unreadable ("'peekBytes' names a function, not a value"): a module-level
  const whose name a function already had was never registered. It is now kept beside the
  function, and a name read as a value finds the const visible there (case 1834).
- The warning that a function has the same name and parameters as a lib function ("an old copy of
  the lib's") is given only when a file of the declaring package (the project, or the one
  dependency it is in) imports that lib module. A package that never imports it was warned
  because another package loaded the module (`sizeText` of ui/fileBrowser/FileBrowserPaths;
  case 1835).

## 0.4.383, 2026-12-30: every UI world follows a window's resize

- `resizeUiToWindow` (`app3d/UiShell`): each world remembers the window it was fitted to. Before,
  the first world to ask cleared `Gpu2d.windowResized()`, and a program's other worlds (a top bar, a
  screensaver) kept their old size after the window was maximized. A world made shorter by hand
  (above an on-screen keyboard) stays so until the window changes. Case 1837.
- On Windows a host finds the shader check's `naga.exe` in `~/.cargo/bin` by itself
  (`hosted/HostGpu`); before, an app that draws with its own shader showed nothing there.
- `Gpu2d.setWindowOverAll` puts the window over every other app, fullscreen and with no pointer, as a
  screensaver has it, and gives everything back as it was. `Gpu2d.systemIdleSeconds` is how long the
  whole computer has been left alone (Windows, macOS; -1 elsewhere), and `Gpu2d.screenTaken` says
  that another app has the whole screen (Windows). Case 1838.

## 0.4.382, 2026-12-30: big files and big pictures

- A bounded compute pass may take more than 65,535 workgroups, in rows (`computeRowWorkgroups` and
  `workgroupRowsFor`), so an 8K picture converts in one pass. Case 1092.
- 0.4.381: the SHA-256 of a file of any size, read in pieces instead of whole.
- packages/audio 0.34.0: AAC (M4A, MP4) decodes on Windows, with the decoder built into Windows; no
  new library.

## 0.4.380, 2026-12-30: skinned meshes with pictures

- **A skinned mesh can have a color picture and a normal and roughness one** (`lib/SkinnedPictures`):
  `setSkinnedPictures` reads them for the renderer, `setSkinnedMeshPicture` (or
  `skinnedPictureCode` a vertex) names a mesh's before it is uploaded. They multiply the vertex
  colors and the draw's color, so one model can still be tinted a character. A mesh that names none
  draws as it did (case 1835).

## 0.4.379, 2026-12-30 — custom lighting and post-processing

- Open `RendererEffects` to set a `FullscreenShader` on a deferred renderer.
  `rendererSetLightingShader` uses the bindings in `lib/deferred_light.wgsl`.
  `rendererSetPostProcess` reads the resolved HDR scene at binding 0 after
  antialiasing and before tone mapping and UI.
- Call `rendererClearLightingShader` or `rendererClearPostProcess` to restore
  the defaults. Apps that use neither hook keep their existing rendering path.

## 0.4.378, 2026-12-30: terrain kinds with pictures

- **A terrain kind can carry a scanned picture** (`app3d/TerrainPatch` `TerrainKindLook`): a color
  and height picture and a normal and roughness one, repeated over the ground, with their size,
  strength and relief. They vary the kind's own color, so seasons, grass and the far ground match as
  before. A look with no picture draws as it did (docs/open-world-tiles.md, case 1834).
- **`setTerrainPictureDetail`** picks the cost at run time: `off`, `plain` (for phones) or `rich`
  (repeats broken up, relief near the camera).
- **Moved:** `setTerrainKindsShader` is in `app3d/TerrainPictures` now. An app that calls it adds
  `open app3d/TerrainPictures`.

## 0.4.376, 2026-12-29: a pinned Rae installs on Windows

- `./rae` and `rae toolchain pin` check a Rae out with its own line endings. With Git for Windows'
  default setting its files got CRLF, and every build with that Rae stopped (0.4.375 does).
- `rae toolchain deps` works more than once on Windows (it no longer links the iOS and Android
  builds there).

## 0.4.375, 2026-12-29: network and hosted apps on Windows

- **Sockets, the poller and system connections work on Windows** (`lib/net`): TCP, UDP and
  `Poller` over Winsock, and `NetworkConnection` (so `HttpGet`, `wss://` and a trust anchor) with
  Windows' own TLS and certificate store (docs/network-connections.md).
- Windows: a hosted app's native library (`rae build --target hosted --native`), `lib/Process`,
  and a package's git and build script run with the user's own setup.
- `Sys.isAbsolutePath(path:)`: whether a path is a full one on this platform (`/...`, and on
  Windows `C:\...` too).
- Windows: an app ends when its `rae run` or `rae watch` is stopped.
- Not on Windows yet: `FileNotify` (watching folders).
## 0.4.374, 2026-12-29: a splash that shows how far the loading is

- **A splash with a progress bar and a line of text** (`lib/Splash`): `openLoadingSplash`, then
  `loadingSplashStep` between the parts of the loading, then `closeLoadingSplash` before the
  program's own first frame. Each step also takes the window's events, so Windows does not mark a
  program that loads for long as not responding. Example 161 shows it.
- **The stylized trees can be built a kind at a time** (`stylizedTrees/StylizedTrees`):
  `createStylizedForestBuild`, `stylizedForestBuildPart` for each part, `stylizedForestBuildFinish`.
  `addStylizedForestKinds` is still the same in one call.

## 0.4.373, 2026-12-29: Strings have an order

- **`<`, `<=`, `>`, `>=` on two Strings compare their bytes**, the order `String.compare` gives
  (upper case before lower case, a String before a longer one it starts). So `List(String).sort()`
  and `sortDesc()` work, and `collections/MergeSort`'s `sortOrder` takes String keys. Before, they
  passed Rae's type check and the C compiler refused the program (case 1832).
- `<` and the other orderings on a struct, and `sort()`/`sortDesc()` on a list of structs, are an
  error at Rae's type check that says what to do instead (compare a field; sort by a field with
  `collections/MergeSort`). Before, the C compiler refused them (case 1833).

## 0.4.372, 2026-12-29: Rae on Windows (the windows-port branch merged)

- The compiler and its runtime build and run on Windows (compiler/src/windows: a POSIX layer;
  runtime_windows.h, runtime_crash_windows.c), GPU windows and backslash paths work, packages are
  fetched, naga is found so shaders are validated, and Devtools Web runs and launches examples.
- **A copied List takes room for what it holds**, not its source's whole capacity (an empty list
  keeps its room, as net/Poller's event buffer needs). A small mesh built in a long-lived work list
  became a 2 MB copy for 20 KB of indices, 1,500 times; macOS does not count memory that is never
  touched, so it showed only on Windows (an app at 5.7 GB is at 2.4 GB). Case 1831.
- Windows: 60 fps (the app asks Windows not to slow it to save power, sleeps use the high
  resolution timer), `createRenderScaleController(holdSeconds:, rateDrops:)` so slow loading frames
  do not take the rate down (case 1117), Sys.processRssKb and processFootprintKb, window and
  screen sizes in points at any display scale, the worker threads' 64 MB stacks only reserved.
- packages/audio 0.33.1: its C compiles on Windows (0.33.0 and the branch's 0.32.1 together).

## 0.4.364, 2026-12-29: the rain's rings on water (lib/rain_ripples.wgsl)

- Where the rain's drops fall on the sea, the wet ground and the wet up-facing meshes (a road, a
  deck, a roof), a ring runs out from each one and fades. `rainRipples` in the new
  lib/rain_ripples.wgsl tilts the surface's normal, so the rings show in its reflections. The
  drops fall on a 0.55 m grid, as many as it rains hard. The rings fade out where a pixel is wider
  than a ring's crest, so the far ground does not shimmer.
- `setGbufferRain(cache:, strength:, time:)`: how hard it rains (0 .. 1) and the time. They go in
  a new `rain` vec4 in the G-buffer's frame uniform, after `windDrift`; the frame is 4 floats
  longer. The terrain (terrain_splat, terrain_kinds) shows the rings where the ground is wet, and
  the static meshes where they face up and are wet.
- `setWaterRain(waterSystem:, strength:)`: the rings on the water (the `Water` uniform's
  `ice.w`), stronger there than on the ground.
- `rainRingStrength(rate:, air:)` (app3d/Precipitation): the strength for a rain of `rate` mm/h,
  full from 2 mm/h, none in snow. The walker apps set both from their weather.

## 0.4.363, 2026-12-29: no rain under a roof or a bridge (app3d/Precipitation)

- drawRain's `PrecipitationGround` is now the first surface the rain meets from above, round the
  eye: the ground, or a roof, a bridge's deck, a car. An app casts a ray down at each of its points.
  A drop below it is not drawn, in the near layer and the far one alike, and a near one splashes
  on top of it: on the roof, or on the deck. A step between the points (a roof's edge) takes the
  nearest one's height, not a ramp between them. An app that gives the ground's heights alone sees
  the rain as before.
- `precipitationGroundCovered`: is a point under cover (a roof over the eye), so that an app can
  muffle the rain's sound.

## 0.4.362, 2026-12-29: rain as streaks of light (app3d/Precipitation drawRain)

- `drawRain` draws the rain into the transparent pass at the transparentForward tag. It is made of
  faint streaks, not the solid sticks drawPrecipitation drew in the open pass:
  - A streak is as long as a drop falls while a frame is seen (9 m/s), and leans along its path in
    the wind.
  - It turns to face the eye about its own axis. It is never thinner than about two pixels there,
    and its alpha is cut as it is widened, so a far one is a faint thread, not a flickering dash.
  - A near box of drops, and a wider, taller, sparser one beyond it, so the rain reads in depth as
    a grey veil.
  - The near drops splash where they meet the ground: a small puff that spreads and fades, on the
    heights an app gives round the eye (`PrecipitationGround`, `precipitationGroundAround`).
  - The drops' places are fixed at the start, so a frame only moves them. `share` scales how many
    are drawn, for a phone's lower presets.
- TransparentForward's style 5 is a rain streak: soft across, tapered at its ends. The renderer's
  transparent batch holds 6144 instances (it held 256).
- `Precipitation.rainInGbuffer` (true by default) keeps drawPrecipitation's rain for an app that
  has not moved to drawRain; the snow stays there.
- The walker apps (WalkerMarks walkerRain, WalkerRenderWalk) draw their rain with drawRain.
- The Rain weather button greys the distance: its mist factor is 2.2 (it was the scene's own, 1).

## 0.4.361, 2026-12-29: levels of detail without picking triangle counts

- `tools/meshLod` finds each level's triangle count itself: the fewest triangles with which the model
  still looks like the original at that level's size on the screen (480, 240 and 120 pixels), under
  one limit for all models (`--limit`, `--sizes`, `--most`). It writes `model_lod0.glb` and on, leaves
  out a level that would save less than 30%, and says NOT GOOD when 12,000 triangles are not enough.
  `--goals` still gives fixed counts, but is no longer the default. docs/mesh-lod.md.
- New `lib/mesh/MeshLook` (how far a mesh looks from another, drawn on the processor from nine
  directions: the worst place of the outline and of the colors), `lib/mesh/LodSearch` (`foundLevels`)
  and `lib/mesh/GltfSurfaces` (a .glb's colors and pictures, small). Case 1827.
- A reduced flat panel no longer keeps the normals of a rounded edge that is gone, which smeared
  light over it: a normal is kept within about 22 degrees of the surface, was 45.

## 0.4.360, 2026-12-28: a module's export looked up once, and called with no allocation

- `wasmExportNamed(name)` and `wasmCallExport(instance, wasmExport, args)` (lib/wasm/WasmDirect): an
  export a program calls over and over, its C text made once, called as `wasmCallDirect` calls a
  name but answering its first result as an Int, so a call makes no list of results and no C text.
  `wasmCallDirect` is unchanged. A hosted guest keeps its exports and its arguments
  (HostedGuest.exports, wasmArgs), so a host's steady frame of a module allocates nothing (was 5);
  compiler/tests/hostedDrawHost holds it to 1, as for a native library.
- Case 1758 measures its crossings on `wasmCallExport` (an empty call about 0.45 µs, against 0.49
  µs by name), so the leak check's allocation counting no longer pushes it over its bound in the
  runner, and adds that 20,000 such calls allocate nothing.

## 0.4.359, 2026-12-28: a host's frame of a guest allocates less

- A host drawing a hosted guest at rest (a post to it, its frame, its list taken) allocated 12
  times a frame with a native guest and 6 with a module; now 0 and 5. hostedTakeList fills the kept
  `HostedAssets.list` in place, so its arrays keep their room; a native guest's functions are looked
  up once and kept on the HostedGuest (`symbolNames`, `symbols`); hostedRun writes the inbox and the
  frame block straight from the guest and calls `guestInbox` with its one argument
  (`hostedCallWith`); hostedGuestPost writes a message straight into the inbox. A module's 5 are
  lib/wasm's direct calls (each call's result list, an export name's C text when it is not the
  last one called). compiler/tests/hostedDrawHost (in hosted-check) holds a steady frame to 1
  allocation from a native guest and 5 from a module.

## 0.4.358, 2026-12-28: a host lets go of a guest's GPU resources

- `hostedGpuRelease(gpu, canvas)` (lib/hosted/HostGpu): the submissions in flight waited for, every
  buffer, pipeline and bind group a guest's command list made retired, its color and depth
  textures retired and its picture's image released; `hostedAssetsRelease(assets, canvas)`
  (lib/hosted/HostReplay) does that and releases the guest's images. A host that makes new
  HostedAssets each time it opens a 3D guest calls it when the guest closes, or each opening
  leaves the last one's GPU resources behind. checks/hostedGpuRelease; docs/hosted-target.md "Raw
  GPU: a command list". The check-targets entry imports hosted/HostGpu (it uses `when` since
  0.4.356).

## 0.4.357, 2026-12-28: a splash at the start (lib/Splash)

- `lib/Splash showSplash` puts a picture on the window the moment it opens, instead of a black
  window while a program loads. Call it right after `Gpu2d.initWindow`, before anything else. It
  draws the picture on a canvas of its own, covering the window (cropped, never stretched),
  presents it, and lets the canvas go. The frame stays on the screen until the program presents
  its own first frame, however long it loads. It works for 2D and 3D programs alike. On a Mac
  window it is on the screen about 70 ms after the window opens. Example 161 is its fixture.
- Before the program runs at all, the phone shows the same picture:
  - `tools/ios/gen-ios.sh RAE_IOS_LAUNCH_IMAGE` makes it the launch screen: a launch storyboard
    whose image view fills the screen with it, on `RAE_IOS_LAUNCH_COLOR`.
  - `tools/android/gen-android.sh RAE_ANDROID_LAUNCH_IMAGE` makes it the launch theme's window
    background, on `RAE_ANDROID_LAUNCH_COLOR`.

  Unset, both are black, as before.
## 0.4.356, 2026-12-28: a GPU command list for hosted guests

- A hosted guest draws in 3D with a command list (lib/hosted/GpuList): buffers, WGSL shaders,
  render pipelines, bind groups and each frame's pass, recorded as data and sent with its frame.
  The host checks every command against what the guest made (lib/hosted/GpuListRules, case 1823),
  checks a new shader with naga, replays the list into a texture of the guest's surface
  (lib/hosted/HostGpu, with lib/gpu) and draws it under the guest's render list: `HostedAssets.gpu`,
  `hostedAssetsTakeGpu`, so `hostedReplay` draws it. A native build replays the same list itself
  (`hostedGpuPresent`). docs/hosted-target.md "Raw GPU: a command list".
- examples/162_gpu_cube: a lit spinning cube natively and hosted; examples/156_hosted_host takes a
  guest's GPU messages; checks/hostedGpu.
- gpu/GpuRenderPass: `RenderTarget.clearDepth` clears the depth target to 1 as a pass begins (a
  pass that draws depth from nothing); it was always loaded.

## 0.4.355, 2026-12-28: impostors that look like their meshes

- Every impostor: a tree's is baked with its crown cards' own leaf picture and round shading (it was
  a blurred picture, lit flat); a model with only large pictures no longer bakes an empty atlas; the
  shadow starts at the prop's foot; no dark edge from empty texels.
- `impostorSubjectOf` bakes a prop's normal picture, roughness and metalness too.
  docs/impostor-quality.md has what was wrong and what it measures now.
- `app3d/PropSize setPropKindSizes` switches a kind's levels by its size on the screen in pixels,
  not by meters. Case 1822.
- `tools/impostorTest` draws a tree or a .glb as its LODs and its impostors at
  each size in pixels, measures them against the mesh, and times a field of them.
- Changed: `bakeTexturedImpostorAtlas` and `rebakeImpostorAtlas` take `images` as `mod`.

## 0.4.354, 2026-12-28: Android builds again

- Every Android build since 0.4.339 stopped with "call to undeclared function
  'posix_spawn_file_actions_addchdir_np'": lib/Process's runtime C used it, and Android's libc
  declares it only from API 34, while tools/android builds for API 28 by default. Below API 34 a
  process started with `folder:` is now refused with "a working folder for it needs Android 14
  (API 34) or later; start it without `folder:`", and the runtime compiles; a start without a
  folder works as before. compiler/tools/check-targets.sh (a pre-suite case) also compiles the
  runtime for Android API 28 with the NDK's clang when there is an NDK, so a call only the host has
  stops the suite instead of the next Android build.

## 0.4.353, 2026-12-28: a pack target's sources are what compiles

- `rae run`, `build` and `watch` build a pack target: the one `--target <name>` names (any target
  of the pack, not only compiled, wasm or hosted), else the pack's `defaultTarget`, and with a named
  target the file may be left out (the target's `entry`). The target's `sources` are the compiled
  set: folders with everything under them, files, and paths outside the root
  (`../products/car/src`), a module there taking its path from its source folder. So one pack
  builds several products from one engine root, each with code of its own, without linking a
  product's folder into the root first. A target whose only source is `.` (every pack until now)
  builds as before. docs/raepack-targets-proposal.md "What is built today";
  compiler/tools/test-packages-cli.sh `target_sources_*`.

## 0.4.353, 2026-12-28: levels of detail for any .glb model (tools/meshLod)

- `./rae run --release tools/meshLod/Main.rae -- --goals 40%,10% model.glb` writes
  `model_lod1.glb` and `model_lod2.glb` with about that many triangles. Each connected part is
  judged on its own: too small to see is left out, spokes and cables become rods, a crown of leaves
  is thinned and its leaves grow, and the rest is reduced with one queue for all of them. Nodes,
  names, materials, pictures, skins, animations and vertex colors stay. See docs/mesh-lod.md for
  what makes a level stop above its goal.
- New modules: `mesh/GltfLod` (a file), `mesh/MeshLod` (a mesh made in code), `mesh/MeshSimplify`
  (edge collapse by quadric error), `mesh/PartShape` (a part's axes and size), and `GltfWrite` (a
  .glb written from another one). Cases 1816 and 1817.

## 0.4.352, 2026-12-28: models made of named parts (app3d/PartModel)

- `lib/app3d/PartModel` loads models made of named parts from glTF files, one file per level of
  detail (`partModelLoad`). Each node's primitives are parts by the node's name, at the node's
  place. A kind's style (`PartKindStyle`) names its decal material (a picture of each instance's
  own, a SurfaceImages tile), the materials that glow, the ones that take a normal picture, and
  how its glass (alpha blended primitives) is tinted. Each frame the app adds its instances
  (`partModelBegin`, `partModelAdd`), each with its named parts moved in their node's frame or
  placed in the world (a wheel where its body is), hidden, or dark. `partModelDraw`,
  `partModelDrawShadow` and `partModelDrawGlass` then draw each kind's parts for that kind's
  instances only, one instanced draw per part. Example 160 (carts and windmills) is its fixture,
  from files written by `tools/models/exportPartModels.py`, and checks the loader in its run.
- `tools/levels/exportTestLevel.py writeLevelGlb` takes a mesh's texture coordinates and a
  material's own fields (an alpha mode); the levels it writes are unchanged.

## 0.4.351, 2026-12-28: a method called on another instance of its type is refused

- `numbers.join(sep: ",")` on a `List(Float)` passed the checker and stopped in the C compiler
  ("assigning to rae_List_rae_String from incompatible type rae_List_float"): `join` takes
  `this: view List(String)`, and a method call was matched by its type's template (List) only. A
  method that is not generic and is written for another instance of the receiver's type, with none
  for this one, is now an error that names both: "`join` takes a `List(String)`, and this is a
  `List(Float)`". The same for a program's own types (`Shelf(String)` and `Shelf(Int)`). Case 1815.

## 0.4.350, 2026-12-28: a struct from a call returned straight as `opt T`

- `func f(doc: view JsonDoc, index: view Int) ret opt JsonValue { ret jsonValueAt(doc: doc, idx:
  index) }` gave C that did not compile ("cannot take the address of an rvalue"): the optional
  copied what the call lends from `&(call(...))`. The call's result is now held in a temporary of
  the statement and copied from there. Case 1814.

## 0.4.349, 2026-12-28: a generic call that returns nothing is refused as a value

- `let dropped: UInt8 = list.removeLast()` (List.removeLast returns nothing) reached the C compiler
  as "initializing uint8_t with an expression of incompatible type void". A generic call is not
  resolved by sema, so the check that refuses a call with no value in a binding, an assignment or
  an argument now also asks the functions of the call's name and arity: when every one returns
  nothing, it says "'removeLast' returns nothing, so its call has no value to use here; call it as
  a statement of its own", as a plain call already got. Case 1813.

## 0.4.348, 2026-12-28: `while` is `loop`

- A loop on a condition is `loop <condition> { }` (it always was). A guessed `loop while x {` or
  `while x {` now gets one error that says so ("Rae has no `while`: a loop on a condition is `loop
  <condition> { }`, so drop the `while`"), where it got "expected '{' to start block" and a second
  error at the end of the file. A variable named `while` still works. docs/SYNTAX_RULES.md
  section 6; cases 1808 and 1809.

## 0.4.347, 2026-12-28: a virtual ListView with row kinds and per-row heights

- A virtual `ListView` takes `rowKindField` and `rowScenes` (a flow list's until now) together with
  `itemHeightField`: each row mounts its kind's scene and is as tall as its own height, and a pooled
  row is reused only for a data row of its own kind (lib/ui/ListViewSystem/ListViewKinds.rae, the
  row's scene kept in `uiSystems.listRows.rowScenes`). Only the rows in view are mounted, as for one
  kind. docs/ui-scene-format.md section 66; case 1807.

## 0.4.346, 2026-12-28: Array gets copyAtDefault, viewAtFallback and viewAtDefault

- `Array(T, cap: N)` has List's whole read family now: `copyAtDefault(index:)` (the element copied,
  or the zero value), and the view twins `viewAtFallback(index:, fallback:)` and
  `viewAtDefault(index:)`, which lend the element, the fallback or the type's zero value with no
  copy. Array's methods are written by the compiler for each cap (compiler/src/array_methods.c),
  which now fills in the cap with one loop instead of a counted argument list. Case 1806.

## 0.4.345, 2026-12-28: a raw slot read passed as an argument is borrowed

- In unsafe code, `rae_ext_rae_buf_get(...)` is the slot's own value. Passed to a `view String`
  parameter or to an extern it was treated as a fresh String: taken from the pool and freed after
  the statement, which freed the list's element (the program ended with exit code 1 and no
  message). It is borrowed now; a `copy` or `own` parameter gets a copy of its own, and so does
  `copy rae_ext_rae_buf_get(...)`. The one `"{...}"` around such a read left in
  lib/ui/ListViewSystem is `copy` now. Case 1805.

## 0.4.344, 2026-12-28: lib/Speech, the microphone's words as text

- lib/Speech (docs/speech.md): speech recognition on iOS and macOS (SFSpeechRecognizer fed by
  AVAudioEngine's microphone): the access (speech recognition and the microphone, asked once),
  partial results while the person speaks and a final one, hint words, on the device where the
  language supports it; every answer wakes the frame loop, as lib/Camera's do. On iOS other audio
  ducks while it listens. Nothing is asked without the purpose strings: tools/ios's
  `RAE_IOS_SPEECH_USAGE` (required, and Speech.framework linked, for an app that uses it);
  tools/macos/make-app.sh writes `RAE_MACOS_MICROPHONE_USAGE`, `RAE_MACOS_SPEECH_USAGE` and
  `RAE_MACOS_CAMERA_USAGE`. Case 1801.
## 0.4.343, 2026-12-28: a view call forwarded or copied, for a number too

- A function that returns `view T` may return another call that returns `view T`, directly, with
  `ret view`, or through an alias bound to it (`let first: view T = firstOf(...)`, `ret view
  first`). For a number or a Float the C did not compile (the address of the returned wrapper was
  taken), and the bound form was refused as if the alias were a by-value parameter.
- A call that returns a `view` number passed to a `view` number parameter is read through.
- A method-style call that returns a reference (`ints.viewAtDefault(index: 1)`) is refused as a
  value with no word, in a `let`, an assignment and a `ret`, as a plain call already was; it reached
  the C compiler before. The message now says to write `copy` before the call
  (`let count: Int = copy ints.viewAtDefault(index: 1)`), or to bind it first. Cases 1803 and 1804.

## 0.4.342, 2026-12-28: viewAtDefault and viewAtFallback; componentView of a missing entity

- `List.viewAtDefault(index:)` and `List.viewAtFallback(index:, fallback:)`, the view twins of
  copyAtDefault and copyAtFallback: the element lent, or out of range the type's zero value
  (`T.default()`) or the caller's fallback. One line and no copy:
  `canvas.images.viewAtDefault(index: handle - 1).width`. The zero value is one block of zero bytes
  the program keeps (`Core.zeroValues(T)`, the runtime's `rae_ext_rae_zero_value`), shared by every
  type up to 65536 bytes and never written or freed.
- `componentView` of an entity without the component lends that zero value. It lent the table's
  first row before, which is another entity's data, or memory past the end of an empty table.
  `componentMod` is unchanged.
- The 34 places in lib/ that read one field through copyAtDefault of an element that holds a String
  or a List read it through viewAtDefault. Case 1802.

## 0.4.341, 2026-12-28: `copy x`, the twin of `own x`

- `copy x` is a duplicate of the place `x`, and `x` stays as it was. It works wherever a value does
  (an argument, including one to an `own` parameter, the right of `=`, a struct or list literal's
  field, `ret`) and means the same for every type. It is never required. It replaces the
  `"{path}"` trick for passing a String to a parameter that takes its value over
  (`list.add(value: copy path)`), and the use-after-move error now suggests it. `copy` is still
  a parameter name when nothing follows it. Written as the prelude's `Core.copyOf(value:)`. Case
  1801.

## 0.4.340, 2026-12-27: iOS keeps its orientations after a screenshot

- On iOS the runtime tells SDL the orientations the app turns to (`SDL_HINT_ORIENTATIONS`, from
  the Info.plist's `UISupportedInterfaceOrientations`) before the window. Without it a resizable
  window could take any orientation: in a landscape-only app on an iPhone held in portrait, a
  screenshot (its preview swiped away) had SDL take the portrait size as its window's while the
  screen stayed landscape, and half the screen stayed black until the app was restarted
  (docs/app-lifecycle.md).
- After each frame's events the surface is kept at the window's size: when the window's pixels
  or, on iOS, the Metal layer's drawable differ from the configured size, the surface is made
  again and `Gpu2d.windowResized()` says so. On iOS each change of the window's size is logged
  with every size it has.

## 0.4.339, 2026-12-27: lib/Process, start a program and talk to it

- lib/Process (docs/process.md) starts a program with its arguments, a folder and an environment,
  in a process group of its own, on macOS and Linux. Its stdin, stdout and stderr are
  non-blocking pipes a lib/net Poller can watch; `processReadLines` gives their whole lines.
  SIGINT, SIGTERM and SIGKILL go to its group, and `processExited` gives its exit code (128 + the
  signal when one ended it). None on iOS, Windows or WASM: `processStart` says so. Case 1800.

## 0.4.338, 2026-12-27: a Mac app bundle that opens its links

- `tools/macos/make-app.sh` makes a Mac app bundle from a built program: its Info.plist (bundle id,
  name, a URL scheme the app opens), a launcher that gives the program its folder and settings
  (Launch Services starts it from `/` with nothing set) and its log, ad hoc signed, registered
  with Launch Services (docs/app-links.md, "On the Mac").
- lib/AppLinks on macOS: a link to such an app (`open myapp://...`, a browser's link) reaches
  `nextAppLink`, at a cold start and while it runs. The runtime handles the GURL Apple Event
  itself, and the file drop SDL turns it into once its window runs (a dropped "file" that is a
  link goes to AppLinks, not to the drop). The header's constructor installs once however many C
  files include it.

## 0.4.337, 2026-12-27: a header's condition ends at the block's `{`

- In the condition of an `if`, `else if`, `loop`, `match` or `when`, the first `{` outside
  parentheses and brackets starts the block. A condition that ends in a capitalized name
  (`if format is not WGPUTextureFormat_RG11B10Ufloat {`) was read as the start of a struct literal,
  with the error lines later at the block's closing brace.
- **Breaking:** a struct literal straight in such a condition now needs parentheses
  (`if (Point { x: 1, y: 2 }).x is 1 {`); without them the error says so. A literal as a call's
  argument is unchanged. Cases 1796 and 1797; docs/SYNTAX_RULES.md section 5.

## 0.4.336, 2026-12-27: comparisons of numbers in a const and in a `when`

- A const folds `<`, `<=`, `>` and `>=` of two numbers to a Bool
  (`const wideAtlas: Bool = atlasSide >= 2048`): Floats when either side is one, whole numbers
  exactly, a UInt64 above the Int range more than every signed value. A Bool or a String on one
  side is an error that says the comparison needs two numbers.
- A `when` condition reads numbers: literals, number consts, unary minus, arithmetic, the four
  comparisons and `is` of two numbers. So `when wideAtlas` and `when atlasSide >= 2048` both work.
  Cases 1799, 1794 and 1795.

## 0.4.335, 2026-12-27: lib/net builds without sockets again

- 0.4.334's `socketPeerAddress` called the socket layer in every build; a build without POSIX
  sockets (a WASM guest that uses lib/net's ECS server types) failed. Its stub answers "no address"
  there, as the other calls' do.

## 0.4.334, 2026-12-27: a connection's client address

- lib/net: `socketPeerAddress(socketId)` (getpeername as text; an IPv4 peer of an IPv6 socket as
  its IPv4 text). lib/net's ECS server keeps each connection's peer address from its accept, and
  its client address: the peer's, or behind a proxy the server trusts (`HttpServer.trustedProxies`,
  such as "127.0.0.1" for a reverse proxy on the host) the last address of X-Forwarded-For.
  `requestClientAddress(server, event)`, `connectionClientAddress(server, entityId)` (a WebSocket's
  is its upgrade's), `setConnectionPeerAddress` for a detached test connection. Case 1793.

## 0.4.333, 2026-12-27: lib/Camera, a QR code scanner

- `Camera` (docs/camera.md): the camera's access (`cameraAccess`, `cameraAskAccess`; the answer
  wakes the frame loop) and a scanner that reads QR codes with AVFoundation's metadata output on
  iOS and macOS, its picture a layer over the window at a rectangle the program gives
  (`cameraScanStart`, `cameraScanMove`, `cameraScanStop`, `cameraScanTake`). The runtime gives the
  window's layer to such a native layer (`rae_gpu2d_host_layer`; none without a window). macOS
  programs link AVFoundation when they use it; there it starts only with
  NSCameraUsageDescription in the program's Info.plist (it refuses and says so otherwise). Case
  1792.

## 0.4.332, 2026-12-27: a QR code as SVG (qr 2.1.0)

- `packages/qr` 2.1.0: `qrSvg(symbol, quietZone)` writes a QR symbol as an SVG document for a web
  page (one path of the dark modules, crisp edges, a viewBox of whole modules; docs/qr.md).
  Case 1791 reads the path back into the modules.

## 0.4.331, 2026-12-27: HTTP replies with header fields, held requests, CBOR writing

- lib/http: `HttpField` and `httpAppendResponseWith` write a response's header fields beyond
  Content-Type and Content-Length (Set-Cookie, Location, Cache-Control, Content-Disposition, a
  security policy). A field whose name is not a token or whose value holds CR, LF or NUL
  (`httpFieldProblem`) turns the response into a 500 that says why, never a response with a
  smuggled header. More status reasons (201, 301 to 304, 401, 403, 409, 413, 415, 429, 503).
- lib/net's ECS server: `HttpReply.fields`, and `respondWith(server, event, reply)`. A request the
  app holds (`holdRequest`) is answered in a later frame by another system's result
  (`answerHeld(server, entityId, reply)`: a database worker's answer), its connection's later
  requests after it in order, never timed out or closed while it owes the answer (the
  `HeldRequest` table, beside `AwaitingResult`). `requestHeader(server, event, name)` and
  `requestBodyBytes(server, event)` read a request. Case 1790.
- `cbor/Cbor` writes CBOR too (`cborWriteHead`, `cborWriteInt`, `cborWriteBytes`, `cborWriteText`,
  `cborWriteArray`, `cborWriteMap`, `cborWriteBool`, `cborWriteNull`; shortest heads); case 1789
  writes appendix A's examples back byte for byte.

## 0.4.330, 2026-12-27: an X.509 name's attributes

- `crypto/X509`: `x509NameAttribute(name, oid)` reads any attribute of a Name (a certificate's
  `subject` or `issuer`): the organization (2.5.4.10), the unit (2.5.4.11), the country (2.5.4.6);
  `x509CommonName` is it for 2.5.4.3. A WebAuthn server checks an attestation certificate's unit
  ("Authenticator Attestation") with it. Case 1491 reads Apple Root CA - G3's.

## 0.4.329, 2026-12-27: lib/cbor, and base64url

- `cbor/Cbor` (docs/cbor.md) decodes CBOR (RFC 8949) in plain Rae, as `crypto/Der` reads DER: a
  flat list of items in pre-order with where each starts and ends, map lookups by an integer or a
  text key, an item followed by other bytes (`cborDecode` gives its end), and the diagnostic
  notation. Integers, byte and text strings (UTF-8 checked), arrays, maps (a key twice is refused),
  tags and simple values; floats and indefinite lengths are refused with the reason. What WebAuthn
  needs (an attestation object, a COSE key). Case 1789: every example of RFC 8949's appendix A.
- `text/Base64`: `base64UrlEncode` and `base64UrlDecode` (RFC 4648 §5, no padding), as WebAuthn,
  JWS and JWT write it; case 1789 checks RFC 4648's vectors.

## 0.4.328, 2026-12-27: a TLS connection may trust a CA of its own

- lib/net: `networkConnectTlsTrusting(host, port, anchorDer)` and
  `networkConnectWebSocketTrusting(url, anchorDer)` (and `networkOpenTrusting`) also trust the CA
  certificate `anchorDer` besides the system's trust store, for that connection alone: a server
  with a CA of its own, as a local test CA or a private host's. The chain is checked as usual (its
  name, its dates). `networkCertificateDer(pem)` gives a PEM certificate's DER. On Apple
  (Network.framework's verify step with SecTrust); on Android it does not open yet, never checking
  less than asked. checks/networkTrustAnchor (its run.sh) checks it against `openssl s_server`.

## 0.4.327, 2026-12-27: WASM modules instantiate on an iPhone

- WAMR's iOS and iOS simulator libraries use software bound checks (tools/wamr/CMakeLists.txt):
  the hardware bound check reserves 8 GB of address space for every module memory, and iOS
  refused it, so `wasmInstantiate` failed on a device for any module ("allocate linear memory
  failed"). The new check checks/wasmInstantiate instantiates and calls a module on a device
  (iPhone 15 Pro, iOS 27.2.1). A WAMR library built before this is rebuilt
  (`tools/wamr/build.sh`: its CMakeLists.txt changed). Measured with SUMU's Tetris on that iPhone:
  2.7 ms a frame interpreted, against 0.43 ms for its native library.

## 0.4.326, 2026-12-27: a hosted guest's native library on an iOS device

- `rae build --target hosted --native --ios` builds a hosted guest's native library for an iOS
  device (arm64, Xcode's iOS SDK, `RAE_IOS_DEPLOYMENT_TARGET`), and tools/ios signs every `.dylib`
  and `.so` an app carries with the app's own identity (`tools/ios/sign-bundled-code.sh`, a
  post-build step of the Xcode target), so a host app on iOS can open a guest's library from its
  own files (docs/hosted-target.md "On iOS"). Checked by hosted-check (the build) and on an
  iPhone 15 Pro (a host running Tetris's library, 424 us a frame).

## 0.4.325, 2026-12-26: foliage cards' bounds fixed; the Hi-Z culling off by default

- A mesh's sphere (`MeshStore meshBoundsOf`) now holds its foliage cards as they are drawn: a
  card's corner turns round its card's center to face the camera (`leafCardOffset`), so it may land
  as far out as the center's distance plus its own from the center; from the raw corners the sphere
  was too small by up to two card sizes. A tree's crown then hid its own sphere from the Hi-Z
  culling (trees in view were not drawn, while the camera moved in a game's fight), and the view and
  size culling cut such meshes too soon at the screen's edges. Case 1788.
- The Hi-Z occlusion culling (0.4.322) is off unless `RAE_HIZ=1`: it saved no time one could
  measure in that game, and a swaying crown can still lean outside its sphere (a swaying instance's
  sphere is now tested 15% larger). `HiZCull hiZEnable` turns it on (case 1786).

## 0.4.324, 2026-12-24: the volumetric clouds' march a third cheaper; each cloud pass's A/B

- The volume march (`cloud_volume.wgsl`, the volumetric tier's trace and the bake) reads the cloud's
  shape once a step: inside a cloud each step read the field map and the height profile twice
  (the coarse shape, then the full density over it); now `volumeShapeAt` gives the shape and
  `volumeDetail` builds on it, the same arithmetic. And the field map is read through a linear
  sampler (one filtered fetch, where four loads were blended by hand; a 16-bit float texture, so
  the filter keeps its precision). The look is the same (screenshots at noon, dusk and in rain).
  A game's perf scene on a Mac (`RAE_AB` against the old march in one launch): about 1.2 to 1.8 ms
  less a frame, of the march's 4.65.
- `RAE_AB` switches for each cloud pass (app3d/AbTest; `CloudShadow CloudPassesOff`):
  `cloudShadow`, `cloudField`, `cloudTrace`, `cloudResolve`, each left out with what reads it
  reading its last result (docs/profiling.md). In that scene they saved 1.3 to 3.0, 0.4, 4.65 and
  0 ms; all the clouds 5.0.

## 0.4.323, 2026-12-23: small things culled by their size on the screen; draw calls counted

- Size culling (`ViewCull sizeCullShare`, `viewCullScreenPixels`, `viewCullInstanceSphere`): an
  instance batch's instance whose sphere is under `RAE_SIZE_CULL` pixels across on the screen
  (default 2; 0 none) is not drawn, and up to twice that it fades out through the records' own
  dither fade (`GbufferRecord` [40..42]; not over a level cross-fade already running), so it
  leaves without a pop. In the G-buffer pass after `beginPass` (its projection gives the pixels a
  metre is across: `GbufferCache sizeCullScale`); the shadows keep theirs. The frame log says how
  many were left out.
- The draw stats count draw calls (`DrawStats calls`): the frame log's `[draws]` lines say
  "N instances in M draws", for each kind too.
- Case 1787 (the rules).

## 0.4.322, 2026-12-23: Hi-Z occlusion culling of the instance batches

- The G-buffer pass's instance batches are culled on the GPU against the last frame's depth
  pyramid and drawn with one `drawIndexedIndirect` each (docs/hiz-culling.md; `lib/HiZCull.rae`,
  `lib/hiz_cull.wgsl`, `GbufferHiZ drawRecordsHiZ`). The compute runs at the pass's end, its own
  submission before the pass's. Needs the device's indirect-first-instance, now asked for where
  the adapter has it (`gpu/DeviceFeatures`); `RAE_HIZ=0` turns it off, `RAE_HIZ_SLACK` /
  `RAE_HIZ_MORE` make the tested spheres larger, `RAE_HIZ_COUNT=1` reads the survivors back for
  the frame log. The shadow passes keep their own culling.
- The depth pyramid is now the MIN chain its comment said it was (with reverse Z, the farthest
  depth of each texel's area): it took the max (the nearest). Only example 133 asked for it.
- `gpu/GpuRenderPass recordDrawIndexedIndirectInPass`.
- `Gbuffer.rae` met its line cap: the one-at-a-time draws (`draw`, `drawInstance`) moved to
  `GbufferDraw.rae` (open it where they are called).
- Case 1786.

## 0.4.321, 2026-12-23: the impostor bake reads the large pictures

- The impostor bake (`lib/impostor_bake.wgsl`, `ImpostorBake.rae`) binds the large material
  pictures at `surfaceLargeBinding` as the static passes do (`SurfaceImages
  surfaceImageLargeEntries`) and reads a part's layer from `surfaceLargeLayerBase` from them
  (`bakePictureGrad`); before, such a layer read the small array's last layer. API:
  `bakeTexturedImpostorAtlas`, `rebakeImpostorAtlas`, `recordImpostorBake` and
  `recordImpostorViews` take `largeImages` (a renderer's `GbufferCache surfaceImagesLarge`; an
  empty one is a single white texel). Case 1785 (a box baked from a large blue picture and one
  from a small red one, read back).

## 0.4.320, 2026-12-23: normal pictures projected along an object's axes; the frame's sign fixed

- `Material3d normalTextureProjected`: a material's normal picture projected along its object's
  own axes, a repeat every so many meters (0.1 to 40), from the axis the surface faces most, for a
  mesh with no usable coordinates (a vehicle's body). It moves with the object and needs no mesh
  coordinates or tangents (`gbuffer_static_surface.wgsl surfaceProjectedNormalOnto`). Its length
  rides on the record's mode float too: mode + 2 x (layer + 1) + 2048 x (tenths of a meter)
  (`GbufferRecord setInstanceNormalPicture`, `staticNormalProjected`).
- Fixed: the screen-derivative frame that lays a surface detail's or a normal picture's bend over
  a mesh's coordinates (`surfaceBendAlong`) was turned round (WGSL's `dpdy` runs down the screen,
  GLSL's up, and the frame was written as in GLSL), so every such normal was bent the wrong way:
  bumps drawn as dents, a road's grain and cracks inverted. Case 1784 now checks the coordinates'
  frame against the object's axes (the same light from both).

## 0.4.319, 2026-12-23: toon relief from a material's normal picture

- In toon shading a normal picture hardly showed: a band changes only where the bent normal crosses
  its edge, so a board's grooves showed only under grazing light. Now a toon surface's steep
  slopes from its normal picture or surface detail (how far the picture tilts it, `BrickOut
  relief`) are drawn darker, by up to the toon relief (`gbuffer_static_surface.wgsl
  toonReliefShade`: smoothstep from a tilt of 0.2 to 0.6), so a groove or a rivet's rim reads as a
  line in any light. Surfaces without a normal picture or detail, and gentle slopes (a wood grain,
  a road's aggregate), do not change. `Gbuffer setGbufferToonRelief` (default 0.45; 0 none),
  `RAE_TOON_RELIEF` for a comparison; carried in the frame uniform's `jitter.w`. Prototype numbers.
- Case 1784 checks it (a toon plane with a steep picture darker with the relief than without);
  example 159 draws its panels in toon with `RAE_TOON=1`.

## 0.4.318, 2026-12-23: a material's own normal-and-roughness picture

- `Material3d normalTextureLayer`: a static material's own normal-and-roughness picture beside its
  color one, in the same arrays (small, or large from `surfaceLargeLayerBase`), packed as a surface
  detail's normal map: red and green bend the normal along the picture's u and v (0.5 flat), blue
  scales the roughness (0.5 as the material's). Over the color picture's coordinates and tile, or
  the mesh's own on a plain material with no color picture. No mesh tangents: the frame comes from
  the coordinates' and the position's screen derivatives (`gbuffer_static_surface.wgsl
  surfaceBendAlong`, now shared with the surface details). The static G-buffer and forward passes
  read it (`staticSurface`); the shadow pass does not need it.
- The draw record has no free float and the image code no exact-float room for a whole layer, so
  the layer rides on the shading mode's float [38]: the mode (0..1) plus 2 x (the layer + 1)
  (`GbufferRecord setInstanceNormalPicture`; the static shaders take them apart with
  `staticShadingMode` and `staticNormalLayer`). `addInstance` and `drawInstance` set it from the
  material.
- `SurfaceNormalPictures surfaceNormalPixels`: such a picture made from a height field and
  roughness factors (wrapping round, so it repeats without a seam). `rendererQueueSurfaceDataImage`
  queues a PNG whose values are data, not colors (a normal map: kept as they are, where a color
  picture's are decoded from sRGB), small or large. A surface detail's roughness factor now scales
  what the surface had (a material's normal picture under a detail), as the material's own does.
- Case 1784 (a plane's light turned by a bent normal picture, kept by a flat one, alike from a large
  picture on a plain material); example 159_normal_pictures (three panels under a circling sun:
  plain, wooden boards, a riveted metal plate).

## 0.4.317, 2026-12-23: large material pictures (2048)

- A second material picture array for the large pictures (`SurfaceImages` now has a `side`; the
  renderer's `GbufferCache surfaceImagesLarge` is 2048 a side): a road's whole pavement, a scanned
  texture at its own size. A material's `colorTextureLayer` from `surfaceLargeLayerBase` (500) is
  that array's layer, so the image code and every material stay as they were; the static G-buffer,
  forward and shadow cut-out shaders bind it at `surfaceLargeBinding` (31; `surfaceImageLargeEntries`
  fills the bindings between with skips) and read it through one helper
  (`gbuffer_static_surface.wgsl surfacePictureGrad`). `rendererQueueSurfaceImageLarge` (a 2048 PNG)
  and `rendererQueueSurfaceImagePixelsLarge` (a picture made in memory), flushed with the small ones.
  About 22 MB of GPU memory a layer with its mips. Not yet in the impostor bake (a tree's pictures
  stay 512). Case 1783.
- Binding arrays (wgpu's native `binding_array<texture_2d<f32>>`, one binding of textures of any
  size, chosen per material) would hold every size in one place, but WebGPU in a browser does not
  have them and Rae builds for the web too: a second array of a fixed larger size works on every
  target, so it is that for now.

## 0.4.316, 2026-12-23: screen-space reflections on wet ground, glass and smooth metal

- Screen-space reflections on the opaque surfaces (`lib/ScreenReflections.rae`, the lighting
  shader's `fsReflect` in `deferred_light.wgsl`): after the lighting and the local lights the lit
  image is copied, and one fullscreen pass, added into the lit target, marches each smooth pixel's
  reflected ray in world space (24 steps out to 60 m, bisected at the crossing, as the water's
  reflections do). Where it hits something on the screen it trades the sky cube's reflection
  (0.4.315) for that thing's light, by the surface's split-sum term and its material's AO, fading
  with roughness (full to 0.25, none past 0.55), toward the screen's edges and the ray's end; a miss
  keeps the cube's. A toon surface, whose light has no sky reflection, gets the whole reflection when
  it is smooth enough (painted ground wet in the rain). No temporal accumulation. On by default;
  `setRendererScreenReflections(renderer:, on:)` for a graphics preset, `RAE_SSR=0` to compare.
- Wet ground is a film of water: the terrain's and the up-facing static meshes' roughness goes toward
  0.12 by 0.7 of the wetness (`setGbufferWetness`; it was the terrain's only, times 0.55), and the
  meshes darken a little as the ground does, so wet roads, decks and yards take reflections.
- Cost in a game's perf scene on an M-series Mac: none measurable (GPU busy 17.3 against 18.0 ms
  dry, 14.2 and 14.5 against 14.5 and 13.5 in rain). Case 1782.

## 0.4.315, 2026-12-23: the sky cube, reflections with the clouds

- The lighting's reflections come from a sky cube with its levels filtered for roughness
  (`lib/SkyCube.rae`): 64 x 64 a face, five levels for roughness 0 to 1, drawn again every frame
  by one compute pass of five dispatches after the clouds (`lib/sky_cube.wgsl`: the sky model and
  the night sky without the sun's and moons' discs, the baked clouds' map where the frame has it,
  else the 2D cloud layer with the same cover and wind, the ground's light below the horizon;
  `lib/sky_cube_filter.wgsl`: each level the one above blurred by the spread its roughness adds).
  `shadeSurface` reads level roughness x 4 where 0.4.314 evaluated the sky model per pixel and
  blurred toward the harmonics; the diffuse light stays the spherical harmonics. Every shader that
  includes `deferred_shade.wgsl` gains two bindings, `envCube` and `envSamp` (the lighting pass 13
  and 14, `forward_entry.wgsl` 19 and 20, `forward_static.wgsl` and `forward_sdf.wgsl` 11 and 12).
  The baked clouds' lookup moved to `lib/cloud_baked_read.wgsl`, shared by the lighting and the cube.
  `RAE_IBL=0` turns the cube off with the rest of the image-based light. Cases 1781 (a mirror
  sphere: its upper half sees the sky, its lower half the ground; the cube's submissions retired)
  and 1780.
- Cost in a game's 74-bot match against 0.4.314: none measurable on an M-series Mac (GPU busy
  16.0 and 16.2 ms a frame against 16.0 and 16.5) or an iPhone 15 Pro (19.1 and 19.1 against
  19.2 to 19.8; a texture read where it was the sky model). A first build kept every frame's
  submission: a submission's slot is held till it is retired, so after about 4,000 frames every
  submission failed and the frame went black; the cube now retires its own (case 1781 checks it).

## 0.4.314, 2026-12-23: the sky's image-based light, the rim light off by default

- The deferred and forward lighting take their ambient from the sky itself: its radiance over 256
  directions a frame, projected on nine spherical harmonics on the CPU (`lib/SkyIrradiance.rae`,
  carried in the light uniform, now 864 bytes) for the diffuse light, and the sky model evaluated
  along each pixel's reflection for the specular, blurred toward the harmonics by roughness, through
  the split-sum term already there (`deferred_shade.wgsl` `skyIrradianceAt`, `skyReflection`). No
  cube texture: no shader gains a binding. The reflection has no clouds (only their dimming) and the
  blur is an approximation, not a prefiltered map. `RAE_IBL=0` turns it off (the two-color
  hemisphere). The toon path keeps the hemisphere.
- The sky's rim light (the sky's blue added at every silhouette) is off by default and drawn only
  where a material asks for it: `Material3d.rimLight` and `addSpriteInstance(rimLight:)` default to
  false, the G-buffer's mark is inverted (a negative roughness or sprite emissive now means "rim"),
  so skinned characters and forward surfaces get none. A game's character had a blue outline from it.
- `uploadLightUniform` moved to `lib/GbufferLightUniform.rae` (GbufferTargets was at the line cap).
- Cost in a game's 74-bot match: none measurable on an M-series Mac; about 0.7 ms of GPU a frame on
  an iPhone 15 Pro (19.3 against 18.6 ms), the frames the same. Case 1780.

## 0.4.313, 2026-12-23: instances culled to the camera's view

- Every instance batch (`GbufferInstanced drawInstances`), every terrain tile (`drawTerrainMesh`) and
  every skinned draw (`drawSkinned`) is left out when its mesh's sphere (MeshStore
  `meshStoreBounds`) through its model is outside the camera's four side planes (`lib/ViewCull.rae`,
  taken from the frame's view-projection); a batch keeps one instanced draw of the instances in
  view. The frame log says how many were culled. `RAE_VIEW_CULL=0` turns it off. In a game's views
  the G-buffer drew 50 to 65% fewer instances and 25 to 38% fewer triangles, the frames the same.
  Case 1779.

## 0.4.312, 2026-12-23: shadow casters only in the cascades they touch, the far cascades kept

- A shadow caster with bounds goes only into the cascades whose light box its sphere touches
  (`ShadowCull shadowCascadeMaskOf`); every mesh now has its sphere (`MeshStore meshStoreBounds`, from
  its vertices at upload and when they are written again). On a game's highway the first cascade
  drew 41 instances where it drew 1,079.
- `setShadowRefreshEvery(shadow:, every:)` draws each cascade again only every so many frames (the
  first every frame); a kept map is read with the matrix it was drawn with, a staggered cascade is
  fitted a tenth larger and drawn again at once when its kept box no longer holds the one it would
  have now. Example 142 takes `RAE_SHADOW_EVERY=1,2,3,4`. `RAE_SHADOW_CULL=0` turns both off.
  Case 1778.

## 0.4.311, 2026-12-22: props that lean with their ground

- `PropPlacement` gains `up` (straight up by default): a prop on a slope, a rock or a stone, leans
  with its ground, its yaw turned about that up (`app3d/PropField propLeaningModel`). Far sprites
  stay upright.

## 0.4.310, 2026-12-22: a surface detail's mask and alternate

- `SurfaceDetail` gains `maskLayer` and `alternate`: a mask picture at the material picture's own
  scale whose red scales the roughness (0.5 as it is: a road's polished wheel paths, for the sun's
  sheen on them) and whose green blends from the detail to its alternate (another detail: a
  repair's asphalt over a concrete deck). A detail is 12 floats in the frame uniform now. Case 1776.

## 0.4.309, 2026-12-22: crown cards shaded leaf by leaf

- Crown cards (TreeKind treeCardsCrown) now shade as the full cards do. Each is round (its leaf
  card value 2, `LeafCards round`): the static surface shader bends its normal over a ball across
  its face (`cardBend`, `leafCardRoundness`), so a cluster is lit on one side and shadowed on the
  other in a round gradation, where one normal made it one flat tone. The section picture lights
  each leaf by its own mass's normal from above and in front (`LeafSection sectionCardLight`, its
  mean 1), so the leaves keep their own tones, and the crown cards are darker lower in the crown
  (`LeafCards crownOcclusion`), as the full cards are. Case 1777.

## 0.4.308, 2026-12-22: surface details and anisotropic material pictures

- A static material's picture can carry a surface detail (`SurfaceImages SurfaceDetail`,
  `RendererImages rendererAddSurfaceDetail`, `Material3d surfaceDetail`): a tiling color layer and
  a normal-and-roughness layer repeated over the picture, for the fine grain a large picture cannot
  hold (a road's scanned aggregate under its painted wear). The detail's color multiplies the
  picture's at twice its value, its normal map (red along u, green along v) bends the normal in a
  frame from the screen's derivatives (no mesh tangents), and its blue scales the roughness; each
  with a strength. Up to 8 a renderer, in a table at the end of the static pass's frame uniform; a
  material names one in its image code (50000 a step), so the draw record is unchanged. The
  G-buffer and forward static passes show it. Case 1776.
- `rendererSetSurfaceAnisotropy`: the material pictures' sampler takes up to that many taps along
  a footprint seen at a grazing angle (default 1, as before), so a road's detail stays sharp toward
  the horizon. `createSamplerMipped` gains `anisotropy`.

## 0.4.307, 2026-12-17: looks made from settings, and example 158

- lib/ColorLook makes a look from a few settings kept in git as text (a grey ramp, a gain per
  channel, protection of vivid colors, a yellow shift); `tools/colorLook` bakes a `.look` into a
  `.cube` (ColorLut gains `colorLutText`, a .cube writer). Example 158 shows the forest walker
  through a teal sci-fi look and a warm dusk: L toggles, J and K step through a folder, `RAE_LUT`
  shows any `.cube` file or folder. Case 1775.

## 0.4.306, 2026-12-17: color lookup tables (looks from .cube files)

- `ColorGrade` gains `lutPath` and `lutStrength`: the composite pass maps every displayed color
  through a 3D `.cube` table after the tone curve and the grade, before the UI, mixed in linear
  light. No table or strength 0 is the image as before. `RAE_LUT=<file>` and `RAE_LUT_STRENGTH`
  try a look in any app. lib/ColorLut reads the file (and says what is wrong, on which line) and
  does the same lookup on the CPU; the GPU holds the table as a 2D strip, so it works on every
  target. docs/color-lut.md; case 1774.

## 0.4.305, 2026-12-17: the shell's animations and ambient effects follow RAE_FIXED_DT

- `animationRunAt(world:, uiSystems:, nowSeconds:)` and `ambientEffectsRunAt(...)` step on a clock
  the caller gives; the shell's `runUiSystems` / `runScheduledUiSystems` pass `Gpu2d.nowSeconds()`,
  which `RAE_FIXED_DT` makes a fixed step a frame. `animationRun` and `ambientEffectsRun` read the
  real clock, so a headless capture of an animated or smoking scene landed on another moment each
  run (121's Coverage sample differed from itself by 0.2%); it is now the same every run, and
  matches its reference again.

## 0.4.304, 2026-12-17: the UI editor opens data documents read only, and the writer writes scenes only

- `lib/ui/SceneWriter` `sceneWriteRefusal(scene:)` says why a document is not written (a data
  document, a theme, a file that did not parse); `writeSceneText`, `writeSceneTextWith` and
  FrameWriter's `writeFrameEdits` answer "" for it, and a caller leaves the file as it is. An
  ordinary scene keeps its own top-level sections and pending app components (case 1773).
- Example 121 opens a data document read only: nothing is mounted (a page still mounted from the
  previous file is taken down), the status gives its schema and version, the Files panel opens on it
  with its source in the preview, and a save is refused with the file unchanged
  (docs/ui-editor-design.md "Data documents").

## 0.4.303, 2026-12-17: the shell's text fields read the UI's press

- `uiTextFieldsStep(world:, uiSystems:, ui:)` takes the frame's `UiInput` and reads a press anywhere
  from `ui.pointer.pressed`, instead of reading the device (`Gpu2d.pointerPressed`), which the
  world-input gate refuses in lib/app3d. `runWalkerGame` passes its own; an app with its own frame
  loop passes the UiInput it gave `updateUiInput`.

## 0.4.302, 2026-12-17: data documents beside scenes, never taken for one

- `DataScene.raesceneKind(doc:)` says from a parsed header whether a `.raescene` is a scene (with
  `nodes`), a theme (without), a data document or unknown, and `parseScene` records it on the
  `Scene` (`scene.kind`). A data document loaded as a scene (also by the 3D loader), imported,
  mounted by a `SceneInstance` or a ListView row, or given to `parseTheme` / `loadUiAssets` is
  refused with the reason and a pointer to `DataScene.loadDataScene`: it is not registered, its
  `assets` add no texture or font and nothing in it is a theme token. `rae watch` restarts on a
  nested data document's edit, the iOS and Android staging copy it, and
  `tools/scale-ui-lengths.py` leaves it as it is. docs/ui-scene-format.md section 68, case 1772.

## 0.4.301, 2026-12-17: data .raescene files, read without a world

- `lib/DataScene` reads a data-only `.raescene` (`"type": "Data"`, envelope `version` 1, the
  application's `schema` and `schemaVersion`, a `data` object) from a file (`loadDataScene(path:)`,
  a `lib/...` path through `Sys.readAsset`) or from text (`parseDataScene(source:, text:)`), with no
  world, UI, renderer or window. It checks the envelope and leaves the schema to the application:
  the result owns its parsed document, gives the payload (`dataPayload`) and its source, and says
  what is wrong with the source and the field (a missing file, bad syntax with its line and
  column, a missing or mistyped field, another `type`, an unsupported envelope version).
  docs/ui-scene-format.md section 68, case 1771.

## 0.4.300, 2026-12-16: text fields work in every app on the 3D app shell

- Only the file browser and example 106 ran the text field system, so in an app on the walker
  shell (app3d) a tap on a .raescene `TextField` gave it no focus, a phone's keyboard never came
  up and nothing typed reached it. `runWalkerGame` now runs it every frame after the game's update
  (app3d/UiTextFields `uiTextFieldsStep`) and asks for a frame when it changes something; an app
  with its own frame loop calls the same step. Case 1770.

## 0.4.299, 2026-12-16: iOS, the view stays whole when the keyboard comes and goes

- On iOS, SDL moved its view for the on-screen keyboard and set its frame from the status bar's
  orientation, which can say portrait in a landscape-only app: the frame's width and height were
  swapped and the app drew in about half the screen from the first keyboard on, after it had gone
  too. The view is now kept at its window's whole bounds (read each frame with `keyboardHeight`;
  an app lays itself out round the keyboard), and a frame put back is logged.

## 0.4.298, 2026-12-16: the 2D glow allocates nothing a frame

- A frame with `Gpu2d.beginGlow` blocks allocated a dozen times (more with many image runs: a game
  saw 84 at the median and 1419 at p95) for the glow's prepass: a bind group for each blur pass
  and image run, and a command buffer's use lists. The blur's bind groups are now kept for the
  layer's views and each image run's by its texture, mask and buffer, and the manager keeps a
  second spare set of recording use lists for a frame's second command buffer. A busy glow frame
  allocates 0, the same as without the glow (checks/gpu2dGlowAllocations).

## 0.4.297, 2026-12-16: remote walkers put at their walker's height

- A remote walker's character more than 3 m from its pose is put there at once at the pose's
  height (`RemoteCopyDrive.remoteSnapFeet`), not its own old height: one that went up onto a hill (a
  teleport, a respawn) was put inside it, one that went down into a valley fell from the old height.
- A character lying knocked down far from a walker that stands gets up at the next step and is put
  there (`remoteGetsUpToFollow`), instead of lying where it fell until it got up by itself.
  Case 1769_remote_walker_snap.

## 0.4.296, 2026-12-16: an image's size by its key allocates nothing

- `Gpu2d.imageKeyWidth` / `imageKeyHeight` (and the canvas's GPU-bytes counts) copied the whole
  image record to read one number: its source path and, for an image made in memory, its kept
  pixels, one allocation (or more) a call. They read it through a view now and allocate nothing, so
  a frame can ask (checks/gpu2dStillFrame asks every frame).

## 0.4.295, 2026-12-16: additive blending and a glow for 2D effects

- `Gpu2d.setBlendAdditive(canvas:, on:)` draws the next shapes and images additively (their
  premultiplied color with alpha 0, which the canvas's blend adds): light adds up where effects
  overlap, with no other pipeline and in the same draw order. Text is drawn as before.
- `Gpu2d.beginGlow` / `endGlow` make what is drawn between them bloom: drawn into the frame as
  usual, and drawn again a quarter (or an eighth) of the frame's size, blurred and added over the
  frame where the first block ends. `setGlow(intensity:, radius:)` and `setGlowEnabled` (the quality
  lever). It never breaks the frame's render pass: a command buffer of its own draws and blurs the
  layer before the frame's, and the halo is one bilinear read a pixel. On a Mali-G57 phone at
  1080 x 2340 it holds 60 fps and costs 2.1 to 2.4 ms a frame; on the Mac about 1 ms.
- The 2D box and image shaders read `uXform[1].z`, pixels each quad grows by (0 in the frame).
- Example 157 (lightning, sparks and a flash over a busy board, three looks), `checks/gpu2dGlow`,
  docs/gpu2d-quality.md "Additive and glow".

## 0.4.294, 2026-12-16: reliable messages wait for room; unreliable game messages

- A reliable message that finds its connection's send window full waits behind it, in order, and
  goes out as acks free slots (`lib/net/Connection` connectionSendReliable); only past 16 windows'
  worth of waiting bytes is one refused, counted in `stats.reliableRefused` (with
  `reliableWaited` and `reliableWaitingMost`). A game that sent a pose every frame reliably kept a
  host's window full and lost whatever it sent last in a frame without a word.
- `walkerNetSendToPlayers` answers false when a player's connection refused;
  `walkerNetSendToHostUnreliable` and `walkerNetSendToPlayersUnreliable` send state the next
  message replaces; `walkerNetSendStats` sums a side's waited and refused messages
  (docs/walker-net.md "A game's own messages", case 1768_reliable_waiting).

## 0.4.293, 2026-12-16: the device's choices logged where they are the lesser path

- The once-a-run lines of 0.4.288 to 0.4.291 (`[gpu] shader-f16`, the lit image's format, the
  `[quality]` detection) are logged only where the device took the lesser path: no 16-bit shader
  floats, the lit image in rgba16float, a step detected below High or named by `RAE_QUALITY`.
  `RAE_DEVICE_LOG=1` logs all three. A capable machine's log, and so a test's output, is the same on
  every such machine again: eight windowed cases had failed on them (docs/profiling.md "The device's
  choices in the log").

## 0.4.292, 2026-12-16: the 2D canvas draws a triangle

- `Gpu2d.drawTriangle(canvas:, x0:, y0:, x1:, y1:, x2:, y2:, color:)` (`canvasDrawTriangle`) fills a
  triangle given by its corners, in either winding, antialiased at any angle: one primitive of the
  frame's box draw (`gpu2d_box.wgsl` mode 5, the signed distance to the triangle), turned by the
  canvas rotation and placed by a stage like a box. docs/gpu2d-quality.md "A filled triangle",
  checks/gpu2dTriangle.

## 0.4.291, 2026-12-15: quality on Auto, by the device

- The quality setting starts on Auto: the step the device is detected at (`app3d/QualityDetect`): a
  desktop High, an iPhone, iPad or touch browser Medium, an Android by its memory and its GPU's name
  (the list in the module). `SettingsState.qualityAuto` and `qualityDetected` sit beside `quality`,
  which still holds the step in force; `settingsQualityPick` picks one by hand (Auto off),
  `settingsQualitySetAuto` returns to Auto, `settingsQualityLabel` / `settingsQualitySettingLabel`
  name them ("Auto (Medium)"). Saved as `quality=auto` or the step. `RAE_QUALITY` names a step;
  `RAE_DEVICE_PLATFORM`, `RAE_DEVICE_GPU`, `RAE_DEVICE_MEMORY_MB` fake a device.
- **A change for apps:** with no `RAE_QUALITY`, an iPhone now starts at Medium (it was High).
- The settings panel has an Auto button; its Mid button reads Medium.
- The panel's slider handling moves to `app3d/SettingsSliders` (an app calling
  `settingsUpdatePointer` and the other slider updates opens it).

## 0.4.290, 2026-12-15: the lit image's format switch

- The lit HDR image and its bloom chain stay rg11b10ufloat where the device renders to it.
  `RAE_LIT_FORMAT=rgba16f` keeps rgba16float on any device, for comparing, and a "[gpu] the lit
  image and its bloom in ..." line says which a run got.

## 0.4.289, 2026-12-15: neighboring texels four at a read

- The deferred lighting's SSAO upsample gathers the AO's four half texels in one `textureGather`
  (`lib/ssao_upsample_gather.wgsl`), its cloud map is read with one bilinear read instead of four
  texels blended, and the depth pyramid's first level gathers its four depths. The lighting pass
  binds a clamp-to-edge sampler (binding 12). `RAE_GATHER=0` composes `lib/reads_single.wgsl`
  instead of `lib/reads_gathered.wgsl`, the reads one at a time, for comparing.
- The lighting shader's variants are chosen in the new `GbufferLightShader` module.

## 0.4.288, 2026-12-15: half floats in more of the per-pixel work

- The precision prelude (`half` = f16 with shader-f16, else f32) now reaches the composite's tone
  curves and grading (on the exposed color brought under 64, hue kept), FXAA's luma and edge
  direction, SMAA's edge lumas, the SSAO's occlusion and blur, the grass blade's color and the baked
  clouds' blend. HDR color sums (the bloom, the AA's blends) stay f32. A "[gpu] shader-f16" log line
  says which `half` a run got.
- Drawing the GPU grass (`grassDraw`, its forward pipeline) moves from `GrassCompute` to the new
  `GrassDraw` module: a program calling `grassDraw` opens `GrassDraw` too.

## 0.4.287, 2026-12-15: a centered text that wraps stays in its node

- A wrapped Text (`wrapWidthMode: NodeWidth`) with a centered or end-aligned style places each line
  in the node: centered on its middle, or ended at its right. Before, it was placed as if the whole
  text were one line, so its lines started far left of the node (half of each outside a dialog).
  `Gpu2dText.drawTextWrapped` takes `align` (0 start, 0.5 center, 1 end) and `nextWrapLine`'s
  WrapLine has the line's `width`. Case 1766.

## 0.4.286, 2026-12-15: a const can use any const

- A const's initializer can name a const declared later in its file, one of another file of the
  program (by its name or qualified, `Tuning.sandShare`) and one of an imported module, not only
  earlier ones in the same file: consts are folded in the order they need each other. Consts that
  need their own value are an error naming them (`'const' initializer is circular: first -> second
  -> first`). What a const may contain is unchanged. Hand-folded sizes in lib/ (shadow and SDF
  buffer sizes) are written as the expression now. Cases 1764, 1765.

## 0.4.285, 2026-12-15: profiles show the wait for the screen's drawable

- The frame pacer records a zone "drawable acquire" around the wait for the screen's next drawable
  (gpu/FramePacing, gpu/Surface). `tools/perf-frames.py` counts it as waiting, not as the main
  thread's work, and says whether the frame was GPU bound; it notes that the GPU pass "composite"
  holds the upscale.
- The "[frames]" line (app3d/FrameLog `frameLogLine`, which takes the screen's size now) ends with
  "; screen WxH, the scene S of it (the scale is of the render ceiling)" after its earlier fields.

## 0.4.284, 2026-12-15: the spatial upscale made cheap

- The composite's spatial upscale is a Catmull-Rom bicubic in five bilinear reads with a light
  sharpening and an anti-ringing clamp, its weights and blending in `half` (f16 with shader-f16,
  else f32), instead of the edge-aware 12-read one (about 5.6 ms of GPU a frame on a phone). Same
  switch: `RAE_UPSCALE=bilinear`.

## 0.4.283, 2026-12-15: a spatial upscale for the render scale

- A scene drawn below the screen's size (dynamic resolution, app3d/RenderScale) comes up by an
  edge-aware spatial upscale in the composite pass (`lib/deferred_composite.wgsl` `upscaled`, after
  the ideas of AMD's FSR 1 EASU, written new) instead of one bilinear sample: 12 texels, the local
  edge's direction and strength, a kernel stretched along the edge, a light sharpening, the result
  clamped to the four nearest texels. Same on every backend; the UI is still drawn after it at full
  resolution. `RAE_UPSCALE=bilinear` keeps the old stretch for comparing.

## 0.4.282, 2026-12-15: tree leaf cards a setting, crown cards the default

- How trees' leaves are drawn is a setting an app passes (treeGen/TreeKind `TreeCards`:
  `treeCardsFull()`, or `treeCardsCrownOf(near:)`, the middle level a quarter of it). **Crown cards
  with 100 a tree are the default** (`treeCardsDefault`); a program that wants today's full cards
  passes `treeCardsFull()`. `RAE_TREE_CARDS=full|few|crown` and `RAE_TREE_CROWN_CARDS` still
  override (`treeCardsWanted`).
- `addTreeSetKinds` takes `cards:`; so do the stylized and reference sets' builders, `kindLeafLevels`,
  `referenceLevelParts`, `referenceImages` and `addReferenceKind`. `TreeForestSettings.cards` (the
  default unless set). The crown cards' leaf picture has its own name.
- `rebuildTreeSetKinds` changes a finished field's tree kinds to another setting while the app runs
  (built apart, swapped in, impostors baked again, `propFieldBatchesAgain`); each setting is built
  once and kept in `TreeSetBuilds`, as meshes are never freed. Tree lab:
  `RAE_TREELAB_REBUILD_CARDS=full|<count>`.

## 0.4.281, 2026-12-15: crown cards, their count a setting; tree run-time shapes

- Crown cards (`RAE_TREE_CARDS=crown`, a run-time option, treeGen/LeafCards `leafCrownCards`):
  `RAE_TREE_CROWN_CARDS` sets the near level's cards a tree (100 when unset, `treeCrownCardsNear`),
  the middle level about a quarter (`treeCrownCardsMiddle`). A tree asked for more cards than it has
  leaf masses splits each mass into cards for its share of the crown (`leafCrownSplitCards`). Every
  card shows the kind's section picture (treeGen/LeafSection), baked from its own leaf cards.
- `RAE_TREE_CARDS=few`: bigger leaf cards, each carrying a splat of the same leaves.
- Grass tufts: a card a clump of blades, as a run-time shape.
- Today's leaf cards stay the default.

## 0.4.280, 2026-12-14: the umbrella pine leaves the stylized tree set

- The stylized tree set (stylizedTrees/StylizedTrees) listed the umbrella pine as its species 1,
  though it was the one tree there still built from the old leaf-patch forms, the low-poly set's
  technique (that set keeps its own umbrella pine). It was planted only with
  `RAE_STYLIZED_UMBRELLA=1`, but built, baked into the impostor atlas and listed. Now the set has
  nine species and the warm broadleaf's five varieties; the species after it move down by one
  (`speciesCypress` 1 to `speciesBirch` 8, `speciesWarmBroadleaf` 9, `stylizedBushKind` 14). A
  program that names the constants needs no change; one that wrote the numbers does. The warm
  broadleaf keeps the same share of the stands, so the same trees stand in the same places.
- `RAE_STYLIZED_UMBRELLA` is removed, and case 1228 with it (the low-poly set's levels are case
  1254); case 1253 checks the set has no umbrella pine.

## 0.4.279, 2026-12-14: a list re-points its rows without making what it already has

- A virtual list re-pointing a pooled row at a row coming into view (as it scrolls) found each
  binding's node by name in the row's page (its name made each time), copied the cell and made a
  SceneOverride, three Strings, to write it. A row's binding targets are found once now and kept
  (`uiSystems.listRows.rowTargets`, `ListRowTargets`, while the ListView is the same); the cell is
  read in place and written with `applyOverrideField` (new ui/SceneOverrideWrite, over views; it is
  what `applyOverride` does), which copies only what the field keeps. An OnClick field is written
  with one copy, not a String made and then copied.
- The hit index, with the list's children in another order, was built new each time: a map for each
  space and a list for each cell. `hitIndexRebuild` empties and refills its own spaces, cell lists and
  entries now; a space keeps its cell size while its nodes' average stays within a quarter of it.
  collections/IntMap has `slotCount` and `modSlot`, to walk its values in place (case 1765).
- A known page's scroll position is written in place (`rememberScroll` made its key every frame).
- Measured (checks/uiFrameAllocations, docs/profiling.md): the frame re-pointing a row, the most a
  scrolling frame allocated, 251 with 100 rows (176 with 10) before, 56 (41) now; the check holds
  it within 20 of the short list's. In SUMU's TODO, a frame of 60 tasks settling after a drag went
  from about 330 to 57.

## 0.4.278, 2026-12-14: Gpu2d writes a frame's buffers once, not once a flush

- A flush adds its boxes, glyphs and image blocks after the frame's others in one storage buffer each
  (lib/Gpu2dUpload) and draws them from its first instance; each clip of the frame has one 256-byte
  slot in one uniform buffer, bound at its offset; the viewport's transform is staged. The frame's
  close writes them all, one `wgpuQueueWriteBuffer` each, before the submit. wgpu makes a new staging
  buffer for every write (a Metal buffer, a call into the kernel), and a frame that flushed often
  spent most of its CPU time there: Tetris replayed in SUMU's Shell (22 flushes) took 323 to 345 us a
  replay, now 27 to 29 us, and the Shell's main thread does about half the CPU work for the same
  frames. What is drawn is unchanged: ten examples' screenshots are identical to 0.4.277's, and the
  Gpu2d hardware checks pass. A native app that flushes little gains little (Tetris on its own: a
  frame's median 563 us, now 541 us).
- lib/gpu: `bufferRangeRef(id, offset, size)`, a range of a buffer as a bind entry (`ResourceRef` has
  `offset` and `size`; size 0 is the rest of the buffer, as before).
- Gone: the per-flush instance buffers (`frameBuffers`), each atlas's (`buffers`), and the per-run
  clip uniforms (`clipUniforms`).

## 0.4.277, 2026-12-14: an arm64 AOT build no longer loses values, and a fault no longer hangs

- `rae build --aot arm64` has wamrc leave x18 alone (`--cpu=generic --cpu-features=+reserve-x18`).
  wamrc makes code for a Linux triple, where x18 is an ordinary register; Apple's systems reserve
  it and may clear it at any moment, so an AOT build lost values at random: a hosted lib/ui guest's
  font PNG failed its CRC or its Huffman trees in most runs (and trapped "out of bounds memory
  access" with software bounds checks). SUMU's Tetris now runs on AOT through its Shell, five
  runs of five. Rebuild every `.aot`.
- WAMR is built with `tools/wamr/signal-handler-once.patch`: its SIGSEGV handler, installed once a
  thread, passed a fault it could not place to the handler before it, which from the second thread
  on was itself; a crash in the host recursed until the stack ended and the process hung. Now it
  goes to the handler there before WAMR (Rae's crash report). Hardware bounds checks stay (75 ms
  against 94 ms with wamrc's own, for a 3.6 MB PNG's decode). The patch is in `builtFrom`: run
  `tools/wamr/build.sh` (or `./rae toolchain deps wamr`) once.
- hosted-check: a guest decodes lib/assets' 3.6 MB icon PNG as a module and on AOT 20 times
  (tests/hostedAtlasGuest, tests/hostedAtlasHost), then the host faults and must crash at once.

## 0.4.276, 2026-12-14: a host replays a guest's list without copying it again

- lib/hosted/HostReplay `hostedReplay` keeps the guest's mapped render list in `HostedAssets` and
  replays it as it is on a frame the host draws without a new list from the guest; it copies and
  maps it again only when the guest draws a new one or its assets change, and syncs the assets only
  after a call of the guest. One `HostedAssets` a guest, as before.
- lib/hosted/HostDraw copies each of the list's four arrays out of the guest's memory in one copy
  (`hostedGuestListInto`, into a list the host keeps), not a value at a time: about 2 us for
  Tetris's 7,300 floats, 25 us before. lib/NativeLibrary has the reads: `nativeIntsRead`,
  `nativeFloatsRead` (append many values at a native address in one copy) and `nativeAddressAt`
  (case 1764).
- Measured (docs/hosted-target.md "What a replay costs"): the rest of a replay's time, about 340 us
  for Tetris, is Gpu2d's own flushes, the same a native program pays.

## 0.4.275, 2026-12-14: Json writes without an allocation a character

- `Json.escape`, `Json.quote`, `stringify` and the JsonBuilder write into one growing byte list and
  make one String at the end. Before, escape made two Strings a character, and the builder and
  stringify copied all the text so far for every field, so a long text or a big array was quadratic.
  Quoting 10 KB is 2 allocations (was about 20,000), and an array of 10,000 items about 12 (was a
  String and a full copy per item). The output is byte-identical (case 1763). lib/Json is a module
  folder now (Read.rae parses, Write.rae writes); `import Json` is unchanged.

## 0.4.274, 2026-12-14: a WAMR library built from other glue is not linked

- `tools/wamr/build.sh` records the files it built lib/wasm's WAMR library from
  (`<install>/builtFrom`), and `rae` refuses to link a library whose files differ from the
  checkout's, or that has none: "WAMR's glue changed: run tools/wamr/build.sh". Before, a library
  built before a glue change was linked as it was and answered as the old glue did. The TSan gate and
  `tools/ios/gen-ios.sh` make the same check (`tools/wamr/check-install.sh`). An install built before
  this version is refused once: run `tools/wamr/build.sh` (docs/wasm-embedding.md).

## 0.4.273, 2026-12-14: a scrolling list, input and a running motion allocate nothing a frame

- A virtual list scrolling with the same rows built allocates nothing a frame (18 before): the
  list sync keeps each list's definition, distinct node ids and row pools on
  `uiSystems.listRows.definitions`, refreshed when the ListView changes. `stepUiInput` makes no
  hit-index key list (1-2 a frame before), a running `Loop` or animation track makes no step lists
  (4 before), `Gpu2d.textInput()` with nothing typed makes no String, and the debug overlay builds
  its fps and memory texts only when the numbers change. checks/uiFrameAllocations measures input
  and a running motion too.

## 0.4.272, 2026-12-14: a UI frame's paint allocates nothing

- The UI paint no longer makes a list for every painted parent in a world with a HoverScale or a
  PaintOnTop (paintChildrenG's hover ranks), and a middle-cut text that fits makes no String a
  paint: a still frame of a list with hover rows 13-16 allocations before, 0 now, the same with 10
  rows or 100. checks/uiFrameAllocations, docs/profiling.md "Allocations a frame".

## 0.4.271, 2026-12-14: a guest's package paths, in a module and a native library

- lib/wasm's files capability resolves a path's `..` by name inside the granted folder
  (`packages/theme/scenes/../fonts/x`, the way a package names its own files) instead of refusing
  every `..`; one that would leave the folder, an absolute path and a link out are still refused
  (tools/wamr/rae_wasm_glue.c; case 1760). A hosted module now finds such files: a guest whose
  scenes import a package's fonts draws its text.
- lib/hosted's replay takes a guest's absolute font atlas path as it is: a native library's guest
  shares its host's process, environment and all, so a package's folder it names is absolute.

## 0.4.270, 2026-12-14: a hosted guest's native library

- `rae build --target hosted --native` builds a hosted guest as a native shared library (.dylib,
  .so) with its own Rae runtime inside and only the guest functions visible. A host runs it with
  lib/hosted behind the same API as a module (`hostedGuestLoadNative`, or `hostedGuestLoadFile`,
  which picks by the file): the fastest of a guest's runtimes. Its log, its folder and its hosts
  reach the host through four more functions (docs/hosted-target.md "The native library").
- lib/NativeLibrary: a shared library opened in the program's process, a function called by name
  with 8-byte Ints, memory at a native address read and written.
- The guest's answer is version 4: every address and count is 8 bytes, so it holds a library's
  pointers. A host reads version 4 only, and refuses a guest built with an older Rae by name.
- A native library's runtime installs no crash handler, keeps its `log` for its host, and opens a
  relative path inside the folder its host gave it; Metal's timing and fault watchers are no
  longer in a hosted guest (it has no device).
- hosted-check runs the test guest, example 104, the channel guest and the audio package's guest
  from their native libraries with the same output; checks/hostedReplay runs 156 with 104 from its
  native library (the same picture to the pixel, its button clicked).

## 0.4.269, 2026-12-13: the audio package in hosted guests

- A program that plays its sounds with packages/audio builds `--target hosted` unchanged
  (packages/audio/AudioHosted): `audioStart`, `loadSound`, `play` (bus, gain, pan, looping),
  `stopVoice`, `fadeOut`, `setVoiceGain`, `setVoicePan` and `setBusGain` become the sound
  commands its host plays with `HostedSound`. In a guest the engine has no device, session or
  thread; every other command (the graph, effects, ducking, streams, capture) is said in the log
  and not sent (docs/hosted-target.md "Sound and network").
- `cheader` may stand inside a top-level `when` (`when not Target.hostedGuest { cheader "x.h" }`):
  the header is included only in the builds that take the branch. A module whose header a build
  leaves out has its `extern("symbol")` functions declared by the compiler from their Rae
  signatures, so code that names them compiles; nothing reached calls them (case 1762).
- The sound messages: a play carries its pan (read as 0 from a message without one), and two new
  kinds, a voice's gain and pan (lib/hosted/GuestSound `guestSetVoiceGain`, `guestSetVoicePan`).
- hosted-check runs tests/hostedAudioGuest, a guest on the audio package's own API, in the channel
  host, which now says each channel's level in whole decibels.

## 0.4.268, 2026-12-13: sound and network for hosted guests

- A message channel between a hosted guest and its host (lib/hosted/Messages: versioned records): the
  guest's outbox named in its answer (version 3), the host's messages written into its inbox through
  the export `guestInbox` before the next call.
- Sound: lib/hosted/GuestSound plays, stops and fades sounds by name and sets a bus's gain, as
  commands; the audio package's `HostedSound` plays them on the host's engine.
- Network: lib/hosted/GuestNet asks for HTTP requests and reads their responses in a later frame;
  lib/hosted/HostNet makes them on workers, only to the hosts the guest's pack's `hosted` target
  names in its new field `hosts` (kept in the module's section `rae.hosted`), and refuses any other
  by name.
- hosted-check plays a guest's sound on an offline engine and answers its requests from a local
  server; case 1761 checks the records and the URL rules.
- The audio package's own API is not yet usable in a guest (its hosted back end comes next).
- examples/156_hosted_host lays out in the window's points with app3d/UiShell's
  `syncDesignResolution` (it set its own design resolution, which the UI model gate refuses).

## 0.4.267, 2026-12-13: a host draws its hosted guests

- lib/hosted/HostReplay: `hostedSyncAssets` makes a guest's font atlases (loaded from the same
  files in its folder) and images (uploaded from its memory) the host's, and `hostedReplay` draws
  the guest's latest render list into its rectangle with those handles (Gpu2d.replay, checked
  first). lib/hosted/HostInput: `hostedInputFromWindow` gives a guest the host window's pointer,
  buttons, wheel, pinch, touches, keys and text in its units, a press it began held as its own;
  `hostedSurfaceAt` its surface. `hostedGuestLoad` takes the guest's limits, 256 MB of memory by
  default (a lib/ui guest's font atlases are decoded in its memory).
- examples/156_hosted_host: examples 104 and 105 hosted, side by side, both clickable.
  checks/hostedReplay/run.sh: each half against its native build's picture (104 exact, 105 within
  50 glyph-edge pixels) and a click on each.
- A guest's clear reaches a unit past its surface, so replay's cut leaves it as sharp as a cleared
  target (its edges were smoothed against the host's background).

## 0.4.266, 2026-12-13: a module's files on wasmCall too

- lib/wasm's files capability (one granted folder, read only; docs/wasm-embedding.md "Files")
  answers on wasmCall's worker as on direct calls, with the one implementation in the glue, before
  the program's host sees the call. `wasmGrantFolder` takes the instance `mod` (it gives it the
  answer table). Without a folder, `path_open` and `path_filestat_get` answer EBADF on both paths
  (the worker's WasiMinimal said ENOTSUP).
- Case 1760 (on the TSan gate): a module that calls WASI's file functions itself reads a granted
  file on both paths (open, read, seek, stat) and is refused a `..`, an absolute path, a link out of
  its folder and a create; a module whose `files` was requested but not granted traps naming it.

## 0.4.265, 2026-12-13: Gpu2d and lib/ui in hosted guests

- A Gpu2d and lib/ui program builds with `--target hosted` unchanged (docs/hosted-target.md "Gpu2d
  in a guest"): its window, surface, time and input are the host's (frame block version 2: pointer,
  buttons, touches, keys, typed text, wheel, pinch), WebGPU has no device (every function defined to
  do nothing, generated from the pinned headers), `Gpu2d.beginFrame` records and `endFrame`
  publishes the render list in the answer (version 2) with the font atlases and images the guest
  holds, their pixels' addresses named. `nowMs`, `nowNs` and `Gpu2d.nowSeconds` are the host's
  frame clocks in a guest. A drawn frame wants the next one, a `waitEvents` asks for a wake. A
  program whose own files import `webgpu/` or `gpu/` is refused by name.
- lib/hosted/Host's frames carry the input (`HostedInput`); lib/hosted/HostDraw reads a guest's list,
  atlases and images.
- lib/wasm: the `files` capability for direct calls, read only, inside one granted folder
  (`wasmGrantFolder`; docs/wasm-embedding.md "Files"). A hosted guest's default requests include it.
- Examples 104 and 105 run their frames as `mainLoop`s (natively the same).
- The runtime: the MSDF atlas registry (runtime_sdf_atlas.c) and the image decode entry points
  (runtime_image_decode.c) no longer need SDL3.
- hosted-check builds 104 (and its AOT) and 105 hosted and runs them in a host: their lists
  checked, a button's tap seen.

## 0.4.264, 2026-12-13: hosted guests, the first step

- `rae build --target hosted` builds a `mainLoop` program as a WASM module a host runs frame by
  frame (docs/hosted-target.md): its `main` up to the `mainLoop` in the exported `guestCreate`,
  the loop's body in `guestFrame`, a frame block the host writes into its memory each frame (the
  surface's size, scale, safe area and keyboard height, the host's clocks, whether this frame is
  the wake it asked for) and an answer it leaves (the next frame at once, a wake). `--aot <cpu>`
  writes its .aot too. `Target.hostedGuest` is true in such a build. The build refuses, by name,
  a program without a `mainLoop`, one that spawns, one with a package that brings its own C, and
  (for now) one that draws with Gpu2d.
- lib/hosted/Guest (the guest's side: `guestSurface`, `guestWallMs`, `guestWoke`,
  `guestWantFrame`, `guestWakeAt`; natively the answers of a program with no host) and
  lib/hosted/Host (the host's side: `hostedGuestLoad` a .wasm or .aot, `hostedGuestCreate`,
  `hostedGuestFrame`, `hostedGuestWishes`, on lib/wasm's direct calls).
- `Math.float64Bits` and `Math.float64FromBits`, the Float64 counterparts of `floatBits`.
- `compiler/tools/hosted-check.sh`, a pre-suite case: a guest built hosted run by a Rae host,
  interpreted and AOT, the same program natively, and the refusals.
- For SUMU's surface apps (its docs/GUEST_APPS_PLAN.md); the next steps (Gpu2d hosted, files,
  the render list in the host, sound and network, the native library) are listed in
  docs/hosted-target.md.

## 0.4.263, 2026-12-13: Gpu2d's record back end and the render list

- A Gpu2d canvas can record: between `Gpu2d.beginRecord` and `Gpu2d.endRecord` everything drawn
  on it (shapes, images, nine-slices, text, clips, layers, a lib/ui world's paint, a backdrop
  blur) goes into a `RenderList` (`lib/Gpu2dRenderList`) instead of the GPU: four flat arrays
  (batches in painter order, items with their clip and image handles, the canvas's own instance
  floats, clips) and a version. It records on a guest's canvas with no GPU frame, or on a host's in
  the middle of its frame. `Gpu2d.replay(canvas, list, grants, x, y, scale)` draws a list into a
  rectangle of the host's frame with the host's pipelines, cut to that rectangle, after
  `renderListCheck` (pure) refuses a bad one whole with a reason: the version, the limits, the
  ranges, a float that is not a number, a clip or an image, mask or font atlas the host did not
  give. Not carried yet: cached drawings (drawn as they are while recording) and flow-frame images
  (counted as dropped). docs/gpu2d-render-list.md; case 1759 (the check and the arithmetic, no
  GPU); `checks/gpu2dRecordReplay` (two scenes native against replayed, read back: scale 1 the same
  pixels but for float rounding, 0.5 within 0.5%). For SUMU's hosted apps (its
  docs/GUEST_APPS_PLAN.md §5).
- Fixed: a frame whose backdrop blurs needed both copy sizes (a blur of 32 pixels or more takes an
  eighth, a smaller one a quarter) went black: the second copy let go of the textures the first one's
  draws still read. Each size now keeps its own pair, and each copy in a frame its own three
  uniforms (before, two copies in a frame both blurred with the last one's step).
- `compiler/tests/checkTargets` imports `wasm/WasmDirect` and `wasm/WasmAot` (0.4.261 and 0.4.262
  added them without, and the check-targets gate failed).

## 0.4.262, 2026-12-13: WASM modules compiled ahead of time

- `rae build --target wasm --aot <arm64|x86_64>` also writes `<name>.<cpu>.aot` next to the
  module: the same module compiled to machine code by WAMR's `wamrc`, keeping its `rae.interface`.
  `wasmLoad` takes it as it takes a `.wasm` (`wasm/WasmAot`: `wasmIsAot`, the interface read
  through WAMR), and everything after it is unchanged. SUMU's game-host frame runs in 12–14 µs
  against 12 µs native and 231 µs interpreted (M1 Max). `tools/wamr/build.sh` builds the host
  library (macOS, Linux) with WAMR's AOT loader; iOS stays interpreter-only and says so when
  given an `.aot`. A hardened-runtime Mac program needs `com.apple.security.cs.allow-jit`
  (WAMR maps the code with MAP_JIT). docs/wasm-modules.md and docs/wasm-embedding.md "AOT".
- wamrc is a toolchain shared build: `./rae toolchain deps wamrc`, or `tools/wamr/build-wamrc.sh`
  (`RAE_WAMRC`), built from the pinned WAMR in seconds against an already-built LLVM 18
  (`brew install llvm@18`). It is built without WAMR's native libraries, so that every import,
  WASI's too, reaches lib/wasm's trampoline; the compiler refuses a wamrc built otherwise.
- `compiler/tools/wasm-module-check.sh` builds its module with `--aot` for this machine's CPU and
  runs it in the same Rae host, which must print the same answers as interpreted.

## 0.4.261, 2026-12-13: direct calls into a WASM module, and its memory read in place

- `wasm/WasmDirect`: `wasmCallDirect(instance, name, args)` runs an export on the calling thread,
  with no worker and no host type; lib/wasm answers the minimal WASI itself (the same answers as
  `wasm/WasiMinimal`; stdout and stderr collected on the instance, `wasmTakeLog`), and an import
  that needs the program's own host traps with a message that says to use `wasmCall`. A crossing
  in costs about 0.42 µs and an import out about 0.07 µs, against about 4 µs for `wasmCall`
  (M1 Max). `wasmMemoryView(instance, address, length)` lends a range of the module's memory in
  place, bounds-checked: its native `pointer` (for a GPU upload) and `wasmViewFloat32` and the
  like, with no copy; valid until the next call into the instance. `WasmInstance` gains three
  defaulted fields; `wasmCall` is unchanged. docs/wasm-embedding.md "Direct calls"; cases 1756
  (on the TSan gate), 1757 and 1758. For SUMU's hosted apps (its docs/GUEST_APPS_PLAN.md).

## 0.4.260, 2026-12-12: haptics on Android

- `lib/Haptics` plays on Android: `hapticImpact` (light, medium, heavy, soft, rigid),
  `hapticSelection` and `hapticNotify` (success, warning, error) go through the window's
  `View.performHapticFeedback` (tools/android's RaeHaptics: CLOCK_TICK, VIRTUAL_KEY, LONG_PRESS,
  KEYBOARD_TAP, CONTEXT_CLICK, SEGMENT_TICK on Android 14, CONFIRM and REJECT on Android 11, older
  constants before), which follows the system's touch-feedback setting and needs no permission.
  The iOS path is unchanged; the Mac still answers false. checks/haptics plays every kind.

## 0.4.259, 2026-12-12: atlas pages, drawn by name

- `tools/pack-atlas.py` packs a folder of PNGs into power-of-two atlas pages with a gutter of each
  cell's edge pixels and a JSON of named cells, and can compress the pages (ASTC, ETC2).
  `lib/Atlas` loads them and draws a cell by name (`loadAtlas`, `drawAtlasImage`, `atlasCell`):
  cells of one page are one draw call. `Sprite.sourceX/Y/W/H` draw one cell of a sprite's image by
  its scale mode. docs/gpu2d-quality.md "Atlas pages", checks/gpu2dAtlas.

## 0.4.258, 2026-12-12: an unknown type is a Rae error

- A type that no loaded module declares is a Rae error where it is written ("unknown type 'Vec2': no
  type by that name is loaded here; it is in the stdlib module 'Vec2': add `import Vec2`"), not C
  that does not build ("unknown type name 'rae_Vec2'"). A callee's parameter and return types are
  checked in the callee's own file, so an error names that file. Case 1755.

## 0.4.257, 2026-12-12: batched image draws, and a cell of a sheet

- The 2D image pass draws consecutive images on one texture (one mask, one clip) as one instanced
  draw: every image's block goes into the frame's instance buffer, written once a flush. 1000 images
  a frame cost 5.4 ms of CPU on an M1 Max before, 0.42 ms now from 16 textures (1000 draw calls)
  and 0.2 ms from one texture or one sheet (1 draw call). The order of drawing is kept.
- `Gpu2d.drawImageKeyRegion(key:, sourceX:, sourceY:, sourceW:, sourceH:, x:, y:, w:, h:, radius:,
  tint:)` draws one cell of an image (a sheet of pieces). docs/gpu2d-quality.md "Many images",
  checks/gpu2dImageBatch.

## 0.4.256, 2026-12-11: one way to paint, one way to start a recording

- `gpu/GpuLifetime` `beginRecordingKept` is folded into `beginRecordingNamed`, which (and
  `beginRecording`) takes the GPU manager as `mod` and starts with the use lists the last submit gave
  back, so every recording a frame allocates nothing, not only the 2D canvas's.
- 106, 121, 150, 151, 152 and 155 paint with plain `renderSystemGpu2d` again (it keeps its layer
  stack since 0.4.255); `renderStandardLayersGpu2d` is what it calls.
- AGENTS.md and docs/profiling.md "Allocations a frame": when allocation work is worth it.

## 0.4.255, 2026-12-11: the one-call UI paint allocates nothing

- `renderSystemGpu2d` keeps the standard layer stack, the world's contribution and the paint plan
  on the world's `UiSystems` (`uiSystems.standardLayers`) instead of building them on every call:
  41 allocations a still frame before, 0 now. It (and `pageTransitionDraw`) takes `uiSystems` as
  `mod` now: a caller that held it as `view` passes it as `mod`. `StandardLayers` and
  `createStandardLayers` moved from ui/RenderSystem to ui/UiLayers (a program that makes one opens
  ui/UiLayers). checks/gpu2dStillFrame paints both forms.

## 0.4.254, 2026-12-11: a still 2D frame allocates nothing

- `Gpu2d.beginFrame` and `endFrame` allocate nothing a frame: the frame's Recording takes the use
  lists the last submit gave back (`beginRecordingKept`), a render pass and a submit fill lists the
  GPU manager keeps, and the dependency arena's compaction swaps with spare lists. `fitSystem` walks
  its Aspect table instead of building a match list. A still frame with a mounted scene painted
  through a kept `StandardLayers` makes 0 allocations (10 before); the one-call `renderSystemGpu2d`
  still makes 41 (its layer stack). `lib/gpu/GpuLifetime` is a module folder now (callers unchanged).
  checks/gpu2dStillFrame, docs/profiling.md "Allocations a frame".

## 0.4.253, 2026-12-11: String literals are not copied

- A String literal is static (`is_owned` 2): storing it in a struct field, a List element, a return
  value or a `var`, and every later copy of that value (`List.copyAtDefault`, a deep copy of a struct
  or a List), shares its bytes instead of allocating. Nothing a program can see changes: value
  semantics hold, and the one in-place operation (`shorten`) writes only into an owned buffer.
  docs/string-literals-without-copy.md, docs/ownership-model.md "Static Strings", case 1753 (300, 500
  and 307 allocations before, 0, 0 and 1 after). 136's frames make 6% fewer allocations (782 to 737).

## 0.4.252, 2026-12-11: Android asks for the display's fast modes

- `Gpu2d.setMaxFrameRate` on Android asks the display for a mode of the screen's size: the fastest
  for 0, else the slowest at or above the cap (the window's `preferredDisplayModeId` and, from
  Android 11, the surface's frame rate). `Gpu2d.maxDisplayFrameRate` is the fastest such mode, so a
  90 or 120 Hz phone reports it while it still shows 60. docs/gpu2d-quality.md "The frame rate".

## 0.4.251, 2026-12-10: ListView rows of their own heights

- A virtual `ListView` takes each row's height from a row cell named by `itemHeightField` (points;
  missing or 0: `itemHeight`). Rows sit at the sum of the heights and gaps before them, each is laid
  out at its own height, and the scroll range, `requestScrollToRow` and an end-anchored chat go by
  the same sums; only the rows in view (and the overscan) are mounted, found by a binary search on
  tops listViewSystem keeps (`ui/ListRowHeights`). docs/ui-scene-format.md section 66, case 1752,
  checks/uiListRowHeights.
- Also since 0.4.235: the ECS refactor of lib (per-thing lists made entities, allocation-free
  multi-table query loops, docs/ecs-refactor-perf.md), the UI apps that paint every frame keep their
  layer stack and paint plan (`StandardLayers`, `renderStandardLayersGpu2d`), and the hit tests walk
  a kept root order.

## 0.4.235, 2026-12-07: fast sorting

- `List.sort` / `List.sortDesc` are an introsort (median-of-three quicksort, insertion sort for small
  ranges, heap sort when the quicksort goes too deep): O(n log n) for every input, in place. 20,000
  random Floats sort in 2 ms (169 ms before, an insertion sort), 2,000,000 in 156 ms.
- `collections/MergeSort`: `applyOrder` is O(n) for every order (a rotation of 60,000 items took
  2.3 s, now under 1 ms); new `sortedOrder(keys:, descending:)` and `sortedOrderByText` return the
  sorting order in one call.
- docs/collections.md "Sorting": how to sort numbers, structs, text and several keys with no
  function values. Case 1746.

## 0.4.234, 2026-12-05: Google Play Billing (packages/playBilling), and Maven libraries for any package

- `packages/playBilling` 1.0.0: Google Play Billing Library 8.0.0 for a Rae app on Android:
  connecting, product details (one-time products and subscriptions with their offers), launching a
  purchase, the purchases-updated queue with each purchase's token and state, the purchases Play
  holds, acknowledging and consuming (docs/play-billing.md). The same request shape as
  packages/storeKit.
- `tools/android/maven/` (was Firebase's alone): `resolve.py` pins a library and its dependencies in
  a lock, `combine.py` merges several, `fetch.sh` downloads and checks them, `merge-manifest.py`
  merges their manifests. A package with Android Maven libraries ships `android/maven.lock`, and
  gen-android.sh builds them into an app that uses it, with Firebase's, without Gradle
  (docs/android-maven.md).
- `checks/playBilling`: builds with the library and, on an emulator with no Play Store, reports
  billing unavailable; the purchase check needs a Play Console test track and a licence tester
  (docs/play-billing.md "Checks").

## 0.4.233, 2026-12-04: local notifications scheduled on Android

- `localNotificationSchedule` / `Cancel` / `CancelAll` / `ClearDelivered` work on Android: an
  AlarmManager alarm (exact with `SCHEDULE_EXACT_ALARM`, else inexact) whose receiver posts the
  notification on the app's channel, the same id replacing the one before, re-armed after a reboot
  (tools/android/java RaeLocalNotifications and RaeNotificationReceiver; gen-android.sh declares the
  receiver and RECEIVE_BOOT_COMPLETED). `checks/localNotification` runs on Android too: on the API 35
  emulator it rang in the background, after a reboot, and not when cancelled.

## 0.4.232, 2026-12-04: lib/Keychain on Android, through the Android Keystore

- `keychainStore` / `keychainRead` / `keychainDelete` work on Android: a secret is encrypted with
  AES-GCM under a key in the Android Keystore (one a service, never exportable) and kept in the
  app's no-backup folder, so it is never in a backup and stays on the phone (tools/android/java
  RaeKeychain, compiler/runtime/runtime_keychain_android.h). `requireUserPresence` answers
  `unsupported` there. `checks/keychainRestart` (store, read, restart, read, delete) passes on the
  API 35 emulator and the Mac. docs/keychain.md "Android: the Android Keystore".

## 0.4.231, 2026-12-04: an Android App Bundle for Google Play, signed with an upload key

- `RAE_ANDROID_BUNDLE=1 sh tools/android/gen-android.sh <app>` also writes `<app>.aab`, the
  App Bundle Google Play takes (the protobuf resource link, the base module, `bundletool
  build-bundle`, signed with `jarsigner`).
- Signing takes `RAE_ANDROID_KEYSTORE`, `RAE_ANDROID_KEY_ALIAS` and the passwords
  `RAE_ANDROID_STORE_PASSWORD` / `RAE_ANDROID_KEY_PASSWORD`, which the signers read from the
  environment (never on a command line); the APK and the bundle are signed alike. Without them, the
  debug key as before. A keystore named but missing stops the build.
- tools/android/README.md "A release for Google Play".

## 0.4.230, 2026-12-04: reading a LevelDB folder (Chromium's localStorage)

- `lib/LevelDb`: a LevelDB folder read whole, read-only, in Rae (`levelDbRead(folder:)`): CURRENT,
  the MANIFEST's live tables and log number, the `.log` write batches and the `.ldb` tables, newest
  sequence per key, deletions applied. `chromiumLocalStorage(contents:)` decodes Chromium's
  localStorage (an Android WebView's `app_webview/Default/Local Storage/leveldb`) into origin, key
  and value (docs/leveldb.md).
- `lib/Snappy`: Snappy's raw block format decompressed, in Rae.
- `String.fromLatin1(bytes:)`.
- Case 1743 reads a folder Chrome wrote: a Snappy table and a log, deletions and an overwrite.

## 0.4.229, 2026-12-04: reading a browser's localStorage

- `String.fromUtf16Le(bytes:)`: text kept as UTF-16, little-endian (a browser's localStorage values),
  as a String; surrogate pairs joined, a lone surrogate or an odd byte as U+FFFD.
- docs/sql.md "Reading a browser's localStorage": WKWebView's `localstorage.sqlite3` (ItemTable,
  UTF-16 values, WAL mode with the items in the `-wal`) read with the sql package; case 1742 reads a
  file WebKit wrote.

## 0.4.228, 2026-12-04: Keychain accessibility, and accounts kept as bytes

- `keychainStore` takes `accessibility: KeychainAccessibility` (`afterFirstUnlockThisDeviceOnly`, the
  default as before, `afterFirstUnlock`, `whenUnlockedThisDeviceOnly`, `whenUnlocked`): the forms
  without ThisDeviceOnly survive an encrypted backup restored onto another phone.
- An account can be kept as the name's UTF-8 bytes, as SwiftKeychainWrapper (Capacitor) keeps it:
  `keychainStore(..., accountAsBytes: true)`; `keychainRead` and `keychainDelete` look for both forms,
  `keychainReadForm` for one. On iOS a query in either form finds the item anyway; in macOS's login
  keychain only the same form does (docs/keychain.md, `checks/keychainBytesAccount`).

## 0.4.227, 2026-12-04: a flow frame, a nine-slice or a cached layer drawn right after a text

- Three draws change their queued image command after `queueImage` (a flow frame its blend and
  flow, a nine-slice its borders, a cached layer its premultiplied flag) and found it by the
  command count read before the call. When a text was queued last, `queueImage` flushed it first,
  which emptied the image commands, so the count pointed past the new command: the flow frame went
  out as plain frame A (game proto4's first round-result crown stepped while the others blended),
  the nine-slice stretched, a cached layer drawn as not premultiplied. Each now flushes first
  (`canvasKeepOrder`) and reads the count after.
- Checks: `checks/gpu2dFlowFrames` and `checks/gpu2dNineSlice` draw an image, a glyph and then the
  draw in an open frame and read the queued command (both fail before the fix).

## 0.4.226, 2026-12-03: `rae toolchain update` builds a gpu2d project

- `rae build --target compiled` without `--emit-c` builds the program at `--out` (default `build/app`):
  the C compiled and linked exactly as `rae run` does it, and not run. It was an error.
- `rae toolchain update`'s trial build uses it, so it has the include paths, defines and libraries of what
  the project imports. Its plain `cc -c` of the emitted C had none, so every gpu2d project was refused
  ("'webgpu/wgpu.h' file not found"). It also printed "pinned ... to Rae <new>" before the trial, even
  when the trial then kept the old pin; now it says the outcome once, after the trial.
- The update runs the PROJECT's pinned compiler, so a project pinned before 0.4.226 still has the old
  trial: move it once by hand (`./rae toolchain pin <newest>`), or `RAE_ROOT=<a newer checkout> ./rae
  toolchain update`.

## 0.4.225, 2026-12-03: no offscreen target for frames drawn straight into the drawable

- The 2D canvas made its offscreen target (a texture of the whole screen) on its first frame even
  when every frame is drawn straight into the window's drawable. It is now made the first time a
  frame cannot go direct (a screenshot, a backdrop blur or region read that needs it, a frame that
  loads its target, a resize, the 3D renderer's passes). `canvasSyncFrameSize` is the size-only
  step. On an iPhone 15 Pro Metal's allocated memory is 12.5 MB lower; the footprint is the same
  (iOS never committed the unused texture); on Vulkan the texture's memory is committed when made.
- docs/compressed-textures.md "The first frame": where an app's first ~117 MB on an iPhone go (the
  Metal driver's 41 MB at the first submission, 36 MB the system adds after the first present, a
  drawable per frame in flight); `checks/gpu2dCompressedMemory` logs it step by step.

## 0.4.224, 2026-12-03: ETC2-compressed images

- `tools/compress-textures.sh --formats astc,etc2` also writes `art.ktx2` beside each PNG: ETC2 RGBA8
  (EAC alpha, 1 byte a pixel) in a KTX2 file, encoded by Google's etc2comp (`etc2comp/bin/EtcTool`
  beside the checkout, or `$ETCTOOL`; docs/compressed-textures.md says how to build it), for the
  Android GPUs without ASTC. The 2D canvas loads the `.astc` where the device takes ASTC, else the
  `.ktx2` where it takes ETC2, else the PNG. `RAE_COMPRESSED_TEXTURES=astc` / `=etc2` asks the device
  for one of the two only; `gpu/DeviceFeatures` has `deviceHasEtc2()`.
- `checks/gpu2dCompressedImage` checks what the canvas picks and, where the device takes both (a Mac),
  the `.ktx2` too: ETC2 has a mean error of 0.53 a channel against the PNG (ASTC 6x6: 0.64), 31,008
  bytes on the GPU.

## 0.4.223, 2026-12-03: compressed images drawn at their own size

- 0.4.222 shipped without its shader half: `lib/gpu2d_image.wgsl` and `lib/gpu2d_flow.wgsl` ignored the share
  of the texture the image fills, so an ASTC image (in the corner of a whole-block texture) was drawn stretched
  over the padding, about 1% narrower. Both shaders now sample the image's corner (`cornerUv`, clamped half a
  texel inside it), for the image, its mask and both flow frames. `checks/gpu2dCompressedImage` has a dark
  stripe near the right edge and tighter limits, so it fails the stretched draw (mean error 3.2 against 0.64).

## 0.4.222, 2026-12-03: GPU-compressed images (ASTC)

- `tools/compress-textures.sh` writes an `.astc` (ARM's astcenc, ASTC 6x6 by default: 0.44 bytes a pixel, a ninth
  of RGBA8) beside each PNG at build time, and the 2D canvas loads it instead of the PNG where the device takes
  ASTC (Apple A8 on, Apple Silicon Macs, most Android Vulkan GPUs; the device now asks for
  `texture-compression-astc` and `-etc2` where the adapter has them). A compressed texture is whole blocks, so the
  image and flow-frame draws sample its corner. Each image knows its GPU bytes (`canvasImagesGpuBytes`).
  docs/compressed-textures.md, checks/gpu2dCompressedImage. ETC2 is not done yet.

## 0.4.221, 2026-12-03: frame animations blended along precomputed flow

- A frame sequence authored at a low rate shows smoothly at the screen's rate: between two frames, the first
  warped forward and the second back along precomputed flow (RIFE's, from a game's own tool), mixed by the
  position and the pair's mask, premultiplied; the frames themselves at whole positions. Crossfade and hold
  pairs. The UI component `FlowFrames` (a position the app sets, or an fps on the effects' clock) and the canvas
  draw `canvasDrawFlowFrame`; flows are 16-bit PNGs (red 32768 + 64 dx, green 32768 + 64 dy, in frame pixels)
  loaded as `rg16float` (`canvasLoadFlowKey`). docs/flow-frames.md, docs/ui-scene-format.md section 65, case
  1740, checks/gpu2dFlowFrames.

## 0.4.220, 2026-12-02: Android's system bars over the whole-screen app, by choice

- `RAE_ANDROID_SYSTEM_BARS` (tools/android/gen-android.sh): `hidden` (the default, as 0.4.218), `status` (the
  clock and the status icons shown, the navigation bar hidden) or `shown` (both, so Home and Back are always
  there). The app still fills the screen and draws under the bars, which are see-through; the safe area covers
  the ones shown (a Redmi Note 9 5G: top 99, and bottom 130 with `shown`). RaeActivity sets the bars after
  SDL's window flags and again whenever the app comes to the front.

## 0.4.219, 2026-12-02: the Android safe area before Android 11 leaves out the hidden bars

- On Android 9-10 the safe area counted the hidden navigation bar (the system window insets keep it in SDL's
  stable immersive layout): a Redmi Note 9 5G (Android 10) reported a bottom of 130 px with no bar shown. While
  the bars are hidden only the cutout counts: top 99 px (its camera hole), 0 elsewhere, the app to every edge.

## 0.4.218, 2026-12-02: an Android app fills the whole screen

- An Android build fills the whole screen, as an iPhone build does: the window is fullscreen (SDL's sticky
  immersive mode hides the status and navigation bars) and the app draws into the display cutout. The safe
  area is the cutout and the system bars while they show, on every Android from 9: SDL's own counted the
  gesture areas as well (78 px off each side of a 1080 px screen) and before Android 11 sent none.
  `RAE_ANDROID_FULLSCREEN=0` keeps the bars. tools/android/README.md, "The whole screen, and the safe area".

## 0.4.217, 2026-12-02: the canvas's scissors in its target's pixels

- A clip's scissor is computed in the pixels of the target the canvas draws into and kept inside it
  (Gpu2dCanvasClip `scissorInTarget`). It was in the frame transform's pixels, the window's, which on Android
  under a render scale cap can differ from the canvas's target for a frame when the surface is made again from
  Android's lifecycle watcher: game proto4 aborted on a Redmi Note 9 5G with "Scissor Rect { x: 0, y: 0, w:
  1080, h: 2111 } is not contained in the render target (589, 1151, 1)" and a wgpu panic. Case 1739 (the
  arithmetic), checks/androidClipScale (clips at render scale 1.5 through background trips).

## 0.4.216, 2026-12-02: an Android update removes the files the new APK no longer has

- tools/android/android_bootstrap.c unpacks the APK's files into the app's bundle once per stamp, and now
  also removes the files there the new list does not name (and the folders left empty). A file one build had,
  such as game proto4's server address, stayed in the next build's bundle, so the app kept reading it until it
  was uninstalled. checks/androidBundleUpdate/run.sh: an APK with a file, then one without it.

## 0.4.215, 2026-12-02: a load of many images no longer keeps their staging copies

- The 2D canvas flushes its image uploads every 16 MB (Gpu2dCanvasImage `noteImageUpload`: an empty submit
  and a wait for it, native only). Each upload's staging copy, as big as the image, lived until the frame's
  submission, and wgpu's Vulkan allocator kept the memory, reserved 128 MB at a time: on a Mali-G57 (a
  Redmi Note 9 5G) 157 MB of images loaded in one frame took 386 MB of GPU memory (GL mtrack), now 258 MB,
  the textures' own two blocks. A frame's few uploads never wait. checks/androidTextureMemory measures it
  on a device.

## 0.4.214, 2026-12-02: the debug overlay's "mem" is the memory the OS charges

- ui/DebugOverlay's "mem" (and its one-line form and the dialog's perf HUD) reads `Sys.processFootprintKb`,
  as the heartbeat's memory does: Apple's phys_footprint, the GPU's memory among it. It read the resident
  size, which on Apple leaves the GPU out: 53 MB on an iPhone 15 Pro whose footprint was 358 MB, while an
  Android showed over 500 MB for the same game. On Android and Linux the footprint is still the resident size
  (VmRSS): measured on a Redmi Note 9 5G, it is the one cheap count that holds the GPU's buffers (160 MB of
  textures: VmRSS +123 MB, smaps Pss +0, Android's dumpsys total +142 MB), and it counts the libraries in
  full (about 100 MB there). `DebugOverlay.lastRssKb` is `lastMemoryKb`, and PerfHudDraw's `rssKb`
  parameter is `memoryKb` (case 595).

## 0.4.213, 2026-12-02: Android network connections no longer abort, and a crash names its thread

- On Android an app that talks to a server aborted with `FORTIFY: pthread_mutex_lock called on a destroyed
  mutex` (a Redmi Note 9 5G, Android 10, about 13 s in). Java ending a connection and Rae letting go of it
  each set their flag and then read both again, so when they met both freed the connection, and the second
  locked its destroyed mutex (every HTTP request is a connection of its own, so they met often). Now the
  side that lets go second frees it, decided once under the lock; Rae lets go after its last use (the Java
  close), and Java's reader waits for its writer thread even when interrupted. On Apple the same code runs
  on one serial queue and was not affected. checks/androidNetwork runs a minute of GETs, POSTs and a
  WebSocket against a local server: on that phone 26,538 requests and 544 echoes, no abort.
- `[rae crash] on thread <name>` names the crashing thread: a `spawn thread`'s function, "rae spawn",
  "rae worker N", "main", or the platform's own name. Android has no backtrace, so this says where.
- tools/android/run-android.sh installs with `--no-incremental` (adb's incremental install stalled on that
  phone).

## 0.4.212, 2026-12-02: rae add, fetch, update and tree in a package's folder

- `rae add`, `rae fetch`, `rae update` and `rae tree` read a package's own pack (format, version, meta,
  dependencies; no `defaultTarget`, no `targets`) as a build of a project that depends on it does, so a
  package's pin of its own dependencies moves the same way a project's does. They stopped with "raepack
  requires format, version, defaultTarget, and targets" before (compiler/tools/test-packages-cli.sh,
  `package_pack_*`).

## 0.4.211, 2026-12-01: a scene's mount loads its emitters' and masks' textures

- A scene's mount (app3d/UiShell `loadMountedSceneTextures`) loads every texture its nodes name, now listed by
  `ui/SceneTextureKeys` `mountedSceneTextureKeys`: besides a Sprite's texture and the AnimFrames' frames, a
  `SmokeFx` emitter's `textureKey`, a Sprite's `maskKey`, an `ImageSourceResolver`'s choices and a
  `StateStyle`'s sprites. An emitter whose key was named nowhere else drew its puffs with a missing image
  (docs/ui-scene-format.md section 4, case 1738, checks/uiSceneTextureKeys).

## 0.4.210, 2026-12-01: SmokeFx's puffs over the whole tree

- `SmokeFx` takes `overlay` (default false): its emitter's puffs are drawn over the whole tree, after every
  node, as the older engine's smoke layer over its menu, not over the node's own subtree, where a node drawn
  later (a banner) covered them. `renderSystemGpu2d` and the page transitions draw them; a program that
  walks the paint plan itself calls `paintSmokeOverlayG` after its walk (docs/ui-scene-format.md section
  64, checks/uiSmokeEmitter).

## 0.4.209, 2026-12-01: SmokeFx's emitter, the older engine's smoke

- A `SmokeFx` node with no children is an emitter, in the older engine's form: `textureKey`, `spawnInterval`
  (seconds), `emitXFactor`/`emitYFactor`, `emitOffsetX`/`Y`, `jitterX`/`Y`, `lifeMin`/`lifeMax`,
  `velXMin..velYMax` and `scaleMin`/`scaleMax` (of the texture's pixels, as design units). Its puffs move,
  grow and shrink, fade in and out, are drawn over the node's subtree, run on the ambient effects' clock and
  end fast when the node hides (docs/ui-scene-format.md section 64, case 1737, checks/uiSmokeEmitter). Until
  now such a node decoded to nothing and drew no smoke. A node with children and `lifetimeMs` is still the
  pool of authored puffs.

## 0.4.208, 2026-12-01: the debug overlay reads 120 at 120 Hz

- The debug overlay's fps (ui/DebugOverlay) is the mean frame interval over its window, the rare slow
  frames (over 1.5 x the median, at most a tenth of the window) left out. At 120 Hz a display link's frame
  starts are uneven (most 8.0 ms apart, some longer): their median read 125 while the frames ran at 120; the
  mean reads 120. A hitch still does not move it, and a real drop (every other frame late) shows as itself
  (case 595). `lib/ui/DebugOverlay` is a module folder now (its frame rate in `FrameRate.rae`); imports
  are unchanged.

## 0.4.207, 2026-12-01: the frame rate cap's wait is its own

- On a 120 Hz Mac display, the frame pacer holds a cap of 60 or 30 on a fixed schedule (each deadline one
  period after the last), so the frames take 16-18 ms and 33-34 ms with no drift against the refresh.
- `RAE_FRAME_TIMING` reports the cap's wait as `cap wait`, no longer inside `gpu wait`, and a frame is
  "slow" by its time without it: a cap of 30 printed a `[frame] slow:` line for every frame. The profiler's
  `frame.cpu.us` and `frame.gpuWait.us` leave it out too (`FramePacer.lastCapWaitSeconds` has it).

## 0.4.206, 2026-12-01: the frame rate switched at run time

- `Gpu2d.setMaxFrameRate(fps:)` caps the frame rate (0: the screen's fastest) and
  `Gpu2d.maxDisplayFrameRate()` says what that fastest is, both callable at any time. On iOS the display link
  takes the new rate at once and keeps it when it is made again; elsewhere, and on iOS without the link, the
  frame pacer waits out the rest of a frame under a cap below the screen's rate. An iOS app built with
  `RAE_IOS_HIGH_REFRESH=1` should cap itself to 60 unless the player asked for more (tools/ios/README.md,
  docs/gpu2d-quality.md "The frame rate", checks/gpu2dFrameRate). Android does not ask for a higher refresh
  rate yet.

## 0.4.205, 2026-12-01: waitEvents says whether an event ended the wait

- `Gpu2d.waitEvents` returns a Bool: true when an event ended the wait (input, a resize, an OS redraw request, a
  lifecycle change, `EventLoop.wake`), false when the timeout did. An event-driven loop draws on true (or while it
  animates) only, so a still screen's heartbeat timeout no longer draws a frame on every tick (ui/EventLoop's
  docs; checks/gpu2dWaitEvents). A call that ignores the answer works as before.

## 0.4.204, 2026-12-01: WobbleFx's two-axis waves, and the ambient effects run

- `WobbleFx` takes the older engine's waves: per axis `ampX ampY speedX speedY phaseX phaseY` (radians a
  second) and a second wave `ampX2 ... phaseY2` that `"algorithm": "TwoWave"` (the default) adds and
  `"SingleWave"` leaves out. The first form (`amp freq secondAmp secondFreq`, a vertical wave in Hz) still works.
- `WobbleFx`, `BackgroundPan` and `SmokeFx` now run in app3d/UiShell's `runUiSystems` and
  `runScheduledUiSystems`, on a clock of their own that an app pauses with `setAmbientEffectsPaused` and reads
  with `ambientEffectsMoving` (docs/ui-scene-format.md §63, case 1736). Example 121 no longer runs them itself.

## 0.4.203, 2026-12-01: defaults where nearly every call passed the same value

- A parameter gets a default where nearly every call in the tree passed the same "nothing special" value, and
  those calls drop it: `Gpu2d.beginFrame`'s `a` (1.0); the GPU offsets of `uploadArgs`, `startReadback`,
  `writeBufferFromPtr` and `recordCopyBuffer` (0); `recordDrawInPass`'s `instanceCount`, `firstVertex`,
  `firstInstance` and `computeCommand`'s `workgroupsY`/`Z` (WebGPU's own 1, 0, 0 and 1); the render pipelines'
  `vertexEntry` ("vs"); `String.fromBytes`'s `start` (0); `animationTo`'s `delaySeconds` (0.0); box3d ecs's
  `createPhysics` `subSteps` (4, Box3D's) and its `default*Def` `lengthUnitsPerMeter` (1.0); `makePlane`'s
  `segments` (1), `makeBox`'s `size` (1.0), `createRenderScaleController`'s `targetFps` (60.0); the test
  harness's `updateUiInputWith` `wheel` (0.0). About 480 arguments are gone; calls that pass the value still
  work. Values a caller chooses on purpose (hosts, ports, clear colors, shadow tuning, event-loop flags) stay
  required.

## 0.4.202, 2026-11-30: one busy frame cannot use up the 2D canvas's GPU tables

- A frame draws at most 4,096 images (`canvasImageDrawLimit`; the rest are not drawn and the log says so once),
  and the canvas's per-slot pools (image draws, clip runs, flushes) are trimmed every 120 frames to what the
  busiest of them used. One frame of tens of thousands of images used to fill the manager's buffers and bind
  groups tables for the rest of the run, so nothing new was drawn (game proto4 on an iPhone, after 18 minutes
  in the background).
- `heartbeatUpdate` takes the app's GPU manager (`resources: canvas.gpuResources`, optional) and the `[beat]`
  line counts its buffers, bind groups and textures, live and retired-but-pinned (docs/gpu2d-quality.md "The
  canvas's GPU objects", checks/gpu2dRenderScaleCap).

## 0.4.201, 2026-11-30: a tiled sprite's pattern pans

- `Sprite.tileOffset` (design units, wrapped by the tile) moves a tiled sprite's pattern inside its box, drawn
  as one quad whose uv window is shifted (`canvasDrawImageKeyTiled` / `Gpu2d.drawImageKeyTiled` take `shiftX`,
  `shiftY` in tiles). `BackgroundPan` with `linear: true` pans it steadily (`speed` design units a second)
  instead of drifting the node (docs/ui-scene-format.md section 62, case 1735, checks/gpu2dTileOffset).

## 0.4.200, 2026-11-29: lib's forwarders that were only a default, merged (ui and image drawing)

- `loadScene` takes `pageId: = ""` (was `loadSceneIntoPage`), `uiPointInEntity` and `uiHitTest` take
  `targetSize: = 0.0` (were `uiPointInEntityTarget` and `uiHitTestTarget`), and `canvasDrawImageKeyScaled` takes
  `frameScaleX: = 1.0, frameScaleY: = 1.0` (was `canvasDrawImageKeyScaledIn`). Drop the suffix; the arguments
  stay.

## 0.4.199, 2026-11-29: lib's forwarders that were only a default, merged (water, box3d)

- `createWaterPerf` takes `label: = "fft"` (was `createWaterPerfLabeled`); box3d ecs's `createCharacterMover`
  takes `up: = UpAxis.yUp` (was `createCharacterMoverWithUp`). The Box3D port's own pair in lib/physics stays
  as upstream has it.

## 0.4.198, 2026-11-29: lib's forwarders that were only a default, merged (the 3D renderer)

- `createDeferredRenderer(withUi: = false)` replaces `createDeferredRendererWithUi()`, and
  `createForwardRenderer(withUi: = false, ssao: = false)` replaces `createForwardRendererWithUi()` and
  `createForwardRendererWithSsao(withUi:)`; the `...WithUiSky` variants stay (they also set the sky).
- `addSpriteInstance` takes `rimLight: = true` (was `addSpriteInstanceWithRim`), `fitShadowCascades` takes
  `focus: = 0.0` (was `fitShadowCascadesAround`), `createFullscreenPipeline` takes `vertexEntry: = "vs"` (was
  `createFullscreenPipelineFrom`).

## 0.4.197, 2026-11-29: lib's forwarders that were only a default, merged (gpu textures)

- `createTexture` takes `samples: = 1` (was `createTextureSampled`), `createTextureArray` takes
  `mipLevels: = 1` (was `createTextureArrayMipped`), and `recordCopyTextureToBuffer` takes `mip: = 0` and
  `layer: = 0` (was `recordCopyTextureLevelToBuffer`). The longer names are gone; their arguments stay.

## 0.4.196, 2026-11-29: lib's forwarders that were only a default, merged (Gpu2d's ...Ex)

- `canvasDrawGlyph` and `Gpu2d.drawGlyph` take `outlineWidth: = 0.0`, `outlineColor: = 0`, `softness: = 1.0`;
  `queueImage` takes `tiled: = false`; `drawText` takes the outline and shadow of the former `drawTextEx`
  (`outlineColor`, `outlineWidth`, `shadowColor`, `shadowOffX`, `shadowOffY`, `shadowSoftness`, in that order,
  all defaulted to none); `drawTextWrappedEx` is `drawTextWrapped` with `outlineWidth`/`outlineColor`
  defaulted. The `...Ex` names are gone: drop the `Ex` (the arguments stay as they were).

## 0.4.195, 2026-11-29: lib's forwarders that were only a default, merged (Sky)

- `lib/Sky.rae`: `sunDirForHour`, `sunHeightForHour`, `sunHeightSignedForHour`, `daylightFactorForHour` and
  `sunColorForHour` take `latitudeDeg: view Float = 0.0`; their `...ForHourAt` twins, which only passed a
  latitude, are gone. Write `sunDirForHour(hour: h, latitudeDeg: 60.0)` for `sunDirForHourAt(...)`.

## 0.4.194, 2026-11-29: the iOS configure does not hang

- tools/ios/gen-ios.sh links SDL3's and wgpu's static library of the SDK's slice (`ios-arm64`,
  `ios-arm64-simulator`) instead of the `.xcframework`, so CMake's configure parses no xcframework Info.plist
  (`cmParseXcFrameworkPlist`), where game proto4's Simulator configures hung now and then for good. The
  configure also runs under a time limit (`RAE_IOS_CONFIGURE_SECONDS`, 300) with one retry and a clear
  message. gen-ios-smoke checks the slices and ten configures in a row.

## 0.4.193, 2026-11-29: defaults of generic functions

- A generic function's default may be `= T.default()`: a call that leaves it out gets `T` written out as its
  type, from its type argument, its receiver or a variable argument. A receiver call of a generic function
  (`ints.sumFrom()` of `this: view List(T)`) gets its defaults filled too (docs/default-parameters.md
  "Generic functions", cases 1730 and 1734).

## 0.4.192, 2026-11-29: a module-qualified call of a generic function

- `Shapes.countPlus(Int, items: items, start: 0)`, a generic function called through its module with its type
  argument first, resolves and specializes like the bare call (it stopped in the C lowering with "cannot
  resolve call"). The call is bound to that module's function, so two modules with a generic function of the
  same name are each called through their own. Case 1733.

## 0.4.191, 2026-11-29: a scroll root glides to a position

- `requestScrollGlide(world:, root:, target:, rate:)` eases a scroll root to a position over a few frames
  (500 points in under half a second at the default rate 15), within the root's range; a press, the wheel or
  `cancelScrollGlide` stops it where it is, and `UiWorld.scrollEvents` tells `glideLanded` / `glideStopped`
  (`scrollGlideLanded`, `scrollGliding`). For a jump button that glides instead of jumping
  (docs/ui-scene-format.md "Gliding a scroll root to a position", case 1732).

## 0.4.190, 2026-11-29: a loading scene of several rows

- `ListView.loadingRows` (default 1): while a list loads, its loading scene is mounted that many times, as many
  as the list's height holds, each one item high at its row's place, so a skeleton row repeats down the list
  as the rows would sit. `listViewPlaceholderRoots` lists them in order and `ListPlaceholder.index` numbers
  them, for a staggered pulse (docs/ui-scene-format.md, case 1731).

## 0.4.189, 2026-11-29: default parameter values

- A `view`, `copy` or `own` parameter may have a default, a compile-time value written after its type:
  `func load(prefix: view String, facesOnly: view Bool = false)`. A call may leave out any parameter that has
  one, and the arguments it gives keep the parameters' order. Sema writes the left-out defaults into the call,
  so the C is the same as for the full call. A `mod` parameter has none, a default that is not a compile-time
  value or not of the parameter's type is an error at the declaration, and so is an overload that a call could
  mean as well as the defaulted function (docs/default-parameters.md, spec/rae.md §5.1.2).
- An empty `{ }` passed to a `view` parameter of a struct type compiles (it emitted `(T){(T){...}}`).

## 0.4.188, 2026-11-29: a nine-slice draws without seams

- `canvasDrawImageKeyNineSlice` (and so a Sprite's `nineSlice`) draws one quad whose shader maps its uv through the
  borders, instead of nine quads whose own smoothed edges let what is under the image show through as thin lines
  where the slices met. The outer edges are smoothed as before. `checks/gpu2dNineSlice` reads the pixels along
  the slice boundaries at fractional positions, sizes and a scaled stage (docs/gpu2d-quality.md, "A nine-slice is
  one quad").

## 0.4.187, 2026-11-29: the C written once

- The backend emits the C into memory and writes the file once, applying a dev build's `#line` pass over the
  buffer, and the split takes the text from memory instead of reading it back; the split itself is faster too.
  A dev rebuild of 106 after a one-line edit: 1.73 s -> 1.67 s; 136: 3.45 s -> 3.30 s. The emitted C is
  unchanged.

## 0.4.186, 2026-11-29: a dev rebuild after a one-line edit in 1.7 s

- The front end does less work again and again: a search or a recomputation per call where a kept answer does
  (getcwd per instance, realpath per import, the written-instances list, the alias answer per call site, an
  instance's name mangled four times, type-name compares, two whole-program walks in sema), and the C goes out
  through a 1 MB buffer without stdio's lock per character. The emitted C is unchanged.
- The format preflight skips a file whose content it already found canonical (`~/.cache/rae/format`).
- A dev `rae run` links its parts from the part cache without a `.dSYM` (lldb reads the objects; `rae build` and
  `RAE_RUN_KEEP_BINARY` still make one), and compiles them with a precompiled header kept beside them.
- 106 after a one-line edit: 2.67 s -> 1.72 s; 136: 5.03 s -> 3.36 s (docs/split-c-compile-experiment.md,
  "A faster front end").

## 0.4.185, 2026-11-29: a rebuild with no source change skips the emit

- A build whose inputs are all as in an earlier build (the module files, the files `embedText` and `shader(files:)`
  read, the compiler, the command line and the `RAE_*` variables) takes that build's C from `~/.cache/rae/emit`
  and skips sema and emit. A rerun of 106 after editing a scene or an asset emits in 0.25 s instead of 1.6 s (136:
  0.4 s instead of 3.4 s). Only C of 2 MB and more is kept, from builds that printed no warning; the 8 most recently
  used. `RAE_EMIT_CACHE=off` turns it off (docs/split-c-compile-experiment.md, "The emit cache").

## 0.4.184, 2026-11-29: a rebuild after an edit compiles one part

- A dev build's C parts follow modules (a hash of the Rae file), and each part's object is kept in
  `~/.cache/rae/parts`, keyed by the flags, the runtime, the header and the part. An edit of one module's body
  then compiles one part: 106's C compile and link after a one-line edit takes 0.99 s instead of 1.8 s, and
  0.52 s when nothing changed (136: 1.45 s and 0.72 s instead of 2.5 s). A release build uses ThinLTO's cache
  too: unchanged, 106 links in 0.33 s instead of 10 s. `RAE_C_PART_CACHE=off` compiles every part
  (docs/split-c-compile-experiment.md, "A rebuild after one edit").

## 0.4.183, 2026-11-29: a release build compiles its C on several cores too

- A release build (`rae run`, `rae build`) whose C is at least 2 MB is compiled in up to 8 files with ThinLTO
  when the C compiler is clang. The parts are made so ThinLTO inlines across them as one file does
  (docs/split-c-compile-experiment.md). 106: 23.1 s -> 9.1 s, 136: 35.7 s -> 17.6 s. The program runs as fast:
  the physics benchmark is within 2.2 % per scene, and 136's frame CPU is 4.10 ms either way.
  `RAE_C_THIN_LTO=0` keeps one file.

## 0.4.182, 2026-11-29: a dev build of a Box3D program links

- `rae run --debug` of a program that imports box3d failed to link: without `-DNDEBUG`, Box3D's inline `B3_ASSERT`
  calls `b3InternalAssert`, which the release-built library leaves out. tools/box3d/rae_glue.c now defines it
  in such a library: it hands the condition to Box3D's assert handler (it prints it) and stops at a breakpoint
  when the handler asks, as Box3D's debug build does. The library's own asserts stay off. Run
  `tools/box3d/build.sh` again, or `./rae toolchain deps box3d` (its pin changes).

## 0.4.181, 2026-11-29: a dev build compiles its C on several cores

- A dev build (`rae run --debug`, `--profile dev`) whose C is at least 2 MB compiles it in up to 8 files at once:
  a shared header and parts, a function `static` unless another part calls it (compiler/src/c_split.c). 106's C
  compile goes from 4.5 s to 1.4 s, 136's from 7.3 s to 2.2 s. Release builds stay one file, and the emitted C is
  unchanged. `RAE_C_PARTS=1` builds one file; `RAE_BUILD_PROFILE=dev` makes dev the default profile
  (docs/split-c-compile-experiment.md).

## 0.4.180, 2026-11-29: the JSON helpers find a field's struct by the decl index

- The toJson/fromJson/default emitters found a field's struct by scanning every declaration of the program
  for each field; they take it from the decl index now. CPU time of an emit of 136_walker_character, best of
  five, 3.42 s -> 3.26 s. The emitted C of the examples and every case is unchanged.

## 0.4.179, 2026-11-29: the module-name set grows instead of being rebuilt

- The set of names that qualify as a module from a module (`sema_is_module_name`) adds the declarations put
  in front of a list since it was built, instead of walking every declaration again: on 136_walker_character
  1 full build and 207 additions, where it was 208 full builds. CPU time of an emit, best of five: 106 1.61 s
  -> 1.44 s, 136 3.62 s -> 3.39 s. The emitted C of the examples and every case is unchanged.

## 0.4.178, 2026-11-29: a generic type's fields are registered once

- The compiler registers a generic type's arguments and fields once, not each time it meets the type again
  (each meeting walked the whole field tree: 1.08 million calls on 136_walker_character, now 59 000). CPU
  time of an emit, best of five: 106_mobile_ui 1.89 s -> 1.52 s, 136 3.84 s -> 3.60 s. The emitted C of the
  examples and every case is unchanged.

## 0.4.177, 2026-11-29: the compiler's own work on a big program, about half

- `rae build` / `run` spend about half the time before the C compiler on a big program (best of three, emit
  only, a busy machine): 106_mobile_ui 3.53 s -> 1.99 s, 136_walker_character 8.69 s -> 4.23 s. The emitted C is
  byte-identical. What changed: the "is this generic type already registered?" lookup tries a bucket keyed by
  the type's whole written shape first (it compared about 300 candidates a lookup: 123 million on 136, now 1.5
  million); each folder is listed once per build for the import spelling check and the module folder lookup;
  a qualified call compares the function name before the module's namespace; and a valid shader's naga verdict
  is kept in `~/.cache/rae/shaders` (`RAE_SHADER_CACHE=off` runs naga every time,
  docs/shaders-and-the-compiler.md).

## 0.4.176, 2026-11-29: Rae line numbers in the generated C

- A dev build (`--debug`, `--profile dev`), a `--sanitize realtime` build and any build with
  `--line-directives` write `#line` directives into the C: each Rae function and each statement on a new
  line names its `.rae` file and line, and code the compiler makes up goes back to the C file's own
  numbering. lldb sets breakpoints by Rae file and line and steps by Rae statement; a sanitizer report
  names the Rae line (the sanitize build now has `-g`). Release C is unchanged. `RAE_LINE_DIRECTIVES=1|0`
  overrides it; `RAE_RUN_KEEP_BINARY` keeps the program's `.dSYM` too (docs/rae-lines-in-c.md).

## 0.4.175, 2026-11-29: a project's other run-time folders on a phone

- A project's own pack names the folders its app reads at run time besides `assets/`, as a package does:
  `assets: "assets dist/assets"`. The iOS bundle, the Android APK and the browser's preload stage them at
  their own relative paths (they staged only `assets/` before, so a game reading `dist/assets/layout` found
  nothing on a phone). `rae tree --project-assets` lists them; a folder outside the project is refused.

## 0.4.174, 2026-11-29: undo in the UI editor, and a picture onto a Sprite

- `examples/121_ui_editor`: Cmd+Z and Shift+Cmd+Z undo and redo the inspector's Rect edits and a Sprite's
  textureKey; a picture dragged from the Files panel onto a Sprite sets its textureKey (the key the scene's
  textures know it by) as such an edit (docs/ui-editor-design.md "Undo").

## 0.4.173, 2026-11-29: a Files panel in the UI editor

- `examples/121_ui_editor`: a Files side panel (F or the Files pill): one lib/ui/fileBrowser browser in several
  columns, rooted at the project, showing packs, scenes and pictures, opening a scene or a pack as a project row
  does (refused with unsaved edits), with the open document's row selected and a divider whose width is kept.
  It runs in a UiWorld of its own drawn over the chrome (docs/ui-editor-design.md, "The Files panel").
- lib/ui: `updateUiInputWithin` (ui/InputSystem) gives a world shown in a part of the window the device's input
  there only, or while it holds a press that began there.

## 0.4.172, 2026-11-29: text in the file browser's preview

- The preview column shows the first lines of a text or code file (`FileKind.text`), read on a thread
  (`ui/fileBrowser/TextPeekThread`, at most 16 KB and 120 lines; a file with a zero byte is no text), cut at the
  column's width; the large preview (Space) shows all it read in the picture's place. Cases 1726 and 1727 (the
  thread, on the ThreadSanitizer list).

## 0.4.171, 2026-11-29: the file browser example's gate

- `examples/155_fileBrowser` drives itself by a script (`RAE_FILE_BROWSER_SCRIPT=gate`, `walk`) for its gate
  (`tools/gate.sh`, run by `make test-examples`): into a folder, split, copy to the other pane, rename, trash and
  undo in a temporary folder, a screenshot each; `gate.sh memory` is the memory test.
- An empty `RAE_GPU2D_SCREENSHOT` takes no picture (a program sets it between the frames it wants).

## 0.4.170, 2026-11-29: a file browser example with a split view

- `examples/155_fileBrowser`: a file browser app in columns over lib/ui/fileBrowser, one pane or a split view
  (side by side or stacked, a divider, Tab between the panes, F5/F6 copy or move the selection to the other
  pane); it keeps its panes, folders, divider, column widths and window place, and idles at about 0 % CPU.
- `ui/fileBrowser/FileBrowserFrame`: `fileBrowserFrame` runs the input-side systems a browser needs in their
  order, with `fileBrowserFrameKeysFromDevice()`; an app calls it after `updateUiInput`.

## 0.4.169, 2026-11-29: file drags by a finger

- A finger drags a file in the file browser: held on a row and then moved (held still it is the menu, which a move
  then closes). In one column a drag held at the left edge goes to the column before, or the sidebar's page, so a
  file can be carried to a folder above or a place (docs/file-browser-design.md §18 step 7i, case 1725).
- lib/ui: a finger held on a DragSource that also has an `OnSecondaryClick` drags only once it moves after the hold;
  a scroll root takes a finger's press on a hold-first DragSource, so a finger that moves at once scrolls it.

## 0.4.168, 2026-11-29: the file browser's sidebar as a page in one column

- A touched file browser that shows one column at a time shows its sidebar as a page before the first column:
  Back or a swipe from the left edge at the first column shows the places as wide as the browser, and a tap on
  one goes there. Sidebar rows on touch are 44 points (docs/file-browser-design.md §18 step 7h, case 1724).
- In one column, a change of the browser's width keeps the last column in view.

## 0.4.167, 2026-11-28: the file browser by a finger, one column at a time

- A file browser touched by a finger has rows of 44 points with icons of 28; a tap opens a file, a long
  press is the menu, and a Select button checks rows by taps. Below 600 points of its own width, on touch,
  it shows one column at a time: a folder pushes its column, Back or a swipe from the left edge pops it.
  With a mouse nothing changes (docs/file-browser-design.md §13 and §18 step 7g, case 1723,
  `checks/uiFileBrowser` with `RAE_FILE_TOUCH=1`).
- lib/ui: `ListSelection.clickToggles` (a click toggles its row and opens nothing); a ListView rebuilds
  its rows when its `itemSceneId` changes; a scroll root whose content came to fit during a drag lets go
  of the drag with the finger (it kept every later press as claimed, so no tap clicked).

## 0.4.166, 2026-11-28: sema moves a call's written type argument

- A type written as a call's first argument (`createList(Int, cap: 4)`, a copy's `List(V)`) is
  moved into the call's type arguments by sema once the call is analyzed; the backend no longer
  hoists it (`hoist_type_arg_if_present` is gone). The intrinsics that read their type first
  (`enumFromName`, `enumName`, `enumMembers`, `enumCount`, `sizeof`, `Array`) and a type written
  as a call keep it. No program's behavior changes (generic instances 9b/9's first part).

## 0.4.165, 2026-11-28: a wrapped Text's Hug height follows its text

- A Text with `wrapWidthMode: NodeWidth` and `Size.h: Hug` is as tall as its wrapped lines at the
  node's width, measured again when its text or width changes (it stayed one line tall, and a
  longer text spilled over the nodes under it). Case 1722.

This release ends a series of requests from game proto4 (0.4.151 to 0.4.165): ValueSlider steps
and thumb (0.4.151); the image size cap and render scale cap (0.4.152, Android 0.4.153); DeviceInfo
(0.4.154); ListView nested scenes and empty, loading and error scenes (0.4.155); String.toUpper
(0.4.156); color emoji in Text (0.4.157, browser 0.4.158, Linux 0.4.159); AppLifecycle (0.4.160,
Android frames in the background 0.4.161); audio 0.29.0's mixedMusic intent; a refused WebSocket
upgrade failing (0.4.162, its status on Apple 0.4.163); ListView OnSecondaryClick bindings
(0.4.164); and this.

## 0.4.164, 2026-11-28: ListView bindings for OnSecondaryClick

- A `ListView` binding (and a scene-instance override) names `OnSecondaryClick` with `actionId` or
  `label`, as it names `OnClick`: a list row's menu comes from its item (docs/ui-scene-format.md
  §46). Case 1721.

## 0.4.163, 2026-11-28: a refused WebSocket upgrade's status on Apple too

- On Apple a WebSocket whose upgrade the server refuses now fails with its status, as on Android:
  "upgrade refused: 404 (HTTP/1.1 404 Not Found)". Network.framework does not tell it, so the
  runtime asks the server once more over a plain connection and reads the answer's first line
  (docs/network-connections.md). Case 1720 prints the same text on both.

## 0.4.162, 2026-11-28: a refused or unanswered WebSocket upgrade fails

- `networkConnectWebSocket` to a server that answers the upgrade with an HTTP error (no 101)
  reports `failed`, "upgrade refused: 404 (HTTP/1.1 404 Not Found)" on Android, "upgrade refused"
  on Apple (Network.framework does not tell the status); it waited forever before. A server that
  never answers the upgrade fails it after 15 s. `networkConnectWebSocketWithin(url:,
  handshakeMs:)` chooses that time (docs/network-connections.md). Case 1720.

## 0.4.161, 2026-11-28: Android apps run on in the background

- On Android the app's thread is no longer stopped while it is in the background
  (`SDL_HINT_ANDROID_BLOCK_ON_PAUSE` off): a frame reads `willEnterBackground` as the app leaves and
  can send its last message (docs/app-lifecycle.md). In the background `Gpu2d.windowVisible()` is
  false, `pollClose` waits up to a second for an event (about a frame a second, 0% CPU between),
  and the SDL audio device is paused.
- Coming back, the surface is made for the window Android shows now, asked from Java (SDL's
  window property pointed at a freed window in between), also when the app was busy loading while
  it went away; `Gpu2d.windowResized()` reports the new surface. 106 draws its page again on
  return (it stayed black until touched).
- The crash report on Android names the faulting instruction's library and offset.

## 0.4.160, 2026-11-28: the app's background and foreground as events

- `lib/AppLifecycle`: `appLifecycleNext()` (willEnterBackground, didEnterBackground,
  willEnterForeground, didEnterForeground, in order) and `appInForeground()`; each change wakes the
  frame loop (docs/app-lifecycle.md). On iOS the program reads willEnterBackground while it still
  runs; on Android all four arrive when the app is back (SDL stops the app's thread while paused).
- `Gpu2dSimulatedInput.simulateEnterBackground` now pushes willEnterBackground and
  didEnterBackground; new `simulateEnterForeground` and `wakePending`. Case 1718.

## 0.4.159, 2026-11-28: color emoji on Linux, from Noto Color Emoji in Rae

- On Linux and the BSDs an emoji in text is drawn from Noto Color Emoji's file, read by Rae
  (`lib/text/ColorEmojiFont`: its cmap, GSUB ligatures for sequences, CBLC / CBDT PNGs).
  `RAE_EMOJI_FONT=<file>` uses a CBDT font file on any platform (docs/text-emoji.md). Case 1717.
- `Png.decodePng` reads every color type and bit depth with tRNS (palette, gray, gray + alpha,
  1/2/4/16 bits), as lodepng does. Case 1716.
- `ImageScale.scaledPixelsTo(rgba:, width:, height:, size:)`: a picture at any size (smaller by
  averaging, larger by the nearest pixel); `scaledDownPixels` uses it.

## 0.4.158, 2026-11-28: color emoji in the browser

- In a browser build, an emoji in text is drawn by the page's emoji font through a 2D canvas
  (`fillText`, read back), as on Apple and Android (docs/text-emoji.md). `checks/webEmoji` runs in
  headless Chrome in `compiler/tools/wasm_webgpu_smoke.sh`; `checks/uiTextEmoji` also runs as a
  browser build (its page moved into its `assets/`, its font is `lib/assets/walker`'s).

## 0.4.157, 2026-11-28: color emoji in text

- A `Text` (and every `Gpu2dText` draw) shows color emoji: a picture the font has no glyph for,
  with its whole grapheme (skin tones, flags, ZWJ sequences), is drawn as an image made by the
  platform's emoji font: Apple Color Emoji through CoreText on macOS and iOS, the system's emoji
  font through Java on Android (docs/text-emoji.md). It measures as one 1.2 em square and is never
  split by a wrap. Elsewhere it keeps its place and shows nothing yet.
- `Gpu2dText.emitRun` / `emitRange` take `emojiTint:` (`emojiTintOf(color:)`, a shadow's color,
  or 0 for an outline pass). Case 1715, `checks/uiTextEmoji`.

## 0.4.156, 2026-11-28: String.toUpper

- `"ab12-cd34".toUpper()` is `"AB12-CD34"`: ASCII `a`-`z` become `A`-`Z`, every other character
  stays as it is (digits, punctuation, "é", emoji), beside `toLower`. Case 1714.

## 0.4.155, 2026-11-28: ListView rows with nested scenes, and the empty, loading and error scenes

- A ListView row scene's `SceneInstance` nodes (a row's avatar) are mounted in the row's page before
  the bindings apply, so a binding reaches a node of the nested scene (docs/ui-scene-format.md §61).
- `emptySceneId`, `loadingSceneId` and `errorSceneId` now show: the empty scene when the list has no
  rows, the loading or error scene when the program sets `setListLoadState(world:, list:, state:)`
  to `ListLoadState.loading` or `failed` (`ListViewData.state`). Case 1713.
- `resolveSceneInstancesUnder(world:, uiSystems:, registry:, rootEntityId:, pageId:)` (ui/SceneLoader)
  resolves the instances of one subtree only.

## 0.4.154, 2026-11-28: DeviceInfo, the model, memory, GPU, OS version and locale

- New module `DeviceInfo` (docs/device-info.md): `deviceModel()` ("iPhone16,1", "Pixel 8",
  "Mac15,9"), `physicalMemoryMb()`, `gpuName()` (the Vulkan device on Android, "Adreno (TM) 740"),
  `osVersion()` ("18.1", "15") and `locale()` ("en-FI"). "" or -1 where a platform has none.
  All can be read before the first window, for a graphics tier and for analytics. Case 1712.

## 0.4.153, 2026-11-28: the render scale cap on Android

- `Gpu2d.setRenderScaleCap(cap:)` now works on Android too. The surface is the window's pixels times
  cap / density, the native window's buffers are that size (the compositor scales the frame up), and
  `dpr()` is the cap. The window size and the pointer stay in the same points. On a 2.625 emulator
  under a cap of 1, checks/gpu2dQuality reads a ratio of 1, and the frame fills the screen.

## 0.4.152, 2026-11-28: an image size cap and a render scale cap for the 2D canvas

- `Gpu2d.setImageSizeCap(canvas:, threshold:, target:)`: an image file whose longer side is at least
  `threshold` pixels is uploaded with that side `target` (the aspect kept), for a scene's images and
  `loadImageKey` alike; draws keep their size. A 2048 px image under a 1024 cap takes a quarter of the GPU
  memory. `Gpu2d.imageKeyWidth` / `imageKeyHeight` give the uploaded size.
- `Gpu2d.setRenderScaleCap(cap:)`: the window is drawn at most `cap` pixels a point and shown scaled up
  (Mac, iOS, desktop; not Android yet); changeable while it runs. docs/gpu2d-quality.md has the costs.
- `lib/ImageScale` holds the averaging resize the thumbnails used (`fittedSize`, `scaledDownPixels`).

## 0.4.151, 2026-11-28: ValueSlider steps, a thumb and a finger's press

- `ValueSlider` has `steps` (a drag lands on min + k (max - min) / steps, and the fill shows the snapped value) and
  `thumb` (the track's second child travels the track less its width; the fill ends at its centre).
- A slider's press is the UI hit test's: a finger's grows a thin track to the touch target, and a dialog or a node
  over it takes the press. A scroll root around a slider does not take its drag (docs/ui-scene-format.md §17).

## 0.4.150, 2026-11-28: the expected type no longer chooses an instance

- The C backend takes the instance of a generic call and the type of a literal from sema; the type a value lands
  in no longer overrides it. No program's C changed.

## 0.4.149, 2026-11-28: every expression has a type

- Every expression the C backend asks about has a type from sema. Under `RAE_CHECK_TYPES=1` (the test suite sets
  it) one without a type is an internal error naming it; `RAE_CHECK_TYPES_REPORT=1` prints how the backend's types
  compare with sema's (`compiler/tools/check-types.sh`).
- `log(name(m: m))` of a function that answers a String prints it as a String, where sema could not bind the
  call (an enum given to an `Int`).

## 0.4.148, 2026-11-28: T.default(), toString and toJson typed

- `T.default()` and `T.fromJson(json:)` have the type T names in sema, `value.toString()` and `value.toJson()` are
  a String: `log(value.toJson())` prints the String as it is instead of through an Any. A method call of a
  function with no result is void.

## 0.4.147, 2026-11-28: a literal has the type it lands in

- A struct, list or `none` literal without a written type has the type of where it lands in sema, also as the
  argument of a generic method (`list.add(value: { ... })`); a module-qualified call of a function with no result
  is void; `sizeof`'s argument has the type it names. Statements that hold no String lose their string-pool mark.

## 0.4.146, 2026-11-28: a call that answers nothing is void

- Sema types a call of a function with no result as `Void`, so a statement of such a call no longer marks the
  string pool. `RAE_CHECK_TYPES=1` and `compiler/tools/check-types.sh` count expressions nobody typed
  (`untyped`).

## 0.4.145, 2026-11-28: an optional reference is its own type in sema

- Sema tells an optional reference (`opt view T`) from a reference to an optional (`view T` with T an optional),
  and the backend takes both from sema. No program's C changed.
- An `if let` binding is visible in its success branch only; in the `else` branch its name is what it was
  outside (it was the binding before).

## 0.4.144, 2026-11-28: the backend reads sema's types

- The C backend takes an expression's type from sema; it works one out itself only for a local's name (its
  declared type) and for a type that nests a reference and an optional. The C of 106, 121 and 136 is unchanged.
- `Array.set` on an `Array` of `List`s, maps or structs that own memory frees the element it overwrites (it leaked
  it), as it already did for Strings.

## 0.4.143, 2026-11-28: a generic extern call is typed; view x and Buffer slots too

- A call of a generic extern with its type written first (`rae_ext_rae_buf_get(V: Int, buf:, index:)`) has its
  result type in sema, so a literal stored through `rae_ext_rae_buf_set(Float, ...)` is a Float literal.
- `view x` / `mod x` arguments and `Buffer` slots have sema's type in the backend; a write into a `Buffer` slot
  stays a raw write. No program's behavior changed.

## 0.4.142, 2026-11-28: a local is not taken for a global of its name

- The backend no longer takes a local for a module-level value of the same name where it looks at a function's
  body before declaring its locals (a `const source: String` gave a local `source: Int` the const's type there).
  No program's C changed.

## 0.4.141, 2026-11-28: the backend reads sema's type where it had none

- A unary expression, a box, an `own` and a `Float64` binary have sema's type in the backend: `log(x++)` prints
  through the typed path instead of an Any, and a function of numbers no longer marks the string pool.
- In an `if let x: view T = ...` presence test, `x` is still the optional (it was typed as the narrowed `view T`).

## 0.4.140, 2026-11-28: integer widths and typed consts

- An integer expression of another width than `Int` (`UInt64` flags, a `UInt64` hash) keeps its width in the C:
  a literal beside it is of that type, and an unsigned multiply wraps as every unsigned operation does, where it
  could go through the `Int` overflow check before.
- A module-level const has its declared type wherever it is read. A float literal beside `toFloat(<const>)` is a
  32-bit float, as beside any `Float`, and `Int` arithmetic on consts is overflow-checked like any other.

## 0.4.139, 2026-11-28: an enum case is its enum's type; RAE_CHECK_TYPES

- An enum case read (`Kind.small`) has its enum's type, so an overloaded function is chosen by it:
  `nameOf(value: Kind.small)` called the overload for another enum before.
- `RAE_CHECK_TYPES=1` prints, at the end of a build, how often the backend's type of an expression agrees with
  sema's; `compiler/tools/check-types.sh` sums it over the cases and three examples
  (docs/generic-instances-design.md step 9).

## 0.4.138, 2026-11-28: the same C every run

- Two container types with one name (`List(Any)` and `List(opt Any)`) made their drops in an order that followed
  memory addresses, so a program's C could differ from one build to the next (case 1679 did, about one build in
  four). They are now ordered by what their type arguments are. Both drops did the same, so no program ran
  differently; the C of every case and of 106, 121 and 136 is now the same in every build.

## 0.4.137, 2026-11-28: the backend's unreached type guesses removed

- The backend's guesses of a generic call's result type that nothing reached, or that changed no C, are removed,
  and the C of a program's functions is written straight out instead of through a buffer per body (every instance is
  registered before the C). The C is unchanged: every case and 106, 121 and 136, byte for byte.

## 0.4.136, 2026-11-28: the backend's dead type-parameter code removed

- The backend's leftover code for a generic function's type parameters is gone: `CFuncContext`'s
  `generic_params` / `generic_args`, the substitutions on them and the helpers that acted only through them.
  The C is unchanged (106, 121 and 136 byte for byte).

## 0.4.135, 2026-11-28: instances registered once, before the C

- Every instance of a generic function is registered before the C is written; one registered while it is written
  is an internal error (`RAE_LATE_SPECIALIZATIONS` is gone). Two spellings of one primitive (`Float32` and
  `Float`) are one instance.
- The backend no longer carries a generic function's type parameters while writing C.

## 0.4.134, 2026-11-27: discovery walks the analyzed instances

- The backend's search for the types an instance uses walks the instance's analyzed copy instead of its template:
  the same C, a little faster (106 3.6 s, 121 4.9 s, 136 8.0 s).

## 0.4.133, 2026-11-27: the template way of generic instances removed

- `RAE_GENERIC_INSTANCES` and `RAE_DISCOVERY_INSTANCES` are gone: every instance of a generic function is written
  from the copy sema analyzed, and the C has sema's instances (docs/generic-instances-design.md step 8). The
  pre-suite stage that kept the old way working is removed with it.

## 0.4.132, 2026-11-27: the C from sema's instances by default; a list literal's own add

- The backend builds the C from the instances the compiler decided, by default; its own search only collects
  types (`RAE_DISCOVERY_INSTANCES=1` goes back, for one version). Builds take 13 to 16 % less CPU (106 3.65 s,
  121 4.9 s, 136 8.1 s).
- A list literal no longer uses a program's own generic `add` (or `createList`) of another type in place of
  List's (case 1648).

## 0.4.131, 2026-11-27: instances from sema's registry, behind a switch

- `RAE_DISCOVERY_INSTANCES=0` builds the C from sema's instances alone, with the backend's own search used only
  for types: the same functions, 12 to 15 % less CPU. Not the default yet (one case, 1648, needs the call emission
  to read sema's instances). Sema's instances are now registered in the order sema made them.

## 0.4.130, 2026-11-27: faster builds, two more scans made lookups

- Registering an instance of a generic function compares it only with the same function's instances, and the
  question whether a call returns a reference looks the name up: CPU of `rae build --emit-c` 106 4.5 s to 4.2 s,
  121 6.8 s to 5.7 s, 136 12.3 s to 9.2 s (docs/generic-instances-design.md section 3).

## 0.4.129, 2026-11-27: the may-wait walk reads instances

- The may-wait analysis (and the realtime check and the resumable twins on it) follows each generic call to the
  instance the compiler decided for it, instead of resolving it by name: no call is approximated any more in
  106, 121 or 136, and the reports are exact. A field loop rewritten into an `if` no longer looks like a
  `taskScope` to it (the reports counted task joins that were not there).

## 0.4.128, 2026-11-27: generic instances written from their clones by default, a spawn in a generic function

- Each instance of a generic function is written from the copy sema analyzed, by default (docs/generic-instances-design.md
  step 6). `RAE_GENERIC_INSTANCES=0` goes back to the template for one version; a pre-suite stage keeps that way
  working.
- A spawn inside a generic function works (it was an error since 0.4.84). Case 1709.
- Builds are about twice as fast: the may-wait walk looks a call's name up in an index instead of scanning every
  declaration (CPU of `rae build --emit-c`: 106 8.3 s to 4.5 s, 121 13.2 s to 6.8 s, 136 24.5 s to 12.3 s).

## 0.4.127, 2026-11-27: every case passes with generic instances written from their clones

- With `RAE_GENERIC_INSTANCES=1` every case (all 1415) and the type matrix pass; the lists of known failures are
  empty. A `view T` of an optional T is a reference to the optional in an instance too, and a `let x: T` read raw
  out of a slot keeps the template's meaning (the slot's value, not dropped, a String still owned when it is
  moved out).
- Fixes for plain code found on the way: `equals()` of a `view List` parameter compiles, `Array.set` moves its
  value in instead of storing it and then dropping it, and `ret none` from a function that returns an optional
  reference no longer skips its String pool flush.

## 0.4.126, 2026-11-27: more generic instances written from their clones

- With `RAE_GENERIC_INSTANCES=1`, ten more cases pass (1405 of 1415) and the type matrix passes completely: a type
  written out in an instance as `Task(Int)`, `Array(Int, cap: 2)` or `Entry(V)` of an optional V is read as a
  type, an optional type parameter the clone left as its name is read from the instance's arguments, `Pair(Int).default()`
  works, `var zero: T` keeps its meaning (all zeros), and an instance asked for through a `mod T` place is the
  same instance (it was a second one with types spelled empty). Off, nothing changes.

## 0.4.125, 2026-11-27: generic instances written from their analyzed clones, behind a switch

- `RAE_GENERIC_INSTANCES=1` writes each instance of a generic function (its prototype and body) from the clone
  sema analyzed, as a plain function, instead of from the template with its type parameters substituted
  (docs/generic-instances-design.md step 5). Off by default; nothing changes without it. With it, 1395 of 1415
  cases pass, a spawn inside a generic function and `Array(T, cap: 2)` in one compile, and the type matrix fails
  for one type only. A new pre-suite stage (`tools/generic-instances-stage.sh`) runs the cases that declare a
  generic function and the type matrix with the switch, against lists of known failures that only get shorter.
- The instance prototypes come from one function, and `enumFromName` / `enumName` / `enumMembers` /
  `enumCount` accept a type written out as a call.

## 0.4.124, 2026-11-27: HTTP requests with a method and a body; game proto4's requests released

- `lib/net/HttpGet`: `httpRequest(method:, url:, headers:, body: List(UInt8), timeoutMs:)` and
  `httpRequestString(..., body: String)` send any method (POST, PUT, DELETE, ...) with header lines of the caller's
  (`Content-Type: application/json`, `Authorization: Bearer ...`) and the body with its `Content-Length`. A method
  that is not a token (a space, a line break) is refused before anything is sent, as is a caller's
  `Content-Length`. A 4xx or 5xx comes back with `ok` true, its status and its body. `httpGet` / `httpGetWith`
  are unchanged (now a GET through `httpRequest`). Case 1708 against lib/net/ecs's server: a POST and a PUT
  echoed back, a DELETE with no body, a 404's body, a timeout, the refusals.
- `examples/154_http_worker`: a UI app's HTTP call on a spawned worker, the result back on a `Channel`, the frame
  loop polling it, so the frames never wait for the network.
- With this, every request game proto4's port made on Rae 0.4.96 has run (0.4.97 to 0.4.124): done, or
  postponed only for hardware or accounts this machine does not have (push notifications on a real
  Firebase project and on an iPhone with an APNs key).

## 0.4.123, 2026-11-27: App Tracking Transparency and SKAdNetwork

- `lib/AppTracking` (iOS): `appTrackingStatus()` (`TrackingStatus` notDetermined, restricted, denied,
  authorized), `requestAppTracking()`, `appAdvertisingId()` when authorized, and
  `updateConversionValue(fineValue:, coarseValue:, lockWindow:)` for SKAdNetwork (0 to 63; iOS 16.1's full call, older
  forms before). Elsewhere notDetermined and no-ops. Headless, a simulated answer (`RAE_TRACKING_ANSWER`).
  `tools/ios/gen-ios.sh` requires `RAE_IOS_TRACKING_USAGE` for such an app and links the frameworks. Case 1707;
  docs/app-tracking.md.

## 0.4.122, 2026-11-27: push notifications on Android

- `lib/PushNotification` on Android through Firebase Cloud Messaging: an app built with
  `RAE_ANDROID_GOOGLE_SERVICES=<its google-services.json>` (kept out of git) gets the token, the messages that
  arrive while it runs (the data keys, and "notification" with title and body) and the tap that opened it (the data
  keys, `tapped` true). `tools/android/gen-android.sh` adds Firebase Messaging 24.1.2 and its libraries without
  Gradle (`tools/android/firebase`: a pinned, sha256-checked lock, their resources, R classes and merged
  manifests). Without the JSON the app builds without Firebase and registering answers false.
- `localNotificationAsk()` / `localNotificationAllowed()` work on Android: Android 13's `POST_NOTIFICATIONS`
  question, the permission push notifications share. Scheduling stays iOS-only.

## 0.4.121, 2026-11-27: push notifications on iOS

- `lib/PushNotification`: `pushNotificationRegister()` asks for the device token (APNs on iOS),
  `pushNotificationToken()` / `pushNotificationError()` read it, and `nextPushNotification` hands out each
  notification that arrived while the app ran (`tapped` false) or whose tap opened or launched it (`tapped` true),
  with the server's JSON payload. The permission is LocalNotification's. Headless, a simulated token
  (`RAE_PUSH_TOKEN`); everywhere, `RAE_PUSH_OPENED` and `simulatePushNotification` stand in for the system.
  `tools/ios/gen-ios.sh` writes the `aps-environment` entitlement (`RAE_IOS_PUSH_ENVIRONMENT`). Android (FCM) is
  not done yet. Case 1706; docs/push-notifications.md.

## 0.4.120, 2026-11-27: open a link in the browser or the store

- `openUrl(url:)` in `lib/AppLinks` hands a link to the system: SDL3's `SDL_OpenURL` (iOS UIApplication open,
  Android an ACTION_VIEW intent, macOS NSWorkspace, the desktop's default browser). It answers whether the system
  took it, opens only http(s), `itms-apps://` and `market://`, and refuses anything else. Headless it logs
  `[openUrl] <url>` and opens nothing. The iOS Info.plist declares `http`, `https` and `itms-apps` in
  `LSApplicationQueriesSchemes`. Case 1705; docs/app-links.md.

## 0.4.119, 2026-11-27: the soft and rigid haptic impacts

- `HapticImpact` has `soft` and `rigid` (iOS 13's UIImpactFeedbackStyle styles: a dull thud and a sharp
  knock) beside `light`, `medium` and `heavy`. On iOS they play through their own generators (slots 5 and 6 of
  runtime_haptics_apple.h); a headless run logs `[haptics] impact soft` / `[haptics] impact rigid`; the Mac,
  Android and the web stay silent as before. Case 1316.

## 0.4.118, 2026-11-27: drags a game can use for its cards

- A `DragSource` has its own start distance (`startPoints`, 5) and hold time (`holdSeconds`, 0.4; 0: a finger drags
  at once, as a mouse), and with `follow` the node itself follows the pointer (offset kept, raised into
  `followLayer`, "hud", put back at the end) instead of a label.
- `DragEvent` `drop` and `canceled` carry the release velocity, `velocityX` / `velocityY` in points per second over
  the last 0.1 s. The existing drags are unchanged (cases 1600, 1601). Case 1704; docs/ui-scene-format.md
  section 56.

## 0.4.117, 2026-11-27: a node that takes presses and fires nothing

- `PressSink` (`"PressSink": {}` on a node) takes presses where the node is and fires nothing: the hit test returns
  it like a clickable, so a tap on a HUD's or a toolbar's empty part no longer reaches the card under it; its
  release sends no UiAction, it shows no pressed look, has no accessibility role, is no touch target and does not
  grow for a finger. A clickable inside it keeps its taps; a scroll drag that begins on it scrolls as before
  (docs/ui-scene-format.md section 60). Case 1703.

## 0.4.116, 2026-11-27: an AnimFrames with an AnimTrigger waits for it

- An `AnimFrames` whose node has an `AnimTrigger` no longer plays once at mount: it stays stopped and its Sprite
  keeps its own texture until the trigger fires (a tab icon's swing on its tab's action, then
  `onEndTextureKey`). An `AnimFrames` without a trigger still plays from its first frame (a looping idle).
  Case 1702.

## 0.4.115, 2026-11-27: a sprite masked by another texture

- `Sprite.maskKey` (a texture key) and `maskLuminance`: the sprite shows only where the mask image's alpha (or its
  brightness, for a black-and-white mask) is set, the mask stretched over the sprite's box and moving with its
  node (docs/ui-scene-format.md section 59). gpu2d's image pass binds a second texture for it (Gpu2dCanvasImage
  `canvasSetImageMask` / `canvasClearImageMask`); an image's uniform is 36 floats.
- A node's children, shapes and text are not masked by it. Case 1701 and the hardware check
  checks/uiTextureMask.

## 0.4.114, 2026-11-27: a node's saturation for its subtree

- `TransformFx.saturation` (1 by default, 0 grey) reaches everything a node and its subtree paint, like `alpha`:
  shapes, text, a sprite's tint and an image's texels are mixed toward their BT.601 luminance (0.299, 0.587,
  0.114), the alpha kept, nested values multiplying, the layout unchanged (docs/ui-scene-format.md section 58).
  It is accumulated into `WorldVisual.saturation`; the canvas applies it where every color is queued
  (Gpu2dCanvas `canvasSetSaturation` / `canvasPushSaturation` / `canvasPopSaturation`), and gpu2d_image.wgsl
  to the texels (an image's uniform is 32 floats).
- Case 1700 and the hardware check checks/uiSaturation.

## 0.4.113, 2026-11-27: Fit and Fill art under an uneven scale

- A `Sprite` with `scaleMode` Fit or Fill under a node scaled unevenly (`scaleX` 0.5, `scaleY` 1: a card flip) is
  fitted or filled in the node's own box first and then scaled with it, so it squeezes with its node. Before, it
  was fitted in the squeezed box and drawn evenly smaller, and Fill cut away what the squeeze took. At equal
  scales nothing changes. Gpu2dCanvasImage `canvasDrawImageKeyScaledIn` takes the node's scales.
- A `Text` scales evenly (by `scaleX`), now said in docs/ui-scene-format.md section 57. Case 1699.

## 0.4.112, 2026-11-27: a theme with more than one text font

- A scene's `assets.fonts` may name more text fonts beside `text` and `icons` (`"cards": "../fonts/Jost-Bold.mtsdf.json"`);
  the UI loads them all (UiShell, loadUiAssets; the font cache by path), each with its own atlas. A text style's
  `font` picks one, and so does a Text's `styleOverride` `font`; the text draws and measures (Hug, shrinkToFit,
  the layout's measure) in it. A style without `font` draws in `text`, and so does one naming a font the scene
  does not declare, which is an `unknownToken` diagnostic (`text.<style>.font`) and a log line.
- A style's default font is now none (the first font) instead of the word `"body"`, which named nothing; the
  themes in the repository that wrote `"font": "body"` now write `"font": "text"`. A theme elsewhere that keeps
  `"body"` draws as before and gets the diagnostic.
- `Gpu2dUi.fonts` / `fontNames` hold the other fonts; ui/RenderSystem `uiTextFont` / `uiEntityTextFont` give a
  text's font. Case 1698.

## 0.4.111, 2026-11-27: a text outline past its font's distance range thins instead of boxing

- An MTSDF atlas carries a distance of half its `distanceRange` outside each glyph, scaled to the drawn size. An
  outline (or a shadow's softness) wider than that filled each glyph's whole quad, a box round every letter of a
  small outlined text. gpu2d_text.wgsl now holds the outline and the softness to what the range carries, so the
  outline thins.
- The renderer logs once per text style and font when its outline and softness at the drawn size need more:
  `[text] style 'label' at 32 px with a 2 px outline ... needs an atlas distanceRange of 8 or more ...`. The rule,
  in docs/ui-scene-format.md section 42: distanceRange >= (2 x outline + softness) x bakeSize / drawn em, in
  pixels. `SdfFont.bakeSize` is the atlas's `size` (pixels per em).
- Case 1697 (logged once with range 4, nothing with 12) and the hardware check checks/uiTextOutlineRange (no
  filled corner of any glyph quad on a range-4 font; all of them filled without the shader's limit).

## 0.4.110, 2026-11-27: a nine-slice's border scale

- `Sprite.nineSliceScale` (1 by default) draws a nine-slice's borders that many design units a source pixel,
  before the shrink to fit a small box: 1/3 for art made at 3 canvas units a point in a layout in points, whose
  borders were three times too thick. In the scene format and the UI editor's inspector.
- `Gpu2d.drawImageKeyNineSlice` and `canvasDrawImageKeyNineSlice` take `borderScale` after `bottom` (a call
  without it no longer compiles; pass 1.0 for the old thickness).
- Case 1696: borders of 30 at 1/3 in a 100 x 40 box are 10 thick, at 1 they are 20 as before.

## 0.4.109, 2026-11-27: a turned or scaled clip keeps its rounded corners

- A node with `Overflow: Clip` and a `CornerRadius` clips its children to its rounded box in its own frame, however
  its TransformFx turns and scales it (`Gpu2d.pushClipFrame`, Gpu2dCanvasClip `canvasPushClipFrame`). The box,
  text and image shaders evaluate the rounded box there, so a turned card's corners are round, its radius scales
  with it, and the edge's smoothing stays about a pixel. Before, a turned clip was the axis-aligned box round the
  card, rounded only while upright or upside down, and the radius was the full size at every scale.
- A plain rect clip inside a turned one keeps the turned shape; two upright clips intersect as before. The clip
  uniform is 48 bytes (its frame's 2x2 added), and an image's uniform 28 floats.
- Case 1695 and the hardware check checks/gpu2dTurnedClip (turned 0, 0.2, 1.0, 3.14 at scale 1, 0.7, 0.5 and
  flipped: no pixel outside the rounded box, every corner tip empty, for boxes and text).

## 0.4.108, 2026-11-27: an optional result of a generic call is checked like any other

- A generic call that returns an optional (`list.modAt(index: i)`, `list.copyAt(index: i)`) now has that type, so
  using it unchecked is the same error as for a plain function: `this value is optional ... check it before
  using the field`, or `optional not unwrapped`. Before, the C took the value without looking.
- Fixed where lib/ did that: ui/timelineSystem, ui/flameGraphSystem (an `if let` of the `mod` element),
  ui/WindowGeometry, HotReload, SkyHosek, app3d/UiShell and ui/DebugOverlay (`copyAtDefault`, the index being
  checked already), and example 144.
- Sema reads a call's type from its instance and no longer works it out a second time.
- The C backend writes an optional reference it gets as a type (`opt view T`) with its payload's name: the text of
  `{list.viewAt(index: 1)}` printed the pointer as a number once the call had its type. And `if let one: Int =
  kinds.copyAt(index: 0)` of a List of an enum holds what the call answers (`opt Kind`), read as the Int it is.

## 0.4.107, 2026-11-26: generic instances spelled as Rae types

- An instance of a generic function names its type arguments as Rae types (`UInt8`), not by their C names
  (`uint8_t`). So a generic call inside a spawned generic function gets its instance, and the type of a generic
  call that returns a value (not an optional) is known to sema's checks.
- The C backend also emits the instances sema decided that its own search did not find; one nothing calls is an
  unused static function.
- `lib/core/JsonScan.rae` drops four `as UInt8` casts the compiler now sees are redundant.

## 0.4.106, 2026-11-26: sema has every instance of a generic function

- Sema now decides every instance the C calls: in all test cases and in examples 106, 121 and 136 it has the same
  instances as the backend's own search. It reads type arguments written as a call (`List(Int)`), by name
  (`T: T`) or as the qualifier (`Float.createList(cap: 4)`, `Query.query2(...)`), chooses among templates as the
  resolver does, and gives field defaults their list instances.
- The suite builds the cases with `RAE_CHECK_INSTANCES=error`: an instance the C calls that sema did not decide
  fails the build.

## 0.4.105, 2026-11-26: sema decides the instances of generic calls (first part)

- Sema finds the instance of each call of a generic function, in plain functions and in instances, from the
  type arguments written or inferred from every value whose type it knows (`makeBoth(value: 3)` is `makeBoth` of
  Int; before, only a struct or buffer argument was used). Each instance is made once, in a registry hashed by the
  template and its types, and analyzed after the function that made it. Container drops and list literals have
  their instances too. The backend still emits from the templates (docs/generic-instances-design.md, step 4).
- Errors of such an instance say where it was made: `(in describe(T: Other), made at Main.rae:32)`. A generic
  call is checked against its instance's parameters, as a plain call is: `own` handed to a `view`, `mod` or
  `copy` parameter, and a local moved into `own T` and used again.
- `RAE_CHECK_INSTANCES=1` prints the instances only the backend or only sema has; `RAE_SEMA_INSTANCES=0` turns
  sema's deciding off.

## 0.4.104, 2026-11-26: lib/ and packages give several results instead of status pairs

- Functions that returned a type only to pair a value with its status now return labeled results: lib/net
  (`IoResult`, `SocketResult`, `AddressResult`, `JoinResult`: `bytes, status`, `socketId, status`, `address,
  status`, `kind, slotIndex`), lib/wasm (`WasmCallResult`, `WasmBytesResult`: `values, error`, `bytes, error`),
  the Files trash steps (`TrashAnswer`), `x509VerifyChain` (`ok, reason, certificates`), qr 1.4.0's `decodeGrid`
  (`GridOutcome`) and storeKit 0.1.3's request results (`ProductsResult`, `PurchaseResult`, `EntitlementsResult`,
  `FinishResult`). Those types are gone; a caller writes `let read: Int = bytes, let status: NetStatus = status =
  socketRead(...)`. Wrappers pass a call's results on with `ret f(...)`.
- Kept as types: the key pairs (`Ed25519KeyPair`, `P256KeyPair`), the Box3D port's results, and types that are
  stored or passed on (`WasmHostAnswer`, `LocationAnswer`, `HitFound`, `FeaturePair`).
- Compiler: a generic function that takes apart another generic function's results with a type argument written
  (`makeBoth(T, value: value)`) is accepted in its instances; it failed with "cannot tell which function". Case 1691.

## 0.4.103, 2026-11-26: a `ret` passes on another function's results

- `ret socketRead(...)` in a function with several results passes on that call's results whole, when they are the
  function's own: the same labels, each of the same type (in any order). Results that differ are taken apart and
  given by label, as before; the error says which label or type differs.
- Cases 1691 and 1692; spec/rae.md 5.5.

## 0.4.102, 2026-11-26: several results in the spec, and their first uses

- spec/rae.md 5.5 describes several results: declaring them, `ret`, taking the call apart, what is refused,
  ownership, and that a function with one result is compiled as before.
- First uses in `lib/ui`: `statHit` answers `column` and `row`, `lineHit` `series` and `point`, `timelineHit` `lane`
  and `span`. The types `StatHit`, `LineHit` and `TimelineHit`, which only carried those two numbers out, are gone:
  a caller writes `let hitLane: Int = lane, let hitSpan: Int = span = timelineHit(...)`.
- Measured, release build: 3 000 000 calls of `timelineHit` take 26 ms before and after; 50 000 000 calls of a
  function of two numbers take 72 ms as a struct and 72 ms as two results.

## 0.4.101, 2026-11-26: several results wherever a call can be

- The call that is taken apart can be a method call (`let wide: Int = wide, let tall: Int = tall = box.split()`), a
  call of a generic function or method (`func makeBoth(T: type, value: view T) ret value: T, fine: Bool`; each
  instance has its own results), a module's function by the module's name, and a call inside `unsafe`. A function
  with several results may wait: it runs as a resumable task like any other.
- Refused, each with its own error: `spawn` of such a function (a Task has one result), `extern` and `cExport`
  functions with several results, such a call as the subject of a `match` or an `if let` or as any other value, and
  `ret f()` that passes another function's results on (take them apart, then give each by its label).
- A local written `T` that is an Any in an instance and is moved into an `own` parameter was copied and never freed
  (found by the type matrix).
- Cases 1691, 1692, 1693; the type matrix has the source in its generic programs too (5 910 combinations).

## 0.4.100, 2026-11-26: several results that own memory

- The results of a function with several can be anything a single result can: a String, a List, a map, a struct
  that holds them, an `opt T`, an Any, an Array. `func parse(text: view String) ret value: Int, error: opt String`
  with `ret value: 0, error: "nothing to parse"` and `ret value: n, error: none` is the shape for errors.
- The caller owns what it binds, and frees it where the local's scope ends. In a `ret`, a local of the function
  moves out (also written `own name`), a place is copied (a parameter that is a view, a field), and what a call or
  a text makes is given as it is. A local named by two values of one `ret`, or still used by a `defer`, is copied.
- Case 1690 (leaks, and under AddressSanitizer); the type matrix has `one of several results` as a source (5 655
  combinations).

## 0.4.99, 2026-11-26: several labeled results

- A function can have several results, each with a label: `func divide(a: view Int, b: view Int) ret quotient: Int,
  remainder: Int`. Every `ret` gives each of them by its label (`ret quotient: a / b, remainder: a % b`); one that
  gives only some is an error.
- The call is taken apart where it is made, each local with its type and the label of the result it takes:
  `let quotient: Int = quotient, var rest: Int = remainder = divide(a: 7, b: 2)`. A local may have its label's name.
  Every result goes to a local, and such a call is no value anywhere else. `rae format` puts a local per line when
  the statement does not fit.
- For now the results are numbers, Bools, Chars, enums and structs of those, in a plain function; results that own
  memory (a String, a List), generic functions and method calls are the next steps. Each is an error that says so.
- The form was only parsed before: sema checked every value against the first result's type, and the locals of
  `let sum: result, let err: error = f()` did not exist afterwards. That untyped form is an error that shows the
  new one.
- A function with one result is compiled as before: in C, several results are one struct returned by value.
- Cases 1687, 1688, 1689; 104, 105, 202, 813 updated.

## 0.4.98, 2026-11-26: instances of generic functions are analyzed in full

- Every instance of a generic function is analyzed like a plain function: every statement, moves, frozen `let`s,
  parameter modes, main-loop rules. Before, only the first statement of the few instances sema made was. An error is
  reported once per place and names the instance: `... (in frozen(T: Int))`, with where it was made when sema made
  it. The same error at the same place is printed once, also outside generics.
- What it found in `lib/`, fixed: a changed `let` in `StringMap.remove`, `IntMap.remove`, seven queries of
  `ecs/Query`, `Tag.taggedEntities` and `QuickSort.quickSort`; parameters without a mode in `Atomic` (now `view T`)
  and `SpscRing`; `SpscRing` now opens `Atomic`. In the examples 134 and 135, a changed `let`.
- `match let` works in a generic function (it was an error of the C compiler), and `if let x: T = stored` of a stored
  optional is the error it is in a plain function (it freed what it shared twice).
- In an instance, the functions declared next to its type arguments are open (a game's hooks called from
  lib/app3d's `runWalkerGame`), a field loop over a struct without fields has no pass, and a Bool converts to and from
  a number with `as`.
- A build takes about a fifth more CPU time for this (106: 5.5 s to 6.5 s); the later steps of the design take it
  back.
- Cases 1685, 1686; docs/generic-instances-design.md.

## 0.4.97, 2026-11-26: copies of generic functions are complete

- An instance of a generic function, and each pass of a loop over fields, is a copy that shares no node with its
  template, with the type parameters written out (`compiler/src/ast_clone.c`). The elements of a list literal, a match
  statement, `own` and a loop's step were shared, so what was found for one instance stayed in the template for the
  next. The C of the 1 600 programs of this repo is the same but for one function that was emitted for a wrong
  instance's call.
- `RAE_CHECK_CLONES=1` (on in the suite) compares each copy with its template.
- Case 1684; docs/generic-instances-design.md.

## 0.4.96, 2026-11-25: the type matrix

- `compiler/tools/typeMatrix.py` (`make -C compiler type-matrix`, a stage of the suite, about 10 s): 15 types x 11
  sources x 17 positions, as plain functions and inside generic functions, checked for their values, leaks and
  AddressSanitizer. What fails today is in `compiler/tools/type-matrix-known.txt`, which only gets shorter: a spawn
  inside a generic function.
- What it found, all of it fixed:
  - `check(ok: same(value: note) is other)` and `"{same(value: note)}".length() > 0` made `same` for a Bool or an Int,
    the type wanted around it: an error of the C compiler.
  - `same(value: task.get())` was an error of the C compiler for every type but Int.
  - An Any and a String or a number in an `is`, `let x: Any = same(value: "text")`, `copyAtFallback` of a List(Any) (an
    error of the C compiler, then a leak), a `view List` with an `is` inside a function that returns a Bool.
  - `spawn f(value: own text)` leaked the String; `make() is label` leaked the result of `make` when the struct
    holds only Strings and numbers.
  - Inside generic functions: an `opt T` of their own, and a generic call in a list literal that is right ("no overload
    takes ...").
- Case 1683; docs/generic-instances-design.md.

## 0.4.95, 2026-11-25: a loop over a generic call

- A loop over what a call of a generic function or method answers (`loop let key: view String in map.keys()`,
  `in listOf(...)`, `in pair.all()`), over a field of one and over a match: they were errors ("collection loops require a
  List(T)"). `in own list` ran no pass at all, and an Array made for the loop was an error of the C compiler. What was
  made is freed when the loop is left.
- What a generic call answers is checked where it lands: `let list: List(String) = listOf(first: 3)` is an error of
  Rae's, where it was one of the C compiler.
- Generic calls in generic calls over lists (`same(list: same(list: listOf(...)))`), and `{ first: value }` with a
  `view T` that is a number, were errors of the C compiler.
- Cases 1681 and 1682.

## 0.4.94, 2026-11-25: an Any owns what it holds

- A String put in an `Any` (a let, a field, a List, a map, an Array, an optional, a result) is copied, copied again with
  the Any, and freed with it. The Any pointed at the String of somebody else, which was freed under it.
- A struct literal makes the Any of its field: a String was an error of the C compiler, and `{ value: 3 }` stored 0.
- A `view Any`, a `mod Any`, an `opt Any`, `is` of two, and a `match` that gives one work; they were errors of the C
  compiler, or read what is not there.
- The text of an Any inside a list, a map or a struct frees what it made. A UInt32 in an Any is a number (it was a
  character), and so are the other narrow integers and an enum.
- A struct, a List or a map for an `Any` is an error (`log(value)` takes any value, as before).
- Cases 1679 and 1680; docs/ownership-model.md.

## 0.4.93, 2026-11-25: text and `is` of an Array

- `log(array)`, `"{array}"` and `array.toString()` of an `Array(T, cap: N)` write its elements as a List's (`[1, 2]`),
  also inside a List, a map, a struct, an optional, a task's result and a generic function. They were errors of the C
  compiler, and `<Array>` inside another value.
- `a is b` and `equals(a:, b:)` of two Arrays, and of values that hold them, compare element by element with the rule of
  T. They were errors of the C compiler, or compared the bytes: Arrays of Strings with the same text were not equal, and
  neither were `0.0` and `-0.0`.
- An `Array(opt Task(T), cap: N)` compiles.
- Case 1678.

## 0.4.92, 2026-11-25: a search of files done again

- A file browser that searches the same words again (after a move, a trash, a change on the disk) shows what it found
  when all of it is there. A first part alone, on a slow disk or a busy machine, took the other rows away for a moment,
  and the selection with them: it went to another row, and a folder there opened.
- Case 1628.

## 0.4.91, 2026-11-25: a local that hides an outer one

- A `ret`, `break` or `continue` in a block whose local hides an outer one of the same name frees both, each once. The
  outer one leaked, and the inner one was dropped twice: a Task hung the program, a destructor ran twice.
- A move of the outer local before it is hidden is known after the block: using it there is an error (it was freed).
- A `defer` may use a name that a nested block binds again.
- Cases 1676 and 1677.

## 0.4.90, 2026-11-25: `defer`

- The statements of a `defer { }` are checked as any others: types, names, frozen `let`s, moves. They were not checked
  at all. A generic function called only in one is compiled, and a task or a taskScope in one works.
- **Breaking:** a `defer` runs where the block it is in is left, as documented: at its end, and before a `ret`, `break`
  or `continue` leaves it. It ran at the end of the function instead: also when its block was never entered, once for
  all the passes of a loop, and after the locals it used were freed. In a generic function it ran only at a `ret`.
- `ret x` hands over a copy when a defer uses `x`, and is an error when that type cannot be copied.
- A `ret` in a defer, a `break` or `continue` out of one, a defer of `main` before its `mainLoop`, and a defer that uses
  a name that is bound again after it are errors.
- Cases 1674 and 1675; docs/drop-semantics-and-defer.md.

## 0.4.89, 2026-11-25: spawns written as statements

- A `spawn work(...)` written as a statement in a taskScope is waited for at the end of the scope, and before a `ret`,
  `break` or `continue` leaves it, and its task, arguments and result are freed. Nothing waited for it before, and it
  leaked. Finished tasks are freed while the scope goes on.
- **Breaking:** outside a taskScope a spawn written as a statement is an error. Bind it
  (`let task: Task(T) = spawn ...`) or write it in a taskScope.
- A spawn in a `parallelLoop` body cannot lend a view through a taskScope outside the loop: an error of Rae's.
- Cases 1672 and 1673; docs/concurrency-model.md §3.

## 0.4.88, 2026-11-25: Arrays that own memory

- An `Array(T, cap: N)` whose elements own memory (a String, a struct, a List, a map, a generic struct, another Array) is
  copied and dropped with them wherever an Array can be: a let, a field, a List, a map, an optional, a parameter, a
  task. Most were errors of the C compiler, or of Rae's ("deep-copy is not implemented").
- `Array(List(Int), cap: 2)` makes one: the element type may have type arguments.
- A generic struct that owns memory (`Pair(List(String))`) is copied where a plain struct is: a `copy` or `own`
  parameter, a field, a List, a spawn.
- Case 1671.

## 0.4.87, 2026-11-25: optionals and generic functions

- An optional given to a generic function is its T, whole, wherever it comes from: a call's result, `own` of a local, a
  task's result. A call's was an error of the C compiler.
- The type of a generic call is known where it is given straight to another (`textOf(value: pairOf(value: 3))`,
  `textOf(value: map.values())`).
- A plain result of a generic call is wrapped where an optional is wanted (`let number: opt Int = back(value: 7)`).
- `Box(T) { held: value }` and `{ value, value }` copy an optional that is in a place; the box or list and the place
  freed the same memory.
- The text of an optional that a call hands over (`"{note()}"`, `log(task.get())`) frees what it holds, and works for a
  List, a map and a generic struct.
- `log(map.values())` frees the list.
- Cases 1668 and 1669.

## 0.4.86, 2026-11-25: a call whose result nobody keeps

- A call written as a statement (`words(count: 1)`, `list.pop()`, `map.values()`) drops its result at the end of the
  statement when that owns memory: a List, a map, a struct or an optional of those, a Task. It leaked. The same for the
  language's own calls (`enumMembers`, `fromJson`, `toBinary`, `fromBinary`, `tryGet`).
- Breaking: a function that returns a Task, called as a statement, waits for that task, as every dropped Task does.
- Breaking: `tasks.copyAt(index:)` as a statement is an error, as it is when it is kept: a Task has no copy.
- A call that returns an `opt String` can be given to an `own T` (`list.add(value: maybeText())` of a
  `List(opt String)`); it was an error of the C compiler.
- Cases 1666 and 1667.

## 0.4.85, 2026-11-25: the result of a task

- A result that owns memory (a String, a List, a struct of them) is freed with its task when nobody took it; it leaked.
- Breaking: `get` moves such a result out of its task, once. A second `get` is an error where a path reaches it, and
  stops the program with a message where the compiler cannot see it; the result was freed twice. `tryGet` after `get` is
  `none`. A number, or anything else that owns nothing, can be read again.
- `task.get()` as a statement frees what it took.
- `tryGet` of a task with an optional result, and a lent spawn of a function that returns one, work; they were errors of
  the C compiler.
- Cases 1663 and 1665, stress case 16.

## 0.4.84, 2026-11-25: spawning a generic function

- `spawn` and `spawn thread` of a generic function work, for every type and result. A String, number or optional result
  crashed in `get` or was garbage, and the call ran in place.
- `spawn value.method(...)` runs as a task like a plain call; it ran in place, and one of a generic method crashed.
- Breaking: a spawn inside a generic function is an error (its result could not be read), and so is a spawn of a method
  of the language itself (`spawn number.toString()`, a crash).
- A spawn that runs in place (a `view` of an enum) hands over a String or an optional whole.
- `List(T) { value }` in a generic function used for two struct types is the right List in each.
- `Kind.large` in a generic function used for that enum itself works again (broken in 0.4.83).
- Cases 1658 and 1659.

## 0.4.83, 2026-11-25: an enum is its own type inside another type

- A `Pair(Kind)`, `IntMap(Kind)` or `StringMap(opt Kind)` (Kind an enum) can be given to a generic function, as `view`,
  `copy` or `mod`, and comes back as what it was; `Pair(Kind)` and `Pair(Int)` can be in one program. The type checker
  had no type for an enum, only Int.
- A `List(Array(Int, cap: 2))`, a map or a generic struct of Arrays can be given to a generic function; it was an error
  at line 0. `copyAt` of an `Array(Kind, cap: N)` works.
- Functions are chosen by an enum argument: `nameOf(value: Kind)` beside `nameOf(value: Int)`.
- Breaking: a `List(Kind)` where a `List(Int)` is wanted is an error of Rae's; it was one of the C compiler. An enum is
  still read as an Int wherever an Int is wanted.
- Cases 1655, 1656 and 1657.

## 0.4.82, 2026-11-25: text and `is` of a map

- `log(map)`, `"{map}"` and `map.toString()` of a `StringMap(V)` or `IntMap(V)` write its pairs ordered by key,
  `{ "a": 1, "b": 2 }`; they were errors of the C compiler. A struct's text shows its map fields the same way; it said
  `<StringMap>`.
- `a is b` of two maps: the same keys with equal values, whatever order they were set in. It was an error of the C
  compiler.
- `is` and `equals` of two structs that hold a map compare the maps' pairs; they compared where the maps lie in memory,
  so a struct was never equal to its own copy.
- A `List`, map or generic struct of optionals (`List(opt Int)`) can be given to a `view T`; it was an error about a
  `List_void`.
- `is` of a `List(Any)`, and a struct with an `Any` field, are no longer errors of the C compiler.
- Case 1654.

## 0.4.81, 2026-11-25: maps of optionals

- `StringMap(opt V)` and `IntMap(opt V)` work for every V, tasks too. Most did not compile. A value that is `none` reads
  as a key that is not there (`get`, `viewGet`, `modGet`); `has` and `length` say the key is there.
- A struct local built by `{}` frees what it is given later; it leaked it.
- Breaking: `get` and `values` of a map that holds tasks are an error: they copied the task, and the program crashed.
  Use `viewGet` or `modGet`.
- A program's function without parameters (`values()`) no longer takes a method call of that name (`map.values()`).
- Cases 1651, 1652 and 1653.

## 0.4.80, 2026-11-25: which of several functions a call means

- A program's function named like one of the prelude (`add(list:, value:)`, `contains(list:, value:)`) is called when
  the argument names are its own, and where the names say nothing the program's wins over the lib's. The prelude's was
  called: an error of the C compiler, or without a word.
- A method call (`numbers.add(value: 3)`) is the function with `this`; a program's `add(list:, value:)` took it, and one
  that called `list.add(...)` called itself.
- Overloads of one module that differ only in their parameter names work (`pair(first:, second:)` and
  `pair(left:, right:)`), plain, generic and as methods. A plain pair did not compile, and of a generic one the first
  was always called.
- Breaking: an argument name of a generic call that no function has at that place is an error; it was read as another
  parameter's (`map.get(key: ...)` for `k`).
- Cases 1648, 1649 and 1650.

## 0.4.79, 2026-11-25: generic functions and fixed-width integers

- `mod T` of a generic function works when T is a fixed-width integer (`UInt8`, `Int32`, `UInt64` ...), and so does
  a `view T` given a `view`; they were errors of the C compiler.
- A binding that `if let x: view T` narrowed is given to a generic function as that T, not as the optional it came from.
- A `List(UInt8)` (or of another fixed-width integer) can be given to a `view T`; it was an error about a `List_void`.
- `Char` and `UInt32` in one program are two types to a generic function and a List: a Char was printed as its number,
  or the program did not compile.
- Cases 1646 and 1647.

## 0.4.78, 2026-11-25: `is` between optionals

- `a is b` and `a is not b` compare optionals: equal when both are `none`, or both are there and equal as
  `equals(a:, b:)` says; with a plain value on one side, when it is there and equal. Most were errors of the C
  compiler, and two `opt view` parameters were compared by their addresses.
- Breaking: `call() is 0`, where the call returns an `opt Int`, is false when it returned `none`; it was true.
- `contains` and `indexOf` work on a list of optionals; `sort` is an error there.
- `is` compares two generic structs (`Pair(Int)`). A `view T` or `mod T` of a generic function works when T is an
  optional.
- Breaking: a `match` on an optional is an error that names `if let` and `match let`.
- Cases 1645 and 1639.

## 0.4.77, 2026-11-25: generic parameters of an optional type

- `opt view T`, `opt mod T`, `opt own T` and `opt copy T` of a generic function, and a `List(opt T)` or another generic
  struct of `opt T`, work for every T; T is the payload. Most were errors of the C compiler.
- A call's result or a literal can be given to an `opt view` parameter of a struct or a fixed-width integer, and an
  `opt String` moved into an `opt own String`; those were errors of the C compiler.
- Breaking: a Task given to a generic `copy T` (or `copy List(T)`) is an error; it was joined and freed twice. A call
  that does not say what T is (`look(value: none)`) is an error that says how to name it.
- Cases 1642, 1643 and 1644, and 1634 (under ThreadSanitizer too).

## 0.4.76, 2026-11-25: the text of an optional reference

- `"{kind}"` and `log(kind)` of an `opt view Kind` that `if let` narrowed is the enum's name; it was its number. Of a
  List or a generic struct it was an error of the C compiler.
- One that is not narrowed (a parameter, a loop row, a call's answer) is `none` or that text, for every type; it
  crashed, was empty, or was an error of the C compiler.
- `let letter: opt Char = 'x'` compiles.
- Case 1641.

## 0.4.75, 2026-11-25: reading a list of optionals

- A `List(opt T)` can be read: `viewAt`, `modAt`, `copyAt`, `copyAtFallback`, `copyAtDefault`, `pop`, a loop over
  views, mods or copies, a struct's JSON, and generic functions. They crashed, gave a wrong value (a 7 was read as
  1) or were errors of the C compiler. A row that is `none` reads as a row that is not there (docs/collections.md).
- `contains`, `indexOf`, `sort` and `sortDesc` of such a list are errors.
- Breaking: a loop that copies tasks (`loop let task: Task(Int) in tasks`), and `copyAtDefault` or `copyAtFallback`
  of a list that holds tasks, are errors: the task was joined and freed twice. Loop over `view Task(Int)`.
- Cases 1637, 1638 (under ThreadSanitizer too) and 1639.

## 0.4.74, 2026-11-24: an optional Task

- An `opt Task(T)` works as a binding, an assignment, a return, an argument and in a list, from `spawn`, a call or
  `own`; only a struct's field did, the rest were errors of the C compiler.
- A plain value that goes into a list of optionals (`add`, `set`, `insert`, a literal) is wrapped.
- A place that holds a Task in a list literal (`{ task }`) is an error: write `own task`.
- Cases 1634 (under ThreadSanitizer too), 1635 and 1636.

## 0.4.73, 2026-11-24: `{ }` is the empty map, and a list literal only a List

- `var names: StringMap(Int) = {}` (an `IntMap`, a `ComponentTable`, any generic struct) is the empty one; it was an
  error of the C compiler.
- Breaking: a `{ }` literal of elements where no List is wanted, an empty one for a number, a String, a Bool, an enum
  or a Task, and an untyped one for an optional, are errors. What was in them was dropped (`let count: Int = { 3 }` was
  0, `let box: Box = { 3 }` a Box of its defaults, `let box: opt Box = {}` was `none`) or was an error of the C
  compiler. An optional's value says its type (`List(Int) { 1 }`), or names its fields.
- Cases 1632 and 1633.

## 0.4.72, 2026-11-24: a Task removed from a list is joined

- A `List(Task(T))` joins and frees a task it lets go of (`removeAt`, `remove`, `removeLast`, `swapRemove`, `set`,
  `truncate`, `clear`), as it did at the end of its scope: the thread was never joined and its memory leaked.
- `StringMap(Task(T))` and `IntMap(Task(T))` compile; a task they drop is joined.
- Case 1631, under ThreadSanitizer too.

## 0.4.71, 2026-11-24: the file browser picks and saves

- `mode` (`pickFile`, `pickFiles`, `pickFolder`, `save`) gives a file browser a footer with Cancel and Open, Choose or
  Save; `PickAnswered` says what came of it. `pickExtensions`: what fits, others are muted. `pickName`: the name a
  save begins with; a name that is taken asks first. In a dialog page: `"closeOnAction": false`
  (docs/file-browser-design.md section 18).
- A ListView row and a scene instance's override can set `Opacity`'s `value`.
- Cases 1629 (the thread, under ThreadSanitizer) and 1630.

## 0.4.70, 2026-11-24: the file browser's search

- `showSearch` gives a file browser a search field (Cmd+F): the folder it is at first, then what is below it, on a
  thread that is stopped when more is typed. What was found is a column of its own; "Show in Its Folder" (Cmd+R)
  opens an entry's folder (docs/file-browser-design.md section 18).
- Cases 1627 (the thread, under ThreadSanitizer) and 1628.

## 0.4.69, 2026-11-24: the file browser's sidebar

- `showSidebar` (with `sidebarWidth` and `pinned`) gives a file browser a sidebar: the user's folders, pinned and
  recent ones and the disks, as far as the browser may go to them. Where it may go anywhere a place becomes its
  root (`setBrowserRoot`), and back and forward bring back the root of then (docs/file-browser-design.md section
  18).
- A folder is kept in it by its menu; a row takes a drop; `FileBrowserState` has its `root`, `sidebarWidth`,
  `pinned` and `recent`. A program's own folders: `setKnownFolders`.
- Cases 1625 and 1626 (the latter under ThreadSanitizer).

## 0.4.68, 2026-11-24: values in literals are checked, and `when` beside a function's name

- Breaking: the value of a struct literal's field, and an element of a list literal, is checked against its type
  as a binding is: `{ layer: "page" }` for an Int is an error, and so are an Int for a Float, a Float for a
  Float64 and an optional that was not unwrapped. Only the C compiler refused some, and the numbers were
  converted silently.
- A program's function named like a value of Target (`func os(...)`) no longer breaks `when`. An error in a
  const that a `when` reads is reported in the const's file.
- 106_mobile_ui reads the time of a played track as a Float64; as a Float it was off by up to a minute.
- Cases 1622 to 1624.

## 0.4.67, 2026-11-24: `own` for a parameter that borrows

- Breaking: `own x` for a `view` or `mod` parameter is an error ("remove 'own'"), as it already was for a `copy`
  one, also in the calls of generic functions. Nothing moves there: x was counted as moved and never freed.
- Cases 1620 and 1621.

## 0.4.66, 2026-11-24: a match expression owns its value

- `let text: String = match kind { case 1 => "one {kind}" default => other }` owns its String, and a list or a
  struct the same, in every position: an arm that is a place is copied, `own x` and a fresh value are taken.
  Before, the arm's value leaked, or was shared with its place.
- The arms of a match expression are checked by the compiler; an unknown name in one reached the C compiler. An
  Int or a String needs a `default`, and an enum without one names every case. A `none` arm makes the value
  optional. The subject is evaluated once.
- In a generic function `let held: T = call()` and `let held: T = place` are right for a `T` that owns heap: a
  String was freed under the binding, and a place was shared and freed twice.
- Cases 1617 to 1619; 1617 and 1619 are in the AddressSanitizer gate.

## 0.4.65, 2026-11-24: `own x` moves wherever it stands

- Breaking: after `own x` of a local that owns heap (or a Task) a use of x is an error wherever the `own`
  stands: a binding, an assignment, a field, a list element, a `match` arm, a condition. Only an argument of an
  `own` parameter was checked; the others were accepted and freed the value twice. Two moves in one statement
  are an error as well. The same in generic functions, for the concrete type.
- A name bound in a block, a loop or an `if let` ends with it: moving it says nothing about an outer value of
  that name.
- A list handed to a generic `own T` parameter (`lists.add(value: own names)`) counts as moved.
- A value moved or dropped before `break` or `continue` is usable in the rest of the pass; it is gone after the
  loop, or at its next pass.
- `own text` of a `mod text: String` compiles.
- Cases 1612 to 1616; 1613 and 1615 are in the AddressSanitizer gate.

## 0.4.64, 2026-11-24: moves are checked in generic functions

- Breaking: a use of a value after it was moved into an `own` parameter is an error in a generic function too,
  judged by the concrete type (an Int has nothing to move). It was accepted, and the program freed the value
  twice.
- In a generic function `loop let value: T in values` and `if let value: T = values.copyAt(...)` copy the
  element when `T` owns heap; they shared it with the list, and both freed it. The `view T` forms compile for a
  String.
- Cases 1610 and 1611; 1611 is in the AddressSanitizer gate.

## 0.4.63, 2026-11-24: a destructor run by hand runs once

- Breaking: an explicit drop of a value the function does not own is an error: a field
  (`owner.handle.drop()`), a list element, a `mod` parameter or alias, a produced value. The owner drops it
  again, so its destructor ran twice. Assign a new value to release the old one early.
- `drop(this: handle)` and `Module.drop(this: handle)` consume an owned local as `handle.drop()` does, and so
  does a drop of a local or `own` parameter of type `T` in a generic function, for the concrete type. A use
  after a drop in a generic function is an error too.
- A binding of `if let`, `if var`, a collection loop or a list literal that is moved or dropped on one path
  only is freed on the others.
- Cases 1607 to 1609; 1608 is in the AddressSanitizer gate (docs/constructors-and-destructors.md section 4.3).

## 0.4.62, 2026-11-24: an explicit drop releases the fields

- `handle.drop()` on a local or an `own` parameter runs the destructor and then releases the fields, at that
  line. Before, scope exit skipped the whole value: its Strings and lists leaked, and the destructors of its
  fields never ran.
- Case 1606, also in the AddressSanitizer gate.

## 0.4.61, 2026-11-24: a parameter moved on one path is freed on the others

- An `own` or `copy` parameter that is moved, or dropped explicitly, on some paths of a function only is freed
  on the others. The move was recorded for the whole function, and the paths that did not move it leaked.
- The same for a local whose `own` String goes to an `own` parameter on one path (`ret take(text: own text)`
  inside an `if`), and for a value stored with `rae_ext_rae_buf_set` on one path.
- An `own` parameter of a generic struct (`own Box(String)`) is freed; it never was.
- The AddressSanitizer gate runs programs with threads. Case 1605, also in that gate.

## 0.4.60, 2026-11-24: an owned local moved into an optional, and lists in generic types

- `let maybe: opt Note = own note` compiles: it emitted C that the C compiler refused. An `own` String local
  moved into an `opt String` (a binding, an assignment, a field, a result) is moved; it was copied, and the
  local was never freed.
- A generic type's `List(T)` field with a generic `T` (`EventQueue(List(String))`, a `List(List(String))`
  inside) compiles: its type was registered under the name `List_String`, and the text of that type was
  emitted as Strings.
- Cases 1603 and 1604, both also in the AddressSanitizer gate.

## 0.4.59, 2026-11-24: what is taken from a slot is a copy

- A call that answers a slot someone else owns (`eventAt`, `queueAt`, a function over the raw slot read)
  gives a copy to whatever keeps its value: a binding, an `own` parameter, a field, a list element. Before,
  they shared the slot's heap, and a program that kept it, or changed a `var` of it, freed it twice and
  aborted. Reading a field of the call copies nothing.
- In unsafe code a binding of the raw slot read (`rae_ext_rae_buf_get`) handed to an `own` parameter is
  copied too; `own value` moves it out.
- `List.pop` says `ret own`: it moves its element out, so what is popped is not copied.
- Case 1602, stress 15.

## 0.4.58, 2026-11-24: drags, and files dropped from the OS

- `ui/DragSystem`: `DragSource` and `DropTarget` on any nodes, one drag in a world (`world.drag`), its events
  in `world.dragEvents`, copy or move, a label at the pointer, scrolling at the edges, canceled by Escape, a
  dialog or a menu (docs/ui-scene-format.md section 56). What the OS drags onto the window comes the same
  way, by `Gpu2d.readOsDrop`.
- In the file browser rows are dragged onto folders, columns, the trail and other browsers, a folder opens
  under a held drag, and files are dropped from the OS: call `dragSystem` (docs/file-browser-design.md
  section 18). One volume moves, across volumes and with Alt it copies. `filesDropped` tells of each.
  `fileBrowserUpdate` takes `input` as `mod`.
- A mouse press on a `DragSource` does not pan the list it is in; the wheel and the scrollbar do.
- `ui/EscapeHold`: a menu, a drag, a dialog and an edited name hold Escape together, so "Escape quits" comes
  back whatever order they end in.
- Cases 1600, 1601, check `osDrop`.

## 0.4.57, 2026-11-24: the file browser's operations

- A file browser makes folders, renames in place (the name selected without its extension), duplicates,
  copies, pastes, moves and trashes, by its keys and its context menu, with undo and redo
  (docs/file-browser-design.md section 11 and 18). A taken name asks by a dialog; a disk without a trash
  asks before it deletes; progress and failures are rows at the bottom, with a stop. What it changed shows
  at once, an open folder it renamed stays open.
- `BrowserOptions.allowOperations: false` turns all of it off. It is on by default, so **a browser of
  0.4.55 or 0.4.56 now changes the disk unless it says so.**
- `FileBrowserSystems.menuItems` are an app's own menu items. Events: `operationAsked`, `operationDone`,
  `operationRequested` (a source of the app's own), `browserMenuChosen`.
- `OperationRules.placeIn`: nothing is put outside a folder, though sources may be elsewhere.
- `fileBrowserUpdate` takes `input` (the UiInput) instead of `nowSeconds`; call `menuSystem` too.
- The Return that ends a text field or chooses a menu item is not also the list's (`keysTaken`,
  ui/KeyFocusSystem). Escape in a path field no longer clears the selection too.
- Cases 1598, 1599, check `uiFileOperations`.

## 0.4.56, 2026-11-24: file browsers in scenes, and folders without notifications

- `"FileBrowser": { "root": "~/Projects", ... }` on a scene's node opens a file browser there, with its
  options (docs/file-browser-design.md section 4.1). An app that reports unknown components before its
  first `fileBrowserUpdate` calls `applyFileBrowserComponents` before that.
- Folders that cannot be watched (more than 32 shown, or no notifications) are looked at on a thread every
  2 s while the window has the focus, and when it gets it.
- A double click on a column's divider measures the names.
- `BrowserOptions.selection` (none, single, multiple) is instead of `multiple`, and `rowHeight` is new.
  `fileBrowserUpdate` takes `windowFocused` (`Gpu2d.windowFocused()`, new), `fileBrowserRows` takes `res`.
- Cases 1596, 1597.

## 0.4.55, 2026-11-24: the column file browser

- `lib/ui/fileBrowser` (docs/file-browser-design.md): a file browser in columns that looks and changes
  nothing on disk yet. `openFileBrowser` puts one in a node, any number in a world: folders read on
  threads, live update, the keys, several selected, a bar with back, forward, the trail and a path
  field, a preview column and a large preview, columns sized by dividers, a root it stays in (also
  through symlinks), order, filter, hidden files, the tint of files opened often, entries an app
  supplies, and the state an app saves. The app reads events: `folderOpened`, `fileActivated`,
  `selectionChanged`, `entriesRequested`.
- `Text.cut: "middle"`: a text wider than its node is cut in its middle, so a name keeps its extension
  (docs/ui-scene-format.md section 55).
- A clickable node takes no click where an ancestor with `Overflow: Clip` cuts it off. Before, a row
  scrolled out of sight under another panel still took it. A node on a layer of its own is cut by none.
- A list given `ListRowNames` after its first frame could keep no rows to select. A selection moved by
  the keys says so (`ListEvent.byKey`).
- Cases 1592, 1593, 1594, 1595, check `uiFileBrowser`.

## 0.4.54, 2026-11-24: thumbnails

- `lib/Thumbnails` and `ui/ThumbnailSystem`: small pictures of files, made on threads, with a memory
  budget, a disk cache, and pictures a program makes itself (docs/ui-scene-format.md section 54).
- `Gpu2d.releaseImageKey` and `Gpu2d.registerImageBytes`: an image of the canvas can be let go of. The
  canvas finds an image by its key with a hash, not by looking through all of them.
- A JPEG with something appended (a motion photo) is read; one cut short before its picture ends is
  refused also when its EXIF thumbnail is whole.
- Spot and point lights in the deferred frame (`lib/LocalLights`, since `cfa9af3b0`).
- `lib/Gpu2dCanvas` is split (Boxes, Shutdown). Cases 1590, 1591, check `uiThumbnails`.

## 0.4.53, 2026-11-24: dividers and scrollbars

- `Divider` and `ui/DividerSystem`: a line dragged to size a pane, with limits, the resize cursor, the
  keys, a double click, and its size a field to save (docs/ui-scene-format.md section 52).
- `ScrollBar` and `ui/ScrollBarSystem`: a scrollbar for any `ScrollRoot`, both axes, shown while it
  scrolls, over its list, or always (section 53). `setScrollPosition`. Cases 1588, 1589, check `uiPanes`.

## 0.4.52, 2026-11-24: a list's rows in view only, and several scroll roots

- `ui/ListWindow`: a virtual `ListView` given only the rows in view, so 100,000 rows cost what 20 do
  (docs/ui-scene-format.md section 50). `visibleItemCount` 0: as many as the list's height holds.
- `updateScrollRoots`: every shown scroll root, a press dragging the nearest one of its axis (section
  51). The sideways scroll has its own target, `UiInput.wheelXTarget`: a program that read
  `input.wheelTarget` for `wheelX` reads `uiWheelXFor`. The vertical wheel no longer moves a sideways
  `ScrollRoot`; Shift with the wheel does. A trackpad's gesture keeps its axis.
- `ScrollMemory` keeps one root per page (two roots on one page overwrote each other's position).
  Cases 1585, 1586.

## 0.4.50, 2026-11-24: baked clouds

- The volumetric clouds can be baked into a map of the sky, baked again once a minute and shown for
  the price of the 2D layer: `lib/CloudBake`, `setCloudBake`, `CloudOptions.baked`, `bakedOnAuto` and
  `bakeSeconds`, the panel's Baked button, `RAE_CLOUD_TIER=baked` (docs/cloud-rendering-research.md
  section 8.6). Cases 1584 and 1335.
- `uploadSceneLight` takes the baked clouds as the frame shows them (`CloudBakeShown {}`: none).

## 0.4.49, 2026-11-24: key focus and list selection

- `TakesKeys` and `ui/KeyFocusSystem`: which node has the keys; a text field and a menu have them
  meanwhile (docs/ui-scene-format.md section 48).
- `ListSelection`, `SelectionStyle` and `ui/ListSelectionSystem`: selecting rows of any `ListView` by
  their key, with clicks, toggles, ranges, the keys and typing, kept through a sort, a filter and
  rows that go away (section 49). Events `selectionChanged`, `rowActivated`, `left`, `right`.
- `requestScrollToRow` has the place `nearest` and works on a flow list. Case 1583.

## 0.4.48, 2026-11-24: a caret and a selection in text fields

- A `TextField` has a caret moved by keys, words, a press and a drag, a selection that typing, paste,
  copy, cut and the deleting keys act on, undo and redo, and scrolls to its caret when its text is
  wider (docs/ui-scene-format.md section 11). Copy and cut with nothing selected still take it all.
  The pointer needs `textFieldPointerSystem` (`ui/TextFieldPointerSystem`) called before
  `textFieldSystem`. `setTextFieldSelection`, `textFieldSelection`.
- `text/Graphemes` (whole characters: marks, emoji sequences, flags, Korean) and `text/TextEdit`.
- `Sdl3.isKeyTyped`: pressed or repeated by the system; a held Backspace deletes on.
- `withoutLastCharacter` of `ui/textFieldSystem` is gone: use `previousGrapheme`. Cases 1581, 1582,
  check `uiTextField`.

## 0.4.47, 2026-11-24: `mod` is no operator, and a mode starts no statement

- `x mod y` on one line is an error that says the remainder is `%`. It was read as `x` and a
  statement `mod y` that did nothing, so the result was silently wrong.
- A statement that starts with `mod`, `view` or `own` is an error. The formatter leaves such a file
  as it is, with the error. Cases 1579 and 1580.

## 0.4.46, 2026-11-24: pointer buttons, double clicks and menus

- `Gpu2d.buttonDown/Pressed/Released/Clicks(button:)` for the primary, middle and secondary button;
  `UiPointerState` has `clicks`, `middle` and `secondary`; `UiAction.clicks`.
- An `OnClick`'s `actionIdDouble` and `actionIdTriple` are sent now (nothing sent them before), by the
  system's double-click interval; the first click's `actionId` is sent at once. `maxDelayMs` is not
  read. `OnSecondaryClick`: the right button, Control-click on macOS, a finger held still for 0.5 s.
  In `ui/InputSystem` a Control-click on macOS is no longer a primary press.
- `ui/LayerCapture` and `ui/WorldInput` follow the middle and the secondary button as pointers of
  their own (`pointerIdMiddle`, `pointerIdSecondary`).
- `ui/MenuSystem`: menus of any program (docs/ui-scene-format.md section 47). Cases 1577 and 1578,
  check `uiMenu`.
- `Gpu2d.setEscapeQuits(on: false)`: Escape does not close the window. A held Escape's repeats never
  do.

## 0.4.45, 2026-11-24: operations on files

- `lib/Files`: new folder, rename, duplicate, copy, move (also across disks), trash and delete, as an
  operation that is stepped, with a result per item, conflicts asked (skip, keep both, replace),
  cancel, undo and redo (docs/file-browser-design.md §11). Nothing is overwritten without an answer,
  a replaced thing is in the trash first, nothing has its real name before it is whole, links are
  never followed. The trash is macOS's, or the freedesktop one on Linux. Cases 1575 and 1576.

## 0.4.44, 2026-11-23: what a folder holds

- `lib/Files` is a module folder (no import changes) and says what a folder holds: `FileEntry` (kind,
  a symlink's target's kind, hidden, size, modified time), `readFolder` (names and kinds, with the
  reason a folder could not be read), `readEntryDetails`, `listFolder` with an `EntryOrder` and an
  `EntryFilter`, `pathStatus`, `mountedVolumes` (docs/file-browser-design.md §3).
- `text/NameOrder`: names ordered as people read them (numbers, case and accents aside, composed or
  not). `collections/MergeSort`: a stable O(n log n) sort by one or more keys.
- `Filesystem.moviesDir`, `musicDir`, `downloadsDir`. Cases 1571 to 1574.

## 0.4.43, 2026-11-23: an iOS app held on its side only

- `RAE_IOS_ORIENTATIONS=landscape` (tools/ios/gen-ios.sh) generates an app that opens and stays in
  landscape, either side up, on a phone and an iPad, as `RAE_ANDROID_ORIENTATION=landscape` does on
  Android. `any` (the default) and `portrait` are unchanged.

## 0.4.42, 2026-11-23: a TransformFx key a scene leaves out keeps its default

- A `TransformFx` read from a scene starts from the type's defaults, now the same as
  `defaultTransformFx()`: scale 1, rotation 0, alpha 1, visible, and `pivot` at the node's middle.
  They were 0 and false, so a scene written as Pixi writes it (an `anchor`, no `pivot`) scaled its
  node about the top-left corner: a card at scaleX 0.5 kept its left edge. A scene that wrote only
  some keys drew nothing. `pivot` is the point the scale and the turn keep (Pixi's anchor);
  `TransformFx.anchor` is not read by the transform. Case 1570.

## 0.4.41, 2026-11-23: a Sprite's hue rotation and brightness

- `Sprite.hueRotate` (degrees) and `Sprite.brightness` (1 unchanged), scene keys of the same
  names: the art's color is turned about the gray axis and scaled before the tint, as Pixi's
  ColorMatrixFilter hue and brightness do, so one blue piece of art draws red (120) or green
  (-65); a tint only multiplies and cannot. In the image shader (`gpu2d_image.wgsl` imageColor,
  the image uniform's two spare floats); `canvasSetImageColor` / `canvasClearImageColor` for
  images drawn directly, `imageColorOf` the same color in Rae. Case 1569, check spriteHueRotate.

## 0.4.40, 2026-11-23: an audio render budget holds under a busy test run

- `perfAudioBudget` (perf/PerfBudget) judges the slowest block once the slowest tenth of the
  blocks (at least one) is set aside, where it set aside the single slowest. Under the full
  suite's parallel load a few blocks are paused by the operating system, and 1456 failed its
  budget in two runs in a row while its sound held. A scene that got slower still fails: most of
  its blocks are slower (case 1480 checks both).

## 0.4.39, 2026-11-23: a turned or flipped clipping node paints its children

- A node that clips its children (`Overflow` clip, a card) and is turned by its `TransformFx`
  clips them to the window-space box round its turned box (`turnedWorldRectOf`), with rounded
  corners while the turn keeps it upright or upside down. The clip was its unturned box placed at
  its turned origin, which past a quarter turn no longer meets the card, so nothing of its
  content was drawn.
- A node flipped by a negative scale paints its children: the "scaled down to a speck" check
  took scale -1 for tiny. Every box is queued with a positive size (a negative width or height is
  the same box from its other corner, its corner radii swapped). Case 1568.

## 0.4.38, 2026-11-23: nine-slice borders shrink to fit

- A nine-slice (`canvasDrawImageKeyNineSlice`, a Sprite's `nineSlice`) in a box smaller than two
  of its borders scales all four together, s = min(1, w / (left + right), h / (top + bottom)),
  as Pixi's NineSliceSprite and CSS border-image do (`nineSliceBorders`). Each border used to be
  clamped to half the box alone, so a ribbon with 256-px caps drawn 52 high got caps of half its
  width and no middle. In a box that fits the borders nothing changes. Case 1567.

## 0.4.37, 2026-11-23: a loop over a temporary's list reads all of it

- `loop let point: view Point in outlineOf(count: 5).points` reads every element: the struct a
  call in a loop's header returns now lives for the whole loop, as a `let` would keep it. It was
  dropped at the end of the first iteration (and by a `continue`), and the loop read the first
  element and then freed memory. It is dropped once after the loop, or by a `break` or `ret`.
  Case 1566.

## 0.4.36, 2026-11-23: a hidden child no longer stretches a scroll

- `ScrollRoot`'s content extent (`scrollContentExtent`) counts only the children the layout
  places: a child switched off (`Active false`) keeps its last box, and the scroll went on as far
  as before, over empty space (a page whose sections a filter tab hides). Case 1565.

## 0.4.35, 2026-11-23: a List of List can be set

- `set`, `remove`/`removeAt`, `swapRemove` and the like on a `List(List(T))` (or a List of
  `StringMap`/`IntMap`) compile: the element they replace or take out is dropped by its
  container's own `drop`, where the C called a struct drop helper no List has and failed with
  "call to undeclared function 'rae_drop_struct_rae_List_...'". Case 1564.

## 0.4.34, 2026-11-23: UiShell runs fitSystem

- `app3d/UiShell`'s `runUiSystems` and `runScheduledUiSystems` run `fitSystem` between the layout
  and the animation step (example 106's order; ui/Pipeline's `uiSystemFit`). Without it, in every
  app on UiShell and in the 121 viewer, a `ScaleToFit` stage, `Aspect` and Overflow
  `scaleToFitY` did nothing: a 1080x2280 stage drew unscaled. Case 1563.

## 0.4.33, 2026-11-23: a layout check hides a node under an inactive parent

- `app3d/LayoutCheck`'s `layoutBoxOfEntity` (and `layoutBoxOf`) report a node hidden when any of
  its ancestors is inactive. Such a subtree is not laid out or transformed, so its nodes kept the
  boxes of an earlier pass and came back shown at a wrong place, also when read right after the
  parent's `Active` changed, before the next transform pass. Case 1562.

## 0.4.32, 2026-11-23: a scene value the decoder drops says so

- A number field of a scene written as `true` / `false`, a list or an object is a
  `wrongValueKind` scene diagnostic naming the key and the value used, where it was silently 0
  (`SafeArea`'s `"apply": {"t": true}`, the older format's spelling, applied no safe inset). A
  `null` stays the default with no diagnostic.
- `Constraints` clamps by a bound when the scene writes it: `"maxW": 430` alone sets
  `hasMaxW`. A written `has*` key still decides (`"hasMaxW": false` keeps the bound off).
  Case 1561.

## 0.4.31, 2026-11-23: tabs

- `Tab` and `TabPage` (`ui/tabSystem`, docs/ui-scene-format.md section 45): a group of tabs shows
  one page at a time. A tap on a tab selects it, the group's page of its id is active and the others
  are not, and the tab's fill takes its `selectedFill` slot; a group opens on its first tab.
  `tabSystem(world:, actions:)` each frame after input; `selectTab` and `selectedTab` for the app.
  Case 1560. Asked by the media editor's side panel.

## 0.4.30, 2026-11-23: a window goes fullscreen and back

- `Gpu2d.setWindowFullscreen(on:)` and `Gpu2d.isWindowFullscreen()`: SDL3's borderless desktop
  fullscreen, on macOS the window's own fullscreen Space (for a video editor's or player's F key).
  The flag changes at once; the new size comes with the usual `windowResized()` once the OS has
  moved the window (about 0.8 s on macOS), and leaving gives back the size and place the window
  had. A headless window only keeps the flag (case 1559).

## 0.4.29, 2026-11-20: WASM builds get a real stack

- `compiler/tools/wasm_build.sh` links an 8 MB stack (`RAE_WASM_STACK_BYTES`), for wasip1 and the
  threads target; a WASM module from `rae build` gets 1 MB; lib/wasm's `wasmDefaultLimits` gives an
  instance 1 MB of WAMR stack (was 64 KB). wasi-sdk's 64 KB stopped programs whose calls went a
  little deeper with "memory access out of bounds" (docs/wasm-modules.md, "The stack").
- `compiler/tools/wasm-stack-check.sh`: a pre-suite check that a recursion of about 400 KB of stack
  runs under Node.

## 0.4.28, 2026-11-20: `+=` and `-=`, and a loop that steps by more than one

- `x += e` and `x -= e` are statements (`x = x + e`, `x = x - e`) on a name or a field, numbers and
  Strings alike; a `let` cannot take them (docs/SYNTAX_RULES.md §4).
- A counted loop's step is `++i`, `--i`, `i += n` or `i -= n` on the loop's own number variable:
  `loop var degrees: Int = 0, degrees <= 90, degrees += 5 { }`. Anything else as the step is now an
  error (a call there used to compile and do nothing, so the loop never ended).

## 0.4.27, 2026-11-20: the walkers' keys are the world's

- The walkers' keys (WASD, arrows, Shift, jump, R, V, Page Up / Page Down) read through
  `ui/WorldInput` `worldKeyDown` / `worldKeyPressed`: they stop while a text field has focus or a
  modal shows, and no longer while the pointer only hovers the UI. `inputUpdate`, `jumpPressed`,
  `walkerResetKeyPressed` and `walkerSpawnHereKeyPressed` take the captures (breaking for a
  program that called them).
- `compiler/tools/world-input-gate.sh`: a pre-suite gate against device mouse and key reads in
  lib/app3d and packages outside its allowlist.

## 0.4.26, 2026-11-20: the world's input after the UI's

- `ui/LayerCapture`: `worldPointerStep`, `worldPointer(captures, id)` (down, pressed, released,
  place, canceled) and `worldKeys(captures)`: what the world layer gets after the layers above
  took theirs. A press on a button, or under a modal, never reaches the world, even dragged onto
  it; a modal opening over a world press ends it.
- `ui/WorldInput`: `feedWorldInput` (the device into the captures, after the layer walk),
  `worldKeyDown`, `worldKeyPressed`. The walkers feed it in `hudCapturesStep`.
- `CameraRig.updateCameraRigFor` with a `CameraRigInput` (the pointer and the keys apart;
  `updateCameraRig` stays): the walker camera's keys work while a UI button is held and stop while
  a text field has focus (app3d/HudOverlays `cameraRigInputFrom`).

## 0.4.25, 2026-11-19: reading the frame at a layer's end

- `gpu/FrameRegionReader` `frameRegionCopyNow`: copy a rectangle of the frame in the middle of
  it (the 2D flushed so far, the canvas's pass ended and started again), with the frame's own
  submission: the picture holds only what was painted before that point.
- qr 1.3.0: a `QrScanner` with `afterLayer` (`"world"`) reads at that layer's end through the
  plan (`qrScanBeforeStep`), so a code on the HUD is not read and a dialog over the middle does
  not hide the world's codes; `qrScanNow` for a program with no plan (docs/qr.md).

## 0.4.24, 2026-11-19: entities owned by peers, handed over at run time

- `net/Ownership`: an owner per shared entity that changes while the game runs. The host asks the
  owner, the owner sends its state to the new owner in one message and keeps simulating until
  the new owner takes it, and the host switches at once: every tick of an entity is one peer's,
  and its state goes on without a jump. A leaving peer's or host's entities go to the host
  (`ownershipPeerLeft`, `ownershipBecomeHost`); `ownerByNearest` is the usual rule; messages go
  as bytes over a walker session's game messages (docs/walker-net.md).

## 0.4.23, 2026-11-19: simulation levels round relevance centers

- `simulation/SimLevelSystem`: a subject (an entity id with a `SimRelevance` component) is near
  or far by its distance to a list of centers, with an enter and a larger leave distance, and
  `CameNear` / `WentFar` events the app answers (build the full entity, or keep only its record).
- `simulation/StandingSpot`: a free place to stand near a point, on the app's ground, clear of its
  colliders, within a radius, and out of a camera's view when one is free; the app answers each
  candidate. docs/simulation-levels.md (with TileStreaming's centers).

## 0.4.22, 2026-11-19: makeBox shows pictures upright

- `Mesh3d.makeBox`: a picture on any face now reads upright and the right way round: u runs to
  the right as seen from outside the face and v is 0 at its top (where the shader reads a
  picture's first row). Before, the side faces showed a picture upside down (-X and -Y mirrored,
  +X and +Y turned half round), and so did the top. A program that drew a picture made to look
  right on the old faces sees it flipped now; QR codes on cubes (example 147, the walker's QR
  cubes) now read like the code itself.

## 0.4.21, 2026-11-19: a rounded box mesh

- `mesh/RoundedBox`: a box with its vertical edges rounded (`radius`, `segments`) and a flat,
  sharp top and bottom, standing on z = 0: `makeRoundedBox` (one mesh) and
  `makeRoundedBoxParts` (the body and the four sides as meshes of their own, so a side can have
  its own material). Each side is a 0..1 UV square that shows a picture upright. Example 147 has
  a machine with its QR code on two sides.

## 0.4.20, 2026-11-19: UI layers, released

A patch release in the 0.4 line that closes the UI layers work (docs/ui-layers-design.md):
everything 2D in a window is painted and hit in one order, the window's layer stack. It sums up
0.4.15 to 0.4.19 and the layer steps since 0.4.14. `./rae toolchain pin 0.4.20` moves a project;
a program on the removed names below moves first.

- **Input through the plan and the claims.** `ui/LayerCapture`: a press is captured in layer order
  until it is let go; a modal layer or draw that opens over it cancels it (`PointerCanceled`); a
  press outside a `dismissOnOutsideTap` layer is reported (`LayerTappedOutside`); the camera, the
  touch stick, the scroll root and a game's gestures ask `uiClaimsPointer` / `uiClaimsTouch` /
  `uiClaimsKeys` first. `uiHitTest` and the walkers' input follow the same order; a shown dialog
  holds the presses under it.
- **Order inside a layer.** `LayerTag { id, z }`, `ZIndex` among siblings (`ui/ZOrder`), raised
  nodes that keep their parent's place but take no ancestor opacity, `reparentKeepingPlace`,
  `LayerScope` keeping a subtree's layers to itself, a scene's own layers, and a node's z set at a
  motion's keys (`ui/ZKeys`).
- **Effects and page transitions.** Safe rectangles, draw areas as clips, world anchors sorted far
  to near, the backdrop blur per layer, isolated layers composited once at their opacity, and page
  transitions painting both worlds by one plan.
- **The moved programs.** The "..." menu on the dialog layer, the editor panel and the walkers'
  overlays by a plan, 106 and 121 on the stack, the pong and tetris boards as program draws under
  the scene UI.
- **LayerTag is the one link from a node to its layer** (0.4.17, breaking). Removed: `LayerRoot`,
  `LayerRef`, `collectPaintableRoots`, `createStandardLayers`, `createLayerEntity`,
  `findLayerEntity`, `entityLayerOrder`, `raiseTaggedNodes`, `layerDialogOrder`,
  `gpu2dLayerRange` and `ui/LayerLegacy`; "content" and "back-button" are now "hud" and "dock".
- **Seeing the layers.** The debug overlay's Layers page (`ui/DebugLayers`), `layerReportRows`, and
  121's Layers panel with inspector edits of LayerTag, ZIndex and CustomPaint (0.4.18).
- **Measured** on an iPhone 15 Pro against the commit before the layers: the same frame times, CPU
  time and draw calls (0.4.19, `RAE_GPU2D_DRAWS=1`).
- Packages: qr 1.2.0 (a QrCode node painted in its place in the order, needs Rae 0.4.13).

## 0.4.19, 2026-11-19: the UI layers measured on a phone

- `RAE_GPU2D_DRAWS=1`: the 2D canvas logs its draw calls a frame (docs/profiling.md).
- The UI layers measured on an iPhone 15 Pro against the commit before them: the same frame times,
  CPU time and draw calls for 106 and a walker (docs/ui-layers-design.md §11).

## 0.4.18, 2026-11-18: the layers in the debug overlay and the UI editor

- The debug overlay's dialog has a Layers row: the window's layers in paint order with what is
  in each (`ui/DebugLayers` `feedDebugLayers`, `RAE_DEBUG_LAYERS=1`). The walkers feed it.
- `ui/LayerReport` `layerReportRows`: the report as rows, each with its layer, node or draw.
- `componentNamesFor` lists `LayerTag`.
- Example 121: a Layers panel (L) for the edited document, and inspector edits of `LayerTag`,
  `ZIndex` and `CustomPaint`.

## 0.4.17, 2026-11-18: LayerTag is the one link from a node to its layer

A patch release in the 0.4 line, breaking. `./rae toolchain pin 0.4.17` moves a project.

- A node names its layer only by `LayerTag { id, z }` (a .raescene's `"LayerTag": { "id":
  "dialog" }`, or `setLayerById` / `raiseNodeToLayer` in code, which set the tag and keep its z).
  The name is looked up in the window's `LayerStack`; a root without a tag is in hud, and a name
  the stack has not is painted in hud. A node inside a scene whose tag names a layer is raised
  (`isRaisedNode`), unless it is below a `LayerScope`.
- Removed (breaking): the layer entities `LayerRoot` and `LayerRef` (`UiWorld.layerRoots`,
  `layerRefs`), `createStandardLayers`, `createLayerEntity`, `findLayerEntity`,
  `entityLayerOrder`, `collectPaintableRoots`, `raiseTaggedNodes`, `layerDialogOrder`,
  `gpu2dLayerRange`, and `ui/LayerLegacy` (`adoptWorldLayers`, `stackOrderOfLegacy`).
  `raiseNodeToLayer` takes no `order`. A program that made its own layers either tags its roots
  with the standard names (121: the document in hud, its guides in hudOver, the chrome in dock) or
  adds its layers to the stack it keeps (`addLayer`). The old names "content" and "back-button"
  are no longer read as hud and dock: write "hud" and "dock".
- `uiHitTest` walks the roots in the order of the standard stack's plan (`rootsInPaintOrder`).
  A layer contribution notices a LayerTag that changed its layer or z on its next refresh.

## 0.4.16, 2026-11-18: a screen tint

- `setScreenTint(cache: renderer.passes.transparent, r, g, b, strength)`: a color over the whole
  lit frame after the transparents (one full-screen triangle; nothing drawn at strength 0).

## 0.4.15, 2026-11-18: the transparent pass takes several meshes a frame

- `lib/TransparentForward` draws each run of one mesh in the order queued (`transparentRuns`);
  style 4 is a shimmering surface (`addTransparentShimmerInstance`, `TransparentShimmer`); the blend
  is premultiplied, so a style can be additive. `Mesh3d.makeOpenCylinder`. Styles 2 and 3 (the
  explosions' puff and glow) now run as designed.

## 0.4.14, 2026-11-18: the 3D shell's overlays by the layer plan; HudOverlay removed

A patch release in the 0.4 line. `./rae toolchain pin 0.4.14` moves a project.

- `app3d/HudOverlays`: the shell draws everything 2D by the window's layer stack:
  `HudLayerPaint` (`createHudLayerPaint`, `drawHudLayers`, `buildHudLayerPlan`) puts the world's
  labels in the world layer (game mode), the scene UI's roots in their layers, the log strip in
  the log layer (editor mode) and the debug readout in the debug layer. An app's own drawing is a
  `LayerDraw` it adds. The walkers keep it on their `WalkerRender`.
- Removed (breaking): `ui/HudOverlay` (`HudOverlay`, `OverlayDraw`, `OverlayShows`,
  `overlaysInOrder`, `UiWorld.hudOverlays`) and `addStandardHudOverlays`, `drawRaeOverlay`,
  `drawOverlays`. A program on them moves to a `LayerDraw` in its layer.
- `setLayerShows` paints a layer in one mode only.

## 0.4.13, 2026-11-18: UI layers, the first steps

A patch release in the 0.4 line. `./rae toolchain pin 0.4.13` moves a project. The first steps of
docs/ui-layers-design.md (one paint and input order for everything 2D); the rest is queued.

- `ui/UiLayers`: one LayerStack per window (the standard layers world, hud, hudOver, dock, popover,
  toast, dialog, cover, notification, log, debug; a program's own in a gap), several UI worlds
  joining it, each world's contribution, and the paint plan (`buildLayerPaintPlan`). `LayerTag`
  gains `z`; a scene's LayerTag now raises its node by itself (`raiseTaggedNodes`).
- `renderSystemGpu2d` paints by the plan; `Gpu2dCanvas` has a layer push (`canvasPushLayer`:
  opacity and offset). `collectPaintableRoots` sorts stably.
- `ui/LayerHit`: a hit walk down the plan over every world (surfaces, modal layers and draws, the
  layers a press missed, drop targets).
- `ZIndex` orders siblings in paint and hit (`ui/ZOrder`).
- A cover layer hides what is under it; `ui/LayerMotion` eases a layer's opacity and offsets.
- `CustomPaint`: a node the program draws in its own place in the order (plan steps,
  `beginCustomPaintG` / `endCustomPaintG`); `ui/LayerReport` lists what is drawn in which layer.
- qr 1.2.0: a QrCode node is a CustomPaint of kind `qrCustomPaintKind`, painted by
  `qrCodePaintStep` in its place (under a dialog over it); `qrCodePaint` still works.

## 0.4.12, 2026-11-18: tile streaming with a primary center

A patch release in the 0.4 line. `./rae toolchain pin 0.4.12` moves a project.

- app3d/TileStreaming `streamTilesPrimary` and `TileGridSettings.priority` (TilePriority): the
  first center (a fast camera) gets the slots first, round it and where it is heading; the other
  centers keep a smaller reach; a full set of slots gives up its least needed tile to a missing
  one needed clearly more. Off by default (docs/open-world-tiles.md).
- `streamPropTiles` takes `deltaTime` (breaking: one more argument); the walkers' forest streams
  with the camera's focus primary.

## 0.4.11, 2026-11-18: middle-button pan and wheel zoom on a canvas

A patch release in the 0.4 line. `./rae toolchain pin 0.4.11` moves a project.

- A drag with the middle mouse button pans a canvas (ui/canvasGestureSystem), begun
  anywhere inside it, over a node too, and coasts when let go
  (`CanvasGestures.middleDown`).
- `CanvasControls.wheelZooms`: the mouse wheel zooms about the pointer with no modifier held
  (a sideways wheel still pans). Off by default (docs/ui-scene-format.md §41). Example 152
  uses both.

## 0.4.10, 2026-11-17: reliable messages no longer lost past the receive window

A patch release in the 0.4 line. `./rae toolchain pin 0.4.10` moves a project.

- lib/net's reliable channel could lose messages while the sender saw them delivered:
  the sender's window starts at its oldest unacked fragment, the receiver's at the first
  fragment of the oldest message it has not delivered, so a fragment beyond the receiver's
  window (after a message of several fragments, or while the app had not taken its
  messages) was refused and its packet still acked. Such a packet is now left unacked and
  the fragment comes again (`ReliableChannel.reliableIsAhead`, `Connection`). A run of one
  6-fragment message then 100 small ones through loss, reordering and duplicates stopped at
  59 on half the seeds; it now delivers everything on all of them.

## 0.4.9, 2026-11-17: smooth canvas zoom

A patch release in the 0.4 line. `./rae toolchain pin 0.4.9` moves a project.

- `CanvasControls.zoomEaseSeconds`: a wheel notch or a zoom key eases the camera to its
  target zoom, the point under the pointer staying put on every frame; `keyZoom` is the step
  of the new `=` / `-` zoom keys (`CanvasGestures.zoomKeys`); `pinchCoasts` lets a released
  pinch keep its zoom speed and slow with `friction`. All off by default
  (docs/ui-scene-format.md §41). Example 152 uses them.

## 0.4.8, 2026-11-17: zoom behavior per node

A patch release in the 0.4 line. `./rae toolchain pin 0.4.8` moves a project.

- `ZoomBehavior` (lib/ui/ZoomComponents, docs/ui-scene-format.md §44): under a Camera2D a
  node `Scales` with the zoom (the default), stays `Fixed` on screen, or is `Clamped`
  between two sizes, about a pivot; `showFrom` / `showTo` show it in a range of zooms with
  a cross-fade centered on each bound, so levels of detail cross-fade (or switch, with
  `fade: 1`). Applied by the transform pass.
- Example 152_zoomCanvas: a node canvas in the analytical and the zoomy feel.
- A UiWorld has one more table (`zoomBehaviors`).

## 0.4.7, 2026-11-17: line breaks in a Text

A patch release in the 0.4 line. `./rae toolchain pin 0.4.7` moves a project.

- A `"\n"` in `Text.text` is a hard line break (`"\r\n"` and `"\r"` count as one):
  each line one line height (the style's `lineHeight`) below the one before, aligned on
  its own; a `Hug` text measures the widest line and every line's height
  (docs/ui-scene-format.md §43). It used to draw every part on one line with nothing
  between them. A wrapping text treats `"\r\n"` as one break too.
- `SdfText`: `sdfHasHardBreak`, `sdfHardLines`, `sdfMeasureLines`.

## 0.4.6, 2026-11-17: text outlines in the theme

A patch release in the 0.4 line. `./rae toolchain pin 0.4.6` moves a project.

- A theme has `outline` tokens (`color`: a palette name or rgba, `width` in points,
  `extends`), and a text style names one with `"outline": "<token>"`, inherited through
  the style's `extends` (docs/ui-scene-format.md §42). The renderer draws the shadow,
  the outline, then the glyphs, from the font's distance field.
- A text style naming an `outline` or `shadow` token the theme does not declare is an
  `unknownToken` scene diagnostic (`ui/ThemeParse reportThemeTokenDiagnostics`, run by
  `app3d/UiShell` and the UI editor); before, a misspelled shadow was silently dropped.
- `lib/ui/ThemeParse` is a module folder now; imports are unchanged.
- Also since 0.4.5: an instance override may set `Layout.columns` / `gap`; a call that
  returns a reference cannot be the argument of a by-value parameter (bind it first).

## 0.4.5, 2026-11-17: saving edits into a frame

A patch release in the 0.4 line. `./rae toolchain pin 0.4.5` moves a project.

- `ui/FrameWriter` (new): `writeFrameEdits` saves edits made while a frame is shown
  into that frame's override bags (docs/ui-coordinate-and-responsive-layout.md §2): each
  edited component whole, out of the bag when it equals the base, a removed one in the
  bag's `remove` list. The rest of the file stays byte for byte.
- `ui/SceneWriter`: `writeSceneTextWith(..., edits: SceneEdits)` writes from the world
  only the components an editor names (`"<nodeId>/<Component>"`); every other one stays
  the author's text, so a camera's or an effect's runtime values are not saved.
  `writeSceneText` is unchanged in what it writes.
- Changed: a save keeps a header the author wrote after `nodes` (a `frames` or `states`
  block) after `nodes`; it used to move every header before them.
- The UI editor (121) saves an edit made in a frame into that frame.

## 0.4.4, 2026-11-17: frames picked by the whole window

A patch release in the 0.4 line. `./rae toolchain pin 0.4.4` moves a project.

- A scene frame's `when` (`ui/Frames`, docs/ui-coordinate-and-responsive-layout.md §3)
  names `minWidthPt` / `maxWidthPt`, `minHeightPt` / `maxHeightPt`, `orientation`
  (`portrait` / `landscape`), `pointer` and `inputType` (`touch` / `pointer`).
  `minPtW` still works as the older spelling of `minWidthPt`.
- The most specific matching frame wins (the most conditions, then the largest
  minimum width, then the smallest maximum width), then the one declared first; then
  the `default` frame. `forcedFrameId` overrides all of it.
- A frame may declare its reference `viewport: { "w": 393, "h": 852 }` in points
  (`FrameSet.viewportWs` / `viewportHs`).
- `FrameWindow { widthPt, heightPt, pointer }`, `selectFrameForWindow` and
  `applySceneFramesForWindow` pick and apply by the window's width and height. The
  width-only functions stay; with them a height or orientation condition does not hold.
- `lib/ui/Frames` is a module folder now; imports are unchanged.

## 0.4.3, 2026-11-17: one UI coordinate model, in points

A patch release in the 0.4 line. `./rae toolchain pin 0.4.3` moves a project
(and `./rae update physicsScenes` to 1.2.1). docs/ui-coordinate-and-responsive-layout.md
is the standard; its first rule changed on 2026-11-17 from 3 units per point to:

- **A design unit is a logical point**, the unit of iOS, Android (dp), CSS and Figma
  (`ui/DesignUnits`, `unitScale` 1). A phone is about 393 wide, a margin 16, body text
  17, a touch target 44. Every UI size, scene and theme is in points.
- **The layout fills the window** in points: a bigger window shows more, never a bigger
  UI. `app3d/UiShell` sets it (`syncDesignResolution`, `fitUiToWindow`,
  `resizeUiToWindow`); a program does not set its own design resolution.
- **A user zoom**, written `1.25x` (`UiWorld.uiZoom`, `ui/UiZoom`; Ctrl/Cmd + - 0 with
  `UiShell.handleUiZoomKeys`): the layout is the window / zoom, the pointer, safe area
  and size class follow.
- **A fixed art-directed area** (a game table, a playfield) is a stage: a `ScaleToFit`
  subtree in a scene (modes `Contain`, `Cover`, new `FitHeight`), or on the immediate
  canvas `Gpu2dCanvas` `stageFit` + `canvasPushStage` / `canvasPopStage` (new).
  Inside a scene's stage, `StageEdge` (new) pins a node to the visible or safe window
  edge or bleeds it over the whole window, and a `SafeArea` keeps the notch's size.
- `Overflow` / `OverflowPolicy` `ScaleToFitY` (with `minScale`) shrinks a column whose
  content is too tall, as Pixi's.
- `ui/ResponsiveExtent` (new): the window-filling layout of an app with a phone page
  column, by size class, with a side panel when expanded and a device preset emulated.

**What 0.4.3 changes for a program that ran on 0.4.2**

- lib/ui's fallback sizes are points: a text style its theme does not size is 17 (was
  43.37), `SheetPanel.rowHeight` 56 (was 121.44), `UiWorld`'s default layout 393x852.
- `DebugOverlay` has no `scale` and `setDebugOverlayScale` is gone; the perf HUD's draw
  functions lost their `scale` parameter. The user zoom enlarges them.
- `app3d/StaminaWheel.drawStaminaWheel` takes `camera:` (0.4.1).
- A scene that declares a unit (a top-level `"unitScale"`) is refused by the repository's
  gate; `tools/scale-ui-lengths.py --divide 3` converts a scene or theme authored at 3
  units per point (it reports any number it does not know).
- `lib/ui/Components` and `Gpu2dCanvas` are module folders now; imports are unchanged.

## 0.4.2, 2026-11-17: kinematic bodies stop at their pose

A patch release in the 0.4 line. `./rae toolchain pin 0.4.2` moves a project.

- A kinematic box3d/ecs body whose Transform3D is written once a frame now
  stops at that pose when the frame runs several fixed steps. The push gave it
  the velocity that reaches the pose in one step and left it there for the
  frame's other steps, so it overshot, and at 3 or more steps a frame swung to
  the world's top speed. `RigidBody` remembers the pose; on a step with no new
  pose the body is aimed at it again and stopped once there. A program that
  touched every kinematic Transform3D before each step to avoid this can stop.
- A kinematic body riding a platform can end elsewhere than before in a
  program that ran several steps a frame (the platform no longer overshoots).

## 0.4.1, 2026-11-17: a camera that rolls

A patch release in the 0.4 line. `./rae toolchain pin 0.4.1` moves a project.

- `Camera3d` has a `roll`: radians about the view direction, the right side
  down above 0 (a drone banking into a right turn). It defaults to `0.0`, and
  at 0 every view is exactly what it was.
- `Scene3d.cameraViewMatrix(camera:)` is the camera's view matrix with its
  roll; the deferred and forward frames and the underwater fog build their view
  with it. `Math3d.viewUp(eye:, target:, roll:)` is the up reference it hands
  `mat4LookAt`.
- `app3d/WorldLabel.projectCameraPoint(camera:, aspect:, point:)` projects a
  point the way the frame is drawn, roll included: use it for labels and a
  reticle. `projectToScreen(eye:, target:, ...)` stays the unrolled form.
- Changed: `app3d/StaminaWheel.drawStaminaWheel` takes `camera:` in place of
  `eye:`, `target:` and `fovYDeg:`.
- Unchanged with a roll, on purpose: the shadow cascades (spheres round the
  view axis) and the camera-facing leaf cards and water drops, which stay
  upright in the world.

## 0.4.0, 2026-11-17: module folders

Named on 2026-11-16 and built in the 0.3 line from 0.3.173; the 0.3 line ended
at 0.3.178 (tag `v0.3.178`). docs/module-model-options.md is the design. A
project moves with `./rae toolchain pin 0.4.0`, then takes its packages' new
versions with `./rae update <name>` (physicsScenes 1.2.0, qr 1.1.0).

**What 0.4.0 refuses that 0.3.x took**
- An import or qualifier whose upper and lower case differ from the file or
  folder on disk (`import vec3`, `import sys`, `math.sqrt`, `sdl3.isKeyPressed`,
  `Particles.tick()` for the folder `particles/`): write it as on disk
  (`import Vec3`, `Math.sqrt`, `particles.tick()`). These worked on macOS only.
- A file and a folder of one name in one place (`Hud.rae` beside `Hud/`), at
  any depth: keep one, or move the file into the folder.
- An import of a file inside a module folder (`import Gpu2d/Window`): import
  the module (`import Gpu2d`).
- The same function with the same parameters in two files of one module.
- `Gpu2dImages.` and `import Gpu2dImages`, which existed in 0.3.172 only: write
  `Gpu2d.` and drop the import.
- The old imports of the ui system modules that became folders; each folder is
  one module now, and a call qualified by one of its files' names takes the
  module's name (`RenderFills.paintGradient` -> `RenderSystem.paintGradient`):

  | 0.3.x import (every file of the folder) | 0.4.0 import |
  |---|---|
  | `ui/renderSystem/RenderSystem`, `RenderFills`, `RenderSprite`, `RenderCull`, `RenderText` and the 13 others | `ui/RenderSystem` |
  | `ui/animationSystem/...` (8 files) | `ui/AnimationSystem` |
  | `ui/buttonSystem/...` (4 files) | `ui/ButtonSystem` |
  | `ui/pageTransitionSystem/...` (3 files) | `ui/PageTransitionSystem` |
  | `ui/inputSystem/...` | `ui/InputSystem` |
  | `ui/layoutSystem/...` | `ui/LayoutSystem` |
  | `ui/listMotionSystem/...` | `ui/ListMotionSystem` |
  | `ui/listReorderSystem/...` | `ui/ListReorderSystem` |
  | `ui/listViewSystem/...` | `ui/ListViewSystem` |
  | `ui/scrollRootSystem/...` | `ui/ScrollRootSystem` |

  The one-file system folders (`ui/dialogSystem/DialogSystem`, the lib/ecs
  systems and the rest) keep their import paths.

**Modules**
- A module is a PascalCase file or a PascalCase folder (0.3.174): `import
  Gpu2d` finds lib/Gpu2d.rae or the folder lib/Gpu2d/, whose files are one
  module. A module that reaches the 1,000-line cap becomes a folder with no
  change to the code that uses it. Refused: a file and a folder of one name, an
  import of a file inside a module folder, the same function in two files of
  one module. A program's PascalCase folders are module folders too (0.3.178),
  seen with no import like every program file.
- Imports and qualifiers are spelled as on disk, with the same upper and lower
  case, on every system (0.3.173): `import vec3` and `math.sqrt` are refused
  with the right spelling. They used to work on macOS only.
- lib/Gpu2d is a module folder (0.3.175), and its image functions are back in
  it: `Gpu2d.loadImageKey`, `Gpu2d.drawImageKey` and the rest.
  **`Gpu2dImages.` existed only in 0.3.172**; code written against it goes back
  to `Gpu2d.` and drops `import Gpu2dImages`.
- The ui system folders that held several modules are one module each
  (0.3.177): `import ui/RenderSystem` replaces `import ui/renderSystem/RenderSystem`
  and its 17 sibling imports, and `RenderFills.`, `RenderSprite.`, `RenderCull.`
  calls are `RenderSystem.`; likewise ui/AnimationSystem, ButtonSystem,
  PageTransitionSystem, InputSystem, LayoutSystem, ListMotionSystem,
  ListReorderSystem, ListViewSystem and ScrollRootSystem. physicsScenes 1.2.0
  and qr 1.1.0 use them.
- The rules follow (0.3.176): AGENTS.md says a module is a PascalCase file or
  folder, a system is a module of its own, and a module at the line cap becomes
  a folder; "package" means a `.raepack` package only. `rae init` writes these
  module rules into a new project's AGENTS.md. `run_cases.sh --grep` given a
  file of a module folder searches for its module; `--list` prints the cases.

## 0.2.0, 2026-10-11: physics and servers

The first milestone after 0.1.0 (2026-09-12). The 0.1 line ended at 0.1.268
(tag `v0.1.268`). A project whose `.raepack` requires `rae: { version: "0.1" }`
(or any `0.1.x`) must change it to `"0.2"`.

**Physics**
- Box3D's C library is Rae's physics engine, through generated bindings
  (`lib/box3d`) and an ECS layer (`lib/box3d/ecs`), with examples for the
  playground and a driven vehicle. The Rae port of Box3D (`lib/physics`) stays
  as a frozen reference and the portable fallback
  (docs/physics-two-implementations.md).
- A physics scaling benchmark for both tracks (`benchmarks/physics_scaling`).

**Networking and servers**
- `lib/net`: TCP sockets, a readiness poller (kqueue on Apple and BSD, epoll
  on Linux) and byte buffers, all Rae over one-call system shims.
- `lib/http`: an HTTP/1.1 parser and response encoder in plain Rae.
- `lib/webSocket`: the upgrade, frame decoder and encoder in plain Rae.
- `lib/net/ecs`: HTTP and WebSocket servers as ECS systems.
- Server benchmarks against tuned Rust, Node and Bun (`benchmarks/servers`,
  and three tabs in the devtools Benchmarks view): Rae is in the same range,
  ahead on single-core HTTP throughput.

**Tasks and concurrency**
- Spawned tasks run M:N on the worker pool, scheduled in Rae; `get()`,
  `sleep` and socket waits suspend a task instead of holding a thread.
- `blocking` externs run a long C call on its own thread.
- A spawn inside a `taskScope` lends a view instead of copying it.
- In the browser, waiting tasks run between `mainLoop` frames.

**Language**
- `const` / `let` / `var`, with a `let` frozen as a whole; `if var`.
- Compile-time `when` and the `Target` prelude for per-platform code;
  `rae build --check-targets`.
- `match let`, `equals`, `enumName` / `enumMembers` / `enumCount`, `toString`
  for lists, optionals and structs, one-UTF-8-character `Char` literals.
- SIMD: `Float4` masked tails and `Float8` (AVX2 on x86-64).
- Many fixes in generics, ownership and drops, and sema checks that reject
  wrong members and qualifiers.

**Toolchain**
- The Live / VM target is gone: the C backend is the one target.
- `rae format` and the build's format preflight own the layout.
- Projects declare the Rae they need; `rae toolchain`; dependencies with
  `rae add` / `fetch` / `update` / `tree`.
- The compiler builds with -O2 and LTO, and emitting is linear.
- Browser builds of WebGPU apps, with WASM SIMD and a frame-callback loop.
- The generated C compiles without warnings; gates for TSan, ASan, banned
  terms and stress cases run before every suite.
- Runtime logic moved from C to Rae (strings, JSON, time, logging); C is kept
  for platform calls, and a faster platform implementation wins where one
  exists (CommonCrypto SHA-1).
