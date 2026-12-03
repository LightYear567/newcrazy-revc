#include "common.h"
#include "main.h"

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "BlackHole.h"
#include "Camera.h"
#include "Drone.h"
#include "Entity.h"
#include "General.h"
#include "ModelIndices.h"
#include "Ped.h"
#include "PlayerInfo.h"
#include "PlayerPed.h"
#include "Pools.h"
#include "Timer.h"
#include "ToonShade3D.h"
#include "Vehicle.h"
#include "WaterLevel.h"
#include "WeaponInfo.h"
#include "World.h"

// The hole itself: three metres across, ten seconds of life.
static const float BLACKHOLE_DIAMETER = 3.0f;
static const float BLACKHOLE_BASE_RADIUS = BLACKHOLE_DIAMETER * 0.5f;
static const float BLACKHOLE_LIFETIME = 10.0f;
// "3d around it" - three diameters, so nine metres of reach.
static const float BLACKHOLE_PULL_RADIUS = BLACKHOLE_DIAMETER * 3.0f;
// Fixed pull: every victim closes in at the same speed regardless of distance,
// which is what makes the effect read as a tractor beam instead of a nudge.
static const float BLACKHOLE_PULL_SPEED = 12.0f;
static const float BLACKHOLE_SWALLOW_PED = 1.1f;
static const float BLACKHOLE_SWALLOW_VEHICLE = 2.2f;
// Holes never sit on the ground: they float with a small gap under the horizon.
static const float BLACKHOLE_HOVER_CLEARANCE = 0.6f;
// Mutual gravity. Tuned so a pair eight metres apart orbits in about six
// seconds - fast enough to read inside the ten second lifetime.
static const float BLACKHOLE_GRAVITY = 600.0f;
static const float BLACKHOLE_GRAVITY_SOFTENING = 1.0f;
static const float BLACKHOLE_MAX_ACCEL = 60.0f;
static const float BLACKHOLE_MAX_SPEED = 30.0f;
// Below one, the orbit decays slowly so close systems eventually collide and
// merge, which is the second half of the weapon's behaviour.
static const float BLACKHOLE_ORBIT_FACTOR = 0.98f;
static const float BLACKHOLE_HOVER_STIFF = 6.0f;
static const float BLACKHOLE_HOVER_DAMP = 3.0f;
static const float BLACKHOLE_MERGE_FLASH = 0.4f;
// How long after the first Update the automated test opens its cluster, so the
// save has finished loading and the fly camera has reached its setup position.
static const uint32 BLACKHOLE_AUTOTEST_DELAY_MS = 2500;

CBlackHole::Hole *CBlackHole::ms_pHoles = nil;
int32 CBlackHole::ms_nNumHoles = 0;
int32 CBlackHole::ms_nCapacity = 0;
bool CBlackHole::ms_bAutoTestDone = false;

RwTexture *CBlackHole::ms_pHudTexture = nil;
int32 CBlackHole::ms_nHudTextureWidth = 0;
int32 CBlackHole::ms_nHudTextureHeight = 0;
int32 CBlackHole::ms_nHudLastCount = -1;
int32 CBlackHole::ms_nHudLastSeconds = -1;

static FILE *ms_pBlackHoleLog;

static void
BlackHoleLog(const char *fmt, ...)
{
	if (ms_pBlackHoleLog == nil)
		ms_pBlackHoleLog = fopen("reVC-blackhole.log", "a");
	if (ms_pBlackHoleLog == nil)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(ms_pBlackHoleLog, fmt, ap);
	va_end(ap);
	fputc('\n', ms_pBlackHoleLog);
	fflush(ms_pBlackHoleLog);
}

void
CBlackHole::ReserveHoles(int32 count)
{
	if (count <= ms_nCapacity)
		return;

	int32 newCapacity = ms_nCapacity > 0 ? ms_nCapacity : BLACKHOLE_INITIAL_CAPACITY;
	while (newCapacity < count)
		newCapacity *= 2;

	Hole *newHoles = new Hole[newCapacity];
	for (int32 i = 0; i < ms_nNumHoles; i++)
		newHoles[i] = ms_pHoles[i];
	for (int32 i = ms_nNumHoles; i < newCapacity; i++) {
		newHoles[i].m_bActive = false;
		newHoles[i].m_vecPos = CVector(0.0f, 0.0f, 0.0f);
		newHoles[i].m_vecVel = CVector(0.0f, 0.0f, 0.0f);
		newHoles[i].m_fVelZ = 0.0f;
		newHoles[i].m_fRadius = 0.0f;
		newHoles[i].m_fMass = 0.0f;
		newHoles[i].m_fLifeLeft = 0.0f;
		newHoles[i].m_fSpin = 0.0f;
		newHoles[i].m_fFlash = 0.0f;
		newHoles[i].m_nSwallowedPeds = 0;
		newHoles[i].m_nSwallowedVehicles = 0;
	}

	delete[] ms_pHoles;
	ms_pHoles = newHoles;
	ms_nCapacity = newCapacity;
}

