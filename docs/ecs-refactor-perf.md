# ECS refactor: performance before and after

Rae's rule is that per-thing data is components on entities (AGENTS.md, "New code: ECS systems").
An audit (2026-12-09) found lib code that keeps per-thing state in lists of structs found by an
id, and multi-table query loops that build a match list every time they run. The work to fix it is
queued as the `[ecs: ...]` tasks in QUEUE.md. This page holds the numbers: the baseline taken
before any of it, then each task's before and after, then the full comparison at the end.

## How the numbers are taken

- **Machine:** Apple M1 Max, 64 GB, macOS 27.0. The windows open on the main display, a
  6016 x 3384 external screen (the built-in 3456 x 2234 screen is the second one). Other apps ran
  meanwhile, as they do on a working machine (the SUMU desktop app used about 1.2 cores).
- **Capture:** `tools/perf-examples.sh <captures> [example ...]` builds each example
  (`rae build --target compiled`) and runs it twice, one app at a time, in a real visible window:
  `RAE_PROFILE=1 RAE_PROFILE_AFTER=8 RAE_PROFILE_SECONDS=10 RAE_PROFILE_ALLOC_SITES=256
  RAE_DRS=off RAE_RENDER_SCALE=1 RAE_PRESENT_MODE=immediate`. It raises the window to the front
  when it opens and when the capture begins, and saves a screenshot of the main display in the
  middle of each capture. A covered window draws at a background rate (1 to 4 frames a second),
  so a run with a frame median near 250 or 1000 ms is a hidden window, not a result: run it
  again. 106 draws only on input, so it gets the runtime's test pointer sweeping a column of its
  window (`RAE_GPU2D_TEST_POINTER="sweep:196,120,780,90"`). The captures stay outside the repo.
- **Summary:** `tools/perf-table.py <captures> [example ...]` gives one row an example through
  `tools/perf-frames.py`. Each cell is "run 1 / run 2". The frame median and p95 are measured
  from frame start to frame start. Main thread work is the main thread's zones minus the waits
  (zones named `*present*`, or of the category `wait`, also when nested in a frame zone). GPU
  busy is the union of the Metal command buffers' times a frame. Allocations a frame is the
  median of the profiler's `mem.frame allocations` counter. The top zones and the top allocation
  sites (one allocation in 256 traced) are from run 1. `tools/perf-table.py <before> --after <after>`
  prints the before-and-after comparison.
- **Profiler hook:** 106, 121 and the walkers (`lib/app3d/WalkerAppRun`) already started the
  profiler. 134, 138, 140, 141 and 145 got the same small hook in their `Main.rae` for this:
  a `Profiler`, `Profile.maybeAutoStart` once, `Profile.tick` and a `frame` zone around the
  loop body each frame. Their main thread work is the whole loop body, including the wait for
  the surface where the present mode does not take `immediate`.

## Which examples, and why

Only the examples whose program contains the code the refactor changes:

| area | examples measured |
|---|---|
| terrain tiles, prop tiles, far sprites, water, TileStreaming, UI layers and captures, multi-table query loops (all of them) | the walkers 136, 137, 143, 148 |
| prop tiles (`PropField`) | 138 |
| water bodies, multi-table query loops (3 in each) | 140, 141 |
| `TerrainTiles` and `TileStreaming` | 145 |
| UI layers (`UiLayers`) | 106 |
| UI layers and pointer captures (`LayerCapture`) | 134 |

Not measured:
- **121_ui_editor**, which also uses `UiLayers` and `LayerCapture`. The editor draws only on
  input and sleeps otherwise. With no input, its loop did not run again after the capture began,
  so the capture never ended, and the test pointer did not wake it (no moves logged). The UI
  layers task measures it once it has a scripted input that wakes it.
- **The small examples that use none of the changed code, or only its UI layer stack in passing**
  (the gpu2d examples, the file browser, the games 91, 94 and 97, the physics playgrounds and the
  vehicles): they are not where the refactor shows.
- **No headless runs and no headless perf fixtures**: every number on this page is from a
  visible window.

## Baseline (2026-12-09, commit f117cf6af, Rae 0.4.235)

