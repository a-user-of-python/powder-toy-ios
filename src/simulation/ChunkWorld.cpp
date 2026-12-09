// [port] Chunked infinite world (port v100.2.0) — see ChunkWorld.h and
// docs/INFINITE-DESIGN.md. This file is new in the port; upstream has no
// equivalent. Everything here is a storage / activation / composition
// layer around unmodified upstream Simulation instances.
#include "ChunkWorld.h"
#include "Air.h"
#include "Simulation.h"
#include "SimulationData.h"
#include "ElementClasses.h"
#include "Misc.h"
#include "client/GameSave.h"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <set>
#include <thread>

// [port v100.2.5] Thread pool for the parallel tick phases. A tiny
// persistent fork-join pool: ParallelFor publishes an index range
// and a function; workers and the calling thread drain indices from
// an atomic counter; completion is counted down under a mutex. The
// function for an index must only touch that index's chunk (and, in
// the halo phases, read neighbours whose state is barrier-stable) —
// TickAll's phase structure is what makes the result independent of
// how the indices are distributed over threads.
struct ChunkWorld::Pool
{
	std::vector<std::thread> workers;
	std::mutex m;
	std::condition_variable cvWork;
	std::condition_variable cvDone;
	const std::function<void(int)> *job = nullptr;
	int jobN = 0;
	std::atomic<int> next{ 0 };
	int remaining = 0; // items of the current job not yet completed
	int inDrain = 0;   // workers currently draining the current job
	bool stop = false;

	explicit Pool(int workerCount)
	{
		for (int i = 0; i < workerCount; i++)
			workers.emplace_back([this] { Loop(); });
	}
	~Pool()
	{
		{
			std::lock_guard lk(m);
			stop = true;
		}
		cvWork.notify_all();
		for (auto &w : workers)
			w.join();
	}
	void Loop()
	{
		while (true)
		{
			const std::function<void(int)> *j;
			int n;
			{
				std::unique_lock lk(m);
				cvWork.wait(lk, [&] { return stop || job; });
				if (stop)
					return;
				// Claim the job in the same critical section that
				// evaluated the predicate: Run cannot finish (and
				// clear `job`) while a claim is outstanding, because
				// its completion predicate requires inDrain == 0.
				j = job;
				n = jobN;
				inDrain++;
			}
			Drain(j, n);
			std::lock_guard lk(m);
			if (--inDrain == 0 && remaining == 0)
				cvDone.notify_all();
		}
	}
	void Drain(const std::function<void(int)> *j, int n)
	{
		while (true)
		{
			int i = next.fetch_add(1, std::memory_order_relaxed);
			if (i >= n)
				return;
			(*j)(i);
			std::lock_guard lk(m);
			if (--remaining == 0 && inDrain == 0)
				cvDone.notify_all();
		}
	}
	void Run(int n, const std::function<void(int)> &fn)
	{
		if (workers.empty() || n <= 1)
		{
			for (int i = 0; i < n; i++)
				fn(i);
			return;
		}
		{
			std::lock_guard lk(m);
			job = &fn;
			jobN = n;
			next.store(0, std::memory_order_relaxed);
			remaining = n;
		}
		cvWork.notify_all();
		Drain(&fn, n); // the calling thread works too (not counted in inDrain)
		std::unique_lock lk(m);
		cvDone.wait(lk, [&] { return remaining == 0 && inDrain == 0; });
		job = nullptr;
	}
};

int ChunkWorld::EffectiveThreads() const
{
	if (threadCount > 0)
		return threadCount;
	unsigned hw = std::thread::hardware_concurrency();
	if (!hw)
		return 1;
	return int(std::min(8u, hw));
}

void ChunkWorld::ParallelFor(int n, const std::function<void(int)> &fn)
{
	int threads = EffectiveThreads();
	if (threads <= 1 || n <= 1)
	{
		for (int i = 0; i < n; i++)
			fn(i);
		return;
	}
	if (!pool || poolThreads != threads - 1)
	{
		pool = std::make_unique<Pool>(threads - 1);
		poolThreads = threads - 1;
	}
	pool->Run(n, fn);
}

ChunkWorld::ChunkWorld() = default;
ChunkWorld::~ChunkWorld() = default;

void ChunkWorld::SetFrameTime(FrameTime *newFrameTime)
{
	frameTime = newFrameTime;
	for (auto &[key, chunk] : chunks)
		if (chunk.sim)
			chunk.sim->frameTime = newFrameTime;
}

void ChunkWorld::ApplyRngSeed(Simulation *sim, int cx, int cy) const
{
	if (rngSeedBase >= 0)
		sim->rng.seed(unsigned(rngSeedBase + cx * 131 + cy * 17));
}

void ChunkWorld::SetRngSeedBase(int base)
{
	rngSeedBase = base;
	for (auto &[key, chunk] : chunks)
		if (chunk.sim)
			ApplyRngSeed(chunk.sim.get(), KeyCx(key), KeyCy(key));
}

ChunkWorld::Chunk &ChunkWorld::CreateChunk(int cx, int cy)
{
	auto &chunk = chunks[Key(cx, cy)];
	chunk.sim = Simulation::Factory();
	chunk.sim->frameTime = frameTime;
	chunk.sim->inChunkWorld = true;
	ApplyRngSeed(chunk.sim.get(), cx, cy);
	chunk.snapshot.reset();
	chunk.lastActiveTick = tickCount;
	chunk.checksumValid = false;
	return chunk;
}

void ChunkWorld::Reset()
{
	chunks.clear();
	tickCount = 0;
	diag = Diagnostics{};
	CreateChunk(0, 0);
}

Simulation *ChunkWorld::ResidentSim(int cx, int cy)
{
	auto it = chunks.find(Key(cx, cy));
	if (it == chunks.end() || !it->second.sim)
		return nullptr;
	return it->second.sim.get();
}

