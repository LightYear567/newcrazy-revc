#include "common.h"
#include "main.h"

#include "Destruction3D.h"
#include "Entity.h"
#include "Building.h"
#include "World.h"
#include "ModelInfo.h"
#include "SimpleModelInfo.h"
#include "ColModel.h"
#include "Collision.h"
#include "Camera.h"
#include "Timer.h"
#include "General.h"
#include "Sprite.h"
#include "Draw.h"
#include "Ped.h"
#include "PlayerPed.h"
#include "Wanted.h"
#include "NuclearBombFX.h"
#include "NuclearBomb.h"
#include "crossplatform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <vector>
#include <algorithm>

// Runtime map destruction.
//
// The static map is shared geometry: every instance of a model draws the same
// RpGeometry and collides against the same CColModel. A blast therefore cannot
// touch either one directly. Instead the entity that was hit gets its own carved
// copy of both:
//
//   atomic geometry -> triangles outside the blast sphere, plus a conical cap that
//                       closes the crater so the building still reads as solid
//   colmodel        -> same carving on the collision mesh, so the hole is real
//
// The removed triangles are handed to a small Im3D debris system (no entities, no
// geometries, no CObjects - the object pool is only 460 slots and is already the
// subject of a past bug). Nothing is serialized: the state lives on the entity and
// in the registry below, and Shutdown() puts the original geometry back.

enum {
	MAX_DAMAGED_ENTITIES = CDestruction3D::MAX_DAMAGED_ENTITIES,
	// The ceiling on a single model the carver will touch. It used to be 20000,
	// which quietly excluded the detailed west-island towers -- they are exactly
	// the buildings a player fires a rocket at. 40000 triangles is a 120k-vertex
	// rebuild, around 6 MB of scratch, which is nothing next to streaming.
	MAX_SOURCE_TRIS = 40000,
	// Collapse rubble never expires, and a staged collapse keeps the whole
	// falling mass alive at once, so the pool has to be much larger than the
	// blast-rubble one. A collapse now covers the whole section instead of
	// sampling one triangle in eight, which is what put real volume on the
	// ground -- at ~2.4 kB per chunk (MAX_CHUNK_TRIS below), 4000 of them is
	// 9.6 MB of BSS and about 129k triangles if every one were on screen. The
	// sink path plans up to SINK_MAX_CHUNKS (2000) stones for one building, and
	// the pool has to hold a tower's field plus a second building's worth.
	// 4000 was enough for one collapse at a time. The nuclear warhead brings a
	// whole block down at once (OnExplosion hands out every building a share of
	// NUKE_PIECE_BUDGET pieces), and 4000 slots hold barely three of those
	// buildings -- the rest of the block came down into a pool that had already
	// recycled the rubble from the near end of the street. 10000 is 27 MB of BSS
	// and about 320k triangles if every one of them were on screen at once,
	// which the 150 m draw cut and the settled-chunk fast path never allow.
	// 10000 was enough for one block-wide blast. A whole-map shockwave gives
	// every distant building ten large pieces of its own, and those pieces are
	// cheap (one stone each, simplified physics), so the pool is doubled rather
	// than letting the far ring evict the near ruins. Far-LOD stones carry a
	// 30 s lifetime, so the pool drains itself after the wave has passed.
	MAX_CHUNKS = 20000,
	// The pool is split in two. Near-field ruins use [0, NEAR_CHUNK_CAP) with
	// the FIFO/expiry eviction rules; far-LOD stones from a whole-map wave use
	// [NEAR_CHUNK_CAP, MAX_CHUNKS) as a plain ring, so placing one is O(1) and
	// a five-thousand-building wave never linearly scans a full pool per stone.
	NEAR_CHUNK_CAP = 8000,
	// A chunk is one rigid piece of rubble, and it may only hold slabs that were
	// touching: four of them (eight triangles each) is the most that still reads
	// as one broken-off mass. Packing eight was cheap in draw calls and wrong in
	// physics -- the chunk fell and landed as one body, so the seven pieces that
	// were not the lowest were left hanging where their wall used to be.
	MAX_CHUNK_TRIS = 32,
	// Eight texture slots ran out after a couple of buildings, and every chunk
	// past them fell back to "no raster", which is what made the rubble render
	// as flat black sheets.
	MAX_CARVE_TEX = 32,
	// Im3D batch size. A 32-triangle chunk is 96 vertices, so 8192 holds 85 of
	// them before a flush; RwImVertexIndex is 16 bit, so this cannot go past
	// 65535 anyway.
	SCRATCH_VERTS = 8192,

	DEBRIS_LIFE_MS = 9000,
	DEBRIS_LIFE_VARIANCE_MS = 2000,
	DEBRIS_FADE_MS = 1200,
	GROUND_CHECK_MS = 60,
	// Default vertex jitter for a fresh chunk, in percent of its own radius.
	// See ShapeNoise: this is what stops every slab from being a clean polygon.
	// A sink stone overrides it with a much bigger figure -- it is a boulder, not
	// a piece of wall.
	CHUNK_SHAPE_JITTER_PCT = 7,

	// Longest edge a debris triangle may keep, in metres. A car door panel is
	// roughly this size and reads as rubble at the distance the player sees it.
	DEBRIS_MAX_EDGE_CM = 70,
	DEBRIS_SPLIT_DEPTH = 5,
	DEBRIS_MAX_SOURCE_TRIS = 1024,

	// Big rubble. A wall that only ever breaks into gravel reads as sand, so the
	// same removed triangles also produce 1-5 m blocks with real thickness. The
	// target size is drawn per piece, which is what gives the pile a mix of
	// slab-sized and brick-sized chunks.
	BIG_DEBRIS_MIN_CM = 100,
	BIG_DEBRIS_MAX_CM = 500,
	BIG_DEBRIS_PER_BLAST = 26,
	BIG_DEBRIS_SPLIT_DEPTH = 7,
	// Shortest altitude a block may keep, in percent of its longest side. Below
	// this the piece is a blade, not a block, and it shows on screen.
	BIG_DEBRIS_MIN_ASPECT_PCT = 45,

	// Amplitude of the rim noise, in percent of the carve radius. Zero gives the
	// perfect disc that reads as a stencil; 22 % gives lobes of a third of the
	// radius without letting the hole wander off the wall it was aimed at.
	RIM_NOISE_AMP = 22,

	// Whole-building collapse. The shell is a single-layer surface, so what
	// matters is how much of it is gone -- but measured per height band, not
	// over the whole model. A hundred-metre tower has six thousand square
	// metres of wall; blasting away an entire floor is a rounding error against
	// that total, which is why the west-island towers never came down while a
	// three-storey shop folded after two grenades.
	//
	// A band that has lost this much of its own surface has nothing left to
	// carry the load above it: that is the failure plane, and it is what the
	// staging below is anchored to.
	COLLAPSE_BAND_PCT = 55,
	COLLAPSE_BANDS = 12,			// height bands the shell is bucketed into
	// A single warhead must never delete a building: one rocket takes a bite,
	// it does not level the block. Two separate hits are required, unless that
	// one hit already took most of its band.
	COLLAPSE_MIN_AREA_M2 = 25,
	COLLAPSE_MIN_HITS = 2,
	COLLAPSE_OBLITERATE_PCT = 78,
	// How many chunks a section may become. This is a safety valve for the pool,
	// not a look budget: 8 slabs per chunk (MAX_CHUNK_TRIS / 8) times 320 chunks
	// is 2560 slabs, which covers the facade of a large tower completely. A
	// section bigger than that is thinned evenly rather than eaten from one end.
	COLLAPSE_MAX_BLOCKS = 320,
	// A collapse with no stage to it -- too short to fold, or hit at the roof --
	// dumps the whole shell into the pool in one frame. The staged path feeds
	// the pool a slice at a time and can afford the full 320; here every slab
	// appears at once, and 320 five-metre panels in front of the camera is a
	// wall of planks, not a heap. A third of that still covers the volume.
	COLLAPSE_INSTANT_BLOCKS = 140,
	// What one nuclear warhead may add, in chunks, over every building it brings
	// down. Shared out per building by OnExplosion -- see ms_blastPieceCap.
	//
	// It was 5200, and the take measured what that costs: 8682 live chunks, and
	// the frame they all landed on ran at 8.8 fps. The rubble simulation queries
	// the settled pile once per falling chunk per frame, so that many pieces is
	// quadratic. 2600 is a tenth of a shop collapse per building times eighteen
	// buildings -- still ten times what a rocket leaves behind -- and it keeps
	// the pool near the 2600 the sink path already ran at.
	NUKE_PIECE_BUDGET = 1800,
	// And no single building may take more than this, or the nearest tower eats
	// the whole budget and the ones behind it come down as gravel.
	NUKE_BLOCKS_PER_BUILDING = 150,
	// Rings of a nuclear blast, in multiples of its carve radius (28 m for the
	// bomb). Inside SHATTER every building comes apart where it stands.
	NUKE_SHATTER_X100 = 240,

	// ---- whole-map shockwave -------------------------------------------------
	// The old reach was 9 x 28 m = 252 m, and the old ceilings were 48 carved /
	// 18 levelled buildings. A nuclear warhead is supposed to take the *whole
	// map* apart, in order, and to stay readable out to 8000 m. So the reach is
	// now the map diagonal and the wave is a queue ordered by distance:
	//
	//   near ring (<= NUKE_NEAR_M)  -> the full carve + collective-collapse path,
	//                                 with the existing per-building budgets
	//   everything past that       -> lightweight destruction: the building is
	//                                 hidden and cut into NUKE_FAR_PIECES large
	//                                 flying blocks. No geometry rebuild, no
	//                                 registry slot, no collision work.
	//
	// Far buildings get exactly ten big pieces; near ones get progressively more
	// (NUKE_NEAR_PIECES at ground zero). That is the LOD the requirement asks
	// for, and it is what keeps a 5000-building wave inside the chunk pool.
	NUKE_WHOLE_MAP_M = 8000,		// reach of the wave, past the far clip edge
	NUKE_NEAR_M = 320,			// full-fidelity ring around ground zero
	NUKE_FAR_PIECES = 10,			// large cut blocks per distant building
	NUKE_NEAR_PIECES = 120,		// ... and per building at ground zero
	NUKE_FAR_STONE_MIN_CM = 300,	// a far block has to be big enough to read
	NUKE_FAR_STONE_MAX_CM = 900,	// ... at 8000 m after the pixel compensation
	NUKE_FAR_LIFE_MS = 30000,		// far rubble outlives the 20 s mushroom cloud
	// A nuclear fragment is thrown, not dropped. 280 m/s straight up reaches
	// ~4000 m in vacuum and passes 3000 m about 16 s after launch; with no air
	// drag (see SChunk::ballistic) gravity alone shapes the arc. Horizontal
	// spread is a fraction of that, so the wave scatters over several km.
	NUKE_LAUNCH_MPS = 280,			// vertical launch speed of every nuclear chunk
	NUKE_SPREAD_PCT = 60,			// horizontal speed = launch * this / 100
	// Buildings the blast may leave a hole in. Bounded by MAX_DAMAGED_ENTITIES
	// (96), because every carved building keeps its own rebuilt geometry there.
	NUKE_MAX_CARVE = 48,
	// The most buildings one bomb may bring down through the full path. Sixty-
	// four is a whole near district and still leaves registry slots free for
	// ordinary rockets afterwards; past it the wave switches to lightweight
	// destruction even inside the near ring.
	NUKE_MAX_SHATTER = 64,

	// ---- drone strike --------------------------------------------------------
	// A drone round is a shaped charge on a camera aircraft, not a demolition
	// charge: Drone.cpp hands it TriggerExplosion(20 m, 300), which under the
	// rocket rules carves every facade inside 20 m -- nine buildings at 80
	// pieces each, i.e. a whole block of model dissolving from one hit. Keep it
	// local, the way it was before: one compact hole in the wall it touched.
	DRONE_CARVE_RADIUS_CM = 600,	// 6 m hole instead of a 20 m bite
	DRONE_CARVE_ENTITIES = 2,		// the wall it hit, plus at most one behind
	DRONE_CARVE_PIECES = 24,		// rubble budget for one drone hit

	// ---- whole-map wavefront -------------------------------------------------
	// The front has to read as a wave travelling outward, not as the whole map
	// switching to rubble over a fixed 7 s. A constant speed keeps the near
	// ring visibly first: 100 m behind the fireball, 1 km after 1.4 s, the far
	// edge of the map after ~11 s.
	NUKE_WAVE_MPS = 700,			// shockwave front speed, m/s
	NUKE_WAVE_LEAD_MS = 80,			// the ground-zero ring goes on the blast frame
	// The map does not stay a ruin for the rest of the session. Ten seconds
	// after the warhead the wave is undone: carved shells restored, hidden
	// buildings visible again, collision back, every stone removed.
	NUKE_RESTORE_MS = 10000,

	// ---- long-distance visibility of cut pieces ------------------------------
	// A 5 m slab at 8000 m is well under a pixel, and the original 150 m draw
	// cut meant no rubble was drawn past the end of the street at all. These are
	// the same three levers the far-particle fix uses: draw out to the far clip,
	// bypass it by pulling the depth in, and hold a minimum on-screen size.
	FAR_CHUNK_VISIBLE_M = 8000,
	FAR_FX_START_M = 400,			// nearer than this the piece keeps its size
	FAR_FX_MIN_PIXELS = 6,			// never let a far piece fall below this
	FAR_FX_MAX_SCALE = 48,			// cap on the compensation, for sanity
	FAR_CLIP_PULL_PCT = 94,			// draw depth = farClip * this / 100
	// A whole-map nuke leaves ~12k far stones alive at once. Each is a 12-tri
	// solid and four draw passes over all of them is ~430k Im3D vertices per
	// frame, which is what pulled the nuke take down to 12 fps. Cap how many far
	// stones the far pass submits; decimation is deterministic on the pool
	// index so a building keeps a stable subset of its ten blocks. Near rubble
	// is never decimated.
	FAR_CHUNK_DRAW_CAP = 3000,
	// The per-vertex contact walk (ChunkLowestZ) is the expensive half of the
	// ballistic path: a 12-triangle stone is 36 vertex tests, and a full pool
	// asking for all of them in one frame is the 60 ms hiccup. Budget it; a
	// stone skipped this frame is tested on the next one, which is invisible.
	FAR_CONTACT_BUDGET = 2500,
	// A far-LOD stone skips ground queries, pile stacking and flat-laying: a
	// whole-map wave can have thousands of them in flight at once.
	MAX_HIDDEN_ENTITIES = 8192,
	// Slabs are big on purpose: a building coming down leaves wall panels, not
	// gravel, and a 5 m slab still reads as rubble once it is lying in the
	// street. Anything smaller than 2 m disappeared into the pile.
	COLLAPSE_BLOCK_MIN_CM = 200,
	COLLAPSE_BLOCK_MAX_CM = 500,
	// A wall panel is one triangle deep, so the shell has no volume of its own:
	// a plate extruded to a few centimetres has area but no mass, and a heap of
	// them reads as a pile of plywood. Extruding to a third of the slab's own
	// width gives the rubble a volume close to the wall it came out of.
	COLLAPSE_SLAB_THICK_PCT = 36,
	COLLAPSE_SLAB_THICK_MIN_CM = 45,
	COLLAPSE_SLAB_THICK_MAX_CM = 170,
	// How high the slabs may stack before they stop climbing on each other.
	// Without a ceiling the heap is a ratchet: every piece lands on the highest
	// neighbour it can find, and a hundred panels of a collapsed wall march the
	// pile up to twice the height of the building they came from.
	COLLAPSE_HEAP_MAX_CM = 600,
	// Slabs are only packed into one chunk while they are this close together:
	// a chunk falls and rests as one rigid body, so pieces that never touched
	// each other must never share one.
	COLLAPSE_CLUSTER_CM = 350,

	// Staged collapse. A whole building must not shatter in one frame: the
	// section above the failure plane lets go first and falls as one rigid mass,
	// it only breaks up when it lands, and the section below comes apart slice
	// by slice from the failure plane downwards.
	COLLAPSE_DELAY_MS = 1200,		// beat between "it gives" and "it starts moving"
	COLLAPSE_SLICE_MS = 480,		// gap between two lower sections breaking away
	COLLAPSE_SLICE_MIN_CM = 350,	// shortest section, so a low block still cascades
	COLLAPSE_SLICES = 6,			// sections below the failure plane
	COLLAPSE_SLICE_MAX_CM = 1000,	// ... and the tallest, so a tower takes 10 s not 2 s
	COLLAPSE_SLICE_BUDGET = 120,	// chunks per section (slabs + chips)
	COLLAPSE_FALL_TIMEOUT_MS = 9000,
	// The falling section is a rigid mass, so it is only vertices moving: no
	// chunk pool, no draw calls. 0.6 g keeps a 50 m drop on screen for four
	// seconds -- at 1 g the whole tower is gone before the eye finds it.
	COLLAPSE_GRAVITY_PCT = 60,
	COLLAPSE_MIN_FALL_M = 250,		// below this the "section" is a single plate
	COLLAPSE_MIN_TOP_M = 250,		// ... and so is everything above the plane

	// ---- what may be brought down at all -------------------------------------
	// Not every "building" entity is a building. The downtown art is partly a row
	// of shops merged into one atomic -- doontoon22 draws a 206 m sphere out of
	// 3938 triangles, doontoon55 the same idea at 141 m -- and punching a rocket
	// hole in one of those is exactly right, because the hole lands where the
	// rocket hit. Folding it is not: the ten-rocket rule would sink a quarter of a
	// district into the ground, neighbours included. So the whole-building paths
	// are reserved for things with a single building's footprint; anything wider
	// keeps taking holes and stays standing.
	//
	// 130 m is generous on purpose: nothing in VC is one building 130 m across,
	// while the merged blocks are 250 m and up. See the span= field in the
	// collapse log for the measured value.
	COLLAPSE_MAX_FOOTPRINT_M = 13000,	// widest model that may sink or fold
	// Shorter than this and it is a map prop -- a planter box, a hedge strip, a
	// kerb plate -- not a building. Props take holes, never a fold.
	COLLAPSE_MIN_BUILDING_CM = 250,

	// ---- ten rockets and it comes down ---------------------------------------
	// The surface-area rule is right for a wall being chewed away, but it makes a
	// tower immune to a rocket launcher: ten hits blow ten holes and the facade
	// is still 90 % intact. A rocket is an explicit "I want this gone", so the
	// buildings track hits instead and fold on the tenth. Grenades, car bombs and
	// everything else keep the area rule.
	RPG_HITS_TO_COLLAPSE = 10,

	// ---- sinking a high rise --------------------------------------------------
	// A tower does not come apart into slabs: it goes straight down, whole, and
	// the storeys that reach the street are chewed into rubble as they arrive.
	// The rubble stacks in the footprint, so the pile grows to a height that the
	// old six-metre ceiling would have turned into a pancake.
	SINK_GRAVITY_NUM = 2,			// acceleration = 2 g / 3
	SINK_GRAVITY_DEN = 3,
	SINK_MIN_HEIGHT_CM = 1500,		// "high rise" for VC: five storeys and up
	SINK_BAND_MS = 200,				// how often the street line is re-sampled
	SINK_EAT_CM = 300,				// everything this far below the street is rubble
	SINK_BITE_CM = 450,				// ... and no bite is deeper than this: a dock or a
									// pier model starts well under the street and would
									// otherwise be eaten in one frame
	SINK_BAND_BUDGET = 600,			// ceiling on blocks per bite; the share the plan
									// calls for is usually well under this
	// ---- the rubble field -----------------------------------------------------
	// See SpawnSinkField. The pile has to cover the building's base, spill past it
	// and stand a tenth of the building's height, so the plan works backwards from
	// that volume: stones big enough that SINK_MAX_CHUNKS of them hold it, and as
	// many stones as it takes.
	SINK_PILE_HEIGHT_PCT = 10,		// stack height as a % of the building height
	SINK_PILE_MIN_CM = 150,			// ... never a paper-thin scatter
	SINK_PILE_MAX_CM = 3000,		// ... and never a hill
	SINK_PILE_OVERFLOW_PCT = 112,	// field half-size vs footprint half-size
	// Stone volume per unit of the pile's *apparent* volume, in percent.
	// Calibrated, not derived, and above 100 on purpose: stones dropped into a heap
	// do not stack like bricks, they lie across each other, so two stones can share
	// the same height. Measured on doontoon56: 2000 stones of 5.19 m (174,000 m3 of
	// stone) stood 13.9 m high over an 11,200 m2 field -- the pile holds about 1.1x
	// its mean stone depth, not the 0.6 a void-free packing would predict. This is
	// the number that makes "a tenth of the building's height" land at a tenth.
	SINK_PILE_FILL_PCT = 110,
	SINK_BLOCK_MIN_CM = 150,		// smallest stone the plan may ask for
	SINK_BLOCK_MAX_CM = 620,		// ... and the biggest
	SINK_MAX_CHUNKS = 2600,			// per building; 2600 x 12 tris still merges
	SINK_MAX_SUNK_M = 600,			// give up on a shell that will not empty
	SINK_TAIL_MS = 400,				// pause between the last bite and the merge

	// One merged rubble model replaces the whole sink at the end. It is a single
	// static geometry, so a forty-metre pile costs one atomic instead of six
	// hundred chunks -- and it is thrown away when the player respawns.
	MAX_MERGE_TRIS = 36000,

	// Where the interior room is cut: VC exteriors are single-layer shells with
	// nothing behind them, so the room only has to be deep enough to read as
	// wall thickness plus a storey of interior.
	ROOM_MIN_DEPTH_CM = 40,
	ROOM_MAX_DEPTH_CM = 240,
	STOREY_HEIGHT_CM = 330,

	MAX_COL_TRIS = 2048,

	DESTRUCT_FLAG_CUSTOM_GEO = 1,
	DESTRUCT_FLAG_COLLAPSED = 2,
	// Lightweight whole-map destruction. The entity keeps its original geometry
	// (there is nothing to restore), it is simply taken off the render list and
	// replaced by far-LOD rubble. Kept separate from COLLAPSED because a staged
	// collapse still draws its falling upper section while COLLAPSED is set.
	DESTRUCT_FLAG_HIDDEN = 4
};

// Thickness of an extruded piece, and the shading of its faces. The front keeps
// the wall's texture at full strength; the cut sides are darker so the piece
// reads as solid instead of as a decal.
// 10 cm on a 70 cm chip is a 1:7 plate, and a plate standing on one of its
// corners after it lands reads as a paper cone. 18 cm still looks like broken
// masonry and holds up when it comes to rest.
static const float DEBRIS_THICKNESS = 0.18f;
static const uint8 DEBRIS_SHADE = 235;
// The cut faces used to be 120, which on a dark wall texture reads as a hole in
// the world rather than as the inside of a concrete slab. They stay darker than
// the front face so the shard still reads as a solid, but not black.
static const uint8 DEBRIS_SHADE_BACK = 190;
static const uint8 DEBRIS_SHADE_DARK = 165;

// ---------------------------------------------------------------------------------
// logging

static FILE *
DestructLog(void)
{
	static FILE *file;
	static bool tried;
	if(!tried){
		tried = true;
		file = fopen("reVC-destruct.log", "a");
	}
	return file;
}

static void
Log(const char *fmt, ...)
{
	FILE *f = DestructLog();
	if(f == nil)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fputc('\n', f);
	fflush(f);
}

// ---------------------------------------------------------------------------------
// geometry helpers

struct STri
{
	CVector p[3];
	float u[3], v[3];
	uint8 col[3][4];
	int16 matId;		// material index (render) or surface id (collision)
};

struct SPolyV
{
	CVector p;
	float u, v;
	uint8 col[4];
};

struct SCutEdge
{
	SPolyV a, b;
	CVector n;			// geometric normal of the triangle the cut came from
	int16 matId;
};

// Storey estimate for the interior. VC exteriors are single-layer shells, so
// there is no floor data anywhere: the only thing that tells us how the building
// is divided is its own vertical extent. Snapping the room to a uniform storey
// grid gives a floor and a ceiling at believable heights even though they were
// never part of the model.
struct SStoreys
{
	bool valid;
	float baseZ;		// local z of the lowest vertex
	float storeyH;		// local storey height
	int32 floors;
	CVector bmin, bmax;	// local bounding box, used to keep the room inside the shell
};

static float
TriArea(const STri &t)
{
	return 0.5f * CrossProduct(t.p[1] - t.p[0], t.p[2] - t.p[0]).Magnitude();
}

static float
SoupArea(const std::vector<STri> &tris)
{
	float a = 0.0f;
	for(size_t i = 0; i < tris.size(); i++)
		a += TriArea(tris[i]);
	return a;
}

static void
BuildStoreys(const std::vector<STri> &tris, SStoreys &s)
{
	memset(&s, 0, sizeof(s));
	if(tris.empty())
		return;
	CVector mn(1.0e30f, 1.0e30f, 1.0e30f);
	CVector mx(-1.0e30f, -1.0e30f, -1.0e30f);
	for(size_t i = 0; i < tris.size(); i++)
		for(int32 v = 0; v < 3; v++){
			const CVector &p = tris[i].p[v];
			if(p.x < mn.x) mn.x = p.x;
			if(p.y < mn.y) mn.y = p.y;
			if(p.z < mn.z) mn.z = p.z;
			if(p.x > mx.x) mx.x = p.x;
			if(p.y > mx.y) mx.y = p.y;
			if(p.z > mx.z) mx.z = p.z;
		}
	float h = mx.z - mn.z;
	// A fence, a flat canopy or a road tile has no storeys to estimate.
	if(h < 2.0f || h > 200.0f)
		return;
	int32 n = int32(h / (float(STOREY_HEIGHT_CM) * 0.01f) + 0.5f);
	s.valid = true;
	s.floors = clamp(n, 1, 60);
	s.baseZ = mn.z;
	s.storeyH = h / float(s.floors);
	s.bmin = mn;
	s.bmax = mx;
}

// How much building is there behind this wall? March from the rim centre along
// -n until the local bounding box is left. Without this a room cut into a thin
// shell (a hangar wall, a fence with a roof) would push its back plate out
// through the other side and hang there in mid-air - the exact bug the shallow
// 0.40 m recess was introduced to avoid.
static float
RoomDepth(const SStoreys &s, const CVector &c, const CVector &n, float want)
{
	if(!s.valid)
		return want;
	float cp[3] = { c.x, c.y, c.z };
	float dp[3] = { -n.x, -n.y, -n.z };
	float lo[3] = { s.bmin.x, s.bmin.y, s.bmin.z };
	float hi[3] = { s.bmax.x, s.bmax.y, s.bmax.z };
	float tmax = 1.0e9f;
	for(int32 a = 0; a < 3; a++){
		if(dp[a] > 1.0e-4f)
			tmax = Min(tmax, (hi[a] - cp[a]) / dp[a]);
		else if(dp[a] < -1.0e-4f)
			tmax = Min(tmax, (lo[a] - cp[a]) / dp[a]);
	}
	if(tmax < 0.0f || tmax > 1.0e8f)
		return want;
	return Min(want, tmax - 0.15f);
}

static CVector
TriNormal(const STri &t)
{
	CVector n = CrossProduct(t.p[1] - t.p[0], t.p[2] - t.p[0]);
	float len = n.Magnitude();
	if(len > 1.0e-6f)
		n = n * (1.0f / len);
	else
		n = CVector(0.0f, 0.0f, 1.0f);
	return n;
}

static bool
NearPoint(const CVector &a, const CVector &b)
{
	return (a - b).MagnitudeSqr() < SQR(0.02f);
}

static uint8
LerpByte(uint8 a, uint8 b, float t)
{
	float v = float(a) + (float(b) - float(a)) * t;
	return uint8(clamp(int32(v + 0.5f), 0, 255));
}

// Exact segment/sphere intersection: the root of |a + t*d - c|^2 = r^2 that lies
// inside the segment. Endpoints are known to be on opposite sides.
static CVector
SegmentSphere(const CVector &a, const CVector &b, const CVector &c, float r)
{
	CVector d = b - a;
	CVector f = a - c;
	float A = DotProduct(d, d);
	float B = 2.0f * DotProduct(f, d);
	float C = DotProduct(f, f) - r * r;
	float disc = B * B - 4.0f * A * C;
	if(A < 1.0e-9f || disc < 0.0f)
		return a;
	float sq = Sqrt(disc);
	float t1 = (-B - sq) / (2.0f * A);
	float t2 = (-B + sq) / (2.0f * A);
	// Endpoints straddle the surface, so exactly one root lands inside the
	// segment. Taking the smaller root unconditionally collapses to the start
	// point whenever the start is the INSIDE end (its entry root is negative),
	// which left surviving triangles spanning right across the hole - the long
	// needle shards that showed up against the sky in testing.
	float t;
	if(t1 >= 0.0f && t1 <= 1.0f)
		t = t1;
	else if(t2 >= 0.0f && t2 <= 1.0f)
		t = t2;
	else
		t = clamp(t1, 0.0f, 1.0f);
	return a + d * t;
}

// ---------------------------------------------------------------------------------
// carve surface
//
// A plain sphere cuts a perfect disc, and a perfect disc on a concrete wall reads
// as a stencil rather than as damage: the eye immediately spots that the rim is a
// circle. The cut surface is therefore a sphere whose radius is modulated by a
// smooth pseudo-noise field on the direction, which gives every blast a different
// torn outline with lobes and notches.
//
// Two properties matter:
//   * the field is a pure function of the direction from the blast centre, so the
//     two triangles that share a rim vertex always agree on the displacement and
//     the boundary chain still closes (AddCaps depends on that);
//   * it is cheap and deterministic, so a re-carve of the same spot looks the same.

// Sum of a few sines: cheap, smooth, no lattice artefacts, and the periods are
// incommensurate enough that the lobes never line up into a visible pattern.
static float
RimNoise(const CVector &dir)
{
	float x = dir.x, y = dir.y, z = dir.z;
	return 0.52f * Sin(x * 3.7f + y * 2.3f + 1.1f) * Cos(z * 4.1f - y * 3.3f + 0.4f)
	     + 0.31f * Sin(x * 7.9f - z * 5.7f + 2.7f) * Cos(y * 8.3f + x * 4.9f + 1.9f)
	     + 0.17f * Sin((x + y) * 12.7f + z * 11.3f + 0.6f);
}

// Effective carve radius along `dir`, in metres.
static float
RimRadius(float radius, const CVector &dir)
{
	return radius * (1.0f + float(RIM_NOISE_AMP) * 0.01f * RimNoise(dir));
}

// Negative inside the carve volume, positive outside, in metres.
static float
SignedCarve(const CVector &p, const CVector &centre, float radius)
{
	CVector d = p - centre;
	float len = d.Magnitude();
	if(len < 1.0e-4f)
		return -radius;
	return len - RimRadius(radius, d * (1.0f / len));
}

// Where a segment crosses the rim. Bisection on the signed field rather than the
// analytic sphere root: the rim is no longer a sphere, and a sphere root lands
// off the isosurface, which leaves a hairline gap between the surviving wall and
// the cap. 12 steps resolve ~1/4000 of the segment, well under the 1.6 cm weld.
static CVector
SegmentRim(const CVector &a, const CVector &b, const CVector &centre, float radius)
{
	float da = SignedCarve(a, centre, radius);
	float db = SignedCarve(b, centre, radius);
	if(da * db >= 0.0f)
		return SegmentSphere(a, b, centre, radius);	// no straddle, old path
	float lo = 0.0f, hi = 1.0f;
	for(int32 i = 0; i < 12; i++){
		float mid = (lo + hi) * 0.5f;
		if(SignedCarve(a + (b - a) * mid, centre, radius) < 0.0f)
			lo = mid;
		else
			hi = mid;
	}
	return a + (b - a) * ((lo + hi) * 0.5f);
}

static void
AddFan(std::vector<STri> &dst, const std::vector<SPolyV> &poly, int16 matId)
{
	if(poly.size() < 3)
		return;
	for(size_t i = 1; i + 1 < poly.size(); i++){
		STri t;
		t.matId = matId;
		const SPolyV *src[3] = { &poly[0], &poly[i], &poly[i + 1] };
		for(int32 k = 0; k < 3; k++){
			t.p[k] = src[k]->p;
			t.u[k] = src[k]->u;
			t.v[k] = src[k]->v;
			for(int32 c = 0; c < 4; c++)
				t.col[k][c] = src[k]->col[c];
		}
		dst.push_back(t);
	}
}

// Emits one crater-cap triangle, flipping the winding so it faces along `n`.
static void
AddCapTri(std::vector<STri> &out, const SPolyV &a, const SPolyV &b, const SPolyV &c,
          const CVector &n, int16 matId)
{
	const SPolyV *v[3] = { &a, &b, &c };
	CVector cross = CrossProduct(b.p - a.p, c.p - a.p);
	if(DotProduct(cross, n) < 0.0f){
		v[1] = &c;
		v[2] = &b;
	}
	STri t;
	t.matId = matId;
	for(int32 k = 0; k < 3; k++){
		t.p[k] = v[k]->p;
		t.u[k] = v[k]->u;
		t.v[k] = v[k]->v;
		for(int32 c2 = 0; c2 < 4; c2++)
			t.col[k][c2] = v[k]->col[c2];
	}
	out.push_back(t);
}

// Shade a cap vertex: multiply the colour, never the alpha. Scaling all four
// channels with the same factor is what made every cap render as a see-through
// dark plate -- the crater interior came out at 70 % alpha.
static void
ShadePolyV(SPolyV &v, float shade)
{
	for(int32 c = 0; c < 3; c++)
		v.col[c] = uint8(clamp(int32(float(v.col[c]) * shade + 0.5f), 0, 255));
}

// One horizontal plate of the room interior: the floor slab, or the ceiling of
// the storey above. Drawn from both sides: which face the player sees depends on
// whether the hole sits above or below the slab, and guessing wrong would make a
// quarter of every crater look straight through into the void again.
static void
AddRoomPlate(std::vector<STri> &out, const CVector &origin, const CVector &tangent,
             const CVector &n, float uMin, float uMax, float z, float depth,
             uint8 shade, uint8 u8, uint8 v8, int16 matId)
{
	float w = z - origin.z;
	SPolyV a, b, c, d;
	a.p = origin + tangent * uMin + CVector(0.0f, 0.0f, w);
	b.p = origin + tangent * uMax + CVector(0.0f, 0.0f, w);
	c.p = b.p - n * depth;
	d.p = a.p - n * depth;
	SPolyV *q[4] = { &a, &b, &c, &d };
	for(int32 i = 0; i < 4; i++){
		q[i]->u = float(u8) * (1.0f / 255.0f);
		q[i]->v = float(v8) * (1.0f / 255.0f);
		for(int32 k = 0; k < 3; k++)
			q[i]->col[k] = shade;
		q[i]->col[3] = 255;
	}
	CVector up(0.0f, 0.0f, 1.0f);
	CVector dn(0.0f, 0.0f, -1.0f);
	AddCapTri(out, a, b, c, up, matId);
	AddCapTri(out, a, c, d, up, matId);
	AddCapTri(out, a, c, b, dn, matId);
	AddCapTri(out, a, d, c, dn, matId);
}