| example | frames | frame median ms | frame p95 ms | main thread work ms | GPU busy ms | allocations a frame | top zones (ms) | top allocation sites |
|---|---|---|---|---|---|---|---|---|
| 136_walker_character | 602 / 601 | 16.3 / 16.3 | 26.7 / 26.7 | 4.4 / 4.3 | 15.4 / 15.4 | 1922 / 1914 | gbuffer 1.41, shadow 0.66, waterFft 0.65 | Cities_cities_ 39.8%, core_List_copyAtDefault 7.7%, app3d_SettingsDialog_settingsApplyToWorld 5.5% |
| 137_walker_forward | 588 / 587 | 16.6 / 16.5 | 28.6 / 28.5 | 8.0 / 9.3 | 16.2 / 16.2 | 1822 / 1816 | composite 2.02, gbuffer 1.21, forward 1.03 | Cities_cities_ 41.7%, core_List_copyAtDefault 8.4%, app3d_SettingsDialog_settingsApplyToWorld 6.2% |
| 143_walker_forest | 549 / 551 | 17.4 / 17.5 | 33.4 / 32.8 | 10.0 / 11.2 | 16.5 / 16.4 | 1922 / 1928 | gbuffer 2.64, composite 1.18, waterFft 0.71 | Cities_cities_ 39.4%, core_List_copyAtDefault 8.2%, app3d_SettingsDialog_settingsApplyToWorld 5.8% |
| 148_walker_game | 557 / 557 | 17.3 / 17.4 | 34.1 / 30.5 | 9.5 / 10.0 | 16.3 / 16.4 | 1941 / 1939 | gbuffer 2.58, composite 1.22, waterFft 0.70 | Cities_cities_ 39.1%, core_List_copyAtDefault 8.1%, app3d_WalkerPhysics_walkerPhysicsTick 6.3% |
| 138_procgen_showcase | 873 / 885 | 6.7 / 7.5 | 29.2 / 28.3 | 6.6 / 7.5 | 7.8 / 7.8 | 335 / 335 | frame 6.73, present 0.02 | app3d_EditorPanel_updateEditorSettings 21.0%, app3d_ModeMenu_updateModeMenuItems 14.8%, app3d_EditorPanel_drawEditorPanel 7.0% |
| 140_water_lake | 887 / 883 | 9.9 / 7.1 | 31.5 / 31.6 | 9.8 / 7.0 | 4.9 / 4.8 | 151 / 151 | frame 9.85, present 0.02 | GbufferFullscreen_runFullscreenInBatch_Buffer_void 13.8%, gpu_GpuLifetime_submit 12.8%, gpu_GpuTiming_startTimingSample 8.4% |
| 141_ocean_fft | 895 / 879 | 6.2 / 7.8 | 31.2 / 31.5 | 6.1 / 7.7 | 5.6 / 5.6 | 191 / 189 | frame 6.96, present 0.02 | GbufferFullscreen_runFullscreenInBatch_Buffer_void 11.4%, gpu_GpuTiming_startTimingSample 7.9%, RendererDeferred_gpuPassMark 6.9% |
| 145_tile_streaming | 893 / 890 | 8.6 / 9.0 | 33.0 / 32.4 | 8.3 / 9.0 | - / - | 80 / 80 | frame 8.39, present 0.02 | GbufferFullscreen_runFullscreenInBatch_Buffer_void 26.0%, ShadowMaps_shadowEnd 22.8%, Main_renderTiles 12.5% |
| 106_mobile_ui | 885 / 881 | 9.9 / 10.5 | 33.3 / 32.7 | 9.9 / 10.5 | 0.3 / 0.3 | 201 / 201 | render 2.43, update 0.06, wait 0.04 | ui_UiLayers_addUiLayer 17.2%, Gpu2dCanvasImage_addImageShare 15.4%, Gpu2dCanvasImage_canvasDrawImageKeyScaled 14.8% |
| 134_metaballs_deferred | 914 / 909 | 7.8 / 8.6 | 30.9 / 30.8 | 7.7 / 8.6 | 7.3 / 7.3 | 1652 / 1652 | frame 7.74, present 0.02 | Cities_cities_ 46.3%, core_List_copyAtDefault 12.8%, app3d_SettingsDialog_settingsApplyToWorld 6.8% |

Reading it:
- The walkers are GPU-bound (15-16.5 ms of GPU work a frame, about 60 frames a second), so a
  CPU-side change shows in their main thread work, their zones and their allocations, not in
  the frame time. The two runs of a walker agree within 1-2%, except 137's and 143's main
  thread work (8.0 / 9.3, 10.0 / 11.2), which varies more from run to run.