Simulation *ChunkWorld::WriteSim(int cx, int cy)
{
	auto it = chunks.find(Key(cx, cy));
	if (it == chunks.end())
		return CreateChunk(cx, cy).sim.get();
	auto &chunk = it->second;
	if (!chunk.sim)
	{
		// Wake from the sleeping snapshot.
		chunk.sim = Simulation::Factory();
		chunk.sim->frameTime = frameTime;
		chunk.sim->inChunkWorld = true;
		ApplyRngSeed(chunk.sim.get(), cx, cy);
		if (chunk.snapshot)
		{
			chunk.sim->Load(chunk.snapshot.get(), true, { 0, 0 });
			chunk.snapshot.reset();
		}
		chunk.lastActiveTick = tickCount;
		chunk.checksumValid = false;
		diag.wakes++;
	}
	return chunk.sim.get();
}

Simulation *ChunkWorld::FocusSim(Vec2<int> cam)
{
	activeCam = cam;
	// The window is XRES x YRES world cells (the classic frame); its
	// centre is a window extent, not a tiling quantity (v100.2.1).
	auto centre = cam + Vec2<int>{ XRES / 2, YRES / 2 };
	auto [cx, cy] = ChunkOf(centre.X, centre.Y);
	return WriteSim(cx, cy);
}

void ChunkWorld::SetActiveBox(Vec2<int> cam)
{
	activeCam = cam;
	auto minC = ChunkOf(cam.X, cam.Y);
	auto maxC = ChunkOf(cam.X + XRES - 1, cam.Y + YRES - 1);
	for (int cy = minC.second - 1; cy <= maxC.second + 1; cy++)
	{
		for (int cx = minC.first - 1; cx <= maxC.first + 1; cx++)
		{
			bool inWindow = cx >= minC.first && cx <= maxC.first && cy >= minC.second && cy <= maxC.second;
			auto it = chunks.find(Key(cx, cy));
			if (it == chunks.end())
			{
				// Chunks intersecting the window itself are always
				// resident (possibly empty) so the view is complete;
				// absent neighbours stay absent.
				if (inWindow)
					WriteSim(cx, cy);
			}
			else if (!it->second.sim && it->second.snapshot)
			{
				WriteSim(cx, cy); // wake sleeping chunks inside the box
			}
		}
	}
}

bool ChunkWorld::ChunkIsEmpty(const Chunk &chunk) const
{
	if (!chunk.sim)
		return chunk.snapshot == nullptr || chunk.snapshot->particlesCount == 0;
	const auto &sim = *chunk.sim;
	if (sim.NUM_PARTS > 0 || !sim.signs.empty())
		return false;
	for (int y = 0; y < YCELLS; y++)
		for (int x = 0; x < XCELLS; x++)
			if (sim.bmap[y][x])
				return false;
	return true;
}

uint64_t ChunkWorld::ActivityChecksum(const Simulation &sim) const
{
	uint64_t h = 1469598103934665603ULL;
	auto mix = [&h](uint64_t v) {
		h ^= v;
		h *= 1099511628211ULL;
	};
	mix(uint64_t(sim.parts.active));
	for (int i = 0; i < sim.parts.active; i++)
	{
		const auto &p = sim.parts[i];
		if (!p.type)
			continue;
		mix(uint64_t(p.type));
		mix(uint64_t(int(p.x * 4)));
		mix(uint64_t(int(p.y * 4)));
		mix(uint64_t(int(p.temp * 4)));
	}
	return h;
}

void ChunkWorld::SleepChunk(Chunk &chunk, int cx, int cy, bool force)
{
	(void)cx; (void)cy;
	if (!chunk.sim)
		return;
	chunk.snapshot = chunk.sim->Save(true, RES.OriginRect());
	chunk.sim.reset();
	chunk.checksumValid = false;
	diag.sleeps++;
	if (force)
		diag.forceSleeps++;
}

bool ChunkWorld::ChunkIsIdleEligible(const Chunk &chunk) const
{
	const auto &sim = *chunk.sim;
	if (sim.parts.active != 0 || sim.emp_trigger_count != 0)
		return false;
	if (sim.grav) // Newtonian gravity state lives outside the scanned arrays
		return false;
	// Air exactly at its fixed point: no pressure, velocity or force
	// anywhere and heat at ambient throughout. update_air/update_airh
	// on such a state reproduce it exactly (every diffusion term is
	// a difference of equals and every source term needs a particle
	// or a gradient), and with no particles there is nothing else
	// for a tick to do — so skipping the tick is a no-op, not an
	// approximation. The scan runs only for particle-free chunks
	// (the first check short-circuits all others).
	float ambient = sim.air->ambientAirTemp;
	for (int by = 0; by < YCELLS; by++)
		for (int bx = 0; bx < XCELLS; bx++)
		{
			if (sim.pv[by][bx] != 0.0f || sim.vx[by][bx] != 0.0f || sim.vy[by][bx] != 0.0f ||
			    sim.fvx[by][bx] != 0.0f || sim.fvy[by][bx] != 0.0f || sim.hv[by][bx] != ambient)
				return false;
		}
	return true;
}

