#pragma once

#include "common.h"

// Cartoon material row drawn straight into the world.
//
// Eight spheres in one floating row: glass, cotton cloth, four steels with
// increasing roughness, one gold and one copper. No pedestals, no base, no
// textures, no entities. The fill shader branches on the per-object material:
//   * toon metals use a hard procedural environment (sky/horizon/ground) whose
//     horizon width and specular sharpness follow roughness;
//   * glass is alpha blended in a second pass with a Fresnel rim;
//   * cotton uses a soft ramp plus a procedural weave, no hard specular.
// Tunables live in the "Toon" debug menu and are applied on the next frame.
struct SToonTuning
{
	int32 enabled;
	int32 bands;			// cotton ramp steps, 1..8
	float bandSoftness;		// cotton ramp edge, 0 = hard, 0.49 = nearly smooth
	float shadowTint;		// how far the shadow side is pushed toward shadowColor
	float specStrength;
	float specPower;
	float rimStrength;
	float rimPower;
	float ambient;
	float outlineWidth;		// world-space extrusion, metres
	int32 outline;
	int32 trackSun;			// 1: follow DirectionalLightDirectionForFrame
	float lightYaw;			// degrees, used when trackSun == 0
	float lightPitch;		// degrees above the horizon
	float glassOpacity;		// 0..1, glass body alpha
	float clothWeave;		// 0..1, weave contrast
	float metalRoughBias;	// 0..1, 0.5 = preset roughness, >0.5 rougher
	float envStrength;		// metal environment reflection gain
	float rowHeight;		// metres above the highest ground sample
	float rowSpacing;		// metres between sphere centres
	float ballScale;		// sphere radius in metres
	int32 comicBands;
	float comicSoftness;
};

extern SToonTuning ToonTuning;

class CToonShade3D
{
public:
	static void Process(void);
	static void Render(void);
	static void Shutdown(void);

	static void PlaceGalleryAtPlayer(void);
	static void PlaceGalleryInFrontOfCamera(float dist);
	static void RemoveGallery(void);
	static void ResetTuning(void);

	static bool HasGallery(void);
	static int32 GetObjectCount(void);
	static int32 GetDrawCalls(void);
};