// Closes one cut boundary. On the ground that is a crater bowl; on a wall it is
// a room: jambs with the wall's thickness, a back wall, and a concrete floor and
// ceiling on the storey grid, so looking through the hole shows the inside of a
// building instead of a dark papered-over dent.
static void
AddCaps(const std::vector<SCutEdge> &edges, float radius, std::vector<STri> &out, bool darken,
        const SStoreys *storeys)
{
	if(edges.empty())
		return;
	std::vector<char> used(edges.size(), 0);

	for(size_t start = 0; start < edges.size(); start++){
		if(used[start])
			continue;

		std::vector<SPolyV> pts;
		std::vector<CVector> ptN;
		CVector normalSum(0.0f, 0.0f, 0.0f);
		used[start] = 1;
		pts.push_back(edges[start].a);
		ptN.push_back(edges[start].n);
		pts.push_back(edges[start].b);
		ptN.push_back(edges[start].n);
		normalSum += edges[start].n;
		CVector cursor = edges[start].b.p;
		int16 matId = edges[start].matId;
		bool closed = false;

		for(int32 guard = 0; guard < 1024; guard++){
			int32 found = -1;
			bool reverse = false;
			for(size_t j = 0; j < edges.size(); j++){
				if(used[j])
					continue;
				if(NearPoint(edges[j].a.p, cursor)){
					found = int32(j);
					reverse = false;
					break;
				}
				if(NearPoint(edges[j].b.p, cursor)){
					found = int32(j);
					reverse = true;
					break;
				}
			}
			if(found < 0)
				break;
			used[found] = 1;
			normalSum += edges[found].n;
			SPolyV next = reverse ? edges[found].a : edges[found].b;
			if(NearPoint(next.p, pts.front().p)){
				closed = true;
				break;
			}
			pts.push_back(next);
			ptN.push_back(edges[found].n);
			cursor = next.p;
		}

		if(pts.size() < 3)
			continue;
		// A boundary chain that never returned to its start spans whatever was
		// left of the wall. Filling it produced the metre-wide plates that hung
		// in the hole, so an unclosed rim simply gets no cap.
		if(!closed)
			continue;

		CVector n = normalSum;
		float len = n.Magnitude();
		if(len > 1.0e-6f)
			n = n * (1.0f / len);
		else
			n = CVector(0.0f, 0.0f, 1.0f);

		CVector centre(0.0f, 0.0f, 0.0f);
		uint8 avg[4] = { 0, 0, 0, 0 };
		float avgU = 0.0f, avgV = 0.0f;
		for(size_t i = 0; i < pts.size(); i++){
			centre += pts[i].p;
			avgU += pts[i].u;
			avgV += pts[i].v;
			for(int32 c = 0; c < 4; c++)
				avg[c] = uint8(Min(255, int32(avg[c]) + int32(pts[i].col[c]) / int32(pts.size())));
		}
		centre = centre * (1.0f / float(pts.size()));
		avgU *= 1.0f / float(pts.size());
		avgV *= 1.0f / float(pts.size());

		float shade = darken ? 0.70f : 1.0f;

		// A flat facade is one plane with nothing behind it, so the hole cannot
		// be capped by a cone: the apex pushed out through the back of the wall
		// and hung there as a grey slab. What goes in its place is a room - the
		// wall's thickness on the jambs, a back wall at the depth the shell
		// actually has, and a concrete floor/ceiling on the storey grid.
		if(Abs(n.z) <= 0.5f){
			// A rim that strays far past the blast radius is a mis-walked loop and
			// not a hole; capping it would drape a sheet over the whole facade.
			float rimMax = 0.0f;
			float rimMinZ = 1.0e30f, rimMaxZ = -1.0e30f;
			for(size_t i = 0; i < pts.size(); i++){
				float d = (pts[i].p - centre).Magnitude();
				if(d > rimMax)
					rimMax = d;
				if(pts[i].p.z < rimMinZ) rimMinZ = pts[i].p.z;
				if(pts[i].p.z > rimMaxZ) rimMaxZ = pts[i].p.z;
			}
			if(rimMax > radius * 1.6f)
				continue;

			float want = clamp(radius * 0.75f, float(ROOM_MIN_DEPTH_CM) * 0.01f,
			                   float(ROOM_MAX_DEPTH_CM) * 0.01f);
			float roomDepth = want;
			if(storeys != nil)
				roomDepth = RoomDepth(*storeys, centre, n, want);
			roomDepth = Max(roomDepth, float(ROOM_MIN_DEPTH_CM) * 0.01f);

			std::vector<SPolyV> back = pts;
			for(size_t i = 0; i < back.size(); i++){
				back[i].p = pts[i].p - n * roomDepth;
				back[i].u = avgU + (pts[i].u - avgU) * 0.8f;
				back[i].v = avgV + (pts[i].v - avgV) * 0.8f;
				for(int32 c = 0; c < 3; c++)
					back[i].col[c] = avg[c];
				ShadePolyV(back[i], shade * 0.45f);
			}
			for(size_t i = 0; i < pts.size(); i++){
				size_t j = (i + 1) % pts.size();
				if(NearPoint(pts[i].p, pts[j].p))
					continue;
				// The jamb faces the hole axis. Letting AddCapTri decide the
				// winding from the wall normal does not work here: on a side face
				// the dot product is noise, so half of the cut vanished.
				CVector q = CrossProduct(pts[j].p - pts[i].p, back[i].p - pts[i].p);
				CVector mid = (pts[i].p + pts[j].p + back[j].p + back[i].p) * 0.25f;
				if(DotProduct(q, centre - mid) < 0.0f)
					q = q * -1.0f;
				AddCapTri(out, pts[i], pts[j], back[j], q, matId);
				AddCapTri(out, pts[i], back[j], back[i], q, matId);
			}

			// Back wall: without it the hole looks straight out of the far side
			// of the building, because the interior of a VC shell is backface
			// culled and therefore invisible.
			SPolyV mid;
			mid.p = centre - n * roomDepth;
			mid.u = avgU;
			mid.v = avgV;
			for(int32 c = 0; c < 3; c++)
				mid.col[c] = avg[c];
			ShadePolyV(mid, shade * 0.34f);
			for(size_t i = 0; i < back.size(); i++){
				size_t j = (i + 1) % back.size();
				if(NearPoint(back[i].p, back[j].p))
					continue;
				AddCapTri(out, back[i], back[j], mid, n, matId);
			}

			// Floor and ceiling, snapped to the storey grid of the whole shell.
			if(storeys != nil && storeys->valid && storeys->storeyH > 0.5f){
				CVector up(0.0f, 0.0f, 1.0f);
				CVector tangent = CrossProduct(up, n);
				float tl = tangent.Magnitude();
				if(tl > 1.0e-4f){
					tangent = tangent * (1.0f / tl);
					float uMin = 1.0e30f, uMax = -1.0e30f;
					for(size_t i = 0; i < pts.size(); i++){
						float u = DotProduct(pts[i].p - centre, tangent);
						if(u < uMin) uMin = u;
						if(u > uMax) uMax = u;
					}
					// Which storey is the hole in? A hole that straddles a slab
					// opens a two-storey space, which is what a real blast does.
					float rel = (rimMinZ - storeys->baseZ) / storeys->storeyH;
					int32 k = int32(Floor(rel + 1.0e-4f));
					if(k < 0) k = 0;
					if(k > storeys->floors - 1) k = storeys->floors - 1;
					float zFloor = storeys->baseZ + float(k) * storeys->storeyH;
					float zCeil = zFloor + storeys->storeyH;
					if(rimMaxZ > zCeil && k + 1 < storeys->floors)
						zCeil = zFloor + 2.0f * storeys->storeyH;
					// A little slack so the slab meets the jambs instead of
					// leaving a hairline of sky at the corners.
					float pad = Min(0.25f, rimMax * 0.15f);
					AddRoomPlate(out, centre, tangent, n, uMin - pad, uMax + pad, zFloor,
					             roomDepth, uint8(clamp(int32(avg[0] * 0.62f), 0, 255)),
					             96, 96, matId);
					AddRoomPlate(out, centre, tangent, n, uMin - pad, uMax + pad, zCeil,
					             roomDepth, uint8(clamp(int32(avg[0] * 0.40f), 0, 255)),
					             96, 96, matId);
				}
			}
			continue;
		}

		float depth = radius * 0.55f;

		// One fan from the rim to a single apex is a cone, and a cone across a
		// 9 m hole reads as one enormous flat facet from a few metres away.
		// Three concentric rings stepping inwards give the crater a bowl.
		const int32 NUM_RINGS = 3;
		static const float ringScale[NUM_RINGS] = { 0.58f, 0.30f, 0.12f };
		static const float ringDepth[NUM_RINGS] = { 0.40f, 0.72f, 0.92f };
		static const float ringShade[NUM_RINGS] = { 0.92f, 0.80f, 0.70f };

		std::vector<SPolyV> ringA = pts;
		for(size_t i = 0; i < ringA.size(); i++)
			ShadePolyV(ringA[i], shade);

		for(int32 r = 0; r < NUM_RINGS; r++){
			std::vector<SPolyV> ringB = pts;
			for(size_t i = 0; i < ringB.size(); i++){
				CVector ni = ptN[i];
				float nl = ni.Magnitude();
				if(nl > 1.0e-6f)
					ni = ni * (1.0f / nl);
				else
					ni = n;
				// Shrink along the surface only. Collapsing towards the centroid
				// in all three axes pulled the rings off a curved surface and onto
				// the chord, which flattened the crater.
				CVector toC = centre - pts[i].p;
				CVector tangential = toC - ni * DotProduct(toC, ni);
				ringB[i].p = pts[i].p + tangential * (1.0f - ringScale[r]) - ni * (depth * ringDepth[r]);
				ringB[i].u = avgU + (pts[i].u - avgU) * ringScale[r];
				ringB[i].v = avgV + (pts[i].v - avgV) * ringScale[r];
				for(int32 c = 0; c < 3; c++)
					ringB[i].col[c] = avg[c];
				ShadePolyV(ringB[i], shade * ringShade[r]);
			}
			for(size_t i = 0; i < ringA.size(); i++){
				size_t j = (i + 1) % ringA.size();
				if(NearPoint(ringA[i].p, ringA[j].p))
					continue;
				AddCapTri(out, ringA[i], ringA[j], ringB[j], n, matId);
				AddCapTri(out, ringA[i], ringB[j], ringB[i], n, matId);
			}
			ringA = ringB;
		}

		SPolyV apex;
		// Seat the apex on the innermost ring instead of the rim centroid: with
		// per-vertex normals the last ring no longer sits above the centroid.
		CVector inner(0.0f, 0.0f, 0.0f);
		for(size_t i = 0; i < ringA.size(); i++)
			inner += ringA[i].p;
		inner = inner * (1.0f / float(ringA.size()));
		apex.p = inner - n * (depth * 0.15f);
		apex.u = avgU;
		apex.v = avgV;
		for(int32 c = 0; c < 3; c++)
			apex.col[c] = avg[c];
		ShadePolyV(apex, shade * 0.55f);
		for(size_t i = 0; i < ringA.size(); i++){
			size_t j = (i + 1) % ringA.size();
			if(NearPoint(ringA[i].p, ringA[j].p))
				continue;
			AddCapTri(out, ringA[i], ringA[j], apex, n, matId);
		}
	}
}

// Cutting a sphere through a triangle at a shallow angle leaves slivers a few
// millimetres wide and metres long. They are invisible from the front and
// against the sky they look like needles stuck in the hole, so drop anything
// narrower than a couple of centimetres.
static void
CullSlivers(std::vector<STri> &tris)
{
	size_t w = 0;
	for(size_t i = 0; i < tris.size(); i++){
		const STri &t = tris[i];
		CVector e0 = t.p[1] - t.p[0];
		CVector e1 = t.p[2] - t.p[1];
		CVector e2 = t.p[0] - t.p[2];
		float longest = Sqrt(Max(e0.MagnitudeSqr(), Max(e1.MagnitudeSqr(), e2.MagnitudeSqr())));
		if(longest < 1.0e-5f)
			continue;
		float area2 = CrossProduct(e0, t.p[2] - t.p[0]).Magnitude();
		if(area2 / longest < 0.03f)
			continue;
		tris[w++] = tris[i];
	}
	tris.resize(w);
}

// Closest point on a triangle, used both for the "is the sphere near this
// triangle at all" test and for deciding when a triangle has to be split: the
// map is full of triangles far larger than a blast, and a sphere poking through
// the middle of one would otherwise touch no vertex and leave no hole.
static float
PointTriDistSqr(const CVector &p, const STri &t)
{
	CVector a = t.p[0], b = t.p[1], c = t.p[2];
	CVector ab = b - a, ac = c - a, ap = p - a;
	float d1 = DotProduct(ab, ap);
	float d2 = DotProduct(ac, ap);
	if(d1 <= 0.0f && d2 <= 0.0f)
		return ap.MagnitudeSqr();

	CVector bp = p - b;
	float d3 = DotProduct(ab, bp);
	float d4 = DotProduct(ac, bp);
	if(d3 >= 0.0f && d4 <= d3)
		return bp.MagnitudeSqr();

	float vc = d1 * d4 - d3 * d2;
	if(vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f){
		float v = d1 / (d1 - d3);
		return (p - (a + ab * v)).MagnitudeSqr();
	}

	CVector cp = p - c;
	float d5 = DotProduct(ab, cp);
	float d6 = DotProduct(ac, cp);
	if(d6 >= 0.0f && d5 <= d6)
		return cp.MagnitudeSqr();

	float vb = d5 * d2 - d1 * d6;
	if(vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f){
		float w = d2 / (d2 - d6);
		return (p - (a + ac * w)).MagnitudeSqr();
	}

	float va = d3 * d6 - d5 * d4;
	if(va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f){
		float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
		return (p - (b + (c - b) * w)).MagnitudeSqr();
	}

	float denom = 1.0f / (va + vb + vc);
	float v = vb * denom;
	float w = vc * denom;
	return (p - (a + ab * v + ac * w)).MagnitudeSqr();
}

static void
SplitTri(const STri &t, int32 edge, STri &t1, STri &t2)
{
	int32 i = edge;
	int32 j = (edge + 1) % 3;
	int32 k = (edge + 2) % 3;

	SPolyV m;
	m.p = (t.p[i] + t.p[j]) * 0.5f;
	m.u = (t.u[i] + t.u[j]) * 0.5f;
	m.v = (t.v[i] + t.v[j]) * 0.5f;
	for(int32 c = 0; c < 4; c++)
		m.col[c] = LerpByte(t.col[i][c], t.col[j][c], 0.5f);

	t1 = t;
	t2 = t;
	t1.matId = t.matId;
	t2.matId = t.matId;

	// (i, m, k) and (m, j, k) keep the original winding.
	t1.p[0] = t.p[i];  t1.u[0] = t.u[i]; t1.v[0] = t.v[i];
	t1.p[1] = m.p;     t1.u[1] = m.u;    t1.v[1] = m.v;
	t1.p[2] = t.p[k];  t1.u[2] = t.u[k]; t1.v[2] = t.v[k];
	t2.p[0] = m.p;     t2.u[0] = m.u;    t2.v[0] = m.v;
	t2.p[1] = t.p[j];  t2.u[1] = t.u[j]; t2.v[1] = t.v[j];
	t2.p[2] = t.p[k];  t2.u[2] = t.u[k]; t2.v[2] = t.v[k];
	for(int32 c = 0; c < 4; c++){
		t1.col[0][c] = t.col[i][c];
		t1.col[1][c] = m.col[c];
		t1.col[2][c] = t.col[k][c];
		t2.col[0][c] = m.col[c];
		t2.col[1][c] = t.col[j][c];
		t2.col[2][c] = t.col[k][c];
	}
}

static void
SubdivideNear(const STri &t, const CVector &centre, float radius, int32 depth,
              int32 maxDepth, float targetEdge, std::vector<STri> &out)
{
	float e0 = (t.p[0] - t.p[1]).MagnitudeSqr();
	float e1 = (t.p[1] - t.p[2]).MagnitudeSqr();
	float e2 = (t.p[2] - t.p[0]).MagnitudeSqr();
	float longest = Max(e0, Max(e1, e2));
	if(depth >= maxDepth || longest < SQR(targetEdge)){
		out.push_back(t);
		return;
	}

	int32 edge = e0 >= e1 && e0 >= e2 ? 0 : (e1 >= e2 ? 1 : 2);
	STri a, b;
	SplitTri(t, edge, a, b);
	SubdivideNear(a, centre, radius, depth + 1, maxDepth, targetEdge, out);
	SubdivideNear(b, centre, radius, depth + 1, maxDepth, targetEdge, out);
}

static void
RefineSoup(const std::vector<STri> &src, const CVector &centre, float radius,
           int32 maxDepth, float targetEdge, std::vector<STri> &out)
{
	out.clear();
	out.reserve(src.size());
	float nearLimit = SQR(radius * 1.5f);
	for(size_t i = 0; i < src.size(); i++){
		if(PointTriDistSqr(centre, src[i]) > nearLimit){
			out.push_back(src[i]);
			continue;
		}
		SubdivideNear(src[i], centre, radius, 0, maxDepth, targetEdge, out);
	}
}

// Cuts a triangle soup with a sphere. Triangles fully outside are kept, fully
// inside are removed, and triangles on the boundary are split. The cut segments
// are collected in world/local space of the soup so AddCaps can close them.
static void
CarveSoup(const std::vector<STri> &src, const CVector &centre, float radius,
          std::vector<STri> &kept, std::vector<STri> &removed,
          std::vector<SCutEdge> &edges, bool caps, const SStoreys *storeys)
{
	for(size_t i = 0; i < src.size(); i++){
		const STri &t = src[i];
		float s[3];
		int32 inside = 0;
		for(int32 k = 0; k < 3; k++){
			s[k] = SignedCarve(t.p[k], centre, radius);
			if(s[k] < 0.0f)
				inside++;
		}

		if(inside == 0){
			kept.push_back(t);
			continue;
		}
		if(inside == 3){
			removed.push_back(t);
			continue;
		}

		std::vector<SPolyV> outPoly, inPoly, crossings;
		outPoly.reserve(5);
		inPoly.reserve(5);
		crossings.reserve(3);

		for(int32 k = 0; k < 3; k++){
			int32 j = (k + 1) % 3;
			SPolyV vk;
			vk.p = t.p[k];
			vk.u = t.u[k];
			vk.v = t.v[k];
			memcpy(vk.col, t.col[k], 4);

			if(s[k] >= 0.0f)
				outPoly.push_back(vk);
			else
				inPoly.push_back(vk);

			if((s[k] >= 0.0f) != (s[j] >= 0.0f)){
				CVector ip = SegmentRim(t.p[k], t.p[j], centre, radius);
				CVector d = t.p[j] - t.p[k];
				float denom = DotProduct(d, d);
				float tt = denom > 1.0e-9f ? clamp(DotProduct(ip - t.p[k], d) / denom, 0.0f, 1.0f) : 0.0f;

				SPolyV vp;
				vp.p = ip;
				vp.u = t.u[k] + (t.u[j] - t.u[k]) * tt;
				vp.v = t.v[k] + (t.v[j] - t.v[k]) * tt;
				for(int32 c = 0; c < 4; c++)
					vp.col[c] = LerpByte(t.col[k][c], t.col[j][c], tt);
				outPoly.push_back(vp);
				inPoly.push_back(vp);
				crossings.push_back(vp);
			}
		}

		AddFan(kept, outPoly, t.matId);
		AddFan(removed, inPoly, t.matId);

		if(crossings.size() >= 2){
			SCutEdge e;
			e.a = crossings[0];
			e.b = crossings[1];
			e.n = TriNormal(t);
			e.matId = t.matId;
			edges.push_back(e);
			// A triangle cut in three points is degenerate; take the remaining
			// pair as well so the boundary stays closed.
			if(crossings.size() >= 3){
				SCutEdge e2;
				e2.a = crossings[1];
				e2.b = crossings[2];
				e2.n = TriNormal(t);
				e2.matId = t.matId;
				edges.push_back(e2);
			}
		}
	}

	if(caps)
		AddCaps(edges, radius, kept, true, storeys);
}

// ---------------------------------------------------------------------------------
// reading / rebuilding render geometry

static int32
CountGeometryTris(RpGeometry *geo)
{
	if(geo == nil || geo->meshHeader == nil)
		return 0;
	int32 n = 0;
	rw::Mesh *mesh = geo->meshHeader->getMeshes();
	for(uint32 i = 0; i < geo->meshHeader->numMeshes; i++, mesh++){
		if(mesh->numIndices < 3)
			continue;
		if(geo->meshHeader->flags == rw::MeshHeader::TRISTRIP)
			n += mesh->numIndices - 2;
		else
			n += mesh->numIndices / 3;
	}
	return n;
}

static void
ReadGeometryTris(RpGeometry *geo, std::vector<STri> &out, std::vector<int32> *outVert = nil)
{
	if(geo == nil || geo->meshHeader == nil)
		return;
	rw::MorphTarget *morph = geo->morphTargets;
	if(morph == nil || morph->vertices == nil)
		return;

	int32 numVerts = geo->numVertices;
	rw::RGBA *prelit = geo->colors;
	rw::TexCoords *uv = geo->texCoords[0];
	rw::Mesh *mesh = geo->meshHeader->getMeshes();
	bool strip = geo->meshHeader->flags == rw::MeshHeader::TRISTRIP;

	out.reserve(out.size() + CountGeometryTris(geo));
	for(uint32 m = 0; m < geo->meshHeader->numMeshes; m++, mesh++){
		if(mesh->numIndices < 3)
			continue;
		int16 matId = 0;
		if(mesh->material){
			int32 idx = geo->matList.findIndex(mesh->material);
			if(idx >= 0)
				matId = int16(idx);
		}
		if(uv == nil)
			matId = matId;	// untextured tris keep the material for the cap colour

		uint32 k = 0;
		while(k + 2 < mesh->numIndices){
			uint16 idx[3];
			if(strip){
				idx[0] = mesh->indices[k];
				idx[1] = mesh->indices[k + 1 + (k & 1)];
				idx[2] = mesh->indices[k + 2 - (k & 1)];
				k++;
			}else{
				idx[0] = mesh->indices[k];
				idx[1] = mesh->indices[k + 1];
				idx[2] = mesh->indices[k + 2];
				k += 3;
			}
			if(idx[0] >= numVerts || idx[1] >= numVerts || idx[2] >= numVerts)
				continue;

			STri t;
			t.matId = matId;
			for(int32 v = 0; v < 3; v++){
				t.p[v] = CVector(morph->vertices[idx[v]].x, morph->vertices[idx[v]].y, morph->vertices[idx[v]].z);
				if(uv){
					t.u[v] = uv[idx[v]].u;
					t.v[v] = uv[idx[v]].v;
				}else{
					t.u[v] = 0.0f;
					t.v[v] = 0.0f;
				}
				if(prelit){
					t.col[v][0] = prelit[idx[v]].red;
					t.col[v][1] = prelit[idx[v]].green;
					t.col[v][2] = prelit[idx[v]].blue;
					t.col[v][3] = prelit[idx[v]].alpha;
				}else{
					t.col[v][0] = 255;
					t.col[v][1] = 255;
					t.col[v][2] = 255;
					t.col[v][3] = 255;
				}
			}
			out.push_back(t);
			if(outVert != nil)
				for(int32 v = 0; v < 3; v++)
					outVert->push_back(int32(idx[v]));
		}
	}
}

static RpGeometry *
BuildGeometry(RpGeometry *src, const std::vector<STri> &tris)
{
	if(tris.empty() || tris.size() > MAX_SOURCE_TRIS)
		return nil;

	uint32 flags = src->flags & ~(rpGEOMETRYTRISTRIP | rpGEOMETRYNATIVE |
	                              rpGEOMETRYNATIVEINSTANCE | rpGEOMETRYTEXTURED2);
	int32 numTris = int32(tris.size());

	RpGeometry *geo = RpGeometryCreate(numTris * 3, numTris, flags);
	if(geo == nil)
		return nil;

	RpMorphTarget *morph = RpGeometryGetMorphTarget(geo, 0);
	RwV3d *verts = RpMorphTargetGetVertices(morph);
	RwV3d *normals = (flags & rpGEOMETRYNORMALS) ? RpMorphTargetGetVertexNormals(morph) : nil;
	RwRGBA *colors = (flags & rpGEOMETRYPRELIT) ? geo->colors : nil;
	RwTexCoords *uvs = (flags & rpGEOMETRYTEXTURED) ? geo->texCoords[0] : nil;
	RpTriangle *triangles = RpGeometryGetTriangles(geo);
	if(verts == nil || triangles == nil){
		RpGeometryDestroy(geo);
		return nil;
	}

	for(int32 i = 0; i < numTris; i++){
		const STri &t = tris[i];
		CVector n = TriNormal(t);
		for(int32 v = 0; v < 3; v++){
			int32 idx = i * 3 + v;
			verts[idx].x = t.p[v].x;
			verts[idx].y = t.p[v].y;
			verts[idx].z = t.p[v].z;
			if(normals){
				normals[idx].x = n.x;
				normals[idx].y = n.y;
				normals[idx].z = n.z;
			}
			if(colors){
				colors[idx].red = t.col[v][0];
				colors[idx].green = t.col[v][1];
				colors[idx].blue = t.col[v][2];
				colors[idx].alpha = t.col[v][3];
			}
			if(uvs){
				uvs[idx].u = t.u[v];
				uvs[idx].v = t.v[v];
			}
			triangles[i].v[v] = uint16(idx);
		}
		int16 matId = t.matId;
		if(matId < 0 || matId >= src->matList.numMaterials)
			matId = 0;
		triangles[i].matId = uint16(matId);
	}

	for(int32 i = 0; i < src->matList.numMaterials; i++)
		geo->matList.appendMaterial(src->matList.materials[i]);

	if(geo->matList.numMaterials == 0){
		RpMaterial *fallback = RpMaterialCreate();
		geo->matList.appendMaterial(fallback);
		RpMaterialDestroy(fallback);
	}

	geo->calculateBoundingSphere();
	geo->unlock();		// builds one mesh per material
	return geo;
}

// ---------------------------------------------------------------------------------
// reading / rebuilding collision

static void
ReadColModelTris(CColModel *col, std::vector<STri> &out)
{
	if(col == nil)
		return;
	out.reserve(out.size() + col->numTriangles);
	for(int32 i = 0; i < col->numTriangles; i++){
		CColTriangle &ct = col->triangles[i];
		STri t;
		t.matId = ct.surface;
		for(int32 v = 0; v < 3; v++){
			uint16 idx = v == 0 ? ct.a : (v == 1 ? ct.b : ct.c);
			t.p[v] = col->vertices[idx].Get();
			t.u[v] = 0.0f;
			t.v[v] = 0.0f;
			t.col[v][0] = t.col[v][1] = t.col[v][2] = t.col[v][3] = 255;
		}
		out.push_back(t);
	}
}

static bool
BuildColModel(CColModel *src, const std::vector<STri> &tris, CColModel *dst)
{
	if(tris.empty())
		return false;

	*dst = *src;

	if(dst->vertices){
		RwFree(dst->vertices);
		dst->vertices = nil;
	}
	if(dst->triangles){
		RwFree(dst->triangles);
		dst->triangles = nil;
	}
	dst->numTriangles = 0;

	int32 numTris = int32(tris.size());
	dst->vertices = (CompressedVector*)RwMalloc(sizeof(CompressedVector) * numTris * 3);
	dst->triangles = (CColTriangle*)RwMalloc(sizeof(CColTriangle) * numTris);
	if(dst->vertices == nil || dst->triangles == nil){
		if(dst->vertices) RwFree(dst->vertices);
		if(dst->triangles) RwFree(dst->triangles);
		dst->vertices = nil;
		dst->triangles = nil;
		return false;
	}

	for(int32 i = 0; i < numTris; i++){
		const STri &t = tris[i];
		for(int32 v = 0; v < 3; v++){
			dst->vertices[i * 3 + v].Set(t.p[v].x, t.p[v].y, t.p[v].z);
		}
		uint8 surface = uint8(clamp(int32(t.matId), 0, 255));
		dst->triangles[i].Set(i * 3, i * 3 + 1, i * 3 + 2, surface);
	}
	dst->numTriangles = int16(numTris);
	dst->level = LEVEL_GENERIC;		// not owned by a colstore slot
	dst->ownsCollisionVolumes = true;
	CCollision::CalculateTrianglePlanes(dst);
	return true;
}

// ---------------------------------------------------------------------------------
// debris

struct SChunkTri
{
	CVector p[3];
	float u[3], v[3];
	uint8 col[3][4];
	// Kept so the piece can be baked back into a shell geometry when a whole
	// sink is merged into one model: the material list of that geometry is the
	// building's own, and matId is the index into it.
	int16 matId;
};

struct SChunk
{
	SChunkTri tris[MAX_CHUNK_TRIS];
	int32 numTris;
	int8 texSlot;
	int8 bounces;
	int16 pad0;
	CVector pos, vel;
	CVector ax, ay, az;
	CVector spin;
	float radius;
	float groundZ;
	float topZ;			// highest point once settled; other pieces stack on it
	float heapCeil;		// how high this piece may stack; a sink pile is tall
	float floorZ;		// no chunk may ever settle below this (a collapse passes
						// the foot of the building it came from)
	int32 tag;			// which sink produced it, 0 = a plain blast
	uint32 dieTime;
	uint32 nextGroundCheck;
	uint32 spawnTime;
	// Monotonic spawn order. Collapse rubble never expires, so `dieTime` cannot
	// order the pool: once every slot held a ruin, all of them shared the same
	// key and the eviction below kept recycling the same slot (see AddChunk).
	uint32 serial;
	uint32 delayMs;		// collapse: upper storeys start falling after the ones below
	bool active;
	bool settled;
	bool permanent;		// collapse rubble stays for the rest of the level
	// A whole-map shockwave gives every distant building a handful of large
	// stones. They are rendered with the far-LOD pixel/depth compensation and
	// simulated without ground queries or pile stacking; see Update/Render.
	bool farLod;
	// Nuclear fragment: pure ballistic flight (gravity only, no air drag) with
	// its own ground collision, so every one of the tens of thousands of stones
	// integrates independently instead of sharing a pile or a damped velocity.
	bool ballistic;
	uint8 padFar[2];
};

static SChunk ms_aChunks[MAX_CHUNKS];
static int32 ms_numChunks;
// Largest radius currently in the pool. PileTopUnder uses it as a bound so the
// bucket range it walks always covers every neighbour a piece could rest on.
static float ms_maxChunkRadius;
// Spawn order across the whole session. See SChunk::serial.
static uint32 ms_chunkSerial;
// How many slots AddChunk may use. Normally MAX_CHUNKS; REVC_DESTRUCT_POOL
// lowers it so a take can prove the eviction path (a full pool used to swallow
// a whole collapse) without having to bring down six buildings first.
static int32 ms_chunkCap;
// Write cursor for the far-LOD ring partition of ms_aChunks.
static int32 ms_farSlot;
// Set by whoever is about to spawn chunks. `tag` groups the rubble of one sink
// so it can be merged into a single model at the end; `heapCeil` overrides the
// stack height, because the pile of a fallen tower is meant to be tall.
static int32 ms_spawnTag;
static float ms_spawnHeapCeil;
// How far a fresh chunk's vertices are pushed off the ideal solid, as a fraction
// of its own radius. Zero means "use the default": a blast slab is a piece of a
// wall and is left almost alone, a sink stone is a boulder and gets knocked about.
static float ms_spawnJitter;
// Set for the duration of one nuclear OnExplosion.
//
// A collapse normally decides on its own how many pieces it is allowed to add,
// and it can afford that because one building at a time comes down. A nuke
// brings a whole block down in the same frame, so the blast has to hand out the
// shares itself -- without that the first tower took the entire pool and every
// building after it came down with nothing left to spawn (or, worse, evicted the
// rubble that had already landed).
static int32 ms_blastPieceCap;
// While set, DoCollapse ignores its own staging and sinks: the shockwave does
// not watch a building fold, it turns every building it reaches into rubble in
// one go. See the `collective collapse` block in OnExplosion.
static bool ms_blastShatter;
// ---- shockwave impulse / far-LOD spawn state -------------------------------
// Set for the duration of one nuclear job. Every piece the wave produces gets a
// radial kick away from ground zero, including the "letting go" collapse pieces
// which otherwise only drift downwards by a metre or two. That is what makes a
// whole map read as being blown apart instead of quietly folding.
static float ms_blastImpulse;
static CVector ms_blastCentre;
static bool ms_farLod;
// Lightweight-destruction entities. They keep their original geometry, so the
// only state to undo at Shutdown is the hidden flag and the visibility bit.
static CEntity *ms_aHidden[MAX_HIDDEN_ENTITIES];
static CColModel *ms_aHiddenCol[MAX_HIDDEN_ENTITIES];
static int32 ms_numHidden;
// Whole-map wave counters, printed once the queue drains.
static int32 ms_nukeFarJobs;
static int32 ms_nukeFarDone;
static int32 ms_nukeFarPieces;
static int32 ms_nukeShatterJobs;
static int32 ms_nukeFell;
static int32 ms_nukeQueued;
static uint32 ms_nukeStart;		// when the blast was planned
static uint32 ms_nukeRestoreAt;		// 0 = nothing scheduled; else map restore time
// Four entities kept for a one-second-after-restore check: proves whether the
// geometry came back and the renderer still refuses to draw it.
static CEntity *ms_aRestoreProbe[4];
static int32 ms_numRestoreProbe;
static uint32 ms_restoreProbeAt;
// Every sink gets its own id so the pieces it produced can be found again when
// the whole thing is baked into one model. 0 means "not from a sink".
static int32 ms_sinkTagCounter;
// Who fired the blast that is being reported right now. Set immediately before
// CWorld::TriggerExplosion by CExplosion and the drone, consumed once.
static int32 ms_blastSource;
// The value above, latched for the duration of one OnExplosion call. CarveEntity
// runs deep inside that call, long after the one-shot flag has been cleared, and
// it is CarveEntity that has to know whether the hit counts toward the ten.
static int32 ms_activeBlastSource;
static uint8 ms_aChunkVisible[MAX_CHUNKS];
// Per-chunk draw transforms for the far-LOD pass. Kept outside SChunk so the
// physics sim never has to know about them.
static CVector ms_aChunkDrawPos[MAX_CHUNKS];
static float ms_aChunkScale[MAX_CHUNKS];
static uint8 ms_aChunkFar[MAX_CHUNKS];
// Indices of the chunks that survived this frame's visibility test and far
// decimation. DrawChunkPass walks this instead of rescanning the whole 20000
// slot pool four times for every frame of a whole-map wave.
static int32 ms_aDrawList[MAX_CHUNKS];
static int32 ms_nDrawList;
static RwTexture *ms_aChunkTex[MAX_CARVE_TEX];
static int32 ms_numChunkTex;
static RwIm3DVertex ms_aScratch[SCRATCH_VERTS];
static RwImVertexIndex ms_aScratchIndices[SCRATCH_VERTS];
static int32 ms_nScratch;
// ---- per-frame cost accounting ---------------------------------------------
// The frame watchdog reports that there was a stutter but not which half of the
// work produced it. These carry the split from the frame that stuttered into
// the next log line: simulation (integration, contact tests, collapse
// bookkeeping, geometry merge) versus submission (visibility scan plus Im3D
// batches). Cycles rather than milliseconds because GetTickCount has 15.6 ms
// granularity, which is coarser than the thing being measured.
static float ms_lastUpdateMs;		// whole CDestruction3D::Update
static float ms_lastScanMs;		// Render: visibility scan + draw list build
static float ms_lastDrawMs;		// Render: RwIm3D submission
static float ms_lastMergeMs;		// MergeRubble, counted inside ms_lastUpdateMs
// Largest number of chunks AddChunk put into the pool within one frame since
// the last log line. A collapse that lets go of 400 pieces at once and a wave
// that spawns one stone per building look identical in the pool count.
static uint32 ms_spawnFrameNo;
static int32 ms_spawnThisFrame;
static int32 ms_spawnPeak;
// Chunks the pool could not place because every slot was taken; a non-zero
// value here means the rubble was silently dropped, not that the frame was slow.
static int32 ms_spawnFailed;

static float
CyclesToMs(uint32 cycles)
{
	uint32 perMs = CTimer::GetCyclesPerMillisecond();
	if(perMs == 0)
		return 0.0f;
	return float(cycles) / float(perMs);
}

static int32
ChunkTextureSlot(RwTexture *tex)
{
	if(tex == nil)
		return -1;
	for(int32 i = 0; i < ms_numChunkTex; i++)
		if(ms_aChunkTex[i] == tex)
			return i;
	if(ms_numChunkTex >= MAX_CARVE_TEX){
		// Out of slots. Falling back to "no texture" makes the chunk render as a
		// black sheet, so steal a slot that no live chunk is using instead: the
		// worst case is rubble wearing the wrong texture, which still reads as
		// stone, and a long session carving a whole district will hit this.
		int32 pick = -1;
		for(int32 i = 0; i < ms_numChunkTex && pick < 0; i++){
			bool used = false;
			for(int32 j = 0; j < ms_numChunks && !used; j++)
				if(ms_aChunks[j].active && ms_aChunks[j].texSlot == i)
					used = true;
			if(!used)
				pick = i;
		}
		if(pick < 0)
			pick = 0;
		RwTextureDestroy(ms_aChunkTex[pick]);
		ms_aChunkTex[pick] = RwTextureAddRef(tex);
		return pick;
	}
	ms_aChunkTex[ms_numChunkTex] = RwTextureAddRef(tex);
	return ms_numChunkTex++;
}

// `collapse` marks the pieces of a whole building coming down: they get no blast
// impulse (nothing pushed them, the structure simply let go), the upper storeys
// start falling a fraction of a second later than the ones below, and the rubble
// is permanent so the ruin is still standing later. `speedScale`
// keeps the heavy slabs near the hole: a 3 m block thrown at 14 m/s sails down
// the street and the breach is left looking empty.
//
// `groundHint` is the world z a collapse hands in as the floor of last resort.
//
// Defined with the shape builders further down; a chunk is jittered as it is
// created, which happens here.
static CVector ShapeNoise(const CVector &p, uint32 seed);
// Defined with the nuclear work queue near OnExplosion; Init/Shutdown (above it)
// have to be able to drop whatever the last blast left pending.
static void ClearNukeJobs(void);
// Defined with the pile index near PileTopUnder; ClearDebris (above it) has to be
// able to drop the buckets.
static void PileIndexClear(void);

