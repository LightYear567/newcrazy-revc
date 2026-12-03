#pragma once

namespace rw { struct Camera; }

// Procedural stylised cloud sheet. CClouds keeps owning the sky layer and the
// moon/stars/rainbow; this module replaces the old camera-facing cloud
// billboards with a world-anchored cloud field drawn by a full-screen shader.
class Clouds3D
{
public:
	static void Init(void);
	static void Shutdown(void);
	// Draws into the currently bound render target of the main camera.
	static bool Render(void);
	// Same shader against an arbitrary camera (used by the water mirror pass).
	static bool RenderForCamera(rw::Camera *cam);
	static bool IsActive(void);
	// True only when the user explicitly asked for the old sprite clouds with
	// -noclouds3d. A failed new pass never falls back to the rotating sprites.
	static bool IsDisabled(void);
};
