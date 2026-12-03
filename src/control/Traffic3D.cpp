// Whole-map instanced traffic for the aerial view. See Traffic3D.h.
//
// The simulation is mostly independent of the entity pools, which is what lets
// it fill every road on the map while a camera at 1000 m still sees a living
// city. Bodies use the actual vehicle DFFs baked into static vertex/index
// buffers, and the lights are a second additive instanced pass built from
// CVehicleModelInfo's headlight and taillight positions.
//
// Near the player (or wherever a shot/explosion is about to land) records are
// handed over to real CAutomobiles, because an instance cannot be hit. See the
// "Real-vehicle handoff" section below.

#if defined(_WIN32) && defined(RW_D3D9)
#include <windows.h>
#include <d3d9.h>
#endif

#include "common.h"

#include "Traffic3D.h"
#include "NuclearBomb.h"
#include "Game.h"
#include "General.h"
#include "World.h"
#include "Clock.h"
#include "Timer.h"
#include "PlayerInfo.h"
#include "Automobile.h"
#include "CarAI.h"
#include "CarCtrl.h"
#include "Curves.h"
#include "Pools.h"
#include "Vehicle.h"
#include "Camera.h"
#include "Streaming.h"
#include "VisibilityPlugins.h"
#include "ModelInfo.h"
#include "VehicleModelInfo.h"
#include "ModelIndices.h"
#include "PathFind.h"
#include "Lights.h"
#include "Timecycle.h"
#include "CutsceneMgr.h"
#include "Replay.h"
#include "RwHelper.h"
#include "main.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <algorithm>
#include <rwcore.h>
#include <rpworld.h>

#ifndef RW_D3D9
// The whole renderer is D3D9-only; keep a harmless stub in other builds.
void Traffic3D::Update(void) {}
void Traffic3D::Render(void) {}
void Traffic3D::Shutdown(void) {}
int32 Traffic3D::GetVisibleCars(void) { return 0; }
int32 Traffic3D::GetLightCount(void) { return 0; }
int32 Traffic3D::GetDrawCalls(void) { return 0; }
int32 Traffic3D::GetPromotedCount(void) { return 0; }
void Traffic3D::PromoteAlongRay(const CVector &, const CVector &, float, int32) {}
void Traffic3D::PromoteInRadius(const CVector &, float, int32) {}
int32 Traffic3D::ApplyNuclearBlast(const CVector &, float, float) { return 0; }
bool Traffic3D::ShouldKeepVehicle(CVehicle *) { return false; }
bool Traffic3D::DrivePromotedCar(CVehicle *) { return false; }
#else

using rw::d3d::d3ddevice;

extern RwTexture *gpWhiteTexture;

#define TRAFFIC3D_MAX_CARS		4800	// array size
#define TRAFFIC3D_ACTIVE_CARS	(TRAFFIC3D_MAX_CARS/2)
#define TRAFFIC3D_MIN_GAP		6.0f
#define TRAFFIC3D_PROMOTE_MIN_SEP	4.0f
#define TRAFFIC3D_PROMOTE_CLEAR_RADIUS	2.5f
// A bullet has to be able to reach a queued car. The 2.5 m guard above is sized
// for the per-frame promotion pass, where skipping a car costs nothing, but two
// cars sitting a normal lane apart are inside it, so every shot at traffic in a
// queue used to sail straight through. Hits only need to avoid spawning one car
// inside another, which happens below ~1.2 m.
#define TRAFFIC3D_PROMOTE_CLEAR_RADIUS_HIT	1.2f
#define TRAFFIC3D_MAX_MODELS	14
#define TRAFFIC3D_MAX_LINKS		30000
#define TRAFFIC3D_LINK_HASH_BITS	15
#define TRAFFIC3D_LINK_HASH_SIZE	(1<<TRAFFIC3D_LINK_HASH_BITS)
#define TRAFFIC3D_MAX_INST		2048
#define TRAFFIC3D_MAX_LIGHTS	24000
#define TRAFFIC3D_MAX_MESHES	96
#define TRAFFIC3D_MAX_VERTS		60000
#define TRAFFIC3D_VERT_STRIDE	40		// pos3 + nrm3 + uv2 + tint1 + color4
#define TRAFFIC3D_INST_STRIDE	56		// matrix 3x4 + color4 + phase4
#define TRAFFIC3D_LIGHT_STRIDE	28		// center3 + att1 + color4 + size4 + streak4

#define TRAFFIC3D_BODY_DIST		1800.0f
#define TRAFFIC3D_LIGHT_DIST	2600.0f
#define TRAFFIC3D_LIGHT_SPLIT	600.0f
#define TRAFFIC3D_LINK_SPACING	62.0f
#define TRAFFIC3D_LOG_MS		5000
#define TRAFFIC3D_MODEL_TIMEOUT	30000
#define TRAFFIC3D_PROMOTE_DIST	200.0f
#define TRAFFIC3D_PROMOTE_FAST	260.0f
#define TRAFFIC3D_DEMOTE_DIST	240.0f
#define TRAFFIC3D_PROMOTE_TICK	150
#define TRAFFIC3D_MAX_PROMOTED	192
#define TRAFFIC3D_PROMOTE_PER_TICK	24
#define TRAFFIC3D_PROMOTE_PIN_MS	8000
#define TRAFFIC3D_PROMOTE_COOLDOWN_MS	1500
#define TRAFFIC3D_PROMOTE_GRACE_MS	1000
// Bullets and blasts may turn records into real cars before their damage pass.
// The whole effect pass shares one frame budget: the "blow up all cars" cheat
// fires hundreds of explosions in a single frame and, without a cap, each one
// would scan every record and spawn its own batch of CAutomobiles.
#define TRAFFIC3D_EFFECT_PROMOTE_PER_FRAME	24

static const int32 aTrafficModels[TRAFFIC3D_MAX_MODELS] = {
	MI_LANDSTAL, MI_IDAHO, MI_STINGER, MI_PEREN, MI_SENTINEL, MI_TAXI,
	MI_ADMIRAL, MI_GLENDALE, MI_OCEANIC, MI_HERMES, MI_SABRE, MI_RANCHER,
	MI_BOBCAT, MI_PONY,
};

static const uint32 aTrafficColours[] = {
	D3DCOLOR_ARGB(255,  16,  17,  19),	// black
	D3DCOLOR_ARGB(255,  34,  38,  44),	// graphite
	D3DCOLOR_ARGB(255,  78,  82,  88),	// grey
	D3DCOLOR_ARGB(255, 148, 152, 156),	// silver
	D3DCOLOR_ARGB(255, 222, 224, 218),	// white
	D3DCOLOR_ARGB(255, 116,  28,  26),	// dark red
	D3DCOLOR_ARGB(255, 178,  54,  36),	// red
	D3DCOLOR_ARGB(255,  26,  54,  96),	// dark blue
	D3DCOLOR_ARGB(255,  44,  86, 142),	// blue
	D3DCOLOR_ARGB(255,  26,  78,  50),	// dark green
	D3DCOLOR_ARGB(255, 104,  92,  42),	// olive
	D3DCOLOR_ARGB(255, 124,  72,  34),	// brown
	D3DCOLOR_ARGB(255, 198, 166,  48),	// taxi yellow
	D3DCOLOR_ARGB(255,  70,  38,  82),	// plum
	D3DCOLOR_ARGB(255,  96, 104, 112),	// steel
	D3DCOLOR_ARGB(255, 160, 118,  86),	// beige
};

struct STrafficMeshCpu
{
	int32 firstIndex;
	int32 numIndices;
	void *texture;
};

struct STrafficModelCpu
{
	int32 modelId;
	int32 numVerts;
	int32 numIndices;
	uint8 *vertices;		// TRAFFIC3D_VERT_STRIDE per vertex, CPU source for device rebuilds
	uint16 *indices;
	int32 numMeshes;
	STrafficMeshCpu meshes[TRAFFIC3D_MAX_MESHES];
	bool baked;
	float groundOffset;
	CVector head;
	CVector tail;
	bool hasLights;
	float forwardSign;
};

struct SModelGpu
{
	IDirect3DVertexBuffer9 *vb;
	IDirect3DIndexBuffer9 *ib;
	IDirect3DVertexBuffer9 *inst;
	int32 numVerts;
	int32 numIndices;
	int32 numMeshes;
	int32 meshFirst[TRAFFIC3D_MAX_MESHES];
	int32 meshCount[TRAFFIC3D_MAX_MESHES];
};

struct SLink
{
	int16 from;
	int16 to;
	float len;
	float laneBase;		// centreline to lane 0, positive to the right of travel
	float congPhase;
	float congFreq;
	float congAmp;
	uint8 lanes;		// lanes in this travel direction, >= 1
	uint8 oppLanes;		// lanes in the reverse direction, 0 = one-way
	uint8 pad[2];
};

struct STrafficCar
{
	int16 link;
	int16 nextLink;		// chosen while approaching the end of the current link
	int16 promotedSlot;	// index into ms_aPromoted while a real car exists, -1 otherwise
	float t;
	float speed;		// base speed in m/s
	float gap;		// desired gap to the car ahead, metres
	float laneJitter;
	float speedScale;
	uint8 lane;
	uint8 nextLane;
	uint8 modelSlot;
	uint8 colour;
	uint8 headOn;
	uint8 pad[3];
	float headBright;
	uint32 promoteBlockUntil;
	CVector blastOrigin;
	CVector blastVelocity;
	float blastGroundZ;
	float blastFlightTime;
	float blastHeading;
	float blastTilt;
	float blastSpin;
	uint32 blastStarted;
	uint32 hiddenUntil;
	uint8 blastActive;
};

struct SLightInst
{
	float x, y, z, att;
	uint32 colour;
	float size;
	float streak;
};

static STrafficModelCpu ms_aModels[TRAFFIC3D_MAX_MODELS];
static SModelGpu ms_aGpu[TRAFFIC3D_MAX_MODELS];
static SLink ms_aLinks[TRAFFIC3D_MAX_LINKS];
static STrafficCar ms_aCars[TRAFFIC3D_MAX_CARS];
static int32 ms_aCarOrder[TRAFFIC3D_MAX_CARS];
static int32 ms_aLinkHash[TRAFFIC3D_LINK_HASH_SIZE];
// Per lane: lowest t on the link (from the previous frame) and how many cars
// were allowed onto it this frame. These gates keep queues from collapsing
// into a single point at intersections.
static uint8 ms_aLaneMinT[TRAFFIC3D_MAX_LINKS*4];
static uint8 ms_aLaneEnter[TRAFFIC3D_MAX_LINKS*4];

// Virtual records that currently own a real CAutomobile. The record stays in
// the array but is frozen and skipped by render/sim until the car is demoted.
struct SPromotedTraffic
{
	CVehicle *veh;
	int32 record;
	uint32 spawnedAt;	// grace window after spawn; physics may still settle the car
	uint32 pinUntil;	// weapon/explosion promotions may not be demoted early
};
static SPromotedTraffic ms_aPromoted[TRAFFIC3D_MAX_PROMOTED];
static int32 ms_nPromoted;
// Dense pool index -> promotion slot, so the per-frame rail hook does not scan
// the promotion list for every simple car in the world. Entries are only valid
// while ms_aPromoted[slot].veh equals the vehicle being probed.
static int16 ms_aVehToPromotion[NUMVEHICLES];
static int32 ms_nEffectPromoteLeft;
static uint32 ms_nNextPromoteTick;
static int32 ms_nSpawns;
static int32 ms_nDemotions;
static int32 ms_nPromoteFails;
static int32 ms_nLost;
static int32 ms_nRelocations;
static int32 ms_nLastAerial;
static int32 ms_nLastCandidates;
static int32 ms_nLastNear;
static int32 ms_nLastCap;
static int32 ms_nLastFree;
static int32 ms_nDemoteDist;
static int32 ms_nDemoteJack;
static int32 ms_nDemoteAll;
static int32 ms_nDemoteEvict;
static int32 ms_nDemotePhys;
static int32 ms_nDebugDriftLogs;
static int32 ms_nDebugSpawnLogs;
static bool ms_bForceDemoteAll;
static int32 ms_aColourMap[16];
static bool ms_bColourMapBuilt;
static int32 ms_nCars;
static float ms_fSimTime;

static uint8 ms_aInst[TRAFFIC3D_MAX_MODELS][TRAFFIC3D_MAX_INST*TRAFFIC3D_INST_STRIDE];
static int32 ms_aInstCount[TRAFFIC3D_MAX_MODELS];
static SLightInst ms_aLights[TRAFFIC3D_MAX_LIGHTS];
static int32 ms_nLights;

static int32 ms_nLinks;
static float ms_fLinkLength;
static float ms_aLinkCumulative[TRAFFIC3D_MAX_LINKS+1];
static bool ms_bLinksBuilt;
static bool ms_bRecordsBuilt;
static bool ms_bModelsRequested;
static bool ms_bReady;
static bool ms_bDisabled;
static bool ms_bInitLogged;

static int32 ms_nBakedModels;
static int32 ms_nModelCursor;
static uint32 ms_nStartTime;
static uint32 ms_nNextLog;
static uint32 ms_nNextModelRequest;

static int32 ms_nVisibleCars;
static int32 ms_nLightCount;
static int32 ms_nDrawCalls;

static IDirect3DVertexDeclaration9 *ms_pBodyDecl;
static IDirect3DVertexDeclaration9 *ms_pLightDecl;
static void *ms_pBodyVS;
static void *ms_pBodyPS;
static void *ms_pLightVS;
static void *ms_pLightPS;
static bool ms_bShadersTried;
static IDirect3DVertexBuffer9 *ms_pLightQuad;
static IDirect3DIndexBuffer9 *ms_pLightIndex;
static IDirect3DVertexBuffer9 *ms_pLightInst;

static float ms_fSimMs;
static float ms_fRenderMs;
static float ms_fLastDriveErr;
static int32 ms_nLastBody;
static int32 ms_nLastFar;
static int32 ms_nLastHidden;
static int32 ms_nLastBlocked;
static int32 ms_nLastSlow;
static int32 ms_nLastHeadOff;

static void
TrafficLog(const char *fmt, ...)
{
	FILE *f = fopen("reVC-beach-event.log", "a");
	if(f == nil)
		return;
	fprintf(f, "[traffic3d] ");
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fprintf(f, "\n");
	fclose(f);
}

static CVector
NodePos(int32 node)
{
	return ThePaths.m_pathNodes[node].GetPosition();
}

static CVector
CurrentCarPos(const STrafficCar &car)
{
	if(car.blastActive){
		float age = float(CTimer::GetTimeInMilliseconds() - car.blastStarted)*0.001f;
		float t = Min(age, car.blastFlightTime);
		CVector p = car.blastOrigin + car.blastVelocity*t;
		p.z -= 4.905f*t*t;
		if(age >= car.blastFlightTime)
			p.z = car.blastGroundZ;
		return p;
	}
	const SLink &l = ms_aLinks[car.link];
	CVector a = NodePos(l.from);
	CVector b = NodePos(l.to);
	CVector p = a + (b - a)*car.t;
	CVector d = b - a;
	d.z = 0.0f;
	if(d.MagnitudeSqr() > 1e-4f){
		d.Normalise();
		// Positive offsets are to the right of travel. Both directions of a
		// two-way link therefore end up on their own side of the centreline.
		float off = l.laneBase + float(car.lane)*5.0f + car.laneJitter;
		p.x += d.y*off;
		p.y -= d.x*off;
	}
	return p;
}

static float
CurrentCarTilt(const STrafficCar &car)
{
	if(!car.blastActive)
		return 0.0f;
	float age = float(CTimer::GetTimeInMilliseconds() - car.blastStarted)*0.001f;
	float t = Min(age, car.blastFlightTime);
	float tilt = car.blastTilt + car.blastSpin*t;
	float end = car.blastTilt + car.blastSpin*car.blastFlightTime;
	float settled = floorf(end/PI + 0.5f)*PI;
	float blend = clamp((t - car.blastFlightTime + 0.4f)/0.4f, 0.0f, 1.0f);
	return tilt + (settled - tilt)*blend;
}

static float
CurrentCarHeading(const STrafficCar &car, float forwardSign)
{
	if(car.blastActive)
		return car.blastHeading;
	const SLink &l = ms_aLinks[car.link];
	CVector d = NodePos(l.to) - NodePos(l.from);
	d.z = 0.0f;
	if(d.MagnitudeSqr() < 1e-6f)
		return 0.0f;
	d.Normalise();
	float h = Atan2(-d.x, d.y);
	if(forwardSign < 0.0f)
		h += 3.14159265f;
	return h;
}

static bool
ValidCarNode(int32 node)
{
	if(node < 0 || node >= ThePaths.m_numCarPathNodes)
		return false;
	CPathNode &n = ThePaths.m_pathNodes[node];
	// bBetweenLevels carries bridge and overpass nodes; the old filter dropped
	// them, which left several islands and bridge approaches without traffic.
	return !n.bDisabled && !n.bWaterPath && n.numLinks > 0;
}

static uint32
LinkHashSlot(int32 from, int32 to)
{
	uint32 key = (uint32(uint16(from)) << 16) | uint32(uint16(to));
	return (key*2654435761u) >> (32 - TRAFFIC3D_LINK_HASH_BITS);
}