CBlackHole::Hole *
CBlackHole::FindFreeSlot()
{
	for (int32 i = 0; i < ms_nNumHoles; i++)
		if (!ms_pHoles[i].m_bActive)
			return &ms_pHoles[i];
	ReserveHoles(ms_nNumHoles + 1);
	return &ms_pHoles[ms_nNumHoles++];
}

void
CBlackHole::Initialise()
{
	ms_nNumHoles = 0;
	ms_bAutoTestDone = false;
	ReserveHoles(BLACKHOLE_INITIAL_CAPACITY);
	// No log line here: CWeapon::InitialiseWeapons runs while the file manager
	// is still pointed at DATA, so the log would land in data/ instead of next
	// to the exe. The first spawn opens it in the right place.
}

void
CBlackHole::Shutdown()
{
	DestroyHudTexture();
	delete[] ms_pHoles;
	ms_pHoles = nil;
	ms_nNumHoles = 0;
	ms_nCapacity = 0;
}

bool
CBlackHole::GetBarycentre(CVector &centre, float &totalMass)
{
	centre = CVector(0.0f, 0.0f, 0.0f);
	totalMass = 0.0f;
	for (int32 i = 0; i < ms_nNumHoles; i++) {
		if (!ms_pHoles[i].m_bActive)
			continue;
		centre += ms_pHoles[i].m_vecPos * ms_pHoles[i].m_fMass;
		totalMass += ms_pHoles[i].m_fMass;
	}
	if (totalMass <= 0.0f)
		return false;
	centre /= totalMass;
	return true;
}

void
CBlackHole::Spawn(const CVector &pos)
{
	// Sample the existing system before the newcomer joins it: its orbital
	// speed has to be computed against the holes that are already here.
	CVector centre;
	float systemMass = 0.0f;
	bool hasSystem = GetBarycentre(centre, systemMass);

	Hole *hole = FindFreeSlot();
	hole->m_bActive = true;
	hole->m_vecPos = pos;
	// A grenade that lands on the pavement would otherwise spend half a second
	// climbing out of it through the hover spring; start at the rest height.
	bool foundGround = false;
	float groundZ = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, pos.z + 25.0f, &foundGround);
	if (foundGround) {
		float restZ = groundZ + BLACKHOLE_BASE_RADIUS + BLACKHOLE_HOVER_CLEARANCE;
		if (hole->m_vecPos.z < restZ)
			hole->m_vecPos.z = restZ;
	}
	hole->m_vecVel = CVector(0.0f, 0.0f, 0.0f);
	hole->m_fVelZ = 0.0f;
	hole->m_fRadius = BLACKHOLE_BASE_RADIUS;
	hole->m_fMass = 1.0f;
	hole->m_fLifeLeft = BLACKHOLE_LIFETIME;
	hole->m_fSpin = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
	hole->m_fFlash = 0.0f;
	hole->m_nSwallowedPeds = 0;
	hole->m_nSwallowedVehicles = 0;

	// Orbital insertion: give the newcomer the tangential speed of a nearly
	// circular orbit around the holes that already exist, so a handful of
	// throws settles into a spinning multi-star system instead of a pile that
	// falls straight together. The old holes get an equal and opposite drift so
	// the system's barycentre stays where the first hole opened.
	if (hasSystem && systemMass > 0.0f) {
		CVector offset = pos - centre;
		offset.z = 0.0f;
		float dist = offset.Magnitude();
		float mergeDist = BLACKHOLE_BASE_RADIUS * 2.0f;
		if (dist > mergeDist) {
			CVector tangent(-offset.y, offset.x, 0.0f);
			tangent.Normalise();
			// Circular *relative* speed of the new pair. Splitting it in inverse
			// proportion to mass is what keeps the barycentre fixed and stops the
			// newcomer from flying off: feeding the newcomer the whole orbital
			// speed overshoots by sqrt((M+m)/M) and the system evaporates.
			float totalMass = systemMass + hole->m_fMass;
			float vRel = Sqrt(BLACKHOLE_GRAVITY * totalMass / dist) * BLACKHOLE_ORBIT_FACTOR;
			hole->m_vecVel = tangent * (vRel * systemMass / totalMass);
			CVector drift = tangent * (vRel * hole->m_fMass / totalMass);
			for (int32 i = 0; i < ms_nNumHoles; i++) {
				if (!ms_pHoles[i].m_bActive || &ms_pHoles[i] == hole)
					continue;
				ms_pHoles[i].m_vecVel -= drift;
			}
		}
	}

	BlackHoleLog("spawn n=%d pos=(%.1f %.1f %.1f) vel=(%.2f %.2f)",
	             GetActiveCount(), pos.x, pos.y, pos.z, hole->m_vecVel.x, hole->m_vecVel.y);
}

