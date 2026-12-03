#include "common.h"
#include "main.h"

#include "General.h"
#include "CutsceneMgr.h"
#include "ModelIndices.h"
#include "FileMgr.h"
#include "Streaming.h"
#include "Replay.h"
#include "Camera.h"
#include "DMAudio.h"
#include "Wanted.h"
#include "Coronas.h"
#include "Particle.h"
#include "Explosion.h"
#include "Fluff.h"
#include "World.h"
#include "HandlingMgr.h"
#include "Heli.h"
#include "Plane.h"
#include "PlaneFracture.h"
#include "Drone.h"
#include "MemoryHeap.h"

CPlaneNode *pPathNodes;
CPlaneNode *pPath2Nodes;
CPlaneNode *pPath3Nodes;
CPlaneNode *pPath4Nodes;
int32 NumPathNodes;
int32 NumPath2Nodes;
int32 NumPath3Nodes;
int32 NumPath4Nodes;
float TotalLengthOfFlightPath;
float TotalLengthOfFlightPath2;
float TotalLengthOfFlightPath3;
float TotalLengthOfFlightPath4;
float TotalDurationOfFlightPath;
float TotalDurationOfFlightPath2;
float TotalDurationOfFlightPath3;
float TotalDurationOfFlightPath4;
float LandingPoint;
float TakeOffPoint;
CPlaneInterpolationLine aPlaneLineBits[6];

float PlanePathPosition[NUM_ROUTE_PLANES];
float OldPlanePathPosition[NUM_ROUTE_PLANES];
float PlanePathSpeed[NUM_ROUTE_PLANES];
float PlanePath2Position[5];
float PlanePath3Position[4];
float PlanePath2Speed[5];
float PlanePath3Speed[4];


enum
{
	CESNA_STATUS_NONE,	// doesn't even exist
	CESNA_STATUS_FLYING,
	CESNA_STATUS_DESTROYED,
	CESNA_STATUS_LANDED,
};

int32 CesnaMissionStatus;
int32 CesnaMissionStartTime;
CPlane *pDrugRunCesna;
int32 DropOffCesnaMissionStatus;
int32 DropOffCesnaMissionStartTime;
CPlane *pDropOffCesna;

// ---------------------------------------------------------------------------
// Wing collision.
//
// The shipped airliner collision model is 23 spheres strung along the fuselage:
// every one of them sits within 3.9 m of the centre line, while the wings reach
// 16.6 m out. The result was that the wings - roughly two thirds of the aircraft's
// width - had no collision at all and slid straight through buildings.
//
// Collision runs through CPhysical::ProcessEntityCollision ->
// CCollision::ProcessColModels, and on PC that function only ever tests
// model A's *spheres* against model B's volumes (see the numBoxes handling in
// Collision.cpp: boxes of the moving entity are never iterated). So the wings
// have to be built out of spheres too - adding boxes here would do nothing.
//
// The wing is a swept, tapered surface only 0.84 m thick but up to 6.2 m deep
// (chord), so it needs a 2-D lattice rather than a line of spheres. Seven
// spanwise stations, each carrying a row of spheres spread along the chord with
// a 1.8 m step so neighbours touch. Measured against the real mesh this leaves
// the worst uncovered point 0.08 m from the nearest sphere.
//
// Spanwise stations are spaced by no more than 2r for the same reason: with
// wider spacing a thin wing slips between two stations in x as well.
//
// Numbers below are fitted to the actual airtrain.dff geometry:
//   leading edge  y =  3.143 - 0.7465*(x -  7.410)
//   trailing edge y = -2.308 - 0.4721*(x -  7.029)
//   tip at x = 16.59 (matches the wingtip navigation lights at x = +/-16)
// ---------------------------------------------------------------------------

void
CPlane::AddWingCollision(CColModel &model)
{
	// spanwise station: x, chord centre y, chord samples, z centre of the wing
	static const float aStations[][4] = {
		{  5.50f,  1.49f, 5.0f, -1.02f },
		{  7.30f,  0.40f, 5.0f, -0.97f },
		{  9.10f, -0.70f, 4.0f, -0.94f },
		{ 10.90f, -1.80f, 4.0f, -0.90f },
		{ 12.70f, -2.89f, 4.0f, -0.86f },
		{ 14.50f, -3.99f, 4.0f, -0.82f },
		{ 16.30f, -5.09f, 3.0f, -0.79f },
	};
	static const int NUM_STATIONS = sizeof(aStations)/sizeof(aStations[0]);
	// A wing is thin: 0.84 m. Smaller spheres start to tunnel at airliner
	// speeds, so accept roughly half a metre of extra thickness.
	static const float SPHERE_RADIUS = 0.90f;
	static const float STEP = 2.0f*SPHERE_RADIUS;

	int added = 0;
	for(int s = 0; s < NUM_STATIONS; s++)
		added += int(aStations[s][2])*2;

	int old = model.numSpheres;
	CColSphere *spheres = (CColSphere*)RwMalloc((old + added)*sizeof(CColSphere));
	if(spheres == nil)
		return;
	if(old > 0)
		memcpy(spheres, model.spheres, old*sizeof(CColSphere));

	int n = old;
	for(int s = 0; s < NUM_STATIONS; s++){
		float x = aStations[s][0];
		float yc = aStations[s][1];
		int samples = int(aStations[s][2]);
		float z = aStations[s][3];
		for(int side = 0; side < 2; side++){
			float sx = side ? x : -x;
			for(int c = 0; c < samples; c++){
				float dy = (c - (samples - 1)*0.5f)*STEP;
				spheres[n].Set(SPHERE_RADIUS, CVector(sx, yc + dy, z), 0, 0);
				n++;
			}
		}
	}

	// The old array is deliberately not freed: LoadCollisionModel allocated it
	// and CColModel::RemoveCollisionVolumes owns it from here on, so freeing it
	// here would double-free when the slot is unloaded.
	model.spheres = spheres;
	model.numSpheres = n;

	// The shipped bounding box only spans x = +/-15.9, narrower than the wing
	// tips. Every candidate volume is culled against it first, so the new wing
	// spheres would be thrown away before ever being tested.
	float reach = aStations[NUM_STATIONS-1][0] + SPHERE_RADIUS;
	if(model.boundingBox.min.x > -reach)
		model.boundingBox.min.x = -reach;
	if(model.boundingBox.max.x < reach)
		model.boundingBox.max.x = reach;

	printf("[airliner] wing collision added: %d spheres (was %d), box x %.2f..%.2f\n",
		n, old, model.boundingBox.min.x, model.boundingBox.max.x);
}

CPlane::CPlane(int32 id, uint8 CreatedBy)
 : CVehicle(CreatedBy)
{
	CVehicleModelInfo *mi = (CVehicleModelInfo*)CModelInfo::GetModelInfo(id);
	m_vehType = VEHICLE_TYPE_PLANE;
	pHandling = mod_HandlingManager.GetHandlingData((tVehicleType)mi->m_handlingId);
	SetModelIndex(id);

	m_fMass = 100000000.0f;
	m_fTurnMass = 100000000.0f;
	m_fAirResistance = 0.9994f;
	m_fElasticity = 0.05f;

	bUsesCollision = false;
	m_bHasBeenHit = false;
	m_bIsDrugRunCesna = false;
	m_bIsDropOffCesna = false;
	m_bTempPlane = false;

	m_vecPrevImpactSpeed = CVector(0.0f, 0.0f, 0.0f);
	m_fImpactEnergy = 1.0f;
	m_nLastEngineFxTime = 0;
	m_nWreckFrames = 0;
	m_nDestructionStage = 0;
	m_bImpactInitialised = false;
	m_bWreckHitGround = false;
	m_bFreeFlight = false;
	m_bRouteFlight = false;
	m_bDroneStrike = false;
	m_bDroneImpact = false;
	m_bDroneBlowup = false;
	m_bDroneRain = false;
	m_vecDroneImpactPos = CVector(0.0f, 0.0f, 0.0f);

	SetStatus(STATUS_PLANE);
	bIsBIGBuilding = true;
	m_level = LEVEL_GENERIC;

	m_isFarAway = false;
#ifdef CPLANE_ROTORS
	m_fRotorRotation = 0.0f;
#endif
}

CPlane::~CPlane()
{
	DeleteRwObject();
}

void
CPlane::SetModelIndex(uint32 id)
{
	CVehicle::SetModelIndex(id);
#ifdef CPLANE_ROTORS
	int i;
	for(i = 0; i < NUM_PLANE_NODES; i++)
		m_aPlaneNodes[i] = nil;
	if(GetModelIndex() == MI_CHOPPER){
		// This is surprisingly annoying...
		RwFrame *heliNodes[NUM_HELI_NODES];
		for(i = 0; i < NUM_HELI_NODES; i++)
			heliNodes[i] = nil;
		CClumpModelInfo::FillFrameArray(GetClump(), heliNodes);
		m_aPlaneNodes[PLANE_TOPROTOR] = heliNodes[HELI_TOPROTOR];
		m_aPlaneNodes[PLANE_BACKROTOR] = heliNodes[HELI_BACKROTOR];
	}else
		CClumpModelInfo::FillFrameArray(GetClump(), m_aPlaneNodes);
#endif
}