static int32
FindLink(int32 from, int32 to)
{
	uint32 slot = LinkHashSlot(from, to);
	for(int32 probe = 0; probe < 64; probe++){
		int32 entry = ms_aLinkHash[(slot + probe) & (TRAFFIC3D_LINK_HASH_SIZE - 1)];
		if(entry == 0)
			return -1;
		int32 idx = entry - 1;
		if(ms_aLinks[idx].from == from && ms_aLinks[idx].to == to)
			return idx;
	}
	return -1;
}

static void
InsertLinkHash(int32 idx)
{
	uint32 slot = LinkHashSlot(ms_aLinks[idx].from, ms_aLinks[idx].to);
	for(int32 probe = 0; probe < 64; probe++){
		int32 &entry = ms_aLinkHash[(slot + probe) & (TRAFFIC3D_LINK_HASH_SIZE - 1)];
		if(entry == 0){
			entry = idx + 1;
			return;
		}
	}
}

static float
LaneBaseFor(const CCarPathLink *pl, int32 lanes)
{
	// The path graph's width field is not a reliable divider width here; using
	// it pushed cars onto the kerb. Keep both directions in the inner lane
	// (2.5 m each side of the centreline) and let extra lanes fan outwards.
	if(pl->numLeftLanes > 0 && pl->numRightLanes > 0)
		return 2.5f;
	return 2.5f - 2.5f*float(lanes);
}

static int32
AddLink(int32 from, int32 to, float len, int32 lanes, float laneBase, int32 oppLanes)
{
	if(ms_nLinks >= TRAFFIC3D_MAX_LINKS || lanes <= 0)
		return -1;
	if(FindLink(from, to) >= 0)
		return -1;

	int32 idx = ms_nLinks++;
	SLink &l = ms_aLinks[idx];
	l.from = int16(from);
	l.to = int16(to);
	l.len = len;
	l.laneBase = laneBase;
	l.lanes = uint8(Min(lanes, 4));
	l.oppLanes = uint8(Min(oppLanes, 4));

	uint16 r = CGeneral::GetRandomNumber();
	bool hot = (r % 100) < 30;
	float weight = float((r >> 7) & 127)*(1.0f/127.0f);
	l.congAmp = hot ? 0.55f + 0.40f*weight : 0.05f + 0.25f*weight;
	l.congPhase = float(r & 1023)*(6.2831853f/1024.0f);
	l.congFreq = 0.015f + float((r >> 3) & 127)*(0.06f/127.0f);

	InsertLinkHash(idx);
	return idx;
}

static void
BuildLinks(void)
{
	if(ms_bLinksBuilt)
		return;
	if(ThePaths.m_numCarPathNodes < 100 || ThePaths.m_numCarPathNodes > 32767)
		return;

	ms_nLinks = 0;
	ms_fLinkLength = 0.0f;
	memset(ms_aLinkHash, 0, sizeof(ms_aLinkHash));

	int32 oneWay = 0;
	int32 skipped = 0;
	for(int32 i = 0; i < ThePaths.m_numCarPathNodes; i++){
		CPathNode &node = ThePaths.m_pathNodes[i];
		if(node.bDisabled || node.bWaterPath || node.numLinks == 0)
			continue;
		int32 first = node.firstLink;
		int32 count = node.numLinks;
		if(first < 0 || first + count > NUM_PATHCONNECTIONS)
			continue;
		for(int32 l = 0; l < count; l++){
			int32 conn = first + l;
			int32 next = ThePaths.ConnectedNode(conn);
			if(next < 0 || next >= ThePaths.m_numCarPathNodes || next == i)
				continue;
			if(!ValidCarNode(next))
				continue;
			CVector a = node.GetPosition();
			CVector b = ThePaths.m_pathNodes[next].GetPosition();
			float len = (b - a).Magnitude2D();
			if(len < 3.0f || len > 600.0f)
				continue;

			int32 plIndex = ThePaths.m_carPathConnections[conn];
			if(plIndex < 0 || plIndex >= NUM_CARPATHLINKS)
				continue;
			CCarPathLink *pl = &ThePaths.m_carPathLinks[plIndex];
			CVector2D d(b.x - a.x, b.y - a.y);
			CVector2D dir(pl->GetDirX(), pl->GetDirY());
			bool withDir = d.x*dir.x + d.y*dir.y >= 0.0f;
			int32 lanes = withDir ? pl->numRightLanes : pl->numLeftLanes;
			int32 opp = withDir ? pl->numLeftLanes : pl->numRightLanes;

			if(lanes <= 0){
				if(opp <= 0){
					skipped++;
					continue;
				}
				// One-way road whose allowed direction is against the stored link.
				AddLink(next, i, len, opp, LaneBaseFor(pl, opp), 0);
				oneWay++;
				continue;
			}
			if(opp <= 0)
				oneWay++;
			AddLink(i, next, len, lanes, LaneBaseFor(pl, lanes), opp);
		}
	}

	int32 baseLinks = ms_nLinks;
	int32 reverseAdded = 0;
	for(int32 i = 0; i < baseLinks; i++){
		SLink &l = ms_aLinks[i];
		if(l.oppLanes > 0 && FindLink(l.to, l.from) < 0){
			if(AddLink(l.to, l.from, l.len, l.oppLanes, l.laneBase, 0) >= 0)
				reverseAdded++;
		}
	}

	if(ms_nLinks < 64){
		ms_nLinks = 0;
		return;
	}

	ms_aLinkCumulative[0] = 0.0f;
	for(int32 i = 0; i < ms_nLinks; i++)
		ms_aLinkCumulative[i+1] = ms_aLinkCumulative[i] + ms_aLinks[i].len;
	ms_fLinkLength = ms_aLinkCumulative[ms_nLinks];
	ms_bLinksBuilt = true;

	int32 sectors[10*10];
	memset(sectors, 0, sizeof(sectors));
	int32 quad[4] = { 0, 0, 0, 0 };
	int32 laneHist[4] = { 0, 0, 0, 0 };
	float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
	for(int32 i = 0; i < ms_nLinks; i++){
		CVector p = (NodePos(ms_aLinks[i].from) + NodePos(ms_aLinks[i].to))*0.5f;
		minX = Min(minX, p.x); maxX = Max(maxX, p.x);
		minY = Min(minY, p.y); maxY = Max(maxY, p.y);
		int32 sx = int32((p.x + 1200.0f)/240.0f);
		int32 sy = int32((p.y + 2000.0f)/380.0f);
		if(sx >= 0 && sx < 10 && sy >= 0 && sy < 10)
			sectors[sy*10+sx] = 1;
		quad[(p.y >= 0.0f ? 2 : 0) + (p.x >= 0.0f ? 1 : 0)]++;
		laneHist[Min(int32(ms_aLinks[i].lanes), 3)]++;
	}
	int32 covered = 0;
	for(int32 i = 0; i < 100; i++)
		covered += sectors[i];

	TrafficLog("links=%d base=%d reverse=%d oneway=%d skipped=%d length=%.0fm",
		ms_nLinks, baseLinks, reverseAdded, oneWay, skipped, ms_fLinkLength);
	TrafficLog("cover sectors=%d/100 nodes=%d/%d bbox=(%.0f,%.0f)-(%.0f,%.0f) quad=[sw=%d se=%d nw=%d ne=%d] lanes=[1=%d 2=%d 3+=%d]",
		covered, ThePaths.m_numCarPathNodes, int32(NUM_PATHNODES),
		minX, minY, maxX, maxY,
		quad[0], quad[1], quad[2], quad[3],
		laneHist[1], laneHist[2], laneHist[3]);
}

static int32
LinkForLength(float value)
{
	int32 lo = 0, hi = ms_nLinks;
	while(lo + 1 < hi){
		int32 mid = (lo + hi)/2;
		if(ms_aLinkCumulative[mid] <= value)
			lo = mid;
		else
			hi = mid;
	}
	if(lo < 0) lo = 0;
	if(lo >= ms_nLinks) lo = ms_nLinks - 1;
	return lo;
}

static int32
PickNextLink(int32 node, int32 prevNode)
{
	CPathNode &n = ThePaths.m_pathNodes[node];
	int32 first = n.firstLink;
	int32 count = n.numLinks;
	if(first < 0 || first + count > NUM_PATHCONNECTIONS)
		return -1;

	int32 start = CGeneral::GetRandomNumber() % count;
	for(int32 pass = 0; pass < 2; pass++){
		for(int32 i = 0; i < count; i++){
			int32 conn = first + (start + i) % count;
			int32 next = ThePaths.ConnectedNode(conn);
			if(!ValidCarNode(next) || next == node)
				continue;
			if(pass == 0 && next == prevNode)
				continue;
			int32 link = FindLink(node, next);
			if(link >= 0)
				return link;
		}
	}
	return -1;
}

// Path nodes carry VC's 0/1/2 road class, the same value the engine feeds to
// CCarCtrl::FindSpeedMultiplierWithSpeedFromNodes (1.0x / 1.5x / 2.0x). Using
// it here gives the virtual layer a per-road speed ceiling instead of one flat
// random speed, so arterials and the airport roads actually read as fast while
// narrow side streets stay slow. Extra lanes add a little more.
static float
LinkBaseSpeed(const SLink &l)
{
	int32 lim = Max(ThePaths.m_pathNodes[l.from].speedLimit,
	                ThePaths.m_pathNodes[l.to].speedLimit);
	float speed = 10.0f + float(Min(int32(l.lanes), 3))*1.2f;
	speed *= lim >= 2 ? 1.65f : lim == 1 ? 1.30f : 1.0f;
	if(l.lanes <= 1 && l.oppLanes <= 1)
		speed -= 1.5f;
	return clamp(speed, 7.0f, 24.0f);
}

static void
TeleportCar(STrafficCar &car)
{
	// GetRandomNumber is uint16; multiplying a 0..999999 modulo by it would
	// only ever reach the first ~6% of the road graph.
	float r = float(CGeneral::GetRandomNumber())*(1.0f/65535.0f)*ms_fLinkLength;
	int32 link = LinkForLength(r);
	const SLink &l = ms_aLinks[link];
	car.link = int16(link);
	car.t = float(CGeneral::GetRandomNumber() % 1000)*0.001f;
	car.speed = LinkBaseSpeed(l);
	// Most cars follow with a real hole ahead; the occasional 16-32 m gap
	// breaks the queue into platoons instead of one continuous train.
	uint16 gapRoll = CGeneral::GetRandomNumber() % 100;
	car.gap = (gapRoll < 14) ? 16.0f + float(CGeneral::GetRandomNumber() % 160)*0.1f
	                         : 7.0f + float(CGeneral::GetRandomNumber() % 90)*0.1f;
	car.laneJitter = (float(CGeneral::GetRandomNumber() % 101) - 50.0f)*0.022f;
	car.speedScale = 0.85f + float(CGeneral::GetRandomNumber() % 31)*0.01f;
	car.lane = uint8(CGeneral::GetRandomNumber() % Max(1, int32(l.lanes)));
	car.nextLink = -1;
	car.nextLane = car.lane;
	car.promotedSlot = -1;
	car.headOn = (CGeneral::GetRandomNumber() % 4) != 0;
	car.headBright = 0.55f + float(CGeneral::GetRandomNumber() % 46)*0.01f;
	car.promoteBlockUntil = 0;
	car.hiddenUntil = 0;
	car.blastActive = 0;
	car.blastStarted = 0;
	car.blastOrigin = car.blastVelocity = CVector(0.0f, 0.0f, 0.0f);
	car.blastGroundZ = car.blastFlightTime = 0.0f;
	car.blastHeading = car.blastTilt = car.blastSpin = 0.0f;
}

static void
BuildRecords(void)
{
	if(ms_bRecordsBuilt || ms_nBakedModels == 0 || !ms_bLinksBuilt)
		return;

	int32 slots[TRAFFIC3D_MAX_MODELS];
	int32 numSlots = 0;
	for(int32 i = 0; i < TRAFFIC3D_MAX_MODELS; i++)
		if(ms_aModels[i].baked)
			slots[numSlots++] = i;
	if(numSlots == 0)
		return;

	ms_nCars = TRAFFIC3D_ACTIVE_CARS;
	for(int32 i = 0; i < ms_nCars; i++){
		STrafficCar &car = ms_aCars[i];
		TeleportCar(car);
		car.modelSlot = uint8(slots[i % numSlots]);
		car.colour = uint8(CGeneral::GetRandomNumber() % ARRAY_SIZE(aTrafficColours));
		// A few genuinely slow drivers keep the lanes from reading as a
		// constant-speed conveyor; they now slow via speedScale so the
		// per-road ceiling is still respected.
		if((CGeneral::GetRandomNumber() & 7) == 0)
			car.speedScale = 0.78f;
	}
	ms_bRecordsBuilt = true;

	int32 sectors[10*10];
	memset(sectors, 0, sizeof(sectors));
	for(int32 i = 0; i < ms_nCars; i++){
		CVector p = CurrentCarPos(ms_aCars[i]);
		int32 sx = int32((p.x + 1200.0f)/240.0f);
		int32 sy = int32((p.y + 2000.0f)/380.0f);
		if(sx >= 0 && sx < 10 && sy >= 0 && sy < 10)
			sectors[sy*10+sx] = 1;
	}
	int32 covered = 0;
	for(int32 i = 0; i < 100; i++)
		covered += sectors[i];

	TrafficLog("records=%d models=%d colours=%d sectors=%d/100 spacing=%.0fm",
		ms_nCars, numSlots, int32(ARRAY_SIZE(aTrafficColours)), covered,
		ms_fLinkLength/float(ms_nCars));
}

static void
ReleaseGpuModel(SModelGpu &g)
{
	if(g.vb){ g.vb->Release(); g.vb = nil; }
	if(g.ib){ g.ib->Release(); g.ib = nil; }
	if(g.inst){ g.inst->Release(); g.inst = nil; }
	g.numVerts = g.numIndices = g.numMeshes = 0;
}

static bool
EnsureGpuModel(int32 slot)
{
	SModelGpu &g = ms_aGpu[slot];
	STrafficModelCpu &m = ms_aModels[slot];
	if(g.vb && g.ib && g.inst)
		return true;
	if(!m.baked)
		return false;
	ReleaseGpuModel(g);

	if(FAILED(d3ddevice->CreateVertexBuffer(m.numVerts*TRAFFIC3D_VERT_STRIDE,
			D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &g.vb, nil)))
		return false;
	void *p = nil;
	if(FAILED(g.vb->Lock(0, 0, &p, 0))){
		ReleaseGpuModel(g);
		return false;
	}
	memcpy(p, m.vertices, size_t(m.numVerts)*TRAFFIC3D_VERT_STRIDE);
	g.vb->Unlock();

	if(FAILED(d3ddevice->CreateIndexBuffer(m.numIndices*sizeof(uint16),
			D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &g.ib, nil))){
		ReleaseGpuModel(g);
		return false;
	}
	if(FAILED(g.ib->Lock(0, 0, &p, 0))){
		ReleaseGpuModel(g);
		return false;
	}
	memcpy(p, m.indices, size_t(m.numIndices)*sizeof(uint16));
	g.ib->Unlock();

	if(FAILED(d3ddevice->CreateVertexBuffer(TRAFFIC3D_MAX_INST*TRAFFIC3D_INST_STRIDE,
			D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &g.inst, nil))){
		ReleaseGpuModel(g);
		return false;
	}

	g.numVerts = m.numVerts;
	g.numIndices = m.numIndices;
	g.numMeshes = m.numMeshes;
	for(int32 i = 0; i < m.numMeshes; i++){
		g.meshFirst[i] = m.meshes[i].firstIndex;
		g.meshCount[i] = m.meshes[i].numIndices;
	}
	return true;
}

static void
ReleaseModelCpu(STrafficModelCpu &m)
{
	for(int32 i = 0; i < m.numMeshes; i++)
		if(m.meshes[i].texture)
			((rw::Texture*)m.meshes[i].texture)->destroy();
	free(m.vertices);
	free(m.indices);
	memset(&m, 0, sizeof(m));
}

struct SAtomicList
{
	RpAtomic *atomics[32];
	int32 count;
};

static RpAtomic*
CollectAtomicCB(RpAtomic *atomic, void *data)
{
	SAtomicList *list = (SAtomicList*)data;
	if(list->count < 32)
		list->atomics[list->count++] = atomic;
	return atomic;
}

