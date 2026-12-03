#define NOMINMAX
#include "common.h"
#include "main.h"

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "Drone.h"
#include "Camera.h"
#include "Entity.h"
#include "Explosion.h"
#include "Fire.h"
#include "General.h"
#include "ModelIndices.h"
#include "Particle.h"
#include "ParticleMgr.h"
#include "Ped.h"
#include "Plane.h"
#include "PlaneFracture.h"
#include "PlayerPed.h"
#include "Pools.h"
#include "Sprite2d.h"
#include "Streaming.h"
#include "Timer.h"
#include "Vehicle.h"
#include "Destruction3D.h"
#include "WeaponInfo.h"
#include "World.h"

static const float DRONE_SPEED_START = 2400.0f / 3.6f;	// 800 km/h ×3
static const float DRONE_SPEED_END = 3600.0f / 3.6f;	// 1200 km/h ×3 terminal dive
static const float DRONE_SPAWN_HEIGHT = 5000.0f;
static const float DRONE_FLIGHT_TIME = 10.0f;		// call to impact, seconds
static const float DRONE_DIVE_ANGLE_MIN = 60.0f;	// degrees below horizontal
static const float DRONE_DIVE_ANGLE_MAX = 90.0f;
static const float DRONE_DIVE_BLEND = 80.0f;
static const float DRONE_DAMAGE_RADIUS = 100.0f;	// peds / player
static const float DRONE_VEHICLE_RADIUS = 40.0f;	// vehicles must not chain across the whole district
static const float DRONE_VISUAL_RADIUS = 200.0f;
static const float DRONE_REAL_FIRE_RADIUS = 40.0f;
static const float DRONE_BLAST_DAMAGE = 5000.0f;
static const float DRONE_IMPACT_DISTANCE = 45.0f;
static const float DRONE_MARK_RANGE = 8000.0f;		// matches the extended far clip
static const float DRONE_FAR_FX_RANGE = 8500.0f;	// particle creation range for distant strikes
static const float DRONE_RAIN_RADIUS = 50.0f;		// every rain target stays inside this disc
static const float DRONE_RAIN_STAGGER = 2.0f;		// seconds between consecutive impacts

// Debug drone chase camera. While enabled it renders the chase view at the full
// backbuffer size and blits it over the window (debug-menu toggle).
static const float DRONE_FEED_BACK = 115.0f;		// metres behind the hull
static const float DRONE_FEED_SIDE = 26.0f;		// metres right of the hull
static const float DRONE_FEED_UP = 30.0f;		// metres above the hull
static const float DRONE_FEED_LOOK_AHEAD = 18.0f;	// look slightly ahead of the hull
static const float DRONE_FEED_FAR_CLIP = 12000.0f;
static const float DRONE_FEED_FOG_START = 9000.0f;
static const float DRONE_FEED_VERTICAL_TAN = 0.55f;	// ~58 degree vertical FOV
static const uint32 DRONE_FEED_HOLD_MS = 5000;		// post-impact freeze frame

static const int32 HUD_TEX_WIDTH = 512;
static const int32 HUD_TEX_HEIGHT = 64;

CDrone::Strike CDrone::ms_aStrikes[CDrone::DRONE_MAX_STRIKES];
CVector CDrone::ms_vecMark;
bool CDrone::ms_bHasMark;
static CVector ms_vecMarkNormal;
static bool ms_bModelRayMark;

RwTexture *CDrone::ms_pHudTexture;
int32 CDrone::ms_nHudTextureWidth;
int32 CDrone::ms_nHudTextureHeight;
int32 CDrone::ms_nHudLastSeconds;

bool CDrone::ms_bTestCamEnabled = false;
int32 CDrone::ms_nTestCamStrike;
bool CDrone::ms_bTestCamHold;
uint32 CDrone::ms_nTestCamHoldEnd;
CVector CDrone::ms_vecTestCamHoldPos;
CVector CDrone::ms_vecTestCamHoldAt;
CVector CDrone::ms_vecTestCamLastPos;
bool CDrone::ms_bTestCamLastPosValid;

static FILE *ms_pDroneLog;

static void
DroneLog(const char *fmt, ...)
{
	if (ms_pDroneLog == nil)
		ms_pDroneLog = fopen("reVC-drone.log", "a");
	if (ms_pDroneLog == nil)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(ms_pDroneLog, fmt, ap);
	va_end(ap);
	fputc('\n', ms_pDroneLog);
	fflush(ms_pDroneLog);
}

// A 20 m fireball is a handful of pixels at the 8 km view distance. Scale the
// drone's own particle sizes with camera distance so a far strike still reads as
// an explosion instead of a one-pixel dot.
static float
DroneFarFxScale(const CVector &pos)
{
	float dist = (pos - TheCamera.GetPosition()).Magnitude();
	return clamp(dist / 500.0f, 1.0f, 24.0f);
}

void
CDrone::Initialise()
{
	const char *feedEnv = getenv("REVC_DRONE_FEED");
	ms_bTestCamEnabled = feedEnv != nil && feedEnv[0] == '1';
	ms_nTestCamStrike = -1;
	ms_bTestCamHold = false;
	ms_bTestCamLastPosValid = false;
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		Strike &strike = ms_aStrikes[i];
		strike.m_pPlane = nil;
		strike.m_bDetonated = false;
		strike.m_bDetonationPending = false;
		strike.m_bBurning = false;
		strike.m_bRain = false;
		strike.m_fTotalLength = 0.0f;
		strike.m_fTravelled = 0.0f;
		strike.m_fTimeToImpact = 0.0f;
		strike.m_nDetonateTime = 0;
		strike.m_nBurnEndTime = 0;
		strike.m_nNextBurnFxTime = 0;
		strike.m_nBurnTicks = 0;
		strike.m_nNextAttitudeLog = 0;
		strike.m_nDamageDueTime = 0;
		strike.m_vecBurnCenter = CVector(0.0f, 0.0f, 0.0f);
		strike.m_vecDamagePos = CVector(0.0f, 0.0f, 0.0f);
		strike.m_bDamagePending = false;
		strike.m_vecImpactNormal = CVector(0.0f, 0.0f, 1.0f);
		strike.m_bIgnoreCollision = false;
	}
	ms_vecMark = CVector(0.0f, 0.0f, 0.0f);
	ms_vecMarkNormal = CVector(0.0f, 0.0f, 1.0f);
	ms_bModelRayMark = false;
	ms_bHasMark = false;
	ms_nHudLastSeconds = -1;

	// Vanilla particle create ranges are 85-200 m, so a strike watched from the
	// 8 km far clip created no fire, smoke or explosion graphics at all. Extend
	// every effect type the drone strike uses to the view distance.
	static const tParticleType aFarFx[] = {
		PARTICLE_FIREBALL,
		PARTICLE_FIREBALL_SMOKE,
		PARTICLE_CARFLAME,
		PARTICLE_CARFLAME_SMOKE,
		PARTICLE_EXPLOSION_MFAST,
		PARTICLE_EXPLOSION_LFAST,
		PARTICLE_EXPLOSION_MEDIUM,
		PARTICLE_EXPLOSION_LARGE,
		PARTICLE_HELI_DEBRIS,
		PARTICLE_ROCKET_SMOKE,
	};
	for (int32 i = 0; i < ARRAY_SIZE(aFarFx); i++)
		mod_ParticleSystemManager.m_aParticles[aFarFx[i]].m_fCreateRange = SQR(DRONE_FAR_FX_RANGE);
	DroneLog("[drone] far fx create range %.0f m applied to %d particle types",
	         DRONE_FAR_FX_RANGE, int32(ARRAY_SIZE(aFarFx)));

	if (ms_pDroneLog) {
		fclose(ms_pDroneLog);
		ms_pDroneLog = nil;
	}
}

void
CDrone::Shutdown()
{
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		Strike &strike = ms_aStrikes[i];
		if (strike.m_pPlane != nil) {
			CWorld::Remove(strike.m_pPlane);
			delete strike.m_pPlane;
			strike.m_pPlane = nil;
		}
	}
	ms_bHasMark = false;
	DestroyHudTexture();
	ms_nTestCamStrike = -1;
	ms_bTestCamHold = false;
	ms_bTestCamLastPosValid = false;
	if (ms_pDroneLog) {
		fclose(ms_pDroneLog);
		ms_pDroneLog = nil;
	}
}

// --- distant marking fallback -------------------------------------------------
// The far map is drawn as low-detail building models that often have no
// collision. The camera ray then passes through them even though they are on
// screen. These helpers cast the same ray against the rendered geometry itself:
// a bounding-sphere pre-test per atomic, then a Moller-Trumbore test per
// triangle, and finally the nearest sphere hit if no mesh could be read.

struct SRayModelQuery
{
	CVector start;
	CVector dir;
	float maxDist;
	float bestDist;
	CVector bestNormal;
	int32 triangleBudget;
};

