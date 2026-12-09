// [port] Headless checks for the chunked infinite world (port v100.2.0,
// docs/INFINITE-DESIGN.md section 11). Run with `meson test` in a build
// configured with -Dchunk_tests=true, or execute the binary directly;
// exit code 0 means every check passed.
//
// These tests drive ChunkWorld exactly the way the game does (WriteSim
// for edits, SetActiveBox + TickAll per frame) and assert the properties
// the design promises: allocation on write, sleep/wake fidelity, exact
// world save/load round-trips, particle handovers across seams with the
// count conserved, heat conduction across seams, air relaxation that
// cannot explode, and a lone-origin-chunk regression (sand still falls).

#include "simulation/ChunkWorld.h"
#include "client/GameSave.h"
#include "prefs/Prefs.h"
#include "simulation/Simulation.h"
#include "simulation/SimulationData.h"
#include "simulation/ElementClasses.h"
#include "graphics/Renderer.h"
#include "graphics/RendererFrame.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>
#include <vector>

static int failures = 0;
static int checks = 0;

#define CHECK(cond, msg) do { \
		checks++; \
		if (!(cond)) { \
			failures++; \
			std::printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
		} \
	} while (0)

static int CountType(Simulation *sim, int type)
{
	int n = 0;
	for (int i = 0; i < sim->parts.active; i++)
	{
		if (sim->parts.data[i].type == type)
			n++;
	}
	return n;
}

static int TotalParticles(ChunkWorld &world)
{
	int n = 0;
	for (auto &[cx, cy] : world.AllChunkKeys())
	{
		if (auto *sim = world.ResidentSim(cx, cy))
			n += sim->NUM_PARTS;
	}
	return n;
}

// A comparable fingerprint of one chunk's particles: (type, cell x, cell
// y, temperature in whole degrees), sorted. Save/load may reorder the
// particle list but must not change this multiset.
static std::vector<std::tuple<int, int, int, int>> Fingerprint(Simulation *sim)
{
	std::vector<std::tuple<int, int, int, int>> out;
	for (int i = 0; i < sim->parts.active; i++)
	{
		auto &p = sim->parts.data[i];
		if (!p.type)
			continue;
		out.emplace_back(p.type, int(p.x), int(p.y), int(p.temp));
	}
	std::sort(out.begin(), out.end());
	return out;
}

static void TestAllocSleepWake()
{
	ChunkWorld world;
	world.Reset();
	CHECK(world.ChunkCount() == 1, "reset world has exactly the origin chunk");
	CHECK(world.ResidentSim(0, 0) != nullptr, "origin chunk is resident");

	// Allocation on write, far from the origin (including negatives).
	auto *far = world.WriteSim(3, -2);
	CHECK(far != nullptr && world.ChunkCount() == 2, "write allocates a new chunk");
	for (int i = 0; i < 5; i++)
		CHECK(far->create_part(-1, 100 + i, 100, PT_DMND) >= 0, "create diamond in far chunk");

	// An empty chunk outside the active box is dropped once idle.
	world.WriteSim(5, 5);
	CHECK(world.ChunkCount() == 3, "second write allocates another chunk");
	world.SetActiveBox({ 0, 0 });
	world.TickAll(); // establishes activity checksums
	world.SetTickCount(world.GetTickCount() + ChunkWorld::SleepAfterTicks + 10);
	world.TickAll();
	CHECK(!world.HasChunk(5, 5), "empty idle chunk outside the box is dropped");
	CHECK(world.HasChunk(3, -2) && !world.IsResident(3, -2), "non-empty idle chunk sleeps instead of dropping");

	// Waking restores the particles exactly.
	auto *woken = world.WriteSim(3, -2);
	CHECK(woken != nullptr && world.IsResident(3, -2), "sleeping chunk wakes on write");
	CHECK(CountType(woken, PT_DMND) == 5, "woken chunk kept its particles");
}

static void TestSaveLoadRoundTrip()
{
	ChunkWorld world;
	world.Reset();
	auto *origin = world.FocusSim({ 0, 0 });
	origin->create_part(-1, 10, 10, PT_DUST);
	origin->create_part(-1, 11, 10, PT_DUST);
	auto *east = world.WriteSim(1, 0);
	east->create_part(-1, 0, 200, PT_WATR);
	east->create_part(-1, 5, 200, PT_SAND);
	auto *southWest = world.WriteSim(-1, 2);
	int id = southWest->create_part(-1, 300, 50, PT_METL);
	CHECK(id >= 0, "create metal in negative chunk");
	southWest->parts.data[id].temp = 500.0f;

	auto beforeOrigin = Fingerprint(origin);
	auto beforeEast = Fingerprint(east);
	auto beforeSW = Fingerprint(southWest);

	auto data = world.Serialise({ 1234, -384 });
	CHECK(data.size() > 4 && data[0] == 'T' && data[1] == 'P' && data[2] == 'T' && data[3] == 'W', "world serialises with TPTW magic");

	ChunkWorld loaded;
	Vec2<int> camOut = { 0, 0 };
	CHECK(loaded.Deserialise(data, camOut), "world deserialises");
	CHECK(camOut.X == 1234 && camOut.Y == -384, "camera survives the round trip exactly");
	CHECK(loaded.ChunkCount() == 3, "all chunks survive the round trip");
	// Deserialised chunks start out sleeping; wake each to inspect it.
	CHECK(Fingerprint(loaded.WriteSim(0, 0)) == beforeOrigin, "origin chunk particles exact after round trip");
	CHECK(Fingerprint(loaded.WriteSim(1, 0)) == beforeEast, "east chunk particles exact after round trip");
	CHECK(Fingerprint(loaded.WriteSim(-1, 2)) == beforeSW, "negative chunk particles exact after round trip");

	ChunkWorld junk;
	Vec2<int> dummy = { 0, 0 };
	CHECK(!junk.Deserialise({ 'N', 'O', 'P', 'E' }, dummy), "bad magic is rejected");
}

static void TestHandover()
{
	ChunkWorld world;
	world.Reset();
	auto *west = world.FocusSim({ 0, 0 });
	world.WriteSim(1, 0);
	int id = west->create_part(-1, XRES - 1, 100, PT_DUST);
	CHECK(id >= 0, "create dust at the seam");
	west->parts.data[id].vx = 2.0f;
	int before = TotalParticles(world);
	world.DoHandovers();
	CHECK(TotalParticles(world) == before, "handover conserves the particle count");
	CHECK(CountType(world.ResidentSim(1, 0), PT_DUST) == 1, "particle arrived in the eastern chunk");
	CHECK(CountType(west, PT_DUST) == 0, "particle left the western chunk");
	CHECK(world.GetDiagnostics().handovers >= 1, "handover is counted in diagnostics");

	// And through the full tick path: a fast particle crosses on its own.
	ChunkWorld world2;
	world2.Reset();
	auto *w2 = world2.FocusSim({ 0, 0 });
	world2.WriteSim(1, 0);
	int id2 = w2->create_part(-1, XRES - 30, 40, PT_DUST);
	CHECK(id2 >= 0, "create fast dust");
	w2->parts.data[id2].vx = 8.0f;
	world2.SetActiveBox({ 0, 0 });
	int before2 = TotalParticles(world2);
	for (int t = 0; t < 30; t++)
		world2.TickAll();
	CHECK(TotalParticles(world2) == before2, "ticking conserves particles across the seam");
	{
		// v100.2.6: move-driven transfers are counted as crossings;
		// "handovers" now counts only the pre-tick frame rescue.
		auto &dg = world2.GetDiagnostics();
		CHECK(dg.handovers + dg.crossingsCompleted + dg.crossingsSwapped >= 1, "ticking produced a seam transfer");
	}
}

static void TestHeatCrossesSeam()
{
	ChunkWorld world;
	world.Reset();
	auto *west = world.FocusSim({ 0, 0 });
	auto *east = world.WriteSim(1, 0);
	// The paired cells are the chunks' living surfaces: the last
	// interior column of the west chunk and the first interior column
	// of the east chunk (the outer CELL-wide frame kills particles).
	int hot = west->create_part(-1, XRES - CELL - 1, 200, PT_METL);
	int cold = east->create_part(-1, CELL, 200, PT_METL);
	CHECK(hot >= 0 && cold >= 0, "create border metal pair");
	west->parts.data[hot].temp = 1000.0f;
	east->parts.data[cold].temp = 300.0f;
	for (int i = 0; i < 10; i++)
		world.DoAirAndHeatExchange();
	float coldAfter = east->parts.data[cold].temp;
	float hotAfter = west->parts.data[hot].temp;
	CHECK(coldAfter > 301.0f, "heat conducted across the seam into the cold side");
	CHECK(hotAfter < 999.0f, "hot side cooled by the seam conduction");
	CHECK(std::fabs(hotAfter - coldAfter) < 700.0f, "border pair moved toward equilibrium");
}

static void TestAirSeam()
{
	// Unit level: one relaxation pass moves pressure across the seam.
	// The paired columns are the world-adjacent interior air columns
	// (v100.2.1): the west chunk's last interior air column and the
	// east chunk's first — under the interior tiling those are the
	// two columns that actually face each other in the world.
	ChunkWorld world;
	world.Reset();
	auto *west = world.FocusSim({ 0, 0 });
	auto *east = world.WriteSim(1, 0);
	for (int y = 0; y < YCELLS; y++)
	{
		west->pv[y][XCELLS - 2] = 100.0f;
		east->pv[y][1] = 0.0f;
	}
	world.DoAirAndHeatExchange();
	CHECK(east->pv[YCELLS / 2][1] > 1.0f, "pressure relaxed across the seam");
	CHECK(west->pv[YCELLS / 2][XCELLS - 2] < 99.0f, "high side gave up pressure");

	// Integration level: a pressurised chunk next to an empty one, ticked
	// 200 times, stays finite and bounded (the relaxation is a convex
	// average; combined with the engine's own air solver it must not
	// blow up).
	ChunkWorld world2;
	world2.Reset();
	auto *w2 = world2.FocusSim({ 0, 0 });
	world2.WriteSim(1, 0);
	for (int y = 0; y < YCELLS; y++)
		for (int x = 0; x < XCELLS; x++)
			w2->pv[y][x] = 200.0f;
	world2.SetActiveBox({ 0, 0 });
	for (int t = 0; t < 200; t++)
		world2.TickAll();
	bool finiteBounded = true;
	for (auto &[cx, cy] : world2.AllChunkKeys())
	{
		auto *sim = world2.ResidentSim(cx, cy);
		if (!sim)
			continue;
		for (int y = 0; y < YCELLS; y++)
			for (int x = 0; x < XCELLS; x++)
				if (!std::isfinite(sim->pv[y][x]) || std::fabs(sim->pv[y][x]) > 256.0f)
					finiteBounded = false;
	}
	CHECK(finiteBounded, "air stays finite and bounded after 200 ticks at a seam");
}

