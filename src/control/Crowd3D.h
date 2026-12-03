#pragma once

#include "common.h"

// Instanced D3D9 renderer for the beach crowd's baked 3D figures.
//
// Two vertex streams: stream 0 is the bind-pose mesh (shared by every instance
// of a model), stream 1 is 56 bytes of per-instance data. The vertex shader
// samples the VAT twice and lerps, so the crowd animates at 30 fps from a
// texture instead of skinning ten thousand peds on the CPU.
//
// Not thread safe; all calls belong on the render thread, between BeginFrame and
// Flush.
class Crowd3D
{
public:
	// Builds the shaders and the vertex declaration. Returns false when the
	// device cannot do vs_3_0 with vertex texture fetch, in which case the caller
	// keeps using the old billboard path.
	static bool Init(void);
	static bool IsReady(void);
	static void Shutdown(void);

	static void BeginFrame(void);
	// anim: 0 = walk, 1 = stand (falls back to walk when a model has no idle).
	static void Add(int32 modelSlot, const CVector &pos, float heading, float scale,
		float time, int32 anim = 0, float tilt = 0.0f);
	// Uploads the accumulated instances and draws them. Returns the instance
	// count that was actually submitted.
	static int32 Flush(void);

	static int32 GetDrawCalls(void);
};