static CVector
TransformRwPoint(const rw::Matrix *m, const rw::V3d &v)
{
	return CVector(m->pos.x, m->pos.y, m->pos.z) +
	       CVector(m->right.x, m->right.y, m->right.z) * v.x +
	       CVector(m->up.x, m->up.y, m->up.z) * v.y +
	       CVector(m->at.x, m->at.y, m->at.z) * v.z;
}

static bool
RaySphereHit(const CVector &orig, const CVector &dir, float maxDist,
             const CVector &center, float radius, float &tHit)
{
	CVector oc = orig - center;
	float b = DotProduct(oc, dir);
	float c = DotProduct(oc, oc) - radius * radius;
	float disc = b * b - c;
	if (disc < 0.0f)
		return false;
	float root = Sqrt(disc);
	float t = -b - root;
	if (t < 0.0f)
		t = -b + root;
	if (t < 0.0f || t > maxDist)
		return false;
	tHit = t;
	return true;
}

static bool
RayTriangleHit(const CVector &orig, const CVector &dir,
               const CVector &a, const CVector &b, const CVector &c, float &tHit)
{
	CVector e1 = b - a;
	CVector e2 = c - a;
	CVector p = CrossProduct(dir, e2);
	float det = DotProduct(e1, p);
	if (Abs(det) < 1.0e-7f)
		return false;
	float inv = 1.0f / det;
	CVector tv = orig - a;
	float u = DotProduct(tv, p) * inv;
	if (u < 0.0f || u > 1.0f)
		return false;
	CVector q = CrossProduct(tv, e1);
	float v = DotProduct(dir, q) * inv;
	if (v < 0.0f || u + v > 1.0f)
		return false;
	float t = DotProduct(e2, q) * inv;
	if (t <= 0.0f)
		return false;
	tHit = t;
	return true;
}

static RpAtomic *
IntersectAtomicModel(RpAtomic *atomic, void *data)
{
	SRayModelQuery *q = (SRayModelQuery*)data;
	if (atomic == nil || !(RpAtomicGetFlags(atomic) & rpATOMICRENDER))
		return atomic;

	RpGeometry *geo = RpAtomicGetGeometry(atomic);
	if (geo == nil || geo->meshHeader == nil)
		return atomic;
	rw::MorphTarget *morph = geo->morphTargets;
	if (morph == nil || morph->vertices == nil)
		return atomic;

	RwFrame *frame = RpAtomicGetFrame(atomic);
	rw::Matrix *ltm = frame != nil ? RwFrameGetLTM(frame) : nil;
	if (ltm == nil)
		return atomic;

	RwSphere *sphere = RpAtomicGetBoundingSphere(atomic);
	if (sphere != nil && sphere->radius > 0.01f) {
		CVector center = TransformRwPoint(ltm, sphere->center);
		float t;
		float limit = Min(q->maxDist, q->bestDist);
		if (!RaySphereHit(q->start, q->dir, limit, center, sphere->radius, t))
			return atomic;
	}

	int32 numVerts = geo->numVertices;
	rw::Mesh *mesh = geo->meshHeader->getMeshes();
	bool strip = geo->meshHeader->flags == rw::MeshHeader::TRISTRIP;
	for (uint32 m = 0; m < geo->meshHeader->numMeshes; m++, mesh++) {
		if (mesh->numIndices < 3 || mesh->indices == nil)
			continue;
		uint32 k = 0;
		while (k + 2 < mesh->numIndices) {
			if (q->triangleBudget <= 0)
				return atomic;
			uint16 idx[3];
			if (strip) {
				idx[0] = mesh->indices[k];
				idx[1] = mesh->indices[k + 1 + (k & 1)];
				idx[2] = mesh->indices[k + 2 - (k & 1)];
				k++;
			} else {
				idx[0] = mesh->indices[k];
				idx[1] = mesh->indices[k + 1];
				idx[2] = mesh->indices[k + 2];
				k += 3;
			}
			if (idx[0] >= numVerts || idx[1] >= numVerts || idx[2] >= numVerts)
				continue;
			q->triangleBudget--;
			CVector p0 = TransformRwPoint(ltm, morph->vertices[idx[0]]);
			CVector p1 = TransformRwPoint(ltm, morph->vertices[idx[1]]);
			CVector p2 = TransformRwPoint(ltm, morph->vertices[idx[2]]);
			float t;
			if (!RayTriangleHit(q->start, q->dir, p0, p1, p2, t))
				continue;
			if (t >= q->bestDist)
				continue;
			CVector n = CrossProduct(p1 - p0, p2 - p0);
			float len = n.Magnitude();
			if (len < 1.0e-6f)
				continue;
			n = n * (1.0f / len);
			if (DotProduct(n, q->dir) > 0.0f)
				n = n * -1.0f;
			q->bestDist = t;
			q->bestNormal = n;
		}
	}
	return atomic;
}

static void
IntersectBuildingModel(CEntity *ent, SRayModelQuery &q)
{
	if (ent == nil || ent->m_rwObject == nil)
		return;
	ent->UpdateRwFrame();
	if (RwObjectGetType(ent->m_rwObject) == rpCLUMP)
		RpClumpForAllAtomics((RpClump*)ent->m_rwObject, IntersectAtomicModel, &q);
	else if (RwObjectGetType(ent->m_rwObject) == rpATOMIC)
		IntersectAtomicModel((RpAtomic*)ent->m_rwObject, &q);
}

static void
IntersectSectorBuildings(CSector &sector, SRayModelQuery &q)
{
	for (CPtrNode *n = sector.m_lists[ENTITYLIST_BUILDINGS].first; n; n = n->next)
		IntersectBuildingModel((CEntity*)n->item, q);
	for (CPtrNode *n = sector.m_lists[ENTITYLIST_BUILDINGS_OVERLAP].first; n; n = n->next)
		IntersectBuildingModel((CEntity*)n->item, q);
}

static bool
RaycastBuildingModels(const CVector &start, const CVector &end, CVector &hitPos, CVector &hitNormal)
{
	CVector delta = end - start;
	float length = delta.Magnitude();
	if (length < 1.0f)
		return false;

	SRayModelQuery q;
	q.start = start;
	q.dir = delta * (1.0f / length);
	q.maxDist = length;
	q.bestDist = length;
	q.bestNormal = CVector(0.0f, 0.0f, 1.0f);
	q.triangleBudget = 400000;

	// Big buildings are kept out of the sector lists for rendering; scan them
	// separately or the distant skyline can never be marked.
	for (int32 level = 0; level < NUM_LEVELS; level++) {
		CPtrList &list = CWorld::GetBigBuildingList((eLevelName)level);
		for (CPtrNode *n = list.first; n; n = n->next)
			IntersectBuildingModel((CEntity*)n->item, q);
	}

	// Sector buildings along the ray. A quarter-sector sample cannot step over
	// a 50 m cell that the ray crosses; visited cells are skipped.
	static uint16 s_aVisited[NUMSECTORS_Y][NUMSECTORS_X];
	static uint16 s_nVisitStamp;
	if (++s_nVisitStamp == 0) {
		memset(s_aVisited, 0, sizeof(s_aVisited));
		s_nVisitStamp = 1;
	}
	bool overflowVisited = false;
	const float step = 12.5f;
	int32 steps = Max(1, int32(length / step) + 1);
	for (int32 i = 0; i <= steps; i++) {
		CVector p = start + delta * (float(i) / float(steps));
		int32 x = CWorld::GetSectorIndexX(p.x);
		int32 y = CWorld::GetSectorIndexY(p.y);
		if (CWorld::IsSectorInGrid(x, y)) {
			if (s_aVisited[y][x] == s_nVisitStamp)
				continue;
			s_aVisited[y][x] = s_nVisitStamp;
		} else {
			if (overflowVisited)
				continue;
			overflowVisited = true;
		}
		IntersectSectorBuildings(*CWorld::GetSector(x, y), q);
	}

	if (q.bestDist < length) {
		hitPos = start + q.dir * q.bestDist;
		hitNormal = q.bestNormal;
		return true;
	}
	// No triangle was readable: fail the mark instead of inventing a point on a
	// bounding sphere, which is exactly the invisible wall the drone used to hit.
	return false;
}

bool
CDrone::AcquireCameraMark(CVector &point, CVector &normal, bool &modelRay)
{
	CPlayerPed *player = FindPlayerPed();
	if (player == nil)
		return false;

	CCam &cam = TheCamera.Cams[TheCamera.ActiveCam];
	CVector dir = cam.Front;
	if (dir.MagnitudeSqr() < 0.0001f)
		return false;
	dir.Normalise();
	CVector source = cam.Source + dir * 0.5f;
	float range = DRONE_MARK_RANGE;
	CVector target = source + dir * range;

	CColPoint colPoint;
	CEntity *entity = nil;
	modelRay = false;
	bool hit = CWorld::ProcessLineOfSight(source, target, colPoint, entity,
	                                      true, false, false, true, false, false, false);
	if (!hit) {
		// Collision is not streamed for the far map; fall back to the rendered
		// building geometry so a skyscraper at the 8 km clip can still be marked.
		CVector modelPoint, modelNormal;
		if (!RaycastBuildingModels(source, target, modelPoint, modelNormal))
			return false;
		colPoint.point = modelPoint;
		colPoint.normal = modelNormal;
		modelRay = true;
		DroneLog("[drone] mark model-ray hit=(%.1f %.1f %.1f) normal=(%.2f %.2f %.2f) range=%.0f",
		         modelPoint.x, modelPoint.y, modelPoint.z,
		         modelNormal.x, modelNormal.y, modelNormal.z, range);
	}

	point = colPoint.point;
	normal = colPoint.normal;
	if (normal.MagnitudeSqr() < 0.001f)
		normal = CVector(0.0f, 0.0f, 1.0f);
	else
		normal.Normalise();
	return true;
}

