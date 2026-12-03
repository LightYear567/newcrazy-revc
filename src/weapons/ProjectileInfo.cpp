#include "common.h"

#include "Camera.h"
#include "General.h"
#include "Heli.h"
#include "ModelIndices.h"
#include "Particle.h"
#include "Ped.h"
#include "Plane.h"
#include "ProjectileInfo.h"
#include "Projectile.h"
#include "Explosion.h"
#include "Weapon.h"
#include "ThrowDiag.h"
#include "BlueBomb.h"
#include "BlackHole.h"
#include "NuclearBomb.h"
#include "GuidedRocket.h"
#include "Streaming.h"
#include "World.h"
#ifdef SQUEEZE_PERFORMANCE
uint32 projectileInUse;
#endif
#include <Pools.h>

// The gunship's canisters and grenades saturate a much wider area than a hand throw.
static const float HUNTER_DROP_EFFECT_RADIUS = 20.0f;

// Every projectile that flies like a rocket: straight out of the barrel, no
// gravity, smoke trail, line-of-sight fuse. The guided one differs only in how
// it gets steered, which lives in GuidedRocket.cpp.
static bool
IsRocketProjectile(eWeaponType weapon)
{
	return weapon == WEAPONTYPE_ROCKET || weapon == WEAPONTYPE_MISSILE || weapon == WEAPONTYPE_GUIDEDROCKET;
}

CProjectileInfo gaProjectileInfo[NUM_PROJECTILES];
CProjectile *CProjectileInfo::ms_apProjectile[NUM_PROJECTILES];
void
CProjectileInfo::Initialise()
{
	debug("Initialising CProjectileInfo...\n");

	for (int i = 0; i < ARRAY_SIZE(ms_apProjectile); i++) {
		ms_apProjectile[i] = nil;
		gaProjectileInfo[i].m_eWeaponType = WEAPONTYPE_GRENADE;
		gaProjectileInfo[i].m_pSource = nil;
		gaProjectileInfo[i].m_nExplosionTime = 0;
		gaProjectileInfo[i].m_bInUse = false;
		gaProjectileInfo[i].m_bHunterRocket = false;
		gaProjectileInfo[i].m_bTankShell = false;
		gaProjectileInfo[i].m_bRocketArmed = false;
		gaProjectileInfo[i].m_nRocketLaunchTime = 0;
	}

	debug("CProjectileInfo ready\n");

#ifdef SQUEEZE_PERFORMANCE
	projectileInUse = 0;
#endif
}

void
CProjectileInfo::Shutdown()
{
	debug("Shutting down CProjectileInfo...\n");
	debug("CProjectileInfo shut down\n");
}

CProjectileInfo*
CProjectileInfo::GetProjectileInfo(int32 id)
{
	return &gaProjectileInfo[id];
}

