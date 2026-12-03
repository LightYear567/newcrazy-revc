// Toon character (Lumine / 荧). See ToonChar3D.h.
//
// The asset is a Blender export of the MMD port: 22.8 k triangles in 20
// material submeshes, drawn from one static vertex buffer with no index buffer.
// Because every vertex is already unique per corner the outline hull can be
// built without any extra geometry - it just re-draws the same buffer pushed
// along the welded normal.
//
// D3D9 traps handled the same way as ToonShade3D:
//   * librw owns VS c0..c40 (view*proj in c0, world in c4, the light bank in
//     c17..c40) and PS c0 (fog). BuildingLight3D owns PS c64..c82. This module
//     therefore keeps a private block well above both: the per-object world
//     matrix in c112..c115, the hull width in c116, and PS c96..c108. See the
//     allocation table further down before claiming a register.
//   * Render states are written straight to the device, so they are captured
//     after flushCache() and restored verbatim; RwRenderStateSet is never used
//     mid-pass.
//   * The vertex buffer and every texture live in D3DPOOL_MANAGED so a device
//     reset (alt-tab, resolution change) cannot leave dangling resources.

#if defined(_WIN32) && defined(RW_D3D9)
#include <windows.h>
#include <d3d9.h>
#include <wincodec.h>
#pragma comment(lib, "windowscodecs.lib")
#endif

#include "common.h"

#include "ToonChar3D.h"
#include "main.h"
#include "crossplatform.h"
#include "Lists.h"
#include "Camera.h"
#include "PlayerInfo.h"
#include "PlayerPed.h"
#include "World.h"
#include "Timer.h"
#include "Pad.h"
#include "Game.h"
#include "Lights.h"
#include "Draw.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>

#ifdef RW_D3D9

using rw::d3d::d3ddevice;

#define CHAR_LOG_MS		5000
#define CHAR_ASSET_DIR		"data/toonchar/"
// TCM2 (lumine_sk.tcm) is the skinned mesh and it is authored in the *ped DFF*
// frame: Y up, +Z forward, +X toward her left, pelvis near the origin - the same
// space the bone matrices from the ped's HAnimHierarchy live in. The object
// matrix therefore has to roll it upright (BuildObjectMatrixPedSpace); feeding
// it the Z-up matrix of the static path stands her on her head.
// The bone block in c160..c231 and the skinMask in c117 are uploaded per frame
// by UpdateBones(); c117.x = 1 means "skinned", 0 keeps the blob quad static.
#define CHAR_MESH_FILE		CHAR_ASSET_DIR "lumine_sk.tcm"
#define CHAR_MAX_SUBMESH	32
#define CHAR_VERTEX_STRIDE	64
#define CHAR_MAX_BONES		24

SToonCharTuning ToonCharTuning = {
	1,		// enabled
	1,		// outline
	0.0020f,	// outlineWidth
	0.10f,		// shadowSoft
	0.55f,		// ambient
	0.68f,		// rimStrength
	5.85f,		// rimPower
	0.10f,		// specStrength
	256.0f,		// specPower
	0.56f,		// faceShade
	0.031f,		// faceSoft
	1.00f,		// scale
	0.0f,		// yaw
	1,		// trackSun
	45.0f,		// lightYaw
	55.0f,		// lightPitch
	1,		// blobShadow
	0.55f,		// blobOpacity
	0.000f,		// idleBob
	1.60f,		// keyGain
	0.92f,		// hairTintR
	0.68f,		// hairTintG
	0.30f,		// hairTintB
	1,		// bands
	0.86f,		// faceTintR
	0.70f,		// faceTintG
	0.66f,		// faceTintB
	0.85f,		// nightLimit
	0.55f,		// hairMetal
	24.0f,		// hairMetalPower
};

// --- shaders -------------------------------------------------------------
//
// Constant registers are global device state, not per-shader state: whatever
// the last SetPixelShaderConstantF wrote is still there for every later draw.
// librw owns VS c0..c40 and PS c0 (fog), BuildingLight3D owns PS c64..c82
// (sun direction/colour, shadow matrices). Writing c64..c74 here is what made
// the whole map render as flat untextured white geometry: the level's lighting
// constants were overwritten every frame the character drew.
//
// Allocation (ToonShade3D.cpp carries the same table):
//   librw                VS c0..c40,    PS c0
//   BuildingLight3D      PS c64..c82
//   ToonChar3D (this)    PS c96..c108,  VS c112..c117, VS c160..c231
//   ToonShade3D          PS c128..c138, VS c144..c148
// New modules take a fresh range above these.
//
// The bone block is 24 bones x 3 registers, stored as the three *columns* of the
// rotation with the translation in .w:
//   x' = dot(p, boneX[b].xyz) + boneX[b].w
// so the shader never needs a matrix pack/unpack round trip. c160..c231 is
// clear of everything listed above and still inside vs_3_0's 256 registers.

static const char CHAR_VS[] =
	"float4x4 viewProj : register(c0);\n"
	"float4x4 world    : register(c112);\n"
	"float4   vsParams : register(c116);\n"	// x hull width, yzw camera position
	"float4   skinMask : register(c117);\n"	// x = 1 skinned mesh, 0 for the blob quad
	"float4   boneX[24] : register(c160);\n"
	"float4   boneY[24] : register(c184);\n"
	"float4   boneZ[24] : register(c208);\n"
	"struct VS_in { float3 Pos : POSITION; float3 Nrm : NORMAL; float2 UV : TEXCOORD0;"
	"               float3 SNrm : NORMAL1; float4 Bone : BLENDINDICES; float4 W : BLENDWEIGHT; };\n"
	"struct VS_out { float4 Pos : POSITION; float3 World : TEXCOORD0; float3 Nrm : TEXCOORD1; float2 UV : TEXCOORD2; };\n"
	"VS_out main(VS_in i)\n"
	"{\n"
	"	VS_out o;\n"
	"	float4 v4 = float4(i.Pos, 1.0);\n"
	"	float3 sp = float3(0,0,0);\n"
	"	float3 sn = float3(0,0,0);\n"
	"	float3 ss = float3(0,0,0);\n"
	"	[unroll]\n"
	"	for(int k = 0; k < 4; k++){\n"
	"		float w = i.W[k];\n"
	"		int b = (int)i.Bone[k];\n"
	"		float4 cx = boneX[b];\n"
	"		float4 cy = boneY[b];\n"
	"		float4 cz = boneZ[b];\n"
	"		sp += w * float3(dot(v4.xyz, cx.xyz) + cx.w,\n"
	"		                 dot(v4.xyz, cy.xyz) + cy.w,\n"
	"		                 dot(v4.xyz, cz.xyz) + cz.w);\n"
	"		sn += w * float3(dot(i.Nrm, cx.xyz), dot(i.Nrm, cy.xyz), dot(i.Nrm, cz.xyz));\n"
	"		ss += w * float3(dot(i.SNrm, cx.xyz), dot(i.SNrm, cy.xyz), dot(i.SNrm, cz.xyz));\n"
	"	}\n"
	"	float3 lpos = lerp(i.Pos,  sp,   skinMask.x);\n"
	"	float3 lnrm = lerp(i.Nrm, sn,   skinMask.x);\n"
	"	float3 lsnr = lerp(i.SNrm, ss,  skinMask.x);\n"
	"	float3 wp = mul(world, float4(lpos, 1.0)).xyz;\n"
	"	float3 ns = normalize(mul((float3x3)world, lnrm));\n"
	"	float3 nw = normalize(mul((float3x3)world, lsnr));\n"
	// Constant screen width: the hull grows with the distance to the camera.
	"	float d = length(vsParams.yzw - wp);\n"
	"	wp += nw * (vsParams.x * d);\n"
	"	o.Pos = mul(viewProj, float4(wp, 1.0));\n"
	"	o.World = wp;\n"
	"	o.Nrm = ns;\n"
	"	o.UV = i.UV;\n"
	"	return o;\n"
	"}\n";

