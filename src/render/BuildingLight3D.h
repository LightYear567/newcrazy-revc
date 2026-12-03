#pragma once

namespace rw { struct Atomic; namespace d3d9 { struct InstanceDataHeader; } }

// Dynamic daylight for the prelit static map geometry.
//
// Buildings, roads and props in VC carry baked prelight and no vertex normals,
// so the engine never applies the sun's directional light to them; the baked
// shadows stay visible on walls that the current sun is actually hitting.
// This module derives a flat face normal per pixel from the world-position
// derivatives and adds the real directional sun during the day, while fading
// the prelight out. At night the mix returns to the exact original formula
// (prelight + ambient, no directional), so the night look is untouched.
//
// It sits in front of the world pipe, so it also covers the Neo lightmap
// branch's non-dual materials. Dual-texture atomics are left to that branch.
class BuildingLight3D
{
public:
	// Called from CustomPipes init; compiles the shaders ahead of the first frame.
	static void Init(void);
	static void Shutdown(void);
	// Called once per frame before the main world pass; refreshes one shadow tile.
	static void BeginFrame(void);
	// Returns true when the atomic was drawn by this module.
	static bool Render(rw::Atomic *atomic, rw::d3d9::InstanceDataHeader *header, bool lightmapPassActive);
	static bool IsActive(void);
};