bool
CDrone::AcquireMark()
{
	if (!AcquireCameraMark(ms_vecMark, ms_vecMarkNormal, ms_bModelRayMark))
		return false;
	ms_bHasMark = true;
	return true;
}

bool
CDrone::Designate()
{
	if (!AcquireMark())
		return false;
	bool launched = LaunchStrike(ms_vecMark);
	ms_bModelRayMark = false;
	return launched;
}

bool
CDrone::LaunchStrike(const CVector &target)
{
	bool ignoreCollision = ms_bModelRayMark;
	CVector impactNormal = ms_vecMarkNormal;
	ms_bModelRayMark = false;
	return LaunchStrikeAt(target, impactNormal, ignoreCollision, DRONE_FLIGHT_TIME, false);
}

bool
CDrone::LaunchStrikeAt(const CVector &target, const CVector &impactNormal, bool ignoreCollision, float flightTime, bool rain)
{
	if (!CStreaming::HasModelLoaded(MI_AIRTRAIN)) {
		CStreaming::RequestModel(MI_AIRTRAIN, STREAMFLAGS_DONT_REMOVE);
		return false;
	}

	Strike *slot = nil;
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		if (ms_aStrikes[i].m_pPlane == nil) {
			slot = &ms_aStrikes[i];
			break;
		}
	}
	if (slot == nil)
		return false;

	CPlayerPed *player = FindPlayerPed();
	if (player == nil)
		return false;

	// The strike is timed, not fixed-distance: roll the dive angle first, then
	// place the spawn so the 3x speed profile covers the whole path in ten
	// seconds. The spawn is therefore measured from the mark (roughly 2.2-4.3 km
	// horizontally at 5000 m) on a random bearing.
	float diveAngleDeg = CGeneral::GetRandomNumberInRange(DRONE_DIVE_ANGLE_MIN, DRONE_DIVE_ANGLE_MAX);
	float diveAngle = DEGTORAD(diveAngleDeg);
	float height = Max(DRONE_SPAWN_HEIGHT - target.z, 100.0f);
	float diveHorizontal = diveAngleDeg > 89.5f ? 0.0f : height / Tan(diveAngle);
	float diveLength = height / Sin(diveAngle);

	// Time per metre of the same 256-segment speed table BuildPath uses, so the
	// path length that produces exactly ten seconds is exact up to float error.
	float secondsPerMeter = 0.0f;
	for (int32 i = 0; i < DRONE_PATH_SAMPLES; i++) {
		float v0 = SpeedAt(float(i) / DRONE_PATH_SAMPLES);
		float v1 = SpeedAt(float(i + 1) / DRONE_PATH_SAMPLES);
		secondsPerMeter += (1.0f / DRONE_PATH_SAMPLES) / Max(0.5f * (v0 + v1), 1.0f);
	}
	float totalLength = flightTime / Max(secondsPerMeter, 1.0e-5f);
	float cruiseLength = Max(totalLength - diveLength, 0.0f);
	float spawnDistance = cruiseLength + diveHorizontal;

	float bearing = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
	CVector spawn;
	spawn.x = target.x + Cos(bearing) * spawnDistance;
	spawn.y = target.y + Sin(bearing) * spawnDistance;
	spawn.z = DRONE_SPAWN_HEIGHT;

	CVector flat = target - spawn;
	flat.z = 0.0f;
	CVector dir;
	float flatLength = flat.Magnitude();
	if (flatLength > 0.001f)
		dir = flat * (1.0f / flatLength);
	else
		dir = CVector(1.0f, 0.0f, 0.0f);

	slot->m_vecStart = spawn;
	slot->m_vecTarget = target;
	slot->m_vecDiveStart = spawn + dir * cruiseLength;
	slot->m_vecDiveStart.z = spawn.z;
	slot->m_fCruiseLength = cruiseLength;
	slot->m_fDiveLength = diveLength;
	slot->m_vecImpactNormal = impactNormal;
	slot->m_fTravelled = 0.0f;
	slot->m_bDetonated = false;
	slot->m_bDetonationPending = false;
	slot->m_bBurning = false;
	slot->m_bRain = rain;
	slot->m_bIgnoreCollision = ignoreCollision;
	slot->m_nDetonateTime = 0;
	slot->m_nBurnEndTime = 0;
	slot->m_nNextBurnFxTime = 0;
	slot->m_nBurnTicks = 0;
	slot->m_nNextAttitudeLog = 0;
	slot->m_nDamageDueTime = 0;
	slot->m_vecDamagePos = CVector(0.0f, 0.0f, 0.0f);
	slot->m_bDamagePending = false;
	BuildPath(*slot);

	CPlane *plane = new CPlane(MI_AIRTRAIN, PERMANENT_VEHICLE);
	if (plane == nil)
		return false;

	plane->SetStatus(STATUS_ABANDONED);
	plane->bIsLocked = true;
	// The ten rain hulls fly through each other's blast radius before their own
	// impact; without this, the first detonation sets off the rest mid-dive and
	// the strike/wreck ownership gets tangled.
	plane->bExplosionProof = rain;
	// Real collision and sector-list membership, exactly like the route
	// airliners: the hull must be visible and shootable during the dive.
	// The ten rain hulls deliberately skip the collision world: they are
	// scripted into the target anyway, and ten colliding airliners cost more
	// than the whole barrage's visual budget.
	plane->bUsesCollision = !rain;
	plane->bIsBIGBuilding = false;
	plane->m_bRouteFlight = false;
	plane->m_bFreeFlight = false;
	plane->m_bDroneStrike = true;
	plane->m_bDroneImpact = false;
	plane->m_bDroneRain = rain;
	plane->m_nPlaneId = 0;
	plane->m_nCurPathNode = 0;
	plane->m_fImpactEnergy = 1.0f;
	plane->GetMatrix().SetTranslate(spawn);
	plane->GetMatrix().UpdateRW();
	plane->UpdateRwFrame();
	plane->bIsInSafePosition = true;
	CWorld::Add(plane);
	plane->RemoveAndAdd();

	slot->m_pPlane = plane;
	plane->RegisterReference((CEntity**)&slot->m_pPlane);

	DroneLog("[drone] launch plane=%p spawn=(%.1f %.1f %.1f) target=(%.1f %.1f %.1f) angle=%.1f spawnDist=%.1f cruise=%.1f dive=%.1f total=%.1f eta=%.1f farMark=%d",
	         plane, spawn.x, spawn.y, spawn.z, target.x, target.y, target.z,
	         diveAngleDeg, spawnDistance, slot->m_fCruiseLength, slot->m_fDiveLength,
	         slot->m_fTotalLength, slot->m_fTimeToImpact, slot->m_bIgnoreCollision ? 1 : 0);
	return true;
}

bool
CDrone::LaunchRain(const CVector &target, const CVector &impactNormal, bool ignoreCollision)
{
	if (!CStreaming::HasModelLoaded(MI_AIRTRAIN)) {
		CStreaming::RequestModel(MI_AIRTRAIN, STREAMFLAGS_DONT_REMOVE);
		return false;
	}

	// A rain request replaces the previous barrage. The ten hulls linger as
	// 60 s wrecks and otherwise keep almost every strike slot busy, which made
	// the weapon look like a one-shot: every later shot was rejected as
	// "5/10 slots free" until the old wrecks expired.
	int32 replaced = 0;
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		Strike &strike = ms_aStrikes[i];
		if (!strike.m_bRain || strike.m_pPlane == nil)
			continue;
		CWorld::Remove(strike.m_pPlane);
		delete strike.m_pPlane;
		strike.m_pPlane = nil;
		strike.m_bDetonated = false;
		strike.m_bDetonationPending = false;
		strike.m_bBurning = false;
		strike.m_fTimeToImpact = 0.0f;
		replaced++;
	}
	if (replaced > 0) {
		ms_nHudLastSeconds = -1;
		DroneLog("[drone] rain re-fire: cleared %d previous hulls", replaced);
	}

	int32 freeSlots = 0;
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		if (ms_aStrikes[i].m_pPlane == nil)
			freeSlots++;
	}
	// Single strikes may still hold a few slots; launch what fits rather than
	// silently refusing the shot.
	int32 count = Min(DRONE_RAIN_COUNT, freeSlots);
	if (count <= 0) {
		DroneLog("[drone] rain rejected: %d/%d slots free", freeSlots, DRONE_RAIN_COUNT);
		return false;
	}
	if (count < DRONE_RAIN_COUNT)
		DroneLog("[drone] rain partial: %d/%d slots free", freeSlots, DRONE_RAIN_COUNT);

	int32 launched = 0;
	for (int32 i = 0; i < count; i++) {
		// Even coverage inside the 50 m disc: radii from ~11 m to ~47 m with a
		// small angular jitter, rather than points that can clump.
		float angle = TWOPI * float(i) / float(count);
		angle += CGeneral::GetRandomNumberInRange(-0.15f, 0.15f);
		float radius = DRONE_RAIN_RADIUS * Sqrt((float(i) + 0.5f) / float(count));
		CVector point = target;
		point.x += Cos(angle) * radius;
		point.y += Sin(angle) * radius;
		point.z += CGeneral::GetRandomNumberInRange(-1.0f, 1.0f);
		float flightTime = DRONE_FLIGHT_TIME + float(i) * DRONE_RAIN_STAGGER;
		if (LaunchStrikeAt(point, impactNormal, ignoreCollision, flightTime, true))
			launched++;
	}

	DroneLog("[drone] rain launched=%d/%d center=(%.1f %.1f %.1f) radius=%.0f stagger=%.2f",
	         launched, count, target.x, target.y, target.z,
	         DRONE_RAIN_RADIUS, DRONE_RAIN_STAGGER);
	return launched > 0;
}

