#pragma once

// Custom water surface renderer. See Water3D.cpp.
//
// CWaterLevel still owns all water visibility, sector culling and alpha
// blending. This module only replaces how the surface batches are shaded:
// procedural ripples, a Fresnel-weighted reflection of the current frame and
// a sun/moon specular highlight.

class Water3D
{
public:
	static bool IsActive(void);
	// Installs a sampleable D24S8 texture as the camera z-buffer. Must run
	// before RwCameraClear so the clear and the whole scene write into it.
	static void PrepareDepth(void);
	// Renders the sky and the static world from the camera mirrored about the
	// water plane into the reflection texture. Runs right before the main
	// scene, after the render list was built for the real camera.
	static void RenderPlanarReflection(void);
	static void BeginFrame(void);
	static void SetWaterLevel(float z);
	// Near-field geometric waves: 32 m sectors inside this square band are
	// drawn as 17x17 grids with a vertex-shader swell instead of flat quads.
	static bool IsInWavyBand(float x, float y);
	static void SetSectorGridColor(const RwRGBA &color);
	static void DrawSectorGrid(float x, float y, float z);
	// Legacy name kept for the unused CPU wavy sector path.
	static void DrawWavy(float x, float y, float z);
	static void DrawFlat(const RwIm3DVertex *verts, int32 numVerts,
	                     const uint16 *indices, int32 numIndices);
	static void Shutdown(void);
};