int32
CBlackHole::GetActiveCount()
{
	int32 count = 0;
	for (int32 i = 0; i < ms_nNumHoles; i++)
		if (ms_pHoles[i].m_bActive)
			count++;
	return count;
}

void
CBlackHole::ApplyGravity(float timeStep)
{
	for (int32 i = 0; i < ms_nNumHoles; i++) {
		if (!ms_pHoles[i].m_bActive)
			continue;
		for (int32 j = i + 1; j < ms_nNumHoles; j++) {
			if (!ms_pHoles[j].m_bActive)
				continue;

			CVector delta = ms_pHoles[j].m_vecPos - ms_pHoles[i].m_vecPos;
			// Vertical coupling is deliberately weak: the system is a disc that
			// hovers over the street, not a ball of holes.
			delta.z *= 0.35f;
			float distSqr = delta.MagnitudeSqr();
			float dist = Sqrt(distSqr);
			if (dist < 0.01f)
				continue;

			CVector dir = delta * (1.0f / dist);
			float accel = BLACKHOLE_GRAVITY / (distSqr + BLACKHOLE_GRAVITY_SOFTENING);
			if (accel > BLACKHOLE_MAX_ACCEL)
				accel = BLACKHOLE_MAX_ACCEL;

			ms_pHoles[i].m_vecVel += dir * (accel * ms_pHoles[j].m_fMass * timeStep);
			ms_pHoles[j].m_vecVel -= dir * (accel * ms_pHoles[i].m_fMass * timeStep);
		}
	}
}

void
CBlackHole::Integrate(float timeStep)
{
	for (int32 i = 0; i < ms_nNumHoles; i++) {
		Hole &hole = ms_pHoles[i];
		if (!hole.m_bActive)
			continue;

		hole.m_fLifeLeft -= timeStep;
		if (hole.m_fLifeLeft <= 0.0f) {
			hole.m_bActive = false;
			BlackHoleLog("expire swallowedPeds=%u swallowedVehicles=%u",
			             hole.m_nSwallowedPeds, hole.m_nSwallowedVehicles);
			continue;
		}

		float speedSqr = hole.m_vecVel.MagnitudeSqr();
		if (speedSqr > SQR(BLACKHOLE_MAX_SPEED))
			hole.m_vecVel *= BLACKHOLE_MAX_SPEED / Sqrt(speedSqr);

		hole.m_vecPos += hole.m_vecVel * timeStep;

		// Hover spring: keep the hole a fixed height above whatever is below it,
		// so holes never sink into the pavement or the sea floor. The probe
		// starts well above the hole: casting from just above a buried hole
		// would return the surface underneath it and pin it inside the dune.
		bool foundGround = false;
		float groundZ = CWorld::FindGroundZFor3DCoord(hole.m_vecPos.x, hole.m_vecPos.y,
		                                             hole.m_vecPos.z + 25.0f, &foundGround);
		// Over water the "ground" is the sea bed, which would let the hole dip
		// below the surface. Float on the water plane instead.
		float waterZ = 0.0f;
		if (CWaterLevel::GetWaterLevel(hole.m_vecPos.x, hole.m_vecPos.y, hole.m_vecPos.z, &waterZ, true)) {
			if (!foundGround || waterZ > groundZ) {
				groundZ = waterZ;
				foundGround = true;
			}
		}
		if (foundGround) {
			// Float with the whole horizon above the surface: a merged hole is
			// bigger, so the rest height has to grow with the radius or the
			// lower half of the sphere sinks into the pavement.
			float restZ = groundZ + hole.m_fRadius + BLACKHOLE_HOVER_CLEARANCE;
			float error = restZ - hole.m_vecPos.z;
			hole.m_fVelZ += (error * BLACKHOLE_HOVER_STIFF - hole.m_fVelZ * BLACKHOLE_HOVER_DAMP) * timeStep;
			hole.m_fVelZ = clamp(hole.m_fVelZ, -8.0f, 8.0f);
			hole.m_vecPos.z += hole.m_fVelZ * timeStep;
			float floorZ = groundZ + hole.m_fRadius;
			if (hole.m_vecPos.z < floorZ)
				hole.m_vecPos.z = floorZ;
		}

		hole.m_fSpin += timeStep * (1.6f + 0.4f * hole.m_fMass);
		if (hole.m_fSpin > TWOPI)
			hole.m_fSpin -= TWOPI;
		if (hole.m_fFlash > 0.0f)
			hole.m_fFlash = Max(0.0f, hole.m_fFlash - timeStep);
	}
}