bool
CProjectileInfo::AddProjectile(CEntity *entity, eWeaponType weapon, CVector pos, float speed)
{
	int8 SpecialCollisionResponseCase = COLLRESPONSE_NONE;
	bool gravity = true;
	CMatrix matrix;
	float elasticity = 0.05f;
	CPed *ped = (CPed *)entity;
	int time=2000;
	CVector velocity;
	bool hunterRocket = weapon == WEAPONTYPE_ROCKET && entity->IsVehicle() && entity->GetModelIndex() == MI_HUNTER;
	bool tankShell = weapon == WEAPONTYPE_ROCKET && entity->IsVehicle() && entity->GetModelIndex() == MI_RHINO;
	// A bomb released from a vehicle falls with it and detonates on contact instead of
	// hanging on its short fuse in mid-air.
	bool vehicleDrop = entity->IsVehicle() &&
		(weapon == WEAPONTYPE_GRENADE || weapon == WEAPONTYPE_MOLOTOV || weapon == WEAPONTYPE_TEARGAS);

	// A projectile born from a model that is not resident has no colmodel and takes the
	// world down as soon as it is placed, so stream the model first and swallow the throw.
	int32 projectileModel = -1;
	switch(weapon) {
	case WEAPONTYPE_ROCKET:
	case WEAPONTYPE_GUIDEDROCKET:
	case WEAPONTYPE_MISSILE: projectileModel = MI_MISSILE; break;
	case WEAPONTYPE_TEARGAS: projectileModel = MI_TEARGAS; break;
	case WEAPONTYPE_MOLOTOV: projectileModel = MI_MOLOTOV; break;
	case WEAPONTYPE_GRENADE:
	case WEAPONTYPE_DETONATOR_GRENADE:
	case WEAPONTYPE_BLUEBOMB:
	case WEAPONTYPE_BLACKHOLE:
	case WEAPONTYPE_NUCLEAR: projectileModel = MI_GRENADE; break;
	default: break;
	}
	if(projectileModel >= 0 && !CStreaming::HasModelLoaded(projectileModel)){
		CStreaming::RequestModel(projectileModel, STREAMFLAGS_DONT_REMOVE);
		ThrowDiagProjectile("no-model", -1, pos, CVector(0.0f, 0.0f, 0.0f));
		return false;
	}

	switch(weapon) {
	case WEAPONTYPE_GUIDEDROCKET: {
		// Same launch frame as the rocket launcher, but at a controlled speed:
		// the stock 7%-per-frame ramp would have the missile moving faster than
		// the player can steer it within a second of leaving the tube.
		time = CTimer::GetTimeInMilliseconds() + 120000;
		if(ped->IsPlayer()){
			matrix.GetForward() = TheCamera.Cams[TheCamera.ActiveCam].Front;
			matrix.GetUp() = TheCamera.Cams[TheCamera.ActiveCam].Up;
			matrix.GetRight() = CrossProduct(TheCamera.Cams[TheCamera.ActiveCam].Up, TheCamera.Cams[TheCamera.ActiveCam].Front);
			matrix.GetPosition() = pos;
		} else {
			matrix = ped->GetMatrix();
			matrix.GetPosition() = pos;
		}
		velocity = matrix.GetForward() * CGuidedRocket::LaunchSpeed();
		gravity = false;
		break;
	}
	case WEAPONTYPE_ROCKET: {
		if(tankShell){
			// The Rhino throws a heavy shell straight down the barrel at 200 m/s;
			// it neither falls nor speeds up on the way.
			matrix = ((CVehicle *)entity)->GetMatrix();
			matrix.GetPosition() = pos;
			velocity = entity->GetForward() * speed;
			gravity = false;
			time = CTimer::GetTimeInMilliseconds() + 3000;
			break;
		}
		float vy = 0.35f;
		// A rocket may leave the airport and cross the whole map before it fuses.
		time = CTimer::GetTimeInMilliseconds() + 120000;
		if(entity->GetModelIndex() == MI_SPARROW || entity->GetModelIndex() == MI_HUNTER || entity->GetModelIndex() == MI_SENTINEL ||
		   entity->GetModelIndex() == MI_CHOPPER) {
			matrix = ped->GetMatrix();
			matrix.GetPosition() = pos;
			CVector vecSpeed = ((CPhysical *)entity)->m_vecMoveSpeed;
			vy += Max(0.0f, DotProduct(vecSpeed, entity->GetForward())) + Max(0.0f, DotProduct(vecSpeed, entity->GetUp()));
		} else {
			if(ped->IsPlayer()) {
				matrix.GetForward() = TheCamera.Cams[TheCamera.ActiveCam].Front;
				matrix.GetUp() = TheCamera.Cams[TheCamera.ActiveCam].Up;
				matrix.GetRight() = CrossProduct(TheCamera.Cams[TheCamera.ActiveCam].Up, TheCamera.Cams[TheCamera.ActiveCam].Front);
				matrix.GetPosition() = pos;
			} else if(ped->m_pSeekTarget != nil) {
				float ry = CGeneral::GetRadianAngleBetweenPoints(1.0f, ped->m_pSeekTarget->GetPosition().z, 1.0f, pos.z);
				float rz = Atan2(-ped->GetForward().x, ped->GetForward().y);
				vy = 0.35f * speed + 0.15f;
				matrix.SetTranslate(0.0f, 1.0f, 1.0f);
				matrix.Rotate(0.0f, ry, rz);
				matrix.GetPosition() += pos;
			} else {
				matrix = ped->GetMatrix();
			}
		}
		velocity = Multiply3x3(matrix, CVector(0.0f, vy, 0.0f));
		if(hunterRocket)
			velocity = ((CPhysical*)entity)->GetSpeed(pos - entity->GetPosition()) + entity->GetForward() * 2.4f;
		gravity = false;
		break;
	}
	case WEAPONTYPE_MISSILE: // homing missile: a lofted, curved flight path
	{
		time = CTimer::GetTimeInMilliseconds() + 120000; // long fuse
		float vy = 0.5f * speed + 0.2f;                 // initial forward speed

		if(ped->IsPlayer()) {
			matrix.GetForward() = TheCamera.Cams[TheCamera.ActiveCam].Front;
			matrix.GetUp() = TheCamera.Cams[TheCamera.ActiveCam].Up;
			matrix.GetRight() = CrossProduct(TheCamera.Cams[TheCamera.ActiveCam].Up, TheCamera.Cams[TheCamera.ActiveCam].Front);
			matrix.GetPosition() = pos;
		} else if(ped->m_pSeekTarget != nil) {
			// Aim the launch frame straight at the seek target.
			CVector targetDir = ped->m_pSeekTarget->GetPosition() - pos;
			targetDir.Normalise();
			matrix.GetForward() = targetDir;
			matrix.GetRight() = CrossProduct(CVector(0.0f, 0.0f, 1.0f), targetDir);
			matrix.GetUp() = CrossProduct(targetDir, matrix.GetRight());
			matrix.GetPosition() = pos;
			vy *= 10.5f; // faster when fired at a locked target
		} else {
			matrix = ped->GetMatrix();
		}

		// Fix 1: gravity must apply, otherwise the arc never drops.
		gravity = true; // was false; true makes the missile follow a parabola

		// Fix 2: add the initial speed on the up axis to shape the arc.
		float upwardForce = 5.0f;                                       // larger value = higher arc
		velocity = Multiply3x3(matrix, CVector(0.0f, vy, upwardForce)); // fire up the local Z axis

		// Fix 3: a lower bounce coefficient makes the impact read as a hit, not a bounce.
		elasticity = 0.3f; // was 0.75f

		SpecialCollisionResponseCase = COLLRESPONSE_UNKNOWN5;
		break;
	}
	case WEAPONTYPE_MOLOTOV: {
		time = CTimer::GetTimeInMilliseconds() + 2000;
		float scale = 0.22f * speed + 0.15f;
		if(scale < 0.2f) scale = 0.2f;
		float angle = Atan2(-ped->GetForward().x, ped->GetForward().y);
		matrix.SetTranslate(0.0f, 0.0f, 0.0f);
		matrix.RotateZ(angle);
		matrix.GetPosition() += pos;
		velocity.x = -1.0f * scale * Sin(angle);
		velocity.y = scale * Cos(angle);
		velocity.z = (0.2f * speed + 0.4f) * scale;
		break;
	}
	case WEAPONTYPE_TEARGAS: {
		time = CTimer::GetTimeInMilliseconds() + 20000;
		float scale = 0.0f;
		if(speed != 0.0f) scale = 0.22f * speed + 0.15f;
		float angle = Atan2(-ped->GetForward().x, ped->GetForward().y);
		matrix.SetTranslate(0.0f, 0.0f, 0.0f);
		matrix.RotateZ(angle);
		matrix.GetPosition() += pos;
		SpecialCollisionResponseCase = COLLRESPONSE_UNKNOWN5;
		velocity.x = -1.0f * scale * Sin(angle);
		velocity.y = scale * Cos(angle);
		velocity.z = (0.4f * speed + 0.4f) * scale;
		elasticity = 0.05f;
		break;
	}
	case WEAPONTYPE_GRENADE: {
		time = CTimer::GetTimeInMilliseconds() + 2000;
		float scale = 0.0f;
		if(speed != 0.0f) scale = 0.22f * speed + 0.15f;
		float angle =Atan2(-ped->GetForward().x, ped->GetForward().y);
		matrix.SetTranslate(0.0f, 0.0f, 0.0f);
		matrix.RotateZ(angle);
		matrix.GetPosition() += pos;
		SpecialCollisionResponseCase = COLLRESPONSE_UNKNOWN5;
		velocity.x = -1.0f * scale * Sin(angle);
		velocity.y = scale * Cos(angle);
		velocity.z = (0.4f * speed + 0.4f) * scale;
		elasticity = 0.5f;

		break;	
	}
	case WEAPONTYPE_BLUEBOMB: {
		time = CTimer::GetTimeInMilliseconds() + 2000;
		float scale = 0.0f;
		if(speed != 0.0f) scale = 0.22f * speed + 0.15f;
		float angle = Atan2(-ped->GetForward().x, ped->GetForward().y);
		matrix.SetTranslate(0.0f, 0.0f, 0.0f);
		matrix.RotateZ(angle);
		matrix.GetPosition() += pos;
		SpecialCollisionResponseCase = COLLRESPONSE_UNKNOWN5;
		velocity.x = -1.0f * scale * Sin(angle);
		velocity.y = scale * Cos(angle);
		velocity.z = (0.4f * speed + 0.4f) * scale;
		elasticity = 0.5f;
		break;
	}
	case WEAPONTYPE_BLACKHOLE:
	case WEAPONTYPE_NUCLEAR: {
		// Same throw as the grenade; the difference is what happens at the fuse.
		time = CTimer::GetTimeInMilliseconds() + 2000;
		float scale = 0.0f;
		if(speed != 0.0f) scale = 0.22f * speed + 0.15f;
		float angle = Atan2(-ped->GetForward().x, ped->GetForward().y);
		matrix.SetTranslate(0.0f, 0.0f, 0.0f);
		matrix.RotateZ(angle);
		matrix.GetPosition() += pos;
		SpecialCollisionResponseCase = COLLRESPONSE_UNKNOWN5;
		velocity.x = -1.0f * scale * Sin(angle);
		velocity.y = scale * Cos(angle);
		velocity.z = (0.4f * speed + 0.4f) * scale;
		elasticity = 0.5f;
		break;
	}
	case WEAPONTYPE_DETONATOR_GRENADE: {
		time = CTimer::GetTimeInMilliseconds() + 200000;
		float scale = 0.0f;
		if(speed != 0.0f) scale = 0.22f * speed + 0.15f;
		float angle = Atan2(-ped->GetForward().x, ped->GetForward().y);
		matrix.SetTranslate(0.0f, 0.0f, 0.0f);
		matrix.RotateZ(angle);
		matrix.GetPosition() += pos;
		SpecialCollisionResponseCase = COLLRESPONSE_UNKNOWN5;
		velocity.x = -1.0f * scale * Sin(angle);
		velocity.y = scale * Cos(angle);
		velocity.z = (0.4f * speed + 0.4f) * scale;
		elasticity = 0.5f;

		break;
	}
	default: Error("Undefined projectile type, AddProjectile, ProjectileInfo.cpp"); break;
	}

	if(vehicleDrop){
		velocity += ((CPhysical*)entity)->m_vecMoveSpeed;
		velocity.z -= 0.15f;
		// Safety fuse; contact with the ground is what actually sets the drop off.
		time = CTimer::GetTimeInMilliseconds() + (weapon == WEAPONTYPE_TEARGAS ? 20000 : 10000);
	}

	int i = 0;
#ifdef FIX_BUGS
	while(i < ARRAY_SIZE(gaProjectileInfo) && gaProjectileInfo[i].m_bInUse) i++;
#else
	while(gaProjectileInfo[i].m_bInUse && i < ARRAY_SIZE(gaProjectileInfo)) i++;
#endif
	if(i == ARRAY_SIZE(gaProjectileInfo) && hunterRocket){
		// A long-lived salvo must never lock out the launcher: take the slot of the
		// oldest Hunter rocket still in flight.
		int32 oldest = -1;
		for(int j = 0; j < ARRAY_SIZE(gaProjectileInfo); j++)
			if(gaProjectileInfo[j].m_bInUse && gaProjectileInfo[j].m_bHunterRocket &&
			   (oldest < 0 || (int32)(gaProjectileInfo[j].m_nRocketLaunchTime - gaProjectileInfo[oldest].m_nRocketLaunchTime) < 0))
				oldest = j;
		if(oldest >= 0){
			RemoveHunterRocket(oldest, false);
			i = oldest;
		}
	}
	if(i == ARRAY_SIZE(gaProjectileInfo)){
		ThrowDiagProjectile("pool-full", -1, pos, CVector(0.0f, 0.0f, 0.0f));
		return false;
	}
	switch(weapon) {
	case WEAPONTYPE_ROCKET: ms_apProjectile[i] = new CProjectile(MI_MISSILE); break;
	case WEAPONTYPE_GUIDEDROCKET:                                   // steered rocket, same hull
		ms_apProjectile[i] = new CProjectile(MI_MISSILE);
		break;
	case WEAPONTYPE_MISSILE:                                        // homing missile model
		ms_apProjectile[i] = new CProjectile(MI_MISSILE); // same model, different guidance
		break;
	case WEAPONTYPE_TEARGAS: ms_apProjectile[i] = new CProjectile(MI_TEARGAS); break;
	case WEAPONTYPE_MOLOTOV: ms_apProjectile[i] = new CProjectile(MI_MOLOTOV); break;
	case WEAPONTYPE_GRENADE:
	case WEAPONTYPE_DETONATOR_GRENADE:
	case WEAPONTYPE_BLUEBOMB:
	case WEAPONTYPE_BLACKHOLE:
	case WEAPONTYPE_NUCLEAR: ms_apProjectile[i] = new CProjectile(MI_GRENADE); break;
	default: break;
	}

	if(ms_apProjectile[i] == nil){
		ThrowDiagPool("ctor-nil");
		static bool dumped = false;
		if(!dumped){
			dumped = true;
			ThrowDiagPoolDump("ctor-nil");
		}
		return false;
	}

	gaProjectileInfo[i].m_eWeaponType = weapon;
	// Vehicle drops keep no source pointer: it would dangle if the aircraft died mid-flight.
	gaProjectileInfo[i].m_pSource = vehicleDrop ? nil : entity;
	gaProjectileInfo[i].m_bHunterRocket = hunterRocket;
	gaProjectileInfo[i].m_bVehicleDrop = vehicleDrop;
	gaProjectileInfo[i].m_bTankShell = tankShell;
	gaProjectileInfo[i].m_nLastFxTime = 0;
	gaProjectileInfo[i].m_bRocketArmed = false;
	gaProjectileInfo[i].m_nRocketLaunchTime = CTimer::GetTimeInMilliseconds();
	if(hunterRocket || tankShell)
		entity->RegisterReference(&gaProjectileInfo[i].m_pSource);
	ms_apProjectile[i]->GetMatrix() = matrix;
	ms_apProjectile[i]->SetMoveSpeed(velocity);
	ms_apProjectile[i]->bAffectedByGravity = gravity;

	gaProjectileInfo[i].m_nExplosionTime = time;
	gaProjectileInfo[i].m_nExplosionTimer = time-18000; // legacy countdown start time
	ms_apProjectile[i]->m_fElasticity = elasticity;
	ms_apProjectile[i]->m_nSpecialCollisionResponseCases = SpecialCollisionResponseCase;
	if(hunterRocket){
		// Swept rocket movement is integrated once by UpdateHunterRocket, not CPhysical.
		ms_apProjectile[i]->m_fAirResistance = 1.0f;
		ms_apProjectile[i]->m_fBuoyancy = 0.0f;
		ms_apProjectile[i]->bUsesCollision = false;
		ms_apProjectile[i]->SetIsStatic(true);
	}

#ifdef SQUEEZE_PERFORMANCE
	projectileInUse++;
#endif

	gaProjectileInfo[i].m_bInUse = true;
	CWorld::Add(ms_apProjectile[i]);

	// The player's guided rocket is the one the chase camera follows and the
	// player steers; a rocket fired by anyone else just flies straight.
	if(weapon == WEAPONTYPE_GUIDEDROCKET && entity->IsPed() && ped->IsPlayer())
		CGuidedRocket::TrackLaunch(i);

	gaProjectileInfo[i].m_vecPos = ms_apProjectile[i]->GetPosition();
	ThrowDiagProjectile("ok", i, gaProjectileInfo[i].m_vecPos, velocity);

	if(entity && entity->IsPed() && !ped->m_pCollidingEntity) { ped->m_pCollidingEntity = ms_apProjectile[i]; }

	// Homing missile: remember the shooter's target and the turn limits.
	if(weapon == WEAPONTYPE_MISSILE && ped->m_pSeekTarget != nil) {
		gaProjectileInfo[i].m_pTarget = ped->m_pSeekTarget;
		gaProjectileInfo[i].m_fHomingAngle = 0.1f;  // max turn per tick, radians
		gaProjectileInfo[i].m_fHomingSpeed = 0.05f; // extra speed per tick
	}

	return true;
}