static void TestOriginRegression()
{
	ChunkWorld world;
	world.Reset();
	auto *sim = world.FocusSim({ 0, 0 });
	for (int i = 0; i < 10; i++)
		CHECK(sim->create_part(-1, 100 + i, 10, PT_SAND) >= 0, "create sand");
	world.SetActiveBox({ 0, 0 });
	for (int t = 0; t < 60; t++)
		world.TickAll();
	CHECK(CountType(sim, PT_SAND) == 10, "sand count conserved in the lone origin chunk");
	float maxY = 0.0f;
	for (int i = 0; i < sim->parts.active; i++)
		if (sim->parts.data[i].type == PT_SAND)
			maxY = std::max(maxY, sim->parts.data[i].y);
	CHECK(maxY > 100.0f, "sand fell in the lone origin chunk");
}

// [port v100.2.1] Interior tiling: the world -> sim-local conversion
// is the contract the compositor, the tool routing and the sampler
// all share. If it holds — every world cell names an interior cell,
// the mapping round-trips, and horizontally/vertically adjacent
// world cells map to adjacent locals with no gap and no overlap,
// including across seams — then the composited picture cannot have
// a black band at a seam: each world cell is drawn exactly once,
// from the one chunk that owns it, and neighbouring world cells are
// neighbouring pixels. (v100.2.0's full-pitch tiling failed the
// interior half of this: world cells named the chunks' dead frame
// cells, which composite as permanently black bands.)
static void TestInteriorTiling()
{
	CHECK(ChunkWorld::ChunkW == XRES - 2 * CELL, "tiling pitch is the interior width");
	CHECK(ChunkWorld::ChunkH == YRES - 2 * CELL, "tiling pitch is the interior height");
	auto interior = [](Vec2<int> local) {
		return local.X >= CELL && local.X < XRES - CELL && local.Y >= CELL && local.Y < YRES - CELL;
	};
	// Sweep: every x across several seam-adjacent rows, and every y
	// across several seam-adjacent columns, including negative world
	// coordinates. (The mapping is periodic with the pitch, so dense
	// seam bands cover every case the tiling can produce.)
	auto probe = [&](int wx, int wy) {
		auto local = ChunkWorld::LocalOf(wx, wy);
		CHECK(interior(local), "every world cell maps to an interior cell");
		auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
		auto back = ChunkWorld::WorldOf(cx, cy, local.X, local.Y);
		CHECK(back.X == wx && back.Y == wy, "world->local->world round-trips");
		// Adjacency: the next world cell east is either the same
		// chunk's next interior cell or the next chunk's first
		// interior cell — never a jump, never a repeat.
		auto eastLocal = ChunkWorld::LocalOf(wx + 1, wy);
		auto [ecx, ecy] = ChunkWorld::ChunkOf(wx + 1, wy);
		bool eastOk = (ecx == cx && ecy == cy && eastLocal.X == local.X + 1 && eastLocal.Y == local.Y) ||
		              (ecx == cx + 1 && ecy == cy && eastLocal.X == CELL && eastLocal.Y == local.Y);
		CHECK(eastOk, "eastward world adjacency is local adjacency (no gap, no overlap)");
		auto southLocal = ChunkWorld::LocalOf(wx, wy + 1);
		auto [scx, scy] = ChunkWorld::ChunkOf(wx, wy + 1);
		bool southOk = (scx == cx && scy == cy && southLocal.X == local.X && southLocal.Y == local.Y + 1) ||
		               (scx == cx && scy == cy + 1 && southLocal.X == local.X && southLocal.Y == CELL);
		CHECK(southOk, "southward world adjacency is local adjacency (no gap, no overlap)");
	};
	const int rows[] = { -377, -376, -375, -1, 0, 1, 375, 376, 377, 751, 752, 753 };
	for (int wy : rows)
		for (int wx = -1300; wx < 1300; wx++)
			probe(wx, wy);
	const int cols[] = { -605, -604, -603, -1, 0, 1, 603, 604, 605, 1207, 1208, 1209 };
	for (int wx : cols)
		for (int wy = -800; wy < 800; wy++)
			probe(wx, wy);
}

// [port v100.2.1] Content pressed against a seam from both sides:
// particles created through the world conversion at the two world
// cells that face each other across the x = ChunkW seam must land
// in the two chunks' facing interior columns (the last interior
// column of the west chunk, the first of the east chunk — the exact
// columns the compositor draws side by side), and ticking must
// conserve them.
static void TestSeamContent()
{
	ChunkWorld world;
	world.Reset();
	world.FocusSim({ 0, 0 });
	auto *west = world.WriteSim(0, 0);
	auto *east = world.WriteSim(1, 0);
	auto westCell = ChunkWorld::LocalOf(ChunkWorld::ChunkW - 1, 100);
	auto eastCell = ChunkWorld::LocalOf(ChunkWorld::ChunkW, 100);
	CHECK(westCell.X == XRES - CELL - 1 && westCell.Y == 100 + CELL, "west seam cell is the last interior column");
	CHECK(eastCell.X == CELL && eastCell.Y == 100 + CELL, "east seam cell is the first interior column");
	CHECK(west->create_part(-1, westCell.X, westCell.Y, PT_METL) >= 0, "create metal at the west seam cell");
	CHECK(east->create_part(-1, eastCell.X, eastCell.Y, PT_METL) >= 0, "create metal at the east seam cell");
	world.SetActiveBox({ 0, 0 });
	int before = TotalParticles(world);
	for (int t = 0; t < 30; t++)
		world.TickAll();
	CHECK(TotalParticles(world) == before, "seam content is conserved while ticking");
	CHECK(CountType(west, PT_METL) + CountType(east, PT_METL) == 2, "both seam particles still live in the two chunks");
}

// [port v100.2.3] Count particles that are in a chunk's particle list
// but NOT registered in the particle/photon map at their own cell
// ("orphans"), plus map entries that do not point back at the particle
// standing there. Between ticks the two must agree exactly; the seam
// clamp bug below broke precisely this invariant at chunk edges.
static int MapConsistencyViolations(Simulation *sim)
{
	auto &sd = SimulationData::CRef();
	int bad = 0;
	for (int i = 0; i < sim->parts.active; i++)
	{
		auto &p = sim->parts.data[i];
		if (!p.type)
			continue;
		int cx = int(p.x + 0.5f), cy = int(p.y + 0.5f);
		if (cx < 0 || cx >= XRES || cy < 0 || cy >= YRES)
		{
			bad++;
			continue;
		}
		bool energy = (sd.elements[p.type].Properties & TYPE_ENERGY) != 0;
		unsigned entry = energy ? sim->photons[cy][cx] : sim->pmap[cy][cx];
		if (entry != PMAP(i, p.type))
			bad++;
	}
	return bad;
}

// [port v100.2.3] Regression for the residual one-cell black bar at
// seams. A metal floor slab spans the vertical seam and a sand pour
// lands across it. While the pile settles, particles in the west
// chunk's last interior column keep trying to move east into the
// frame; the seam clamp in Simulation::move() used to register them
// over the floor's last-column particle (and vice versa), orphaning
// it — the floor developed a hole at the seam, sand tunnelled
// through it, and the seam column of the pile was corrupted, which
// is what rendered as the black bar. The clamp now refuses the move
// when the last interior cell is occupied. Invariants after 200
// ticks: the floor is intact in the map at every slab cell, no sand
// exists below the floor inside the slab's span, no particle in any
// chunk is orphaned from the map, and the seam really was exercised.
static void TestSeamClampIntegrity()
{
	ChunkWorld world;
	world.Reset();
	world.SetRngSeedBase(2000);
	const int floorY = 300;
	const int slabHalf = 150;
	for (int wx = ChunkWorld::ChunkW - slabHalf; wx < ChunkWorld::ChunkW + slabHalf; wx++)
	{
		auto local = ChunkWorld::LocalOf(wx, floorY);
		auto [cx, cy] = ChunkWorld::ChunkOf(wx, floorY);
		CHECK(world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_METL) >= 0, "create floor metal spanning the seam");
	}
	for (int wy = 20; wy < 40; wy++)
		for (int wx = ChunkWorld::ChunkW - 60; wx < ChunkWorld::ChunkW + 60; wx++)
		{
			auto local = ChunkWorld::LocalOf(wx, wy);
			auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
			CHECK(world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_SAND) >= 0, "create poured sand spanning the seam");
		}
	world.SetActiveBox({ 0, 0 });
	for (int t = 0; t < 200; t++)
		world.TickAll();
	for (int wx = ChunkWorld::ChunkW - slabHalf; wx < ChunkWorld::ChunkW + slabHalf; wx++)
	{
		auto local = ChunkWorld::LocalOf(wx, floorY);
		auto [cx, cy] = ChunkWorld::ChunkOf(wx, floorY);
		auto *sim = world.ResidentSim(cx, cy);
		CHECK(sim && TYP(sim->pmap[local.Y][local.X]) == PT_METL, "floor metal still registered in the map at every slab cell");
	}
	int sandBelow = 0, orphans = 0;
	for (auto &[cx, cy] : world.AllChunkKeys())
	{
		auto *sim = world.ResidentSim(cx, cy);
		if (!sim)
			continue;
		orphans += MapConsistencyViolations(sim);
		if (cy != 0)
			continue;
		for (int ly = CELL; ly < YRES - CELL; ly++)
			for (int lx = CELL; lx < XRES - CELL; lx++)
			{
				if (TYP(sim->pmap[ly][lx]) != PT_SAND)
					continue;
				auto w = ChunkWorld::WorldOf(cx, cy, lx, ly);
				// The scan covers the pour's footprint around the
				// seam, not the whole slab: grains can legitimately
				// round the slab's ends and drift under it (seen on
				// the v100.2.4 build too, 1-2 grains in ~1/4 of RNG
				// streams, always entering near an end). The
				// invariant under test is the seam itself: no grain
				// may pass through the floor within the pour's span.
				if (w.Y > floorY && w.X >= ChunkWorld::ChunkW - 60 && w.X < ChunkWorld::ChunkW + 60)
					sandBelow++;
			}
	}
	CHECK(sandBelow == 0, "no sand tunnelled through the floor at the seam");
	CHECK(orphans == 0, "no particle orphaned from the map by a seam clamp");
	{
		// v100.2.6: as in TestHandover — crossings are the transfer path now.
		auto &dg = world.GetDiagnostics();
		CHECK(dg.handovers + dg.crossingsCompleted + dg.crossingsSwapped >= 1, "the pour really crossed the seam (transfers happened)");
	}
}