static const char CHAR_PS[] =
	"sampler2D diffuseMap : register(s0);\n"
	"sampler2D ilmMap     : register(s1);\n"
	"float4 lightDir   : register(c96);\n"	// xyz surface -> sun
	"float4 lightColor : register(c97);\n"
	"float4 shadowColor: register(c98);\n"	// cool tint for the shadow side
	"float4 rimColor   : register(c99);\n"
	"float4 camPos     : register(c100);\n"
	"float4 outlineCol : register(c101);\n"
	"float4 matParams  : register(c102);\n"	// x mode, y shadow mul, z spec, w rim
	"float4 lookParams : register(c103);\n"	// x ambient, y rim power, z spec power, w ramp soft
	"float4 faceParams : register(c104);\n"	// xyz face forward, w face shadow depth
	"float4 miscParams : register(c105);\n"	// x outline tint, y face soft, z blob alpha
	"float4 hairTint   : register(c106);\n"	// the hair atlas is white; this is its colour
	"float4 rampBands  : register(c107);\n"	// x = band count on the sun ramp
	"float4 faceTint   : register(c108);\n"	// rgb = face shadow tint
	"float4 toonExtras : register(c109);\n"	// x night limit, y hair metal, z metal power
	// The atlases are sRGB and the Blender reference shades them in linear
	// space. Multiplying the raw bytes clips every pale albedo (blonde hair,
	// the white dress) to pure white, so lighting happens in linear and the
	// result is encoded back on the way out.
	"float3 ToLinear(float3 c) { return pow(c, 2.2); }\n"
	"float3 ToSRGB(float3 c) { return pow(saturate(c), 1.0/2.2); }\n"
	// Skin has to keep a warm cast under any light: a blue light multiplied into
	// a warm albedo drags B above R and the face reads as a blue mask, and
	// truncating B is worse because it leaves G as the brightest channel and the
	// face goes green. So instead of detecting "blue", enforce a minimum
	// (R-B)/luminance ratio and blend toward a warm grey of the *same*
	// luminance - the face stays exactly as dark as the scene says, only the
	// chroma moves. k = 0 disables it. Sunset and noon skin already clear the
	// threshold by a wide margin, so the approved look is untouched.
	"float3 NightGuard(float3 c, float k)\n"
	"{\n"
	"	float lum = dot(c, float3(0.299, 0.587, 0.114));\n"
	"	float warm = (c.r - c.b) / max(lum, 0.001);\n"
	"	float need = saturate((0.18 - warm) / 0.18) * saturate(k);\n"
	// The target is a warm *skin* tone, not a neutral warm grey. Measured on the
	// night back view, (1.10,1.00,0.80) left the skin at R-B +24 against +44 at
	// noon - it read as a flat grey-brown mannequin next to hair that was still
	// +54. Only ~85% of the blend actually lands (k is a strength, not a full
	// override), so the target has to be warmer than the desired result: with
	// (1.25,1.00,0.75) the night back measures +45, i.e. the same chroma as the
	// daylit skin. Luminance still comes from the shaded colour, never from here.
	"	return lerp(c, float3(lum*1.25, lum*1.00, lum*0.75), need);\n"
	"}\n"
	// Sun colour, hue normalised to full brightness plus the palette's warm cast.
	// The B clip used to live inside the night guard, where it was doing two jobs
	// at once: it warmed the daytime face (this is what made the approved
	// #CEC2A1) and it was *supposed* to fix the night - except at night it turned
	// the face green, because clipping B leaves G as the brightest channel. The
	// warmth is explicit now; the night is fixed on the shaded result instead,
	// where the light's intensity still exists.
	// How blue the key light is, i.e. how far into the night we are. Vice City's
	// night key is raw (0.17 0.21 0.32) -> hue (0.54 0.66 0.93), noon is (1 1 0.93),
	// so this is 1 at night and exactly 0 by day. Everything below that has to
	// change the night must be gated on it, otherwise the approved noon skin moves.
	"float NightAmount()\n"
	"{\n"
	"	float mx = max(max(lightColor.r, lightColor.g), max(lightColor.b, 0.001));\n"
	"	float3 h = lightColor.rgb / mx;\n"
	"	return saturate((h.b - h.r) / 0.35);\n"
	"}\n"
	"float3 SunHue()\n"
	"{\n"
	"	float mx = max(max(lightColor.r, lightColor.g), max(lightColor.b, 0.001));\n"
	"	float3 h = lightColor.rgb / mx;\n"
	"	h.b = min(h.b, 0.93);\n"
	// Multiplying skin by the blue night key painted the *lit* half of the body
	// pale blue while the shadow half stayed t*faceTint warm brown. Mixed across a
	// cylinder the two complementary ends average to the flat heavy grey this was
	// reported as, and the composition is why no amount of post-hoc warming on the
	// shaded result could fix it: the guard was repairing a mix, not a hue.
	// Unifying the lit hue with the shadow's warm family removes the grey at the
	// source; (1.00 0.94 0.88) keeps the same R-B the daylit skin already has, so
	// the night reads as dim skin rather than as orange lamplight.
	"	h = lerp(h, float3(1.00, 0.94, 0.88), NightAmount());\n"
	"	return h;\n"
	"}\n"
	// One skin ramp, shared by the face and the body. Both callers work in
	// display space: the atlases already carry their own AO/blush, and pushing
	// them through linear-then-gamma is what made the face look muddy. `litv` is
	// the only thing that differs - the face takes it from the SDF, the body from
	// the banded half lambert - so the neck can no longer disagree with the chin.
	// Before this existed the body went through the linear path and blew out to
	// white at keyGain 1.6 while the face stayed a warm peach.
	"float3 SkinShade(float3 t, float litv)\n"
	"{\n"
	"	float3 shd = t * lerp(float3(1.0, 1.0, 1.0), faceTint.rgb, saturate(faceParams.w));\n"
	"	float l0 = dot(shd, float3(0.299, 0.587, 0.114));\n"
	// The shadow has to be a *tone*, not the albedo at lower value. faceTint is
	// (0.86 0.70 0.66) and faceShade only blends 56 % of it, so the net multiplier
	// is (0.92 0.83 0.81) - very nearly neutral, i.e. a grey copy of the texture.
	// That is invisible by day, where the lit plateau carries the colour, but at
	// night the moon leaves the whole back in shadow and the character becomes one
	// flat heavy grey slab. Pushing only the night saturation keeps the approved
	// noon face bit-identical (NightAmount is 0 there).
	"	shd = saturate(lerp(float3(l0, l0, l0), shd, faceTint.w * lerp(1.0, 1.7, NightAmount())));\n"
	// 0.82 inverted the ramp. The body's shadow end is t*(~0.90) and `lit` on a
	// vertical surface is pinned near 0.5 all night (the moon sits overhead at
	// (0.30 0.42 0.86), so dot(N,L) is ~0 and the half-lambert lands mid-ramp),
	// which left the *lit* end darker than the shadow end and the whole body as
	// one dead flat slab - reported as "night skin shadow too black". Keep the
	// night lit end just under the day value so lit > shadow still holds.
	"	float3 litc = t * SunHue() * lerp(1.10, 0.98, NightAmount());\n"
	"	float l1 = dot(litc, float3(0.299, 0.587, 0.114));\n"
	// Same argument on the lit side. SunHue is warm now, but a dim warm *and*
	// desaturated tone still lands on "taupe", which is what the back read as:
	// #99806D for the whole body, +44 R-B at 135 luminance. Pushing the night
	// chroma is what turns that into skin rather than grey-brown card.
	"	litc = saturate(lerp(float3(l1, l1, l1), litc, lerp(1.15, 1.45, NightAmount())));\n"
	"	return NightGuard(lerp(shd, litc, litv), toonExtras.x);\n"
	"}\n"
	"float4 main(float3 world : TEXCOORD0, float3 nrm : TEXCOORD1, float2 uv : TEXCOORD2) : COLOR\n"
	"{\n"
	"	float3 N = normalize(nrm);\n"
	"	float3 V = normalize(camPos.xyz - world);\n"
	// Two-sided pieces (the cape, the glow cards) would otherwise be lit by a
	// normal that points at the camera's back side and fall into flat shadow.
	"	if(miscParams.w > 0.5 && dot(N, V) < 0.0) N = -N;\n"
	"	float3 L = normalize(lightDir.xyz);\n"
	"	int mode = (int)(matParams.x + 0.5);\n"
	"	float3 amb = float3(0.42, 0.48, 0.68) * lookParams.x;\n"
	// --- ground blob: a quad, alpha only ---
	"	if(mode == 6){\n"
	"		float2 d = uv*2.0 - 1.0;\n"
	"		float r = saturate(1.0 - dot(d, d));\n"
	"		return float4(0.0, 0.0, 0.0, r*r*miscParams.z);\n"
	"	}\n"
	"	float3 tex = tex2D(diffuseMap, uv).rgb;\n"
	"	float4 ilm = tex2D(ilmMap, uv);\n"
	"	float3 albedo = ToLinear(tex);\n"
	// The face terminator is driven by the SDF in the face lightmap (lumine_face_s,
	// which is a left-to-right ramp across the face), not by the vertex normal and
	// not by a flat plane through the forward axis. Each texel says how far the
	// shadow has to reach, so the edge follows the cheek and the jaw; the sun's
	// horizontal bearing only picks the threshold. miscParams.y is the half-width
	// of that edge, and at 0.02 it is one or two pixels - two flat tones with a
	// hairline between them, which is what the reference art shows.
	// The mirrored SDF (1 - sdf) covers the light-on-the-other-side case, so the
	// same single step works from both sides.
	"	float2 lh2 = L.xy;\n"
	"	float ll2 = length(lh2);\n"
	"	float3 fwdH = normalize(float3(faceParams.x, faceParams.y, 0.0001));\n"
	"	float2 rightH = float2(fwdH.y, -fwdH.x);\n"
	"	float sideL = 0.0;\n"
	"	float fwdL = 1.0;\n"
	"	if(ll2 > 1e-3){\n"
	"		float2 l2 = lh2 / ll2;\n"
	"		sideL = dot(rightH, l2);\n"
	"		fwdL = dot(fwdH.xy, l2);\n"
	"	}\n"
	"	float bearing = saturate(abs(atan2(sideL, fwdL)) / 3.14159265);\n"
	"	float sdf = ilm.r;\n"
	"	float sTerm = (sideL >= 0.0) ? 1.0 - sdf : sdf;\n"
	"	float softFace = clamp(miscParams.y, 0.001, 0.30);\n"
	"	float litFace = smoothstep(bearing - softFace, bearing + softFace, sTerm);\n"
	// --- unlit decals: brows, lashes, mouth, eye whites ---
	// Flat on purpose. Now that the face terminator is a one-pixel step, letting
	// it cross the eye whites draws a hard line through the eye; anime keeps the
	// features at full strength whatever the face is doing.
	"	if(mode == 4){\n"
	"		return float4(saturate(tex * (0.96 + 0.04*litFace)), 1.0);\n"
	"	}\n"
	// --- face: the atlas carries the drawing, only a direction term is added ---
	// The face is painted with its own shading baked in (AO, blush, the shadow
	// under the fringe), so it is composited in display space like the original
	// renderer does. Taking it through linear and multiplying by the sun turned
	// the painted #E8BFA3 into a dull #CCBCAB.
	"	if(mode == 3){\n"
	"		float3 H = normalize(L + V);\n"
	"		float3 fc = SkinShade(tex, litFace);\n"
	"		fc += lightColor.rgb * (pow(saturate(dot(N, H)), 48.0) * 0.03);\n"
	"		return float4(saturate(fc), 1.0);\n"
	"	}\n"
	// --- iris: mostly painted, plus a small glint ---
	"	if(mode == 5){\n"
	"		float3 ec = albedo * (lightColor.rgb*0.50 + amb*0.75 + 0.40);\n"
	"		float3 H = normalize(L + V);\n"
	"		ec += lightColor.rgb * (pow(saturate(dot(N, H)), 90.0) * 0.10);\n"
	"		return float4(ToSRGB(ec), 1.0);\n"
	"	}\n"
	// --- shaded surfaces: banded half lambert + ILM ao + mask + rim ---
	"	float ndl = dot(N, L);\n"
	"	float halfL = saturate(ndl*0.5 + 0.5);\n"
	// Hard cel bands. A plain smoothstep puts the terminator on a gradient that
	// spans the whole limb, which reads as airbrushed rather than drawn. Cutting
	// halfL into `bands` slices collapses that gradient onto a contour: with
	// bands=2 the surface steps shadow -> mid -> light at halfL 0.5 and 0.75.
	// `soft` stays the half-width of a transition measured in halfL, so the
	// slider means the same thing at every band count; at 8 bands the edges
	// overlap and the ramp goes smooth again, which is the intended fallback.
	"	float bands = max(rampBands.x, 1.0);\n"
	"	float soft = clamp(lookParams.w, 0.0, 0.49);\n"
	"	float scaled = halfL * bands;\n"
	"	float edge = clamp(soft * bands, 0.002, 0.499);\n"
	"	float lit = (floor(scaled) + smoothstep(0.5 - edge, 0.5 + edge, frac(scaled))) / bands;\n"
	// --- body skin: the same ramp as the face, so the neck matches the chin ---
	// This used to fall through to the linear path below, which is why the arms
	// and legs read as washed-out white next to a warm face: the same pale albedo
	// went through albedo * (sun + amb) with keyGain 1.6, i.e. roughly
	// pow(0.85, 2.2) * 1.9 = 1.15 -> clipped, while the face only ever got a
	// 1.10x multiply. Sharing SkinShade fixes the mismatch by construction.
	// No rim here either - the face has none, and a Fresnel term on a cylindrical
	// limb is most of what made the arms glow white against the background.
	"	if(mode == 1){\n"
	"		return float4(SkinShade(tex, lit), 1.0);\n"
	"	}\n"
	"	float ao = lerp(lerp(1.0, ilm.g*1.20, 0.85), 1.0, lit);\n"
	"	float3 sun = lerp(shadowColor.rgb * matParams.y, lightColor.rgb, lit);\n"
	"	float3 col = albedo * (sun + amb * ao);\n"
	// The hair atlas is nearly white, so the colour has to be supplied here: the
	// Blender graph got it from a hue/saturation node on the way out, and the
	// green gain is what turns the neutral sheen into Lumine's blonde.
	"	if(mode == 2){\n"
	"		float lum = dot(col, float3(0.299, 0.587, 0.114));\n"
	"		col = lerp(float3(lum, lum, lum), col, 1.15) * hairTint.rgb;\n"
	// Metallic sheen. A metal tints its reflection with its own colour, so the
	// band is hairTint * light rather than white; with no environment map this
	// band is the only thing that reads as "metal" on an anime hair card.
	// It is a lerp toward that colour, not an additive: adding on top of an
	// already bright blonde clipped all three channels, and the highlight came
	// out as a grey smudge instead of gold. The base is pulled down a little as
	// the sheen comes up so the band has contrast to sit against.
	//
	// The band is a ring in dot(N,H), NOT a one-sided ramp and NOT pow(dot, n).
	// Measured from the shipped mesh, the camera-facing hair sits at dot 0.6-0.95:
	// a ramp lights the whole head (it just gets paler, not shinier), and a power
	// lobe peaks behind the fringe where nothing is visible. A ring whose width
	// shrinks with `power` draws a stripe across the crown the way a painted
	// anime hair shine does, and leaves the rest of the head alone.
	"		float3 hh = normalize(L + V);\n"
	"		float d = saturate(dot(N, hh));\n"
	"		float ring = 0.72;\n"
	"		float w = 1.6 / max(toonExtras.z, 4.0);\n"
	"		float band = smoothstep(ring - w, ring, d) - smoothstep(ring, ring + w, d);\n"
	"		band *= saturate(toonExtras.y);\n"
	"		col = lerp(col * (1.0 - 0.28 * saturate(toonExtras.y)),\n"
	"		           hairTint.rgb * lightColor.rgb * 1.25 + 0.10, band);\n"
	"	}\n"
	"	float3 H = normalize(L + V);\n"
	"	float specMask = saturate(ilm.r*1.6);\n"
	"	float spec = pow(saturate(dot(N, H)), max(lookParams.z, 1.0)) * matParams.z * specMask * lit;\n"
	"	col += lightColor.rgb * spec;\n"
	"	float fres = pow(1.0 - saturate(dot(N, V)), max(lookParams.y, 0.25));\n"
	"	col += rimColor.rgb * (fres * matParams.w * (0.35 + 0.65*lit));\n"
	"	return float4(ToSRGB(col), 1.0);\n"
	"}\n";

// Outline only needs the albedo to tint the line; sampling it keeps the black
// from reading as a hole around the pale dress.
static const char CHAR_OUTLINE_PS[] =
	"sampler2D diffuseMap : register(s0);\n"
	"float4 outlineCol : register(c101);\n"
	"float4 miscParams : register(c105);\n"	// x outline tint
	"float4 main(float3 world : TEXCOORD0, float3 nrm : TEXCOORD1, float2 uv : TEXCOORD2) : COLOR\n"
	"{\n"
	"	float3 tex = tex2D(diffuseMap, uv).rgb;\n"
	"	float3 c = tex * miscParams.x + outlineCol.rgb;\n"
	"	return float4(saturate(c), 1.0);\n"
	"}\n";

// --- assets --------------------------------------------------------------

struct SCharVertex
{
	float x, y, z;
	float nx, ny, nz;
	float u, v;
	float sx, sy, sz;
	uint8 bone[4];		// indices into the 24-bone table
	float weight[4];	// normalised, sums to 1
};
static_assert(sizeof(SCharVertex) == CHAR_VERTEX_STRIDE, "vertex stride mismatch");

// One entry per VC ped bone. tag is the RenderWare bone id (what the HAnim
// hierarchy and the IFP channels are keyed by), parent indexes this table.
struct SCharBone
{
	int32 tag;
	int32 parent;
	float x, y, z;		// bind position, in the mesh space of the file
};
static SCharBone ms_aBone[CHAR_MAX_BONES];
static int32 ms_nBones;
static float ms_meshMinY, ms_meshMaxY;

struct SCharSubmesh
{
	uint32 firstVert;
	uint32 numVerts;
	int32 texSet;
	int32 mode;
	int32 flags;		// bit0: two sided
	float shadowMul;
	float spec;
	float rim;
	float outlineScale;
};

static SCharSubmesh ms_aSubmesh[CHAR_MAX_SUBMESH];
static int32 ms_nSubmesh;
static uint32 ms_nVerts;
static uint32 ms_nTris;

static IDirect3DVertexBuffer9 *ms_pVB;
static IDirect3DTexture9 *ms_aTex[6];	// texSet*2 + (0 diffuse, 1 ilm)

static IDirect3DVertexShader9 *ms_pVS;
static IDirect3DPixelShader9 *ms_pPS;
static IDirect3DPixelShader9 *ms_pOutlinePS;
static IDirect3DVertexDeclaration9 *ms_pDecl;

static IDirect3DVertexBuffer9 *ms_pBlobVB;

static bool ms_bReady;
static bool ms_bTried;
static bool ms_bPlaced;
static bool ms_bLogOpened;
static uint32 ms_nPlayingStart;
static uint32 ms_nLastLog;
static uint32 ms_nDrawCalls;

static CVector ms_pos;
static float ms_curYaw;
static float ms_groundZ;

// Face decals (sclera, brows, lashes, mouth) live a few millimetres behind the
// skin surface on this model, so they are carried along the view ray until they
// clear it. Base and step are tuning knobs for the automated test; -1 in
// ms_onlySubmesh draws a single submesh in isolation.
static float ms_decalBase = 0.0025f;
static float ms_decalStep = 0.0006f;
static int32 ms_onlySubmesh = -1;
// Test only: the third-person camera is still settling when the character is
// placed, so a one-shot placement can land her outside the frame. With this on
// she is re-placed in front of the camera every frame, which makes the framing
// (and therefore the pixel comparisons) repeatable.
static int32 ms_lockCamera;
static bool ms_noRig;	// REVC_CHAR_NORIG: leave every bone matrix the identity

static float
CharClampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static void
CharLog(const char *fmt, ...)
{
	FILE *f = fopen("reVC-toonchar.log", "a");
	if(f == nil)
		return;
	if(!ms_bLogOpened){
		ms_bLogOpened = true;
		fprintf(f, "==== reVC toon character ====\n");
	}
	fprintf(f, "[char] ");
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fputc('\n', f);
	fclose(f);
}