void
CProjectileInfo::UpdateHomingMissiles()
{
	for(int i = 0; i < ARRAY_SIZE(gaProjectileInfo); i++) {
		if(gaProjectileInfo[i].m_bInUse && gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_MISSILE && gaProjectileInfo[i].m_pTarget != nil) {
			CProjectile *proj = ms_apProjectile[i];
			CEntity *target = gaProjectileInfo[i].m_pTarget;

			if(target) {
				// Direction from the missile to its target.
				CVector targetDir = target->GetPosition() - proj->GetPosition();
				targetDir.Normalise();

				// Direction the missile is currently flying in.
				CVector currentDir = proj->GetForward();
				currentDir.Normalise();

				// Angle between the two: turn only when it exceeds the limit.
				float angle = Acos(DotProduct(currentDir, targetDir));
				float maxAngle = gaProjectileInfo[i].m_fHomingAngle;

				if(angle > maxAngle) {
					// Rotation axis = current x target.
					CVector rotationAxis = CrossProduct(currentDir, targetDir);
					rotationAxis.Normalise();

					// Rotation matrix around that axis.
					CMatrix rotMat;
					rotMat.SetRotate(rotationAxis.x, rotationAxis.y, rotationAxis.z);

					// Rotate the heading.
					CVector newDir = Multiply3x3(rotMat, currentDir);
					newDir.Normalise();

					// Rebuild the frame from the new forward vector.
					proj->GetMatrix().GetForward() = newDir;
					proj->GetMatrix().GetRight() = CrossProduct(CVector(0.0f, 0.0f, 1.0f), newDir);
					proj->GetMatrix().GetUp() = CrossProduct(newDir, proj->GetMatrix().GetRight());

					// Keep the speed, change only the direction.
					CVector currentSpeed = proj->m_vecMoveSpeed;
					float speed = currentSpeed.Magnitude();
					proj->m_vecMoveSpeed = newDir * speed;
				}

				// Homing also accelerates slightly along the line of sight.
				float speedIncrease = gaProjectileInfo[i].m_fHomingSpeed * CTimer::GetTimeStep();
				proj->m_vecMoveSpeed += targetDir * speedIncrease;
			}
		}
	}
}

