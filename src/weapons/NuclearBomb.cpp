#include "common.h"
#include "main.h"

#include "NuclearBomb.h"
#include "NuclearBombFX.h"
#include "NuclearAirdrop.h"
#include "AnimBlendAssociation.h"
#include "AnimManager.h"
#include "BeachNightlife.h"
#include "Camera.h"
#include "CarCtrl.h"
#include "Explosion.h"
#include "Font.h"
#include "General.h"
#include "Pad.h"
#include "Ped.h"
#include "PlayerPed.h"
#include "PlayerInfo.h"
#include "Pools.h"
#include "RpAnimBlend.h"
#include "Timer.h"
#include "Destruction3D.h"
#include "Traffic3D.h"
#include "Vehicle.h"
#include "World.h"
#include <stdlib.h>
#include <vector>

static const float NUCLEAR_DAMAGE_RADIUS = 500.0f;
static const uint32 NUCLEAR_REACTION_MS = 20000;

// Player launch. No height target and no arc control: the warhead throws the
// ped along the force vector -- outward from the fireball, up at
// NUCLEAR_LAUNCH_ANGLE_DEG -- and from there it is an ordinary ballistic arc
// with the engine's own gravity and air drag.
//
// The impulse does not land on the blast frame either: the shockwave is a ring
// expanding at the speed CNuclearBombFX draws it with, and the push arrives
// when that ring reaches the ped. Both halves read the same curve, so a take
// cannot show the wave passing a ped without moving him.
static const float NUCLEAR_LAUNCH_SPEED = 95.0f;	// m/s at ground zero
static const float NUCLEAR_LAUNCH_ANGLE_DEG = 62.0f;	// above the horizon
static bool sPendingLaunch;
static CVector sLaunchBlastPos;
static uint32 sLaunchDue;		// when the ring reaches the ped, ms
static float sLaunchDist;

struct NuclearLaunch
{
	int32 handle;
	uint32 started;
	bool active;
};

static NuclearLaunch sPeds[NUMPEDS];
static NuclearLaunch sVehicles[NUMVEHICLES];
static std::vector<CVector> sPending;
static int32 sProtectedPlayer = -1;
static uint32 sProtectionStarted;

// After the fixed 500 m hit the blast keeps walking outwards behind the shockwave ring
// drawn by CNuclearBombFX, so damage and visuals share one curve. The ring covers
// 5 km in 12 s (about 417 m/s); stepping the shells at 10 Hz keeps each pass to a
// ~42 m band and stops the scan from repeating six times per frame at 60 fps.
static const uint32 NUCLEAR_SHELL_INTERVAL_MS = 100;
static const int32 MAX_BLAST_WAVES = 32;

struct BlastWave
{
	CVector pos;
	uint32 started;
	uint32 nextShell;
	float appliedRadius;
	int32 peds;
	int32 vehicles;
	int32 shells;
	bool active;
};

struct ShellHit
{
	int32 peds;
	int32 vehicles;
	int32 virtualPeds;
	int32 virtualCars;
};

static BlastWave sWaves[MAX_BLAST_WAVES];

extern uint8 gPlayerFlyMode;
extern uint8 gPlayerFlyAutoLift;

// CPool::GetJustIndex asserts the slot is still allocated. The blast walks both pools
// while it hands out damage, and an entity can be destroyed in the middle of that
// pass, so asking for a raw index afterwards trips `!GetIsFree(index)` in the Debug
// build (a modal dialog the harness cannot dismiss -- the reported freeze).
// IsValidEntry does the range + free-bit test without asserting; a stale row just
// means "not launched", which is what the caller wants anyway.
static NuclearLaunch *
LaunchEntry(CEntity *entity)
{
	if (entity->IsPed()) {
		CPedPool *pool = CPools::GetPedPool();
		if (!pool->IsValidEntry((CPed *)entity))
			return nil;
		int32 index = pool->GetJustIndex_NoFreeAssert((CPed *)entity);
		if (index < 0 || index >= NUMPEDS)
			return nil;
		return &sPeds[index];
	}
	if (entity->IsVehicle()) {
		CVehiclePool *pool = CPools::GetVehiclePool();
		if (!pool->IsValidEntry((CVehicle *)entity))
			return nil;
		int32 index = pool->GetJustIndex_NoFreeAssert((CVehicle *)entity);
		if (index < 0 || index >= NUMVEHICLES)
			return nil;
		return &sVehicles[index];
	}
	return nil;
}

