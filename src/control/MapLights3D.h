#pragma once

#include "common.h"

// Whole-map night light layer.
//
// Every static 2dfx light in the map is collected while the IPLs are loaded
// (see CFileLoader::LoadObjectInstance), then drawn as one instanced additive
// pass. The engine's own corona pool only holds NUMCORONAS entries and culls
// by each effect's short drawDist, so from an aircraft the city loses every
// street lamp. This layer keeps all of them, is strong enough to read as a
// light point at 1000 m, and costs a handful of draw calls.
enum eMapDistrict
{
	MAPDISTRICT_URBAN,
	MAPDISTRICT_BEACH,
	MAPDISTRICT_DOWNTOWN,
	MAPDISTRICT_SLUM,
	MAPDISTRICT_RICH,
	MAPDISTRICT_INDUSTRIAL,
};

class MapLights3D
{
public:
	static void Reset(void);
	static void AddMapObject(int32 modelId, const RwMatrix &xform);
	static void Render(void);
	// Explicit camera view for the planar reflection pass. altitude is the
	// real camera height; the mirrored camera sits below the water.
	static void RenderFrom(const CVector &camPos, const CVector &camRight,
	                       const CVector &camUp, const CVector &camFwd, float altitude);
	static void Shutdown(void);

	static int32 GetTotalLights(void);
	static int32 GetVisibleLights(void);
	static int32 GetDrawCalls(void);

	// True when this lamp is one of the deliberately broken/flickering ones,
	// so the engine's steady corona does not contradict the animated layer.
	static bool SuppressCorona(const CVector &pos);

	// District of a world position, used by the fog tint. Cached per frame.
	static int32 GetDistrictAt(const CVector &pos);
};