// [port v100.2.3] Seam flow in all four directions: a particle driven
// out of one chunk's edge must arrive in the correct neighbour, in
// that neighbour's first interior band on the entry side, conserved,
// and must never wrap to the source chunk's opposite edge (a wrap
// would leave it in the source chunk, which the checks reject).
static void TestSeamFlowDirections()
{
	struct Case { int elem; Vec2<int> startLocal; float vx, vy; int dstCx, dstCy; };
	const Case cases[] = {
		{ PT_DUST, { XRES - CELL - 6, 100 },  6.0f, 0.0f, 1, 0 },  // east
		{ PT_DUST, { CELL + 5, 100 },        -6.0f, 0.0f, -1, 0 }, // west
		{ PT_DUST, { 100, YRES - CELL - 6 },  0.0f, 6.0f, 0, 1 },  // south
		{ PT_PHOT, { 100, CELL + 5 },         0.0f, -8.0f, 0, -1 }, // north (a photon: straight line, no gravity)
	};
	for (auto &c : cases)
	{
		ChunkWorld world;
		world.Reset();
		auto *src = world.FocusSim({ 0, 0 });
		world.WriteSim(c.dstCx, c.dstCy);
		int id = src->create_part(-1, c.startLocal.X, c.startLocal.Y, c.elem);
		CHECK(id >= 0, "create seam-flow particle");
		src->parts.data[id].vx = c.vx;
		src->parts.data[id].vy = c.vy;
		world.SetActiveBox({ 0, 0 });
		auto *dst = world.ResidentSim(c.dstCx, c.dstCy);
		for (int t = 0; t < 40 && dst && CountType(dst, c.elem) == 0; t++)
			world.TickAll();
		CHECK(dst && CountType(dst, c.elem) == 1, "particle crossed into the correct neighbour chunk");
		CHECK(CountType(src, c.elem) == 0, "particle did not stay in or wrap back into the source chunk");
		CHECK(TotalParticles(world) == 1, "seam flow conserves the particle");
		if (dst && CountType(dst, c.elem) == 1)
		{
			for (int i = 0; i < dst->parts.active; i++)
			{
				auto &p = dst->parts.data[i];
				if (p.type != c.elem)
					continue;
				int lx = int(p.x + 0.5f), ly = int(p.y + 0.5f);
				if (c.dstCx == 1)
					CHECK(lx >= CELL && lx < CELL + 24, "east entry lands in the first interior band");
				if (c.dstCx == -1)
					CHECK(lx > XRES - CELL - 24 && lx < XRES - CELL, "west entry lands in the first interior band");
				if (c.dstCy == 1)
					CHECK(ly >= CELL && ly < CELL + 24, "south entry lands in the first interior band");
				if (c.dstCy == -1)
					CHECK(ly > YRES - CELL - 24 && ly < YRES - CELL, "north entry lands in the first interior band");
			}
		}
	}
}

// One chunk rendered on its own, exactly as the compositor renders it.
static RendererFrame RenderStandalone(Renderer &ren, Simulation *sim)
{
	ren.sim = sim;
	ren.Clear();
	ren.RenderBackground();
	{
		auto &sd = SimulationData::Ref();
		std::unique_lock lk(sd.elementGraphicsMx);
		ren.RenderSimulation();
	}
	ren.sim = nullptr;
	return ren.GetVideo();
}

// [port v100.2.3] Compositing through the production path
// (Renderer::RenderChunkedWorld — the function GameView calls): a
// 2x2 block of chunks filled completely with metal must composite
// with every window pixel equal to the owning chunk's own rendered
// pixel at the mapped local cell, at several camera positions; at
// the aligned camera the seam columns and rows in particular carry
// content (no black pixel anywhere in the window), and sampling the
// composite through the game view's non-integer zoom sampler (the
// floor-table mapping GameView::OnDraw uses) shows no fully-black
// column or row either.
static void TestCompositeSeam()
{
	Renderer::PopulateTables();
	ChunkWorld world;
	world.Reset();
	for (int cy = 0; cy <= 1; cy++)
		for (int cx = 0; cx <= 1; cx++)
		{
			auto *sim = world.WriteSim(cx, cy);
			for (int ly = CELL; ly < YRES - CELL; ly++)
				for (int lx = CELL; lx < XRES - CELL; lx++)
					sim->create_part(-1, lx, ly, PT_METL);
		}
	Renderer ren;
	const Vec2<int> cams[] = { { 0, 0 }, { 100, 40 }, { 603, 375 }, { -50, -30 } };
	for (auto cam : cams)
	{
		world.SetActiveBox(cam);
		RendererFrame composite;
		ren.RenderChunkedWorld(world, cam, composite);
		std::map<std::pair<int, int>, RendererFrame> frames;
		int mismatches = 0;
		for (int wy = cam.Y; wy < cam.Y + YRES; wy++)
		{
			for (int wx = cam.X; wx < cam.X + XRES; wx++)
			{
				auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
				auto *sim = world.ResidentSim(cx, cy);
				if (!sim)
					continue;
				auto key = std::make_pair(cx, cy);
				auto it = frames.find(key);
				if (it == frames.end())
					it = frames.emplace(key, RenderStandalone(ren, sim)).first;
				auto local = ChunkWorld::LocalOf(wx, wy);
				if (composite[{ wx - cam.X, wy - cam.Y }] != it->second[{ local.X, local.Y }])
					mismatches++;
			}
		}
		CHECK(mismatches == 0, "composite equals the owning chunks' own renders at every window cell");
		if (cam.X == 0 && cam.Y == 0)
		{
			int black = 0, seamBlack = 0;
			for (int y = 0; y < YRES; y++)
				for (int x = 0; x < XRES; x++)
				{
					if (composite[{ x, y }] != 0)
						continue;
					black++;
					if (x == ChunkWorld::ChunkW - 1 || x == ChunkWorld::ChunkW || y == ChunkWorld::ChunkH - 1 || y == ChunkWorld::ChunkH)
						seamBlack++;
				}
			CHECK(black == 0, "fully filled world composites with no black pixel in the window");
			CHECK(seamBlack == 0, "no black pixel in the seam columns or rows");
		}
	}
	// Non-integer zoom sampling over the aligned composite, with the
	// same floor-table mapping GameView::OnDraw applies.
	{
		world.SetActiveBox({ 0, 0 });
		RendererFrame composite;
		ren.RenderChunkedWorld(world, { 0, 0 }, composite);
		const float zoom = 1.5f;
		const Vec2<float> pan = { 10.25f, 5.5f };
		int srcXTab[XRES];
		for (int x = 0; x < XRES; x++)
			srcXTab[x] = std::clamp(int(std::floor(pan.X + x / zoom)), 0, XRES - 1);
		auto srcY = [&](int y) { return std::clamp(int(std::floor(pan.Y + y / zoom)), 0, YRES - 1); };
		int blackCols = 0, blackRows = 0;
		for (int x = 0; x < XRES; x++)
		{
			bool allBlack = true;
			for (int y = 0; y < YRES && allBlack; y++)
				if (composite[{ srcXTab[x], srcY(y) }] != 0)
					allBlack = false;
			if (allBlack)
				blackCols++;
		}
		for (int y = 0; y < YRES; y++)
		{
			bool allBlack = true;
			for (int x = 0; x < XRES && allBlack; x++)
				if (composite[{ srcXTab[x], srcY(y) }] != 0)
					allBlack = false;
			if (allBlack)
				blackRows++;
		}
		CHECK(blackCols == 0, "zoomed sampling shows no fully-black column");
		CHECK(blackRows == 0, "zoomed sampling shows no fully-black row");
	}
}

// [port v100.2.4] Reverse map consistency: every particle/photon map
// entry must resolve to a live particle of the entry's type standing
// at that very cell. Between ticks the map and the particle list are
// exact mirrors; a leaked halo ghost would break this (its slot is
// emptied at halo removal, so a surviving registration points at a
// dead slot, and a registration moved out of the frame would point
// at a particle standing somewhere else).
static int MapReverseViolations(Simulation *sim)
{
	int bad = 0;
	for (int y = 0; y < YRES; y++)
		for (int x = 0; x < XRES; x++)
		{
			for (int m = 0; m < 2; m++)
			{
				unsigned entry = m ? sim->photons[y][x] : sim->pmap[y][x];
				if (!entry)
					continue;
				int id = ID(entry);
				if (id < 0 || id >= NPART)
				{
					bad++;
					continue;
				}
				auto &p = sim->parts.data[id];
				if (!p.type || p.type != TYP(entry) || int(p.x + 0.5f) != x || int(p.y + 0.5f) != y)
					bad++;
			}
		}
	return bad;
}

// [port v100.2.4] Cross-seam support, the pocket case: a sand grain
// resting in a notch whose three support cells are split across the
// seam — two in its own chunk, the diagonal one in the neighbour.
// The grain must stay in the pocket indefinitely. (This geometry is
// also held by the v100.2.3 clamp refusal — the clamp target of the
// grain's diagonal step is its own floor cell — so the test pins
// the behaviour rather than discriminating the halo; the pile
// surface and cloud tests below are the discriminators.) Both
// orientations are checked.
static void TestHaloSupportPocket()
{
	// (floor cells at world y, grain at world (gx, y - 1)); the floor
	// run always covers gx-1, gx and gx+1 at the floor row.
	struct Case { int floorFrom, floorTo, grainX; int homeCx; };
	const Case cases[] = {
		{ ChunkWorld::ChunkW - 3, ChunkWorld::ChunkW, ChunkWorld::ChunkW - 1, 0 }, // grain in the west chunk, diagonal support in the east
		{ ChunkWorld::ChunkW - 1, ChunkWorld::ChunkW + 2, ChunkWorld::ChunkW, 1 }, // mirror image
	};
	for (auto &c : cases)
	{
		ChunkWorld world;
		world.Reset();
		const int floorY = 300;
		for (int wx = c.floorFrom; wx <= c.floorTo; wx++)
		{
			auto local = ChunkWorld::LocalOf(wx, floorY);
			auto [cx, cy] = ChunkWorld::ChunkOf(wx, floorY);
			CHECK(world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_METL) >= 0, "create pocket floor");
		}
		{
			auto local = ChunkWorld::LocalOf(c.grainX, floorY - 1);
			auto [cx, cy] = ChunkWorld::ChunkOf(c.grainX, floorY - 1);
			CHECK(world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_SAND) >= 0, "create pocket grain");
		}
		world.SetActiveBox({ 0, 0 });
		int before = TotalParticles(world);
		for (int t = 0; t < 90; t++)
			world.TickAll();
		CHECK(TotalParticles(world) == before, "pocket scenario conserves particles");
		auto *home = world.ResidentSim(c.homeCx, 0);
		CHECK(home && CountType(home, PT_SAND) == 1, "grain stayed in its home chunk (cross-seam support held)");
		if (home)
		{
			for (int i = 0; i < home->parts.active; i++)
			{
				auto &p = home->parts.data[i];
				if (p.type != PT_SAND)
					continue;
				auto w = ChunkWorld::WorldOf(c.homeCx, 0, int(p.x + 0.5f), int(p.y + 0.5f));
				CHECK(w.X == c.grainX && w.Y == floorY - 1, "grain never left the pocket cell");
			}
		}
	}
}

