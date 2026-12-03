#include "common.h"

#include "Artillery.h"
#include "Camera.h"
#include "Drone.h"
#include "Explosion.h"
#include "Fire.h"
#include "General.h"
#include "ModelIndices.h"
#include "Particle.h"
#include "ParticleMgr.h"
#include "PlayerPed.h"
#include "PlayerInfo.h"
#include "Projectile.h"
#include "Streaming.h"
#include "Timer.h"
#include "Wanted.h"
#include "WaterLevel.h"
#include "World.h"

#include <wchar.h>
#include <stdarg.h>
#include <stdio.h>

static const float ARTILLERY_RADIUS = 100.0f;
static const float ARTILLERY_SPAWN_HEIGHT = 250.0f;	// 5 s at 50 m/s
static const float ARTILLERY_FALL_SPEED_MPS = 50.0f;
// CPhysical speeds are world units per 1/50 s tick, so 50 m/s = 1.0.
static const float ARTILLERY_FALL_SPEED = ARTILLERY_FALL_SPEED_MPS / 50.0f;
static const float ARTILLERY_TRAIL_INTERVAL = 0.15f;

CArtillery::Shell CArtillery::ms_aShells[ARTILLERY_MAX_SHELLS];
CVector CArtillery::ms_vecCenter;
uint32 CArtillery::ms_nRoundStartTime;
uint32 CArtillery::ms_nNextShellTime;
bool CArtillery::ms_bRoundActive;
bool CArtillery::ms_bDebugOneShot;

RwTexture *CArtillery::ms_pHudTexture;
int32 CArtillery::ms_nHudTextureWidth;
int32 CArtillery::ms_nHudTextureHeight;
int32 CArtillery::ms_nHudLastSeconds;

static FILE *ms_pArtilleryLog;

static void
ArtilleryLog(const char *fmt, ...)
{
	if (ms_pArtilleryLog == nil)
		ms_pArtilleryLog = fopen("reVC-artillery.log", "a");
	if (ms_pArtilleryLog == nil)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(ms_pArtilleryLog, fmt, ap);
	va_end(ap);
	fputc('\n', ms_pArtilleryLog);
	fflush(ms_pArtilleryLog);
}

void
CArtillery::Initialise()
{
	ClearShells();
	ms_vecCenter = CVector(0.0f, 0.0f, 0.0f);
	ms_nRoundStartTime = 0;
	ms_nNextShellTime = 0;
	ms_bRoundActive = false;
	ms_bDebugOneShot = false;
	DestroyHudTexture();

	// Vanilla caps rocket smoke to a short range from the camera; a shell
	// dropped from a kilometre up would be invisible otherwise.
	// Only the *OPAQUE flagged smoke types are alpha blended; PARTICLE_SMOKE
	// is additive and its intensity fades to zero within a second, so black
	// trail smoke made with it is invisible. FIREBALL_SMOKE is alpha blended,
	// but its alpha fades out in ~1.3 s regardless of lifespan, so it is
	// patched to a constant 255 for the full 3 s puff.
	tParticleSystemData &shellSmoke = mod_ParticleSystemManager.m_aParticles[PARTICLE_FIREBALL_SMOKE];
	shellSmoke.m_fCreateRange = SQR(2000.0f);
	shellSmoke.m_nFadeAlphaInitialIntensity = 255;
	shellSmoke.m_nFadeAlphaAmount = 0;
	shellSmoke.m_nFadeToBlackAmount = 0;

	mod_ParticleSystemManager.m_aParticles[PARTICLE_ROCKET_SMOKE].m_fCreateRange = SQR(2000.0f);
	mod_ParticleSystemManager.m_aParticles[PARTICLE_EXPLOSION_MFAST].m_fCreateRange = SQR(600.0f);
	mod_ParticleSystemManager.m_aParticles[PARTICLE_CARFLAME].m_fCreateRange = SQR(600.0f);
	mod_ParticleSystemManager.m_aParticles[PARTICLE_FIREBALL].m_fCreateRange = SQR(600.0f);
}

void
CArtillery::Shutdown()
{
	ClearShells();
	ms_bRoundActive = false;
	DestroyHudTexture();
	if (ms_pArtilleryLog) {
		fclose(ms_pArtilleryLog);
		ms_pArtilleryLog = nil;
	}
}