static void *
CompileShader(const char *src, const char *profile, bool vertex)
{
	typedef long (__stdcall *CompileFn)(const void *srcData, size_t srcSize, const char *name,
		const void *defines, void *include, const char *entry, const char *target,
		unsigned flags1, unsigned flags2, void **code, void **errors);
	typedef void *(__stdcall *BufFn)(void *self);
	typedef unsigned long (__stdcall *ReleaseFn)(void *self);

	static HMODULE sCompiler;
	static CompileFn sCompile;
	static bool sTried;
	if(!sTried){
		sTried = true;
		sCompiler = LoadLibraryA("d3dcompiler_47.dll");
		if(sCompiler == nil)
			sCompiler = LoadLibraryA("d3dcompiler_43.dll");
		if(sCompiler != nil)
			sCompile = (CompileFn)GetProcAddress(sCompiler, "D3DCompile");
	}
	if(sCompile == nil){
		CharLog("no d3dcompiler available");
		return nil;
	}

	void *code = nil;
	void *errors = nil;
	if(sCompile(src, strlen(src), "toonchar", nil, nil, "main", profile, 0, 0, &code, &errors) < 0 || code == nil){
		if(errors){
			void **vt = *(void***)errors;
			const char *msg = (const char*)((BufFn)vt[3])(errors);
			if(msg != nil && *msg)
				CharLog("%s compile failed: %s", profile, msg);
			((ReleaseFn)vt[2])(errors);
		}else
			CharLog("%s compile failed", profile);
		return nil;
	}
	void **vt = *(void***)code;
	void *bytes = ((BufFn)vt[3])(code);
	void *shader = vertex ? rw::d3d::createVertexShader(bytes)
	                      : rw::d3d::createPixelShader(bytes);
	((ReleaseFn)vt[2])(code);
	return shader;
}

// --- WIC texture loading -------------------------------------------------

static IWICImagingFactory *ms_pWIC;

static bool
EnsureWIC(void)
{
	if(ms_pWIC != nil)
		return true;
	CoInitializeEx(nil, COINIT_APARTMENTTHREADED);
	HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nil, CLSCTX_INPROC_SERVER,
		IID_IWICImagingFactory, (void**)&ms_pWIC);
	if(FAILED(hr) || ms_pWIC == nil){
		CharLog("WIC factory failed hr=0x%08x", (unsigned)hr);
		ms_pWIC = nil;
		return false;
	}
	return true;
}

static void
BoxDownsample(const uint8 *src, uint32 sw, uint32 sh, uint8 *dst, uint32 dw, uint32 dh)
{
	for(uint32 y = 0; y < dh; y++){
		uint32 sy0 = y*2 < sh ? y*2 : sh - 1;
		uint32 sy1 = sy0 + 1 < sh ? sy0 + 1 : sy0;
		for(uint32 x = 0; x < dw; x++){
			uint32 sx0 = x*2 < sw ? x*2 : sw - 1;
			uint32 sx1 = sx0 + 1 < sw ? sx0 + 1 : sx0;
			const uint8 *a = src + (sy0*sw + sx0)*4;
			const uint8 *b = src + (sy0*sw + sx1)*4;
			const uint8 *c = src + (sy1*sw + sx0)*4;
			const uint8 *d = src + (sy1*sw + sx1)*4;
			uint8 *o = dst + (y*dw + x)*4;
			for(int32 k = 0; k < 4; k++)
				o[k] = uint8((a[k] + b[k] + c[k] + d[k] + 2) >> 2);
		}
	}
}

static IDirect3DTexture9 *
LoadTexture(const char *path)
{
	if(!EnsureWIC())
		return nil;

	WCHAR wpath[MAX_PATH];
	MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH);

	IWICBitmapDecoder *dec = nil;
	HRESULT hr = ms_pWIC->CreateDecoderFromFilename(wpath, nil, GENERIC_READ,
		WICDecodeMetadataCacheOnLoad, &dec);
	if(FAILED(hr) || dec == nil){
		CharLog("decode failed %s hr=0x%08x", path, (unsigned)hr);
		return nil;
	}
	IWICBitmapFrameDecode *frame = nil;
	hr = dec->GetFrame(0, &frame);
	IWICFormatConverter *conv = nil;
	if(SUCCEEDED(hr))
		hr = ms_pWIC->CreateFormatConverter(&conv);
	if(SUCCEEDED(hr) && conv != nil)
		hr = conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
			nil, 0.0, WICBitmapPaletteTypeCustom);

	UINT w = 0, h = 0;
	if(SUCCEEDED(hr) && conv != nil)
		hr = conv->GetSize(&w, &h);

	uint8 *pixels = nil;
	if(SUCCEEDED(hr) && w > 0 && h > 0){
		pixels = (uint8*)malloc(w*h*4);
		if(pixels == nil)
			hr = E_OUTOFMEMORY;
		else
			hr = conv->CopyPixels(nil, w*4, w*h*4, pixels);
	}

	if(conv != nil) conv->Release();
	if(frame != nil) frame->Release();
	dec->Release();

	if(FAILED(hr) || pixels == nil){
		free(pixels);
		CharLog("pixels failed %s hr=0x%08x", path, (unsigned)hr);
		return nil;
	}

	UINT levels = 1;
	for(UINT s = max(w, h); s > 1; s >>= 1)
		levels++;

	IDirect3DTexture9 *tex = nil;
	if(FAILED(d3ddevice->CreateTexture(w, h, levels, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nil))){
		free(pixels);
		CharLog("CreateTexture failed %s %ux%u", path, w, h);
		return nil;
	}

	uint8 *level = pixels;
	uint32 lw = w, lh = h;
	for(UINT l = 0; l < levels; l++){
		D3DLOCKED_RECT lr;
		if(SUCCEEDED(tex->LockRect(l, &lr, nil, 0))){
			uint8 *dst = (uint8*)lr.pBits;
			for(uint32 y = 0; y < lh; y++)
				memcpy(dst + y*lr.Pitch, level + y*lw*4, lw*4);
			tex->UnlockRect(l);
		}
		if(l + 1 >= levels)
			break;
		uint32 nw = lw > 1 ? lw/2 : 1;
		uint32 nh = lh > 1 ? lh/2 : 1;
		uint8 *next = (uint8*)malloc(nw*nh*4);
		if(next == nil)
			break;
		BoxDownsample(level, lw, lh, next, nw, nh);
		if(level != pixels)
			free(level);
		level = next;
		lw = nw;
		lh = nh;
	}
	if(level != pixels)
		free(level);
	free(pixels);

	CharLog("texture %s %ux%u levels=%u", path, w, h, levels);
	return tex;
}

// --- mesh loading --------------------------------------------------------

static bool
LoadMesh(void)
{
	FILE *f = fopen(CHAR_MESH_FILE, "rb");
	if(f == nil){
		CharLog("missing %s", CHAR_MESH_FILE);
		return false;
	}
	char magic[4];
	uint32 hdr[4];
	if(fread(magic, 4, 1, f) != 1 ||
	   (memcmp(magic, "TCM1", 4) != 0 && memcmp(magic, "TCM2", 4) != 0) ||
	   fread(hdr, sizeof(hdr), 1, f) != 1){
		CharLog("bad header in %s", CHAR_MESH_FILE);
		fclose(f);
		return false;
	}
	// TCM1: magic, version, verts, submeshes, reserved - then straight to the
	// submesh table. TCM2 inserts a bind bbox and the bone table first, and
	// carries four bone indices plus four weights per vertex (64 byte stride
	// instead of 44).
	bool skinned = memcmp(magic, "TCM2", 4) == 0;
	uint32 numVerts = hdr[1];
	uint32 numSub = hdr[2];
	uint32 numBones = skinned ? hdr[3] : 0;
	if(numSub > CHAR_MAX_SUBMESH || numVerts == 0 ||
	   numBones > CHAR_MAX_BONES || (skinned && numBones == 0)){
		CharLog("bad counts verts=%u sub=%u bones=%u", numVerts, numSub, numBones);
		fclose(f);
		return false;
	}

	if(skinned){
		// Bind-pose bounds in mesh space: the mesh is authored in the ped DFF's
		// own frame (Y up, +Z forward, pelvis near the origin).
		float bbox[6];
		if(fread(bbox, sizeof(bbox), 1, f) != 1){
			CharLog("short bbox");
			fclose(f);
			return false;
		}
		ms_meshMinY = bbox[1];
		ms_meshMaxY = bbox[4];

		for(uint32 i = 0; i < numBones; i++){
			int32 rec[2];
			float pos[6];
			if(fread(rec, sizeof(rec), 1, f) != 1 || fread(pos, sizeof(pos), 1, f) != 1){
				CharLog("short bone table");
				fclose(f);
				return false;
			}
			ms_aBone[i].tag = rec[0];
			ms_aBone[i].parent = rec[1];
			ms_aBone[i].x = pos[0];
			ms_aBone[i].y = pos[1];
			ms_aBone[i].z = pos[2];
		}
	}
	ms_nBones = int32(numBones);

	for(uint32 i = 0; i < numSub; i++){
		uint32 rec[2];
		int32 ints[3];
		float floats[4];
		if(fread(rec, sizeof(rec), 1, f) != 1 ||
		   fread(ints, sizeof(ints), 1, f) != 1 ||
		   fread(floats, sizeof(floats), 1, f) != 1){
			CharLog("short submesh table");
			fclose(f);
			return false;
		}
		SCharSubmesh &s = ms_aSubmesh[i];
		s.firstVert = rec[0];
		s.numVerts = rec[1];
		s.texSet = ints[0];
		s.mode = ints[1];
		s.flags = ints[2];
		s.shadowMul = floats[0];
		s.spec = floats[1];
		s.rim = floats[2];
		s.outlineScale = floats[3];
	}
	ms_nSubmesh = int32(numSub);
	ms_nVerts = numVerts;
	ms_nTris = numVerts/3;

	if(FAILED(d3ddevice->CreateVertexBuffer(numVerts*CHAR_VERTEX_STRIDE, 0, 0,
			D3DPOOL_MANAGED, &ms_pVB, nil))){
		CharLog("CreateVertexBuffer failed (%u verts)", numVerts);
		fclose(f);
		return false;
	}
	void *p = nil;
	if(FAILED(ms_pVB->Lock(0, 0, &p, 0))){
		CharLog("vertex lock failed");
		fclose(f);
		return false;
	}
	size_t got;
	if(skinned){
		got = fread(p, CHAR_VERTEX_STRIDE, numVerts, f);
	}else{
		// 44 byte records in, 64 byte vertices out: the first 44 bytes are
		// identical (position, normal, uv, smooth normal), the tail is the bone
		// block the static file does not have. Weight 1 on bone 0 in the bind
		// pose means "leave the vertex where it is", so the skinning branch
		// degrades to the identity instead of collapsing every vertex to the
		// origin once the bone block gets wired up.
		static uint8 aSrc[1024 * 44];
		SCharVertex *dst = (SCharVertex*)p;
		uint32 done = 0;
		got = 0;
		while(done < numVerts){
			uint32 chunk = numVerts - done;
			if(chunk > 1024)
				chunk = 1024;
			if(fread(aSrc, 44, chunk, f) != chunk)
				break;
			for(uint32 k = 0; k < chunk; k++){
				SCharVertex &v = dst[done + k];
				memcpy(&v, aSrc + k*44, 44);
				memset(v.bone, 0, sizeof(v.bone));
				memset(v.weight, 0, sizeof(v.weight));
				v.weight[0] = 1.0f;
			}
			done += chunk;
			got = done;
		}
	}
	ms_pVB->Unlock();
	fclose(f);
	if(got != numVerts){
		CharLog("short vertex data %u/%u", (uint32)got, numVerts);
		return false;
	}

	static const char *aTexFiles[6] = {
		CHAR_ASSET_DIR "lumine_body_d.png", CHAR_ASSET_DIR "lumine_body_i.png",
		CHAR_ASSET_DIR "lumine_hair_d.png", CHAR_ASSET_DIR "lumine_hair_i.png",
		CHAR_ASSET_DIR "lumine_face_d.png", CHAR_ASSET_DIR "lumine_face_s.png",
	};
	for(int32 i = 0; i < 6; i++)
		ms_aTex[i] = LoadTexture(aTexFiles[i]);

	CharLog("mesh %s verts=%u tris=%u submeshes=%d bones=%d minY=%.3f maxY=%.3f",
		CHAR_MESH_FILE, numVerts, ms_nTris, ms_nSubmesh, ms_nBones, ms_meshMinY, ms_meshMaxY);
	return true;
}

static bool
BuildBlob(void)
{
	// Ground blob: one quad in the XY plane, uv 0..1, alpha computed in the PS.
	SCharVertex v[4];
	memset(v, 0, sizeof(v));
	const float s = 0.5f;
	v[0].x = -s; v[0].y = -s; v[0].u = 0.0f; v[0].v = 1.0f;
	v[1].x =  s; v[1].y = -s; v[1].u = 1.0f; v[1].v = 1.0f;
	v[2].x =  s; v[2].y =  s; v[2].u = 1.0f; v[2].v = 0.0f;
	v[3].x = -s; v[3].y =  s; v[3].u = 0.0f; v[3].v = 0.0f;
	for(int32 i = 0; i < 4; i++)
		v[i].sz = 1.0f;
	if(FAILED(d3ddevice->CreateVertexBuffer(4*CHAR_VERTEX_STRIDE, 0, 0, D3DPOOL_MANAGED, &ms_pBlobVB, nil)))
		return false;
	void *p = nil;
	if(FAILED(ms_pBlobVB->Lock(0, 0, &p, 0)))
		return false;
	memcpy(p, v, sizeof(v));
	ms_pBlobVB->Unlock();
	return true;
}

