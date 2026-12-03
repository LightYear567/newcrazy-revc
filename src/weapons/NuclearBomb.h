#pragma once

#include "common.h"

class CEntity;
class CPed;

class CNuclearBomb
{
public:
	static void Initialise();
	static void Shutdown();
	static void Spawn(const CVector &pos);
	static void Update();
	static void Render();
	static void DrawHud();
	static void DebugDetonate();
	static void DebugClear();
	// Fling the player to NUCLEAR_LAUNCH_HEIGHT_M. Called from the nuclear
	// branch of CDestruction3D::OnExplosion so the real warhead and the
	// automated blast take both go through the same force path.
	static void LaunchPlayer(const CVector &blastPos);
	static bool IsLaunched(const CEntity *entity);
	static bool ProtectsPlayer(const CPed *ped);
};
