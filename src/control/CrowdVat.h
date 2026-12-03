#pragma once

#include "common.h"

// Baked vertex animation for the beach crowd.
//
// The crowd used to be drawn as camera-facing billboards captured from a real
// ped. That reads as a sprite the moment the player looks along the boardwalk
// or down from a helicopter, so the crowd is moving to real geometry.
//
// Skinning ten thousand peds on the CPU is impossible, and a per-instance bone
// palette is too much constant data (24 bones x 48 B x 10,000 = 11.5 MB per
// frame), so the animation is baked into a texture instead: every model gets one
// VAT holding its model-space vertex positions for N frames, and the vertex
// shader samples two frames and lerps between them. Instances only carry a world
// matrix plus a time, 56 B each.
//
// The bake runs once, on the models the crowd actually uses, and produces:
//   positions/normals/uvs  bind pose, shared by every instance of that model
//   indices                split into one range per material
//   frames                 numFrames * numVerts * 4 half floats (RGBA16F)

// 24 = 12 swimwear + 12 civilian models. The GPU side allocates two instance
// buckets per model, so this also sets the maximum draw-call count of the crowd.
#define CROWDVAT_MAX_MODELS	24
#define CROWDVAT_MAX_MESHES	8
// 60 Hz sampling: at 30 Hz the linear blend between frames is visible as a
// slight stutter, and the crowd read as "fake walking" even though every sample
// is a real skinned pose. 70 frames of a 1.17 s loop costs ~4.5 MB total.
#define CROWDVAT_FPS		60
#define CROWDVAT_MIN_FRAMES	8
#define CROWDVAT_MAX_FRAMES	128

// Diagnostics for the 3D crowd go to reVC-beach-event.log, not stdout: the game
// is normally started without -console, so printf alone is invisible and every
// failure looked identical from the outside.
void CrowdLog(const char *fmt, ...);

struct SCrowdVatMesh
{
	int32 firstIndex;
	int32 numIndices;
	int32 material;
};

struct SCrowdVatModel
{
	int32	modelId;
	int32	numVerts;
	int32	numFrames;
	float	duration;		// seconds of one animation loop
	bool	baked;

	float	*positions;		// numVerts * 3, bind pose, model space
	float	*normals;		// numVerts * 3
	float	*uvs;			// numVerts * 2
	uint16	*indices;		// numIndices
	int32	numIndices;
	int32	numMeshes;
	SCrowdVatMesh meshes[CROWDVAT_MAX_MESHES];

	uint16	*frames;		// walk: numFrames * numVerts * 4 halves

	// A second clip for the ~70% of the crowd that is standing still. Feeding
	// them the walk cycle was the other half of "fake walking": they shuffled on
	// the spot instead of standing.
	uint16	*idleFrames;
	int32	idleNumFrames;
	float	idleDuration;

	// The diffuse texture of each mesh range. The renderer needs it because a
	// ped's skin texture lives in its own TXD. The bake takes its own reference
	// (released in ReleaseModel) so streaming can unload the TXD and the crowd
	// still has a valid texture to draw with.
	void	*textures[CROWDVAT_MAX_MESHES];

	// True when any of those textures carries an alpha channel. Ped textures use
	// it to cut hair and clothing edges out of a quad, so drawing them opaque
	// makes whole polygons look missing.
	bool	alphaTest;
};

class CrowdVat
{
public:
	// Bakes every model in the list. Returns the number of models baked; models
	// whose assets are not resident are skipped and reported, they can be baked
	// again by a later call.
	static int32 Bake(const int32 *modelIds, int32 numModels);

	// Bakes one slot if it is not baked yet. The crowd streams its models in one
	// at a time, so the caller drives this from the same tick that captures the
	// atlas, one model per tick, instead of stalling on the whole set at once.
	static bool BakeSlot(int32 slot, int32 modelId);

	// Releases everything. Safe to call twice.
	static void Shutdown(void);

	static int32 GetNumModels(void) { return ms_nModels; }
	static SCrowdVatModel *GetModel(int32 slot);
	static uint32 GetBytes(void);
	static void LogSummary(void);

private:
	static bool BakeOne(int32 slot, int32 modelId);
	static void ReleaseModel(SCrowdVatModel &m);

	static int32 ms_nModels;
	static SCrowdVatModel ms_aModels[CROWDVAT_MAX_MODELS];
};