static void
TrackLaunch(CEntity *entity)
{
	NuclearLaunch *entry = LaunchEntry(entity);
	if (entry == nil)
		return;
	entry->handle = entity->IsPed()
		? CPools::GetPedPool()->GetIndex((CPed *)entity)
		: CPools::GetVehiclePool()->GetIndex((CVehicle *)entity);
	entry->started = CTimer::GetTimeInMilliseconds();
	entry->active = true;
}

bool
CNuclearBomb::IsLaunched(const CEntity *entity)
{
	if (!entity)
		return false;
	CEntity *liveEntity = const_cast<CEntity *>(entity);
	NuclearLaunch *entry = LaunchEntry(liveEntity);
	if (entry == nil || !entry->active)
		return false;
	int32 handle = liveEntity->IsPed()
		? CPools::GetPedPool()->GetIndex((CPed *)entity)
		: CPools::GetVehiclePool()->GetIndex((CVehicle *)entity);
	return entry->handle == handle &&
		CTimer::GetTimeInMilliseconds() - entry->started < NUCLEAR_REACTION_MS;
}

bool
CNuclearBomb::ProtectsPlayer(const CPed *ped)
{
	if (!ped || ped != FindPlayerPed() || sProtectedPlayer < 0 || ped->m_fHealth <= 0.0f)
		return false;
	if (CPools::GetPedPool()->GetIndex((CPed *)ped) != sProtectedPlayer)
		return false;
	uint32 elapsed = CTimer::GetTimeInMilliseconds() - sProtectionStarted;
	return elapsed < NUCLEAR_REACTION_MS || (elapsed < 60000 && !ped->bIsStanding);
}

static CVector
BlastVelocity(const CVector &offset, bool vehicle)
{
	float strength = 1.0f - clamp(offset.Magnitude() / NUCLEAR_DAMAGE_RADIUS, 0.0f, 1.0f);
	CVector outward(offset.x, offset.y, 0.0f);
	if (outward.MagnitudeSqr() < 0.01f)
		outward = CVector(0.0f, 1.0f, 0.0f);
	outward.Normalise();
	// A ped is thrown along the force vector: outward from the fireball, up at
	// NUCLEAR_LAUNCH_ANGLE_DEG, at NUCLEAR_LAUNCH_SPEED near ground zero. That
	// is a ballistic arc, not a scripted climb -- no height target, no
	// per-frame re-assertion. Vehicles keep their old, much smaller arc.
	float speed = NUCLEAR_LAUNCH_SPEED * (0.35f + 0.65f * strength);
	float angle = NUCLEAR_LAUNCH_ANGLE_DEG * (PI / 180.0f);
	float radial = vehicle ? 22.0f + 24.0f * strength : speed * Cos(angle);
	CVector velocity = outward * radial;
	velocity.z = vehicle ? 22.0f + 12.0f * strength : speed * Sin(angle);
	return velocity / 50.0f;
}

// Sanity helpers for the blast's physics hand-off. A non-finite position or speed
// spreads: the entity's matrix goes NaN, the camera follows the player into NaN, and
// every line-of-sight query that touches it walks the collision grid with a NaN
// sector index. Catch it at the one place the nuke writes velocity.
static bool
IsFiniteValue(float v)
{
	return v == v && v > -1.0e30f && v < 1.0e30f;
}

static bool
IsFiniteVector(const CVector &v)
{
	return IsFiniteValue(v.x) && IsFiniteValue(v.y) && IsFiniteValue(v.z);
}

static void
ReportBadBlastInput(const char *what, CPhysical *entity, const CVector &velocity)
{
	static int32 reported;
	if (reported >= 12)
		return;
	reported++;
	FILE *log = fopen("reVC-nuclear.log", "a");
	if (log == nil)
		return;
	CVector pos = entity->GetPosition();
	fprintf(log, "bad-blast %s mass=%.4f pos=(%.2f %.2f %.2f) speed=(%.2f %.2f %.2f) want=(%.2f %.2f %.2f)\n",
		what, entity->m_fMass, pos.x, pos.y, pos.z,
		entity->m_vecMoveSpeed.x, entity->m_vecMoveSpeed.y, entity->m_vecMoveSpeed.z,
		velocity.x, velocity.y, velocity.z);
	fclose(log);
}