static bool
BakeModel(int32 slot, int32 modelId)
{
	if(!CStreaming::HasModelLoaded(modelId))
		return false;
	CBaseModelInfo *base = CModelInfo::GetModelInfo(modelId);
	if(base == nil)
		return false;
	CVehicleModelInfo *info = (CVehicleModelInfo*)base;
	RpClump *clump = (RpClump*)base->CreateInstance();
	if(clump == nil)
		return false;

	RwFrameUpdateObjects(RpClumpGetFrame(clump));

	SAtomicList list;
	list.count = 0;
	RpClumpForAllAtomics(clump, CollectAtomicCB, &list);
	if(list.count == 0){
		RpClumpDestroy(clump);
		return false;
	}

	int32 totalVerts = 0;
	int32 totalIndices = 0;
	int32 totalMeshes = 0;
	for(int32 a = 0; a < list.count; a++){
		RpGeometry *geo = RpAtomicGetGeometry(list.atomics[a]);
		if(geo == nil)
			continue;
		int32 nv = RpGeometryGetNumVertices(geo);
		if(nv <= 0 || nv > TRAFFIC3D_MAX_VERTS)
			continue;
		rw::MeshHeader *mh = geo->meshHeader;
		if(mh == nil)
			continue;
		rw::Mesh *meshes = mh->getMeshes();
		bool strip = (mh->flags & rw::MeshHeader::TRISTRIP) != 0;
		for(int32 i = 0; i < mh->numMeshes && totalMeshes < TRAFFIC3D_MAX_MESHES; i++){
			int32 ni = strip ? int32(meshes[i].numIndices)*3 : int32(meshes[i].numIndices);
			if(ni <= 0)
				continue;
			totalMeshes++;
			totalIndices += ni;
		}
		totalVerts += nv;
	}
	if(totalVerts <= 0 || totalVerts > TRAFFIC3D_MAX_VERTS || totalIndices <= 0){
		RpClumpDestroy(clump);
		return false;
	}

	STrafficModelCpu &out = ms_aModels[slot];
	ReleaseModelCpu(out);
	out.modelId = modelId;
	out.vertices = (uint8*)malloc(size_t(totalVerts)*TRAFFIC3D_VERT_STRIDE);
	out.indices = (uint16*)malloc(size_t(totalIndices)*sizeof(uint16));
	if(out.vertices == nil || out.indices == nil){
		ReleaseModelCpu(out);
		RpClumpDestroy(clump);
		return false;
	}
	memset(out.vertices, 0, size_t(totalVerts)*TRAFFIC3D_VERT_STRIDE);
	out.numVerts = totalVerts;
	out.numIndices = totalIndices;

	int32 vbase = 0;
	int32 ibase = 0;
	int32 meshWrite = 0;
	STrafficMeshCpu rawMeshes[TRAFFIC3D_MAX_MESHES];
	memset(rawMeshes, 0, sizeof(rawMeshes));
	float minZ = 1e9f;

	for(int32 a = 0; a < list.count && meshWrite < TRAFFIC3D_MAX_MESHES; a++){
		RpAtomic *atomic = list.atomics[a];
		RpGeometry *geo = RpAtomicGetGeometry(atomic);
		if(geo == nil)
			continue;
		int32 nv = RpGeometryGetNumVertices(geo);
		if(nv <= 0 || vbase + nv > totalVerts)
			continue;
		rw::MeshHeader *mh = geo->meshHeader;
		if(mh == nil)
			continue;
		const RwV3d *pos = geo->morphTargets[0].vertices;
		const RwV3d *nrm = geo->morphTargets[0].normals;
		const RwTexCoords *uv = RpGeometryGetVertexTexCoords(geo, rwTEXTURECOORDINATEINDEX0);
		if(pos == nil || nrm == nil)
			continue;

		RwMatrix *ltm = RwFrameGetLTM(RpAtomicGetFrame(atomic));
		for(int32 v = 0; v < nv; v++){
			RwV3d wp, wn;
			RwV3dTransformPoints(&wp, &pos[v], 1, ltm);
			// librw has no RwV3dTransformVectors; the normal only needs the 3x3
			// part of the same row-vector matrix.
			wn.x = nrm[v].x*ltm->right.x + nrm[v].y*ltm->up.x + nrm[v].z*ltm->at.x;
			wn.y = nrm[v].x*ltm->right.y + nrm[v].y*ltm->up.y + nrm[v].z*ltm->at.y;
			wn.z = nrm[v].x*ltm->right.z + nrm[v].y*ltm->up.z + nrm[v].z*ltm->at.z;
			float nl = sqrtf(wn.x*wn.x + wn.y*wn.y + wn.z*wn.z);
			if(nl > 1e-6f){ wn.x /= nl; wn.y /= nl; wn.z /= nl; }
			if(wp.z < minZ)
				minZ = wp.z;
			float *d = (float*)(out.vertices + size_t(vbase+v)*TRAFFIC3D_VERT_STRIDE);
			d[0] = wp.x; d[1] = wp.y; d[2] = wp.z;
			d[3] = wn.x; d[4] = wn.y; d[5] = wn.z;
			d[6] = uv ? uv[v].u : 0.0f;
			d[7] = uv ? uv[v].v : 0.0f;
			d[8] = 0.12f;
			*(uint32*)(out.vertices + size_t(vbase+v)*TRAFFIC3D_VERT_STRIDE + 36) = 0xFFFFFFFF;
		}

		bool strip = (mh->flags & rw::MeshHeader::TRISTRIP) != 0;
		rw::Mesh *meshes = mh->getMeshes();
		for(int32 i = 0; i < mh->numMeshes && meshWrite < TRAFFIC3D_MAX_MESHES; i++){
			rw::Mesh &mesh = meshes[i];
			rw::Material *mat = mesh.material;
			RwTexture *tex = mat ? mat->texture : nil;
			if(tex == nil)
				tex = gpWhiteTexture;
			if(tex)
				tex->addRef();

			const RwRGBA *mc = mat ? RpMaterialGetColor(mat) : nil;
			uint32 matCol = mc ? D3DCOLOR_ARGB(mc->alpha, mc->red, mc->green, mc->blue) : 0xFFFFFFFF;
			float tint = 0.12f;
			if(mc && mc->red > 205 && mc->green > 205 && mc->blue > 205)
				tint = 1.0f;	// body paint materials were reset to white by FindEditableMaterialList

			STrafficMeshCpu &dst = rawMeshes[meshWrite++];
			dst.firstIndex = ibase;
			dst.texture = tex;

			const uint16 *src = mesh.indices;
			uint32 n = mesh.numIndices;
			if(strip){
				for(uint32 k = 0; k + 2 < n; k++){
					uint16 ia = src[k], ib = src[k+1], ic = src[k+2];
					if(ia == 0xFFFF || ib == 0xFFFF || ic == 0xFFFF)
						continue;
					if(ia == ib || ib == ic || ia == ic)
						continue;
					if(k & 1){ uint16 t = ib; ib = ic; ic = t; }
					if(ia >= nv || ib >= nv || ic >= nv)
						continue;
					out.indices[ibase++] = uint16(vbase + ia);
					out.indices[ibase++] = uint16(vbase + ib);
					out.indices[ibase++] = uint16(vbase + ic);
					uint16 ids[3] = { ia, ib, ic };
					for(int32 q = 0; q < 3; q++){
						uint8 *vp = out.vertices + size_t(vbase+ids[q])*TRAFFIC3D_VERT_STRIDE;
						*(float*)(vp + 32) = tint;
						*(uint32*)(vp + 36) = matCol;
					}
				}
			}else{
				for(uint32 k = 0; k + 2 < n; k += 3){
					uint16 ia = src[k], ib = src[k+1], ic = src[k+2];
					if(ia >= nv || ib >= nv || ic >= nv)
						continue;
					out.indices[ibase++] = uint16(vbase + ia);
					out.indices[ibase++] = uint16(vbase + ib);
					out.indices[ibase++] = uint16(vbase + ic);
					uint16 ids[3] = { ia, ib, ic };
					for(int32 q = 0; q < 3; q++){
						uint8 *vp = out.vertices + size_t(vbase+ids[q])*TRAFFIC3D_VERT_STRIDE;
						*(float*)(vp + 32) = tint;
						*(uint32*)(vp + 36) = matCol;
					}
				}
			}
			dst.numIndices = ibase - dst.firstIndex;
		}
		vbase += nv;
	}

	out.numIndices = ibase;

	// One draw per material is far too many: a single car DFF can carry 96
	// material ranges, which turned 14 models into ~1200 draw calls. All the
	// per-material colour and tint is already baked into the vertices, so ranges
	// that share a texture can be concatenated into one draw.
	uint16 *merged = (uint16*)malloc(size_t(ibase)*sizeof(uint16));
	if(merged == nil){
		for(int32 r = 0; r < meshWrite; r++)
			if(rawMeshes[r].texture)
				((rw::Texture*)rawMeshes[r].texture)->destroy();
		ReleaseModelCpu(out);
		RpClumpDestroy(clump);
		return false;
	}
	int32 mergedWrite = 0;
	int32 mergedMeshes = 0;
	for(int32 r = 0; r < meshWrite; r++){
		if(rawMeshes[r].numIndices <= 0){
			if(rawMeshes[r].texture)
				((rw::Texture*)rawMeshes[r].texture)->destroy();
			continue;
		}
		int32 group = -1;
		for(int32 k = 0; k < mergedMeshes; k++)
			if(out.meshes[k].texture == rawMeshes[r].texture){ group = k; break; }
		if(group < 0){
			group = mergedMeshes++;
			out.meshes[group].firstIndex = mergedWrite;
			out.meshes[group].numIndices = 0;
			out.meshes[group].texture = rawMeshes[r].texture;
		}else if(rawMeshes[r].texture){
			// The group already owns one reference for this texture.
			((rw::Texture*)rawMeshes[r].texture)->destroy();
		}
		memcpy(merged + mergedWrite, out.indices + rawMeshes[r].firstIndex,
			size_t(rawMeshes[r].numIndices)*sizeof(uint16));
		mergedWrite += rawMeshes[r].numIndices;
		out.meshes[group].numIndices += rawMeshes[r].numIndices;
	}
	free(out.indices);
	out.indices = merged;
	out.numIndices = mergedWrite;
	out.numMeshes = mergedMeshes;

	out.groundOffset = (minZ < 1e8f && fabsf(minZ) < 8.0f) ? -minZ : 0.0f;
	out.head = info->m_positions[CAR_POS_HEADLIGHTS];
	out.tail = info->m_positions[CAR_POS_TAILLIGHTS];
	out.hasLights = out.head.MagnitudeSqr() > 0.01f && out.tail.MagnitudeSqr() > 0.01f;
	out.forwardSign = out.head.y >= 0.0f ? 1.0f : -1.0f;
	out.baked = true;

	TrafficLog("bake slot=%d model=%d verts=%d idx=%d materials=%d draws=%d off=%.2f head=(%.2f %.2f %.2f) tail=(%.2f %.2f %.2f)",
		slot, modelId, out.numVerts, out.numIndices, meshWrite, out.numMeshes, out.groundOffset,
		out.head.x, out.head.y, out.head.z, out.tail.x, out.tail.y, out.tail.z);

	RpClumpDestroy(clump);
	return out.numIndices > 0 && out.numMeshes > 0;
}

static void
RequestAndBakeModels(uint32 now)
{
	if(!ms_bModelsRequested){
		ms_bModelsRequested = true;
		for(int32 i = 0; i < TRAFFIC3D_MAX_MODELS; i++){
			int32 mi = aTrafficModels[i];
			if(CModelInfo::IsCarModel(mi) && !CStreaming::HasModelLoaded(mi))
				CStreaming::RequestModel(mi, STREAMFLAGS_DEPENDENCY);
		}
		ms_nNextModelRequest = now + 1000;
	}

	if(now >= ms_nNextModelRequest){
		ms_nNextModelRequest = now + 1000;
		for(int32 i = 0; i < TRAFFIC3D_MAX_MODELS; i++){
			int32 mi = aTrafficModels[i];
			if(CModelInfo::IsCarModel(mi) && !CStreaming::HasModelLoaded(mi))
				CStreaming::RequestModel(mi, STREAMFLAGS_DEPENDENCY);
		}
	}

	// Bake at most one model per frame; each bake clones a clump and copies a
	// few thousand vertices, not something to do for the whole set in one tick.
	// The rotating cursor must not permanently skip a model that is still
	// streaming: several slots usually become resident a frame apart.
	for(int32 pass = 0; pass < TRAFFIC3D_MAX_MODELS; pass++){
		int32 slot = (ms_nModelCursor + pass) % TRAFFIC3D_MAX_MODELS;
		if(ms_aModels[slot].baked)
			continue;
		int32 mi = aTrafficModels[slot];
		if(!CModelInfo::IsCarModel(mi) || !CStreaming::HasModelLoaded(mi))
			continue;
		if(BakeModel(slot, mi)){
			ms_nBakedModels++;
			ms_nModelCursor = (slot + 1) % TRAFFIC3D_MAX_MODELS;
			return;
		}
	}
	ms_nModelCursor = (ms_nModelCursor + 1) % TRAFFIC3D_MAX_MODELS;
}

static float
LinkCongestion(const SLink &l)
{
	if(l.congAmp <= 0.0f)
		return 0.0f;
	// Squared slow sine gives long quiet stretches and short pronounced peaks;
	// phase/frequency are per link, so the peaks move around the map.
	float s = 0.5f + 0.5f*Sin(ms_fSimTime*l.congFreq + l.congPhase);
	return l.congAmp*s*s;
}

// Body pose implied by a record's current link/t/lane. Promotion and the
// per-frame rail drive both use this, so a real car never jumps between the
// record's straight link position and the curve the rail drive follows.
static bool
ComputeDrivePose(const STrafficCar &car, CVector &outPos, CVector &outDir, float &outSpeed)
{
	if(car.link < 0 || car.link >= ms_nLinks)
		return false;
	const SLink &l = ms_aLinks[car.link];
	if(l.len < 0.5f)
		return false;

	CVector a = NodePos(l.from);
	CVector b = NodePos(l.to);
	float dx = b.x - a.x;
	float dy = b.y - a.y;
	float len2 = dx*dx + dy*dy;
	if(len2 < 1e-4f)
		return false;
	float invLen = 1.0f/sqrtf(len2);
	dx *= invLen;
	dy *= invLen;

	// Endpoint B belongs to the following link: its lane and heading are what
	// the record will have one frame after crossing the node, so the curve
	// already fans out towards the next lane instead of snapping sideways.
	float nextX = dx;
	float nextY = dy;
	float nextBase = l.laneBase;
	int32 lane = clamp(int32(car.lane), 0, Max(1, int32(l.lanes)) - 1);
	int32 nextLane = lane;
	if(car.nextLink >= 0 && car.nextLink < ms_nLinks){
		const SLink &nl = ms_aLinks[car.nextLink];
		float nx = NodePos(nl.to).x - NodePos(nl.from).x;
		float ny = NodePos(nl.to).y - NodePos(nl.from).y;
		float nlen2 = nx*nx + ny*ny;
		if(nlen2 > 1e-4f){
			float ninv = 1.0f/sqrtf(nlen2);
			nextX = nx*ninv;
			nextY = ny*ninv;
			nextBase = nl.laneBase;
			nextLane = clamp(int32(car.nextLane), 0, Max(1, int32(nl.lanes)) - 1);
		}
	}

	float offA = l.laneBase + float(lane)*5.0f + car.laneJitter;
	float offB = nextBase + float(nextLane)*5.0f + car.laneJitter;
	CVector pa(a.x + dy*offA, a.y - dx*offA, 0.0f);
	CVector pb(b.x + nextY*offB, b.y - nextX*offB, 0.0f);
	CVector dirA(dx, dy, 0.0f);
	CVector dirB(nextX, nextY, 0.0f);

	float speed = car.speed*car.speedScale*(1.0f - 0.88f*LinkCongestion(l));
	speed = clamp(speed, 1.5f, 30.0f);
	int32 spend = int32(clamp(
		CCurves::CalcSpeedScaleFactor(&pa, &pb, dx, dy, nextX, nextY)*(1000.0f/speed),
		100.0f, 8000.0f));

	float t = clamp(car.t, 0.0f, 0.999f);
	CVector pos, dir;
	CCurves::CalcCurvePoint(&pa, &pb, &dirA, &dirB, t, spend, &pos, &dir);
	// DragCarToPoint treats its target as the nose of the car (it keeps the
	// body 1.5 m behind it), while a record marks the body centre. Offset the
	// target so the real body centre sits where the record's curve is.
	float dirMag = sqrtf(dir.x*dir.x + dir.y*dir.y);
	if(dirMag > 1e-4f){
		pos.x += dir.x*(1.5f/dirMag);
		pos.y += dir.y*(1.5f/dirMag);
	}
	pos.z = a.z + (b.z - a.z)*t;
	outPos = pos;
	outDir = dir;
	outSpeed = speed;
	return true;
}

// A promoted real car is driven straight from its record every frame. The
// record has already resolved lane, next link, spacing and speed, so the car
// must follow that curve instead of picking its own path nodes: the rail AI
// used to re-route promoted cars through different links at different speeds,
// which is what turned an approaching convoy into a jam. This is the only
// writer of a promoted car's position while it is owned by Traffic3D.
bool
Traffic3D::DrivePromotedCar(CVehicle *veh)
{
	if(veh != nil && CNuclearBomb::IsLaunched(veh))
		return true;
	if(ms_nPromoted <= 0 || veh == nil)
		return false;
	int32 poolIdx = CPools::GetVehiclePool()->GetJustIndex_NoFreeAssert(veh);
	if(poolIdx < 0 || poolIdx >= NUMVEHICLES)
		return false;
	int32 slot = ms_aVehToPromotion[poolIdx];
	if(slot < 0 || slot >= ms_nPromoted)
		return false;
	SPromotedTraffic &p = ms_aPromoted[slot];
	if(p.veh != veh)
		return false;
	int32 rec = p.record;
	if(rec < 0 || rec >= ms_nCars)
		return false;
	STrafficCar &car = ms_aCars[rec];
	if(car.promotedSlot != slot)
		return false;
	// Defensive: a car that has already been wrecked or switched to physics
	// must never be dragged back onto the rail path. The demotion pass will
	// hand it to the engine on this or the next frame.
	if(veh->GetStatus() != STATUS_SIMPLE || veh->bRenderScorched)
		return false;

	CVector pos, dir;
	float speed;
	if(!ComputeDrivePose(car, pos, dir, speed))
		return false;
	pos.z = 15.0f;
	CCarCtrl::DragCarToPoint(veh, &pos);
	veh->SetMoveSpeed(dir / GAME_SPEED_TO_CARAI_SPEED);

	// CCarAI and the gearbox read these between rail updates; a leftover WAIT
	// would stop the car for a frame every time the engine sets one.
	CAutoPilot &ap = veh->AutoPilot;
	ap.m_fMaxTrafficSpeed = speed;
	ap.m_nCruiseSpeed = uint8(clamp(speed, 6.0f, 30.0f));
	ap.m_nTempAction = TEMPACT_NONE;
	return true;
}