void
CBlackHole::MergeTouching()
{
	for (int32 i = 0; i < ms_nNumHoles; i++) {
		if (!ms_pHoles[i].m_bActive)
			continue;
		for (int32 j = i + 1; j < ms_nNumHoles; j++) {
			if (!ms_pHoles[j].m_bActive)
				continue;

			float dist = (ms_pHoles[j].m_vecPos - ms_pHoles[i].m_vecPos).Magnitude();
			if (dist > ms_pHoles[i].m_fRadius + ms_pHoles[j].m_fRadius)
				continue;

			// The heavier hole keeps the slot and absorbs the lighter one. Mass
			// adds, radius follows the volume, so two 3 m holes make a 3.78 m one.
			int32 keep = ms_pHoles[i].m_fMass >= ms_pHoles[j].m_fMass ? i : j;
			int32 gone = keep == i ? j : i;
			Hole &a = ms_pHoles[keep];
			Hole &b = ms_pHoles[gone];

			float massA = a.m_fMass;
			float massB = b.m_fMass;
			float total = massA + massB;
			a.m_vecPos = (a.m_vecPos * massA + b.m_vecPos * massB) * (1.0f / total);
			a.m_vecVel = (a.m_vecVel * massA + b.m_vecVel * massB) * (1.0f / total);
			a.m_fMass = total;
			a.m_fRadius = BLACKHOLE_BASE_RADIUS * Pow(total, 1.0f / 3.0f);
			a.m_fLifeLeft = Max(a.m_fLifeLeft, b.m_fLifeLeft);
			a.m_fFlash = BLACKHOLE_MERGE_FLASH;
			a.m_nSwallowedPeds += b.m_nSwallowedPeds;
			a.m_nSwallowedVehicles += b.m_nSwallowedVehicles;
			b.m_bActive = false;

			BlackHoleLog("merge mass=%.2f radius=%.2f pos=(%.1f %.1f %.1f) n=%d",
			             a.m_fMass, a.m_fRadius, a.m_vecPos.x, a.m_vecPos.y, a.m_vecPos.z,
			             GetActiveCount());

			if (!ms_pHoles[i].m_bActive)
				break;
		}
	}
}

void
CBlackHole::SwallowVehicle(CEntity *entity)
{
	CVehicle *vehicle = (CVehicle *)entity;

	// Occupants go first: FlagToDestroyWhenNextProcessed detaches them from the
	// vehicle, so deleting it here cannot leave a dangling m_pMyVehicle behind.
	for (int32 i = 0; i < vehicle->m_nNumMaxPassengers; i++)
		if (vehicle->pPassengers[i] != nil)
			vehicle->pPassengers[i]->FlagToDestroyWhenNextProcessed();
	if (vehicle->pDriver != nil)
		vehicle->pDriver->FlagToDestroyWhenNextProcessed();

	CWorld::Remove(vehicle);
	CWorld::RemoveReferencesToDeletedObject(vehicle);
	delete vehicle;
}