void ChunkWorld::TickAll()
{
	tickCount++;
	// Seam rescue FIRST (see HandoversFrom): the engine kills every
	// particle in a chunk's outer CELL-wide frame during its own tick,
	// so outward-moving frame particles are handed over before any
	// chunk ticks, while they still exist.
	HandoversFromAll();
	// [port v100.2.5] The tick runs in barrier-separated phases so
	// the per-chunk work can execute on the thread pool with a
	// result identical to any other thread count (the suite asserts
	// 1 vs many threads on a mixed-content world):
	//   A1 halo fields      (reads neighbours' air: last round's state)
	//   A2 BeforeSim        (own sim only)
	//   B  halo particles   (reads neighbours' post-BeforeSim maps;
	//                        writes only its own frame and ghost slots)
	//   C  UpdateParticles, halo removal, AfterSim (own sim only)
	//   D  crossing barrier (sequential, (cy, cx) order: the seam
	//                        crossings recorded during C resolve
	//                        against the neighbours' post-tick state)
	// Every cross-chunk read happens in a phase where the source
	// state is fully written. One deliberate change from the serial
	// v100.2.4 order: the halo now snapshots every neighbour
	// uniformly as of this round's BeforeSim, instead of mixing
	// pre- and post-tick neighbour states by tick order — the
	// documented one-tick staleness (design note section 12 item
	// 10) now applies symmetrically. Crossed particles likewise
	// arrive after all chunks have ticked rather than mid-round;
	// they were already specified as up to one tick late.
	// Chunks passing ChunkIsIdleEligible sit out A1–D entirely.
	struct Work
	{
		Chunk *chunk;
		int cx, cy;
		bool idle;
	};
	std::vector<Work> work;
	for (auto &[key, chunk] : chunks)
	{
		if (!chunk.sim)
			continue;
		bool idle = ChunkIsIdleEligible(chunk);
		if (idle)
			diag.idleSkips++;
		work.push_back({ &chunk, KeyCx(key), KeyCy(key), idle });
	}
	int n = int(work.size());
	ParallelFor(n, [&](int i) {
		auto &w = work[i];
		if (!w.idle)
			InstallHaloFields(*w.chunk->sim, w.cx, w.cy);
	});
	ParallelFor(n, [&](int i) {
		auto &w = work[i];
		if (!w.idle)
			w.chunk->sim->BeforeSim(true);
	});
	std::vector<int> ghostCounts(n, 0);
	std::vector<uint64_t> shortfalls(n, 0);
	ParallelFor(n, [&](int i) {
		auto &w = work[i];
		if (!w.idle)
			ghostCounts[i] = InstallHaloParticles(*w.chunk, w.cx, w.cy, shortfalls[i]);
	});
	uint64_t ghosts = 0, shortfallSum = 0;
	for (int i = 0; i < n; i++)
	{
		ghosts += uint64_t(ghostCounts[i]);
		shortfallSum += shortfalls[i];
	}
	diag.haloGhosts = ghosts;
	diag.haloShortfalls += shortfallSum;
	ParallelFor(n, [&](int i) {
		auto &w = work[i];
		if (w.idle)
			return;
		w.chunk->sim->UpdateParticles(0, NPART);
		RemoveHalo(*w.chunk);
		w.chunk->sim->AfterSim();
	});
	// Seam crossings recorded during the tick resolve now that
	// every chunk has ticked, in the deterministic (cy, cx) order
	// the map iteration gave. The barrier runs in passes to a
	// fixpoint (bounded): a crossing whose target is occupied by a
	// particle that itself crosses away in an earlier pass gets
	// its second chance in the next pass — the cross-seam analogue
	// of the chain effect interior moves get from update order.
	// Records still unresolved after the last pass are counted as
	// refused and dropped; their particles retry with fresh move
	// attempts next tick.
	for (int pass = 0; pass < 8; pass++)
	{
		int progress = 0;
		for (auto &w : work)
		{
			if (!w.idle)
				progress += ProcessCrossings(*w.chunk->sim, w.cx, w.cy);
		}
		if (!progress)
			break;
	}
	for (auto &w : work)
	{
		if (!w.idle && !w.chunk->sim->seamCrossings.empty())
		{
			diag.crossingsRefused += w.chunk->sim->seamCrossings.size();
			w.chunk->sim->seamCrossings.clear();
		}
	}
	DoAirAndHeatExchange();

	// Residency management: sleep chunks outside the active box that have
	// shown no activity for SleepAfterTicks; drop chunks that are empty.
	auto minC = ChunkOf(activeCam.X, activeCam.Y);
	auto maxC = ChunkOf(activeCam.X + XRES - 1, activeCam.Y + YRES - 1);
	auto inBox = [&](int cx, int cy) {
		return cx >= minC.first - 1 && cx <= maxC.first + 1 &&
		       cy >= minC.second - 1 && cy <= maxC.second + 1;
	};
	for (auto it = chunks.begin(); it != chunks.end(); )
	{
		auto &chunk = it->second;
		int cx = KeyCx(it->first), cy = KeyCy(it->first);
		if (!chunk.sim)
		{
			++it;
			continue;
		}
		if (inBox(cx, cy))
		{
			chunk.lastActiveTick = tickCount;
			++it;
			continue;
		}
		auto cs = ActivityChecksum(*chunk.sim);
		if (!chunk.checksumValid || cs != chunk.activityChecksum)
		{
			chunk.activityChecksum = cs;
			chunk.checksumValid = true;
			chunk.lastActiveTick = tickCount;
		}
		if (tickCount - chunk.lastActiveTick >= SleepAfterTicks)
		{
			if (ChunkIsEmpty(chunk))
			{
				it = chunks.erase(it);
				continue;
			}
			SleepChunk(chunk, cx, cy, false);
		}
		++it;
	}
	// Hard resident budget: force-sleep least-recently-active chunks
	// outside the active box. The box itself is never force-slept.
	while (true)
	{
		int resident = 0;
		for (auto &[key, chunk] : chunks)
			if (chunk.sim)
				resident++;
		if (resident <= MaxResident)
			break;
		int64_t worstKey = 0;
		uint64_t worstTick = UINT64_MAX;
		bool found = false;
		for (auto &[key, chunk] : chunks)
		{
			if (!chunk.sim)
				continue;
			int cx = KeyCx(key), cy = KeyCy(key);
			if (inBox(cx, cy))
				continue;
			if (chunk.lastActiveTick < worstTick)
			{
				worstTick = chunk.lastActiveTick;
				worstKey = key;
				found = true;
			}
		}
		if (!found)
			break; // everything resident is inside the active box
		auto &chunk = chunks[worstKey];
		int cx = KeyCx(worstKey), cy = KeyCy(worstKey);
		std::cout << "ChunkWorld: force-sleeping chunk " << cx << "," << cy
		          << " (resident budget " << MaxResident << ")" << std::endl;
		if (ChunkIsEmpty(chunk))
			chunks.erase(worstKey);
		else
			SleepChunk(chunk, cx, cy, true);
	}
	RefreshDiagnostics();
}