static bool
AddChunk(const std::vector<STri> &tris, const std::vector<int32> &members,
         const CVector &blastPos, float blastRadius, int8 texSlot, bool collapse,
         float speedScale = 1.0f, float groundHint = -1.0e6f)
{
	// Recycle a slot when the pool is full: a free slot first, then rubble that
	// has already expired, then the oldest piece still on screen.
	//
	// The old rule took the smallest `dieTime`, and collapse rubble is permanent
	// (`dieTime = 0x7F000000`). Once the pool held nothing but ruins every one of
	// them carried the same key, so the scan always returned the same index and
	// every new chunk overwrote that one slot: a whole tower came down and
	// exactly one slab appeared at the end of it. On screen the building simply
	// vanished, which is the "fragments are invisible" report. A monotonic serial
	// gives a real ring instead, so the newest rubble is always there and the
	// oldest ruin is the one that fades out.
	int32 nearCap = Min(ms_chunkCap, int32(NEAR_CHUNK_CAP));
	int32 slot = -1;
	if(ms_farLod && ms_chunkCap > int32(NEAR_CHUNK_CAP)){
		// Dedicated ring: O(1) placement and automatic FIFO recycling, and it
		// can never evict the near ruins that are meant to last the level.
		int32 span = ms_chunkCap - int32(NEAR_CHUNK_CAP);
		slot = int32(NEAR_CHUNK_CAP) + (ms_farSlot % span);
		ms_farSlot++;
		// Reused unconditionally. Far stones never join the pile index, so
		// there is no bucket chain to unlink on the old occupant.
	}else{
		for(int32 i = 0; i < nearCap; i++)
			if(!ms_aChunks[i].active){
				slot = i;
				break;
			}
		if(slot < 0){
			uint32 now = CTimer::GetTimeInMilliseconds();
			uint32 oldest = 0xFFFFFFFF;
			for(int32 i = 0; i < nearCap; i++){
				const SChunk &c = ms_aChunks[i];
				if(c.permanent || c.dieTime > now)
					continue;
				if(c.dieTime < oldest){
					oldest = c.dieTime;
					slot = i;
				}
			}
		}
		if(slot < 0){
			uint32 oldest = 0xFFFFFFFF;
			for(int32 i = 0; i < nearCap; i++)
				if(ms_aChunks[i].active && ms_aChunks[i].farLod &&
				   ms_aChunks[i].serial < oldest){
					oldest = ms_aChunks[i].serial;
					slot = i;
				}
		}
		if(slot < 0){
			uint32 oldest = 0xFFFFFFFF;
			for(int32 i = 0; i < nearCap; i++)
				if(ms_aChunks[i].serial < oldest){
					oldest = ms_aChunks[i].serial;
					slot = i;
				}
		}
	}
	if(slot < 0){
		ms_spawnFailed++;
		return false;
	}

	SChunk &c = ms_aChunks[slot];
	memset(&c, 0, sizeof(c));
	c.active = true;
	c.texSlot = texSlot;
	c.farLod = ms_farLod;
	c.ballistic = (ms_blastImpulse > 0.0f);

	int32 count = int32(members.size());
	int32 stride = 1;
	if(count > MAX_CHUNK_TRIS)
		stride = (count + MAX_CHUNK_TRIS - 1) / MAX_CHUNK_TRIS;

	CVector centre(0.0f, 0.0f, 0.0f);
	int32 used = 0;
	for(int32 i = 0; i < count; i += stride){
		const STri &t = tris[members[i]];
		for(int32 v = 0; v < 3; v++)
			centre += t.p[v];
		used++;
	}
	if(used == 0){
		c.active = false;
		return false;
	}
	centre = centre * (1.0f / float(used * 3));

	int32 w = 0;
	for(int32 i = 0; i < count && w < MAX_CHUNK_TRIS; i += stride){
		const STri &t = tris[members[i]];
		SChunkTri &d = c.tris[w++];
		d.matId = t.matId;
		for(int32 v = 0; v < 3; v++){
			d.p[v] = t.p[v] - centre;
			d.u[v] = t.u[v];
			d.v[v] = t.v[v];
			for(int32 k = 0; k < 4; k++)
				d.col[v][k] = t.col[v][k];
		}
	}
	c.numTris = w;

	// Nuclear rubble is pure black and carries no texture. The shockwave flag
	// marks every chunk a nuke spawns (far stones, carved debris, collapse
	// rubble and fallback stones all set it before AddChunk), so this covers
	// all of them without touching ordinary rocket debris. Zeroing the vertex
	// colours here means only the untextured pass can draw them.
	if(c.ballistic){
		c.texSlot = -1;
		for(int32 i = 0; i < c.numTris; i++)
			for(int32 v = 0; v < 3; v++){
				c.tris[i].col[v][0] = 0;
				c.tris[i].col[v][1] = 0;
				c.tris[i].col[v][2] = 0;
			}
	}

	float maxR = 0.0f;
	for(int32 i = 0; i < c.numTris; i++)
		for(int32 v = 0; v < 3; v++){
			float r = c.tris[i].p[v].MagnitudeSqr();
			if(r > maxR)
				maxR = r;
		}
	c.radius = Sqrt(maxR) + 0.2f;
	if(c.radius > ms_maxChunkRadius)
		ms_maxChunkRadius = c.radius;

	// Break the silhouette. See ShapeNoise: the offset is a function of the
	// vertex position, so shared corners move together and the solid stays
	// closed, but no two chunks end up with the same outline.
	{
		float amount = c.radius * (ms_spawnJitter > 0.0f ? ms_spawnJitter
		                                                 : float(CHUNK_SHAPE_JITTER_PCT) * 0.01f);
		for(int32 i = 0; i < c.numTris; i++)
			for(int32 v = 0; v < 3; v++){
				CVector off = ShapeNoise(c.tris[i].p[v], c.serial);
				c.tris[i].p[v] += off * amount;
			}
	}

	c.pos = centre;

	// Average facing of the piece, from the winding it was cut out of.
	CVector normal(0.0f, 0.0f, 0.0f);
	for(int32 i = 0; i < c.numTris; i++)
		normal += CrossProduct(c.tris[i].p[1] - c.tris[i].p[0],
		                       c.tris[i].p[2] - c.tris[i].p[0]);

	CVector dir = centre - blastPos;
	float dist = dir.Magnitude();
	if(dist > 0.01f)
		dir = dir * (1.0f / dist);
	else
		dir = CVector(0.0f, 0.0f, 1.0f);

	// Rubble spalls off the near face, so it has to leave on the side the charge
	// is on. Using the radial `dir` for that test does not work: a charge above
	// the hole makes `dir` almost vertical, its dot product with a horizontal
	// wall normal is noise, and half of every wall ended up pushed through the
	// back of the building where it could not be seen.
	CVector outward = dist > 0.01f ? dir * -1.0f : CVector(0.0f, 0.0f, 1.0f);
	float nl = normal.Magnitude();
	if(nl > 1.0e-4f){
		normal = normal * (1.0f / nl);
		if(DotProduct(normal, outward) < 0.0f)
			normal = normal * -1.0f;
		dir = normal * 0.35f + outward * 0.65f;
		float dl = dir.Magnitude();
		if(dl > 1.0e-4f)
			dir = dir * (1.0f / dl);
		else
			dir = outward;
	}else
		dir = outward;

	// Blast impulse, tuned by where the rubble lands: 26 m/s carried the pieces
	// 20-40 m down the street and out of sight, which reads as the debris simply
	// vanishing. 4-14 m/s puts the pile around the hole where a player expects
	// it, and the stronger drag in Update() keeps the fast pieces from sailing.
	float closeness = clamp(1.0f - dist / Max(blastRadius, 1.0f), 0.0f, 1.0f);
	c.ax = CVector(1.0f, 0.0f, 0.0f);
	c.ay = CVector(0.0f, 1.0f, 0.0f);
	c.az = CVector(0.0f, 0.0f, 1.0f);
	if(collapse){
		// Letting go, not being thrown. The building is coming down on itself, so
		// the impulse is mostly downward: a panel keeps the heading it was cut
		// out of, and anything with a real outward push turns the collapse into
		// a starburst of planks hanging in front of the camera. A little outward
		// drift is still needed or the pieces land in the footprint of the wall
		// they came from and the heap never widens past the foundation.
		c.vel = dir * CGeneral::GetRandomNumberInRange(0.3f, 1.3f) +
		        CVector(CGeneral::GetRandomNumberInRange(-0.6f, 0.6f),
		                CGeneral::GetRandomNumberInRange(-0.6f, 0.6f),
		                -1.2f - CGeneral::GetRandomNumberInRange(0.0f, 2.0f));
		c.spin = CVector(CGeneral::GetRandomNumberInRange(-3.0f, 3.0f),
		                 CGeneral::GetRandomNumberInRange(-3.0f, 3.0f),
		                 CGeneral::GetRandomNumberInRange(-3.0f, 3.0f));
	}else{
		float speed = (4.0f + 8.0f * closeness + CGeneral::GetRandomNumberInRange(0.0f, 2.0f)) *
		              speedScale;
		c.vel = dir * speed +
		        CVector(CGeneral::GetRandomNumberInRange(-1.5f, 1.5f) * speedScale,
		                CGeneral::GetRandomNumberInRange(-1.5f, 1.5f) * speedScale,
		                (3.0f + 3.5f * closeness) * speedScale +
		                    CGeneral::GetRandomNumberInRange(0.0f, 2.0f));
		// Faster chunks also tumble harder; tying the two together keeps the
		// pieces facing away from the blast instead of drifting like paper.
		c.spin = CVector(CGeneral::GetRandomNumberInRange(-6.0f, 6.0f),
		                 CGeneral::GetRandomNumberInRange(-6.0f, 6.0f),
		                 CGeneral::GetRandomNumberInRange(-6.0f, 6.0f));
	}
	if(ms_spawnTag != 0){
		// A sink pile has to be tall, and a slab that lands where its wall used
		// to be is a slab twenty metres out from the middle of the pile. Nudging
		// the outer pieces toward the footprint turns the carpet of panels into
		// a mound -- which is what the rubble of a tower looks like, and the only
		// way the volume ends up under the silhouette of the building instead of
		// spread around it.
		CVector in = blastPos - centre;
		in.z = 0.0f;
		float d = in.Magnitude();
		if(d > 0.5f)
			c.vel += (in * (1.0f / d)) * Min(d * 0.22f, 2.6f);
	}
	// Shockwave launch. A nuclear blast is not a structural failure: every
	// piece leaves ground zero on a ballistic arc that carries it to ~3000 m,
	// spread over several kilometres horizontally. The vertical component
	// dominates; the radial kick plus per-chunk jitter breaks the ring up so
	// the wave does not read as one expanding shell.
	if(ms_blastImpulse > 0.0f){
		CVector kick = centre - ms_blastCentre;
		kick.z = 0.0f;			// radial is horizontal; height comes from launch
		float kl = kick.Magnitude();
		if(kl > 0.01f)
			kick = kick * (1.0f / kl);
		else
			kick = CVector(CGeneral::GetRandomNumberInRange(-1.0f, 1.0f),
			               CGeneral::GetRandomNumberInRange(-1.0f, 1.0f), 0.0f);
		float launch = ms_blastImpulse *
		               CGeneral::GetRandomNumberInRange(0.85f, 1.15f);
		float spread = ms_blastImpulse * float(NUKE_SPREAD_PCT) * 0.01f *
		               CGeneral::GetRandomNumberInRange(0.45f, 1.0f);
		c.vel += kick * spread +
		         CVector(CGeneral::GetRandomNumberInRange(-spread, spread),
		                 CGeneral::GetRandomNumberInRange(-spread, spread),
		                 launch);
		c.spin += CVector(CGeneral::GetRandomNumberInRange(-4.0f, 4.0f),
		                  CGeneral::GetRandomNumberInRange(-4.0f, 4.0f),
		                  CGeneral::GetRandomNumberInRange(-4.0f, 4.0f));
	}
	c.bounces = 0;
	c.spawnTime = CTimer::GetTimeInMilliseconds();
	c.serial = ++ms_chunkSerial;
	// The floor has to be the real ground, never "here minus the bounding
	// radius": with the latter every chunk counted as landed on its own spawn
	// frame, bounced twice and had its horizontal speed zeroed, which is why the
	// rubble dropped straight down and never left the wall.
	// A failed query must not become -1e6: a chunk spawned inside a shell or over
	// a hole then falls forever, which is how the whole ruin disappeared out of
	// the bottom of the street a few seconds after it landed. The vertical probe
	// also misses on terrain seams and over the plaza, so a collapse hands in the
	// foot of its own building as the answer of last resort.
	{
		bool hit;
		float z = CWorld::FindGroundZFor3DCoord(centre.x, centre.y, centre.z + 3.0f, &hit);
		bool haveHint = groundHint > -1.0e5f;
		if(!hit || (haveHint && z < groundHint))
			z = haveHint ? groundHint : centre.z - 3.0f;
		// A collapse hands in the street under its own footprint. The vertical
		// probe is still worth running -- the pile spreads, and a piece that
		// ends up two houses down has to follow the kerb -- but its answer is
		// only trusted near that street. Half the slabs of a ruined block were
		// landing on the roof of the intact building next door, and when that
		// one came down too they were left hanging in the air.
		if(haveHint)
			z = clamp(z, groundHint - 2.0f, groundHint + 4.0f);
		c.floorZ = haveHint ? groundHint : -1.0e6f;
		c.groundZ = Max(z, c.floorZ);
	}
	c.tag = ms_spawnTag;
	// A sink pile has a height budget the plan states in metres above the street,
	// so the ceiling is measured from the street the sink handed in -- not from
	// this stone's own ground. The vertical probe lands on the plaza slab of the
	// building being sunk, two metres up, and a per-stone ceiling carried that
	// offset into the top of the heap.
	c.heapCeil = (ms_spawnHeapCeil > 0.0f && groundHint > -1.0e5f)
	                 ? groundHint + ms_spawnHeapCeil
	                 : c.groundZ + float(COLLAPSE_HEAP_MAX_CM) * 0.01f;
	if(c.farLod){
		// Far rubble is a visual stand-in for a whole building, not a ruin to
		// keep: it outlives the mushroom cloud and then leaves the pool. No
		// stagger -- the wavefront is the timing, not a second per-piece delay.
		c.delayMs = 0;
		c.permanent = false;
		c.dieTime = c.spawnTime + NUKE_FAR_LIFE_MS;
	}else if(collapse){
		c.dieTime = c.spawnTime + DEBRIS_LIFE_MS +
		            uint32(CGeneral::GetRandomNumberInRange(0.0f, float(DEBRIS_LIFE_VARIANCE_MS)));
	}
	// Nuclear fragments need the whole 30 s arc (about 16 s to reach 3000 m,
	// 27 s to the apex); the ordinary 9 s debris life would delete them
	// mid-flight. Each one gets a staggered ground-check deadline so the
	// per-chunk collision probes spread over frames instead of all firing at
	// once on the frame they spawn.
	if(c.ballistic){
		c.permanent = false;
		c.dieTime = c.spawnTime + NUKE_FAR_LIFE_MS;
		c.nextGroundCheck = c.spawnTime +
			uint32(CGeneral::GetRandomNumberInRange(0.0f, 1200.0f));
	}else
		c.nextGroundCheck = 0;

	if(slot >= ms_numChunks)
		ms_numChunks = slot + 1;
	// Burst count for the frame watchdog: whether a stutter arrived with four
	// hundred pieces letting go at once or with none at all is the difference
	// between a spawn cost and a submission cost.
	{
		uint32 fc = CTimer::GetFrameCounter();
		if(fc != ms_spawnFrameNo){
			ms_spawnFrameNo = fc;
			ms_spawnThisFrame = 0;
		}
		if(++ms_spawnThisFrame > ms_spawnPeak)
			ms_spawnPeak = ms_spawnThisFrame;
	}
	return true;
}

// Rubble has to be small before it can look like rubble. Every removed triangle
// is split on its longest edge until no edge is longer than `maxEdge`, otherwise
// one chunk is a single 8 m wall panel. Attributes are interpolated at the
// midpoint so the halves still show the correct part of the texture.
static void
SplitToEdge(const STri &t, float maxEdge, int32 depth, int32 maxDepth, std::vector<STri> &out)
{
	float e0 = (t.p[1] - t.p[2]).MagnitudeSqr();	// opposite p[0]
	float e1 = (t.p[2] - t.p[0]).MagnitudeSqr();	// opposite p[1]
	float e2 = (t.p[0] - t.p[1]).MagnitudeSqr();	// opposite p[2]
	int32 opp = 0;
	float longest = e0;
	if(e1 > longest){ longest = e1; opp = 1; }
	if(e2 > longest){ longest = e2; opp = 2; }

	if(depth >= maxDepth || longest <= maxEdge * maxEdge){
		out.push_back(t);
		return;
	}

	int32 a = (opp + 1) % 3;
	int32 b = (opp + 2) % 3;
	CVector mp = (t.p[a] + t.p[b]) * 0.5f;
	float mu = (t.u[a] + t.u[b]) * 0.5f;
	float mv = (t.v[a] + t.v[b]) * 0.5f;
	uint8 mc[4];
	for(int32 c = 0; c < 4; c++)
		mc[c] = uint8((int32(t.col[a][c]) + int32(t.col[b][c])) / 2);

	// (opp, a, mid) and (opp, mid, b) keep the winding of the parent triangle.
	STri t1 = t;
	t1.p[b] = mp; t1.u[b] = mu; t1.v[b] = mv;
	for(int32 c = 0; c < 4; c++)
		t1.col[b][c] = mc[c];

	STri t2 = t;
	t2.p[a] = mp; t2.u[a] = mu; t2.v[a] = mv;
	for(int32 c = 0; c < 4; c++)
		t2.col[a][c] = mc[c];

	SplitToEdge(t1, maxEdge, depth + 1, maxDepth, out);
	SplitToEdge(t2, maxEdge, depth + 1, maxDepth, out);
}

static void
SplitTriForDebris(const STri &t, int32 depth, std::vector<STri> &out)
{
	SplitToEdge(t, float(DEBRIS_MAX_EDGE_CM) * 0.01f, depth, DEBRIS_SPLIT_DEPTH, out);
}

// Big rubble has to read as a chunk, not as a shard. Splitting on the longest
// edge alone leaves long thin triangles, and a thin triangle extruded into a
// wedge is a three-metre blade standing in the street -- which is exactly how
// the first attempt looked (a field of glass shards, not concrete). This also
// refuses pieces whose altitude is far below their longest side: there is no
// material there to make a block out of, and splitting it further would only
// produce splinters nobody can see.
static void
SplitToBlock(const STri &t, float maxEdge, float minAspect, int32 depth, int32 maxDepth,
             std::vector<STri> &out)
{
	float e0 = (t.p[1] - t.p[2]).MagnitudeSqr();	// opposite p[0]
	float e1 = (t.p[2] - t.p[0]).MagnitudeSqr();	// opposite p[1]
	float e2 = (t.p[0] - t.p[1]).MagnitudeSqr();	// opposite p[2]
	int32 opp = 0;
	float longest = e0;
	if(e1 > longest){ longest = e1; opp = 1; }
	if(e2 > longest){ longest = e2; opp = 2; }
	float L = Sqrt(longest);
	float area = TriArea(t);
	float alt = L > 1.0e-5f ? 2.0f * area / L : 0.0f;

	bool tooBig = L > maxEdge;
	bool tooThin = alt < L * minAspect;
	if(!tooBig && !tooThin){
		out.push_back(t);
		return;
	}
	// Hopeless: even at the smallest size this strip cannot become a block.
	if(tooThin && alt < maxEdge * minAspect * 0.6f)
		return;
	if(depth >= maxDepth){
		out.push_back(t);
		return;
	}

	int32 a = (opp + 1) % 3;
	int32 b = (opp + 2) % 3;
	CVector mp = (t.p[a] + t.p[b]) * 0.5f;
	float mu = (t.u[a] + t.u[b]) * 0.5f;
	float mv = (t.v[a] + t.v[b]) * 0.5f;
	uint8 mc[4];
	for(int32 c = 0; c < 4; c++)
		mc[c] = uint8((int32(t.col[a][c]) + int32(t.col[b][c])) / 2);

	STri t1 = t;
	t1.p[b] = mp; t1.u[b] = mu; t1.v[b] = mv;
	for(int32 c = 0; c < 4; c++)
		t1.col[b][c] = mc[c];

	STri t2 = t;
	t2.p[a] = mp; t2.u[a] = mu; t2.v[a] = mv;
	for(int32 c = 0; c < 4; c++)
		t2.col[a][c] = mc[c];

	SplitToBlock(t1, maxEdge, minAspect, depth + 1, maxDepth, out);
	SplitToBlock(t2, maxEdge, minAspect, depth + 1, maxDepth, out);
}

// One flat triangle extrudes into one solid piece. Rubble that is a single
// zero-thickness triangle reads as paper from any angle, and its edges vanish
// against the background; giving every piece a back face and three sides is what
// makes it look like broken masonry.
static void
MakeWedge(const STri &t, float thickness, std::vector<STri> &out)
{
	CVector n = CrossProduct(t.p[1] - t.p[0], t.p[2] - t.p[0]);
	float len = n.Magnitude();
	if(len > 1.0e-6f)
		n = n * (thickness / len);
	else
		n = CVector(0.0f, 0.0f, thickness);

	STri front = t;
	STri back = t;
	for(int32 v = 0; v < 3; v++){
		back.p[v] = t.p[v] - n;
		// The source prelit colours of these buildings are the night set and can
		// be solid black. Debris is lit by its texture, so it starts neutral.
		for(int32 c = 0; c < 3; c++){
			front.col[v][c] = DEBRIS_SHADE;
			back.col[v][c] = DEBRIS_SHADE_BACK;
		}
		front.col[v][3] = 255;
		back.col[v][3] = 255;
	}

	out.push_back(front);
	// Reversed winding so the back face looks away from the viewer.
	STri backFlip = back;
	backFlip.p[0] = back.p[2];
	backFlip.p[2] = back.p[0];
	for(int32 c = 0; c < 4; c++){
		uint8 tmp = backFlip.col[0][c];
		backFlip.col[0][c] = backFlip.col[2][c];
		backFlip.col[2][c] = tmp;
	}
	out.push_back(backFlip);

	for(int32 e = 0; e < 3; e++){
		int32 a = e;
		int32 b = (e + 1) % 3;
		STri side = t;
		side.p[0] = front.p[a];
		side.p[1] = front.p[b];
		side.p[2] = back.p[b];
		STri side2 = side;
		side2.p[1] = back.p[b];
		side2.p[2] = back.p[a];
		for(int32 v = 0; v < 3; v++){
			for(int32 c = 0; c < 3; c++){
				side.col[v][c] = DEBRIS_SHADE_DARK;
				side2.col[v][c] = DEBRIS_SHADE_DARK;
			}
			side.col[v][3] = 255;
			side2.col[v][3] = 255;
		}
		out.push_back(side);
		out.push_back(side2);
	}
}

// Turns triangle soups into chunks: first the big blocks, then the small chips.
//
// The chips alone (everything split down to 70 cm, 10 cm thick) are what made a
// wall read as a heap of gravel - a grenade in a concrete facade should leave
// slabs you can hide behind as well as rubble. Big pieces are split to a random
// target of 1-5 m with a bounded aspect ratio and extruded thick, so the pile
// has both sizes.
//
// `chipTris` is the rubble: the pieces the cut actually removed, which are mostly
// thin strips along the new rim. `blockTris` is the wall surface that used to fill
// the hole, cut straight out of the pre-carve soup: big slabs cannot be recovered
// from the chips, because a 9 m sphere cutting a coarse wall mesh leaves slivers
// with a median area of a few square centimetres.
// A solid block with its corners knocked off.
//
// The sink field was a field of identical cuboids: two and a half thousand
// squares, all the same size, all upright, and together they read as a stack of
// pallets on the pavement rather than as rubble. What gives a broken block away
// is that no two of its faces are parallel and no two corners are the same
// distance out, so the eight corners are displaced independently -- still twelve
// triangles, a different hexahedron every time, and the shading breaks up with
// it because every face ends up with a different normal.
static void
MakeStone(const CVector &c, float hx, float hy, float hz, float knock,
          int16 matId, std::vector<STri> &out)
{
	CVector p[8];
	for(int32 i = 0; i < 8; i++){
		// Clamped above a quarter so a corner can never cross back through the
		// middle and turn the stone inside out; a thin slab is where that bites.
		float kx = Max(1.0f + CGeneral::GetRandomNumberInRange(-knock, knock), 0.30f);
		float ky = Max(1.0f + CGeneral::GetRandomNumberInRange(-knock, knock), 0.30f);
		float kz = Max(1.0f + CGeneral::GetRandomNumberInRange(-knock, knock), 0.30f);
		p[i] = CVector(c.x + ((i & 1) ? hx : -hx) * kx,
		               c.y + ((i & 2) ? hy : -hy) * ky,
		               c.z + ((i & 4) ? hz : -hz) * kz);
	}
	// Wound outwards, faces in +Z, -Z, +X, -X, +Y, -Y order.
	static const int32 faces[6][4] = {
		{ 4, 6, 7, 5 }, { 0, 1, 3, 2 }, { 1, 5, 7, 3 },
		{ 0, 2, 6, 4 }, { 2, 3, 7, 6 }, { 0, 4, 5, 1 },
	};
	// The stone has to carry the wall's texture across each face. Pinning every
	// corner to the middle of the texture samples one texel and turns the block
	// into an untextured cube of flat colour, which is what the first version of
	// this did -- a street full of cardboard boxes.
	static const float faceUV[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f },
	                                    { 1.0f, 1.0f }, { 0.0f, 1.0f } };
	for(int32 f = 0; f < 6; f++){
		const int32 *q = faces[f];
		// Top and bottom keep the light shade, the sides go darker so a stack of
		// blocks still shows its edges.
		uint8 shade = (f == 0 || f == 4) ? DEBRIS_SHADE : DEBRIS_SHADE_BACK;
		STri t;
		t.matId = matId;
		for(int32 v = 0; v < 3; v++){
			t.col[v][0] = shade;
			t.col[v][1] = shade;
			t.col[v][2] = shade;
			t.col[v][3] = 255;
		}
		int32 order[6] = { 0, 1, 2, 0, 2, 3 };
		for(int32 v = 0; v < 3; v++){
			int32 corner = order[v];
			t.p[v] = p[q[corner]];
			t.u[v] = faceUV[corner][0];
			t.v[v] = faceUV[corner][1];
		}
		out.push_back(t);
		for(int32 v = 0; v < 3; v++){
			int32 corner = order[3 + v];
			t.p[v] = p[q[corner]];
			t.u[v] = faceUV[corner][0];
			t.v[v] = faceUV[corner][1];
		}
		out.push_back(t);
	}
}

// Deterministic offset for one vertex, as a function of where that vertex is.
//
// Every piece of rubble was a clean geometric solid: a wedge cut from a wall, a
// box from the sink field. Two pieces side by side showed the same straight
// edges and the same parallel faces, which is the "clearly procedural" look.
// Displacing each vertex would normally tear a solid apart -- a corner is shared
// by three or more triangles and every copy would move on its own -- so the
// offset is derived from the position, quantised to eight buckets per metre:
// vertices that started in the same place get the same offset and the piece
// stays closed, while its silhouette stops being a polygon.
static CVector
ShapeNoise(const CVector &p, uint32 seed)
{
	int32 ix = int32(Floor(p.x * 8.0f + 0.5f));
	int32 iy = int32(Floor(p.y * 8.0f + 0.5f));
	int32 iz = int32(Floor(p.z * 8.0f + 0.5f));
	uint32 h = (uint32(ix) * 73856093u) ^ (uint32(iy) * 19349663u) ^
	           (uint32(iz) * 83492791u) ^ (seed * 2654435761u);
	h ^= h >> 13; h *= 1274126177u; h ^= h >> 16;
	float a = float(h & 1023u) * (2.0f / 1023.0f) - 1.0f;
	h ^= h >> 11; h *= 2654435761u; h ^= h >> 15;
	float b = float(h & 1023u) * (2.0f / 1023.0f) - 1.0f;
	h ^= h >> 9; h *= 40503u; h ^= h >> 14;
	float c = float(h & 1023u) * (2.0f / 1023.0f) - 1.0f;
	return CVector(a, b, c);
}

// Turns the building that is sinking into a rubble field with volume.
//
// The shell of a VC building is a fine mesh -- triangles half a metre across. Cut
// them apart and each piece is a fingernail: that way a three-storey block produced
// seven hundred wedges whose total volume was a few cubic metres, spread over eight
// hundred square metres of pavement. That is a film of grit, not a pile, and no
// amount of stacking can turn it into one -- the pieces are too small to stack on.
//
// What reads as rubble is a few hundred blocks a few metres across, so the field is
// planned from the *footprint* instead of from the shell: the volume the pile has to
// hold (footprint area x a tenth of the building's height) decides how big the
// blocks are, and how many of them the plan asks for. Cut from the shell, blocks can
// only ever land where the walls were, and the "pile" is a ring of kerbstone around
// an empty middle -- which is exactly what the old grid produced, with its 1.85 m
// blocks and its 700-block ceiling: about a metre of rubble on a ninety-metre base.
//
// The plan is filled in as the shell sinks. Each bite spawns the share of blocks
// that belongs to the depth already gone, at the height that share belongs to, so
// the pile grows from the street up instead of appearing in one frame.

static float
CubeRoot(float v)
{
	if(v <= 0.0f)
		return 0.0f;
	// Newton from a guess above the root. This file links against no libm, and the
	// block size only has to be right to the centimetre.
	float x = v > 8.0f ? v * 0.5f : 2.0f;
	for(int32 i = 0; i < 24; i++)
		x = (2.0f * x + v / (x * x)) * (1.0f / 3.0f);
	return x;
}

// Spawns `count` blocks of the field. `startIndex` is how many are already down:
// stones are laid in layers of one stone each, and the layer index comes from that
// running total, so the pile is built from the street up.
static int32
SpawnSinkField(RpGeometry *srcGeo, const CVector &centre, float rx, float ry,
               float block, float layerThick, float pileH, float groundHint,
               int32 startIndex, int32 count, int32 total)
{
	if(count <= 0 || block <= 0.0f || rx <= 0.0f || ry <= 0.0f)
		return 0;

	// Stones are laid down in layers instead of at a random height in the pile.
	// A heap is built from the bottom up: a stone put at 18 m before its column
	// has any support simply falls to the street, which is why the first version
	// stalled at 14 m no matter how much stone was added. `layerThick` is the mean
	// stone thickness, so one layer ends up one stone high.
	int32 layers = Max(int32(pileH / Max(layerThick, 0.2f) + 0.5f), 1);
	int32 perLayer = Max(total / layers, 1);

	// Which materials the blocks may wear. A facade is four textures and a pile in
	// one of them reads as cardboard; picking per block also keeps the field
	// matching whatever the building was carved down to.
	int32 numMatTex = srcGeo ? Min(srcGeo->matList.numMaterials, 32) : 0;
	int32 textured[32];
	int32 numTextured = 0;
	for(int32 i = 0; i < numMatTex; i++)
		if(srcGeo->matList.materials[i] != nil &&
		   RpMaterialGetTexture(srcGeo->matList.materials[i]) != nil)
			textured[numTextured++] = i;

	std::vector<STri> box;
	std::vector<int32> members;
	int32 spawned = 0;
	for(int32 i = 0; i < count; i++){
		int32 mat = 0;
		int8 slot = 0;
		if(numTextured > 0){
			mat = textured[CGeneral::GetRandomNumberInRange(0, numTextured - 1)];
			slot = ChunkTextureSlot(RpMaterialGetTexture(srcGeo->matList.materials[mat]));
		}

		// Uniform over the field rectangle: the plan's radii are the footprint
		// half-size grown by SINK_PILE_OVERFLOW_PCT, so the stones lie on the
		// building's base and spill past its edges.
		int32 layer = (startIndex + i) / perLayer;
		CVector c(centre.x + CGeneral::GetRandomNumberInRange(-rx, rx),
		          centre.y + CGeneral::GetRandomNumberInRange(-ry, ry),
		          groundHint + float(layer) * layerThick +
		              CGeneral::GetRandomNumberInRange(0.6f, 1.8f));

		// Two independent side lengths. A stone whose width and depth are always
		// equal is a brick, and a field of bricks sorted itself into rows no
		// matter how the yaw was drawn.
		float edgeX = block * CGeneral::GetRandomNumberInRange(0.68f, 1.22f);
		float edgeY = block * CGeneral::GetRandomNumberInRange(0.68f, 1.22f);
		float thick = clamp(Min(edgeX, edgeY) * CGeneral::GetRandomNumberInRange(0.55f, 0.95f),
		                    0.60f, block);
		box.clear();
		MakeStone(c, edgeX * 0.5f, edgeY * 0.5f, thick * 0.5f, 0.24f, int16(mat), box);
		if(box.empty())
			continue;
		// A pile of axis-aligned blocks reads as a grid however varied the sizes
		// are. A random yaw per block is what turns it into rubble, and a few
		// degrees of roll means the top faces are not all parallel to the street.
		{
			float yaw = CGeneral::GetRandomNumberInRange(-3.14f, 3.14f);
			float cs = Cos(yaw), sn = Sin(yaw);
			float roll = CGeneral::GetRandomNumberInRange(-0.16f, 0.16f);
			float cr = Cos(roll), sr = Sin(roll);
			for(size_t k = 0; k < box.size(); k++)
				for(int32 v = 0; v < 3; v++){
					float dx = box[k].p[v].x - c.x;
					float dy = box[k].p[v].y - c.y;
					float dz = box[k].p[v].z - c.z;
					box[k].p[v].x = c.x + dx * cs - dy * sn;
					box[k].p[v].y = c.y + dx * sn + dy * cs;
					// Roll about the stone's own x axis, applied after the yaw.
					float y2 = box[k].p[v].y - c.y;
					box[k].p[v].y = c.y + y2 * cr - dz * sr;
					box[k].p[v].z = c.z + y2 * sr + dz * cr;
				}
		}
		members.clear();
		for(size_t k = 0; k < box.size(); k++)
			members.push_back(int32(k));
		if(AddChunk(box, members, centre, 0.0f, slot, true, 1.0f, groundHint))
			spawned++;
	}
	return spawned;
}