void
CBlackHole::PullEntities(float timeStep)
{
	if (ms_nNumHoles == 0)
		return;

	CPed *player = FindPlayerPed();
	CVehicle *playerVehicle = FindPlayerVehicle();
	float pullSqr = SQR(BLACKHOLE_PULL_RADIUS);
	float step = BLACKHOLE_PULL_SPEED * timeStep;

	// Each victim is claimed by the nearest hole only, so overlapping holes do
	// not stack their pull and turn the street into a rocket launcher.
	int32 poolSize = CPools::GetPedPool()->GetSize();
	for (int32 i = 0; i < poolSize; i++) {
		CPed *ped = CPools::GetPedPool()->GetSlot(i);
		if (ped == nil || ped == player)
			continue;
		if (ped->bRemoveFromWorld || ped->m_nPedState == PED_DEAD || ped->m_fHealth <= 0.0f)
			continue;
		// Riders are moved by their vehicle; pulling both would double the speed
		// and then delete the car out from under a ped that is still seated.
		if (ped->InVehicle())
			continue;

		CVector pos = ped->GetPosition();
		Hole *best = nil;
		float bestSqr = pullSqr;
		for (int32 h = 0; h < ms_nNumHoles; h++) {
			if (!ms_pHoles[h].m_bActive)
				continue;
			float distSqr = (ms_pHoles[h].m_vecPos - pos).MagnitudeSqr();
			if (distSqr < bestSqr) {
				bestSqr = distSqr;
				best = &ms_pHoles[h];
			}
		}
		if (best == nil)
			continue;

		if (bestSqr < SQR(BLACKHOLE_SWALLOW_PED)) {
			ped->FlagToDestroyWhenNextProcessed();
			best->m_nSwallowedPeds++;
			continue;
		}

		CVector direction = best->m_vecPos - pos;
		direction.Normalise();
		CWorld::Remove(ped);
		ped->SetPosition(pos + direction * step);
		ped->GetMatrix().UpdateRW();
		ped->UpdateRwFrame();
		CWorld::Add(ped);
	}

	poolSize = CPools::GetVehiclePool()->GetSize();
	for (int32 i = 0; i < poolSize; i++) {
		CVehicle *vehicle = CPools::GetVehiclePool()->GetSlot(i);
		if (vehicle == nil || vehicle == playerVehicle)
			continue;
		if (vehicle->bRemoveFromWorld)
			continue;

		CVector pos = vehicle->GetPosition();
		Hole *best = nil;
		float bestSqr = pullSqr;
		for (int32 h = 0; h < ms_nNumHoles; h++) {
			if (!ms_pHoles[h].m_bActive)
				continue;
			float distSqr = (ms_pHoles[h].m_vecPos - pos).MagnitudeSqr();
			if (distSqr < bestSqr) {
				bestSqr = distSqr;
				best = &ms_pHoles[h];
			}
		}
		if (best == nil)
			continue;

		if (bestSqr < SQR(BLACKHOLE_SWALLOW_VEHICLE)) {
			SwallowVehicle(vehicle);
			best->m_nSwallowedVehicles++;
			continue;
		}

		CVector direction = best->m_vecPos - pos;
		direction.Normalise();
		CWorld::Remove(vehicle);
		vehicle->SetPosition(pos + direction * step);
		vehicle->GetMatrix().UpdateRW();
		vehicle->UpdateRwFrame();
		CWorld::Add(vehicle);
	}
}

void
CBlackHole::Update()
{
	// Automated acceptance hook: -watertest plus the env var opens a three-hole
	// system in front of the flown camera, so the whole physics + render path
	// runs inside the existing screenshot harness.
	//
	// The delay is measured from the first Update, not from CTimer's absolute
	// value: the game clock already reads ~21,000,000 ms at boot, so an
	// absolute test fires on the frame the save is still loading and anchors
	// the cluster on the pre-teleport camera - thousands of metres away.
	if (!ms_bAutoTestDone && gbWaterAutoTest) {
		const char *env = getenv("REVC_BLACKHOLE_AUTOTEST");
		static uint32 autoTestBase;
		if (autoTestBase == 0)
			autoTestBase = CTimer::GetTimeInMilliseconds();
		bool armed = CTimer::GetTimeInMilliseconds() - autoTestBase > BLACKHOLE_AUTOTEST_DELAY_MS;
		if (env != nil && env[0] == '1' && armed) {
			ms_bAutoTestDone = true;
			// The toon material gallery parks a row of eight shaded spheres
			// 13 m in front of the camera in every -watertest run; it would sit
			// on top of the holes. Clear it so the capture shows the weapon.
			CToonShade3D::RemoveGallery();
			DebugSpawnCluster(3);
		} else if (env != nil && env[0] == '2' && armed) {
			// Merge check: two holes closer than the sum of their radii have to
			// fuse into a single 3.78 m hole on the next frame.
			ms_bAutoTestDone = true;
			CToonShade3D::RemoveGallery();
			DebugMergeTest();
		}
	}

	if (ms_nNumHoles == 0)
		return;

	float timeStep = CTimer::GetTimeStepInSeconds();
	if (timeStep <= 0.0f)
		return;
	// A paused or hitching frame must not fling the system across the map.
	if (timeStep > 0.1f)
		timeStep = 0.1f;

	ApplyGravity(timeStep);
	Integrate(timeStep);
	MergeTouching();
	PullEntities(timeStep);
}