// CPhysical::ApplyMoveForce does speed += force*(1/m_fMass), so feeding it
// (velocity - speed) * m_fMass only works out to "speed = velocity" while the mass
// stays finite and non-zero. With m_fMass == 0 the round trip is 0 * inf = NaN and
// the entity is poisoned. Assign the target speed - same result, no division.
static void
SetBlastVelocity(CPhysical *entity, const CVector &velocity, const char *what)
{
	if (!IsFiniteValue(entity->m_fMass) || entity->m_fMass <= 0.0f ||
	    !IsFiniteVector(entity->m_vecMoveSpeed) || !IsFiniteVector(velocity))
		ReportBadBlastInput(what, entity, velocity);
	entity->m_vecMoveSpeed = IsFiniteVector(velocity) ? velocity : CVector(0.0f, 0.0f, 0.0f);
}

static void
EjectPed(CPed *ped)
{
	if (ped->m_attachedTo)
		ped->DettachPedFromEntity();
	if (!ped->bInVehicle || !ped->m_pMyVehicle)
		return;
	CVehicle *vehicle = ped->m_pMyVehicle;
	CVector position = vehicle->GetPosition();
	// A vehicle whose model is still streaming has no colmodel to measure, and the
	// bounding box is not guaranteed finite; either one used to put the ped at a
	// garbage height (or dereference nil) for the rest of the blast.
	CColModel *col = vehicle->GetColModel();
	float lift = (col != nil && IsFiniteValue(col->boundingBox.max.z)) ? col->boundingBox.max.z + 1.5f : 3.0f;
	position.z += Max(3.0f, lift);
	if (!IsFiniteVector(position))
		position = vehicle->GetPosition();
	CPed::PedSetOutCarCB(nil, ped);
	ped->RemoveInCarAnims();
	CWorld::Remove(ped);
	ped->SetPosition(position);
	ped->UpdateRwFrame();
	CWorld::Add(ped);
}

// Registers the throw; the force itself lands later, when the shockwave ring
// reaches the ped. See MaintainPlayerLaunch.
void
CNuclearBomb::LaunchPlayer(const CVector &blastPos)
{
	CPlayerPed *player = FindPlayerPed();
	if (!player)
		return;
	float dist = (player->GetPosition() - blastPos).Magnitude();
	sLaunchBlastPos = blastPos;
	sLaunchDist = dist;
	// The ring is the one CNuclearBombFX draws; asking it for the age at this
	// radius is what keeps the impulse on the same clock as the visible wave.
	sLaunchDue = CTimer::GetTimeInMilliseconds() +
	             uint32(CNuclearBombFX::GetBlastAgeForRadius(dist) * 1000.0f);
	sPendingLaunch = true;
	// Keep the damage protection alive through the flight, or a stray hit
	// before the wave arrives ends the take early.
	sProtectedPlayer = CPools::GetPedPool()->GetIndex(player);
	sProtectionStarted = CTimer::GetTimeInMilliseconds();
	FILE *log = fopen("reVC-nuclear.log", "a");
	if (log) {
		fprintf(log, "launch pending dist=%.1f delay=%ums\n",
			sLaunchDist, sLaunchDue - CTimer::GetTimeInMilliseconds());
		fclose(log);
	}
}

static void
MaintainPlayerLaunch(void)
{
	if (!sPendingLaunch)
		return;
	CPlayerPed *player = FindPlayerPed();
	if (!player) {
		sPendingLaunch = false;
		return;
	}
	uint32 now = CTimer::GetTimeInMilliseconds();
	if (now < sLaunchDue)
		return;		// the ring has not reached the ped yet
	sPendingLaunch = false;

	CVector pedPos = player->GetPosition();
	float dist = (pedPos - sLaunchBlastPos).Magnitude();
	CVector away = pedPos - sLaunchBlastPos;
	away.z = 0.0f;
	if (away.MagnitudeSqr() > 0.01f)
		away.Normalise();
	else
		away = CVector(0.0f, 1.0f, 0.0f);
	// Force falls off with distance the way the ring does, but never to zero:
	// a ped at the edge of the damage radius still gets knocked off his feet.
	float strength = 1.0f - clamp(dist / NUCLEAR_DAMAGE_RADIUS, 0.0f, 1.0f);
	float speed = NUCLEAR_LAUNCH_SPEED * (0.35f + 0.65f * strength);
	float angle = NUCLEAR_LAUNCH_ANGLE_DEG * (PI / 180.0f);
	float vz = speed * Sin(angle) * (1.0f / 50.0f);
	float vxy = speed * Cos(angle) * (1.0f / 50.0f);

	player->bIsStanding = false;
	player->bWasStanding = false;
	player->bKnockedUpIntoAir = true;
	player->bAffectedByGravity = true;
	player->bUsesCollision = true;
	player->SetIsStatic(false);
	player->RemoveFromMovingList();
	player->AddToMovingList();
	player->SetFall(3000, ANIM_STD_FALL_ONBACK, true);
	CVector vel = player->m_vecMoveSpeed;
	vel.x = away.x * vxy;
	vel.y = away.y * vxy;
	vel.z = vz;
	player->m_vecMoveSpeed = vel;
	FILE *log = fopen("reVC-nuclear.log", "a");
	if (log) {
		fprintf(log, "launch fire dist=%.1f speed=%.1f angle=%.0f vz=%.2f vxy=%.2f dir=(%.2f %.2f)\n",
			dist, speed, NUCLEAR_LAUNCH_ANGLE_DEG, vz, vxy, away.x, away.y);
		fclose(log);
	}
}