void
CArtillery::DestroyHudTexture()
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
CArtillery::ClearShells()
{
	for (int32 i = 0; i < ARTILLERY_MAX_SHELLS; i++) {
		Shell &shell = ms_aShells[i];
		if (shell.m_pProjectile != nil) {
			CProjectile *projectile = (CProjectile *)shell.m_pProjectile;
			CWorld::Remove(projectile);
			delete projectile;
			shell.m_pProjectile = nil;
		}
		shell.m_fImpactZ = 0.0f;
		shell.m_nSpawnTime = 0;
		shell.m_nImpactTime = 0;
		shell.m_nNextSmokeTime = 0;
		shell.m_vecPrevSmokePos = CVector(0.0f, 0.0f, 0.0f);
	}
}

void
CArtillery::DebugBarrageAt(const CVector &center)
{
	if (FindPlayerPed() == nil)
		return;
	if (!CStreaming::HasModelLoaded(MI_MISSILE))
		CStreaming::RequestModel(MI_MISSILE, STREAMFLAGS_DONT_REMOVE);
	StartRoundAt(center, CTimer::GetTimeInMilliseconds());
}

bool
CArtillery::Designate()
{
	CPlayerPed *player = FindPlayerPed();
	if (player == nil)
		return false;

	CVector point, normal;
	bool modelRay = false;
	if (!CDrone::AcquireCameraMark(point, normal, modelRay)) {
		ArtilleryLog("[artillery] designate failed: no camera mark");
		return false;
	}

	if (!CStreaming::HasModelLoaded(MI_MISSILE))
		CStreaming::RequestModel(MI_MISSILE, STREAMFLAGS_DONT_REMOVE);

	ArtilleryLog("[artillery] designate mark=(%.1f %.1f %.1f) normal=(%.2f %.2f %.2f) modelRay=%d",
	             point.x, point.y, point.z, normal.x, normal.y, normal.z, modelRay ? 1 : 0);
	StartRoundAt(point, CTimer::GetTimeInMilliseconds());
	return true;
}

void
CArtillery::StartRoundAt(const CVector &center, uint32 now)
{
	// The centre is marked once per round and never updated, so the strike
	// stays on the spot chosen at the start even if the player runs.
	ms_vecCenter = center;
	ms_nRoundStartTime = now;
	ms_nNextShellTime = now;
	ms_bRoundActive = true;
	ms_bDebugOneShot = false;
	ArtilleryLog("[artillery] round start center=(%.1f %.1f %.1f)", center.x, center.y, center.z);
}

void
CArtillery::StartRound(uint32 now)
{
	CPlayerPed *player = FindPlayerPed();
	if (player == nil)
		return;
	StartRoundAt(player->GetPosition(), now);
}

bool
CArtillery::SpawnShell(uint32 now)
{
	if (!CStreaming::HasModelLoaded(MI_MISSILE)) {
		CStreaming::RequestModel(MI_MISSILE, STREAMFLAGS_DONT_REMOVE);
		return false;
	}

	Shell *slot = nil;
	for (int32 i = 0; i < ARTILLERY_MAX_SHELLS; i++) {
		if (ms_aShells[i].m_pProjectile == nil) {
			slot = &ms_aShells[i];
			break;
		}
	}
	if (slot == nil)
		return false;	// retry next frame once a slot frees up

	float angle = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
	float dist = Sqrt(CGeneral::GetRandomNumberInRange(0.0f, 1.0f)) * ARTILLERY_RADIUS;
	CVector pos;
	pos.x = ms_vecCenter.x + Cos(angle) * dist;
	pos.y = ms_vecCenter.y + Sin(angle) * dist;
	pos.z = ms_vecCenter.z + ARTILLERY_SPAWN_HEIGHT;

	bool found;
	float impactZ = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, 1000.0f, &found);
	if (!found)
		impactZ = 0.0f;

	float waterLevel;
	if (CWaterLevel::GetWaterLevelNoWaves(pos.x, pos.y, 1000.0f, &waterLevel) && waterLevel > impactZ)
		impactZ = waterLevel;

	CProjectile *projectile = new CProjectile(MI_MISSILE);
	if (projectile == nil)
		return false;	// object pool full; retry next frame

	CMatrix matrix;
	matrix.SetTranslate(pos);
	matrix.GetForward() = CVector(0.0f, 0.0f, -1.0f);
	matrix.GetRight() = CVector(1.0f, 0.0f, 0.0f);
	matrix.GetUp() = CVector(0.0f, 1.0f, 0.0f);
	projectile->GetMatrix() = matrix;
	projectile->bAffectedByGravity = false;
	projectile->m_fAirResistance = 1.0f;
	projectile->m_fBuoyancy = 0.0f;
	// CProjectile defaults to a 0.75 elastic shell, which bounced off the ground
	// at 50 m/s and skipped the impact height check. Zero restitution stops the
	// bounce; UpdateShells also detonates on the first collision, so contact
	// with a roof or a vehicle ends the fall instead of sliding along it.
	// Note: bUsesCollision must stay true, ProcessCollision does not integrate
	// movement for entities without collision.
	projectile->m_fElasticity = 0.0f;
	projectile->SetMoveSpeed(CVector(0.0f, 0.0f, -ARTILLERY_FALL_SPEED));
	CWorld::Add(projectile);

	slot->m_pProjectile = projectile;
	projectile->RegisterReference(&slot->m_pProjectile);
	slot->m_fImpactZ = impactZ;
	slot->m_nSpawnTime = now;
	slot->m_nImpactTime = now + uint32(Max(pos.z - impactZ, 0.0f) / ARTILLERY_FALL_SPEED_MPS * 1000.0f);
	slot->m_nNextSmokeTime = now;
	slot->m_vecPrevSmokePos = pos;
	ArtilleryLog("[artillery] shell spawn=(%.1f %.1f %.1f) impactZ=%.1f fall=%.1fm speed=%.0fm/s eta=%.2fs",
	             pos.x, pos.y, pos.z, impactZ, pos.z - impactZ, ARTILLERY_FALL_SPEED_MPS,
	             (slot->m_nImpactTime - now) * 0.001f);
	return true;
}

