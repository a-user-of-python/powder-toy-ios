#pragma once
#include "Particle.h"
#include "Stickman.h"
#include "WallType.h"
#include "Sign.h"
#include "ElementDefs.h"
#include "BuiltinGOL.h"
#include "MenuSection.h"
#include "AccessProperty.h"
#include "CoordStack.h"
#include "common/tpt-rand.h"
#include "gravity/Gravity.h"
#include "graphics/RendererFrame.h"
#include "Element.h"
#include "SimulationConfig.h"
#include "SimulationSettings.h"
#include <cstring>
#include <cstddef>
#include <vector>
#include <array>
#include <memory>
#include <optional>

constexpr int CHANNELS = int(MAX_TEMP - 73) / 100 + 2;

class FrameTime;
class Snapshot;
class Brush;
struct SimulationSample;
struct matrix2d;
struct vector2d;

class Simulation;
class Renderer;
class Air;
class GameSave;

class Parts
{
	int pfree;

public:
	std::array<Particle, NPART> data;
	// initialized in clear_sim
	int active;
	// [port] Seam halo (v100.2.4, docs/INFINITE-DESIGN.md section 12):
	// while the owning Simulation's halo is installed, Alloc never
	// hands out a slot at or above this ceiling — the slots above it
	// hold the halo's read-only ghost copies. NPART (the default, and
	// the value Reset restores) means no halo and upstream behaviour.
	int allocCeiling = NPART;

	operator const Particle *() const
	{
		return data.data();
	}

	operator Particle *()
	{
		return data.data();
	}

	Parts()
	{
		Reset();
	}

	Parts(const Parts &other) = default;

	Parts &operator =(const Parts &other)
	{
		std::copy(other.data.begin(), other.data.begin() + other.active, data.begin());
		active = other.active;
		pfree = other.pfree;
		return *this;
	}

	Parts(const Parts &&other) = delete;
	Parts &operator =(const Parts &&other) = delete;

	void Reset();
	void Free(int i);
	int Alloc();
	void Flatten();

	bool MaxPartsReached() const
	{
		return pfree == -1 && active >= NPART;
	}
};

struct RenderableSimulation
{
	GravityInput gravIn;
	GravityOutput gravOut; // invariant: when grav is empty, this is in its default-constructed state
	bool gravForceRecalc = true;
	std::vector<sign> signs;

	int currentTick = 0;
	int emp_decor = 0;

	playerst player;
	playerst player2;
	playerst fighters[MAX_FIGHTERS]; //Defined in Stickman.h

	float vx[YCELLS][XCELLS];
	float vy[YCELLS][XCELLS];
	float pv[YCELLS][XCELLS];
	float hv[YCELLS][XCELLS];

	unsigned char bmap[YCELLS][XCELLS];
	unsigned char emap[YCELLS][XCELLS];

	Parts parts;
	int pmap[YRES][XRES];
	int photons[YRES][XRES];

	int aheat_enable = 0;

	bool useLuaCallbacks = false;
};

class Simulation : public RenderableSimulation
{
public:
	GravityPtr grav;
	std::unique_ptr<Air> air;

	RNG rng;

	int replaceModeSelected = 0;
	int replaceModeFlags = 0;
	int debug_nextToUpdate = 0;
	int debug_mostRecentlyUpdated = -1; // -1 when between full update loops
	int elementCount[PT_NUM];
	int ISWIRE = 0;
	bool force_stacking_check = false;
	int emp_trigger_count = 0;
	bool etrd_count_valid = false;
	int etrd_life0_count = 0;
	int lightningRecreate = 0;
	bool gravWallChanged = false;

	Particle portalp[CHANNELS][8][80];
	int wireless[CHANNELS][2];

	int CGOL = 0;
	int GSPEED = 1;
	unsigned int gol[YRES][XRES][5];

	float fvx[YCELLS][XCELLS];
	float fvy[YCELLS][XCELLS];
	int Element_LOLZ_lolz[XRES/9][YRES/9];
	int Element_LOVE_love[XRES/9][YRES/9];
	int Element_PSTN_tempParts[std::max(XRES, YRES)];
	int Element_PPIP_ppip_changed;

	unsigned int pmap_count[YRES][XRES];