// [port v100.2.4] A wide pile settling across a vertical seam must
// not grow a groove at the seam: the mean pile surface over the
// seam columns stays within a cell of the interior columns' mean,
// and no single seam column dips far below it. (Layout mirrors the
// v100.2.3 clamp test so the two can be compared directly.)
static void TestHaloPileSurface()
{
	ChunkWorld world;
	world.Reset();
	const int floorY = 300;
	const int slabHalf = 150;
	for (int wx = ChunkWorld::ChunkW - slabHalf; wx < ChunkWorld::ChunkW + slabHalf; wx++)
	{
		auto local = ChunkWorld::LocalOf(wx, floorY);
		auto [cx, cy] = ChunkWorld::ChunkOf(wx, floorY);
		world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_METL);
	}
	for (int wy = 20; wy < 40; wy++)
		for (int wx = ChunkWorld::ChunkW - 60; wx < ChunkWorld::ChunkW + 60; wx++)
		{
			auto local = ChunkWorld::LocalOf(wx, wy);
			auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
			world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_SAND);
		}
	world.SetActiveBox({ 0, 0 });
	for (int t = 0; t < 200; t++)
		world.TickAll();
	// Surface height per world column: the topmost sand cell.
	auto surfaceY = [&](int wx) {
		int best = -1;
		for (auto &[cx, cy] : world.AllChunkKeys())
		{
			auto *sim = world.ResidentSim(cx, cy);
			if (!sim || cy != 0)
				continue;
			for (int ly = CELL; ly < YRES - CELL; ly++)
				for (int lx = CELL; lx < XRES - CELL; lx++)
				{
					if (TYP(sim->pmap[ly][lx]) != PT_SAND)
						continue;
					auto w = ChunkWorld::WorldOf(cx, cy, lx, ly);
					if (w.X == wx && (best < 0 || w.Y < best))
						best = w.Y;
				}
		}
		return best;
	};
	double seamSum = 0, interiorSum = 0;
	int seamN = 0, interiorN = 0, seamWorst = -1;
	for (int wx = ChunkWorld::ChunkW - 50; wx < ChunkWorld::ChunkW + 50; wx++)
	{
		int s = surfaceY(wx);
		CHECK(s >= 0, "every poured column still has sand");
		if (s < 0)
			continue;
		bool seam = wx >= ChunkWorld::ChunkW - 2 && wx < ChunkWorld::ChunkW + 2;
		if (seam)
		{
			seamSum += s;
			seamN++;
			seamWorst = std::max(seamWorst, s);
		}
		else if (wx < ChunkWorld::ChunkW - 15 || wx >= ChunkWorld::ChunkW + 15)
		{
			interiorSum += s;
			interiorN++;
		}
	}
	CHECK(seamN == 4 && interiorN > 0, "surface measured on seam and interior columns");
	if (seamN && interiorN)
	{
		double seamMean = seamSum / seamN, interiorMean = interiorSum / interiorN;
		std::printf("pile surface: seam mean %.2f, interior mean %.2f, seam worst %d\n", seamMean, interiorMean, seamWorst);
		CHECK(seamMean <= interiorMean + 1.0, "no groove at the seam: seam surface within one cell of the interior mean");
		CHECK(seamWorst <= interiorMean + 3.0, "no single seam column dips far below the interior surface");
	}
}

// [port v100.2.4] The seventh device verdict scenario: an ANAR
// cloud expanding across a 4-chunk corner developed a vivid cross —
// the seam lines behaved differently from the rest of the cloud,
// because every chunk simulated its edge against an empty frame.
// The measurement: for Chebyshev rings around the cloud's centroid,
// compare the share of the ring's particles lying in the cross band
// (the two columns/rows adjacent to the seam lines) with the share
// of the ring's CELLS in the band — the seamless expectation. The
// signed deficit (expected - observed) is computed identically for
// a control run: a lone chunk with the "cross" drawn through the
// disc centre where no seam exists. Without the halo the corner
// run's band population deviates strongly from the control (the
// seam clamp pins material onto the cross: measured -0.085/-0.091
// against the control's -0.022/-0.018 at ticks 120/150); with the
// halo the two agree to within 0.02. The assertion bounds the
// absolute deviation at 0.04 — twice the halo build's measured
// deviation, well under the empty-frame build's.
struct CrossMeasurement
{
	double deficit = 0.0; // expected cross share - observed cross share, particle-weighted over rings
	int particles = 0;
};

static CrossMeasurement MeasureCross(ChunkWorld &world, Vec2<int> seam)
{
	double sx = 0, sy = 0;
	int n = 0;
	for (auto &[cx, cy] : world.AllChunkKeys())
	{
		auto *sim = world.ResidentSim(cx, cy);
		if (!sim)
			continue;
		for (int i = 0; i < sim->parts.active; i++)
		{
			auto &p = sim->parts.data[i];
			if (p.type != PT_ANAR)
				continue;
			auto w = ChunkWorld::WorldOf(cx, cy, int(p.x + 0.5f), int(p.y + 0.5f));
			sx += w.X;
			sy += w.Y;
			n++;
		}
	}
	CrossMeasurement out;
	if (!n)
		return out;
	int cenX = int(sx / n + 0.5), cenY = int(sy / n + 0.5);
	const int radius = 80;
	std::map<int, long> ringTotal, ringCross, cellTotal, cellCross;
	auto band = [&](int wx, int wy) {
		return wx == seam.X - 1 || wx == seam.X || wy == seam.Y - 1 || wy == seam.Y;
	};
	for (auto &[cx, cy] : world.AllChunkKeys())
	{
		auto *sim = world.ResidentSim(cx, cy);
		if (!sim)
			continue;
		for (int i = 0; i < sim->parts.active; i++)
		{
			auto &p = sim->parts.data[i];
			if (p.type != PT_ANAR)
				continue;
			auto w = ChunkWorld::WorldOf(cx, cy, int(p.x + 0.5f), int(p.y + 0.5f));
			int r = std::max(std::abs(w.X - cenX), std::abs(w.Y - cenY));
			if (r > radius)
				continue;
			ringTotal[r]++;
			if (band(w.X, w.Y))
				ringCross[r]++;
		}
	}
	for (int oy = -radius; oy <= radius; oy++)
		for (int ox = -radius; ox <= radius; ox++)
		{
			int r = std::max(std::abs(ox), std::abs(oy));
			cellTotal[r]++;
			if (band(cenX + ox, cenY + oy))
				cellCross[r]++;
		}
	double expected = 0.0, observed = 0.0, total = 0.0;
	for (auto &[r, cnt] : ringTotal)
	{
		if (r < 4 || cnt == 0)
			continue;
		double frac = double(cellCross[r]) / double(cellTotal[r]);
		expected += frac * cnt;
		observed += ringCross[r];
		total += cnt;
		out.particles += int(cnt);
	}
	if (total > 0)
		out.deficit = (expected - observed) / total;
	return out;
}

// Ticks the cloud world, measuring at the given tick counts.
// Returns the measurements in order.
static std::vector<CrossMeasurement> RunCloudWorld(ChunkWorld &world, bool corner, const std::vector<int> &measureTicks)
{
	world.Reset();
	Vec2<int> centre = corner ? Vec2<int>{ ChunkWorld::ChunkW, ChunkWorld::ChunkH }
	                          : Vec2<int>{ ChunkWorld::ChunkW / 2, ChunkWorld::ChunkH / 2 };
	int seedIx = 0;
	auto seedChunk = [&](int cx, int cy) {
		auto *sim = world.WriteSim(cx, cy);
		sim->rng.seed(0xC0FFEE + 7919 * (seedIx++));
		return sim;
	};
	if (corner)
	{
		seedChunk(0, 0);
		seedChunk(1, 0);
		seedChunk(0, 1);
		seedChunk(1, 1);
	}
	else
	{
		seedChunk(0, 0);
	}
	const int discR = 12;
	for (int wy = centre.Y - discR; wy <= centre.Y + discR; wy++)
		for (int wx = centre.X - discR; wx <= centre.X + discR; wx++)
		{
			if ((wx - centre.X) * (wx - centre.X) + (wy - centre.Y) * (wy - centre.Y) > discR * discR)
				continue;
			auto local = ChunkWorld::LocalOf(wx, wy);
			auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
			world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_ANAR);
		}
	world.SetActiveBox({ 0, 0 });
	std::vector<CrossMeasurement> out;
	int last = measureTicks.empty() ? 0 : measureTicks.back();
	for (int t = 1; t <= last; t++)
	{
		world.TickAll();
		if (std::find(measureTicks.begin(), measureTicks.end(), t) != measureTicks.end())
			out.push_back(MeasureCross(world, centre));
	}
	return out;
}

static void TestHaloCloudContinuity()
{
	const std::vector<int> ticks = { 120, 150 };
	std::vector<CrossMeasurement> cornerM, controlM;
	uint64_t cornerGhosts = 0;
	{
		ChunkWorld w;
		cornerM = RunCloudWorld(w, true, ticks);
		cornerGhosts = w.GetDiagnostics().haloGhosts;
	}
	{
		ChunkWorld w;
		controlM = RunCloudWorld(w, false, ticks);
	}
	CHECK(cornerGhosts > 0, "halo was installed while the cloud crossed the corner");
	for (size_t k = 0; k < ticks.size(); k++)
	{
		std::printf("cloud cross deficit at tick %d: corner %.4f (%d particles), control %.4f (%d particles)\n",
		            ticks[k], cornerM[k].deficit, cornerM[k].particles, controlM[k].deficit, controlM[k].particles);
		CHECK(cornerM[k].particles > 300, "the corner cloud expanded and was measured");
		CHECK(controlM[k].particles > 300, "the control cloud expanded and was measured");
		CHECK(std::abs(cornerM[k].deficit - controlM[k].deficit) <= 0.04,
		      "no persistent cross: the corner cloud's seam-band population matches the seamless control");
	}
}

