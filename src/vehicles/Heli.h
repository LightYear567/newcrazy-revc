#pragma once

#include "Vehicle.h"

class CObject;

enum eHeliNodes
{
	HELI_CHASSIS = 1,
	HELI_TOPROTOR,
	HELI_BACKROTOR,
	HELI_TAIL,
	HELI_TOPKNOT,
	HELI_SKID_LEFT,
	HELI_SKID_RIGHT,
	NUM_HELI_NODES
};

enum
{
	HELI_RANDOM0,
	HELI_RANDOM1,
	HELI_RANDOM2,
	HELI_RANDOM3,
	HELI_RANDOM4,
	HELI_APACHE,
	HELI_SCRIPT,
	HELI_CATALINA,	// TODO 2 in VC
	NUM_HELIS
};

const int32 NUM_RANDOM_HELIS = 5;

enum
{
	HELI_TYPE_RANDOM,
	HELI_TYPE_SCRIPT,
	HELI_TYPE_CATALINA,
	HELI_TYPE_APACHE,
};

enum eApacheManeuver
{
	APACHE_MANEUVER_ORBIT,
	APACHE_MANEUVER_DIVE,
	APACHE_MANEUVER_PULLUP,
	APACHE_MANEUVER_HOVER,
	APACHE_MANEUVER_TURN180,
};


class CHeli : public CVehicle
{
public:
	RwFrame *m_aHeliNodes[NUM_HELI_NODES];
	int8 m_heliStatus;
	float m_fSearchLightX;
	float m_fSearchLightY;
	uint32 m_nExplosionTimer;
	uint32 m_nHeliNextSmoke;
	bool m_bHeliBurning;
	float m_fRotation;
	float m_fAngularSpeed;
	float m_fTargetZ;
	float m_fSearchLightIntensity;
	int8 m_nHeliId;
	int8 m_heliType;
	int8 m_pathState;
	int8 m_numSwat;
	uint8 m_aSwatState[4];
	float m_aSearchLightHistoryX[10];
	float m_aSearchLightHistoryY[10];
	uint32 m_nSearchLightTimer;
	uint32 m_nShootTimer;
	uint32 m_nLastShotTime;
	uint32 m_nLastmissleTime = CTimer::GetTimeInMilliseconds();
	uint32 m_nGunShotTime;
	uint32 m_nBulletDamage;
	float m_fRotorRotation;
	float m_fHeliDustZ[8];
	uint32 m_nPoliceShoutTimer;
	float m_fTargetOffset;
	bool m_bTestRight;

	// Apache attack helicopter state. All timers are wall-clock milliseconds so the
	// burst/cooldown and missile budget stay the same at any frame rate.
	uint32 m_nApacheGunBurstStart;
	uint32 m_nApacheGunCooldownEnd;
	uint32 m_nApacheNextGunShot;
	uint32 m_nApacheNextMissile;
	uint32 m_nApacheNextLosCheck;
	uint32 m_nApacheNextJink;
	uint32 m_nApacheGroundCheck;
	uint32 m_nApacheManeuverEnd;
	uint32 m_nApacheNextManeuver;
	uint32 m_nApacheNextBomb;
	uint32 m_nApacheMissileResupplyTime;
	int16 m_nApacheMissilesLeft;
	int8 m_apacheManeuver;
	int8 m_apacheTurnDir;
	bool m_bApacheLos;
	float m_fApacheOrbitAngle;
	float m_fApacheOrbitDir;
	float m_fApacheTargetZ;
	float m_fApacheGroundZ;
	float m_fApacheStandoff;

	static CHeli *pHelis[NUM_HELIS];
	static int16 NumRandomHelis;
	static uint32 TestForNewRandomHelisTimer;
	static uint32 ApacheRespawnTime;
	static bool CatalinaHeliOn;
	static bool CatalinaHasBeenShotDown;
	static bool ScriptHeliOn;

	CHeli(int32 id, uint8 CreatedBy);

	// from CEntity
	void SetModelIndex(uint32 id);
	void ProcessControl(void);
	void PreRender(void);
	void Render(void);

	void ProcessApacheControl(void);
	void StartShotDownCrash(uint32 fuseMs);
	bool FireApacheRocket(CVector target);
	void PreRenderAlways(void);
	CObject *SpawnFlyingComponent(int32 component);
	CVector FindSwatPositionRelativeToHeli(int n);
	bool SendDownSwat(void);

	static void InitHelis(void);
	static CHeli *GenerateHeli(bool catalina); // out of class in III PC and later because of SecuROM
	static CHeli *GenerateApache(void);
	static void UpdateHelis(void);
	static void SpecialHeliPreRender(void);
	static bool TestRocketCollision(CVector *coors);
	static bool TestBulletCollision(CVector *line0, CVector *line1, CVector *bulletPos, int32 damage);
	static bool TestSniperCollision(CVector *line0, CVector *line1);

	static void StartCatalinaFlyBy(void); // out of class in III PC and later because of SecuROM
	static void RemoveCatalinaHeli(void);
	static CHeli *FindPointerToCatalinasHeli(void);
	static void CatalinaTakeOff(void);
	static void MakeCatalinaHeliFlyAway(void);
	static bool HasCatalinaBeenShotDown(void);

	static void ActivateHeli(bool activate);
};
