// librw's rwd3d.h only declares rw::d3d::d3ddevice when d3d9.h has already been
// seen, and common.h deliberately #undefs WITHD3D under LIBRW so it never pulls
// it in. The crowd frame-blending shaders need to push a pixel shader constant,
// so the D3D9 headers go in first.
#if defined(_WIN32) && defined(RW_D3D9)
#include <windows.h>
#include <d3d9.h>
#endif

#include "common.h"

#include "BeachNightlife.h"
#include "NuclearBomb.h"
#include "BeachCrowdHeight.h"
#include "CrowdVat.h"
#include "Crowd3D.h"

#include "Game.h"
#include "General.h"
#include "World.h"
#include "CarCtrl.h"
#include "Clock.h"
#include "Timer.h"
#include "Pools.h"
#include "References.h"
#include "Ped.h"
#include "Vehicle.h"
#include "Population.h"
#include "Camera.h"
#include "Streaming.h"
#include "VisibilityPlugins.h"
#include "PedPlacement.h"
#include "PedModelInfo.h"
#include "ModelInfo.h"
#include "ModelIndices.h"
#include "WeaponInfo.h"
#include "PlayerInfo.h"
#include "PathFind.h"
#include "Automobile.h"
#include "CutsceneMgr.h"
#include "Replay.h"
#include "WaterLevel.h"
#include "SurfaceTable.h"
#include "RpAnimBlend.h"
#include "AnimManager.h"
#include "AnimBlendAssociation.h"
#include "AnimBlendAssocGroup.h"
#include "Lights.h"
#include "Frontend.h"
#include "skeleton.h"
#include "RwHelper.h"
#include "rtpng.h"
#include "main.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <rwcore.h>
#include <rpworld.h>

// common.h only pulls in windows.h for the legacy D3D8 path; the LIBRW builds
// never do, yet the frame profiler below needs QueryPerformanceCounter.
#if defined(_WIN32) && !defined(_INC_WINDOWS)
#include <windows.h>
#endif

extern RwTexture *gpWhiteTexture;

// Ocean Beach / Ocean View Hotel strip plus the whole East Island (Vice Beach,
// Starfish Island, Leaf Links, Prawn Island). aBeachRects are the BEACH1
// information zones from data/info.zon (sand); aDriveRects are the OCEAND1
// zones (Ocean Drive and the hotel frontage). aEastRects cover the rest of the
// eastern landmass, which is what the city crowd and the roadside parking use.
struct SEventRect
{
	float minX, minY, maxX, maxY;
};

enum ECrowdRole
{
	CROWD_SUNBATHE,
	CROWD_IDLE,
	CROWD_LOOK,
	CROWD_WANDER,
	CROWD_CHAT,
};

enum ECrowdAction
{
	CROWD_ACTION_NONE,
	CROWD_ACTION_RUN,
	CROWD_ACTION_JUMP,
	CROWD_ACTION_CROUCH,
};

// One of the 10,000 beach crowd slots. pos is always the ground surface
// (CPed origins sit FEET_OFFSET above it); ped is only set while this record is
// promoted to a full CPed. Every other record is drawn as instanced 3D geometry
// with a baked vertex animation (see CrowdVat / Crowd3D).
struct SCrowdRecord
{
	CVector pos;
	CVector home;	// city walkers stay on a leash around this point
	CPed *ped;
	float heading;
	float crossHeading;	// road-crossing direction for city jaywalkers
	uint32 nextAction;	// next time a promoted ped may pick a new animation
	uint32 actionUntil;	// end of a run/jump/crouch burst
	uint32 crossUntil;	// end of the current jaywalk pass
	int16 chatPartner;
	uint8 role;
	uint8 lodVisible;
	uint8 grounded;	// pos.z came from collision, not the coarse height grid
	uint8 variant;	// low 2 bits: model slot; bit 2: mirror; 3: civilian; 4: city; 5: jaywalker
	uint8 lodDrawn;	// unused now, kept so the record layout stays put
	uint8 actionKind;	// ECrowdAction, only for the 1-5 near-player specials
	uint8 interactPromoted;	// this CPed exists only because something was about to hit it
	uint32 interactUntil;	// pinned by a shot/blast/vehicle until this time
	uint32 hiddenUntil;	// not drawn or promoted until this time (corpse cleanup)
	uint32 corpseSince;	// first tick the current ped was seen dying/dead
	CVector blastOrigin;
	CVector blastVelocity;
	float blastGroundZ;
	float blastFlightTime;
	float blastTilt;
	uint32 blastStarted;
	uint8 blastActive;
};

#define EVENT_CROWD_MATERIALS 4	// models (and draw calls) per chunk
#define CROWD_VARIANT_CIVILIAN 8	// variant bit 3: draw a city model, not swimwear
#define CROWD_VARIANT_CITY 16	// variant bit 4: east-island pedestrian, not beach
#define CROWD_VARIANT_JAYWALK 32	// variant bit 5: crosses the road at random

struct SCrowdCandidate
{
	int32 index;
	float dist2;
};

static const SEventRect aBeachRects[] = {
	{  332.729f, -1676.02f,  632.729f, -1476.02f },
	{  261.438f, -1475.67f,  681.438f, -1334.67f },
	{  289.734f, -1334.67f,  701.734f, -1234.67f },
	{  319.082f, -1234.67f,  739.082f, -1034.67f },
	{  158.777f, -1802.63f,  728.117f, -1676.02f },
	{  351.836f, -1034.67f,  751.836f,  -909.668f },
};

static const SEventRect aDriveRects[] = {
	{  271.836f, -1034.67f,  351.836f,  -909.668f },
	{  238.834f, -1234.67f,  319.082f, -1034.67f },
	{  208.777f, -1334.67f,  289.734f, -1234.67f },
	{  178.777f, -1476.02f,  261.438f, -1334.67f },
	{  158.777f, -1676.37f,  332.729f, -1476.02f },
};

// East Island landmasses. The rects are deliberately a little generous: they
// decide whether an entity belongs to the event and where traffic may spawn,
// while every crowd/parking point is snapped to a real path node anyway, so a
// rect corner in the water cannot place anyone there.
static const SEventRect aEastRects[] = {
	{  -60.0f, -1850.0f, 1010.0f, 1790.0f },	// Vice Beach / Ocean Beach / Vice Point
	{ -830.0f, -1120.0f,  -30.0f,  140.0f },	// Starfish Island and its bridges
	{ -420.0f,    30.0f,  140.0f,  900.0f },	// Leaf Links and the west shore
	{-160.0f,   810.0f,  170.0f, 1370.0f },	// Prawn Island
};

// All of these are flagged "sunbathe" in data/default.ide: the game's beach/swimwear
// ped set. They remain the majority of the crowd (75%); the other quarter uses
// aCivilianPedModels below.
static const int32 aBeachPedModels[] = {
	MI_HFYBE, MI_HFOBE, MI_HMYBE, MI_HMOBE,
	MI_BFYBE, MI_BMYBE, MI_BFOBE, MI_BMOBE,
	MI_WFYBE, MI_WMYBE, MI_WFOBE, MI_WMOBE,
};

// Ordinary city pedestrians. A quarter of the beach wears these instead of
// swimwear, so the crowd does not look like one themed set. Only civilian
// models are used: no cops, gangs, workers or special characters, and all of
// them support the standard walk/idle groups the VAT bake samples.
static const int32 aCivilianPedModels[] = {
	MI_HFYST, MI_HFOST, MI_HMYST, MI_HMOST,
	MI_BFYST, MI_BFOST, MI_BMYST, MI_BMOST,
	MI_WFYST, MI_WFOST, MI_WMYST, MI_WMOST,
};

// VAT slot order: swimwear first, then civilians. CrowdModelOf() returns an
// index into this array, so the instanced mesh and the CPed that replaces it
// always use the same model.
static const int32 aCrowdPedModels[] = {
	MI_HFYBE, MI_HFOBE, MI_HMYBE, MI_HMOBE,
	MI_BFYBE, MI_BMYBE, MI_BFOBE, MI_BMOBE,
	MI_WFYBE, MI_WMYBE, MI_WFOBE, MI_WMOBE,
	MI_HFYST, MI_HFOST, MI_HMYST, MI_HMOST,
	MI_BFYST, MI_BFOST, MI_BMYST, MI_BMOST,
	MI_WFYST, MI_WFOST, MI_WMYST, MI_WMOST,
};

// Weapons handed to group peds. Melee entries ignore ammo; the gun counts are
// small on purpose so an armed beach group is a scuffle, not an endless war.
static const eWeaponType aCrowdWeapons[] = {
	WEAPONTYPE_KNIFE, WEAPONTYPE_BASEBALLBAT, WEAPONTYPE_COLT45,
	WEAPONTYPE_UZI, WEAPONTYPE_TEC9, WEAPONTYPE_MP5, WEAPONTYPE_SHOTGUN,
};
static const uint32 aCrowdWeaponAmmo[] = { 1, 1, 60, 120, 120, 90, 24 };
static const int32 EVENT_CROWD_GROUP_WEAPON_CHANCE = 5;	// percent of group members

// Sports, muscle and off-road cars for the event jam. Every entry is ordinary
// traffic (no "ignore" IDE entries), so the normal vehicle loader can stream it.
static const int32 aEventCarModels[] = {
	MI_STINGER, MI_INFERNUS, MI_CHEETAH, MI_BFINJECT, MI_BANSHEE, MI_COMET,
	MI_SABRE, MI_STALLION, MI_PHEONIX, MI_HERMES,
	MI_MESA, MI_RANCHER, MI_BOBCAT,
};

static const float EVENT_ACTIVE_RADIUS = 800.0f;		// player stays in the event this far from the strip
static const float EVENT_KEEP_RADIUS = 800.0f;		// entities in the strip live this far from the player
static const float EVENT_DRAW_DISTANCE = 800.0f;		// ped/vehicle render distance while active
static const float EVENT_FREEZE_ENTER = 340.0f;		// cars beyond this become visual-only
static const float EVENT_FREEZE_EXIT = 280.0f;		// car physics resumes below this
static const float EVENT_PED_FREEZE_ENTER = 150.0f;	// far beach crowd is frozen to keep the frame alive
static const float EVENT_PED_FREEZE_EXIT = 120.0f;
static const float EVENT_NEAR_RADIUS = 250.0f;		// telemetry: "near" crowd
static const int32 EVENT_PED_HARD_CAP = 96;			// normal ambient civilians stop above this
static const int32 EVENT_BEACH_PED_TARGET = 520;	// on-foot crowd on the sand (user asked for 500+)
static const int32 EVENT_STREET_PED_TARGET = 160;	// pavement crowd across the East Island
static const int32 EVENT_BEACH_GROUP_PED_TARGET = 340;	// share of the beach crowd spawned as chat/idle/sunbathe rings
static const int32 EVENT_CAR_TARGET = 150;			// moving cars in the event (jam fill)
static const int32 EVENT_CAR_HARD_CAP = 220;		// moving-car jam upper bound
// NumRandomCars counts the whole map, not just the event area. The stock cap
// (24 around the player) would stop the jam at a few dozen cars long before the
// lanes are full, so while the event runs the random-car budget is raised. 280
// still leaves enough ped-pool room for the 400 crowd peds and 160 street peds.
static const int32 EVENT_CAR_CAP_BONUS = 280;
static const int32 EVENT_PARKED_CAR_TARGET = 140;	// roadside parked cars around the player
static const int32 EVENT_PARKED_CAR_MAX = 180;		// tracked parked-car slots
static const float EVENT_PARKED_SPAWN_MIN_DIST = 70.0f;
static const float EVENT_PARKED_SPAWN_MAX_DIST = 540.0f;
static const float EVENT_PARKED_KEEP_DIST = 760.0f;
static const uint32 EVENT_PARKED_SPAWN_MS = 140;
static const int32 EVENT_PARKED_SPAWN_BATCH = 3;
static const int32 EVENT_JAYWALKER_TARGET = 8;
static const float EVENT_JAYWALKER_MIN_DIST = 35.0f;
static const float EVENT_JAYWALKER_MAX_DIST = 120.0f;
static const float EVENT_JAYWALKER_DESPAWN_DIST = 190.0f;
static const float EVENT_JAYWALKER_SPEED = 1.35f;
static const uint32 EVENT_JAYWALKER_SPAWN_MS = 1200;
static const float EVENT_HORN_RADIUS = 130.0f;
static const int32 EVENT_POOL_HEADROOM = 48;
static const int32 EVENT_MAX_FROZEN_PEDS = 640;
static const int32 EVENT_MAX_FROZEN_CARS = 320;
static const int32 EVENT_CROWD_ATTEMPTS = 4;
static const int32 EVENT_CAR_ATTEMPTS = 3;
static const int32 EVENT_GROUP_MIN = 5;				// ring sizes 5 or 7 keep a spare centre role
static const int32 EVENT_GROUP_MAX = 7;
static const int32 EVENT_GROUP_HISTORY = 32;
static const float EVENT_CROWD_SPAWN_RADIUS = 780.0f;
static const float EVENT_STREET_SPAWN_RADIUS = 220.0f;
static const float EVENT_STREET_GROUP_MIN_DIST = 25.0f;
static const float EVENT_STREET_GROUP_MAX_DIST = 260.0f;
static const float EVENT_BEACH_GROUP_SPACING = 10.0f;
static const float EVENT_STREET_GROUP_SPACING = 16.0f;
static const float EVENT_GROUP_CENTER_CLEAR = 3.5f;
static const uint32 EVENT_BEACH_GROUP_INTERVAL_MS = 250;
static const uint32 EVENT_STREET_GROUP_INTERVAL_MS = 400;
static const uint32 EVENT_LOG_INTERVAL_MS = 5000;
static const uint32 EVENT_MODEL_REQUEST_MS = 2000;
static const uint32 EVENT_IDLE_LOG_MS = 30000;

// 10,000 beach records plus 7,000 city records cover the whole East Island.
// Only the nearest EVENT_CROWD_FULL_TARGET records become real CPeds; every
// other record is an instance of one of 24 real ped meshes (12 swimwear + 12
// city civilians), drawn through Crowd3D and animated by a baked vertex
// animation texture.
//
// Keep 400 as the default: the delivered build (build 40) logged 289 samples at
// 1.86 ms mean frame time with full~=346, i.e. this machine still has headroom.
// The governor in UpdateCrowdBudget() only trims the budget when the p95 frame
// time actually crosses 16.5 ms - which is what will happen once the near band
// gets vertex-animated meshes or the world gets heavier.
static const int32 EVENT_CROWD_BEACH_TOTAL = 10000;
static const int32 EVENT_CROWD_CITY_TOTAL = 7000;
static const int32 EVENT_CROWD_TOTAL = EVENT_CROWD_BEACH_TOTAL + EVENT_CROWD_CITY_TOTAL;
static const int32 EVENT_CROWD_FULL_TARGET = 400;
static const int32 EVENT_CROWD_FULL_TARGET_MIN = 160;
static const int32 EVENT_CROWD_FULL_TARGET_MAX = 400;
static int32 ms_nCrowdFullTarget = EVENT_CROWD_FULL_TARGET;
static const float EVENT_CROWD_FULL_RADIUS = 70.0f;
static const float EVENT_CROWD_FULL_KEEP_RADIUS = 85.0f;
static const int32 EVENT_CROWD_CHUNK_SIZE = 625;
// City instances are culled at this range. The beach keeps the full 800 m draw
// distance; the city crowd only has to supply bodies around the camera, and
// cutting the island-wide instance count in half is what pays for +7,000 records.
static const float EVENT_CITY_INSTANCE_RADIUS = 520.0f;
static const int32 EVENT_CITY_MAX_SPOTS = 8192;
static const int32 EVENT_CROWD_VERTS_PER_FIGURE = 4;
static const int32 EVENT_CROWD_TRIS_PER_FIGURE = 2;
static const int32 EVENT_CROWD_CHANGES_PER_TICK = 48;
static const int32 EVENT_CROWD_DEMOTES_PER_TICK = 160;
static const int32 EVENT_CROWD_REFINE_PER_TICK = 64;
// A record only displaces a full ped when it is this much closer. Without the
// margin two records at nearly the same distance would swap on every tick while
// the player walks along the sand. The swap budget is smaller than the promotion
// budget because every swap also destroys a CPed; full replacement after a long
// jump is handled by the keep-radius demotion, not by swapping.
static const float EVENT_CROWD_SWAP_MARGIN = 8.0f;
static const int32 EVENT_CROWD_SWAPS_PER_TICK = 16;
static const uint32 EVENT_CROWD_FULL_UPDATE_MS = 500;
static const float EVENT_CROWD_GROUND_RADIUS = 250.0f;

// Interaction. A shot, a blast or a car can reach a record that is currently an
// instanced mesh with no CPed behind it. Those paths promote the records they
// are about to touch before the engine runs its own hit test, so normal damage,
// ragdoll and collision code sees a real ped. Promotions are pinned for a few
// seconds so the budget governor cannot demote the ped out from under the hit
// reaction, and capped: this is a margin on top of the 400 full models, not a
// second crowd.
static const int32 EVENT_CROWD_INTERACT_MAX = 48;
static const uint32 EVENT_CROWD_INTERACT_PIN_MS = 12000;
static const uint32 EVENT_CROWD_INTERACT_CONTACT_PIN_MS = 8000;
static const int32 EVENT_CROWD_INTERACT_SLOT_FLOOR = 4;
static const int32 EVENT_CROWD_CONTACT_MAX_PROMOTIONS = 16;
static const uint32 EVENT_CROWD_CONTACT_UPDATE_MS = 100;
static const int32 EVENT_CROWD_CORPSE_TIMEOUT_MS = 20000;
static const uint32 EVENT_CROWD_RESPAWN_HIDE_MS = 4000;

// Lying crowd. The baked strips are standing cycles, so sunbathers are always
// full models: fewer than ten within 300 m of the player, none outside it, and
// they are placed as small groups lying in a row.
static const int32 EVENT_CROWD_SUNBATHER_MAX = 9;
static const float EVENT_CROWD_SUNBATHER_RADIUS = 300.0f;
static const int32 EVENT_CROWD_SUNBATHER_GROUP_MIN = 2;
static const int32 EVENT_CROWD_SUNBATHER_GROUP_MAX = 5;
static const float EVENT_CROWD_SUNBATHER_GROUP_GAP = 1.35f;
static const float EVENT_CROWD_SUNBATHER_GROUP_MIN_DIST = 8.0f;

// Full-model action scheduler. Walking and chatting dominate the beach; between
// five and twenty pedestrians inside 100 m run, jog, jump or crouch at once,
// with the dedicated joggers counted in that budget. Standing gestures are
// common on the few idle/looking peds.
static const float EVENT_CROWD_ACTION_RADIUS = 100.0f;
static const int32 EVENT_CROWD_SPECIAL_MIN = 5;
static const int32 EVENT_CROWD_SPECIAL_MAX = 20;
static const uint32 EVENT_CROWD_GESTURE_GAP_MIN_MS = 2500;
static const uint32 EVENT_CROWD_GESTURE_GAP_MAX_MS = 7000;
static const uint32 EVENT_CROWD_ACTION_GAP_MIN_MS = 5000;
static const uint32 EVENT_CROWD_ACTION_GAP_MAX_MS = 15000;
static const uint32 EVENT_CROWD_SPECIAL_RETRY_MS = 2000;

// Walking records step along the sand here, not inside a CPed: each one moves,
// turns at the water/road edge, and the 3D instance follows. The sweep is sliced
// across frames so no single frame ever pays for all 10,000.
static const uint32 EVENT_CROWD_WALK_UPDATE_MS = 250;
// One slice: every walker steps once per frame. Slicing this across 15 frames
// meant a walker stood still for 14 frames and then jumped 0.34 m, which is
// exactly "walks in place, then flashes forward". Only ~20% of the records are
// walkers, so the full sweep is a few hundred microseconds, not milliseconds.
static const int32 EVENT_CROWD_WALK_SLICES = 1;
// Translation speed scales with the same per-record 1-2x animation speed, so the
// stride per walk cycle stays constant instead of sliding.
// 1.35 m/s over the 1.17 s two-step walk cycle gives a 0.73 m stride, the range
// a real walk uses. At the old 0.95 m/s the crowd took ~3.4 tiny steps a second
// while covering normal ground speed, which reads as skating rather than walking.
static const float EVENT_CROWD_WALK_BASE_SPEED = 1.35f;
static const float EVENT_CROWD_WALK_SPEED_MIN = 0.92f;
static const float EVENT_CROWD_WALK_SPEED_MAX = 1.12f;

// One hash for both the ground speed and the VAT clock, otherwise the legs and
// the travel drift apart. Kept in one place so update and render cannot diverge.
static float
CrowdWalkSpeedScale(int32 i)
{
	return EVENT_CROWD_WALK_SPEED_MIN +
		float((i*7919) % 1000) *
			((EVENT_CROWD_WALK_SPEED_MAX - EVENT_CROWD_WALK_SPEED_MIN) / 999.0f);
}

static const int32 EVENT_CROWD_SWIM_MODELS = sizeof(aBeachPedModels)/sizeof(aBeachPedModels[0]);
static const int32 EVENT_CROWD_CIVILIAN_MODELS = sizeof(aCivilianPedModels)/sizeof(aCivilianPedModels[0]);
static const int32 EVENT_CROWD_MODELS = sizeof(aCrowdPedModels)/sizeof(aCrowdPedModels[0]);
static const int32 EVENT_CROWD_CIVILIAN_CHANCE = 25;	// percent of the crowd in city clothes
// The capture grid is parked far above the map: the world is attached for
// lighting only, and no world geometry can ever occlude a figure.
static int32
ChunkModelSlot(int32 chunk, int32 slot)
{
	return (chunk + slot*3) % EVENT_CROWD_SWIM_MODELS;
}

// A few joggers add life along the sand. They are ordinary full CPeds with the
// game's run animation, not part of the 10,000 static records. They stay inside
// the 100 m special budget and are despawned before the freeze radius so their
// running pose is never frozen in the distance.
static const int32 EVENT_RUNNER_TARGET = 4;
static const float EVENT_RUNNER_MIN_DIST = 20.0f;
static const float EVENT_RUNNER_MAX_DIST = 100.0f;
static const float EVENT_RUNNER_DESPAWN_DIST = 130.0f;
static const float EVENT_RUNNER_SPEED = 4.2f;
static const uint32 EVENT_RUNNER_SPAWN_MS = 1500;

// ---------------------------------------------------------------------------
// Frame budget instrumentation and governor.
//
// The old telemetry only printed CTimer::GetTimeStepNonClipped(), i.e. the whole
// frame, which cannot say whether the crowd or the world paid for it. These
// counters split the crowd into "simulate" (Update) and "submit" (RenderCrowd),
// using QPC so sub-millisecond stages are visible. They also feed a governor
// that trades full-model count for frame time: the instances always stay,
// only the number of real CPeds moves between MIN and MAX.
// ---------------------------------------------------------------------------
static int64 ms_nQpcFreq;
static float ms_fCrowdSimMs;
static float ms_fCrowdRenderMs;
static float ms_fFrameMsAvg;
static float ms_fFrameP95;
static uint32 ms_aFrameMsRing[64];
static int32 ms_nFrameRingPos;
static uint32 ms_nNextBudgetTick;

static int64
NowTicks(void)
{
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return t.QuadPart;
}

static float
TicksToMs(int64 dt)
{
	if(ms_nQpcFreq == 0){
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		ms_nQpcFreq = f.QuadPart ? f.QuadPart : 1;
	}
	return float(double(dt) * 1000.0 / double(ms_nQpcFreq));
}