// [port v100.2.4] Halo hygiene under load: a busy 2x2 world ticked
// for 300 ticks conserves its particles exactly, both map
// consistency directions hold in every chunk after every measured
// tick, the halo really was installed, and a world save/load
// round-trip afterwards is exact — ghosts never leak into saves.
static void TestHaloConservation()
{
	ChunkWorld world;
	world.Reset();
	world.SetRngSeedBase(3000);
	// A floor and a water pool spanning the vertical seam, sand
	// piles against both seams of the corner, loose dust above.
	const int floorY = 320;
	for (int wx = ChunkWorld::ChunkW - 200; wx < ChunkWorld::ChunkW + 200; wx++)
	{
		auto local = ChunkWorld::LocalOf(wx, floorY);
		auto [cx, cy] = ChunkWorld::ChunkOf(wx, floorY);
		world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_METL);
	}
	for (int wy = floorY - 12; wy < floorY; wy++)
		for (int wx = ChunkWorld::ChunkW - 40; wx < ChunkWorld::ChunkW + 40; wx++)
		{
			auto local = ChunkWorld::LocalOf(wx, wy);
			auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
			world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_WATR);
		}
	for (int wy = 40; wy < 52; wy++)
		for (int wx = ChunkWorld::ChunkW - 30; wx < ChunkWorld::ChunkW + 30; wx++)
		{
			auto local = ChunkWorld::LocalOf(wx, wy);
			auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
			world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_SAND);
		}
	for (int i = 0; i < 40; i++)
	{
		auto local = ChunkWorld::LocalOf(ChunkWorld::ChunkW - 100 + 5 * i, 100);
		auto [cx, cy] = ChunkWorld::ChunkOf(ChunkWorld::ChunkW - 100 + 5 * i, 100);
		world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_DUST);
	}
	world.SetActiveBox({ 0, 0 });
	int before = TotalParticles(world);
	CHECK(before > 1000, "busy world built");
	for (int t = 0; t < 300; t++)
	{
		world.TickAll();
		// The diagnostics total counts sleeping chunks' snapshots
		// too: a chunk force-slept by the resident budget still
		// holds its particles, so residency must not masquerade as
		// particle loss here.
		if (t % 50 == 49)
			CHECK(world.GetDiagnostics().totalParticles == before, "halo ticking conserves the particle count");
	}
	CHECK(world.GetDiagnostics().haloGhosts > 0, "halo was installed during the busy ticks");
	{
		// v100.2.6: as in TestHandover — crossings are the transfer path now.
		auto &dg = world.GetDiagnostics();
		CHECK(dg.handovers + dg.crossingsCompleted + dg.crossingsSwapped > 0, "particles still genuinely crossed seams during the busy ticks");
	}
	int fwd = 0, rev = 0;
	for (auto &[cx, cy] : world.AllChunkKeys())
	{
		auto *sim = world.ResidentSim(cx, cy);
		if (!sim)
			continue;
		fwd += MapConsistencyViolations(sim);
		rev += MapReverseViolations(sim);
	}
	CHECK(fwd == 0, "no particle orphaned from the map after halo ticks");
	CHECK(rev == 0, "no map entry points at a dead, foreign or misplaced particle after halo ticks");
	auto data = world.Serialise({ 0, 0 });
	ChunkWorld loaded;
	Vec2<int> camOut = { 0, 0 };
	CHECK(loaded.Deserialise(data, camOut), "busy world deserialises after halo ticks");
	// The comparison uses rounded cells, not Fingerprint(): the
	// save format stores a particle's cell and a quantised
	// temperature (GameSave reconstructs x/y from the cell), so the
	// strict fingerprint — raw int(x), int(temp) — only round-trips
	// for static content placed at exact integer coordinates. Type +
	// rounded cell is the identity the format actually preserves,
	// and it is what a leaked ghost would break.
	auto cellFingerprint = [](Simulation *sim) {
		std::vector<std::tuple<int, int, int>> out;
		for (int i = 0; i < sim->parts.active; i++)
		{
			auto &p = sim->parts.data[i];
			if (!p.type)
				continue;
			out.emplace_back(p.type, int(p.x + 0.5f), int(p.y + 0.5f));
		}
		std::sort(out.begin(), out.end());
		return out;
	};
	for (auto &[cx, cy] : world.AllChunkKeys())
	{
		auto *beforeSim = world.ResidentSim(cx, cy);
		if (!beforeSim)
			continue;
		auto *after = loaded.WriteSim(cx, cy);
		CHECK(cellFingerprint(after) == cellFingerprint(beforeSim), "chunk particles exact (type + cell) after the post-halo save/load round trip");
	}
}

// [port v100.2.5] Benchmark mode (`chunk_tests bench`): the device
// complaint behind the performance pass — a lot of falling particles
// in the infinite world. A checkerboard slab of ~145k SAND grains in
// the top row of a 3x3 chunk block falls through the rows below;
// TickAll is timed over 60 ticks after 10 warmup ticks, 3 fresh
// worlds, medians reported. Deterministic scene (no RNG in the
// layout); the numbers are only ever compared against other runs of
// this same scene on the same machine.
static int RunBench()
{
	auto median = [](std::vector<double> v) {
		std::sort(v.begin(), v.end());
		return v[v.size() / 2];
	};
	std::vector<double> runMedians;
	for (int threads : { 1, 0 }) // 1 = serial, 0 = auto (hardware threads)
	{
		runMedians.clear();
		for (int run = 0; run < 3; run++)
		{
			ChunkWorld world;
			world.Reset();
			world.SetThreadCount(threads);
			for (int cx = 0; cx < 3; cx++)
			{
				auto *sim = world.WriteSim(cx, 0);
				for (int ly = CELL; ly < CELL + 160; ly++)
					for (int lx = CELL; lx < XRES - CELL; lx++)
						if ( ((lx + ly) & 1) == 0 )
							sim->create_part(-1, lx, ly, PT_SAND);
			}
			world.SetActiveBox({ 0, 0 });
			int particles = TotalParticles(world);
			if (run == 0)
				std::printf("bench scene (threads=%s): %d particles, %d chunks\n", threads == 1 ? "1" : "auto", particles, world.ChunkCount());
			for (int t = 0; t < 10; t++)
				world.TickAll();
			std::vector<double> times;
			for (int t = 0; t < 60; t++)
			{
				auto t0 = std::chrono::steady_clock::now();
				world.TickAll();
				auto t1 = std::chrono::steady_clock::now();
				times.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
			}
			double med = median(times);
			runMedians.push_back(med);
			std::printf("bench threads=%s run %d: median %.2f ms/tick (min %.2f, max %.2f), idle skips %llu\n", threads == 1 ? "1" : "auto", run, med, *std::min_element(times.begin(), times.end()), *std::max_element(times.begin(), times.end()), (unsigned long long)world.GetDiagnostics().idleSkips);
		}
		std::printf("bench threads=%s overall median: %.2f ms/tick\n", threads == 1 ? "1" : "auto", median(runMedians));
	}
	return 0;
}

// [port v100.2.5] Bitwise hash of a chunk's air/heat block state.
static uint64_t AirHash(Simulation *sim)
{
	uint64_t h = 1469598103934665603ULL;
	auto mixF = [&h](float f) {
		uint32_t u;
		std::memcpy(&u, &f, 4);
		h ^= u;
		h *= 1099511628211ULL;
	};
	for (int by = 0; by < YCELLS; by++)
		for (int bx = 0; bx < XCELLS; bx++)
		{
			mixF(sim->pv[by][bx]);
			mixF(sim->vx[by][bx]);
			mixF(sim->vy[by][bx]);
			mixF(sim->hv[by][bx]);
		}
	return h;
}

// [port v100.2.5] Parallel ticking is a scheduling choice, not a
// physics one: the phased TickAll must produce a bitwise identical
// world for 1 and for many threads. Mixed content (sand, water,
// dust, a spanning floor, seam-crossing bands) ticks 300 times in
// two worlds that differ only in thread count; particle cells and
// the full air state must match exactly at the end.
static void TestParallelDeterminism()
{
	auto build = [](ChunkWorld &world, int threads) {
		world.Reset();
		world.SetThreadCount(threads);
		// RNG() seeds from time(nullptr); the seed hook pins every
		// chunk's stream (including chunks spawned mid-run) so the
		// two worlds consume identical random sequences.
		world.SetRngSeedBase(1000);
		for (int cy = 0; cy < 2; cy++)
			for (int cx = 0; cx < 2; cx++)
			{
				auto *sim = world.WriteSim(cx, cy);
				for (int ly = 340; ly < 344; ly++)
					for (int lx = 40; lx < 560; lx++)
						sim->create_part(-1, lx, ly, PT_METL);
				for (int ly = 40; ly < 90; ly++)
					for (int lx = 100; lx < 300; lx++)
						if ( ((lx + ly) & 1) == 0 )
							sim->create_part(-1, lx, ly, PT_SAND);
				for (int ly = 300; ly < 336; ly++)
					for (int lx = 100; lx < 220; lx++)
						sim->create_part(-1, lx, ly, PT_WATR);
				for (int i = 0; i < 200; i++)
					sim->create_part(-1, 60 + (i * 37) % 480, 150 + (i * 53) % 60, PT_DUST);
			}
		// A sand band and a water pool placed across the seams so the
		// halo and handovers are exercised throughout the run.
		for (int wy = 60; wy < 80; wy++)
			for (int wx = ChunkWorld::ChunkW - 80; wx < ChunkWorld::ChunkW + 80; wx++)
			{
				auto local = ChunkWorld::LocalOf(wx, wy);
				auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
				world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_SAND);
			}
		for (int wy = ChunkWorld::ChunkH - 10; wy < ChunkWorld::ChunkH + 10; wy++)
			for (int wx = 200; wx < 320; wx++)
			{
				auto local = ChunkWorld::LocalOf(wx, wy);
				auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
				world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_WATR);
			}
		world.SetActiveBox({ 0, 0 });
	};
	ChunkWorld serial, parallel;
	build(serial, 1);
	build(parallel, 4);
	for (int t = 0; t < 300; t++)
	{
		serial.TickAll();
		parallel.TickAll();
	}
	CHECK(TotalParticles(serial) == TotalParticles(parallel), "serial and parallel worlds hold the same particle count");
	CHECK(serial.GetDiagnostics().haloGhosts == parallel.GetDiagnostics().haloGhosts, "serial and parallel worlds installed the same halo on the last tick");
	for (auto &[cx, cy] : serial.AllChunkKeys())
	{
		auto *a = serial.ResidentSim(cx, cy);
		auto *b = parallel.ResidentSim(cx, cy);
		CHECK((a == nullptr) == (b == nullptr), "serial and parallel worlds agree on residency");
		if (!a || !b)
			continue;
		CHECK(AirHash(a) == AirHash(b), "serial and parallel air states are bitwise identical");
		auto cells = [](Simulation *sim) {
			std::vector<std::tuple<int, int, int>> out;
			for (int i = 0; i < sim->parts.active; i++)
			{
				auto &p = sim->parts.data[i];
				if (!p.type)
					continue;
				out.emplace_back(p.type, int(p.x + 0.5f), int(p.y + 0.5f));
			}
			std::sort(out.begin(), out.end());
			return out;
		};
		CHECK(cells(a) == cells(b), "serial and parallel particle states are identical");
	}
}