void
CPlane::DeleteRwObject(void)
{
	if(m_rwObject && RwObjectGetType(m_rwObject) == rpATOMIC){
		m_matrix.Detach();
		if(RwObjectGetType(m_rwObject) == rpATOMIC){	// useless check
			RwFrame *f = RpAtomicGetFrame((RpAtomic*)m_rwObject);
			RpAtomicDestroy((RpAtomic*)m_rwObject);
			RwFrameDestroy(f);
		}
		m_rwObject = nil;
	}
	CEntity::DeleteRwObject();
}

// The airliner's engine nacelles in model space: two under each wing.
static const CVector vecAirlinerEngines[4] = {
	CVector( 5.4f, 3.0f, -2.6f),
	CVector(10.1f, 1.4f, -2.4f),
	CVector(-5.4f, 3.0f, -2.6f),
	CVector(-10.1f, 1.4f, -2.4f)
};

void
CPlane::BlowUpCar(CEntity *ent)
{
	// Zero health is the break-up trigger, whichever path got us here.
	if(m_nDestructionStage != 0)
		return;
	m_nDestructionStage = 1;
	m_nWreckFrames = 0;
	m_fHealth = 0.0f;
	m_fPlaneThrottle = 0.0f;
	m_bWreckHitGround = false;
	bRenderScorched = true;
	// Same wreck bookkeeping as the other vehicle classes: the death stamp is what lets
	// CCarCtrl clear the hull away later, and the wrecked status keeps every scripted or
	// AI path from driving the remains around.
	SetStatus(STATUS_WRECKED);
	m_nTimeOfDeath = CTimer::GetTimeInMilliseconds();
	m_nBombTimer = 0;
	m_pBlowUpEntity = nil;
	m_bFreeFlight = false;
	m_bDroneStrike = false;
	m_bDroneImpact = false;
	// With the wings gone the wreck tumbles instead of holding an attitude.
	m_vecTurnSpeed = CVector(CGeneral::GetRandomNumberInRange(-0.03f, 0.03f),
	                         CGeneral::GetRandomNumberInRange(-0.02f, 0.02f),
	                         CGeneral::GetRandomNumberInRange(-0.04f, 0.04f));

	CVector pos = GetPosition();
	// A crash into the ground already is the ground impact: don't repeat it one frame later.
	bool found = false;
	float groundZ = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, pos.z + 1.0f, &found);
	m_bWreckHitGround = found && pos.z - groundZ < 6.0f;

	// Nobody is killed by the break-up itself: the crew rides the wreck down, with the
	// controls ignored, until the hull comes to rest.

	// Rain hulls use only the deferred drone damage; a stock explosion here
	// would damage the other nine airliners while the world entity list is being
	// walked.
	if (!m_bDroneRain)
		CExplosion::AddExplosion(this, ent, EXPLOSION_HELI, pos, 0);
	// The airliner is 49 m long and 32 m across; at this scale the fireball reads as
	// three airliner lengths across instead of roughly one. The drone impact is a
	// closer, player-facing event: halve the fuel cloud and fragment count so the
	// crash does not turn into a screen-filling particle stall.
	float cloudScale = m_bDroneRain ? 0.55f : (m_bDroneBlowup ? 1.0f : 2.0f);
	int32 debrisCount = m_bDroneRain ? 10 : (m_bDroneBlowup ? 18 : 36);
	int32 fragmentCount = m_bDroneBlowup ? 120 : 0;
	SpawnFuelExplosionCloud(pos, cloudScale);
	SpawnBreakupDebris(pos, m_vecMoveSpeed, m_fImpactEnergy, debrisCount);
	// Rain hulls use ten appended particle-debris pieces per hull. The Voronoi
	// hull-chunk pool is only used by the single strike and the route planes.
	if (!m_bDroneRain)
		CFragmentDebris::Shatter(this, pos, m_fImpactEnergy, fragmentCount);
	TheCamera.CamShake(0.7f, pos.x, pos.y, pos.z);
}

void
CPlane::ProcessImpactDamage(void)
{
	// Collisions are resolved after ProcessControl, so the jump in velocity since the
	// last frame is the impact; gravity and the aero model only add a few tenths of a m/s.
	if(!m_bImpactInitialised){
		m_bImpactInitialised = true;
		m_vecPrevImpactSpeed = m_vecMoveSpeed;
		return;
	}
	if(m_fHealth <= 0.0f){
		BlowUpCar(nil);
		return;
	}

	float impact = (m_vecMoveSpeed - m_vecPrevImpactSpeed).Magnitude() * 50.0f;
	if(impact < 6.0f)
		return;

	// A steep impact drives more of the aircraft into the ground, so it hurts more.
	float speed = m_vecPrevImpactSpeed.Magnitude() * 50.0f;
	float steep = speed > 1.0f ? Abs(m_vecPrevImpactSpeed.z) * 50.0f / speed : 1.0f;
	m_fHealth = Max(m_fHealth - (impact - 6.0f) * (10.0f + 14.0f * steep), 0.0f);

	// Fragment count and size scale with the energy the airframe just shed, and the
	// pieces leave along the pre-impact flight path with a random scatter.
	float energy = clamp((impact - 6.0f) / 45.0f, 0.0f, 1.0f);
	m_fImpactEnergy = energy;
	CVector impactPos = GetPosition() + GetForward() * 6.0f - GetUp() * 2.0f;
	SpawnBreakupDebris(impactPos, m_vecPrevImpactSpeed, energy, 4 + int32(energy * 32.0f));

	if(impact > 18.0f)
		TheCamera.CamShake(Min(0.5f, impact / 120.0f), impactPos.x, impactPos.y, impactPos.z);

	if(m_fHealth <= 0.0f)
		BlowUpCar(nil);
}

void
CPlane::ProcessEngineDamage(void)
{
	if(m_fHealth > 700.0f)
		return;
	// Below 350 the engines are on fire, which smokes much harder.
	bool burning = m_fHealth < 350.0f;
	uint32 now = CTimer::GetTimeInMilliseconds();
	if(now - m_nLastEngineFxTime < (burning ? 90u : 160u))
		return;
	m_nLastEngineFxTime = now;

	for(int32 i = 0; i < 4; i++)
		SpawnEngineDamageFx(GetMatrix() * vecAirlinerEngines[i], burning);
}

void
CPlane::ProcessWreck(void)
{
	// A dead airliner keeps falling under gravity and tumbling: the aero model and the
	// throttles are gone, and the collision system lays the hull on the ground.
	CPhysical::ProcessControl();
	m_nWreckFrames++;

	// A wreck five hundred metres away still burns, but its particles and cook-off
	// explosions are invisible and expensive; only the near wrecks keep the show.
	bool nearCamera = (GetPosition() - TheCamera.GetPosition()).MagnitudeSqr() < SQR(500.0f);

	if(nearCamera && m_nWreckFrames < 300){
		if(m_nWreckFrames % 2 == 0){
			CVector off(CGeneral::GetRandomNumberInRange(-1.0f, 1.0f),
			            CGeneral::GetRandomNumberInRange(-1.0f, 1.0f),
			            CGeneral::GetRandomNumberInRange(-1.0f, 1.0f));
			SpawnBreakupDebris(GetMatrix() * off, m_vecMoveSpeed, 0.25f, 1);
		}
		if(m_nWreckFrames % 4 == 0)
			SpawnEngineDamageFx(GetPosition(), true);
		// The fuel tanks cook off one after another down the fuselage. The fireballs
		// and smoke now live much longer, so space the cook-offs out: overlapping
		// clouds would only fight over the particle pool.
		if(m_nWreckFrames > 15 && m_nWreckFrames < 200 && m_nWreckFrames % 28 == 0 && !m_bDroneRain){
			CVector p = GetMatrix() * CVector(0.0f, 14.0f - m_nWreckFrames * 0.12f, -1.0f);
			SpawnFuelExplosionCloud(p, 0.45f);
			CExplosion::AddExplosion(nil, nil, EXPLOSION_ROCKET, p, 0);
		}
	}

	// The hull slams into the ground: one more break-up and a fireball.
	if(!m_bWreckHitGround){
		CColModel *col = GetColModel();
		bool found = false;
		float groundZ = CWorld::FindGroundZFor3DCoord(GetPosition().x, GetPosition().y, GetPosition().z + 1.0f, &found);
		if(col && found && GetPosition().z - groundZ + col->boundingBox.min.z < 0.6f){
			m_bWreckHitGround = true;
			if(nearCamera){
				CVector pos = GetPosition();
				SpawnFuelExplosionCloud(pos, 0.8f);
				SpawnBreakupDebris(pos, m_vecMoveSpeed, 0.8f, 24);
				CExplosion::AddExplosion(nil, nil, EXPLOSION_HELI, pos, 0);
			}
		}
	}
}