	int edgeMode = EDGE_VOID;
	// [port] Chunked world support (v100.2.0, docs/INFINITE-DESIGN.md):
	// when inChunkWorld is set, Simulation::move() does not kill a
	// particle whose move ends in the outer CELL frame (the classic
	// behaviour); it records a SeamCrossing instead, which the
	// owning ChunkWorld resolves into the neighbouring chunk after
	// every chunk has ticked. Inert (and the classic behaviour
	// fully preserved) when false.
	bool inChunkWorld = false;
	// [port v100.2.6] Seam crossings. When a particle's move ends in
	// the frame — its intended target is the neighbouring chunk's
	// interior — or a move is refused only because its target holds
	// a halo ghost, the attempt is recorded here with the INTENDED
	// target (translated into neighbour-local coordinates) and the
	// particle stays in its origin cell for the rest of the tick.
	// The owning ChunkWorld resolves the records after every chunk
	// has ticked (the barrier), against the neighbours' post-tick
	// state: free target -> the particle is placed there; a swap
	// record whose target still holds a displaceable particle ->
	// the two particles change places across the seam; otherwise
	// the particle simply stays and retries next tick, like a
	// blocked interior move. v100.2.0–v100.2.5 instead clamped the
	// mover into the last interior cell and queued a post-tick
	// "escape" transfer: the staging cell's occupancy gated every
	// diagonal crossing (measured: ~3,000 staging refusals vs ~150
	// recorded escapes in a 460-tick sand pour), which made seams
	// into walls for flowing powders — see docs/INFINITE-DESIGN.md
	// section 12 item 13.
	struct SeamCrossing
	{
		int id;
		int dx;
		int dy;
		float originX; // this sim's local float position at recording time
		float originY;
		float targetX; // intended float position, neighbour-local
		float targetY;
		int type;
		bool swap; // the target held a ghost the mover may displace
	};
	std::vector<SeamCrossing> seamCrossings;
	// Record a seam crossing for particle i. (originX, originY) is
	// the particle's current float position; (srcTargetX,
	// srcTargetY) is the intended float target in THIS sim's local
	// coordinates (inside or beyond the frame). The neighbour
	// direction and the neighbour-local target are derived here.
	void RecordSeamCrossing(int i, float originX, float originY, float srcTargetX, float srcTargetY, bool swap);
	// [port] Seam halo (v100.2.4, docs/INFINITE-DESIGN.md section 12):
	// while this chunk ticks, the ChunkWorld installs read-only
	// copies of the neighbouring chunks' edge particles ("ghosts")
	// in this sim's frame cells, in particle slots [haloBase, NPART),
	// so movement, displacement checks, reactions and heat conduction
	// at the seam see the real world instead of an empty frame.
	// haloBase == NPART means no halo is installed. Ghosts are never
	// iterated (UpdateParticles stops at parts.active, and
	// Parts::Alloc is capped at haloBase while they exist), never
	// counted in NUM_PARTS/elementCount, never saved; the ChunkWorld
	// removes them again right after the tick. Engine paths that
	// would modify a ghost (kill_part, part_change_type, the
	// create_part replacement and spark paths, the try_move
	// displacement swap) drop the modification instead.
	int haloBase = NPART;
	bool IsHalo(int id) const { return id >= haloBase; }
	// [port v100.2.6] Seam-crossing instrumentation: cumulative
	// counters for the seam paths, written by the engine, read only
	// by diagnostics/tests (never by the physics). They exist so a
	// seam stall can be attributed to a mechanism with numbers.
	uint64_t seamCrossingsRecorded = 0;    // RecordSeamCrossing calls
	uint64_t seamGhostBlocks = 0;          // try_move: move refused because the target cell holds a halo ghost (a blocked crossing is recorded)
	uint64_t seamGhostSwapRefusals = 0;    // try_move: displacement swap refused against a halo ghost (a swap crossing is recorded)
	int gravityMode = GRAV_VERTICAL;
	float customGravityX = 0;
	float customGravityY = 0;
	int legacy_enable = 0;
	int water_equal_test = 0;
	int pretty_powder = 0;
	int sandcolour_frame = 0;
	int deco_space = DECOSPACE_SRGB;

	// initialized in clear_sim
	bool elementRecount;
	unsigned char fighcount; //Contains the number of fighters
	uint64_t frameCount;
	bool ensureDeterminism;

	// initialized very late >_>
	int NUM_PARTS;
	int sandcolour;
	int sandcolour_interface;

	void Load(const GameSave *save, bool includePressure, Vec2<int> blockP); // block coordinates
	std::unique_ptr<GameSave> Save(bool includePressure, Rect<int> partR); // particle coordinates
	void SaveSimOptions(GameSave &gameSave);
	SimulationSample GetSample(int x, int y);

	std::unique_ptr<Snapshot> CreateSnapshot() const;
	void Restore(const Snapshot &snap);

	int is_blocking(int t, int x, int y) const;
	int is_boundary(int pt, int x, int y) const;
	int find_next_boundary(int pt, int *x, int *y, int dm, int *em, bool reverse) const;
	void photoelectric_effect(int nx, int ny);
	int do_move(int i, int x, int y, float nxf, float nyf);
	bool move(int i, int x, int y, float nxf, float nyf);
	int try_move(int i, int x, int y, int nx, int ny);
	int eval_move(int pt, int nx, int ny, unsigned *rr) const;