static bool
EnsureInit(void)
{
	if(rw::d3d::d3ddevice == nil)
		return false;
	if(ms_bReady)
		return true;
	if(ms_bTried)
		return false;
	ms_bTried = true;

	ms_pVS = (IDirect3DVertexShader9*)CompileShader(CHAR_VS, "vs_3_0", true);
	ms_pPS = (IDirect3DPixelShader9*)CompileShader(CHAR_PS, "ps_3_0", false);
	ms_pOutlinePS = (IDirect3DPixelShader9*)CompileShader(CHAR_OUTLINE_PS, "ps_3_0", false);
	if(ms_pVS == nil || ms_pPS == nil || ms_pOutlinePS == nil){
		CharLog("init failed: vs=%d ps=%d outline=%d",
			ms_pVS ? 1 : 0, ms_pPS ? 1 : 0, ms_pOutlinePS ? 1 : 0);
		return false;
	}

	static const D3DVERTEXELEMENT9 decl[] = {
		{ 0, 0,  D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		{ 0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL,   0 },
		{ 0, 24, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
		{ 0, 32, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL,   1 },
		{ 0, 44, D3DDECLTYPE_UBYTE4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDINDICES, 0 },
		{ 0, 48, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_BLENDWEIGHT,  0 },
		D3DDECL_END()
	};
	if(FAILED(d3ddevice->CreateVertexDeclaration(decl, &ms_pDecl))){
		CharLog("vertex declaration rejected");
		return false;
	}
	if(!LoadMesh())
		return false;
	if(!BuildBlob())
		CharLog("blob quad failed");

	ms_bReady = true;
	return true;
}

// --- render state --------------------------------------------------------

struct SRawCharState
{
	DWORD alphaBlend, srcBlend, destBlend, blendOp, alphaTest, zEnable, zWrite, cull;
	rw::uint32 minFilter, magFilter, mipFilter, addressU, addressV;
};

static void
CaptureState(SRawCharState *s)
{
	rw::d3d::flushCache();
	d3ddevice->GetRenderState(D3DRS_ALPHABLENDENABLE, &s->alphaBlend);
	d3ddevice->GetRenderState(D3DRS_SRCBLEND, &s->srcBlend);
	d3ddevice->GetRenderState(D3DRS_DESTBLEND, &s->destBlend);
	d3ddevice->GetRenderState(D3DRS_BLENDOP, &s->blendOp);
	d3ddevice->GetRenderState(D3DRS_ALPHATESTENABLE, &s->alphaTest);
	d3ddevice->GetRenderState(D3DRS_ZENABLE, &s->zEnable);
	d3ddevice->GetRenderState(D3DRS_ZWRITEENABLE, &s->zWrite);
	d3ddevice->GetRenderState(D3DRS_CULLMODE, &s->cull);
	// Read the sampler state through librw: it keeps its own copy and skips the
	// D3D call when the value is unchanged, so restoring behind its back leaves
	// the two out of step for the rest of the frame.
	rw::d3d::getSamplerState(0, D3DSAMP_MINFILTER, &s->minFilter);
	rw::d3d::getSamplerState(0, D3DSAMP_MAGFILTER, &s->magFilter);
	rw::d3d::getSamplerState(0, D3DSAMP_MIPFILTER, &s->mipFilter);
	rw::d3d::getSamplerState(0, D3DSAMP_ADDRESSU, &s->addressU);
	rw::d3d::getSamplerState(0, D3DSAMP_ADDRESSV, &s->addressV);
}

static void
RestoreState(SRawCharState *s)
{
	rw::d3d::setStreamSource(0, nil, 0, 0);
	rw::d3d::setIndices(nil);
	rw::d3d::setVertexDeclaration(nil);
	rw::d3d::setVertexShader(nil);
	rw::d3d::setPixelShader(nil);
	// The character binds raw IDirect3DTexture9 objects, which librw cannot
	// track. Handing both slots back as nil resets librw's raster cache, so the
	// next draw that wants a texture is guaranteed to issue SetTexture again.
	// Restoring the texture that happened to be bound on entry would leave the
	// cache pointing at a texture the device no longer has: every later draw
	// reusing it is skipped and samples librw's fallback white texture, which is
	// what turned the whole level into untextured white geometry.
	rw::d3d::setTexture(0, nil);
	rw::d3d::setTexture(1, nil);

	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, s->alphaBlend);
	d3ddevice->SetRenderState(D3DRS_SRCBLEND, s->srcBlend);
	d3ddevice->SetRenderState(D3DRS_DESTBLEND, s->destBlend);
	d3ddevice->SetRenderState(D3DRS_BLENDOP, s->blendOp);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, s->alphaTest);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, s->zEnable);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, s->zWrite);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, s->cull);
	rw::d3d::setSamplerState(0, D3DSAMP_MINFILTER, s->minFilter);
	rw::d3d::setSamplerState(0, D3DSAMP_MAGFILTER, s->magFilter);
	rw::d3d::setSamplerState(0, D3DSAMP_MIPFILTER, s->mipFilter);
	rw::d3d::setSamplerState(0, D3DSAMP_ADDRESSU, s->addressU);
	rw::d3d::setSamplerState(0, D3DSAMP_ADDRESSV, s->addressV);
}

// Row-major world matrix for mul(world, float4). Model space is Z-up facing +Y.
static void
BuildObjectMatrix(const CVector &pos, float yaw, float scale, float *rows)
{
	float c = cosf(yaw), s = sinf(yaw);
	rows[0] = c*scale;  rows[1] = -s*scale; rows[2] = 0.0f;      rows[3] = 0.0f;
	rows[4] = s*scale;  rows[5] =  c*scale; rows[6] = 0.0f;      rows[7] = 0.0f;
	rows[8] = 0.0f;     rows[9] = 0.0f;     rows[10] = scale;     rows[11] = 0.0f;
	rows[12] = pos.x;   rows[13] = pos.y;   rows[14] = pos.z;    rows[15] = 1.0f;
}

static float
GroundBelow(float x, float y, float refZ)
{
	bool found = false;
	float z = CWorld::FindGroundZFor3DCoord(x, y, refZ + 3.0f, &found);
	if(!found)
		z = refZ;
	return z;
}

// The static mesh is authored the way the world is: Z up, +Y forward. The
// skinned one is not - it has to live in the ped DFF's own frame so that the
// bone matrices coming out of the hierarchy can be used as-is. That frame is
// Y up, +Z forward, +X toward the character's left, so it needs a fixed roll
// before the usual yaw/scale/translate:
//     D(1,0,0)=left -> M(-1,0,0)   D(0,1,0)=up -> M(0,0,1)   D(0,0,1)=fwd -> M(0,1,0)
static void
BuildObjectMatrixPedSpace(const CVector &pos, float yaw, float scale, float *rows)
{
	float c = cosf(yaw), s = sinf(yaw);
	rows[0] = -c*scale; rows[1] =  s*scale; rows[2] = 0.0f;     rows[3] = 0.0f;
	rows[4] = 0.0f;     rows[5] =  0.0f;    rows[6] =  scale;   rows[7] = 0.0f;
	rows[8] =  s*scale; rows[9] =  c*scale; rows[10] = 0.0f;    rows[11] = 0.0f;
	rows[12] = pos.x;   rows[13] = pos.y;   rows[14] = pos.z;   rows[15] = 1.0f;
}

// --- bone retarget -------------------------------------------------------
//
// VC drives a ped through RpSkin + HAnimHierarchy, and every ped bone's skin
// matrix is
//     A[k] = inverseBind[k] * hier->matrices[k]
// which sends the DFF's mesh straight into world space. Baking A into the mesh
// is the usual port shortcut, but this rig is CJ's: pelvis -> neck is 0.54 m
// against Lumine's 0.33 m, so baking would stretch her torso by 60% and shrink
// her legs by 11%, i.e. throw away the model work that is already signed off.
//
// What is needed instead is the *rotation* of each bone relative to the body,
// which is A[k] split off against the root bone:
//     Q[k] = A[k] * inverse(A[root])
// At bind pose every A[k] equals A[root], so Q is the identity and the mesh
// lands exactly where it was authored; the ped's position, its heading and the
// DFF's own up-axis conversion cancel out of the quotient, which is what makes
// Q usable on her mesh even though her geometry never saw that DFF. Only the
// 3x3 is taken, and her own joints are carried down the parent chain:
//     pP[b]  = parent < 0 ? p[b] : p[b] * out[parent]
//     out[b] = (rot3(Q[b]),  pP[b] - p[b] * rot3(Q[b]))
// so each joint rotates by the animation's own rotation around her joint, limb
// lengths and height stay hers, and all 24 IFP channels still drive her.
//
// Q alone still is not enough, because it is a *change* and the two rigs do not
// start from the same place. CJ is modelled in a T-pose - his upper arm points
// straight out along +-X, every arm bone at y = 0.537 - while her bind pose is
// an A-pose with the arm already 36 degrees down. His idle swings the T-posed
// arm down by 81 degrees; replaying that swing on an arm that has already
// dropped 36 drives the shoulder to -117 and the hand ends up 19 cm past the
// opposite side of her body, which is the folded-arm artefact.
//
// Every retargeter solves this by posing the *canonical* skeleton rather than
// the shipped one: her bone's canonical direction is CJ's, so each bone takes a
// constant swing C[k] that carries her bind direction onto his, applied before
// the animation's own rotation
//     R[k] = C[k] * Q[k]        (row vectors: C first, then Q)
// Both directions are measured joint -> joint, so C is scale free, and R stays a
// full rotation: the twist inside Q is kept, only the bind offset is rebased.
// Torso, legs, head and toes already agree, C comes out as the identity and
// their result is unchanged; the two arm chains are the ones that move.
//
// The three constant registers per bone hold the columns of that 3x3 with the
// translation in .w, so the shader needs no matrix unpacking:
//     x' = dot(p, boneX[b].xyz) + boneX[b].w

static float ms_boneX[CHAR_MAX_BONES][4];
static float ms_boneY[CHAR_MAX_BONES][4];
static float ms_boneZ[CHAR_MAX_BONES][4];
static int32 ms_boneFromPed = -1;	// -1 unknown, 0 no rig found, else bones bound

static void
IdentityBones(void)
{
	for(int32 b = 0; b < CHAR_MAX_BONES; b++){
		ms_boneX[b][0] = 1.0f; ms_boneX[b][1] = 0.0f; ms_boneX[b][2] = 0.0f; ms_boneX[b][3] = 0.0f;
		ms_boneY[b][0] = 0.0f; ms_boneY[b][1] = 1.0f; ms_boneY[b][2] = 0.0f; ms_boneY[b][3] = 0.0f;
		ms_boneZ[b][0] = 0.0f; ms_boneZ[b][1] = 0.0f; ms_boneZ[b][2] = 1.0f; ms_boneZ[b][3] = 0.0f;
	}
}

static void
RotPoint(const float *cx, const float *cy, const float *cz, const float *p, float *out)
{
	out[0] = p[0]*cx[0] + p[1]*cx[1] + p[2]*cx[2];
	out[1] = p[0]*cy[0] + p[1]*cy[1] + p[2]*cy[2];
	out[2] = p[0]*cz[0] + p[1]*cz[1] + p[2]*cz[2];
}

static void
XformPoint(const float *cx, const float *cy, const float *cz, const float *p, float *out)
{
	out[0] = p[0]*cx[0] + p[1]*cx[1] + p[2]*cx[2] + cx[3];
	out[1] = p[0]*cy[0] + p[1]*cy[1] + p[2]*cy[2] + cy[3];
	out[2] = p[0]*cz[0] + p[1]*cz[1] + p[2]*cz[2] + cz[3];
}

static RpAtomic *
FindSkinnedAtomicCB(RpAtomic *atomic, void *data)
{
	if(RpSkinAtomicGetHAnimHierarchy(atomic) == nil)
		return atomic;
	*(RpAtomic**)data = atomic;
	return nil;
}

// inverseBind * pose, with the flag words cleared first. Matrix::mult takes a
// fast path whenever either operand claims to be the identity, and both of
// these come out of memory whose flag word is not something to trust - a stale
// IDENTITY bit would silently drop one of the two matrices.
static void
BoneAnim(RwMatrix *dst, const RwMatrix *ib, const RwMatrix *ps)
{
	RwMatrix a = *ib;
	RwMatrix b = *ps;
	((rw::Matrix*)&a)->flags = 0;
	((rw::Matrix*)&b)->flags = 0;
	rw::Matrix::mult(dst, &a, &b);
	((rw::Matrix*)dst)->flags = 0;
}

// --- 3x3 rotation helpers -------------------------------------------------
//
// Storage is R[i*3+j] with row i holding the image of basis vector i, which is
// the same row-vector convention as RwMatrix (row 0 = right = image of X), so a
// matrix can be moved between the two without transposing. v*R then means "take
// v as a combination of the rows", and a product A*B applies A first.
static void
Mat3Identity(float *R)
{
	R[0] = 1.0f; R[1] = 0.0f; R[2] = 0.0f;
	R[3] = 0.0f; R[4] = 1.0f; R[5] = 0.0f;
	R[6] = 0.0f; R[7] = 0.0f; R[8] = 1.0f;
}

static void
Mat3FromRw(float *R, const RwMatrix *m)
{
	R[0] = m->right.x; R[1] = m->right.y; R[2] = m->right.z;
	R[3] = m->up.x;    R[4] = m->up.y;    R[5] = m->up.z;
	R[6] = m->at.x;    R[7] = m->at.y;    R[8] = m->at.z;
}

static void
Mat3Mul(const float *A, const float *B, float *out)	// out = A, then B
{
	float t[9];
	for(int32 i = 0; i < 3; i++)
		for(int32 j = 0; j < 3; j++)
			t[i*3+j] = A[i*3+0]*B[0*3+j] + A[i*3+1]*B[1*3+j] + A[i*3+2]*B[2*3+j];
	for(int32 k = 0; k < 9; k++)
		out[k] = t[k];
}

static void
Mat3XformInv(const float *R, const float *v, float *out)	// out = v * R^-1
{
	float t[3];
	for(int32 j = 0; j < 3; j++)
		t[j] = v[0]*R[j*3+0] + v[1]*R[j*3+1] + v[2]*R[j*3+2];
	out[0] = t[0]; out[1] = t[1]; out[2] = t[2];
}

// Rotation of `ang` about unit axis n; built from the images of the basis
// vectors so it lands in the same row-vector layout as everything else.
static void
Mat3AxisAngle(float *R, const float *n, float ang)
{
	float c = cosf(ang), s = sinf(ang), ic = 1.0f - c;
	for(int32 i = 0; i < 3; i++){
		float e[3] = { 0.0f, 0.0f, 0.0f };
		e[i] = 1.0f;
		float cr[3] = { n[1]*e[2] - n[2]*e[1], n[2]*e[0] - n[0]*e[2], n[0]*e[1] - n[1]*e[0] };
		float d = n[0]*e[0] + n[1]*e[1] + n[2]*e[2];
		R[i*3+0] = e[0]*c + cr[0]*s + n[0]*d*ic;
		R[i*3+1] = e[1]*c + cr[1]*s + n[1]*d*ic;
		R[i*3+2] = e[2]*c + cr[2]*s + n[2]*d*ic;
	}
}