void
CProjectileInfo::RemoveHunterRocket(int32 id, bool explode)
{
	CProjectileInfo &info = gaProjectileInfo[id];
	CProjectile *projectile = ms_apProjectile[id];
	CEntity *source = info.m_pSource;
	CVector explosionPos = info.m_vecPos;
	if(source)
		source->CleanUpOldReference(&info.m_pSource);
	info.m_pSource = nil;
	info.m_bInUse = false;
	info.m_bHunterRocket = false;
	info.m_bRocketArmed = false;
	ms_apProjectile[id] = nil;
#ifdef SQUEEZE_PERFORMANCE
	projectileInUse--;
#endif
	CWorld::Remove(projectile);
	if(explode){
		CEntity *creator = source && source->IsVehicle() ? ((CVehicle*)source)->pDriver : source;
		CExplosion::AddExplosion(nil, creator, EXPLOSION_ROCKET, explosionPos, 0);
	}
	delete projectile;
}

void
CProjectileInfo::UpdateHunterRocket(int32 id)
{
	float timeStep = CTimer::GetTimeStep();
	if(timeStep <= 0.0f)
		return;
	CProjectileInfo &info = gaProjectileInfo[id];
	CProjectile *projectile = ms_apProjectile[id];
	CVector nextPos = projectile->GetPosition() + projectile->m_vecMoveSpeed * timeStep;

	CColPoint point;
	CEntity *hitEntity = nil;
	CEntity *previousIgnore = CWorld::pIgnoreEntity;
	CWorld::pIgnoreEntity = info.m_bRocketArmed ? projectile : info.m_pSource;
	bool hit = CWorld::ProcessLineOfSight(projectile->GetPosition(), nextPos, point, hitEntity,
		true, true, true, true, false, false);
	CWorld::pIgnoreEntity = previousIgnore;
	if(hit)
		nextPos = point.point;

	uint32 now = CTimer::GetTimeInMilliseconds();
	if(!info.m_bRocketArmed && now - info.m_nRocketLaunchTime >= 150U){
		float safeDistance = info.m_pSource ? Max(20.0f, info.m_pSource->GetBoundRadius() + 12.0f) : 20.0f;
		if(info.m_pSource == nil || (nextPos - info.m_pSource->GetPosition()).MagnitudeSqr() >= SQR(safeDistance))
			info.m_bRocketArmed = true;
	}
	if(info.m_bRocketArmed && !hit)
		hit = CHeli::TestRocketCollision(&nextPos) || CPlane::TestRocketCollision(&nextPos);
	if(hit || (int32)(now - info.m_nExplosionTime) >= 0){
		info.m_vecPos = nextPos;
		RemoveHunterRocket(id, info.m_bRocketArmed);
		return;
	}

	CWorld::Remove(projectile);
	projectile->SetPosition(nextPos);
	projectile->GetMatrix().UpdateRW();
	projectile->UpdateRwFrame();
	CWorld::Add(projectile);
	CParticle::AddParticlesAlongLine(PARTICLE_ROCKET_SMOKE, info.m_vecPos, nextPos,
		CVector(0.0f, 0.0f, 0.0f), 0.7f, 0, 0, 0, 6000);
	info.m_vecPos = nextPos;
}