bool
CDrone::DesignateRain()
{
	if (!AcquireMark())
		return false;
	bool ignoreCollision = ms_bModelRayMark;
	CVector impactNormal = ms_vecMarkNormal;
	CVector target = ms_vecMark;
	ms_bModelRayMark = false;
	return LaunchRain(target, impactNormal, ignoreCollision);
}

bool
CDrone::DebugRainAt(const CVector &target)
{
	CVector impactNormal(0.0f, 0.0f, 1.0f);
	return LaunchRain(target, impactNormal, false);
}

void
CDrone::BuildPath(Strike &strike)
{
	// Geometry (spawn, dive start, lengths) is set by LaunchStrike; here only the
	// distance/time tables are built.
	strike.m_fTotalLength = Max(strike.m_fCruiseLength + strike.m_fDiveLength, 1.0f);

	for (int32 i = 0; i <= DRONE_PATH_SAMPLES; i++)
		strike.m_aArcLength[i] = strike.m_fTotalLength * float(i) / DRONE_PATH_SAMPLES;

	// Integrate the time-to-impact backwards so the HUD countdown is smooth even
	// while the terminal dive accelerates from 800 to 1200 km/h.
	float ds = strike.m_fTotalLength / DRONE_PATH_SAMPLES;
	strike.m_aTimeToEnd[DRONE_PATH_SAMPLES] = 0.0f;
	for (int32 i = DRONE_PATH_SAMPLES - 1; i >= 0; i--) {
		float v0 = SpeedAt(float(i) / DRONE_PATH_SAMPLES);
		float v1 = SpeedAt(float(i + 1) / DRONE_PATH_SAMPLES);
		strike.m_aTimeToEnd[i] = strike.m_aTimeToEnd[i + 1] + ds / Max(0.5f * (v0 + v1), 1.0f);
	}
	strike.m_fTimeToImpact = strike.m_aTimeToEnd[0];
}

CVector
CDrone::PointAtDistance(const Strike &strike, float dist)
{
	CVector flat = strike.m_vecTarget - strike.m_vecStart;
	flat.z = 0.0f;
	float horizontal = flat.Magnitude();
	CVector dir;
	if (horizontal > 0.001f)
		dir = flat * (1.0f / horizontal);
	else
		dir = CVector(1.0f, 0.0f, 0.0f);

	if (dist <= strike.m_fCruiseLength) {
		CVector p = strike.m_vecStart + dir * dist;
		p.z = strike.m_vecStart.z;
		return p;
	}

	float t = (dist - strike.m_fCruiseLength) / Max(strike.m_fDiveLength, 0.001f);
	return strike.m_vecDiveStart + (strike.m_vecTarget - strike.m_vecDiveStart) * clamp(t, 0.0f, 1.0f);
}

float
CDrone::PathFraction(const Strike &strike)
{
	if (strike.m_fTotalLength <= 0.0f)
		return 1.0f;
	return clamp(strike.m_fTravelled / strike.m_fTotalLength, 0.0f, 1.0f);
}

float
CDrone::SpeedAt(float f)
{
	// Hold 2400 km/h (3x the old 800) for most of the run, then pull to
	// 3600 km/h over the last 40% so the terminal dive visibly accelerates.
	float t = clamp((f - 0.60f) / 0.40f, 0.0f, 1.0f);
	t = t * t * (3.0f - 2.0f * t);
	return DRONE_SPEED_START + (DRONE_SPEED_END - DRONE_SPEED_START) * t;
}

float
CDrone::TimeToEndAt(const Strike &strike, float f)
{
	float x = clamp(f, 0.0f, 1.0f) * DRONE_PATH_SAMPLES;
	int32 i = int32(x);
	if (i >= DRONE_PATH_SAMPLES)
		return strike.m_aTimeToEnd[DRONE_PATH_SAMPLES];
	float t = x - float(i);
	return strike.m_aTimeToEnd[i] * (1.0f - t) + strike.m_aTimeToEnd[i + 1] * t;
}

CDrone::Strike *
CDrone::FindStrike(CPlane *plane)
{
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		if (ms_aStrikes[i].m_pPlane == plane)
			return &ms_aStrikes[i];
	}
	return nil;
}

CDrone::Strike *
CDrone::FindFeedStrike()
{
	// The test camera is a single-strike feature; the ten rain hulls stay a
	// gameplay-only barrage, otherwise the camera chases a different airliner
	// every two seconds and never settles.
	Strike *best = nil;
	float bestTime = 1.0e9f;
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		Strike &strike = ms_aStrikes[i];
		if (strike.m_pPlane == nil || strike.m_bDetonated || strike.m_bDetonationPending)
			continue;
		if (strike.m_bRain)
			continue;
		if (strike.m_fTimeToImpact <= 0.0f)
			continue;
		if (strike.m_fTimeToImpact < bestTime) {
			bestTime = strike.m_fTimeToImpact;
			best = &strike;
		}
	}
	return best;
}

// The debug test camera drives the real game camera, so the normal scene pass
// renders the chase view with its water, reflections, sky and effects. Called
// right after TheCamera.Process to override the camera for this frame only.
void
CDrone::UpdateTestCamera()
{
	if (!ms_bTestCamEnabled) {
		ms_nTestCamStrike = -1;
		ms_bTestCamHold = false;
		ms_bTestCamLastPosValid = false;
		return;
	}

	Strike *strike = FindFeedStrike();
	uint32 now = CTimer::GetTimeInMilliseconds();
	CVector camPos, lookAt;

	if (strike != nil && strike->m_pPlane != nil) {
		ms_nTestCamStrike = int32(strike - ms_aStrikes);
		ms_bTestCamHold = false;
		CPlane *plane = strike->m_pPlane;
		CVector planePos = plane->GetPosition();
		CVector fwd = plane->GetMatrix().GetForward();
		if (fwd.MagnitudeSqr() < 0.0001f)
			return;
		fwd.Normalise();

		CVector side = CrossProduct(fwd, CVector(0.0f, 0.0f, 1.0f));
		if (side.MagnitudeSqr() < 0.001f)
			side = CVector(1.0f, 0.0f, 0.0f);
		else
			side.Normalise();
		CVector hintUp = CrossProduct(side, fwd);
		if (hintUp.MagnitudeSqr() < 0.001f)
			hintUp = CVector(0.0f, 0.0f, 1.0f);
		else
			hintUp.Normalise();

		camPos = planePos - fwd * DRONE_FEED_BACK + hintUp * DRONE_FEED_UP + side * DRONE_FEED_SIDE;
		lookAt = planePos + fwd * DRONE_FEED_LOOK_AHEAD;
		ms_vecTestCamLastPos = camPos;
		ms_bTestCamLastPosValid = true;
	} else {
		// The followed hull is gone: park at the nose-on-ground height and keep
		// the marked point in view for five seconds.
		if (!ms_bTestCamHold && ms_nTestCamStrike >= 0 && ms_nTestCamStrike < DRONE_MAX_STRIKES) {
			Strike &last = ms_aStrikes[ms_nTestCamStrike];
			if (last.m_bDetonated && !last.m_bRain && last.m_pPlane != nil) {
				CVector impact = last.m_vecBurnCenter;
				if (impact.MagnitudeSqr() < 1.0f)
					impact = last.m_pPlane->GetPosition();
				ms_bTestCamHold = true;
				ms_nTestCamHoldEnd = last.m_nDetonateTime + DRONE_FEED_HOLD_MS;
				ms_vecTestCamHoldPos = ms_bTestCamLastPosValid
					? ms_vecTestCamLastPos
					: impact + CVector(DRONE_FEED_SIDE, 0.0f, 0.0f);
				ms_vecTestCamHoldPos.z = impact.z + 1.5f;
				ms_vecTestCamHoldAt = last.m_vecTarget + CVector(0.0f, 0.0f, 1.0f);
				DroneLog("[drone] feed hold impact=(%.1f %.1f %.1f) cam=(%.1f %.1f %.1f)",
				         impact.x, impact.y, impact.z,
				         ms_vecTestCamHoldPos.x, ms_vecTestCamHoldPos.y, ms_vecTestCamHoldPos.z);
			} else if (last.m_pPlane == nil) {
				ms_nTestCamStrike = -1;
			}
		}
		if (!ms_bTestCamHold) {
			ms_bTestCamLastPosValid = false;
			return;
		}
		if ((int32)(now - ms_nTestCamHoldEnd) >= 0) {
			ms_bTestCamHold = false;
			ms_bTestCamLastPosValid = false;
			ms_nTestCamStrike = -1;
			return;
		}
		camPos = ms_vecTestCamHoldPos;
		lookAt = ms_vecTestCamHoldAt;
	}

	CVector at = lookAt - camPos;
	if (at.MagnitudeSqr() < 0.01f)
		return;
	at.Normalise();
	CVector right = CrossProduct(CVector(0.0f, 0.0f, 1.0f), at);
	if (right.MagnitudeSqr() < 0.001f)
		right = CVector(1.0f, 0.0f, 0.0f);
	else
		right.Normalise();
	CVector up = CrossProduct(at, right);
	up.Normalise();

	// CCamera::Process writes the same fields and then copies them into the
	// render camera, so mirror both steps here.
	CMatrix &mat = TheCamera.GetMatrix();
	mat.GetRight() = right;
	mat.GetUp() = up;
	mat.GetForward() = at;
	mat.GetPosition() = camPos;
	TheCamera.CalculateDerivedValues();

	RwFrame *frame = RwCameraGetFrame(Scene.camera);
	if (frame != nil) {
		RwMatrix *m = RwFrameGetMatrix(frame);
		m->pos.x = camPos.x;
		m->pos.y = camPos.y;
		m->pos.z = camPos.z;
		m->at.x = at.x;
		m->at.y = at.y;
		m->at.z = at.z;
		m->up.x = up.x;
		m->up.y = up.y;
		m->up.z = up.z;
		m->right.x = right.x;
		m->right.y = right.y;
		m->right.z = right.z;
		RwMatrixUpdate(m);
		RwFrameUpdateObjects(frame);
		RwFrameOrthoNormalize(frame);
	}
	RainDiagSetPhase("camera: drone test view");
}