// Smallest rotation that takes unit vector a onto unit vector b.
static void
Mat3Swing(float *R, const float *a, const float *b)
{
	float cx = a[1]*b[2] - a[2]*b[1];
	float cy = a[2]*b[0] - a[0]*b[2];
	float cz = a[0]*b[1] - a[1]*b[0];
	float s = sqrtf(cx*cx + cy*cy + cz*cz);
	float c = a[0]*b[0] + a[1]*b[1] + a[2]*b[2];
	if(s < 1e-5f){
		if(c > 0.0f){
			Mat3Identity(R);
			return;
		}
		float n[3];
		if(fabsf(a[0]) < 0.9f){ n[0] = 0.0f; n[1] = -a[2]; n[2] = a[1]; }
		else { n[0] = -a[2]; n[1] = 0.0f; n[2] = a[0]; }
		float l = sqrtf(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]);
		if(l < 1e-6f){
			Mat3Identity(R);
			return;
		}
		n[0] /= l; n[1] /= l; n[2] /= l;
		Mat3AxisAngle(R, n, 3.14159265f);
		return;
	}
	float n[3] = { cx/s, cy/s, cz/s };
	Mat3AxisAngle(R, n, atan2f(s, c));
}

// --- bind pose rebase ----------------------------------------------------
//
// inverseBind is the mesh -> bone transform, so its inverse is the bone's rest
// placement: pos is where that joint sits in CJ's rest mesh, which is the
// T-pose the IFP data was authored against. Only the translation is wanted, and
// the 3x3 of these matrices is rigid (a uniform scale, if any, cancels because
// the result is normalised), so the transpose is the inverse.
static void
SrcRestPos(const RwMatrix *invBind, int32 k, float *out)
{
	const RwMatrix *m = &invBind[k];
	float R[9], t[3];
	Mat3FromRw(R, m);
	t[0] = -m->pos.x;
	t[1] = -m->pos.y;
	t[2] = -m->pos.z;
	Mat3XformInv(R, t, out);
}

static int32
ChildBone(int32 b)
{
	for(int32 c = 0; c < ms_nBones; c++)
		if(ms_aBone[c].parent == b)
			return c;
	return -1;
}

static float ms_boneFix[CHAR_MAX_BONES][9];
static float ms_boneFixDeg[CHAR_MAX_BONES];
static float ms_herBind[CHAR_MAX_BONES][3];	// her bind direction, joint -> child
static float ms_srcBind[CHAR_MAX_BONES][3];	// CJ's, same pair, so the two differ
						// only where the bind poses do

// Which bones get rebased. Only the two arm chains, because that is where the
// bind poses genuinely disagree - and there the difference is a clean rotation
// shared by the whole chain (38.3 / 38.4 / 37.1 degrees, per BONEFIX). Every
// other bone disagrees by joint *placement* rather than pose: her neck joint
// sits 5 cm behind the top of spine1 while CJ's sits on the centreline, which
// reads as 17 degrees and would tilt her head back if it were applied, and her
// knees and feet are off by a couple of degrees of the same kind of noise.
// Those keep the plain Q they already ship with.
static bool
IsArmChain(int32 tag)
{
	// VC ids: 21 r_clav 22 r_uparm 23 r_forearm 24 r_hand 25 r_fingers, 31..35 left
	return (tag >= 21 && tag <= 25) || (tag >= 31 && tag <= 35);
}

// Constant per bone, so it is built once per ped model and not per frame.
static void
BuildBindFix(const RwMatrix *invBind, int32 numBones, const int32 *ki)
{
	static const RwMatrix *lastInv;
	static int32 lastNum = -1;
	if(invBind == lastInv && numBones == lastNum)
		return;
	lastInv = invBind;
	lastNum = numBones;

	float src[CHAR_MAX_BONES][3];
	int32 n = numBones < CHAR_MAX_BONES ? numBones : CHAR_MAX_BONES;
	for(int32 k = 0; k < n; k++)
		SrcRestPos(invBind, k, src[k]);
	// CJ's rest skeleton, reconstructed from inverseBind. Worth one line per
	// bone: if these do not read as a standing figure with the arms out, the
	// inverse (or the axis convention) is wrong and every C below is garbage.
	for(int32 k = 0; k < n; k++)
		CharLog("SRCREST[%2d] p=(%+.3f %+.3f %+.3f)", k, src[k][0], src[k][1], src[k][2]);

	for(int32 b = 0; b < ms_nBones; b++){
		Mat3Identity(ms_boneFix[b]);
		ms_boneFixDeg[b] = 0.0f;
		ms_herBind[b][0] = ms_herBind[b][1] = ms_herBind[b][2] = 0.0f;
		ms_srcBind[b][0] = ms_srcBind[b][1] = ms_srcBind[b][2] = 0.0f;

		// Never touch the hierarchy root. Its Q is the identity by
		// construction, so whatever C it gets is a pure extra rotation of the
		// entire body - and CJ's root frame is not anatomically comparable to
		// hers anyway (his sits 0.98 m below the pelvis on a different axis).
		if(ms_aBone[b].parent < 0 || !IsArmChain(ms_aBone[b].tag))
			continue;
		int32 b2 = ChildBone(b);
		if(b2 < 0 || ki[b] < 0 || ki[b2] < 0 || ki[b] >= n || ki[b2] >= n)
			continue;
		float hd[3] = { ms_aBone[b2].x - ms_aBone[b].x,
		                ms_aBone[b2].y - ms_aBone[b].y,
		                ms_aBone[b2].z - ms_aBone[b].z };
		float sd[3] = { src[ki[b2]][0] - src[ki[b]][0],
		                src[ki[b2]][1] - src[ki[b]][1],
		                src[ki[b2]][2] - src[ki[b]][2] };
		float lh = sqrtf(hd[0]*hd[0] + hd[1]*hd[1] + hd[2]*hd[2]);
		float ls = sqrtf(sd[0]*sd[0] + sd[1]*sd[1] + sd[2]*sd[2]);
		// A direction is only meaningful if the child is actually away from the
		// joint. VC's pelvis and spine sit 6 mm apart, so their "direction" is
		// rounding noise and normalising it would invent a 118 degree rotation
		// out of nothing and lay the whole body on its back.
		if(lh < 0.02f || ls < 0.02f)
			continue;
		for(int32 c = 0; c < 3; c++){
			hd[c] /= lh;
			sd[c] /= ls;
			ms_herBind[b][c] = hd[c];
			ms_srcBind[b][c] = sd[c];
		}
		Mat3Swing(ms_boneFix[b], hd, sd);
		float d = hd[0]*sd[0] + hd[1]*sd[1] + hd[2]*sd[2];
		if(d > 1.0f) d = 1.0f;
		if(d < -1.0f) d = -1.0f;
		ms_boneFixDeg[b] = RADTODEG(acosf(d));
	}
}

// Is the hierarchy actually moving her? The camera drifts between captures, so
// a pixel diff cannot answer it: sample the retargeted rotations every couple of
// seconds and report how far they moved since the previous sample. Zero forever
// means the IFP is not reaching the bones; anything else means it is.
static void
LogBoneMotion(void)
{
	static float prev[CHAR_MAX_BONES][3];
	static int32 have;
	static uint32 next;
	uint32 now = CTimer::GetTimeInMilliseconds();
	if(now < next)
		return;
	next = now + 2000;

	float total = 0.0f, worst = 0.0f;
	int32 worstBone = -1;
	for(int32 b = 0; b < ms_nBones; b++){
		float d = 0.0f;
		for(int32 c = 0; c < 3; c++){
			float v = ms_boneX[b][c];
			float e = v - prev[b][c];
			if(e < 0.0f) e = -e;
			d += e;
			prev[b][c] = v;
		}
		total += d;
		if(d > worst){
			worst = d;
			worstBone = b;
		}
	}
	if(!have){
		have = 1;
		CharLog("BONE_TICK t=%u first sample", now);
		return;
	}
	CharLog("BONE_TICK t=%u total=%.4f worst=%.4f bone=%d", now, total, worst, worstBone);
}

static void
UpdateBones(void)
{
	IdentityBones();
	ms_boneFromPed = 0;

	// REVC_CHAR_NORIG draws her in the pose the mesh was authored in, i.e. with
	// every bone matrix the identity. Worth a switch: it is the reference the
	// skinning has to be judged against. If a panel is closed here and open when
	// the IFP drives the rig, the weights are at fault; if it is already open
	// here, the mesh or the texture is.
	if(ms_noRig)
		return;

	CPlayerPed *ped = FindPlayerPed();
	if(ped == nil)
		return;
	RpClump *clump = ped->GetClump();
	if(clump == nil)
		return;

	RpAtomic *skinned = nil;
	RpClumpForAllAtomics(clump, FindSkinnedAtomicCB, &skinned);
	if(skinned == nil)
		return;
	RpHAnimHierarchy *hier = RpSkinAtomicGetHAnimHierarchy(skinned);
	RpSkin *skin = RpSkinGeometryGetSkin(RpAtomicGetGeometry(skinned));
	if(hier == nil || skin == nil)
		return;
	RwUInt32 numBones = RpSkinGetNumBones(skin);
	const RwMatrix *invBind = RpSkinGetSkinToBoneMatrices(skin);
	RwMatrix *pose = RpHAnimHierarchyGetMatrixArray(hier);
	if(invBind == nil || pose == nil || numBones == 0)
		return;

	// A[k] = inverseBind[k] * pose[k] maps the mesh into the world - it is the
	// very matrix the engine's own skinning is built from. Divided by the root
	// bone's copy, what is left is the rotation of bone k relative to the root,
	// measured in mesh axes:
	//     Q[k] = A[k] * inverse(A[root])
	// At bind pose A[k] == A[root] for every bone, so Q is the identity; the
	// ped's world placement, its heading and the DFF's own up-axis conversion
	// all cancel, which is what makes Q safe to apply to her mesh (same axis
	// convention: +Y up, +Z forward, +X toward her left) without any of the DFF
	// numbers leaking in. Only the 3x3 is used, so limb lengths are hers.
	int32 kRoot = RpHAnimIDGetIndex(hier, 0);
	if(kRoot < 0 || (RwUInt32)kRoot >= numBones)
		return;

	RwMatrix aRoot, refInv;
	BoneAnim(&aRoot, &((const RwMatrix*)invBind)[kRoot], &pose[kRoot]);
	// inverse of a rotation = transpose; pos is irrelevant for the 3x3 use
	refInv.right.x = aRoot.right.x; refInv.right.y = aRoot.up.x;   refInv.right.z = aRoot.at.x;
	refInv.up.x    = aRoot.right.y; refInv.up.y    = aRoot.up.y;   refInv.up.z    = aRoot.at.y;
	refInv.at.x    = aRoot.right.z; refInv.at.y    = aRoot.up.z;   refInv.at.z    = aRoot.at.z;
	refInv.pos.x = refInv.pos.y = refInv.pos.z = 0.0f;
	refInv.flags = 0;

	RwMatrix anim, q;
	int32 ki[CHAR_MAX_BONES];
	for(int32 b = 0; b < ms_nBones; b++)
		ki[b] = RpHAnimIDGetIndex(hier, ms_aBone[b].tag);
	BuildBindFix(invBind, numBones, ki);

	float qm[9], rm[9];
	for(int32 b = 0; b < ms_nBones; b++){
		int32 k = ki[b];
		if(k < 0 || (RwUInt32)k >= numBones)
			continue;	// a tag VC does not drive stays at identity
		BoneAnim(&anim, &((const RwMatrix*)invBind)[k], &pose[k]);
		rw::Matrix::mult(&q, &anim, &refInv);

		// Pose the canonical skeleton: her bind direction onto CJ's first, then
		// the animation's own swing on top of that.
		Mat3FromRw(qm, &q);
		Mat3Mul(ms_boneFix[b], qm, rm);

		// Columns, not rows: the shader computes dot(p, boneX) for the x
		// component, and p is a row vector, so boneX has to be column 0.
		float *cx = ms_boneX[b], *cy = ms_boneY[b], *cz = ms_boneZ[b];
		cx[0] = rm[0]; cx[1] = rm[3]; cx[2] = rm[6];
		cy[0] = rm[1]; cy[1] = rm[4]; cy[2] = rm[7];
		cz[0] = rm[2]; cz[1] = rm[5]; cz[2] = rm[8];

		const float *p = &ms_aBone[b].x;
		float pr[3], pP[3];
		RotPoint(cx, cy, cz, p, pr);
		int32 par = ms_aBone[b].parent;
		if(par < 0 || par >= b){
			// root: no root motion. A ped's translation lives in the ped
			// itself, and Q[root] is the identity, so anything added here
			// would just slide her off her own feet.
			pP[0] = p[0];
			pP[1] = p[1];
			pP[2] = p[2];
		}else
			XformPoint(ms_boneX[par], ms_boneY[par], ms_boneZ[par], p, pP);
		cx[3] = pP[0] - pr[0];
		cy[3] = pP[1] - pr[1];
		cz[3] = pP[2] - pr[2];
	}
	ms_boneFromPed = 1;
}