static int32
SpawnDebrisPieces(const std::vector<STri> &chipTris, const std::vector<STri> &blockTris,
                  const CVector &worldBlast, float worldRadius, RpGeometry *srcGeo,
                  int32 budget, bool collapse, float groundHint = -1.0e6f)
{
	// Returns the number of chunks that actually made it into the pool. A sink
	// needs it to know how much of the building has been spent, because the pool
	// can refuse pieces when it is full.
	if(chipTris.empty() && blockTris.empty())
		return 0;

	// Texture per material, resolved once per carved entity.
	RwTexture *matTex[32];
	int32 numMatTex = 0;
	if(srcGeo){
		int32 n = Min(srcGeo->matList.numMaterials, 32);
		numMatTex = n;
		for(int32 i = 0; i < n; i++){
			RpMaterial *mat = srcGeo->matList.materials[i];
			matTex[i] = mat ? RpMaterialGetTexture(mat) : nil;
		}
	}

	std::vector<STri> wedge;
	std::vector<int32> members;
	std::vector<STri> blocks;
	wedge.reserve(MAX_CHUNK_TRIS);
	members.reserve(MAX_CHUNK_TRIS);
	float bigSizeSum = 0.0f, bigSizeMax = 0.0f;
	int32 bigCounted = 0;

	// ---- big blocks (1-5 m) -------------------------------------------------
	const std::vector<STri> &blockSrc = blockTris.empty() ? chipTris : blockTris;
	// `budget` is the whole allowance for this call. A staged collapse calls
	// this once per section, so the slabs have to live inside it -- taking the
	// full COLLAPSE_MAX_BLOCKS six times over ran the chunk pool out of slots
	// and evicted the rubble that had already landed.
	int32 bigBudget = collapse ? Min(COLLAPSE_MAX_BLOCKS, budget)
	                           : Min(BIG_DEBRIS_PER_BLAST, budget);
	int32 chipBudget = collapse ? clamp(budget / 4, 12, 48) : budget;
	int32 bigSpawned = 0;

	if(collapse && bigBudget > 0 && !blockSrc.empty()){
		// ---- collapse: cover the whole section, not a sample of it -----------
		//
		// This is what made a collapse look like the building being deleted. The
		// old code walked the triangle list with a stride and made one chunk per
		// sampled triangle, so a 352-triangle section produced 44 chunks covering
		// 12 % of the facade -- the other 88 % of the wall simply stopped
		// existing when the section broke up, and the pile on the ground was a
		// handful of slabs where a building used to be.
		//
		// Now every triangle of the section is cut into slabs and the slabs are
		// packed several to a chunk (MAX_CHUNK_TRIS / 8 wedges of eight triangles
		// each). Coverage is total; the chunk count only grows with the size of
		// the building, and the pieces stay big for a big building, which is what
		// a tower coming down actually looks like.
		struct SWedge
		{
			STri tri;
			int8 slot;
			float size;
			CVector mid;
		};
		static std::vector<SWedge> wedges;	// scratch, kept across calls
		static std::vector<STri> bag;
		static std::vector<STri> forced;
		wedges.clear();

		float minEdge = float(COLLAPSE_BLOCK_MIN_CM) * 0.01f;
		float maxEdge = float(COLLAPSE_BLOCK_MAX_CM) * 0.01f;
		float minAspect = float(BIG_DEBRIS_MIN_ASPECT_PCT) * 0.01f;
		// Nothing bigger than this may become one wedge. A splinter of shell
		// tens of metres long is not a slab, and one of them hanging across the
		// street is worse than a hole in the pile.
		float wedgeLimit = maxEdge * 1.4f;

		for(size_t i = 0; i < blockSrc.size(); i++){
			const STri &s = blockSrc[i];
			float target = CGeneral::GetRandomNumberInRange(minEdge, maxEdge);
			blocks.clear();
			SplitToBlock(s, target, minAspect, 0, BIG_DEBRIS_SPLIT_DEPTH, blocks);
			// A strip too thin to become a slab used to be dropped outright. In a
			// collapse that is a piece of the building going missing -- but putting
			// the raw triangle back is worse: a torn 95 m splinter of shell came
			// back as one wedge and hung across the whole street (measured
			// bigSize=95 m). Cut it down by edge length only, so it becomes a
			// handful of short slivers and reads as part of the pile.
			if(blocks.empty()){
				SplitToEdge(s, maxEdge, 0, 5, blocks);
				if(blocks.empty())
					blocks.push_back(s);
			}
			for(size_t k = 0; k < blocks.size(); k++){
				const STri &b = blocks[k];
				if(TriArea(b) < 0.05f)
					continue;
				float size = Sqrt(Max((b.p[1] - b.p[0]).MagnitudeSqr(),
				                      Max((b.p[2] - b.p[1]).MagnitudeSqr(),
				                          (b.p[0] - b.p[2]).MagnitudeSqr())));
				if(size > wedgeLimit){
					// SplitToBlock hit its depth limit or its thin-strip escape on
					// a very flat triangle and handed back something oversized.
					// Cut it by edge length alone; anything still over the limit is
					// a splinter, not a slab.
					forced.clear();
					SplitToEdge(b, maxEdge, 0, 6, forced);
					for(size_t f = 0; f < forced.size(); f++){
						const STri &fb = forced[f];
						if(TriArea(fb) < 0.05f)
							continue;
						float fs = Sqrt(Max((fb.p[1] - fb.p[0]).MagnitudeSqr(),
						                    Max((fb.p[2] - fb.p[1]).MagnitudeSqr(),
						                        (fb.p[0] - fb.p[2]).MagnitudeSqr())));
						if(fs > wedgeLimit)
							continue;
						RwTexture *ftex = nil;
						if(fb.matId >= 0 && fb.matId < numMatTex)
							ftex = matTex[fb.matId];
						SWedge fw;
						fw.tri = fb;
						fw.slot = ChunkTextureSlot(ftex);
						fw.size = fs;
						fw.mid = (fb.p[0] + fb.p[1] + fb.p[2]) * (1.0f / 3.0f);
						wedges.push_back(fw);
					}
					continue;
				}
				RwTexture *tex = nil;
				if(b.matId >= 0 && b.matId < numMatTex)
					tex = matTex[b.matId];
				SWedge w;
				w.tri = b;
				w.slot = ChunkTextureSlot(tex);
				w.size = size;
				w.mid = (b.p[0] + b.p[1] + b.p[2]) * (1.0f / 3.0f);
				wedges.push_back(w);
			}
		}

		// One chunk is one draw state, so slabs sharing a material are packed
		// together; the sort also keeps a chunk's pieces adjacent, which is what
		// makes it look like one broken-off mass instead of scrap from all over.
		if(wedges.size() > 1)
			std::sort(wedges.begin(), wedges.end(),
			          [](const SWedge &a, const SWedge &b){ return a.slot < b.slot; });

		// Four slabs to a chunk, and only if they are actually next to each
		// other. Packing eight pieces from unrelated walls into one chunk looked
		// like a free win -- one draw state for eight panels -- but the chunk is
		// a single rigid body: it falls as one, it rests on whichever of its
		// eight pieces is lowest, and the other seven are left hanging in the
		// air where their wall used to be. That is what turned the ruin into a
		// carpet of slabs floating at chest height.
		int32 wedgesPerChunk = 4;
		int32 total = int32(wedges.size());
		// If the section is bigger than the pool can hold, thin evenly instead of
		// eating the first wall and leaving the rest standing.
		int32 capacity = Max(bigBudget * wedgesPerChunk, 1);
		int32 step = total > capacity ? (total + capacity - 1) / capacity : 1;
		float clusterSqr = SQR(float(COLLAPSE_CLUSTER_CM) * 0.01f);

		bag.clear();
		int32 bagCount = 0;
		int8 bagSlot = -1;
		float bagSizeMax = 0.0f;
		CVector bagMid(0.0f, 0.0f, 0.0f);
		bool bagHasMid = false;

		for(int32 i = 0; i < total && bigSpawned < bigBudget; i += step){
			const SWedge &w = wedges[size_t(i)];
			bool flush = bagCount > 0 &&
			             (w.slot != bagSlot || bagCount >= wedgesPerChunk ||
			              (bagHasMid && (w.mid - bagMid).MagnitudeSqr() > clusterSqr));
			if(flush){
				members.clear();
				for(size_t m = 0; m < bag.size(); m++)
					members.push_back(int32(m));
				if(AddChunk(bag, members, worldBlast, worldRadius, bagSlot, true,
				            1.0f, groundHint))
					bigSpawned++;
				bigSizeSum += bagSizeMax;
				if(bagSizeMax > bigSizeMax)
					bigSizeMax = bagSizeMax;
				bigCounted++;
				bag.clear();
				bagCount = 0;
				bagSlot = -1;
				bagSizeMax = 0.0f;
				bagHasMid = false;
			}

			float thick = clamp(w.size * float(COLLAPSE_SLAB_THICK_PCT) * 0.01f,
			                    float(COLLAPSE_SLAB_THICK_MIN_CM) * 0.01f,
			                    float(COLLAPSE_SLAB_THICK_MAX_CM) * 0.01f);
			wedge.clear();
			MakeWedge(w.tri, thick, wedge);
			if(wedge.empty())
				continue;
			// A wedge is eight triangles, so one more only fits if the bag still
			// has room; start a new chunk rather than overflow the slot.
			if(!bag.empty() && int32(bag.size()) + int32(wedge.size()) > MAX_CHUNK_TRIS)
				continue;
			bagSlot = w.slot;
			if(w.size > bagSizeMax)
				bagSizeMax = w.size;
			if(!bagHasMid){
				bagMid = w.mid;
				bagHasMid = true;
			}
			bag.insert(bag.end(), wedge.begin(), wedge.end());
			bagCount++;
		}
		if(bagCount > 0 && bigSpawned < bigBudget){
			members.clear();
			for(size_t m = 0; m < bag.size(); m++)
				members.push_back(int32(m));
			if(AddChunk(bag, members, worldBlast, worldRadius, bagSlot, true,
			            1.0f, groundHint))
				bigSpawned++;
			bigSizeSum += bagSizeMax;
			if(bagSizeMax > bigSizeMax)
				bigSizeMax = bagSizeMax;
			bigCounted++;
			bag.clear();
		}
	}else if(bigBudget > 0 && !blockSrc.empty()){
		// Even coverage: walk the triangle list with a stride so a blast takes a
		// piece of every wall instead of eating one corner first.
		size_t stride = 1;
		if(int32(blockSrc.size()) > bigBudget * 3)
			stride = (blockSrc.size() + size_t(bigBudget * 3) - 1) / size_t(bigBudget * 3);

		for(size_t i = 0; i < blockSrc.size() && bigSpawned < bigBudget; i += stride){
			const STri &src = blockSrc[i];
			float target = CGeneral::GetRandomNumberInRange(float(BIG_DEBRIS_MIN_CM) * 0.01f,
			                                               float(BIG_DEBRIS_MAX_CM) * 0.01f);
			// A block larger than the breach it came out of looks wrong: cap the
			// target at the hole so a grenade leaves 3 m slabs, not a single slab
			// that spans the whole opening.
			target = Min(target, worldRadius * 0.85f);
			// A little jitter per split keeps the blocks from coming out as one
			// uniform grid of squares.
			float edge = target * CGeneral::GetRandomNumberInRange(0.85f, 1.15f);

			blocks.clear();
			SplitToBlock(src, edge, float(BIG_DEBRIS_MIN_ASPECT_PCT) * 0.01f, 0,
			             BIG_DEBRIS_SPLIT_DEPTH, blocks);

			for(size_t k = 0; k < blocks.size() && bigSpawned < bigBudget; k++){
				const STri &b = blocks[k];
				if(TriArea(b) < 0.12f)
					continue;
				// Only the pieces that were really inside the hole: a block
				// taken from the far side of a big source triangle would spawn
				// floating outside the breach in an intact wall.
				CVector bc = (b.p[0] + b.p[1] + b.p[2]) * (1.0f / 3.0f);
				if((bc - worldBlast).MagnitudeSqr() > SQR(worldRadius * 1.1f))
					continue;
				RwTexture *tex = nil;
				if(b.matId >= 0 && b.matId < numMatTex)
					tex = matTex[b.matId];
				int8 texSlot = ChunkTextureSlot(tex);

				// Thickness follows the piece. A quarter of the longest side is
				// what turns the extruded triangle into a slab you read as
				// concrete; below that it is a plate, and plates look like
				// glass when they are standing up in the street.
				float size = Sqrt(Max((b.p[1] - b.p[0]).MagnitudeSqr(),
				                      Max((b.p[2] - b.p[1]).MagnitudeSqr(),
				                          (b.p[0] - b.p[2]).MagnitudeSqr())));
				float thick = clamp(size * 0.30f, 0.32f, 1.10f);

				wedge.clear();
				MakeWedge(b, thick, wedge);
				if(wedge.empty() || int32(wedge.size()) > MAX_CHUNK_TRIS)
					continue;
				members.clear();
				for(size_t m = 0; m < wedge.size(); m++)
					members.push_back(int32(m));
				// Heavy slabs do not fly: without this the 3 m blocks sail 15 m
				// down the street and the breach is left looking empty.
				float speedScale = clamp(1.6f / Max(size, 0.6f), 0.35f, 1.0f);
				if(AddChunk(wedge, members, worldBlast, worldRadius, texSlot, false,
				            speedScale, groundHint))
					bigSpawned++;
				bigSizeSum += size;
				if(size > bigSizeMax)
					bigSizeMax = size;
				bigCounted++;
			}
		}
	}

	// ---- small chips (the original rubble) ---------------------------------
	std::vector<STri> chips;
	int32 spawned = 0;
	for(size_t i = 0; i < chipTris.size(); i++){
		SplitTriForDebris(chipTris[i], 0, chips);
		if(chips.size() >= DEBRIS_MAX_SOURCE_TRIS)
			break;
	}
	for(size_t i = 0; i < chips.size() && spawned < chipBudget; i++){
		const STri &t = chips[i];
		RwTexture *tex = nil;
		if(t.matId >= 0 && t.matId < numMatTex)
			tex = matTex[t.matId];
		int8 slot = ChunkTextureSlot(tex);

		wedge.clear();
		MakeWedge(t, DEBRIS_THICKNESS, wedge);
		if(wedge.empty() || int32(wedge.size()) > MAX_CHUNK_TRIS)
			continue;

		members.clear();
		for(size_t k = 0; k < wedge.size(); k++)
			members.push_back(int32(k));
		if(AddChunk(wedge, members, worldBlast, worldRadius, slot, collapse,
		            1.0f, groundHint))
			spawned++;
	}

	Log("debris chips=%d/%d big=%d/%d (chipSrc=%d blockSrc=%d) bigSize=%.2f/%.2f m",
	    spawned, chipBudget, bigSpawned, bigBudget, int32(chipTris.size()), int32(blockSrc.size()),
	    bigCounted > 0 ? bigSizeSum / float(bigCounted) : 0.0f, bigSizeMax);
	return spawned + bigSpawned;
}

// Converts the carve's local triangles to world space and drops the slivers the
// cut leaves along the new rim (zero-area pieces that fill no pixels).
static void
ToWorldSoup(const std::vector<STri> &localTris, const rw::Matrix *ltm, std::vector<STri> &out)
{
	out.reserve(out.size() + localTris.size());
	int32 dropped = 0;
	for(size_t i = 0; i < localTris.size(); i++){
		STri t = localTris[i];
		for(int32 v = 0; v < 3; v++){
			CVector w = CVector(ltm->pos.x, ltm->pos.y, ltm->pos.z) +
			            CVector(ltm->right.x, ltm->right.y, ltm->right.z) * t.p[v].x +
			            CVector(ltm->up.x, ltm->up.y, ltm->up.z) * t.p[v].y +
			            CVector(ltm->at.x, ltm->at.y, ltm->at.z) * t.p[v].z;
			t.p[v] = w;
		}
		// The cut leaves zero-area slivers along the new rim, and they are what
		// the removed list is mostly made of. A chunk built from those is a line,
		// not a plate, so it fills no pixels at all.
		CVector e0 = t.p[1] - t.p[0];
		float longest = Sqrt(Max(e0.MagnitudeSqr(),
		                         Max((t.p[2] - t.p[1]).MagnitudeSqr(),
		                             (t.p[0] - t.p[2]).MagnitudeSqr())));
		float area2 = CrossProduct(e0, t.p[2] - t.p[0]).Magnitude();
		if(longest < 1.0e-4f || area2 / longest < 0.02f){
			dropped++;
			continue;
		}
		out.push_back(t);
	}
	Log("debris filter src=%d kept=%d dropped=%d", int32(localTris.size()), int32(out.size()), dropped);
}

// Same transform as ToWorldSoup, but keeps every triangle so `local[i]` and
// `out[i]` are the same triangle. The collapse split needs that one-to-one
// correspondence: the upper half stays in the geometry and has to be handed
// back to BuildGeometry in local space, the lower half becomes data for the
// chunk pool and has to be in world space. Losing a sliver on one side only
// would shift every index after it.
static void
ToWorldSoupExact(const std::vector<STri> &local, const rw::Matrix *ltm, std::vector<STri> &out)
{
	out.resize(local.size());
	CVector mpos(ltm->pos.x, ltm->pos.y, ltm->pos.z);
	CVector mright(ltm->right.x, ltm->right.y, ltm->right.z);
	CVector mup(ltm->up.x, ltm->up.y, ltm->up.z);
	CVector mat(ltm->at.x, ltm->at.y, ltm->at.z);
	for(size_t i = 0; i < local.size(); i++){
		STri t = local[i];
		for(int32 v = 0; v < 3; v++)
			t.p[v] = mpos + mright * local[i].p[v].x + mup * local[i].p[v].y +
			         mat * local[i].p[v].z;
		out[i] = t;
	}
}

static void
SpawnDebris(const std::vector<STri> &localTris, const std::vector<STri> &localBlocks,
            const rw::Matrix *ltm, const CVector &worldBlast, float worldRadius,
            RpGeometry *srcGeo, int32 budget)
{
	if(budget <= 0 || (localTris.empty() && localBlocks.empty()))
		return;
	std::vector<STri> world;
	ToWorldSoup(localTris, ltm, world);
	std::vector<STri> worldBlocks;
	if(!localBlocks.empty())
		ToWorldSoup(localBlocks, ltm, worldBlocks);
	SpawnDebrisPieces(world, worldBlocks, worldBlast, worldRadius, srcGeo, budget, false);
}

void
CDestruction3D::ClearDebris(void)
{
	for(int32 i = 0; i < ms_numChunks; i++){
		ms_aChunks[i].active = false;
		ms_aChunks[i].numTris = 0;
	}
	ms_numChunks = 0;
	for(int32 i = 0; i < ms_numChunkTex; i++){
		if(ms_aChunkTex[i])
			RwTextureDestroy(ms_aChunkTex[i]);
		ms_aChunkTex[i] = nil;
	}
	ms_numChunkTex = 0;
	PileIndexClear();
	ms_maxChunkRadius = 0.0f;
}

// ---------------------------------------------------------------------------------
// damaged entity registry

struct SDamaged
{
	CEntity *entity;
	RpGeometry *carved;
	// The model's own geometry as it was before the first carve. The entity's
	// atomic is shared with CSimpleModelInfo::m_atomics[0], so after a carve
	// `GetRwObject()` answers with the *carved* geometry -- restoring from it
	// kept every hole. This pointer is the only clean copy.
	RpGeometry *originalGeo;
	CColModel *col;
	uint16 holes;
	uint32 lastHit;
	// Surface area bookkeeping. The shell is a single-layer skin, so the fraction
	// of it that has been blasted away is the only sane measure of how close the
	// structure is to falling down; triangle count would count a finely split
	// wall as badly damaged just because the artist cut it into more pieces.
	//
	// It is kept per height band as well: a tower loses a whole floor at a time,
	// and a floor is a few percent of a hundred-metre facade. The band that
	// carries the load is the one that has to be measured.
	float areaTotal;
	float areaRemoved;
	float bandTotal[COLLAPSE_BANDS];	// world m2 of each band, 0 = lowest
	float bandRemoved[COLLAPSE_BANDS];
	int32 bandCount;					// bands actually in use, <= COLLAPSE_BANDS
	float bandZMin;						// world z the band table spans
	float bandZMax;
	bool collapsed;
	// A merged block model: holes are allowed, coming down is not. See
	// COLLAPSE_MAX_FOOTPRINT_M. Kept on the entry so the ten-rocket rule does not
	// re-run the whole decision -- and re-log it -- on every hit after the tenth.
	bool blockOnly;
	bool used;
	int32 rpgHits;				// rockets / drone strikes taken; 10 brings it down

	// ---- staged collapse ------------------------------------------------------
	// 0 intact, 1 "it gave, nothing moving yet", 2 upper section in free fall,
	// 3 just landed, 4 lower slices coming apart, 5 finished.
	uint8 phase;
	uint32 phaseTime;			// timestamp the current phase started
	uint32 collapseStart;
	float failZ;				// world z of the failure plane
	float baseZ;				// world z of the model's foot
	float footZ;				// world z the rubble lands on (baseZ can be under
							// the street: a dock model reaches into the water)
	float dropV;				// fall speed of the rigid section, m/s
	float dropped;				// how far it has moved down so far, m
	float sliceZ;				// top of the next lower slice to come apart
	uint32 nextSliceTime;
	int32 phaseSlices;			// sections actually produced below the plane
	float axisZ;				// local z per world z, from the model matrix
	// One flag per geometry vertex: 1 when the vertex belongs to the section
	// that is falling. The shell cannot simply be split in two geometries -- the
	// part below has to stay on screen until its slice comes apart -- so the
	// fall moves only the flagged vertices and the landing removes only the
	// triangles made of them. Heap-allocated because SDamaged is memset to zero
	// all over this file.
	std::vector<uint8> *upperVert;

	// ---- sinking a high rise --------------------------------------------------
	// 6 sinking, 7 merging the rubble. A tower on these phases never spawns a
	// slab until a storey actually reaches the street.
	float sinkV;				// current speed, positive downwards, m/s
	float sunk;					// total drop so far, m
	int32 sinkChunks;			// chunks this sink has produced
	int32 sinkTag;				// tag written onto those chunks
	float sinkHeight;			// world height of the shell when it started
	uint32 nextBandTime;		// when to chew the next storey off the bottom
	bool merged;

	// ---- rubble field ---------------------------------------------------------
	// Planned once when the building gives way (see SpawnSinkField): a rectangle
	// over the footprint, grown by SINK_PILE_OVERFLOW_PCT, filled with stones of
	// `fieldBlock` until the pile stands `fieldPileH` high -- a tenth of the
	// building. `fieldSpawned` of `fieldCount` are already in the pool.
	float fieldCx, fieldCy;		// centre of the footprint, world x/y
	float fieldRx, fieldRy;		// half-size of the field, overflow included
	float fieldBlock;			// stone edge, m
	float fieldPileH;			// how high the pile may stack, m
	float fieldArea;			// footprint area, m2 (logged)
	int32 fieldCount;
	int32 fieldSpawned;
};

static SDamaged ms_aDamaged[MAX_DAMAGED_ENTITIES];
static int32 ms_numDamaged;
static bool ms_bInitialised;
bool CDestruction3D::ms_bEnabled = true;
float CDestruction3D::ms_fDebugRadius = 7.0f;
static bool ms_bEnabledRead;

static void
ReadEnabled(void)
{
	if(ms_bEnabledRead)
		return;
	ms_bEnabledRead = true;
	const char *v = getenv("REVC_DESTRUCTION");
	if(v != nil && v[0] == '0')
		CDestruction3D::ms_bEnabled = false;
}

static SDamaged *
FindDamaged(CEntity *e)
{
	for(int32 i = 0; i < MAX_DAMAGED_ENTITIES; i++)
		if(ms_aDamaged[i].used && ms_aDamaged[i].entity == e)
			return &ms_aDamaged[i];
	return nil;
}

// A VC building is a single-layer skin: every wall is a one-sided sheet with the
// back face culled. Blast a hole in it and the player looks straight through the
// far wall into the sky behind the building -- the hole reads as a hole in the
// world, not in a wall.
//
// Drawing the damaged model two-sided fixes that for free: the far wall's back
// face is already there in the geometry, it was just being culled. What you see
// through the breach is the inside of the shell opposite, which is exactly what
// an untextured concrete interior looks like.
//
// It is installed per atomic, only on models this module has carved, and the
// previous cull mode is restored afterwards so a transparent pass that already
// ran with CULLNONE is not broken.
static RpAtomic *
DestructTwoSidedRender(RpAtomic *atomic)
{
	// One line of proof that the callback is live: without it a silent
	// regression here looks exactly like "the holes are fine".
	static bool logged;
	if(!logged){
		logged = true;
		Log("two-sided render active atomic=%p", atomic);
	}
	int32 old = rwCULLMODECULLBACK;
	RwRenderStateGet(rwRENDERSTATECULLMODE, &old);
	RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);
	AtomicDefaultRenderCallBack(atomic);
	RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)old);
	return atomic;
}

// A model hidden by the wave stops being drawn, and a model that is not drawn
// stops calling IncreaseAlpha. The shared CSimpleModelInfo::m_alpha can be left
// mid-fade (or at zero), and the restored shell then comes back invisible even
// though its geometry and visibility flag are correct. Snap it back.
static void
RestoreModelAlpha(CEntity *e)
{
	if(e == nil)
		return;
	CBaseModelInfo *mi = CModelInfo::GetModelInfo(e->GetModelIndex());
	if(mi != nil && mi->GetModelType() == MITYPE_SIMPLE)
		((CSimpleModelInfo*)mi)->m_alpha = 255;
}

static void
FreeEntry(SDamaged &d, bool restore)
{
	CEntity *e = d.entity;
	if(e != nil){
		if(e->m_rwObject != nil && RwObjectGetType(e->m_rwObject) == rpATOMIC)
			RpAtomicSetRenderCallBack((RpAtomic*)e->m_rwObject, AtomicDefaultRenderCallBack);
		if(restore && e->m_rwObject != nil && RwObjectGetType(e->m_rwObject) == rpATOMIC){
			// Prefer the geometry captured before the first carve. The atomic is
			// shared with CSimpleModelInfo::m_atomics[0], so once it has been
			// carved the model's own pointer answers with the holed geometry --
			// restoring from it left every cut in place.
			RpGeometry *original = d.originalGeo;
			if(original == nil){
				CBaseModelInfo *mi = CModelInfo::GetModelInfo(e->GetModelIndex());
				if(mi != nil){
					RpAtomic *proto = (RpAtomic*)mi->GetRwObject();
					if(proto != nil)
						original = RpAtomicGetGeometry(proto);
				}
			}
			if(original != nil)
				RpAtomicSetGeometry((RpAtomic*)e->m_rwObject, original, 0);
			// Only when the swap did not take. A silent failure here is exactly
			// what "the map never came back" looks like, so it has to be visible.
			if(RpAtomicGetGeometry((RpAtomic*)e->m_rwObject) != original)
				Log("restore geo FAILED ent=%p model=%d orig=%p cur=%p",
				    e, e->GetModelIndex(), original,
				    RpAtomicGetGeometry((RpAtomic*)e->m_rwObject));
		}
		if(e->m_pOverrideColModel == d.col)
			e->m_pOverrideColModel = nil;
		if(e->m_nDestructFlags & DESTRUCT_FLAG_HIDDEN)
			e->bIsVisible = true;
		e->m_nDestructFlags &= ~(DESTRUCT_FLAG_CUSTOM_GEO | DESTRUCT_FLAG_COLLAPSED |
		                         DESTRUCT_FLAG_HIDDEN);
		if(restore){
			RestoreModelAlpha(e);
			// A hidden building is never inserted into the distance-fade list,
			// but it can be left flagged from the frame it disappeared.
			e->bDistanceFade = false;
		}
	}
	if(d.carved != nil){
		RpGeometryDestroy(d.carved);
		d.carved = nil;
	}
	if(d.col != nil){
		delete d.col;
		d.col = nil;
	}
	if(d.upperVert != nil){
		delete d.upperVert;
		d.upperVert = nil;
	}
	// Release the reference taken in CarveEntity. A restored atomic holds its own
	// reference now, so the model's geometry stays alive; an entity that was
	// simply forgotten drops the last one here.
	if(d.originalGeo != nil){
		RpGeometryDestroy(d.originalGeo);
		d.originalGeo = nil;
	}
	memset(&d, 0, sizeof(d));
	if(ms_numDamaged > 0)
		ms_numDamaged--;
}

static SDamaged *
AllocEntry(CEntity *e)
{
	SDamaged *d = FindDamaged(e);
	if(d != nil)
		return d;

	for(int32 i = 0; i < MAX_DAMAGED_ENTITIES; i++)
		if(!ms_aDamaged[i].used){
			memset(&ms_aDamaged[i], 0, sizeof(ms_aDamaged[i]));
			ms_aDamaged[i].used = true;
			ms_aDamaged[i].entity = e;
			ms_numDamaged++;
			return &ms_aDamaged[i];
		}

	// Full: drop the entity that has gone longest without being hit. Collapsed
	// buildings are skipped while any intact one can be evicted instead -- their
	// entry is the only record that the shell was replaced, so recycling it
	// would leave an invisible entity behind with no way to restore it.
	SDamaged *oldest = nil;
	for(int32 i = 0; i < MAX_DAMAGED_ENTITIES; i++){
		if(ms_aDamaged[i].collapsed)
			continue;
		if(oldest == nil || ms_aDamaged[i].lastHit < oldest->lastHit)
			oldest = &ms_aDamaged[i];
	}
	if(oldest == nil){
		// Every slot holds a ruin. Prefer one that has finished coming down: an
		// entry recycled in the middle of a staged collapse takes the record of
		// which triangles are falling with it, and the section stops in mid-air.
		for(int32 i = 0; i < MAX_DAMAGED_ENTITIES; i++){
			if(ms_aDamaged[i].phase != 5)
				continue;
			if(oldest == nil || ms_aDamaged[i].lastHit < oldest->lastHit)
				oldest = &ms_aDamaged[i];
		}
	}
	if(oldest == nil){
		// All of them are still collapsing; something has to give.
		oldest = &ms_aDamaged[0];
		for(int32 i = 1; i < MAX_DAMAGED_ENTITIES; i++)
			if(ms_aDamaged[i].lastHit < oldest->lastHit)
				oldest = &ms_aDamaged[i];
	}
	if(oldest == nil)
		return nil;
	CEntity *oldEntity = oldest->entity;
	FreeEntry(*oldest, true);
	memset(oldest, 0, sizeof(*oldest));
	oldest->used = true;
	oldest->entity = e;
	ms_numDamaged++;
	Log("evict ent=%p (replaced by %p)", oldEntity, e);
	return oldest;
}

// Undo a whole nuclear wave. Every carved shell goes back to the model's own
// geometry, every hidden building becomes visible again, the override collision
// is dropped and the stone pool is emptied. Shared by the ten-second restore
// timer and by Shutdown: the map is a demo, not a permanent ruin.
static void
RestoreWholeMap(const char *why)
{
	int32 restored = 0;
	int32 hidden = 0;
	ms_numRestoreProbe = 0;
	for(int32 i = 0; i < MAX_DAMAGED_ENTITIES; i++){
		if(!ms_aDamaged[i].used)
			continue;
		if(ms_aDamaged[i].entity != nil){
			restored++;
			if(ms_numRestoreProbe < 4)
				ms_aRestoreProbe[ms_numRestoreProbe++] = ms_aDamaged[i].entity;
		}
		FreeEntry(ms_aDamaged[i], true);
	}
	ms_numDamaged = 0;
	for(int32 i = 0; i < ms_numHidden; i++){
		CEntity *e = ms_aHidden[i];
		if(e != nil){
			if(e->m_pOverrideColModel == ms_aHiddenCol[i])
				e->m_pOverrideColModel = nil;
			e->m_nDestructFlags &= ~DESTRUCT_FLAG_HIDDEN;
			e->bIsVisible = true;
			RestoreModelAlpha(e);
			hidden++;
		}
		if(ms_aHiddenCol[i] != nil)
			delete ms_aHiddenCol[i];
		ms_aHidden[i] = nil;
		ms_aHiddenCol[i] = nil;
	}
	ms_numHidden = 0;
	CDestruction3D::ClearDebris();
	ClearNukeJobs();
	ms_nukeFell = 0;
	ms_nukeQueued = 0;
	ms_nukeFarJobs = 0;
	ms_nukeFarDone = 0;
	ms_nukeFarPieces = 0;
	ms_nukeShatterJobs = 0;
	ms_nukeRestoreAt = 0;
	ms_restoreProbeAt = CTimer::GetTimeInMilliseconds() + 1000;
	Log("nuke restore why=%s damaged=%d hidden=%d", why, restored, hidden);
}

// ---------------------------------------------------------------------------------
// the carve itself

// A collapsed building is gone, but the entity still holds a raw pointer to the
// override colmodel, so the object has to stay alive -- it just must not collide.
// Emptied volumes plus a zero-radius bound sphere means the coarse sphere test
// rejects it before anything walks the (now empty) triangle list, so the ruin can
// be walked through instead of leaving an invisible box in the street.
static void
EmptyColModel(CColModel *src, CColModel &dst)
{
	dst = *src;
	dst.RemoveCollisionVolumes();
	dst.level = LEVEL_GENERIC;
	dst.ownsCollisionVolumes = true;
	CVector c(dst.boundingSphere.center.x, dst.boundingSphere.center.y,
	          dst.boundingSphere.center.z);
	dst.boundingSphere.radius = 0.0f;
	dst.boundingBox.Set(c, c);
}

// Which height band a world z falls into. -1 when the entity has no usable
// band table (a fence, a road tile, anything with no vertical extent).
static int32
BandForZ(const SDamaged &d, float z)
{
	float span = d.bandZMax - d.bandZMin;
	if(span < 0.5f || d.bandCount <= 0)
		return -1;
	int32 b = int32((z - d.bandZMin) * (float(d.bandCount) / span));
	return clamp(b, 0, d.bandCount - 1);
}

// Buckets the untouched shell into horizontal bands. Called once per entity,
// from the pre-carve soup, so the denominator never shrinks as the building is
// eaten away.
//
// `world` is already in world space, so its areas are world square metres and
// must not be scaled again -- the first version multiplied by the model scale a
// second time, which shrank every band total and let one band read as 120 %
// destroyed.
static void
BuildBands(SDamaged *d, const std::vector<STri> &world)
{
	for(int32 i = 0; i < COLLAPSE_BANDS; i++){
		d->bandTotal[i] = 0.0f;
		d->bandRemoved[i] = 0.0f;
	}
	d->bandCount = 0;
	if(world.empty())
		return;
	float zMin = 1.0e30f, zMax = -1.0e30f;
	for(size_t i = 0; i < world.size(); i++)
		for(int32 v = 0; v < 3; v++){
			if(world[i].p[v].z < zMin) zMin = world[i].p[v].z;
			if(world[i].p[v].z > zMax) zMax = world[i].p[v].z;
		}
	d->bandZMin = zMin;
	d->bandZMax = zMax;

	// One band per storey, not a fixed twelve: a four-storey shop split into
	// twelve slices gets bands a metre tall, a 7 m hole straddles six of them,
	// and none of them ever reaches the failure percentage.
	float h = zMax - zMin;
	int32 n = int32(h / (float(STOREY_HEIGHT_CM) * 0.01f) + 0.5f);
	d->bandCount = clamp(n, 1, COLLAPSE_BANDS);

	for(size_t i = 0; i < world.size(); i++){
		float cz = (world[i].p[0].z + world[i].p[1].z + world[i].p[2].z) * (1.0f / 3.0f);
		int32 b = BandForZ(*d, cz);
		if(b >= 0)
			d->bandTotal[b] += TriArea(world[i]);
	}
}

// How much surface a band must have before its damage means anything. A fixed
// floor in square metres looked reasonable and quietly made small buildings
// indestructible: a kiosk has two square metres per band, so every band was
// skipped and it could never fail. Relative to the shell instead -- a band with
// a railing's worth of triangles carries no load, and a kiosk's band still
// counts.
static float
BandMinArea(const SDamaged *d)
{
	int32 n = Max(d->bandCount, 1);
	return Max(0.5f, d->areaTotal / float(n) * 0.25f);
}

// Highest band that has lost enough of its own surface to stop carrying the
// load above it. Returns the world z of that band's top, or a huge negative
// when the shell is still standing.
//
// This is the whole reason the west-island towers never came down: the old test
// compared the removed area against the whole model, and a hundred-metre facade
// has thousands of square metres of wall, so wrecking an entire floor stayed
// under a quarter of it forever.
static float
FindFailurePlane(const SDamaged *d)
{
	float best = -1.0e30f;
	float span = d->bandZMax - d->bandZMin;
	if(span < 0.5f)
		return best;
	float minArea = BandMinArea(d);
	for(int32 b = 0; b < d->bandCount; b++){
		if(d->bandTotal[b] < minArea)
			continue;
		float pct = 100.0f * d->bandRemoved[b] / Max(d->bandTotal[b], 1.0f);
		if(pct < float(COLLAPSE_BAND_PCT))
			continue;
		float top = d->bandZMin + span * float(b + 1) / float(Max(d->bandCount, 1));
		if(top > best)
			best = top;
	}
	return best;
}

// Largest share of its own surface any single band has lost.
static float
WorstBandPct(const SDamaged *d)
{
	float worst = 0.0f;
	float minArea = BandMinArea(d);
	for(int32 b = 0; b < d->bandCount; b++){
		if(d->bandTotal[b] < minArea)
			continue;
		float pct = 100.0f * d->bandRemoved[b] / Max(d->bandTotal[b], 1.0f);
		if(pct > worst)
			worst = pct;
	}
	return worst;
}

// Moves the flagged vertices down. `axisZ` is how much world z one local z unit
// buys: a building's matrix is yaw-only, so it is 1 and the caller refuses to
// stage a collapse on anything else, because the same code would shear the model
// instead of dropping it.
static void
ShiftGeometryDown(RpGeometry *geo, float dz, float axisZ, const std::vector<uint8> &mask)
{
	if(geo == nil || geo->morphTargets == nil)
		return;
	rw::MorphTarget *morph = geo->morphTargets;
	if(morph->vertices == nil)
		return;
	float local = Abs(axisZ) > 0.1f ? dz / axisZ : dz;
	int32 n = Min(int32(geo->numVertices), int32(mask.size()));
	for(int32 i = 0; i < n; i++)
		if(mask[i])
			morph->vertices[i].z -= local;
	// Only part of the shell moved, so the sphere cannot be recentred; growing
	// it keeps the section from being culled while it is in the air. The bound
	// sphere lives on the morph target, not on the geometry.
	morph->boundingSphere.radius += dz;
}

// The same move, applied to every vertex: a whole tower going into the ground
// rather than one section of it falling. There is no mask to build, which is
// what makes a per-frame call on a forty-thousand-vertex shell affordable.
static void
ShiftAllGeometryDown(RpGeometry *geo, float dz, float axisZ)
{
	if(geo == nil || geo->morphTargets == nil)
		return;
	rw::MorphTarget *morph = geo->morphTargets;
	if(morph->vertices == nil)
		return;
	float local = Abs(axisZ) > 0.1f ? dz / axisZ : dz;
	RwV3d *v = morph->vertices;
	int32 n = int32(geo->numVertices);
	for(int32 i = 0; i < n; i++)
		v[i].z -= local;
	// The whole thing moved, so the sphere can simply follow it instead of
	// growing. Growing it once per frame is what turned the culling of a sinking
	// tower into a sphere ten metres larger every second.
	morph->boundingSphere.center.z -= local;
}

// Swaps the shell for a new triangle list. An empty list becomes a single
// zero-area triangle: BuildGeometry refuses nothing at all, and leaving the old
// geometry attached would keep the walls drawing after they are gone. The stub
// is parked at the geometry's own local centroid so the rebuilt bounding sphere
// stays where the model is.
static void
ReplaceShell(RpAtomic *atomic, RpGeometry *geo, const std::vector<STri> &localTris, SDamaged *d)
{
	std::vector<STri> wanted;
	if(localTris.empty()){
		CVector lc(0.0f, 0.0f, 0.0f);
		STri stub;
		stub.p[0] = stub.p[1] = stub.p[2] = lc;
		stub.u[0] = stub.u[1] = stub.u[2] = 0.0f;
		stub.v[0] = stub.v[1] = stub.v[2] = 0.0f;
		for(int32 v = 0; v < 3; v++){
			stub.col[v][0] = 0;
			stub.col[v][1] = 0;
			stub.col[v][2] = 0;
			stub.col[v][3] = 255;
		}
		stub.matId = 0;
		wanted.push_back(stub);
	}else
		wanted = localTris;

	RpGeometry *next = BuildGeometry(geo, wanted);
	if(next == nil)
		return;
	RpAtomicSetGeometry(atomic, next, 0);
	if(d->carved != nil && d->carved != next)
		RpGeometryDestroy(d->carved);
	d->carved = next;
}

// Starts a whole-building collapse. The shell is not removed here: the section
// above the failure plane stays exactly where it is, as geometry, and falls by
// having its vertices moved (see UpdateCollapse). A fifty-metre section costs
// no chunks while it is in the air, and it still looks like a wall instead of a
// cloud of debris.
//
// Widest model allowed to fold, in metres. Env-overridable (REVC_DESTRUCT_FOOT)
// so a take can prove the guard on the ordinary test shop instead of hunting a
// district model and shooting it ten times.
static float
MaxFoldSpan(void)
{
	static float v = -1.0f;
	if(v < 0.0f){
		v = float(COLLAPSE_MAX_FOOTPRINT_M) * 0.01f;
		const char *fo = getenv("REVC_DESTRUCT_FOOT");
		if(fo != nil){
			float f = float(atof(fo));
			if(f > 1.0f && f < 2000.0f)
				v = f;
		}
	}
	return v;
}