void
CDrone::Update()
{
	uint32 now = CTimer::GetTimeInMilliseconds();
	float timeStep = CTimer::GetTimeStepInSeconds();
	RainDiagSetPhase("drone: update begin");

	// Deferred blast damage: this runs from the weapon update, not inside
	// CWorld::Process, and two blasts per frame cap the spike. Pool slots are
	// re-read here because traffic and peds may have been deleted since impact.
	int32 damageBudget = 2;
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		Strike &strike = ms_aStrikes[i];
		if (strike.m_bDamagePending && (int32)(now - strike.m_nDamageDueTime) >= 0 && damageBudget > 0) {
			strike.m_bDamagePending = false;
			ApplyBlastDamage(strike);
			damageBudget--;
		}
	}
	RainDiagSetPhase("drone: damage dispatch done");

	// Automated repro hook: REVC_DRONE_AUTOTEST=1 starts a strike at the player
	// six seconds after the first in-game frame and logs every stage.
	static bool s_bAutoTestChecked = false;
	static bool s_bAutoTest = false;
	static bool s_bAutoTestRain = false;
	static uint32 s_nAutoTestStart = 0;
	if (!s_bAutoTestChecked) {
		const char *env = getenv("REVC_DRONE_AUTOTEST");
		const char *rainEnv = getenv("REVC_DRONE_RAIN_AUTOTEST");
		s_bAutoTest = (env != nil && env[0] != '\0' && env[0] != '0')
		           || (rainEnv != nil && rainEnv[0] != '\0' && rainEnv[0] != '0');
		s_bAutoTestRain = rainEnv != nil && rainEnv[0] != '\0' && rainEnv[0] != '0';
		s_bAutoTestChecked = true;
	}
	if (s_bAutoTest && FindPlayerPed() != nil) {
		if (s_nAutoTestStart == 0)
			s_nAutoTestStart = now;
		if ((int32)(now - s_nAutoTestStart) > 6000) {
			CVector target = FindPlayerPed()->GetPosition();
			const char *posEnv = getenv("REVC_DRONE_AUTOTEST_TARGET");
			if (posEnv != nil)
				sscanf(posEnv, "%f,%f,%f", &target.x, &target.y, &target.z);
			const char *frontEnv = getenv("REVC_DRONE_AUTOTEST_FRONT");
			if (frontEnv != nil && frontEnv[0] == '1') {
				CPlayerPed *self = FindPlayerPed();
				CVector fwd = self->GetForward();
				fwd.z = 0.0f;
				fwd.Normalise();
				target = self->GetPosition() + fwd * 150.0f;
				target.z = self->GetPosition().z;
			}
			if (s_bAutoTestRain) {
				// Rain is an area attack on a surface; keep the test mark on the
				// ground instead of the fly-mode altitude so the evidence matches
				// normal play and debris does not hang in the sky.
				bool foundGround = false;
				float groundZ = CWorld::FindGroundZFor3DCoord(target.x, target.y, target.z + 200.0f, &foundGround);
				if (foundGround)
					target.z = groundZ + 0.5f;
			}
			DroneLog("[drone] autotest %s at (%.1f %.1f %.1f)",
			         s_bAutoTestRain ? "rain" : "strike", target.x, target.y, target.z);
			bool launched = s_bAutoTestRain ? DebugRainAt(target) : LaunchStrike(target);
			if (launched)
				s_bAutoTest = false;
		}
	}

	bool anyActive = false;
	int32 nearestSeconds = 0;
	float nearestTime = 1.0e9f;

	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		Strike &strike = ms_aStrikes[i];
		if (strike.m_pPlane == nil)
			continue;

		if (strike.m_bDetonated) {
			strike.m_fTimeToImpact = 0.0f;
			if (strike.m_bBurning && strike.m_nBurnTicks == 0)
				DroneLog("[drone] post-impact frame reached");
			if (strike.m_bBurning)
				UpdateBurn(strike, now);
			uint32 wreckLifetime = strike.m_bRain ? DRONE_RAIN_WRECK_LIFETIME_MS : DRONE_WRECK_LIFETIME_MS;
			if ((int32)(now - strike.m_nDetonateTime) >= (int32)wreckLifetime) {
				CWorld::Remove(strike.m_pPlane);
				delete strike.m_pPlane;
				strike.m_pPlane = nil;
				strike.m_bBurning = false;
				DroneLog("[drone] wreck removed");
			}
			continue;
		}

		if (strike.m_bDetonationPending) {
			strike.m_fTimeToImpact = 0.0f;
			if ((int32)(now - strike.m_nDetonateTime) > 5000) {
				strike.m_bDetonationPending = false;
				strike.m_bDetonated = true;
				strike.m_nDetonateTime = now;
			}
			continue;
		}

		CPlane *plane = strike.m_pPlane;
		if (plane->m_nDestructionStage != 0) {
			// Shot down before impact: the normal CPlane wreck path owns it,
			// only the delayed entity cleanup remains.
			strike.m_bDetonated = true;
			strike.m_nDetonateTime = now;
			strike.m_fTimeToImpact = 0.0f;
			continue;
		}

		float f0 = PathFraction(strike);
		float speed = SpeedAt(f0);
		strike.m_fTravelled += speed * timeStep;
		if (strike.m_fTravelled > strike.m_fTotalLength)
			strike.m_fTravelled = strike.m_fTotalLength;

		float f = PathFraction(strike);
		strike.m_fTimeToImpact = TimeToEndAt(strike, f);
		CVector pos = PointAtDistance(strike, strike.m_fTravelled);

		CVector flat = strike.m_vecTarget - strike.m_vecStart;
		flat.z = 0.0f;
		float horizontal = flat.Magnitude();
		CVector cruiseDir;
		if (horizontal > 0.001f)
			cruiseDir = flat * (1.0f / horizontal);
		else
			cruiseDir = CVector(1.0f, 0.0f, 0.0f);
		CVector diveDir = strike.m_vecTarget - strike.m_vecDiveStart;
		if (diveDir.MagnitudeSqr() < 0.0001f)
			diveDir = CVector(0.0f, 0.0f, -1.0f);
		diveDir.Normalise();

		float diveProgress = strike.m_fTravelled - strike.m_fCruiseLength;
		float blend = clamp(diveProgress / DRONE_DIVE_BLEND, 0.0f, 1.0f);
		blend = blend * blend * (3.0f - 2.0f * blend);
		CVector fwd = cruiseDir * (1.0f - blend) + diveDir * blend;
		if (fwd.MagnitudeSqr() < 0.0001f)
			fwd = diveDir;
		fwd.Normalise();

		CVector oldPos = plane->GetPosition();
		bool impact = false;
		CVector impactPos = pos;
		CVector impactNormal = strike.m_vecImpactNormal;

		if (!strike.m_bIgnoreCollision) {
			CColPoint colPoint;
			CEntity *hitEntity = nil;
			if (CWorld::ProcessLineOfSight(oldPos, pos, colPoint, hitEntity,
			                                true, false, false, true, false, false, false)) {
				impact = true;
				impactPos = colPoint.point;
				impactNormal = colPoint.normal;
				if (impactNormal.MagnitudeSqr() < 0.001f)
					impactNormal = CVector(0.0f, 0.0f, 1.0f);
				else
					impactNormal.Normalise();
			}
			if (!impact) {
				bool found = false;
				float groundZ = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, pos.z, &found);
				if (found && pos.z <= groundZ + 3.0f) {
					impact = true;
					impactPos = pos;
					impactNormal = CVector(0.0f, 0.0f, 1.0f);
				}
			}
			if (!impact && (pos - strike.m_vecTarget).Magnitude() <= DRONE_IMPACT_DISTANCE) {
				// Snap the last few metres onto the mark so the blast is centred on
				// the point the player designated.
				impact = true;
				impactPos = strike.m_vecTarget;
			}
		}
		// A model-ray mark has no streamed collision on purpose: the far hull is
		// only a drawn LOD. Flying to the exact mark is the only way to avoid
		// stopping on an invisible shell; the path end snaps onto the mark.
		if (!impact && strike.m_fTravelled >= strike.m_fTotalLength) {
			impact = true;
			impactPos = strike.m_vecTarget;
		}

		CVector right = CrossProduct(fwd, CVector(0.0f, 0.0f, 1.0f));
		if (right.MagnitudeSqr() < 0.001f)
			right = CrossProduct(cruiseDir, CVector(0.0f, 0.0f, 1.0f));
		if (right.MagnitudeSqr() < 0.001f)
			right = CVector(1.0f, 0.0f, 0.0f);
		right.Normalise();
		CVector up = CrossProduct(right, fwd);

		CMatrix &m = plane->GetMatrix();
		// SetTranslate resets the basis to the identity matrix, so it has to run
		// before the attitude is written or every frame would end up level.
		m.SetTranslate(impact ? impactPos : pos);
		m.GetRight() = right;
		m.GetForward() = fwd;
		m.GetUp() = up;
		m.UpdateRW();
		plane->UpdateRwFrame();
		plane->bIsInSafePosition = true;
		plane->RemoveAndAdd();

		// REVC_DRONE_DEBUGCAM=1: park a fixed camera abeam the hull so a
		// screenshot shows whether the rendered model follows the flight basis.
		static bool s_bDebugCamChecked = false;
		static bool s_bDebugCam = false;
		if (!s_bDebugCamChecked) {
			const char *env = getenv("REVC_DRONE_DEBUGCAM");
			s_bDebugCam = env != nil && env[0] != '\0' && env[0] != '0';
			s_bDebugCamChecked = true;
		}
		if (s_bDebugCam) {
			CVector camSide = CrossProduct(fwd, CVector(0.0f, 0.0f, 1.0f));
			if (camSide.MagnitudeSqr() < 0.01f)
				camSide = CVector(1.0f, 0.0f, 0.0f);
			camSide.Normalise();
			CVector lookAt = impact ? impactPos : pos;
			CVector camPos = lookAt + camSide * 90.0f + CVector(0.0f, 0.0f, 25.0f) - fwd * 30.0f;
			TheCamera.SetCamPositionForFixedMode(camPos, CVector(0.0f, 0.0f, 0.0f));
			TheCamera.TakeControlNoEntity(lookAt, JUMP_CUT, CAMCONTROL_SCRIPT);
		}

		// Keep the hull's velocity consistent so the break-up debris inherits
		// the dive direction (vehicle speeds are in units per 1/50 s tick).
		plane->m_vecMoveSpeed = fwd * (speed / 50.0f);
		plane->m_fSpeed = speed / 50.0f;

		if ((int32)(now - strike.m_nNextAttitudeLog) >= 0) {
			strike.m_nNextAttitudeLog = now + 2000;
			RwMatrix *rwm = nil;
			if (plane->GetClump() != nil)
				rwm = RwFrameGetMatrix(RpClumpGetFrame(plane->GetClump()));
			if (rwm != nil)
				DroneLog("[drone] att f=%.2f fwd=(%.2f %.2f %.2f) eta=%.1f speed=%.0fkm/h rwup=(%.2f %.2f %.2f) rwat=(%.2f %.2f %.2f)",
				         f, fwd.x, fwd.y, fwd.z, strike.m_fTimeToImpact, speed * 3.6f,
				         rwm->up.x, rwm->up.y, rwm->up.z, rwm->at.x, rwm->at.y, rwm->at.z);
			else
				DroneLog("[drone] att f=%.2f fwd=(%.2f %.2f %.2f) eta=%.1f speed=%.0fkm/h rw=?",
				         f, fwd.x, fwd.y, fwd.z, strike.m_fTimeToImpact, speed * 3.6f);
		}

		if (impact) {
			// Hand the break-up to ProcessControl so BlowUpCar and the blast
			// run inside CWorld::Process rather than before it.
			strike.m_vecImpactNormal = impactNormal;
			plane->m_vecDroneImpactPos = impactPos;
			plane->m_bDroneImpact = true;
			plane->m_bDroneStrike = false;
			strike.m_bDetonationPending = true;
			strike.m_nDetonateTime = now;
			strike.m_fTimeToImpact = 0.0f;
			DroneLog("[drone] impact pos=(%.1f %.1f %.1f) normal=(%.2f %.2f %.2f) speed=%.1f m/s",
			         impactPos.x, impactPos.y, impactPos.z,
			         impactNormal.x, impactNormal.y, impactNormal.z, speed);
		}

		if (!anyActive && strike.m_fTimeToImpact > 0.0f) {
			anyActive = true;
			nearestTime = strike.m_fTimeToImpact;
		} else if (strike.m_fTimeToImpact > 0.0f && strike.m_fTimeToImpact < nearestTime) {
			nearestTime = strike.m_fTimeToImpact;
		}
	}

	if (anyActive) {
		int32 seconds = int32(ceil(Max(nearestTime, 0.0f)));
		if (seconds < 0)
			seconds = 0;
		if (seconds != ms_nHudLastSeconds)
			CreateHudTexture(seconds);
	} else {
		ms_nHudLastSeconds = -1;
	}
	RainDiagSetPhase("drone: update done");
}