// One damage pass over the shell (innerRadius, radius]. Everything already inside
// innerRadius belongs to an earlier pass and must not be flung a second time.
static ShellHit
ApplyDamageShell(const CVector &position, float innerRadius, float radius)
{
	ShellHit hit = { 0, 0, 0, 0 };
	const float radiusSquared = SQR(radius);
	const float innerSquared = innerRadius > 0.0f ? SQR(innerRadius) : -1.0f;
	hit.virtualPeds = CBeachNightlife::ApplyNuclearBlast(position, radius, innerRadius);
	hit.virtualCars = Traffic3D::ApplyNuclearBlast(position, radius, innerRadius);
	CPlayerPed *player = FindPlayerPed();

	for (int32 i = 0; i < CPools::GetPedPool()->GetSize(); i++) {
		CPed *ped = CPools::GetPedPool()->GetSlot(i);
		if (!ped || ped->DyingOrDead() || !ped->GetClump())
			continue;
		CVector offset = ped->GetPosition() - position;
		float distanceSqr = offset.MagnitudeSqr();
		if (distanceSqr > radiusSquared || distanceSqr < innerSquared)
			continue;
		TrackLaunch(ped);
		if (ped == player) {
			sProtectedPlayer = CPools::GetPedPool()->GetIndex(ped);
			sProtectionStarted = CTimer::GetTimeInMilliseconds();
		}
		EjectPed(ped);
		ped->ClearAttackByRemovingAnim();
		ped->RemoveWeaponAnims(ped->m_currentWeapon, -1000.0f);
		ped->ClearLookFlag();
		ped->ClearAimFlag();
		ped->bIsAttacking = false;
		ped->bIsStanding = false;
		ped->bWasStanding = false;
		ped->bKnockedUpIntoAir = true;
		ped->bAffectedByGravity = true;
		ped->bUsesCollision = true;
		ped->SetIsStatic(false);
		ped->RemoveFromMovingList();
		ped->AddToMovingList();
		if (ped == player) {
			gPlayerFlyMode = 0;
			gPlayerFlyAutoLift = 0;
			player->ClearWeaponTarget();
			TheCamera.ClearPlayerWeaponMode();
		}
		// ANIM_STD_HIGHIMPACT_BACK is the car-hit jolt, and CPed::Fall() deliberately
		// replaces it once it passes 80% of its length: for a frontal partial it blends
		// ANIM_STD_FALL_ONFRONT, the face-down "swimming through the air" pose. A car hit
		// is over in under a second, the blast keeps the player airborne for many, so the
		// player spent the whole flight in that pose - the reported drowning animation.
		// Asking for the on-your-back air pose instead keeps CPed::Fall() on its looping
		// branch, which is the knocked-down-by-the-blast look for the entire arc.
		if (ped == player)
			ped->SetFall(3000, ANIM_STD_FALL_ONBACK, true);
		else
			ped->SetFall(3000, ANIM_STD_HIGHIMPACT_BACK, true);
		// Past the fixed radius the falloff is already zero; without the clamp a
		// distant ped would receive 1000 + 2000*negative damage and gain health.
		float strength = Max(0.0f, 1.0f - offset.Magnitude() / NUCLEAR_DAMAGE_RADIUS);
		ped->InflictDamage(player, WEAPONTYPE_NUCLEAR, 1000.0f + 2000.0f * strength,
			PEDPIECE_TORSO, 2);
		CVector velocity = BlastVelocity(offset, false);
		SetBlastVelocity(ped, velocity, "ped");
		hit.peds++;
	}

	for (int32 i = 0; i < CPools::GetVehiclePool()->GetSize(); i++) {
		CVehicle *vehicle = CPools::GetVehiclePool()->GetSlot(i);
		if (!vehicle || !vehicle->GetClump())
			continue;
		CVector offset = vehicle->GetPosition() - position;
		float distanceSqr = offset.MagnitudeSqr();
		if (distanceSqr > radiusSquared || distanceSqr < innerSquared)
			continue;
		TrackLaunch(vehicle);
		if (vehicle->GetStatus() == STATUS_SIMPLE) {
			vehicle->SetStatus(STATUS_PHYSICS);
			CCarCtrl::SwitchVehicleToRealPhysics(vehicle);
		}
		vehicle->AutoPilot.m_nCarMission = MISSION_NONE;
		vehicle->AutoPilot.m_nCruiseSpeed = 0;
		vehicle->SetIsStatic(false);
		vehicle->bUsesCollision = true;
		vehicle->bAffectedByGravity = true;
		vehicle->RemoveFromMovingList();
		vehicle->AddToMovingList();
		bool explosionProof = vehicle->bExplosionProof;
		bool canBeDamaged = vehicle->bCanBeDamaged;
		vehicle->bExplosionProof = false;
		vehicle->bCanBeDamaged = true;
		vehicle->InflictDamage(player, WEAPONTYPE_EXPLOSION, 3000.0f);
		vehicle->bExplosionProof = explosionProof;
		vehicle->bCanBeDamaged = canBeDamaged;
		CVector velocity = BlastVelocity(offset, true);
		SetBlastVelocity(vehicle, velocity, "vehicle");
		vehicle->m_vecTurnSpeed += CVector(0.025f, 0.035f, (i & 1) ? 0.02f : -0.02f);
		hit.vehicles++;
	}

	return hit;
}