static FILE *OpenEventLog(void);
static int32 CountSunbathersNearPlayer(float radius);
static bool PickCitySpot(CVector *out);

// Escape hatch for A/B: -nocrowdinteract restores the old behaviour where the
// instanced crowd was scenery and only the 400 nearest peds could be hit.
static bool
CrowdInteractionEnabled(void)
{
	static int32 enabled = -1;
	if(enabled < 0)
		enabled = strstr(GetCommandLineA(), "-nocrowdinteract") == nil ? 1 : 0;
	return enabled != 0;
}

bool CBeachNightlife::ms_bActive;
bool CBeachNightlife::ms_bInArea;

static CVector ms_vecPlayerPos;
static int32 ms_nOnFootPeds;
static int32 ms_nBeachPeds;
static int32 ms_nStreetPeds;
static int32 ms_nNearPeds;
static int32 ms_nOnScreenPeds;
static int32 ms_nDrivers;
static int32 ms_nAreaPeds;
static int32 ms_nAreaCars;
static int32 ms_nMovingCars;
static int32 ms_nParkedCars;
static int32 ms_nNearCars;
static int32 ms_nOnScreenCars;
static int32 ms_nFrozenPeds;
static int32 ms_nFrozenCars;
static int32 ms_nFreePedSlots;
static int32 ms_nFreeCarSlots;
static int32 ms_nLoadedPedModels;
static bool ms_bMemoryLow;
static bool ms_bPedSpawnCapped;
static bool ms_bCarSpawnCapped;
static int32 ms_nSunbathers;
static int32 ms_nCrowdSpecials;	// run/jump/crouch bursts inside 100 m (joggers not included)
static int32 ms_nChatters;
static int32 ms_nLoadedEventCarModels;
static uint32 ms_nNextBeachGroup;
static uint32 ms_nNextStreetGroup;
static uint32 ms_nLastLogTime;
static uint32 ms_nNextModelRequest;
static uint32 ms_nLastIdleLog;
static int32 ms_nBeachGroupCenterIndex;
static int32 ms_nStreetGroupCenterIndex;
static CVector ms_aBeachGroupCenters[EVENT_GROUP_HISTORY];
static CVector ms_aStreetGroupCenters[EVENT_GROUP_HISTORY];

static CPed *ms_apFrozenPeds[EVENT_MAX_FROZEN_PEDS];
static CVehicle *ms_apFrozenVehicles[EVENT_MAX_FROZEN_CARS];

// Roadside parked cars. The pointers are only used to top the row back up when
// one is stolen, wrecked or despawned; the cars themselves are ordinary
// RANDOM_VEHICLE entities, so every normal interaction (enter, shoot, blow up)
// works without a special case.
static CVehicle *ms_apParkedCars[EVENT_PARKED_CAR_MAX];
static uint32 ms_nNextParkedSpawn;
static uint32 ms_nNextHornScan;

// Every pedestrian path node inside the East Island, rounded to a point a
// person can stand on. The city crowd is generated from this list instead of
// random rectangles, which keeps it on pavements instead of inside buildings.
static CVector ms_aCitySpots[EVENT_CITY_MAX_SPOTS];
static int32 ms_nCitySpots;

// Jaywalkers are real CPeds like the joggers, but they walk straight across a
// road instead of following a wander path. Manual movement keeps them on the
// crossing; the game still handles car hits and ragdolls because they are
// ordinary entities in the world.
struct SEventJaywalker
{
	CPed *ped;
	CVector pos;
	CVector dir;
	float groundZ;
	uint32 nextGround;
	uint32 despawnAt;
};
static SEventJaywalker ms_aEventJaywalkers[EVENT_JAYWALKER_TARGET];
static uint32 ms_nNextJaywalkerSpawn;

static SCrowdRecord ms_aCrowdRecords[EVENT_CROWD_TOTAL];
static bool ms_bCrowdGenerated;
static int32 ms_nCrowdFull;
static int32 ms_nCrowdVisible;
static uint32 ms_nNextCrowdFullUpdate;
static int32 ms_nCrowdInteracted;	// interaction promotions since the event started
static int32 ms_nInteractPeds;	// live CPeds created by an interaction and still pinned
static int32 ms_nHornCount;	// intersection horn presses since the event started

// Peds the player has shot, blown up or driven into, with the time their pin
// expires. The crowd records carry the same deadline; this side list exists so
// the freeze sweep can answer "is this ped mid-interaction?" without scanning
// 10,000 records for every distant ped.
struct SPinnedCrowdPed
{
	CPed *ped;
	uint32 until;
};
static SPinnedCrowdPed ms_aPinnedCrowdPeds[EVENT_CROWD_INTERACT_MAX];

struct SEventRunner
{
	CPed *ped;
	CVector pos;	// ped origin (ground + FEET_OFFSET)
	float heading;
	float groundZ;	// collision ground under the runner
	uint32 nextGround;
};
static SEventRunner ms_aEventRunners[EVENT_RUNNER_TARGET];
static uint32 ms_nNextRunnerSpawn;

static bool
PointInRects(const SEventRect *rects, int count, const CVector &pos)
{
	for(int i = 0; i < count; i++){
		const SEventRect &r = rects[i];
		if(pos.x >= r.minX && pos.x <= r.maxX && pos.y >= r.minY && pos.y <= r.maxY)
			return true;
	}
	return false;
}

static bool
PointInBeach(const CVector &pos)
{
	return PointInRects(aBeachRects, ARRAY_SIZE(aBeachRects), pos);
}

static bool
PointInDrive(const CVector &pos)
{
	return PointInRects(aDriveRects, ARRAY_SIZE(aDriveRects), pos);
}

static bool
PointInEast(const CVector &pos)
{
	return PointInRects(aEastRects, ARRAY_SIZE(aEastRects), pos);
}

static bool
PointInRegion(const CVector &pos)
{
	return PointInBeach(pos) || PointInDrive(pos) || PointInEast(pos);
}

// The sand is the BEACH1 rect minus the Ocean Drive overlap.
static bool
PointInSand(const CVector &pos)
{
	return PointInBeach(pos) && !PointInDrive(pos);
}

static float
DistanceToRegion(const CVector &pos)
{
	float best = 1000000.0f;
	for(int setup = 0; setup < 3; setup++){
		const SEventRect *rects = setup == 0 ? aBeachRects : setup == 1 ? aDriveRects : aEastRects;
		int count = setup == 0 ? ARRAY_SIZE(aBeachRects) : setup == 1 ? ARRAY_SIZE(aDriveRects) : ARRAY_SIZE(aEastRects);
		for(int i = 0; i < count; i++){
			const SEventRect &r = rects[i];
			float dx = Max(Max(r.minX - pos.x, 0.0f), pos.x - r.maxX);
			float dy = Max(Max(r.minY - pos.y, 0.0f), pos.y - r.maxY);
			best = Min(best, Sqrt(dx*dx + dy*dy));
		}
	}
	return best;
}

static bool
MemoryIsLow(void)
{
	if(CStreaming::ms_memoryAvailable == 0)
		return false;
	return CStreaming::ms_memoryUsed > CStreaming::ms_memoryAvailable * 92 / 100;
}

static bool
PedQualifies(CPed *ped)
{
	if(ped == nil || ped->IsPlayer() || ped->bInVehicle)
		return false;
	if(ped->CharCreatedBy != RANDOM_CHAR)
		return false;
	if(ped->DyingOrDead())
		return false;
	return !CNuclearBomb::IsLaunched(ped) && PointInRegion(ped->GetPosition());
}

static bool
VehicleQualifies(CVehicle *veh)
{
	if(veh == nil || veh == FindPlayerVehicle())
		return false;
	if(veh->VehicleCreatedBy != RANDOM_VEHICLE)
		return false;
	if(veh->bIsLawEnforcer)
		return false;
	if(veh->GetStatus() == STATUS_WRECKED)
		return false;
	return !CNuclearBomb::IsLaunched(veh) && PointInRegion(veh->GetPosition());
}

static bool
InKeepRange(const CVector &pos)
{
	return (pos - ms_vecPlayerPos).Magnitude2D() <= EVENT_KEEP_RADIUS;
}

static void
RefreshCounts(void)
{
	ms_nOnFootPeds = ms_nBeachPeds = ms_nStreetPeds = ms_nNearPeds = ms_nOnScreenPeds = ms_nDrivers = ms_nAreaPeds = 0;
	ms_nAreaCars = ms_nMovingCars = ms_nNearCars = ms_nOnScreenCars = 0;
	ms_nSunbathers = ms_nChatters = 0;

	CPedPool *pedPool = CPools::GetPedPool();
	for(int i = 0; i < pedPool->GetSize(); i++){
		CPed *ped = pedPool->GetSlot(i);
		if(ped == nil || ped->IsPlayer())
			continue;
		const CVector &pos = ped->GetPosition();
		if(!PointInRegion(pos) || !InKeepRange(pos))
			continue;
		ms_nAreaPeds++;
		if(ped->bInVehicle){
			ms_nDrivers++;
			continue;
		}
		if(ped->DyingOrDead())
			continue;
		ms_nOnFootPeds++;
		if(ped->m_nWaitState == WAITSTATE_SUN_BATHE_IDLE)
			ms_nSunbathers++;
		if(ped->m_nPedState == PED_CHAT)
			ms_nChatters++;
		if(PointInSand(pos))
			ms_nBeachPeds++;
		else if(PointInDrive(pos) || PointInEast(pos))
			ms_nStreetPeds++;
		float dist = (pos - ms_vecPlayerPos).Magnitude2D();
		if(dist <= EVENT_NEAR_RADIUS)
			ms_nNearPeds++;
		if(ped->GetIsOnScreen())
			ms_nOnScreenPeds++;
	}

	CVehicle *playerVehicle = FindPlayerVehicle();
	CVehiclePool *vehiclePool = CPools::GetVehiclePool();
	for(int i = 0; i < vehiclePool->GetSize(); i++){
		CVehicle *veh = vehiclePool->GetSlot(i);
		if(veh == nil || veh == playerVehicle)
			continue;
		const CVector &pos = veh->GetPosition();
		if(!PointInRegion(pos) || !InKeepRange(pos))
			continue;
		ms_nAreaCars++;
		if(veh->pDriver != nil || veh->bIsLawEnforcer)
			ms_nMovingCars++;
		float dist = (pos - ms_vecPlayerPos).Magnitude2D();
		if(dist <= EVENT_NEAR_RADIUS)
			ms_nNearCars++;
		if(veh->GetIsOnScreen())
			ms_nOnScreenCars++;
	}

	ms_nParkedCars = 0;
	for(int i = 0; i < EVENT_PARKED_CAR_MAX; i++){
		CVehicle *veh = ms_apParkedCars[i];
		if(veh == nil)
			continue;
		if(!vehiclePool->IsValidEntry(veh) || veh == playerVehicle ||
		   veh->GetStatus() == STATUS_WRECKED || veh->pDriver != nil ||
		   (veh->GetPosition() - ms_vecPlayerPos).Magnitude2D() > EVENT_PARKED_KEEP_DIST){
			ms_apParkedCars[i] = nil;
			continue;
		}
		ms_nParkedCars++;
	}

	ms_nFreePedSlots = pedPool->GetSize() - pedPool->GetNoOfUsedSpaces();
	ms_nFreeCarSlots = vehiclePool->GetSize() - vehiclePool->GetNoOfUsedSpaces();
	ms_bMemoryLow = MemoryIsLow();
	ms_bPedSpawnCapped = ms_nOnFootPeds >= EVENT_PED_HARD_CAP || ms_bMemoryLow || ms_nFreePedSlots < EVENT_POOL_HEADROOM;
	ms_bCarSpawnCapped = ms_nMovingCars >= EVENT_CAR_HARD_CAP || ms_bMemoryLow || ms_nFreeCarSlots < EVENT_POOL_HEADROOM;

	ms_nLoadedPedModels = 0;
	for(int i = 0; i < EVENT_CROWD_MODELS; i++)
		if(CStreaming::HasModelLoaded(aCrowdPedModels[i]))
			ms_nLoadedPedModels++;

	ms_nLoadedEventCarModels = 0;
	for(int i = 0; i < ARRAY_SIZE(aEventCarModels); i++)
		if(CModelInfo::IsCarModel(aEventCarModels[i]) && CStreaming::HasModelLoaded(aEventCarModels[i]))
			ms_nLoadedEventCarModels++;

	ms_nFrozenPeds = 0;
	for(int i = 0; i < EVENT_MAX_FROZEN_PEDS; i++)
		if(ms_apFrozenPeds[i])
			ms_nFrozenPeds++;
	ms_nFrozenCars = 0;
	for(int i = 0; i < EVENT_MAX_FROZEN_CARS; i++)
		if(ms_apFrozenVehicles[i])
			ms_nFrozenCars++;
}

static void
RequestEventModels(uint32 now)
{
	if(now < ms_nNextModelRequest || ms_bMemoryLow)
		return;
	ms_nNextModelRequest = now + EVENT_MODEL_REQUEST_MS;
	if(ms_nFreePedSlots >= EVENT_POOL_HEADROOM){
		for(int i = 0; i < EVENT_CROWD_MODELS; i++){
			int32 mi = aCrowdPedModels[i];
			if(CModelInfo::GetModelInfo(mi) && !CStreaming::HasModelLoaded(mi))
				CStreaming::RequestModel(mi, STREAMFLAGS_DEPENDENCY);
		}
	}
	// Weapons handed to group peds are small models but the ped looks unarmed
	// while they stream, so keep them resident for as long as the event runs.
	for(int i = 0; i < ARRAY_SIZE(aCrowdWeapons); i++){
		CWeaponInfo *info = CWeaponInfo::GetWeaponInfo(aCrowdWeapons[i]);
		if(info && info->m_nModelId >= 0 && !CStreaming::HasModelLoaded(info->m_nModelId))
			CStreaming::RequestModel(info->m_nModelId, STREAMFLAGS_DEPENDENCY);
	}
	for(int i = 0; i < ARRAY_SIZE(aEventCarModels); i++){
		int32 mi = aEventCarModels[i];
		if(CModelInfo::IsCarModel(mi) && !CStreaming::HasModelLoaded(mi))
			CStreaming::RequestModel(mi, STREAMFLAGS_DEPENDENCY);
	}
}

static bool
IsCivilianPedModel(int32 mi)
{
	for(int i = 0; i < EVENT_CROWD_CIVILIAN_MODELS; i++)
		if(aCivilianPedModels[i] == mi)
			return true;
	return false;
}

static int32
PickLoadedPedModel(bool forceCivilian = false)
{	// 25% of every beach spawn is a city pedestrian. The other 75% stay in the
	// swimwear set. If the preferred set has not streamed in, fall back to the
	// other one instead of leaving the beach empty. City crowd records always
	// use the civilian set.
	bool civilian = forceCivilian ||
		CGeneral::GetRandomNumber() % 100 < EVENT_CROWD_CIVILIAN_CHANCE;
	for(int pass = 0; pass < 2; pass++){
		const int32 *list = civilian ? aCivilianPedModels : aBeachPedModels;
		int32 count = civilian ? EVENT_CROWD_CIVILIAN_MODELS : EVENT_CROWD_SWIM_MODELS;
		int32 start = CGeneral::GetRandomNumber() % count;
		for(int i = 0; i < count; i++){
			int32 mi = list[(start + i) % count];
			if(!CStreaming::HasModelLoaded(mi))
				continue;
			CPedModelInfo *info = (CPedModelInfo*)CModelInfo::GetModelInfo(mi);
			if(info == nil)
				continue;
			if(info->m_pedType != PEDTYPE_CIVMALE && info->m_pedType != PEDTYPE_CIVFEMALE)
				continue;
			return mi;
		}
		civilian = !civilian;
	}
	return -1;
}

static bool
FindCrowdGround(CVector *pos, bool beach)
{
	CVector probe = *pos;
	if(CPedPlacement::FindZCoorForPed(&probe) && probe.z > 0.4f && probe.z < 60.0f){
		*pos = probe;
		return true;
	}
	if(beach){
		float level;
		if(CWaterLevel::GetGroundLevel(*pos, &level, nil, 30.0f)){
			probe = *pos;
			probe.z = level + 0.7f;
			if(probe.z > 0.4f && probe.z < 60.0f){
				*pos = probe;
				return true;
			}
		}
		// Far sand often has no collision streamed yet; the height fallback above is
		// usually enough. If even that fails, park the visual crowd at beach height and
		// let it settle when the player gets close enough to thaw it.
		probe = *pos;
		probe.z = 1.2f;
		*pos = probe;
		return true;
	}
	return false;
}

static bool
IsOnRoad(const CVector &pos)
{
	CColPoint foundCol;
	CEntity *foundEnt = nil;
	CWorld::ProcessVerticalLine(pos + CVector(0.0f, 0.0f, 2.0f), pos.z - 2.0f,
		foundCol, foundEnt, true, false, false, false, false, false, nil);
	return foundEnt != nil && foundCol.surfaceB == SURFACE_TARMAC;
}

static bool
PickBeachPoint(CVector *out)
{
	for(int i = 0; i < 12; i++){
		const SEventRect &r = aBeachRects[CGeneral::GetRandomNumber() % ARRAY_SIZE(aBeachRects)];
		CVector p(
			r.minX + CGeneral::GetRandomNumberInRange(0.0f, 1.0f) * (r.maxX - r.minX),
			r.minY + CGeneral::GetRandomNumberInRange(0.0f, 1.0f) * (r.maxY - r.minY),
			100.0f);
		if(!PointInSand(p))
			continue;
		float dist = (p - ms_vecPlayerPos).Magnitude2D();
		if(dist < 12.0f || dist > EVENT_CROWD_SPAWN_RADIUS)
			continue;
		*out = p;
		return true;
	}
	return false;
}

static bool
PickStreetPoint(CVector *out)
{
	// Street peds belong on pavements all over the East Island, not just the
	// Ocean Drive corridor. ms_aCitySpots is the same pavement set the city
	// crowd uses.
	for(int i = 0; i < 16; i++){
		CVector p;
		if(!PickCitySpot(&p))
			return false;
		if((p - ms_vecPlayerPos).Magnitude2D() > EVENT_STREET_SPAWN_RADIUS)
			continue;
		*out = p;
		return true;
	}
	return false;
}

// Roadside group centres use the pavement spots too, so groups show up outside
// every hotel and shop on the island instead of only along OCEAND1.
static bool
PickStreetGroupPointForSide(CVector *out)
{
	for(int i = 0; i < 24; i++){
		CVector p;
		if(!PickCitySpot(&p))
			return false;
		float dist = (p - ms_vecPlayerPos).Magnitude2D();
		if(dist < EVENT_STREET_GROUP_MIN_DIST || dist > EVENT_STREET_GROUP_MAX_DIST)
			continue;
		if(!FindCrowdGround(&p, false))
			continue;
		if(IsOnRoad(p))
			continue;
		if(!CPedPlacement::IsPositionClearForPed(p, EVENT_GROUP_CENTER_CLEAR))
			continue;
		*out = p;
		return true;
	}
	return false;
}

static bool
PickStreetGroupPoint(CVector *out)
{
	for(int attempt = 0; attempt < 3; attempt++)
		if(PickStreetGroupPointForSide(out))
			return true;
	return false;
}

static bool
GroupCenterTooClose(const CVector &center, const CVector *history, float minDist)
{
	for(int i = 0; i < EVENT_GROUP_HISTORY; i++){
		if(history[i].x == 0.0f && history[i].y == 0.0f)
			continue;
		if((center - history[i]).Magnitude2D() < minDist)
			return true;
	}
	return false;
}

static void
RememberGroupCenter(CVector *history, int32 *index, const CVector &center)
{
	history[*index] = center;
	*index = (*index + 1) % EVENT_GROUP_HISTORY;
}

// The sunbathe wait state plays ASSOCGRP_SUNBATHE/ANIM_SUNBATHE_IDLE (the lying
// loop from sunbathe.ifp), disables the self get-up timer and keeps the ped in
// place. Sunbathers stay full models: at most EVENT_CROWD_SUNBATHER_MAX of them
// within EVENT_CROWD_SUNBATHER_RADIUS, and none beyond that radius.
static void
MakeSunbather(CPed *ped)
{
	float heading = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
	ped->SetHeading(heading);
	ped->bCanGiveUpSunbathing = false;
	ped->bEventSunbathe = true;
	ped->SetWaitState(WAITSTATE_SUN_BATHE_IDLE, nil);
}

static void
MakeIdleStanding(CPed *ped)
{
	ped->bKindaStayInSamePlace = true;
	ped->SetPedState(PED_UNKNOWN);
}

static void
MakeLookAbout(CPed *ped)
{
	ped->bKindaStayInSamePlace = true;
	ped->SetWaitState(WAITSTATE_LOOK_ABOUT, nil);
}

static void
MakeWanderer(CPed *ped)
{
	ped->SetWanderPath(CGeneral::GetRandomNumberInRange(0, 8));
}

// CPed keeps its own rotation state; setting only the matrix lets the next AI
// orientation update snap the ped back to heading 0 (this made every full
// sunbather lie in the same direction).
static void
SetCrowdPedHeading(CPed *ped, float heading)
{
	ped->SetHeading(heading);
	ped->m_fRotationCur = heading;
	ped->m_fRotationDest = heading;
}

static CPed *
SpawnOnePed(int32 mi, const CVector &pos, bool beach)
{
	CPedModelInfo *info = (CPedModelInfo*)CModelInfo::GetModelInfo(mi);
	if(info == nil)
		return nil;
	CPed *ped = CPopulation::AddPed(info->m_pedType, mi, pos);
	if(ped == nil)
		return nil;
	if(ped->GetClump())
		CVisibilityPlugins::SetClumpAlpha(ped->GetClump(), 255);
	if(beach)
		ms_nBeachPeds++;
	else
		ms_nStreetPeds++;
	return ped;
}

// Give one group member a weapon. The model has to be resident first: otherwise
// GiveDelayedWeapon parks the request and SetCurrentWeapon has nothing to put
// in the ped's hand, leaving an invisible gun until the streamer catches up.
static void
ArmCrowdPed(CPed *ped)
{
	if(ped == nil)
		return;
	int32 i = CGeneral::GetRandomNumber() % ARRAY_SIZE(aCrowdWeapons);
	eWeaponType weapon = aCrowdWeapons[i];
	CWeaponInfo *info = CWeaponInfo::GetWeaponInfo(weapon);
	if(info == nil)
		return;
	if(info->m_nModelId >= 0 && !CStreaming::HasModelLoaded(info->m_nModelId))
		return;
	ped->GiveDelayedWeapon(weapon, aCrowdWeaponAmmo[i]);
	ped->SetCurrentWeapon(weapon);
}

static bool
SpawnCrowdPed(bool beach)
{
	CVector pos;
	if(beach ? !PickBeachPoint(&pos) : !PickStreetPoint(&pos))
		return false;
	if(!FindCrowdGround(&pos, beach))
		return false;
	if(!beach && IsOnRoad(pos))
		return false;
	if(!CPedPlacement::IsPositionClearForPed(pos))
		return false;

	int32 mi = PickLoadedPedModel();
	if(mi < 0)
		return false;
	CPed *ped = SpawnOnePed(mi, pos, beach);
	if(ped == nil)
		return false;

	if(beach){
		int32 roll = CGeneral::GetRandomNumber() % 100;
		if(roll < 45){
			// City clothes on a towel look wrong; only swimwear models lie down.
			if(!IsCivilianPedModel(mi) &&
			   CountSunbathersNearPlayer(EVENT_CROWD_SUNBATHER_RADIUS) < EVENT_CROWD_SUNBATHER_MAX)
				MakeSunbather(ped);
			else
				MakeWanderer(ped);
		}else if(roll < 70)
			MakeWanderer(ped);
		else if(roll < 85)
			MakeLookAbout(ped);
		else
			MakeIdleStanding(ped);
	}else{
		int32 roll = CGeneral::GetRandomNumber() % 100;
		if(roll < 45)
			MakeWanderer(ped);
		else if(roll < 80)
			MakeLookAbout(ped);
		else
			MakeIdleStanding(ped);
	}
	return true;
}