void
CBlackHole::DebugSpawnAtCrosshair()
{
	if (FindPlayerPed() == nil)
		return;

	CVector start = TheCamera.GetPosition();
	CVector dir = TheCamera.Cams[TheCamera.ActiveCam].Front;
	float distance = 25.0f;

	CColPoint point;
	CEntity *hitEntity = nil;
	if (CWorld::ProcessLineOfSight(start, start + dir * 300.0f, point, hitEntity,
	                               true, true, true, true, false, false))
		distance = Max(4.0f, (point.point - start).Magnitude());

	CVector pos = start + dir * distance;
	bool foundGround = false;
	float groundZ = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, pos.z + 40.0f, &foundGround);
	if (foundGround)
		pos.z = groundZ + BLACKHOLE_BASE_RADIUS + BLACKHOLE_HOVER_CLEARANCE;
	Spawn(pos);
}

void
CBlackHole::DebugSpawnCluster(int32 count)
{
	CPed *player = FindPlayerPed();
	if (player == nil)
		return;
	if (count < 1)
		count = 1;

	CVector forward = TheCamera.Cams[TheCamera.ActiveCam].Front;
	forward.z = 0.0f;
	if (forward.MagnitudeSqr() < 0.001f) {
		forward = player->GetForward();
		forward.z = 0.0f;
	}
	forward.Normalise();
	CVector right(-forward.y, forward.x, 0.0f);

	// Anchor on the camera, not the player: in the automated fly-cam test the
	// ped sits far above the ground and a ground-level cluster would be out of
	// frame.
	CVector eye = TheCamera.GetPosition();
	CVector centre = eye + forward * 30.0f;
	// Fallback height when nothing is below; over land the probe below wins.
	centre.z = eye.z - 2.0f;
	// Drop the cluster onto the ground under it: a hole spawned at eye height
	// can start inside a dune and stay hidden until the spring digs it out.
	bool foundGround = false;
	float groundZ = CWorld::FindGroundZFor3DCoord(centre.x, centre.y, centre.z + 40.0f, &foundGround);
	if (foundGround)
		centre.z = groundZ + BLACKHOLE_BASE_RADIUS + BLACKHOLE_HOVER_CLEARANCE;
	BlackHoleLog("cluster count=%d centre=(%.1f %.1f %.1f) groundZ=%.1f found=%d",
	             count, centre.x, centre.y, centre.z, groundZ, foundGround);

	for (int32 i = 0; i < count; i++) {
		float angle = TWOPI * i / count;
		// 6 m ring: wide enough that the trio does not fuse on the first frame,
		// tight enough that all three stay inside the camera's 70 degree view.
		CVector pos = centre + right * (Cos(angle) * 6.0f) + forward * (Sin(angle) * 6.0f);
		Spawn(pos);
	}
}

void
CBlackHole::DebugMergeTest()
{
	CPed *player = FindPlayerPed();
	if (player == nil)
		return;

	CVector forward = TheCamera.Cams[TheCamera.ActiveCam].Front;
	forward.z = 0.0f;
	if (forward.MagnitudeSqr() < 0.001f) {
		forward = player->GetForward();
		forward.z = 0.0f;
	}
	forward.Normalise();
	CVector right(-forward.y, forward.x, 0.0f);

	CVector eye = TheCamera.GetPosition();
	CVector centre = eye + forward * 18.0f;
	centre.z = eye.z - 2.0f;
	for (int32 i = 0; i < 2; i++)
		Spawn(centre + right * (i == 0 ? -1.0f : 1.0f));
	BlackHoleLog("merge test: two holes 2 m apart");
}

void
CBlackHole::DebugClearAll()
{
	for (int32 i = 0; i < ms_nNumHoles; i++)
		ms_pHoles[i].m_bActive = false;
	BlackHoleLog("clear all");
}