- The walkers make about 1,800-1,950 allocations a frame. About 40% come from
  `Cities_cities_`, which is not in the refactor's scope (queued as its own task, `[perf: the walkers' allocations in Cities]`). The UI layer
  stack shows in 106 (`ui_UiLayers_addUiLayer`, 17% of its sampled allocations).
- The examples with the profiler hook show a frame median of 6-10 ms and a p95 near 30 ms, with
  their main thread work close to the frame time (the hook's `frame` zone includes the wait for
  the surface).

## Task results

Each `[ecs: ...]` task adds its before and after here: the `tools/perf-table.py --after` rows of
the examples it touches, two visible runs each, taken the way described above. A number that gets
worse is written here as it is and gets its own task.

### [ecs: allocation-free multi-table query loops] (2026-12-10)

The query loop over two to five tables (`loop let ... in query2(...)` to `query5(...)`) no longer
builds a match list: it walks the first smallest table with a counter and probes the others
(compiler/src/parser.c `parse_query_loop`, helpers `QueryDriver`, `queryDriver2..5`,
`queryDriverEntity2..5`, `queryRowOf` in lib/ecs/Query.rae).

- **Same entities, same order:** case 1748 prints every loop's entities next to the direct
  `queryN(...)` call's list for driver A smallest, driver B smallest, no match, an empty table
  and every entity matching, plus query4, a qualified `Query.query5` with `continue` and
  `break`, nested join loops, and the `mod` writes read back afterwards. Its output is identical
  before and after the change, except one line.
- **Allocations:** 100 frames of a query2 loop and a query3 loop allocated 200 times before
  and 0 times after.
- **Micro-benchmark** (`benchmarks/ecsQueryLoop/run.sh`, 10,000 entities, 1000 frames, release
  build, best of 3; the old and the new build run back to back, twice, with the same numbers):

| scenario | before | after | allocations a frame |
|---|---|---|---|
| query2 10000 x 10000 | 47.0 us | 22.2 us | 11 → 0 |
| query3 10000 x 10000 x 10000 | 74.0 us | 38.8 us | 11 → 0 |
| query2 10000 x 1000 | 6.1 us | 3.9 us | 7 → 0 |
| query3 10000 x 1000 x 2500 | 6.2 us | 5.0 us | 6 → 0 |

- **Examples (136, 137, 140, 141, 143, 148):** not measured again in windows in this task. The
  display setup changed after the baseline, and the windows then opened half off-screen, so new
  window captures could not be compared with the baseline fairly. Their before-and-after is
  part of `[ecs: measure every example again, the before-and-after comparison]`. Each of these
  examples has three join loops, a small share of its frame. The change removes their per-frame
  match-list allocations; the micro-benchmark above shows what a loop gains.

### [ecs: UI layers and pointer captures as components] (2026-12-10)

`lib/ui/UiLayers` (now a module folder: `Stack.rae`, `Contribution.rae`, `Plan.rae`) keeps each
layer, draw and layer motion as a component in the LayerStack's tables, and `lib/ui/LayerCapture`
keeps each held press and world pointer as a component of the pointer's entity. `layerOf` lends
the layer instead of copying it and its name (docs/ui-layers-design.md, "Layers, draws, motions
and captures are components").

- **Allocations:** a steady frame of the stack (a layer motion stepped, the paint plan built, the
  captures' frame begun, a world pointer stepped, a layer looked up, the UI asked about the
  pointer) allocated 13 times a frame before and 0 after; case 1749 holds it at 0. Most of the 13
  were the paint plan copying each of the 11 standard layers (and its name) every frame.
- **Examples (106, 134, 136, 137, 143, 148, 121):** not measured again in windows in this task,
  for the same reason as the query loops: the display setup changed after the baseline and the
  windows opened half off-screen. Their before-and-after, and 121's scripted input, are in
  `[ecs: measure every example again, the before-and-after comparison]`.

### [ecs: terrain tiles as entities] (2026-12-10)

`lib/app3d/TerrainTiles` keeps each tile as a `TerrainTile` component in a ComponentTable on
TerrainTiles. The grid is a ring buffer, so a cell's tile is the entity whose index is the cell's
slot, `(cellY mod gridSide) * gridSide + (cellX mod gridSide)` (`terrainCellEntityId`): the cell
finds it in O(1) with no search, as before, now through the table. `wanted` (this frame's
requests) stays a list, and the vertices and indices stay inside the tile's mesh.

- **Allocations:** none a frame before or after. The frame's only use is `drawTerrainTiles`,
  which reads the tiles in place (now with a query loop); the moves happen when the center cell
  changes.
- **Checks:** the 138 cases importing `app3d/` and the terrain cases pass; 136, 137, 143, 145
  and 148 build; 143 walked 14 s across its terrain in a window (RAE_WALKER_AUTOWALK) and 145
  ran in a window, both drawing their ground with no gap and no error.
- **Examples (136, 137, 143, 145, 148):** not measured in windows in this task (the display
  setup changed after the baseline); their before-and-after is in the final comparison task.
- **Then (2026-12-11):** the tiles are real entities from the app's `EntityAllocator`
  (createTerrainTiles and createAppTerrainTiles take `allocator`), allocated once with the pool;
  `slots: List(EntityId)` maps a slot to its entity in O(1), as TileStreaming's slots. `wanted`
  is gone: a waiting tile is its component (`ready` false, terrainTileWanted), so
  commitTerrainPatch no longer builds a list per commit.

### [ecs: prop tiles and far-sprite blocks as entities] (2026-12-10)

`lib/app3d/PropField` keeps each group (a streamed tile's props) as a `PropGroup` component, and
`lib/app3d/FarSprites` each block (a tile's billboards) as a `FarSpriteBlock` component, in a
table on the field. A group's or block's entity index is its number, so it is still found in O(1)
(`propGroupAt`, `farSpriteBlockAt`); a group or block that holds nothing has no component (it was
an empty element with `used` false), and `groupSlots` / `blockSlots` keep the walks in number order
(the far billboards' nearest-first sort keeps its order on equal distances). What stays a list:
the kinds, their levels and parts (config), the placements and sprites inside a group or block
(instances), the batches and drawn props (draws), `PropTiles.tiles` (the whole world's placements
per tile, made once: config) and `farSpritesOf`'s result.

- **Allocations:** none added a frame; the frame reads groups and blocks in place as before.
- **Checks:** the PropField (8), PropTiles, FarSprites, FarCanopy and app3d/ (138) cases pass;
  136, 137, 138, 143 and 148 build; 143 (walking 14 s, 31,090 far trees in 361 blocks) and 138
  ran in a window, their props and trees drawn, no error.
- **Examples (136, 137, 138, 143, 148):** not measured in windows in this task (the display setup
  changed after the baseline); their before-and-after is in the final comparison task.

### [ecs: grass blocks as entities] (2026-12-10)

`lib/GrassBlockField` keeps each made block as a `GrassBlock` component (its values waiting for
the next flush) in a table on the field, the block's number being its entity index; a block not
made yet has no component (`made: List(Bool)` is gone), and `queued: List(Int)` is the frame's
uploads (was `pending: List(GrassBlockPending)`). A flushed block stays made and lets its values
go. `writeQueuedGrassBlocks` is the flush without the GPU, into a CPU field (case 1750: queued,
flushed, read back at their place, queued again). No example uses GrassBlockField, so the
measure is a timed program instead of example rows: 1000 frames of 6 blocks of 16 x 16 values
queued (the caller makes each values list) and drained without the GPU, release build, 3-4 runs
each, minutes apart on the same machine:

| | before | after |
|---|---|---|
| time a frame | 804-815 ns | 863-905 ns (about +8%) |
| allocations a frame | 6 (the six values lists) | 6 |

**Worse:** about 10 ns more per block uploaded (a table set and a table mod in place of a list
add), 0.07 us a frame at 6 blocks. Queued as its own task: `[perf: GrassBlockField's queue costs
about 10 ns more a block since its blocks are components]`.
- **Then (2026-12-11):** each block is a real entity from the app's `EntityAllocator`, allocated
  when the block is first made (queueGrassBlock takes `allocator`); `slots: List(EntityId)` maps a
  block's number to its entity in O(1). `queued` is gone: the `GrassBlock` component says where
  the block is (`block`, `column`, `row`) and whether it is `pending`; `grassBlocksPending` (a
  kept count) replaces `queued.length`, and a flush walks the table from `firstPending`, the
  lowest place a pending block may be at. Values past a block's cells are dropped, so the order of
  the writes does not matter. Same timed program, side by side, 6 runs each of 5000 frames:
  before 858-913 ns a frame (median 882), after 884-927 (median 899, +2%), 6 allocations a frame
  both.

### [ecs: water bodies as entities] (2026-12-10)

`lib/water/WaterSystem` (now a module folder: `System.rae`, `Bodies.rae`; it would have passed
the 1,000-line cap) keeps each body of water as a `WaterBody` component in a table on the
system, its entity index being the order it was added (bodies are never removed; drawn in that
order). The body that owns the FFT cascades is a resource field naming its entity,
`fftOwnerEntityId` (the first body), in place of "body 0". `waterBodyAt` lends a body,
`waterBodyCopy` copies it for code that writes the system while it reads it, `waterBodyCount`,
`hasWaterBody`, `ownsWaterFft` and `setWaterBody` (141's checks set their sea's state with it).
`inFlight`, WaterGpuIds and the FFT cache's cascades stay lists.

2026-12-11: the bodies' entities were made up from their place (index = place, generation 0),
so they were not entities of the app's world. They now come from the app's EntityAllocator, as
the terrain tiles, prop groups and grass blocks: `createWaterSystem` and `waterAddBody` take
`allocator`, and `order: List(EntityId)` maps a body's place to its entity in O(1)
(`waterBodyEntityId` takes the system). A body stays ONE `WaterBody` component (its shape,
level and look: the whole value is the draw's uniform block).

- **Allocations:** none added a frame; a WaterBody holds only numbers, so the draw's copy of each
  body allocates nothing, as before.
- **Checks:** the water/ (10), water (15), Wade (1) and app3d/ (138) cases pass; 136, 137, 140,
  141, 143 and 148 build; 140, 141 and 136 ran in a window, their water drawn (the toon lake, the
  FFT ocean, 3 x 256 cascades), no error.
- **Examples (136, 137, 140, 141, 143, 148):** not measured in windows in this task (the display
  setup changed after the baseline); their before-and-after is in the final comparison task.

### [ecs: snow tiles as entities] (2026-12-10)

`lib/app3d/SnowField` keeps each tile of its window as a `SnowTile` component in a table on the
field, its entity index being its ring-buffer slot (`snowTileEntityId`), so a tile coordinate
still finds its tile in O(1); the walks (meshes, new snow, prints, drawing) are query loops. The
per-vertex ground, land and trample arrays stay packed lists inside each tile (instances).

- **Allocations:** none added a frame; the frame reads and writes the tiles in place as before.
- **Checks:** the app3d/SnowField, snow (9), Snow (5) and app3d/ (138) cases pass; 136, 137, 143
  and 148 build; 143 in a winter window (RAE_WALKER_DAY=20, RAE_WALKER_WEATHER=snow) walked 14 s
  through deep snow with no error.
- **Examples (136, 137, 143, 148):** not measured in windows in this task (the display setup
  changed after the baseline); their before-and-after is in the final comparison task.

### [ecs: network peers, paths, session slots, remote walkers and seats as entities] (2026-12-10)

Each per-thing list found by an id is now a table of components, an id finding its row in O(1):

| list | now | found by |
|---|---|---|
| `RelayHost.peers` (HostPeer) | `ComponentTable(HostPeer)` | peer id through `peerEntities: IntMap(EntityId)` (`hostPeerIndex`) |
| `RelayClient.paths` (DirectPath) | `ComponentTable(DirectPath)` | peer id through `pathEntities` (`pathIndexOfPeer`); by sender address still a walk of the few rows |
| `SessionHost.slots` (PlayerSlot) | `ComponentTable(PlayerSlot)` | slot id through `slotEntities` (`sessionSlotIndex`); by token still a walk |
| `RemoteWalkers.walkers` (RemoteWalker) | `ComponentTable(RemoteWalker)` keyed by the net world's entity | `componentIndexOf` (`walkerIndexOf`) |
| `WalkerNet.seats` (WalkerSeat) | `ComponentTable(WalkerSeat)` | peer id through `seatEntities` (`seatIndexOf`, Seats.rae) |
| `Ownership.entities` (OwnedEntity) | `ComponentTable(OwnedEntity)` (used by case 1552) | net id through `netIdEntities` (`ownedIndex`) |

The functions keep returning a row, which callers pass to `queryModAt` / `queryViewAt` (valid until
something is removed; a removed row takes the last one). Stay lists: Ownership's outbox, taken
and changes, WalkerNet's gameMessages (events), the replication snapshots, peersLeft (the frame's
leavers).

- **Allocations:** none added a frame. Without a relay (how the walkers run here) the net systems
  are idle: the tables stay empty.
- **Checks:** net/ (72), walkerNetSystem (6), remoteWalkerSystem (2), app3d/ (138) and the relay,
  session, replication and ownership cases pass; 136, 137, 143 and 148 build; 136 ran in a window
  with no error.
- **Examples (136, 137, 143, 148):** not measured in windows in this task (the display setup
  changed after the baseline); their before-and-after is in the final comparison task.

### [ecs: file browser jobs, watches, searches and the thumbnail cache] (2026-12-10)

| list | now | found by |
|---|---|---|
| `FileOperations.jobs` (OperationJob) | `ComponentTable(OperationJob)` | number through `jobEntities` (`operationIndex`, `operationAt`, `addOperationJob`) |
| `FileBrowserSystems.watches` (FolderWatch) | `ComponentTable(FolderWatch)` | folder through `watchEntities: StringMap(EntityId)` |
| `SearchJobs.jobs` (SearchJob) | `ComponentTable(SearchJob)` | generation through `jobEntities` |
| `ThumbnailCache.entries` (its own table: a list, `places` and a free list) | `ComponentTable(ThumbnailEntry)` and an `EntityAllocator` (the free list) | key through `places` (key to the entity's index, `thumbnailEntityId`) |

Where an order showed, it is kept: the oldest waiting operation starts first and the first one
that asks is the oldest (numbers only grow), and the thumbnails the cache lets go of on equal
frames, and the ones it hands out on equal priority and order, are the lower place first, as the
walk in place order found them (case 1590 checks the order). Stay lists: the undo/redo stacks,
kinds, menuItems, the thread answers, waiting/asked, ColumnEntries.entries, found, the worker pool.

- **Allocations:** none added a frame.
- **Checks:** ui/fileBrowser (19), fileBrowser (19), Thumbnails (2) cases pass; 121 and 155
  build; 155 ran in a window listing a folder, no error.
- **Examples:** 121 is not measured yet (it waits for a scripted input, see the final comparison
  task); 155 is the small file manager and is not measured.

### [ecs: the 2D canvas cache slots and the image registry] (2026-12-10)

| list | now | found by |
|---|---|---|
| `Gpu2dCaches.slots` (Gpu2dCacheSlot) | `ComponentTable(Gpu2dCacheSlot)`, a slot's number its entity index (the handle callers keep; a slot stays) | key through `slotEntities: IntMap(EntityId)` (`canvasCacheFind`); `cacheSlotAt`, `cacheSlotHas`, `cacheSlotCount` |
| `ImageRegistry.items` (ImageResource) | `ComponentTable(ImageResource)`, an image's index its entity index (an image stays) | key through `keyEntities: StringMap(EntityId)` (`index`); a known image is updated in place (componentMod) |

Not changed (the task's notes): the handle tables whose handle is the index and that nothing
searches (`Gpu2dCanvas.images` and `textAtlases`, `MeshStore.entries`, GpuResources' kept lists,
`Gpu2dBindCache.keys`, SurfaceImages' tiles) stay lists. They are not found by an id: a handle is
the place itself, as a table's dense index would be, and turning them into entities only makes
sense if GPU resources become entities, which is not this refactor.

- **Allocations:** none added a frame (a slot copy holds only numbers and ids).
- **Checks:** ImageRegistry (547) passes; 106, 121, 134, 136 and 143 build; the 13 gpu2d hardware
  checks ran in windows: 12 pass, gpu2dFrameRate fails (about 72 frames a second with no cap on
  the 120 Hz screen); it fails the same way at the commit before this change (built in a
  worktree), so it is not this change: queued as its own task.
- **The full suite:** 1453 passed, 1 failed: `tools/wasm_relay_smoke.sh`, whose
  `tools/relayPeer` programs still read the relay host's peers as a list. That was the network
  task before this one (its search had left out `tools/` and `checks/`); fixed here, with
  `tools/walkerBot` and `checks/webRelay`, which had the same, and `checks/uiFileOperations`
  for this task's operation jobs. Every program under `checks/` and `tools/` (97) builds, the
  relay smoke passes again, and uiFileOperations passes.
- **Examples (106, 134, the walkers):** not measured in windows in this task (the display setup
  changed after the baseline); their before-and-after is in the final comparison task.

### [ecs: perf listener sources and perf HUD lanes] (2026-12-10)

| list | now | found by |
|---|---|---|
| `PerfListener.sources` (PerfLiveSource) | `ComponentTable(PerfLiveSource)`, a source's entity index the order it connected (a source stays listed) | its place: `perfSourceAt`, `perfSourceModAt`, `perfSourceCount` |
| `PerfHud.lanes` (PerfHudLane) | `ComponentTable(PerfHudLane)` keyed by the lane's ring | `perfHudLaneIndex`: `componentIndexOf` in place of a scan on every event |

The HUD's bars stay in the order the lanes were first seen. Stay lists: PerfHud.shares and bars
(draws), PerfHub.rings (handed to threads by index), PerfCapture, PerfFile, Perf's window and frames.

- **Allocations:** none added; the HUD's per-event lane lookup is O(1) now (it scanned the lanes).
- **Checks:** perf/ (48) and ui/PerfHud (1) cases pass; checks/perfHud passes in a window; 94, 97,
  102, 106, 121, 122, 134, 135, 136, 143 and 151 build, and every program under checks/ and tools/.
- **Examples:** the walkers and 106 with RAE_PERF_HUD=1 are not measured in windows in this task
  (the display setup changed after the baseline; the final comparison task); 151 is the small
  perf viewer and is not measured.

### [ecs: 106's artwork fetch jobs] (2026-12-10)

`examples/106_mobile_ui/assetSystem/ArtworkFetch.rae`: each fetch in flight is an entity with its
`ArtworkFetchJob` and an `ArtworkFetchWorker` (its thread's task; the two parallel lists
`inFlight` and `tasks` are gone), found by its serial (`serialEntities: IntMap(EntityId)`, the
worker's result names it) and by its output path (`pathEntities: StringMap(EntityId)`, the dedup
key); `finished` stays a list (each result read once).

- **Checks:** 106 builds; the example-copy gate passes; 106 ran in a window with its cover cache
  moved aside: the 375 covers were fetched again in about 30 s (up to 8 at once) and shown, then
  the cache was put back. No case covers ArtworkFetch.
- **Example (106):** not measured in windows in this task (the display setup changed after the
  baseline); its before-and-after is in the final comparison task.

### [perf: the walkers' allocations in Cities] (2026-12-10)

The per-frame caller was `app3d/SettingsDialog`'s `settingsApplyToWorld` (run each frame by
`updateEditorSettings`): it wrote the settings panel's city line with `nearCityText`, which built
the whole 381-city table (`lib/Cities.rae` `cities()`, two Strings a city) and searched it, every
frame. `SettingsState` now keeps the line and the place it was worked out for (`cityText`,
`cityTextLatitude`, `cityTextLongitude`); the table is searched again only when the latitude or
longitude change (`settingsApplyToWorld` takes the state `mod` for it; every caller had it so).

Measured after in visible windows (tools/perf-examples.sh, two runs each) and compared with the
baseline captures (2026-12-09) by tools/perf-table.py --after:

| example | allocations a frame | frame median ms | GPU busy ms |
|---|---|---|---|
| 136_walker_character | 1918 → 1130 (-41%) | 16.3 → 19.5 | 15.4 → 18.8 |
| 137_walker_forward | 1819 → 1031 (-43%) | 16.6 → 20.2 | 16.2 → 19.9 |
| 143_walker_forest | 1925 → 1146 (-40%) | 17.4 → 18.0 | 16.4 → 17.4 |
| 148_walker_game | 1940 → 1153 (-41%) | 17.4 → 21.3 | 16.4 → 20.5 |
| 134_metaballs_deferred | 1652 → 863 (-48%) | 8.2 → 10.7 | 7.3 → 8.9 |

The allocations do not depend on the screen and are this change's number. The frame and GPU
times do: the display setup changed after the baseline (another main screen, windows partly off
it), and the GPU busy time rose as much as the frame time, which a CPU-only change cannot do, so
those columns compare two setups and say nothing about this change. They are written as they are;
the same-setup comparison is the final comparison task's (it takes the baseline again when the
display is not the baseline's). The top allocation site now is `core_List_copyAtDefault`
(13% in 136, 25% in 134), with `settingsApplyToWorld` still 9-13% (its other labels).

- **Checks:** SettingsDialog (7), Cities (2) and app3d/ (138) cases pass; 134, 136 and 146 build,
  and every program under checks/ and tools/.

### [perf: GrassBlockField's queue costs about 10 ns more a block since its blocks are components] (2026-12-10)

Measured again with the timed program, this time the old code (the lists, as of 4311bb7b4~1, built
as the program's own module) and the new one in the same session, built once (release) and run
alternately, 6 runs each of 5000 frames of 6 blocks queued and drained:

| | ns a frame (6 runs) | median |
|---|---|---|
| old: `made: List(Bool)`, `pending: List(GrassBlockPending)` | 879, 879, 881, 884, 889, 889 | 883 |
| now: values in the `GrassBlock` component | 876, 886, 888, 894, 918, 926 | 891 (+1%) |
| tried: values in the frame's upload list, `GrassBlock` a marker | 891, 895, 900, 901, 901, 902 | 901 (+2%) |

The "+8%" of the grass task came from runs minutes apart, when the machine's load differed; side
by side the component version costs about 1% (some 1-2 ns a block: a table's check is a read of
its sparse slot and of the dense back-reference where the list was one read), inside the runs'
spread (876-926). The variant that kept the values in the upload list was not faster and was put
back. It stays as it is: no change to lib/GrassBlockField.

## The full comparison (2026-12-10, commit c4a51fb84, Rae 0.4.248)

All the `[ecs: ...]` tasks and the two `[perf: ...]` tasks above are in. The examples were measured
again with `tools/perf-examples.sh`, two visible runs each, and compared with the baseline captures
of 2026-12-09 (f117cf6af). The "before" was not measured again. What differs between the two:
- **The windows:** in the baseline, some windows opened partly off the main screen. Since then
  `tools/perf-examples.sh` puts each window at (40, 40) of the main screen, wholly on it (the
  screenshots show every window in front and on the screen).
- **The machine's load:** other apps ran in both, and the load differed (load average about 7 during
  this run).
- **The tree:** uncommitted edits by another task to `lib/water/WaterReadback.rae` and
  `lib/gpu/FrameRegionReader.rae` were in the "after" build.

So the allocations are the column to trust: they are counted, not timed, and the two runs of each
example agree within a few allocations. The frame, main-thread and GPU times compare two different
sessions. A change of about 10% or less in them is inside the run-to-run spread (136's main thread
work, for example, was 4.7 / 8.0 ms in the two "after" runs).

`tools/perf-table.py <baseline captures> --after <after captures>`:

| example | frame median ms | frame p95 ms | main thread work ms | GPU busy ms | allocations a frame |
|---|---|---|---|---|---|
| 136_walker_character | 16.3 → 15.9 (-2%) | 26.7 → 29.5 (+10%) | 4.3 → 6.3 (+46%) | 15.4 → 15.2 (-1%) | 1918 → 1125 (-41%) |
| 137_walker_forward | 16.6 → 16.8 (+2%) | 28.6 → 26.4 (-7%) | 8.7 → 8.5 (-2%) | 16.2 → 16.5 (+2%) | 1819 → 1024 (-44%) |
| 143_walker_forest | 17.4 → 15.8 (-9%) | 33.1 → 27.1 (-18%) | 10.6 → 8.3 (-22%) | 16.4 → 14.7 (-11%) | 1925 → 1143 (-41%) |
| 148_walker_game | 17.4 → 17.6 (+1%) | 32.3 → 29.1 (-10%) | 9.8 → 10.2 (+5%) | 16.4 → 16.6 (+2%) | 1940 → 1142 (-41%) |
| 138_procgen_showcase | 7.1 → 8.0 (+12%) | 28.8 → 20.7 (-28%) | 7.0 → 7.9 (+12%) | 7.8 → 7.8 (+1%) | 335 → 315 (-6%) |
| 140_water_lake | 8.5 → 7.5 (-11%) | 31.6 → 31.6 (+0%) | 8.4 → 7.5 (-10%) | 4.8 → 5.0 (+2%) | 151 → 151 (+0%) |
| 141_ocean_fft | 7.0 → 8.8 (+26%) | 31.4 → 30.5 (-3%) | 6.9 → 8.5 (+23%) | 5.6 → 5.8 (+4%) | 190 → 192 (+1%) |
| 145_tile_streaming | 8.8 → 7.5 (-14%) | 32.7 → 31.1 (-5%) | 8.7 → 7.5 (-13%) | - | 80 → 80 (+0%) |
| 106_mobile_ui | 10.2 → 7.8 (-23%) | 33.0 → 32.9 (-0%) | 10.2 → 7.8 (-23%) | 0.3 → 0.3 (+0%) | 201 → 186 (-7%) |
| 134_metaballs_deferred | 8.2 → 8.6 (+5%) | 30.9 → 32.6 (+6%) | 8.2 → 8.5 (+4%) | 7.3 → 7.5 (+3%) | 1652 → 862 (-48%) |

121_ui_editor has no baseline: its loop could not be driven then. Since 0.4.248 the test pointer
wakes it (`--frame-zone 121_ui_editor=render`, 892 / 892 frames): frame median 8.8 / 7.4 ms, p95
30.3 / 30.6 ms, main thread work 8.7 / 7.1 ms (the `render` zone 8.2 ms), GPU busy 1.1 / 1.2 ms, 30
allocations a frame. Its top allocation sites are `inspectorSystem_Panels_collectTreeRows` (21%),
`ui_Ecs_pageScopedKey` (20%) and `ui_ListViewSystem_listViewRowPage` (13%). This is its baseline
for later work.

What it shows:
- **The walkers and 134 make 41-48% fewer allocations a frame** (about 790 fewer in each). Almost
  all of that is `[perf: the walkers' allocations in Cities]` (`Cities_cities_` was 39-46% of their
  sampled allocations and is gone from the list). Their top sites are now `core_List_copyAtDefault`
  (13% in the walkers, 24% in 134), `WalkerPhysics_walkerPhysicsTick` and
  `SettingsDialog_settingsApplyToWorld`.