// Vanilla-style gang/mall circle: 4-6 chat pairs around a centre ped with its own
// idle/sunbathe role. We mirror PlaceGangMembersInCircle but force alpha 255 and
// only link the chat pairs to the leader, so a sunbathing centre keeps its pose.
static int32
SpawnCrowdGroup(bool beach)
{
	CVector center;
	if(beach ? !PickBeachPoint(&center) : !PickStreetGroupPoint(&center))
		return 0;
	if(GroupCenterTooClose(center,
		beach ? ms_aBeachGroupCenters : ms_aStreetGroupCenters,
		beach ? EVENT_BEACH_GROUP_SPACING : EVENT_STREET_GROUP_SPACING))
		return 0;
	if(!FindCrowdGround(&center, beach))
		return 0;
	if(!CPedPlacement::IsPositionClearForPed(center, EVENT_GROUP_CENTER_CLEAR))
		return 0;

	int32 count = EVENT_GROUP_MIN + ((CGeneral::GetRandomNumber() & 1) ? 2 : 0);
	float sector = TWOPI / count;
	float radius = Sqrt(0.5f / (1.0f - Cos(sector))) + 0.55f;
	CPed *created[EVENT_GROUP_MAX] = { nil };
	int32 made = 0;

	for(int i = 0; i < count; i++){
		float angle = (i + CGeneral::GetRandomNumberInRange(-0.15f, 0.15f)) * sector;
		float r = radius + CGeneral::GetRandomNumberInRange(-0.15f, 0.15f) * radius;
		CVector p(center.x + r*Cos(angle), center.y + r*Sin(angle), center.z + 1.0f);
		if(!PointInRegion(p))
			continue;
		if(!FindCrowdGround(&p, beach))
			continue;
		if(!beach && IsOnRoad(p))
			continue;
		int32 mi = PickLoadedPedModel();
		if(mi < 0)
			break;
		CBaseModelInfo *modelInfo = CModelInfo::GetModelInfo(mi);
		if(modelInfo == nil || modelInfo->GetColModel() == nil)
			continue;

		CEntity *obstacles[8] = { nil };
		CPedPlacement::IsPositionClearForPed(p, modelInfo->GetColModel()->boundingSphere.radius,
			ARRAY_SIZE(obstacles), obstacles);
		bool blocked = false;
		for(int m = 0; m < ARRAY_SIZE(obstacles); m++){
			if(obstacles[m] == nil)
				continue;
			bool harmless = false;
			for(int n = 0; n < made; n++)
				if(obstacles[m] == created[n])
					harmless = true;
			if(!harmless){
				blocked = true;
				break;
			}
		}
		if(blocked)
			continue;

		CPed *ped = SpawnOnePed(mi, p, beach);
		if(ped == nil)
			continue;
		created[made++] = ped;
		float facing = CGeneral::GetRadianAngleBetweenPoints(p.x, p.y, center.x, center.y);
		ped->m_fRotationDest = facing;
		ped->m_fRotationCur = facing;
	}

	if(made == 0)
		return 0;
	RememberGroupCenter(beach ? ms_aBeachGroupCenters : ms_aStreetGroupCenters,
		beach ? &ms_nBeachGroupCenterIndex : &ms_nStreetGroupCenterIndex, center);

	if(made < 3){
		for(int i = 0; i < made; i++)
			MakeWanderer(created[i]);
		return made;
	}

	int32 pairCount = made - 1;
	for(int j = 0; j < pairCount/2; j++){
		created[j]->SetChat(created[pairCount-1-j], 600000);
		created[pairCount-1-j]->SetChat(created[j], 600000);
	}
	if(pairCount & 1)
		MakeLookAbout(created[pairCount/2]);

	CPed *centerPed = created[made-1];
	if(beach){
		int32 roll = CGeneral::GetRandomNumber() % 100;
		if(roll < 60){
			if(!IsCivilianPedModel(centerPed->GetModelIndex()) &&
			   CountSunbathersNearPlayer(EVENT_CROWD_SUNBATHER_RADIUS) < EVENT_CROWD_SUNBATHER_MAX)
				MakeSunbather(centerPed);
			else
				MakeIdleStanding(centerPed);
		}else if(roll < 85)
			MakeIdleStanding(centerPed);
		else
			MakeLookAbout(centerPed);
	}else{
		int32 roll = CGeneral::GetRandomNumber() % 100;
		if(roll < 55)
			MakeIdleStanding(centerPed);
		else if(roll < 85)
			MakeLookAbout(centerPed);
		else
			MakeWanderer(centerPed);
	}

	// A small fraction of the group carries weapons. The centre ped is skipped:
	// on the beach it is often the one that lies down, and a sunbather holding a
	// shotgun reads as a bug.
	for(int i = 0; i < made; i++){
		if(created[i] == centerPed)
			continue;
		if(CGeneral::GetRandomNumber() % 100 < EVENT_CROWD_GROUP_WEAPON_CHANCE)
			ArmCrowdPed(created[i]);
	}

	created[0]->bIsLeader = true;
	for(int l = 1; l < pairCount; l++)
		created[l]->SetLeader(created[0]);

	return made;
}

// ---------------------------------------------------------------------------
// 17,000-person East Island crowd: instanced 3D records plus a small number of
// full CPeds near the player. Every record maps to one of 24 real ped models:
// the swimwear set that defines the beach plus city civilians.
// ---------------------------------------------------------------------------

static uint32
CrowdCell(const CVector &pos)
{
	// One cell must stay wider than a chunk's worth of records so a chunk is
	// compact, but the cell grid now spans the whole East Island.
	const float minX = -900.0f, minY = -1900.0f;
	const float cellW = 200.0f, cellH = 380.0f;
	int32 cx = int32((pos.x - minX) / cellW);
	int32 cy = int32((pos.y - minY) / cellH);
	if(cx < 0) cx = 0;
	if(cx > 9) cx = 9;
	if(cy < 0) cy = 0;
	if(cy > 9) cy = 9;
	return cy*10 + cx;
}

// Beach ground height. The sand in this area is not at sea level: the upper beach
// and the dune south of Ocean View rise to 10-20 m, so a fixed fallback buried the
// whole LOD crowd. The grid is sampled from the map collision.
static uint8 ms_aCrowdHeightGrid[CROWD_HEIGHT_GRID*CROWD_HEIGHT_GRID];
static bool ms_bCrowdHeightReady;

static int32
CrowdHexDigit(char c)
{
	if(c >= '0' && c <= '9')
		return c - '0';
	if(c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	if(c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return 0;
}

static void
EnsureCrowdHeightGrid(void)
{
	if(ms_bCrowdHeightReady)
		return;
	for(int j = 0; j < CROWD_HEIGHT_GRID; j++){
		const char *p = aCrowdHeightHex[j];
		for(int i = 0; i < CROWD_HEIGHT_GRID; i++){
			ms_aCrowdHeightGrid[j*CROWD_HEIGHT_GRID + i] =
				uint8((CrowdHexDigit(p[0]) << 4) | CrowdHexDigit(p[1]));
			p += 2;
		}
	}
	ms_bCrowdHeightReady = true;
}

static bool
CrowdHeightAt(float x, float y, float *out)
{
	EnsureCrowdHeightGrid();
	const float stepX = (760.0f - 150.0f) / CROWD_HEIGHT_GRID;
	const float stepY = (-900.0f + 1830.0f) / CROWD_HEIGHT_GRID;
	int32 i = int32((x - 150.0f) / stepX);
	int32 j = int32((y + 1830.0f) / stepY);

	for(int radius = 0; radius <= 2; radius++){
		int32 best = -1;
		int32 bestDist = 1000;
		for(int dj = -radius; dj <= radius; dj++){
			for(int di = -radius; di <= radius; di++){
				int32 adi = di < 0 ? -di : di;
				int32 adj = dj < 0 ? -dj : dj;
				if((adi > adj ? adi : adj) != radius)
					continue;
				int32 ii = i + di;
				int32 jj = j + dj;
				if(ii < 0 || ii >= CROWD_HEIGHT_GRID || jj < 0 || jj >= CROWD_HEIGHT_GRID)
					continue;
				uint8 v = ms_aCrowdHeightGrid[jj*CROWD_HEIGHT_GRID + ii];
				if(v == 255)
					continue;
				int32 d = di*di + dj*dj;
				if(d < bestDist){
					bestDist = d;
					best = v;
				}
			}
		}
		if(best >= 0){
			*out = best * 0.25f - 8.0f;
			return true;
		}
	}
	return false;
}

// ---------------------------------------------------------------------------
// Uneven crowd placement.
//
// Uniform sampling made the sand look like graph paper: every 100 m stretch had
// the same number of people. Instead the records are drawn from cluster centres
// that are themselves jittered by Gaussian noise, and each cluster scatters its
// members with another Gaussian. Cluster weights drawn from |N(0,1)| make a few
// clusters hold most of the crowd while others stay nearly empty, which is how
// people actually spread out around umbrellas and groups.
// ---------------------------------------------------------------------------
static const int32 EVENT_CROWD_CLUSTERS = 128;
static CVector ms_aCrowdClusterPos[EVENT_CROWD_CLUSTERS];
static float ms_aCrowdClusterSigma[EVENT_CROWD_CLUSTERS];
static float ms_aCrowdClusterCum[EVENT_CROWD_CLUSTERS];
static float ms_fCrowdClusterTotal;

static float
CrowdGaussian(void)
{
	// Box-Muller. The guard keeps log() finite when the RNG returns its top value.
	float u1 = CGeneral::GetRandomNumberInRange(0.0001f, 1.0f);
	float u2 = CGeneral::GetRandomNumberInRange(0.0f, 1.0f);
	return Sqrt(-2.0f * logf(u1)) * Cos(TWOPI * u2);
}

static void
GenerateCrowdClusters(void)
{
	float total = 0.0f;
	for(int i = 0; i < EVENT_CROWD_CLUSTERS; i++){
		CVector p(420.0f, -1400.0f, 1.0f);
		bool found = false;
		for(int attempt = 0; attempt < 32 && !found; attempt++){
			const SEventRect &r = aBeachRects[CGeneral::GetRandomNumber() % ARRAY_SIZE(aBeachRects)];
			CVector c(
				r.minX + CGeneral::GetRandomNumberInRange(0.0f, 1.0f) * (r.maxX - r.minX),
				r.minY + CGeneral::GetRandomNumberInRange(0.0f, 1.0f) * (r.maxY - r.minY),
				0.0f);
			// Jitter the centre itself. A regular grid of clusters would still
			// look even no matter how tightly each one packs its members.
			c.x += CrowdGaussian()*35.0f;
			c.y += CrowdGaussian()*45.0f;
			if(!PointInSand(c))
				continue;
			float waterLevel;
			if(CWaterLevel::GetWaterLevel(c, &waterLevel, true))
				continue;
			float groundZ;
			if(!CrowdHeightAt(c.x, c.y, &groundZ))
				continue;
			if(groundZ < 0.3f)
				continue;
			c.z = groundZ;
			p = c;
			found = true;
		}
		ms_aCrowdClusterPos[i] = p;
		// |N(0,1)| has no upper bound, so a handful of clusters get several
		// times the members of a typical one while quiet ones leave gaps.
		float w = 0.2f + Abs(CrowdGaussian());
		// Busy clusters also cover more ground; without this the heaviest ones
		// would stack hundreds of bodies into a few metres of sand.
		ms_aCrowdClusterSigma[i] = 6.0f + w*2.5f;
		if(ms_aCrowdClusterSigma[i] > 20.0f)
			ms_aCrowdClusterSigma[i] = 20.0f;
		total += w;
		ms_aCrowdClusterCum[i] = total;
	}
	ms_fCrowdClusterTotal = total;
}

static int32
PickCrowdCluster(void)
{
	float r = CGeneral::GetRandomNumberInRange(0.0f, 1.0f) * ms_fCrowdClusterTotal;
	int32 lo = 0, hi = EVENT_CROWD_CLUSTERS - 1;
	while(lo < hi){
		int32 mid = (lo + hi) / 2;
		if(r <= ms_aCrowdClusterCum[mid])
			hi = mid;
		else
			lo = mid + 1;
	}
	return lo;
}

static bool
GenerateCrowdPoint(CVector *out)
{
	for(int attempt = 0; attempt < 24; attempt++){
		int32 c = PickCrowdCluster();
		float sigma = ms_aCrowdClusterSigma[c];
		CVector p = ms_aCrowdClusterPos[c];
		p.x += CrowdGaussian()*sigma;
		p.y += CrowdGaussian()*sigma;
		if(!PointInSand(p))
			continue;
		float waterLevel;
		if(CWaterLevel::GetWaterLevel(p, &waterLevel, true))
			continue;
		float groundZ;
		if(!CrowdHeightAt(p.x, p.y, &groundZ))
			continue;
		if(groundZ < 0.3f)
			continue;
		p.z = groundZ;
		*out = p;
		return true;
	}
	return false;
}

// Every pedestrian path node on the East Island is a pavement point. The city
// crowd is built around these instead of random rectangles, which keeps it on
// sidewalks and out of buildings. If the ped graph is missing or tiny, the car
// graph supplies an offset fallback (half a carriageway to the side).
static void
BuildCitySpots(void)
{
	ms_nCitySpots = 0;
	int32 pedLast = Min(ThePaths.m_numPathNodes, int32(NUM_PATHNODES));
	int32 carLast = Min(ThePaths.m_numCarPathNodes, int32(NUM_PATHNODES));
	if(carLast < 0) carLast = 0;
	if(pedLast < carLast) pedLast = carLast;
	for(int i = carLast; i < pedLast && ms_nCitySpots < EVENT_CITY_MAX_SPOTS; i++){
		CPathNode *node = &ThePaths.m_pathNodes[i];
		if(node->bDisabled || node->bWaterPath || node->bBetweenLevels)
			continue;
		CVector p = node->GetPosition();
		if(!PointInEast(p) || p.z < 0.2f || p.z > 80.0f)
			continue;
		ms_aCitySpots[ms_nCitySpots++] = p;
	}
	if(ms_nCitySpots >= EVENT_CROWD_CITY_TOTAL/2)
		return;

	for(int i = 0; i < carLast && ms_nCitySpots < EVENT_CITY_MAX_SPOTS; i++){
		CPathNode *node = &ThePaths.m_pathNodes[i];
		if(node->bDisabled || node->bWaterPath || node->bBetweenLevels || node->numLinks == 0)
			continue;
		CVector p = node->GetPosition();
		if(!PointInEast(p) || p.z < 0.2f || p.z > 80.0f)
			continue;
		int32 link = CGeneral::GetRandomNumber() % node->numLinks;
		int32 conn = node->firstLink + link;
		int32 next = ThePaths.ConnectedNode(conn);
		CVector2D dir = ThePaths.m_pathNodes[next].GetPosition() - p;
		float len = dir.Magnitude();
		if(len < 1.0f)
			continue;
		dir.x /= len;
		dir.y /= len;
		float half = 5.0f;
		int32 connId = ThePaths.m_carPathConnections[conn];
		if(connId >= 0 && connId < ThePaths.m_numCarPathLinks){
			CCarPathLink &cl = ThePaths.m_carPathLinks[connId];
			int32 lanes = cl.numLeftLanes + cl.numRightLanes;
			if(lanes > 0)
				half = Max(4.0f, lanes*LANE_WIDTH*0.5f);
		}
		float side = (CGeneral::GetRandomNumber() & 1) ? 1.0f : -1.0f;
		float offset = (half + 1.6f) * side;
		ms_aCitySpots[ms_nCitySpots++] = CVector(p.x - dir.y*offset, p.y + dir.x*offset, p.z);
	}
}

static bool
PickCitySpot(CVector *out)
{
	if(ms_nCitySpots <= 0)
		return false;
	// Scatter around the node so a pavement does not look like a row of statues.
	// Keep the radius below the pavement width: too much jitter pushes people
	// through the shopfronts.
	CVector p = ms_aCitySpots[CGeneral::GetRandomNumber() % ms_nCitySpots];
	float angle = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
	float r = CGeneral::GetRandomNumberInRange(0.25f, 1.6f);
	p.x += Cos(angle)*r;
	p.y += Sin(angle)*r;
	*out = p;
	return true;
}

static void
InitCrowdRecord(SCrowdRecord &rec, const CVector &p)
{
	rec.pos = p;
	rec.home = p;
	rec.ped = nil;
	rec.heading = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
	rec.crossHeading = rec.heading;
	rec.lodVisible = 1;
	rec.grounded = 0;
	rec.chatPartner = -1;
	rec.variant = CGeneral::GetRandomNumber() & 7;
	rec.nextAction = 0;
	rec.actionUntil = 0;
	rec.crossUntil = 0;
	rec.actionKind = CROWD_ACTION_NONE;
	rec.lodDrawn = 0;
	rec.interactUntil = 0;
	rec.hiddenUntil = 0;
	rec.corpseSince = 0;
	rec.interactPromoted = 0;
	rec.blastActive = 0;
	rec.blastStarted = 0;
	rec.blastOrigin = rec.blastVelocity = CVector(0.0f, 0.0f, 0.0f);
	rec.blastGroundZ = rec.blastFlightTime = rec.blastTilt = 0.0f;
}

static void
GenerateBeachRecords(SCrowdRecord *recs, int32 start, int32 end)
{
	int32 count = start;
	int32 pendingChat = -1;
	int32 attempts = 0;

	while(count < end && attempts < (end - start) * 40){
		attempts++;
		CVector p;
		bool partner = pendingChat >= 0;

		if(partner){
			SCrowdRecord &other = recs[pendingChat];
			float angle = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
			float r = CGeneral::GetRandomNumberInRange(0.7f, 1.6f);
			p = CVector(other.pos.x + Cos(angle)*r, other.pos.y + Sin(angle)*r, 100.0f);
			if(!PointInSand(p)){
				recs[pendingChat].role = CROWD_LOOK;
				pendingChat = -1;
				continue;
			}
		}else{
			// Cluster centre plus Gaussian scatter: dense pockets and quiet
			// stretches instead of an even sprinkle over the whole sand.
			if(!GenerateCrowdPoint(&p))
				continue;
		}

		float waterLevel;
		if(CWaterLevel::GetWaterLevel(p, &waterLevel, true))
			continue;
		float groundZ;
		if(!CrowdHeightAt(p.x, p.y, &groundZ))
			continue;
		if(groundZ < 0.3f)
			continue;
		p.z = groundZ;

		SCrowdRecord &rec = recs[count];
		InitCrowdRecord(rec, p);

		if(partner){
			SCrowdRecord &other = recs[pendingChat];
			other.chatPartner = count;
			rec.chatPartner = pendingChat;
			other.heading = CGeneral::GetRadianAngleBetweenPoints(p.x, p.y, other.pos.x, other.pos.y);
			rec.heading = CGeneral::GetRadianAngleBetweenPoints(other.pos.x, other.pos.y, p.x, p.y);
			other.role = CROWD_CHAT;
			rec.role = CROWD_CHAT;
			pendingChat = -1;
		}else{
			int32 roll = CGeneral::GetRandomNumber() % 100;
			// 20% walking, 70% standing (idle or talking), 10% something else
			// (looking around, lying down). The old mix was 48% walking, which
			// turned the beach into a treadmill and made the missing idle clip
			// obvious: those people were shuffling through a walk cycle.
			if(roll < 20)
				rec.role = CROWD_WANDER;
			else if(roll < 50)
				rec.role = CROWD_IDLE;
			else if(roll < 90){
				rec.role = CROWD_CHAT;
				pendingChat = count;
			}else if(roll < 99)
				rec.role = CROWD_LOOK;
			else
				rec.role = CROWD_SUNBATHE;
		}
		// A quarter of the crowd wears city clothes. Sunbathers stay in the
		// swimwear set: a business suit lying on a towel looks wrong.
		if(rec.role != CROWD_SUNBATHE &&
		   CGeneral::GetRandomNumber() % 100 < EVENT_CROWD_CIVILIAN_CHANCE)
			rec.variant |= CROWD_VARIANT_CIVILIAN;
		count++;
	}

	if(pendingChat >= 0)
		recs[pendingChat].role = CROWD_LOOK;

	while(count < end){
		recs[count] = recs[count > start ? count-1 : start];
		count++;
	}
}

static void
GenerateCityRecords(SCrowdRecord *recs, int32 start, int32 end)
{
	int32 count = start;
	int32 pendingChat = -1;
	int32 attempts = 0;

	while(count < end && attempts < (end - start) * 20){
		attempts++;
		CVector p;
		bool partner = pendingChat >= 0;

		if(partner){
			SCrowdRecord &other = recs[pendingChat];
			float angle = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
			float r = CGeneral::GetRandomNumberInRange(0.7f, 1.6f);
			p = CVector(other.pos.x + Cos(angle)*r, other.pos.y + Sin(angle)*r, other.pos.z);
		}else{
			if(!PickCitySpot(&p))
				break;
		}

		SCrowdRecord &rec = recs[count];
		InitCrowdRecord(rec, p);
		rec.variant |= CROWD_VARIANT_CIVILIAN | CROWD_VARIANT_CITY;

		if(partner){
			SCrowdRecord &other = recs[pendingChat];
			other.chatPartner = count;
			rec.chatPartner = pendingChat;
			other.heading = CGeneral::GetRadianAngleBetweenPoints(p.x, p.y, other.pos.x, other.pos.y);
			rec.heading = CGeneral::GetRadianAngleBetweenPoints(other.pos.x, other.pos.y, p.x, p.y);
			other.role = CROWD_CHAT;
			rec.role = CROWD_CHAT;
			pendingChat = -1;
		}else{
			int32 roll = CGeneral::GetRandomNumber() % 100;
			if(roll < 30)
				rec.role = CROWD_WANDER;
			else if(roll < 58)
				rec.role = CROWD_IDLE;
			else if(roll < 88){
				rec.role = CROWD_CHAT;
				pendingChat = count;
			}else
				rec.role = CROWD_LOOK;
			// A third of the city walkers jaywalk: their walk step ignores the
			// pavement direction and crosses the carriageway back and forth.
			if(rec.role == CROWD_WANDER && CGeneral::GetRandomNumber() % 100 < 33)
				rec.variant |= CROWD_VARIANT_JAYWALK;
		}
		count++;
	}

	if(pendingChat >= 0)
		recs[pendingChat].role = CROWD_LOOK;

	// Path data missing: duplicate an existing city record instead of leaving a
	// zeroed one at the origin.
	while(count < end){
		recs[count] = recs[start];
		recs[count].chatPartner = -1;
		recs[count].role = CROWD_IDLE;
		count++;
	}
}

static void
GenerateCrowdRecords(void)
{
	static SCrowdRecord genRecords[EVENT_CROWD_TOTAL];
	static int32 order[EVENT_CROWD_TOTAL];
	static int32 oldToNew[EVENT_CROWD_TOTAL];

	GenerateCrowdClusters();
	BuildCitySpots();
	GenerateBeachRecords(genRecords, 0, EVENT_CROWD_BEACH_TOTAL);
	if(ms_nCitySpots > 0)
		GenerateCityRecords(genRecords, EVENT_CROWD_BEACH_TOTAL, EVENT_CROWD_TOTAL);
	else
		// No path data at all: the whole record set stays on the sand instead of
		// placing a zeroed record at the origin.
		GenerateBeachRecords(genRecords, EVENT_CROWD_BEACH_TOTAL, EVENT_CROWD_TOTAL);

	// Sort by coarse cell so a chunk holds a compact part of the island.
	for(int i = 0; i < EVENT_CROWD_TOTAL; i++)
		order[i] = i;
	std::sort(order, order + EVENT_CROWD_TOTAL, [](int32 a, int32 b){
		return CrowdCell(genRecords[a].pos) < CrowdCell(genRecords[b].pos);
	});
	for(int i = 0; i < EVENT_CROWD_TOTAL; i++)
		oldToNew[order[i]] = i;
	for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
		ms_aCrowdRecords[i] = genRecords[order[i]];
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(rec.chatPartner >= 0)
			rec.chatPartner = oldToNew[rec.chatPartner];
	}
}

// Stable per-record pick for the civilian half of the model table. A plain
// index hash is enough because the choice must never change between frames:
// the instanced mesh and the CPed promoted later have to be the same model.
static int32
CrowdCivilianSlot(int32 index)
{
	uint32 h = uint32(index) * 2654435761u;
	return int32((h >> 16) % uint32(EVENT_CROWD_CIVILIAN_MODELS));
}

static int32
CrowdModelOf(const SCrowdRecord &rec, int32 index)
{
	if(rec.variant & CROWD_VARIANT_CIVILIAN)
		return EVENT_CROWD_SWIM_MODELS + CrowdCivilianSlot(index);
	return ChunkModelSlot(index / EVENT_CROWD_CHUNK_SIZE, rec.variant & (EVENT_CROWD_MATERIALS-1));
}

static void
EnsureCrowdGenerated(void)
{
	if(ms_bCrowdGenerated)
		return;
	GenerateCrowdRecords();
	ms_bCrowdGenerated = true;

	int32 sunbathe = 0, chat = 0, civilian = 0, city = 0, jaywalk = 0;
	float minZ = 100000.0f, maxZ = -100000.0f;
	for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
		if(ms_aCrowdRecords[i].role == CROWD_SUNBATHE)
			sunbathe++;
		else if(ms_aCrowdRecords[i].role == CROWD_CHAT)
			chat++;
		if(ms_aCrowdRecords[i].variant & CROWD_VARIANT_CIVILIAN)
			civilian++;
		if(ms_aCrowdRecords[i].variant & CROWD_VARIANT_CITY)
			city++;
		if(ms_aCrowdRecords[i].variant & CROWD_VARIANT_JAYWALK)
			jaywalk++;
		float z = ms_aCrowdRecords[i].pos.z;
		if(z < minZ) minZ = z;
		if(z > maxZ) maxZ = z;
	}
	FILE *f = OpenEventLog();
	if(f){
		fprintf(f, "[beach-event] crowd built total=%d beach=%d city=%d spots=%d fulltarget=%d sunbathe=%d chat=%d civilian=%d jaywalk=%d z=%.1f..%.1f paths=%d/%d\n",
			EVENT_CROWD_TOTAL, EVENT_CROWD_BEACH_TOTAL, EVENT_CROWD_CITY_TOTAL, ms_nCitySpots,
			ms_nCrowdFullTarget, sunbathe, chat, civilian, jaywalk, minZ, maxZ,
			ThePaths.m_numCarPathNodes, ThePaths.m_numPathNodes);
		fclose(f);
	}
}

