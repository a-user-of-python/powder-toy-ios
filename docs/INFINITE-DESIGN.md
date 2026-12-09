# Infinite canvas — design note (port v100.2.0)

Written before the core surgery, as the plan the implementation follows.
Deviations discovered during implementation are recorded at the bottom of
this file, in the open, rather than silently absorbed.

## 1. What is being built

The fixed 612×384 world is replaced by an unbounded grid of **chunks**.
Each chunk is one classic screen: 612×384 cells (153×96 air cells), simulated
by one upstream `Simulation` instance (unmodified except for the single
`[port]` seam-crossing branch in `Simulation::move()`, §5.1). A sparse hash
map keyed by chunk coordinates holds the chunks that exist. The player starts
in the chunk at the origin — the classic screen, behaving as it always has —
and can travel in any direction without limit. New chunks are created empty
the first time something reaches them.

This is a storage / activation / composition layer around the existing
engine, not a rewrite of the engine's insides. Every element's update code,
every fixed array inside `Simulation`, and the per-chunk save machinery are
upstream code running unchanged. The price of that choice, and exactly where
it is paid, is listed in §9 (approximations). The alternative — rewriting
every element to index sparse structures — would have meant re-proving
235,000 lines of element behaviour; this design keeps the engine's behaviour
intact inside a chunk and defines explicit, tested treatments for the seams
between chunks.

## 2. Coordinates and chunk keying

- **World cell coordinates** are signed 32-bit integers (x, y). The world is
  therefore ±2.1 billion cells on each axis — about ±3.5 million chunks.
  "Infinite" means: no edge exists anywhere a player can reach; the
  coordinate limit is documented here rather than hidden.
- **Chunk key** = (cx, cy), where cx = floor_div(wx, 604),
  cy = floor_div(wy, 376) (floor division, so negative coordinates key
  correctly). Local cell = (wx − 604·cx + 4, wy − 376·cy + 4) ∈
  [4,608)×[4,380) — always an *interior* cell (see §12 item 7 for the
  v100.2.1 change from the original full-screen pitch). The single
  conversion is `ChunkWorld::LocalOf` / `WorldOf`. Keys are packed
  into one int64 for the unordered_map.
- **Chunk size** = exactly one classic screen, 612×384, of which the
  interior 604×376 cells are world cells. Reasons: one chunk is
  one `Simulation` with zero engine changes; chunk borders fall exactly on
  air-cell borders (604 = 151·4, 376 = 94·4), so the air grids of two
  neighbouring chunks meet cell-to-cell with no resampling; the starting
  chunk *is* the classic world, which gives existing scenes and tests a
  home; and a chunk is the unit the existing `Simulation::Save` /
  `Simulation::Load` machinery already serialises (see §8).
- The **view transform** keeps world offsets as integers end-to-end. The
  phase-1 (v100.1.4) pipeline converts a pointer to *frame* coordinates in
  float (small numbers, exact enough), then the integer camera offset is
  added to get world coordinates — float precision never touches large
  world values. Cell precision is therefore exact at any distance from the
  origin.

## 3. Chunk lifecycle

A chunk is in exactly one of three states:

- **Absent** — never created, or created and later found completely empty
  and dropped. Absent chunks cost nothing and behave as empty space.
- **Resident** — a live `Simulation` instance exists. Resident chunks are
  the only ones that can change.