// One-shot diagnostic: skin a slice of the vertex buffer on the CPU with exactly
// the arithmetic the shader uses. If the result is a sane human-sized box near
// the character's origin the retarget is right and any visual fault is on the GPU
// side (register block, declaration, mask); if it is a point or a wild box the
// matrices themselves are wrong.
static void
LogBoneDebug(void)
{
	static int32 done = 0;
	if(done || ms_boneFromPed != 1 || ms_pVB == nil || ms_nVerts == 0)
		return;
	done = 1;

	void *p = nil;
	if(FAILED(ms_pVB->Lock(0, 0, &p, D3DLOCK_READONLY)))
		return;
	const SCharVertex *v = (const SCharVertex*)p;
	// Sample evenly over the whole buffer: the vertices are grouped by
	// submesh, so taking the first N only ever measures one body part.
	uint32 n = ms_nVerts < 8000 ? ms_nVerts : 8000;
	uint32 step = ms_nVerts / n;
	if(step == 0)
		step = 1;
	float mn[3] = { 1e9f, 1e9f, 1e9f }, mx[3] = { -1e9f, -1e9f, -1e9f };
	int32 badIdx = 0, zeroW = 0;
	// Front skirt panel: how far the two halves of it end up from the midline.
	// The skirt's left half is skinned to l_thigh and the right half to r_thigh,
	// so a hard split there tears the front drape open whenever the legs
	// disagree. The narrow band on the midline is the one that shows it: at rest
	// those vertices span 0.08 m, and anything much wider than that is the drape
	// being pulled apart rather than a wide texture.
	float drapeLo = 1e9f, drapeHi = -1e9f;
	int32 drapeN = 0;
	for(uint32 j = 0; j < n; j++){
		const SCharVertex &sv = v[j*step];
		float q[3] = { sv.x, sv.y, sv.z };
		float o[3] = { 0.0f, 0.0f, 0.0f };
		float wsum = 0.0f;
		int32 infl = 0;
		for(int32 k = 0; k < 4; k++){
			int32 b = sv.bone[k];
			float w = sv.weight[k];
			if(w <= 0.0f)
				continue;
			infl++;
			if(b < 0 || b >= ms_nBones){ badIdx++; continue; }
			float t[3];
			XformPoint(ms_boneX[b], ms_boneY[b], ms_boneZ[b], q, t);
			o[0] += w*t[0]; o[1] += w*t[1]; o[2] += w*t[2];
			wsum += w;
		}
		if(wsum < 0.5f)
			zeroW++;
		for(int32 c = 0; c < 3; c++){
			if(o[c] < mn[c]) mn[c] = o[c];
			if(o[c] > mx[c]) mx[c] = o[c];
		}
		// Single-influence vertices are skipped: the bloomers under the skirt are
		// one bone each, so they measure the legs, not the drape.
		if(infl >= 2 && fabsf(sv.x) < 0.04f && sv.z > 0.14f &&
		   sv.y > 0.60f && sv.y < 0.90f){
			if(o[0] < drapeLo) drapeLo = o[0];
			if(o[0] > drapeHi) drapeHi = o[0];
			drapeN++;
		}
	}
	ms_pVB->Unlock();
	CharLog("BONE ped=%d n=%d bbox=(%.2f %.2f %.2f)..(%.2f %.2f %.2f) badIdx=%d noW=%d",
		int32(ms_boneFromPed), int32(n), mn[0], mn[1], mn[2], mx[0], mx[1], mx[2],
		badIdx, zeroW);
	if(drapeN > 0)
		CharLog("DRAPE n=%d x=(%.3f %.3f) width=%.3f (rest 0.080)",
			drapeN, drapeLo, drapeHi, drapeHi - drapeLo);
	for(int32 b = 0; b < ms_nBones; b++)
		CharLog("BONE[%2d] tag=%4d par=%2d p=(%.3f %.3f %.3f) X=(%.3f %.3f %.3f %.3f)",
			b, ms_aBone[b].tag, ms_aBone[b].parent, ms_aBone[b].x, ms_aBone[b].y, ms_aBone[b].z,
			ms_boneX[b][0], ms_boneX[b][1], ms_boneX[b][2], ms_boneX[b][3]);
	// Where every joint ends up after retargeting. This is the number that
	// decides whether a limb is right: a hand at hip height near x=+-0.2 is an
	// arm hanging down, a hand in front of the sternum is an arm folded across
	// the chest, and either way it is readable without looking at the render.
	for(int32 b = 0; b < ms_nBones; b++){
		float P[3];
		XformPoint(ms_boneX[b], ms_boneY[b], ms_boneZ[b], &ms_aBone[b].x, P);
		CharLog("BONE_POS[%2d] tag=%4d q=(%.3f %.3f %.3f)",
			b, ms_aBone[b].tag, P[0], P[1], P[2]);
	}
	// What the bind rebase saw. deg is the angle between her bind direction and
	// CJ's, joint to child: near zero on a bone whose two rigs already agree,
	// and the T-pose/A-pose gap on the arms.
	for(int32 b = 0; b < ms_nBones; b++)
		CharLog("BONEFIX[%2d] tag=%4d deg=%6.1f her=(%+.2f %+.2f %+.2f) src=(%+.2f %+.2f %+.2f)",
			b, ms_aBone[b].tag, ms_boneFixDeg[b],
			ms_herBind[b][0], ms_herBind[b][1], ms_herBind[b][2],
			ms_srcBind[b][0], ms_srcBind[b][1], ms_srcBind[b][2]);
}

// Ground search reference. The camera is the wrong reference whenever the test
// harness has the player in fly mode: probing downward from 145 m over Ocean
// Beach returns the *seabed* (-25.2) rather than the sand the player is on, and
// the character is then planted 35 m under the map. The player's own z is always
// within a metre of the surface being stood on, so use that.
static float
GroundRefZ(void)
{
	CPlayerPed *ped = FindPlayerPed();
	if(ped != nil)
		return ped->GetPosition().z;
	return TheCamera.GetPosition().z;
}

void
CToonChar3D::PlaceInFrontOfCamera(float dist, float shift)
{
	CVector f = TheCamera.GetForward();
	f.z = 0.0f;
	float len = sqrtf(f.x*f.x + f.y*f.y);
	if(len < 1e-4f)
		f = CVector(0.0f, 1.0f, 0.0f);
	else{
		f.x /= len;
		f.y /= len;
	}
	CVector right(f.y, -f.x, 0.0f);
	CVector cam = TheCamera.GetPosition();
	CVector p = cam + f*dist + right*shift;
	ms_pos.x = p.x;
	ms_pos.y = p.y;
	ms_groundZ = GroundBelow(p.x, p.y, GroundRefZ());
	ms_pos.z = ms_groundZ;
	// Face the camera. Mesh +Z maps to (sin yaw, cos yaw), so the yaw that
	// points at the camera is atan2 of the direction itself - negating x here
	// (as this used to) mirrors her about the Y axis and she faces away
	// whenever the camera is off to the side.
	ms_curYaw = atan2f(cam.x - p.x, cam.y - p.y) + DEGTORAD(ToonCharTuning.yaw);
	bool first = !ms_bPlaced;
	ms_bPlaced = true;
	if(first)
		CharLog("PLACE cam=(%.1f %.1f %.1f) pos=(%.1f %.1f %.1f ground=%.1f) yaw=%.1f",
			cam.x, cam.y, cam.z, ms_pos.x, ms_pos.y, ms_pos.z, ms_groundZ, RADTODEG(ms_curYaw));
}

void
CToonChar3D::PlaceAtPlayer(void)
{
	CPlayerPed *ped = FindPlayerPed();
	if(ped == nil)
		return;
	CVector p = ped->GetPosition();
	CVector f = TheCamera.GetForward();
	f.z = 0.0f;
	float len = sqrtf(f.x*f.x + f.y*f.y);
	if(len < 1e-4f)
		f = CVector(0.0f, 1.0f, 0.0f);
	else{
		f.x /= len;
		f.y /= len;
	}
	CVector target = p + f*1.9f;
	ms_pos.x = target.x;
	ms_pos.y = target.y;
	ms_groundZ = GroundBelow(target.x, target.y, p.z);
	ms_pos.z = ms_groundZ;
	ms_curYaw = atan2f(p.x - target.x, p.y - target.y) + DEGTORAD(ToonCharTuning.yaw);
	ms_bPlaced = true;
	CharLog("PLACE_AT_PLAYER pos=(%.1f %.1f %.1f ground=%.1f)", ms_pos.x, ms_pos.y, ms_pos.z, ms_groundZ);
}

// --- replacing the protagonist -------------------------------------------
//
// The cheap and correct arrangement is to leave VC's ped completely alone -
// its HAnimHierarchy is exactly what UpdateBones() reads - and only stop the
// clump's atomics from drawing, then put her where the ped is, facing where
// the ped faces. Nothing about the animation path changes, so every IFP that
// already drives CJ drives her.
//
// Atomic::setRenderCB(nil) is not usable here: it reinstates the default
// callback. A do-nothing callback does the job and keeps the atomic inside the
// clump, which matters because FindSkinnedAtomicCB() still has to find it to
// reach the hierarchy.
static void
NoopAtomicRenderCB(RpAtomic *atomic)
{
	(void)atomic;
}

static RpAtomic *
MuteAtomicCB(RpAtomic *atomic, void *data)
{
	((rw::Atomic*)atomic)->renderCB = (rw::Atomic::RenderCB)NoopAtomicRenderCB;
	*(int32*)data += 1;
	return atomic;
}

static RpAtomic *
UnmuteAtomicCB(RpAtomic *atomic, void *data)
{
	((rw::Atomic*)atomic)->renderCB = rw::Atomic::defaultRenderCB;
	*(int32*)data += 1;
	return atomic;
}

static int32 ms_followPlayer = 1;	// she is the protagonist unless asked otherwise
static int32 ms_autoWalk;		// test only: hold the pad forward
static int32 ms_followMuted;
static float ms_pedOriginHeight = 1.0f;	// ped origin above its feet

// The debug menu writes ms_followPlayer straight, so who flipped it is not
// known at the write site. Track the last value seen here and react to the edge
// instead: -1 means "nothing seen yet", which keeps a REVC_CHAR_FOLLOW=0 boot
// from being mistaken for a menu switch.
static int32 ms_lastFollow = -1;
// Set when the player was switched back to Tommy from the menu. The standalone
// display path further down exists for -chartest and for REVC_CHAR_FOLLOW=0
// screenshots; after an explicit "off" the screen has to stay empty, otherwise
// she would pop up in front of the camera while Tommy walks around.
static int32 ms_hiddenByMenu;
// Test only: flip the switch at these ms offsets, so a headless run exercises
// both edges ("12000,24000" = back to Tommy, then her again). 0 = never.
static uint32 ms_toggleMs[2];
static int32 ms_toggleStep;

static int32
RestorePedAtomics(void)
{
	int32 n = 0;
	CPlayerPed *p = FindPlayerPed();
	if(p != nil && p->GetClump() != nil)
		RpClumpForAllAtomics(p->GetClump(), UnmuteAtomicCB, &n);
	ms_followMuted = 0;
	return n;
}

int32 *
CToonChar3D::ReplacePlayerFlag(void)
{
	return &ms_followPlayer;
}

void
CToonChar3D::FollowPlayer(void)
{
	CPlayerPed *ped = FindPlayerPed();
	if(ped == nil || ped->InVehicle() || !ped->bIsVisible){
		// Behind the wheel the ped's own model is the one the game poses and
		// draws; hiding it there would leave an empty driver's seat.
		if(ms_followMuted){
			int32 n = RestorePedAtomics();
			CharLog("FOLLOW restored atomics=%d (ped not on foot)", n);
		}
		ms_bPlaced = false;
		return;
	}

	RpClump *clump = ped->GetClump();
	if(clump != nil){
		// Re-applied every frame: the player's model is reloaded on a skin
		// change and the fresh atomics come back with the default callback.
		int32 n = 0;
		RpClumpForAllAtomics(clump, MuteAtomicCB, &n);
		ms_followMuted = 1;
	}

	CColModel *col = ped->GetColModel();
	if(col != nil && col->boundingBox.min.z < -0.2f)
		ms_pedOriginHeight = -col->boundingBox.min.z;

	CVector p = ped->GetPosition();
	// The ped's origin sits a metre above its soles (the colmodel's min.z), and
	// the whole animation is authored around that origin, so the soles follow it
	// exactly - including jumps and slopes. A downward ground probe is *not*
	// used here: over Ocean Beach it happily returns the seabed 0.8 m below the
	// sand, which sinks her up to her ankles and buries the ground blob.
	ms_pos.x = p.x;
	ms_pos.y = p.y;
	ms_pos.z = p.z - ms_pedOriginHeight;
	ms_groundZ = ms_pos.z;

	// The object matrix sends model +Z to (sin yaw, cos yaw); the ped's own
	// forward vector settles the sign without depending on heading maths.
	CVector f = ped->GetMatrix().GetForward();
	ms_curYaw = atan2f(f.x, f.y) + DEGTORAD(ToonCharTuning.yaw);
	ms_bPlaced = true;

	static int32 logged;
	if(!logged){
		logged = 1;
		CharLog("PLACE_FOLLOW pos=(%.2f %.2f %.2f) fwd=(%.3f %.3f) yaw=%.1f originH=%.3f ped=(%.2f %.2f %.2f)",
			ms_pos.x, ms_pos.y, ms_pos.z, f.x, f.y, RADTODEG(ms_curYaw),
			ms_pedOriginHeight, p.x, p.y, p.z);
	}
}

void
CToonChar3D::ResetTuning(void)
{
	ToonCharTuning.enabled = 1;
	ToonCharTuning.outline = 1;
	ToonCharTuning.outlineWidth = 0.0020f;
	ToonCharTuning.shadowSoft = 0.10f;
	ToonCharTuning.ambient = 0.55f;
	ToonCharTuning.rimStrength = 0.68f;
	ToonCharTuning.rimPower = 5.85f;
	ToonCharTuning.specStrength = 0.10f;
	ToonCharTuning.specPower = 256.0f;
	ToonCharTuning.faceShade = 0.56f;
	ToonCharTuning.faceSoft = 0.031f;
	ToonCharTuning.scale = 1.00f;
	ToonCharTuning.yaw = 0.0f;
	ToonCharTuning.trackSun = 1;
	ToonCharTuning.lightYaw = 45.0f;
	ToonCharTuning.lightPitch = 55.0f;
	ToonCharTuning.blobShadow = 1;
	ToonCharTuning.blobOpacity = 0.55f;
	ToonCharTuning.idleBob = 0.000f;
	ToonCharTuning.keyGain = 1.60f;
	ToonCharTuning.hairTintR = 0.92f;
	ToonCharTuning.hairTintG = 0.68f;
	ToonCharTuning.hairTintB = 0.30f;
	ToonCharTuning.bands = 1;
	ToonCharTuning.faceTintR = 0.86f;
	ToonCharTuning.faceTintG = 0.70f;
	ToonCharTuning.faceTintB = 0.66f;
	ToonCharTuning.nightLimit = 0.85f;
	ToonCharTuning.hairMetal = 0.55f;
	ToonCharTuning.hairMetalPower = 24.0f;
	CharLog("tuning reset");
}

bool CToonChar3D::IsLoaded(void) { return ms_bReady; }
bool CToonChar3D::HasCharacter(void) { return ms_bReady && ms_nSubmesh > 0; }
int32 CToonChar3D::GetDrawCalls(void) { return ms_nDrawCalls; }
int32 CToonChar3D::GetTriangleCount(void) { return ms_nTris; }