void
CArtillery::RemoveShell(Shell &shell, bool explode)
{
	CProjectile *projectile = (CProjectile *)shell.m_pProjectile;
	if (projectile == nil)
		return;

	shell.m_pProjectile = nil;

	if (explode) {
		CVector pos = projectile->GetPosition();
		if (pos.z < shell.m_fImpactZ + 0.5f)
			pos.z = shell.m_fImpactZ + 0.5f;
		ArtilleryLog("[artillery] impact pos=(%.1f %.1f %.1f) impactZ=%.1f age=%.2fs",
		             pos.x, pos.y, pos.z, shell.m_fImpactZ,
		             (CTimer::GetTimeInMilliseconds() - shell.m_nSpawnTime) * 0.001f);
		SpawnImpactFX(pos);
	}

	CWorld::Remove(projectile);
	delete projectile;
}

void
CArtillery::SpawnImpactFX(const CVector &pos)
{
	CExplosion::AddExplosion(nil, nil, EXPLOSION_ROCKET, pos, 0);

	// Leave a real fire burning at the impact point.
	gFireManager.StartFire(pos, 1.6f, 0);

	RwRGBA black = { 0, 0, 0, 255 };
	CParticle::AddParticle(PARTICLE_EXPLOSION_MFAST, pos, CVector(0.0f, 0.0f, 0.0f), nil, 7.0f);
	CParticle::AddParticle(PARTICLE_FIREBALL, pos + CVector(0.0f, 0.0f, 1.0f),
		CVector(0.0f, 0.0f, 0.05f), nil, CGeneral::GetRandomNumberInRange(4.0f, 6.0f));

	for (int32 i = 0; i < 1; i++) {
		CVector flame = pos;
		flame.x += CGeneral::GetRandomNumberInRange(-2.0f, 2.0f);
		flame.y += CGeneral::GetRandomNumberInRange(-2.0f, 2.0f);
		flame.z += CGeneral::GetRandomNumberInRange(0.3f, 1.5f);
		CParticle::AddParticle(PARTICLE_CARFLAME, flame, CVector(0.0f, 0.0f, 0.07f), nil,
			CGeneral::GetRandomNumberInRange(2.0f, 3.5f), 0, 0, 0,
			CGeneral::GetRandomNumberInRange(1200, 1800));
	}

	for (int32 i = 0; i < 3; i++) {
		CVector smoke = pos;
		smoke.x += CGeneral::GetRandomNumberInRange(-3.0f, 3.0f);
		smoke.y += CGeneral::GetRandomNumberInRange(-3.0f, 3.0f);
		smoke.z += CGeneral::GetRandomNumberInRange(0.5f, 3.0f);
		CVector drift(
			CGeneral::GetRandomNumberInRange(-0.04f, 0.04f),
			CGeneral::GetRandomNumberInRange(-0.04f, 0.04f),
			0.1f);
		CParticle::AddParticle(PARTICLE_FIREBALL_SMOKE, smoke, drift, nil,
			CGeneral::GetRandomNumberInRange(8.0f, 12.0f), black, 0, 0, 0, 3000);
	}
}