// Drives the VAT bake, one model per tick. The old atlas capture lived here too
// and is gone, so this is now the only thing the crowd needs from the asset
// pipeline: the records themselves are pure CPU data.
static void
UpdateCrowdVatBake(uint32 now)
{
	// Keep the bake away from the first seconds of gameplay: the world is still
	// streaming and the ped models are not resident yet.
	static uint32 firstTry;
	if(firstTry == 0){
		firstTry = now;
		return;
	}
	if(now - firstTry < 4000)
		return;

	// Periodic census: when the crowd stays empty, this says whether the models
	// ever became resident and whether the bake keeps failing.
	static uint32 lastReport;
	if(now - lastReport >= 5000){
		lastReport = now;
		int32 loaded = 0;
		for(int i = 0; i < EVENT_CROWD_MODELS; i++)
			if(CStreaming::HasModelLoaded(aCrowdPedModels[i]))
				loaded++;
		CrowdLog("bake: total=%d loaded=%d/%d", CrowdVat::GetNumModels(), loaded,
			int(EVENT_CROWD_MODELS));
	}

	for(int slot = 0; slot < EVENT_CROWD_MODELS; slot++){
		if(CrowdVat::GetModel(slot))
			continue;
		if(!CStreaming::HasModelLoaded(aCrowdPedModels[slot]))
			continue;
		bool ok = CrowdVat::BakeSlot(slot, aCrowdPedModels[slot]);
		if(!ok){
			static bool warned[EVENT_CROWD_MODELS];
			if(!warned[slot]){
				warned[slot] = true;
				CrowdLog("bake: slot %d model %d failed (total=%d)", slot,
					aCrowdPedModels[slot], CrowdVat::GetNumModels());
			}
		}else{
			static int32 baked = 0;
			baked++;
			if(baked >= EVENT_CROWD_MODELS)
				CrowdVat::LogSummary();
		}
		break;
	}
}

static bool
CrowdPedIsStale(CPed *ped, const SCrowdRecord &rec)
{
	CPedPool *pool = CPools::GetPedPool();
	if(!pool->IsValidEntry(ped))
		return true;
	if(!ped->bEventCrowd)
		return true;
	if(ped->IsPlayer() || ped->bInVehicle || ped->DyingOrDead())
		return true;
	if((ped->GetPosition() - rec.pos).Magnitude2D() > 200.0f)
		return true;
	return false;
}

static void
ForgetFrozenPed(CPed *ped)
{
	for(int i = 0; i < EVENT_MAX_FROZEN_PEDS; i++)
		if(ms_apFrozenPeds[i] == ped)
			ms_apFrozenPeds[i] = nil;
}

static bool
CrowdRecordPinned(const SCrowdRecord &rec, uint32 now)
{
	return (rec.interactUntil != 0 && now < rec.interactUntil) ||
		(rec.ped != nil && CPools::GetPedPool()->IsValidEntry(rec.ped) && CNuclearBomb::IsLaunched(rec.ped));
}

static bool
CrowdRecordHidden(const SCrowdRecord &rec, uint32 now)
{
	return rec.hiddenUntil != 0 && now < rec.hiddenUntil;
}

// The player's aim and seek targets are raw pointers in the game code. Removing
// one of these peds here and letting the weapon code dereference it later in the
// frame is a use-after-free, so they are never picked for eviction.
static bool
CrowdPedIsAimedAt(CPed *ped)
{
	CPed *player = FindPlayerPed();
	return player != nil && (ped == player->m_pPointGunAt || ped == player->m_pSeekTarget);
}

static void
PinCrowdPed(CPed *ped, uint32 until)
{
	if(ped == nil)
		return;
	int32 freeSlot = -1;
	int32 oldestSlot = 0;
	for(int i = 0; i < EVENT_CROWD_INTERACT_MAX; i++){
		SPinnedCrowdPed &p = ms_aPinnedCrowdPeds[i];
		if(p.ped == ped){
			p.until = until;
			return;
		}
		if(p.ped == nil && freeSlot < 0)
			freeSlot = i;
		if(p.until < ms_aPinnedCrowdPeds[oldestSlot].until)
			oldestSlot = i;
	}
	if(freeSlot < 0){
		// Replace whichever pin expires first. The newest interaction is the
		// one that still needs collision and animation, not a ped hit 10 s ago.
		freeSlot = oldestSlot;
	}
	ms_aPinnedCrowdPeds[freeSlot].ped = ped;
	ms_aPinnedCrowdPeds[freeSlot].until = until;
}

static void
UnpinCrowdPed(CPed *ped)
{
	if(ped == nil)
		return;
	for(int i = 0; i < EVENT_CROWD_INTERACT_MAX; i++){
		if(ms_aPinnedCrowdPeds[i].ped == ped){
			ms_aPinnedCrowdPeds[i].ped = nil;
			ms_aPinnedCrowdPeds[i].until = 0;
		}
	}
}

// A record leaves the interaction group when its pin runs out or the ped goes
// away: from then on it is an ordinary crowd ped and the budget may retire it.
static void
ReleaseInteractionPed(SCrowdRecord &rec)
{
	if(rec.interactPromoted){
		if(ms_nInteractPeds > 0)
			ms_nInteractPeds--;
		rec.interactPromoted = 0;
	}
	rec.interactUntil = 0;
}

static bool
IsPinnedCrowdPed(CPed *ped)
{
	if(ped == nil)
		return false;
	for(int i = 0; i < EVENT_CROWD_INTERACT_MAX; i++)
		if(ms_aPinnedCrowdPeds[i].ped == ped)
			return true;
	return false;
}

static int32
CountPinnedCrowdPeds(uint32 now)
{
	int32 count = 0;
	CPedPool *pool = CPools::GetPedPool();
	for(int i = 0; i < EVENT_CROWD_INTERACT_MAX; i++){
		SPinnedCrowdPed &p = ms_aPinnedCrowdPeds[i];
		if(p.ped == nil)
			continue;
		if(now >= p.until || !pool->IsValidEntry(p.ped)){
			p.ped = nil;
			p.until = 0;
			continue;
		}
		count++;
	}
	return count;
}

static void
DemoteCrowdRecord(int32 index, bool removePed)
{
	SCrowdRecord &rec = ms_aCrowdRecords[index];
	CPed *ped = rec.ped;
	if(ped != nil && CPools::GetPedPool()->IsValidEntry(ped) && CNuclearBomb::IsLaunched(ped))
		return;
	rec.ped = nil;
	rec.lodVisible = 1;
	rec.nextAction = 0;
	rec.actionUntil = 0;
	rec.actionKind = CROWD_ACTION_NONE;
	ReleaseInteractionPed(rec);
	rec.corpseSince = 0;
	UnpinCrowdPed(ped);
	if(ped != nil){
		CPedPool *pool = CPools::GetPedPool();
		bool valid = pool->IsValidEntry(ped);
		bool stale = !valid || CrowdPedIsStale(ped, rec);
		if(valid && !stale){
			// A ped that wandered out of the strip must not drag its record
			// onto the road or into the sea; keep the record where it was.
			const CVector &pedPos = ped->GetPosition();
			if(PointInRegion(pedPos)){
				rec.pos = pedPos;
				rec.pos.z -= FEET_OFFSET;
				rec.grounded = 1;
				// The record now lives where the ped walked to; moving the leash
				// with it stops a demoted city walker from marching back across
				// the island to its original pavement node.
				if(rec.variant & CROWD_VARIANT_CITY)
					rec.home = rec.pos;
				const CVector &fwd = ped->GetForward();
				rec.heading = Atan2(-fwd.x, fwd.y);
			}
			if(rec.chatPartner >= 0){
				SCrowdRecord &other = ms_aCrowdRecords[rec.chatPartner];
				if(other.ped != nil && pool->IsValidEntry(other.ped))
					other.ped->ClearChat();
			}
		}
		// A corpse is stale by every other rule, but it still has to leave the
		// pool when the record is demoted or it stays there forever. Deleting a
		// ped that still sits in a vehicle (or is the player's current aim/seek
		// target) leaves a dangling pointer in the vehicle/weapon code, so those
		// are left to the engine's own population cleanup.
		if(removePed && valid && (!stale || ped->DyingOrDead()) &&
		   !ped->bInVehicle && !CrowdPedIsAimedAt(ped)){
			ForgetFrozenPed(ped);
			CPopulation::RemovePed(ped);
		}
	}
}

static void
DemoteAllCrowd(void)
{
	for(int i = 0; i < EVENT_CROWD_TOTAL; i++)
		if(ms_aCrowdRecords[i].ped != nil)
			DemoteCrowdRecord(i, true);
	ms_nCrowdFull = 0;
	ms_nCrowdVisible = 0;
}

static bool
PromoteCrowdRecord(int32 index)
{
	SCrowdRecord &rec = ms_aCrowdRecords[index];
	if(rec.ped != nil || rec.blastActive)
		return false;
	// A record whose corpse is still being cleaned up must not come back, or a
	// second tourist appears where the body is lying.
	if(CrowdRecordHidden(rec, CTimer::GetTimeInMilliseconds()))
		return false;
	// Promoting a record that is already inside the player makes the new CPed
	// spawn overlapping the player capsule; the physics solver then shoves the
	// player upwards ("walk and suddenly rise, then fall"). The contact pass
	// promotes people at 2.5 m, so only the few that got this close between
	// ticks are skipped. A car is wider, hence the larger margin.
	float minPlayerDist = FindPlayerVehicle() ? 3.5f : 1.5f;
	float pdx = rec.pos.x - ms_vecPlayerPos.x;
	float pdy = rec.pos.y - ms_vecPlayerPos.y;
	if(pdx*pdx + pdy*pdy < minPlayerDist*minPlayerDist)
		return false;

	int32 mi = aCrowdPedModels[CrowdModelOf(rec, index)];
	if(!CStreaming::HasModelLoaded(mi))
		mi = PickLoadedPedModel((rec.variant & CROWD_VARIANT_CITY) != 0);
	if(mi < 0)
		return false;
	CPedModelInfo *info = (CPedModelInfo*)CModelInfo::GetModelInfo(mi);
	if(info == nil)
		return false;

	// rec.pos is the sand surface; CPed origins sit FEET_OFFSET above it.
	CVector pos = rec.pos;
	pos.z += FEET_OFFSET;
	CVector probe = pos;
	if(CPedPlacement::FindZCoorForPed(&probe) && probe.z > 0.4f && probe.z < 60.0f){
		pos = probe;
		rec.pos.z = probe.z - FEET_OFFSET;
		rec.grounded = 1;
	}

	CPed *ped = CPopulation::AddPed(info->m_pedType, mi, pos);
	if(ped == nil)
		return false;
	if(ped->GetClump())
		CVisibilityPlugins::SetClumpAlpha(ped->GetClump(), 255);
	ped->bEventCrowd = true;

	float heading = rec.heading;
	if(rec.role == CROWD_SUNBATHE)
		heading += CGeneral::GetRandomNumberInRange(-0.20f, 0.20f);
	// Chat pairs are the small groups inside the 10,000-record crowd. They get
	// the same 5% weapon chance as the ring groups spawned as full peds, but
	// only once they are promoted (an instance cannot show a weapon).
	bool chatGroup = rec.role == CROWD_CHAT;

	switch(rec.role){
	case CROWD_SUNBATHE:
		MakeSunbather(ped);
		break;
	case CROWD_WANDER:
		MakeWanderer(ped);
		break;
	case CROWD_LOOK:
		MakeLookAbout(ped);
		break;
	case CROWD_IDLE:
		MakeIdleStanding(ped);
		break;
	case CROWD_CHAT:
		if(rec.chatPartner >= 0){
			SCrowdRecord &other = ms_aCrowdRecords[rec.chatPartner];
			if(other.ped != nil && CPools::GetPedPool()->IsValidEntry(other.ped)){
				ped->SetChat(other.ped, 600000);
				other.ped->SetChat(ped, 600000);
				break;
			}
		}
		// No partner yet: behave as a looking idler so the gesture scheduler
		// still gives this ped something to do.
		rec.role = CROWD_LOOK;
		MakeLookAbout(ped);
		break;
	}
	SetCrowdPedHeading(ped, heading);
	if(chatGroup && CGeneral::GetRandomNumber() % 100 < EVENT_CROWD_GROUP_WEAPON_CHANCE)
		ArmCrowdPed(ped);

	rec.ped = ped;
	rec.lodVisible = 0;
	rec.actionKind = CROWD_ACTION_NONE;
	rec.actionUntil = 0;
	// Idle/looking peds should start gesturing soon; walkers keep their stride for
	// a while before a possible run/jump/crouch burst.
	uint32 firstAction = 4000 + CGeneral::GetRandomNumber() % 8000;
	if(rec.role == CROWD_IDLE || rec.role == CROWD_LOOK)
		firstAction = 1000 + CGeneral::GetRandomNumber() % 4000;
	rec.nextAction = CTimer::GetTimeInMilliseconds() + firstAction;
	return true;
}

// A record whose ped died must not reappear where the body fell. Move it to a
// fresh spot, far enough that the replacement never pops into view, and let the
// caller hide it for a few seconds while the corpse is cleaned up.
static bool
RelocateCrowdRecord(int32 index)
{
	SCrowdRecord &rec = ms_aCrowdRecords[index];
	bool city = (rec.variant & CROWD_VARIANT_CITY) != 0;
	for(int attempt = 0; attempt < 64; attempt++){
		CVector p;
		if(city){
			// City records move to another pavement spot, not to the sand.
			if(!PickCitySpot(&p))
				return false;
			if((p - ms_vecPlayerPos).Magnitude2D() < 100.0f)
				continue;
			float waterLevel;
			if(CWaterLevel::GetWaterLevel(p, &waterLevel, true))
				continue;
		}else{
			const SEventRect &r = aBeachRects[CGeneral::GetRandomNumber() % ARRAY_SIZE(aBeachRects)];
			p = CVector(
				r.minX + CGeneral::GetRandomNumberInRange(0.0f, 1.0f) * (r.maxX - r.minX),
				r.minY + CGeneral::GetRandomNumberInRange(0.0f, 1.0f) * (r.maxY - r.minY),
				100.0f);
			if(!PointInSand(p))
				continue;
			if((p - ms_vecPlayerPos).Magnitude2D() < 100.0f)
				continue;
			float waterLevel;
			if(CWaterLevel::GetWaterLevel(p, &waterLevel, true))
				continue;
			float groundZ;
			if(!CrowdHeightAt(p.x, p.y, &groundZ))
				continue;
			if(groundZ < 0.3f)
				continue;
			p.z = groundZ;
		}
		if(rec.chatPartner >= 0){
			SCrowdRecord &other = ms_aCrowdRecords[rec.chatPartner];
			if(other.chatPartner == index)
				other.chatPartner = -1;
			rec.chatPartner = -1;
			if(rec.role == CROWD_CHAT)
				rec.role = CROWD_LOOK;
		}
		rec.pos = p;
		rec.home = p;
		rec.heading = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
		rec.crossHeading = rec.heading;
		rec.crossUntil = 0;
		rec.grounded = 0;
		rec.nextAction = 0;
		rec.actionUntil = 0;
		rec.actionKind = CROWD_ACTION_NONE;
		// Keep the swimwear/civilian/city/jaywalk split; only the look and mirror
		// bits reroll.
		rec.variant = uint8((CGeneral::GetRandomNumber() & 7) |
			(rec.variant & (CROWD_VARIANT_CIVILIAN | CROWD_VARIANT_CITY | CROWD_VARIANT_JAYWALK)));
		return true;
	}
	return false;
}

static void
CrowdBlastPose(const SCrowdRecord &rec, uint32 now, CVector &origin, float &tilt)
{
	float age = float(now - rec.blastStarted)*0.001f;
	float t = Min(age, rec.blastFlightTime);
	origin = rec.blastOrigin + rec.blastVelocity*t;
	origin.z -= 4.905f*t*t;
	if(age >= rec.blastFlightTime)
		origin.z = rec.blastGroundZ + 0.22f;
	tilt = rec.blastTilt + (PI*0.5f - rec.blastTilt)*Min(age/0.35f, 1.0f);
}

static void
UpdateCrowdBlasts(uint32 now)
{
	if(!ms_bCrowdGenerated)
		return;
	int32 retired = 0;
	for(int32 i = 0; i < EVENT_CROWD_TOTAL && retired < EVENT_CROWD_CHANGES_PER_TICK; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(!rec.blastActive || now - rec.blastStarted < 20000 || CrowdRecordHidden(rec, now))
			continue;
		if(RelocateCrowdRecord(i))
			rec.blastActive = 0;
		rec.hiddenUntil = now + EVENT_CROWD_RESPAWN_HIDE_MS;
		retired++;
	}
}

// Free a pool slot when the beach already owns almost all of it. The ped that
// leaves is the one farthest from the player; pinned records are off limits
// because their hit reaction is still playing.
static bool
EvictFarthestCrowdPed(uint32 now)
{
	CPedPool *pool = CPools::GetPedPool();
	int32 best = -1;
	float bestD2 = -1.0f;
	for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(rec.ped == nil || rec.role == CROWD_SUNBATHE || rec.corpseSince != 0 || CrowdRecordPinned(rec, now))
			continue;
		if(!pool->IsValidEntry(rec.ped))
			continue;
		// Never delete what the player's aim or AI target still points at; the
		// game keeps those as raw pointers and would dereference a freed ped.
		if(CrowdPedIsAimedAt(rec.ped))
			continue;
		float d2 = (rec.ped->GetPosition() - ms_vecPlayerPos).MagnitudeSqr();
		if(d2 > bestD2){
			bestD2 = d2;
			best = i;
		}
	}
	if(best < 0)
		return false;
	DemoteCrowdRecord(best, true);
	return true;
}

// Promote one record because a hit is about to land on it. Returns true only
// when a new CPed was actually created; an already-real ped is just re-pinned.
//
// allowEvict is false for calls made from inside the weapon/explosion code:
// those can run while CWorld is iterating its entity lists, and deleting a ped
// there would free a node the iterator is about to follow. Only the contact
// tick, which runs before CWorld::Process, is allowed to retire a distant ped
// to make room.
static bool
TryPromoteForInteraction(int32 index, uint32 now, uint32 pinMs, bool allowEvict)
{
	SCrowdRecord &rec = ms_aCrowdRecords[index];
	if(rec.blastActive || CrowdRecordHidden(rec, now))
		return false;

	CPedPool *pool = CPools::GetPedPool();
	if(rec.ped != nil){
		if(!pool->IsValidEntry(rec.ped)){
			// The game freed the ped between ticks. If it was a corpse, treat
			// this like the census does and move the record away.
			bool wasCorpse = rec.corpseSince != 0;
			rec.ped = nil;
			rec.corpseSince = 0;
			ReleaseInteractionPed(rec);
			if(wasCorpse && RelocateCrowdRecord(index))
				rec.hiddenUntil = now + EVENT_CROWD_RESPAWN_HIDE_MS;
			return false;
		}
		if(rec.ped->DyingOrDead())
			return false;
		// Already real: keep it out of the budget swap for a moment, but it
		// does not consume an interaction slot because no CPed was created.
		rec.interactUntil = now + pinMs;
		PinCrowdPed(rec.ped, rec.interactUntil);
		return false;
	}

	if(pool->GetSize() - pool->GetNoOfUsedSpaces() <= EVENT_CROWD_INTERACT_SLOT_FLOOR){
		if(!allowEvict)
			return false;
		if(!EvictFarthestCrowdPed(now))
			return false;
		if(pool->GetSize() - pool->GetNoOfUsedSpaces() <= 0)
			return false;
	}
	if(ms_nInteractPeds >= EVENT_CROWD_INTERACT_MAX)
		return false;
	if(rec.interactPromoted)
		ReleaseInteractionPed(rec);
	if(!PromoteCrowdRecord(index))
		return false;

	rec.interactUntil = now + pinMs;
	rec.interactPromoted = 1;
	ms_nInteractPeds++;
	PinCrowdPed(rec.ped, rec.interactUntil);
	ms_nCrowdInteracted++;
	return true;
}