void
CProjectileInfo::RemoveProjectile(CProjectileInfo *info, CProjectile *projectile)
{
	if(info->m_bHunterRocket){
		RemoveHunterRocket((int32)(info - gaProjectileInfo), info->m_bRocketArmed);
		return;
	}
	//if(!info || !projectile) return;
	// TODO(Miami): New parameter: 1
	switch (info->m_eWeaponType) {
		case WEAPONTYPE_BLUEBOMB:
			// The blue bomb does not explode; its fuse opens the damage sphere.
			CBlueBomb::Start(projectile->GetPosition());
			break;
		case WEAPONTYPE_BLACKHOLE:
			// Neither does the black hole grenade: the fuse opens the hole.
			CBlackHole::Spawn(projectile->GetPosition());
			break;
		case WEAPONTYPE_NUCLEAR:
			CNuclearBomb::Spawn(projectile->GetPosition());
			break;
		case WEAPONTYPE_GRENADE:
			CExplosion::AddExplosion(nil, info->m_pSource, EXPLOSION_GRENADE, projectile->GetPosition(), 0, true,
			                         info->m_bVehicleDrop ? HUNTER_DROP_EFFECT_RADIUS : 0.0f);
			break;
		case WEAPONTYPE_MOLOTOV:
			CExplosion::AddExplosion(nil, info->m_pSource, EXPLOSION_MOLOTOV, projectile->GetPosition(), 0, true,
			                         info->m_bVehicleDrop ? HUNTER_DROP_EFFECT_RADIUS : 0.0f);
			break;
		case WEAPONTYPE_ROCKET:
		case WEAPONTYPE_GUIDEDROCKET:
		case WEAPONTYPE_MISSILE: {
			CEntity *creator = info->m_pSource;
			if(creator && creator->IsVehicle())
				creator = ((CVehicle*)creator)->pDriver;
			CExplosion::AddExplosion(nil, creator, info->m_bTankShell ? EXPLOSION_TANK_GRENADE : EXPLOSION_ROCKET, projectile->GetPosition(), 0);
			break;
		}
	}
#ifdef SQUEEZE_PERFORMANCE
	projectileInUse--;
#endif

	info->m_bInUse = false;
	info->m_bVehicleDrop = false;
	ms_apProjectile[(int32)(info - gaProjectileInfo)] = nil;
	CWorld::Remove(projectile);
	delete projectile;
}