// There's a LOT of copy and paste in here. Maybe this could be refactored somehow
static void UpdateRouteSectorLists(CPlane *plane);

void
CPlane::ProcessControl(void)
{
	int i;
	CVector pos;

	if(CReplay::IsPlayingBack())
		return;

	// The drone reached its mark: break the airframe and run the extra blast
	// here, inside CWorld::Process, rather than from the weapon update phase.
	bool droneImpact = m_bDroneImpact != 0;
	if(m_bDroneImpact){
		m_bDroneImpact = false;
		m_bDroneStrike = false;
		m_bDroneBlowup = droneImpact;
		m_fImpactEnergy = 1.0f;
		RainDiagSetPhase("plane: drone blowup begin");
		BlowUpCar(nil);
		RainDiagSetPhase("plane: drone blowup done");
		m_bDroneBlowup = false;
		CDrone::LogStage("blowupcar returned");
		RainDiagSetPhase("plane: onimpact call");
		CDrone::OnDroneImpact(this, m_vecDroneImpactPos);
		RainDiagSetPhase("plane: onimpact returned");
		CDrone::LogStage("onimpact returned");
	}

	// CDrone moves this hull directly every frame; running the route, aero or
	// wreck branches here would teleport it back onto flight.dat or fight the
	// scripted dive.
	if(m_bDroneStrike)
		return;

	// Explosive damage only arms the bomb timer; the cars, bikes and boats process it,
	// planes never did, so a plane hit by a blast sat at zero health until it was flown.
	if(m_nDestructionStage == 0)
		ProcessDelayedExplosion();

	// A destroyed airframe always falls under its own physics, whatever its status says.
	// This has to come before the status test below: a wreck is STATUS_WRECKED, which is
	// not "under own power", so the scripted branch would otherwise warp the invisible
	// wreck back onto the flight path and carry the camera out of the world with it.
	if(m_nDestructionStage != 0){
		// Stepping out of the wreck calls RemoveDriver, which marks the hull abandoned.
		// A shattered airframe has to stay a wreck so the controller still clears the
		// invisible collision shell once the debris has settled.
		if(GetStatus() != STATUS_WRECKED)
			SetStatus(STATUS_WRECKED);
		UpdatePassengerList();
		ProcessWreck();
		if(droneImpact) CDrone::LogStage("processwreck returned");
		m_fSpeed = m_vecMoveSpeed.Magnitude();
		return;
	}

	// A plane flown by the player leaves the scripted flight path and moves under
	// the same physical/aerodynamic rules as the other player vehicles. A debug-spawned
	// airliner keeps that handling after the player steps out: the scripted airliner
	// branch below would otherwise warp it onto the flight path the moment it is abandoned.
	bool underOwnPower = GetStatus() == STATUS_PLAYER || GetStatus() == STATUS_PLAYER_REMOTE ||
	                     (m_bFreeFlight && GetStatus() == STATUS_ABANDONED);
	if(underOwnPower){
		UpdatePassengerList();
		if(m_nDestructionStage == 0){
			ProcessImpactDamage();
			if(m_nDestructionStage == 0){
				CPhysical::ProcessControl();
				SeaplaneFlyingControl(0.22f);
				ProcessEngineDamage();
				m_vecPrevImpactSpeed = m_vecMoveSpeed;
			}
		}
		if(m_nDestructionStage != 0)
			ProcessWreck();
		m_fSpeed = m_vecMoveSpeed.Magnitude();
		return;
	}

	if(GetModelIndex() == MI_AIRTRAIN){
		if(GetPosition().z > 100.0f)
			CPlaneTrails::RegisterPoint(GetPosition(), m_nPlaneId);
	}else if(GetModelIndex() == MI_DEADDODO)
		CPlaneBanners::RegisterPoint(GetPosition(), m_nPlaneId);

	// Explosion
	if(m_bHasBeenHit){
		// BUG: since this is all based on frames, you can skip the explosion processing when you go into the menu
		if(GetModelIndex() == MI_AIRTRAIN){
			int frm = CTimer::GetFrameCounter() - m_nFrameWhenHit;
			if(frm == 20){
				static int nFrameGen;
				CRGBA colors[8];

				CExplosion::AddExplosion(nil, FindPlayerPed(), EXPLOSION_HELI, GetMatrix() * CVector(0.0f, 0.0f, 0.0f), 0);

				colors[0] = CRGBA(0, 0, 0, 255);
				colors[1] = CRGBA(224, 230, 238, 255);
				colors[2] = CRGBA(224, 230, 238, 255);
				colors[3] = CRGBA(0, 0, 0, 255);
				colors[4] = CRGBA(224, 230, 238, 255);
				colors[5] = CRGBA(0, 0, 0, 255);
				colors[6] = CRGBA(0, 0, 0, 255);
				colors[7] = CRGBA(224, 230, 238, 255);

				CVector dir;
				for(i = 0; i < 40; i++){
					dir.x = CGeneral::GetRandomNumberInRange(-2.0f, 2.0f);
					dir.y = CGeneral::GetRandomNumberInRange(-2.0f, 2.0f);
					dir.z = CGeneral::GetRandomNumberInRange(0.0f, 2.0f);
					int rotSpeed = CGeneral::GetRandomNumberInRange(10, 30);
					if(CGeneral::GetRandomNumber() & 1)
						rotSpeed = -rotSpeed;
					int f = ++nFrameGen & 3;
					CParticle::AddParticle(PARTICLE_HELI_DEBRIS, GetMatrix() * CVector(0.0f, 0.0f, 0.0f), dir,
						nil, CGeneral::GetRandomNumberInRange(0.1f, 1.0f),
						colors[nFrameGen&7], rotSpeed, 0, f, 0);
				}
			}
			if(frm >= 40 && frm <= 80 && frm & 1){
				if(frm & 1){
					pos.x = ((CGeneral::GetRandomNumber() & 0x3F) - 32) * 0.2f;
					pos.z = ((CGeneral::GetRandomNumber() & 0x3F) - 32) * 0.2f;
					pos.y = frm - 40;
					pos = GetMatrix() * pos;
				}else{
					pos.x = ((CGeneral::GetRandomNumber() & 0x3F) - 32) * 0.2f;
					pos.z = ((CGeneral::GetRandomNumber() & 0x3F) - 32) * 0.2f;
					pos.y = 40 - frm;
					pos = GetMatrix() * pos;
				}
				CExplosion::AddExplosion(nil, FindPlayerPed(), EXPLOSION_HELI, pos, 0);
			}
			if(frm == 60)
				bRenderScorched = true;
			if(frm == 82){
				TheCamera.SetFadeColour(255, 255, 255);
				TheCamera.Fade(0.0f, FADE_OUT);
				TheCamera.ProcessFade();
				TheCamera.Fade(1.0f, FADE_IN);
				FlagToDestroyWhenNextProcessed();
			}
		}else{
			int frm = CTimer::GetFrameCounter() - m_nFrameWhenHit;
			if(frm == 20){
				static int nFrameGen;
				CRGBA colors[8];

				CExplosion::AddExplosion(nil, FindPlayerPed(), EXPLOSION_HELI, GetMatrix() * CVector(0.0f, 0.0f, 0.0f), 0);

				colors[0] = CRGBA(0, 0, 0, 255);
				colors[1] = CRGBA(224, 230, 238, 255);
				colors[2] = CRGBA(224, 230, 238, 255);
				colors[3] = CRGBA(0, 0, 0, 255);
				colors[4] = CRGBA(252, 66, 66, 255);
				colors[5] = CRGBA(0, 0, 0, 255);
				colors[6] = CRGBA(0, 0, 0, 255);
				colors[7] = CRGBA(252, 66, 66, 255);

				CVector dir;
				for(i = 0; i < 40; i++){
					dir.x = CGeneral::GetRandomNumberInRange(-2.0f, 2.0f);
					dir.y = CGeneral::GetRandomNumberInRange(-2.0f, 2.0f);
					dir.z = CGeneral::GetRandomNumberInRange(0.0f, 2.0f);
					int rotSpeed = CGeneral::GetRandomNumberInRange(30.0f, 20.0f);
					if(CGeneral::GetRandomNumber() & 1)
						rotSpeed = -rotSpeed;
					int f = ++nFrameGen & 3;
					CParticle::AddParticle(PARTICLE_HELI_DEBRIS, GetMatrix() * CVector(0.0f, 0.0f, 0.0f), dir,
						nil, CGeneral::GetRandomNumberInRange(0.1f, 1.0f),
						colors[nFrameGen&7], rotSpeed, 0, f, 0);
				}
			}
			if(frm >= 40 && frm <= 60 && frm & 1){
				if(frm & 1){
					pos.x = ((CGeneral::GetRandomNumber() & 0x3F) - 32) * 0.1f;
					pos.z = ((CGeneral::GetRandomNumber() & 0x3F) - 32) * 0.1f;
					pos.y = (frm - 40)*0.3f;
					pos = GetMatrix() * pos;
				}else{
					pos.x = ((CGeneral::GetRandomNumber() & 0x3F) - 32) * 0.1f;
					pos.z = ((CGeneral::GetRandomNumber() & 0x3F) - 32) * 0.1f;
					pos.y = (40 - frm)*0.3f;
					pos = GetMatrix() * pos;
				}
				CExplosion::AddExplosion(nil, FindPlayerPed(), EXPLOSION_HELI, pos, 0);
			}
			if(frm == 30)
				bRenderScorched = true;
			if(frm == 62){
				TheCamera.SetFadeColour(200, 200, 200);
				TheCamera.Fade(0.0f, FADE_OUT);
				TheCamera.ProcessFade();
				TheCamera.Fade(1.0f, FADE_IN);
				if(m_bIsDrugRunCesna){
					CesnaMissionStatus = CESNA_STATUS_DESTROYED;
					pDrugRunCesna = nil;
				}
				if(m_bIsDropOffCesna){
					DropOffCesnaMissionStatus = CESNA_STATUS_DESTROYED;
					pDropOffCesna = nil;
				}
				FlagToDestroyWhenNextProcessed();
			}
		}
	}

	// Update plane position and speed
	if(GetModelIndex() == MI_AIRTRAIN || !m_isFarAway || ((CTimer::GetFrameCounter() + m_randomSeed) & 7) == 0){
		if(GetModelIndex() == MI_AIRTRAIN){
			float pathPositionRear = PlanePathPosition[m_nPlaneId] - 30.0f;
			if(pathPositionRear < 0.0f)
				pathPositionRear += TotalLengthOfFlightPath;
			float pathPosition = pathPositionRear + 30.0f;

			float pitch = 0.0f;
			float distSinceTakeOff = pathPosition - TakeOffPoint;
			if(distSinceTakeOff <= 0.0f && distSinceTakeOff > -70.0f){
				// shortly before take off
				pitch = 1.0f - distSinceTakeOff/-70.0f;
			}else if(distSinceTakeOff >= 0.0f && distSinceTakeOff < 100.0f){
				// shortly after take off
				pitch = 1.0f - distSinceTakeOff/100.0f;
			}

			float distSinceLanding = pathPosition - LandingPoint;
			if(distSinceLanding <= 0.0f && distSinceLanding > -200.0f){
				// shortly before landing
				pitch = 1.0f - distSinceLanding/-200.0f;
			}else if(distSinceLanding >= 0.0f && distSinceLanding < 70.0f){
				// shortly after landing
				pitch = 1.0f - distSinceLanding/70.0f;
			}


			// Advance current node to appropriate position
			float pos1, pos2;
			int nextTrackNode = m_nCurPathNode + 1;
			pos1 = pPathNodes[m_nCurPathNode].t;
			if(nextTrackNode < NumPathNodes)
				pos2 = pPathNodes[nextTrackNode].t;
			else{
				nextTrackNode = 0;
				pos2 = TotalLengthOfFlightPath;
			}
			while(pathPositionRear < pos1 || pathPositionRear > pos2){
				m_nCurPathNode = (m_nCurPathNode+1) % NumPathNodes;
				nextTrackNode = m_nCurPathNode + 1;
				pos1 = pPathNodes[m_nCurPathNode].t;
				if(nextTrackNode < NumPathNodes)
					pos2 = pPathNodes[nextTrackNode].t;
				else{
					nextTrackNode = 0;
					pos2 = TotalLengthOfFlightPath;
				}
			}
			bool bothOnGround = pPathNodes[m_nCurPathNode].bOnGround && pPathNodes[nextTrackNode].bOnGround;
			if(PlanePathPosition[m_nPlaneId] >= LandingPoint && OldPlanePathPosition[m_nPlaneId] < LandingPoint)
				DMAudio.PlayOneShot(m_audioEntityId, SOUND_PLANE_ON_GROUND, 0.0f);
			float dist = pPathNodes[nextTrackNode].t - pPathNodes[m_nCurPathNode].t;
			if(dist < 0.0f)
				dist += TotalLengthOfFlightPath;
			float f = (pathPositionRear - pPathNodes[m_nCurPathNode].t)/dist;
			CVector posRear = (1.0f - f)*pPathNodes[m_nCurPathNode].p + f*pPathNodes[nextTrackNode].p;

			// Same for the front
			float pathPositionFront = pathPositionRear + 60.0f;
			if(pathPositionFront > TotalLengthOfFlightPath)
				pathPositionFront -= TotalLengthOfFlightPath;
			int curPathNodeFront = m_nCurPathNode;
			int nextPathNodeFront = curPathNodeFront + 1;
			pos1 = pPathNodes[curPathNodeFront].t;
			if(nextPathNodeFront < NumPathNodes)
				pos2 = pPathNodes[nextPathNodeFront].t;
			else{
				nextPathNodeFront = 0;
				pos2 = TotalLengthOfFlightPath;
			}
			while(pathPositionFront < pos1 || pathPositionFront > pos2){
				curPathNodeFront = (curPathNodeFront+1) % NumPathNodes;
				nextPathNodeFront = curPathNodeFront + 1;
				pos1 = pPathNodes[curPathNodeFront].t;
				if(nextPathNodeFront < NumPathNodes)
					pos2 = pPathNodes[nextPathNodeFront].t;
				else{
					nextPathNodeFront = 0;
					pos2 = TotalLengthOfFlightPath;
				}
			}
			dist = pPathNodes[nextPathNodeFront].t - pPathNodes[curPathNodeFront].t;
			if(dist < 0.0f)
				dist += TotalLengthOfFlightPath;
			f = (pathPositionFront - pPathNodes[curPathNodeFront].t)/dist;
			CVector posFront = (1.0f - f)*pPathNodes[curPathNodeFront].p + f*pPathNodes[nextPathNodeFront].p;

			// And for another point 60 units in front of the plane, used to calculate roll
			float pathPositionFront2 = pathPositionFront + 60.0f;
			if(pathPositionFront2 > TotalLengthOfFlightPath)
				pathPositionFront2 -= TotalLengthOfFlightPath;
			int curPathNodeFront2 = m_nCurPathNode;
			int nextPathNodeFront2 = curPathNodeFront2 + 1;
			pos1 = pPathNodes[curPathNodeFront2].t;
			if(nextPathNodeFront2 < NumPathNodes)
				pos2 = pPathNodes[nextPathNodeFront2].t;
			else{
				nextPathNodeFront2 = 0;
				pos2 = TotalLengthOfFlightPath;
			}
			while(pathPositionFront2 < pos1 || pathPositionFront2 > pos2){
				curPathNodeFront2 = (curPathNodeFront2+1) % NumPathNodes;
				nextPathNodeFront2 = curPathNodeFront2 + 1;
				pos1 = pPathNodes[curPathNodeFront2].t;
				if(nextPathNodeFront2 < NumPathNodes)
					pos2 = pPathNodes[nextPathNodeFront2].t;
				else{
					nextPathNodeFront2 = 0;
					pos2 = TotalLengthOfFlightPath;
				}
			}
			dist = pPathNodes[nextPathNodeFront2].t - pPathNodes[curPathNodeFront2].t;
			if(dist < 0.0f)
				dist += TotalLengthOfFlightPath;
			f = (pathPositionFront2 - pPathNodes[curPathNodeFront2].t)/dist;
			CVector posFront2 = (1.0f - f)*pPathNodes[curPathNodeFront2].p + f*pPathNodes[nextPathNodeFront2].p;

			// Now set matrix
			GetMatrix().SetTranslateOnly((posRear + posFront) / 2.0f);
			GetMatrix().GetPosition().z += 4.3f;
			CVector fwd = posFront - posRear;
			fwd.Normalise();
			if(pitch != 0.0f){
				fwd.z += 0.4f*pitch;
				fwd.Normalise();
			}
			CVector fwd2 = posFront2 - posRear;
			fwd2.Normalise();
			CVector roll = CrossProduct(fwd, fwd2);
			CVector right = CrossProduct(fwd, CVector(0.0f, 0.0f, 1.0f));
			if(!bothOnGround)
				right.z += 3.0f*roll.z;
			right.Normalise();
			CVector up = CrossProduct(right, fwd);
			GetMatrix().GetRight() = right;
			GetMatrix().GetUp() = up;
			GetMatrix().GetForward() = fwd;
			// Set speed
			m_vecMoveSpeed = fwd*PlanePathSpeed[m_nPlaneId]/60.0f;
			m_fSpeed = PlanePathSpeed[m_nPlaneId]/60.0f;
			m_vecTurnSpeed = CVector(0.0f, 0.0f, 0.0f);

			m_isFarAway = !((posFront - TheCamera.GetPosition()).MagnitudeSqr2D() < sq(300.0f));

			// The scripted flight path teleports the airframe every frame, so its sector
			// entries have to follow by hand: ProcessShift never runs for it because the
			// branch marks it as safely placed. Rebuilding them only when the covered
			// sector range changes keeps the list churn at a fraction of the old cost.
			UpdateRouteSectorLists(this);
			// Engine smoke from a flight five kilometres away is invisible, but still
			// costs particles every few frames; skip it while the plane is far away.
			if(!m_isFarAway)
				ProcessEngineDamage();
		}else{
			float planePathPosition;
			float totalLengthOfFlightPath;
			CPlaneNode *pathNodes;
			float planePathSpeed;
			int numPathNodes;

			if(GetModelIndex() == MI_CHOPPER){
				planePathPosition = PlanePath3Position[m_nPlaneId];
				totalLengthOfFlightPath = TotalLengthOfFlightPath3;
				pathNodes = pPath3Nodes;
				planePathSpeed = PlanePath3Speed[m_nPlaneId];
				numPathNodes = NumPath3Nodes;
			}else{
				planePathPosition = PlanePath2Position[m_nPlaneId];
				totalLengthOfFlightPath = TotalLengthOfFlightPath2;
				pathNodes = pPath2Nodes;
				planePathSpeed = PlanePath2Speed[m_nPlaneId];
				numPathNodes = NumPath2Nodes;
			}

			// Advance current node to appropriate position
			float pathPositionRear = planePathPosition - 10.0f;
			if(pathPositionRear < 0.0f)
				pathPositionRear += totalLengthOfFlightPath;
			float pos1, pos2;
			int nextTrackNode = m_nCurPathNode + 1;
			pos1 = pathNodes[m_nCurPathNode].t;
			if(nextTrackNode < numPathNodes)
				pos2 = pathNodes[nextTrackNode].t;
			else{
				nextTrackNode = 0;
				pos2 = totalLengthOfFlightPath;
			}
			while(pathPositionRear < pos1 || pathPositionRear > pos2){
				m_nCurPathNode = (m_nCurPathNode+1) % numPathNodes;
				nextTrackNode = m_nCurPathNode + 1;
				pos1 = pathNodes[m_nCurPathNode].t;
				if(nextTrackNode < numPathNodes)
					pos2 = pathNodes[nextTrackNode].t;
				else{
					nextTrackNode = 0;
					pos2 = totalLengthOfFlightPath;
				}
			}
			float dist = pathNodes[nextTrackNode].t - pathNodes[m_nCurPathNode].t;
			if(dist < 0.0f)
				dist += totalLengthOfFlightPath;
			float f = (pathPositionRear - pathNodes[m_nCurPathNode].t)/dist;
			CVector posRear = (1.0f - f)*pathNodes[m_nCurPathNode].p + f*pathNodes[nextTrackNode].p;

			// Same for the front
			float pathPositionFront = pathPositionRear + 20.0f;
			if(pathPositionFront > totalLengthOfFlightPath)
				pathPositionFront -= totalLengthOfFlightPath;
			int curPathNodeFront = m_nCurPathNode;
			int nextPathNodeFront = curPathNodeFront + 1;
			pos1 = pathNodes[curPathNodeFront].t;
			if(nextPathNodeFront < numPathNodes)
				pos2 = pathNodes[nextPathNodeFront].t;
			else{
				nextPathNodeFront = 0;
				pos2 = totalLengthOfFlightPath;
			}
			while(pathPositionFront < pos1 || pathPositionFront > pos2){
				curPathNodeFront = (curPathNodeFront+1) % numPathNodes;
				nextPathNodeFront = curPathNodeFront + 1;
				pos1 = pathNodes[curPathNodeFront].t;
				if(nextPathNodeFront < numPathNodes)
					pos2 = pathNodes[nextPathNodeFront].t;
				else{
					nextPathNodeFront = 0;
					pos2 = totalLengthOfFlightPath;
				}
			}
			dist = pathNodes[nextPathNodeFront].t - pathNodes[curPathNodeFront].t;
			if(dist < 0.0f)
				dist += totalLengthOfFlightPath;
			f = (pathPositionFront - pathNodes[curPathNodeFront].t)/dist;
			CVector posFront = (1.0f - f)*pathNodes[curPathNodeFront].p + f*pathNodes[nextPathNodeFront].p;

			// And for another point 30 units in front of the plane, used to calculate roll
			float pathPositionFront2 = pathPositionFront + 30.0f;
			if(pathPositionFront2 > totalLengthOfFlightPath)
				pathPositionFront2 -= totalLengthOfFlightPath;
			int curPathNodeFront2 = m_nCurPathNode;
			int nextPathNodeFront2 = curPathNodeFront2 + 1;
			pos1 = pathNodes[curPathNodeFront2].t;
			if(nextPathNodeFront2 < numPathNodes)
				pos2 = pathNodes[nextPathNodeFront2].t;
			else{
				nextPathNodeFront2 = 0;
				pos2 = totalLengthOfFlightPath;
			}
			while(pathPositionFront2 < pos1 || pathPositionFront2 > pos2){
				curPathNodeFront2 = (curPathNodeFront2+1) % numPathNodes;
				nextPathNodeFront2 = curPathNodeFront2 + 1;
				pos1 = pathNodes[curPathNodeFront2].t;
				if(nextPathNodeFront2 < numPathNodes)
					pos2 = pathNodes[nextPathNodeFront2].t;
				else{
					nextPathNodeFront2 = 0;
					pos2 = totalLengthOfFlightPath;
				}
			}
			dist = pathNodes[nextPathNodeFront2].t - pathNodes[curPathNodeFront2].t;
			if(dist < 0.0f)
				dist += totalLengthOfFlightPath;
			f = (pathPositionFront2 - pathNodes[curPathNodeFront2].t)/dist;
			CVector posFront2 = (1.0f - f)*pathNodes[curPathNodeFront2].p + f*pathNodes[nextPathNodeFront2].p;

			// Now set matrix
			GetMatrix().SetTranslateOnly((posRear + posFront) / 2.0f);
			GetMatrix().GetPosition().z += 1.0f;
			CVector fwd = posFront - posRear;
			fwd.Normalise();
			CVector fwd2 = posFront2 - posRear;
			fwd2.Normalise();
			CVector roll = CrossProduct(fwd, fwd2);
			CVector right = CrossProduct(fwd, CVector(0.0f, 0.0f, 1.0f));
			right.z += 3.0f*roll.z;
			right.Normalise();
			CVector up = CrossProduct(right, fwd);
			GetMatrix().GetRight() = right;
			GetMatrix().GetUp() = up;
			GetMatrix().GetForward() = fwd;

			// Set speed
			m_vecMoveSpeed = fwd*planePathSpeed/60.0f;
			m_fSpeed = planePathSpeed/60.0f;
			m_vecTurnSpeed = CVector(0.0f, 0.0f, 0.0f);

			m_isFarAway = !((posFront - TheCamera.GetPosition()).MagnitudeSqr2D() < sq(300.0f));
		}
	}

	bIsInSafePosition = true;
	GetMatrix().UpdateRW();
	UpdateRwFrame();

	// Handle streaming and such
	CVehicleModelInfo *mi = (CVehicleModelInfo*)CModelInfo::GetModelInfo(GetModelIndex());
	// The scheduled flights keep the real hull at every distance. The shipped
	// airtrain_vlo stand-in is untextured (it shows up white) and its simplified
	// silhouette does not line up with the collision hull, so a distant flight was
	// both ugly and awkward to hit; keeping the clump also keeps its texture and
	// model references resident.
	if(m_isFarAway && GetModelIndex() != MI_AIRTRAIN){
		// Switch to LOD model
		if(m_rwObject && RwObjectGetType(m_rwObject) == rpCLUMP){
			DeleteRwObject();
			if(mi->m_planeLodId != -1){
				PUSH_MEMID(MEMID_WORLD);
				m_rwObject = CModelInfo::GetModelInfo(mi->m_planeLodId)->CreateInstance();
				POP_MEMID();
				if(m_rwObject)
					m_matrix.AttachRW(RwFrameGetMatrix(RpAtomicGetFrame((RpAtomic*)m_rwObject)));
			}
		}
	}else if(CStreaming::HasModelLoaded(GetModelIndex())){
		if(m_rwObject && RwObjectGetType(m_rwObject) == rpATOMIC){
			// Get rid of LOD model
			m_matrix.Detach();
			if(m_rwObject){	// useless check
				if(RwObjectGetType(m_rwObject) == rpATOMIC){	// useless check
					RwFrame *f = RpAtomicGetFrame((RpAtomic*)m_rwObject);
					RpAtomicDestroy((RpAtomic*)m_rwObject);
					RwFrameDestroy(f);
				}
				m_rwObject = nil;
			}
		}
		// Set high detail model
		if(m_rwObject == nil){
			int id = GetModelIndex();
			m_modelIndex = -1;
			SetModelIndex(id);
		}
	}else{
		CStreaming::RequestModel(GetModelIndex(), STREAMFLAGS_DEPENDENCY);
	}
}