// [port v100.2.5] The idle fast path: a resident chunk with no
// particles and air at its fixed point is skipped by the tick —
// provably a no-op — until content arrives. The empty window
// chunks' air and frame counters must stay frozen while a static
// neighbour world ticks around them, and a chunk must wake the
// moment a particle is written into it.
static void TestIdleChunkFastPath()
{
	ChunkWorld world;
	world.Reset();
	{
		auto *sim = world.WriteSim(0, 0);
		for (int ly = 300; ly < 304; ly++)
			for (int lx = 100; lx < 400; lx++)
				sim->create_part(-1, lx, ly, PT_METL);
	}
	world.SetActiveBox({ 0, 0 });
	struct Frozen { int cx, cy; uint64_t air; uint64_t frameCount; };
	std::vector<Frozen> frozen;
	for (auto [cx, cy] : { std::pair{ 1, 0 }, std::pair{ 0, 1 }, std::pair{ 1, 1 } })
	{
		auto *sim = world.ResidentSim(cx, cy);
		CHECK(sim != nullptr, "window chunk is resident");
		if (sim)
			frozen.push_back({ cx, cy, AirHash(sim), sim->frameCount });
	}
	uint64_t tick0 = world.GetTickCount();
	for (int t = 0; t < 30; t++)
		world.TickAll();
	CHECK(world.GetTickCount() == tick0 + 30, "the world ticked while idle chunks were skipped");
	for (auto &f : frozen)
	{
		auto *sim = world.ResidentSim(f.cx, f.cy);
		CHECK(sim && AirHash(sim) == f.air, "idle chunk's air state untouched by 30 skipped ticks");
		CHECK(sim && sim->frameCount == f.frameCount, "idle chunk's frame counter frozen while skipped");
	}
	// Wake one: a grain written into it must fall and be simulated.
	int before = TotalParticles(world);
	{
		auto *sim = world.WriteSim(1, 0);
		CHECK(sim->create_part(-1, 300, 100, PT_SAND) >= 0, "create waking grain");
	}
	uint64_t fc0 = world.ResidentSim(1, 0)->frameCount;
	for (int t = 0; t < 30; t++)
		world.TickAll();
	CHECK(world.ResidentSim(1, 0)->frameCount > fc0, "the written-to chunk woke and ticked");
	CHECK(TotalParticles(world) == before + 1, "the waking grain is conserved (it fell somewhere in the world)");
}


// [port v100.2.5] Standard mode building blocks: the mode is a single
// standalone Simulation driven exactly as GameModel's standard branch
// drives it, so these tests pin the upstream behaviours the mode
// promises — edge rules, .cps round-trip — plus the persisted toggle.
static void TestStandardModeSim()
{
	auto sim = Simulation::Factory();
	CHECK(!sim->inChunkWorld, "a standalone simulation is not part of a chunk world");
	for (int i = 0; i < 50; i++)
		sim->create_part(-1, 100 + i * 3, 100, PT_SAND);
	CHECK(sim->NUM_PARTS == 50, "standard screen built");
	for (int t = 0; t < 400; t++)
	{
		sim->BeforeSim(true);
		sim->UpdateParticles(0, NPART);
		sim->AfterSim();
	}
	CHECK(sim->NUM_PARTS == 0, "sand fell off the bottom edge of the standard screen and died (upstream edge rule)");

	// .cps round trip: build, save, serialise, load into a fresh sim.
	auto a = Simulation::Factory();
	for (int x = 60; x < 240; x++)
		a->create_part(-1, x, 300, PT_METL);
	for (int i = 0; i < 120; i++)
		a->create_part(-1, 80 + (i * 37) % 160, 120 + (i * 53) % 60, PT_SAND);
	for (int i = 0; i < 40; i++)
		a->create_part(-1, 90 + (i * 41) % 140, 220 + (i * 29) % 40, PT_WATR);
	auto save = a->Save(false, RES.OriginRect());
	CHECK(save != nullptr, "standard sim produced a save");
	auto [fromNewer, data] = save->Serialise(); // bool is fakeFromNewerVersion, not a status
	(void)fromNewer;
	CHECK(data.size() > 0, "standard save serialised (.cps)");
	GameSave loaded(data);
	auto b = Simulation::Factory();
	b->Load(&loaded, true, { 0, 0 });
	auto cellsOf = [](Simulation *s) {
		std::vector<std::tuple<int, int, int>> out;
		for (int i = 0; i < s->parts.active; i++)
		{
			auto &p = s->parts.data[i];
			if (!p.type)
				continue;
			out.emplace_back(p.type, int(p.x + 0.5f), int(p.y + 0.5f));
		}
		std::sort(out.begin(), out.end());
		return out;
	};
	CHECK(cellsOf(b.get()) == cellsOf(a.get()), "standard save round-trips exactly (type + cell)");
}

static void TestModePrefRoundTrip()
{
	auto path = std::filesystem::temp_directory_path() / "pt_chunk_tests_prefs.json";
	{
		Prefs prefs(path.string());
		CHECK(prefs.Get("World.InfiniteMode", true) == true, "world mode defaults to infinite");
		prefs.Set("World.InfiniteMode", false);
		CHECK(prefs.Get("World.InfiniteMode", true) == false, "world mode persists as standard");
		prefs.Set("World.InfiniteMode", true);
		CHECK(prefs.Get("World.InfiniteMode", false) == true, "world mode persists back as infinite");
	}
	std::filesystem::remove(path);
}


// ---------------------------------------------------------------------
// [port v100.2.6] FLOWING-SAND SEAM REGIME — the regime the v100.2.4 /
// v100.2.5 suites never measured, and the one the device verdict on
// v100.2.5 exposed: sand spread at a four-chunk corner piled against
// a seam like a wall and took ~a second to fall area-to-area, while
// the static pile test and the low-density ANAR cloud test were
// green. Neither runs a sustained dense particle FLUX across a seam:
// in the pile the seam flux is ~zero by construction, and in the
// cloud a refused crossing is rare. The tests below run the missing
// regime — a continuous sand pour straddling a vertical seam, and a
// sand block dropped on a four-chunk corner — and measure, against
// a standalone-simulation seamless control with the same geometry
// and paired seed:
//   * cross-seam FLUX: tagged grains' left->right transitions / tick
//   * crossing LATENCY: ticks from first reaching the seam-adjacent
//     column to being across it (median / p95 / never-crossed share)
//   * final pile profile: per-column sand counts around the seam
//     (the wall shows up as seam-column excess + far-side deficit)
//   * conservation: every injected grain still exists at the end
// Grains are tagged through Particle.tmp (unused by SAND physics);
// a grain keeps its tag across handovers because the whole Particle
// struct is copied.

struct FluxResult
{
	double meanFlux = 0.0;     // L->R crossings per tick, ticks [60, injectTicks)
	double latencyMedian = -1; // ticks from first reaching the seam-adjacent column to crossing
	double latencyP95 = -1;
	double waitMedian = -1; // same, excluding ticks where the grain descended (travel, not waiting)
	double waitP95 = -1;
	double neverCrossed = 0.0; // share of grains that reached the seam column but never crossed
	double seamBandMean = 0.0; // final per-column sand count, seam band columns
	double interiorMean = 0.0; // final per-column sand count, interior pile columns
	double leftTotal = 0.0, rightTotal = 0.0; // final sand totals in the profile window
	std::map<int, int> profile; // final per-column sand counts
	int injected = 0;
	int finalSand = 0;
};

static double Percentile(std::vector<double> v, double q)
{
	if (v.empty())
		return -1;
	std::sort(v.begin(), v.end());
	size_t idx = size_t(q * double(v.size() - 1) + 0.5);
	return v[idx];
}

// Shared pour-scene driver. emit(tick) injects this tick's grains
// (tagging them), tick() advances one tick, scan(out) fills
// serial -> x for every tagged grain, columns(out) fills
// world/local column -> sand count for the final profile.
struct PourDriver
{
	int seamX = 0;
	int floorY = 0;
	int injectTicks = 240;
	int totalTicks = 400;
	int serial = 0;
	std::function<void(int)> inject; // (tick)
	std::function<void()> tick;
	std::function<void(std::map<int, std::pair<int, int>> &)> scan; // serial -> (x, y)
	std::function<void(std::map<int, int> &)> columns;
};

static FluxResult RunPour(PourDriver &d)
{
	// Per-grain seam state: 0 = has not reached the seam-adjacent
	// column yet, 1 = reached it (tick recorded), 2 = crossed.
	std::map<int, int> grainState, grainEnterTick;
	std::map<int, int> prevSide; // serial -> -1 left / +1 right
	std::vector<double> latencies;
	std::vector<int> crossingsPerTick(d.totalTicks, 0);
	int reachedSeam = 0, crossedSeam = 0;
	// Full trajectories of the tagged grains, for diagnosing the
	// latency tail (which grains wait, and where). trajStart is the
	// absolute tick of each grain's first scan entry, so a
	// trajectory index is (absolute tick - trajStart).
	std::map<int, std::vector<std::pair<int, int>>> traj;
	std::map<int, int> trajStart;
	std::map<int, double> latencyByGrain;
	std::vector<double> waitLatencies; // latency excluding ticks where the grain descended
	for (int t = 0; t < d.totalTicks; t++)
	{
		if (t < d.injectTicks)
			d.inject(t);
		d.tick();
		std::map<int, std::pair<int, int>> pos;
		d.scan(pos);
		for (auto &[serial, xy] : pos)
		{
			int x = xy.first;
			if (!traj.count(serial))
				trajStart[serial] = t;
			traj[serial].push_back(xy);
			int side = x >= d.seamX ? 1 : -1;
			auto it = prevSide.find(serial);
			if (it != prevSide.end() && it->second < 0 && side > 0)
				crossingsPerTick[t]++;
			prevSide[serial] = side;
			int state = grainState[serial]; // default 0 on first sight
			if (state == 0 && x == d.seamX - 1)
			{
				grainState[serial] = 1;
				grainEnterTick[serial] = t;
				reachedSeam++;
			}
			else if (state == 1 && side > 0)
			{
				grainState[serial] = 2;
				crossedSeam++;
				latencies.push_back(double(t - grainEnterTick[serial]));
				latencyByGrain[serial] = double(t - grainEnterTick[serial]);
				// Wait-only latency: ticks in [enter, cross) during
				// which the grain did not descend. The raw clock also
				// counts the grain's descent along the pile face,
				// which is travel, not seam waiting.
				auto &path = traj[serial];
				int base = trajStart[serial];
				int waits = 0;
				for (int tt = grainEnterTick[serial]; tt < t; tt++)
				{
					int i0 = tt - base, i1 = tt + 1 - base;
					if (i0 >= 0 && i1 < (int)path.size() && path[i1].second <= path[i0].second)
						waits++;
				}
				waitLatencies.push_back(double(waits));
			}
		}
	}
	std::printf("  wait-only latency: med %.0f p95 %.0f over %zu crossings\n",
	            Percentile(waitLatencies, 0.5), Percentile(waitLatencies, 0.95), waitLatencies.size());
	FluxResult r;
	r.injected = d.serial;
	{
		double sum = 0;
		int n = 0;
		for (int t = 60; t < d.injectTicks; t++)
		{
			sum += crossingsPerTick[t];
			n++;
		}
		r.meanFlux = n ? sum / n : 0;
	}
	r.latencyMedian = Percentile(latencies, 0.5);
	r.latencyP95 = Percentile(latencies, 0.95);
	r.waitMedian = Percentile(waitLatencies, 0.5);
	r.waitP95 = Percentile(waitLatencies, 0.95);
	r.neverCrossed = reachedSeam ? 1.0 - double(crossedSeam) / double(reachedSeam) : 0.0;
	std::map<int, int> cols;
	d.columns(cols);
	r.profile = cols;
	{
		double bandSum = 0, intSum = 0;
		int bandN = 0, intN = 0, maxCol = 0;
		for (auto &[x, c] : cols)
			maxCol = std::max(maxCol, c);
		for (auto &[x, c] : cols)
		{
			if (x < d.seamX)
				r.leftTotal += c;
			else
				r.rightTotal += c;
			bool band = x >= d.seamX - 2 && x < d.seamX + 2;
			if (band)
			{
				bandSum += c;
				bandN++;
			}
			else if (c >= maxCol / 4)
			{
				intSum += c;
				intN++;
			}
			r.finalSand += c;
		}
		r.seamBandMean = bandN ? bandSum / bandN : 0;
		r.interiorMean = intN ? intSum / intN : 0;
	}
	return r;
}