- **Sleeping** — no live instance; the chunk's full state is held as a
  serialised snapshot (the chunk's own `GameSave`, §8) in memory, and in
  the world save file when the world is saved. Sleeping chunks do not
  simulate. Waking one is `Simulation::Load` from its snapshot.

Transitions:

- **Allocate on first write.** Any edit, handover, or coupling that would
  put matter into an absent chunk creates it (resident, empty) first.
  Merely looking at empty space does not allocate.
- **Residency set.** The chunks intersecting the camera window, plus their
  8-neighbourhood, are kept resident (the *active box*). At most
  2×2 chunks intersect the window at the original full-screen pitch;
  under the interior pitch (v100.2.1, §12 item 7) a misaligned window
  can touch 3×3, so the box can reach 5×5 in rare alignments.
- **Sleep.** A resident chunk leaves the active box → it becomes a sleep
  candidate. It actually sleeps when it has shown no activity (particle
  motion, temperature change, handover, edit) for 600 ticks, so a scene the
  player just left keeps simulating briefly and a fire near a border is not
  frozen mid-spread the instant the camera moves. Sleeping serialises the
  chunk and frees the instance.
- **Budgets (hard, visible — see §7).** At most 16 resident chunks. If
  allocation would exceed that, the least-recently-active resident chunk
  outside the active box is force-slept first; the active box itself is
  never force-slept.

Per-instance memory is dominated by the fixed particle array
(235,008 `Particle`s); the resident cap exists because of it. The cap and
the measured instance size are stated in CHANGES.md for the release.

## 4. Simulation order

Each tick, the world ticks every resident chunk once, in a deterministic
order (sorted by cy, then cx), then performs the seam exchanges of §5.
Consequences, stated plainly:

- Inside a chunk, a tick is exactly the classic tick.
- An interaction that crosses a seam resolves at best one tick later than
  it would inside one chunk, because the neighbour has already ticked (or
  is about to) when the exchange happens. This is the iteration-order
  approximation §9 refers to; behaviour parity inside the starting region
  is approximate, never bit-exact, once anything crosses its borders.

## 5. The seams — what crosses a chunk border, and how

Chunk borders are **soft**: they are not walls, not void, not wrap. Each
crossing mechanism is explicit:

### 5.1 Particles (pmap) and photons (photons)

Element movement code inside a chunk sees the chunk's own arrays, so a
particle cannot walk itself across a border mid-update. The crossing is
hooked at the one place the engine itself decides a particle leaves the
grid — a fact established during implementation, correcting this note's
original assumption: **the classic engine kills every particle that is
in, or whose move ends in, the outer CELL-wide (4-cell) frame, on every
tick, in every edge mode** (`SimulationImpl::UpdateParticles`' "kill a
particle off screen" check, and the matching check in
`Simulation::move()`). Particles never rest in the border frame for a
post-tick scan to find. The shipped mechanism is therefore:

- `Simulation::move()` carries a chunk-world branch (the port's one
  change inside the engine's movement code, marked `[port]`): when the
  owning sim belongs to the chunked world and a move would end in the
  frame, the particle is **not** killed. It stays in the cell the move
  started from, and the move is recorded as a *seam crossing* with its
  intended target translated into the neighbour's coordinates
  (`Simulation::SeamCrossing`). Moves refused only because their
  target holds a halo ghost (§12 item 10) are recorded too — as
  blocked crossings, or as swap crossings when the mover could have
  displaced the ghost's real particle. After every chunk has ticked,
  the world resolves the crossings at a barrier
  (`ChunkWorld::ProcessCrossings`), in deterministic (cy, cx) chunk
  order and record order, in passes to a fixpoint: a record whose
  particle is still the particle that recorded it (same slot, type
  and origin cell) is placed at its intended target if that cell is
  free in the neighbour's post-tick state; a swap crossing whose
  target still holds a displaceable particle exchanges the two
  particles across the seam; anything else leaves the particle where
  it is, to retry next tick like a blocked interior move. The full
  particle state (type, temperature, velocity, life, ctype, tmp
  fields, decoration colour) is preserved, and the particle is
  registered in the neighbour's pmap (or photons map, for energy
  particles). Stickmen and fighters never migrate; they stay at the
  seam's interior edge. (Through v100.2.5 the mechanism instead
  clamped the mover into the last interior cell and drained a
  post-tick *escape* queue; §12 item 13 records why that made seams
  into walls for flowing powders and what replaced it.)
- A slower path covers particles that find themselves in the frame by
  other means (element reactions, direct position writes): before each
  tick round, the world scans the whole frame band, and a frame particle
  still moving outward is handed over the same way. A frame particle
  that is *not* moving outward dies in the frame during the tick,
  exactly as it would at the edge of the classic fixed world.
- If the neighbour chunk is absent, it is allocated (matter has
  arrived); if it is sleeping, it is woken. If the neighbour is full
  (235,008 particles) or the target cell is occupied at the barrier,
  the particle stays where it is and the refusal is counted (§7) —
  matter is never silently deleted by a crossing.
- Known limit: a crossing is recorded when a move ends in the frame
  or is refused against a halo ghost. A particle whose step is
  stopped short of the frame by an obstacle inside its own chunk
  behaves exactly as it would inside one chunk (it piles against the
  obstacle). Crossings resolve after the tick in which they were
  attempted — the same tick's end, against post-tick state — which
  is inside the §4 "up to one tick late" bound; the one sampling
  difference from a single grid is that the barrier sees the
  target's end-of-tick state rather than the state at the mover's
  own update moment (§12 item 13).