void
CBlackHole::RenderHole(const Hole &hole)
{
	const int32 rings = 10;
	const int32 segments = 16;
	RwIm3DVertex sphere[rings * segments];

	// Event horizon: a plain opaque black sphere. Z-write stays on so the far
	// half of the accretion ring is correctly hidden behind it.
	for (int32 r = 0; r < rings; r++) {
		float phi = PI * r / (rings - 1);
		float ringRadius = hole.m_fRadius * Sin(phi);
		float dz = hole.m_fRadius * Cos(phi);
		for (int32 s = 0; s < segments; s++) {
			float theta = TWOPI * s / segments;
			RwIm3DVertex *v = &sphere[r * segments + s];
			RwIm3DVertexSetPos(v,
				hole.m_vecPos.x + ringRadius * Cos(theta),
				hole.m_vecPos.y + ringRadius * Sin(theta),
				hole.m_vecPos.z + dz);
			RwIm3DVertexSetRGBA(v, 0, 0, 0, 255);
		}
	}

	if (RwIm3DTransform(sphere, rings * segments, nil, rwIM3D_VERTEXRGBA)) {
		for (int32 r = 0; r < rings - 1; r++) {
			for (int32 s = 0; s < segments; s++) {
				int32 nextS = (s + 1) % segments;
				RwImVertexIndex indices[6] = {
					(RwImVertexIndex)(r * segments + s),
					(RwImVertexIndex)((r + 1) * segments + s),
					(RwImVertexIndex)(r * segments + nextS),
					(RwImVertexIndex)((r + 1) * segments + s),
					(RwImVertexIndex)((r + 1) * segments + nextS),
					(RwImVertexIndex)(r * segments + nextS),
				};
				RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, indices, 6);
			}
		}
		RwIm3DEnd();
	}

	// Accretion ring, built in the camera plane so it reads from any angle. The
	// three bright arcs rotate with m_fSpin, which is what makes the hole look
	// like it is spinning.
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void *)FALSE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void *)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void *)rwBLENDONE);

	CVector forward = TheCamera.Cams[TheCamera.ActiveCam].Front;
	CVector up = TheCamera.Cams[TheCamera.ActiveCam].Up;
	CVector right = CrossProduct(up, forward);
	right.Normalise();
	up.Normalise();

	// The ring is built in a plane through the hole's centre, which is a whole
	// radius behind the sphere's nearest surface - the depth test would then
	// throw the entire ring away. Push it just in front of the horizon.
	CVector toCamera = TheCamera.GetPosition() - hole.m_vecPos;
	toCamera.Normalise();
	CVector ringCentre = hole.m_vecPos + toCamera * (hole.m_fRadius * 1.05f);

	const int32 seg = BLACKHOLE_RING_SEGMENTS;
	RwIm3DVertex ring[2 * seg];
	float innerRadius = hole.m_fRadius * 1.02f;
	float outerRadius = hole.m_fRadius * 1.95f;
	// A merging hole flashes: the ring balloons out while it fades.
	if (hole.m_fFlash > 0.0f) {
		float k = 1.0f - hole.m_fFlash / BLACKHOLE_MERGE_FLASH;
		innerRadius *= 1.0f + k * 2.0f;
		outerRadius *= 1.0f + k * 1.6f;
	}

	for (int32 s = 0; s < seg; s++) {
		float theta = TWOPI * s / seg;
		float lobe = 0.55f + 0.45f * Sin(theta * 3.0f + hole.m_fSpin * 4.0f);
		float alphaScale = lobe;
		if (hole.m_fFlash > 0.0f)
			alphaScale = Max(alphaScale, hole.m_fFlash / BLACKHOLE_MERGE_FLASH);

		CVector dir = right * Cos(theta) + up * Sin(theta);
		RwIm3DVertexSetPos(&ring[2 * s], ringCentre.x + dir.x * innerRadius,
		                   ringCentre.y + dir.y * innerRadius,
		                   ringCentre.z + dir.z * innerRadius);
		RwIm3DVertexSetRGBA(&ring[2 * s], 255, 232, 200, (uint8)(200.0f * alphaScale));

		RwIm3DVertexSetPos(&ring[2 * s + 1], ringCentre.x + dir.x * outerRadius,
		                   ringCentre.y + dir.y * outerRadius,
		                   ringCentre.z + dir.z * outerRadius);
		RwIm3DVertexSetRGBA(&ring[2 * s + 1], 96, 44, 208, 0);
	}

	if (RwIm3DTransform(ring, 2 * seg, nil, rwIM3D_VERTEXRGBA)) {
		for (int32 s = 0; s < seg; s++) {
			int32 next = (s + 1) % seg;
			RwImVertexIndex indices[6] = {
				(RwImVertexIndex)(2 * s),
				(RwImVertexIndex)(2 * s + 1),
				(RwImVertexIndex)(2 * next),
				(RwImVertexIndex)(2 * s + 1),
				(RwImVertexIndex)(2 * next + 1),
				(RwImVertexIndex)(2 * next),
			};
			RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, indices, 6);
		}
		RwIm3DEnd();
	}
}

