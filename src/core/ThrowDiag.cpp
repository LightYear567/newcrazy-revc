#include "common.h"

#include "ThrowDiag.h"

#include "AnimBlendAssociation.h"
#include "AnimBlendClumpData.h"
#include "AnimManager.h"
#include "ModelIndices.h"
#include "Pad.h"
#include "Ped.h"
#include "Pickups.h"
#include "PlayerInfo.h"
#include "PlayerPed.h"
#include "Pools.h"
#include "ProjectileInfo.h"
#include "RpAnimBlend.h"
#include "Streaming.h"
#include "Timer.h"
#include "Weapon.h"
#include "WeaponInfo.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>

extern uint8 gPlayerFlyMode;
extern uint8 gPlayerFlyAutoLift;

// Self-driving reproduction of the "grenade-model weapon sticks to the hand"
// bug. Driven by REVC_THROWTEST=<weapon>; every frame the pad's fire button is
// synthesised after CPad::UpdatePads, and the weapon/anim state is dumped so a
// stall shows exactly which gate blocked the throw.

static FILE *sLog;
static bool sInit;
static bool sActive;
static bool sDone;
static uint32 sBaseMs;
static int sFrame;
static int sPressFrames = 12;
static int sReleaseFrames = 40;
static int sFireCalls;
static int sProjOk;
static int sProjFail;
static int sLastAmmo = -1;
static uint32 sLastFireCallMs;
static int sStallSeconds;
static bool sGave;
static bool sFilled;
static eWeaponType sWeapon = WEAPONTYPE_BLACKHOLE;

static void
Log(const char *fmt, ...)
{
	if (sLog == nil)
		return;
	fprintf(sLog, "[g=%7u] ", CTimer::GetTimeInMilliseconds());
	va_list ap;
	va_start(ap, fmt);
	vfprintf(sLog, fmt, ap);
	va_end(ap);
	fputc('\n', sLog);
	fflush(sLog);
}

bool
ThrowDiagActive(void)
{
	return sActive;
}

void
ThrowDiagFire(int weaponType, float power, int state, int ammo, int clip, bool fired)
{
	if (!sActive)
		return;
	sFireCalls++;
	sLastFireCallMs = CTimer::GetTimeInMilliseconds();
	Log("FIRE #%d type=%d power=%.3f state=%d ammo=%d clip=%d fired=%d",
	    sFireCalls, weaponType, power, state, ammo, clip, fired);
}

void
ThrowDiagProjectile(const char *stage, int slot, const CVector &pos, const CVector &vel)
{
	if (!sActive)
		return;
	if (strcmp(stage, "ok") == 0)
		sProjOk++;
	else
		sProjFail++;
	Log("PROJ %s slot=%d pos=(%.1f %.1f %.1f) vel=(%.2f %.2f %.2f) ok=%d fail=%d",
	    stage, slot, pos.x, pos.y, pos.z, vel.x, vel.y, vel.z, sProjOk, sProjFail);
}

void
ThrowDiagLos(int weaponType, const CVector &from, const CVector &to, bool clear)
{
	if (!sActive)
		return;
	Log("LOS type=%d clear=%d from=(%.2f %.2f %.2f) to=(%.2f %.2f %.2f)",
	    weaponType, clear, from.x, from.y, from.z, to.x, to.y, to.z);
}

void
ThrowDiagPool(const char *tag)
{
	if (!sActive)
		return;
	CObjectPool *pool = CPools::GetObjectPool();
	Log("POOL %s objects used=%d/%d free=%d", tag,
	    pool->GetNoOfUsedSpaces(), pool->GetSize(), pool->GetNoOfFreeSpaces());
}