void
CProjectileInfo::RemoveNotAdd(CEntity *entity, eWeaponType weaponType, CVector pos)
{
	// TODO(Miami): New parameter: 1
	switch (weaponType) {
		case WEAPONTYPE_BLUEBOMB:
			CBlueBomb::Start(pos);
			break;
		case WEAPONTYPE_BLACKHOLE:
			CBlackHole::Spawn(pos);
			break;
		case WEAPONTYPE_NUCLEAR:
			CNuclearBomb::Spawn(pos);
			break;
		case WEAPONTYPE_GRENADE:
			CExplosion::AddExplosion(nil, entity, EXPLOSION_GRENADE, pos, 0);
			break;
		case WEAPONTYPE_MOLOTOV:
			CExplosion::AddExplosion(nil, entity, EXPLOSION_MOLOTOV, pos, 0);
			break;
		case WEAPONTYPE_ROCKET:
			CExplosion::AddExplosion(nil, entity, EXPLOSION_ROCKET, pos, 0);
			break;
	    case WEAPONTYPE_MISSILE: 
			CExplosion::AddExplosion(nil, entity, EXPLOSION_ROCKET, pos, 0);
			break;
		case WEAPONTYPE_GUIDEDROCKET:
			// Fired into a wall with the fuse already armed: same warhead.
			CExplosion::AddExplosion(nil, entity, EXPLOSION_ROCKET, pos, 0);
			break;
	}
}