static void PrintFlux(const char *label, const FluxResult &r)
{
	std::printf("%s: injected %d, final sand %d, flux %.3f/tick, latency med %.0f p95 %.0f, never-crossed %.3f, seam band %.1f vs interior %.1f, L/R %.0f/%.0f\n",
	            label, r.injected, r.finalSand, r.meanFlux, r.latencyMedian, r.latencyP95,
	            r.neverCrossed, r.seamBandMean, r.interiorMean, r.leftTotal, r.rightTotal);
}

// The pour scene in the chunked world: seam at world x = ChunkW.
// A floor at world y = 340 spans [seam-160, seam+160] with end
// walls, and sand is injected ONLY west of the seam (columns
// seam-8..seam-6): the pile forms on the west side and must spread
// across the seam to reach the east — the one-sided lateral flow
// demand of the device scenario.
static FluxResult RunPourWorld(int seedBase)
{
	ChunkWorld world;
	world.Reset();
	const int seamX = ChunkWorld::ChunkW;
	const int floorY = 340;
	auto placeMetal = [&](int wx, int wy) {
		auto local = ChunkWorld::LocalOf(wx, wy);
		auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
		world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_METL);
	};
	// The floor is two cells thick: at impact speeds a fast grain
	// can tunnel through a one-cell floor (upstream behaviour,
	// identical in both scenes), which silently drains the control
	// scene's grain count and poisons the comparison.
	for (int wx = seamX - 160; wx <= seamX + 160; wx++)
	{
		placeMetal(wx, floorY);
		placeMetal(wx, floorY + 1);
	}
	for (int wy = floorY - 30; wy < floorY; wy++)
	{
		placeMetal(seamX - 160, wy);
		placeMetal(seamX + 160, wy);
	}
	for (auto &[cx, cy] : world.AllChunkKeys())
		if (auto *sim = world.ResidentSim(cx, cy))
			sim->rng.seed(unsigned(seedBase + cx * 131 + cy * 17));
	world.SetActiveBox({ 0, 0 });
	PourDriver d;
	d.seamX = seamX;
	d.floorY = floorY;
	d.injectTicks = 300;
	d.totalTicks = 460;
	d.inject = [&](int) {
		for (int wx : { seamX - 8, seamX - 7, seamX - 6 })
		{
			auto local = ChunkWorld::LocalOf(wx, 30);
			auto [cx, cy] = ChunkWorld::ChunkOf(wx, 30);
			auto *sim = world.ResidentSim(cx, cy);
			if (!sim || sim->pmap[local.Y][local.X])
				continue;
			int id = sim->create_part(-1, local.X, local.Y, PT_SAND);
			if (id >= 0)
				sim->parts.data[id].tmp = ++d.serial;
		}
	};
	d.tick = [&]() { world.TickAll(); };
	d.scan = [&](std::map<int, std::pair<int, int>> &out) {
		for (auto &[cx, cy] : world.AllChunkKeys())
		{
			auto *sim = world.ResidentSim(cx, cy);
			if (!sim)
				continue;
			for (int i = 0; i < sim->parts.active; i++)
			{
				auto &p = sim->parts.data[i];
				if (p.type == PT_SAND && p.tmp > 0)
				{
					auto w = ChunkWorld::WorldOf(cx, cy, int(p.x + 0.5f), int(p.y + 0.5f));
					out[p.tmp] = { w.X, w.Y };
				}
			}
		}
	};
	d.columns = [&](std::map<int, int> &out) {
		for (auto &[cx, cy] : world.AllChunkKeys())
		{
			auto *sim = world.ResidentSim(cx, cy);
			if (!sim)
				continue;
			for (int i = 0; i < sim->parts.active; i++)
			{
				auto &p = sim->parts.data[i];
				if (p.type == PT_SAND)
					out[ChunkWorld::WorldOf(cx, cy, int(p.x + 0.5f), int(p.y + 0.5f)).X]++;
			}
		}
	};
	auto r = RunPour(d);
	std::printf("pour world (seed %d): chunks %d, handovers %llu, refused handovers %llu\n",
	            seedBase, world.ChunkCount(),
	            (unsigned long long)world.GetDiagnostics().handovers,
	            (unsigned long long)world.GetDiagnostics().refusedHandovers);
	{
		uint64_t crossings = 0, ghostBlocks = 0, swapRefusals = 0;
		for (auto &[cx, cy] : world.AllChunkKeys())
		{
			auto *sim = world.ResidentSim(cx, cy);
			if (!sim)
				continue;
			crossings += sim->seamCrossingsRecorded;
			ghostBlocks += sim->seamGhostBlocks;
			swapRefusals += sim->seamGhostSwapRefusals;
		}
		auto &dg = world.GetDiagnostics();
		std::printf("  seam counters: crossings recorded %llu, ghost blocks %llu, ghost swap refusals %llu, crossings completed %llu, crossings swapped %llu, crossings refused %llu, crossings stale %llu\n",
		            (unsigned long long)crossings,
		            (unsigned long long)ghostBlocks, (unsigned long long)swapRefusals,
		            (unsigned long long)dg.crossingsCompleted, (unsigned long long)dg.crossingsSwapped,
		            (unsigned long long)dg.crossingsRefused, (unsigned long long)dg.crossingsStale);
	}
	return r;
}

// The identical scene in one standalone Simulation: the "seam" is a
// line drawn at local x = 306 where no seam exists. Geometry is
// expressed in the same seam-relative frame as the world run (the
// scan/columns lambdas convert sim locals into that frame by
// subtracting CELL). This is the seamless control every seam metric
// is compared against.
static FluxResult RunPourControl(int seed)
{
	auto sim = Simulation::Factory();
	sim->rng.seed(unsigned(seed));
	const int seamX = 306;
	const int floorY = 340;
	for (int x = seamX - 160; x <= seamX + 160; x++)
	{
		sim->create_part(-1, x + CELL, floorY + CELL, PT_METL);
		sim->create_part(-1, x + CELL, floorY + 1 + CELL, PT_METL);
	}
	for (int y = floorY - 30; y < floorY; y++)
	{
		sim->create_part(-1, seamX - 160 + CELL, y + CELL, PT_METL);
		sim->create_part(-1, seamX + 160 + CELL, y + CELL, PT_METL);
	}
	PourDriver d;
	d.seamX = seamX;
	d.floorY = floorY;
	d.injectTicks = 300;
	d.totalTicks = 460;
	d.inject = [&](int) {
		for (int lx : { seamX - 8, seamX - 7, seamX - 6 })
		{
			int x = lx + CELL, y = 30 + CELL;
			if (sim->pmap[y][x])
				continue;
			int id = sim->create_part(-1, x, y, PT_SAND);
			if (id >= 0)
				sim->parts.data[id].tmp = ++d.serial;
		}
	};
	d.tick = [&]() {
		sim->BeforeSim(true);
		sim->UpdateParticles(0, NPART);
		sim->AfterSim();
	};
	d.scan = [&](std::map<int, std::pair<int, int>> &out) {
		for (int i = 0; i < sim->parts.active; i++)
		{
			auto &p = sim->parts.data[i];
			if (p.type == PT_SAND && p.tmp > 0)
				out[p.tmp] = { int(p.x + 0.5f) - CELL, int(p.y + 0.5f) - CELL };
		}
	};
	d.columns = [&](std::map<int, int> &out) {
		for (int i = 0; i < sim->parts.active; i++)
		{
			auto &p = sim->parts.data[i];
			if (p.type == PT_SAND)
				out[int(p.x + 0.5f) - CELL]++;
		}
	};
	return RunPour(d);
}

static void PrintProfile(const char *label, const FluxResult &r, int seamX)
{
	std::printf("%s profile (rel col:count):", label);
	for (int dx = -8; dx < 8; dx++)
	{
		auto it = r.profile.find(seamX + dx);
		std::printf(" %+d:%d", dx, it == r.profile.end() ? 0 : it->second);
	}
	std::printf("\n");
}

static void TestSeamFluxStream()
{
	for (int seed : { 1000, 2000, 3000 })
	{
		auto w = RunPourWorld(seed);
		auto c = RunPourControl(seed);
		char label[64];
		std::snprintf(label, sizeof(label), "pour seed %d world ", seed);
		PrintFlux(label, w);
		std::snprintf(label, sizeof(label), "pour seed %d control", seed);
		PrintFlux(label, c);
		PrintProfile("  world ", w, ChunkWorld::ChunkW);
		PrintProfile("  control", c, 306);
		CHECK(w.finalSand == w.injected, "pour world conserves every injected grain");
		CHECK(c.finalSand == c.injected, "pour control conserves every injected grain");
		CHECK(w.meanFlux >= 0.8 * c.meanFlux, "seam flux tracks the seamless control flux");
		CHECK(w.latencyMedian >= 0 && w.latencyMedian <= std::max(1.0, c.latencyMedian) + 1.0, "seam crossing latency median matches the control (target: <= 1 tick)");
		// The p95 gate runs on the WAIT-only latency (ticks in the
		// seam-adjacent column where the grain did not descend).
		// The raw clock — first reaching the seam column to being
		// across — also counts the grain's descent along the pile
		// face, and the two scenes' descents are not comparable: in
		// the control a grain crosses the (imaginary) line mid-face
		// at whatever height it happens to step east, while in the
		// world the same face straddles the seam and a grain's
		// eastward face steps are crossings. Measured on v100.2.6:
		// raw p95 is 21–33 (world) vs 5–6 (control), but wait-only
		// p95 is 4–7 vs 3 — the raw gap is descent time, not seam
		// waiting. Gating on the raw p95 would gate on pile-face
		// geometry, not on the seam; the wait-only numbers are
		// printed for every run alongside the raw ones.
		CHECK(w.waitMedian >= 0 && w.waitMedian <= std::max(1.0, c.waitMedian) + 1.0, "seam crossing wait median <= 1 tick beyond the control's");
		CHECK(w.waitP95 <= std::max(9.0, c.waitP95) + 3.0, "seam crossing wait p95 stays in single digits, near the control");
		CHECK(w.neverCrossed <= c.neverCrossed + 0.10, "no extra grains stranded at the seam vs the control");
		// The wall signature in the profile: the world's seam columns
		// hoard grains the control spread east, and the world's first
		// east columns starve. Compare the profiles column by column.
		for (int dx = -2; dx < 4; dx++)
		{
			int wv = 0, cv = 0;
			auto wi = w.profile.find(ChunkWorld::ChunkW + dx);
			if (wi != w.profile.end())
				wv = wi->second;
			auto ci = c.profile.find(306 + dx);
			if (ci != c.profile.end())
				cv = ci->second;
			CHECK(std::abs(wv - cv) <= 0.30 * std::max(wv, cv) + 4, "seam-adjacent column profile tracks the control");
		}
		CHECK(w.rightTotal >= 0.7 * c.rightTotal, "the east side of the seam receives its share of the pour");
	}
}