static void
AddBlastWave(const CVector &position)
{
	int32 slot = -1;
	for (int32 i = 0; i < MAX_BLAST_WAVES; i++) {
		if (!sWaves[i].active) {
			slot = i;
			break;
		}
	}
	if (slot < 0)
		return;	// every slot is still expanding; keep those instead of restarting one
	uint32 now = CTimer::GetTimeInMilliseconds();
	BlastWave &wave = sWaves[slot];
	wave.pos = position;
	wave.started = now;
	wave.nextShell = now + NUCLEAR_SHELL_INTERVAL_MS;
	wave.appliedRadius = NUCLEAR_DAMAGE_RADIUS;
	wave.peds = wave.vehicles = wave.shells = 0;
	wave.active = true;
}

// Walk every live blast outwards to wherever the drawn shockwave ring has reached.
static void
UpdateBlastWaves(void)
{
	uint32 now = CTimer::GetTimeInMilliseconds();
	float maxRadius = CNuclearBombFX::GetMaxBlastRadius();
	for (int32 i = 0; i < MAX_BLAST_WAVES; i++) {
		BlastWave &wave = sWaves[i];
		if (!wave.active)
			continue;
		float age = float(now - wave.started) * 0.001f;
		float ring = CNuclearBombFX::GetBlastRadius(age);
		float outer = Max(NUCLEAR_DAMAGE_RADIUS, ring);
		if (outer > wave.appliedRadius) {
			if (now < wave.nextShell)
				continue;
			ShellHit hit = ApplyDamageShell(wave.pos, wave.appliedRadius, outer);
			wave.appliedRadius = outer;
			wave.nextShell = now + NUCLEAR_SHELL_INTERVAL_MS;
			wave.peds += hit.peds;
			wave.vehicles += hit.vehicles;
			wave.shells++;
		}
		// The ring saturates at its maximum radius; once the shells have caught up the
		// blast is finished and the slot is free again.
		if (ring >= maxRadius && wave.appliedRadius >= maxRadius) {
			wave.active = false;
			FILE *log = fopen("reVC-nuclear.log", "a");
			if (log) {
				fprintf(log, "expand game=%u pos=(%.1f %.1f %.1f) maxRadius=%.0f shells=%d peds=%d vehicles=%d\n",
					CTimer::GetTimeInMilliseconds(), wave.pos.x, wave.pos.y, wave.pos.z,
					maxRadius, wave.shells, wave.peds, wave.vehicles);
				fclose(log);
			}
		}
	}
}