static void
ApplyAutoTestTuning(void)
{
	static bool applied;
	if(applied || !gbCharAutoTest)
		return;
	applied = true;

	const char *v;
	if((v = getenv("REVC_CHAR_OUTLINE")) != nil) ToonCharTuning.outline = atoi(v);
	if((v = getenv("REVC_CHAR_OUTLINEW")) != nil) ToonCharTuning.outlineWidth = float(atof(v));
	if((v = getenv("REVC_CHAR_SOFT")) != nil) ToonCharTuning.shadowSoft = float(atof(v));
	if((v = getenv("REVC_CHAR_BANDS")) != nil) ToonCharTuning.bands = atoi(v);
	if((v = getenv("REVC_CHAR_AMBIENT")) != nil) ToonCharTuning.ambient = float(atof(v));
	if((v = getenv("REVC_CHAR_RIM")) != nil) ToonCharTuning.rimStrength = float(atof(v));
	if((v = getenv("REVC_CHAR_RIMPOW")) != nil) ToonCharTuning.rimPower = float(atof(v));
	if((v = getenv("REVC_CHAR_SPEC")) != nil) ToonCharTuning.specStrength = float(atof(v));
	if((v = getenv("REVC_CHAR_SPECPOW")) != nil) ToonCharTuning.specPower = float(atof(v));
	if((v = getenv("REVC_CHAR_FACE")) != nil) ToonCharTuning.faceShade = float(atof(v));
	if((v = getenv("REVC_CHAR_FACESOFT")) != nil) ToonCharTuning.faceSoft = float(atof(v));
	if((v = getenv("REVC_CHAR_SCALE")) != nil) ToonCharTuning.scale = float(atof(v));
	if((v = getenv("REVC_CHAR_YAW")) != nil) ToonCharTuning.yaw = float(atof(v));
	if((v = getenv("REVC_CHAR_TRACKSUN")) != nil) ToonCharTuning.trackSun = atoi(v);
	if((v = getenv("REVC_CHAR_LIGHTYAW")) != nil) ToonCharTuning.lightYaw = float(atof(v));
	if((v = getenv("REVC_CHAR_LIGHTPITCH")) != nil) ToonCharTuning.lightPitch = float(atof(v));
	if((v = getenv("REVC_CHAR_BLOB")) != nil) ToonCharTuning.blobShadow = atoi(v);
	if((v = getenv("REVC_CHAR_HULL")) != nil) ToonCharTuning.enabled = atoi(v);
	if((v = getenv("REVC_CHAR_DECALPUSH")) != nil) ms_decalBase = float(atof(v));
	if((v = getenv("REVC_CHAR_DECALSTEP")) != nil) ms_decalStep = float(atof(v));
	if((v = getenv("REVC_CHAR_ONLY")) != nil) ms_onlySubmesh = atoi(v);
	if((v = getenv("REVC_CHAR_LOCK")) != nil) ms_lockCamera = atoi(v);
	if(getenv("REVC_CHAR_NORIG") != nil) ms_noRig = true;
	if((v = getenv("REVC_CHAR_WALK")) != nil) ms_autoWalk = atoi(v);
	if((v = getenv("REVC_CHAR_TOGGLE")) != nil)
		sscanf(v, "%u,%u", &ms_toggleMs[0], &ms_toggleMs[1]);
	if((v = getenv("REVC_CHAR_KEY")) != nil) ToonCharTuning.keyGain = float(atof(v));
	if((v = getenv("REVC_CHAR_HAIRTINT")) != nil){
		// "r,g,b"
		float r = 1.0f, g = 1.0f, b = 1.0f;
		if(sscanf(v, "%f,%f,%f", &r, &g, &b) == 3){
			ToonCharTuning.hairTintR = r;
			ToonCharTuning.hairTintG = g;
			ToonCharTuning.hairTintB = b;
		}
	}

	if((v = getenv("REVC_CHAR_FACETINT")) != nil){
		float r = 0.86f, g = 0.70f, b = 0.66f;
		if(sscanf(v, "%f,%f,%f", &r, &g, &b) == 3){
			ToonCharTuning.faceTintR = r;
			ToonCharTuning.faceTintG = g;
			ToonCharTuning.faceTintB = b;
		}
	}
	if((v = getenv("REVC_CHAR_NIGHT")) != nil) ToonCharTuning.nightLimit = float(atof(v));
	if((v = getenv("REVC_CHAR_HAIRMETAL")) != nil) ToonCharTuning.hairMetal = float(atof(v));
	if((v = getenv("REVC_CHAR_HAIRMETALPOW")) != nil) ToonCharTuning.hairMetalPower = float(atof(v));

	CharLog("TEST tuning outline=%d w=%.4f bands=%d soft=%.2f ambient=%.2f rim=%.2f/%.1f spec=%.2f/%.0f face=%.2f/%.2f scale=%.2f yaw=%.0f trackSun=%d night=%.2f metal=%.2f/%.0f",
		int32(ToonCharTuning.outline), ToonCharTuning.outlineWidth, ToonCharTuning.bands, ToonCharTuning.shadowSoft,
		ToonCharTuning.ambient, ToonCharTuning.rimStrength, ToonCharTuning.rimPower,
		ToonCharTuning.specStrength, ToonCharTuning.specPower, ToonCharTuning.faceShade,
		ToonCharTuning.faceSoft, ToonCharTuning.scale, ToonCharTuning.yaw,
		int32(ToonCharTuning.trackSun), ToonCharTuning.nightLimit,
		ToonCharTuning.hairMetal, ToonCharTuning.hairMetalPower);
}

// Read once, for both the test harness and a normal launch: without an env var
// she simply is the protagonist, which is the point of the port.
static void
ApplyFollowEnv(void)
{
	static int32 done;
	if(done)
		return;
	done = 1;
	const char *v = getenv("REVC_CHAR_FOLLOW");
	if(v != nil)
		ms_followPlayer = atoi(v) != 0;
}

void
CToonChar3D::SetFollowPlayer(bool on)
{
	ms_followPlayer = on ? 1 : 0;
	CharLog("FOLLOW set %d", ms_followPlayer);
}

void
CToonChar3D::Process(void)
{
	if(gGameState != GS_PLAYING_GAME){
		ms_nPlayingStart = 0;
		// Out of gameplay the ped is the game's to draw again (cutscenes swap in
		// their own model), and she has no business standing frozen in the shot.
		if(ms_followMuted){
			int32 n = RestorePedAtomics();
			CharLog("FOLLOW restored atomics=%d (left gameplay)", n);
		}
		ms_bPlaced = false;
		return;
	}
	ApplyFollowEnv();
	ApplyAutoTestTuning();

	uint32 now = CTimer::GetTimeInMilliseconds();
	if(ms_nPlayingStart == 0)
		ms_nPlayingStart = now;

	// Test only: flip the protagonist switch at the times REVC_CHAR_TOGGLE lists,
	// so -chartest can prove both edges without a human driving the menu.
	while(ms_toggleStep < 2 && ms_toggleMs[ms_toggleStep] &&
	      now - ms_nPlayingStart > ms_toggleMs[ms_toggleStep]){
		ms_toggleStep += 1;
		ms_followPlayer = ms_followPlayer ? 0 : 1;
		CharLog("TOGGLE step %d at %ums -> %d", ms_toggleStep,
			now - ms_nPlayingStart, ms_followPlayer);
	}

	// The debug menu binds a checkbox straight onto ms_followPlayer, so there is
	// no callback to hang the transition on. Detect the edge here instead, after
	// ApplyFollowEnv() has had its one say (a REVC_CHAR_FOLLOW=0 boot therefore
	// counts as the starting state, not as a switch).
	if(ms_lastFollow < 0){
		ms_lastFollow = ms_followPlayer;
	}else if(ms_followPlayer != ms_lastFollow){
		ms_lastFollow = ms_followPlayer;
		if(ms_followPlayer){
			// Turning her on while the renderer is off would hide the player
			// entirely - the ped is about to be muted and nothing would be drawn
			// in its place.
			if(!ToonCharTuning.enabled)
				ToonCharTuning.enabled = 1;
			ms_hiddenByMenu = 0;
			CharLog("REPLACE on: ped muted, toon character takes over");
		}else{
			int32 n = RestorePedAtomics();
			ms_hiddenByMenu = 1;
			ms_bPlaced = false;
			CharLog("REPLACE off: stock ped restored atomics=%d", n);
		}
	}

	if(!ms_followPlayer){
		// Belt and braces: the mute is re-applied every frame from FollowPlayer,
		// so a value set outside the menu would otherwise never come back.
		if(ms_followMuted)
			RestorePedAtomics();
		if(ms_hiddenByMenu)
			return;
	}

	// Test only: hold the stick forward. Idle already proves the hierarchy
	// reaches her bones, but the locomotion IFPs are a different set of channels
	// (several bones per limb, plus the root), so they get their own capture.
	// Delayed because -chartest is -watertest plus the character: for the first
	// ~18 s the harness is flying the camera over the sea and any input is
	// overwritten, and only then does it hand the player back on the beach.
	if(ms_autoWalk && now - ms_nPlayingStart > 18000){
		// -watertest pins the player in fly mode and rewrites it every frame;
		// taking it back down here (our Process runs right after the harness and
		// before the ped's own ProcessControl) drops him onto the sand so the
		// locomotion IFPs get a real capture.
		gPlayerFlyMode = 0;
		gPlayerFlyAutoLift = 0;
		CPad *pad = CPad::GetPad(0);
		if(pad != nil){
			pad->NewState.LeftStickY = 32767;
			pad->NewState.LeftStickX = 0;
		}
	}

	// Follow mode owns the transform: every frame, straight off the ped, so her
	// pose and CJ's can never disagree by a frame.
	if(ms_followPlayer){
		if(now - ms_nPlayingStart >= 1200)
			FollowPlayer();
		return;
	}

	if(ms_bPlaced && !ms_lockCamera)
		return;

	uint32 delay = gbCharAutoTest ? 2000 : 700;
	if(now - ms_nPlayingStart < delay)
		return;

	float dist = 4.6f;
	float shift = 0.0f;
	if(gbCharAutoTest){
		const char *env = getenv("REVC_CHAR_DIST");
		if(env != nil){
			float v = float(atof(env));
			if(v >= 1.0f && v <= 60.0f)
				dist = v;
		}
		// Screenshot-only: the third-person camera keeps the player model dead
		// centre, so the character has to step aside to be visible at all.
		const char *shiftEnv = getenv("REVC_CHAR_SHIFT");
		if(shiftEnv != nil){
			float v = float(atof(shiftEnv));
			if(v >= -20.0f && v <= 20.0f)
				shift = v;
		}
	}
	PlaceInFrontOfCamera(dist, shift);
}