void
CArtillery::UpdateShells(uint32 now)
{
	for (int32 i = 0; i < ARTILLERY_MAX_SHELLS; i++) {
		Shell &shell = ms_aShells[i];
		CProjectile *projectile = (CProjectile *)shell.m_pProjectile;
		if (projectile == nil)
			continue;

		CVector pos = projectile->GetPosition();
		if (pos.z <= shell.m_fImpactZ + 0.75f ||
		    projectile->bHasCollided ||
		    (int32)(now - shell.m_nSpawnTime) >= ARTILLERY_CLEANUP_MS) {
			if (projectile->bHasCollided && pos.z > shell.m_fImpactZ + 0.75f)
				ArtilleryLog("[artillery] contact detonation at z=%.1f (impactZ=%.1f)",
				             pos.z, shell.m_fImpactZ);
			RemoveShell(shell, true);
			continue;
		}

		if ((int32)(now - shell.m_nNextSmokeTime) >= 0) {
			shell.m_nNextSmokeTime = now + int32(ARTILLERY_TRAIL_INTERVAL * 1000.0f);
			// Same smoke as the Apache missile trail (PARTICLE_ROCKET_SMOKE,
			// same 6 s fuse), spread over the distance covered since the last
			// puff. The puffs are scaled up so they still read from a kilometre
			// away, and fPower is widened so a hundred slow shells do not
			// exhaust the particle pool.
			CParticle::AddParticlesAlongLine(PARTICLE_ROCKET_SMOKE,
				shell.m_vecPrevSmokePos, pos, CVector(0.0f, 0.0f, 0.0f),
				1.5f, nil, 4.0f, 0, 0, 0, 6000);
			shell.m_vecPrevSmokePos = pos;
		}
	}
}

void
CArtillery::Update()
{
	CPlayerPed *player = FindPlayerPed();
	uint32 now = CTimer::GetTimeInMilliseconds();

	if (player == nil) {
		// No player, no strike: shells already in the air finish their fall.
		ms_bRoundActive = false;
		ms_bDebugOneShot = false;
		UpdateShells(now);
		UpdateHud(now);
		return;
	}

	if (ms_bRoundActive && (int32)(now - ms_nRoundStartTime) >= ARTILLERY_ROUND_DURATION_MS) {
		// A requested round is over; nothing starts automatically afterwards.
		ms_bRoundActive = false;
		ms_bDebugOneShot = false;
	}

	// Automated verification: REVC_ARTILLERY_AUTOTEST=1 starts one barrage on
	// the ground under the player six seconds after the first playable frame,
	// so the -watertest save load can check spawn/fall/impact timing.
	static bool s_bAutoTestChecked = false;
	static bool s_bAutoTest = false;
	static bool s_bAutoTestDone = false;
	static bool s_bAutoTestWeapon = false;
	static uint32 s_nAutoTestStart = 0;
	if (!s_bAutoTestChecked) {
		const char *env = getenv("REVC_ARTILLERY_AUTOTEST");
		s_bAutoTest = env != nil && env[0] != '\0' && env[0] != '0';
		s_bAutoTestChecked = true;
	}
	if (s_bAutoTest && !s_bAutoTestDone) {
		if (s_nAutoTestStart == 0)
			s_nAutoTestStart = now;
		if ((int32)(now - s_nAutoTestStart) > 6000) {
			CVector target = player->GetPosition();
			bool found = false;
			float groundZ = CWorld::FindGroundZFor3DCoord(target.x, target.y, target.z + 200.0f, &found);
			if (found)
				target.z = groundZ + 0.5f;
			ArtilleryLog("[artillery] autotest barrage at (%.1f %.1f %.1f)", target.x, target.y, target.z);
			DebugBarrageAt(target);
			s_bAutoTestDone = true;
		}
	}
	if (s_bAutoTest && s_bAutoTestDone && !s_bAutoTestWeapon &&
	    (int32)(now - s_nAutoTestStart) > 9000) {
		// Exercise the weapon line, slot and HUD label as well.
		CStreaming::RequestModel(MI_CAMERA, STREAMFLAGS_DONT_REMOVE);
		CStreaming::LoadAllRequestedModels(false);
		CStreaming::SetModelIsDeletable(MI_CAMERA);
		player->GiveWeapon(WEAPONTYPE_ARTILLERY, 10, false);
		player->SetCurrentWeapon(WEAPONTYPE_ARTILLERY);
		s_bAutoTestWeapon = true;
		ArtilleryLog("[artillery] autotest gave weapon");
	}

	// No automatic barrage: the artillery is a menu/debug event now. A round
	// starts only after DebugFireNow requested one and the shell model is ready.
	if (!ms_bRoundActive && ms_bDebugOneShot) {
		if (!CStreaming::HasModelLoaded(MI_MISSILE))
			CStreaming::RequestModel(MI_MISSILE, STREAMFLAGS_DONT_REMOVE);
		else
			StartRound(now);
	}

	if (ms_bRoundActive) {
		// Unlimited rockets: keep one spawning every ARTILLERY_SPAWN_INTERVAL_MS
		// for the whole round.
		while ((int32)(now - ms_nNextShellTime) >= 0) {
			if (!SpawnShell(now))
				break;
			ms_nNextShellTime += ARTILLERY_SPAWN_INTERVAL_MS;
			// Do not burst-spawn a backlog after a long frame or a load.
			if ((int32)(now - ms_nNextShellTime) >= 1000)
				ms_nNextShellTime = now;
		}
	}

	UpdateShells(now);
	UpdateHud(now);
}