static void
Detonate(const CVector &position)
{
	ShellHit hit = ApplyDamageShell(position, 0.0f, NUCLEAR_DAMAGE_RADIUS);
	CPlayerPed *player = FindPlayerPed();

	CNuclearBombFX::Spawn(position);
	CExplosion::AddExplosion(nil, player, EXPLOSION_GRENADE, position, 0);
	float cameraDistance = (TheCamera.GetPosition() - position).Magnitude();
	if (cameraDistance < 5000.0f)
		CamShakeNoPos(&TheCamera, 0.85f * (1.0f - cameraDistance / 5000.0f));
	AddBlastWave(position);
	// The nuclear path has its own damage shell and never goes through
	// CWorld::TriggerExplosion, so the map destruction has to be told here too.
	// The carve radius is clamped inside the module; a 500 m crater is not the
	// point, the buildings around the fireball are.
	CDestruction3D::OnExplosion(position, 28.0f, 1000.0f);
	// The damage shell hands out the impulse for everything inside 500 m; the
	// player's own throw is registered here and lands when the drawn shockwave
	// ring reaches him.
	CNuclearBomb::LaunchPlayer(position);
	FILE *log = fopen("reVC-nuclear.log", "a");
	if (log) {
		fprintf(log, "detonate game=%u pos=(%.1f %.1f %.1f) radius=500 fxRadius=%.0f lifetime=20 peds=%d vehicles=%d virtualPeds=%d virtualCars=%d playerHP=%.1f protected=%d objectsFree=%d\n",
			CTimer::GetTimeInMilliseconds(), position.x, position.y, position.z,
			CNuclearBombFX::GetMaxBlastRadius(),
			hit.peds, hit.vehicles, hit.virtualPeds, hit.virtualCars,
			player ? player->m_fHealth : 0.0f,
			CNuclearBomb::ProtectsPlayer(player), CPools::GetObjectPool()->GetNoOfFreeSpaces());
		fclose(log);
	}
}

void
CNuclearBomb::Initialise()
{
	memset(sPeds, 0, sizeof(sPeds));
	memset(sVehicles, 0, sizeof(sVehicles));
	memset(sWaves, 0, sizeof(sWaves));
	sPending.clear();
	sProtectedPlayer = -1;
	sPendingLaunch = false;
	CNuclearBombFX::Initialise();
}

void
CNuclearBomb::Shutdown()
{
	sPending.clear();
	memset(sWaves, 0, sizeof(sWaves));
	sProtectedPlayer = -1;
	sPendingLaunch = false;
	CNuclearBombFX::Shutdown();
}

void
CNuclearBomb::Spawn(const CVector &pos)
{
	// Projectile callbacks can run inside world iteration; defer the destructive damage pass.
	sPending.push_back(pos);
}

// Unattended reproducer for the explosion freeze/crash. Piggybacks on -watertest:
//   REVC_NUCLEAR_AUTOTEST=<n>|airdrop     warhead count of one wave, or the real formation
//   REVC_NUCLEAR_WAVES=<n>                how many waves (default 1)
//   REVC_NUCLEAR_PERIOD=<ms>              gap between waves (default 20000)
// A single wave never reproduced the user's hang, so the failure has to be driven
// repeatedly - accumulated effects, corpses, fires and pool pressure.
static int32 s_nWavesLeft = -1;
static int32 s_nWaveSize;
static bool s_bWaveAirdrop;
static bool s_bWavePending;
static uint32 s_nNextWave;
static uint32 s_nPendingSince;
static bool s_bAutoTestStarted;
// How far ahead of the player the direct-fire wave lands. 140 m keeps the player
// comfortably inside the 500 m damage radius; closer values (10-30 m) are what the
// knockback/animation reports need, so they are worth an env knob.
static float s_fAutoTestDistance = 140.0f;