void ChunkWorld::RefreshDiagnostics()
{
	diag.residentChunks = 0;
	diag.sleepingChunks = 0;
	diag.totalParticles = 0;
	for (auto &[key, chunk] : chunks)
	{
		if (chunk.sim)
		{
			diag.residentChunks++;
			diag.totalParticles += chunk.sim->NUM_PARTS;
		}
		else
		{
			diag.sleepingChunks++;
			if (chunk.snapshot)
				diag.totalParticles += chunk.snapshot->particlesCount;
		}
	}
}

std::vector<std::pair<int, int>> ChunkWorld::AllChunkKeys() const
{
	std::vector<std::pair<int, int>> keys;
	for (auto &[key, chunk] : chunks)
		keys.push_back({ KeyCx(key), KeyCy(key) });
	return keys;
}

// ---------------------------------------------------------------- halo
// [port v100.2.4] Per-tick seam halo (ghost cells) — design note
// section 12 item 10. Everything above this line of the tick (the
// handover machinery) moves particles BETWEEN chunks after decisions
// are made; the halo instead lets a chunk SEE across its seams while
// it decides. Before the chunk ticks, its outer CELL-wide frame —
// dead space as far as its own Simulation is concerned — is filled
// with read-only copies of the neighbouring chunks' facing interior
// band: particle occupancy (with the full particle state, so every
// property the engine consults reads true values) and the air/heat
// block values. Movement, support, displacement checks, reactions
// and heat conduction at the seam then behave as they do in the
// interior. Ownership never crosses: ghosts live in particle slots
// the allocator cannot hand out (see Simulation::haloBase), are
// never iterated, counted or saved, and are removed again before
// the tick ends. Modifications aimed at a ghost are dropped by the
// engine's [port] guards (the copy is refreshed from its owner next
// tick anyway); displacement of a ghost is refused outright, as if
// it were immovable. Neighbours that are absent or sleeping leave
// their part of the frame empty — the pre-halo behaviour there.

void ChunkWorld::InstallHaloFields(Simulation &sim, int cx, int cy)
{
	// Copy each frame block's air/heat values from the world-adjacent
	// block of the neighbouring chunk. Under the interior tiling a
	// chunk spans (XCELLS - 2) x (YCELLS - 2) living blocks and local
	// block b of chunk c sits at world block c * span + b - 1, so a
	// frame block always faces a neighbouring chunk's interior block
	// (block 1 or the last interior block). The air update inside
	// BeforeSim reads exactly these frame blocks when it diffuses
	// into the interior edge blocks.
	auto copyBlock = [&](int bx, int by) {
		int wbx = cx * (XCELLS - 2) + bx - 1;
		int wby = cy * (YCELLS - 2) + by - 1;
		int scx = FloorDiv(wbx, XCELLS - 2);
		int scy = FloorDiv(wby, YCELLS - 2);
		auto *src = ResidentSim(scx, scy);
		if (!src || src == &sim)
			return;
		int sbx = wbx - scx * (XCELLS - 2) + 1;
		int sby = wby - scy * (YCELLS - 2) + 1;
		sim.pv[by][bx] = src->pv[sby][sbx];
		sim.vx[by][bx] = src->vx[sby][sbx];
		sim.vy[by][bx] = src->vy[sby][sbx];
		sim.hv[by][bx] = src->hv[sby][sbx];
		sim.fvx[by][bx] = src->fvx[sby][sbx];
		sim.fvy[by][bx] = src->fvy[sby][sbx];
	};
	for (int by = 0; by < YCELLS; by++)
	{
		copyBlock(0, by);
		copyBlock(XCELLS - 1, by);
	}
	for (int bx = 1; bx < XCELLS - 1; bx++)
	{
		copyBlock(bx, 0);
		copyBlock(bx, YCELLS - 1);
	}
}