static bool
DoCollapse(CEntity *e, SDamaged *d, float holeTopZ)
{
	if(d == nil || d->collapsed || d->blockOnly || d->phase != 0)
		return false;
	if(e->m_rwObject == nil || RwObjectGetType(e->m_rwObject) != rpATOMIC){
		Log("collapse skip ent=%p model=%d why=no_atomic", e, e->GetModelIndex());
		d->collapsed = true;		// nothing drawable to knock down
		d->phase = 5;
		return false;
	}

	RpAtomic *atomic = (RpAtomic*)e->m_rwObject;
	RpGeometry *geo = RpAtomicGetGeometry(atomic);
	if(geo == nil || geo->meshHeader == nil){
		Log("collapse skip ent=%p model=%d why=no_geometry", e, e->GetModelIndex());
		d->collapsed = true;
		d->phase = 5;
		return false;
	}
	rw::Matrix *ltm = RwFrameGetLTM(RpAtomicGetFrame(atomic));
	if(ltm == nil){
		Log("collapse skip ent=%p model=%d why=no_matrix", e, e->GetModelIndex());
		d->collapsed = true;
		d->phase = 5;
		return false;
	}

	uint32 t0 = CTimer::GetTimeInMilliseconds();

	std::vector<STri> src, world;
	std::vector<int32> vert;
	ReadGeometryTris(geo, src, &vert);
	if(src.empty()){
		Log("collapse skip ent=%p model=%d why=empty_shell", e, e->GetModelIndex());
		d->collapsed = true;
		d->phase = 5;
		return false;
	}
	ToWorldSoupExact(src, ltm, world);

	// The collapse pushes nothing, so the blast point is only used by the chunk
	// code to decide where a piece came from; the centroid is the neutral choice.
	CVector centre = e->GetBoundCentre();
	float radius = clamp(e->GetBoundRadius(), 3.0f, 40.0f);

	float zMin = 1.0e30f, zMax = -1.0e30f;
	for(size_t i = 0; i < world.size(); i++)
		for(int32 v = 0; v < 3; v++){
			if(world[i].p[v].z < zMin) zMin = world[i].p[v].z;
			if(world[i].p[v].z > zMax) zMax = world[i].p[v].z;
		}
	d->baseZ = zMin;

	// What the rubble lands on, which is not the same as the model's foot. A
	// dock or a pier extends below the waterline, so `baseZ` for those sits ten
	// metres under the street and every slab that trusted it settled into the
	// pavement.
	//
	// A VC building sits on a lot with no ground collision underneath it, so a
	// downward ray from anywhere inside the footprint comes back empty, and the
	// probe from the bound centre -- halfway up a tower -- lands on a setback
	// roof instead of the street. Measured on the west-island towers: 32.9 m for
	// doontoon56 (228 m) and 96.5 m for doontoon23 (184 m). Every slab of those
	// collapses was then stacked in mid-air and the street stayed empty, which
	// on screen is the building vanishing without any rubble.
	//
	// The pile spreads around the footprint, so that ring is where the answer
	// has to come from. Probing just outside the model's own X/Y bounds still
	// finds a kerb or a pavement, which is exactly where the rubble ends up.
	// Footprint, in world space. Used twice below: the ring of street probes is
	// built just outside it, and it decides whether this thing is a building at
	// all (see COLLAPSE_MAX_FOOTPRINT_M).
	float xLo = 1.0e30f, xHi = -1.0e30f, yLo = 1.0e30f, yHi = -1.0e30f;
	for(size_t i = 0; i < world.size(); i++)
		for(int32 v = 0; v < 3; v++){
			const CVector &p = world[i].p[v];
			if(p.x < xLo) xLo = p.x;
			if(p.x > xHi) xHi = p.x;
			if(p.y < yLo) yLo = p.y;
			if(p.y > yHi) yHi = p.y;
		}
	{
		float midX = (xLo + xHi) * 0.5f;
		float midY = (yLo + yHi) * 0.5f;
		// Three rings, because the first one often misses: the pavement under a
		// tower is a thin strip between lots, and a probe that lands inside the
		// neighbouring building finds nothing at all (VC lots have no ground
		// collision under them).
		static const float padList[3] = { 3.0f, 9.0f, 16.0f };
		float lowest = 1.0e30f;
		int32 ring = 0;
		for(int32 r = 0; r < 3; r++){
			float pad = padList[r];
			CVector probes[8] = {
				CVector(xLo - pad, midY, 0.0f),      CVector(xHi + pad, midY, 0.0f),
				CVector(midX, yLo - pad, 0.0f),      CVector(midX, yHi + pad, 0.0f),
				CVector(xLo - pad, yLo - pad, 0.0f), CVector(xHi + pad, yLo - pad, 0.0f),
				CVector(xLo - pad, yHi + pad, 0.0f), CVector(xHi + pad, yHi + pad, 0.0f),
			};
			for(int32 i = 0; i < 8; i++){
				bool hit = false;
				float z = CWorld::FindGroundZFor3DCoord(probes[i].x, probes[i].y, zMin + 3.0f, &hit);
				// A hit well below the model is the seabed under a pier, not a
				// street: the rubble must not settle there.
				if(hit && z >= zMin - 3.0f){
					if(z < lowest)
						lowest = z;
					ring++;
				}
			}
		}
		// The lowest street around the footprint, not the average: one probe can
		// land on the roof of a low annex, and averaging that in lifts the whole
		// pile off the pavement.
		float foot = ring > 0 ? lowest : zMin;
		if(ring == 0){
			bool hitFoot = false;
			foot = CWorld::FindGroundZFor3DCoord(centre.x, centre.y, zMin + 1.5f, &hitFoot);
			if(!hitFoot || foot < zMin - 2.0f){
				bool hitCentre = false;
				float alt = CWorld::FindGroundZFor3DCoord(centre.x, centre.y, centre.z + 1.0f, &hitCentre);
				if(hitCentre && alt >= zMin - 2.0f)
					foot = alt;
				else
					foot = zMin;
			}
		}
		d->footZ = foot;
		Log("collapse foot probe n=%d foot=%.1f zmin=%.1f", ring, foot, zMin);
	}

	// ---- one building, or something that is not a building at all? ------------
	// Decided before the failure plane: a merged block model has no failure plane
	// that means anything, and sinking one would take the rest of the street with
	// it. Wide models keep their holes and stay up (see COLLAPSE_MAX_FOOTPRINT_M).
	float height = zMax - zMin;
	float spanX = xHi - xLo, spanY = yHi - yLo;
	float footSpan = Max(spanX, spanY);
	if(footSpan > MaxFoldSpan()){
		Log("collapse ent=%p model=%d block span=%.1fx%.1f tris=%d -- holes only",
		    e, e->GetModelIndex(), spanX, spanY, CountGeometryTris(geo));
		d->blockOnly = true;
		return false;
	}
	// Knee-high map props are not buildings either: planter boxes, kerb plates and
	// shop signs are placed as building entities and a rocket hole in one of them
	// is right, but "collapse" moves vertex rows and a 40 cm planter folded flat
	// draws its texture across the pavement. A real building's lowest storey is
	// taller than a person.
	//
	// This does NOT catch the downtown planting strips (dtn_veg3/4 read 12-17 m
	// because the model includes the palms): those still fold and still smear
	// grass over the street. Recognising scenery needs the material names, not a
	// height -- see Sec 10 item 24.
	if(height < float(COLLAPSE_MIN_BUILDING_CM) * 0.01f){
		Log("collapse ent=%p model=%d prop h=%.1f span=%.1fx%.1f tris=%d -- holes only",
		    e, e->GetModelIndex(), height, spanX, spanY, CountGeometryTris(geo));
		d->blockOnly = true;
		return false;
	}

	float plane = FindFailurePlane(d);
	// No band has lost half of itself yet -- the shell failed before the damage
	// reached the threshold, or this is the REVC_DESTRUCT_COLLAPSE hook. Fail at
	// the top of the damage instead: everything above it has nothing under it.
	d->failZ = plane > -1.0e29f ? plane : Max(holeTopZ, zMin);

	// ---- high rise: sink, do not shatter ---------------------------------------
	// A tower coming apart into slabs never looks like a tower coming down: the
	// volume is right but the silhouette is a pile of planks. What actually reads
	// is the building sliding into its own footprint -- the whole shell stays one
	// rigid piece and the storeys are eaten off the bottom as they reach the
	// street, so the rubble is produced exactly where it would be produced by a
	// building sinking into the ground.
	//
	// `sinking` is decided before `staged` because the two paths are exclusive.
	// Running the staged setup after the sink flag was set overwrote `phase` with
	// 1, so every tall building the ten-rocket rule brought down still shattered
	// into slabs: the log said `sink=1` while `fall begin` followed, and the sink
	// phases never ran once.
	bool axisUp = Abs(ltm->at.z) > 0.75f;
	bool sinking = axisUp && height >= float(SINK_MIN_HEIGHT_CM) * 0.01f;
	// Test hook: the standing test scene has no tower, so a take can force any
	// building through the sink path and prove the phases run.
	static int32 forceSink = -1;
	if(forceSink < 0)
		forceSink = getenv("REVC_DESTRUCT_SINK") != nil ? 1 : 0;
	if(forceSink)
		sinking = axisUp;
	// A nuclear shockwave does not sink a tower into its own footprint over
	// twenty seconds: it takes the whole block apart at once. See ms_blastShatter.
	if(ms_blastShatter)
		sinking = false;

	// A staged fall needs three things: the local z axis pointing at world up (so
	// a local z shift is a world z drop -- `at` is the z axis, `up` is y: a
	// building's identity matrix reads axes=0/0/1), enough building below the
	// plane to fall onto, and enough left above it to be worth watching.
	bool staged = !sinking && axisUp &&
	              d->failZ > zMin + float(COLLAPSE_MIN_FALL_M) * 0.01f &&
	              d->failZ < zMax - float(COLLAPSE_MIN_TOP_M) * 0.01f;
	// Nor does it wait for the top storeys to slide off a failure plane first.
	if(ms_blastShatter)
		staged = false;
	d->axisZ = ltm->at.z;

	if(sinking){
		d->phase = 6;
		d->phaseTime = t0;
		d->collapseStart = t0;
		d->sinkV = 0.0f;
		d->sunk = 0.0f;
		d->sinkChunks = 0;
		d->sinkHeight = height;
		d->nextBandTime = t0;
		d->sinkTag = ++ms_sinkTagCounter;
		d->merged = false;
		// Plan the rubble field from the footprint, not from the shell. A tenth of
		// the building's height over the whole base, plus the overflow: the stones
		// have to be big enough that SINK_MAX_CHUNKS of them hold that volume, so
		// the size falls out of the volume and the count follows from the size.
		{
			float area = Max(spanX, 1.0f) * Max(spanY, 1.0f);
			float pileH = clamp(height * float(SINK_PILE_HEIGHT_PCT) * 0.01f,
			                    float(SINK_PILE_MIN_CM) * 0.01f,
			                    float(SINK_PILE_MAX_CM) * 0.01f);
			float over = float(SINK_PILE_OVERFLOW_PCT) * 0.01f;
			float fx = spanX * over, fy = spanY * over;
			// Two unknowns that depend on each other: the stones are as big as the
			// volume needs, and the field they cover is the plan plus one stone at
			// each edge. Three passes settle it -- the numbers move by centimetres
			// after the first.
			//
			// The volume is the *field's*, not the footprint's: stones spread 38 %
			// past the plan, and sizing the pile from the footprint alone left it at
			// 13 m where the plan asked for 23.
			float block = float(SINK_BLOCK_MIN_CM) * 0.01f;
			float solid = 0.0f;
			// A stone is a slab, not a cube -- edge x edge x (0.55..0.90) edge --
			// so one stone fills about 0.65 of the cube its edge describes.
			const float perStone = 0.65f;
			for(int32 pass = 0; pass < 3; pass++){
				float field = (fx + block) * (fy + block);
				solid = field * pileH * float(SINK_PILE_FILL_PCT) * 0.01f;
				block = clamp(CubeRoot(solid / (float(SINK_MAX_CHUNKS) * perStone)),
				              float(SINK_BLOCK_MIN_CM) * 0.01f,
				              float(SINK_BLOCK_MAX_CM) * 0.01f);
			}
			float field = (fx + block) * (fy + block);
			solid = field * pileH * float(SINK_PILE_FILL_PCT) * 0.01f;
			int32 count = int32(clamp(solid / (perStone * block * block * block),
			                          40.0f, float(SINK_MAX_CHUNKS)));
			d->fieldCx = (xLo + xHi) * 0.5f;
			d->fieldCy = (yLo + yHi) * 0.5f;
			d->fieldRx = fx * 0.5f;
			d->fieldRy = fy * 0.5f;
			d->fieldBlock = block;
			d->fieldPileH = pileH;
			d->fieldArea = area;
			d->fieldCount = count;
			d->fieldSpawned = 0;
			Log("sink field ent=%p model=%d area=%.0fm2 h=%.1f pile=%.1f block=%.2f "
			    "count=%d field=%.0fx%.0f c=(%.0f %.0f)",
			    e, e->GetModelIndex(), area, height, pileH, block, count,
			    d->fieldRx * 2.0f, d->fieldRy * 2.0f, d->fieldCx, d->fieldCy);
		}
		Log("sink ent=%p model=%d h=%.1f foot=%.1f base=%.1f span=%.1fx%.1f tag=%d",
		    e, e->GetModelIndex(), height, d->footZ, d->baseZ, spanX, spanY, d->sinkTag);
	}

	if(staged){
		d->upperVert = new std::vector<uint8>();
		d->upperVert->assign(size_t(geo->numVertices), 0);
		int32 marked = 0;
		int32 stored = int32(vert.size());
		for(size_t i = 0; i < world.size(); i++){
			float cz = (world[i].p[0].z + world[i].p[1].z + world[i].p[2].z) * (1.0f / 3.0f);
			if(cz < d->failZ)
				continue;
			for(int32 v = 0; v < 3; v++){
				int32 slot = int32(i) * 3 + v;
				if(slot >= stored)
					continue;
				int32 vi = vert[slot];
				if(vi < 0 || vi >= int32(geo->numVertices))
					continue;
				if(!(*d->upperVert)[size_t(vi)]){
					(*d->upperVert)[size_t(vi)] = 1;
					marked++;
				}
			}
		}
		if(marked == 0){
			delete d->upperVert;
			d->upperVert = nil;
			staged = false;
		}else{
			d->phase = 1;
			d->phaseTime = t0;
			d->collapseStart = t0;
			d->dropV = 0.0f;
			d->dropped = 0.0f;
			d->phaseSlices = 0;
			d->sliceZ = d->failZ;
		}
	}

	if(!staged && !sinking){
		// Too short, too steep, or the holes reach the roof: bring it down in one
		// go. Still better than leaving a wall standing on nothing.
		//
		// `pieceCap` is the blast's share when a nuke is running (ms_blastPieceCap),
		// otherwise the constant. This is the one place a nuclear collapse is
		// limited -- without it every building in the ring asked for its own
		// instant 140 and the pool ran out two buildings in.
		int32 pieceCap = ms_blastPieceCap > 0 ? ms_blastPieceCap : COLLAPSE_INSTANT_BLOCKS;
		SpawnDebrisPieces(world, world, centre, radius, geo, pieceCap, true,
		                  d->footZ);
		d->phase = 5;
	}

	// Collision goes away immediately either way: a tower must not shove the
	// player around while it is still standing on screen.
	CColModel *srcCol = e->GetColModel();
	if(srcCol != nil){
		CColModel *dst = new CColModel;
		EmptyColModel(srcCol, *dst);
		CColModel *old = e->m_pOverrideColModel;
		e->m_pOverrideColModel = dst;
		d->col = dst;
		if(old != nil && old != dst)
			delete old;
	}

	d->collapsed = true;
	d->areaRemoved = d->areaTotal;
	e->m_nDestructFlags |= DESTRUCT_FLAG_CUSTOM_GEO | DESTRUCT_FLAG_COLLAPSED;

	if(d->phase == 5)
		ReplaceShell(atomic, geo, std::vector<STri>(), d);

	int32 activeChunks = 0;
	for(int32 i = 0; i < ms_numChunks; i++)
		if(ms_aChunks[i].active)
			activeChunks++;

	Log("collapse ent=%p model=%d staged=%d sink=%d axes=%.2f/%.2f/%.2f failZ=%.1f base=%.1f top=%.1f blocks=%d tris=%d ms=%u",
	    e, e->GetModelIndex(), staged ? 1 : 0, sinking ? 1 : 0,
	    ltm->right.z, ltm->up.z, ltm->at.z, d->failZ, d->baseZ, zMax,
	    activeChunks, int32(src.size()), CTimer::GetTimeInMilliseconds() - t0);
	return true;
}

static CVector
ToLocal(const rw::Matrix *m, const CVector &w)
{
	CVector d = w - CVector(m->pos.x, m->pos.y, m->pos.z);
	CVector r(m->right.x, m->right.y, m->right.z);
	CVector u(m->up.x, m->up.y, m->up.z);
	CVector a(m->at.x, m->at.y, m->at.z);
	float sr = DotProduct(r, r);
	float su = DotProduct(u, u);
	float sa = DotProduct(a, a);
	return CVector(sr > 1.0e-9f ? DotProduct(d, r) / sr : 0.0f,
	               su > 1.0e-9f ? DotProduct(d, u) / su : 0.0f,
	               sa > 1.0e-9f ? DotProduct(d, a) / sa : 0.0f);
}

static float
LocalScale(const rw::Matrix *m)
{
	CVector r(m->right.x, m->right.y, m->right.z);
	CVector u(m->up.x, m->up.y, m->up.z);
	CVector a(m->at.x, m->at.y, m->at.z);
	float s = (Sqrt(DotProduct(r, r)) + Sqrt(DotProduct(u, u)) + Sqrt(DotProduct(a, a))) / 3.0f;
	return s > 1.0e-4f ? s : 1.0f;
}

static bool
CarveEntity(CEntity *e, const CVector &worldPos, float worldRadius, int32 debrisBudget)
{
	// A building that has already come down has nothing left to carve.
	if(e->m_nDestructFlags & DESTRUCT_FLAG_COLLAPSED)
		return false;
	if(e->m_rwObject == nil || RwObjectGetType(e->m_rwObject) != rpATOMIC)
		return false;

	RpAtomic *atomic = (RpAtomic*)e->m_rwObject;
	RpGeometry *geo = RpAtomicGetGeometry(atomic);
	if(geo == nil || geo->meshHeader == nil)
		return false;

	int32 triCount = CountGeometryTris(geo);
	if(triCount < 8 || triCount > MAX_SOURCE_TRIS){
		Log("carve ent=%p model=%d skipped (tris=%d, budget %d)",
		    e, e->GetModelIndex(), triCount, int32(MAX_SOURCE_TRIS));
		return false;
	}

	rw::Matrix *ltm = RwFrameGetLTM(RpAtomicGetFrame(atomic));
	if(ltm == nil)
		return false;

	uint32 t0 = CTimer::GetTimeInMilliseconds();

	CVector localC = ToLocal(ltm, worldPos);
	float localR = worldRadius / LocalScale(ltm);

	// A blast wider than the building itself would delete every triangle and
	// leave nothing to draw. Clamp the carve to a bit over half the model's
	// bound radius so a grenade on a kiosk takes a bite out of it instead of
	// making the kiosk vanish.
	float maxR = e->GetBoundRadius() * 0.55f;
	if(localR > maxR)
		localR = maxR;
	if(localR < 0.8f)
		localR = 0.8f;

	std::vector<STri> src;
	ReadGeometryTris(geo, src);
	if(src.empty())
		return false;

	// Storey estimate and surface area are both measured on the untouched
	// shell, before this blast refines and cuts it: the room generator needs a
	// floor height derived from the whole building, and the collapse test needs
	// a denominator that does not shrink as the building is eaten away.
	SStoreys storeys;
	BuildStoreys(src, storeys);
	float areaTotal = Max(SoupArea(src), 1.0f);
	float areaScale = SQR(LocalScale(ltm));		// local m2 -> world m2

	// The map's triangles are often much bigger than a blast. Split the ones the
	// sphere actually touches, otherwise a 7 m hole can fall entirely inside one
	// 20 m terrain triangle and touch no vertex at all.
	std::vector<STri> refined;
	RefineSoup(src, localC, localR, 4, localR * 0.55f, refined);

	// The wall surface that is about to become the hole. Large rubble has to be
	// cut from this, not from the `removed` list: cutting a coarse wall mesh with
	// a sphere leaves almost nothing but thin strips along the new rim (median
	// area a few square centimetres), and splitting those can never produce a
	// 3 m slab.
	//
	// Taken from `src`, NOT from `refined`: `RefineSoup` has already cut everything
	// near the blast down to localR*0.55 (about 2.5 m for a grenade), and a 2.5 m
	// ceiling is why the first version topped out at 2 m blocks.
	std::vector<STri> holeLocal;
	{
		float holeR2 = SQR(localR * 1.05f);
		for(size_t i = 0; i < src.size(); i++)
			if(PointTriDistSqr(localC, src[i]) <= holeR2)
				holeLocal.push_back(src[i]);
	}

	std::vector<STri> kept, removed;
	std::vector<SCutEdge> edges;
	kept.reserve(refined.size());
	CarveSoup(refined, localC, localR, kept, removed, edges, true, &storeys);
	CullSlivers(kept);

	if(removed.empty() || kept.size() < 8){
		// How far the sphere was from the nearest triangle: 0.00 means the blast
		// went off inside the shell and the cut found nothing to remove, a few
		// metres means it simply missed the wall. Without this number "this
		// building cannot be destroyed" and "that rocket hit the air" log the
		// same line.
		float nearest = 1.0e30f;
		for(size_t i = 0; i < refined.size(); i++){
			float d = PointTriDistSqr(localC, refined[i]);
			if(d < nearest)
				nearest = d;
		}
		Log("carve ent=%p model=%d skipped (kept=%d removed=%d r=%.2f near=%.2f tris=%d)",
		    e, e->GetModelIndex(), int32(kept.size()), int32(removed.size()), localR,
		    nearest < 1.0e29f ? Sqrt(nearest) : -1.0f, triCount);
		return false;
	}

	RpGeometry *carved = BuildGeometry(geo, kept);
	if(carved == nil){
		Log("carve ent=%p model=%d failed to rebuild geometry (kept=%d)",
		    e, e->GetModelIndex(), int32(kept.size()));
		return false;
	}

	// Spawn the debris while `geo` is still the atomic's geometry: the next
	// call drops the atomic's reference, and for a model with a single instance
	// that frees it outright, leaving SpawnDebris to walk a dead material list
	// (that was a hard crash inside RpMaterialGetTexture).
	SpawnDebris(removed, holeLocal, ltm, worldPos, worldRadius, geo, debrisBudget);

	SDamaged *slot = AllocEntry(e);
	// First carve of this entity: remember the model's own geometry. The atomic
	// is shared with CSimpleModelInfo::m_atomics[0], so from now on the model
	// info answers with the carved geometry -- this pointer is the only way back.
	// It needs its own reference: RpAtomicSetGeometry below releases the atomic's
	// hold, and a bare pointer would be freed geometry by the time the restore
	// timer runs (which is exactly what left the walls full of triangles).
	if(slot->originalGeo == nil){
		RpGeometry *plain = RpAtomicGetGeometry(atomic);
		if(plain != nil){
			plain->addRef();	// rw::Geometry keeps its own reference count
			slot->originalGeo = plain;
		}
	}
	if(slot->carved != nil)
		RpGeometryDestroy(slot->carved);

	// The old carved geometry is released by setGeometry; the model's shared
	// geometry stays alive because the model info still owns it.
	RpAtomicSetGeometry(atomic, carved, 0);
	// From here on this model is drawn two-sided, so a breach shows the inside
	// of the opposite wall instead of the sky behind the building.
	RpAtomicSetRenderCallBack(atomic, DestructTwoSidedRender);
	slot->carved = carved;
	slot->holes++;
	// Rockets and drone strikes are counted separately from the surface-area
	// bookkeeping: see the collapse test further down.
	if(ms_activeBlastSource == CDestruction3D::BLAST_SOURCE_RPG ||
	   ms_activeBlastSource == CDestruction3D::BLAST_SOURCE_DRONE)
		slot->rpgHits++;
	slot->lastHit = CTimer::GetTimeInMilliseconds();
	e->m_nDestructFlags |= DESTRUCT_FLAG_CUSTOM_GEO;

	// Track how much of the shell has been destroyed. Geometry is in the atomic's
	// local space, and map models are not all authored at 1 unit = 1 m, so the
	// areas are converted to world m2 before they are compared against the
	// thresholds -- a scaled model would otherwise look 4x bigger than it is and
	// collapse on the first hit.
	//
	// The same total is kept per height band. A tower loses a floor at a time and
	// a floor is a rounding error against a hundred-metre facade, which is why
	// the failure test has to be local: see FindFailurePlane.
	if(slot->areaTotal <= 0.0f){
		slot->areaTotal = areaTotal * areaScale;
		std::vector<STri> worldSrc;
		ToWorldSoupExact(src, ltm, worldSrc);
		BuildBands(slot, worldSrc);
	}
	slot->areaRemoved += SoupArea(removed) * areaScale;
	// World z of the highest point this blast took out: the plane the structure
	// stops being supported at, used whenever no band has failed outright.
	float holeTopZ = -1.0e30f;
	for(size_t i = 0; i < removed.size(); i++){
		CVector lc = (removed[i].p[0] + removed[i].p[1] + removed[i].p[2]) * (1.0f / 3.0f);
		float wz = ltm->pos.z + ltm->right.z * lc.x + ltm->up.z * lc.y + ltm->at.z * lc.z;
		int32 b = BandForZ(*slot, wz);
		if(b >= 0)
			slot->bandRemoved[b] += TriArea(removed[i]) * areaScale;
		for(int32 v = 0; v < 3; v++){
			const CVector &p = removed[i].p[v];
			float vz = ltm->pos.z + ltm->right.z * p.x + ltm->up.z * p.y + ltm->at.z * p.z;
			if(vz > holeTopZ)
				holeTopZ = vz;
		}
	}
	float areaPct = 100.0f * slot->areaRemoved / Max(slot->areaTotal, 1.0f);

	// How irregular the new rim is: the min/max distance from the blast centre to
	// a rim vertex. A perfect sphere gives one number twice; the noise field
	// spreads them by roughly +/-RIM_NOISE_AMP, which is what makes the hole read
	// as torn rather than punched.
	float rimMin = 1.0e9f, rimMax = -1.0e9f;
	for(size_t i = 0; i < edges.size(); i++){
		float da = (edges[i].a.p - localC).Magnitude();
		float db = (edges[i].b.p - localC).Magnitude();
		rimMin = Min(rimMin, Min(da, db));
		rimMax = Max(rimMax, Max(da, db));
	}
	if(edges.empty()){
		rimMin = 0.0f;
		rimMax = 0.0f;
	}

	bool colCarved = false;
	int32 colTris = 0;
	CColModel *srcCol = e->GetColModel();
	if(srcCol != nil && srcCol->numTriangles > 0){
		std::vector<STri> colSrc, colRefined, colKept, colRemoved;
		std::vector<SCutEdge> colEdges;
		ReadColModelTris(srcCol, colSrc);
		RefineSoup(colSrc, localC, localR, 2, localR * 0.9f, colRefined);
		// No storeys for the collision shell: it only has to lose the same
		// volume the visible geometry did, and the interior plates would add
		// thousands of triangles the player can bump into inside a wall.
		CarveSoup(colRefined, localC, localR, colKept, colRemoved, colEdges, true, nil);

		if(int32(colKept.size()) > MAX_COL_TRIS)
			colKept.resize(MAX_COL_TRIS);
		colTris = int32(colKept.size());

		CColModel *dst = new CColModel;
		if(BuildColModel(srcCol, colKept, dst)){
			CColModel *old = e->m_pOverrideColModel;
			e->m_pOverrideColModel = dst;
			slot->col = dst;
			colCarved = true;
			if(old != nil)
				delete old;
		}else{
			delete dst;
		}
	}

	uint32 elapsed = CTimer::GetTimeInMilliseconds() - t0;
	float worstPct = WorstBandPct(slot);
	Log("carve ent=%p model=%d rpg=%d tris=%d->%d removed=%d edges=%d rim=%.2f..%.2f col=%d/%d debris=%d budget=%d storeys=%d/%d area=%.1f%% (%.0f/%.0f m2) band=%.0f%% holeTop=%.1f ms=%u",
	    e, e->GetModelIndex(), slot->rpgHits, triCount, int32(kept.size()),
	    int32(removed.size()),
	    int32(edges.size()), rimMin, rimMax, colCarved ? 1 : 0, colTris,
	    int32(CDestruction3D::GetDebrisCount()), debrisBudget, storeys.floors,
	    storeys.valid ? 1 : 0, areaPct, slot->areaRemoved, slot->areaTotal,
	    worstPct, holeTopZ, elapsed);

	// Enough of the building is gone that the rest cannot stand. See DoCollapse.
	//
	// The test is per height band, not over the whole shell: a tower's facade is
	// thousands of square metres, so the storey that actually failed never shows
	// up in a whole-model percentage. A band that has lost half of itself is the
	// plane the building folds at.
	float failPlane = FindFailurePlane(slot);
	// Test hook: the automated take cannot reliably reproduce a dozen grenades
	// on the same wall, so REVC_DESTRUCT_COLLAPSE=1 collapses on any real hit.
	static int32 forceCollapse = -1;
	if(forceCollapse < 0)
		forceCollapse = getenv("REVC_DESTRUCT_COLLAPSE") != nil ? 1 : 0;

	bool collapseNow;
	if(forceCollapse){
		collapseNow = slot->areaRemoved > 0.0f;
	}else if(slot->rpgHits >= int32(RPG_HITS_TO_COLLAPSE)){
		// Ten rockets and it comes down, whatever the surface area says. The
		// area test is the right model for a wall being chewed away by small
		// arms fire, but ten rocket hits on a tower put ten holes in a facade
		// that is still ninety percent intact, and the building just stood
		// there. A rocket launcher is an explicit "I want this gone".
		collapseNow = true;
		Log("carve ent=%p model=%d rpg=%d -> collapse",
		    e, e->GetModelIndex(), slot->rpgHits);
	}else{
		collapseNow = failPlane > -1.0e29f &&
		              slot->areaRemoved >= float(COLLAPSE_MIN_AREA_M2);
		// One rocket must not level a building. A single hit only collapses what
		// it practically obliterated; otherwise the structure has to be hit twice.
		if(slot->holes < COLLAPSE_MIN_HITS)
			collapseNow = collapseNow && worstPct >= float(COLLAPSE_OBLITERATE_PCT);
	}
	if(collapseNow)
		DoCollapse(e, slot, holeTopZ);

	return true;
}

// ---------------------------------------------------------------------------------
// module lifetime

void
CDestruction3D::Init(void)
{
	if(ms_bInitialised)
		return;
	ms_bInitialised = true;
	ReadEnabled();
	memset(ms_aDamaged, 0, sizeof(ms_aDamaged));
	ms_numDamaged = 0;
	memset(ms_aChunks, 0, sizeof(ms_aChunks));
	ms_numChunks = 0;
	ms_chunkSerial = 0;
	ms_chunkCap = MAX_CHUNKS;
	ms_farSlot = 0;
	{
		const char *pool = getenv("REVC_DESTRUCT_POOL");
		if(pool != nil){
			int32 n = atoi(pool);
			if(n >= 64 && n <= int32(MAX_CHUNKS))
				ms_chunkCap = n;
		}
	}
	ms_numChunkTex = 0;
	ms_numHidden = 0;
	ms_blastImpulse = 0.0f;
	ms_farLod = false;
	ms_nukeFarJobs = 0;
	ms_nukeFarDone = 0;
	ms_nukeFarPieces = 0;
	ms_nukeRestoreAt = 0;
	ClearNukeJobs();
	Log("init enabled=%d", ms_bEnabled ? 1 : 0);
}

void
CDestruction3D::Shutdown(void)
{
	if(!ms_bInitialised)
		return;
	// Same restore the ten-second nuclear timer runs: carved shells back to the
	// model geometry, hidden buildings visible, override collision dropped,
	// stone pool emptied.
	RestoreWholeMap("shutdown");
	Log("shutdown");
	ms_bInitialised = false;
}

void
CDestruction3D::ForgetEntity(CEntity *e)
{
	if(e == nil)
		return;
	SDamaged *d = FindDamaged(e);
	if(d != nil)
		FreeEntry(*d, false);
}

bool
CDestruction3D::HasCustomGeometry(const CEntity *e)
{
	return e != nil && (e->m_nDestructFlags & DESTRUCT_FLAG_CUSTOM_GEO) != 0;
}

bool
CDestruction3D::HasCustomCollision(const CEntity *e)
{
	return e != nil && e->m_pOverrideColModel != nil;
}

int32
CDestruction3D::GetDamagedCount(void)
{
	return ms_numDamaged;
}

int32
CDestruction3D::GetDebrisCount(void)
{
	int32 n = 0;
	for(int32 i = 0; i < ms_numChunks; i++)
		if(ms_aChunks[i].active)
			n++;
	return n;
}

// ---------------------------------------------------------------------------------
// explosion entry point

void
CDestruction3D::SetBlastSource(int32 source)
{
	ms_blastSource = source;
	// A source that is set but never consumed would be inherited by the next
	// unrelated explosion, so the caller is timed out by the very next blast:
	// OnExplosion always clears it, set or not.
}

// ---------------------------------------------------------------------------------
// nuclear blast work queue
//
// A bomb does two things a rocket never does: it brings down a whole block, and
// it reaches a quarter of a kilometre. Doing both inside OnExplosion was one
// frame of ~200 ms -- the take measured the frame the bomb went off as a hard
// stutter -- and it also meant nothing past the first hundred metres was ever
// touched, because there was no budget left to touch it with.
//
// So the blast only *plans*: one job per building, with a due time that follows
// the shockwave outward, and Update() spends a few milliseconds of each frame
// working through them. The building is looked up again from its stored position
// instead of holding a pointer for a second: streaming can recycle an entity in
// that time, and a stale pointer would take a random building down with it.

struct SNukeJob
{
	CVector centre;		// bound centre when the blast was planned (also the lookup key)
	CVector hitPos;		// centre of the carve sphere: the near facade, not the middle
	CVector blastPos;		// ground zero, for the radial impulse on every piece
	float hitRadius;	// carve radius at that facade, shrunk by distance
	float boundR;		// model bound radius, for far-piece placement
	int32 modelIndex;
	int32 pieceCap;		// chunks this building may add (shatter jobs only)
	float blastDist;	// how far the shell was from the bomb, for the log
	float falloff;		// 0 at ground zero, 1 at the edge of the reach ring
	uint32 due;			// ms
	bool shatter;
	bool lightweight;	// whole-map far ring: hide + ten big stones, no rebuild
};

enum {
	// A whole-map wave plans a job for every building entity in the level.
	MAX_NUKE_JOBS = 8192,
	// Buildings brought down inside the frame the bomb goes off on. Two is enough
	// for the blast to have an immediate visible effect -- the fireball is drawn
	// on that frame and needs something to be happening under it.
	NUKE_INLINE_JOBS = 2,
	// How long a frame may spend on the queue. One DoCollapse is 5-15 ms, so the
	// full-fidelity jobs still pace themselves; lightweight jobs are cheap.
	NUKE_JOB_BUDGET_MS = 6,
	// A lightweight job is a dozen MakeStone calls. At 60 fps a 7 s wave has
	// ~420 frames, so 28 per frame clears the whole map without a single stall.
	NUKE_JOBS_PER_FRAME = 28,
};

static SNukeJob ms_aNukeJobs[MAX_NUKE_JOBS];
static int32 ms_numNukeJobs;
// Consumed prefix of the queue. Shifting the array down by one on every job was
// O(n^2) once the queue held thousands of buildings; a head index makes dequeue
// O(1) and keeps the wave inside its frame budget.
static int32 ms_nukeJobHead;
// Progress of the blast that is currently spreading, so a take can read it out of
// the log instead of having to watch the frame rate.
static uint32 ms_nukeLastLog;
static uint32 ms_nukeLogPrint;

static void ClearNukeJobs(void);

static void
ClearNukeJobs(void)
{
	ms_numNukeJobs = 0;
	ms_nukeJobHead = 0;
}

static void
QueueNukeJob(const SNukeJob &job)
{
	// Compact a fully consumed queue before a second warhead plans a new wave.
	if(ms_nukeJobHead > 0 && ms_numNukeJobs >= int32(MAX_NUKE_JOBS)){
		int32 left = ms_numNukeJobs - ms_nukeJobHead;
		for(int32 i = 0; i < left; i++)
			ms_aNukeJobs[i] = ms_aNukeJobs[ms_nukeJobHead + i];
		ms_numNukeJobs = left;
		ms_nukeJobHead = 0;
	}
	if(ms_numNukeJobs >= int32(MAX_NUKE_JOBS))
		return;
	ms_aNukeJobs[ms_numNukeJobs++] = job;
}

// The entity a job was written for, found again by position and model. Returns
// nil if the building has been streamed out or replaced in the meantime, which
// is the correct answer: the blast does not get to touch whatever moved in.
static CEntity *
ResolveNukeJob(const SNukeJob &j)
{
	// The job's key is the BOUND centre, but FindObjectsInRange tests the
	// entity's POSITION. On a tall tower those differ by more than the old 2 m
	// search radius, so a wide-model job could silently resolve to nil and the
	// building stayed standing. Search a footprint-sized radius and pick the
	// closest matching bound centre instead.
	CEntity *ents[128];
	int16 found = 0;
	float r = clamp(j.boundR, 8.0f, 45.0f);
	CWorld::FindObjectsInRange(j.centre, r, true, &found, ARRAY_SIZE(ents),
	                           ents, true, false, false, false, false);
	CEntity *best = nil;
	float bestD = 1.0e9f;
	for(int32 i = 0; i < found; i++){
		CEntity *e = ents[i];
		if(e == nil || !e->IsBuilding() || e->GetModelIndex() != j.modelIndex)
			continue;
		float d = (e->GetBoundCentre() - j.centre).MagnitudeSqr();
		if(d < bestD){
			bestD = d;
			best = e;
		}
	}
	return best;
}

// ---- lightweight whole-map destruction -------------------------------------
// A distant building is not worth a geometry rebuild, a registry slot or a
// carved collision mesh. It is taken off the render list and replaced by ten
// large cut blocks that fly outwards on the shockwave. The only state to undo
// is the hidden flag, the visibility bit and the empty collision override.