- **106: 15 fewer allocations a frame (-7%)**, from the UI layer task. Its top site is still the
  layer stack, now under `ui_UiLayers_createStandardLayerStack_` (19%; the baseline showed the same
  stack building as `addUiLayer`, 17%). 106 paints through the one-call `renderSystemGpu2d`, which
  builds the standard stack, its contribution and its paint plan on every call (queued as its own
  task).
- **138: 20 fewer (-6%).** 140, 141 and 145 are unchanged (151, 190-192, 80). The query loop
  task's own gain is in its section above (`benchmarks/ecsQueryLoop`); in these examples it does not
  show in the per-frame count.
- **The GPU time is unchanged** (within about 2-4%, except 143's -11%, which falls in the session
  difference). The walkers stay GPU-bound at 15-16.6 ms of GPU work a frame, so their frame times
  did not change.
- **No time got clearly worse.** The changes above 10% go both ways (141 +26%, 106 -23%, 145 -14%)
  in examples whose GPU time and allocations did not change. They are the difference between the two
  sessions, not the code. A same-session "before" (the baseline commit built in a worktree and run
  alternately with the current one) would settle them and is queued as a postponed task.

### [ui: 106 paints with a kept LayerStack, not the one-call renderSystemGpu2d] (2026-12-10)

`lib/ui/RenderSystem` has `StandardLayers` (the standard stack with world 0, its contribution and
the paint plan) and `renderStandardLayersGpu2d(layers:, ...)`, which refreshes the kept
contribution and rebuilds the plan into its own lists. `renderSystemGpu2d` is that function with a
fresh `StandardLayers`, unchanged for its callers. A program that paints every frame keeps one per
world: 106 on its `WorldFrame` (made again with each world), 121 on its `App` and its files panel,
and 150, 151, 152 and 155 as a local beside their world. The small demos, the checks, 106's stress
runner and the `physicsScenes` package keep the one-call form.