void
CPlane::PreRender(void)
{
	// A shattered airframe has no electrical system left: registering the wing and tail
	// coronas would leave the lights hanging in the air where the hull used to be.
	if(m_nDestructionStage != 0)
		return;

	CVehicleModelInfo *mi = (CVehicleModelInfo*)CModelInfo::GetModelInfo(GetModelIndex());

	CVector lookVector = GetPosition() - TheCamera.GetPosition();
	float camDist = lookVector.Magnitude();
	// Wing and tail coronas only reach a few hundred metres. A scheduled flight spends
	// most of its time far outside that range, so its light registration is skipped
	// instead of running three coronal updates per plane for nothing.
	if(camDist > 600.0f)
		return;
	if(camDist != 0.0f)
		lookVector *= 1.0f/camDist;
	else
		lookVector = CVector(1.0f, 0.0f, 0.0f);
	float behindness = DotProduct(lookVector, GetForward());

	// Wing lights
	if(behindness < 0.0f){
		// in front of plane
		CVector lightPos = mi->m_positions[PLANE_POS_LIGHT_RIGHT];
		CVector lightR = GetMatrix() * lightPos;
		CVector lightL = lightR;
		lightL -= GetRight()*2.0f*lightPos.x;

		float intensity = -0.6f*behindness + 0.4f;
		float size = 1.0f - behindness;

		if(behindness < -0.9f && camDist < 50.0f){
			// directly in front
			CCoronas::RegisterCorona((uintptr)this + 10, 255*intensity, 255*intensity, 255*intensity, 255,
				lightL, size, 240.0f,
				CCoronas::TYPE_NORMAL, CCoronas::FLARE_HEADLIGHTS, CCoronas::REFLECTION_ON,
				CCoronas::LOSCHECK_OFF, CCoronas::STREAK_ON, 0.0f);
			CCoronas::RegisterCorona((uintptr)this + 11, 255*intensity, 255*intensity, 255*intensity, 255,
				lightR, size, 240.0f,
				CCoronas::TYPE_NORMAL, CCoronas::FLARE_HEADLIGHTS, CCoronas::REFLECTION_ON,
				CCoronas::LOSCHECK_OFF, CCoronas::STREAK_ON, 0.0f);
		}else{
			CCoronas::RegisterCorona((uintptr)this + 10, 255*intensity, 255*intensity, 255*intensity, 255,
				lightL, size, 240.0f,
				CCoronas::TYPE_NORMAL, CCoronas::FLARE_NONE, CCoronas::REFLECTION_ON,
				CCoronas::LOSCHECK_OFF, CCoronas::STREAK_ON, 0.0f);
			CCoronas::RegisterCorona((uintptr)this + 11, 255*intensity, 255*intensity, 255*intensity, 255,
				lightR, size, 240.0f,
				CCoronas::TYPE_NORMAL, CCoronas::FLARE_NONE, CCoronas::REFLECTION_ON,
				CCoronas::LOSCHECK_OFF, CCoronas::STREAK_ON, 0.0f);
		}
	}

	// Tail light
	if(CTimer::GetTimeInMilliseconds() & 0x200){
		CVector pos = GetMatrix() * mi->m_positions[PLANE_POS_LIGHT_TAIL];

		CCoronas::RegisterCorona((uintptr)this + 12, 255, 0, 0, 255,
			pos, 1.0f, 120.0f,
			CCoronas::TYPE_NORMAL, CCoronas::FLARE_NONE, CCoronas::REFLECTION_ON,
			CCoronas::LOSCHECK_OFF, CCoronas::STREAK_ON, 0.0f);
	}

#ifdef CPLANE_ROTORS
	CMatrix mat;
	CVector pos;
	m_fRotorRotation += 3.14f/6.5f;
	if(m_fRotorRotation > 6.28f)
		m_fRotorRotation -= 6.28f;

	if(m_aPlaneNodes[PLANE_TOPROTOR]){
		mat.Attach(RwFrameGetMatrix(m_aPlaneNodes[PLANE_TOPROTOR]));
		pos = mat.GetPosition();
		mat.SetRotateZ(m_fRotorRotation);
		mat.Translate(pos);
		mat.UpdateRW();
	}
	if(m_aPlaneNodes[PLANE_BACKROTOR]){
		mat.Attach(RwFrameGetMatrix(m_aPlaneNodes[PLANE_BACKROTOR]));
		pos = mat.GetPosition();
		mat.SetRotateX(m_fRotorRotation);
		mat.Translate(pos);
		mat.UpdateRW();
	}
#endif
}

