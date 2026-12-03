#define NOMINMAX
#include "common.h"
#include "main.h"

#include <stdarg.h>
#include <stdio.h>

#include "NuclearAirdrop.h"
#include "NuclearBomb.h"
#include "Camera.h"
#include "Drone.h"
#include "Font.h"
#include "General.h"
#include "ModelIndices.h"
#include "Plane.h"
#include "PlayerPed.h"
#include "Streaming.h"
#include "Timer.h"
#include "Vehicle.h"
#include "World.h"

static const float AIRDROP_ALTITUDE = 1000.0f;	// formation altitude above the mark
static const float AIRDROP_SPEED = 240.0f;	// metres per second
static const int32 AIRDROP_ROWS = 5;		// 1+2+3+4+5 chevron
static const int32 AIRDROP_PLANES = 15;
static const float AIRDROP_ROW_GAP = 55.0f;	// along-track spacing between rows
static const float AIRDROP_LATERAL_GAP = 52.0f;	// half-spacing between wingmen
static const float AIRDROP_LEAD_DISTANCE = 900.0f;	// spawn this far before the mark
static const float AIRDROP_TAIL_DISTANCE = 1800.0f;	// keep flying this far past it
static const float AIRDROP_BURST_ALTITUDE = 50.0f;	// burst height above the ground
static const float AIRDROP_GRAVITY = 9.81f;
static const float AIRDROP_JITTER_SECONDS = 0.45f;	// per-bomb detonation jitter
// The first warhead must go off this many seconds after the formation is called in.
// Free fall from 1000 m alone takes ~13.9 s, so the bombs leave the rack with a
// downward speed of their own to fit the budget.
static const float AIRDROP_IMPACT_SECONDS = 10.0f;

struct AirdropPlane
{
	CPlane *plane;
	CVector spawn;
	float lateral;
	float crossTime;	// simulated seconds from launch until it is over the mark
	bool dropped;
};

struct AirdropBomb
{
	CVector burstPos;	// x/y exact over the mark line, z = burst altitude
	float detonateTime;	// simulated seconds from launch
	bool active;
};

static AirdropPlane sPlanes[AIRDROP_PLANES];
static AirdropBomb sBombs[AIRDROP_PLANES];
static CVector sMark;
static CVector sDir;
static CVector sRight;
static float sFlightZ;
static float sSimTime;
static int32 sLaunchCount;
static bool sInFlight;

static void
AirdropLog(const char *fmt, ...)
{
	FILE *f = fopen("reVC-nuclear.log", "a");
	if (f == nil)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	fprintf(f, "\n");
	va_end(ap);
	fclose(f);
}

static void
ReleasePlane(AirdropPlane &track)
{
	if (track.plane == nil)
		return;
	CWorld::Remove(track.plane);
	delete track.plane;
	track.plane = nil;
}

void
CNuclearAirdrop::Clear()
{
	for (int32 i = 0; i < AIRDROP_PLANES; i++) {
		ReleasePlane(sPlanes[i]);
		sBombs[i].active = false;
	}
	sInFlight = false;
	sLaunchCount = 0;
	sSimTime = 0.0f;
}

void
CNuclearAirdrop::Initialise()
{
	for (int32 i = 0; i < AIRDROP_PLANES; i++) {
		sPlanes[i].plane = nil;
		sPlanes[i].dropped = false;
		sBombs[i].active = false;
	}
	sInFlight = false;
	sLaunchCount = 0;
	sSimTime = 0.0f;
}

void
CNuclearAirdrop::Shutdown()
{
	Clear();
}

bool
CNuclearAirdrop::IsActive()
{
	return sInFlight;
}

static float DescentSeconds();

static void
DropBomb(const AirdropPlane &track, float now)
{
	for (int32 i = 0; i < AIRDROP_PLANES; i++) {
		if (sBombs[i].active)
			continue;
		// The hull is a few metres past the ideal point when the frame flips the
		// trigger; the bomb always leaves exactly on the mark's perpendicular
		// through the wingman's lateral offset.
		CVector burst(sMark.x + sRight.x * track.lateral,
		              sMark.y + sRight.y * track.lateral, 0.0f);
		bool found = false;
		float groundZ = CWorld::FindGroundZFor3DCoord(burst.x, burst.y, sFlightZ, &found);
		if (!found)
			groundZ = sMark.z;
		float burstZ = groundZ + AIRDROP_BURST_ALTITUDE;
		// A mark on a tall roof must still leave the bomb some air to fall.
		burstZ = Min(burstZ, sFlightZ - 100.0f);
		burst.z = burstZ;
		float drop = Max(0.0f, sFlightZ - burstZ);
		float budget = DescentSeconds();
		// A 1000 m perch cannot be covered in the budget by gravity alone, so the bomb
		// leaves the rack with its own downward speed; over a low mark the free-fall
		// time is already shorter and is used as is.
		float fall = budget;
		if (drop - 0.5f * AIRDROP_GRAVITY * budget * budget < 0.0f)
			fall = Sqrt(2.0f * drop / AIRDROP_GRAVITY);
		sBombs[i].burstPos = burst;
		sBombs[i].detonateTime = now + fall +
			CGeneral::GetRandomNumberInRange(0.0f, AIRDROP_JITTER_SECONDS);
		sBombs[i].active = true;
		return;
	}
}