// Ten big stones distributed over the building's silhouette. From 8 km a
// vertical spread reads as a tower coming apart; a flat ring of ten identical
// boxes reads as a plate. Each stone is a real 12-triangle solid so the far-LOD
// pixel compensation has something with volume to draw.
static int32
SpawnFarPieces(CEntity *e, const SNukeJob &j)
{
	// Nuclear stones are pure black with no texture (AddChunk zeroes their
	// vertex colours), so there is no reason to walk the model's material list
	// for one. Skipping it also avoids a texture lookup per stone on a wave of
	// five thousand buildings, most of which never streamed a geometry in.
	CVector bc = e->GetBoundCentre();
	float br = clamp(j.boundR, 3.0f, 90.0f);
	// A VC lot has no ground collision underneath the building, so a downward
	// probe from the sky comes back empty. The low corner of the bound sphere
	// (or the collision box, when there is one) is the floor of last resort.
	float footZ = bc.z - br;
	CColModel *col = e->GetColModel();
	if(col != nil){
		float cz = col->boundingBox.min.z;
		if(cz > -1.0e5f && cz < bc.z + br)
			footZ = Max(footZ, cz);
	}
	footZ = Max(footZ, 0.5f);

	int32 count = int32(NUKE_FAR_PIECES);
	float minEdge = float(NUKE_FAR_STONE_MIN_CM) * 0.01f;
	float maxEdge = float(NUKE_FAR_STONE_MAX_CM) * 0.01f;
	float edge = clamp(br * 0.55f, minEdge, maxEdge);
	std::vector<STri> box;
	std::vector<int32> members;
	int32 spawned = 0;
	for(int32 k = 0; k < count; k++){
		int32 mat = 0;
		int8 slot = -1;		// pure black, no texture
		float ang = float(k) * (6.2831853f / float(count)) +
		            CGeneral::GetRandomNumberInRange(-0.25f, 0.25f);
		float rr = br * CGeneral::GetRandomNumberInRange(0.18f, 0.62f);
		float hf = (float(k) + 0.5f) / float(count);
		CVector c(bc.x + Cos(ang) * rr,
		          bc.y + Sin(ang) * rr,
		          footZ + (bc.z + br - footZ) * hf);
		float ex = edge * CGeneral::GetRandomNumberInRange(0.70f, 1.25f);
		float ey = edge * CGeneral::GetRandomNumberInRange(0.70f, 1.25f);
		float ez = clamp(Min(ex, ey) * CGeneral::GetRandomNumberInRange(0.55f, 0.90f),
		                 0.60f, edge);
		box.clear();
		MakeStone(c, ex * 0.5f, ey * 0.5f, ez * 0.5f, 0.30f, int16(mat), box);
		if(box.empty())
			continue;
		float yaw = CGeneral::GetRandomNumberInRange(-3.14f, 3.14f);
		float cs = Cos(yaw), sn = Sin(yaw);
		for(size_t t = 0; t < box.size(); t++)
			for(int32 v = 0; v < 3; v++){
				float dx = box[t].p[v].x - c.x;
				float dy = box[t].p[v].y - c.y;
				box[t].p[v].x = c.x + dx * cs - dy * sn;
				box[t].p[v].y = c.y + dx * sn + dy * cs;
			}
		members.clear();
		for(size_t t = 0; t < box.size(); t++)
			members.push_back(int32(t));
		// blastPos is passed as the impulse origin; AddChunk adds the radial
		// shockwave kick on top of its normal outward velocity.
		if(AddChunk(box, members, j.blastPos, Max(j.blastDist, 1.0f), slot,
		            false, 1.0f, footZ))
			spawned++;
	}
	return spawned;
}

static void
HideWholeMapBuilding(CEntity *e, const SNukeJob &j)
{
	// Empty the collision so the player does not bump into an invisible tower.
	CColModel *src = e->GetColModel();
	CColModel *dst = nil;
	if(src != nil){
		dst = new CColModel;
		EmptyColModel(src, *dst);
		e->m_pOverrideColModel = dst;
	}
	if(ms_numHidden < int32(MAX_HIDDEN_ENTITIES)){
		ms_aHidden[ms_numHidden] = e;
		ms_aHiddenCol[ms_numHidden] = dst;
		ms_numHidden++;
	}else if(dst != nil){
		// No bookkeeping slot left: do not leave an untracked override behind.
		e->m_pOverrideColModel = nil;
		delete dst;
	}
	e->m_nDestructFlags |= DESTRUCT_FLAG_HIDDEN;
	e->bIsVisible = false;

	// The stones are thrown hardest at ground zero and still get a readable
	// arc at the far edge; a flat 280 m/s everywhere made the distant ring
	// look like dust rather than flying rubble.
	ms_blastImpulse = float(NUKE_LAUNCH_MPS) * (1.0f - 0.45f * j.falloff);
	ms_blastCentre = j.blastPos;
	ms_farLod = true;
	int32 made = SpawnFarPieces(e, j);
	ms_farLod = false;
	ms_blastImpulse = 0.0f;
	ms_nukeFarDone++;
	ms_nukeFarPieces += made;
}

static void
RunNukeJob(CEntity *e, const SNukeJob &j)
{
	if(e->m_nDestructFlags & (DESTRUCT_FLAG_COLLAPSED | DESTRUCT_FLAG_HIDDEN))
		return;
	if(j.lightweight){
		HideWholeMapBuilding(e, j);
		return;
	}
	// The blast's per-building caps and impulse. Set BEFORE CarveEntity: that
	// call can itself cross the collapse threshold and call DoCollapse, and the
	// shockwave flags have to be live for that path too. The old take reported
	// fell=9/18 because half the buildings had already folded inside
	// CarveEntity, set collapsed/phase, and were then skipped by the explicit
	// call below -- they had fallen, but were never counted.
	ms_blastPieceCap = j.pieceCap;
	ms_blastShatter = j.shatter;
	// Same distance falloff as the lightweight path: the near ring is thrown
	// hardest, the outer ring keeps a readable arc instead of being dust.
	ms_blastImpulse = float(NUKE_LAUNCH_MPS) * (1.0f - 0.45f * j.falloff);
	ms_blastCentre = j.blastPos;
	ms_farLod = false;
	// The bounding sphere is not the wall. A 200 x 100 m block model has a bound
	// radius of 113 m, and the point on that sphere facing the bomb is empty air
	// most of the time -- the carve then finds nothing and the building two
	// hundred metres out stays pristine, which is exactly the report. Walk the
	// sphere in towards the centre until a sphere actually bites.
	// Debris budget falls off with distance: the chips of a wall two hundred
	// metres away are five pixels of confetti, and every one of them is a chunk
	// the pool has to simulate for the rest of the level.
	int32 carveBudget = clamp(int32(90.0f - 66.0f * j.falloff), 20, 90);
	bool didCarve = false;
	{
		CVector bc = e->GetBoundCentre();
		CVector toHit = j.hitPos - bc;
		for(int32 step = 0; step < 3 && !didCarve; step++){
			float f = step == 0 ? 1.0f : (step == 1 ? 0.6f : 0.3f);
			CVector at = bc + toHit * f;
			didCarve = CarveEntity(e, at, j.hitRadius, carveBudget);
		}
	}
	if(j.shatter){
		SDamaged *d = AllocEntry(e);
		if(d != nil){
			bool fell = false;
			if(d->collapsed || d->phase != 0){
				// CarveEntity already brought this one down (or started a
				// collapse). It fell -- the old code skipped it here and lost
				// the count, which is the "9 of 18" report in the docs.
				fell = true;
				ms_nukeFell++;
			}else{
				CVector bc = e->GetBoundCentre();
				fell = DoCollapse(e, d, bc.z + e->GetBoundRadius());
				if(fell)
					ms_nukeFell++;
			}
			// A merged block shell or a knee-high prop is deliberately left as
			// "holes only" by DoCollapse -- folding one would smear a whole
			// street of texture across the map. A nuclear wave still has to
			// take the building out, so fall back to the lightweight path:
			// hide it and cut ten large stones that fly out on the shockwave.
			// The SDamaged entry stays alive and keeps owning the carved
			// geometry and its override colmodel (FreeEntry frees them); the
			// hidden table records a nil colmodel so Shutdown never double
			// frees it.
			if(!fell){
				e->m_nDestructFlags |= DESTRUCT_FLAG_HIDDEN;
				e->bIsVisible = false;
				if(ms_numHidden < int32(MAX_HIDDEN_ENTITIES)){
					ms_aHidden[ms_numHidden] = e;
					ms_aHiddenCol[ms_numHidden] = nil;
					ms_numHidden++;
				}
				ms_blastImpulse = float(NUKE_LAUNCH_MPS) * (1.0f - 0.45f * j.falloff);
				ms_blastCentre = j.blastPos;
				ms_farLod = true;
				int32 made = SpawnFarPieces(e, j);
				ms_farLod = false;
				ms_nukeFell++;
				Log("nuke fallback ent=%p model=%d d=%.1f pieces=%d",
				    e, e->GetModelIndex(), j.blastDist, made);
			}
			Log("nuke job ent=%p model=%d d=%.1f r=%.1f carve=%d collapsed=%d",
			    e, e->GetModelIndex(), j.blastDist, j.hitRadius,
			    didCarve ? 1 : 0, fell ? 1 : 0);
		}
	}
	ms_blastPieceCap = 0;
	ms_blastShatter = false;
	ms_blastImpulse = 0.0f;
}

// Jobs are kept in due order, so this only ever looks at the front. A head
// index (not an array shift) keeps dequeue O(1) when the queue holds a whole
// map's worth of buildings.
static void
ProcessNukeJobs(int32 budgetMs, int32 maxJobs)
{
	if(ms_nukeJobHead >= ms_numNukeJobs)
		return;
	uint32 start = CTimer::GetTimeInMilliseconds();
	int32 done = 0;
	while(ms_nukeJobHead < ms_numNukeJobs){
		const SNukeJob &front = ms_aNukeJobs[ms_nukeJobHead];
		if(front.due > start)
			break;
		SNukeJob j = front;
		ms_nukeJobHead++;
		CEntity *e = ResolveNukeJob(j);
		if(e != nil)
			RunNukeJob(e, j);
		done++;
		if(done >= maxJobs)
			break;
		if(int32(CTimer::GetTimeInMilliseconds() - start) >= budgetMs)
			break;
	}
	uint32 now = CTimer::GetTimeInMilliseconds();
	if(ms_nukeJobHead >= ms_numNukeJobs){
		if(ms_nukeQueued > 0){
			Log("nuke done fell=%d/%d far=%d/%d far_pieces=%d spread=%ums",
			    ms_nukeFell, ms_nukeShatterJobs, ms_nukeFarDone, ms_nukeFarJobs,
			    ms_nukeFarPieces, now - ms_nukeStart);
			ms_nukeQueued = 0;
		}
		ms_numNukeJobs = 0;
		ms_nukeJobHead = 0;
	}else{
		ms_nukeLastLog = now;
		// `spent` is what this frame paid for the queue. That number is the whole
		// point of the exercise: it must stay in the low single digits, where the
		// old single-frame version sat at a couple of hundred.
		if(now - ms_nukeLogPrint > 400){
			ms_nukeLogPrint = now;
			Log("nuke queue left=%d fell=%d/%d far=%d/%d spent=%ums",
			    ms_numNukeJobs - ms_nukeJobHead, ms_nukeFell, ms_nukeShatterJobs,
			    ms_nukeFarDone, ms_nukeFarJobs,
			    CTimer::GetTimeInMilliseconds() - start);
		}
	}
}

void
CDestruction3D::OnExplosion(const CVector &pos, float radius, float power)
{
	// Consumed here and nowhere else. Reading it before the early-outs matters:
	// a disabled module must not leave a stale "RPG" behind for the next blast.
	int32 source = ms_blastSource;
	ms_blastSource = CDestruction3D::BLAST_SOURCE_OTHER;
	ms_activeBlastSource = source;
	// Reset before any early-out: a blast that returns early must not leave the
	// previous blast's nuclear flags live for the next collapse in the level.
	ms_blastPieceCap = 0;
	ms_blastShatter = false;
	ms_blastImpulse = 0.0f;
	ms_farLod = false;

	ReadEnabled();
	if(!ms_bEnabled)
		return;
	if(!ms_bInitialised)
		Init();

	float carveRadius = clamp(radius, 1.5f, 30.0f);
	int32 maxEntities = clamp(4 + int32(power / 60.0f), 4, 16);

	// ---- nuclear warhead -------------------------------------------------------
	//
	// Everything above is sized for a rocket: carve 30 m at most, pick sixteen
	// buildings, never collapse any of them. A bomb that goes off in a downtown
	// block under those rules leaves sixteen neat holes in sixteen buildings that
	// all keep standing, which is exactly what the first nuke take filmed -- the
	// fireball rolled over the block and nothing came down.
	//
	// So a blast of nuclear power gets rings instead. Inside NUKE_SHATTER every
	// building is brought down where it stands, in the same frame (ms_blastShatter
	// skips the fold staging, ms_blastPieceCap shares out the rubble); between
	// NUKE_SHATTER and NUKE_REACH it is only holed, which is what keeps the edge
	// of the blast reading as an edge rather than a circle of total destruction.
	// ---- drone strike ---------------------------------------------------------
	//
	// Drone.cpp hands a single strike TriggerExplosion(20 m, 300). Under the
	// rocket sizing above that is a 20 m carve sphere and nine buildings picked
	// (4 + 300 / 60), 80 pieces each: one drone hit dissolved every facade in a
	// whole block and read as "the model broke everywhere". A drone round is a
	// local shaped charge -- keep it to a compact hole in the wall it actually
	// touched, which is what it did before the radius grew.
	bool drone = (source == CDestruction3D::BLAST_SOURCE_DRONE);
	if(drone){
		carveRadius = Min(carveRadius, float(DRONE_CARVE_RADIUS_CM) * 0.01f);
		maxEntities = Min(maxEntities, int32(DRONE_CARVE_ENTITIES));
	}

	bool nuclear = power >= 400.0f;
	float reachRadius = carveRadius;
	float shatterRadius = 0.0f;
	if(nuclear){
		// The wave crosses the whole map, not a 252 m ring. Everything inside
		// NUKE_NEAR_M gets the full carve + collapse treatment (up to the
		// registry's capacity); everything past that is destroyed through the
		// lightweight path. Both are ordered by distance into one wavefront.
		reachRadius = float(NUKE_WHOLE_MAP_M);
		shatterRadius = float(NUKE_NEAR_M);
		maxEntities = int32(NUKE_MAX_CARVE);
	}
	// Static buffers: a whole-map sweep returns thousands of building entities,
	// far more than the 256-entry stack array the rocket path was sized for.
	struct SCandidate
	{
		CEntity *entity;
		float distance;
		bool hasAtomic;
	};
	static CEntity *ents[8192];
	static SCandidate candidates[8192];
	int16 found = 0;
	CWorld::FindObjectsInRange(pos, reachRadius + 80.0f, true, &found,
	                           int16(nuclear ? 8192 : 256),
	                           ents, true, false, false, false, false);
	int32 numCandidates = 0;

	for(int32 i = 0; i < found && numCandidates < 8192; i++){
		CEntity *e = ents[i];
		if(e == nil || !e->IsBuilding() || e->bIsBIGBuilding)
			continue;
		if(e->m_nDestructFlags & (DESTRUCT_FLAG_COLLAPSED | DESTRUCT_FLAG_HIDDEN))
			continue;
		// A whole-map wave has to reach buildings whose model has NOT been
		// streamed in. Insisting on an RpAtomic is exactly what kept the
		// "whole map" down to the ~100 m around the player: FindObjectsInRange
		// returned the entire level and this filter threw the rest away.
		// Lightweight jobs need no geometry (they fall back to untextured
		// stones), so only the near full-fidelity path insists on one.
		bool hasAtomic = (e->m_rwObject != nil &&
		                  RwObjectGetType(e->m_rwObject) == rpATOMIC);
		if(!hasAtomic && !nuclear)
			continue;
		// Island shells / whole-block LODs: thousands of square metres covered by
		// a handful of triangles. A local hole in them reads as a glitch.
		//
		// Radius alone cannot tell them apart from a skyscraper: a hundred-metre
		// tower has a fifty-metre bound radius too, and the old 70 m cut-off is
		// exactly why the west-island towers never took damage. Triangle density
		// is the real difference -- a shell spread over a district has a few
		// triangles per hundred square metres, a modelled tower has one per
		// square metre or two.
		float boundR = e->GetBoundRadius();
		// A carved entity is a real building by definition: the test below reads
		// the *current* triangle count, and carving removes triangles, so a tower
		// turned into a "shell" exactly once the player had put enough holes in
		// it -- damage made a building immune. Skip the test once it is carved.
		bool alreadyCarved = (e->m_nDestructFlags & DESTRUCT_FLAG_CUSTOM_GEO) != 0;
		if(boundR > 30.0f && !alreadyCarved && hasAtomic){
			RpAtomic *at = (RpAtomic*)e->m_rwObject;
			RpGeometry *geo = RpAtomicGetGeometry(at);
			int32 tris = CountGeometryTris(geo);
			// Density has to be measured against the *render* model's size.
			// `GetBoundRadius()` comes from the collision model, and a whole-block
			// box colmodel can be several times the size of the building that
			// draws it (doontoon22 reads 249 m for a shop row), which made real
			// west-island buildings look as sparse as an island shell and threw
			// them out of every blast.
			float modelR = boundR;
			if(geo != nil && geo->morphTargets != nil &&
			   geo->morphTargets->boundingSphere.radius > 1.0f){
				rw::Matrix *gltm = RwFrameGetLTM(RpAtomicGetFrame(at));
				float s = gltm != nil ? LocalScale(gltm) : 1.0f;
				if(s < 0.05f)
					s = 1.0f;
				modelR = geo->morphTargets->boundingSphere.radius * s;
			}
			// 260 m, not 160: doontoon22 (a whole downtown block of shops) draws
			// a 206 m sphere with 3938 triangles, i.e. 0.09 triangles per square
			// metre -- a modelled block, not a shell. The old 160 m cut threw it
			// out of every blast, which is one of the "this building cannot be
			// destroyed" reports. Island plates and road strips are still caught
			// by the density test and by the big-building flag.
			if(modelR > 260.0f || float(tris) < modelR * modelR * 0.08f){
				Log("skip ent=%p model=%d shell r=%.0f tris=%d geor=%.0f",
				    e, e->GetModelIndex(), boundR, tris, modelR);
				continue;
			}
			// Anything past here used to be thrown away by the old flat 70 m
			// radius cut-off; this line is how a take proves a tall model is now
			// being carved instead of silently ignored.
			if(boundR > 70.0f)
				Log("accept ent=%p model=%d tall r=%.0f tris=%d geor=%.0f",
				    e, e->GetModelIndex(), boundR, tris, modelR);
		}
		float distance = (e->GetBoundCentre() - pos).Magnitude() - e->GetBoundRadius();
		if(distance > reachRadius)
			continue;
		candidates[numCandidates].entity = e;
		candidates[numCandidates].distance = distance;
		candidates[numCandidates].hasAtomic = hasAtomic;
		numCandidates++;
	}

	// Nearest first: a blast should damage the wall it touches, not a random
	// selection of the surrounding block. Insertion sort was fine for 112
	// candidates; a whole-map sweep has thousands, so use a real sort.
	std::sort(candidates, candidates + numCandidates,
	          [](const SCandidate &a, const SCandidate &b){
	              return a.distance < b.distance;
	          });

	int32 carved = 0;
	// Pieces are now ~1 m across instead of whole wall panels, so one blast needs
	// a bigger piece budget to cover the same hole. A drone round is a small
	// shaped charge and keeps a small budget with it.
	int32 budgetPerEntity = drone ? int32(DRONE_CARVE_PIECES) : 80;

	// How many of the candidates are close enough to be brought down rather than
	// holed, and how many pieces the blast can afford in total. Both are zero for
	// anything that is not a nuke, which leaves the rocket path byte for byte as
	// it was.
	//
	// Nearest first, capped: candidates are already sorted by distance, and a
	// downtown block holds more buildings inside a 67 m ring than one frame can
	// reasonably take apart (the first nuke take found forty, most of them
	// single-shed models). Eighteen is a whole block and still about 80 ms of
	// geometry work for the frame the bomb goes off on.
	//
	// Only something tall enough to be a building can be *brought down*. The ring
	// is full of planters, lamp posts and 40 cm props, and the first take spent
	// thirteen of its eighteen slots on those -- each of which then answered
	// "-- holes only" in DoCollapse and wasted its share of the pieces. The test
	// is the same one DoCollapse applies, taken from the collision model because
	// that is what carries a height for scenery.
	static bool shatterMark[8192];
	memset(shatterMark, 0, sizeof(shatterMark));
	int32 shatterTotal = 0;
	if(nuclear){
		for(int32 i = 0; i < numCandidates; i++){
			if(candidates[i].distance > shatterRadius)
				continue;
			// A building whose render model was never streamed in has no
			// RpAtomic for CarveEntity/DoCollapse to cut. Marking it as a
			// full-fidelity shatter would only produce a silent no_atomic
			// failure; it belongs on the lightweight ten-stone path.
			if(!candidates[i].hasAtomic)
				continue;
			CEntity *e = candidates[i].entity;
			CColModel *col = CModelInfo::GetModelInfo(e->GetModelIndex())->GetColModel();
			if(col == nil)
				continue;
			float h = col->boundingBox.max.z - col->boundingBox.min.z;
			if(h < float(COLLAPSE_MIN_BUILDING_CM) * 0.01f){
				Log("nuke skip ent=%p model=%d prop h=%.1f d=%.1f",
				    e, e->GetModelIndex(), h, candidates[i].distance);
				continue;
			}
			shatterMark[i] = true;
			shatterTotal++;
			if(shatterTotal >= int32(NUKE_MAX_SHATTER))
				break;
		}
	}
	int32 queued = 0;
	int32 debrisBefore = GetDebrisCount();

	if(nuclear){
		uint32 nowMs = CTimer::GetTimeInMilliseconds();
		ClearNukeJobs();
		ms_nukeFell = 0;
		ms_nukeQueued = 0;
		ms_nukeStart = nowMs;
		ms_nukeRestoreAt = nowMs + uint32(NUKE_RESTORE_MS);
		ms_nukeLogPrint = nowMs;
		ms_nukeFarJobs = 0;
		ms_nukeFarDone = 0;
		ms_nukeFarPieces = 0;
		ms_nukeShatterJobs = shatterTotal;
		for(int32 i = 0; i < numCandidates && ms_numNukeJobs < int32(MAX_NUKE_JOBS); i++){
			CEntity *e = candidates[i].entity;
			CVector bc = e->GetBoundCentre();
			float br = Max(e->GetBoundRadius(), 1.0f);
			CVector away = pos - bc;
			float al = away.Magnitude();
			away = al > 0.01f ? away * (1.0f / al) : CVector(0.0f, 0.0f, 1.0f);

			SNukeJob job;
			memset(&job, 0, sizeof(job));
			job.centre = bc;
			job.blastPos = pos;
			job.boundR = br;
			// The wave hits the facade that faces the bomb, not the middle of the
			// building. A 28 m sphere at ground zero can never reach the centre
			// of a block far away, but it can blow the front wall in.
			job.hitPos = bc + away * br;
			float t = clamp(candidates[i].distance / Max(reachRadius, 1.0f), 0.0f, 1.0f);
			job.hitRadius = Max(carveRadius * (1.0f - 0.55f * t), 5.0f);
			job.modelIndex = e->GetModelIndex();
			job.shatter = shatterMark[i];
			job.lightweight = !job.shatter;
			job.blastDist = candidates[i].distance;
			job.falloff = t;
			if(job.shatter){
				// Piece-count LOD: 120 large chunks at ground zero, falling to
				// 10 at the far edge. Near buildings visibly break into far more
				// pieces; distant ones still cut into ten readable big blocks.
				job.pieceCap = clamp(int32(float(NUKE_NEAR_PIECES) -
				                           (float(NUKE_NEAR_PIECES) - float(NUKE_FAR_PIECES)) * t),
				                     int32(NUKE_FAR_PIECES), int32(NUKE_NEAR_PIECES));
			}else{
				job.pieceCap = int32(NUKE_FAR_PIECES);
				ms_nukeFarJobs++;
			}
			// The wavefront: ground zero on the frame the fireball is drawn,
			// then a constant-speed front outward. Spreading a fixed 7 s over
			// the whole map made everything inside the first kilometre arrive
			// within 900 ms of each other, which read as "the centre block
			// explodes all at once" instead of a shockwave rolling outward.
			// Jobs stay in due order because candidates are sorted by
			// distance, so ProcessNukeJobs never has to search.
			float frontM = Max(candidates[i].distance, 0.0f);
			uint32 lag = uint32(float(NUKE_WAVE_LEAD_MS) +
			                    frontM * 1000.0f / float(NUKE_WAVE_MPS));
			bool inlineNow = queued < int32(NUKE_INLINE_JOBS);
			job.due = inlineNow ? nowMs : nowMs + lag;
			QueueNukeJob(job);
			ms_nukeQueued++;
			queued++;
		}
		// A tight budget on purpose: this is still the blast frame, and the
		// fireball has to be drawn without a 200 ms hole in it.
		ProcessNukeJobs(40, int32(NUKE_INLINE_JOBS));
	}else{
		for(int32 i = 0; i < numCandidates && carved < maxEntities; i++){
			CEntity *ce = candidates[i].entity;
			// The carve is only possible where the sphere actually reaches the
			// building's bounding sphere.
			if(CarveEntity(ce, pos, carveRadius, budgetPerEntity))
				carved++;
		}
	}
	float avgR = 0.0f;
	int32 noTex = 0, live = 0;
	for(int32 i = 0; i < ms_numChunks; i++){
		if(!ms_aChunks[i].active)
			continue;
		avgR += ms_aChunks[i].radius;
		if(ms_aChunks[i].texSlot < 0)
			noTex++;
		live++;
	}
	if(live > 0)
		avgR /= float(live);

	ms_activeBlastSource = CDestruction3D::BLAST_SOURCE_OTHER;

	Log("blast pos=(%.1f %.1f %.1f) radius=%.1f carve=%.1f power=%.0f src=%d candidates=%d carved=%d queued=%d debris=%d avgR=%.2f untextured=%d",
	    pos.x, pos.y, pos.z, radius, carveRadius, power, source, numCandidates, carved,
	    queued, GetDebrisCount(), avgR, noTex);
	// The nuclear line is separate and only printed for a nuke, so the rocket
	// regression this file has been measured against for months keeps its exact
	// log line above.
	if(nuclear)
		Log("nuke pos=(%.1f %.1f %.1f) reach=%.0f shatter=%.0f candidates=%d queued=%d shatter_jobs=%d far_jobs=%d inline_fell=%d new_pieces=%d pool=%d/%d",
		    pos.x, pos.y, pos.z, reachRadius, shatterRadius, numCandidates, queued,
		    shatterTotal, ms_nukeFarJobs, ms_nukeFell, GetDebrisCount() - debrisBefore,
		    GetDebrisCount(), int32(MAX_CHUNKS));
}

// Merged rubble is not a ruin that stays: it is one large static geometry that
// exists only until the player next respawns. Dropping it is exactly what
// FreeEntry(restore = true) already does -- the atomic goes back to the model's
// own geometry, the override colmodel goes away and the geometry is destroyed --
// so nothing new is needed here beyond finding the entries.
void
CDestruction3D::OnPlayerRespawn(void)
{
	if(!ms_bInitialised)
		return;

	int32 dropped = 0;
	for(int32 i = 0; i < MAX_DAMAGED_ENTITIES; i++){
		SDamaged &d = ms_aDamaged[i];
		if(!d.used || !d.merged)
			continue;
		Log("respawn drop ent=%p model=%d",
		    d.entity, d.entity ? d.entity->GetModelIndex() : -1);
		FreeEntry(d, true);
		dropped++;
	}
	// Chunks still in the pool from a sink that never finished keep their tag;
	// they are short-lived scenery and are left to expire on their own.
	if(dropped > 0)
		Log("respawn: %d merged rubble models dropped", dropped);
}

// ---------------------------------------------------------------------------------
// debris simulation / rendering

static CVector
RotateAround(const CVector &v, const CVector &axis, float s, float c)
{
	return v * c + axis * (DotProduct(axis, v) * (1.0f - c)) + CrossProduct(axis, v) * s;
}

// Lowest world-space vertex of a chunk. Ground contact is decided by this and
// not by the bounding radius: a wall shard's centroid sits well above its
// bottom edge, so a radius-based floor leaves it hanging in the air.
static float
ChunkLowestZ(const SChunk &c)
{
	float lo = 1.0e30f;
	for(int32 t = 0; t < c.numTris; t++){
		const SChunkTri &tri = c.tris[t];
		for(int32 v = 0; v < 3; v++){
			float z = c.pos.z + c.ax.z * tri.p[v].x + c.ay.z * tri.p[v].y + c.az.z * tri.p[v].z;
			if(z < lo)
				lo = z;
		}
	}
	return lo;
}

static float
ChunkHighestZ(const SChunk &c)
{
	float hi = -1.0e30f;
	for(int32 t = 0; t < c.numTris; t++){
		const SChunkTri &tri = c.tris[t];
		for(int32 v = 0; v < 3; v++){
			float z = c.pos.z + c.ax.z * tri.p[v].x + c.ay.z * tri.p[v].y + c.az.z * tri.p[v].z;
			if(z > hi)
				hi = z;
		}
	}
	return hi;
}

// Highest top of the rubble already down, under a piece that is still falling.
//
// Rubble has no collision: a stone falls until its lowest vertex reaches the
// street, and only then asks what it landed on. Asked at that moment the answer
// is always "the road", because the piece has already gone through the heap --
// so a pile could never be more than one stone tall no matter how much stone was
// dropped on it, and a sink field that should have been twenty metres deep sat
// at four. The question has to be asked while the piece falls, against the line
// it stood at before this frame's step: only tops it has actually dropped past
// may hold it up.
// Settled chunks bucketed along world X.
//
// This used to be a straight walk over the whole pool, and that was fine while a
// blast left two hundred pieces behind. A nuclear warhead leaves three thousand,
// all landing on the same street in the same second: the query is called once per
// falling chunk per frame, so it became 3000 x 3000 distance tests in one frame,
// and the take read 8.8 fps exactly there. A bucket is 8 m wide -- a stone's own
// size -- and a query walks the two or three buckets its radius can reach.
//
// Only settled chunks are indexed, and a settled chunk never moves again -- but
// the slot it lives in does get reused. `AddChunk` memsets the slot and clears
// `settled`, so a recycled piece settles a second time against an index that
// still holds its old node. Prepending it again then makes the node point at
// itself (its own old head is the node being inserted), the chain closes into a
// ring, and the first query that walks it hangs the frame -- which is exactly
// what the shop take did: one busy frame at 12 s with the window dead.
//
// So every chunk remembers whether it is linked and which bucket it went into,
// and an insert unlinks the old node first. Removal uses the stored bucket, not
// the current x, because a reused slot may have moved to another street.
enum {
	PILE_BUCKET_M = 8,
	PILE_BUCKETS = 768,
	PILE_X0 = -2500,			// world x of bucket 0
};
static int32 ms_aPileHead[PILE_BUCKETS];	// index + 1, 0 = empty
static int32 ms_aPileNext[MAX_CHUNKS];		// index + 1, 0 = end of chain
static int16 ms_aPileBucket[MAX_CHUNKS];	// which bucket it was linked into
static uint8 ms_aPileLinked[MAX_CHUNKS];	// 1 while it is in that chain

static void
PileIndexClear(void)
{
	memset(ms_aPileHead, 0, sizeof(ms_aPileHead));
	memset(ms_aPileNext, 0, sizeof(ms_aPileNext));
	memset(ms_aPileBucket, 0, sizeof(ms_aPileBucket));
	memset(ms_aPileLinked, 0, sizeof(ms_aPileLinked));
}

// Take a chunk out of the chain it was put into. Nothing walks the chain to find
// it: the bucket it went into is remembered, so this is a short walk of one
// bucket and works even after the slot has been recycled somewhere else.
static void
PileIndexRemove(int32 i)
{
	if(!ms_aPileLinked[i])
		return;
	int32 b = ms_aPileBucket[i];
	int32 prev = 0;
	for(int32 e = ms_aPileHead[b]; e != 0; ){
		int32 nextE = ms_aPileNext[e - 1];
		if(e - 1 == i){
			if(prev == 0)
				ms_aPileHead[b] = nextE;
			else
				ms_aPileNext[prev - 1] = nextE;
			break;
		}
		prev = e;
		e = nextE;
	}
	ms_aPileNext[i] = 0;
	ms_aPileLinked[i] = 0;
}

static int32
PileBucketOf(float x)
{
	int32 b = int32((x - float(PILE_X0)) * (1.0f / float(PILE_BUCKET_M)));
	if(b < 0)
		b = 0;
	if(b >= int32(PILE_BUCKETS))
		b = int32(PILE_BUCKETS) - 1;
	return b;
}

static void
PileIndexInsert(int32 i)
{
	// Never insert a chunk that is still linked: the piece it points at is itself,
	// the chain closes into a ring and the next query spins in it forever. This is
	// not hypothetical -- a recycled pool slot does exactly that.
	PileIndexRemove(i);
	int32 b = PileBucketOf(ms_aChunks[i].pos.x);
	ms_aPileNext[i] = ms_aPileHead[b];
	ms_aPileHead[b] = i + 1;
	ms_aPileBucket[i] = int16(b);
	ms_aPileLinked[i] = 1;
}

static float
PileTopUnder(const SChunk &c, float below)
{
	float base = c.groundZ;
	float ceiling = c.heapCeil > c.groundZ ? c.heapCeil : c.groundZ;
	// Nothing can rest above the ceiling, so a piece still higher than that plus
	// its own reach has nothing to touch yet. This is the common case for a
	// collapse (pieces let go at wall height) and it keeps the scan off it.
	if(below > ceiling + c.radius)
		return base;
	// A stone rests on a face, not on a point: the patch that carries it is wider
	// than the piece's own radius, and the widest neighbour it can see is the
	// biggest radius in the pool -- taken as a bound so the bucket range covers
	// every candidate.
	float reach = c.radius + ms_maxChunkRadius * 0.75f;
	int32 b0 = PileBucketOf(c.pos.x - reach);
	int32 b1 = PileBucketOf(c.pos.x + reach);
	// Bounded as well as unlinkable: a ring in here would stop the whole game, and
	// a height that is a few centimetres off is not worth that risk.
	int32 guard = int32(MAX_CHUNKS);
	for(int32 b = b0; b <= b1; b++){
		for(int32 e = ms_aPileHead[b]; e != 0; e = ms_aPileNext[e - 1]){
			if(--guard < 0)
				return base;
			const SChunk &o = ms_aChunks[e - 1];
			if(&o == &c || !o.active || !o.settled)
				continue;
			float dx = o.pos.x - c.pos.x;
			float dy = o.pos.y - c.pos.y;
			float r = c.radius + o.radius * 0.75f;
			if(dx * dx + dy * dy > r * r)
				continue;
			if(o.topZ > base && o.topZ <= ceiling && o.topZ <= below + 0.5f)
				base = o.topZ;
		}
	}
	return base;
}

// Lays a settled chunk down on its flattest face.
//
// A panel cut out of a wall arrives upright and keeps that orientation: the
// spin it was given tumbles it, but nothing ever tells it that the building it
// belonged to is gone and there is no longer a wall to stand in. Left alone,
// every slab comes to rest on an edge, and two hundred slabs resting on their
// edges around the player is a field of spiky planks -- the exact opposite of
// the rubble heap the collapse is supposed to leave behind.
//
// The fix is to rotate the piece's thinnest axis onto world up just before it
// is frozen. A slab then lies on its face, which is both how rubble actually
// comes to rest and what makes the pile read as having volume: the height of
// the heap becomes the thickness of the slabs instead of their width.
// `base` is the surface the piece came to rest on, already resolved by
// PileTopUnder: the street, or the top of the rubble it dropped onto. This used
// to search for that itself, at the moment of settling, and the search could not
// find anything -- by then the piece had fallen past the whole heap.
static void
LayChunkFlat(SChunk &c, float base)
{
	// Extent along each of the chunk's own axes. The small one is the plate's
	// normal; for a wedge that is always the extruded direction.
	float ext[3] = { 0.0f, 0.0f, 0.0f };
	for(int32 t = 0; t < c.numTris; t++){
		const SChunkTri &tri = c.tris[t];
		for(int32 v = 0; v < 3; v++){
			float e;
			e = Abs(tri.p[v].x); if(e > ext[0]) ext[0] = e;
			e = Abs(tri.p[v].y); if(e > ext[1]) ext[1] = e;
			e = Abs(tri.p[v].z); if(e > ext[2]) ext[2] = e;
		}
	}
	int32 thin = 0;
	if(ext[1] < ext[thin]) thin = 1;
	if(ext[2] < ext[thin]) thin = 2;

	CVector a[3] = { c.ax, c.ay, c.az };

	// Keep the chunk's own heading: `side` is one of the two in-plane axes,
	// flattened into the ground plane. Cyclic order keeps the basis right
	// handed, which the back-face winding depends on.
	int32 s0 = (thin + 1) % 3;
	int32 s1 = (thin + 2) % 3;
	CVector side = a[s0];
	side.z = 0.0f;
	if(side.MagnitudeSqr() < 1.0e-4f){
		side = a[s1];
		side.z = 0.0f;
	}
	if(side.MagnitudeSqr() < 1.0e-4f)
		side = CVector(1.0f, 0.0f, 0.0f);
	side = side * (1.0f / side.Magnitude());

	// A heap is not tiled: a few degrees of tilt per piece keeps the surface
	// from looking like a freshly laid pavement.
	float lean = CGeneral::GetRandomNumberInRange(-0.16f, 0.16f);
	float yaw = CGeneral::GetRandomNumberInRange(-0.35f, 0.35f);
	{
		float cs = Cos(yaw), sn = Sin(yaw);
		side = CVector(side.x * cs - side.y * sn, side.x * sn + side.y * cs, 0.0f);
	}
	CVector up(0.0f, 0.0f, 1.0f);
	CVector other = CrossProduct(up, side);
	// Tilt around `side`, which keeps the flattened axis nearly vertical.
	{
		float cs = Cos(lean), sn = Sin(lean);
		CVector u2 = up * cs + other * sn;
		CVector o2 = up * -sn + other * cs;
		up = u2;
		other = o2;
	}

	a[thin] = up;
	a[s0] = side;
	a[s1] = other;
	c.ax = a[0];
	c.ay = a[1];
	c.az = a[2];

	// Land on the rubble that is already down, not on the road under it, and keep
	// the piece inside the height its pile is allowed: without the first every
	// slab of a building rests on the same ground plane and the "heap" is one
	// slab deep, with the volume of the building spread over the whole footprint
	// as a sheet of plywood on the pavement.
	float ceiling = c.heapCeil > c.groundZ ? c.heapCeil : c.groundZ;
	if(base > ceiling)
		base = ceiling;

	c.pos.z += base - ChunkLowestZ(c);
	c.topZ = base + (ChunkHighestZ(c) - ChunkLowestZ(c));
	c.vel = CVector(0.0f, 0.0f, 0.0f);
	c.spin = CVector(0.0f, 0.0f, 0.0f);
	c.settled = true;
	// Join the pile index. Done at the moment it settles and not in AddChunk,
	// because the index is only ever read for settled pieces.
	PileIndexInsert(int32(&c - ms_aChunks));
}