void
CPlane::Render(void)
{
	// Once the airframe is gone the hull is drawn as flying fragments instead. The
	// entity is still alive as the wreck's collision and camera carrier.
	if(!CCutsceneMgr::IsRunning() && m_nDestructionStage == 0)
		CEntity::Render();
}

#define CRUISE_SPEED (50.0f)
#define TAXI_SPEED (5.0f)
#define ROUTE_RESPAWN_DELAY_MS 3000
// The scheduled airliner loop runs five times faster than the vanilla timing. Speeding up
// only the cruise leg would leave the landing roll and taxi at their old duration, so the
// seven flights would queue up on the runway; scaling the whole loop keeps the spacing.
#define ROUTE_SPEED_MULT (5.0f)

static uint32 ms_nRouteRespawnAt[NUM_ROUTE_PLANES];

// The scripted flights are teleported every frame, but their sector entries only need
// rebuilding when the range of sectors the airframe covers actually changes. Seven
// RemoveAndAdd calls every frame was pure churn: at cruise speed a flight crosses a
// sector boundary only a few times per second.
static CPlane *ms_apRouteSectorPlane[NUM_ROUTE_PLANES];
static int32 ms_aRouteSectorMinX[NUM_ROUTE_PLANES];
static int32 ms_aRouteSectorMaxX[NUM_ROUTE_PLANES];
static int32 ms_aRouteSectorMinY[NUM_ROUTE_PLANES];
static int32 ms_aRouteSectorMaxY[NUM_ROUTE_PLANES];