static bool
LaunchAt(const CVector &target)
{
	if (!CStreaming::HasModelLoaded(MI_AIRTRAIN)) {
		CStreaming::RequestModel(MI_AIRTRAIN, STREAMFLAGS_DONT_REMOVE);
		return false;
	}

	CNuclearAirdrop::Clear();

	float bearing = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
	sDir = CVector(Cos(bearing), Sin(bearing), 0.0f);
	sRight = CrossProduct(sDir, CVector(0.0f, 0.0f, 1.0f));
	if (sRight.MagnitudeSqr() < 0.001f)
		sRight = CVector(0.0f, 1.0f, 0.0f);
	sRight.Normalise();
	sMark = target;
	sFlightZ = target.z + AIRDROP_ALTITUDE;
	sSimTime = 0.0f;
	sLaunchCount = 0;

	int32 made = 0;
	int32 index = 0;
	for (int32 row = 0; row < AIRDROP_ROWS; row++) {
		for (int32 wing = 0; wing <= row; wing++) {
			AirdropPlane &track = sPlanes[index];
			track.lateral = (float(wing) - float(row) * 0.5f) * AIRDROP_LATERAL_GAP;
			track.spawn = target - sDir * (AIRDROP_LEAD_DISTANCE + float(row) * AIRDROP_ROW_GAP)
			              + sRight * track.lateral;
			track.spawn.z = sFlightZ;
			track.crossTime = (AIRDROP_LEAD_DISTANCE + float(row) * AIRDROP_ROW_GAP) / AIRDROP_SPEED;
			track.dropped = false;
			sBombs[index].active = false;

			CPlane *plane = new CPlane(MI_AIRTRAIN, PERMANENT_VEHICLE);
			if (plane == nil) {
				track.plane = nil;
				index++;
				continue;
			}
			plane->SetStatus(STATUS_ABANDONED);
			plane->bIsLocked = true;
			plane->bExplosionProof = true;
			plane->bCanBeDamaged = false;
			// Scripted formation: no collision world, no aero, no route controller.
			plane->bUsesCollision = false;
			plane->bIsBIGBuilding = false;
			plane->m_bRouteFlight = false;
			plane->m_bFreeFlight = false;
			plane->m_bDroneStrike = true;
			plane->m_bDroneImpact = false;
			plane->m_bDroneRain = false;
			plane->m_nPlaneId = 0;
			plane->m_nCurPathNode = 0;
			plane->m_fImpactEnergy = 1.0f;
			plane->GetMatrix().SetTranslate(track.spawn);
			plane->GetMatrix().GetForward() = sDir;
			plane->GetMatrix().GetRight() = sRight;
			plane->GetMatrix().GetUp() = CrossProduct(sRight, sDir);
			plane->GetMatrix().UpdateRW();
			plane->UpdateRwFrame();
			plane->bIsInSafePosition = true;
			CWorld::Add(plane);
			plane->RemoveAndAdd();
			track.plane = plane;
			plane->RegisterReference((CEntity **)&track.plane);
			made++;
			index++;
		}
	}

	if (made == 0)
		return false;

	sInFlight = true;
	sLaunchCount = made;
	AirdropLog("airdrop game=%u target=(%.1f %.1f %.1f) bearing=%.3f planes=%d alt=%.0f speed=%.0f burstAlt=%.0f",
	           CTimer::GetTimeInMilliseconds(), target.x, target.y, target.z,
	           bearing, made, AIRDROP_ALTITUDE, AIRDROP_SPEED, AIRDROP_BURST_ALTITUDE);
	return true;
}

bool
CNuclearAirdrop::Designate()
{
	CVector point, normal;
	bool modelRay = false;
	if (!CDrone::AcquireCameraMark(point, normal, modelRay))
		return false;
	return LaunchAt(point);
}