void
CDrone::OnDroneImpact(CPlane *plane, const CVector &pos)
{
	Strike *strike = FindStrike(plane);
	if (strike == nil || !strike->m_bDetonationPending)
		return;

	uint32 now = CTimer::GetTimeInMilliseconds();
	strike->m_bDetonationPending = false;
	strike->m_bDetonated = true;
	strike->m_nDetonateTime = now;
	strike->m_bBurning = !strike->m_bRain;
	strike->m_vecBurnCenter = pos;
	strike->m_nBurnEndTime = now + (strike->m_bRain ? DRONE_RAIN_BURN_DURATION_MS : DRONE_BURN_DURATION_MS);
	strike->m_nNextBurnFxTime = now;
	strike->m_nBurnTicks = 0;
	strike->m_fTimeToImpact = 0.0f;

	DroneLog("[drone] detonate begin pos=(%.1f %.1f %.1f)", pos.x, pos.y, pos.z);
	RainDiagSetPhase("drone: applyblast begin");
	ApplyBlast(*strike, pos);
	RainDiagSetPhase("drone: applyblast done");
	DroneLog("[drone] blast done, embedding fragments");
	if (!strike->m_bRain)
		CFragmentDebris::EmbedAtTarget(pos, strike->m_vecImpactNormal);
	DroneLog("[drone] embed done");
	RainDiagSetPhase("drone: onimpact done");
}