void
CArtillery::UpdateHud(uint32 now)
{
	uint32 nearest = 0;
	bool any = false;
	for (int32 i = 0; i < ARTILLERY_MAX_SHELLS; i++) {
		if (ms_aShells[i].m_pProjectile == nil)
			continue;
		if (!any || (int32)(ms_aShells[i].m_nImpactTime - now) < (int32)(nearest - now)) {
			nearest = ms_aShells[i].m_nImpactTime;
			any = true;
		}
	}
	if (!any) {
		ms_nHudLastSeconds = -1;
		return;
	}

	int32 remainMs = int32(nearest - now);
	if (remainMs < 0)
		remainMs = 0;
	int32 seconds = (remainMs + 999) / 1000;
	if (seconds == ms_nHudLastSeconds)
		return;

	wchar_t text[64];
	_snwprintf_s(text, 64, _TRUNCATE, L"\u70AE\u51FB\u6765\u88AD\u5012\u8BA1\u65F6\uFF1A%d\u79D2", seconds);
	CDrone::CreateCountdownTexture(&ms_pHudTexture, &ms_nHudTextureWidth, &ms_nHudTextureHeight, text);
	ms_nHudLastSeconds = seconds;
}

void
CArtillery::DrawHud()
{
	bool any = false;
	for (int32 i = 0; i < ARTILLERY_MAX_SHELLS; i++) {
		if (ms_aShells[i].m_pProjectile != nil) {
			any = true;
			break;
		}
	}
	if (!any || ms_pHudTexture == nil)
		return;

	CDrone::DrawCountdownTexture(ms_pHudTexture, ms_nHudTextureWidth, ms_nHudTextureHeight);
}

void
CArtillery::DebugFireNow()
{
	if (FindPlayerPed() == nil)
		return;

	// The menu trigger uses the same camera-centre mark as the artillery
	// weapon; if the crosshair is on the sky, fall back to the old
	// around-the-player barrage so the debug entry always does something.
	if (!Designate())
		ms_bDebugOneShot = true;

	if (!CStreaming::HasModelLoaded(MI_MISSILE))
		CStreaming::RequestModel(MI_MISSILE, STREAMFLAGS_DONT_REMOVE);
}

void
CArtillery::DebugImpactFX()
{
	CPlayerPed *player = FindPlayerPed();
	if (player == nil)
		return;

	CVector center = player->GetPosition();
	for (int32 i = 0; i < 12; i++) {
		float angle = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
		float dist = CGeneral::GetRandomNumberInRange(30.0f, 110.0f);
		CVector pos = center;
		pos.x += Cos(angle) * dist;
		pos.y += Sin(angle) * dist;

		bool found;
		float groundZ = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, 1000.0f, &found);
		pos.z = (found ? groundZ : center.z) + 0.5f;
		SpawnImpactFX(pos);
	}
}