bool
CNuclearAirdrop::DebugDropAhead()
{
	CPlayerPed *player = FindPlayerPed();
	if (player == nil)
		return false;
	CVector forward = player->GetForward();
	forward.z = 0.0f;
	if (forward.MagnitudeSqr() < 0.001f)
		forward = CVector(1.0f, 0.0f, 0.0f);
	forward.Normalise();
	CVector target = player->GetPosition() + forward * 250.0f;
	bool found = false;
	float groundZ = CWorld::FindGroundZFor3DCoord(target.x, target.y, target.z + 200.0f, &found);
	if (found)
		target.z = groundZ;
	return LaunchAt(target);
}

void
CNuclearAirdrop::Update()
{
	if (!sInFlight)
		return;

	sSimTime += CTimer::GetTimeStepInSeconds();

	for (int32 i = 0; i < AIRDROP_PLANES; i++) {
		AirdropPlane &track = sPlanes[i];
		if (track.plane == nil)
			continue;

		CVector pos = track.spawn + sDir * (AIRDROP_SPEED * sSimTime);
		CMatrix &m = track.plane->GetMatrix();
		m.SetTranslate(pos);
		m.GetRight() = sRight;
		m.GetForward() = sDir;
		m.GetUp() = CrossProduct(sRight, sDir);
		m.UpdateRW();
		track.plane->UpdateRwFrame();
		track.plane->bIsInSafePosition = true;
		track.plane->RemoveAndAdd();
		track.plane->m_vecMoveSpeed = sDir * (AIRDROP_SPEED / 50.0f);
		track.plane->m_fSpeed = AIRDROP_SPEED / 50.0f;

		if (!track.dropped && sSimTime >= track.crossTime) {
			track.dropped = true;
			DropBomb(track, sSimTime);
		}

		float leaveTime = (AIRDROP_LEAD_DISTANCE + AIRDROP_TAIL_DISTANCE +
		                   4.0f * AIRDROP_ROW_GAP) / AIRDROP_SPEED;
		if (sSimTime >= leaveTime) {
			ReleasePlane(track);
		}
	}

	bool anyBomb = false;
	for (int32 i = 0; i < AIRDROP_PLANES; i++) {
		AirdropBomb &bomb = sBombs[i];
		if (!bomb.active)
			continue;
		if (sSimTime >= bomb.detonateTime) {
			bomb.active = false;
			CNuclearBomb::Spawn(bomb.burstPos);
			continue;
		}
		anyBomb = true;
	}

	bool anyPlane = false;
	for (int32 i = 0; i < AIRDROP_PLANES; i++) {
		if (sPlanes[i].plane != nil) {
			anyPlane = true;
			break;
		}
	}
	if (!anyBomb && !anyPlane)
		sInFlight = false;
}

// Time a bomb may spend falling if the first one is to land on AIRDROP_IMPACT_SECONDS.
// The formation covers the lead distance at cruise speed first.
static float
DescentSeconds()
{
	float budget = AIRDROP_IMPACT_SECONDS - AIRDROP_LEAD_DISTANCE / AIRDROP_SPEED;
	return Max(0.5f, budget);
}

float
CNuclearAirdrop::GetCountdownSeconds()
{
	if (!sInFlight)
		return -1.0f;
	float fall = DescentSeconds();
	float earliest = 1.0e9f;
	for (int32 i = 0; i < AIRDROP_PLANES; i++) {
		if (sBombs[i].active)
			earliest = Min(earliest, sBombs[i].detonateTime);
		else if (sPlanes[i].plane != nil && !sPlanes[i].dropped)
			earliest = Min(earliest, sPlanes[i].crossTime + fall);
	}
	if (earliest >= 1.0e9f)
		return -1.0f;
	return Max(0.0f, earliest - sSimTime);
}

void
CNuclearAirdrop::DrawHud()
{
	float remaining = GetCountdownSeconds();
	if (remaining < 0.0f)
		return;
	char text[64];
	sprintf(text, "NUCLEAR IMPACT  %d", int(ceilf(remaining)));
	wchar wtext[64];
	AsciiToUnicode(text, wtext);
	CFont::SetScale(SCREEN_SCALE_X(0.55f), SCREEN_SCALE_Y(1.0f));
	CFont::SetFontStyle(FONT_STANDARD);
	CFont::SetJustifyOff();
	CFont::SetCentreOn();
	CFont::SetCentreSize(SCREEN_STRETCH_X(DEFAULT_SCREEN_WIDTH));
	CFont::SetPropOn();
	CFont::SetBackgroundOff();
	CFont::SetColor(CRGBA(255, 150, 60, 255));
	CFont::SetDropShadowPosition(2);
	CFont::SetDropColor(CRGBA(0, 0, 0, 255));
	CFont::PrintString(SCREEN_WIDTH * 0.5f, SCREEN_HEIGHT - SCREEN_SCALE_Y(80.0f), wtext);
	CFont::SetDropShadowPosition(0);
}