void
CProjectileInfo::Update()
{
	UpdateHomingMissiles();

#ifdef SQUEEZE_PERFORMANCE
	if (projectileInUse == 0)
		return;
#endif

	int tearGasOffset = -0.0f; // unused
	
	for (int i = 0; i < ARRAY_SIZE(gaProjectileInfo); i++) {
		if (!gaProjectileInfo[i].m_bInUse) continue;
		if(gaProjectileInfo[i].m_bHunterRocket){
			UpdateHunterRocket(i);
			continue;
		}

		CPed *ped = (CPed*)gaProjectileInfo[i].m_pSource;
		if (ped != nil && ped->IsPed() && !ped->IsPointerValid())
			gaProjectileInfo[i].m_pSource = nil;

		if (ms_apProjectile[i] == nil) {
#ifdef SQUEEZE_PERFORMANCE
			projectileInUse--;
#endif

			gaProjectileInfo[i].m_bInUse = false;
			continue;
		}
		if ( (gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_DETONATOR_GRENADE 
			|| gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_TEARGAS) 
			&& ms_apProjectile[i]->m_fElasticity > 0.1f ) {
			if ( Abs(ms_apProjectile[i]->m_vecMoveSpeed.x) < 0.05f 
				&& Abs(ms_apProjectile[i]->m_vecMoveSpeed.y) < 0.05f 
				&& Abs(ms_apProjectile[i]->m_vecMoveSpeed.z) < 0.05f ) {
				ms_apProjectile[i]->m_fElasticity = 0.03f;
			}
		}
		const CVector &projectilePos = ms_apProjectile[i]->GetPosition();
		CVector nextPos = CTimer::GetTimeStep() * ms_apProjectile[i]->m_vecMoveSpeed + projectilePos;

		uint32 now = CTimer::GetTimeInMilliseconds();

		// A dropped grenade or molotov falls until it hits something; the fuse only
		// catches the ones that never land. The arming delay keeps a canister that
		// clipped its own aircraft at release from going off under the rotor.
		// A dropped bomb that has come to rest on the ground counts as landed even if the
		// collision flag of that one frame has already been cleared.
		bool dropSettled = ms_apProjectile[i]->m_vecMoveSpeed.MagnitudeSqr() < 0.0004f;
		if(gaProjectileInfo[i].m_bVehicleDrop &&
		   now - gaProjectileInfo[i].m_nRocketLaunchTime > 1200 &&
		   (gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_GRENADE ||
		    gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_MOLOTOV) &&
		   (ms_apProjectile[i]->bHasCollided || dropSettled)){
			RemoveProjectile(&gaProjectileInfo[i], ms_apProjectile[i]);
			continue;
		}

		// Tear gas keeps gassing for its whole life instead of only in the last half
		// second of the vanilla fuse.
		if(gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_TEARGAS &&
		   now - gaProjectileInfo[i].m_nRocketLaunchTime > 500){
			float gasRadius = gaProjectileInfo[i].m_bVehicleDrop ? HUNTER_DROP_EFFECT_RADIUS : 6.0f;
			if(now - gaProjectileInfo[i].m_nLastFxTime > 200){
				gaProjectileInfo[i].m_nLastFxTime = now;
				CParticle::AddParticle(PARTICLE_TEARGAS, projectilePos, CVector(0.2f, tearGasOffset, 0.0f), 0, 0.0f, 0, 0, 0, 0);
				CParticle::AddParticle(PARTICLE_TEARGAS, projectilePos, CVector(-0.2f, tearGasOffset, 0.0f), 0, 0.0f, 0, 0, 0, 0);
				CParticle::AddParticle(PARTICLE_TEARGAS, projectilePos, CVector(tearGasOffset, tearGasOffset, 0.0f), 0, 0.0f, 0, 0, 0, 0);
				// A drum dropped from the gunship gases the whole circle instead of one spot.
				if(gaProjectileInfo[i].m_bVehicleDrop){
					for(int32 p = 0; p < 4; p++){
						CVector puff = projectilePos;
						do {
							puff.x = projectilePos.x + CGeneral::GetRandomNumberInRange(-gasRadius, gasRadius);
							puff.y = projectilePos.y + CGeneral::GetRandomNumberInRange(-gasRadius, gasRadius);
						} while(SQR(puff.x - projectilePos.x) + SQR(puff.y - projectilePos.y) > SQR(gasRadius));
						puff.z += 0.15f;
						CParticle::AddParticle(PARTICLE_TEARGAS, puff, CVector(0.0f, 0.0f, 0.0f), 0, 0.0f, 0, 0, 0, 0);
					}
				}
			}
			if(now & 0x200)
				CWorld::SetPedsChoking(projectilePos.x, projectilePos.y, projectilePos.z, gasRadius, gaProjectileInfo[i].m_pSource);
		}

		if(!gaProjectileInfo[i].m_bTankShell &&
		   IsRocketProjectile(gaProjectileInfo[i].m_eWeaponType)) {
			CParticle::AddParticlesAlongLine(PARTICLE_ROCKET_SMOKE, gaProjectileInfo[i].m_vecPos, projectilePos, CVector(0.0f, 0.0f,
			 0.0f), 0.7f, 0, 0, 0, 6000);
		}

		if (CTimer::GetTimeInMilliseconds() <= gaProjectileInfo[i].m_nExplosionTime || gaProjectileInfo[i].m_nExplosionTime == 0) {
			if(IsRocketProjectile(gaProjectileInfo[i].m_eWeaponType)) {
				CVector pos = ms_apProjectile[i]->GetPosition();
				CWorld::pIgnoreEntity = ms_apProjectile[i];
				if (ms_apProjectile[i]->bHasCollided
					|| !CWorld::GetIsLineOfSightClear(gaProjectileInfo[i].m_vecPos, pos, true, true, true, true, false, false)
					|| CHeli::TestRocketCollision(&pos) || CPlane::TestRocketCollision(&pos)) {
					RemoveProjectile(&gaProjectileInfo[i], ms_apProjectile[i]);
				}
				CWorld::pIgnoreEntity = nil;
				if(ms_apProjectile[i] == nil)
					continue;
				// The guided rocket runs its own cruise motor in GuidedRocket.cpp;
				// the stock ramp would put it out of steering range in a second.
				if(!gaProjectileInfo[i].m_bTankShell && gaProjectileInfo[i].m_eWeaponType != WEAPONTYPE_GUIDEDROCKET)
					ms_apProjectile[i]->m_vecMoveSpeed *= 1.07f;

			} else if (gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_MOLOTOV) {
				CVector pos = ms_apProjectile[i]->GetPosition();
				CWorld::pIgnoreEntity = ms_apProjectile[i];

				if (!gaProjectileInfo[i].m_bVehicleDrop &&
					(gaProjectileInfo[i].m_pSource == nil
					 || ((gaProjectileInfo[i].m_vecPos - gaProjectileInfo[i].m_pSource->GetPosition()).MagnitudeSqr() >= 2.0f)))
				{
					if (ms_apProjectile[i]->bHasCollided
						|| !CWorld::GetIsLineOfSightClear(gaProjectileInfo[i].m_vecPos, pos, true, true, true, true, false, false)) {
						RemoveProjectile(&gaProjectileInfo[i], ms_apProjectile[i]);
					}
				}
				CWorld::pIgnoreEntity = nil;
			}
		} else {
			if (gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_DETONATOR_GRENADE) {
				CEntity *ent = gaProjectileInfo[i].m_pSource;
				if (ent && ent->IsPed() && ((CPed*)ped)->IsPlayer()) {
					CPed *ped = (CPed*)ent;
					if (ped->GetWeapon(ped->GetWeaponSlot(WEAPONTYPE_DETONATOR)).m_eWeaponType != WEAPONTYPE_DETONATOR
						|| ped->GetWeapon(ped->GetWeaponSlot(WEAPONTYPE_DETONATOR)).m_nAmmoTotal == 0) {
						gaProjectileInfo[i].m_nExplosionTime = 0;
						//RemoveProjectile(&gaProjectileInfo[i], ms_apProjectile[i]); 
					}
				}
			} else {
					RemoveProjectile(&gaProjectileInfo[i], ms_apProjectile[i]); 
			}
			
		}
		if(ms_apProjectile[i] != nil)
			gaProjectileInfo[i].m_vecPos = ms_apProjectile[i]->GetPosition();
	}
	
}