static bool
CarOrderLess(int32 a, int32 b)
{
	const STrafficCar &ca = ms_aCars[a];
	const STrafficCar &cb = ms_aCars[b];
	if(ca.link != cb.link)
		return ca.link < cb.link;
	if(ca.lane != cb.lane)
		return ca.lane < cb.lane;
	return ca.t < cb.t;
}

static int32
ChooseLane(int32 link, int32 prevLane)
{
	int32 lanes = Max(1, int32(ms_aLinks[link].lanes));
	uint16 r = CGeneral::GetRandomNumber();
	if((r & 31) == 0)
		return int32(CGeneral::GetRandomNumber() % lanes);
	return Min(prevLane, lanes - 1);
}

static void DemotePromotion(int32 slot, bool deleteVehicle, bool relocate);

static void
AdvanceCars(float dt)
{
	if(dt <= 0.0f)
		return;
	if(dt > 0.15f)
		dt = 0.15f;

	ms_fSimTime += dt;
	memset(ms_aLaneEnter, 0, sizeof(ms_aLaneEnter));
	int32 slow = 0;

	for(int32 i = 0; i < ms_nCars; i++){
		STrafficCar &car = ms_aCars[i];
		if(car.blastActive || CTimer::GetTimeInMilliseconds() < car.hiddenUntil)
			continue;
		if(car.link < 0 || car.link >= ms_nLinks)
			continue;
		if(car.promotedSlot >= 0 && car.promotedSlot < ms_nPromoted){
			CVehicle *veh = ms_aPromoted[car.promotedSlot].veh;
			if(veh != nil && CPools::GetVehiclePool()->IsValidEntry(veh) && CNuclearBomb::IsLaunched(veh)){
				car.hiddenUntil = CTimer::GetTimeInMilliseconds() + 4000;
				continue;
			}
		}
		const SLink &current = ms_aLinks[car.link];
		if(current.len < 0.1f)
			continue;

		float cong = LinkCongestion(current);
		float speed = car.speed*car.speedScale*(1.0f - 0.88f*cong);
		if(speed < 1.0f)
			speed = 1.0f;
		if(speed < car.speed*0.5f)
			slow++;

		float advance = speed*dt/current.len;
		// Pick the following link as soon as the car enters a link. The choice
		// fixes the next lane too, and the promoted body's curve fans out from
		// the current lane to that one across the whole link; waiting until
		// the last metres would make the real car hop sideways mid-link.
		if(car.nextLink < 0){
			int32 chosen = PickNextLink(current.to, current.from);
			if(chosen >= 0){
				car.nextLink = int16(chosen);
				car.nextLane = uint8(ChooseLane(chosen, car.lane));
			}
		}
		bool hold = false;
		if(car.nextLink >= 0 && car.t + advance >= 1.0f){
			int32 nl = car.nextLink;
			int32 key = nl*4 + car.nextLane;
			uint8 minByte = ms_aLaneMinT[key];
			float gap = Max(TRAFFIC3D_MIN_GAP, car.gap);
			bool occupied = minByte != 255 &&
				float(minByte)*(1.0f/255.0f)*ms_aLinks[nl].len < gap;
			if(occupied || ms_aLaneEnter[key] != 0)
				hold = true;
		}
		if(hold)
			continue;

		car.t += advance;
		int32 guard = 0;
		while(car.t >= 1.0f && guard++ < 4){
			const SLink &cur = ms_aLinks[car.link];
			int32 nextLink = car.nextLink;
			if(nextLink < 0)
				nextLink = PickNextLink(cur.to, cur.from);
			if(nextLink < 0){
				// A promoted record has no successor to follow. Hand the real
				// car back before moving the record (keeping the car in the
				// world: deleting a live body from inside the sim loop is not
				// worth the risk). RelocateRecordFar already moved the record
				// out of the bubble; teleporting it again could drop it right
				// back next to the player.
				if(car.promotedSlot >= 0){
					DemotePromotion(car.promotedSlot, false, true);
					break;
				}
				TeleportCar(car);
				break;
			}
			int32 nextLane = car.nextLink >= 0 ? int32(car.nextLane)
			                                   : ChooseLane(nextLink, car.lane);
			uint16 r = CGeneral::GetRandomNumber();
			// One car per lane per frame: the gate check above already made
			// sure the first slot is clear.
			ms_aLaneEnter[nextLink*4 + nextLane] = 1;
			car.t -= 1.0f;
			car.link = int16(nextLink);
			car.speed = LinkBaseSpeed(ms_aLinks[nextLink]);
			car.nextLink = -1;
			car.lane = uint8(nextLane);
			if((r & 3) == 0)
				car.laneJitter = (float(CGeneral::GetRandomNumber() % 101) - 50.0f)*0.022f;
			if((r & 255) == 0)
				car.headOn ^= 1;
		}
		if(car.t > 2.0f)
			TeleportCar(car);
	}

	// Sort by link/lane and keep a minimum gap inside each lane. Without this,
	// cars with different speeds slide through each other on the same stretch.
	// Promoted records take part like any other car: their real bodies are
	// placed from these very t values, so skipping them here would let the
	// handoff and the virtual queue overlap.
	int32 orderCount = 0;
	for(int32 i = 0; i < ms_nCars; i++)
		if(!ms_aCars[i].blastActive && CTimer::GetTimeInMilliseconds() >= ms_aCars[i].hiddenUntil)
			ms_aCarOrder[orderCount++] = i;
	std::sort(ms_aCarOrder, ms_aCarOrder + orderCount, CarOrderLess);

	int32 blocked = 0;
	memset(ms_aLaneMinT, 0xFF, sizeof(ms_aLaneMinT));
	int32 i = 0;
	while(i < orderCount){
		int32 j = i + 1;
		int32 link = ms_aCars[ms_aCarOrder[i]].link;
		uint8 lane = ms_aCars[ms_aCarOrder[i]].lane;
		while(j < orderCount && ms_aCars[ms_aCarOrder[j]].link == link &&
		      ms_aCars[ms_aCarOrder[j]].lane == lane)
			j++;
		float len = (link >= 0 && link < ms_nLinks) ? ms_aLinks[link].len : 0.0f;
		if(len > 0.1f){
			for(int32 k = j - 2; k >= i; k--){
				STrafficCar &behind = ms_aCars[ms_aCarOrder[k]];
				const STrafficCar &ahead = ms_aCars[ms_aCarOrder[k + 1]];
				// A short link cannot hold a long gap; cap it so the follower
				// does not get pinned at t=0 and stack on the car behind it.
				float gap = Min(Max(TRAFFIC3D_MIN_GAP, behind.gap), len*0.8f);
				float maxT = ahead.t - gap/len;
				if(behind.t > maxT){
					behind.t = maxT > 0.0f ? maxT : 0.0f;
					blocked++;
				}
			}
		}
		if(link >= 0 && link < ms_nLinks && lane < 4){
			float mt = clamp(ms_aCars[ms_aCarOrder[i]].t, 0.0f, 1.0f);
			ms_aLaneMinT[link*4 + lane] = uint8(mt*255.0f);
		}
		i = j;
	}
	ms_nLastBlocked = blocked;
	ms_nLastSlow = slow;
}

static float
NightFactor(void)
{
	float hour = float(CClock::GetHours()) + float(CClock::GetMinutes())/60.0f;
	if(hour >= 20.0f || hour < 5.0f)
		return 1.0f;
	if(hour >= 18.0f)
		return (hour - 18.0f)*0.5f;
	if(hour < 7.0f)
		return 1.0f - (hour - 5.0f)*0.5f;
	return 0.0f;
}

// ---------------------------------------------------------------------------
// Real-vehicle handoff
//
// The instanced layer cannot be hit, so a record that the player is about to
// see up close is swapped for a real CAutomobile built from the same model. The
// spawn position, heading and speed are copied from the record, which makes the
// swap invisible: the virtual body stops being drawn the same frame the real
// car starts. While promoted, the record's link/t follow the real car, so the
// virtual queue behind it keeps a believable gap instead of driving through the
// handoff. On demotion the record remains where the car ended up. Weapon and
// explosion hooks promote specific records before their own ray/damage pass, so
// shots and blasts land on real, damageable vehicles.
// ---------------------------------------------------------------------------

static bool
PromotedVehicleAimedAt(CVehicle *veh)
{
	CPed *player = FindPlayerPed();
	return player != nil && (veh == player->m_pPointGunAt || veh == player->m_pSeekTarget);
}

static void
BuildVehicleColourMap(void)
{
	ms_bColourMapBuilt = true;
	for(int32 i = 0; i < 16; i++){
		uint32 c = aTrafficColours[i];
		int32 cr = (c >> 16) & 0xFF;
		int32 cg = (c >> 8) & 0xFF;
		int32 cb = c & 0xFF;
		int32 best = 0;
		int32 bestD = 0x7FFFFFFF;
		for(int32 j = 0; j < 256; j++){
			RwRGBA &t = CVehicleModelInfo::ms_vehicleColourTable[j];
			int32 dr = int32(t.red) - cr;
			int32 dg = int32(t.green) - cg;
			int32 db = int32(t.blue) - cb;
			int32 d = dr*dr + dg*dg + db*db;
			if(d < bestD){
				bestD = d;
				best = j;
			}
		}
		ms_aColourMap[i] = best;
	}
}

// Nearest link that runs in roughly the same direction as the real car. Both
// travel directions exist in the graph, so the dot product is what keeps a
// demoted car from flipping onto the oncoming lane.
static int32
FindNearestTrafficLink(const CVector &pos, const CVector &forward, float &outT, float &outOffset)
{
	int32 best = -1;
	float bestD2 = 1e9f;
	for(int32 i = 0; i < ms_nLinks; i++){
		const SLink &l = ms_aLinks[i];
		CVector a = NodePos(l.from);
		CVector b = NodePos(l.to);
		float dx = b.x - a.x;
		float dy = b.y - a.y;
		float len2 = dx*dx + dy*dy;
		if(len2 < 1e-4f)
			continue;
		float invLen = 1.0f/sqrtf(len2);
		if(forward.x*dx*invLen + forward.y*dy*invLen < 0.25f)
			continue;
		float t = ((pos.x - a.x)*dx + (pos.y - a.y)*dy)/len2;
		t = clamp(t, 0.0f, 1.0f);
		float ex = pos.x - (a.x + dx*t);
		float ey = pos.y - (a.y + dy*t);
		float ez = pos.z - (a.z + (b.z - a.z)*t);
		float off = ex*dy*invLen - ey*dx*invLen;
		if(fabsf(off) > 30.0f || fabsf(ez) > 14.0f)
			continue;
		float d2 = ex*ex + ey*ey + ez*ez*0.25f;
		if(d2 < bestD2){
			bestD2 = d2;
			best = i;
			outT = t;
			outOffset = off;
		}
	}
	return best;
}

static void
RelocateRecordFar(STrafficCar &car, const CVector &avoid)
{
	ms_nRelocations++;
	// Record would otherwise reappear exactly where its car vanished.
	float min2 = TRAFFIC3D_DEMOTE_DIST*TRAFFIC3D_DEMOTE_DIST;
	for(int32 tries = 0; tries < 12; tries++){
		TeleportCar(car);
		CVector pos = CurrentCarPos(car);
		float dx = pos.x - avoid.x;
		float dy = pos.y - avoid.y;
		if(dx*dx + dy*dy >= min2)
			return;
	}
}

static void
UpdateTrafficBlasts(uint32 now)
{
	int32 retired = 0;
	for(int32 i = 0; i < ms_nCars && retired < TRAFFIC3D_PROMOTE_PER_TICK; i++){
		STrafficCar &car = ms_aCars[i];
		if(!car.blastActive || now - car.blastStarted < 20000)
			continue;
		RelocateRecordFar(car, FindPlayerCentreOfWorld(CWorld::PlayerInFocus));
		car.hiddenUntil = now + 4000;
		retired++;
	}
}

// Project onto one known link. This is the hot path: a promoted car almost
// always stays on the record's current link or moves onto a neighbour.
static bool
ProjectOnLink(int32 link, const CVector &pos, const CVector &forward, float &outT, float &outOffset)
{
	if(link < 0 || link >= ms_nLinks)
		return false;
	const SLink &l = ms_aLinks[link];
	CVector a = NodePos(l.from);
	CVector b = NodePos(l.to);
	float dx = b.x - a.x;
	float dy = b.y - a.y;
	float len2 = dx*dx + dy*dy;
	if(len2 < 1e-4f)
		return false;
	float invLen = 1.0f/sqrtf(len2);
	if(forward.x*dx*invLen + forward.y*dy*invLen < 0.25f)
		return false;
	float t = ((pos.x - a.x)*dx + (pos.y - a.y)*dy)/len2;
	if(t < -0.03f || t > 1.03f)
		return false;
	float ex = pos.x - (a.x + dx*t);
	float ey = pos.y - (a.y + dy*t);
	float ez = pos.z - (a.z + (b.z - a.z)*t);
	float off = ex*dy*invLen - ey*dx*invLen;
	if(fabsf(off) > 10.0f || fabsf(ez) > 9.0f)
		return false;
	outT = clamp(t, 0.0f, 0.995f);
	outOffset = off;
	return true;
}

static bool
SyncRecordFromVehicle(int32 rec, CVehicle *veh, bool updateSpeed)
{
	if(rec < 0 || rec >= ms_nCars || veh == nil)
		return false;
	STrafficCar &car = ms_aCars[rec];
	CVector fwd = veh->GetForward();
	fwd.z = 0.0f;
	if(fwd.MagnitudeSqr() < 1e-5f)
		return false;
	fwd.Normalise();

	CVector pos = veh->GetPosition();
	float t, off;
	int32 link = -1;
	if(car.link >= 0 && car.link < ms_nLinks && ProjectOnLink(car.link, pos, fwd, t, off))
		link = car.link;

	if(link < 0 && car.link >= 0 && car.link < ms_nLinks){
		// Continuing traffic picks a link starting at the end of the current
		// one. Checking those few neighbours avoids scanning the whole graph
		// for every promoted car on every sync tick.
		int32 ends[2] = { ms_aLinks[car.link].to, ms_aLinks[car.link].from };
		for(int32 e = 0; e < 2 && link < 0; e++){
			CPathNode &n = ThePaths.m_pathNodes[ends[e]];
			for(int32 i = 0; i < n.numLinks; i++){
				int32 next = ThePaths.ConnectedNode(n.firstLink + i);
				int32 candidate = FindLink(ends[e], next);
				if(candidate >= 0 && ProjectOnLink(candidate, pos, fwd, t, off)){
					link = candidate;
					break;
				}
			}
		}
	}

	if(link < 0)
		link = FindNearestTrafficLink(pos, fwd, t, off);
	if(link < 0)
		return false;

	const SLink &l = ms_aLinks[link];
	int32 lanes = Max(1, int32(l.lanes));
	float laneF = (off - l.laneBase)*(1.0f/5.0f);
	int32 lane = int32(laneF >= 0.0f ? laneF + 0.5f : laneF - 0.5f);
	lane = clamp(lane, 0, lanes - 1);
	car.link = int16(link);
	car.t = t;
	car.lane = uint8(lane);
	// The real AI uses its own lane centres; keep only the small residual so the
	// instance resumes from the same spot without hopping lanes.
	car.laneJitter = clamp(off - l.laneBase - lane*5.0f, -1.2f, 1.2f);
	car.nextLink = -1;
	car.nextLane = car.lane;
	if(updateSpeed){
		float speed = DotProduct(veh->GetMoveSpeed(), veh->GetForward())*50.0f;
		car.speed = clamp(speed, 2.0f, 25.0f);
		car.speedScale = 1.0f;
	}
	return true;
}

static void
RemovePromotionSlot(int32 slot)
{
	if(slot < 0 || slot >= ms_nPromoted)
		return;
	CVehiclePool *pool = CPools::GetVehiclePool();
	int32 removedRec = ms_aPromoted[slot].record;
	CVehicle *removedVeh = ms_aPromoted[slot].veh;
	if(removedVeh != nil){
		int32 idx = pool->GetJustIndex_NoFreeAssert(removedVeh);
		if(idx >= 0 && idx < NUMVEHICLES && ms_aVehToPromotion[idx] == slot)
			ms_aVehToPromotion[idx] = -1;
	}
	ms_nPromoted--;
	if(slot != ms_nPromoted){
		ms_aPromoted[slot] = ms_aPromoted[ms_nPromoted];
		int32 rec = ms_aPromoted[slot].record;
		if(rec >= 0 && rec < ms_nCars)
			ms_aCars[rec].promotedSlot = int16(slot);
		// The moved vehicle now lives in a different slot; the rail hook must
		// not keep reading the stale one.
		CVehicle *moved = ms_aPromoted[slot].veh;
		if(moved != nil){
			int32 idx = pool->GetJustIndex_NoFreeAssert(moved);
			if(idx >= 0 && idx < NUMVEHICLES)
				ms_aVehToPromotion[idx] = int16(slot);
		}
	}
	// The removed record must not keep pointing at a slot that now belongs to
	// another car; otherwise the render pass keeps hiding it and the promotion
	// scan skips it forever.
	if(removedRec >= 0 && removedRec < ms_nCars &&
	   ms_aCars[removedRec].promotedSlot == slot)
		ms_aCars[removedRec].promotedSlot = -1;
	ms_aPromoted[ms_nPromoted].veh = nil;
	ms_aPromoted[ms_nPromoted].record = -1;
	ms_aPromoted[ms_nPromoted].spawnedAt = 0;
	ms_aPromoted[ms_nPromoted].pinUntil = 0;
}

