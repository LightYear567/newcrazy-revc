#pragma once

class CVehicle;

// Cuts an aircraft's own render mesh into rigid surface chunks when it breaks up
// and flies those chunks on the airframe's momentum. Fragments are plain triangle
// data drawn with Im3D, so no entity, RwGeometry or RpAtomic is ever allocated.
class CFragmentDebris
{
public:
	enum {
		MAX_FRAGMENTS = 384,
		HUNTER_FRAGMENT_COUNT = 100	// the gunship bursts into this many chunks
	};

	// requestedCells > 0 asks for that many pieces; 0 sizes the break-up from the hit energy.
	// append keeps the live debris and adds the new pieces; lowPoly caps the
	// triangles per piece for the ten-hull rain barrage.
	static void Shatter(CVehicle *veh, CVector blastPos, float energy, int32 requestedCells = 0,
	                    bool lightFire = false, bool append = false, bool lowPoly = false);
	// Pin the bulk of the current debris cloud to a target surface (90%), leave
	// the rest flying with a reduced vertical launch, and keep a few burning.
	static void EmbedAtTarget(const CVector &surfacePos, const CVector &surfaceNormal, float spread = 6.0f, int32 maxBurning = 12);
	static void Update(void);
	static void Render(void);
	static void Clear(void);
	static bool IsActive(void);
	static int32 GetNumFragments(void);
};