static void
UpdateRouteSectorLists(CPlane *plane)
{
	int32 id = plane->m_nPlaneId;
	if(id < 0 || id >= NUM_ROUTE_PLANES){
		plane->RemoveAndAdd();
		return;
	}
	CRect bounds = plane->GetBoundRect();
	int32 minX = CWorld::GetSectorIndexX(bounds.left);
	int32 maxX = CWorld::GetSectorIndexX(bounds.right);
	int32 minY = CWorld::GetSectorIndexY(bounds.top);
	int32 maxY = CWorld::GetSectorIndexY(bounds.bottom);
	if(ms_apRouteSectorPlane[id] == plane &&
	   minX == ms_aRouteSectorMinX[id] && maxX == ms_aRouteSectorMaxX[id] &&
	   minY == ms_aRouteSectorMinY[id] && maxY == ms_aRouteSectorMaxY[id])
		return;
	plane->RemoveAndAdd();
	ms_apRouteSectorPlane[id] = plane;
	ms_aRouteSectorMinX[id] = minX;
	ms_aRouteSectorMaxX[id] = maxX;
	ms_aRouteSectorMinY[id] = minY;
	ms_aRouteSectorMaxY[id] = maxY;
}

static void
SpawnRoutePlane(int32 slot)
{
	CPlane *plane = new CPlane(MI_AIRTRAIN, PERMANENT_VEHICLE);
	plane->GetMatrix().SetTranslate(0.0f, 0.0f, 0.0f);
	plane->SetStatus(STATUS_ABANDONED);
	plane->bIsLocked = true;
	// The route airliners are real vehicles: they have to live in the sector lists
	// (not the big-building list) and use collision so bullets, rockets and blasts
	// can find them and so they break up like any other airframe.
	plane->bUsesCollision = true;
	plane->bIsBIGBuilding = false;
	plane->m_bRouteFlight = true;
	plane->m_nPlaneId = slot;
	plane->m_nCurPathNode = 0;
	ms_apRouteSectorPlane[slot] = nil;	// force the sector lists to be rebuilt for this hull
	CWorld::Add(plane);
}