static void
DemotePromotion(int32 slot, bool deleteVehicle, bool relocate)
{
	SPromotedTraffic &p = ms_aPromoted[slot];
	CVehicle *veh = p.veh;
	int32 rec = p.record;
	CVehiclePool *pool = CPools::GetVehiclePool();
	bool valid = veh != nil && pool->IsValidEntry(veh);
	if(valid && CNuclearBomb::IsLaunched(veh))
		return;

	if(rec >= 0 && rec < ms_nCars)
		ms_aCars[rec].promotedSlot = -1;

	bool keepCar = false;
	if(valid){
		// A vehicle that is wrecked, burning or already on real physics is
		// still referenced by explosion, fire and damage passes. It must only
		// be removed by the engine's own culling; deleting it here is what can
		// hang the game when a blast chain crosses the promotion bubble.
		bool settled = veh->GetStatus() == STATUS_SIMPLE && !veh->bRenderScorched;
		keepCar = !settled || !deleteVehicle || relocate || veh == FindPlayerVehicle() ||
			PromotedVehicleAimedAt(veh) || CCarCtrl::IsThisVehicleInteresting(veh) ||
			!veh->CanBeDeleted();
	}
	// Aerial/interior demotion must leave no promoted cars behind: a single
	// real car among the instanced stream is exactly the mix this layer is
	// trying to avoid. The player's own vehicle is never deleted.
	if(ms_bForceDemoteAll && veh != FindPlayerVehicle())
		keepCar = false;

	bool mapped = false;
	if(valid && rec >= 0 && rec < ms_nCars)
		mapped = SyncRecordFromVehicle(rec, veh, true);
	// Only move the record when the real car stays in the world (otherwise the
	// record would draw a collisionless shell on top of it) or when the player
	// took it over. A normal or aerial demotion whose projection failed must
	// keep the last synced link/t: teleporting it to a random far link is what
	// made whole visible convoys disappear when the camera climbed above the
	// city.
	if(rec >= 0 && rec < ms_nCars && (relocate || keepCar))
		RelocateRecordFar(ms_aCars[rec], FindPlayerCentreOfWorld(CWorld::PlayerInFocus));

	if(valid && keepCar){
		// Hand the car back to the normal world: it may now be culled, entered
		// or driven by the player like any other traffic vehicle.
		veh->bIsLocked = false;
		veh->bExtendedRange = false;
	}else if(valid){
		CWorld::Remove(veh);
		delete veh;
		ms_nDemotions++;
	}
	if(valid && rec >= 0 && rec < ms_nCars)
		ms_aCars[rec].promotedSlot = -1;
	RemovePromotionSlot(slot);
}

static void
DemoteAllPromotions(void)
{
	ms_bForceDemoteAll = true;
	for(int32 i = ms_nPromoted - 1; i >= 0; i--)
		DemotePromotion(i, true, false);
	ms_bForceDemoteAll = false;
}

static void
PinPromotion(int32 rec, uint32 until)
{
	if(rec < 0 || rec >= ms_nCars)
		return;
	int32 slot = ms_aCars[rec].promotedSlot;
	if(slot >= 0 && slot < ms_nPromoted && ms_aPromoted[slot].record == rec)
		ms_aPromoted[slot].pinUntil = Max(ms_aPromoted[slot].pinUntil, until);
}

// Keep enough pool slots for mission/police/player vehicles. The old fixed
// 48-car bubble left every other virtual car near the camera as a collisionless
// shell, and repeatedly thrashed the farthest promotion when the cap was hit.
static int32
CurrentPromotionCap(void)
{
	int32 free = CPools::GetVehiclePool()->GetNoOfFreeSpaces();
	return clamp(Min(TRAFFIC3D_MAX_PROMOTED, free - 8), 0, TRAFFIC3D_MAX_PROMOTED);
}

// STATUS_SIMPLE cars are normally driven by CCarCtrl::UpdateCarOnRails, but
// promoted Traffic3D cars are placed from their record every frame instead
// (DrivePromotedCar). Keeping the record authoritative is what stops the
// handoff from re-routing and piling up as soon as the player comes close.

static bool
PromoteTrafficCar(int32 rec, int32 maxPromoted, bool force = false)
{
	if(rec < 0 || rec >= ms_nCars)
		return false;
	STrafficCar &car = ms_aCars[rec];
	if(car.promotedSlot >= 0 || car.blastActive)
		return false;
	if(CTimer::GetTimeInMilliseconds() < car.hiddenUntil)
		return false;
	if(CTimer::GetTimeInMilliseconds() < car.promoteBlockUntil && !force)
		return false;
	if(car.link < 0 || car.link >= ms_nLinks)
		return false;

	STrafficModelCpu &model = ms_aModels[car.modelSlot];
	int32 mi = model.modelId;
	if(!model.baked || mi < 0 || !CModelInfo::IsCarModel(mi))
		return false;
	if(!CStreaming::HasModelLoaded(mi)){
		CStreaming::RequestModel(mi, STREAMFLAGS_DEPENDENCY);
		ms_nPromoteFails++;
		return false;
	}
	if(ms_nPromoted >= maxPromoted)
		return false;
	CVehiclePool *pool = CPools::GetVehiclePool();
	if(pool->GetNoOfFreeSpaces() < 4){
		ms_nPromoteFails++;
		return false;
	}

	if(!ms_bColourMapBuilt)
		BuildVehicleColourMap();

	const SLink &link = ms_aLinks[car.link];
	// Spawn on the same curve the per-frame rail drive will use. Spawning at
	// the record's straight link position instead made the car jump several
	// metres (up to a full corner cut) on the first frame, straight into
	// whatever stood next to the curve.
	CVector pos, dir;
	float speed;
	bool posed = ComputeDrivePose(car, pos, dir, speed);
	if(!posed){
		pos = CurrentCarPos(car);
		speed = car.speed*car.speedScale*(1.0f - 0.88f*LinkCongestion(link));
		speed = clamp(speed, 1.5f, 30.0f);
	}
	float heading = posed ? Atan2(-dir.x, dir.y)
	                      : CurrentCarHeading(car, model.forwardSign);

	// Two real cars materialising nose-to-tail shove each other into the air
	// until one is demoted. Keep the second record virtual until the first has
	// driven away; promoted slot positions are stored immediately, so this also
	// covers several promotions inside the same tick. Hits force the handoff:
	// a bullet must never fly through an un-promoted target just because
	// another car happens to be close.
	if(!force){
		for(int32 i = 0; i < ms_nPromoted; i++){
			CVehicle *other = ms_aPromoted[i].veh;
			if(other == nil || !pool->IsValidEntry(other))
				continue;
			if((other->GetPosition() - pos).MagnitudeSqr() <
			   TRAFFIC3D_PROMOTE_MIN_SEP*TRAFFIC3D_PROMOTE_MIN_SEP)
				return false;
		}
	}

	// The virtual simulation does not know about real vehicles, so a record can
	// be driving straight through a parked/frozen car, the player's car or a
	// mission vehicle. Materialising there locks the two bodies inside each
	// other and the physics solver takes the game down. The query uses a small
	// radius plus each vehicle's bound radius, so long vehicles still block a
	// nose-to-tail overlap while a car in the neighbouring lane (5 m away) is
	// allowed to promote.
	{
		int16 colliding = 0;
		CWorld::FindObjectsKindaColliding(pos, force ? TRAFFIC3D_PROMOTE_CLEAR_RADIUS_HIT
		                                            : TRAFFIC3D_PROMOTE_CLEAR_RADIUS, false,
			&colliding, 2, nil, false, true, false, false, false);
		if(colliding > 0)
			return false;
	}

	CAutomobile *veh = new CAutomobile(mi, RANDOM_VEHICLE);
	if(veh == nil)
		return false;
	veh->bIsStatic = false;
	veh->bEngineOn = true;
	veh->bLightsOn = false;
	// Traffic3D owns this vehicle until it is demoted; without the lock the
	// engine's distance culling deletes it out from under the record.
	veh->bIsLocked = true;
	veh->bExtendedRange = true;
	veh->m_nDoorLock = CARLOCK_UNLOCKED;
	veh->m_currentColour1 = uint8(ms_aColourMap[car.colour]);
	veh->m_currentColour2 = veh->m_currentColour1;

	pos.z += veh->GetDistanceFromCentreOfMassToBaseOfModel();
	veh->SetPosition(pos);
	veh->SetOrientation(0.0f, 0.0f, heading);
	veh->m_vecMoveSpeed = veh->GetForward()*(speed/50.0f);
	veh->m_vecTurnSpeed = CVector(0.0f, 0.0f, 0.0f);

	veh->AutoPilot.m_nCarMission = MISSION_CRUISE;
	veh->AutoPilot.m_nTempAction = TEMPACT_NONE;
	veh->AutoPilot.m_nDrivingStyle = DRIVINGSTYLE_STOP_FOR_CARS;
	// m_fMaxTrafficSpeed is metres per second for the rail AI: CCarCtrl divides
	// a curve's length by it to get the time to spend on the next curve. Feed it
	// the pace the record already had instead of multiplying it, or promoted
	// cars sprint at 2.4x while the ambient AI obeys the speed limit.
	veh->AutoPilot.m_fMaxTrafficSpeed = speed;
	veh->AutoPilot.m_nCruiseSpeed = uint8(clamp(speed, 6.0f, 30.0f));
	veh->AutoPilot.m_nTimeToStartMission = CTimer::GetTimeInMilliseconds();
	veh->AutoPilot.m_fCruiseSpeedMultiplier = 1.0f;
	CCarCtrl::JoinCarWithRoadSystem(veh);
	int32 lanes = Max(1, int32(link.lanes));
	int32 lane = clamp(int32(car.lane), 0, lanes - 1);
	veh->AutoPilot.m_nCurrentLane = veh->AutoPilot.m_nNextLane = int8(lane);

	CWorld::Add(veh);
	if(CPools::GetPedPool()->GetNoOfFreeSpaces() >= 8)
		veh->SetUpDriver();
	if(veh->GetClump())
		CVisibilityPlugins::SetClumpAlpha(veh->GetClump(), 255);

	int32 slot = ms_nPromoted++;
	ms_aPromoted[slot].veh = veh;
	ms_aPromoted[slot].record = rec;
	ms_aPromoted[slot].spawnedAt = CTimer::GetTimeInMilliseconds();
	ms_aPromoted[slot].pinUntil = 0;
	car.promotedSlot = int16(slot);
	int32 vehIdx = pool->GetJustIndex_NoFreeAssert(veh);
	if(vehIdx >= 0 && vehIdx < NUMVEHICLES)
		ms_aVehToPromotion[vehIdx] = int16(slot);
	ms_nSpawns++;
	return true;
}

static bool
EvictFarthestPromotion(uint32 now, const CVector &playerPos, int32 maxPromoted)
{
	if(ms_nPromoted < maxPromoted)
		return false;
	int32 best = -1;
	float bestD2 = -1.0f;
	for(int32 i = 0; i < ms_nPromoted; i++){
		SPromotedTraffic &p = ms_aPromoted[i];
		if(p.veh == nil || now < p.pinUntil)
			continue;
		if(!CPools::GetVehiclePool()->IsValidEntry(p.veh))
			continue;
		if(CNuclearBomb::IsLaunched(p.veh) || p.veh == FindPlayerVehicle() || PromotedVehicleAimedAt(p.veh) ||
		   CCarCtrl::IsThisVehicleInteresting(p.veh) || !p.veh->CanBeDeleted())
			continue;
		float d2 = (p.veh->GetPosition() - playerPos).MagnitudeSqr();
		if(d2 > bestD2){
			bestD2 = d2;
			best = i;
		}
	}
	if(best < 0)
		return false;
	int32 rec = ms_aPromoted[best].record;
	if(rec >= 0 && rec < ms_nCars)
		ms_aCars[rec].promoteBlockUntil = now + TRAFFIC3D_PROMOTE_COOLDOWN_MS;
	ms_nDemoteEvict++;
	DemotePromotion(best, true, false);
	return true;
}

struct SPromotionCandidate
{
	int32 rec;
	float value;	// squared distance, or ray t
};

static bool
PromotionCandidateLess(const SPromotionCandidate &a, const SPromotionCandidate &b)
{
	return a.value < b.value;
}

// Must match the high-up state used by RenderTraffic. In debug fly mode the
// camera and the player ped move together, so "camera minus player" stays near
// zero even at 300 m; using world height makes both systems agree that the
// instanced layer is the one currently visible.
static bool
IsAerialView(CVehicle *playerVeh)
{
	if(playerVeh != nil && (playerVeh->IsHeli() || playerVeh->IsPlane()))
		return true;
	return TheCamera.GetPosition().z > 120.0f;
}