int ChunkWorld::InstallHaloParticles(Chunk &chunk, int cx, int cy, uint64_t &shortfalls)
{
	auto &sim = *chunk.sim;
	auto &haloSlots = chunk.haloSlots;
	haloSlots.clear();
	int installed = 0;
	// The 8 neighbours, indexed [dy + 1][dx + 1]; null when absent
	// or sleeping (that part of the frame stays empty then).
	Simulation *nbr[3][3] = {};
	bool anyNeighbour = false;
	for (int dy = -1; dy <= 1; dy++)
		for (int dx = -1; dx <= 1; dx++)
			if (dx || dy)
			{
				nbr[dy + 1][dx + 1] = ResidentSim(cx + dx, cy + dy);
				anyNeighbour = anyNeighbour || nbr[dy + 1][dx + 1] != nullptr;
			}
	if (!anyNeighbour)
		return 0;

	int cursor = NPART; // next ghost slot, descending from the array top
	bool full = false;  // latched when the array has no room left
	auto tryInstall = [&](unsigned entry, bool energy, Simulation &src, int lx, int ly, float shiftX, float shiftY) {
		if (!entry || full)
			return;
		// A frame cell already holding a real particle keeps it:
		// that particle is what this sim would have seen before the
		// halo existed, and the existing machinery (frame kill,
		// rescue scan) deals with it.
		if (energy ? sim.photons[ly][lx] : sim.pmap[ly][lx])
			return;
		if (cursor - 1 < sim.parts.active)
		{
			// The chunk is nearly full; degrade to a partial halo
			// rather than collide with real particle slots.
			full = true;
			shortfalls++;
			return;
		}
		int slot = --cursor;
		const auto &sp = src.parts.data[ID(entry)];
		auto &gp = sim.parts.data[slot];
		gp = sp;
		gp.x = sp.x + shiftX;
		gp.y = sp.y + shiftY;
		if (energy)
			sim.photons[ly][lx] = PMAP(slot, sp.type);
		else
			sim.pmap[ly][lx] = PMAP(slot, sp.type);
		haloSlots.push_back(slot);
		installed++;
	};
	// Walk the frame band. A frame local names, through WorldOf, a
	// world cell in a neighbouring chunk (frame locals map onto the
	// neighbours' territory — the seam's other side); the source
	// cell follows from the shared LocalOf conversion, so edges and
	// corners take the same path. The ghost's float position is the
	// source particle's, translated by the whole-chunk offset, so
	// its rounded cell is exactly the frame cell it registers in.
	for (int ly = 0; ly < YRES; ly++)
	{
		for (int lx = 0; lx < XRES; lx++)
		{
			if (!(lx < CELL || lx >= XRES - CELL || ly < CELL || ly >= YRES - CELL))
				continue;
			auto w = WorldOf(cx, cy, lx, ly);
			auto [scx, scy] = ChunkOf(w.X, w.Y);
			auto *src = nbr[scy - cy + 1][scx - cx + 1];
			if (!src)
				continue;
			auto sl = LocalOf(w.X, w.Y);
			float shiftX = float((scx - cx) * ChunkW);
			float shiftY = float((scy - cy) * ChunkH);
			tryInstall(src->pmap[sl.Y][sl.X], false, *src, lx, ly, shiftX, shiftY);
			tryInstall(src->photons[sl.Y][sl.X], true, *src, lx, ly, shiftX, shiftY);
		}
	}
	if (!haloSlots.empty())
	{
		sim.haloBase = cursor;
		sim.parts.allocCeiling = cursor;
	}
	return installed;
}

void ChunkWorld::RemoveHalo(Chunk &chunk)
{
	auto &sim = *chunk.sim;
	auto &haloSlots = chunk.haloSlots;
	if (sim.haloBase >= NPART)
	{
		haloSlots.clear();
		return;
	}
	// Clear every map registration that still names a ghost slot.
	// Ghosts were registered in the frame band and the engine paths
	// that could move a registration (the displacement swap above
	// all) refuse to touch them, so the band scan is exhaustive; a
	// real particle created into a frame cell during the tick has a
	// smaller id and is left alone.
	for (int ly = 0; ly < YRES; ly++)
	{
		for (int lx = 0; lx < XRES; lx++)
		{
			if (!(lx < CELL || lx >= XRES - CELL || ly < CELL || ly >= YRES - CELL))
				continue;
			if (sim.pmap[ly][lx] && ID(sim.pmap[ly][lx]) >= sim.haloBase)
				sim.pmap[ly][lx] = 0;
			if (sim.photons[ly][lx] && ID(sim.photons[ly][lx]) >= sim.haloBase)
				sim.photons[ly][lx] = 0;
		}
	}
	for (int slot : haloSlots)
		sim.parts.data[slot].type = PT_NONE;
	haloSlots.clear();
	sim.parts.allocCeiling = NPART;
	sim.haloBase = NPART;
}

// ---------------------------------------------------------------- seams

void ChunkWorld::ExchangeAirAndHeat(Simulation &a, Simulation &b, bool horizontal)
{
	auto relax = [](float &x, float &y) {
		float m = (x + y) * 0.5f;
		x = m;
		y = m;
	};
	// The paired air columns are the two that are adjacent IN THE
	// WORLD. Under the interior tiling (v100.2.1) those are a's last
	// interior air column and b's first interior air column: air block
	// column XCELLS-2 of a sits immediately west of block column 1 of
	// b. (v100.2.0 paired the frame columns XCELLS-1 and 0, which were
	// the world-adjacent pair under the old full-screen pitch; the
	// frame air columns themselves are inside each chunk's own dead
	// frame now and face nothing.)
	if (horizontal)
	{
		// a's right interior air column faces b's left interior one.
		for (int y = 0; y < YCELLS; y++)
		{
			relax(a.pv[y][XCELLS - 2], b.pv[y][1]);
			relax(a.vx[y][XCELLS - 2], b.vx[y][1]);
			relax(a.vy[y][XCELLS - 2], b.vy[y][1]);
			relax(a.hv[y][XCELLS - 2], b.hv[y][1]);
			relax(a.fvx[y][XCELLS - 2], b.fvx[y][1]);
			relax(a.fvy[y][XCELLS - 2], b.fvy[y][1]);
		}
	}
	else
	{
		// a's bottom interior air row faces b's top interior one.
		for (int x = 0; x < XCELLS; x++)
		{
			relax(a.pv[YCELLS - 2][x], b.pv[1][x]);
			relax(a.vx[YCELLS - 2][x], b.vx[1][x]);
			relax(a.vy[YCELLS - 2][x], b.vy[1][x]);
			relax(a.hv[YCELLS - 2][x], b.hv[1][x]);
			relax(a.fvx[YCELLS - 2][x], b.fvx[1][x]);
			relax(a.fvy[YCELLS - 2][x], b.fvy[1][x]);
		}
	}
	// Conductive heat exchange between the chunks' facing living
	// surfaces, using the same heat-capacity-weighted equilibrium the
	// engine computes between adjacent particles (design note 5.2).
	auto &sd = SimulationData::CRef();
	auto conduct = [&sd](Simulation &sa, int xa, int ya, Simulation &sb, int xb, int yb) {
		int ra = sa.pmap[ya][xa];
		int rb = sb.pmap[yb][xb];
		if (!ra || !rb)
			return;
		auto &pa = sa.parts[ID(ra)];
		auto &pb = sb.parts[ID(rb)];
		if (!pa.type || !pb.type)
			return;
		if (sd.IsHeatInsulator(pa) || sd.IsHeatInsulator(pb))
			return;
		float hca = sd.HeatCapacityOf(pa);
		float hcb = sd.HeatCapacityOf(pb);
		if (hca + hcb <= 0.0f)
			return;
		float pt = restrict_flt((pa.temp * hca + pb.temp * hcb) / (hca + hcb), MIN_TEMP, MAX_TEMP);
		pa.temp = pt;
		pb.temp = pt;
	};
	// The paired cells are the closest ones in which particles can
	// actually live: the engine kills anything in the outer CELL-wide
	// frame every tick, so the seam's living surfaces are column
	// XRES-CELL-1 of the western chunk and column CELL of the eastern
	// one (and the matching rows for a horizontal seam).
	if (horizontal)
	{
		for (int y = 0; y < YRES; y++)
			conduct(a, XRES - CELL - 1, y, b, CELL, y);
	}
	else
	{
		for (int x = 0; x < XRES; x++)
			conduct(a, x, YRES - CELL - 1, b, x, CELL);
	}
}