void
CBlackHole::Render()
{
	int32 active = 0;
	for (int32 i = 0; i < ms_nNumHoles; i++)
		if (ms_pHoles[i].m_bActive)
			active++;
	if (active == 0)
		return;

	void *cullMode = nil;
	void *shadeMode = nil;
	void *zTest = nil;
	void *zWrite = nil;
	void *vertexAlpha = nil;
	void *srcBlend = nil;
	void *destBlend = nil;
	void *fogEnable = nil;
	void *textureRaster = nil;
	RwRenderStateGet(rwRENDERSTATECULLMODE, &cullMode);
	RwRenderStateGet(rwRENDERSTATESHADEMODE, &shadeMode);
	RwRenderStateGet(rwRENDERSTATEZTESTENABLE, &zTest);
	RwRenderStateGet(rwRENDERSTATEZWRITEENABLE, &zWrite);
	RwRenderStateGet(rwRENDERSTATEVERTEXALPHAENABLE, &vertexAlpha);
	RwRenderStateGet(rwRENDERSTATESRCBLEND, &srcBlend);
	RwRenderStateGet(rwRENDERSTATEDESTBLEND, &destBlend);
	RwRenderStateGet(rwRENDERSTATEFOGENABLE, &fogEnable);
	RwRenderStateGet(rwRENDERSTATETEXTURERASTER, &textureRaster);

	RwRenderStateSet(rwRENDERSTATECULLMODE, (void *)rwCULLMODENACULLMODE);
	RwRenderStateSet(rwRENDERSTATESHADEMODE, (void *)rwSHADEMODEGOURAUD);
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void *)TRUE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void *)TRUE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void *)TRUE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void *)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void *)rwBLENDINVSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void *)FALSE);
	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, (void *)NULL);

	for (int32 i = 0; i < ms_nNumHoles; i++)
		if (ms_pHoles[i].m_bActive)
			RenderHole(ms_pHoles[i]);

	RwRenderStateSet(rwRENDERSTATECULLMODE, cullMode);
	RwRenderStateSet(rwRENDERSTATESHADEMODE, shadeMode);
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, zTest);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, zWrite);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, vertexAlpha);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, srcBlend);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, destBlend);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, fogEnable);
	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, textureRaster);
}

void
CBlackHole::DestroyHudTexture()
{
	if (ms_pHudTexture) {
		RwTextureDestroy(ms_pHudTexture);
		ms_pHudTexture = nil;
	}
	ms_nHudTextureWidth = 0;
	ms_nHudTextureHeight = 0;
	ms_nHudLastCount = -1;
	ms_nHudLastSeconds = -1;
}

void
CBlackHole::DrawHud()
{
	int32 count = 0;
	float nearest = -1.0f;
	for (int32 i = 0; i < ms_nNumHoles; i++) {
		if (!ms_pHoles[i].m_bActive)
			continue;
		count++;
		if (nearest < 0.0f || ms_pHoles[i].m_fLifeLeft < nearest)
			nearest = ms_pHoles[i].m_fLifeLeft;
	}
	if (count == 0) {
		ms_nHudLastCount = -1;
		ms_nHudLastSeconds = -1;
		return;
	}

	int32 seconds = int32(nearest + 0.999f);
	if (seconds < 0)
		seconds = 0;
	// Rebuilding the texture costs a GDI round trip, so only do it when the
	// countdown text actually changes - but draw it every frame.
	if (count != ms_nHudLastCount || seconds != ms_nHudLastSeconds || ms_pHudTexture == nil) {
		wchar_t text[64];
		_snwprintf_s(text, 64, _TRUNCATE, L"\u9ED1\u6D1E %d \u4E2A  \u5269\u4F59 %d \u79D2", count, seconds);
		CDrone::CreateCountdownTexture(&ms_pHudTexture, &ms_nHudTextureWidth, &ms_nHudTextureHeight, text);
		ms_nHudLastCount = count;
		ms_nHudLastSeconds = seconds;
	}

	if (ms_pHudTexture != nil)
		CDrone::DrawCountdownTexture(ms_pHudTexture, ms_nHudTextureWidth, ms_nHudTextureHeight);
}
