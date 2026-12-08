#pragma once
// [port] Chunked infinite world (port v100.2.0). See docs/INFINITE-DESIGN.md
// for the full design. In short: the fixed 612x384 world becomes an
// unbounded grid of chunks; each chunk is one classic screen simulated by
// one unmodified upstream Simulation instance. This class owns the chunk
// map, ticks resident chunks in a deterministic order, performs the seam
// exchanges (particle handover, heat conduction, air relaxation), manages
// residency (active box, sleeping via GameSave snapshots, hard budgets),
// and serialises the whole world to/from the TPTW container format.
#include "SimulationConfig.h"
#include "Particle.h"
#include <cstdint>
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
	static constexpr int ChunkW = XRES; // 612
	static constexpr int ChunkH = YRES; // 384
	static constexpr int MaxResident = 16; // hard budget, see design note section 3
	static constexpr uint64_t SleepAfterTicks = 600; // idle ticks before a chunk outside the active box sleeps

	struct Chunk
	{
		std::unique_ptr<Simulation> sim;    // non-null while resident
		std::unique_ptr<GameSave> snapshot; // non-null while sleeping
		uint64_t lastActiveTick = 0;
		uint64_t activityChecksum = 0;
		bool checksumValid = false;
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
	void DrainEscapes(Simulation &src, int srcCx, int srcCy);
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
	static Vec2<int> ChunkOrigin(int cx, int cy)
	{
		return { cx * ChunkW, cy * ChunkH };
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
	// absent except the focus chunk, which FocusSim owns).
	void SetActiveBox(Vec2<int> cam);

	// One full world tick: every resident chunk ticks once in (cy, cx)
	// order, then seam exchanges, then residency management.
	void TickAll();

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