static float
SegmentProjection(const CVector &from, const CVector &to, const CVector &p)
{
	CVector d = to - from;
	float len2 = d.MagnitudeSqr();
	if(len2 <= 1e-8f)
		return 0.0f;
	return DotProduct(p - from, d) / len2;
}

// Closest distance between two segments. The crowd figure is modelled as the
// vertical segment through its feet and head, so a shot that passes over a
// crouched or lying body still misses it, and one at chest height hits.
static float
SegmentDistanceSq(const CVector &a0, const CVector &a1, const CVector &b0, const CVector &b1)
{
	CVector d1 = a1 - a0;
	CVector d2 = b1 - b0;
	CVector r = a0 - b0;
	float aa = DotProduct(d1, d1);
	float ee = DotProduct(d2, d2);
	float f = DotProduct(d2, r);
	float s, t;

	if(aa <= 1e-8f && ee <= 1e-8f)
		return r.MagnitudeSqr();

	if(aa <= 1e-8f){
		s = 0.0f;
		t = f / ee;
		t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
	}else{
		float c = DotProduct(d1, r);
		if(ee <= 1e-8f){
			t = 0.0f;
			s = -c / aa;
			s = s < 0.0f ? 0.0f : (s > 1.0f ? 1.0f : s);
		}else{
			float b = DotProduct(d1, d2);
			float denom = aa*ee - b*b;
			s = denom != 0.0f ? (b*f - c*ee) / denom : 0.0f;
			s = s < 0.0f ? 0.0f : (s > 1.0f ? 1.0f : s);
			t = (b*s + f) / ee;
			if(t < 0.0f){
				t = 0.0f;
				s = -c / aa;
				s = s < 0.0f ? 0.0f : (s > 1.0f ? 1.0f : s);
			}else if(t > 1.0f){
				t = 1.0f;
				s = (b - c) / aa;
				s = s < 0.0f ? 0.0f : (s > 1.0f ? 1.0f : s);
			}
		}
	}
	return (a0 + d1*s - (b0 + d2*t)).MagnitudeSqr();
}

struct SCrowdRayCandidate
{
	int32 index;
	float t;
};

// Called by the weapon and bullet code just before its own line-of-sight test.
// The nearest records along the ray are promoted first, which is also the order
// the ray will hit them in. Over-promoting a bystander is harmless; the engine
// still decides what the bullet actually hits.
void
CBeachNightlife::PromoteCrowdAlongRay(const CVector &from, const CVector &to, float radius, int32 maxPromotions)
{
	if(!CrowdInteractionEnabled())
		return;
	if(!ms_bActive || !ms_bCrowdGenerated || maxPromotions <= 0)
		return;

	uint32 now = CTimer::GetTimeInMilliseconds();
	float r2 = radius*radius;
	float minX = Min(from.x, to.x) - radius;
	float maxX = Max(from.x, to.x) + radius;
	float minY = Min(from.y, to.y) - radius;
	float maxY = Max(from.y, to.y) + radius;

	static SCrowdRayCandidate candidates[256];
	int32 count = 0;
	for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(rec.ped != nil || rec.blastActive || CrowdRecordHidden(rec, now))
			continue;
		if(rec.pos.x < minX || rec.pos.x > maxX || rec.pos.y < minY || rec.pos.y > maxY)
			continue;
		CVector feet(rec.pos.x, rec.pos.y, rec.pos.z + 0.15f);
		CVector head(rec.pos.x, rec.pos.y, rec.pos.z + 1.85f);
		if(SegmentDistanceSq(from, to, feet, head) > r2)
			continue;
		if(count >= ARRAY_SIZE(candidates))
			continue;
		candidates[count].index = i;
		candidates[count].t = SegmentProjection(from, to, rec.pos);
		count++;
	}

	std::sort(candidates, candidates + count, [](const SCrowdRayCandidate &a, const SCrowdRayCandidate &b){
		return a.t < b.t;
	});

	int32 promoted = 0;
	for(int i = 0; i < count && promoted < maxPromotions; i++)
		if(TryPromoteForInteraction(candidates[i].index, now, EVENT_CROWD_INTERACT_PIN_MS, false))
			promoted++;
}

// Explosions: everything inside the blast sphere becomes real before the
// damage pass, so it is knocked back, set on fire and killed like any ped.
void
CBeachNightlife::PromoteCrowdInRadius(const CVector &pos, float radius, int32 maxPromotions)
{
	if(!CrowdInteractionEnabled())
		return;
	if(!ms_bActive || !ms_bCrowdGenerated || maxPromotions <= 0)
		return;

	uint32 now = CTimer::GetTimeInMilliseconds();
	float r2 = radius*radius;
	static SCrowdCandidate candidates[256];
	int32 count = 0;
	for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(rec.ped != nil || rec.blastActive || CrowdRecordHidden(rec, now))
			continue;
		float d2 = (rec.pos - pos).MagnitudeSqr();
		if(d2 > r2)
			continue;
		if(count >= ARRAY_SIZE(candidates))
			continue;
		candidates[count].index = i;
		candidates[count].dist2 = d2;
		count++;
	}

	std::sort(candidates, candidates + count, [](const SCrowdCandidate &a, const SCrowdCandidate &b){
		return a.dist2 < b.dist2;
	});

	int32 promoted = 0;
	for(int i = 0; i < count && promoted < maxPromotions; i++)
		if(TryPromoteForInteraction(candidates[i].index, now, EVENT_CROWD_INTERACT_PIN_MS, false))
			promoted++;
}

struct SContactVolume
{
	CVector pos;
	float radius2;
};

// Physical contact. The 400 nearest peds are already real, but a car crosses the
// sand much faster than the 500 ms budget tick and the player can outrun the
// swap tick too. Every 100 ms this promotes the records inside the swept
// volume of the player and of any moving vehicle near the player, before the
// physics step runs, so the game's own collision throws them.
static void
UpdateCrowdContacts(uint32 now)
{
	static uint32 nextTick;
	if(!CrowdInteractionEnabled())
		return;
	if(nextTick != 0 && now < nextTick)
		return;
	nextTick = now + EVENT_CROWD_CONTACT_UPDATE_MS;
	if(!CBeachNightlife::IsActive() || !ms_bCrowdGenerated)
		return;

	SContactVolume volumes[24];
	int32 numVolumes = 0;
	if(FindPlayerVehicle() == nil){
		volumes[numVolumes].pos = ms_vecPlayerPos;
		volumes[numVolumes].radius2 = 2.5f*2.5f;
		numVolumes++;
	}

	CVehiclePool *pool = CPools::GetVehiclePool();
	for(int i = 0; i < pool->GetSize() && numVolumes < ARRAY_SIZE(volumes); i++){
		CVehicle *veh = pool->GetSlot(i);
		if(veh == nil)
			continue;
		const CVector &vp = veh->GetPosition();
		if((vp - ms_vecPlayerPos).Magnitude2D() > 180.0f)
			continue;
		float speed = veh->m_vecMoveSpeed.Magnitude2D();
		if(speed < 2.0f)
			continue;
		float reach = 3.5f + speed*0.30f;
		if(reach > 12.0f)
			reach = 12.0f;
		// Half a second of travel ahead of the bonnet; the physics step that
		// follows this tick will cover the first part of it.
		volumes[numVolumes].pos = vp + CVector(veh->m_vecMoveSpeed.x, veh->m_vecMoveSpeed.y, 0.0f)*0.25f;
		volumes[numVolumes].radius2 = reach*reach;
		numVolumes++;
	}
	if(numVolumes == 0)
		return;

	static SCrowdCandidate candidates[256];
	int32 count = 0;
	for(int i = 0; i < EVENT_CROWD_TOTAL && count < ARRAY_SIZE(candidates); i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(rec.ped != nil || rec.blastActive || CrowdRecordHidden(rec, now))
			continue;
		if((rec.pos - ms_vecPlayerPos).Magnitude2D() > 200.0f)
			continue;
		float best = -1.0f;
		for(int v = 0; v < numVolumes; v++){
			float dz = rec.pos.z - volumes[v].pos.z;
			if(dz < 0.0f) dz = -dz;
			if(dz > 3.0f)
				continue;
			float dx = rec.pos.x - volumes[v].pos.x;
			float dy = rec.pos.y - volumes[v].pos.y;
			float d2 = dx*dx + dy*dy;
			if(d2 <= volumes[v].radius2 && (best < 0.0f || d2 < best))
				best = d2;
		}
		if(best < 0.0f)
			continue;
		candidates[count].index = i;
		candidates[count].dist2 = best;
		count++;
	}

	std::sort(candidates, candidates + count, [](const SCrowdCandidate &a, const SCrowdCandidate &b){
		return a.dist2 < b.dist2;
	});

	int32 promoted = 0;
	for(int i = 0; i < count && promoted < EVENT_CROWD_CONTACT_MAX_PROMOTIONS; i++)
		if(TryPromoteForInteraction(candidates[i].index, now, EVENT_CROWD_INTERACT_CONTACT_PIN_MS, true))
			promoted++;
}

// Counts every sunbather near the player, ours or vanilla, so the "fewer than
// ten lying NPCs within 300 m" rule holds for the beach as a whole.
static int32
CountSunbathersNearPlayer(float radius)
{
	int32 count = 0;
	CPedPool *pool = CPools::GetPedPool();
	for(int i = 0; i < pool->GetSize(); i++){
		CPed *ped = pool->GetSlot(i);
		if(ped == nil || ped->IsPlayer() || ped->DyingOrDead())
			continue;
		if(ped->m_nWaitState != WAITSTATE_SUN_BATHE_IDLE && !ped->bEventSunbathe)
			continue;
		if((ped->GetPosition() - ms_vecPlayerPos).Magnitude2D() <= radius)
			count++;
	}
	return count;
}

// The walkers are simulated in the record layer: each walking record takes a step
// along the sand, so the distant figures move instead of standing still. Full
// models skip this (their AI moves them); on demotion the record picks up the
// ped's position again.
static uint32 ms_aWalkSliceTime[EVENT_CROWD_WALK_SLICES];
static int32 ms_nWalkSlice;

static void
UpdateCrowdWalk(uint32 now)
{
	int32 slice = ms_nWalkSlice;
	ms_nWalkSlice = (ms_nWalkSlice + 1) % EVENT_CROWD_WALK_SLICES;

	uint32 prev = ms_aWalkSliceTime[slice];
	if(prev == 0)
		prev = now;
	// Use the real elapsed time so a slice that missed a frame (alt-tab, streaming
	// hitch) still steps the right distance. Clamp: the first pass and any long
	// stall must not teleport walkers across the beach.
	float dt = float(now - prev) * 0.001f;
	if(dt <= 0.0f || dt > 0.5f)
		dt = EVENT_CROWD_WALK_UPDATE_MS * 0.001f;
	ms_aWalkSliceTime[slice] = now;

	int32 first = EVENT_CROWD_TOTAL * slice / EVENT_CROWD_WALK_SLICES;
	int32 last = EVENT_CROWD_TOTAL * (slice + 1) / EVENT_CROWD_WALK_SLICES;
	for(int i = first; i < last; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(rec.ped != nil || rec.blastActive || rec.role != CROWD_WANDER)
			continue;
		if(CrowdRecordHidden(rec, now))
			continue;
		// Per-record speed. RenderCrowd3D scales the VAT clock by the same hash,
		// otherwise the legs and the ground travel drift apart.
		float animSpeed = 1.0f + float((i*7919) % 1000) * 0.001f;
		float speed = EVENT_CROWD_WALK_BASE_SPEED * animSpeed;

		if(rec.variant & CROWD_VARIANT_CITY){
			float distPlayer = (rec.pos - ms_vecPlayerPos).Magnitude2D();
			bool jay = (rec.variant & CROWD_VARIANT_JAYWALK) != 0;
			float heading = rec.heading;
			if(jay && distPlayer < 160.0f){
				// Re-roll the crossing every few seconds, staggered across frames:
				// the nearest-node search is small but not free, and a hundred
				// jaywalkers must not all run it on the same frame.
				if(now >= rec.crossUntil && ((i + CTimer::GetFrameCounter()) & 3) == 0){
					float roadHeading = rec.heading;
					int32 nodeId = ThePaths.FindNodeClosestToCoors(rec.pos, PATH_CAR, 18.0f);
					if(nodeId >= 0 && ThePaths.m_pathNodes[nodeId].numLinks > 0){
						CPathNode &node = ThePaths.m_pathNodes[nodeId];
						int32 link = CGeneral::GetRandomNumber() % node.numLinks;
						int32 next = ThePaths.ConnectedNode(node.firstLink + link);
						CVector2D d = ThePaths.m_pathNodes[next].GetPosition() - node.GetPosition();
						if(d.MagnitudeSqr() > 0.25f)
							roadHeading = CGeneral::GetRadianAngleBetweenPoints(
								node.GetX(), node.GetY(),
								ThePaths.m_pathNodes[next].GetX(), ThePaths.m_pathNodes[next].GetY());
					}
					float side = (CGeneral::GetRandomNumber() & 1) ? PI*0.5f : -PI*0.5f;
					rec.crossHeading = roadHeading + side;
					while(rec.crossHeading < 0.0f) rec.crossHeading += TWOPI;
					while(rec.crossHeading > TWOPI) rec.crossHeading -= TWOPI;
					rec.crossUntil = now + 5000 + CGeneral::GetRandomNumber() % 7000;
				}
				heading = rec.crossHeading;
			}
			// The instance and any promoted CPed must face the way the record is
			// actually moving, not the direction it was generated with.
			rec.heading = heading;

			float nx = rec.pos.x - Sin(heading)*speed*dt;
			float ny = rec.pos.y + Cos(heading)*speed*dt;
			float leash = jay ? 18.0f : 14.0f;
			float homeDx = nx - rec.home.x;
			float homeDy = ny - rec.home.y;
			bool blocked = homeDx*homeDx + homeDy*homeDy > leash*leash;
			// Real collision is only streamed near the player. Beyond that the
			// path node height is good enough for a distant figure.
			if(!blocked && distPlayer < 140.0f && ((i + CTimer::GetFrameCounter()) & 3) == 0){
				CVector probe(nx, ny, rec.pos.z + FEET_OFFSET);
				if(!CPedPlacement::FindZCoorForPed(&probe) ||
				   Abs(probe.z - FEET_OFFSET - rec.pos.z) > 2.5f)
					blocked = true;
				else {
					rec.pos.z = probe.z - FEET_OFFSET;
					rec.grounded = 1;
				}
			}
			if(blocked){
				// Walk back toward the pavement the record was placed on. Keeping
				// crossUntil alive makes the jaywalk branch above use this heading
				// for a moment instead of instantly re-rolling the same crossing.
				float toHome = CGeneral::GetRadianAngleBetweenPoints(nx, ny, rec.home.x, rec.home.y);
				while(toHome < 0.0f) toHome += TWOPI;
				while(toHome > TWOPI) toHome -= TWOPI;
				rec.crossHeading = toHome;
				rec.crossUntil = now + 1200 + CGeneral::GetRandomNumber() % 1200;
				rec.heading = toHome + CGeneral::GetRandomNumberInRange(-0.4f, 0.4f);
				while(rec.heading < 0.0f) rec.heading += TWOPI;
				while(rec.heading > TWOPI) rec.heading -= TWOPI;
				continue;
			}
			rec.pos.x = nx;
			rec.pos.y = ny;
			continue;
		}

		float nx = rec.pos.x - Sin(rec.heading)*speed*dt;
		float ny = rec.pos.y + Cos(rec.heading)*speed*dt;
		float nz;
		if(!PointInSand(CVector(nx, ny, 0.0f)) || !CrowdHeightAt(nx, ny, &nz)){
			// Turn back into the sand when the step would reach the water or road.
			rec.heading += PI*0.5f + CGeneral::GetRandomNumberInRange(0.0f, PI*0.5f);
			if(rec.heading > TWOPI)
				rec.heading -= TWOPI;
			continue;
		}
		rec.pos.x = nx;
		rec.pos.y = ny;
		rec.pos.z = nz;
	}
}

static void
UpdateBeachCrowd(uint32 now)
{
	EnsureCrowdGenerated();
	if(now < ms_nNextCrowdFullUpdate)
		return;
	ms_nNextCrowdFullUpdate = now + EVENT_CROWD_FULL_UPDATE_MS;

	CPedPool *pool = CPools::GetPedPool();
	int32 freeSlots = pool->GetSize() - pool->GetNoOfUsedSpaces();
	int32 full = 0;
	int32 sunFull = 0;
	int32 demoted = 0;
	int32 promoted = 0;
	int32 farthestFull = -1;
	float farthestD2 = -1.0f;

	for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(rec.ped == nil)
			continue;
		CPed *ped = rec.ped;
		if(pool->IsValidEntry(ped) && CNuclearBomb::IsLaunched(ped)){
			rec.corpseSince = now;
			rec.hiddenUntil = now + EVENT_CROWD_RESPAWN_HIDE_MS;
			if(rec.role == CROWD_SUNBATHE)
				sunFull++;
			else
				full++;
			continue;
		}
		bool wasCorpse = rec.corpseSince != 0;

		// A dead ped is still a valid pool entry and its body lies where the
		// record was promoted. Dropping rec.ped here would draw a standing
		// instance on top of the corpse, so keep the record glued to the body
		// (RenderCrowd3D skips any record that owns a ped) until the game frees
		// the slot. The timeout is a fallback for a corpse the game keeps.
		if(pool->IsValidEntry(ped) && ped->DyingOrDead()){
			if(rec.corpseSince == 0)
				rec.corpseSince = now;
			ReleaseInteractionPed(rec);
			rec.actionKind = CROWD_ACTION_NONE;
			rec.actionUntil = 0;
			UnpinCrowdPed(ped);
			if(now - rec.corpseSince < EVENT_CROWD_CORPSE_TIMEOUT_MS ||
			   CrowdPedIsAimedAt(ped) || ped->bInVehicle)
				continue;
			ForgetFrozenPed(ped);
			CPopulation::RemovePed(ped);
			rec.ped = nil;
			rec.lodVisible = 1;
			rec.corpseSince = 0;
			freeSlots++;
			if(RelocateCrowdRecord(i))
				rec.hiddenUntil = now + EVENT_CROWD_RESPAWN_HIDE_MS;
			continue;
		}

		if(CrowdPedIsStale(ped, rec)){
			rec.ped = nil;
			rec.lodVisible = 1;
			ReleaseInteractionPed(rec);
			rec.actionKind = CROWD_ACTION_NONE;
			rec.actionUntil = 0;
			UnpinCrowdPed(ped);
			if(wasCorpse && RelocateCrowdRecord(i))
				rec.hiddenUntil = now + EVENT_CROWD_RESPAWN_HIDE_MS;
			rec.corpseSince = 0;
			continue;
		}
		rec.corpseSince = 0;

		// The pin ran out. From now on the ped is part of the ordinary 400 and
		// may be demoted by the budget like any other; it also stops counting
		// against the interaction cap.
		if(rec.interactPromoted && !CrowdRecordPinned(rec, now))
			ReleaseInteractionPed(rec);

		float dist = (ped->GetPosition() - ms_vecPlayerPos).Magnitude2D();
		// Sunbathers do not belong to the standing 400-model budget: they stay
		// full models all the way out to 300 m, and past that radius they must
		// not exist at all.
		if(rec.role == CROWD_SUNBATHE){
			if(CrowdRecordPinned(rec, now) ||
			   (dist <= EVENT_CROWD_SUNBATHER_RADIUS && sunFull < EVENT_CROWD_SUNBATHER_MAX)){
				sunFull++;
				continue;
			}
			if(demoted >= EVENT_CROWD_DEMOTES_PER_TICK){
				sunFull++;
				continue;
			}
			DemoteCrowdRecord(i, true);
			freeSlots++;
			demoted++;
			continue;
		}
		// A pinned ped is mid-hit-reaction. Keep it out of the range and budget
		// passes until its pin expires; the swap below must not trade it away.
		if(CrowdRecordPinned(rec, now)){
			full++;
			continue;
		}
		if(dist <= EVENT_CROWD_FULL_KEEP_RADIUS && PointInRegion(ped->GetPosition())){
			full++;
			// Remember the farthest one: if the player walks on while the
			// budget is already full, this is the ped a nearer record replaces.
			// The player's current aim target is excluded (raw pointer in the
			// weapon code, see CrowdPedIsAimedAt).
			if(!CrowdPedIsAimedAt(ped) && dist*dist > farthestD2){
				farthestD2 = dist*dist;
				farthestFull = i;
			}
			continue;
		}
		if(demoted >= EVENT_CROWD_DEMOTES_PER_TICK){
			full++;
			continue;
		}
		DemoteCrowdRecord(i, true);
		freeSlots++;
		demoted++;
	}

	int32 target = ms_nCrowdFullTarget;
	int32 capacity = freeSlots - EVENT_POOL_HEADROOM;
	if(capacity < 0)
		capacity = 0;
	if(target > full + capacity)
		target = full + capacity;
	if(ms_bMemoryLow)
		target = full;

	static SCrowdCandidate candidates[EVENT_CROWD_TOTAL];

	if(full < target && PickLoadedPedModel() < 0)
		target = full;

	if(full < target){
		int32 count = 0;
		for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
			const SCrowdRecord &rec = ms_aCrowdRecords[i];
			if(rec.ped != nil || rec.blastActive || rec.role == CROWD_SUNBATHE || CrowdRecordHidden(rec, now))
				continue;
			float dist = (rec.pos - ms_vecPlayerPos).Magnitude2D();
			if(dist > EVENT_CROWD_FULL_RADIUS)
				continue;
			candidates[count].index = i;
			candidates[count].dist2 = dist*dist;
			count++;
		}
		std::sort(candidates, candidates + count, [](const SCrowdCandidate &a, const SCrowdCandidate &b){
			return a.dist2 < b.dist2;
		});
		for(int i = 0; i < count && full < target && promoted < EVENT_CROWD_CHANGES_PER_TICK; i++){
			if(PromoteCrowdRecord(candidates[i].index)){
				full++;
				promoted++;
				freeSlots--;
			}
		}
	}

	if(full > target){
		int32 count = 0;
		for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
			const SCrowdRecord &rec = ms_aCrowdRecords[i];
			if(rec.ped == nil || rec.role == CROWD_SUNBATHE)
				continue;
			if(CrowdRecordPinned(rec, now) || rec.corpseSince != 0 || CrowdPedIsAimedAt(rec.ped))
				continue;
			candidates[count].index = i;
			float dist = (rec.pos - ms_vecPlayerPos).Magnitude2D();
			candidates[count].dist2 = dist*dist;
			count++;
		}
		std::sort(candidates, candidates + count, [](const SCrowdCandidate &a, const SCrowdCandidate &b){
			return a.dist2 > b.dist2;
		});
		for(int i = 0; i < count && full > target; i++){
			DemoteCrowdRecord(candidates[i].index, true);
			full--;
			freeSlots++;
		}
	}

	// The 400 full models must be the nearest 400 as the player moves, not the
	// 400 that happened to be near the spot where the crowd first filled up.
	// Without this swap a record two metres away stays an instanced mesh with no
	// collision for as long as the old ring keeps 400 peds inside the keep
	// radius, which is exactly "walk up to it and it never becomes a real ped".
	if(full == target && target > 0 && !ms_bMemoryLow && farthestFull >= 0){
		int32 count = 0;
		for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
			const SCrowdRecord &rec = ms_aCrowdRecords[i];
			if(rec.ped != nil || rec.blastActive || rec.role == CROWD_SUNBATHE || CrowdRecordHidden(rec, now))
				continue;
			float dist = (rec.pos - ms_vecPlayerPos).Magnitude2D();
			if(dist > EVENT_CROWD_FULL_RADIUS)
				continue;
			candidates[count].index = i;
			candidates[count].dist2 = dist*dist;
			count++;
		}
		std::sort(candidates, candidates + count, [](const SCrowdCandidate &a, const SCrowdCandidate &b){
			return a.dist2 < b.dist2;
		});
		int32 swaps = 0;
		for(int i = 0; i < count && swaps < EVENT_CROWD_SWAPS_PER_TICK; i++){
			if(sqrtf(candidates[i].dist2) >= sqrtf(farthestD2) - EVENT_CROWD_SWAP_MARGIN)
				break;
			DemoteCrowdRecord(farthestFull, true);
			full--;
			freeSlots++;
			if(!PromoteCrowdRecord(candidates[i].index))
				break;
			full++;
			freeSlots--;
			swaps++;
			// The evicted ped is gone; find the new farthest remaining full ped.
			farthestFull = -1;
			farthestD2 = -1.0f;
			for(int j = 0; j < EVENT_CROWD_TOTAL; j++){
				SCrowdRecord &r = ms_aCrowdRecords[j];
				if(r.ped == nil || r.role == CROWD_SUNBATHE)
					continue;
				if(CrowdRecordPinned(r, now) || r.corpseSince != 0 || CrowdPedIsAimedAt(r.ped))
					continue;
				float dist = (r.ped->GetPosition() - ms_vecPlayerPos).Magnitude2D();
				if(dist > EVENT_CROWD_FULL_KEEP_RADIUS || !PointInRegion(r.ped->GetPosition()))
					continue;
				if(dist*dist > farthestD2){
					farthestD2 = dist*dist;
					farthestFull = j;
				}
			}
			if(farthestFull < 0)
				break;
		}
	}

	// Sunbathing groups: 2-5 full models lying in a row, all inside 300 m, and
	// never more than nine lying NPCs (ours plus vanilla) inside that radius.
	if(!ms_bMemoryLow){
		int32 budget = EVENT_CROWD_SUNBATHER_MAX - CountSunbathersNearPlayer(EVENT_CROWD_SUNBATHER_RADIUS);
		int32 headroom = freeSlots - EVENT_POOL_HEADROOM;
		if(budget >= EVENT_CROWD_SUNBATHER_GROUP_MIN && headroom >= EVENT_CROWD_SUNBATHER_GROUP_MIN){
			int32 count = 0;
			for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
				const SCrowdRecord &rec = ms_aCrowdRecords[i];
				if(rec.ped != nil || rec.role != CROWD_SUNBATHE || CrowdRecordHidden(rec, now))
					continue;
				float dist = (rec.pos - ms_vecPlayerPos).Magnitude2D();
				// Leave room for the row offsets so no member pops in beyond 300 m.
				if(dist < EVENT_CROWD_SUNBATHER_GROUP_MIN_DIST ||
				   dist > EVENT_CROWD_SUNBATHER_RADIUS - EVENT_CROWD_SUNBATHER_GROUP_MAX*EVENT_CROWD_SUNBATHER_GROUP_GAP)
					continue;
				candidates[count].index = i;
				candidates[count].dist2 = dist*dist;
				count++;
			}
			if(count >= EVENT_CROWD_SUNBATHER_GROUP_MIN){
				int32 group = EVENT_CROWD_SUNBATHER_GROUP_MIN
					+ CGeneral::GetRandomNumber() % (EVENT_CROWD_SUNBATHER_GROUP_MAX - EVENT_CROWD_SUNBATHER_GROUP_MIN + 1);
				if(group > budget) group = budget;
				if(group > headroom) group = headroom;
				if(group > count) group = count;
				// Pick a seed, then lay the records nearest to it in a row so the
				// group does not tear records away from the other side of the beach.
				SCrowdRecord &seed = ms_aCrowdRecords[candidates[CGeneral::GetRandomNumber() % count].index];
				float baseX = seed.pos.x;
				float baseY = seed.pos.y;
				float baseZ = seed.pos.z;
				float heading = seed.heading;
				for(int i = 0; i < count; i++){
					const CVector &p = ms_aCrowdRecords[candidates[i].index].pos;
					float dx = p.x - baseX;
					float dy = p.y - baseY;
					candidates[i].dist2 = dx*dx + dy*dy;
				}
				std::sort(candidates, candidates + count, [](const SCrowdCandidate &a, const SCrowdCandidate &b){
					return a.dist2 < b.dist2;
				});
				float rx = Cos(heading);
				float ry = Sin(heading);
				for(int i = 0; i < group && freeSlots > EVENT_POOL_HEADROOM; i++){
					SCrowdRecord &rec = ms_aCrowdRecords[candidates[i].index];
					float offset = (float(i) - 0.5f*(group-1))*EVENT_CROWD_SUNBATHER_GROUP_GAP;
					rec.pos.x = baseX + rx*offset;
					rec.pos.y = baseY + ry*offset;
					rec.pos.z = baseZ;
					rec.heading = heading;
					rec.grounded = 0;
					if(PromoteCrowdRecord(candidates[i].index)){
						sunFull++;
						freeSlots--;
					}
				}
			}
		}
	}

	// The offline height grid is coarse. Walk in from the player and re-probe the
	// nearest ungrounded records against real collision, so the 3D instance's feet
	// and the full CPed that replaces it agree and nothing snaps on promotion.
	int32 refined = 0;
	int32 cand = 0;
	static SCrowdCandidate groundCandidates[EVENT_CROWD_TOTAL];
	for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
		const SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(rec.grounded || rec.ped != nil || rec.blastActive)
			continue;
		float dist = (rec.pos - ms_vecPlayerPos).Magnitude2D();
		if(dist > EVENT_CROWD_GROUND_RADIUS)
			continue;
		groundCandidates[cand].index = i;
		groundCandidates[cand].dist2 = dist*dist;
		cand++;
	}
	std::sort(groundCandidates, groundCandidates + cand,
		[](const SCrowdCandidate &a, const SCrowdCandidate &b){
			return a.dist2 < b.dist2;
		});
	for(int i = 0; i < cand && refined < EVENT_CROWD_REFINE_PER_TICK; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[groundCandidates[i].index];
		CVector probe = rec.pos;
		probe.z += FEET_OFFSET;
		if(!CPedPlacement::FindZCoorForPed(&probe))
			continue;
		if(probe.z < 0.4f || probe.z > 60.0f)
			continue;
		rec.pos.z = probe.z - FEET_OFFSET;
		rec.grounded = 1;
		refined++;
	}

	ms_nCrowdFull = full;
}

