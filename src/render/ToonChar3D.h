#pragma once

#include "common.h"

// Skinned-free toon character drawn straight into the world.
//
// The mesh comes from data/toonchar/lumine.tcm, exported from the Blender scene
// by build/export_lumine.py: a non-indexed triangle soup with a split shading
// normal and a position-welded outline normal per vertex, split into one
// submesh per source material. Textures are the original Genshin atlases
// (diffuse + ILM lightmap + face SDF), decoded with WIC at first use.
//
// Shading follows the Blender node groups the model shipped with:
//   * toon   - half-lambert through a two-tone ramp, ILM.g as ambient occlusion,
//              ILM.r masks the specular, view fresnel supplies the rim light;
//   * skin   - same ramp, shallower shadow and a warm shadow tint;
//   * hair   - deeper shadow, broad sheen plus a sharp highlight;
//   * face   - shaded by the angle between the model's forward axis and the
//              sun instead of the vertex normal, which is what keeps the nose
//              and cheeks from picking up blotchy self-shadow;
//   * flat   - unlit decals (eyes, brows, mouth): the atlas already bakes the
//              shading, so they only take a light tint;
//   * eye    - iris with a small specular glint.
//
// The outline pass re-draws the same buffer extruded along the welded normal
// with front faces culled; the extrusion scales with view distance so the line
// keeps a constant screen width.
struct SToonCharTuning
{
	int32 enabled;
	int32 outline;
	float outlineWidth;		// hull width in metres at 1 m from the camera
	float shadowSoft;		// ramp edge half-width, 0.02 hard ... 0.5 soft
	float ambient;			// sky fill gain
	float rimStrength;
	float rimPower;
	float specStrength;
	float specPower;
	float faceShade;		// face shadow depth, 0 = no shadow
	float faceSoft;			// face terminator softness
	float scale;
	float yaw;			// extra yaw in degrees, on top of the facing angle
	int32 trackSun;			// 1: follow DirectionalLightDirectionForFrame
	float lightYaw;
	float lightPitch;
	int32 blobShadow;
	float blobOpacity;
	float idleBob;			// metres of breathing bob, 0 disables it
	float keyGain;			// exposure on the sun colour, 1 = neutral
	float hairTintR;		// the hair atlas is white, so its colour comes from
	float hairTintG;		// these three gains (applied after shading)
	float hairTintB;
	// Appended rather than slotted in next to shadowSoft: this struct is
	// initialised positionally, so a field inserted in the middle silently
	// shifts every value below it. That is how the whole character once turned
	// black (keyGain ended up 0). Keep new fields at the end, and add the
	// matching initialiser in ToonChar3D.cpp and in ResetTuning().
	int32 bands;			// sun ramp quantisation steps, 1 = pure two-tone
	float faceTintR;		// face shadow tint. The shadow used to be a plain
	float faceTintG;		// desaturating multiply, which pushed the skin toward
	float faceTintB;		// grey-purple; this keeps it a clean warm skin
	float nightLimit;		// 0..1, floor on how warm skin has to stay. A
					// moonlit sky drags B above R and every lit skin texel
					// turns lavender; this blends toward a warm grey of the
					// same luminance. 0 is off, 1 forces the full warm floor
	float hairMetal;		// metallic sheen strength on the hair (0..2)
	float hairMetalPower;		// edge hardness of that sheen (4..512): larger
					// is a narrower stripe, 8 is a plain ramp
};

extern SToonCharTuning ToonCharTuning;

class CToonChar3D
{
public:
	static void Process(void);
	static void Render(void);
	static void Shutdown(void);

	static void PlaceAtPlayer(void);
	static void PlaceInFrontOfCamera(float dist, float shift = 0.0f);
	static void FollowPlayer(void);
	static void SetFollowPlayer(bool on);
	static void ResetTuning(void);

	// Who the protagonist is: 1 = she stands in for the player ped, 0 = the
	// stock Tommy model. Exposed as a raw pointer so the debug menu can bind a
	// checkbox straight onto it; Process() watches for the edges and does the
	// actual ped mute/restore there, so the menu and the console commands share
	// one code path.
	static int32 *ReplacePlayerFlag(void);

	static bool IsLoaded(void);
	static int32 GetDrawCalls(void);
	static int32 GetTriangleCount(void);
	static bool HasCharacter(void);
};
