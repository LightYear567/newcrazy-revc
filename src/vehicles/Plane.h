#pragma once

#include "Vehicle.h"

// The scripted flight schedule supports this many airliners; they share the
// same flight path, evenly offset in time, and a destroyed one is respawned.
#define NUM_ROUTE_PLANES 7

enum ePlaneNodes
{
#ifdef CPLANE_ROTORS
	// for heli
	PLANE_TOPROTOR,
	PLANE_BACKROTOR,
#endif
	PLANE_WHEEL_FRONT = 2,
	PLANE_WHEEL_READ,
	NUM_PLANE_NODES
};

struct CPlaneNode
{
	CVector p;	// position
	float t;	// xy-distance from start on path
	bool bOnGround;	// i.e. not flying
};

struct CPlaneInterpolationLine
{
	uint8 type;
	float time;	// when does this keyframe start
	// initial values at start of frame
	float position;
	float speed;
	float acceleration;
};

class CPlane : public CVehicle
{
public:
#ifdef CPLANE_ROTORS
	RwFrame *m_aPlaneNodes[NUM_PLANE_NODES];
	float m_fRotorRotation;
#endif
	int16 m_nPlaneId;
	int16 m_isFarAway;
	int16 m_nCurPathNode;
	float m_fSpeed;
	uint32 m_nFrameWhenHit;
	bool m_bHasBeenHit;
	bool m_bIsDrugRunCesna;
	bool m_bIsDropOffCesna;
	bool m_bTempPlane;

	// Durability: impacts damage the airframe, the engines smoke and then burn, and at
	// zero health the aircraft breaks up and becomes a falling wreck.
	CVector m_vecPrevImpactSpeed;
	float m_fImpactEnergy;
	uint32 m_nLastEngineFxTime;
	uint32 m_nWreckFrames;
	uint8 m_nDestructionStage;
	uint8 m_bImpactInitialised;
	uint8 m_bWreckHitGround;
	// Spawned by the debug menu: never joins the scripted airliner flight path, so
	// leaving it parked or jumping out keeps it where it is instead of teleporting away.
	uint8 m_bFreeFlight;
	// One of the scripted route airliners; only these are tracked and respawned.
	uint8 m_bRouteFlight;
	// CDrone flies this hull on a scripted dive onto a designated point; the
	// route, free-flight and wreck branches must leave it alone until impact.
	uint8 m_bDroneStrike;
	// Set by CDrone on the frame the hull reaches the mark; ProcessControl then
	// breaks the airframe and runs the blast inside the normal world update.
	uint8 m_bDroneImpact;
	// BlowUpCar reads this to use a reduced fuel cloud/fragment count for the
	// drone impact; normal route-plane crashes keep the full show.
	uint8 m_bDroneBlowup;
	// Ten drones hit at once in drone rain; each hull uses a lighter break-up
	// and leaves no long-lived wreck, or the burn fields stack into a stall.
	uint8 m_bDroneRain;
	CVector m_vecDroneImpactPos;

	CPlane(int32 id, uint8 CreatedBy);
	~CPlane(void);

	// The stock airliner collision model is a chain of spheres down the fuselage
	// only: nothing reaches past x = 3.9 while the wings span to x = 16.6, so the
	// wings used to pass straight through buildings. Called while the collision
	// model is being loaded so every airliner shares the same extended volumes.
	static void AddWingCollision(CColModel &model);

	// from CEntity
	void SetModelIndex(uint32 id);
	void DeleteRwObject(void);
	void ProcessControl(void);
	void BlowUpCar(CEntity *ent);
	void ProcessImpactDamage(void);
	void ProcessEngineDamage(void);
	void ProcessWreck(void);
	void PreRender(void);
	void Render(void);
	void FlagToDestroyWhenNextProcessed() { bRemoveFromWorld = true; }

	static void InitPlanes(void);
	static void Shutdown(void);
	static CPlaneNode *LoadPath(char const *filename, int32 &numNodes, float &totalLength, bool loop);
	static void RemoveTemporaryPlanes(void);
	static void UpdatePlanes(void);
	static bool TestRocketCollision(CVector *rocketPos);
	static void CreateIncomingCesna(void);
	static void CreateDropOffCesna(void);
	static const CVector FindDrugPlaneCoordinates(void);
	static const CVector FindDropOffCesnaCoordinates(void);
	static bool HasCesnaLanded(void);
	static bool HasCesnaBeenDestroyed(void);
	static bool HasDropOffCesnaBeenShotDown(void);
	static void Load(void);
	static void Save(void);
};

extern float LandingPoint;
extern float TakeOffPoint;
extern float PlanePathPosition[NUM_ROUTE_PLANES];
