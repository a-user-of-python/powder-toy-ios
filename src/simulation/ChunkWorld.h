#pragma once
// [port] Chunked infinite world (port v100.2.0). See docs/INFINITE-DESIGN.md
// for the full design. In short: the fixed 612x384 world becomes an
// unbounded grid of chunks; each chunk is one classic screen simulated by
// one unmodified upstream Simulation instance. This class owns the chunk
// map, ticks resident chunks in a deterministic order, performs the seam
// exchanges (particle handover, heat conduction, air relaxation), manages
// residency (active box, sleeping via GameSave snapshots, hard budgets),
// and serialises the whole world to/from the TPTW container format.
//
// [port v100.2.1] World geometry: chunks tile by their INTERIOR. The
// engine kills every particle in a chunk's outer CELL-wide frame on
// every tick, so a chunk's living cells are its interior
// [CELL, XRES-CELL) x [CELL, YRES-CELL) — 604x376 cells. World cell
// coordinates therefore tile at that pitch (ChunkW x ChunkH below):
// world cell w belongs to chunk ChunkOf(w) at sim-local cell
// LocalOf(w), which is always an interior cell. v100.2.0 tiled at the
// full 612x384 pitch instead, so every seam carried the two chunks'
// dead frames side by side — 8 permanently black cells at every chunk
// boundary on screen (third infinite-canvas device verdict). The
// single conversion implementation is LocalOf/WorldOf here; tool
// routing, sampling and compositing all go through them so display
// and input can never disagree about the geometry again.
#include "SimulationConfig.h"
#include "Particle.h"
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <utility>
#include <vector>

class Simulation;
class GameSave;
class FrameTime;

class ChunkWorld
{
public:
	// Tiling pitch = the chunk interior (v100.2.1, see the header
	// comment): a chunk contributes ChunkW x ChunkH living cells to
	// the world; its CELL-wide frame exists only inside its Simulation.
	static constexpr int ChunkW = XRES - 2 * CELL; // 604
	static constexpr int ChunkH = YRES - 2 * CELL; // 376
	static constexpr int MaxResident = 16; // hard budget, see design note section 3
	static constexpr uint64_t SleepAfterTicks = 600; // idle ticks before a chunk outside the active box sleeps

	struct Chunk
	{
		std::unique_ptr<Simulation> sim;    // non-null while resident
		std::unique_ptr<GameSave> snapshot; // non-null while sleeping
		uint64_t lastActiveTick = 0;
		uint64_t activityChecksum = 0;
		bool checksumValid = false;
		// [port v100.2.4] Ghost slots installed in this chunk's frame
		// by the halo for the tick currently running (v100.2.5: per
		// chunk, so ticks can run in parallel).
		std::vector<int> haloSlots;
	};

	struct Diagnostics
	{
		int residentChunks = 0;
		int sleepingChunks = 0;
		int totalParticles = 0;
		uint64_t forceSleeps = 0;
		uint64_t refusedHandovers = 0;
		uint64_t handovers = 0;
		uint64_t sleeps = 0;
		uint64_t wakes = 0;
		// [port v100.2.4] Halo: ghost copies installed during the most
		// recent TickAll, and (cumulative) ghost cells skipped because
		// the particle array had no room left for them.
		uint64_t haloGhosts = 0;
		uint64_t haloShortfalls = 0;
		// [port v100.2.5] Cumulative chunk-ticks skipped by the idle
		// fast path (empty chunk, air at its fixed point).
		uint64_t idleSkips = 0;
		// [port v100.2.6] Seam-crossing outcomes at the post-tick
		// barrier (cumulative): crossingsCompleted placed the
		// particle in the neighbour, crossingsSwapped exchanged it
		// with the target's occupant, crossingsRefused never
		// resolved during the barrier (the particle stays and
		// retries next tick), crossingsStale failed validation
		// (the particle died, changed type or moved on after
		// recording).
		uint64_t crossingsCompleted = 0;
		uint64_t crossingsSwapped = 0;
		uint64_t crossingsRefused = 0;
		uint64_t crossingsStale = 0;
	};

private:
	// Key packs (cy, cx) so map iteration order is cy-major, cx-minor:
	// the deterministic tick order of design note section 4.
	static int64_t Key(int cx, int cy)
	{
		return (int64_t(int64_t(cy) << 32) | int64_t(uint32_t(cx)));
	}
	static int KeyCx(int64_t key) { return int(int32_t(key & 0xFFFFFFFF)); }
	static int KeyCy(int64_t key) { return int(int32_t(key >> 32)); }