Two visible runs each (`tools/perf-examples.sh <captures> 106_mobile_ui 121_ui_editor`), against the
after captures of the full comparison:

| example | allocations a frame | `UiLayers` in the sampled allocation stacks |
|---|---|---|
| 106_mobile_ui | 186 / 186 → 130 / 130 (-30%) | 43 → 0 |
| 121_ui_editor | 30 / 30 → 30 / 30 | 101 → 50 |

106's top allocation sites are now the canvas's image draws (`Gpu2dCanvasImage_addImageShare` 27%,
`canvasDrawImageKeyScaled` 23%) and `ui_RenderSystem_paintSubtreeG` (14%). In 121 the remaining
`UiLayers` stacks are `rootsInPaintOrder` (lib/ui/UiLayers/Plan.rae), which builds a standard stack
on each call from the input system (`stepUiInput`, the wheel route and the hit index); its median
count did not move. The timings of these runs are not comparable: another program kept the load
average near 30 during them (the second run of each drew 666 frames where the first drew 879), and
the GPU busy time rose in both apps although nothing on the GPU side changed.

### [ui: the input system's hit order without a standard stack each call] (2026-12-10)

`rootsInPaintOrder` builds a standard stack, a contribution and a list on every call, and the hit
test walk, the wheel route and the hit index's collection called it each time. Now `hitIndexSync`
(which `stepUiInput` runs at the start of each input step) keeps the order on the hit index
(`uiSystems.hitIndex.rootOrder`, made again only when it no longer holds), and the three walk it
while `rootOrderHolds`: the world's roots and raised nodes are the ones it has and no `LayerTag`
changed since (the test `refreshLayerContribution` keeps a contribution by, made with no
allocation). When it does not hold, they build the order as before, so a root mounted or a tag
changed after the sync is never missed (case 1751).

121, two visible runs (`tools/perf-examples.sh <captures> 121_ui_editor`):

| | `UiLayers` in the sampled allocation stacks | allocations a frame |
|---|---|---|
| before (the kept-layers captures) | 50 / 48 | 30 / 30 |
| after | 0 / 0 | 30 / 30 |

The median count a frame did not move: the stacks were built on some input steps, not most frames.
Run 1 ran under a load average near 37 from another program (543 frames, 12.8 ms a frame); run 2
drew 917 frames at 7.3 ms.