void ChunkWorld::DoAirAndHeatExchange()
{
	// Snapshot the key list: exchanges never create chunks, but keep the
	// iteration robust anyway.
	auto keys = AllChunkKeys();
	for (auto [cx, cy] : keys)
	{
		auto *a = ResidentSim(cx, cy);
		if (!a)
			continue;
		if (auto *b = ResidentSim(cx + 1, cy))
			ExchangeAirAndHeat(*a, *b, true);
		if (auto *b = ResidentSim(cx, cy + 1))
			ExchangeAirAndHeat(*a, *b, false);
	}
}

bool ChunkWorld::HandOverOne(Simulation &src, int id, bool photon, int dstCx, int dstCy, float localX, float localY)
{
	auto &sp = src.parts[id];
	if (!sp.type)
		return true; // already gone; nothing to do
	auto &sd = SimulationData::CRef();
	int t = sp.type;
	bool energy = (sd.elements[t].Properties & TYPE_ENERGY) != 0;
	auto *dst = WriteSim(dstCx, dstCy);
	int tx = std::clamp(int(localX + 0.5f), 0, XRES - 1);
	int ty = std::clamp(int(localY + 0.5f), 0, YRES - 1);
	int occupied = energy ? dst->photons[ty][tx] : dst->pmap[ty][tx];
	if (occupied)
	{
		diag.refusedHandovers++;
		return false;
	}
	int ni = dst->parts.Alloc();
	if (ni < 0)
	{
		diag.refusedHandovers++;
		std::cout << "ChunkWorld: handover refused, chunk " << dstCx << "," << dstCy << " is full" << std::endl;
		return false;
	}
	dst->parts[ni] = sp;
	dst->parts[ni].x = localX;
	dst->parts[ni].y = localY;
	if (energy)
		dst->photons[ty][tx] = PMAP(ni, t);
	else
		dst->pmap[ty][tx] = PMAP(ni, t);
	dst->NUM_PARTS += 1;
	dst->elementCount[t] += 1; // kill_part below decrements the source's
	src.kill_part(id);
	diag.handovers++;
	auto dit = chunks.find(Key(dstCx, dstCy));
	if (dit != chunks.end())
		dit->second.lastActiveTick = tickCount;
	(void)photon;
	return true;
}