static void
UpdatePromotions(uint32 now)
{
	ms_nLastAerial = 0;
	ms_nLastCandidates = 0;
	ms_fLastDriveErr = 0.0f;
	if(ms_bDisabled || !ms_bRecordsBuilt || !ms_bLinksBuilt)
		return;
	if(CGame::IsInInterior() || CCutsceneMgr::IsRunning() || CReplay::IsPlayingBack()){
		if(ms_nPromoted > 0){
			ms_nDemoteAll += ms_nPromoted;
			DemoteAllPromotions();
		}
		return;
	}
	if(FindPlayerPed() == nil)
		return;

	CVector playerPos = FindPlayerCentreOfWorld(CWorld::PlayerInFocus);
	CVehiclePool *pool = CPools::GetVehiclePool();
	CVehicle *playerVeh = FindPlayerVehicle();

	// Approaching from the air must not hand the road over to real cars: the
	// engine's vehicle renderer and light ranges are tuned for street level,
	// while the instanced layer is what is actually visible from altitude.
	// Demote in place (see DemotePromotion) so every record reappears at its
	// last synced position instead of being teleported away.
	bool aerial = IsAerialView(playerVeh);
	ms_nLastAerial = aerial ? 1 : 0;
	if(aerial){
		if(ms_nPromoted > 0){
			ms_nDemoteAll += ms_nPromoted;
			DemoteAllPromotions();
		}
		return;
	}

	// Retire cars the engine freed, cars the player took over, and cars that
	// were left behind.
	float maxDriveErr2 = 0.0f;
	for(int32 i = ms_nPromoted - 1; i >= 0; i--){
		SPromotedTraffic &p = ms_aPromoted[i];
		CVehicle *veh = p.veh;
		if(veh == nil || !pool->IsValidEntry(veh)){
			// The engine freed or replaced the real car. Keep the record at its
			// last synced link/t so the instanced layer continues the convoy in
			// place; teleporting it here is another way visible traffic used to
			// vanish wholesale when the camera climbed above it.
			RemovePromotionSlot(i);
			ms_nLost++;
			continue;
		}
		if(CNuclearBomb::IsLaunched(veh))
			continue;
		if(veh == FindPlayerVehicle()){
			// The player carjacked it: stop owning the car, keep it in the
			// world, and move the virtual record somewhere it cannot duplicate
			// the car the player is now driving.
			ms_nDemoteJack++;
			DemotePromotion(i, false, true);
			continue;
		}
		if(veh->GetStatus() != STATUS_SIMPLE){
			// Explosions, collisions and mission logic can switch the car to
			// real physics. It is no longer on our rails, so hand it back and
			// re-place the record far away; otherwise the next rail update
			// would keep dragging the wreck along the virtual path.
			ms_nDemotePhys++;
			DemotePromotion(i, false, true);
			continue;
		}
		// Live check that the real body sits where the rail drive puts the
		// record's curve. Comparing against the record's straight link position
		// would report the engine's normal corner cut as an error.
		if(p.record >= 0 && p.record < ms_nCars){
			const STrafficCar &errCar = ms_aCars[p.record];
			CVector recPos, recDir;
			float recSpeed;
			if(!ComputeDrivePose(errCar, recPos, recDir, recSpeed))
				recPos = CurrentCarPos(errCar);
			CVector carPos = veh->GetPosition();
			float ex = carPos.x - recPos.x;
			float ey = carPos.y - recPos.y;
			float e2 = ex*ex + ey*ey;
			if(e2 > maxDriveErr2)
				maxDriveErr2 = e2;
		}
		// Let a new car settle for a moment. The first physics pass can move it
		// a few metres while it finds the road; demoting it in that window was
		// making each promotion last a single frame, so the road flickered
		// between the instanced body and a real car.
		if(now - p.spawnedAt >= TRAFFIC3D_PROMOTE_GRACE_MS && now >= p.pinUntil){
			float d2 = (veh->GetPosition() - playerPos).MagnitudeSqr();
			if(d2 > TRAFFIC3D_DEMOTE_DIST*TRAFFIC3D_DEMOTE_DIST){
				ms_nDemoteDist++;
				if(ms_nDebugDriftLogs < 8){
					ms_nDebugDriftLogs++;
					TrafficLog("demote-dist rec=%d veh=(%.1f %.1f %.1f) player=(%.1f %.1f %.1f) d=%.0f",
						p.record, veh->GetPosition().x, veh->GetPosition().y, veh->GetPosition().z,
						playerPos.x, playerPos.y, playerPos.z, sqrtf(d2));
				}
				DemotePromotion(i, true, false);
				continue;
			}
		}
	}
	ms_fLastDriveErr = sqrtf(maxDriveErr2);

	if(now < ms_nNextPromoteTick)
		return;
	ms_nNextPromoteTick = now + TRAFFIC3D_PROMOTE_TICK;

	float radius = TRAFFIC3D_PROMOTE_DIST;
	float r2 = radius*radius;

	static SPromotionCandidate candidates[384];
	int32 count = 0;
	int32 nearAll = 0;
	for(int32 i = 0; i < ms_nCars; i++){
		STrafficCar &car = ms_aCars[i];
		if(car.blastActive || CTimer::GetTimeInMilliseconds() < car.hiddenUntil)
			continue;
		if(car.link < 0 || car.link >= ms_nLinks)
			continue;
		CVector pos = CurrentCarPos(car);
		// Only cars on the player's level: from a roof, a bridge deck far
		// above or fly mode the virtual layer is what actually renders.
		if(fabsf(pos.z - playerPos.z) > 45.0f)
			continue;
		float dx = pos.x - playerPos.x;
		float dy = pos.y - playerPos.y;
		float dz = pos.z - playerPos.z;
		float d2 = dx*dx + dy*dy + dz*dz;
		if(d2 > r2)
			continue;
		nearAll++;
		if(car.promotedSlot >= 0)
			continue;
		if(count < (int32)ARRAY_SIZE(candidates)){
			candidates[count].rec = i;
			candidates[count].value = d2;
			count++;
		}else{
			// Keep the nearest candidates: in a dense jam the 384-slot list
			// must not fill up with far cars while the closest ones wait.
			int32 worst = 0;
			for(int32 k = 1; k < count; k++)
				if(candidates[k].value > candidates[worst].value)
					worst = k;
			if(d2 < candidates[worst].value){
				candidates[worst].rec = i;
				candidates[worst].value = d2;
			}
		}
	}
	std::sort(candidates, candidates + count, PromotionCandidateLess);
	ms_nLastCandidates = count;
	ms_nLastNear = nearAll;

	int32 maxPromoted = CurrentPromotionCap();
	ms_nLastCap = maxPromoted;
	ms_nLastFree = pool->GetNoOfFreeSpaces();
	if(maxPromoted < 4)
		return;

	int32 spawns = 0;
	for(int32 i = 0; i < count && spawns < TRAFFIC3D_PROMOTE_PER_TICK; i++){
		if(ms_nPromoted >= maxPromoted){
			if(!EvictFarthestPromotion(now, playerPos, maxPromoted))
				break;
		}
		int32 rec = candidates[i].rec;
		if(PromoteTrafficCar(rec, maxPromoted)){
			spawns++;
			// First few promotions of a session: prove that the real car really
			// appeared where the record was, not somewhere else after physics.
			if(ms_nDebugSpawnLogs < 8){
				ms_nDebugSpawnLogs++;
				int32 slot = ms_aCars[rec].promotedSlot;
				CVehicle *v = slot >= 0 && slot < ms_nPromoted ? ms_aPromoted[slot].veh : nil;
				if(v){
					CVector rp = CurrentCarPos(ms_aCars[rec]);
					TrafficLog("promote-spawn rec=%d veh=(%.1f %.1f %.1f) rec=(%.1f %.1f %.1f) player=(%.1f %.1f %.1f)",
						rec, v->GetPosition().x, v->GetPosition().y, v->GetPosition().z,
						rp.x, rp.y, rp.z, playerPos.x, playerPos.y, playerPos.z);
				}
			}
		}
	}
}

static void
TransformPoint(const float *m, const CVector &p, CVector &out)
{
	out.x = p.x*m[0] + p.y*m[4] + p.z*m[8] + m[3];
	out.y = p.x*m[1] + p.y*m[5] + p.z*m[9] + m[7];
	out.z = p.x*m[2] + p.y*m[6] + p.z*m[10] + m[11];
}

// The instanced body and the promoted CAutomobile must use the same paint.
// Promotion snaps to the nearest ms_vehicleColourTable entry, so feeding the
// instanced tint from the same palette removes the colour pop at the handoff.
static uint32
TrafficBodyColour(int32 colour)
{
	if(!ms_bColourMapBuilt)
		BuildVehicleColourMap();
	if(colour < 0 || colour >= (int32)ARRAY_SIZE(aTrafficColours))
		colour = 0;
	RwRGBA &c = CVehicleModelInfo::ms_vehicleColourTable[ms_aColourMap[colour]];
	return D3DCOLOR_ARGB(255, c.red, c.green, c.blue);
}

static void
AddBodyInstance(int32 slot, const CVector &pos, float heading, uint32 colour, float phase, float tilt = 0.0f)
{
	SModelGpu &g = ms_aGpu[slot];
	if(g.inst == nil)
		return;
	int32 n = ms_aInstCount[slot];
	if(n >= TRAFFIC3D_MAX_INST)
		return;
	float *m = (float*)(ms_aInst[slot] + n*TRAFFIC3D_INST_STRIDE);
	float s = Sin(heading);
	float c = Cos(heading);
	// Vehicle model axes are +X right, +Y forward, +Z up, exactly like the ped
	// instance layout in Crowd3D.
	float st = Sin(tilt), ct = Cos(tilt);
	m[0] = c;    m[1] = s;     m[2] = 0.0f; m[3] = pos.x;
	m[4] = -s*ct; m[5] = c*ct; m[6] = st;   m[7] = pos.y;
	m[8] = s*st; m[9] = -c*st; m[10] = ct;  m[11] = pos.z;
	*(uint32*)(ms_aInst[slot] + n*TRAFFIC3D_INST_STRIDE + 48) = colour;
	*(float*)(ms_aInst[slot] + n*TRAFFIC3D_INST_STRIDE + 52) = phase;
	ms_aInstCount[slot] = n + 1;
}

static void
AddLight(const CVector &pos, float size, float streak, uint32 colour, float att)
{
	if(ms_nLights >= TRAFFIC3D_MAX_LIGHTS)
		return;
	SLightInst &l = ms_aLights[ms_nLights++];
	l.x = pos.x; l.y = pos.y; l.z = pos.z; l.att = att;
	l.colour = colour;
	l.size = size;
	l.streak = streak;
}

static void *
CompileShader(const char *src, const char *profile, bool vertex)
{
	typedef long (__stdcall *CompileFn)(const void *srcData, size_t srcSize, const char *name,
		const void *defines, void *include, const char *entry, const char *target,
		unsigned flags1, unsigned flags2, void **code, void **errors);
	typedef void *(__stdcall *BufFn)(void *self);
	typedef unsigned long (__stdcall *ReleaseFn)(void *self);

	static HMODULE sCompiler;
	static CompileFn sCompile;
	static bool sTried;
	if(!sTried){
		sTried = true;
		sCompiler = LoadLibraryA("d3dcompiler_47.dll");
		if(sCompiler == nil)
			sCompiler = LoadLibraryA("d3dcompiler_43.dll");
		if(sCompiler != nil)
			sCompile = (CompileFn)GetProcAddress(sCompiler, "D3DCompile");
	}
	if(sCompile == nil)
		return nil;

	void *code = nil;
	void *errors = nil;
	if(sCompile(src, strlen(src), "traffic3d", nil, nil, "main", profile, 0, 0, &code, &errors) < 0 || code == nil){
		if(errors){
			void **vt = *(void***)errors;
			const char *msg = (const char*)((BufFn)vt[3])(errors);
			if(msg != nil && *msg)
				printf("[traffic3d] %s failed: %s\n", profile, msg);
			((ReleaseFn)vt[2])(errors);
		}
		return nil;
	}
	void **vt = *(void***)code;
	void *bytes = ((BufFn)vt[3])(code);
	void *shader = vertex ? rw::d3d::createVertexShader(bytes)
	                      : rw::d3d::createPixelShader(bytes);
	((ReleaseFn)vt[2])(code);
	return shader;
}

static const char TRAFFIC_BODY_VS[] =
	"float4x4 viewProj : register(c0);\n"
	"float4 fogData : register(c62);\n"
	"struct VS_in {\n"
	"	float3 Pos : POSITION;\n"
	"	float3 Nrm : NORMAL;\n"
	"	float2 UV  : TEXCOORD0;\n"
	"	float  Tint : TEXCOORD6;\n"
	"	float4 MatCol : TEXCOORD7;\n"
	"	float4 M0 : TEXCOORD1;\n"
	"	float4 M1 : TEXCOORD2;\n"
	"	float4 M2 : TEXCOORD3;\n"
	"	float4 Color : TEXCOORD4;\n"
	"	float Phase : TEXCOORD5;\n"
	"};\n"
	"struct VS_out {\n"
	"	float4 Pos : POSITION;\n"
	"	float3 Nrm : TEXCOORD0;\n"
	"	float3 World : TEXCOORD1;\n"
	"	float2 UV : TEXCOORD2;\n"
	"	float4 MatCol : TEXCOORD3;\n"
	"	float4 InstCol : TEXCOORD4;\n"
	"	float Tint : TEXCOORD5;\n"
	"	float Fog : TEXCOORD6;\n"
	"};\n"
	"VS_out main(VS_in i)\n"
	"{\n"
	"	VS_out o;\n"
	"	float3 wp = i.Pos.x*i.M0.xyz + i.Pos.y*i.M1.xyz + i.Pos.z*i.M2.xyz\n"
	"	          + float3(i.M0.w, i.M1.w, i.M2.w);\n"
	"	float3 wn = i.Nrm.x*i.M0.xyz + i.Nrm.y*i.M1.xyz + i.Nrm.z*i.M2.xyz;\n"
	"	o.Pos = mul(viewProj, float4(wp, 1.0));\n"
	"	o.Nrm = wn;\n"
	"	o.World = wp;\n"
	"	o.UV = i.UV;\n"
	"	o.MatCol = i.MatCol;\n"
	"	o.InstCol = i.Color;\n"
	"	o.Tint = i.Tint;\n"
	"	float f = clamp((o.Pos.w - fogData.y)*fogData.z, 0.0, 1.0);\n"
	"	o.Fog = lerp(f, f*0.35, fogData.w);\n"
	"	return o;\n"
	"}\n";

static const char TRAFFIC_BODY_PS[] =
	"struct PS_in {\n"
	"	float3 Nrm : TEXCOORD0;\n"
	"	float3 World : TEXCOORD1;\n"
	"	float2 UV : TEXCOORD2;\n"
	"	float4 MatCol : TEXCOORD3;\n"
	"	float4 InstCol : TEXCOORD4;\n"
	"	float Tint : TEXCOORD5;\n"
	"	float Fog : TEXCOORD6;\n"
	"};\n"
	"sampler2D tex0 : register(s0);\n"
	"float4 ambient : register(c31);\n"
	"float4 dirColor : register(c32);\n"
	"float4 sunDir : register(c33);\n"
	"float4 fogColor : register(c34);\n"
	"float4 nightParams : register(c40);\n"
	"float4 camPos : register(c41);\n"
	"float4 main(PS_in i) : COLOR\n"
	"{\n"
	"	float4 c = tex2D(tex0, i.UV);\n"
	"	float3 albedo = c.rgb * i.MatCol.rgb;\n"
	"	albedo = lerp(albedo, albedo * i.InstCol.rgb, i.Tint);\n"
	"	float3 n = normalize(i.Nrm);\n"
	"	float3 sd = normalize(sunDir.xyz);\n"
	"	float ndl = saturate(dot(n, sd));\n"
	"	float3 lit = ambient.rgb + dirColor.rgb*ndl;\n"
	"	float3 V = normalize(camPos.xyz - i.World);\n"
	"	float night = nightParams.x;\n"
	"	float3 H = normalize(sd + V);\n"
	"	float spec = pow(saturate(dot(n, H)), 32.0)*night*0.35;\n"
	"	float3 col = albedo*clamp(lit, 0.0, 1.0) + spec*float3(0.6, 0.7, 1.0);\n"
	"	col = lerp(fogColor.rgb, col, i.Fog);\n"
	"	return float4(col, 1.0);\n"
	"}\n";

static const char TRAFFIC_LIGHT_VS[] =
	"float4x4 viewProj : register(c0);\n"
	"float4 camRight : register(c62);\n"
	"float4 camUp : register(c63);\n"
	"struct VS_in {\n"
	"	float2 Corner : POSITION;\n"
	"	float2 UV : TEXCOORD0;\n"
	"	float4 Center : TEXCOORD1;\n"
	"	float4 Color : TEXCOORD2;\n"
	"	float Size : TEXCOORD3;\n"
	"	float Streak : TEXCOORD4;\n"
	"};\n"
	"struct VS_out {\n"
	"	float4 Pos : POSITION;\n"
	"	float2 UV : TEXCOORD0;\n"
	"	float4 Color : TEXCOORD1;\n"
	"	float Fog : TEXCOORD2;\n"
	"};\n"
	"VS_out main(VS_in i)\n"
	"{\n"
	"	VS_out o;\n"
	"	float3 wp = i.Center.xyz + camRight.xyz*(i.Corner.x*i.Size)\n"
	"	          + camUp.xyz*(i.Corner.y*i.Size*i.Streak);\n"
	"	o.Pos = mul(viewProj, float4(wp, 1.0));\n"
	"	o.UV = i.UV;\n"
	"	o.Color = i.Color;\n"
	"	o.Fog = i.Center.w;\n"
	"	return o;\n"
	"}\n";

static const char TRAFFIC_LIGHT_PS[] =
	"struct PS_in {\n"
	"	float2 UV : TEXCOORD0;\n"
	"	float4 Color : TEXCOORD1;\n"
	"	float Fog : TEXCOORD2;\n"
	"};\n"
	"float4 main(PS_in i) : COLOR\n"
	"{\n"
	"	float2 d = i.UV*2.0 - 1.0;\n"
	"	float r2 = dot(d, d);\n"
	"	if(r2 > 1.0) discard;\n"
	"	// A compact dot only: no outer glow/rim, so distant cars read as two\n"
	"	// separate lamps instead of a bright outline around the body.\n"
	"	float core = saturate(1.0 - r2);\n"
	"	core *= core;\n"
	"	float3 col = i.Color.rgb*core*i.Color.a*i.Fog;\n"
	"	return float4(col, 1.0);\n"
	"}\n";