static void
NuclearAutoTestParse(void)
{
	s_nWavesLeft = -1;
	const char *env = getenv("REVC_NUCLEAR_AUTOTEST");
	if (env == nil)
		return;
	s_nWavesLeft = 1;
	s_nWaveSize = 1;
	if (env[0] == 'a' || env[0] == 'A') {
		s_bWaveAirdrop = true;
	} else {
		s_nWaveSize = atoi(env);
		if (s_nWaveSize < 1)
			s_nWaveSize = 1;
		if (s_nWaveSize > 32)
			s_nWaveSize = 32;
	}
	const char *waves = getenv("REVC_NUCLEAR_WAVES");
	if (waves != nil) {
		int32 value = atoi(waves);
		if (value > 0)
			s_nWavesLeft = value;
	}
	const char *dist = getenv("REVC_NUCLEAR_AUTOTEST_DIST");
	if (dist != nil) {
		float value = float(atof(dist));
		if (value > 1.0f)
			s_fAutoTestDistance = value;
	}
}

// Ground the warhead so the blast is not spent underground. FindGroundZFor3DCoord
// misses on some intersections, hence the line-of-sight fallback.
static float
AutoTestGroundZ(const CVector &pos)
{
	bool found = false;
	float ground = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, pos.z + 200.0f, &found);
	if (found)
		return ground + 1.0f;
	CColPoint point;
	CEntity *entity = nil;
	if (CWorld::ProcessLineOfSight(CVector(pos.x, pos.y, pos.z + 200.0f),
			CVector(pos.x, pos.y, pos.z - 200.0f), point, entity,
			true, false, false, false, false, false))
		return point.point.z + 1.0f;
	return pos.z;
}

static void
NuclearAutoTestFireWave(void)
{
	CPlayerPed *player = FindPlayerPed();
	if (player == nil)
		return;

	if (s_bWaveAirdrop) {
		// The airtrain model needs a frame or two to stream in; retry until the
		// formation actually exists before spending the wave.
		if (!s_bWavePending || CTimer::GetTimeInMilliseconds() - s_nPendingSince > 500) {
			CNuclearAirdrop::DebugDropAhead();
			s_bWavePending = true;
			s_nPendingSince = CTimer::GetTimeInMilliseconds();
			return;
		}
		if (CNuclearAirdrop::IsActive() || CNuclearAirdrop::GetCountdownSeconds() >= 0.0f) {
			s_bWavePending = false;
			s_nWavesLeft--;
			FILE *log = fopen("reVC-nuclear.log", "a");
			if (log) {
				fprintf(log, "autotest airdrop wave left=%d game=%u\n",
				        s_nWavesLeft, CTimer::GetTimeInMilliseconds());
				fclose(log);
			}
		}
		return;
	}

	CVector forward = player->GetForward();
	forward.z = 0.0f;
	if (forward.MagnitudeSqr() < 0.001f)
		forward = CVector(0.0f, 1.0f, 0.0f);
	forward.Normalise();
	CVector right(-forward.y, forward.x, 0.0f);
	CVector centre = player->GetPosition() + forward * s_fAutoTestDistance;

	for (int32 i = 0; i < s_nWaveSize; i++) {
		CVector pos = centre + right * ((i % 5) * 40.0f - 80.0f) + forward * ((i / 5) * 40.0f);
		pos.z = AutoTestGroundZ(pos);
		CNuclearBomb::Spawn(pos);
	}
	s_nWavesLeft--;
	FILE *log = fopen("reVC-nuclear.log", "a");
	if (log) {
		fprintf(log, "autotest queued=%d left=%d centre=(%.1f %.1f %.1f) game=%u\n",
		        s_nWaveSize, s_nWavesLeft, centre.x, centre.y, centre.z,
		        CTimer::GetTimeInMilliseconds());
		fclose(log);
	}
}

static void
NuclearAutoTest(void)
{
	if (!gbWaterAutoTest)
		return;
	static uint32 base;
	if (s_nWavesLeft < 0)
		NuclearAutoTestParse();
	if (s_nWavesLeft < 0)
		return;
	if (!s_bAutoTestStarted) {
		s_bAutoTestStarted = true;
		base = CTimer::GetTimeInMilliseconds();
		return;
	}
	if (base == 0)
		return;
	if (s_nWavesLeft == 0)
		return;
	// The save is loaded and the camera teleported within the first ~4 s.
	if (CTimer::GetTimeInMilliseconds() - base < 4000)
		return;
	if (s_nNextWave == 0)
		s_nNextWave = CTimer::GetTimeInMilliseconds();
	if (CTimer::GetTimeInMilliseconds() < s_nNextWave)
		return;

	int32 before = s_nWavesLeft;
	NuclearAutoTestFireWave();
	if (s_nWavesLeft != before) {
		int32 period = 20000;
		const char *env = getenv("REVC_NUCLEAR_PERIOD");
		if (env != nil) {
			int32 value = atoi(env);
			if (value >= 1000)
				period = value;
		}
		s_nNextWave = CTimer::GetTimeInMilliseconds() + period;
	}
}