void
CPlane::InitPlanes(void)
{
	int i;

	CesnaMissionStatus = CESNA_STATUS_NONE;

	// Jumbo
	if(pPathNodes == nil){
		pPathNodes = LoadPath("data\\paths\\flight.dat", NumPathNodes, TotalLengthOfFlightPath, true);

		// Figure out which nodes are on ground
		for(i = 0; i < NumPathNodes; i++){
			if(pPathNodes[i].p.z < 14.0f){
				pPathNodes[i].p.z = 14.0f;
				pPathNodes[i].bOnGround = true;
			}else
				pPathNodes[i].bOnGround = false;
		}

		// Find lading and takeoff points
		LandingPoint = -1.0f;
		TakeOffPoint = -1.0f;
		bool lastOnGround = pPathNodes[NumPathNodes-1].bOnGround;
		for(i = 0; i < NumPathNodes; i++){
			if(pPathNodes[i].bOnGround && !lastOnGround)
				LandingPoint = pPathNodes[i].t;
			else if(!pPathNodes[i].bOnGround && lastOnGround)
				TakeOffPoint = pPathNodes[i].t;
			lastOnGround = pPathNodes[i].bOnGround;
		}

		// Animation
		float time = 0.0f;
		float position = 0.0f;
		// Start on ground with slow speed
		aPlaneLineBits[0].type = 1;
		aPlaneLineBits[0].time = time;
		aPlaneLineBits[0].position = position;
		aPlaneLineBits[0].speed = TAXI_SPEED;
		aPlaneLineBits[0].acceleration = 0.0f;
		float dist = (TakeOffPoint-500.0f) - position;
		time += dist/TAXI_SPEED;
		position += dist;

		// Accelerate to take off
		aPlaneLineBits[1].type = 2;
		aPlaneLineBits[1].time = time;
		aPlaneLineBits[1].position = position;
		aPlaneLineBits[1].speed = TAXI_SPEED;
		aPlaneLineBits[1].acceleration = 618.75f/500.0f;
		time += 500.0f/((CRUISE_SPEED+TAXI_SPEED)/2.0f);
		position += 500.0f;

		// Fly at cruise speed
		aPlaneLineBits[2].type = 1;
		aPlaneLineBits[2].time = time;
		aPlaneLineBits[2].position = position;
		aPlaneLineBits[2].speed = CRUISE_SPEED;
		aPlaneLineBits[2].acceleration = 0.0f;
		dist = LandingPoint - TakeOffPoint;
		time += dist/CRUISE_SPEED;
		position += dist;

		// Brake after landing
		aPlaneLineBits[3].type = 2;
		aPlaneLineBits[3].time = time;
		aPlaneLineBits[3].position = position;
		aPlaneLineBits[3].speed = CRUISE_SPEED;
		aPlaneLineBits[3].acceleration = -618.75f/500.0f;
		time += 500.0f/((CRUISE_SPEED+TAXI_SPEED)/2.0f);
		position += 500.0f;

		// Taxi
		aPlaneLineBits[4].type = 1;
		aPlaneLineBits[4].time = time;
		aPlaneLineBits[4].position = position;
		aPlaneLineBits[4].speed = TAXI_SPEED;
		aPlaneLineBits[4].acceleration = 0.0f;
		time += (TotalLengthOfFlightPath - position)/TAXI_SPEED;

		// end
		aPlaneLineBits[5].time = time;
		TotalDurationOfFlightPath = time;
	}

	// Dodo
	if(pPath2Nodes == nil){
		pPath2Nodes = LoadPath("data\\paths\\flight2.dat", NumPath2Nodes, TotalLengthOfFlightPath2, true);
		TotalDurationOfFlightPath2 = TotalLengthOfFlightPath2/CRUISE_SPEED;
	}

	// Heli
	if(pPath3Nodes == nil){
		pPath3Nodes = LoadPath("data\\paths\\flight3.dat", NumPath3Nodes, TotalLengthOfFlightPath3, false);
		TotalDurationOfFlightPath3 = TotalLengthOfFlightPath3/CRUISE_SPEED;
	}

	CStreaming::LoadAllRequestedModels(false);
	CStreaming::RequestModel(MI_AIRTRAIN, 0);
	CStreaming::LoadAllRequestedModels(false);

	// Seven scheduled flights share the same loop, evenly spaced in time.
	for(i = 0; i < NUM_ROUTE_PLANES; i++){
		ms_nRouteRespawnAt[i] = 0;
		SpawnRoutePlane(i);
	}
}

void
CPlane::Shutdown(void)
{
	delete[] pPathNodes;
	delete[] pPath2Nodes;
	delete[] pPath3Nodes;
	delete[] pPath4Nodes;
	pPathNodes = nil;
	pPath2Nodes = nil;
	pPath3Nodes = nil;
	pPath4Nodes = nil;
}

CPlaneNode*
CPlane::LoadPath(char const *filename, int32 &numNodes, float &totalLength, bool loop)
{
	int bp, lp;
	int i;

	CFileMgr::LoadFile(filename, work_buff, sizeof(work_buff), "r");
	*gString = '\0';
	for(bp = 0, lp = 0; work_buff[bp] != '\n'; bp++, lp++)
		gString[lp] = work_buff[bp];
	bp++;
	gString[lp] = '\0';
	sscanf(gString, "%d", &numNodes);
	CPlaneNode *nodes = new CPlaneNode[numNodes];

	for(i = 0; i < numNodes; i++){
		for(lp = 0; work_buff[bp] != '\n' && work_buff[bp] != '\0'; bp++, lp++)
			gString[lp] = work_buff[bp];
		bp++;
		// BUG: game doesn't terminate string
		gString[lp] = '\0';
		sscanf(gString, "%f %f %f", &nodes[i].p.x, &nodes[i].p.y, &nodes[i].p.z);
	}

	// Calculate length of segments and path
	totalLength = 0.0f;
	for(i = 0; i < numNodes; i++){
		nodes[i].t = totalLength;
		float l = (nodes[(i+1) % numNodes].p - nodes[i].p).Magnitude2D();
		if(!loop && i == numNodes-1)
			l = 0.0f;
		totalLength += l;
	}

	return nodes;
}

int32 LastTimeInPlane, LastTimeNotInPlane;
bool bCesnasActivated;
bool bHelisActivated;