	std::map<int64_t, Chunk> chunks;
	uint64_t tickCount = 0;
	Vec2<int> activeCam = { 0, 0 }; // world coords of the camera window's top-left cell
	FrameTime *frameTime = nullptr;
	Diagnostics diag;

	static int FloorDiv(int a, int b)
	{
		int q = a / b;
		if ((a % b != 0) && ((a < 0) != (b < 0)))
			q--;
		return q;
	}

	Chunk &CreateChunk(int cx, int cy); // allocates a fresh resident chunk
	// [port v100.2.4] Per-tick seam halo (ghost cells), see
	// docs/INFINITE-DESIGN.md section 12 item 10. InstallHaloFields
	// runs before the chunk's BeforeSim (the air update consumes the
	// copied frame values), InstallHaloParticles after it (BeforeSim
	// rebuilds the particle map from the real particles, which would
	// erase ghost registrations), RemoveHalo right after the tick.
	// Returns the number of ghosts installed.
	void InstallHaloFields(Simulation &sim, int cx, int cy);
	int InstallHaloParticles(Chunk &chunk, int cx, int cy, uint64_t &shortfalls);
	void RemoveHalo(Chunk &chunk);
	// [port v100.2.5] Parallel ticking: a small persistent thread
	// pool runs the per-chunk phases of TickAll. The phases are
	// barrier-separated and every cross-chunk read happens where the
	// source state is fully written, so the result is identical for
	// any thread count (asserted by the test suite).
	struct Pool;
	std::unique_ptr<Pool> pool;
	int poolThreads = 0; // worker count the pool was built with
	int threadCount = 0; // 0 = hardware concurrency (clamped), 1 = serial
	int EffectiveThreads() const;
	// [port v100.2.5] Test hook: when >= 0, every Simulation this
	// world creates (including chunks spawned mid-run by falling
	// particles) gets a deterministic per-chunk RNG seed instead of
	// upstream's time(nullptr) seeding, so a test can replay a world
	// exactly. The game never sets this.
	int rngSeedBase = -1;
	void ApplyRngSeed(Simulation *sim, int cx, int cy) const;
	void ParallelFor(int n, const std::function<void(int)> &fn);
	// [port v100.2.5] Idle fast path: a chunk with no particles, no
	// pending EMP trigger, no Newtonian gravity and air exactly at
	// its fixed point (no pressure/velocity anywhere, heat at
	// ambient) provably ticks to itself, so its tick is skipped
	// until a handover, a tool write or the seam exchange gives it
	// something to do (all of which change the scanned state).
	bool ChunkIsIdleEligible(const Chunk &chunk) const;
	// [port v100.2.6] Resolve one chunk's recorded seam crossings
	// against the neighbours' post-tick state (the barrier step of
	// TickAll). Records that cannot resolve yet stay in the chunk's
	// list for the barrier's next pass; the return value is how
	// many crossings completed or swapped in this pass. See
	// Simulation::SeamCrossing.
	int ProcessCrossings(Simulation &src, int srcCx, int srcCy);
	void SleepChunk(Chunk &chunk, int cx, int cy, bool force);
	bool ChunkIsEmpty(const Chunk &chunk) const;
	uint64_t ActivityChecksum(const Simulation &sim) const;
	void ExchangeAirAndHeat(Simulation &a, Simulation &b, bool horizontal);
	void HandoversFrom(Simulation &src, int srcCx, int srcCy);
	bool HandOverOne(Simulation &src, int id, bool photon, int dstCx, int dstCy, float localX, float localY);

public:
	ChunkWorld();
	~ChunkWorld();

	// Sets the FrameTime handed to chunk simulations; also propagates to
	// every currently resident chunk.
	void SetFrameTime(FrameTime *newFrameTime);