// Probe for the "the player is blown away with the water animation" report. The
// knockback pose is chosen by CPed::SetFall, but the state machine runs afterwards
// and can take the pose away again (water, getting-up timer, forced state). Log the
// animation the ped is actually blending, plus the flags that would explain it, so
// the fix targets the real override instead of the call that asked for the pose.
static void
PlayerAnimDiag(void)
{
	static int32 enabled = -1;
	if (enabled < 0)
		enabled = getenv("REVC_NUKE_ANIM_DIAG") != nil ? 1 : 0;
	if (!enabled || sProtectedPlayer < 0)
		return;
	uint32 now = CTimer::GetTimeInMilliseconds();
	if (now - sProtectionStarted > 12000)
		return;
	static uint32 lastLog;
	if (lastLog != 0 && now - lastLog < 100)
		return;
	lastLog = now == 0 ? 1 : now;
	CPlayerPed *player = FindPlayerPed();
	if (player == nil || player->GetClump() == nil)
		return;
	CAnimBlendAssociation *main = RpAnimBlendClumpGetMainAssociation_N(player->GetClump(), 0);
	CAnimBlendAssociation *second = RpAnimBlendClumpGetMainAssociation_N(player->GetClump(), 1);
	// The pose actually on screen is usually a partial association (fall, high impact,
	// hit-by-gun all carry ASSOC_PARTIAL), so the full-body slot alone answers nothing.
	CAnimBlendAssociation *part = RpAnimBlendClumpGetMainPartialAssociation_N(player->GetClump(), 0);
	CAnimBlendAssociation *part2 = RpAnimBlendClumpGetMainPartialAssociation_N(player->GetClump(), 1);
	CVector pos = player->GetPosition();
	FILE *log = fopen("reVC-nuke-anim.log", "a");
	if (log == nil)
		return;
	fprintf(log, "t=%u anim=%d anim2=%d partial=%d(%.2f) partial2=%d(%.2f) state=%d inWater=%d knockedUp=%d standing=%d hp=%.1f pos=(%.1f %.1f %.1f) speed=(%.2f %.2f %.2f)\n",
		now - sProtectionStarted,
		main ? (int32)main->animId : -1,
		second ? (int32)second->animId : -1,
		part ? (int32)part->animId : -1, part ? part->blendAmount : 0.0f,
		part2 ? (int32)part2->animId : -1, part2 ? part2->blendAmount : 0.0f,
		(int32)player->m_nPedState, (int32)player->bIsInWater,
		(int32)player->bKnockedUpIntoAir, (int32)player->bIsStanding,
		player->m_fHealth, pos.x, pos.y, pos.z,
		player->m_vecMoveSpeed.x, player->m_vecMoveSpeed.y, player->m_vecMoveSpeed.z);
	fclose(log);
}

void
CNuclearBomb::Update()
{
	if (CTimer::GetIsPaused())
		return;
	CNuclearBombFX::Update();
	MaintainPlayerLaunch();
	NuclearAutoTest();
	if (!sPending.empty()) {
		std::vector<CVector> detonations;
		detonations.swap(sPending);
		for (size_t i = 0; i < detonations.size(); i++)
			Detonate(detonations[i]);
	}
	UpdateBlastWaves();
	PlayerAnimDiag();
}

void
CNuclearBomb::Render()
{
	CNuclearBombFX::Render();
}

void
CNuclearBomb::DrawHud()
{
	CNuclearBombFX::DrawFlash();
}

void
CNuclearBomb::DebugDetonate()
{
	CPlayerPed *player = FindPlayerPed();
	if (!player)
		return;
	CVector position = player->GetPosition() + player->GetForward() * 100.0f;
	bool found = false;
	float ground = CWorld::FindGroundZFor3DCoord(position.x, position.y, position.z + 100.0f, &found);
	if (found)
		position.z = ground + 0.5f;
	Spawn(position);
}

void
CNuclearBomb::DebugClear()
{
	sPending.clear();
	memset(sWaves, 0, sizeof(sWaves));
	CNuclearBombFX::Shutdown();
	CNuclearBombFX::Initialise();
}