void
CToonChar3D::Render(void)
{
	ms_nDrawCalls = 0;
	if(!ToonCharTuning.enabled || !ms_bPlaced)
		return;
	if(!EnsureInit())
		return;

	SRawCharState saved;
	CaptureState(&saved);

	rw::d3d::uploadMatrices();
	rw::d3d::setVertexShader(ms_pVS);
	rw::d3d::setVertexDeclaration(ms_pDecl);
	rw::d3d::setStreamSource(0, ms_pVB, 0, CHAR_VERTEX_STRIDE);

	// Routed through librw so its cache follows the device; a raw SetSamplerState
	// here would be skipped on restore (librw would still think the original
	// value is bound) and every later draw would inherit our clamp/linear setup.
	for(int32 stage = 0; stage < 2; stage++){
		rw::d3d::setSamplerState(stage, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
		rw::d3d::setSamplerState(stage, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
		rw::d3d::setSamplerState(stage, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR);
		rw::d3d::setSamplerState(stage, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
		rw::d3d::setSamplerState(stage, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
	}

	d3ddevice->SetRenderState(D3DRS_ZENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);

	CVector cam = TheCamera.GetPosition();

	CVector light;
	if(ToonCharTuning.trackSun){
		light = DirectionalLightDirectionForFrame;
		float len = light.Magnitude();
		if(len > 1e-5f)
			light /= len;
		else
			light = CVector(0.3f, 0.3f, 0.9f);
	}else{
		float yaw = DEGTORAD(ToonCharTuning.lightYaw);
		float pitch = DEGTORAD(ToonCharTuning.lightPitch);
		light = CVector(cosf(pitch)*cosf(yaw), cosf(pitch)*sinf(yaw), sinf(pitch));
	}

	// Cel shading consumes the sun's hue, not its absolute intensity. Vice City's
	// noonday directional colour is only ~0.62 grey; multiplying the pale Genshin
	// albedo by it dragged the face down to a muddy tan (#BDAFA0 instead of the
	// painted #E0DBD6). The direction is normalised to unit brightness so the
	// time of day still tints the character, and a small key gain restores the
	// bright, porcelain look of the reference art.
	float lr = DirectionalLightColourForFrame.red;
	float lg = DirectionalLightColourForFrame.green;
	float lb = DirectionalLightColourForFrame.blue;
	float lmax = Max(lr, Max(lg, lb));
	if(lmax < 0.02f) lmax = 0.02f;
	float key = (0.55f + 0.45f*CharClampf(lmax, 0.0f, 1.0f)) * ToonCharTuning.keyGain;
	float lightCol[4] = {
		CharClampf(lr/lmax*key, 0.0f, 1.20f),
		CharClampf(lg/lmax*key, 0.0f, 1.20f),
		CharClampf(lb/lmax*key, 0.0f, 1.20f),
		1.0f
	};
	float dir[4] = { light.x, light.y, light.z, 0.0f };
	float shadow[4] = { 0.62f, 0.66f, 0.86f, 0.0f };
	float rim[4] = { 1.00f, 0.94f, 0.82f, 0.0f };
	float camPos[4] = { cam.x, cam.y, cam.z, 1.0f };
	float outlineCol[4] = { 0.020f, 0.016f, 0.030f, 1.0f };
	float look[4] = {
		CharClampf(ToonCharTuning.ambient, 0.0f, 1.5f),
		Max(0.25f, ToonCharTuning.rimPower),
		Max(1.0f, ToonCharTuning.specPower),
		CharClampf(ToonCharTuning.shadowSoft, 0.0f, 0.49f)
	};
	float faceFwd[4];
	faceFwd[0] = -sinf(ms_curYaw);
	faceFwd[1] = cosf(ms_curYaw);
	faceFwd[2] = 0.0f;
	faceFwd[3] = CharClampf(ToonCharTuning.faceShade, 0.0f, 0.9f);
	float faceSoft = CharClampf(ToonCharTuning.faceSoft, 0.01f, 0.9f);

	d3ddevice->SetPixelShaderConstantF(96, dir, 1);
	d3ddevice->SetPixelShaderConstantF(97, lightCol, 1);
	d3ddevice->SetPixelShaderConstantF(98, shadow, 1);
	d3ddevice->SetPixelShaderConstantF(99, rim, 1);
	d3ddevice->SetPixelShaderConstantF(100, camPos, 1);
	d3ddevice->SetPixelShaderConstantF(101, outlineCol, 1);
	// This one has to be uploaded every frame. It used to be omitted, and the
	// only other writer was the blob pass below, so the shaded pass silently ran
	// with the blob's {0, 1, 1, 0.1}: zero ambient, rim and spec power pinned at
	// 1, and a 0.1 ramp edge that made Ramp softness, Ambient, Rim power and
	// Spec power look like dead sliders.
	d3ddevice->SetPixelShaderConstantF(103, look, 1);
	d3ddevice->SetPixelShaderConstantF(104, faceFwd, 1);
	float hair[4] = {
		CharClampf(ToonCharTuning.hairTintR, 0.0f, 2.0f),
		CharClampf(ToonCharTuning.hairTintG, 0.0f, 2.0f),
		CharClampf(ToonCharTuning.hairTintB, 0.0f, 2.0f),
		1.0f
	};
	d3ddevice->SetPixelShaderConstantF(106, hair, 1);
	float rampCount[4] = { float(ToonCharTuning.bands < 1 ? 1 : ToonCharTuning.bands), 0.0f, 0.0f, 0.0f };
	d3ddevice->SetPixelShaderConstantF(107, rampCount, 1);
	float faceTint4[4] = {
		CharClampf(ToonCharTuning.faceTintR, 0.0f, 1.5f),
		CharClampf(ToonCharTuning.faceTintG, 0.0f, 1.5f),
		CharClampf(ToonCharTuning.faceTintB, 0.0f, 1.5f),
		1.30f
	};
	d3ddevice->SetPixelShaderConstantF(108, faceTint4, 1);
	float extras[4] = {
		CharClampf(ToonCharTuning.nightLimit, 0.0f, 1.0f),
		CharClampf(ToonCharTuning.hairMetal, 0.0f, 2.0f),
		CharClampf(ToonCharTuning.hairMetalPower, 4.0f, 512.0f),
		0.0f
	};
	d3ddevice->SetPixelShaderConstantF(109, extras, 1);

	float idle = 0.0f;
	if(ToonCharTuning.idleBob > 0.0f){
		float t = float(CTimer::GetTimeInMilliseconds()) * 0.001f;
		idle = sinf(t*1.6f) * ToonCharTuning.idleBob;
	}
	CVector pos = ms_pos;
	pos.z += idle;

	float rows[16];
	// The mesh is in the ped DFF frame, so it needs the roll variant, and the
	// lowest authored vertex has to end up on the ground rather than the origin.
	float scale = Max(0.1f, ToonCharTuning.scale);
	CVector draw = pos;
	draw.z -= ms_meshMinY * scale;
	BuildObjectMatrixPedSpace(draw, ms_curYaw, scale, rows);
	d3ddevice->SetVertexShaderConstantF(112, rows, 4);

	// Bone block: 24 bones x 3 registers, straight columns of the retargeted
	// rotation with the translation in .w. Uploaded once per frame and shared by
	// the outline and fill passes; the blob pass switches skinning off instead.
	UpdateBones();
	// Diagnostics only in the harness: in normal play they would write to the
	// log every couple of seconds and the CPU skin costs a cached stall.
	if(gbCharAutoTest){
		LogBoneDebug();
		LogBoneMotion();
	}
	d3ddevice->SetVertexShaderConstantF(160, &ms_boneX[0][0], CHAR_MAX_BONES);
	d3ddevice->SetVertexShaderConstantF(184, &ms_boneY[0][0], CHAR_MAX_BONES);
	d3ddevice->SetVertexShaderConstantF(208, &ms_boneZ[0][0], CHAR_MAX_BONES);
	float skinOn[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
	d3ddevice->SetVertexShaderConstantF(117, skinOn, 1);

	// --- ground blob ---
	if(ToonCharTuning.blobShadow && ms_pBlobVB != nil && ms_onlySubmesh < 0){
		float brow[16];
		// 8 cm over her soles, not 3: the sand under Ocean Beach sits a couple of
		// centimetres above the ped's own sole plane, and a decal below the
		// surface loses the depth test and disappears entirely.
		CVector bpos(ms_pos.x, ms_pos.y, ms_groundZ + 0.08f);
		BuildObjectMatrix(bpos, 0.0f, 0.78f*scale, brow);
		d3ddevice->SetVertexShaderConstantF(112, brow, 4);
		float vs[4] = { 0.0f, cam.x, cam.y, cam.z };
		d3ddevice->SetVertexShaderConstantF(116, vs, 1);
		float mat[4] = { 6.0f, 0.0f, 0.0f, 0.0f };
		d3ddevice->SetPixelShaderConstantF(102, mat, 1);
		// The blob is a plain quad with no bone data: switch the skinning branch
		// off, it is restored below before the hull is drawn.
		float noSkin[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		d3ddevice->SetVertexShaderConstantF(117, noSkin, 1);
		// The blob branch returns before it reads lookParams, so there is nothing
		// to stage here - writing it would only clobber the shaded pass again.
		float misc[4] = { 0.28f, faceSoft, CharClampf(ToonCharTuning.blobOpacity, 0.0f, 1.0f), 0.0f };
		d3ddevice->SetPixelShaderConstantF(105, misc, 1);

		rw::d3d::setPixelShader(ms_pPS);
		rw::d3d::setStreamSource(0, ms_pBlobVB, 0, CHAR_VERTEX_STRIDE);
		d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
		d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
		d3ddevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
		d3ddevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
		d3ddevice->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
		d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
		d3ddevice->DrawPrimitive(D3DPT_TRIANGLEFAN, 0, 2);
		ms_nDrawCalls++;
		d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
		d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
		rw::d3d::setStreamSource(0, ms_pVB, 0, CHAR_VERTEX_STRIDE);
	}

	// --- outline hull ---
	// The blob pass replaced the per-object matrix and the skin flag; put both
	// back before the hull is extruded.
	d3ddevice->SetVertexShaderConstantF(112, rows, 4);
	d3ddevice->SetVertexShaderConstantF(117, skinOn, 1);
	float misc[4] = { 0.26f, faceSoft, CharClampf(ToonCharTuning.blobOpacity, 0.0f, 1.0f), 0.0f };
	d3ddevice->SetPixelShaderConstantF(105, misc, 1);

	if(ToonCharTuning.outline && ToonCharTuning.outlineWidth > 0.00001f){
		rw::d3d::setPixelShader(ms_pOutlinePS);
		d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
		float vs[4] = { ToonCharTuning.outlineWidth, cam.x, cam.y, cam.z };
		d3ddevice->SetVertexShaderConstantF(116, vs, 1);
		for(int32 i = 0; i < ms_nSubmesh; i++){
			const SCharSubmesh &s = ms_aSubmesh[i];
			if(ms_onlySubmesh >= 0 && i != ms_onlySubmesh)
				continue;
			if(s.outlineScale <= 0.0001f)
				continue;
			if(s.texSet < 3)
				d3ddevice->SetTexture(0, ms_aTex[s.texSet*2]);
			float f[4] = { float(s.mode), s.shadowMul, s.spec, s.rim };
			d3ddevice->SetPixelShaderConstantF(102, f, 1);
			d3ddevice->DrawPrimitive(D3DPT_TRIANGLELIST, s.firstVert, s.numVerts/3);
			ms_nDrawCalls++;
		}
	}

	// --- fill ---
	rw::d3d::setPixelShader(ms_pPS);
	float vsFill[4] = { 0.0f, cam.x, cam.y, cam.z };
	d3ddevice->SetVertexShaderConstantF(116, vsFill, 1);

	// Face decals (eyes, brows, mouth) sit a couple of millimetres off the skin,
	// which is not enough to clear the face outline hull. They get a separate
	// world matrix nudged a few millimetres toward the camera; that is far less
	// than the nose depth, so it never shows in profile.
	CVector toCam = cam - ms_pos;
	float camLen = toCam.Magnitude();
	// Unit vector toward the camera, scaled per decal below.
	CVector decalDir(0.0f, 0.0f, 0.0f);
	if(camLen > 0.01f)
		decalDir = toCam * (1.0f / camLen);
	float decalRows[16];
	memcpy(decalRows, rows, sizeof(rows));

	for(int32 pass = 0; pass < 2; pass++){
		bool wantDecal = pass == 1;
		int32 decalOrder = 0;
		if(!wantDecal)
			d3ddevice->SetVertexShaderConstantF(112, rows, 4);
		for(int32 i = 0; i < ms_nSubmesh; i++){
			const SCharSubmesh &s = ms_aSubmesh[i];
			if(ms_onlySubmesh >= 0 && i != ms_onlySubmesh)
				continue;
			if(s.texSet < 0 || s.texSet > 2)
				continue;
			if(((s.flags & 2) != 0) != wantDecal)
				continue;
			if(wantDecal){
				// Layering inside the face: each decal steps a little further
				// toward the camera in table order, so the sclera sits over the
				// eyelid plane and the iris over the sclera instead of all of
				// them fighting at the same depth.
				float push = ms_decalBase + ms_decalStep*float(decalOrder++);
				memcpy(decalRows, rows, sizeof(rows));
				decalRows[12] += decalDir.x * push;
				decalRows[13] += decalDir.y * push;
				decalRows[14] += decalDir.z * push;
				d3ddevice->SetVertexShaderConstantF(112, decalRows, 4);
			}
			d3ddevice->SetTexture(0, ms_aTex[s.texSet*2]);
			d3ddevice->SetTexture(1, ms_aTex[s.texSet*2 + 1]);
			float f[4] = { float(s.mode), s.shadowMul, s.spec*ToonCharTuning.specStrength, s.rim };
			d3ddevice->SetPixelShaderConstantF(102, f, 1);
			float misc[4] = {
				0.26f, faceSoft, CharClampf(ToonCharTuning.blobOpacity, 0.0f, 1.0f),
				((s.flags & 1) != 0) ? 1.0f : 0.0f
			};
			d3ddevice->SetPixelShaderConstantF(105, misc, 1);
			d3ddevice->SetRenderState(D3DRS_CULLMODE, (s.flags & 1) ? D3DCULL_NONE : D3DCULL_CW);
			d3ddevice->DrawPrimitive(D3DPT_TRIANGLELIST, s.firstVert, s.numVerts/3);
			ms_nDrawCalls++;
		}
	}

	RestoreState(&saved);

	uint32 now = CTimer::GetTimeInMilliseconds();
	if(now >= ms_nLastLog){
		// The autotest camera keeps easing for the whole 30 s run, so a 5 s log
		// interval means the screen position on file is up to 5 s stale - far
		// enough to point at the player's shirt instead of her face. The shot
		// plan is fixed (3/5/8/12/16/20/24/28 s), so 400 ms is enough to land a
		// line next to the frame being measured without flooding the log.
		ms_nLastLog = now + (gbCharAutoTest ? 400 : CHAR_LOG_MS);
		// Screen-space centre of the character, so the screenshot tooling does
		// not have to guess where she landed in the frame. The offset must be
		// the head's real model-space height (the 颜 submesh sits at z=1.366),
		// not a round 1.0: with 1.0 the reported point falls below the frame at
		// close range and every crop lands on the sand instead of the face.
		CVector head = ms_pos;
		head.z += 1.37f * Max(0.1f, ToonCharTuning.scale);
		CVector d = head - cam;
		CVector fwd = TheCamera.GetForward();
		float depth = DotProduct(d, fwd);
		int32 px = -1, py = -1;
		if(depth > 0.1f){
			CVector right = CrossProduct(fwd, CVector(0.0f, 0.0f, 1.0f));
			float rl = right.Magnitude();
			if(rl > 1e-4f)
				right /= rl;
			CVector up = CrossProduct(right, fwd);
			float tanV = tanf(CDraw::GetFOV()*0.5f);
			float sx = DotProduct(d, right) / (depth * tanV * (16.0f/9.0f));
			float sy = DotProduct(d, up) / (depth * tanV);
			px = int32(800.0f + sx*800.0f);
			py = int32(450.0f - sy*450.0f);
		}
		// t= is milliseconds since the autotest started, i.e. the same clock the
		// shot plan uses (SHOT_REQUEST ... at 8003ms). Without it a log line
		// cannot be matched to the frame it describes.
		CharLog("render t=%u draws=%d tris=%u pos=(%.1f %.1f %.1f) light=(%.2f %.2f %.2f) cam=(%.1f %.1f %.1f) ambient=%.2f decal=%.4f/%.4f only=%d keyCol=(%.2f %.2f %.2f) raw=(%.2f %.2f %.2f) key=%.2f ps=%d screen=(%d %d)",
			now - ms_nPlayingStart,
			int32(ms_nDrawCalls), ms_nTris, ms_pos.x, ms_pos.y, ms_pos.z,
			light.x, light.y, light.z, cam.x, cam.y, cam.z, ToonCharTuning.ambient,
			ms_decalBase, ms_decalStep, ms_onlySubmesh,
			lightCol[0], lightCol[1], lightCol[2], lr, lg, lb, key,
			ms_pPS ? 1 : 0, px, py);
	}
}

void
CToonChar3D::Shutdown(void)
{
	if(ms_pDecl){ ms_pDecl->Release(); ms_pDecl = nil; }
	if(ms_pVS){ ms_pVS->Release(); ms_pVS = nil; }
	if(ms_pPS){ ms_pPS->Release(); ms_pPS = nil; }
	if(ms_pOutlinePS){ ms_pOutlinePS->Release(); ms_pOutlinePS = nil; }
	if(ms_pVB){ ms_pVB->Release(); ms_pVB = nil; }
	if(ms_pBlobVB){ ms_pBlobVB->Release(); ms_pBlobVB = nil; }
	for(int32 i = 0; i < 6; i++)
		if(ms_aTex[i]){ ms_aTex[i]->Release(); ms_aTex[i] = nil; }
	if(ms_pWIC){ ms_pWIC->Release(); ms_pWIC = nil; }
	ms_nSubmesh = 0;
	ms_bReady = false;
	ms_bTried = false;
	ms_bPlaced = false;
}

#else // RW_D3D9

SToonCharTuning ToonCharTuning = { 0 };

void CToonChar3D::Process(void) {}
void CToonChar3D::Render(void) {}
void CToonChar3D::Shutdown(void) {}
void CToonChar3D::PlaceAtPlayer(void) {}
void CToonChar3D::PlaceInFrontOfCamera(float, float) {}
void CToonChar3D::ResetTuning(void) {}
bool CToonChar3D::IsLoaded(void) { return false; }
bool CToonChar3D::HasCharacter(void) { return false; }
int32 CToonChar3D::GetDrawCalls(void) { return 0; }
int32 CToonChar3D::GetTriangleCount(void) { return 0; }

#endif
