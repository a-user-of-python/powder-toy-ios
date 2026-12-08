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
#include "simulation/Simulation.h"
#include "simulation/SimulationData.h"
#include "simulation/ElementClasses.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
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
	CHECK(world2.GetDiagnostics().handovers >= 1, "ticking produced a seam handover");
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

int main()
{
	auto simulationData = std::make_unique<SimulationData>();

	TestAllocSleepWake();
	TestSaveLoadRoundTrip();
	TestHandover();
	TestHeatCrossesSeam();
	TestAirSeam();
	TestOriginRegression();
	TestInteriorTiling();
	TestSeamContent();

	std::printf("chunk_tests: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