void
ThrowDiagPoolDump(const char *tag)
{
	if (!sActive)
		return;
	CObjectPool *pool = CPools::GetObjectPool();
	static int modelCount[20000];
	memset(modelCount, 0, sizeof(modelCount));
	int total = 0;
	for (int i = 0; i < pool->GetSize(); i++) {
		CObject *o = pool->GetSlot(i);
		if (o == nil)
			continue;
		total++;
		int mi = o->GetModelIndex();
		if (mi >= 0 && mi < (int)ARRAY_SIZE(modelCount))
			modelCount[mi]++;
	}
	Log("POOLDUMP %s total=%d", tag, total);
	for (int pass = 0; pass < 10; pass++) {
		int best = -1, bestCount = 0;
		for (int m = 0; m < (int)ARRAY_SIZE(modelCount); m++)
			if (modelCount[m] > bestCount) { bestCount = modelCount[m]; best = m; }
		if (best < 0 || bestCount == 0)
			break;
		const char *name = "?";
		if (CModelInfo::GetModelInfo(best))
			name = CModelInfo::GetModelInfo(best)->GetModelName();
		Log("  model %d %s x%d", best, name, bestCount);
		modelCount[best] = 0;
	}
}

static int
CountProjectilesInUse(void)
{
	int n = 0;
	for (int i = 0; i < NUM_PROJECTILES; i++)
		if (gaProjectileInfo[i].m_bInUse)
			n++;
	return n;
}

static void
DumpAnims(CPed *ped)
{
	RpClump *clump = ped->GetClump();
	if (clump == nil)
		return;
	CAnimBlendClumpData *cd = *RPANIMBLENDCLUMPDATA(clump);
	if (cd == nil)
		return;
	for (CAnimBlendLink *l = cd->link.next; l; l = l->next) {
		CAnimBlendAssociation *a = CAnimBlendAssociation::FromLink(l);
		if (a->hierarchy == nil)
			continue;
		Log("  anim id=%d name=%s run=%d flags=%03x blend=%.2f delta=%.2f t=%.2f/%.2f",
		    a->animId, a->hierarchy->name, a->IsRunning(), a->flags,
		    a->blendAmount, a->blendDelta, a->currentTime, a->hierarchy->totalLength);
	}
}

static void
DumpState(CPed *ped, const char *tag)
{
	CPlayerPed *player = (CPlayerPed*)ped;
	CWeapon *w = ped->GetWeapon();
	Log("%s pedState=%d lastState=%d waitState=%d attacking=%d targetSel=%d counter=%.1f moveState=%d",
	    tag, ped->GetPedState(), ped->m_nLastPedState, ped->m_nWaitState,
	    ped->bIsAttacking, player->m_bHaveTargetSelected,
	    player->m_fAttackButtonCounter, ped->m_nMoveState);
	Log("  weapon=%d state=%d ammo=%d clip=%d timerDelta=%d selSlot=%d curSlot=%d model=%p wepModelID=%d projectiles=%d",
	    w->m_eWeaponType, w->m_eWeaponState, w->m_nAmmoTotal, w->m_nAmmoInClip,
	    (int32)(w->m_nTimer - CTimer::GetTimeInMilliseconds()),
	    player->m_nSelectedWepSlot, player->m_currentWeapon,
	    (void*)ped->m_pWeaponModel, ped->m_wepModelID, CountProjectilesInUse());
	Log("  pos=(%.1f %.1f %.1f) health=%.0f padCircle=%d",
	    ped->GetPosition().x, ped->GetPosition().y, ped->GetPosition().z,
	    ped->m_fHealth, CPad::GetPad(0)->NewState.Circle);
	{
		CObjectPool *pool = CPools::GetObjectPool();
		Log("  objects used=%d/%d free=%d",
		    pool->GetNoOfUsedSpaces(), pool->GetSize(), pool->GetNoOfFreeSpaces());
	}
	DumpAnims(ped);
}