bool
CProjectileInfo::IsProjectileInRange(float x1, float x2, float y1, float y2, float z1, float z2, bool remove)
{
	bool result = false;
	for (int i = 0; i < ARRAY_SIZE(ms_apProjectile); i++) {
		if (gaProjectileInfo[i].m_bInUse) {
		if(gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_MISSILE||gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_ROCKET ||
		   gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_GUIDEDROCKET ||
		   gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_MOLOTOV || gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_GRENADE ||
		   gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_BLACKHOLE || gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_NUCLEAR) {
				const CVector &pos = ms_apProjectile[i]->GetPosition();
				if (pos.x >= x1 && pos.x <= x2 && pos.y >= y1 && pos.y <= y2 && pos.z >= z1 && pos.z <= z2) {
					result = true;
					if (remove) {
						if(gaProjectileInfo[i].m_bHunterRocket){
							RemoveHunterRocket(i, false);
							continue;
						}
#ifdef SQUEEZE_PERFORMANCE
						projectileInUse--;
#endif

						gaProjectileInfo[i].m_bInUse = false;
						gaProjectileInfo[i].m_bVehicleDrop = false;
						CWorld::Remove(ms_apProjectile[i]);
						delete ms_apProjectile[i];
						ms_apProjectile[i] = nil;
					}
				}
			}
		}
	}
	return result;
}

void
CProjectileInfo::RemoveDetonatorProjectiles()
{
	for (int i = 0; i < ARRAY_SIZE(ms_apProjectile); i++) {
		if (gaProjectileInfo[i].m_bInUse && gaProjectileInfo[i].m_eWeaponType == WEAPONTYPE_DETONATOR_GRENADE) {
			CExplosion::AddExplosion(nil, gaProjectileInfo[i].m_pSource, EXPLOSION_GRENADE, gaProjectileInfo[i].m_vecPos, 0); // TODO(Miami): New parameter: 1
			gaProjectileInfo[i].m_bInUse = false;
			gaProjectileInfo[i].m_bVehicleDrop = false;
			CWorld::Remove(ms_apProjectile[i]);
			delete ms_apProjectile[i];
			ms_apProjectile[i] = nil;
		}
	}
}

void
CProjectileInfo::RemoveAllProjectiles()
{
#ifdef SQUEEZE_PERFORMANCE
	if (projectileInUse == 0)
		return;
#endif

	for (int i = 0; i < ARRAY_SIZE(ms_apProjectile); i++) {
		if (gaProjectileInfo[i].m_bInUse) {
			if(gaProjectileInfo[i].m_bHunterRocket){
				RemoveHunterRocket(i, false);
				continue;
			}
#ifdef SQUEEZE_PERFORMANCE
			projectileInUse--;
#endif

			gaProjectileInfo[i].m_bInUse = false;
			gaProjectileInfo[i].m_bVehicleDrop = false;
			CWorld::Remove(ms_apProjectile[i]);
			delete ms_apProjectile[i];
			ms_apProjectile[i] = nil;
		}
	}
}

bool
CProjectileInfo::RemoveIfThisIsAProjectile(CObject *object)
{
#ifdef SQUEEZE_PERFORMANCE
	if (projectileInUse == 0)
		return false;
#endif

	int i = 0;
	while(i < ARRAY_SIZE(ms_apProjectile) && (!gaProjectileInfo[i].m_bInUse || ms_apProjectile[i] != object))
		i++;
	if(i == ARRAY_SIZE(ms_apProjectile))
		return false;
	if(gaProjectileInfo[i].m_bHunterRocket){
		RemoveHunterRocket(i, false);
		return true;
	}

#ifdef SQUEEZE_PERFORMANCE
	projectileInUse--;
#endif

	gaProjectileInfo[i].m_bInUse = false;
	CWorld::Remove(ms_apProjectile[i]);
	delete ms_apProjectile[i];
	ms_apProjectile[i] = nil;
	return true;
}