static bool
InitShaders(void)
{
	if(rw::d3d::d3ddevice == nil)
		return false;
	// A device reset invalidates the default-pool instance buffers while leaving
	// the shader pointers alive. Rebuild any missing part instead of returning
	// early on a stale ms_bReady.
	if(ms_bReady && ms_pBodyVS && ms_pBodyPS && ms_pLightVS && ms_pLightPS &&
	   ms_pBodyDecl && ms_pLightDecl && ms_pLightQuad && ms_pLightIndex && ms_pLightInst)
		return true;
	ms_bReady = false;

	if(!ms_bShadersTried){
		ms_bShadersTried = true;
		ms_pBodyVS = CompileShader(TRAFFIC_BODY_VS, "vs_3_0", true);
		ms_pBodyPS = CompileShader(TRAFFIC_BODY_PS, "ps_3_0", false);
		ms_pLightVS = CompileShader(TRAFFIC_LIGHT_VS, "vs_3_0", true);
		ms_pLightPS = CompileShader(TRAFFIC_LIGHT_PS, "ps_3_0", false);
	}
	if(ms_pBodyVS == nil || ms_pBodyPS == nil || ms_pLightVS == nil || ms_pLightPS == nil){
		TrafficLog("init: shader compile failed body=%d/%d light=%d/%d",
			ms_pBodyVS ? 1 : 0, ms_pBodyPS ? 1 : 0,
			ms_pLightVS ? 1 : 0, ms_pLightPS ? 1 : 0);
		return false;
	}

	if(ms_pBodyDecl == nil){
		static const D3DVERTEXELEMENT9 bodyDecl[] = {
			{ 0,  0, D3DDECLTYPE_FLOAT3,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
			{ 0, 12, D3DDECLTYPE_FLOAT3,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL,   0 },
			{ 0, 24, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
			{ 0, 32, D3DDECLTYPE_FLOAT1,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 6 },
			{ 0, 36, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 7 },
			{ 1,  0, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
			{ 1, 16, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 },
			{ 1, 32, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 },
			{ 1, 48, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4 },
			{ 1, 52, D3DDECLTYPE_FLOAT1,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 5 },
			D3DDECL_END()
		};
		if(FAILED(d3ddevice->CreateVertexDeclaration(bodyDecl, &ms_pBodyDecl))){
			TrafficLog("init: body vertex declaration rejected");
			return false;
		}
	}
	if(ms_pLightDecl == nil){
		static const D3DVERTEXELEMENT9 lightDecl[] = {
			{ 0, 0, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
			{ 0, 8, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
			{ 1, 0, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
			{ 1, 16, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 },
			{ 1, 20, D3DDECLTYPE_FLOAT1,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 },
			{ 1, 24, D3DDECLTYPE_FLOAT1,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4 },
			D3DDECL_END()
		};
		if(FAILED(d3ddevice->CreateVertexDeclaration(lightDecl, &ms_pLightDecl))){
			TrafficLog("init: light vertex declaration rejected");
			return false;
		}
	}

	if(ms_pLightQuad == nil){
		if(FAILED(d3ddevice->CreateVertexBuffer(4*16, D3DUSAGE_WRITEONLY, 0,
				D3DPOOL_MANAGED, &ms_pLightQuad, nil)))
			return false;
		void *p = nil;
		if(FAILED(ms_pLightQuad->Lock(0, 0, &p, 0)))
			return false;
		float *v = (float*)p;
		// corners: (-1,-1), (1,-1), (-1,1), (1,1); UV 0..1
		const float corners[4][4] = {
			{-1.0f,-1.0f, 0.0f, 1.0f},
			{ 1.0f,-1.0f, 1.0f, 1.0f},
			{-1.0f, 1.0f, 0.0f, 0.0f},
			{ 1.0f, 1.0f, 1.0f, 0.0f},
		};
		memcpy(v, corners, sizeof(corners));
		ms_pLightQuad->Unlock();

		if(FAILED(d3ddevice->CreateIndexBuffer(6*sizeof(uint16), D3DUSAGE_WRITEONLY,
				D3DFMT_INDEX16, D3DPOOL_MANAGED, &ms_pLightIndex, nil)))
			return false;
		if(FAILED(ms_pLightIndex->Lock(0, 0, &p, 0)))
			return false;
		uint16 idx[6] = { 0, 1, 2, 2, 1, 3 };
		memcpy(p, idx, sizeof(idx));
		ms_pLightIndex->Unlock();
	}
	if(ms_pLightInst == nil){
		if(FAILED(d3ddevice->CreateVertexBuffer(TRAFFIC3D_MAX_INST*TRAFFIC3D_LIGHT_STRIDE,
				D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &ms_pLightInst, nil)))
			return false;
	}

	ms_bReady = true;
	TrafficLog("init: instanced whole-map traffic active (body vs/ps + light vs/ps)");
	return true;
}

// The instanced pass writes render states straight to the device, which is
// invisible to librw's state cache. Restoring hard-coded values left the device
// on CULL_CCW while the cache believed CULLBACK (librw maps
// rwCULLMODECULLBACK to D3DCULL_CW) and flushCache's dedup against d3dStates
// then skipped the repair, so the rest of the frame culled front faces.
// Capture the real device values after flushing and put those back.
struct SRawState
{
	DWORD alphaBlend, srcBlend, destBlend, alphaTest;
	DWORD zEnable, zWrite, cull;
	RwBool fog, vertexAlpha;
};

static void
CaptureState(SRawState *s)
{
	// A dirty state list belongs to passes that ran before this one. Flush it
	// now so the snapshot is what the device really has.
	rw::d3d::flushCache();

	d3ddevice->GetRenderState(D3DRS_ALPHABLENDENABLE, &s->alphaBlend);
	d3ddevice->GetRenderState(D3DRS_SRCBLEND, &s->srcBlend);
	d3ddevice->GetRenderState(D3DRS_DESTBLEND, &s->destBlend);
	d3ddevice->GetRenderState(D3DRS_ALPHATESTENABLE, &s->alphaTest);
	d3ddevice->GetRenderState(D3DRS_ZENABLE, &s->zEnable);
	d3ddevice->GetRenderState(D3DRS_ZWRITEENABLE, &s->zWrite);
	d3ddevice->GetRenderState(D3DRS_CULLMODE, &s->cull);
	RwRenderStateGet(rwRENDERSTATEFOGENABLE, &s->fog);
	RwRenderStateGet(rwRENDERSTATEVERTEXALPHAENABLE, &s->vertexAlpha);
}

static void
RestoreState(const SRawState *s)
{
	d3ddevice->SetStreamSourceFreq(0, 1);
	d3ddevice->SetStreamSourceFreq(1, 1);
	rw::d3d::setStreamSource(1, nil, 0, 0);
	rw::d3d::setStreamSource(0, nil, 0, 0);
	rw::d3d::setIndices(nil);
	rw::d3d::setVertexDeclaration(nil);
	rw::d3d::setVertexShader(nil);
	rw::d3d::setPixelShader(nil);
	rw::d3d::setTexture(0, nil);

	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, s->alphaBlend);
	d3ddevice->SetRenderState(D3DRS_SRCBLEND, s->srcBlend);
	d3ddevice->SetRenderState(D3DRS_DESTBLEND, s->destBlend);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, s->alphaTest);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, s->zEnable);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, s->zWrite);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, s->cull);

	// Fog and vertex alpha are librw-side flags, so they go back through the
	// cache; the raw states above already match what the cache believes.
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)(uintptr)s->fog);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)(uintptr)s->vertexAlpha);
}

static void
DrawBodies(const CVector &camPos, float night, const float *fog, const CVector &fogCol,
	float airFactor)
{
	int32 total = 0;
	for(int32 slot = 0; slot < TRAFFIC3D_MAX_MODELS; slot++){
		SModelGpu &g = ms_aGpu[slot];
		if(ms_aInstCount[slot] == 0 || g.inst == nil)
			continue;
		int32 count = ms_aInstCount[slot];
		void *dst = nil;
		if(FAILED(g.inst->Lock(0, count*TRAFFIC3D_INST_STRIDE, &dst, D3DLOCK_DISCARD))){
			ReleaseGpuModel(g);
			continue;
		}
		memcpy(dst, ms_aInst[slot], size_t(count)*TRAFFIC3D_INST_STRIDE);
		g.inst->Unlock();

		rw::d3d::setStreamSource(0, g.vb, 0, TRAFFIC3D_VERT_STRIDE);
		d3ddevice->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | count);
		rw::d3d::setStreamSource(1, g.inst, 0, TRAFFIC3D_INST_STRIDE);
		d3ddevice->SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1);
		rw::d3d::setIndices(g.ib);

		for(int32 m = 0; m < g.numMeshes; m++){
			if(g.meshCount[m] <= 0)
				continue;
			void *tex = ms_aModels[slot].meshes[m].texture;
			if(tex == nil)
				continue;
			rw::d3d::setTexture(0, (rw::Texture*)tex);
			// The pixel shader writes opaque body pixels; librw enables blending
			// for alpha textures behind our back, so force it off per mesh.
			d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			d3ddevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, g.numVerts,
				g.meshFirst[m], g.meshCount[m]/3);
			ms_nDrawCalls++;
		}
		total += count;
	}
	ms_nLastBody = total;
	(void)camPos; (void)night; (void)fog; (void)fogCol; (void)airFactor;
}

static void
DrawLights(const CVector &camPos)
{
	if(ms_nLights == 0)
		return;

	rw::d3d::setVertexShader(ms_pLightVS);
	rw::d3d::setPixelShader(ms_pLightPS);
	rw::d3d::setVertexDeclaration(ms_pLightDecl);
	rw::d3d::setStreamSource(0, ms_pLightQuad, 0, 16);
	rw::d3d::setIndices(ms_pLightIndex);
	rw::d3d::setTexture(0, nil);

	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
	d3ddevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);

	int32 batch = 0;
	while(batch < ms_nLights){
		int32 count = ms_nLights - batch;
		if(count > TRAFFIC3D_MAX_INST)
			count = TRAFFIC3D_MAX_INST;
		void *dst = nil;
		if(FAILED(ms_pLightInst->Lock(0, count*TRAFFIC3D_LIGHT_STRIDE, &dst, D3DLOCK_DISCARD))){
			// Device reset invalidated the default-pool buffer. Drop it so
			// InitShaders rebuilds the resource on the next frame.
			ms_pLightInst->Release();
			ms_pLightInst = nil;
			ms_bReady = false;
			break;
		}
		memcpy(dst, ms_aLights + batch, size_t(count)*TRAFFIC3D_LIGHT_STRIDE);
		ms_pLightInst->Unlock();

		d3ddevice->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | count);
		rw::d3d::setStreamSource(1, ms_pLightInst, 0, TRAFFIC3D_LIGHT_STRIDE);
		d3ddevice->SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1);
		d3ddevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
		ms_nDrawCalls++;
		batch += count;
	}
	(void)camPos;
}

static void
RenderTraffic(void)
{
	ms_nVisibleCars = 0;
	ms_nLightCount = 0;
	ms_nDrawCalls = 0;
	ms_nLastBody = ms_nLastFar = ms_nLastHidden = 0;

	if(ms_bDisabled)
		return;
	if(CGame::IsInInterior() || CCutsceneMgr::IsRunning() || CReplay::IsPlayingBack())
		return;
	if(!ms_bRecordsBuilt)
		return;
	if(!ms_bColourMapBuilt)
		BuildVehicleColourMap();
	if(!InitShaders())
		return;

	for(int32 slot = 0; slot < TRAFFIC3D_MAX_MODELS; slot++)
		if(ms_aModels[slot].baked && !EnsureGpuModel(slot))
			continue;

	CVector camPos = TheCamera.GetPosition();
	CVector camRight = TheCamera.GetRight();
	CVector camUp = TheCamera.GetUp();
	CVector playerPos = FindPlayerCentreOfWorld(CWorld::PlayerInFocus);

	CVehicle *playerVeh = FindPlayerVehicle();
	// In an aircraft the player position is already at altitude, so camera minus
	// player is ~0. Use world height (ground is 0-60 m) instead, otherwise a
	// 1000 m view would still be treated as street level and fogged out. Fly mode
	// on foot has the same problem, so a high camera counts as airborne too.
	bool highUp = IsAerialView(playerVeh);
	float aboveGround = highUp ? Max(0.0f, camPos.z - 40.0f)
	                           : Max(0.0f, camPos.z - playerPos.z);
	// Hard rule: the stylised instanced layer is only for the background. Inside
	// the promotion bubble everything is a real vehicle, so every unpromoted
	// instance there is hidden. This is what prevents "virtual car turns real",
	// "virtual car and real car at once" and "virtual car refuses to promote"
	// from being three different visible outcomes.
	float hideRadius = (!highUp && aboveGround < 60.0f) ? TRAFFIC3D_PROMOTE_DIST : 0.0f;

	float night = NightFactor();
	float airFactor = clamp((aboveGround - 40.0f)/420.0f, 0.0f, 1.0f);

	float fog[4] = { 0.0f, 0.0f, 0.0f, airFactor };
	CVector fogCol(1.0f, 1.0f, 1.0f);
	if(Scene.camera){
		float fogPlane = Scene.camera->fogPlane;
		float farPlane = Scene.camera->farPlane;
		fog[0] = fogPlane;
		fog[1] = farPlane;
		fog[2] = fogPlane != farPlane ? 1.0f/(fogPlane - farPlane) : 0.0f;
		fogCol.x = CurrentFogColourForFrame.red/255.0f;
		fogCol.y = CurrentFogColourForFrame.green/255.0f;
		fogCol.z = CurrentFogColourForFrame.blue/255.0f;
	}

	float fogSpan = Max(1.0f, fog[1] - fog[0]);
	float hide2 = hideRadius*hideRadius;
	float camX = camPos.x, camY = camPos.y, camZ = camPos.z;
	float lightR = TRAFFIC3D_LIGHT_DIST*TRAFFIC3D_LIGHT_DIST;
	float bodyR = TRAFFIC3D_BODY_DIST*TRAFFIC3D_BODY_DIST;

	for(int32 i = 0; i < TRAFFIC3D_MAX_MODELS; i++)
		ms_aInstCount[i] = 0;
	ms_nLights = 0;

	uint32 tailCol = D3DCOLOR_ARGB(int(night*0.82f*170.0f), 255, 34, 18);

	int32 nearHidden = 0, farCount = 0, bodyCount = 0, headOff = 0;

	for(int32 i = 0; i < ms_nCars; i++){
		STrafficCar &car = ms_aCars[i];
		if(CTimer::GetTimeInMilliseconds() < car.hiddenUntil)
			continue;
		int32 slot = car.modelSlot;
		STrafficModelCpu &model = ms_aModels[slot];
		SModelGpu &gpu = ms_aGpu[slot];
		if(!model.baked || gpu.inst == nil)
			continue;

		bool promoted = car.promotedSlot >= 0;
		CVehicle *promotedVeh = nil;
		if(promoted){
			if(car.promotedSlot < ms_nPromoted)
				promotedVeh = ms_aPromoted[car.promotedSlot].veh;
			if(promotedVeh == nil || !CPools::GetVehiclePool()->IsValidEntry(promotedVeh)){
				// Stale promotion slot: draw the record as virtual until the
				// update tick retires it. Never let a record disappear because
				// its real car was freed underneath it.
				promoted = false;
				promotedVeh = nil;
				car.promotedSlot = -1;
			}
		}

		CVector pos;
		float heading;
		if(promoted){
			pos = promotedVeh->GetPosition();
			CVector fwd = promotedVeh->GetForward();
			heading = Atan2(-fwd.x, fwd.y);
		}else{
			pos = CurrentCarPos(car);
			heading = CurrentCarHeading(car, model.forwardSign);
		}

		float dx = pos.x - camX;
		float dy = pos.y - camY;
		float dz = pos.z - camZ;
		float d2 = dx*dx + dy*dy + dz*dz;
		if(d2 > lightR){
			farCount++;
			continue;
		}
		if(!promoted && !car.blastActive && hideRadius > 0.0f){
			float px = pos.x - playerPos.x;
			float py = pos.y - playerPos.y;
			float pz = pos.z - playerPos.z;
			// Same 3D radius and vertical band as the promotion scan, so a record
			// under an overpass stays visible instead of vanishing above it.
			if(px*px + py*py + pz*pz < hide2 && fabsf(pz) <= 45.0f){
				nearHidden++;
				continue;
			}
		}

		float dist = sqrtf(d2);
		if(!promoted && d2 <= bodyR){
			uint32 colour = car.blastActive ? D3DCOLOR_ARGB(255, 28, 26, 24) : TrafficBodyColour(car.colour);
			AddBodyInstance(slot, CVector(pos.x, pos.y, pos.z + model.groundOffset),
				heading, colour, float(i & 255)*0.07f, CurrentCarTilt(car));
			bodyCount++;
		}

		if(night > 0.04f && model.hasLights && !car.blastActive &&
		   (!promoted || (!CNuclearBomb::IsLaunched(promotedVeh) && !promotedVeh->bRenderScorched &&
		                  promotedVeh->GetStatus() != STATUS_WRECKED))){
			// A promoted car keeps its instanced lamps until the engine's own
			// corona range takes over. Otherwise its lights would blink out at
			// the exact moment the body turns real, which is the strongest
			// "fake traffic" cue at 160-1500 m.
			float lightFade = 1.0f;
			if(promoted){
				lightFade = clamp((dist - 30.0f)/40.0f, 0.0f, 1.0f);
				if(lightFade <= 0.01f)
					continue;
			}

			float size = dist*0.0038f + 0.02f;
			if(size < 0.08f) size = 0.08f;
			if(size > 4.0f) size = 4.0f;
			float fogF = clamp((dist - fog[0])/fogSpan, 0.0f, 1.0f);
			float att = (1.0f - fogF*0.25f)*lightFade;
			bool headOn = promoted ? promotedVeh->bLightsOn != 0
			                       : (car.headOn || night > 0.75f);
			uint32 headCol = D3DCOLOR_ARGB(int(night*235.0f*car.headBright), 255, 222, 164);

			// Near/mid cars get separate left/right lamps like the real model;
			// far cars keep the old two-centre-lamp look so the 1000 m light
			// bands do not turn into a four-dot pattern. A model whose lamp
			// anchor has no lateral offset must not emit four coincident lamps.
			bool splitLamps = dist < TRAFFIC3D_LIGHT_SPLIT &&
				fabsf(model.head.x) > 0.05f && fabsf(model.tail.x) > 0.05f;
			if(splitLamps){
				CVector lhR(model.head.x, model.head.y, model.head.z);
				CVector lhL(-model.head.x, model.head.y, model.head.z);
				CVector ltR(model.tail.x, model.tail.y, model.tail.z);
				CVector ltL(-model.tail.x, model.tail.y, model.tail.z);
				CVector hR, hL, tR, tL;
				if(promoted){
					hR = promotedVeh->GetMatrix() * lhR;
					hL = promotedVeh->GetMatrix() * lhL;
					tR = promotedVeh->GetMatrix() * ltR;
					tL = promotedVeh->GetMatrix() * ltL;
				}else{
					float s = Sin(heading);
					float c = Cos(heading);
					float mv[12] = {
						c, s, 0.0f, pos.x,
						-s, c, 0.0f, pos.y,
						0.0f, 0.0f, 1.0f, pos.z + model.groundOffset
					};
					TransformPoint(mv, lhR, hR);
					TransformPoint(mv, lhL, hL);
					TransformPoint(mv, ltR, tR);
					TransformPoint(mv, ltL, tL);
				}
				if(headOn){
					AddLight(hR, size*0.72f, 1.0f, headCol, att*0.9f);
					AddLight(hL, size*0.72f, 1.0f, headCol, att*0.9f);
				}else{
					headOff++;
				}
				AddLight(tR, size*0.62f, 1.0f, tailCol, att*0.8f);
				AddLight(tL, size*0.62f, 1.0f, tailCol, att*0.8f);
			}else{
				CVector headPos, tailPos;
				if(promoted){
					headPos = promotedVeh->GetMatrix() * CVector(0.0f, model.head.y, model.head.z);
					tailPos = promotedVeh->GetMatrix() * CVector(0.0f, model.tail.y, model.tail.z);
				}else{
					float s = Sin(heading);
					float c = Cos(heading);
					float mv[12] = {
						c, s, 0.0f, pos.x,
						-s, c, 0.0f, pos.y,
						0.0f, 0.0f, 1.0f, pos.z + model.groundOffset
					};
					TransformPoint(mv, CVector(0.0f, model.head.y, model.head.z), headPos);
					TransformPoint(mv, CVector(0.0f, model.tail.y, model.tail.z), tailPos);
				}
				if(headOn)
					AddLight(headPos, size, 1.0f, headCol, att);
				else
					headOff++;
				AddLight(tailPos, size*0.85f, 1.0f, tailCol, att*0.9f);
			}
		}
	}

	ms_nVisibleCars = bodyCount;
	ms_nLightCount = ms_nLights;
	ms_nLastHidden = nearHidden;
	ms_nLastFar = farCount;
	ms_nLastHeadOff = headOff;

	if(bodyCount == 0 && ms_nLights == 0)
		return;

	SRawState saved;
	CaptureState(&saved);
	rw::d3d::uploadMatrices();

	// Body constants. CTimeCycle::Update normalises the frame colours to 0..1
	// and librw passes them to the real vehicle shader untouched, so the
	// instanced bodies use exactly the same values.
	float amb[4] = {
		AmbientLightColourForFrame_PedsCarsAndObjects.red,
		AmbientLightColourForFrame_PedsCarsAndObjects.green,
		AmbientLightColourForFrame_PedsCarsAndObjects.blue, 1.0f
	};
	float dir[4] = {
		DirectionalLightColourForFrame.red,
		DirectionalLightColourForFrame.green,
		DirectionalLightColourForFrame.blue, 1.0f
	};
	CVector &sun = DirectionalLightDirectionForFrame;
	float sunDir[4] = { sun.x, sun.y, sun.z, 0.0f };
	float fogCol4[4] = { fogCol.x, fogCol.y, fogCol.z, 1.0f };
	float nightParams[4] = { night, airFactor, 0.0f, 0.0f };
	float camPos4[4] = { camX, camY, camZ, 1.0f };
	float camRight4[4] = { camRight.x, camRight.y, camRight.z, 0.0f };
	float camUp4[4] = { camUp.x, camUp.y, camUp.z, 0.0f };

	d3ddevice->SetPixelShaderConstantF(31, amb, 1);
	d3ddevice->SetPixelShaderConstantF(32, dir, 1);
	d3ddevice->SetPixelShaderConstantF(33, sunDir, 1);
	d3ddevice->SetPixelShaderConstantF(34, fogCol4, 1);
	d3ddevice->SetPixelShaderConstantF(40, nightParams, 1);
	d3ddevice->SetPixelShaderConstantF(41, camPos4, 1);

	// Bodies.
	if(bodyCount > 0){
		rw::d3d::setVertexShader(ms_pBodyVS);
		rw::d3d::setPixelShader(ms_pBodyPS);
		rw::d3d::setVertexDeclaration(ms_pBodyDecl);
		RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
		RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)TRUE);
		RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
		RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);
		RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);
		// The draws below are raw D3D calls, so the queued states have to reach
		// the device first; otherwise the bodies still render with last pass's
		// cull/fog/alpha settings.
		rw::d3d::flushCache();
		// The VS fog constants need the body shader bound; upload again after the
		// shader switch so c62 is not clobbered by a stale program.
		d3ddevice->SetVertexShaderConstantF(62, fog, 1);
		DrawBodies(camPos, night, fog, fogCol, airFactor);
	}

	// Lights. Re-upload the camera axes: the body pass used c62 for fog, and
	// the light VS wants c62/c63 to be camera right/up.
	if(ms_nLights > 0){
		d3ddevice->SetVertexShaderConstantF(62, camRight4, 1);
		d3ddevice->SetVertexShaderConstantF(63, camUp4, 1);
		DrawLights(camPos);
	}

	RestoreState(&saved);
}