void
CDrone::ApplyBlast(Strike &strike, const CVector &pos)
{
	// Damage is deferred to CDrone::Update: this function runs inside
	// CWorld::Process, and damaging/deleting traffic or peds there can invalidate
	// the entity list or hand back null pool slots. Only visuals run here.
	strike.m_bDamagePending = true;
	strike.m_nDamageDueTime = CTimer::GetTimeInMilliseconds() + DRONE_DAMAGE_DELAY_MS;
	strike.m_vecDamagePos = pos;

	float fxScale = DroneFarFxScale(pos);

	CVector ground = pos;
	bool found = false;
	float groundZ = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, pos.z + 80.0f, &found);
	if (found && groundZ < ground.z)
		ground.z = groundZ + 0.3f;
	if (!strike.m_bRain)
		gFireManager.StartFire(ground, 3.0f, false);

	// At 8 km a 20 m fireball is a couple of pixels. Scale the drone's own
	// fireball/smoke with distance and add more puffs so the cloud still reads.
	int32 fireballCount = fxScale > 2.0f ? 3 : 1;
	int32 fireballLife = fxScale > 2.0f ? 3000 : 1500;
	for (int32 i = 0; i < fireballCount; i++) {
		CVector fireball = ground;
		fireball.x += CGeneral::GetRandomNumberInRange(-10.0f, 10.0f) * fxScale;
		fireball.y += CGeneral::GetRandomNumberInRange(-10.0f, 10.0f) * fxScale;
		fireball.z += CGeneral::GetRandomNumberInRange(0.5f, 2.0f) * fxScale;
		float size = Min(400.0f, CGeneral::GetRandomNumberInRange(20.0f, 30.0f) * fxScale);
		CParticle::AddParticle(PARTICLE_FIREBALL, fireball, CVector(0.0f, 0.0f, 0.10f), nil,
		                       size, CRGBA(255, 150, 40, 255), 0, 0, 0, fireballLife);
	}

	int32 smokeCount = fxScale > 2.0f ? 4 : 2;
	for (int32 i = 0; i < smokeCount; i++) {
		CVector smoke = ground;
		smoke.x += CGeneral::GetRandomNumberInRange(-12.0f, 12.0f) * fxScale;
		smoke.y += CGeneral::GetRandomNumberInRange(-12.0f, 12.0f) * fxScale;
		smoke.z += CGeneral::GetRandomNumberInRange(1.0f, 5.0f) * fxScale;
		float size = Min(360.0f, CGeneral::GetRandomNumberInRange(14.0f, 20.0f) * fxScale);
		CParticle::AddParticle(PARTICLE_FIREBALL_SMOKE, smoke,
		                       CVector(0.0f, 0.0f, 0.10f), nil,
		                       size, CRGBA(18, 16, 15, 255), 0, 0, 0, 8000);
	}

	TheCamera.CamShake(1.0f, pos.x, pos.y, pos.z);
	DroneLog("[drone] blast visual pos=(%.1f %.1f %.1f) fxScale=%.1f rain=%d damage_due=+%ums",
	         pos.x, pos.y, pos.z, fxScale, strike.m_bRain ? 1 : 0, DRONE_DAMAGE_DELAY_MS);
}

void
CDrone::ApplyBlastDamage(Strike &strike)
{
	RainDiagSetPhase("drone: damage begin");
	CVector pos = strike.m_vecDamagePos;
	CEntity *culprit = FindPlayerPed();
	float pedRadius = strike.m_bRain ? 25.0f : DRONE_DAMAGE_RADIUS;
	float vehRadius = strike.m_bRain ? 20.0f : DRONE_VEHICLE_RADIUS;
	int32 vehBudget = strike.m_bRain ? 2 : 8;
	int32 pedBudget = strike.m_bRain ? 8 : 1000000;

	// Deferred out of CWorld::Process. Rain hulls also skip the stock blast:
	// ten 8 m blasts would still delete and ignite entities in one frame, while
	// the hull already produced its own fireball. The single strike keeps the
	// original local blast.
	if (!strike.m_bRain){
		// A drone strike counts towards the ten-hit rule like a rocket does.
		CDestruction3D::SetBlastSource(CDestruction3D::BLAST_SOURCE_DRONE);
		CWorld::TriggerExplosion(pos, 20.0f, 300.0f, culprit, false);
	}
	RainDiagSetPhase("drone: stock done");

	int32 hitPeds = 0;
	float radiusSqr = SQR(pedRadius);
	if (CPools::GetPedPool() != nil) {
		int32 numPeds = CPools::GetPedPool()->GetSize();
		for (int32 i = numPeds - 1; i >= 0; i--) {
			CPed *ped = CPools::GetPedPool()->GetSlot(i);
			if (ped == nil || ped->bInVehicle || ped->m_fHealth <= 0.0f)
				continue;
			if ((ped->GetPosition() - pos).MagnitudeSqr() > radiusSqr)
				continue;
			if (hitPeds >= pedBudget)
				break;
			ped->InflictDamage(culprit, WEAPONTYPE_EXPLOSION, DRONE_BLAST_DAMAGE,
			                   PEDPIECE_TORSO, 0);
			hitPeds++;
		}
	}

	RainDiagSetPhase("drone: peds done");
	int32 hitVehicles = DamageVehicles(pos, culprit, vehBudget, vehRadius);
	RainDiagSetPhase("drone: vehicles done");
	if (!strike.m_bRain)
		CExplosion::AddExplosion(nil, culprit, EXPLOSION_HELI2, pos, 0);

	DroneLog("[drone] delayed damage pos=(%.1f %.1f %.1f) ped_radius=%.0f veh_radius=%.0f peds=%d vehicles=%d rain=%d",
	         pos.x, pos.y, pos.z, pedRadius, vehRadius, hitPeds, hitVehicles, strike.m_bRain ? 1 : 0);
}

int
CDrone::DamageVehicles(const CVector &pos, CEntity *culprit, int maxCount, float radius)
{
	if (CPools::GetVehiclePool() == nil)
		return 0;
	float radiusSqr = SQR(radius);
	int32 damaged = 0;
	while (damaged < maxCount) {
		CVehicle *best = nil;
		float bestDist = 1.0e9f;
		int32 numVehicles = CPools::GetVehiclePool()->GetSize();
		for (int32 i = numVehicles - 1; i >= 0; i--) {
			CVehicle *veh = CPools::GetVehiclePool()->GetSlot(i);
			if (veh == nil || veh->m_fHealth <= 0.0f || veh->GetStatus() == STATUS_WRECKED)
				continue;
			// Never treat another rain/single-strike airliner as a target: the
			// ten hulls share one 50 m disc and would chain-detonate mid-dive.
			if (veh->IsPlane()) {
				CPlane *plane = (CPlane*)veh;
				if (plane->m_bDroneStrike || plane->m_bDroneImpact || plane->m_bDroneRain)
					continue;
			}
			float dist = (veh->GetPosition() - pos).MagnitudeSqr();
			if (dist > radiusSqr || dist >= bestDist)
				continue;
			best = veh;
			bestDist = dist;
		}
		if (best == nil)
			break;
		best->InflictDamage(culprit, WEAPONTYPE_EXPLOSION, DRONE_BLAST_DAMAGE);
		damaged++;
	}
	return damaged;
}

void
CDrone::UpdateBurn(Strike &strike, uint32 now)
{
	if ((int32)(now - strike.m_nBurnEndTime) >= 0) {
		strike.m_bBurning = false;
		DroneLog("[drone] burn end");
		return;
	}

	if ((int32)(now - strike.m_nNextBurnFxTime) < 0)
		return;
	strike.m_nNextBurnFxTime = now + (strike.m_bRain ? DRONE_RAIN_BURN_TICK_MS : DRONE_BURN_TICK_MS);
	strike.m_nBurnTicks++;
	DroneLog("[drone] burn tick=%u begin", strike.m_nBurnTicks);

	int32 damaged = DamageVehicles(strike.m_vecBurnCenter, FindPlayerPed(), 2, DRONE_VEHICLE_RADIUS);
	if (damaged > 0)
		DroneLog("[drone] burn vehicles +%d (tick %u)", damaged, strike.m_nBurnTicks);
	SpawnBurnFx(strike);
	DroneLog("[drone] burn tick=%u ok", strike.m_nBurnTicks);
}

void
CDrone::SpawnBurnFx(const Strike &strike)
{
	float angle = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
	float radius = strike.m_bRain ? DRONE_RAIN_RADIUS : DRONE_VISUAL_RADIUS;
	float dist = Sqrt(CGeneral::GetRandomNumberInRange(0.0f, 1.0f)) * radius;
	CVector p = strike.m_vecBurnCenter;
	p.x += Cos(angle) * dist;
	p.y += Sin(angle) * dist;

	bool found = false;
	float groundZ = CWorld::FindGroundZFor3DCoord(p.x, p.y, p.z + 80.0f, &found);
	if (found)
		p.z = groundZ + 0.2f;
	else
		p.z = strike.m_vecBurnCenter.z;

	CEntity *culprit = FindPlayerPed();
	float fxScale = DroneFarFxScale(strike.m_vecBurnCenter);

	// Black smoke across the visual radius (50 m for a rain hull, 200 m for the
	// single strike).
	CVector smoke = p;
	smoke.z += CGeneral::GetRandomNumberInRange(0.8f, 2.5f) * fxScale;
	CParticle::AddParticle(PARTICLE_FIREBALL_SMOKE, smoke,
	                       CVector(CGeneral::GetRandomNumberInRange(-0.05f, 0.05f),
	                               CGeneral::GetRandomNumberInRange(-0.05f, 0.05f), 0.10f),
	                       nil, Min(320.0f, CGeneral::GetRandomNumberInRange(8.0f, 14.0f) * fxScale),
	                       CRGBA(18, 16, 15, 255), 0, 0, 0, 6000);

	// Real fire and damaging secondary explosions stay within 40 m of the
	// impact; the outer ring is smoke/fireball visuals only.
	float realAngle = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
	float realDist = Sqrt(CGeneral::GetRandomNumberInRange(0.0f, 1.0f)) * DRONE_REAL_FIRE_RADIUS;
	CVector realPos = strike.m_vecBurnCenter;
	realPos.x += Cos(realAngle) * realDist;
	realPos.y += Sin(realAngle) * realDist;
	bool realFound = false;
	float realGroundZ = CWorld::FindGroundZFor3DCoord(realPos.x, realPos.y, realPos.z + 80.0f, &realFound);
	if (realFound)
		realPos.z = realGroundZ + 0.2f;
	else
		realPos.z = strike.m_vecBurnCenter.z;

	int32 fireEvery = strike.m_bRain ? 4 : 2;
	if ((strike.m_nBurnTicks % fireEvery) == 0) {
		gFireManager.StartFire(realPos, CGeneral::GetRandomNumberInRange(2.0f, 3.5f), false);
		CVector flame = realPos;
		flame.z += CGeneral::GetRandomNumberInRange(0.3f, 1.2f);
		CParticle::AddParticle(PARTICLE_CARFLAME, flame, CVector(0.0f, 0.0f, 0.07f), nil,
		                       Min(220.0f, CGeneral::GetRandomNumberInRange(2.0f, 3.5f) * fxScale), 0, 0, 0,
		                       CGeneral::GetRandomNumberInRange(1200, 1800));
	}

	int32 explosionEvery = strike.m_bRain ? 8 : 4;
	if (strike.m_nBurnTicks > 0 && (strike.m_nBurnTicks % explosionEvery) == 0)
		CExplosion::AddExplosion(nil, culprit, EXPLOSION_ROCKET, realPos, 0);
}

