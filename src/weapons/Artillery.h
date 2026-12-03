#pragma once

#include "common.h"

class CEntity;
class CProjectile;

// Camera-designated artillery barrage: rocket-model shells rain straight down
// from a kilometre up into a 100 m circle around the marked point at 50 m/s.
// A round is twenty seconds of continuous shelling; its centre is marked when
// the round starts and never moves. Nothing starts automatically.
class CArtillery
{
public:
	static void Initialise();
	static void Shutdown();
	static void Update();

	// Camera-centre ray mark, exactly like the drone; a successful mark starts
	// one twenty-second barrage centred on the hit point.
	static bool Designate();

	// Debug menu helpers.
	static void DebugFireNow();
	static void DebugImpactFX();
	// Starts a round on a known world point, for the automated barrage test.
	static void DebugBarrageAt(const CVector &center);

	// Screen-bottom countdown, drawn from CHud::Draw next to the drone HUD.
	static void DrawHud();

private:
	enum
	{
		ARTILLERY_MAX_SHELLS = 200,
		ARTILLERY_ROUND_DURATION_MS = 20000,
		ARTILLERY_SPAWN_INTERVAL_MS = 500,
		ARTILLERY_CLEANUP_MS = 60000,
	};

	struct Shell
	{
		CEntity *m_pProjectile;	// registered reference, nulled if the world drops it
		float m_fImpactZ;
		uint32 m_nSpawnTime;
		uint32 m_nImpactTime;
		uint32 m_nNextSmokeTime;
		CVector m_vecPrevSmokePos;
	};

	static void StartRound(uint32 now);
	static void StartRoundAt(const CVector &center, uint32 now);
	static bool SpawnShell(uint32 now);
	static void UpdateShells(uint32 now);
	static void UpdateHud(uint32 now);
	static void DestroyHudTexture();
	static void RemoveShell(Shell &shell, bool explode);
	static void SpawnImpactFX(const CVector &pos);
	static void ClearShells();

	static Shell ms_aShells[ARTILLERY_MAX_SHELLS];
	static CVector ms_vecCenter;
	static uint32 ms_nRoundStartTime;
	static uint32 ms_nNextShellTime;
	static bool ms_bRoundActive;
	static bool ms_bDebugOneShot;

	static RwTexture *ms_pHudTexture;
	static int32 ms_nHudTextureWidth;
	static int32 ms_nHudTextureHeight;
	static int32 ms_nHudLastSeconds;
};