void
Traffic3D::Update(void)
{
	uint32 start = CTimer::GetTimeInMilliseconds();
	uint32 simStart = CTimer::GetCurrentTimeInCycles();
	ms_nEffectPromoteLeft = TRAFFIC3D_EFFECT_PROMOTE_PER_FRAME;
	if(ms_bDisabled)
		return;

	static bool checked;
	if(!checked){
		checked = true;
		const char *cl = GetCommandLineA();
		if(cl && strstr(cl, "-notraffic3d")){
			ms_bDisabled = true;
			TrafficLog("disabled by -notraffic3d");
			return;
		}
	}



	BuildLinks();
	RequestAndBakeModels(start);

	int32 baked = 0;
	for(int32 i = 0; i < TRAFFIC3D_MAX_MODELS; i++)
		if(ms_aModels[i].baked)
			baked++;
	ms_nBakedModels = baked;
	if(baked > 0 && !ms_bRecordsBuilt){
		bool timedOut = ms_nStartTime != 0 && start - ms_nStartTime > TRAFFIC3D_MODEL_TIMEOUT;
		bool enough = baked >= TRAFFIC3D_MAX_MODELS ||
			(baked >= 4 && ms_nStartTime != 0 && start - ms_nStartTime > 8000);
		if(timedOut || enough)
			BuildRecords();
	}
	if(ms_nStartTime == 0)
		ms_nStartTime = start;

	if(ms_bRecordsBuilt && ms_bLinksBuilt){
		UpdateTrafficBlasts(start);
		float dt = CTimer::GetTimeStepInSeconds();
		AdvanceCars(dt);
		UpdatePromotions(start);
	}

	ms_fSimMs = float(CTimer::GetCurrentTimeInCycles() - simStart) /
		float(Max(1u, CTimer::GetCyclesPerMillisecond()));

	if(!ms_bInitLogged && ms_bRecordsBuilt && ms_bLinksBuilt){
		ms_bInitLogged = true;
		TrafficLog("sim ready links=%d cars=%d models=%d night=%.2f",
			ms_nLinks, ms_nCars, ms_nBakedModels, NightFactor());
	}
	if(start >= ms_nNextLog){
		ms_nNextLog = start + TRAFFIC3D_LOG_MS;
		TrafficLog("t=%02d:%02d night=%.2f alt=%.0f air=%d cars=%d visible=%d lights=%d body=%d far=%d nearhide=%d blocked=%d slow=%d hoff=%d prom=%d derr=%.1f near=%d cand=%d cap=%d vfree=%d spawn=%d demote=%d ddist=%d djack=%d dall=%d devict=%d dphys=%d pfail=%d lost=%d reloc=%d draws=%d sim=%.2fms rdr=%.2fms baked=%d/%d",
			CClock::GetHours(), CClock::GetMinutes(), NightFactor(),
			TheCamera.GetPosition().z, ms_nLastAerial, ms_nCars,
			ms_nVisibleCars, ms_nLightCount, ms_nLastBody, ms_nLastFar, ms_nLastHidden,
			ms_nLastBlocked, ms_nLastSlow, ms_nLastHeadOff,
			ms_nPromoted, ms_fLastDriveErr, ms_nLastNear, ms_nLastCandidates, ms_nLastCap, ms_nLastFree,
			ms_nSpawns, ms_nDemotions, ms_nDemoteDist, ms_nDemoteJack, ms_nDemoteAll, ms_nDemoteEvict, ms_nDemotePhys,
			ms_nPromoteFails, ms_nLost,
			ms_nRelocations, ms_nDrawCalls, ms_fSimMs, ms_fRenderMs, ms_nBakedModels, TRAFFIC3D_MAX_MODELS);
	}
}

void
Traffic3D::Render(void)
{
	uint32 start = CTimer::GetCurrentTimeInCycles();
	RenderTraffic();
	ms_fRenderMs = float(CTimer::GetCurrentTimeInCycles() - start) /
		float(Max(1u, CTimer::GetCyclesPerMillisecond()));
}

int32
Traffic3D::ApplyNuclearBlast(const CVector &pos, float radius, float innerRadius)
{
	if(radius <= 0.0f || ms_bDisabled || !ms_bRecordsBuilt || !ms_bLinksBuilt)
		return 0;
	if(CGame::IsInInterior() || CCutsceneMgr::IsRunning() || CReplay::IsPlayingBack())
		return 0;
	CVector camPos = TheCamera.GetPosition();
	CVector playerPos = FindPlayerCentreOfWorld(CWorld::PlayerInFocus);
	bool highUp = IsAerialView(FindPlayerVehicle());
	float aboveGround = highUp ? Max(0.0f, camPos.z - 40.0f) : Max(0.0f, camPos.z - playerPos.z);
	float hideRadius = (!highUp && aboveGround < 60.0f) ? TRAFFIC3D_PROMOTE_DIST : 0.0f;
	uint32 now = CTimer::GetTimeInMilliseconds();
	int32 hit = 0;
	float innerSqr = innerRadius > 0.0f ? innerRadius*innerRadius : -1.0f;
	for(int32 i = 0; i < ms_nCars; i++){
		STrafficCar &car = ms_aCars[i];
		if(car.promotedSlot >= 0 || now < car.hiddenUntil || car.link < 0 || car.link >= ms_nLinks)
			continue;
		STrafficModelCpu &model = ms_aModels[car.modelSlot];
		if(!model.baked || ms_aGpu[car.modelSlot].inst == nil)
			continue;
		CVector p = CurrentCarPos(car);
		CVector origin(p.x, p.y, p.z + model.groundOffset);
		float distanceSqr = (origin - pos).MagnitudeSqr();
		if(distanceSqr > radius*radius || distanceSqr < innerSqr ||
		   (p - camPos).MagnitudeSqr() > TRAFFIC3D_BODY_DIST*TRAFFIC3D_BODY_DIST)
			continue;
		if(!car.blastActive && hideRadius > 0.0f && fabsf(p.z - playerPos.z) <= 45.0f &&
		   (p - playerPos).MagnitudeSqr() < hideRadius*hideRadius)
			continue;
		RwSphere sphere;
		sphere.center = origin;
		sphere.radius = 5.0f;
		if(Scene.camera && !Scene.camera->frustumTestSphere(&sphere))
			continue;
		float heading = CurrentCarHeading(car, model.forwardSign);
		float tilt = CurrentCarTilt(car);
		CVector outward(origin.x - pos.x, origin.y - pos.y, 0.0f);
		if(outward.MagnitudeSqr() < 0.01f)
			outward = CVector(Cos(heading), Sin(heading), 0.0f);
		outward.Normalise();
		float strength = 1.0f - Min((origin - pos).Magnitude()/radius, 1.0f);
		car.blastVelocity = outward*(20.0f + 20.0f*strength);
		car.blastVelocity.z = 20.0f + 10.0f*strength;
		if(!car.blastActive)
			car.blastGroundZ = p.z;
		car.blastOrigin = p;
		car.blastFlightTime = (car.blastVelocity.z + Sqrt(car.blastVelocity.z*car.blastVelocity.z +
			19.62f*Max(0.0f, p.z - car.blastGroundZ)))/9.81f;
		car.blastHeading = heading;
		car.blastTilt = tilt;
		car.blastSpin = (i & 1 ? -1.0f : 1.0f)*(1.4f + float(i % 13)*0.1f);
		car.blastStarted = now;
		car.blastActive = 1;
		hit++;
	}
	return hit;
}

void
Traffic3D::PromoteAlongRay(const CVector &from, const CVector &to, float radius, int32 maxPromotions)
{
	if(ms_bDisabled || !ms_bRecordsBuilt || maxPromotions <= 0)
		return;
	if(CGame::IsInInterior() || CCutsceneMgr::IsRunning())
		return;
	if(ms_nEffectPromoteLeft <= 0)
		return;
	maxPromotions = Min(maxPromotions, ms_nEffectPromoteLeft);
	CVector d = to - from;
	float len2 = d.MagnitudeSqr();
	if(len2 < 1e-4f)
		return;
	float r2 = radius*radius;

	static SPromotionCandidate candidates[64];
	int32 count = 0;
	for(int32 i = 0; i < ms_nCars; i++){
		STrafficCar &car = ms_aCars[i];
		if(car.blastActive || CTimer::GetTimeInMilliseconds() < car.hiddenUntil)
			continue;
		CVector pos = CurrentCarPos(car);
		float t = DotProduct(pos - from, d)/len2;
		if(t < 0.0f || t > 1.0f)
			continue;
		CVector closest = from + d*t;
		if((pos - closest).MagnitudeSqr() > r2)
			continue;
		if(count < ARRAY_SIZE(candidates)){
			candidates[count].rec = i;
			candidates[count].value = t;
			count++;
		}
	}
	std::sort(candidates, candidates + count, PromotionCandidateLess);

	uint32 pin = CTimer::GetTimeInMilliseconds() + TRAFFIC3D_PROMOTE_PIN_MS;
	int32 cap = CurrentPromotionCap();
	int32 promoted = 0;
	for(int32 i = 0; i < count && promoted < maxPromotions; i++){
		int32 rec = candidates[i].rec;
		if(ms_aCars[rec].promotedSlot >= 0){
			// Already real, but the hit is still pending: keep it from being
			// demoted while the damage pass runs.
			PinPromotion(rec, pin);
			continue;
		}
		if(PromoteTrafficCar(rec, cap, true)){
			PinPromotion(rec, pin);
			promoted++;
			ms_nEffectPromoteLeft--;
		}
	}
}

void
Traffic3D::PromoteInRadius(const CVector &pos, float radius, int32 maxPromotions)
{
	if(ms_bDisabled || !ms_bRecordsBuilt || maxPromotions <= 0)
		return;
	if(CGame::IsInInterior() || CCutsceneMgr::IsRunning())
		return;
	// Doing nothing once the frame budget is spent also skips the record scan,
	// which is what keeps a 300-explosion cheat press cheap.
	if(ms_nEffectPromoteLeft <= 0)
		return;
	maxPromotions = Min(maxPromotions, ms_nEffectPromoteLeft);
	float r2 = radius*radius;

	static SPromotionCandidate candidates[256];
	int32 count = 0;
	for(int32 i = 0; i < ms_nCars; i++){
		STrafficCar &car = ms_aCars[i];
		if(car.blastActive || CTimer::GetTimeInMilliseconds() < car.hiddenUntil)
			continue;
		float d2 = (CurrentCarPos(car) - pos).MagnitudeSqr();
		if(d2 > r2)
			continue;
		if(count < ARRAY_SIZE(candidates)){
			candidates[count].rec = i;
			candidates[count].value = d2;
			count++;
		}
	}
	std::sort(candidates, candidates + count, PromotionCandidateLess);

	uint32 pin = CTimer::GetTimeInMilliseconds() + TRAFFIC3D_PROMOTE_PIN_MS;
	int32 cap = CurrentPromotionCap();
	int32 promoted = 0;
	for(int32 i = 0; i < count && promoted < maxPromotions; i++){
		int32 rec = candidates[i].rec;
		if(ms_aCars[rec].promotedSlot >= 0){
			PinPromotion(rec, pin);
			continue;
		}
		if(PromoteTrafficCar(rec, cap, true)){
			PinPromotion(rec, pin);
			promoted++;
			ms_nEffectPromoteLeft--;
		}
	}
}

bool
Traffic3D::ShouldKeepVehicle(CVehicle *veh)
{
	if(ms_bDisabled || veh == nil || ms_nPromoted <= 0)
		return false;
	for(int32 i = 0; i < ms_nPromoted; i++)
		if(ms_aPromoted[i].veh == veh)
			return true;
	return false;
}

int32
Traffic3D::GetVisibleCars(void)
{
	return ms_nVisibleCars;
}

int32
Traffic3D::GetLightCount(void)
{
	return ms_nLightCount;
}

int32
Traffic3D::GetDrawCalls(void)
{
	return ms_nDrawCalls;
}

int32
Traffic3D::GetPromotedCount(void)
{
	return ms_nPromoted;
}

int32
Traffic3D::DebugPromotionCap(void)
{
	return CurrentPromotionCap();
}

int32
Traffic3D::DebugPromoteBudget(void)
{
	return ms_nEffectPromoteLeft;
}

void
Traffic3D::Shutdown(void)
{
	for(int32 i = 0; i < TRAFFIC3D_MAX_MODELS; i++){
		ReleaseGpuModel(ms_aGpu[i]);
		ReleaseModelCpu(ms_aModels[i]);
	}
	if(ms_pBodyDecl){ ms_pBodyDecl->Release(); ms_pBodyDecl = nil; }
	if(ms_pLightDecl){ ms_pLightDecl->Release(); ms_pLightDecl = nil; }
	if(ms_pLightQuad){ ms_pLightQuad->Release(); ms_pLightQuad = nil; }
	if(ms_pLightIndex){ ms_pLightIndex->Release(); ms_pLightIndex = nil; }
	if(ms_pLightInst){ ms_pLightInst->Release(); ms_pLightInst = nil; }
	ms_bReady = false;
}

#endif // RW_D3D9