// [port v100.2.6] The crossing barrier. During phase C each chunk
// recorded the cross-seam moves its particles attempted
// (Simulation::SeamCrossing): moves whose intended target lies in
// a neighbouring chunk, including moves refused at snapshot time
// because the target held a halo ghost. The records resolve here,
// sequentially in (cy, cx) chunk order and record order within a
// chunk — the same order for any thread count — against the
// neighbours' live post-tick state:
//
//   * The record is validated first: the particle must still be
//     the same particle (same slot, same type, still registered
//     in its origin cell). A particle that died, changed type or
//     moved on after recording drops its records (crossingsStale).
//   * Target free -> the particle is placed at its intended
//     position in the neighbour (crossingsCompleted).
//   * Target occupied, swap record, and the destination's own
//     eval_move still allows the mover to displace the occupant
//     -> the two particles change places (crossingsSwapped): the
//     cross-seam form of try_move's displacement swap.
//   * Otherwise the record stays queued for the barrier's next
//     pass (TickAll); if it never resolves, the particle stays in
//     its origin cell and retries next tick, like a blocked
//     interior move (crossingsRefused).
//
// The particle never leaves its origin cell before this point, so
// a refused or stale crossing costs it nothing — unlike the
// v100.2.0–v100.2.5 escape drain, where the mover was first staged
// into the seam column (only if that cell happened to be free) and
// the escape was discarded when the drain target was occupied.
// Transfers use HandOverOne's kill/alloc bookkeeping, so the
// particle count is conserved exactly: every kill below is paired
// with a placement, and a placement that cannot happen leaves the
// particle where it was.
int ChunkWorld::ProcessCrossings(Simulation &src, int srcCx, int srcCy)
{
	if (src.seamCrossings.empty())
		return 0;
	auto records = std::move(src.seamCrossings);
	src.seamCrossings.clear();
	std::vector<Simulation::SeamCrossing> retry;
	int progress = 0;
	auto &sd = SimulationData::CRef();
	for (auto &rec : records)
	{
		if (rec.id < 0 || rec.id >= NPART)
			continue;
		const auto &p = src.parts[rec.id];
		if (!p.type || p.type != rec.type)
		{
			diag.crossingsStale++;
			continue;
		}
		// Stickmen and fighters never migrate (design note section 6).
		if (p.type == PT_STKM || p.type == PT_FIGH || p.type == PT_STKM2)
			continue;
		int cellX = int(p.x + 0.5f), cellY = int(p.y + 0.5f);
		bool energy = (sd.elements[p.type].Properties & TYPE_ENERGY) != 0;
		unsigned reg = energy ? src.photons[cellY][cellX] : src.pmap[cellY][cellX];
		if (cellX != int(rec.originX + 0.5f) || cellY != int(rec.originY + 0.5f) || !reg || ID(reg) != rec.id)
		{
			diag.crossingsStale++;
			continue;
		}
		int dstCx = srcCx + rec.dx, dstCy = srcCy + rec.dy;
		auto *dst = WriteSim(dstCx, dstCy);
		// The intended target, clamped into the destination's
		// interior (a fast particle can aim past the far edge; it
		// lands at the edge and crosses again next tick).
		float txf = std::clamp(rec.targetX, CELL - 0.49f, XRES - CELL - 0.51f);
		float tyf = std::clamp(rec.targetY, CELL - 0.49f, YRES - CELL - 0.51f);
		int tx = int(txf + 0.5f), ty = int(tyf + 0.5f);
		unsigned occupied = energy ? dst->photons[ty][tx] : dst->pmap[ty][tx];
		if (!occupied)
		{
			int ni = dst->parts.Alloc();
			if (ni < 0)
			{
				retry.push_back(rec);
				continue;
			}
			dst->parts[ni] = p;
			dst->parts[ni].x = txf;
			dst->parts[ni].y = tyf;
			if (energy)
				dst->photons[ty][tx] = PMAP(ni, p.type);
			else
				dst->pmap[ty][tx] = PMAP(ni, p.type);
			dst->NUM_PARTS += 1;
			dst->elementCount[p.type] += 1; // kill_part below decrements the source's
			src.kill_part(rec.id);
			diag.crossingsCompleted++;
			progress++;
			auto dit = chunks.find(Key(dstCx, dstCy));
			if (dit != chunks.end())
				dit->second.lastActiveTick = tickCount;
			continue;
		}
		if (!rec.swap || energy)
		{
			retry.push_back(rec);
			continue;
		}
		// Displacement swap across the seam, re-validated against
		// the destination's live state: the occupant must still be
		// a particle the mover may displace.
		int qi = ID(occupied);
		const auto &q = dst->parts[qi];
		if (!q.type || dst->eval_move(p.type, tx, ty, nullptr) != 1)
		{
			retry.push_back(rec);
			continue;
		}
		Particle moverCopy = p;
		Particle occupantCopy = q;
		int moverType = p.type, occupantType = q.type;
		src.kill_part(rec.id);
		dst->kill_part(qi);
		// Each kill freed a slot in its own sim, so both placements
		// below always find room.
		int ni = dst->parts.Alloc();
		dst->parts[ni] = moverCopy;
		dst->parts[ni].x = txf;
		dst->parts[ni].y = tyf;
		dst->pmap[ty][tx] = PMAP(ni, moverType);
		dst->NUM_PARTS += 1;
		dst->elementCount[moverType] += 1;
		int oi = src.parts.Alloc();
		src.parts[oi] = occupantCopy;
		src.parts[oi].x = rec.originX;
		src.parts[oi].y = rec.originY;
		src.pmap[cellY][cellX] = PMAP(oi, occupantType);
		src.NUM_PARTS += 1;
		src.elementCount[occupantType] += 1;
		diag.crossingsSwapped++;
		progress++;
		auto dit = chunks.find(Key(dstCx, dstCy));
		if (dit != chunks.end())
			dit->second.lastActiveTick = tickCount;
	}
	src.seamCrossings = std::move(retry);
	return progress;
}

void ChunkWorld::HandoversFrom(Simulation &src, int srcCx, int srcCy)
{
	// The engine kills every particle in the outer CELL-wide frame on
	// every tick (SimulationImpl::UpdateParticles: "Kill a particle off
	// screen"), in every edge mode. So the seam scan covers the whole
	// frame band, and it runs BEFORE the chunks tick (TickAll): a frame
	// particle still moving outward is rescued into the neighbouring
	// chunk; one that is not moving outward dies in the frame exactly
	// as it would at the edge of the classic fixed world.
	struct Transfer
	{
		int id;
		bool photon;
		int dstCx, dstCy;
		float lx, ly;
	};
	std::vector<Transfer> transfers;
	std::set<int> seen;
	auto consider = [&](int cellValue, bool photon, int x, int y) {
		if (!cellValue)
			return;
		int id = ID(cellValue);
		if (!seen.insert(id).second)
			return;
		const auto &p = src.parts[id];
		if (!p.type)
			return;
		// Stickmen and fighters never migrate (design note section 6).
		if (p.type == PT_STKM || p.type == PT_FIGH || p.type == PT_STKM2)
			return;
		int dx = 0, dy = 0;
		if (x >= XRES - CELL && p.vx > 0.0f)
			dx = 1;
		else if (x < CELL && p.vx < 0.0f)
			dx = -1;
		if (y >= YRES - CELL && p.vy > 0.0f)
			dy = 1;
		else if (y < CELL && p.vy < 0.0f)
			dy = -1;
		if (!dx && !dy)
			return;
		// The kill frame exists on both sides of the seam, so the
		// rescued particle re-enters in the neighbour's first interior
		// band (the cells where particles can live): eastward, frame
		// cell c maps to CELL + (c - (XRES - CELL)); westward, to
		// (XRES - CELL - 1) - c. The float position is translated by
		// the integer cell delta, preserving the sub-cell offset.
		float lx = p.x, ly = p.y;
		if (dx == 1)
			lx = p.x - float(XRES - 2 * CELL);
		else if (dx == -1)
			lx = p.x + float((XRES - CELL - 1) - 2 * x);
		if (dy == 1)
			ly = p.y - float(YRES - 2 * CELL);
		else if (dy == -1)
			ly = p.y + float((YRES - CELL - 1) - 2 * y);
		transfers.push_back({ id, photon, srcCx + dx, srcCy + dy, lx, ly });
	};
	for (int y = 0; y < YRES; y++)
	{
		for (int x = 0; x < CELL; x++)
		{
			consider(src.pmap[y][x], false, x, y);
			consider(src.photons[y][x], true, x, y);
		}
		for (int x = XRES - CELL; x < XRES; x++)
		{
			consider(src.pmap[y][x], false, x, y);
			consider(src.photons[y][x], true, x, y);
		}
	}
	for (int x = 0; x < XRES; x++)
	{
		for (int y = 0; y < CELL; y++)
		{
			consider(src.pmap[y][x], false, x, y);
			consider(src.photons[y][x], true, x, y);
		}
		for (int y = YRES - CELL; y < YRES; y++)
		{
			consider(src.pmap[y][x], false, x, y);
			consider(src.photons[y][x], true, x, y);
		}
	}
	for (auto &tr : transfers)
		HandOverOne(src, tr.id, tr.photon, tr.dstCx, tr.dstCy, tr.lx, tr.ly);
}