// ---------------------------------------------------------------------------
// Full-model action scheduler. Walking and chatting dominate the beach; between
// five and twenty pedestrians inside 100 m run, jog, jump or crouch at once
// (the dedicated joggers count against that budget), and only peds that are
// close and on screen may start one. Each run/jump/crouch burst starts from and
// returns to walking so the motion reads as a pedestrian doing something, not a
// looping stage animation. Every vehicle animation is excluded on purpose.
// ---------------------------------------------------------------------------

static bool
CrowdPedOnScreen(CPed *ped)
{
	if(Scene.camera == nil)
		return true;
	RwSphere sphere;
	sphere.center = ped->GetPosition();
	sphere.radius = 2.0f;
	return Scene.camera->frustumTestSphere(&sphere) != 0;
}

static int32
CountNearbyJoggers(void)
{
	int32 count = 0;
	CPedPool *pool = CPools::GetPedPool();
	for(int i = 0; i < EVENT_RUNNER_TARGET; i++){
		CPed *ped = ms_aEventRunners[i].ped;
		if(ped == nil || !pool->IsValidEntry(ped))
			continue;
		if((ped->GetPosition() - ms_vecPlayerPos).Magnitude2D() <= EVENT_CROWD_ACTION_RADIUS)
			count++;
	}
	return count;
}

// True only for a ped that is close, on screen, idle enough to take an action
// and not already in a run/jump/crouch burst.
static bool
CrowdPedCanAct(const SCrowdRecord &rec)
{
	CPed *ped = rec.ped;
	CPedPool *pool = CPools::GetPedPool();
	if(ped == nil || !pool->IsValidEntry(ped) || ped->DyingOrDead() || ped->bInVehicle)
		return false;
	if(rec.actionKind != CROWD_ACTION_NONE)
		return false;
	if((ped->GetPosition() - ms_vecPlayerPos).Magnitude2D() > EVENT_CROWD_ACTION_RADIUS)
		return false;
	if(ped->m_nPedState == PED_JUMP)
		return false;
	if(!CrowdPedOnScreen(ped))
		return false;
	if(rec.role == CROWD_IDLE || rec.role == CROWD_LOOK)
		return ped->m_nWaitState == WAITSTATE_FALSE || ped->m_nWaitState == WAITSTATE_LOOK_ABOUT;
	if(rec.role == CROWD_WANDER)
		return ped->m_nWaitState == WAITSTATE_FALSE
			&& (ped->m_nPedState == PED_WANDER_PATH || ped->m_nPedState == PED_IDLE);
	return false;
}

static void
StartCrowdGesture(SCrowdRecord &rec, uint32 now)
{
	CPed *ped = rec.ped;
	int32 action = CGeneral::GetRandomNumber() % 100;
	if(action < 20){
		int32 t = 1800 + CGeneral::GetRandomNumber() % 1500;
		ped->SetWaitState(WAITSTATE_PLAYANIM_HANDSUP, &t);
	}else if(action < 45){
		int32 t = 2200 + CGeneral::GetRandomNumber() % 2200;
		ped->SetWaitState(WAITSTATE_PLAYANIM_CHAT, &t);
	}else if(action < 65){
		ped->SetWaitState(WAITSTATE_SURPRISE, nil);
	}else if(action < 80){
		ped->SetWaitState(WAITSTATE_CROSS_ROAD, nil);
	}else if(action < 92){
		ped->SetWaitState(WAITSTATE_DOUBLEBACK, nil);
	}else{
		ped->SetWaitState(WAITSTATE_FINISH_FLEE, nil);
	}
	rec.nextAction = now + EVENT_CROWD_GESTURE_GAP_MIN_MS
		+ CGeneral::GetRandomNumber() % (EVENT_CROWD_GESTURE_GAP_MAX_MS - EVENT_CROWD_GESTURE_GAP_MIN_MS + 1);
}

// Run, jump and crouch all start while the ped is walking and end with the ped
// walking again.
static void
StartCrowdSpecial(SCrowdRecord &rec, uint32 now)
{
	CPed *ped = rec.ped;
	int32 action = CGeneral::GetRandomNumber() % 100;
	if(action < 40){
		// Seek() recomputes the move state from bIsRunning every frame, so both
		// have to change or the run would last a single frame.
		ped->bIsRunning = true;
		ped->SetMoveState(PEDMOVE_RUN);
		ped->SetMoveAnim();
		rec.actionKind = CROWD_ACTION_RUN;
		rec.actionUntil = now + 2500 + CGeneral::GetRandomNumber() % 3500;
	}else if(action < 75){
		ped->SetJump();
		rec.actionKind = CROWD_ACTION_JUMP;
		rec.actionUntil = now + 2500;
	}else{
		ped->SetIdle();
		int32 t = 2200 + CGeneral::GetRandomNumber() % 1800;
		ped->SetWaitState(WAITSTATE_PLAYANIM_DUCK, &t);
		rec.actionKind = CROWD_ACTION_CROUCH;
		rec.actionUntil = now + uint32(t);
	}
	rec.nextAction = now + EVENT_CROWD_ACTION_GAP_MIN_MS
		+ CGeneral::GetRandomNumber() % (EVENT_CROWD_ACTION_GAP_MAX_MS - EVENT_CROWD_ACTION_GAP_MIN_MS + 1);
}

static void
FinishCrowdSpecial(SCrowdRecord &rec)
{
	CPed *ped = rec.ped;
	CPedPool *pool = CPools::GetPedPool();
	if(ped == nil || !pool->IsValidEntry(ped) || ped->DyingOrDead() || ped->bInVehicle){
		rec.actionKind = CROWD_ACTION_NONE;
		return;
	}
	switch(rec.actionKind){
	case CROWD_ACTION_RUN:
		// Rejoin the walk; the wander path itself was never interrupted.
		ped->bIsRunning = false;
		ped->SetMoveState(PEDMOVE_WALK);
		ped->SetMoveAnim();
		rec.actionKind = CROWD_ACTION_NONE;
		break;
	case CROWD_ACTION_JUMP:
		// The engine restores the stored walking state after landing.
		rec.actionKind = CROWD_ACTION_NONE;
		break;
	case CROWD_ACTION_CROUCH:
		// Wait for the duck animation to fade, then pick up a new walk path.
		if(ped->m_nWaitState != WAITSTATE_FALSE)
			return;
		ped->SetWanderPath(CGeneral::GetRandomNumberInRange(0, 8));
		rec.actionKind = CROWD_ACTION_NONE;
		break;
	default:
		rec.actionKind = CROWD_ACTION_NONE;
		break;
	}
}

static void
UpdateCrowdActions(uint32 now)
{
	CPedPool *pool = CPools::GetPedPool();
	int32 specials = 0;
	bool startedSpecial = false;

	// Re-roll the run/jog/jump/crouch target every 12-24 s inside [5, 20].
	static int32 specialTarget;
	static uint32 nextTargetRoll;
	if(specialTarget < EVENT_CROWD_SPECIAL_MIN || now >= nextTargetRoll){
		specialTarget = EVENT_CROWD_SPECIAL_MIN
			+ CGeneral::GetRandomNumber() % (EVENT_CROWD_SPECIAL_MAX - EVENT_CROWD_SPECIAL_MIN + 1);
		nextTargetRoll = now + 12000 + CGeneral::GetRandomNumber() % 12000;
	}

	for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		CPed *ped = rec.ped;
		if(ped == nil)
			continue;
		// The promotion tick clears stale peds every 500 ms; this runs between
		// ticks, so it must not dereference an entry the game already removed.
		if(!pool->IsValidEntry(ped)){
			if(rec.corpseSince != 0){
				RelocateCrowdRecord(i);
				rec.hiddenUntil = now + EVENT_CROWD_RESPAWN_HIDE_MS;
				rec.corpseSince = 0;
			}
			rec.ped = nil;
			rec.lodVisible = 1;
			rec.actionKind = CROWD_ACTION_NONE;
			ReleaseInteractionPed(rec);
			UnpinCrowdPed(ped);
			continue;
		}
		// A corpse keeps the record attached (see UpdateBeachCrowd); it must not
		// be handed a gesture or a run burst while it waits for cleanup.
		if(CNuclearBomb::IsLaunched(ped)){
			rec.corpseSince = now;
			rec.hiddenUntil = now + EVENT_CROWD_RESPAWN_HIDE_MS;
			rec.actionKind = CROWD_ACTION_NONE;
			rec.actionUntil = 0;
			continue;
		}
		if(ped->DyingOrDead()){
			rec.actionKind = CROWD_ACTION_NONE;
			rec.actionUntil = 0;
			continue;
		}

		if(rec.actionKind != CROWD_ACTION_NONE){
			if(now >= rec.actionUntil)
				FinishCrowdSpecial(rec);
			if(rec.actionKind != CROWD_ACTION_NONE &&
			   (rec.ped->GetPosition() - ms_vecPlayerPos).Magnitude2D() <= EVENT_CROWD_ACTION_RADIUS)
				specials++;
		}

		if(now < rec.nextAction)
			continue;

		if(rec.role == CROWD_WANDER){
			// Run/jump/crouch budget for the 100 m around the player. Only one
			// burst starts per sweep so they never trigger in lockstep.
			if(startedSpecial || specials + CountNearbyJoggers() >= specialTarget){
				rec.nextAction = now + 500 + CGeneral::GetRandomNumber() % EVENT_CROWD_SPECIAL_RETRY_MS;
				continue;
			}
			if(!CrowdPedCanAct(rec)){
				rec.nextAction = now + 1500;
				continue;
			}
			StartCrowdSpecial(rec, now);
			specials++;
			startedSpecial = true;
		}else if(rec.role == CROWD_IDLE || rec.role == CROWD_LOOK){
			if(!CrowdPedCanAct(rec)){
				rec.nextAction = now + 1500;
				continue;
			}
			StartCrowdGesture(rec, now);
		}
	}
	ms_nCrowdSpecials = specials;
}

static int32 ms_nCrowd3DDraws;
static uint32 ms_nCrowd3DRetryTick;

// Draws the crowd as instanced 3D meshes. Every record that is not a real CPed
// becomes one 56-byte instance; the vertex shader samples the VAT and does the
// animation, so the per-frame CPU cost is just filling that buffer.
static void
RenderCrowd3D(void)
{
	Crowd3D::BeginFrame();
	uint32 now = CTimer::GetTimeInMilliseconds();
	float nowSec = float(now)*0.001f;

	int32 nPed = 0, nSun = 0, nHidden = 0, nFar = 0, nNoModel = 0, nAdded = 0;

	for(int i = 0; i < EVENT_CROWD_TOTAL; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		CVector origin(rec.pos.x, rec.pos.y, rec.pos.z + FEET_OFFSET);
		float tilt = 0.0f;
		if(rec.blastActive)
			CrowdBlastPose(rec, now, origin, tilt);
		if(rec.ped != nil){ nPed++; continue; }
		// The corpse is still in the world or being cleaned up; drawing the
		// replacement here would put a standing tourist on top of the body.
		if(CrowdRecordHidden(rec, now)){ nHidden++; continue; }
		// City instances only have to supply bodies around the camera, so they are
		// culled at 520 m; the beach keeps the same 800 m draw distance as the rest
		// of the event. Records beyond those radii are inside the fog anyway, and
		// submitting the whole island's 17,000 figures from Vice Point would waste
		// vertex work on people the player cannot see.
		float drawRadius = (rec.variant & CROWD_VARIANT_CITY) ?
			EVENT_CITY_INSTANCE_RADIUS : EVENT_DRAW_DISTANCE;
		if((origin - ms_vecPlayerPos).Magnitude2D() > drawRadius){
			nFar++;
			continue;
		}
		// lodVisible is a billboard-era flag: it goes to 0 while a record owns a
		// real CPed and comes back to 1 on demotion. It carries no meaning for the
		// 3D path, which draws every record that is not a CPed.
		// Sunbathers lie down and the baked strips are all standing cycles, so
		// they keep the full model instead of showing a walker on his back.
		if(rec.role == CROWD_SUNBATHE){ nSun++; continue; }
		int32 slot = CrowdModelOf(rec, i);
		if(CrowdVat::GetModel(slot) == nil){
			// The civilian models need their own bake; until it finishes, draw
			// the swimwear model of this chunk so the person does not vanish.
			slot = ChunkModelSlot(i / EVENT_CROWD_CHUNK_SIZE, rec.variant & (EVENT_CROWD_MATERIALS-1));
			if(CrowdVat::GetModel(slot) == nil){ nNoModel++; continue; }
		}
		// Only walkers use the walk clip and the per-record speed hash; everyone
		// else stands with the idle clip, which is what most of the crowd does.
		bool walking = !rec.blastActive && rec.role == CROWD_WANDER;
		int32 anim = walking ? 0 : 1;
		float animSpeed = walking ? CrowdWalkSpeedScale(i) : 1.0f;
		// Independent phase per record; without it a whole chunk marches in step.
		// Ten seconds of spread also covers the longer idle loop.
		float phase = float((i*137) % 997)*0.01f;
		float scale = 0.94f + float((i*37) % 12)*0.01f;
		float animTime = rec.blastActive ? phase : nowSec*animSpeed + phase;
		Crowd3D::Add(slot, origin, rec.heading, scale, animTime, anim, tilt);
		nAdded++;
	}

	ms_nCrowdVisible = Crowd3D::Flush();
	ms_nCrowd3DDraws = Crowd3D::GetDrawCalls();

	// One-shot skip census: "the beach is empty" is either no instances built or
	// a failed flush, and this says which without attaching a debugger.
	static bool logged;
	if(!logged){
		logged = true;
		printf("[crowd3d] scan: ready=%d vat=%d ped=%d sunbathe=%d hidden=%d far=%d nomodel=%d added=%d flushed=%d\n",
			Crowd3D::IsReady() ? 1 : 0, CrowdVat::GetNumModels(),
			nPed, nSun, nHidden, nFar, nNoModel, nAdded, ms_nCrowdVisible);
	}
}

void
CBeachNightlife::RenderCrowd(void)
{
	int64 renderStart = NowTicks();
	ms_nCrowdVisible = 0;
	if(!ms_bActive){
		ms_fCrowdRenderMs = 0.0f;
		return;
	}

	EnsureCrowdGenerated();

	// The crowd is instanced 3D geometry; there is no billboard path left to fall
	// back to, so an unsupported device simply draws fewer figures.
	//
	// Retry instead of trying once: the first RenderCrowd can land before the
	// device or the shader compiler is ready, and a single failed attempt used to
	// disable the crowd for the rest of the session with no way back.
	if(!Crowd3D::IsReady() && CTimer::GetFrameCounter() >= ms_nCrowd3DRetryTick){
		ms_nCrowd3DRetryTick = CTimer::GetFrameCounter() + 60;
		// Escape hatch: -nocrowd3d skips the renderer entirely, which is the
		// quickest way to tell whether a visual problem involves the crowd at all.
		if(strstr(GetCommandLineA(), "-nocrowd3d") == nil)
			Crowd3D::Init();
	}
	if(Crowd3D::IsReady() && CrowdVat::GetNumModels() > 0){
		RenderCrowd3D();
		ms_fCrowdRenderMs = TicksToMs(NowTicks() - renderStart);
		return;
	}

	// Nothing to draw when the instanced renderer is unavailable; the records and
	// their simulation keep running so the crowd is ready the moment it comes up.
	ms_fCrowdRenderMs = TicksToMs(NowTicks() - renderStart);
}

static bool FreezePed(CPed *ped);
static bool FreezeVehicle(CVehicle *veh);

static bool
IsTrackedFrozenPed(CPed *ped)
{
	for(int i = 0; i < EVENT_MAX_FROZEN_PEDS; i++)
		if(ms_apFrozenPeds[i] == ped)
			return true;
	return false;
}

static bool
IsTrackedFrozenVehicle(CVehicle *veh)
{
	for(int i = 0; i < EVENT_MAX_FROZEN_CARS; i++)
		if(ms_apFrozenVehicles[i] == veh)
			return true;
	return false;
}

static bool
FreezePed(CPed *ped)
{
	if(IsTrackedFrozenPed(ped))
		return true;
	int slot = -1;
	for(int i = 0; i < EVENT_MAX_FROZEN_PEDS; i++)
		if(ms_apFrozenPeds[i] == nil){
			slot = i;
			break;
		}
	if(slot < 0)
		return false;
	ped->RemoveFromMovingList();
	ped->bUsesCollision = false;
	if(ped->GetClump())
		CVisibilityPlugins::SetClumpAlpha(ped->GetClump(), 255);
	ms_apFrozenPeds[slot] = ped;
	return true;
}

static void
ThawPed(CPed *ped)
{
	ped->bUsesCollision = true;
	ped->RemoveFromMovingList();
	ped->AddToMovingList();
}