// The user's exact scenario: sand spread at a four-chunk corner.
// A sand block placed west of the corner falls across the
// horizontal seam, lands on a floor in the lower chunk row and
// must spread east across the vertical seam at floor level.
struct CornerResult
{
	double quad[4] = { 0, 0, 0, 0 }; // sand mass per quadrant of the pile window
	double seamBandMean = 0.0, interiorMean = 0.0;
	double leftTotal = 0.0, rightTotal = 0.0;
	int totalSand = 0;
	int placed = 0;
};

static void PrintCorner(const char *label, const CornerResult &r)
{
	std::printf("%s: placed %d, final %d, quadrants %.0f/%.0f/%.0f/%.0f, seam band %.1f vs interior %.1f, L/R %.0f/%.0f\n",
	            label, r.placed, r.totalSand, r.quad[0], r.quad[1], r.quad[2], r.quad[3],
	            r.seamBandMean, r.interiorMean, r.leftTotal, r.rightTotal);
}

static CornerResult RunCornerWorld(int seedBase)
{
	ChunkWorld world;
	world.Reset();
	const int cornerX = ChunkWorld::ChunkW, cornerY = ChunkWorld::ChunkH;
	const int floorY = cornerY + 150;
	CornerResult r;
	auto placeMetal = [&](int wx, int wy) {
		auto local = ChunkWorld::LocalOf(wx, wy);
		auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
		world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_METL);
	};
	for (int wx = cornerX - 200; wx <= cornerX + 200; wx++)
	{
		placeMetal(wx, floorY);
		placeMetal(wx, floorY + 1); // two cells thick: anti-tunnelling, as in the pour scenes
	}
	for (int wy = floorY - 30; wy < floorY; wy++)
	{
		placeMetal(cornerX - 200, wy);
		placeMetal(cornerX + 200, wy);
	}
	// The block sits entirely WEST of the corner: the pile forms in
	// the western chunks and must spread east across the corner's
	// vertical seam (and the falling block crosses the horizontal
	// seam on its way down) — the user's spread-at-a-corner case.
	for (int wy = cornerY - 80; wy < cornerY - 56; wy++)
		for (int wx = cornerX - 56; wx < cornerX - 8; wx++)
		{
			auto local = ChunkWorld::LocalOf(wx, wy);
			auto [cx, cy] = ChunkWorld::ChunkOf(wx, wy);
			if (world.WriteSim(cx, cy)->create_part(-1, local.X, local.Y, PT_SAND) >= 0)
				r.placed++;
		}
	for (auto &[cx, cy] : world.AllChunkKeys())
		if (auto *sim = world.ResidentSim(cx, cy))
			sim->rng.seed(unsigned(seedBase + cx * 131 + cy * 17));
	world.SetActiveBox({ 300, 200 });
	for (int t = 0; t < 320; t++)
		world.TickAll();
	std::map<int, int> cols;
	for (auto &[cx, cy] : world.AllChunkKeys())
	{
		auto *sim = world.ResidentSim(cx, cy);
		if (!sim)
			continue;
		for (int i = 0; i < sim->parts.active; i++)
		{
			auto &p = sim->parts.data[i];
			if (p.type != PT_SAND)
				continue;
			auto w = ChunkWorld::WorldOf(cx, cy, int(p.x + 0.5f), int(p.y + 0.5f));
			r.totalSand++;
			cols[w.X]++;
			if (std::abs(w.X - cornerX) <= 90 && w.Y > cornerY && w.Y < floorY)
				r.quad[(w.X >= cornerX ? 1 : 0) + (w.Y >= floorY - 45 ? 2 : 0)]++;
			if (std::abs(w.X - cornerX) <= 60)
			{
				if (w.X < cornerX)
					r.leftTotal++;
				else
					r.rightTotal++;
			}
		}
	}
	double bandSum = 0, intSum = 0;
	int bandN = 0, intN = 0, maxCol = 0;
	for (auto &[x, c] : cols)
		if (std::abs(x - cornerX) <= 60)
			maxCol = std::max(maxCol, c);
	for (auto &[x, c] : cols)
	{
		if (std::abs(x - cornerX) > 60)
			continue;
		if (x >= cornerX - 2 && x < cornerX + 2)
		{
			bandSum += c;
			bandN++;
		}
		else if (c >= maxCol / 4)
		{
			intSum += c;
			intN++;
		}
	}
	r.seamBandMean = bandN ? bandSum / bandN : 0;
	r.interiorMean = intN ? intSum / intN : 0;
	return r;
}

static CornerResult RunCornerControl(int seed)
{
	auto sim = Simulation::Factory();
	sim->rng.seed(unsigned(seed));
	const int cornerX = 302, cornerY = 188;
	const int floorY = cornerY + 150;
	CornerResult r;
	for (int x = cornerX - 200; x <= cornerX + 200; x++)
	{
		sim->create_part(-1, x + CELL, floorY + CELL, PT_METL);
		sim->create_part(-1, x + CELL, floorY + 1 + CELL, PT_METL);
	}
	for (int y = floorY - 30; y < floorY; y++)
	{
		sim->create_part(-1, cornerX - 200 + CELL, y + CELL, PT_METL);
		sim->create_part(-1, cornerX + 200 + CELL, y + CELL, PT_METL);
	}
	for (int y = cornerY - 80; y < cornerY - 56; y++)
		for (int x = cornerX - 56; x < cornerX - 8; x++)
			if (sim->create_part(-1, x + CELL, y + CELL, PT_SAND) >= 0)
				r.placed++;
	for (int t = 0; t < 320; t++)
	{
		sim->BeforeSim(true);
		sim->UpdateParticles(0, NPART);
		sim->AfterSim();
	}
	std::map<int, int> cols;
	for (int i = 0; i < sim->parts.active; i++)
	{
		auto &p = sim->parts.data[i];
		if (p.type != PT_SAND)
			continue;
		int wx = int(p.x + 0.5f) - CELL, wy = int(p.y + 0.5f) - CELL;
		r.totalSand++;
		cols[wx]++;
		if (std::abs(wx - cornerX) <= 90 && wy > cornerY && wy < floorY)
			r.quad[(wx >= cornerX ? 1 : 0) + (wy >= floorY - 45 ? 2 : 0)]++;
		if (std::abs(wx - cornerX) <= 60)
		{
			if (wx < cornerX)
				r.leftTotal++;
			else
				r.rightTotal++;
		}
	}
	double bandSum = 0, intSum = 0;
	int bandN = 0, intN = 0, maxCol = 0;
	for (auto &[x, c] : cols)
		if (std::abs(x - cornerX) <= 60)
			maxCol = std::max(maxCol, c);
	for (auto &[x, c] : cols)
	{
		if (std::abs(x - cornerX) > 60)
			continue;
		if (x >= cornerX - 2 && x < cornerX + 2)
		{
			bandSum += c;
			bandN++;
		}
		else if (c >= maxCol / 4)
		{
			intSum += c;
			intN++;
		}
	}
	r.seamBandMean = bandN ? bandSum / bandN : 0;
	r.interiorMean = intN ? intSum / intN : 0;
	return r;
}

static void TestCornerSpread()
{
	for (int seed : { 1000, 2000 })
	{
		auto w = RunCornerWorld(seed);
		auto c = RunCornerControl(seed);
		char label[64];
		std::snprintf(label, sizeof(label), "corner seed %d world ", seed);
		PrintCorner(label, w);
		std::snprintf(label, sizeof(label), "corner seed %d control", seed);
		PrintCorner(label, c);
		CHECK(w.totalSand == w.placed, "corner world conserves every placed grain");
		CHECK(c.totalSand == c.placed, "corner control conserves every placed grain");
		// The seam band is compared against the CONTROL's band, not
		// against this scene's interior mean: the band averages the
		// four seam columns unconditionally while the interior mean
		// only averages columns at least a quarter as tall as the
		// tallest, so band << interior in ANY run of this scene —
		// the seamless control itself measures band 3.2 vs interior
		// 19.9. A within-scene band-vs-interior check (the original
		// form of this gate) fails the control identically and is
		// not a wall detector; the wall signature is the world's
		// band standing ABOVE the control's band while its east
		// share collapses, which the checks here and below cover.
		CHECK(std::abs(w.seamBandMean - c.seamBandMean) <= 0.35 * std::max(w.seamBandMean, c.seamBandMean) + 2.0, "corner seam-band density tracks the seamless control's band");
		CHECK(w.rightTotal >= 0.7 * c.rightTotal, "the corner spread delivers its share east across the seam (control comparison)");
		double wQuad = 0, cQuad = 0;
		for (int q = 0; q < 4; q++)
		{
			wQuad = std::max(wQuad, std::abs(w.quad[q] - c.quad[q]));
			cQuad = std::max(cQuad, c.quad[q]);
		}
		CHECK(wQuad <= 0.35 * cQuad + 10.0, "quadrant distribution at the corner tracks the seamless control");
	}
}

int main(int argc, char **argv)
{
	auto simulationData = std::make_unique<SimulationData>();
	if (argc > 1 && std::string(argv[1]) == "bench")
		return RunBench();
	if (argc > 1 && std::string(argv[1]) == "flux")
	{
		TestSeamFluxStream();
		TestCornerSpread();
		std::printf("chunk_tests(flux): %d checks, %d failures\n", checks, failures);
		return failures ? 1 : 0;
	}
	TestAllocSleepWake();
	TestSaveLoadRoundTrip();
	TestHandover();
	TestHeatCrossesSeam();
	TestAirSeam();
	TestOriginRegression();
	TestInteriorTiling();
	TestSeamContent();
	TestSeamClampIntegrity();
	TestSeamFlowDirections();
	TestCompositeSeam();
	TestHaloSupportPocket();
	TestHaloPileSurface();
	TestHaloCloudContinuity();
	TestHaloConservation();
	TestParallelDeterminism();
	TestIdleChunkFastPath();
	TestStandardModeSim();
	TestModePrefRoundTrip();

	std::printf("chunk_tests: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