void ChunkWorld::HandoversFromAll()
{
	auto keys = AllChunkKeys();
	for (auto [cx, cy] : keys)
	{
		if (auto *sim = ResidentSim(cx, cy))
			HandoversFrom(*sim, cx, cy);
	}
}

// ---------------------------------------------------------------- saves

namespace
{
	void PutU32(std::vector<char> &out, uint32_t v)
	{
		for (int i = 0; i < 4; i++)
			out.push_back(char((v >> (8 * i)) & 0xFF));
	}
	void PutU64(std::vector<char> &out, uint64_t v)
	{
		for (int i = 0; i < 8; i++)
			out.push_back(char((v >> (8 * i)) & 0xFF));
	}
	struct Reader
	{
		const std::vector<char> &data;
		size_t pos = 0;
		bool GetU32(uint32_t &v)
		{
			if (pos + 4 > data.size())
				return false;
			v = 0;
			for (int i = 0; i < 4; i++)
				v |= uint32_t(uint8_t(data[pos++])) << (8 * i);
			return true;
		}
		bool GetU64(uint64_t &v)
		{
			if (pos + 8 > data.size())
				return false;
			v = 0;
			for (int i = 0; i < 8; i++)
				v |= uint64_t(uint8_t(data[pos++])) << (8 * i);
			return true;
		}
		bool GetBytes(size_t n, std::vector<char> &out)
		{
			if (pos + n > data.size())
				return false;
			out.assign(data.begin() + pos, data.begin() + pos + n);
			pos += n;
			return true;
		}
	};
}

std::vector<char> ChunkWorld::Serialise(Vec2<int> cam)
{
	std::vector<char> out;
	out.insert(out.end(), { 'T', 'P', 'T', 'W' });
	// Format version 2 (v100.2.1): the per-chunk GameSave blobs are
	// unchanged from version 1; only the world geometry they tile in
	// changed (interior pitch, see ChunkWorld.h). Version 1 files
	// still load — their chunk contents are identical; only the
	// stored camera's world position is interpreted under the new
	// tiling, so a v1 world can reappear shifted by up to a frame
	// width per chunk of distance from the origin.
	PutU32(out, 2); // format version
	PutU32(out, uint32_t(cam.X));
	PutU32(out, uint32_t(cam.Y));
	PutU64(out, tickCount);
	PutU32(out, uint32_t(chunks.size()));
	for (auto &[key, chunk] : chunks)
	{
		PutU32(out, uint32_t(KeyCx(key)));
		PutU32(out, uint32_t(KeyCy(key)));
		std::unique_ptr<GameSave> save;
		const GameSave *toSerialise = nullptr;
		if (chunk.sim)
		{
			save = chunk.sim->Save(true, RES.OriginRect());
			toSerialise = save.get();
		}
		else
		{
			toSerialise = chunk.snapshot.get();
		}
		std::vector<char> blob;
		if (toSerialise)
		{
			// GameSave::Serialise's bool is not a success flag (upstream
			// callers ignore it); the bytes are the save.
			auto [ignored, bytes] = toSerialise->Serialise();
			(void)ignored;
			blob = std::move(bytes);
		}
		PutU32(out, uint32_t(blob.size()));
		out.insert(out.end(), blob.begin(), blob.end());
	}
	return out;
}

bool ChunkWorld::Deserialise(const std::vector<char> &data, Vec2<int> &camOut)
{
	chunks.clear();
	tickCount = 0;
	diag = Diagnostics{};
	if (data.size() < 4 || std::memcmp(data.data(), "TPTW", 4) != 0)
		return false;
	Reader r{ data, 4 };
	uint32_t version = 0, camX = 0, camY = 0, count = 0;
	uint64_t storedTick = 0;
	if (!r.GetU32(version) || (version != 1 && version != 2))
		return false;
	if (!r.GetU32(camX) || !r.GetU32(camY) || !r.GetU64(storedTick) || !r.GetU32(count))
		return false;
	if (count > 100000)
		return false;
	for (uint32_t i = 0; i < count; i++)
	{
		uint32_t cxu = 0, cyu = 0, len = 0;
		if (!r.GetU32(cxu) || !r.GetU32(cyu) || !r.GetU32(len))
		{
			chunks.clear();
			return false;
		}
		std::vector<char> blob;
		if (!r.GetBytes(len, blob))
		{
			chunks.clear();
			return false;
		}
		auto &chunk = chunks[Key(int32_t(cxu), int32_t(cyu))];
		try
		{
			chunk.snapshot = std::make_unique<GameSave>(blob);
		}
		catch (const std::exception &)
		{
			chunks.clear();
			return false;
		}
		chunk.lastActiveTick = 0;
	}
	tickCount = storedTick;
	camOut = { int32_t(camX), int32_t(camY) };
	RefreshDiagnostics();
	return true;
}