static bool
FreezeVehicle(CVehicle *veh)
{
	if(IsTrackedFrozenVehicle(veh))
		return true;
	int slot = -1;
	for(int i = 0; i < EVENT_MAX_FROZEN_CARS; i++)
		if(ms_apFrozenVehicles[i] == nil){
			slot = i;
			break;
		}
	if(slot < 0)
		return false;
	veh->RemoveFromMovingList();
	veh->bUsesCollision = false;
	if(veh->GetClump())
		CVisibilityPlugins::SetClumpAlpha(veh->GetClump(), 255);
	ms_apFrozenVehicles[slot] = veh;
	return true;
}

static void
ThawVehicle(CVehicle *veh)
{
	veh->bUsesCollision = true;
	veh->RemoveFromMovingList();
	veh->AddToMovingList();
}

int32
CBeachNightlife::ApplyNuclearBlast(const CVector &pos, float radius, float innerRadius)
{
	if(radius <= 0.0f)
		return 0;
	float r2 = radius*radius;
	float innerR2 = innerRadius > 0.0f ? innerRadius*innerRadius : -1.0f;
	CPedPool *pedPool = CPools::GetPedPool();
	for(int32 i = 0; i < EVENT_MAX_FROZEN_PEDS; i++){
		CPed *ped = ms_apFrozenPeds[i];
		if(ped == nil)
			continue;
		if(!pedPool->IsValidEntry(ped)){
			ms_apFrozenPeds[i] = nil;
			continue;
		}
		if((ped->GetPosition() - pos).MagnitudeSqr() <= r2){
			ThawPed(ped);
			ms_apFrozenPeds[i] = nil;
		}
	}
	CVehiclePool *vehiclePool = CPools::GetVehiclePool();
	for(int32 i = 0; i < EVENT_MAX_FROZEN_CARS; i++){
		CVehicle *veh = ms_apFrozenVehicles[i];
		if(veh == nil)
			continue;
		if(!vehiclePool->IsValidEntry(veh)){
			ms_apFrozenVehicles[i] = nil;
			continue;
		}
		if((veh->GetPosition() - pos).MagnitudeSqr() <= r2){
			ThawVehicle(veh);
			ms_apFrozenVehicles[i] = nil;
		}
	}
	if(!ms_bActive || !ms_bCrowdGenerated || !Crowd3D::IsReady())
		return 0;
	uint32 now = CTimer::GetTimeInMilliseconds();
	int32 hit = 0;
	for(int32 i = 0; i < EVENT_CROWD_TOTAL; i++){
		SCrowdRecord &rec = ms_aCrowdRecords[i];
		if(rec.ped != nil || rec.role == CROWD_SUNBATHE || CrowdRecordHidden(rec, now))
			continue;
		CVector origin(rec.pos.x, rec.pos.y, rec.pos.z + FEET_OFFSET);
		float tilt = 0.0f;
		if(rec.blastActive)
			CrowdBlastPose(rec, now, origin, tilt);
		float drawRadius = (rec.variant & CROWD_VARIANT_CITY) ?
			EVENT_CITY_INSTANCE_RADIUS : EVENT_DRAW_DISTANCE;
		float distanceSqr = (origin - pos).MagnitudeSqr();
		if((origin - ms_vecPlayerPos).Magnitude2D() > drawRadius ||
		   distanceSqr > r2 || distanceSqr < innerR2)
			continue;
		RwSphere sphere;
		sphere.center = origin;
		sphere.radius = 2.0f;
		if(Scene.camera && !Scene.camera->frustumTestSphere(&sphere))
			continue;
		int32 slot = CrowdModelOf(rec, i);
		if(CrowdVat::GetModel(slot) == nil){
			slot = ChunkModelSlot(i / EVENT_CROWD_CHUNK_SIZE, rec.variant & (EVENT_CROWD_MATERIALS-1));
			if(CrowdVat::GetModel(slot) == nil)
				continue;
		}
		CVector outward(origin.x - pos.x, origin.y - pos.y, 0.0f);
		if(outward.MagnitudeSqr() < 0.01f)
			outward = CVector(Cos(rec.heading), Sin(rec.heading), 0.0f);
		outward.Normalise();
		float strength = 1.0f - Min(Sqrt(distanceSqr)/radius, 1.0f);
		rec.blastVelocity = outward*(35.0f + 30.0f*strength);
		rec.blastVelocity.z = 28.0f + 17.0f*strength;
		if(!rec.blastActive)
			rec.blastGroundZ = rec.pos.z;
		rec.blastOrigin = origin;
		rec.blastFlightTime = (rec.blastVelocity.z + Sqrt(rec.blastVelocity.z*rec.blastVelocity.z +
			19.62f*Max(0.0f, origin.z - rec.blastGroundZ - 0.22f)))/9.81f;
		rec.blastTilt = tilt;
		rec.blastStarted = now;
		rec.blastActive = 1;
		rec.actionKind = CROWD_ACTION_NONE;
		rec.actionUntil = rec.crossUntil = 0;
		hit++;
	}
	return hit;
}

static void
ThawAll(void)
{
	CPedPool *pedPool = CPools::GetPedPool();
	for(int i = 0; i < EVENT_MAX_FROZEN_PEDS; i++){
		CPed *ped = ms_apFrozenPeds[i];
		ms_apFrozenPeds[i] = nil;
		if(ped && pedPool->IsValidEntry(ped))
			ThawPed(ped);
	}
	CVehiclePool *vehiclePool = CPools::GetVehiclePool();
	for(int i = 0; i < EVENT_MAX_FROZEN_CARS; i++){
		CVehicle *veh = ms_apFrozenVehicles[i];
		ms_apFrozenVehicles[i] = nil;
		if(veh && vehiclePool->IsValidEntry(veh))
			ThawVehicle(veh);
	}
	ms_nFrozenPeds = ms_nFrozenCars = 0;
}

static bool
IsBeachRunner(CPed *ped)
{
	for(int i = 0; i < EVENT_RUNNER_TARGET; i++)
		if(ms_aEventRunners[i].ped == ped)
			return true;
	return false;
}

// Frozen peds keep whatever pose they had, so freezing a jogger or a jumper in
// the distance leaves a running statue. The action scheduler only starts bursts
// within 100 m; anything still in motion out there is left animated until it
// stops or despawns.
static bool
PedIsPlayingMotion(CPed *ped)
{
	if(ped->m_nPedState == PED_JUMP)
		return true;
	RpClump *clump = ped->GetClump();
	if(clump == nil)
		return false;
	return RpAnimBlendClumpGetAssociation(clump, ANIM_STD_RUN) != nil
		|| RpAnimBlendClumpGetAssociation(clump, ANIM_STD_RUNFAST) != nil
		|| RpAnimBlendClumpGetAssociation(clump, ANIM_STD_JUMP_LAUNCH) != nil;
}

// Far entities inside the strip stay rendered but lose collision/physics. Peds freeze
// at a much shorter range than cars: 500+ beach bodies must not all run their AI.
static void
UpdateFreeze(void)
{
	CPedPool *pedPool = CPools::GetPedPool();
	for(int i = 0; i < EVENT_MAX_FROZEN_PEDS; i++){
		CPed *ped = ms_apFrozenPeds[i];
		if(ped == nil)
			continue;
		if(!pedPool->IsValidEntry(ped)){
			ms_apFrozenPeds[i] = nil;
			continue;
		}
		if(!PedQualifies(ped) || !InKeepRange(ped->GetPosition()) ||
		   (ped->GetPosition() - ms_vecPlayerPos).Magnitude2D() <= EVENT_PED_FREEZE_EXIT){
			ThawPed(ped);
			ms_apFrozenPeds[i] = nil;
		}
	}

	CVehiclePool *vehiclePool = CPools::GetVehiclePool();
	for(int i = 0; i < EVENT_MAX_FROZEN_CARS; i++){
		CVehicle *veh = ms_apFrozenVehicles[i];
		if(veh == nil)
			continue;
		if(!vehiclePool->IsValidEntry(veh)){
			ms_apFrozenVehicles[i] = nil;
			continue;
		}
		if(!VehicleQualifies(veh) || !InKeepRange(veh->GetPosition()) ||
		   (veh->GetPosition() - ms_vecPlayerPos).Magnitude2D() <= EVENT_FREEZE_EXIT){
			ThawVehicle(veh);
			ms_apFrozenVehicles[i] = nil;
		}
	}

	if(!CBeachNightlife::IsActive())
		return;

	for(int i = 0; i < pedPool->GetSize(); i++){
		CPed *ped = pedPool->GetSlot(i);
		if(!PedQualifies(ped) || !InKeepRange(ped->GetPosition()))
			continue;
		float dist = (ped->GetPosition() - ms_vecPlayerPos).Magnitude2D();
		if(dist <= EVENT_PED_FREEZE_ENTER || dist > EVENT_KEEP_RADIUS)
			continue;
		if(IsTrackedFrozenPed(ped))
			continue;
		// A ped the player just shot, blasted or hit with a car must keep its
		// collision and animation until the reaction finishes, even at 150+ m
		// where the rest of the distant crowd is frozen to save frame time.
		if(IsPinnedCrowdPed(ped))
			continue;
		// Sunbathers must keep animating all the way out to 300 m: a frozen ped
		// could be caught midway through lying down. There are at most nine.
		if(ped->bEventSunbathe)
			continue;
		if(IsBeachRunner(ped) || PedIsPlayingMotion(ped))
			continue;
		// Let the ped get its idle/walk pose first; a clump frozen on the same frame it
		// spawns would keep rendering in its bind pose.
		if(ped->GetClump() == nil || RpAnimBlendClumpGetFirstAssociation(ped->GetClump()) == nil)
			continue;
		FreezePed(ped);
	}

	CVehicle *playerVehicle = FindPlayerVehicle();
	for(int i = 0; i < vehiclePool->GetSize(); i++){
		CVehicle *veh = vehiclePool->GetSlot(i);
		if(veh == playerVehicle || !VehicleQualifies(veh) || !InKeepRange(veh->GetPosition()))
			continue;
		float dist = (veh->GetPosition() - ms_vecPlayerPos).Magnitude2D();
		if(dist <= EVENT_FREEZE_ENTER || dist > EVENT_KEEP_RADIUS)
			continue;
		if(IsTrackedFrozenVehicle(veh))
			continue;
		FreezeVehicle(veh);
	}
}

static FILE *
OpenEventLog(void)
{
	return fopen("reVC-beach-event.log", "a");
}

static void
WriteTelemetry(uint32 now)
{
	FILE *f = OpenEventLog();
	if(f == nil)
		return;
	fprintf(f,
		"[beach-event] t=%02d:%02d active=%d inarea=%d | peds area=%d onfoot=%d beach=%d street=%d sunbathe=%d sun300=%d chat=%d special=%d jog=%d jay=%d horn=%d near=%d onscreen=%d drivers=%d | "
		"cars area=%d moving=%d parked=%d near=%d onscreen=%d | crowd=%d/%d full=%d visible=%d spots=%d | frozen ped=%d car=%d | pool free ped=%d car=%d | models=%d/%d carmodels=%d/%d | "
		"stream=%d/%dMB low=%d caps ped=%d car=%d refs=%d | step=%.1fms avg=%.1fms p95=%.1fms sim=%.2fms rdr=%.2fms cap=%d d3d=%d c3d=%d/%d\n",
		CClock::GetHours(), CClock::GetMinutes(),
		CBeachNightlife::IsActive(), CBeachNightlife::IsPlayerInArea(),
		ms_nAreaPeds, ms_nOnFootPeds, ms_nBeachPeds, ms_nStreetPeds,
		ms_nSunbathers, CountSunbathersNearPlayer(EVENT_CROWD_SUNBATHER_RADIUS), ms_nChatters, ms_nCrowdSpecials,
		CountNearbyJoggers(), EVENT_JAYWALKER_TARGET, ms_nHornCount,
		ms_nNearPeds, ms_nOnScreenPeds, ms_nDrivers,
		ms_nAreaCars, ms_nMovingCars, ms_nParkedCars, ms_nNearCars, ms_nOnScreenCars,
		EVENT_CROWD_BEACH_TOTAL, EVENT_CROWD_CITY_TOTAL, ms_nCrowdFull, ms_nCrowdVisible, ms_nCitySpots,
		ms_nFrozenPeds, ms_nFrozenCars,
		ms_nFreePedSlots, ms_nFreeCarSlots,
		ms_nLoadedPedModels, int(EVENT_CROWD_MODELS),
		ms_nLoadedEventCarModels, int(ARRAY_SIZE(aEventCarModels)),
		int(CStreaming::ms_memoryUsed >> 20), int(CStreaming::ms_memoryAvailable >> 20), ms_bMemoryLow,
		ms_bPedSpawnCapped, ms_bCarSpawnCapped, CReferences::GetFreeCount(),
		CTimer::GetTimeStepNonClipped(),
		ms_fFrameMsAvg, ms_fFrameP95, ms_fCrowdSimMs, ms_fCrowdRenderMs, ms_nCrowdFullTarget,
		ms_nCrowd3DDraws, Crowd3D::IsReady() ? 1 : 0, CrowdVat::GetNumModels());
	fflush(f);
	fclose(f);
}

static void
FadeOutEventCrowd(void)
{
	// When the window closes or the player leaves, ambient people and cars in the strip
	// fade out instead of popping. Normal removal rules clean up whatever is left.
	CPedPool *pedPool = CPools::GetPedPool();
	for(int i = 0; i < pedPool->GetSize(); i++){
		CPed *ped = pedPool->GetSlot(i);
		if(!PedQualifies(ped) || !InKeepRange(ped->GetPosition()))
			continue;
		ped->bFadeOut = true;
	}
	CVehicle *playerVehicle = FindPlayerVehicle();
	CVehiclePool *vehiclePool = CPools::GetVehiclePool();
	for(int i = 0; i < vehiclePool->GetSize(); i++){
		CVehicle *veh = vehiclePool->GetSlot(i);
		if(veh == playerVehicle || !VehicleQualifies(veh) || !InKeepRange(veh->GetPosition()))
			continue;
		veh->bFadeOut = true;
	}
}

static void
RemoveBeachRunner(SEventRunner &runner)
{
	if(runner.ped != nil){
		CPedPool *pool = CPools::GetPedPool();
		if(pool->IsValidEntry(runner.ped) && !CNuclearBomb::IsLaunched(runner.ped))
			CPopulation::RemovePed(runner.ped);
		runner.ped = nil;
	}
}

static void
RemoveAllBeachRunners(void)
{
	for(int i = 0; i < EVENT_RUNNER_TARGET; i++)
		RemoveBeachRunner(ms_aEventRunners[i]);
}

static CPed *
SpawnBeachRunner(CVector *outPos)
{
	CVector pos;
	bool found = false;
	for(int i = 0; i < 400; i++){
		const SCrowdRecord &rec = ms_aCrowdRecords[CGeneral::GetRandomNumber() % EVENT_CROWD_TOTAL];
		if(rec.variant & CROWD_VARIANT_CITY)
			continue;
		float dist = (rec.pos - ms_vecPlayerPos).Magnitude2D();
		if(dist < EVENT_RUNNER_MIN_DIST || dist > EVENT_RUNNER_MAX_DIST)
			continue;
		pos = rec.pos;
		found = true;
		break;
	}
	if(!found)
		return nil;
	// Use real collision, not the coarse grid: a CPed origin must be FEET_OFFSET
	// above the ground or the runner renders buried in the sand.
	CVector probe = pos;
	if(!CPedPlacement::FindZCoorForPed(&probe))
		return nil;
	float groundZ = probe.z - FEET_OFFSET;
	if(groundZ < 0.3f)
		return nil;
	pos.z = probe.z;

	int32 mi = PickLoadedPedModel();
	if(mi < 0)
		return nil;
	CPedModelInfo *info = (CPedModelInfo*)CModelInfo::GetModelInfo(mi);
	if(info == nil)
		return nil;
	CPed *ped = CPopulation::AddPed(info->m_pedType, mi, pos);
	if(ped == nil)
		return nil;
	if(ped->GetClump())
		CVisibilityPlugins::SetClumpAlpha(ped->GetClump(), 255);
	ped->bUsesCollision = false;
	CAnimManager::BlendAnimation(ped->GetClump(), ASSOCGRP_STD, ANIM_STD_RUN, 4.0f);
	*outPos = pos;
	return ped;
}

// A handful of joggers cross the sand near the player. They use the game's own
// ped models and run animation; positions are advanced manually so they stay on
// the beach instead of pathfinding into the sea.
static void
UpdateBeachRunners(uint32 now)
{
	if(!CBeachNightlife::IsPlayerInArea()){
		RemoveAllBeachRunners();
		return;
	}

	int32 alive = 0;
	CPedPool *pool = CPools::GetPedPool();
	for(int i = 0; i < EVENT_RUNNER_TARGET; i++){
		SEventRunner &runner = ms_aEventRunners[i];
		if(runner.ped == nil)
			continue;
		if(!pool->IsValidEntry(runner.ped) || runner.ped->m_nPedState == PED_DEAD){
			runner.ped = nil;
			continue;
		}
		if(CNuclearBomb::IsLaunched(runner.ped)){
			alive++;
			continue;
		}
		CVector pedPos = runner.ped->GetPosition();
		if((pedPos - ms_vecPlayerPos).Magnitude2D() > EVENT_RUNNER_DESPAWN_DIST){
			RemoveBeachRunner(runner);
			continue;
		}
		alive++;

		// Re-probe real collision periodically; the grid is only a fallback.
		if(now >= runner.nextGround){
			runner.nextGround = now + 250;
			CVector probe(runner.pos.x, runner.pos.y, runner.groundZ + 1.0f);
			if(CPedPlacement::FindZCoorForPed(&probe) && probe.z > FEET_OFFSET + 0.3f && probe.z < 60.0f)
				runner.groundZ = probe.z - FEET_OFFSET;
		}

		float dt = CTimer::GetTimeStepInSeconds();
		if(dt > 0.1f)
			dt = 0.1f;
		CVector next = runner.pos;
		next.x += -Sin(runner.heading) * EVENT_RUNNER_SPEED * dt;
		next.y += Cos(runner.heading) * EVENT_RUNNER_SPEED * dt;
		if(!PointInSand(next)){
			runner.heading += PI * 0.5f + CGeneral::GetRandomNumberInRange(0.0f, PI * 0.5f);
			if(runner.heading > TWOPI)
				runner.heading -= TWOPI;
			next = runner.pos;
		}else{
			next.z = runner.groundZ + FEET_OFFSET;
			if((next - ms_vecPlayerPos).Magnitude2D() > EVENT_RUNNER_MAX_DIST){
				runner.heading = CGeneral::GetRadianAngleBetweenPoints(
					ms_vecPlayerPos.x, ms_vecPlayerPos.y, next.x, next.y);
				next = runner.pos;
			}
		}
		runner.pos = next;
		runner.ped->SetPosition(next);
		runner.ped->SetMoveState(PEDMOVE_RUN);
		SetCrowdPedHeading(runner.ped, runner.heading);
		if(RpAnimBlendClumpGetAssociation(runner.ped->GetClump(), ANIM_STD_RUN) == nil)
			CAnimManager::BlendAnimation(runner.ped->GetClump(), ASSOCGRP_STD, ANIM_STD_RUN, 4.0f);
	}

	if(alive < EVENT_RUNNER_TARGET && now >= ms_nNextRunnerSpawn){
		ms_nNextRunnerSpawn = now + EVENT_RUNNER_SPAWN_MS;
		CVector pos;
		CPed *ped = SpawnBeachRunner(&pos);
		if(ped){
			for(int i = 0; i < EVENT_RUNNER_TARGET; i++){
				if(ms_aEventRunners[i].ped == nil){
					ms_aEventRunners[i].ped = ped;
					ms_aEventRunners[i].pos = pos;
					ms_aEventRunners[i].heading = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
					ms_aEventRunners[i].groundZ = pos.z - FEET_OFFSET;
					ms_aEventRunners[i].nextGround = now + 250;
					break;
				}
			}
		}
	}
}

// ---------------------------------------------------------------------------
// Roadside parking. A parked car is a normal RANDOM_VEHICLE entity with its
// engine off and no driver: the player can enter it, shoot it, push it or blow
// it up with the stock code. The pointer list only exists so the row can be
// topped back up when one of those things happens.
// ---------------------------------------------------------------------------

static bool
SpawnParkedCar(void)
{
	CVehiclePool *pool = CPools::GetVehiclePool();
	if(pool->GetSize() - pool->GetNoOfUsedSpaces() < EVENT_POOL_HEADROOM)
		return false;
	int32 slot = -1;
	for(int i = 0; i < EVENT_PARKED_CAR_MAX; i++)
		if(ms_apParkedCars[i] == nil){
			slot = i;
			break;
		}
	if(slot < 0)
		return false;

	int32 model = CBeachNightlife::PickEventCarModel();
	if(model < 0 || CModelInfo::IsBikeModel(model))
		return false;

	int32 numCarNodes = Min(ThePaths.m_numCarPathNodes, int32(NUM_PATHNODES));
	if(numCarNodes <= 0)
		return false;

	for(int attempt = 0; attempt < 48; attempt++){
		int32 nodeId = CGeneral::GetRandomNumber() % numCarNodes;
		CPathNode &node = ThePaths.m_pathNodes[nodeId];
		if(node.bDisabled || node.bWaterPath || node.bBetweenLevels || node.numLinks == 0)
			continue;
		CVector nodePos = node.GetPosition();
		float dist = (nodePos - ms_vecPlayerPos).Magnitude2D();
		if(dist < EVENT_PARKED_SPAWN_MIN_DIST || dist > EVENT_PARKED_SPAWN_MAX_DIST)
			continue;
		if(!PointInEast(nodePos))
			continue;

		int32 link = CGeneral::GetRandomNumber() % node.numLinks;
		int32 conn = node.firstLink + link;
		int32 next = ThePaths.ConnectedNode(conn);
		CVector2D dir = ThePaths.m_pathNodes[next].GetPosition() - nodePos;
		float len = dir.Magnitude();
		if(len < 1.0f)
			continue;
		dir.x /= len;
		dir.y /= len;
		float half = 5.0f;
		int32 connId = ThePaths.m_carPathConnections[conn];
		if(connId >= 0 && connId < ThePaths.m_numCarPathLinks){
			CCarPathLink &cl = ThePaths.m_carPathLinks[connId];
			int32 lanes = cl.numLeftLanes + cl.numRightLanes;
			if(lanes > 0)
				half = Max(4.0f, lanes*LANE_WIDTH*0.5f);
		}
		// Park with the wheels just inside the curb, not in the traffic lane.
		float side = (CGeneral::GetRandomNumber() & 1) ? 1.0f : -1.0f;
		float offset = (half + 1.3f) * side;
		CVector pos(nodePos.x - dir.y*offset, nodePos.y + dir.x*offset, nodePos.z);
		if(!PointInEast(pos))
			continue;

		bool found;
		float groundZ = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, pos.z + 3.0f, &found);
		if(!found || Abs(groundZ - pos.z) > 3.0f)
			continue;
		pos.z = groundZ;

		int16 colliding;
		CWorld::FindObjectsKindaColliding(pos, 3.0f, true, &colliding, 2, nil,
			false, true, true, false, false);
		if(colliding)
			continue;
		// Sphere above the road surface so it catches walls and other car bodies
		// but not the road tile itself.
		if(CWorld::TestSphereAgainstWorld(pos + CVector(0.0f, 0.0f, 1.2f), 1.0f, nil,
			true, true, false, false, false, false) != nil)
			continue;

		float heading = CGeneral::GetRadianAngleBetweenPoints(
			nodePos.x, nodePos.y, nodePos.x + dir.x, nodePos.y + dir.y);
		CVehicle *veh = new CAutomobile(model, PARKED_VEHICLE);
		if(veh == nil)
			return false;
		veh->bIsStatic = false;
		veh->bEngineOn = false;
		veh->bLightsOn = false;
		veh->VehicleCreatedBy = RANDOM_VEHICLE;
		pos.z += veh->GetDistanceFromCentreOfMassToBaseOfModel();
		veh->SetPosition(pos);
		veh->SetOrientation(0.0f, 0.0f, heading);
		veh->SetStatus(STATUS_ABANDONED);
		veh->m_nDoorLock = CARLOCK_UNLOCKED;
		CWorld::Add(veh);
		if(veh->GetClump())
			CVisibilityPlugins::SetClumpAlpha(veh->GetClump(), 255);
		ms_apParkedCars[slot] = veh;
		return true;
	}
	return false;
}