void
ThrowDiagProcess(void)
{
	static bool envChecked = false;
	static bool envOn = false;
	if (!envChecked) {
		envChecked = true;
		envOn = getenv("REVC_THROWTEST") != nil;
	}
	if (!envOn)
		return;

	const char *env = getenv("REVC_THROWTEST");

	if (!sInit) {
		sInit = true;
		sActive = true;
		sLog = fopen("reVC-throwtest.log", "w");
		if (env[0] == '2')
			sWeapon = WEAPONTYPE_BLACKHOLE;
		else if (env[0] == '3')
			sWeapon = WEAPONTYPE_GRENADE;
		else if (env[0] == '0')
			sWeapon = WEAPONTYPE_UNARMED;
		else
			sWeapon = WEAPONTYPE_BLUEBOMB;
		const char *press = getenv("REVC_THROWTEST_PRESS");
		const char *release = getenv("REVC_THROWTEST_RELEASE");
		if (press) sPressFrames = atoi(press);
		if (release) sReleaseFrames = atoi(release);
		Log("START weapon=%d press=%d release=%d", sWeapon, sPressFrames, sReleaseFrames);
	}

	CPlayerPed *ped = FindPlayerPed();
	if (ped == nil || sDone)
		return;

	// -watertest switches the player to debug fly mode, which replaces the
	// whole on-foot state machine; the throw test needs normal ped control.
	gPlayerFlyMode = 0;
	gPlayerFlyAutoLift = 0;

	if (getenv("REVC_THROWTEST_KEEPALIVE") && ped->m_fHealth < 100.0f)
		ped->m_fHealth = 100.0f;

	if (!sFilled && getenv("REVC_THROWTEST_FILL")) {
		sFilled = true;
		int n = atoi(getenv("REVC_THROWTEST_FILL"));
		for (int i = 0; i < n; i++)
			CPickups::GenerateNewOne(CVector(3000.0f + i * 2.0f, 3000.0f, 10.0f), MI_MONEY, PICKUP_MONEY, 10);
		ThrowDiagPool("filled");
	}

	if (sBaseMs == 0) {
		sBaseMs = CTimer::GetTimeInMilliseconds();
		return;
	}
	if (!sGave && CTimer::GetTimeInMilliseconds() - sBaseMs > 2500) {
		sGave = true;
		if (sWeapon == WEAPONTYPE_UNARMED) {
			ThrowDiagPool("baseline");
			return;
		}
		// Same streaming preamble as the debug menu give: without the model
		// and the grenade anim block the throw cannot even start.
		CStreaming::RequestModel(MI_GRENADE, STREAMFLAGS_DONT_REMOVE);
		CStreaming::LoadAllRequestedModels(false);
		CStreaming::SetModelIsDeletable(MI_GRENADE);
		uint32 ammo = sWeapon == WEAPONTYPE_BLACKHOLE ? 9999 : (sWeapon == WEAPONTYPE_GRENADE ? 100 : 99);
		ped->GiveWeapon(sWeapon, ammo, false);
		ped->SetCurrentWeapon(sWeapon);
		sLastAmmo = ped->GetWeapon()->m_nAmmoTotal;
		ThrowDiagPool("give");
		Log("GIVE weapon=%d ammo=%d model=%p", sWeapon, sLastAmmo, (void*)ped->m_pWeaponModel);
	}

	if (sFrame == 0)
		sFrame = 1;

	// Report the state the previous frame ended in, before touching the pad.
	int ammo = ped->GetWeapon()->m_nAmmoTotal;
	if (sLastAmmo >= 0 && ammo != sLastAmmo)
		Log("AMMO %d -> %d (state=%d clip=%d model=%p) projectiles=%d",
		    sLastAmmo, ammo, ped->GetWeapon()->m_eWeaponState,
		    ped->GetWeapon()->m_nAmmoInClip, (void*)ped->m_pWeaponModel, CountProjectilesInUse());
	sLastAmmo = ammo;

	if ((sFrame % 120) == 0)
		DumpState(ped, "TICK");

	// Stall detector: test keeps pressing but Fire is not reached.
	uint32 now = CTimer::GetTimeInMilliseconds();
	if (sFireCalls > 0 && now - sLastFireCallMs > 5000 && now > sBaseMs + 8000) {
		int sec = (now - sLastFireCallMs) / 5000;
		if (sec > sStallSeconds) {
			sStallSeconds = sec;
			DumpState(ped, "STALL");
		}
	}

	// Synthesise the fire button. UpdatePads has already run, so this is the
	// state the whole frame reads, and next frame's OldState mirrors it.
	CPad *pad = CPad::GetPad(0);
	int cycle = sFrame % (sPressFrames + sReleaseFrames);
	pad->NewState.Circle = (cycle < sPressFrames) ? 255 : 0;

	sFrame++;
	if (sFrame > 30 * 60 * 3) {
		sDone = true;
		DumpState(ped, "END");
		Log("END fireCalls=%d projOk=%d projFail=%d", sFireCalls, sProjOk, sProjFail);
		pad->NewState.Circle = 0;
	}
}