// Drives one entity's staged collapse.
//
// 1 -> it has given way, nothing has moved yet. The beat before the fall is
//      what sells "this thing just failed" instead of "it was deleted".
// 2 -> the section above the failure plane in free fall. Only its vertices
//      move, so a fifty-metre block of tower is one geometry update per frame.
// 3 -> it has landed: that is the moment it shatters, and the section below
//      becomes the next thing to give way.
// 4 -> the part below the plane comes apart slice by slice, top down, because
//      that is the direction the load arrives from.
//
// Timed off the wall clock rather than a frame counter, so a stutter never
// swallows a whole slice.
// Bakes every piece a sink produced back into the shell as one static geometry.
//
// A tower forty metres of rubble deep is a thousand chunks, and a thousand chunks
// is a thousand transforms and a pool slot each for the rest of the session. By
// the time the shell is empty the rubble is not moving any more, so it can go
// back to being what it started as -- triangles with a material list -- and be
// drawn as one atomic. The building being sunk is exactly the right host: its
// shell is empty, its colmodel is already gone, and the entity is already in the
// streaming registry. Nothing new has to be created or destroyed except the
// geometry, which is why this is cheap enough to do in one frame.
//
// The merged model is temporary scenery. CDestruction3D::OnPlayerRespawn drops it
// and restores the building.
static int32
MergeRubble(RpAtomic *atomic, SDamaged *d, const rw::Matrix *ltm)
{
	// Baking a whole sink into one model rebuilds a geometry of a few thousand
	// triangles and is the single most expensive thing a collapse does. Timed
	// so a stutter at the end of a take can be told from one at the start.
	uint32 tMerge = CTimer::GetCurrentTimeInCycles();

	if(d->sinkTag == 0 || ltm == nil)
		return 0;

	std::vector<STri> local;
	local.reserve(2048);
	int32 used = 0;
	// Footprint and height of the finished pile, so a take can prove what the
	// field actually covered instead of eyeballing a screenshot: x/y extent of the
	// stones and the highest point they reached.
	float xLo = 1.0e30f, xHi = -1.0e30f, yLo = 1.0e30f, yHi = -1.0e30f, zTop = -1.0e30f;
	// Whether the height ceiling held. A stone is allowed to rest with its
	// *bottom* on the ceiling, so its top may be a thickness above it; anything
	// higher than that means something is stacking on a stone that was already
	// at the top.
	int32 overCeil = 0;
	float topCeil = 0.0f, topGround = 0.0f, topBase = 0.0f;
	for(int32 i = 0; i < ms_numChunks; i++){
		const SChunk &c = ms_aChunks[i];
		if(!c.active || c.tag != d->sinkTag)
			continue;
		// A stone caught in the air is left out: baking it would freeze it where it
		// was. It stays a loose chunk and lands on its own.
		if(!c.settled)
			continue;
		float high = ChunkHighestZ(c);
		float low = ChunkLowestZ(c);
		// A stone is allowed to rest with its bottom on the ceiling; only one that
		// floats its whole body above it can support nothing.
		if(low > c.heapCeil + 0.05f)
			overCeil++;
		if(high > zTop){
			topCeil = c.heapCeil;
			topGround = c.groundZ;
			topBase = low;
		}
		for(int32 t = 0; t < c.numTris; t++){
			const SChunkTri &st = c.tris[t];
			STri w;
			for(int32 v = 0; v < 3; v++){
				CVector p = c.pos + c.ax * st.p[v].x + c.ay * st.p[v].y + c.az * st.p[v].z;
				if(p.x < xLo) xLo = p.x;
				if(p.x > xHi) xHi = p.x;
				if(p.y < yLo) yLo = p.y;
				if(p.y > yHi) yHi = p.y;
				if(p.z > zTop) zTop = p.z;
				w.p[v] = ToLocal(ltm, p);
				w.u[v] = st.u[v];
				w.v[v] = st.v[v];
				for(int32 k = 0; k < 4; k++)
					w.col[v][k] = st.col[v][k];
			}
			w.matId = st.matId;
			local.push_back(w);
		}
		used++;
	}

	if(used == 0){
		// Nothing left of this sink's rubble: the pool recycled it while the
		// shell was still coming down. Harmless (the ruin is gone either way),
		// but it has to be visible in the log -- a silent no-op here is what
		// made "the rubble disappeared" impossible to diagnose.
		Log("merge ent=%p tag=%d no chunks left", d->entity, d->sinkTag);
		return 0;
	}
	if(int32(local.size()) > int32(MAX_MERGE_TRIS)){
		// Too much to bake in one go. The chunks stay: a ruin of loose slabs is
		// worse than one model, but a 40 ms stall every frame is worse than both.
		Log("merge skip ent=%p tag=%d tris=%d (over %d)",
		    d->entity, d->sinkTag, int32(local.size()), int32(MAX_MERGE_TRIS));
		return 0;
	}

	RpGeometry *before = d->carved;
	ReplaceShell(atomic, d->carved, local, d);
	// ReplaceShell leaves the shell alone when BuildGeometry refuses the list.
	// Releasing the chunks then would delete the pile instead of baking it, so
	// the only proof that the merge happened is that the geometry changed.
	if(d->carved == nil || d->carved == before){
		Log("merge failed ent=%p tag=%d tris=%d verts=%d (geometry refused)",
		    d->entity, d->sinkTag, int32(local.size()), used * 12);
		return 0;
	}

	// Only now that the geometry owns the triangles are the chunks released. The
	// ones that were still in the air were not baked, so they are not released
	// either: they land on their own and stay loose stones.
	for(int32 i = 0; i < ms_numChunks; i++){
		SChunk &c = ms_aChunks[i];
		if(c.active && c.tag == d->sinkTag && c.settled){
			c.active = false;
			c.numTris = 0;
		}
	}
	d->merged = true;
	ms_lastMergeMs = CyclesToMs(CTimer::GetCurrentTimeInCycles() - tMerge);
	Log("merge ent=%p tag=%d chunks=%d tris=%d pile=%.0fx%.0f top=%.1f over=%d ceil=%.1f gnd=%.1f base=%.1f ms=%.1f",
	    d->entity, d->sinkTag, used, int32(local.size()),
	    xHi - xLo, yHi - yLo, zTop, overCeil, topCeil, topGround, topBase,
	    ms_lastMergeMs);
	return used;
}

static void
UpdateCollapse(SDamaged *d, float dt)
{
	if(d->phase == 0 || d->phase == 5)
		return;

	uint32 now = CTimer::GetTimeInMilliseconds();
	CEntity *e = d->entity;
	if(e == nil || d->carved == nil || e->m_rwObject == nil ||
	   RwObjectGetType(e->m_rwObject) != rpATOMIC){
		// The entity went away mid-collapse. The chunks already spawned live on
		// their own; only the mask has to be released.
		if(d->upperVert != nil){
			delete d->upperVert;
			d->upperVert = nil;
		}
		d->phase = 5;
		return;
	}
	RpAtomic *atomic = (RpAtomic*)e->m_rwObject;
	rw::Matrix *ltm = RwFrameGetLTM(RpAtomicGetFrame(atomic));
	if(ltm == nil){
		d->phase = 5;
		return;
	}

	switch(d->phase){
	case 1:
		if(now - d->phaseTime >= uint32(COLLAPSE_DELAY_MS)){
			d->phase = 2;
			d->phaseTime = now;
			d->dropV = 0.0f;
			Log("collapse ent=%p fall begin fail=%.1f drop=%.1f m",
			    e, d->failZ, d->failZ - d->baseZ);
		}
		break;

	case 2:
		{
			float room = (d->failZ - d->baseZ) - d->dropped;
			if(room < 0.0f)
				room = 0.0f;
			if(room > 0.0f && dt > 0.0f){
				d->dropV += 9.81f * (float(COLLAPSE_GRAVITY_PCT) * 0.01f) * dt;
				float dz = d->dropV * dt;
				if(dz > room)
					dz = room;
				d->dropped += dz;
				if(d->upperVert != nil)
					ShiftGeometryDown(d->carved, dz, d->axisZ, *d->upperVert);
			}
			// The section can stall if the frame budget was eaten: a timeout is
			// cheaper than a tower frozen in mid-air.
			bool landed = room <= 0.01f ||
			              now - d->collapseStart > uint32(COLLAPSE_FALL_TIMEOUT_MS);
			if(landed){
				d->phase = 3;
				d->phaseTime = now;
				Log("collapse ent=%p landed drop=%.1f v=%.1f ms=%u",
				    e, d->dropped, d->dropV, now - d->collapseStart);
			}
		}
		break;

	case 3:
		{
			// Read the shell again: the masked vertices have moved, so the fallen
			// section and the intact one below now share the same z range and
			// only the mask can still tell them apart.
			std::vector<STri> src, world;
			std::vector<int32> vert;
			ReadGeometryTris(d->carved, src, &vert);
			ToWorldSoupExact(src, ltm, world);

			std::vector<STri> fallen, rest;
			int32 stored = int32(vert.size());
			int32 maskSize = d->upperVert != nil ? int32(d->upperVert->size()) : 0;
			for(size_t i = 0; i < src.size(); i++){
				int32 vi = (int32(i) * 3 < stored) ? vert[i * 3] : -1;
				bool up = vi >= 0 && vi < maskSize && (*d->upperVert)[size_t(vi)] != 0;
				if(up)
					fallen.push_back(world[i]);
				else
					rest.push_back(src[i]);
			}

			if(!fallen.empty()){
				CVector c = e->GetBoundCentre();
				float r = clamp(e->GetBoundRadius(), 3.0f, 40.0f);
				SpawnDebrisPieces(fallen, fallen, c, r, d->carved,
				                  COLLAPSE_MAX_BLOCKS, true, d->footZ);
			}
			ReplaceShell(atomic, d->carved, rest, d);

			if(d->upperVert != nil){
				delete d->upperVert;
				d->upperVert = nil;
			}
			d->dropped = 0.0f;
			d->dropV = 0.0f;
			d->phase = 4;
			d->phaseTime = now;
			d->sliceZ = d->failZ;
			d->phaseSlices = 0;
			d->nextSliceTime = now;
			Log("collapse ent=%p shatter fallen=%d rest=%d",
			    e, int32(fallen.size()), int32(rest.size()));
		}
		break;

	case 4:
		if(now < d->nextSliceTime)
			break;
		{
			float total = d->failZ - d->baseZ;
			float segH = Max(total / float(Max(COLLAPSE_SLICES, 1)),
			                 float(COLLAPSE_SLICE_MIN_CM) * 0.01f);
			segH = Min(segH, float(COLLAPSE_SLICE_MAX_CM) * 0.01f);
			float zHi = d->sliceZ;
			float zLo = Max(zHi - segH, d->baseZ);

			std::vector<STri> src, world;
			ReadGeometryTris(d->carved, src);
			ToWorldSoupExact(src, ltm, world);

			std::vector<STri> band, rest;
			for(size_t i = 0; i < src.size(); i++){
				float cz = (world[i].p[0].z + world[i].p[1].z + world[i].p[2].z) *
				           (1.0f / 3.0f);
				if(cz >= zLo && cz <= zHi)
					band.push_back(world[i]);
				else
					rest.push_back(src[i]);
			}

			if(!band.empty()){
				CVector c = e->GetBoundCentre();
				float r = clamp(e->GetBoundRadius(), 3.0f, 40.0f);
				SpawnDebrisPieces(band, band, c, r, d->carved,
				                  COLLAPSE_SLICE_BUDGET, true, d->footZ);
			}
			ReplaceShell(atomic, d->carved, rest, d);

			d->sliceZ = zLo;
			d->phaseSlices++;
			d->nextSliceTime = now + uint32(COLLAPSE_SLICE_MS);

			bool done = zLo <= d->baseZ + 0.01f || rest.empty() ||
			            d->phaseSlices > COLLAPSE_SLICES * 3;
			if(done){
				d->phase = 5;
				Log("collapse ent=%p done slices=%d z=%.1f ms=%u",
				    e, d->phaseSlices, zLo, now - d->collapseStart);
			}
		}
		break;

	case 6:
		{
			// The whole shell goes down as one piece. 2 g / 3 of acceleration:
			// at a full g a hundred-metre tower is gone in four seconds and the
			// eye never catches it moving, and any slower reads as a lift.
			//
			// Stop moving once the shell has gone its own height plus a storey:
			// after the last triangle is eaten there is nothing left to move, and
			// an early version kept shifting it to six hundred metres below the
			// street while the field was still laying its top layers.
			if(dt > 0.0f && d->sunk < d->sinkHeight + 10.0f){
				d->sinkV += 9.81f * (float(SINK_GRAVITY_NUM) / float(SINK_GRAVITY_DEN)) * dt;
				float dz = d->sinkV * dt;
				d->sunk += dz;
				ShiftAllGeometryDown(d->carved, dz, d->axisZ);
			}

			if(now < d->nextBandTime)
				break;
			d->nextBandTime = now + uint32(SINK_BAND_MS);

			CVector centre = e->GetBoundCentre();
			float radius = clamp(e->GetBoundRadius(), 3.0f, 40.0f);

			std::vector<STri> src, world;
			ReadGeometryTris(d->carved, src);
			ToWorldSoupExact(src, ltm, world);
			float line = d->footZ + float(SINK_EAT_CM) * 0.01f;

			// Take the highest storey that is already under the street, and no
			// more than SINK_BITE_CM of it. Biting the whole submerged part at
			// once is wrong twice: a pier model starts twelve metres below the
			// street and would vanish in one frame, and a ten-metre bite is a
			// thousand triangles rebuilt every fifth of a second.
			float top = -1.0e30f;
			for(size_t i = 0; i < world.size(); i++){
				float cz = (world[i].p[0].z + world[i].p[1].z + world[i].p[2].z) * (1.0f / 3.0f);
				if(cz < line && cz > top)
					top = cz;
			}
			float cut = top - float(SINK_BITE_CM) * 0.01f;

			std::vector<STri> band, rest;
			for(size_t i = 0; i < world.size(); i++){
				float cz = (world[i].p[0].z + world[i].p[1].z + world[i].p[2].z) * (1.0f / 3.0f);
				if(cz < line && cz >= cut)
					band.push_back(world[i]);
				else
					rest.push_back(src[i]);
			}

			// The field is spawned by depth, not from the band: once a share of the
			// building has gone under, that share of the plan's stones belongs on
			// the street. Tying the count to the band tied it to how many triangles
			// the shell had left, and the pile only ever covered the walls -- which
			// is why the old one was a ring.
			//
			// The field also finishes early (0.8 of the drop) on purpose: the merge
			// that follows bakes the stones into one model, and it must not catch
			// any of them still in the air.
			if(d->fieldSpawned < d->fieldCount){
				float progress = clamp(d->sunk / Max(d->sinkHeight * 0.8f, 1.0f), 0.0f, 1.0f);
				if(rest.size() <= 1)
					progress = 1.0f;
				int32 want = int32(float(d->fieldCount) * progress) - d->fieldSpawned;
				want = Min(want, int32(SINK_BAND_BUDGET));
				// One layer at a time. The settle test only counts stones that have
				// already come to rest, so dropping the next layer while the last
				// one is still in the air makes it fall straight through to the
				// street -- which is what kept the pile at 16 m however much stone
				// was added.
				if(want > 0){
					int32 falling = 0;
					for(int32 i = 0; i < ms_numChunks; i++)
						if(ms_aChunks[i].active && ms_aChunks[i].tag == d->sinkTag &&
						   !ms_aChunks[i].settled)
							falling++;
					if(falling > 200)
						want = 0;
				}
				if(want > 0){
					ms_spawnTag = d->sinkTag;
					// The ceiling caps where a stone may come to rest, and a stone
					// rests on its bottom face with its own body above it -- up to
					// one stone edge once it is leaning on the heap. Stopping the
					// last layer one edge short of the plan is what makes the
					// surface of the pile land on the height the plan states.
					ms_spawnHeapCeil = d->fieldPileH - d->fieldBlock;
					// A five-metre boulder can take a lot more knocking about than
					// a wall panel before it stops reading as a solid.
					ms_spawnJitter = 0.10f;
					// One layer is one stone high; the draw varies the thickness,
					// the layer height uses the mean.
					float layerThick = d->fieldBlock * 0.70f;
					int32 got = SpawnSinkField(d->carved,
					                           CVector(d->fieldCx, d->fieldCy, d->footZ),
					                           d->fieldRx, d->fieldRy, d->fieldBlock,
					                           layerThick, d->fieldPileH, d->footZ,
					                           d->fieldSpawned, want, d->fieldCount);
					ms_spawnTag = 0;
					ms_spawnHeapCeil = 0.0f;
					ms_spawnJitter = 0.0f;
					d->sinkChunks += got;
					d->fieldSpawned += got;
				}
			}
			if(!band.empty())
				ReplaceShell(atomic, d->carved, rest, d);

			static uint32 lastDiag;
			if(now - lastDiag > 600){
				lastDiag = now;
				// Height of the heap so far: the highest stone top of this sink,
				// measured from the street it is piled on. This is the number the
				// plan is judged by -- one tenth of the building -- and reading it
				// live is the only way to tell "still growing" from "stalled".
				float heapTop = d->footZ;
				int32 down = 0;
				for(int32 i = 0; i < ms_numChunks; i++){
					const SChunk &ch = ms_aChunks[i];
					if(!ch.active || ch.tag != d->sinkTag || !ch.settled)
						continue;
					down++;
					if(ch.topZ > heapTop)
						heapTop = ch.topZ;
				}
				Log("sink tick ent=%p sunk=%.1f v=%.1f rest=%d band=%d chunks=%d down=%d pile=%.1f/%.1f",
				    e, d->sunk, d->sinkV, int32(rest.size()), int32(band.size()),
				    d->sinkChunks, down, heapTop - d->footZ, d->fieldPileH);
			}

			// The shell being gone is not the end of it: the field may still be
			// laying its top layers, and merging before they are down would freeze
			// stones in mid-air.
			//
			// "Gone" is `rest.size() <= 1`, not `empty()`: one degenerate triangle
			// -- a zero-area sliver left over from a carve -- never satisfies the
			// centroid test and sits in `rest` forever, which kept the sink alive
			// for minutes after the building was gone.
			bool shellGone = rest.size() <= 1;
			bool done = (shellGone || d->sunk > float(SINK_MAX_SUNK_M)) &&
			            d->fieldSpawned >= d->fieldCount;
			if(done){
				// `live` is the number of this sink's chunks that still exist in
				// the pool. If the pool evicted them instead of the oldest ruin,
				// this collapses to 1 and the pile is a single block -- which is
				// exactly what happened before the serial ordering.
				int32 live = 0;
				for(int32 i = 0; i < ms_numChunks; i++)
					if(ms_aChunks[i].active && ms_aChunks[i].tag == d->sinkTag)
						live++;
				d->phase = 7;
				d->phaseTime = now;
				Log("sink ent=%p done sunk=%.1f v=%.1f chunks=%d rest=%d live=%d ms=%u",
				    e, d->sunk, d->sinkV, d->sinkChunks, int32(rest.size()), live,
				    now - d->collapseStart);
			}
		}
		break;

	case 7:
		if(now - d->phaseTime >= uint32(SINK_TAIL_MS)){
			// The merge bakes stones into one static model, so a stone still in the
			// air must not be baked -- it would hang where it was caught. Wait for
			// the field to land, but give up after a few seconds: a dozen stones
			// that fell into the pit never report a settle, and the ruin has to
			// become one model while it is still on screen.
			int32 falling = 0;
			for(int32 i = 0; i < ms_numChunks; i++)
				if(ms_aChunks[i].active && ms_aChunks[i].tag == d->sinkTag &&
				   !ms_aChunks[i].settled)
					falling++;
			if(falling > 0)
				Log("merge ent=%p tag=%d settling=%d left loose", d->entity,
				    d->sinkTag, falling);
			MergeRubble(atomic, d, ltm);
			d->phase = 5;
			d->phaseTime = now;
		}
		break;
	}
}

void
CDestruction3D::Update(void)
{
	uint32 tUpdate = CTimer::GetCurrentTimeInCycles();
	uint32 now = CTimer::GetTimeInMilliseconds();
	float dt = CTimer::GetTimeStepInSeconds();
	if(dt > 0.1f)
		dt = 0.1f;

	// Frame-time watchdog. `CTimer::ms_fTimeStep` is derived from the real frame
	// delta, so this is wall-clock, not simulation time. A hiccup is logged with
	// what was on screen at the time, which is the only way to tell a blast frame
	// from a rubble frame from an unrelated stall. `upd`/`scan`/`draw` come from
	// the previous frame and say which half of the work produced it.
	{
		uint32 frameMs = CTimer::GetTimeStepInMilliseconds();
		static uint32 lastHiccup;
		if(frameMs > 45 && now - lastHiccup > 1000){
			lastHiccup = now;
			// Nothing has spawned yet this frame, so ms_spawnThisFrame still
			// describes the frame that stuttered -- provided it is the previous
			// one. `peak` is the largest burst in the whole window, which catches
			// a spawn storm whose own frame happened not to be the slow one.
			int32 sp = (CTimer::GetFrameCounter() - ms_spawnFrameNo <= 1)
			               ? ms_spawnThisFrame : 0;
			Log("hiccup %ums chunks=%d nuke_jobs=%d upd=%.1f scan=%.1f draw=%.1f merge=%.1f spawn=%d peak=%d fail=%d",
			    frameMs, GetDebrisCount(), ms_numNukeJobs, ms_lastUpdateMs,
			    ms_lastScanMs, ms_lastDrawMs, ms_lastMergeMs, sp, ms_spawnPeak,
			    ms_spawnFailed);
			ms_spawnPeak = 0;
			ms_spawnFailed = 0;
		}
	}

	// Ten seconds after the warhead the map is put back -- geometry, visibility,
	// collision, every stone. Runs before the wave simulation so the restored
	// frame is also the first clean one.
	if(ms_nukeRestoreAt != 0 && now >= ms_nukeRestoreAt)
		RestoreWholeMap("timer");

	// One second after a restore, read back a few of the entities it touched.
	// Geometry restored but still not drawn means the problem is renderer state
	// (visibility flag / shared model alpha), not the restore itself.
	if(ms_restoreProbeAt != 0 && now >= ms_restoreProbeAt){
		ms_restoreProbeAt = 0;
		for(int32 i = 0; i < ms_numRestoreProbe; i++){
			CEntity *e = ms_aRestoreProbe[i];
			if(e == nil)
				continue;
			RpGeometry *g = (e->m_rwObject != nil &&
			                 RwObjectGetType(e->m_rwObject) == rpATOMIC)
			                ? RpAtomicGetGeometry((RpAtomic*)e->m_rwObject) : nil;
			CBaseModelInfo *mi = CModelInfo::GetModelInfo(e->GetModelIndex());
			int32 alpha = (mi != nil && mi->GetModelType() == MITYPE_SIMPLE)
			              ? int32(((CSimpleModelInfo*)mi)->m_alpha) : -1;
			Log("restore probe ent=%p model=%d vis=%d flags=%d tris=%d alpha=%d",
			    e, e->GetModelIndex(), e->bIsVisible ? 1 : 0,
			    int32(e->m_nDestructFlags), g ? g->numTriangles : -1, alpha);
		}
		ms_numRestoreProbe = 0;
	}

	// The shockwave of a nuclear blast arrives over the next second, one building
	// per frame. It runs before everything else so the rubble and the cloud it
	// spawns are part of this frame's simulation, not the next one's.
	ProcessNukeJobs(int32(NUKE_JOB_BUDGET_MS), int32(NUKE_JOBS_PER_FRAME));

	// Staged collapses keep running after their chunks have settled, and the
	// falling section has no chunks at all, so the early-out below cannot be
	// taken before they have had their turn.
	for(int32 i = 0; i < MAX_DAMAGED_ENTITIES; i++){
		SDamaged &d = ms_aDamaged[i];
		if(!d.used || d.phase == 0 || d.phase == 5)
			continue;
		if(dt > 0.0f)
			UpdateCollapse(&d, dt);
	}

	if(ms_numChunks == 0 || dt <= 0.0f){
		ms_lastUpdateMs = CyclesToMs(CTimer::GetCurrentTimeInCycles() - tUpdate);
		return;
	}

	// Contact tests are budgeted per frame: see FAR_CONTACT_BUDGET. The
	// integration above is cheap and still runs for every stone.
	int32 contactChecks = 0;

	for(int32 i = 0; i < ms_numChunks; i++){
		SChunk &c = ms_aChunks[i];
		if(!c.active)
			continue;
		if(now >= c.dieTime){
			c.active = false;
			continue;
		}

		// Collapse pieces hold their place for a moment before they let go, so
		// the building folds from the bottom up instead of dropping as one slab.
		if(c.delayMs > 0){
			if(now - c.spawnTime < c.delayMs)
				continue;
			c.delayMs = 0;
		}

		if(c.settled)
			continue;

		if(c.farLod || c.ballistic){
			// Independent integration for whole-map rubble. A nuclear fragment
			// is ballistic: gravity only, no air drag (0.35/s would eat a
			// 280 m/s launch within a second), and its own ground collision.
			// No pile index and no flat-laying -- the full path is quadratic in
			// the pool size and a wave has tens of thousands of stones.
			c.vel.z -= 9.81f * dt;
			if(!c.ballistic)
				c.vel = c.vel * (1.0f - 0.35f * dt);
			c.pos += c.vel * dt;
			float farSpin = c.spin.Magnitude();
			if(farSpin > 1.0e-4f){
				float angle = farSpin * dt;
				CVector axis = c.spin * (1.0f / farSpin);
				float s = Sin(angle), co = Cos(angle);
				c.ax = RotateAround(c.ax, axis, s, co);
				c.ay = RotateAround(c.ay, axis, s, co);
				c.az = RotateAround(c.az, axis, s, co);
			}
			// Each ballistic stone refreshes its own floor on the way down,
			// once it is close to the ground and its staggered deadline is up.
			// The collision stays per-chunk without firing thousands of long
			// rays from 3 km up on a single frame.
			if(c.ballistic && c.vel.z < 0.0f &&
			   c.pos.z < c.groundZ + 300.0f && now >= c.nextGroundCheck){
				c.nextGroundCheck = now + 900 + (c.serial & 511);
				bool hit;
				float z = CWorld::FindGroundZFor3DCoord(c.pos.x, c.pos.y,
				                                        c.pos.z + 3.0f, &hit);
				if(hit && z > -1.0e5f)
					c.groundZ = z;
			}
			// Walk the vertices only when the stone can actually reach its own
			// floor. While it is still two radii above that floor the contact
			// test cannot fire, and a nuclear arc spends most of its life far
			// above the ground -- at 12k live stones this walk is a visible
			// slice of the frame.
			if(c.pos.z > c.groundZ + c.radius * 2.0f + 2.0f)
				continue;
			// ... and the walk itself is budgeted: at 20k live stones the
			// vertex contact pass is the 60 ms frame spike, and a stone held
			// back here is simply tested on the next frame.
			if(contactChecks >= int32(FAR_CONTACT_BUDGET))
				continue;
			contactChecks++;
			float low = ChunkLowestZ(c);
			if(low < c.groundZ){
				c.pos.z += c.groundZ - low;
				if(c.bounces < 2 && Abs(c.vel.z) > 2.2f){
					c.vel.z = -c.vel.z * 0.32f;
					c.vel.x *= 0.55f;
					c.vel.y *= 0.55f;
					c.spin = c.spin * 0.5f;
					c.bounces++;
				}else{
					c.settled = true;
					c.vel = CVector(0.0f, 0.0f, 0.0f);
					c.spin = CVector(0.0f, 0.0f, 0.0f);
				}
			}
			continue;
		}

		// Where the piece stood before this step. A support above this line has
		// not been reached yet; one below it has just been fallen past, and it is
		// the difference between a heap and a single layer of slabs.
		float wasLow = ChunkLowestZ(c);

		// Gravity plus a light air drag: without the drag the light shards sail
		// over the next street before they come down.
		c.vel.z -= 9.81f * dt;
		c.vel = c.vel * (1.0f - 0.55f * dt);
		c.pos += c.vel * dt;

		float spin = c.spin.Magnitude();
		if(spin > 1.0e-4f){
			float angle = spin * dt;
			CVector axis = c.spin * (1.0f / spin);
			float s = Sin(angle);
			float co = Cos(angle);
			c.ax = RotateAround(c.ax, axis, s, co);
			c.ay = RotateAround(c.ay, axis, s, co);
			c.az = RotateAround(c.az, axis, s, co);
		}

		if(now >= c.nextGroundCheck){
			c.nextGroundCheck = now + GROUND_CHECK_MS;
			bool hit;
			float z = CWorld::FindGroundZFor3DCoord(c.pos.x, c.pos.y, c.pos.z + 2.0f, &hit);
			// A chunk lying half inside a wall gets a query that comes back empty
			// or with the roof of the car park below; taking it at face value
			// drops the rubble through the street. Only small corrections are
			// accepted, which still follows a kerb or a slope.
			if(hit && z <= c.groundZ + 1.0f && z >= c.groundZ - 4.0f && z >= c.floorZ)
				c.groundZ = z;
		}

		float lowest = ChunkLowestZ(c);
		// The pile is the floor before the street is: a stone that dropped past
		// the top of the rubble rests on it.
		float floorZ = PileTopUnder(c, wasLow);
		if(lowest < floorZ){
			c.pos.z += floorZ - lowest;
			if(c.bounces < 2 && Abs(c.vel.z) > 2.2f){
				c.vel.z = -c.vel.z * 0.32f;
				c.vel.x *= 0.55f;
				c.vel.y *= 0.55f;
				c.spin = c.spin * 0.5f;
				c.bounces++;
			}else{
				// Rest flat on the surface it landed on rather than freezing
				// wherever the integrator happened to be.
				LayChunkFlat(c, floorZ);
			}
		}
	}

	ms_lastUpdateMs = CyclesToMs(CTimer::GetCurrentTimeInCycles() - tUpdate);
}

static uint8
ChunkAlpha(const SChunk &c, uint32 now)
{
	if(c.permanent)
		return 255;
	if(c.dieTime <= now)
		return 0;
	uint32 left = c.dieTime - now;
	float fade = left >= DEBRIS_FADE_MS ? 1.0f : float(left) / float(DEBRIS_FADE_MS);
	return uint8(clamp(int32(fade * 255.0f), 0, 255));
}

static void
FlushScratch(void)
{
	if(ms_nScratch == 0)
		return;
	static bool indicesReady;
	if(!indicesReady){
		for(int32 i = 0; i < SCRATCH_VERTS; i++)
			ms_aScratchIndices[i] = (RwImVertexIndex)i;
		indicesReady = true;
	}
	// All three attribute flags: the other textured Im3D users in the engine
	// (Fluff, Glass) pass XYZ|RGBA|UV, and with UV alone the pipeline drops the
	// per-vertex colour, which left the batches drawing nothing visible.
	if(RwIm3DTransform(ms_aScratch, ms_nScratch, nil,
	                   rwIM3D_VERTEXXYZ | rwIM3D_VERTEXRGBA | rwIM3D_VERTEXUV)){
		RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, ms_aScratchIndices, ms_nScratch);
		RwIm3DEnd();
	}
	ms_nScratch = 0;
}

static void
DrawChunk(const SChunk &c, uint8 alpha, const CVector &drawPos, float scale)
{
	for(int32 t = 0; t < c.numTris; t++){
		if(ms_nScratch + 3 > SCRATCH_VERTS)
			FlushScratch();
		const SChunkTri &tri = c.tris[t];
		for(int32 v = 0; v < 3; v++){
			CVector p = drawPos +
			            (c.ax * tri.p[v].x + c.ay * tri.p[v].y + c.az * tri.p[v].z) * scale;
			RwIm3DVertexSetPos(&ms_aScratch[ms_nScratch], p.x, p.y, p.z);
			RwIm3DVertexSetU(&ms_aScratch[ms_nScratch], tri.u[v]);
			RwIm3DVertexSetV(&ms_aScratch[ms_nScratch], tri.v[v]);
			RwIm3DVertexSetRGBA(&ms_aScratch[ms_nScratch], tri.col[v][0], tri.col[v][1],
			                    tri.col[v][2], alpha);
			ms_nScratch++;
		}
	}
}

static void
DrawChunkPass(bool blended, uint32 now, bool farPass)
{
	// Fresh rubble is opaque. Blending is only ever needed for the last second of
	// a chunk's life, and leaving it on for the whole pass let the texture's own
	// alpha punch holes in the debris, which reads as see-through black sheets.
	if(blended){
		RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
		RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
		RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
	}else
		RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);

	for(int32 s = 0; s < ms_numChunkTex; s++){
		ms_nScratch = 0;
		RwRenderStateSet(rwRENDERSTATETEXTURERASTER, (void*)RwTextureGetRaster(ms_aChunkTex[s]));
		for(int32 k = 0; k < ms_nDrawList; k++){
			int32 i = ms_aDrawList[k];
			SChunk &c = ms_aChunks[i];
			if(c.texSlot != s || (ms_aChunkFar[i] != 0) != farPass)
				continue;
			uint8 a = ChunkAlpha(c, now);
			if((a < 255) != blended)
				continue;
			DrawChunk(c, a, ms_aChunkDrawPos[i], ms_aChunkScale[i]);
		}
		FlushScratch();
	}

	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nil);
	ms_nScratch = 0;
	for(int32 k = 0; k < ms_nDrawList; k++){
		int32 i = ms_aDrawList[k];
		SChunk &c = ms_aChunks[i];
		if(c.texSlot >= 0 || (ms_aChunkFar[i] != 0) != farPass)
			continue;
		uint8 a = ChunkAlpha(c, now);
		if((a < 255) != blended)
			continue;
		DrawChunk(c, a, ms_aChunkDrawPos[i], ms_aChunkScale[i]);
	}
	FlushScratch();
}