### 5.2 Heat

Conductive contact between two particles on opposite sides of a seam
cannot happen inside either chunk's update. The world performs it instead:
after each tick, for every pair of facing *living-surface* cells across a
seam — the last interior column of one chunk (XRES−CELL−1) and the first
interior column of the next (CELL), since the frame cells between them
cannot hold live particles (§5.1) — if both hold particles, their
temperatures are set to the same heat-capacity-weighted equilibrium the
engine computes between adjacent particles. The ambient-heat grid (`hv`)
is seam-relaxed like air (§5.3). Heat therefore flows across seams, and
fuel on the far side is heated by the engine's own rules from there; the
verification suite asserts the cross-seam temperature movement directly.

### 5.3 Air: pressure and velocity (pv, vx, vy, fvx, fvy) and ambient heat

Global whole-map air diffusion cannot exist in an unbounded world; each
chunk runs the upstream air solver over its own 153×96 grid. Upstream's
solver treats the grid edge as a boundary; left alone, every chunk border
would act as a wall to airflow. The world's seam treatment, applied after
each tick between every pair of horizontally or vertically adjacent
resident chunks, is a bounded relaxation on the two air-cell columns (or
rows) facing the seam:

- pressure `pv`: both cells are set to their mean;
- velocity: the components are averaged pairwise (the face velocity across
  a seam is thus single-valued, which is what keeps pressure from
  accumulating at seams);
- fan velocity (`fvx`, `fvy`) and ambient heat (`hv`): averaged the same
  way.

Averaging is a convex combination: it cannot create energy or overshoot,
so seams cannot make pressure explode; they can only diffuse it, which is
the documented approximation — air crosses seams by relaxation, one tick
behind, and large pressure systems spanning many chunks equalise more
slowly than they would in one grid. A sleeping or absent neighbour means
no exchange: the border behaves as the classic edge does until the
neighbour exists and wakes.

### 5.4 Newtonian gravity

The gravity grid (`grav` mass/mask/force planes) and its FFT solver are
per-chunk, unchanged. Gravity sources act only within their own chunk.
A massive object in one chunk does not attract particles in the next.
Documented in §9; at the origin this matches classic behaviour everywhere
except within one chunk-width of the starting screen's borders.

### 5.5 Walls (bmap / emap)

Walls are per-chunk data with no cross-chunk semantics to preserve: a wall
drawn on a border cell is a wall in that chunk, full stop. Wall *tools*
route per point like particle tools (§6), so a wall line drawn across a
seam lands in both chunks.

### 5.6 What replaces the world edge

Nothing — that is the point. The classic `edgeMode` (void / wrap / solid)
described what the border of the world did. In the chunked world there is
no world border: the engine's frame handling (which is in fact
edge-mode-independent — the frame kills in every mode) is intercepted by
the §5.1 crossing mechanism wherever a neighbour exists or can be
allocated, and chunk simulations keep the default `EDGE_VOID` setting.
`edgeMode` survives as a stored setting but has no effect in the chunked
world; the one visible consequence is at a *sleeping* frontier: matter
reaching the border of the known world allocates the next chunk rather
than meeting an edge, so even the frontier is soft.

## 6. Positioned entities

- **Signs** live in their chunk's `signs` vector with chunk-local
  coordinates, are rendered when their chunk is rendered, and are edited
  when their chunk is the focus chunk (§7). A sign's world position is its
  chunk key plus its local position; nothing about the sign format changes.
- **Stickmen / fighters** (`player`, `player2`, `fighters` state) belong to
  the chunk that spawned them. STKM/FIGH particles are **excluded from
  handover**: a stickman treats a seam as an edge. Its player state can
  therefore never be stranded in a different chunk from its particle.
  Documented in §9.
- **Portals and wireless channels** (`portalp`, `wireless`) are per-chunk
  state. Portal pairs link only within one chunk. Documented in §9.
- **Game of Life state** (`gol` grid) is per-chunk; GoL patterns do not
  propagate across seams. Documented in §9.

## 7. Focus chunk, budgets, and honesty about freezing