	static std::pair<int, int> ChunkOf(int wx, int wy)
	{
		return { FloorDiv(wx, ChunkW), FloorDiv(wy, ChunkH) };
	}
	// World cell coords of the chunk's interior top-left cell (its
	// sim-local (CELL, CELL)).
	static Vec2<int> ChunkOrigin(int cx, int cy)
	{
		return { cx * ChunkW, cy * ChunkH };
	}
	// The single world -> sim-local conversion (v100.2.1): the result
	// is always an interior cell of ChunkOf(wx, wy), and adjacent
	// world cells map to adjacent locals — the same chunk's next
	// interior cell, or the neighbouring chunk's first interior cell
	// across a seam. No world cell maps into a frame, so nothing the
	// player can point at is dead space.
	static Vec2<int> LocalOf(int wx, int wy)
	{
		auto [cx, cy] = ChunkOf(wx, wy);
		return { wx - cx * ChunkW + CELL, wy - cy * ChunkH + CELL };
	}
	// Inverse of LocalOf: the world cell of a chunk's sim-local cell.
	// Only meaningful for interior locals; frame locals map onto the
	// neighbouring chunk's territory, which is exactly why the world
	// has no coordinates for them.
	static Vec2<int> WorldOf(int cx, int cy, int lx, int ly)
	{
		return { cx * ChunkW + lx - CELL, cy * ChunkH + ly - CELL };
	}

	// Drop every chunk and recreate a single empty origin chunk.
	void Reset();

	// The chunk containing the camera window's centre; always resident
	// afterwards (allocated empty if absent, woken if sleeping).
	Simulation *FocusSim(Vec2<int> cam);
	// Resident chunk or nullptr; never allocates, never wakes.
	Simulation *ResidentSim(int cx, int cy);
	// Resident chunk, allocating/waking as needed (a write is about to happen).
	Simulation *WriteSim(int cx, int cy);
	bool HasChunk(int cx, int cy) const { return chunks.count(Key(cx, cy)) != 0; }
	bool IsResident(int cx, int cy)
	{
		auto it = chunks.find(Key(cx, cy));
		return it != chunks.end() && it->second.sim != nullptr;
	}

	// Keep the chunks intersecting the window at cam, plus their
	// 8-neighbourhood, resident (waking sleeping ones; absent ones stay
	// absent except the focus chunk, which FocusSim owns). With the
	// interior tiling pitch (v100.2.1) a misaligned window can touch
	// 3x3 chunks, so the box can reach 5x5 in rare alignments; the
	// resident budget in TickAll yields to the box in that case (it
	// only force-sleeps chunks outside it).
	void SetActiveBox(Vec2<int> cam);

	// One full world tick: every resident chunk ticks once (the
	// per-chunk phases may run in parallel; seam exchanges and
	// residency management are sequential, in (cy, cx) order).
	void TickAll();
	// [port v100.2.5] Worker threads for the parallel tick phases;
	// 0 (default) = hardware concurrency clamped to [1, 8]. The tick
	// result does not depend on this number.
	void SetThreadCount(int n) { threadCount = n; }
	// [port v100.2.5] See rngSeedBase. -1 (default) = upstream
	// time-based seeding. Also reseeds every currently resident
	// simulation (Reset() creates the origin chunk before a test
	// can set this).
	void SetRngSeedBase(int base);

	uint64_t GetTickCount() const { return tickCount; }
	void SetTickCount(uint64_t newTickCount) { tickCount = newTickCount; }
	const Diagnostics &GetDiagnostics() { return diag; }
	void RefreshDiagnostics();
	int ChunkCount() const { return int(chunks.size()); }
	// All existing chunk keys, in (cy, cx) order.
	std::vector<std::pair<int, int>> AllChunkKeys() const;

	// World save format (design note section 10): magic "TPTW", version,
	// camera, tick count, then per chunk its key and the OPS serialisation
	// of that chunk's own GameSave.
	std::vector<char> Serialise(Vec2<int> cam);
	// Rebuild the chunk map from Serialise() output. Returns false on any
	// format problem; the world is left empty in that case.
	bool Deserialise(const std::vector<char> &data, Vec2<int> &camOut);

	// Test/diagnostic hooks (also used by the seam code paths in TickAll).
	void DoHandovers() { HandoversFromAll(); }
	void DoAirAndHeatExchange();
private:
	void HandoversFromAll();
};