void
CPlane::UpdatePlanes(void)
{
	int i, j;
	uint32 time;
	float t, deltaT;

	if(CReplay::IsPlayingBack())
		return;

	// Jumbo jets
	time = CTimer::GetTimeInMilliseconds();

	// The schedule period shrinks with the speed, and the seven flights keep their
	// even one-seventh offsets inside the shorter loop.
	uint32 cycle = uint32(0x80000 / ROUTE_SPEED_MULT);
	if(cycle < NUM_ROUTE_PLANES)
		cycle = NUM_ROUTE_PLANES;

	for(i = 0; i < NUM_ROUTE_PLANES; i++){
		uint32 tick = (time % cycle + (uint32)i * (cycle / NUM_ROUTE_PLANES)) % cycle;
		t = TotalDurationOfFlightPath * (float)tick / cycle;
		// find current frame
		for(j = 0; t > aPlaneLineBits[j+1].time; j++);

		OldPlanePathPosition[i] = PlanePathPosition[i];
		deltaT = t - aPlaneLineBits[j].time;
		switch(aPlaneLineBits[j].type){
		case 0:	// standing still
			PlanePathPosition[i] = aPlaneLineBits[j].position;
			PlanePathSpeed[i] = 0.0f;
			break;
		case 1:	// moving with constant speed
			PlanePathPosition[i] = aPlaneLineBits[j].position + aPlaneLineBits[j].speed*deltaT;
			PlanePathSpeed[i] = (TotalDurationOfFlightPath*1000.0f/0x80000) * aPlaneLineBits[j].speed;
			break;
		case 2:	// accelerating/braking
			PlanePathPosition[i] = aPlaneLineBits[j].position + (aPlaneLineBits[j].speed + aPlaneLineBits[j].acceleration*deltaT)*deltaT;
			PlanePathSpeed[i] = (TotalDurationOfFlightPath*1000.0f/0x80000)*aPlaneLineBits[j].speed + 2.0f*aPlaneLineBits[j].acceleration*deltaT;
			break;
		}
		PlanePathSpeed[i] *= ROUTE_SPEED_MULT;
	}

	time = CTimer::GetTimeInMilliseconds();

	t = TotalDurationOfFlightPath2/0x80000;
	PlanePath2Position[0] = CRUISE_SPEED * (time & 0x7FFFF)*t;
	PlanePath2Position[1] = CRUISE_SPEED * ((time + 0x80000/5) & 0x7FFFF)*t;
	PlanePath2Position[2] = CRUISE_SPEED * ((time + 0x80000/5*2) & 0x7FFFF)*t;
	PlanePath2Position[3] = CRUISE_SPEED * ((time + 0x80000/5*3) & 0x7FFFF)*t;
	PlanePath2Position[4] = CRUISE_SPEED * ((time + 0x80000/5*4) & 0x7FFFF)*t;
	PlanePath2Speed[0] = CRUISE_SPEED*t;
	PlanePath2Speed[1] = CRUISE_SPEED*t;
	PlanePath2Speed[2] = CRUISE_SPEED*t;
	PlanePath2Speed[3] = CRUISE_SPEED*t;
	PlanePath2Speed[4] = CRUISE_SPEED*t;

	t = TotalDurationOfFlightPath3/0x80000;
	PlanePath3Position[0] = CRUISE_SPEED * (time & 0x7FFFF)*t;
	PlanePath3Position[1] = CRUISE_SPEED * ((time + 0x80000/4) & 0x7FFFF)*t;
	PlanePath3Position[2] = CRUISE_SPEED * ((time + 0x80000/4*2) & 0x7FFFF)*t;
	PlanePath3Position[3] = CRUISE_SPEED * ((time + 0x80000/4*3) & 0x7FFFF)*t;
	PlanePath3Speed[0] = CRUISE_SPEED*t;
	PlanePath3Speed[1] = CRUISE_SPEED*t;
	PlanePath3Speed[2] = CRUISE_SPEED*t;
	PlanePath3Speed[3] = CRUISE_SPEED*t;

	if(FindPlayerVehicle() && (FindPlayerVehicle()->GetVehicleAppearance() == VEHICLE_APPEARANCE_HELI ||
	                           FindPlayerVehicle()->GetVehicleAppearance() == VEHICLE_APPEARANCE_PLANE))
		LastTimeInPlane = CTimer::GetTimeInMilliseconds();
	else
		LastTimeNotInPlane = CTimer::GetTimeInMilliseconds();

	if(CTimer::GetTimeInMilliseconds() - LastTimeNotInPlane > 10000){
		if(!bCesnasActivated){
			if(CStreaming::HasModelLoaded(MI_DEADDODO)){
				for(i = 0; i < 5; i++){
					CPlane *plane = new CPlane(MI_DEADDODO, PERMANENT_VEHICLE);
					plane->GetMatrix().SetTranslate(0.0f, 0.0f, 0.0f);
					plane->SetStatus(STATUS_ABANDONED);
					plane->bIsLocked = true;
					plane->m_nPlaneId = i;
					plane->m_nCurPathNode = 0;
					plane->m_bTempPlane = true;
					CWorld::Add(plane);
				}
				bCesnasActivated = true;
			}else
				CStreaming::RequestModel(MI_DEADDODO, 0);
		}

		if(!bHelisActivated){
			if(CStreaming::HasModelLoaded(MI_CHOPPER)){
				for(i = 0; i < 4; i++){
					CPlane *plane = new CPlane(MI_CHOPPER, PERMANENT_VEHICLE);
					plane->GetMatrix().SetTranslate(0.0f, 0.0f, 0.0f);
					plane->SetStatus(STATUS_ABANDONED);
					plane->bIsLocked = true;
					plane->m_nPlaneId = i;
					plane->m_nCurPathNode = 0;
					plane->m_bTempPlane = true;
					CWorld::Add(plane);
				}
				bHelisActivated = true;
			}else
				CStreaming::RequestModel(MI_CHOPPER, 0);
		}
	}else if(CTimer::GetTimeInMilliseconds() - LastTimeInPlane > 10000)
		RemoveTemporaryPlanes();

	// Keep the seven scheduled flights in the air. A destroyed (or otherwise
	// missing) hull leaves its slot empty for a few seconds so the explosion and
	// debris can play out, then a fresh airliner is spawned on the same schedule.
	{
		bool alive[NUM_ROUTE_PLANES] = {};
		uint32 now = CTimer::GetTimeInMilliseconds();
		int32 slot = CPools::GetVehiclePool()->GetSize();
		while(--slot >= 0){
			CPlane *plane = (CPlane*)CPools::GetVehiclePool()->GetSlot(slot);
			if(plane && plane->IsPlane() && plane->GetModelIndex() == MI_AIRTRAIN &&
			   plane->m_bRouteFlight && plane->m_nPlaneId >= 0 && plane->m_nPlaneId < NUM_ROUTE_PLANES &&
			   plane->GetStatus() != STATUS_WRECKED && plane->m_nDestructionStage == 0)
				alive[plane->m_nPlaneId] = true;
		}
		for(i = 0; i < NUM_ROUTE_PLANES; i++){
			if(alive[i]){
				ms_nRouteRespawnAt[i] = 0;
			}else if(ms_nRouteRespawnAt[i] == 0){
				ms_nRouteRespawnAt[i] = now + ROUTE_RESPAWN_DELAY_MS;
			}else if((int32)(now - ms_nRouteRespawnAt[i]) >= 0){
				if(!CStreaming::HasModelLoaded(MI_AIRTRAIN)){
					CStreaming::RequestModel(MI_AIRTRAIN, 0);
					CStreaming::LoadAllRequestedModels(false);
				}
				if(CStreaming::HasModelLoaded(MI_AIRTRAIN))
					SpawnRoutePlane(i);
				ms_nRouteRespawnAt[i] = now + ROUTE_RESPAWN_DELAY_MS;
			}
		}
	}
}

void
CPlane::RemoveTemporaryPlanes(void)
{
	int i;
	if(!bHelisActivated && !bCesnasActivated)
		return;

	i = CPools::GetVehiclePool()->GetSize();
	while(--i >= 0){
		CPlane *plane = (CPlane*)CPools::GetVehiclePool()->GetSlot(i);
		if(plane && plane->IsPlane() && plane->m_bTempPlane){
			CWorld::Remove(plane);
			delete plane;
		}
	}
	bCesnasActivated = false;
	bHelisActivated = false;
}

bool
CPlane::TestRocketCollision(CVector *rocketPos)
{
	int i;

	i = CPools::GetVehiclePool()->GetSize();
	while(--i >= 0){
		CPlane *plane = (CPlane*)CPools::GetVehiclePool()->GetSlot(i);
		// The route airliners take real damage now (they are sector entities with
		// collision), so rockets reach them through the normal blast path. Only the
		// scripted Dodo still needs this proximity trigger.
		if(plane && plane->GetModelIndex() == MI_DEADDODO &&
		   !plane->m_bHasBeenHit && (*rocketPos - plane->GetPosition()).Magnitude() < 25.0f){
			plane->m_nFrameWhenHit = CTimer::GetFrameCounter();
			plane->m_bHasBeenHit = true;
			CWorld::Players[CWorld::PlayerInFocus].m_pPed->m_pWanted->RegisterCrime_Immediately(CRIME_DESTROYED_CESSNA,
				plane->GetPosition(), i+1983, false);
			return true;
		}
	}
	return false;
}

// unused
// BUG: not in CPlane in the game
void
CPlane::CreateIncomingCesna(void)
{
	if(CesnaMissionStatus == CESNA_STATUS_FLYING){
		CWorld::Remove(pDrugRunCesna);
		delete pDrugRunCesna;
		pDrugRunCesna = nil;
	}
	pDrugRunCesna = new CPlane(MI_DEADDODO, PERMANENT_VEHICLE);
	pDrugRunCesna->GetMatrix().SetTranslate(0.0f, 0.0f, 0.0f);
	pDrugRunCesna->SetStatus(STATUS_ABANDONED);
	pDrugRunCesna->bIsLocked = true;
	pDrugRunCesna->m_nPlaneId = 0;
	pDrugRunCesna->m_nCurPathNode = 0;
	pDrugRunCesna->m_bIsDrugRunCesna = true;
	CWorld::Add(pDrugRunCesna);

        CesnaMissionStatus = CESNA_STATUS_FLYING;
        CesnaMissionStartTime = CTimer::GetTimeInMilliseconds();
        printf("CPlane::CreateIncomingCesna(void)\n");
}

// unused
void
CPlane::CreateDropOffCesna(void)
{
	if(DropOffCesnaMissionStatus == CESNA_STATUS_FLYING){
		CWorld::Remove(pDropOffCesna);
		delete pDropOffCesna;
		pDropOffCesna = nil;
	}
	pDropOffCesna = new CPlane(MI_DEADDODO, PERMANENT_VEHICLE);
	pDropOffCesna->GetMatrix().SetTranslate(0.0f, 0.0f, 0.0f);
	pDropOffCesna->SetStatus(STATUS_ABANDONED);
	pDropOffCesna->bIsLocked = true;
	pDropOffCesna->m_nPlaneId = 0;
	pDropOffCesna->m_nCurPathNode = 0;
	pDropOffCesna->m_bIsDropOffCesna = true;
	CWorld::Add(pDropOffCesna);

        DropOffCesnaMissionStatus = CESNA_STATUS_FLYING;
        DropOffCesnaMissionStartTime = CTimer::GetTimeInMilliseconds();
        printf("CPlane::CreateDropOffCesna(void)\n");
}

// all unused
const CVector CPlane::FindDrugPlaneCoordinates(void) { return pDrugRunCesna->GetPosition(); }
const CVector CPlane::FindDropOffCesnaCoordinates(void) { return pDropOffCesna->GetPosition(); }
bool CPlane::HasCesnaLanded(void) { return CesnaMissionStatus == CESNA_STATUS_LANDED; }
bool CPlane::HasCesnaBeenDestroyed(void) { return CesnaMissionStatus == CESNA_STATUS_DESTROYED; }
bool CPlane::HasDropOffCesnaBeenShotDown(void) { return DropOffCesnaMissionStatus == CESNA_STATUS_DESTROYED; }

void
CPlane::Load(void)
{
	RemoveTemporaryPlanes();
}

void
CPlane::Save(void)
{
	RemoveTemporaryPlanes();
}