Upstream code everywhere expects one `Simulation`. The world therefore
maintains a **focus chunk**: the chunk containing the camera window's
centre. `GameModel`'s simulation pointer is the focus chunk's instance, so
the HUD sample, Lua, snapshots/undo, and every read path see the focus
chunk — undo restores the focus chunk only. Editing tools do *not* go
through the focus pointer: the controller's editing entry points translate
frame coordinates to world coordinates and call the world's editing
facade, which splits every stroke by chunk:

- brush strokes and wall/deco painting: applied per brush point, each
  point routed to its chunk's instance at local coordinates;
- lines and boxes: rasterised in world coordinates, applied per point;
- flood fill: runs inside the chunk it starts in and does not cross seams
  (a fill is a recursive walk of one chunk's pmap);
- everything else (property tools with a radius, sampling) applies the
  same per-point routing where the upstream tool is point-based; a tool
  that is not point-based operates on the focus chunk. §9 lists this.

**Budgets, surfaced, never silent:**

- Resident chunks: hard cap 16 (§3); force-sleeps are counted.
- Per-chunk particles: the classic 235,008 cap, unchanged; handover
  refusals due to a full neighbour are counted.
- When any budget bites — a force-sleep, a refused handover, a sleeping
  chunk skipped by a tick — a line is printed to the console/log and the
  counters are included in the world's diagnostics, which the debug HUD
  shows (chunks resident / sleeping, total particles) where the HUD text
  is assembled. Freezing is therefore always visible behaviour with a
  stated cause, never a mystery slowdown.

## 8. Rendering the visible window

The camera window is the classic 612×384 sim area of the frame, positioned
in the world by an integer offset (the camera). The frame is assembled
from chunks first, then presented through the plain base transform; the
sim view zoom (v100.2.1) is applied inside the assembly's final step,
where the assembled sim area is sampled into the frame — the UI around
it is never scaled (see §12 item 8).

Assembly, per frame: for each chunk intersecting the window (up to
3×3 under the interior pitch), the renderer renders that chunk's
instance into its frame, and the intersection of the chunk's
*interior* rectangle with the window is copied into the output frame
at its window offset — chunks butt directly against each other, with
no frame cells anywhere in the picture (§12 item 7). Signs, walls,
particles, air displays — everything the renderer draws from a
simulation — therefore appear for every visible chunk.
Renderer accumulation state (fire glow, persistent display modes,
gravitational lensing) is shared across the per-chunk passes, so those
display modes are approximate across seams; the plain display modes are
exact. Threaded rendering is disabled once the world has more than one
chunk (the renderer thread holds one simulation; the composite pass runs
on the main thread).

## 9. Approximations vs the fixed-grid engine (the honest list)

1. **Air** crosses seams by per-tick relaxation (§5.3), not by one global
   solve. Slower equalisation across many chunks; no explosion, by
   construction.
2. **Cross-chunk interactions resolve one tick late** (§4); chunk tick
   order is fixed (cy, cx), not the classic single scan.
3. **Fast photons may die at seams** (§5.1).
4. **Newtonian gravity does not cross chunk borders** (§5.4).
5. **Stickmen do not migrate**; portals/wireless and GoL are per-chunk
   (§6).
6. **Flood fill stops at seams**; non-point-based tools act on the focus
   chunk; undo covers the focus chunk (§7).
7. **Display accumulation modes** (fire glow blending, persistent,
   lensing) are approximate across seams (§8).
8. Behaviour parity inside the starting region is therefore **approximate**
   — identical until something interacts with a border, and close (one
   tick of latency) thereafter. It is never claimed to be bit-parity.

## 10. Saves

- **New format.** A world save is a container: magic `TPTW`, a format
  version, world metadata (camera position, tick count), then for every
  existing chunk — resident chunks serialised live, sleeping chunks from
  their snapshots — its key and its chunk snapshot (the upstream OPS
  serialisation of that chunk, via `Simulation::Save` /
  `GameSave::serialiseOPS`, including pressure and ambient heat). World
  saves are written with the extension **`.ptw`**.
- **Desktop saves cannot represent an infinite world** and are not
  extended. Instead, **import-at-origin is implemented**: loading a
  standard `.cps` / `.stm` starts a fresh world (opening a save
  replaces the current scene, as in the classic game) and places its
  contents into the origin chunk at block offset (0, 0), using the
  existing `Simulation::Load`. Saving afterwards writes the world
  format.
- Loading a `.ptw` rebuilds the chunk map; chunks load as sleeping
  snapshots except the active box around the saved camera, which wakes.

## 11. Verification (automated, in the repo)

A headless test program (`chunk_tests`, built from the simulation library
plus the world code, run on a Linux CI job and locally) checks:

1. chunk allocate / sleep / wake round-trip preserves contents;
2. world save → load round-trip of a scene spanning three chunks is
   exact for particles (type, cell, temperature, compared as sorted
   multisets per chunk); walls, pressure and ambient heat ride the same
   per-chunk OPS serialisation but are not separately fingerprinted;
3. a particle with velocity toward a seam crosses into the neighbour
   chunk, and total particle count across both chunks is conserved —
   checked both by calling the handover directly and through the full
   tick path (the seam-crossing mechanism of §5.1);
4. heat crosses a seam: the conduction step moves the facing
   living-surface particles' temperatures toward their equilibrium
   (hot side cools, cold side warms, gap closes);
5. air coupling: one relaxation pass moves pressure across a seam
   (asserted directly), and a pressurised chunk ticked 200 times next
   to an empty one keeps every pressure value in both chunks finite
   and bounded;
6. origin regression: in a lone origin chunk, sand falls and its count
   is conserved;
7. (v100.2.1) interior tiling: the world → local conversion maps every
   probed world cell to an interior cell, round-trips exactly, and
   keeps world adjacency as local adjacency across seams (no gap, no
   overlap) — the property that rules out black bands in the
   composited picture; and content created at the two world cells
   facing each other across a seam lands in the facing interior
   columns and is conserved while ticking.

A second test mode (`chunk_tests flux`, run as its own CI step because
it takes minutes) covers the flowing regime the list above cannot see
(§12 item 13): a sustained sand pour across a vertical seam and a sand
block spreading at a four-chunk corner, each paired with the identical
scene in one standalone simulation as a seamless control, comparing
cross-seam flux, crossing latency (raw and wait-only), per-column
profiles and side totals, with exact conservation in both scenes.

The iOS CI job remains the compile gate for the whole game, integration
code included.

## 12. Deviations from this note

Recorded during implementation (port v100.2.0):

1. **The engine is not quite unmodified, and the handover is not a
   post-tick border scan.** This note originally assumed particles rest
   in border cells and can be scanned after each tick. The upstream
   engine in fact kills every particle in — or moving into — the outer
   CELL-wide frame, every tick, in every edge mode (§5.1). The shipped
   mechanism therefore hooks `Simulation::move()` (one `[port]` branch,
   inert unless the sim belongs to the world) to record seam escapes,
   drained by the world immediately after the source chunk's tick, plus
   a pre-tick rescue scan of the frame band. §5.1 and §1 were rewritten
   to describe the shipped mechanism.
2. **Heat conduction pairs living-surface cells, not border cells**
   (frame cells cannot hold live particles): column XRES−CELL−1 with
   column CELL (§5.2).
3. **Looking allocates.** §3 said merely looking at empty space does
   not allocate; the shipped `SetActiveBox` allocates empty chunks for
   the camera window itself (at most 2×2 at the original pitch; up to
   3×3 under the interior pitch, §12 item 7) so the composited view is
   always complete. Absent *neighbour* chunks still stay absent until
   written to, and empty window chunks are dropped again once idle and
   out of the box.
4. **Verification scope.** The suite asserts cross-seam heat
   *conduction*, not a full fuel-ignition scenario, and fingerprints
   particles (not walls/pressure) in the save round-trip (§11).
5. **Undo/redo covers the focus chunk only** (it is upstream's
   per-simulation snapshot machinery, unchanged), as §9 anticipated;
   stamps stamp across seams per intersecting chunk, while the
   stamp *capture* (copy/cut region) reads the focus chunk only.
6. **Lua graphics handlers** (`sim graphics` events drawn in
   `BeforeSimDraw`) draw against the focus chunk; in a multi-chunk
   view their output can be overdrawn by the compositing of the other
   chunks. Lua simulation access remains focus-chunk (§7).

Recorded for port v100.2.1 (fourth device test):

7. **Chunks tile by their interior, not at the full classic pitch.**
   As shipped in v100.2.0, §2 keyed chunks at 612×384 and §8
   composited each chunk's full frame at that pitch. But the engine
   keeps every frame cell dead (§5.1), so every seam displayed the
   two chunks' frames side by side — a band of 8 permanently black
   cells at every chunk boundary, exactly as the device test showed.
   The pitch is now the interior size (604×376), the world → local
   conversion (`ChunkWorld::LocalOf`) names interior cells only, and
   compositing copies interior rectangles only, so the world reads
   as one continuous surface. Everything that converts between world
   and local (tool routing, sampling, stamp placement) goes through
   the same conversion. Seam handovers needed no change — their
   translations were already interior-consistent, and the test suite
   now proves the tiling properties directly (interior-only mapping,
   round-trip, adjacency with no gap or overlap across seams, seam
   content conserved). Cross-seam air relaxation now pairs the
   world-adjacent interior air columns (block columns 151 ↔ 1)
   instead of the frame columns, which were the adjacent pair only
   under the old pitch; heat already paired the living surfaces.
   Consequences: the window can touch 3×3 chunks, so the active box
   can reach 5×5 in rare alignments and the resident budget yields
   to the box there; the origin-view single-sim fast path is gone
   (even the origin window spans up to four chunks now); `TPTW`
   saves are written as format version 2, with version 1 still
   loading (chunk contents identical; the stored camera is
   interpreted under the new tiling).
8. **The view zoom moved from the presentation transform into the
   frame assembly.** v100.1.4 implemented pinch zoom as a camera
   over the SDL present transform (this note's §8 originally
   described it as sitting on top of the assembly); on device that
   scaled the whole screen — bottom bar, tool strip and menus along
   with the sim. The view now lives in `GameModel` and is applied
   where the assembled sim area is sampled into the frame
   (`GameView::OnDraw`); pointer conversion is its exact inverse
   inside the sim rect only (`GameModel::ViewToSimPoint` via
   `GameController::PointTranslate`), UI points are never converted,
   and the renderer state is back to the v100.1.3 base transform at
   all times.

Recorded for port v100.2.3 (sixth device test):

9. **The seam clamp must refuse an occupied edge cell.** The §5.1
   mechanism clamps a particle whose move ends in the frame to the
   last interior cell and registers it there. As shipped through
   v100.2.2 it registered the mover unconditionally, overwriting
   the particle-map entry of any particle already holding that
   cell and orphaning it (present in the particle list, absent
   from the map). Where content rests against a seam the seam
   column corrupted — a hole in a floor slab spanning the seam,
   sand tunnelling through it, a groove in a settling pile — which
   rendered as a one-cell black bar at the seam even after item 7
   removed the tiling band. The clamp now treats an occupied last
   interior cell as a wall (the particle stays in its origin cell,
   no escape is recorded); the free-cell path is unchanged. The
   compositing loop was also extracted, unchanged, from
   `GameView::RenderSimulation` into
   `Renderer::RenderChunkedWorld` so the test suite composites
   through the production path: it proves the composed frame
   pixel-identical to the chunks' own renders, the seam columns
   black-free under a full fill and under the view zoom sampler,
   the floor/pour invariants above, and four-direction seam flow.

Recorded for port v100.2.4 (seventh device test):

10. **Each chunk now ticks against a halo of its neighbours, not
   against empty space.** Through v100.2.3 the handover machinery
   (§5.1) moved particles between chunks only *after* a tick, so
   during the tick a chunk's frame read as void: particles at a
   seam piled, spread, fell, displaced and reacted as if the seam
   were a soft wall, and the air update damped toward its edge
   values at blocks that are living interior blocks under the
   interior tiling (block 1 and the last interior block), putting a
   pressure sink at every seam. On device, an expanding cloud at a
   4-chunk corner grew a vivid cross. The §5 exchanges are
   unchanged, but `ChunkWorld::TickAll` now wraps each chunk's
   tick: before `BeforeSim`, the frame's air/heat block values are
   copied from the world-adjacent blocks of the neighbouring
   chunks (and the air update's edge damping is skipped for world
   chunks — its blocks are interior now); after `BeforeSim` —
   whose particle-map rebuild would erase them — ghost copies of
   the neighbours' facing interior particle band are installed in
   the frame cells, in particle slots the allocator cannot hand
   out (`Simulation::haloBase`, `Parts::allocCeiling`); after the
   tick both are removed again, so nothing outside the tick —
   rendering, tools, saves, snapshots — ever sees a ghost.
   Ghosts are read-only in effect: `[port]` guards in the engine
   drop modifications aimed at them (kills and type changes are
   local no-ops, sparks never replace them), displacement swaps
   against them are refused as against an immovable particle, and
   heat conduction reads them while their own temperature writes
   are dropped with the copy. Moves ending in the frame still
   transfer ownership through the §5.1 escape/handover path,
   unchanged. The pairwise air relaxation and facing-cell heat
   conduction of §5.2/§5.3 are kept: with the halo they relax
   values the tick has already seen, and their equilibrium — the
   state both sides agree on — is a fixed point of the combined
   update, so nothing is double-counted. Honest remainders: a
   ghost is a snapshot, and chunks tick in a fixed order, so a
   neighbour that ticks later in the round is seen as of its last
   tick and one that ticked earlier as of this tick — cross-seam
   effects can still resolve up to one tick late; a displacement
   that would swap two particles across the seam is refused (the
   mover waits, then hands over through §5.1 instead); Newtonian
   gravity remains per-chunk (§5.4); a sleeping or absent
   neighbour still leaves its part of the frame empty. The suite
   gains three tests: a pile-surface test (the seam columns of a
   pile settling across a seam sat 5½ cells below the interior
   surface before, within a cell after), a cloud-continuity test
   in the device scenario (the seam band's population against a
   seamless control run), and a busy-world conservation test (the
   empty-frame build lost particles at seams in this scenario;
   the halo build conserves exactly over 300 ticks and its TPTW
   round-trip is exact).

Recorded for port v100.2.5:

11. **The tick is phased, and the per-chunk phases run in
    parallel.** Through v100.2.4, `TickAll` ticked chunks one at a
    time in (cy, cx) order, each chunk running the full
    halo → BeforeSim → update → drain sequence before the next
    began. v100.2.5 restructures the same operations into
    barrier-separated phases across all resident chunks — halo
    field copies, then every `BeforeSim`, then halo particle
    installs, then every particle update (halo removed and
    `AfterSim` inside the same phase), then the escape drain,
    seam exchange and residency sequentially as before — and the
    per-chunk phases run on a thread pool. Every cross-chunk read
    happens where the source state is fully written, so the result
    is independent of thread scheduling; the suite proves it with
    a determinism test (identical worlds at 1 and 4 threads end
    bitwise identical after 300 ticks, air included). Two ordering
    consequences, both inside the §9 "up to one tick late" bound:
    halo snapshots are now uniformly post-`BeforeSim` (the serial
    order mixed a neighbour's pre- and post-tick states depending
    on tick order), and escapes drain after all chunks have ticked
    rather than after each chunk. A chunk that provably ticks to
    itself — no particles, no pending EMP trigger, no Newtonian
    gravity, air exactly at its fixed point — skips its tick until
    a handover, tool write or seam exchange touches it; broader
    settled-chunk throttling and air skipping were considered and
    rejected as behaviour changes, not optimisations. A
    deterministic-seed hook (`ChunkWorld::SetRngSeedBase`, never
    set by the game) exists because upstream seeds each simulation
    from `time(nullptr)` — including chunks spawned mid-run — which
    otherwise makes exact replay comparisons impossible.

12. **Standard mode: the world is optional.** The chunked world
    remains the default, but Options can switch it off, in which
    case `GameModel` runs a single standalone `Simulation` — the
    classic 612×384 screen — through the pre-v100.2.0 paths
    (single-sim tick, classic render, `.cps` saves, upstream edge
    rules). Switching starts the selected world fresh; settings
    carry over, particles and undo history do not; the choice
    persists as the `World.InfiniteMode` preference. Nothing in
    §§1–11 changes: the world object still exists in standard
    mode, it is simply not ticked, rendered or saved until the
    user switches back (which also starts it fresh) or opens a
    `.ptw`, which switches and loads.

Recorded for port v100.2.6 (eighth device test):

13. **Seam crossings replace the clamp-and-escape transfer; the
    §5.1 mechanism is rewritten.** On device, v100.2.5 still failed
    the user's original scenario: sand spread at a four-chunk
    corner piled against one seam as if against a wall — a solid,
    straight-edged band on the seam line — and took about a second
    (~60 ticks) to fall from one chunk into the next. The green
    suite could not see it: its seam scenes were a static settling
    pile (seam flux ≈ 0 by construction) and a low-density
    expanding cloud (target cells at the seam almost always free),
    so neither ran a sustained dense flux across a seam. New
    flowing-regime tests (a one-sided sand pour across a vertical
    seam, and the corner spread, each against the identical scene
    in a standalone simulation) reproduced the failure exactly:
    seam flux 0.09–0.12 grains/tick against the control's
    0.26–0.34, half the grains that reached the seam never crossing
    (control: a tenth), and a final profile with the west columns
    full right up to the seam and the east columns starved.
    v100.2.4 fails identically, so the cause is the
    halo/handover design itself, not the v100.2.5 phase
    restructure. Instrumented counts named the mechanism: in a
    460-tick pour, the `Simulation::move()` frame branch refused
    ~3,000 crossings at its *staging* step — a move ending in the
    frame was clamped into the last interior cell and recorded as
    an escape only if that cell was free, but for the diagonal
    moves powders actually make, the staging cell is a cell the
    grain never intended to enter (same column, target row), and
    in a dense pile it is almost always occupied, so the intended
    target was never even consulted; only ~150 escapes were
    recorded. Most of the rest were refused against halo ghosts:
    interior-equivalent per attempt, but a ghost freezes its cell
    for the whole tick, so the occupant moving away later in the
    same tick never frees the target, and there was no retry. The
    post-tick drain itself was innocent (0 refusals on recorded
    escapes): a grain crossed only on a tick where its diagonal
    target was ghost-free AND the staging cell was free AND the
    drain target was free — the conjunction is the ~1 s leak.
    The fix removes the staging step and the drain. A move ending
    in the frame now records a *seam crossing* carrying the
    intended target (translated into neighbour coordinates) and
    leaves the particle in its origin cell; a move refused against
    a ghost records a blocked crossing, or a swap crossing when
    the mover could have displaced the ghost's particle. After
    every chunk has ticked, `ChunkWorld::ProcessCrossings`
    resolves the records against the neighbours' live post-tick
    state, in (cy, cx) chunk order and record order, in passes to
    a fixpoint (bounded at 8): free target → placed; swap record
    with a still-displaceable occupant → the two particles change
    places across the seam (the cross-seam form of `try_move`'s
    displacement swap); otherwise the particle stays and retries
    next tick, like a blocked interior move. True write-through
    during the tick was the alternative: it would need cross-chunk
    writes inside the parallel phases, breaking the
    thread-count-independent determinism §12 item 11 guarantees,
    for a benefit the barrier already provides — a crossing
    resolves at the end of the same tick it was attempted, against
    a state no staler than an interior move's target ever gets.
    The one honest remainder: the barrier samples the target's
    end-of-tick state, where an interior move samples it at the
    mover's own update moment, so a target that is freed and
    refilled within one tick reads as occupied at a seam and free
    at some interior moments. Measured after the fix (same tests,
    same seeds): flux 0.39–0.44 vs the control's 0.25–0.30, median
    crossing latency 2–3 ticks vs 2, grains never crossing
    0.11–0.13 vs 0.12, the east side receiving *more* than the
    control's share (L/R ≈ 305/145 vs ≈ 345/105), the corner
    spread statistically identical to its control, and exact
    conservation everywhere. The latency tail needs one honest
    qualification: the raw clock (first reaching the seam-adjacent
    column → being across) shows p95 21–33 in the world vs 5–6 in
    the control, but decomposed, the gap is descent time along
    the pile face — in the control a grain crosses the imaginary
    line mid-face at whatever height it steps east, while at a
    real seam the same face steps are crossings; counting only
    ticks where the grain did not descend (waiting, not travel),
    p95 is 4–7 vs the control's 3 and the median is 1 in both.
    The flux tests gate on the wait-only p95 and print both.
    Three older assertions counted `handovers` as proof that
    particles cross seams; move-driven transfers are crossings
    now (the counter keeps the pre-tick frame rescue only), so
    those assertions count all transfer kinds — the behaviour
    they verify is unchanged. The corner test's original
    within-scene band-vs-interior check was also replaced: it
    failed the seamless control identically (band 3.2 vs interior
    19.9 — the band averages the seam columns unconditionally
    while the interior mean only averages tall columns), so the
    band is now compared against the control's band.