static void
ForgetParkedCars(void)
{
	for(int i = 0; i < EVENT_PARKED_CAR_MAX; i++)
		ms_apParkedCars[i] = nil;
	ms_nParkedCars = 0;
}

static void
UpdateParkedCars(uint32 now)
{	if(!CBeachNightlife::IsPlayerInArea() || ms_bMemoryLow)
		return;
	if(now < ms_nNextParkedSpawn)
		return;
	ms_nNextParkedSpawn = now + EVENT_PARKED_SPAWN_MS;

	CVehiclePool *pool = CPools::GetVehiclePool();
	CVehicle *playerVehicle = FindPlayerVehicle();
	int32 count = 0;
	for(int i = 0; i < EVENT_PARKED_CAR_MAX; i++){
		CVehicle *veh = ms_apParkedCars[i];
		if(veh == nil)
			continue;
		if(!pool->IsValidEntry(veh) || veh == playerVehicle ||
		   veh->GetStatus() == STATUS_WRECKED || veh->pDriver != nil ||
		   (veh->GetPosition() - ms_vecPlayerPos).Magnitude2D() > EVENT_PARKED_KEEP_DIST){
			ms_apParkedCars[i] = nil;
			continue;
		}
		count++;
	}
	ms_nParkedCars = count;

	int32 capacity = pool->GetSize() - pool->GetNoOfUsedSpaces() - EVENT_POOL_HEADROOM;
	if(capacity > EVENT_PARKED_CAR_MAX)
		capacity = EVENT_PARKED_CAR_MAX;
	int32 want = EVENT_PARKED_CAR_TARGET;
	if(want > capacity)
		want = capacity;
	for(int i = 0; i < EVENT_PARKED_SPAWN_BATCH && count < want; i++)
		if(SpawnParkedCar())
			count++;
	ms_nParkedCars = count;
}

// ---------------------------------------------------------------------------
// Jaywalkers. A handful of full CPeds near the player walk straight across a
// road, independent of the ped path graph. They are ordinary entities, so cars
// hit them and weapons work exactly as for any other pedestrian.
// ---------------------------------------------------------------------------

static void
RemoveJaywalker(SEventJaywalker &jay)
{
	if(jay.ped != nil){
		CPedPool *pool = CPools::GetPedPool();
		if(pool->IsValidEntry(jay.ped))
			CPopulation::RemovePed(jay.ped);
		jay.ped = nil;
	}
}

static void
RemoveAllJaywalkers(void)
{
	for(int i = 0; i < EVENT_JAYWALKER_TARGET; i++)
		RemoveJaywalker(ms_aEventJaywalkers[i]);
}

static CPed *
SpawnJaywalker(CVector *outPos, CVector *outDir)
{
	int32 numCarNodes = Min(ThePaths.m_numCarPathNodes, int32(NUM_PATHNODES));
	if(numCarNodes <= 0)
		return nil;
	for(int attempt = 0; attempt < 48; attempt++){
		CPathNode &node = ThePaths.m_pathNodes[CGeneral::GetRandomNumber() % numCarNodes];
		if(node.bDisabled || node.bWaterPath || node.bBetweenLevels || node.numLinks < 2)
			continue;
		CVector nodePos = node.GetPosition();
		float dist = (nodePos - ms_vecPlayerPos).Magnitude2D();
		if(dist < EVENT_JAYWALKER_MIN_DIST || dist > EVENT_JAYWALKER_MAX_DIST)
			continue;
		if(!PointInEast(nodePos))
			continue;

		int32 link = CGeneral::GetRandomNumber() % node.numLinks;
		int32 next = ThePaths.ConnectedNode(node.firstLink + link);
		CVector2D road = ThePaths.m_pathNodes[next].GetPosition() - nodePos;
		float len = road.Magnitude();
		if(len < 1.0f)
			continue;
		road.x /= len;
		road.y /= len;
		float half = 6.0f;
		int32 connId = ThePaths.m_carPathConnections[node.firstLink + link];
		if(connId >= 0 && connId < ThePaths.m_numCarPathLinks){
			CCarPathLink &cl = ThePaths.m_carPathLinks[connId];
			int32 lanes = cl.numLeftLanes + cl.numRightLanes;
			if(lanes > 0)
				half = Max(4.0f, lanes*LANE_WIDTH*0.5f);
		}
		float side = (CGeneral::GetRandomNumber() & 1) ? 1.0f : -1.0f;
		CVector start(nodePos.x - road.y*(half + 3.0f)*side,
			nodePos.y + road.x*(half + 3.0f)*side, 100.0f);
		CVector probe = start;
		if(!CPedPlacement::FindZCoorForPed(&probe))
			continue;
		if(probe.z < FEET_OFFSET + 0.3f || probe.z > 60.0f)
			continue;
		if(!CPedPlacement::IsPositionClearForPed(probe))
			continue;

		int32 mi = PickLoadedPedModel(true);
		if(mi < 0)
			continue;
		CPedModelInfo *info = (CPedModelInfo*)CModelInfo::GetModelInfo(mi);
		if(info == nil)
			continue;
		CPed *ped = CPopulation::AddPed(info->m_pedType, mi, probe);
		if(ped == nil)
			continue;
		if(ped->GetClump())
			CVisibilityPlugins::SetClumpAlpha(ped->GetClump(), 255);
		CAnimManager::BlendAnimation(ped->GetClump(), ASSOCGRP_STD, ANIM_STD_WALK, 4.0f);

		*outPos = probe;
		*outDir = CVector(-road.y*side, road.x*side, 0.0f);
		return ped;
	}
	return nil;
}

static void
UpdateJaywalkers(uint32 now)
{
	if(!CBeachNightlife::IsPlayerInArea()){
		RemoveAllJaywalkers();
		return;
	}

	int32 alive = 0;
	CPedPool *pool = CPools::GetPedPool();
	for(int i = 0; i < EVENT_JAYWALKER_TARGET; i++){
		SEventJaywalker &jay = ms_aEventJaywalkers[i];
		if(jay.ped == nil)
			continue;
		if(!pool->IsValidEntry(jay.ped) || jay.ped->DyingOrDead()){
			jay.ped = nil;
			continue;
		}
		if(CNuclearBomb::IsLaunched(jay.ped)){
			alive++;
			continue;
		}
		CVector pedPos = jay.ped->GetPosition();
		if((pedPos - ms_vecPlayerPos).Magnitude2D() > EVENT_JAYWALKER_DESPAWN_DIST ||
		   now >= jay.despawnAt){
			RemoveJaywalker(jay);
			continue;
		}
		alive++;

		// Re-probe real collision periodically. A failed probe means the crossing
		// walked into a wall/water; drop the ped rather than letting it clip.
		if(now >= jay.nextGround){
			jay.nextGround = now + 220;
			CVector probe(jay.pos.x, jay.pos.y, jay.groundZ + 1.5f);
			if(!CPedPlacement::FindZCoorForPed(&probe) ||
			   Abs(probe.z - FEET_OFFSET - jay.groundZ) > 2.0f){
				RemoveJaywalker(jay);
				continue;
			}
			jay.groundZ = probe.z - FEET_OFFSET;
		}

		float dt = CTimer::GetTimeStepInSeconds();
		if(dt > 0.1f)
			dt = 0.1f;
		jay.pos.x += jay.dir.x * EVENT_JAYWALKER_SPEED * dt;
		jay.pos.y += jay.dir.y * EVENT_JAYWALKER_SPEED * dt;
		jay.pos.z = jay.groundZ + FEET_OFFSET;
		jay.ped->SetPosition(jay.pos);
		SetCrowdPedHeading(jay.ped, Atan2(-jay.dir.x, jay.dir.y));
		jay.ped->SetMoveState(PEDMOVE_WALK);
		if(RpAnimBlendClumpGetAssociation(jay.ped->GetClump(), ANIM_STD_WALK) == nil)
			CAnimManager::BlendAnimation(jay.ped->GetClump(), ASSOCGRP_STD, ANIM_STD_WALK, 4.0f);
	}

	if(alive < EVENT_JAYWALKER_TARGET && now >= ms_nNextJaywalkerSpawn){
		ms_nNextJaywalkerSpawn = now + EVENT_JAYWALKER_SPAWN_MS;
		CVector pos, dir;
		CPed *ped = SpawnJaywalker(&pos, &dir);
		if(ped){
			for(int i = 0; i < EVENT_JAYWALKER_TARGET; i++){
				if(ms_aEventJaywalkers[i].ped == nil){
					SEventJaywalker &jay = ms_aEventJaywalkers[i];
					jay.ped = ped;
					jay.pos = pos;
					jay.dir = dir;
					jay.groundZ = pos.z - FEET_OFFSET;
					jay.nextGround = now + 220;
					jay.despawnAt = now + 15000 + CGeneral::GetRandomNumber() % 7000;
					break;
				}
			}
		}
	}
}

// ---------------------------------------------------------------------------
// Intersection horns. Every scan picks the first stopped car sitting on a car
// node with three or more links and lets PlayCarHorn handle the per-car delay
// and timer. This makes the jam audible at junctions without a horn every frame.
// ---------------------------------------------------------------------------
static int32 ms_nHornScanCursor;

static void
UpdateIntersectionHorns(uint32 now)
{
	if(now < ms_nNextHornScan)
		return;
	ms_nNextHornScan = now + 600 + CGeneral::GetRandomNumber() % 900;
	if(!CBeachNightlife::IsPlayerInArea())
		return;

	CVehiclePool *pool = CPools::GetVehiclePool();
	int32 size = pool->GetSize();
	int32 checked = 0;
	for(int n = 0; n < size && checked < 24; n++){
		ms_nHornScanCursor = (ms_nHornScanCursor + 1) % size;
		CVehicle *veh = pool->GetSlot(ms_nHornScanCursor);
		if(veh == nil)
			continue;
		checked++;
		if(veh->GetVehicleAppearance() != VEHICLE_APPEARANCE_CAR)
			continue;
		if((veh->GetPosition() - ms_vecPlayerPos).Magnitude2D() > EVENT_HORN_RADIUS)
			continue;
		if(veh->m_vecMoveSpeed.Magnitude2D() > 0.8f)
			continue;
		int32 nodeId = ThePaths.FindNodeClosestToCoors(veh->GetPosition(), PATH_CAR, 16.0f);
		if(nodeId < 0 || ThePaths.m_pathNodes[nodeId].numLinks < 3)
			continue;
		((CAutomobile*)veh)->PlayCarHorn();
		ms_nHornCount++;
		break;
	}
}

// Frame governor. Only ever moves the full-model budget: the 10,000 instances
// are never dropped, so the beach cannot get emptier, only flatter.
//
// The frame limiter sleeps until the next RsGlobal.maxFPS slot before the timer
// is sampled, so a healthy 30 fps session reports 33.3 ms every frame. Judging
// that against a fixed 60 fps budget made the governor treat a capped-but-fine
// game as a permanent miss and sink the budget to MIN, where it stayed. Compare
// against the cadence the limiter is actually imposing instead.
static void
UpdateCrowdBudget(uint32 now, float frameMs)
{
	static int32 samples;

	if(frameMs <= 0.0f || frameMs > 250.0f)
		return;

	samples++;
	ms_fFrameMsAvg += (frameMs - ms_fFrameMsAvg) * 0.05f;
	ms_aFrameMsRing[ms_nFrameRingPos] = uint32(frameMs * 16.0f);
	ms_nFrameRingPos = (ms_nFrameRingPos + 1) % 64;

	// Warm up first: an empty ring would report a perfect p95 and push the
	// budget straight to MAX on the first tick.
	if(samples < 120 || now < ms_nNextBudgetTick)
		return;
	ms_nNextBudgetTick = now + 2000;

	uint32 sorted[64];
	memcpy(sorted, ms_aFrameMsRing, sizeof(sorted));
	std::sort(sorted, sorted + 64);
	ms_fFrameP95 = float(sorted[60]) / 16.0f;	// ~94th percentile of 64 frames

	float targetMs = 1000.0f/60.0f;
	if(FrontEndMenuManager.m_PrefsFrameLimiter && RsGlobal.maxFPS > 0)
		targetMs = 1000.0f/float(RsGlobal.maxFPS);

	// Cut faster than we recover: a sustained miss should be fixed within a
	// second or two, while climbing back must not oscillate around the threshold.
	if(ms_fFrameP95 > targetMs*1.15f && ms_nCrowdFullTarget > EVENT_CROWD_FULL_TARGET_MIN){
		ms_nCrowdFullTarget -= ms_fFrameP95 > targetMs*1.35f ? 80 : 40;
		if(ms_nCrowdFullTarget < EVENT_CROWD_FULL_TARGET_MIN)
			ms_nCrowdFullTarget = EVENT_CROWD_FULL_TARGET_MIN;
	}else if(ms_fFrameP95 < targetMs*1.05f && ms_nCrowdFullTarget < EVENT_CROWD_FULL_TARGET_MAX){
		ms_nCrowdFullTarget += 40;
		if(ms_nCrowdFullTarget > EVENT_CROWD_FULL_TARGET_MAX)
			ms_nCrowdFullTarget = EVENT_CROWD_FULL_TARGET_MAX;
	}
}

void
CBeachNightlife::Update(void)
{
	int64 budgetStart = NowTicks();
	ms_vecPlayerPos = FindPlayerCentreOfWorld(CWorld::PlayerInFocus);
	uint32 now = CTimer::GetTimeInMilliseconds();
	UpdateCrowdBlasts(now);

	static uint32 lastTick;
	if(lastTick != 0 && now - lastTick > 200 && ms_bActive){
		FILE *f = OpenEventLog();
		if(f){
			fprintf(f, "[beach-event] hitch dt=%ums full=%d visible=%d frozen=%d peds=%d\n",
				now - lastTick, ms_nCrowdFull, ms_nCrowdVisible, ms_nFrozenPeds, ms_nOnFootPeds);
			fclose(f);
		}
	}
	lastTick = now;

	bool active = DistanceToRegion(ms_vecPlayerPos) <= EVENT_ACTIVE_RADIUS
		&& !CGame::IsInInterior() && !CCutsceneMgr::IsRunning() && !CReplay::IsPlayingBack();
	bool wasActive = ms_bActive;

	ms_bActive = active;
	ms_bInArea = active && PointInRegion(ms_vecPlayerPos);
	CVisibilityPlugins::SetEventDrawDistance(active ? EVENT_DRAW_DISTANCE : 0.0f);

	if(!active){
		// Diagnostic: the player is standing in the strip but the event is off
		// (interior, cutscene or replay). This makes the blocking state obvious.
		if(PointInRegion(ms_vecPlayerPos) && now - ms_nLastIdleLog > EVENT_IDLE_LOG_MS){
			ms_nLastIdleLog = now;
			FILE *f = OpenEventLog();
			if(f){
				fprintf(f, "[beach-event] idle t=%02d:%02d player=%.1f %.1f interior=%d cutscene=%d replay=%d (event runs all day)\n",
					CClock::GetHours(), CClock::GetMinutes(), ms_vecPlayerPos.x, ms_vecPlayerPos.y,
					CGame::IsInInterior(), CCutsceneMgr::IsRunning(), CReplay::IsPlayingBack());
				fclose(f);
			}
		}
		if(wasActive){
			ThawAll();
			DemoteAllCrowd();
			RemoveAllBeachRunners();
			RemoveAllJaywalkers();
			ForgetParkedCars();
			FadeOutEventCrowd();
			WriteTelemetry(now);
			FILE *f = OpenEventLog();
			if(f){
				fprintf(f, "[beach-event] stop t=%02d:%02d\n", CClock::GetHours(), CClock::GetMinutes());
				fclose(f);
			}
		}
		ms_fCrowdSimMs = TicksToMs(NowTicks() - budgetStart);
		return;
	}

	if(!wasActive){
		ms_nLastLogTime = now;
		ms_nNextModelRequest = 0;
		ms_nNextCrowdFullUpdate = 0;
		ms_nNextRunnerSpawn = now + 2000;
		ms_nNextParkedSpawn = now;
		ms_nNextJaywalkerSpawn = now + 1200;
		ms_nNextHornScan = now;
		RefreshCounts();
		FILE *f = OpenEventLog();
		if(f){
			fprintf(f, "[beach-event] start t=%02d:%02d player=%.1f %.1f crowd=%d/%d full=%d street=%d cars=%d parked=%d jay=%d draw=%.0fm freeze ped=%.0f/%.0f car=%.0f/%.0f\n",
				CClock::GetHours(), CClock::GetMinutes(),
				ms_vecPlayerPos.x, ms_vecPlayerPos.y,
				EVENT_CROWD_BEACH_TOTAL, EVENT_CROWD_CITY_TOTAL, ms_nCrowdFullTarget,
				EVENT_STREET_PED_TARGET, EVENT_CAR_TARGET, EVENT_PARKED_CAR_TARGET,
				EVENT_JAYWALKER_TARGET,
				EVENT_DRAW_DISTANCE, EVENT_PED_FREEZE_ENTER, EVENT_PED_FREEZE_EXIT,
				EVENT_FREEZE_ENTER, EVENT_FREEZE_EXIT);
			fclose(f);
		}
	}

	if((CTimer::GetFrameCounter() & 3) == 0)
		RefreshCounts();

	RequestEventModels(now);
	// The street/pavement spawners below pick from the city spot table, which
	// GenerateCrowdRecords builds. Make sure it exists before the first group.
	EnsureCrowdGenerated();

	if(ms_bInArea){
		if(!ms_bMemoryLow && ms_nFreePedSlots >= EVENT_POOL_HEADROOM){
			if(ms_nStreetPeds < EVENT_STREET_PED_TARGET && now >= ms_nNextStreetGroup){
				bool madeGroup = SpawnCrowdGroup(false) > 0;
				ms_nNextStreetGroup = now + EVENT_STREET_GROUP_INTERVAL_MS;
				if(!madeGroup)
					SpawnCrowdPed(false);
			}
		}

		// The normal ambient generator is skipped on frames where the population update
		// ran long (processTime >= 2). Keep the jam filling regardless; the event caps,
		// pool headroom and streaming budget are checked inside the generator.
		for(int i = 0; i < EVENT_CAR_ATTEMPTS && ms_nMovingCars < EVENT_CAR_TARGET && !ms_bCarSpawnCapped; i++)
			CCarCtrl::GenerateOneRandomCar();

		// Parked cars line the kerbs across the whole island. They have no driver,
		// so they are topped up separately from the moving-traffic target.
		UpdateParkedCars(now);
	}

	uint32 tStep = CTimer::GetTimeInMilliseconds();
	UpdateCrowdWalk(now);
	UpdateBeachCrowd(now);
	UpdateCrowdContacts(now);
	if((CTimer::GetFrameCounter() & 3) == 0)
		UpdateCrowdActions(now);
	uint32 tStep2 = CTimer::GetTimeInMilliseconds();
	UpdateCrowdVatBake(now);
	uint32 tStep3 = CTimer::GetTimeInMilliseconds();
	UpdateBeachRunners(now);
	UpdateJaywalkers(now);
	UpdateIntersectionHorns(now);
	uint32 tStep4 = CTimer::GetTimeInMilliseconds();
	if(tStep2 - tStep > 40 || tStep4 - tStep3 > 40 || tStep3 - tStep2 > 40){
		FILE *f = OpenEventLog();
		if(f){
			fprintf(f, "[beach-event] step crowd=%dms atlas=%dms runners=%dms full=%d\n",
				tStep2 - tStep, tStep3 - tStep2, tStep4 - tStep3, ms_nCrowdFull);
			fclose(f);
		}
	}

	if((CTimer::GetFrameCounter() & 15) == 0)
		UpdateFreeze();

	ms_fCrowdSimMs = TicksToMs(NowTicks() - budgetStart);
	UpdateCrowdBudget(now, CTimer::GetTimeStepNonClippedInMilliseconds());

	if(now - ms_nLastLogTime >= EVENT_LOG_INTERVAL_MS){
		RefreshCounts();
		WriteTelemetry(now);
		if(ms_nCrowdInteracted > 0){
			static int32 lastPromotions;
			if(ms_nCrowdInteracted != lastPromotions){
				lastPromotions = ms_nCrowdInteracted;
				FILE *f = OpenEventLog();
				if(f){
					fprintf(f, "[beach-event] interact promoted=%d pinned=%d\n",
						ms_nCrowdInteracted, CountPinnedCrowdPeds(now));
					fclose(f);
				}
			}
		}
		ms_nLastLogTime = now;
	}
}

bool
CBeachNightlife::IsPointInArea(const CVector &pos)
{
	return PointInRegion(pos);
}

bool
CBeachNightlife::ShouldKeepPed(CPed *ped)
{
	if(!ms_bActive)
		return false;
	if(!PedQualifies(ped))
		return false;
	return InKeepRange(ped->GetPosition());
}

bool
CBeachNightlife::ShouldKeepVehicle(CVehicle *veh)
{
	if(!ms_bActive)
		return false;
	if(!VehicleQualifies(veh))
		return false;
	return InKeepRange(veh->GetPosition());
}

int32
CBeachNightlife::GetPedCapBonus(void)
{
	// Only the normal civilian generator uses this. The beach crowd itself is created
	// directly, so this just keeps some ordinary street life until the crowd is dense.
	if(!ms_bActive || !ms_bInArea || ms_bPedSpawnCapped)
		return 0;
	return 96;
}

int32
CBeachNightlife::GetCarCapBonus(void)
{
	if(!ms_bActive || !ms_bInArea || ms_bCarSpawnCapped)
		return 0;
	// Keep the raised ceiling even after the target is reached: dropping it as
	// soon as the jam is full would starve replacements for every car the
	// population despawns and make the traffic pulse.
	return EVENT_CAR_CAP_BONUS;
}

int32
CBeachNightlife::GetCarDensityFloor(void)
{
	if(!ms_bActive || !ms_bInArea)
		return 0;
	// The stock density gate is far below the jam target and blocks
	// GenerateOneRandomCar before the event cap/spawn logic is reached.
	return EVENT_CAR_CAP_BONUS;
}

int32
CBeachNightlife::PickEventCarModel(void)
{
	if(!ms_bActive)
		return -1;
	int32 start = CGeneral::GetRandomNumber() % ARRAY_SIZE(aEventCarModels);
	for(int i = 0; i < ARRAY_SIZE(aEventCarModels); i++){
		int32 mi = aEventCarModels[(start + i) % ARRAY_SIZE(aEventCarModels)];
		if(CModelInfo::IsCarModel(mi) && CStreaming::HasModelLoaded(mi))
			return mi;
	}
	return -1;
}

bool
CBeachNightlife::ArePedsCapped(void)
{
	return ms_bActive && ms_bInArea && ms_bPedSpawnCapped;
}

bool
CBeachNightlife::AreCarsCapped(void)
{
	return ms_bActive && ms_bInArea && ms_bCarSpawnCapped;
}