	struct PlanMoveResult
	{
		int fin_x, fin_y, clear_x, clear_y;
		float fin_xf, fin_yf, clear_xf, clear_yf;
		float vx, vy;
	};
	template<bool UpdateEmap, class Sim>
	static PlanMoveResult PlanMove(Sim &sim, int i, int x, int y);

	bool IsWallBlocking(int x, int y, int type) const;
	void create_cherenkov_photon(int pp);
	void create_gain_photon(int pp);
	void kill_part(int i);
	bool FloodFillPmapCheck(int x, int y, int type) const;
	int flood_prop(int x, int y, const AccessProperty &changeProperty);
	bool flood_water(int x, int y, int i);
	int FloodINST(int x, int y);
	void detach(int i);
	bool part_change_type(int i, int x, int y, int t);
	//int InCurrentBrush(int i, int j, int rx, int ry);
	//int get_brush_flags();
	int create_part(int p, int x, int y, int t, int v = -1);
	int createPartTempVel(int i, int x, int y, int t);
	void delete_part(int x, int y);
	void get_sign_pos(int i, int *x0, int *y0, int *w, int *h);
	int is_wire(int x, int y);
	int is_wire_off(int x, int y);
	void set_emap(int x, int y);
	int parts_avg(int ci, int ni, int t);
	virtual void UpdateParticles(int start, int end) = 0; // Dispatches an update to the range [start, end).
	void SimulateGoL();
	void RecalcFreeParticles(bool do_life_dec);
	void CheckStacking();
	void BeforeSim(bool willUpdate);
	void AfterSim();
	void clear_area(int area_x, int area_y, int area_w, int area_h);

	void SetEdgeMode(int newEdgeMode);
	void SetDecoSpace(int newDecoSpace);

	//Drawing Deco
	void ApplyDecoration(int x, int y, int colR, int colG, int colB, int colA, int mode);
	void ApplyDecorationPoint(int x, int y, int colR, int colG, int colB, int colA, int mode, Brush const &cBrush);
	void ApplyDecorationLine(int x1, int y1, int x2, int y2, int colR, int colG, int colB, int colA, int mode, Brush const &cBrush);
	void ApplyDecorationBox(int x1, int y1, int x2, int y2, int colR, int colG, int colB, int colA, int mode);
	bool ColorCompare(const RendererFrame &frame, int x, int y, int replaceR, int replaceG, int replaceB);
	void ApplyDecorationFill(const RendererFrame &frame, int x, int y, int colR, int colG, int colB, int colA, int replaceR, int replaceG, int replaceB);

	//Drawing Walls
	int CreateWalls(int x, int y, int rx, int ry, int wall, Brush const *cBrush);
	void CreateWallLine(int x1, int y1, int x2, int y2, int rx, int ry, int wall, Brush const *cBrush);
	void CreateWallBox(int x1, int y1, int x2, int y2, int wall);
	int FloodWalls(int x, int y, int wall, int bm);

	//Drawing Particles
	int CreateParts(int p, int positionX, int positionY, int c, Brush const &cBrush, int flags);
	int CreateParts(int p, int x, int y, int rx, int ry, int c, int flags);
	int CreatePartFlags(int p, int x, int y, int c, int flags);
	void CreateLine(int x1, int y1, int x2, int y2, int c, Brush const &cBrush, int flags);
	void CreateLine(int x1, int y1, int x2, int y2, int c);
	void CreateBox(int p, int x1, int y1, int x2, int y2, int c, int flags);
	int FloodParts(int x, int y, int c, int cm, int flags);

	void GetGravityField(int x, int y, float particleGrav, float newtonGrav, float & pGravX, float & pGravY) const;

	int get_wavelength_bin(int *wm);
	struct GetNormalResult
	{
		bool success;
		float nx, ny;
		int lx, ly, rx, ry;
	};
	GetNormalResult get_normal(int pt, int x, int y, float dx, float dy) const;
	template<bool PhotoelectricEffect, class Sim>
	static GetNormalResult get_normal_interp(Sim &sim, int pt, float x0, float y0, float dx, float dy);
	void clear_sim();
	Simulation();
	virtual ~Simulation();

	void EnableNewtonianGravity(bool enable);

	FrameTime *frameTime = nullptr;

	static std::unique_ptr<Simulation> Factory();

private:
	CoordStack& getCoordStackSingleton();

	void ResetNewtonianGravity(GravityInput newGravIn, GravityOutput newGravOut);
	void DispatchNewtonianGravity();
	void UpdateGravityMask();
};
