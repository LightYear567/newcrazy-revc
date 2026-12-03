#pragma once

#include "common.h"

class CNuclearBombFX
{
public:
	static void Initialise();
	static void Shutdown();
	static void Spawn(const CVector &pos);
	static void Update();
	static void Render();
	static void DrawFlash();
	static int32 GetActiveCount();
	static float GetRemainingSeconds();
	// Radius of the expanding shockwave ring, in metres, at the given age. The damage
	// pass follows the drawn ring instead of keeping its own curve, so the two can
	// never drift apart.
	static float GetBlastRadius(float ageSeconds);
	static float GetMaxBlastRadius();
	// Age at which the drawn ring reaches `radius`, in seconds. The player push
	// follows the same ring, so the impulse lands on the frame the visible
	// shockwave passes the ped instead of on a separate clock.
	static float GetBlastAgeForRadius(float radius);
	// The procedural cloud raster the fireball is drawn with. Exposed so the
	// destruction module's collapse smoke can be the same kind of cloud instead
	// of a second copy of the noise; the texture is owned here and created on
	// first use, so this is safe to call before Initialise.
	static RwTexture *GetSmokeTexture();
};