void
CDrone::CreateHudTexture(int seconds)
{
	wchar_t text[64];
	_snwprintf_s(text, 64, _TRUNCATE, L"\u65E0\u4EBA\u673A\u6765\u88AD\u5012\u8BA1\u65F6\uFF1A%d\u79D2", seconds);
	CreateCountdownTexture(&ms_pHudTexture, &ms_nHudTextureWidth, &ms_nHudTextureHeight, text);
	ms_nHudLastSeconds = seconds;
}

void
CDrone::CreateCountdownTexture(RwTexture **ppTexture, int32 *pWidth, int32 *pHeight,
                               const wchar_t *text)
{
	uint8 *rgba = new uint8[HUD_TEX_WIDTH * HUD_TEX_HEIGHT * 4];
	if (rgba == nil)
		return;
	memset(rgba, 0, HUD_TEX_WIDTH * HUD_TEX_HEIGHT * 4);

	HDC screen = CreateCompatibleDC(nil);
	if (screen == nil) {
		delete[] rgba;
		return;
	}

	BITMAPINFO bmi;
	memset(&bmi, 0, sizeof(bmi));
	bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bmi.bmiHeader.biWidth = HUD_TEX_WIDTH;
	bmi.bmiHeader.biHeight = -HUD_TEX_HEIGHT;
	bmi.bmiHeader.biPlanes = 1;
	bmi.bmiHeader.biBitCount = 32;
	bmi.bmiHeader.biCompression = BI_RGB;

	void *bits = nil;
	HBITMAP bitmap = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nil, 0);
	if (bitmap == nil || bits == nil) {
		DeleteDC(screen);
		delete[] rgba;
		return;
	}
	HGDIOBJ oldBitmap = SelectObject(screen, bitmap);
	memset(bits, 0, HUD_TEX_WIDTH * HUD_TEX_HEIGHT * 4);

	HFONT font = CreateFontW(-30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
	                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
	                         ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
	                         L"Microsoft YaHei");
	if (font == nil)
		font = CreateFontW(-30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
		                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		                   ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
		                   L"SimHei");
	HGDIOBJ oldFont = SelectObject(screen, font);

	SetBkMode(screen, TRANSPARENT);
	int32 len = int32(wcslen(text));
	SIZE size;
	memset(&size, 0, sizeof(size));
	GetTextExtentPoint32W(screen, text, len, &size);
	int32 x = (HUD_TEX_WIDTH - size.cx) / 2;
	int32 y = (HUD_TEX_HEIGHT - size.cy) / 2;
	if (x < 0) x = 0;
	if (y < 0) y = 0;

	// Red shadow is converted to pure black later; white text becomes the glyph.
	SetTextColor(screen, RGB(255, 0, 0));
	for (int32 oy = -2; oy <= 2; oy++)
		for (int32 ox = -2; ox <= 2; ox++)
			if (ox != 0 || oy != 0)
				TextOutW(screen, x + ox, y + oy, text, len);
	SetTextColor(screen, RGB(255, 255, 255));
	TextOutW(screen, x, y, text, len);

	SelectObject(screen, oldFont);
	DeleteObject(font);

	uint8 *src = (uint8*)bits;
	for (int32 i = 0; i < HUD_TEX_WIDTH * HUD_TEX_HEIGHT; i++) {
		uint8 b = src[i * 4 + 0];
		uint8 g = src[i * 4 + 1];
		uint8 r = src[i * 4 + 2];
		uint8 a;
		uint8 outR, outG, outB;
		if (r == 0 && g == 0 && b == 0) {
			a = 0;
			outR = outG = outB = 0;
		} else if (g > 24 || b > 24) {
			a = r;
			outR = outG = outB = 255;
		} else {
			a = r;
			outR = outG = outB = 0;
		}
		rgba[i * 4 + 0] = outR;
		rgba[i * 4 + 1] = outG;
		rgba[i * 4 + 2] = outB;
		rgba[i * 4 + 3] = a;
	}

	SelectObject(screen, oldBitmap);
	DeleteObject(bitmap);
	DeleteDC(screen);

	RwImage *image = RwImageCreate(HUD_TEX_WIDTH, HUD_TEX_HEIGHT, 32);
	if (image == nil) {
		delete[] rgba;
		return;
	}
	RwImageSetPixels(image, rgba);
	RwImageSetStride(image, HUD_TEX_WIDTH * 4);

	if (*ppTexture == nil) {
		RwInt32 w, h, d, flags;
		RwImageFindRasterFormat(image, rwRASTERTYPETEXTURE, &w, &h, &d, &flags);
		RwRaster *raster = RwRasterCreate(w, h, d, flags);
		if (raster == nil) {
			RwImageDestroy(image);
			delete[] rgba;
			return;
		}
		RwRasterSetFromImage(raster, image);
		*ppTexture = RwTextureCreate(raster);
		*pWidth = HUD_TEX_WIDTH;
		*pHeight = HUD_TEX_HEIGHT;
	} else {
		RwRasterSetFromImage(RwTextureGetRaster(*ppTexture), image);
	}

	RwImageDestroy(image);
	delete[] rgba;
}

void
CDrone::DestroyHudTexture()
{
	if (ms_pHudTexture) {
		RwTextureDestroy(ms_pHudTexture);
		ms_pHudTexture = nil;
	}
	ms_nHudTextureWidth = 0;
	ms_nHudTextureHeight = 0;
	ms_nHudLastSeconds = -1;
}

void
CDrone::DrawCountdownTexture(RwTexture *texture, int32 width, int32 height)
{
	if (texture == nil || width <= 0 || height <= 0)
		return;

	float h = SCREEN_SCALE_Y(30.0f);
	float w = h * float(width) / float(height);
	float x = (SCREEN_WIDTH - w) * 0.5f;
	float y = SCREEN_HEIGHT - h - SCREEN_SCALE_Y(36.0f);

	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
	RwRenderStateSet(rwRENDERSTATETEXTUREFILTER, (void*)rwFILTERLINEAR);
	RwRenderStateSet(rwRENDERSTATETEXTUREADDRESS, (void*)rwTEXTUREADDRESSCLAMP);

	CSprite2d sprite;
	sprite.m_pTexture = texture;
	sprite.Draw(CRect(x, y, x + w, y + h), CRGBA(255, 255, 255, 255));
	sprite.m_pTexture = nil;

	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)TRUE);
}

void
CDrone::DrawHud()
{
	bool anyActive = false;
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		const Strike &strike = ms_aStrikes[i];
		if (strike.m_pPlane != nil && !strike.m_bDetonated &&
		    !strike.m_bDetonationPending && strike.m_fTimeToImpact > 0.0f)
			anyActive = true;
	}
	if (!anyActive || ms_pHudTexture == nil)
		return;

	DrawCountdownTexture(ms_pHudTexture, ms_nHudTextureWidth, ms_nHudTextureHeight);
}

void
CDrone::LogStage(const char *stage)
{
	DroneLog("[drone] %s", stage);
}

void
CDrone::DebugStrikeAtCrosshair()
{
	Designate();
}

void
CDrone::DebugCancelAll()
{
	for (int32 i = 0; i < DRONE_MAX_STRIKES; i++) {
		Strike &strike = ms_aStrikes[i];
		if (strike.m_pPlane != nil) {
			CWorld::Remove(strike.m_pPlane);
			delete strike.m_pPlane;
			strike.m_pPlane = nil;
		}
		strike.m_bDetonated = false;
		strike.m_bDetonationPending = false;
		strike.m_bBurning = false;
		strike.m_fTravelled = 0.0f;
		strike.m_nNextAttitudeLog = 0;
		strike.m_fTimeToImpact = 0.0f;
	}
	ms_nHudLastSeconds = -1;
}