void
CDestruction3D::Render(void)
{
	uint32 now = CTimer::GetTimeInMilliseconds();
	uint32 tScan = CTimer::GetCurrentTimeInCycles();

	if(ms_numChunks == 0){
		ms_lastScanMs = 0.0f;
		ms_lastDrawMs = 0.0f;
		return;
	}

	// Distance test, not CCamera::IsSphereVisible: the frustum normals are not
	// valid at the point RenderEffects runs, and asking there culled every chunk
	// in the level -- the rubble was simulated correctly and never drawn.
	//
	// The old 150 m cut was the reason no cut piece was visible from a distance.
	// Now rubble is drawn out to 8000 m with three compensations, the same ones
	// the far-particle fix uses: pull the draw depth inside the far clip (a
	// triangle sitting exactly on the far plane is clipped away), hold a minimum
	// on-screen size (a 5 m slab at 8 km is 0.5 px), and turn fog off for the far
	// pass (a 7500 m fog start would erase it completely).
	CVector camPos = TheCamera.GetPosition();
	CVector fwd = TheCamera.GetForward();
	float farClip = CDraw::GetFarClipZ();
	if(farClip < 100.0f)
		farClip = 8000.0f;
	float maxDraw = Min(float(FAR_CHUNK_VISIBLE_M),
	                    farClip * float(FAR_CLIP_PULL_PCT) * 0.01f);
	if(maxDraw < 100.0f)
		maxDraw = 100.0f;

	// Pixels per world metre at 1000 m, sampled once. Perspective makes this
	// scale as 1/distance, which is accurate enough for a minimum-size clamp
	// and avoids a per-chunk projection call on a 20000-entry pool.
	float ppm1000 = 1.0f;
	{
		RwV3d scr;
		float sw = 0.0f, sh = 0.0f;
		CVector probe = camPos + fwd * 1000.0f;
		if(CSprite::CalcScreenCoors(probe, &scr, &sw, &sh, false) && sh > 1.0e-4f)
			ppm1000 = sh;
	}

	bool anyNear = false, anyFar = false;
	int32 nNear = 0, nFar = 0, nScaled = 0;
	float maxScaleSeen = 1.0f;
	for(int32 i = 0; i < ms_numChunks; i++){
		SChunk &c = ms_aChunks[i];
		ms_aChunkVisible[i] = 0;
		ms_aChunkFar[i] = 0;
		ms_aChunkScale[i] = 1.0f;
		ms_aChunkDrawPos[i] = c.pos;
		if(!c.active)
			continue;
		CVector to = c.pos - camPos;
		float dist2 = to.MagnitudeSqr();
		if(dist2 > float(FAR_CHUNK_VISIBLE_M) * float(FAR_CHUNK_VISIBLE_M))
			continue;
		float dist = Sqrt(dist2);
		// Cheap behind-camera / off-axis rejection. The rasteriser still culls
		// exactly; this only keeps a whole-map wave from transforming thousands
		// of offscreen stones into Im3D vertices.
		if(dist > 1.0f && DotProduct(to * (1.0f / dist), fwd) < 0.30f)
			continue;

		float effDist = Min(dist, maxDraw);
		float pull = dist / Max(effDist, 1.0f);
		CVector drawPos = dist > 0.001f ? camPos + to * (effDist / dist) : c.pos;
		float ppm = ppm1000 * 1000.0f / Max(dist, 1.0f);
		float origPx = c.radius * 2.0f * ppm;
		float targetPx = Max(origPx, float(FAR_FX_MIN_PIXELS));
		float scale = clamp(targetPx / Max(origPx * pull, 1.0e-3f),
		                    1.0f / float(FAR_FX_MAX_SCALE), float(FAR_FX_MAX_SCALE));
		bool far = dist >= float(FAR_FX_START_M);
		if(!far)
			scale = 1.0f;		// near rubble keeps its real world size
		ms_aChunkVisible[i] = 1;
		ms_aChunkFar[i] = far ? 1 : 0;
		ms_aChunkDrawPos[i] = drawPos;
		ms_aChunkScale[i] = scale;
		if(far){
			anyFar = true;
			nFar++;
			if(scale > 2.0f)
				nScaled++;
		}else{
			anyNear = true;
			nNear++;
		}
		if(scale > maxScaleSeen)
			maxScaleSeen = scale;
	}
	// A whole-map wave leaves ~12k far stones alive. Four draw passes over all
	// of them is ~430k Im3D vertices per frame, which is what dropped the nuke
	// take to 12 fps. Keep a bounded, deterministic subset: every stride-th
	// visible far chunk survives, so a building's ten blocks still leave a
	// readable cluster from 8 km away. Near rubble is never decimated.
	int32 farStride = 1;
	if(nFar > int32(FAR_CHUNK_DRAW_CAP)){
		farStride = (nFar + int32(FAR_CHUNK_DRAW_CAP) - 1) /
		            int32(FAR_CHUNK_DRAW_CAP);
		int32 seen = 0;
		for(int32 i = 0; i < ms_numChunks; i++){
			if(!ms_aChunkVisible[i] || !ms_aChunkFar[i])
				continue;
			if((seen++ % farStride) != 0){
				ms_aChunkVisible[i] = 0;
				nFar--;
			}
		}
	}
	ms_nDrawList = 0;
	for(int32 i = 0; i < ms_numChunks; i++)
		if(ms_aChunkVisible[i])
			ms_aDrawList[ms_nDrawList++] = i;
	// Opt-in proof that far rubble is actually being submitted, not just
	// simulated: REVC_DESTRUCT_FARPROBE=1 prints the pass split every 2 s.
	static int32 farProbe = -1;
	if(farProbe < 0)
		farProbe = getenv("REVC_DESTRUCT_FARPROBE") != nil ? 1 : 0;
	if(farProbe){
		static uint32 lastProbe;
		if(now - lastProbe > 2000){
			lastProbe = now;
			Log("farprobe near=%d far=%d scaled=%d maxScale=%.1f farClip=%.0f maxDraw=%.0f pool=%d drawn=%d stride=%d",
			    nNear, nFar, nScaled, maxScaleSeen, farClip, maxDraw, ms_numChunks,
			    ms_nDrawList, farStride);
		}
	}
	ms_lastScanMs = CyclesToMs(CTimer::GetCurrentTimeInCycles() - tScan);
	if(!anyNear && !anyFar){
		ms_lastDrawMs = 0.0f;
		return;
	}

	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);

	// Near pass: keep the world's fog, so street-level rubble still sits in the
	// scene. Far pass: fog off, otherwise the fog plane eats every distant piece.
	if(anyNear){
		RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)TRUE);
		DrawChunkPass(false, now, false);
		DrawChunkPass(true, now, false);
	}
	if(anyFar){
		RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
		DrawChunkPass(false, now, true);
		DrawChunkPass(true, now, true);
	}

	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLBACK);

	ms_lastDrawMs = CyclesToMs(CTimer::GetCurrentTimeInCycles() - tScan) - ms_lastScanMs;
	if(ms_lastDrawMs < 0.0f)
		ms_lastDrawMs = 0.0f;
}

// ---------------------------------------------------------------------------------
// debug / automated test

void
CDestruction3D::DebugSpawnFarProbe(void)
{
	Init();
	CVector cam = TheCamera.GetPosition();
	CVector fwd = TheCamera.GetForward();
	CVector flat(fwd.x, fwd.y, 0.0f);
	if(flat.MagnitudeSqr() < 0.001f)
		flat = CVector(1.0f, 0.0f, 0.0f);
	flat.Normalise();
	CVector side = CrossProduct(CVector(0.0f, 0.0f, 1.0f), flat);
	static const float dists[3] = { 2000.0f, 5000.0f, 8000.0f };
	ms_farLod = true;
	// A marker, not a launch: the probe stones have to stay near where the
	// take put them (they exist to prove the 8000 m far pass draws something),
	// but anything above zero still routes them through the ballistic branch,
	// so they render exactly like the untextured black blocks a real wave
	// throws. At 1 m/s they drop where they were spawned.
	ms_blastImpulse = 1.0f;
	ms_blastCentre = cam;
	int32 made = 0;
	for(int32 s = 0; s < 3; s++){
		CVector base = cam + flat * dists[s];
		for(int32 k = 0; k < 10; k++){
			CVector c = base + side * (float(k - 5) * 14.0f) +
			            CVector(0.0f, 0.0f, 35.0f + float(s) * 6.0f + float(k % 3) * 7.0f);
			std::vector<STri> box;
			std::vector<int32> members;
			MakeStone(c, 6.0f, 6.0f, 3.0f, 0.25f, 0, box);
			for(size_t t = 0; t < box.size(); t++)
				members.push_back(int32(t));
			if(AddChunk(box, members, cam, dists[s], -1, false, 1.0f, 0.5f))
				made++;
		}
	}
	ms_farLod = false;
	ms_blastImpulse = 0.0f;
	Log("farprobe spawn made=%d dists=2000/5000/8000 pool=%d", made, GetDebrisCount());
}

void
CDestruction3D::DebugBlastAhead(void)
{
	CPlayerPed *ped = FindPlayerPed();
	if(ped == nil)
		return;
	CVector pos = ped->GetPosition();
	CVector fwd = ped->GetForward();
	pos = pos + fwd * 12.0f;
	bool hit;
	float z = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, pos.z + 3.0f, &hit);
	if(hit)
		pos.z = z + 1.0f;
	Init();
	OnExplosion(pos, ms_fDebugRadius, 60.0f);
	Log("debug blast pos=(%.1f %.1f %.1f) r=%.1f", pos.x, pos.y, pos.z, ms_fDebugRadius);
}

void
CDestruction3D::DebugClear(void)
{
	for(int32 i = 0; i < MAX_DAMAGED_ENTITIES; i++)
		if(ms_aDamaged[i].used)
			FreeEntry(ms_aDamaged[i], true);
	ms_numDamaged = 0;
	ClearDebris();
	Log("debug clear");
}

void
CDestruction3D::DebugToggle(void)
{
	ms_bEnabled = !ms_bEnabled;
	Log("debug enabled=%d", ms_bEnabled ? 1 : 0);
}

void
CDestruction3D::DebugStatus(void)
{
	Log("status enabled=%d damaged=%d debris=%d", ms_bEnabled ? 1 : 0, ms_numDamaged, GetDebrisCount());
}

// Walks up to the nearest decent-sized building and blows a hole in it. Meant for
// the -watertest schedule (REVC_DESTRUCTTEST=1), so the hole can be inspected in
// the screenshots without playing the game by hand.
static CEntity *ms_pTestTarget;
static uint32 ms_nTestStart;
static int32 ms_nTestStage;
static bool ms_bTestArmed;
static CVector ms_vecTestBlast;
static CVector ms_vecTestNormal;
static CVector ms_vecTestStand;
static bool ms_bTestStandValid;
static float ms_fRayBefore;
static CVector ms_vecRayFrom;
static CVector ms_vecRayDir;

void
CDestruction3D::AutoTestProcess(void)
{
	if(getenv("REVC_DESTRUCTTEST") == nil)
		return;
	if(gGameState != GS_PLAYING_GAME)
		return;
	CPlayerPed *ped = FindPlayerPed();
	if(ped == nil)
		return;

	uint32 now = CTimer::GetTimeInMilliseconds();
	if(!ms_bTestArmed){
		ms_bTestArmed = true;
		ms_nTestStart = now;
		ms_bTestStandValid = false;
		// Six stars worth of cops will kill the player and dump him at the
		// hospital halfway through the run, which moves the camera off the hole
		// and makes the whole screenshot useless. The save the harness loads
		// starts at six stars, so park the police for the duration.
		if(ped->m_pWanted != nil){
			ped->m_pWanted->m_bIgnoredByCops = 1;
			ped->m_pWanted->m_bIgnoredByEveryone = 1;
			if(ped->m_pWanted->m_nWantedLevel != 0)
				ped->SetWantedLevel(0);
		}
		Log("autotest arm");
		return;
	}
	// Keep him alive; a stray explosion should not end the take.
	if(ped->m_fHealth < 100.0f)
		ped->m_fHealth = 100.0f;
	uint32 elapsed = now - ms_nTestStart;
	// REVC_DESTRUCT_PLAYERLAUNCH=1: let the nuke throw the player to 3000 m.
	// The stand pin exists to hold the camera on the hole; with a live launch
	// it would drag the climb straight back down every frame, so it is skipped
	// and the height is logged instead. Default off keeps the old framing.
	static int32 playerLaunch = -1;
	if(playerLaunch < 0)
		playerLaunch = getenv("REVC_DESTRUCT_PLAYERLAUNCH") != nil ? 1 : 0;

	// REVC_DESTRUCT_RESPAWN_TEST=1: fire the respawn cleanup late in the take, after
	// the last screenshot. The point is not the picture, it is proving that
	// dropping a merged model on a live entity does not fault: it is the one path
	// that restores geometry nobody has looked at since the sink replaced it.
	// It has to sit above the stage machine: stage 3 returns early once the target
	// has collapsed, and everything below that return never runs again.
	{
		static int32 respawnTest = -1;
		static bool done;
		if(respawnTest < 0)
			respawnTest = getenv("REVC_DESTRUCT_RESPAWN_TEST") != nil ? 1 : 0;
		if(respawnTest && !done && elapsed > 29500){
			done = true;
			int32 before = GetDebrisCount();
			OnPlayerRespawn();
			Log("autotest respawn cleanup debris %d -> %d damaged=%d",
			    before, GetDebrisCount(), GetDamagedCount());
		}
	}

	if(ms_nTestStage == 0 && elapsed > 2500){
		CEntity *ents[256];
		int16 found = 0;
		// The probe is a one-shot dump, so it waits for streaming: teleporting
		// into a district and asking for the building list 2.5 s later returns
		// only the handful of sectors that have arrived.
		static int32 probeMode = -1;
		if(probeMode < 0)
			probeMode = getenv("REVC_DESTRUCT_PROBE") != nil ? 1 : 0;
		// The tower picker needs the downtown sectors streamed in, and the save the
		// harness loads is nowhere near them: at 2.5 s the scan comes back with a
		// handful of shops, nothing over 25 m, and the take ends with "no visible
		// target" and no data at all. Same 6 s of grace the probe gets.
		static int32 towerWait = -1;
		if(towerWait < 0)
			towerWait = getenv("REVC_DESTRUCT_TOWER") != nil ? 1 : 0;
		if(towerWait && elapsed < 6000)
			return;
		if(probeMode && elapsed < 9000)
			return;
		// The player is left exactly where the save put him: the previous version
		// teleported him to a vantage point and happily parked him on a rooftop
		// while the target building sat eight metres below the pavement, so the
		// blast happened out of frame. Instead we only accept a target the player
		// can actually see right now, and we aim the camera at the hole.
		CVector centre = ped->GetPosition();
		// The harness leaves fly mode on, so the ped often sits a hundred metres
		// above the street: every building is then "too far" from the eye and the
		// take ends up with nothing to shoot at. Search from the ground under him
		// instead; the walk-up below puts him back on the pavement anyway.
		{
			bool gh = false;
			float gz = CWorld::FindGroundZFor3DCoord(centre.x, centre.y, centre.z + 2.0f, &gh);
			if(gh && centre.z - gz > 6.0f)
				centre.z = gz;
		}
		CVector eye = centre + CVector(0.0f, 0.0f, 1.4f);
		CWorld::FindObjectsInRange(centre, 140.0f, true, &found, ARRAY_SIZE(ents),
		                           ents, true, false, false, false, false);

		// REVC_DESTRUCT_PROBE=1: dump every building in range with the numbers
		// the blast filter decides on, then stop. This is the only way to answer
		// "this building cannot be destroyed" with data instead of a guess: model
		// name, bound radius, render radius, triangle count and height, plus the
		// verdict the filter would reach.
		if(probeMode){
			// The probe is a diagnostic, so it looks wider than the take does:
			// a block model can be a hundred metres across and still be the
			// thing the player is shooting at.
			found = 0;
			CWorld::FindObjectsInRange(centre, 300.0f, true, &found, ARRAY_SIZE(ents),
			                           ents, true, false, false, false, false);
			for(int32 i = 0; i < found; i++){
				CEntity *e = ents[i];
				if(e == nil || !e->IsBuilding())
					continue;
				if(e->m_rwObject == nil || RwObjectGetType(e->m_rwObject) != rpATOMIC)
					continue;
				RpAtomic *at = (RpAtomic*)e->m_rwObject;
				RpGeometry *g = RpAtomicGetGeometry(at);
				int32 tris = CountGeometryTris(g);
				float boundR = e->GetBoundRadius();
				float geor = boundR;
				if(g != nil && g->morphTargets != nil && g->morphTargets->boundingSphere.radius > 1.0f){
					rw::Matrix *gltm = RwFrameGetLTM(RpAtomicGetFrame(at));
					float s = gltm != nil ? LocalScale(gltm) : 1.0f;
					if(s < 0.05f)
						s = 1.0f;
					geor = g->morphTargets->boundingSphere.radius * s;
				}
				CColModel *col = CModelInfo::GetModelInfo(e->GetModelIndex())->GetColModel();
				float h = col != nil ? col->boundingBox.max.z - col->boundingBox.min.z : 0.0f;
				bool carved = (e->m_nDestructFlags & DESTRUCT_FLAG_CUSTOM_GEO) != 0;
				bool shell = !carved && boundR > 30.0f &&
				             (geor > 260.0f || float(tris) < geor * geor * 0.08f);
				// World footprint. The sphere radius above cannot answer "building
				// or merged block?" -- a 230 m tower has a 126 m sphere because of
				// its height, a 250 m shop row has one because of its width -- and
				// that is the number COLLAPSE_MAX_FOOTPRINT_M turns on.
				float w = 0.0f, dp = 0.0f;
				{
					std::vector<STri> soup, wsoup;
					ReadGeometryTris(g, soup);
					rw::Matrix *wltm = RwFrameGetLTM(RpAtomicGetFrame(at));
					if(wltm != nil && !soup.empty()){
						ToWorldSoupExact(soup, wltm, wsoup);
						float ax = 1.0e30f, bx = -1.0e30f, ay = 1.0e30f, by = -1.0e30f;
						for(size_t k = 0; k < wsoup.size(); k++)
							for(int32 v = 0; v < 3; v++){
								const CVector &p = wsoup[k].p[v];
								if(p.x < ax) ax = p.x;
								if(p.x > bx) bx = p.x;
								if(p.y < ay) ay = p.y;
								if(p.y > by) by = p.y;
							}
						w = bx - ax;
						dp = by - ay;
					}
				}
				Log("probe model=%d name=%s r=%.0f geor=%.0f tris=%d h=%.1f d=%.1f big=%d carved=%d shell=%d w=%.0f dp=%.0f fold=%d",
				    e->GetModelIndex(), CModelInfo::GetModelInfo(e->GetModelIndex())->GetModelName(),
				    boundR, geor, tris, h, (e->GetBoundCentre() - centre).Magnitude2D(),
				    e->bIsBIGBuilding ? 1 : 0, carved ? 1 : 0, shell ? 1 : 0,
				    w, dp, Max(w, dp) <= MaxFoldSpan() ? 1 : 0);
			}
			Log("probe done found=%d", found);
			ms_nTestStage = 99;
			return;
		}

		float best = 1.0e9f;
		CEntity *target = nil;
		CVector blast(0.0f, 0.0f, 0.0f);
		int32 losCandidate = -1;

		// REVC_DESTRUCT_TOWER=1: aim the take at a real west-island tower. The
		// normal filter caps the bound radius at 30 m, so the buildings the
		// ten-rocket rule and the sink path exist for were never touched by the
		// harness -- every collapse it ever filmed was a four-storey shop, and
		// the tall-building paths were only ever validated by reading code.
		static int32 towerMode = -1;
		if(towerMode < 0)
			towerMode = getenv("REVC_DESTRUCT_TOWER") != nil ? 1 : 0;
		if(towerMode){
			float bestH = 0.0f;
			for(int32 i = 0; i < found; i++){
				CEntity *e = ents[i];
				if(e == nil || !e->IsBuilding() || e->bIsBIGBuilding)
					continue;
				if(e->m_rwObject == nil || RwObjectGetType(e->m_rwObject) != rpATOMIC)
					continue;
				if(e->m_nDestructFlags & (DESTRUCT_FLAG_COLLAPSED | DESTRUCT_FLAG_CUSTOM_GEO))
					continue;
				RpGeometry *g = RpAtomicGetGeometry((RpAtomic*)e->m_rwObject);
				if(CountGeometryTris(g) < 400)
					continue;
				CColModel *col = CModelInfo::GetModelInfo(e->GetModelIndex())->GetColModel();
				float h = col != nil ? col->boundingBox.max.z - col->boundingBox.min.z : 0.0f;
				if(h < 25.0f || h <= bestH)
					continue;
				CVector bc = e->GetBoundCentre();
				float d2 = (bc - eye).Magnitude2D();
				if(d2 < 8.0f || d2 > 170.0f){
					Log("autotest tower reject model=%d h=%.1f d2=%.1f range", e->GetModelIndex(), h, d2);
					continue;
				}
				// A horizontal ray at eye height always meets the wall of a tower.
				// A ray to the bound centre does not: that one sits halfway up a
				// hundred-metre building and lands wherever the facade crosses.
				CColPoint cp;
				CEntity *hit = nil;
				if(!CWorld::ProcessLineOfSight(eye, CVector(bc.x, bc.y, eye.z), cp, hit,
				                               true, false, false, false, false, true, false, true)){
					Log("autotest tower reject model=%d h=%.1f d2=%.1f nolos", e->GetModelIndex(), h, d2);
					continue;
				}
				if(hit != e){
					Log("autotest tower reject model=%d h=%.1f d2=%.1f losHit=%d(%p)",
					    e->GetModelIndex(), h, d2, hit ? hit->GetModelIndex() : -1, hit);
					continue;
				}
				bestH = h;
				target = e;
				blast = cp.point;
				ms_vecTestNormal = cp.normal;
				losCandidate = i;
				best = (blast - eye).Magnitude();
			}
			if(target != nil)
				Log("autotest tower target ent=%p model=%d h=%.1f tris=%d blast=(%.1f %.1f %.1f)",
				    target, target->GetModelIndex(), bestH,
				    CountGeometryTris(RpAtomicGetGeometry((RpAtomic*)target->m_rwObject)),
				    blast.x, blast.y, blast.z);
		}
		if(!towerMode){
		for(int32 i = 0; i < found; i++){
			CEntity *e = ents[i];
			if(e == nil || !e->IsBuilding() || e->bIsBIGBuilding)
				continue;
			if(e->m_rwObject == nil || RwObjectGetType(e->m_rwObject) != rpATOMIC)
				continue;
			RpGeometry *g = RpAtomicGetGeometry((RpAtomic*)e->m_rwObject);
			int32 tris = CountGeometryTris(g);
			if(tris < 120 || tris > 8000)
				continue;
			// Island shells and whole-block LODs have a huge bound radius and
			// almost no triangles per metre; a 7 m hole in them is meaningless.
			if(e->GetBoundRadius() > 30.0f || e->GetBoundRadius() < 2.0f)
				continue;

			CVector boundCentre = e->GetBoundCentre();
			float d = (boundCentre - eye).Magnitude();
			// Too close fills the screen with wall, too far makes a 3 m hole a
			// handful of pixels.
			if(d < 7.0f || d > 45.0f)
				continue;
			if(d >= best)
				continue;

			// Only accept the building the player is actually looking at.
			CColPoint colPoint;
			CEntity *hitEntity = nil;
			if(!CWorld::ProcessLineOfSight(eye, boundCentre, colPoint, hitEntity,
			                               true, false, false, false, false, true, false, true))
				continue;
			if(hitEntity != e)
				continue;
			// A hole eight metres below the pavement is invisible from a level
			// camera, so demand that the wall we hit sits near eye height.
			if(Abs(colPoint.point.z - eye.z) > 2.5f)
				continue;

			best = d;
			target = e;
			blast = colPoint.point;
			ms_vecTestNormal = colPoint.normal;
			losCandidate = i;
		}

		// The line-of-sight pass is flaky: a pedestrian, a palm or a lamp post
		// between the eye and the wall is enough to reject every building, and
		// the whole take then produces eight screenshots of an undamaged street.
		// Fall back to the nearest building in range and aim at the point where
		// the eye ray meets its bound sphere.
		if(target == nil){
			float near = 1.0e9f;
			for(int32 i = 0; i < found; i++){
				CEntity *e = ents[i];
				if(e == nil || !e->IsBuilding() || e->bIsBIGBuilding)
					continue;
				if(e->m_rwObject == nil || RwObjectGetType(e->m_rwObject) != rpATOMIC)
					continue;
				if(e->GetBoundRadius() > 30.0f || e->GetBoundRadius() < 2.0f)
					continue;
				CVector bc = e->GetBoundCentre();
				float d = (bc - eye).Magnitude();
				if(d < 7.0f || d > 45.0f || d >= near)
					continue;
				near = d;
				target = e;
				CVector dir = bc - eye;
				dir.z = 0.0f;
				if(dir.MagnitudeSqr() > 0.01f)
					dir.Normalise();
				blast = CVector(bc.x, bc.y, eye.z) - dir * Min(e->GetBoundRadius() * 0.6f, 6.0f);
				ms_vecTestNormal = dir * -1.0f;		// the wall faces the player
				losCandidate = i;
			}
			if(target != nil)
				Log("autotest no clear LOS, using nearest building d=%.1f", near);
		}
		}	// !towerMode

		if(target == nil){
			Log("autotest no visible target within 45m");
			ms_nTestStage = 99;
			return;
		}

		CVector boundCentre = target->GetBoundCentre();
		float boundRadius = Max(target->GetBoundRadius(), 1.0f);
		CVector dir = eye - blast;
		dir.z = 0.0f;
		if(dir.MagnitudeSqr() < 0.01f)
			dir = CVector(1.0f, 0.0f, 0.0f);
		dir.Normalise();

		// Step up to the wall so the hole fills the frame and whatever props
		// happen to sit in the middle of the street end up behind the camera.
		// The height guard keeps the walk-up from landing on a roof (an earlier
		// version teleported onto one and shot over the top of the target).
		// Always run it, not only when the ped starts far away: the harness can
		// leave him in fly mode a hundred metres up, and then "far away" is
		// measured against a position that has nothing to do with the street.
		float away = (ped->GetPosition() - blast).Magnitude2D();
		{
			CVector stand = blast + dir * 7.0f;
			bool groundHit = false;
			// Cast from just below the blast point, not from up in the air: the
			// harness can leave the ped flying, and the first thing under him is
			// then a roof -- which is where he ends up standing while the camera
			// films the street from above.
			float gz = CWorld::FindGroundZFor3DCoord(stand.x, stand.y, blast.z - 0.5f, &groundHit);
			Log("autotest walk up probe (%.1f %.1f) gz=%.2f hit=%d range=(%.1f %.1f) away=%.1f",
			    stand.x, stand.y, gz, groundHit ? 1 : 0, blast.z - 3.5f, blast.z + 2.0f, away);

			if(groundHit && gz > blast.z - 6.0f){
				ms_vecTestStand = CVector(stand.x, stand.y, gz + 1.0f);
				ms_bTestStandValid = true;
				ped->Teleport(ms_vecTestStand);
				Log("autotest walk up to (%.1f %.1f %.1f)", ms_vecTestStand.x, ms_vecTestStand.y, ms_vecTestStand.z);
			}
		}

		// Fire a probe through the blast point before and after the carve. The
		// screenshot is unreliable here (the map props in front of the studio
		// have no collision, so a line-of-sight test happily looks straight
		// through a row of giant balls), but the ray distance is not: if the
		// wall really opened up it lands further away afterwards.
		{
			CVector from = (ms_bTestStandValid ? ms_vecTestStand : eye);
			CVector to = blast;
			CVector ray = to - from;
			float len = ray.Magnitude();
			if(len > 0.5f){
				ray = ray * (1.0f / len);
				CColPoint cp;
				CEntity *hit = nil;
				if(CWorld::ProcessLineOfSight(from, from + ray * (len + 8.0f), cp, hit,
				                              true, false, false, false, false, true, false, true))
					ms_fRayBefore = (cp.point - from).Magnitude();
				else
					ms_fRayBefore = -1.0f;
				ms_vecRayFrom = from;
				ms_vecRayDir = ray;
			}
		}

		float yaw = CGeneral::GetATanOfXY(dir.x, dir.y);
		TheCamera.Cams[TheCamera.ActiveCam].Beta = yaw + PI;
		TheCamera.Cams[TheCamera.ActiveCam].Alpha = 0.0f;

		ms_vecTestBlast = blast;
		ms_pTestTarget = target;
		ms_nTestStage = 1;
		Log("autotest target ent=%p model=%d idx=%d tris=%d bound=(%.1f %.1f %.1f) r=%.1f d=%.1f eye=(%.1f %.1f %.1f) blast=(%.1f %.1f %.1f)",
		    target, target->GetModelIndex(), losCandidate,
		    CountGeometryTris(RpAtomicGetGeometry((RpAtomic*)target->m_rwObject)),
		    boundCentre.x, boundCentre.y, boundCentre.z, boundRadius, best,
		    eye.x, eye.y, eye.z, blast.x, blast.y, blast.z);
		return;
	}

	// Hold the camera on the hole every frame: the follow cam pulls Beta back
	// towards the ped's facing as soon as anything nudges it, and the crowd
	// shoves the player down the street, so the stand position is pinned too.
	// Without this the 16 s screenshot was of a shop window two blocks away.
	//
	// Note for whoever tries to aim a take next: writing Cams[ActiveCam].Beta
	// from here does nothing in this test mode -- the camera is driven by the
	// ped's heading through CCamera::Process, which runs after this. Setting the
	// ped's heading does not stick either (the ped process rewrites it). The
	// only aim that has ever worked is the one the walk-up gives us, which is
	// why the shop take frames its target and a teleported take does not.
	if(ms_nTestStage >= 1 && ms_nTestStage <= 3 && ms_pTestTarget != nil){
		if(ms_bTestStandValid && !playerLaunch){
			// Only when he has actually drifted. Teleporting every frame pins the
			// ped against the physics step and reads on screen as him bobbing up
			// and down in place, which is exactly what the previous takes did.
			if((ped->GetPosition() - ms_vecTestStand).MagnitudeSqr() > SQR(1.5f))
				ped->Teleport(ms_vecTestStand);
		}
		if(playerLaunch){
			static uint32 lastH;
			if(now - lastH > 2000){
				lastH = now;
				CVector pp = ped->GetPosition();
				Log("autotest launch h=%.1f vz=%.2f pos=(%.1f %.1f %.1f)",
				    pp.z - ms_vecTestStand.z, ped->m_vecMoveSpeed.z,
				    pp.x, pp.y, pp.z);
			}
		}
		CVector dir = (ped->GetPosition() + CVector(0.0f, 0.0f, 1.4f)) - ms_vecTestBlast;
		dir.z = 0.0f;
		if(dir.MagnitudeSqr() > 0.01f){
			dir.Normalise();
			TheCamera.Cams[TheCamera.ActiveCam].Beta = CGeneral::GetATanOfXY(dir.x, dir.y) + PI;
			TheCamera.Cams[TheCamera.ActiveCam].Alpha = 0.0f;
			// Also turn the ped to face the hole. Poking Beta alone only holds
			// until the next CCamera::Process, which pulls the follow cam back to
			// the ped's heading: with a stale heading the take ends up filming
			// the street behind him.
			ped->SetHeading(CGeneral::GetATanOfXY(-dir.x, -dir.y));
		}
	}

	if(ms_nTestStage == 1 && elapsed > 4500){
		ms_nTestStage = 2;
		Init();
		// REVC_DESTRUCT_NUKE=1: the same blast point, but with the numbers the
		// bomb passes. The take stands where the walk-up put it, so the camera is
		// inside the shatter ring and the frame fills with a block coming apart --
		// which is the point of the test, not a framing accident.
		static int32 nukeMode = -1;
		if(nukeMode < 0)
			nukeMode = getenv("REVC_DESTRUCT_NUKE") != nil ? 1 : 0;
		// Standalone long-distance visibility take: no blast at all, just ten
		// big cut blocks at 2/5/8 km in front of the camera. Combine with
		// REVC_DESTRUCT_FARPROBE=1 to log what the far pass actually submits.
		static int32 farSpawn = -1;
		if(farSpawn < 0)
			farSpawn = getenv("REVC_DESTRUCT_FARSPAWN") != nil ? 1 : 0;
		if(farSpawn && !nukeMode){
			DebugSpawnFarProbe();
			return;
		}
		if(nukeMode){
			Log("autotest nuke at (%.1f %.1f %.1f) debris_before=%d",
			    ms_vecTestBlast.x, ms_vecTestBlast.y, ms_vecTestBlast.z, GetDebrisCount());
			SetBlastSource(BLAST_SOURCE_OTHER);
			// Exactly what CNuclearBomb::Detonate passes: 28 m of carve radius and
			// a thousand of power. If the two ever drift apart the bomb stops being
			// nuclear as far as this module is concerned, so the numbers are written
			// out here on purpose rather than read from a constant.
			OnExplosion(ms_vecTestBlast, 28.0f, 1000.0f);
			// The harness does not go through CNuclearBomb::Detonate, so the
			// player force has to be handed out here too when the take asks for
			// it. Default off keeps the ground-level camera framing intact.
			if(playerLaunch)
				CNuclearBomb::LaunchPlayer(ms_vecTestBlast);
			CNuclearBombFX::Spawn(ms_vecTestBlast);
			if(farSpawn)
				DebugSpawnFarProbe();
			Log("autotest nuke done debris=%d damaged=%d",
			    GetDebrisCount(), GetDamagedCount());
			return;
		}
		// A grenade-sized blast: 7 m against a 20 m building took out the whole
		// corner and the cap fan had to span a room-sized opening.
		//
		// Tagged as a rocket on purpose: the ten-hit rule lives in CarveEntity and
		// the only way a take can prove it without a human firing a rocket
		// launcher is to come in through the same door CExplosion uses.
		// REVC_DESTRUCT_DRONE=1 first: the exact numbers Drone.cpp hands over
		// (20 m, 300, source DRONE). Before the local-round fix this carved
		// nine buildings at 80 pieces each; it has to stay on the two facades
		// the round actually touched.
		static int32 droneMode = -1;
		if(droneMode < 0)
			droneMode = getenv("REVC_DESTRUCT_DRONE") != nil ? 1 : 0;
		if(droneMode){
			Log("autotest drone at (%.1f %.1f %.1f)",
			    ms_vecTestBlast.x, ms_vecTestBlast.y, ms_vecTestBlast.z);
			SetBlastSource(BLAST_SOURCE_DRONE);
			OnExplosion(ms_vecTestBlast, 20.0f, 300.0f);
			Log("autotest drone done debris=%d damaged=%d",
			    GetDebrisCount(), GetDamagedCount());
			return;
		}
		SetBlastSource(BLAST_SOURCE_RPG);
		OnExplosion(ms_vecTestBlast, 4.5f, 90.0f);

		CColPoint cp;
		CEntity *hit = nil;
		float after = -1.0f;
		if(CWorld::ProcessLineOfSight(ms_vecRayFrom, ms_vecRayFrom + ms_vecRayDir * 60.0f,
		                              cp, hit, true, false, false, false, false, true, false, true))
			after = (cp.point - ms_vecRayFrom).Magnitude();
		Log("autotest hole probe ray %.2f -> %.2f (open=%d hit=%p target=%p) damaged=%d debris=%d",
		    ms_fRayBefore, after, after < 0.0f || after > ms_fRayBefore + 0.3f ? 1 : 0,
		    hit, ms_pTestTarget, GetDamagedCount(), GetDebrisCount());
		return;
	}

	if(ms_nTestStage == 2 && elapsed > 12000){
		ms_nTestStage = 3;
		// Where the rubble actually ended up: a chunk that is 40 m away or below
		// the street means the impulse or the ground query is still wrong.
		int32 near = 0, settled = 0, close = 0;
		float avgDist = 0.0f, minZ = 1.0e9f, maxZ = -1.0e9f;
		CPlayerPed *p = FindPlayerPed();
		for(int32 i = 0; i < ms_numChunks; i++){
			const SChunk &c = ms_aChunks[i];
			if(!c.active)
				continue;
			float d = p ? (c.pos - p->GetPosition()).Magnitude() : 0.0f;
			avgDist += d;
			if(d < 25.0f)
				near++;
			if(d < 6.0f)
				close++;
			if(c.settled)
				settled++;
			if(c.pos.z < minZ) minZ = c.pos.z;
			if(c.pos.z > maxZ) maxZ = c.pos.z;
		}
		if(near > 0)
			avgDist /= float(GetDebrisCount());
		// Split "the heap is too high" into its two causes: a chunk whose own
		// ground query came back with a floor slab that has since been deleted
		// (lift = pos - groundZ stays small) versus a piece that never fell
		// (lift is huge). And the heap height itself, which is what the pile of
		// slabs is supposed to produce.
		float minLift = 1.0e9f, maxLift = -1.0e9f;
		float minGz = 1.0e9f, maxGz = -1.0e9f;
		float maxTop = -1.0e9f;
		int32 high = 0;
		for(int32 i = 0; i < ms_numChunks; i++){
			const SChunk &c = ms_aChunks[i];
			if(!c.active || !c.settled)
				continue;
			float lift = c.pos.z - c.groundZ;
			if(lift < minLift) minLift = lift;
			if(lift > maxLift) maxLift = lift;
			if(c.groundZ < minGz) minGz = c.groundZ;
			if(c.groundZ > maxGz) maxGz = c.groundZ;
			if(c.topZ > maxTop) maxTop = c.topZ;
			if(lift > 3.0f) high++;
		}
		Log("autotest heap lift=[%.1f %.1f] high=%d gz=[%.1f %.1f] top=%.1f",
		    minLift, maxLift, high, minGz, maxGz, maxTop);
		Log("autotest after 12s damaged=%d debris=%d near=%d close=%d settled=%d avgDist=%.1f z=[%.1f %.1f]",
		    GetDamagedCount(), GetDebrisCount(), near, close, settled, avgDist, minZ, maxZ);
		return;
	}

	// Second half of the take: keep hitting the same building so the removed
	// surface area crosses the collapse threshold. The later screenshots then
	// show the ruin rather than a single hole, which is the only way to check a
	// whole-building collapse without playing it by hand.
	if(ms_nTestStage == 3 && elapsed > 10000 && ms_pTestTarget != nil){
		static uint32 lastBlast;
		static int32 blasts;
		const int32 MAX_BLASTS = 12;
		if(blasts >= MAX_BLASTS)
			return;
		if(lastBlast != 0 && now - lastBlast < 600)
			return;
		if(ms_pTestTarget->m_nDestructFlags & DESTRUCT_FLAG_COLLAPSED)
			return;
		lastBlast = now;
		blasts++;

		// Spread the hits over the face of the wall, never towards the player:
		// an explosion landing on top of the ped knocks him over and the follow
		// camera then spends the rest of the take looking at the pavement.
		CVector up(0.0f, 0.0f, 1.0f);
		CVector tangent = CrossProduct(up, ms_vecTestNormal);
		if(tangent.MagnitudeSqr() < 1.0e-4f)
			tangent = CrossProduct(ms_vecTestNormal, CVector(1.0f, 0.0f, 0.0f));
		float tl = tangent.Magnitude();
		tangent = tl > 1.0e-4f ? tangent * (1.0f / tl) : CVector(1.0f, 0.0f, 0.0f);

		// Two metres apart, not four: at four the later blasts walked off the
		// end of the wall and onto the building next door, so no single entity
		// ever reached ten and the rule could not be verified from a take.
		float along = float(int32((blasts + 1) / 2)) * 2.0f;
		if(blasts & 1)
			along = -along;
		float height = float((blasts / 2) % 2) * 1.6f;
		CVector p = ms_vecTestBlast + tangent * along + CVector(0.0f, 0.0f, height);
		SetBlastSource(BLAST_SOURCE_RPG);
		OnExplosion(p, 4.5f, 90.0f);
		Log("autotest repeat blast %d at (%.1f %.1f %.1f) collapsed=%d debris=%d", blasts,
		    p.x, p.y, p.z,
		    (ms_pTestTarget->m_nDestructFlags & DESTRUCT_FLAG_COLLAPSED) ? 1 : 0,
		    GetDebrisCount());
	}

}
