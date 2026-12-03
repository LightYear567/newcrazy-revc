#define WITHD3D
#include "common.h"

#if defined(RW_D3D9) && defined(_WIN32)

#include "BuildingLight3D.h"
#include "Camera.h"
#include "Lights.h"
#include "Timecycle.h"
#include "World.h"
#include "ModelInfo.h"
#include "SimpleModelInfo.h"
#include "Entity.h"
#include "ColModel.h"
#include "Game.h"
#include "Timer.h"

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

// The static map is prelit-only: DFFs in VC have no vertex normals, so
// World::enumerateLights never hands the directional light to the shared
// vertex shader and the baked shadows stay put while the sun moves. This
// module derives a flat normal per pixel from the world position derivatives
// and re-lights the map during the day. At night the prelit contribution and
// the absence of any directional term are restored bit for bit.

static const char *BUILDING_VS =
	"float4x4 combinedMat : register(c0);\n"
	"float4x4 worldMat    : register(c4);\n"
	"float4   matCol      : register(c12);\n"
	"float4   surfProps   : register(c13);\n"
	"float4   fogData     : register(c14);\n"
	"struct VS_in {\n"
	"	float4 Position : POSITION;\n"
	"	float2 TexCoord : TEXCOORD0;\n"
	"	float4 Prelight : COLOR0;\n"
	"};\n"
	"struct VS_out {\n"
	"	float4 Position  : POSITION;\n"
	"	float4 Color     : COLOR0;\n"
	"	float4 MatColor  : COLOR1;\n"
	"	float4 TexCoord0 : TEXCOORD0;\n"
	"	float4 WorldPos  : TEXCOORD1;\n"
	"};\n"
	"VS_out main(VS_in input) {\n"
	"	VS_out o;\n"
	"	o.Position = mul(combinedMat, input.Position);\n"
	"	float3 wpos = mul(worldMat, input.Position).xyz;\n"
	"	o.WorldPos = float4(wpos, surfProps.z);\n"
	"	o.Color = input.Prelight;\n"
	"	o.MatColor = matCol;\n"
	"	float fog = clamp((o.Position.w - fogData.y)*fogData.z, fogData.w, 1.0);\n"
	"	o.TexCoord0 = float4(input.TexCoord, fog, surfProps.x);\n"
	"	return o;\n"
	"}\n";

static const char *BUILDING_PS =
	"float4 fogColor : register(c0);\n"
	"float4 ambientPrelitMix : register(c64);\n"	// rgb ambient, w prelit mix
	"float4 dirColorDayK : register(c65);\n"		// rgb sun, w day factor
	"float4 sunDirection : register(c66);\n"
	"float4 cameraPos : register(c67);\n"
	"float4 debugMode : register(c68);\n"
	"float4x4 shadowMat : register(c69);\n"
	"float4 shadowParams : register(c73);\n"		// x 1/res, y res, z depth bias, w strength
	"float4 shadowWorld : register(c74);\n"		// x normal offset, y depth range
	"float4x4 nearMat : register(c75);\n"
	"float4 nearParams : register(c79);\n"		// x 1/res, y res, z depth bias, w enabled
	"float4 nearWorld : register(c80);\n"		// x normal offset, y depth range, z/w fade band
	"float4 nearCenter : register(c81);\n"		// xyz main camera, w enabled
	"float4 farCenter : register(c82);\n"		// xyz far cascade origin
	"sampler2D tex0 : register(s0);\n"
	"sampler2D shadowMap : register(s3);\n"
	"sampler2D nearMap : register(s4);\n"
	"struct PS_in {\n"
	"	float4 Color     : COLOR0;\n"
	"	float4 MatColor  : COLOR1;\n"
	"	float4 TexCoord0 : TEXCOORD0;\n"
	"	float4 WorldPos  : TEXCOORD1;\n"
	"};\n"
	"float SampleShadow(float3 wp, float3 n, float ndl) {\n"
	"	if(shadowParams.w <= 0.0) return 1.0;\n"
	"	float3 p = wp + n * shadowWorld.x;\n"
	"	float4 clip = mul(shadowMat, float4(p, 1.0));\n"
	"	if(clip.w <= 0.0) return 1.0;\n"
	"	float3 ndc = clip.xyz / clip.w;\n"
	"	if(ndc.x <= -1.0 || ndc.x >= 1.0 || ndc.y <= -1.0 || ndc.y >= 1.0 ||\n"
	"	   ndc.z <= 0.0 || ndc.z >= 1.0) return 1.0;\n"
	"	float fade = 1.0 - smoothstep(shadowWorld.z, shadowWorld.w, distance(wp, farCenter.xyz));\n"
	"	if(fade <= 0.0) return 1.0;\n"
	"	float2 uv = float2(ndc.x*0.5 + 0.5, 0.5 - ndc.y*0.5);\n"
	"	float2 texel = shadowParams.xx;\n"
	"	float2 tc = floor(uv * shadowParams.y - 0.5);\n"
	"	float2 base = (tc + 0.5) * texel;\n"
	"	float depth = ndc.z - shadowParams.z * (1.0 + 2.0*(1.0 - ndl));\n"
	"	float lit = 0.0;\n"
	"	if(debugMode.y > 0.5) {\n"
	"		[unroll] for(int yb = 0; yb < 2; yb++)\n"
	"		[unroll] for(int xb = 0; xb < 2; xb++){\n"
	"			float2 o = (float2((float)xb, (float)yb) - 0.5) * texel;\n"
	"			lit += (depth <= tex2Dlod(shadowMap, float4(uv + o, 0.0, 0.0)).r) ? 1.0 : 0.0;\n"
	"		}\n"
	"		return 1.0 - (1.0 - lit/4.0) * shadowParams.w * fade;\n"
	"	}\n"
	"	[unroll] for(int yy = -1; yy <= 1; yy++)\n"
	"	[unroll] for(int xx = -1; xx <= 1; xx++){\n"
	"		float2 o = float2((float)xx, (float)yy) * texel;\n"
	"		lit += (depth <= tex2Dlod(shadowMap, float4(base + o, 0.0, 0.0)).r) ? 1.0 : 0.0;\n"
	"	}\n"
	"	return 1.0 - (1.0 - lit/9.0) * shadowParams.w * fade;\n"
	"}\n"
	"float SampleShadowNear(float3 wp, float3 n, float ndl) {\n"
	"	if(nearParams.w <= 0.0) return 1.0;\n"
	"	float3 p = wp + n * nearWorld.x;\n"
	"	float4 clip = mul(nearMat, float4(p, 1.0));\n"
	"	if(clip.w <= 0.0) return 1.0;\n"
	"	float3 ndc = clip.xyz / clip.w;\n"
	"	if(ndc.x <= -1.0 || ndc.x >= 1.0 || ndc.y <= -1.0 || ndc.y >= 1.0 ||\n"
	"	   ndc.z <= 0.0 || ndc.z >= 1.0) return 1.0;\n"
	"	float2 uv = float2(ndc.x*0.5 + 0.5, 0.5 - ndc.y*0.5);\n"
	"	float2 texel = nearParams.xx;\n"
	"	float2 tc = floor(uv * nearParams.y - 0.5);\n"
	"	float2 base = (tc + 0.5) * texel;\n"
	"	float depth = ndc.z - nearParams.z * (1.0 + 2.0*(1.0 - ndl));\n"
	"	float lit = 0.0;\n"
	"	if(debugMode.y > 0.5) {\n"
	"		[unroll] for(int yb = 0; yb < 2; yb++)\n"
	"		[unroll] for(int xb = 0; xb < 2; xb++){\n"
	"			float2 o = (float2((float)xb, (float)yb) - 0.5) * texel;\n"
	"			lit += (depth <= tex2Dlod(nearMap, float4(uv + o, 0.0, 0.0)).r) ? 1.0 : 0.0;\n"
	"		}\n"
	"		return 1.0 - (1.0 - lit/4.0) * nearParams.w;\n"
	"	}\n"
	"	[unroll] for(int yy = -1; yy <= 1; yy++)\n"
	"	[unroll] for(int xx = -1; xx <= 1; xx++){\n"
	"		float2 o = float2((float)xx, (float)yy) * texel;\n"
	"		lit += (depth <= tex2Dlod(nearMap, float4(base + o, 0.0, 0.0)).r) ? 1.0 : 0.0;\n"
	"	}\n"
	"	return 1.0 - (1.0 - lit/9.0) * nearParams.w;\n"
	"}\n"
	"float4 main(PS_in input) : COLOR {\n"
	"	float3 dpdx = ddx(input.WorldPos.xyz);\n"
	"	float3 dpdy = ddy(input.WorldPos.xyz);\n"
	"	float3 N = cross(dpdx, dpdy);\n"
	"	N *= rsqrt(max(dot(N, N), 1e-12));\n"
	"	float3 V = cameraPos.xyz - input.WorldPos.xyz;\n"
	"	if(dot(N, V) < 0.0) N = -N;\n"
	"	float ndl = saturate(dot(N, sunDirection.xyz));\n"
	"	float farShadow = SampleShadow(input.WorldPos.xyz, N, ndl);\n"
	"	float nearShadow = 1.0;\n"
	"	float shadow = farShadow;\n"
	"	if(nearCenter.w > 0.0) {\n"
	"		float d = distance(input.WorldPos.xyz, nearCenter.xyz);\n"
	"		float w = 1.0 - smoothstep(nearWorld.z, nearWorld.w, d);\n"
	"		if(w > 0.0) {\n"
	"			nearShadow = SampleShadowNear(input.WorldPos.xyz, N, ndl);\n"
	"			shadow = lerp(shadow, min(shadow, nearShadow), w);\n"
	"		}\n"
	"	}\n"
	"	if(debugMode.x > 12.5) return float4(nearShadow, nearShadow, nearShadow, 1.0);\n"
	"	if(debugMode.x > 11.5) return float4(farShadow, farShadow, farShadow, 1.0);\n"
	"	if(debugMode.x > 9.5) {\n"
	"		float4 c = mul(shadowMat, float4(input.WorldPos.xyz, 1.0));\n"
	"		float3 d = c.xyz / c.w;\n"
	"		float2 uv = float2(d.x*0.5 + 0.5, 0.5 - d.y*0.5);\n"
	"		return float4(tex2Dlod(shadowMap, float4(uv, 0.0, 0.0)).rrr, 1.0);\n"
	"	}\n"
	"	if(debugMode.x > 8.5) {\n"
	"		float4 c = mul(shadowMat, float4(input.WorldPos.xyz, 1.0));\n"
	"		float3 d = c.xyz / c.w;\n"
	"		float2 uv = float2(d.x*0.5 + 0.5, 0.5 - d.y*0.5);\n"
	"		return float4(uv, 0.0, 1.0);\n"
	"	}\n"
	"	if(debugMode.x > 7.5) return float4(shadow, shadow, shadow, 1.0);\n"
	"	if(debugMode.x > 6.5) return float4(1.0, 0.0, 1.0, 1.0);\n"
	"	if(debugMode.x > 5.5) return input.MatColor;\n"
	"	if(debugMode.x > 3.5) { float4 t = tex2D(tex0, input.TexCoord0.xy); return float4(t.rgb, 1.0); }\n"
	"	if(debugMode.x > 2.5) return float4(input.Color.rgb, 1.0);\n"
	"	if(debugMode.x > 1.5) return float4(N*0.5 + 0.5, 1.0);\n"
	"	if(debugMode.x > 0.5) return float4(ndl, ndl, ndl, 1.0);\n"
	"	float3 lit = input.Color.rgb * ambientPrelitMix.w;\n"
	"	lit += ambientPrelitMix.rgb * input.TexCoord0.w;\n"
	"	lit += dirColorDayK.rgb * (ndl * dirColorDayK.w * input.WorldPos.w * shadow);\n"
	"	lit = saturate(lit) * input.MatColor.rgb;\n"
	"	if(debugMode.x > 4.5) return float4(lit, 1.0);\n"
	"	float4 color = float4(lit, input.Color.a * input.MatColor.a);\n"
	"#ifdef TEX\n"
	"	color *= tex2D(tex0, input.TexCoord0.xy);\n"
	"#endif\n"
	"	color.rgb = lerp(fogColor.rgb, color.rgb, input.TexCoord0.z);\n"
	"	return color;\n"
	"}\n";

// The sun shadow pass renders building geometry from the light's point of
// view into a small depth-only target. Every pixel stores linear ortho depth
// in R32F; the main shader compares it with the receiver's light-space depth.
static const char *SHADOW_VS =
	"float4x4 lightWorld : register(c0);\n"
	"struct VS_in {\n"
	"	float4 Position : POSITION;\n"
	"};\n"
	"struct VS_out {\n"
	"	float4 Position : POSITION;\n"
	"	float  Depth    : TEXCOORD0;\n"
	"};\n"
	"VS_out main(VS_in input) {\n"
	"	VS_out o;\n"
	"	o.Position = mul(lightWorld, input.Position);\n"
	"	o.Depth = o.Position.z / o.Position.w;\n"
	"	return o;\n"
	"}\n";

static const char *SHADOW_PS =
	"struct PS_in {\n"
	"	float Depth : TEXCOORD0;\n"
	"};\n"
	"float4 main(PS_in input) : COLOR {\n"
	"	return float4(input.Depth, 0.0, 0.0, 1.0);\n"
	"}\n";

static void *ms_pVS;
static void *ms_pTexPS;
static void *ms_pPS;
static bool ms_bReady;
static bool ms_bFailed;
static bool ms_bDisabled;
static bool ms_bCheckedCommandLine;

static float ms_prelitDay = 0.15f;
static float ms_sunScale = 1.0f;
static float ms_debugMode = 0.0f;

// Two sun cascades, both orthographic views along the sun. The far cascade is
// a camera-centred square (1400 m) and the near one a smaller, sharper square
// (500 m) around the player. Each cascade owns two atlases: tiles are copied
// into the hidden one and the pair swaps when a cycle completes, so the
// shader never samples a half-rebuilt or mixed-snapshot map. Casters are drawn
// into a tile-sized R32F target (with its own depth buffer) and copied with
// StretchRect; this keeps the clear local even though a D3D9 depth clear
// cannot be restricted to a rectangle. One tile per frame keeps the work
// inside the display's refresh budget.
#define SHADOW_TILES 8
#define SHADOW_TILE_COUNT (SHADOW_TILES*SHADOW_TILES)
#define NEAR_TILES 4
#define NEAR_TILE_COUNT (NEAR_TILES*NEAR_TILES)
#define FAR_SHADOW_EXTENT 1400.0f
#define FAR_SHADOW_FADE0 480.0f
#define FAR_SHADOW_FADE1 650.0f
#define NEAR_SHADOW_EXTENT 320.0f
#define NEAR_SHADOW_FADE0 110.0f
#define NEAR_SHADOW_FADE1 155.0f
// Below ~3 degrees of elevation the ortho projection of the map degenerates
// into kilometre-long slivers, so shadows fade out before that happens.
#define SUN_FADE0 0.05f
#define SUN_FADE1 0.20f
static void *ms_pShadowVS;
static void *ms_pShadowPS;
static IDirect3DTexture9 *ms_pFarAtlas[2];
static IDirect3DSurface9 *ms_pFarAtlasSurf[2];
static int ms_farRead;
static int ms_farBuild;
static IDirect3DTexture9 *ms_pNearAtlas[2];
static IDirect3DSurface9 *ms_pNearAtlasSurf[2];
static int ms_nearRead;
static int ms_nearBuild;
static IDirect3DTexture9 *ms_pShadowTileTex;
static IDirect3DSurface9 *ms_pShadowTileSurf;
static IDirect3DSurface9 *ms_pShadowTileDepth;
static IDirect3DVertexDeclaration9 *ms_pShadowResetDecl;
static int ms_shadowRes;
static int ms_shadowTileSize;
static int ms_shadowTile;
static int ms_nearRes;
static int ms_nearTileSize;
static int ms_nearTile;
static bool ms_shadowReady;
static bool ms_shadowActive;
static bool ms_nearActive;
static bool ms_nearDisabled;
static bool ms_shadowsDisabled;
static bool ms_shadowFailed;
static uint32 ms_shadowBoundFrame;
static uint32 ms_lastShadowFrame;
static float ms_shadowStrength = 1.0f;
static float ms_shadowBias = 1.0f;
static float ms_shadowNormalOffset = 1.0f;
static float ms_shadowVP[16];
static float ms_nearVP[16];
static float ms_shadowWorldTexel = 1.0f;
static float ms_nearWorldTexel = 1.0f;
static float ms_shadowDepthRange = 1.0f;
static float ms_nearDepthRange = 1.0f;
static float ms_sunFade = 1.0f;
static bool ms_shadowLinear;
static uint32 ms_shadowCasters;
static uint32 ms_shadowMissAtomic;
static uint32 ms_shadowDraws;
static uint32 ms_nearCasters;
static uint32 ms_nearDraws;
static uint32 ms_shadowTick;
static uint32 ms_farCycleStarts;
static uint32 ms_nearCycleStarts;
static float ms_farTileMs;
static float ms_nearTileMs;
static bool ms_dbgTileLogged;
// A cycle is rebuilt whenever the sun moved enough; the near cascade also
// follows the player. All tiles of a cycle share one frozen snapshot and one
// atlas pair, so the map stays geometrically consistent while it rebuilds.
// Between cycles no shadow work is done at all.
static float ms_sunStepDeg = 1.5f;
static float ms_nearSunStepDeg = 3.0f;
static float ms_nearRecenter = 25.0f;
static float ms_farRecenter = 150.0f;
static CVector ms_farSunSnap;
static CVector ms_nearSunSnap;
static CVector ms_farOrigin;
static CVector ms_farBuildOrigin;
static CVector ms_nearOrigin;
static CVector ms_nearBuildOrigin;
static bool ms_farCycleActive;
static bool ms_farCycleValid;
static bool ms_nearCycleActive;
static bool ms_nearCycleValid;

static FILE *ms_pLog;

struct ShaderConstants
{
	float ambient[4];
	float dir[4];
	float sun[4];
	float cam[4];
	float debug[4];
	float shadowMat[16];
	float shadowParams[4];
	float shadowWorld[4];
	float nearMat[16];
	float nearParams[4];
	float nearWorld[4];
	float nearCenter[4];
	float farCenter[4];
	bool valid;
};

static ShaderConstants ms_last;

static void
Log(const char *fmt, ...)
{
	if(ms_pLog == nil)
		ms_pLog = fopen("reVC-buildings.log", "a");
	if(ms_pLog == nil)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(ms_pLog, fmt, ap);
	va_end(ap);
	fputc('\n', ms_pLog);
	fflush(ms_pLog);
}

static void *
CompileShader(const char *src, const char *profile, bool textured, bool vertex)
{
	typedef long (__stdcall *CompileFn)(const void *srcData, size_t srcSize, const char *name,
		const void *defines, const void *include, const char *entry, const char *target,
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
		Log("shader %s failed: no D3D compiler", profile);
		return nil;
	}

	// Same layout as D3D_SHADER_MACRO; the DX8-era d3d9.h in this tree does
	// not declare the D3D10 name.
	struct ShaderMacro { const char *Name; const char *Definition; };
	void *code = nil;
	void *errors = nil;
	ShaderMacro macros[2] = { { "TEX", "" }, { nil, nil } };
	long hr = sCompile(src, strlen(src), "buildinglight3d", textured ? macros : nil, nil, "main", profile, 0, 0, &code, &errors);
	if(hr < 0 || code == nil){
		Log("shader %s failed (hr=0x%08x)", profile, (unsigned)hr);
		if(errors){
			void **vt = *(void***)errors;
			const char *msg = (const char*)((BufFn)vt[3])(errors);
			if(msg != nil && *msg)
				Log("shader %s: %s", profile, msg);
			((ReleaseFn)vt[2])(errors);
		}
		return nil;
	}
	void **vt = *(void***)code;
	void *bytes = ((BufFn)vt[3])(code);
	void *shader = vertex ? rw::d3d::createVertexShader(bytes)
	                      : rw::d3d::createPixelShader(bytes);
	((ReleaseFn)vt[2])(code);
	if(shader == nil)
		Log("shader %s: device rejected the bytecode", profile);
	return shader;
}

static void
ReleaseShadowResources(void)
{
	if(ms_pShadowTileDepth){ ms_pShadowTileDepth->Release(); ms_pShadowTileDepth = nil; }
	if(ms_pShadowTileSurf){ ms_pShadowTileSurf->Release(); ms_pShadowTileSurf = nil; }
	if(ms_pShadowTileTex){ ms_pShadowTileTex->Release(); ms_pShadowTileTex = nil; }
	if(ms_pShadowResetDecl){ ms_pShadowResetDecl->Release(); ms_pShadowResetDecl = nil; }
	for(int i = 0; i < 2; i++){
		if(ms_pFarAtlasSurf[i]){ ms_pFarAtlasSurf[i]->Release(); ms_pFarAtlasSurf[i] = nil; }
		if(ms_pFarAtlas[i]){ ms_pFarAtlas[i]->Release(); ms_pFarAtlas[i] = nil; }
	}
	for(int i = 0; i < 2; i++){
		if(ms_pNearAtlasSurf[i]){ ms_pNearAtlasSurf[i]->Release(); ms_pNearAtlasSurf[i] = nil; }
		if(ms_pNearAtlas[i]){ ms_pNearAtlas[i]->Release(); ms_pNearAtlas[i] = nil; }
	}
	ms_farRead = 0;
	ms_farBuild = 1;
	ms_nearRead = 0;
	ms_nearBuild = 1;
	if(rw::d3d::d3ddevice){
		rw::d3d::d3ddevice->SetTexture(3, nil);
		rw::d3d::d3ddevice->SetTexture(4, nil);
	}
	ms_shadowReady = false;
	ms_shadowActive = false;
	ms_nearActive = false;
	// Freshly created atlases are all "no occluder"; force both cascades to
	// rebuild even if the sun and camera did not move (device reset, init).
	ms_farCycleActive = false;
	ms_nearCycleActive = false;
	ms_farCycleValid = false;
	ms_nearCycleValid = false;
	ms_shadowBoundFrame = 0;
}

// Clear one shadow target to "no occluder" by drawing a full-viewport quad
// that writes depth 1.0 and colour 1.0. A D3DCLEAR color value is not reliably
// converted for an R32F target, and a depth clear cannot be restricted to a
// sub-rect, so the quad is the portable reset for both.
static void
DrawShadowResetQuad(void)
{
	static const float verts[4][3] = {
		{ -1.0f, -1.0f, 1.0f },
		{  1.0f, -1.0f, 1.0f },
		{ -1.0f,  1.0f, 1.0f },
		{  1.0f,  1.0f, 1.0f }
	};
	float ident[16] = {
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		0.0f, 0.0f, 0.0f, 1.0f
	};
	rw::d3d::d3ddevice->SetVertexShaderConstantF(0, ident, 4);
	rw::d3d::setVertexDeclaration(ms_pShadowResetDecl);
	rw::d3d::d3ddevice->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, 3*sizeof(float));
}

#ifndef D3DUSAGE_QUERY_FILTER
#define D3DUSAGE_QUERY_FILTER 0x00100000L
#endif

static bool
EnsureShadowResources(void)
{
	if(ms_shadowReady)
		return true;
	if(ms_shadowsDisabled || ms_shadowFailed || ms_pShadowVS == nil || ms_pShadowPS == nil)
		return false;
	if(rw::d3d::d3ddevice == nil)
		return false;
	HRESULT coop = rw::d3d::d3ddevice->TestCooperativeLevel();
	if(coop == D3DERR_DEVICELOST || coop == D3DERR_DEVICENOTRESET){
		ReleaseShadowResources();
		return false;
	}

	// Linear filtering of R32F is optional in D3D9. When present the receiver
	// uses 2x2 bilinear PCF, which turns the texel stair-steps of the point
	// path into a smooth one-texel penumbra.
	ms_shadowLinear = false;
	IDirect3D9 *d3d = nil;
	if(SUCCEEDED(rw::d3d::d3ddevice->GetDirect3D(&d3d)) && d3d){
		D3DCAPS9 caps;
		rw::d3d::d3ddevice->GetDeviceCaps(&caps);
		ms_shadowLinear = SUCCEEDED(d3d->CheckDeviceFormat(caps.AdapterOrdinal,
			caps.DeviceType, D3DFMT_X8R8G8B8, D3DUSAGE_QUERY_FILTER,
			D3DRTYPE_TEXTURE, D3DFMT_R32F));
		d3d->Release();
	}

	int res = 4096;
	const char *resEnv = getenv("REVC_SHADOW_RES");
	if(resEnv != nil){
		res = atoi(resEnv);
		if(res < 512) res = 512;
		if(res > 8192) res = 8192;
		res = (res / SHADOW_TILES) * SHADOW_TILES;
	}
	int tileSize = res / SHADOW_TILES;

	int nres = res;
	const char *nresEnv = getenv("REVC_SHADOW_NEAR_RES");
	if(nresEnv != nil){
		nres = atoi(nresEnv);
		if(nres < 512) nres = 512;
		if(nres > 4096) nres = 4096;
		nres = (nres / NEAR_TILES) * NEAR_TILES;
	}
	if(nres > res){
		nres = res;
	}
	int nearTileSize = nres / NEAR_TILES;

	IDirect3DTexture9 *atlas = nil;
	IDirect3DSurface9 *atlasSurf = nil;
	IDirect3DTexture9 *atlas2 = nil;
	IDirect3DSurface9 *atlasSurf2 = nil;
	IDirect3DTexture9 *nearAtlas = nil;
	IDirect3DSurface9 *nearSurf = nil;
	IDirect3DTexture9 *nearAtlas2 = nil;
	IDirect3DSurface9 *nearSurf2 = nil;
	IDirect3DTexture9 *tileTex = nil;
	IDirect3DSurface9 *tileSurf = nil;
	IDirect3DSurface9 *tileDepth = nil;

	HRESULT hr = rw::d3d::d3ddevice->CreateTexture(res, res, 1, D3DUSAGE_RENDERTARGET,
		D3DFMT_R32F, D3DPOOL_DEFAULT, &atlas, nil);
	if(SUCCEEDED(hr) && atlas)
		hr = atlas->GetSurfaceLevel(0, &atlasSurf);
	if(FAILED(hr) || atlasSurf == nil){
		Log("shadow: atlas CreateTexture %dx%d failed hr=0x%08X", res, res, (unsigned)hr);
		if(atlasSurf) atlasSurf->Release();
		if(atlas) atlas->Release();
		ms_shadowFailed = true;
		return false;
	}

	// Far cascade is double buffered for the same reason as the near one:
	// while a camera/sun cycle rebuilds 64 tiles, the shader keeps reading the
	// previous complete atlas instead of a mixture of old and new tiles.
	hr = rw::d3d::d3ddevice->CreateTexture(res, res, 1, D3DUSAGE_RENDERTARGET,
		D3DFMT_R32F, D3DPOOL_DEFAULT, &atlas2, nil);
	if(SUCCEEDED(hr) && atlas2)
		hr = atlas2->GetSurfaceLevel(0, &atlasSurf2);
	if(FAILED(hr) || atlasSurf2 == nil){
		Log("shadow: second far atlas %dx%d failed hr=0x%08X", res, res, (unsigned)hr);
		if(atlasSurf2) atlasSurf2->Release();
		if(atlas2) atlas2->Release();
		atlasSurf->Release();
		atlas->Release();
		ms_shadowFailed = true;
		return false;
	}

	// The tile target must fit the larger of the two tile sizes (near uses
	// 4x4 blocks, far uses 8x8, so near tiles are the bigger ones).
	int maxTileSize = tileSize > nearTileSize ? tileSize : nearTileSize;

	// Two near atlases: the readable one stays bound while the other is being
	// rebuilt for a new camera origin, then they swap. Without that the shader
	// would sample half-updated tiles during every rebuild.
	hr = rw::d3d::d3ddevice->CreateTexture(nres, nres, 1, D3DUSAGE_RENDERTARGET,
		D3DFMT_R32F, D3DPOOL_DEFAULT, &nearAtlas, nil);
	if(SUCCEEDED(hr) && nearAtlas)
		hr = nearAtlas->GetSurfaceLevel(0, &nearSurf);
	if(SUCCEEDED(hr) && nearSurf)
		hr = rw::d3d::d3ddevice->CreateTexture(nres, nres, 1, D3DUSAGE_RENDERTARGET,
			D3DFMT_R32F, D3DPOOL_DEFAULT, &nearAtlas2, nil);
	if(SUCCEEDED(hr) && nearAtlas2)
		hr = nearAtlas2->GetSurfaceLevel(0, &nearSurf2);
	if(FAILED(hr) || nearSurf == nil || nearSurf2 == nil){
		Log("shadow: isNear atlas CreateTexture %dx%d failed hr=0x%08X, isNear off", nres, nres, (unsigned)hr);
		if(nearSurf2) nearSurf2->Release();
		if(nearAtlas2) nearAtlas2->Release();
		if(nearSurf) nearSurf->Release();
		if(nearAtlas) nearAtlas->Release();
		nearAtlas = nil;
		nearSurf = nil;
		nearAtlas2 = nil;
		nearSurf2 = nil;
		ms_nearDisabled = true;
		nres = 0;
		nearTileSize = 0;
	}

	hr = rw::d3d::d3ddevice->CreateTexture(maxTileSize, maxTileSize, 1, D3DUSAGE_RENDERTARGET,
		D3DFMT_R32F, D3DPOOL_DEFAULT, &tileTex, nil);
	if(SUCCEEDED(hr) && tileTex)
		hr = tileTex->GetSurfaceLevel(0, &tileSurf);
	if(FAILED(hr) || tileSurf == nil){
		Log("shadow: tile CreateTexture %dx%d failed hr=0x%08X", maxTileSize, maxTileSize, (unsigned)hr);
		if(tileSurf) tileSurf->Release();
		if(tileTex) tileTex->Release();
		atlasSurf2->Release();
		atlas2->Release();
		atlasSurf->Release();
		atlas->Release();
		if(nearSurf2) nearSurf2->Release();
		if(nearAtlas2) nearAtlas2->Release();
		if(nearSurf) nearSurf->Release();
		if(nearAtlas) nearAtlas->Release();
		ms_shadowFailed = true;
		return false;
	}

	hr = rw::d3d::d3ddevice->CreateDepthStencilSurface(maxTileSize, maxTileSize, D3DFMT_D24S8,
		D3DMULTISAMPLE_NONE, 0, FALSE, &tileDepth, nil);
	if(FAILED(hr) || tileDepth == nil){
		Log("shadow: tile depth CreateDepthStencilSurface failed hr=0x%08X", (unsigned)hr);
		if(tileDepth) tileDepth->Release();
		tileSurf->Release();
		tileTex->Release();
		atlasSurf2->Release();
		atlas2->Release();
		atlasSurf->Release();
		atlas->Release();
		if(nearSurf2) nearSurf2->Release();
		if(nearAtlas2) nearAtlas2->Release();
		if(nearSurf) nearSurf->Release();
		if(nearAtlas) nearAtlas->Release();
		ms_shadowFailed = true;
		return false;
	}

	D3DVERTEXELEMENT9 elems[] = {
		{ 0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		D3DDECL_END()
	};
	hr = rw::d3d::d3ddevice->CreateVertexDeclaration(elems, &ms_pShadowResetDecl);
	if(FAILED(hr) || ms_pShadowResetDecl == nil){
		Log("shadow: reset declaration failed hr=0x%08X", (unsigned)hr);
		tileDepth->Release();
		tileSurf->Release();
		tileTex->Release();
		atlasSurf2->Release();
		atlas2->Release();
		atlasSurf->Release();
		atlas->Release();
		if(nearSurf2) nearSurf2->Release();
		if(nearAtlas2) nearAtlas2->Release();
		if(nearSurf) nearSurf->Release();
		if(nearAtlas) nearAtlas->Release();
		ms_shadowFailed = true;
		return false;
	}

	rw::d3d::flushCache();
	IDirect3DSurface9 *oldRT = nil;
	IDirect3DSurface9 *oldDS = nil;
	rw::d3d::d3ddevice->GetRenderTarget(0, &oldRT);
	rw::d3d::d3ddevice->GetDepthStencilSurface(&oldDS);
	D3DVIEWPORT9 oldVP;
	rw::d3d::d3ddevice->GetViewport(&oldVP);

	DWORD oldZEn, oldZWr, oldZFunc, oldBlend, oldAlphaTest, oldCull, oldColorWrite;
	rw::d3d::d3ddevice->GetRenderState(D3DRS_ZENABLE, &oldZEn);
	rw::d3d::d3ddevice->GetRenderState(D3DRS_ZWRITEENABLE, &oldZWr);
	rw::d3d::d3ddevice->GetRenderState(D3DRS_ZFUNC, &oldZFunc);
	rw::d3d::d3ddevice->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldBlend);
	rw::d3d::d3ddevice->GetRenderState(D3DRS_ALPHATESTENABLE, &oldAlphaTest);
	rw::d3d::d3ddevice->GetRenderState(D3DRS_CULLMODE, &oldCull);
	rw::d3d::d3ddevice->GetRenderState(D3DRS_COLORWRITEENABLE, &oldColorWrite);

	rw::d3d::d3ddevice->SetRenderTarget(0, atlasSurf);
	rw::d3d::d3ddevice->SetDepthStencilSurface(nil);
	D3DVIEWPORT9 vp = { 0, 0, (DWORD)res, (DWORD)res, 0.0f, 1.0f };
	rw::d3d::d3ddevice->SetViewport(&vp);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ZENABLE, TRUE);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_COLORWRITEENABLE,
		D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
		D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
	rw::d3d::setVertexShader(ms_pShadowVS);
	rw::d3d::setPixelShader(ms_pShadowPS);
	DrawShadowResetQuad();
	rw::d3d::d3ddevice->SetRenderTarget(0, atlasSurf2);
	DrawShadowResetQuad();
	if(nearSurf){
		rw::d3d::d3ddevice->SetRenderTarget(0, nearSurf);
		D3DVIEWPORT9 nvp = { 0, 0, (DWORD)nres, (DWORD)nres, 0.0f, 1.0f };
		rw::d3d::d3ddevice->SetViewport(&nvp);
		DrawShadowResetQuad();
		rw::d3d::d3ddevice->SetRenderTarget(0, nearSurf2);
		DrawShadowResetQuad();
	}

	rw::d3d::setVertexShader(nil);
	rw::d3d::setPixelShader(nil);
	rw::d3d::setVertexDeclaration(nil);
	rw::d3d::d3ddevice->SetRenderTarget(0, oldRT);
	rw::d3d::d3ddevice->SetDepthStencilSurface(oldDS);
	rw::d3d::d3ddevice->SetViewport(&oldVP);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ZENABLE, oldZEn);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, oldZWr);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ZFUNC, oldZFunc);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, oldBlend);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, oldAlphaTest);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_CULLMODE, oldCull);
	rw::d3d::d3ddevice->SetRenderState(D3DRS_COLORWRITEENABLE, oldColorWrite);
	if(oldRT) oldRT->Release();
	if(oldDS) oldDS->Release();

	rw::d3d::d3ddevice->SetTexture(3, atlas);
	D3DTEXTUREFILTERTYPE shadowFilter = ms_shadowLinear ? D3DTEXF_LINEAR : D3DTEXF_POINT;
	rw::d3d::d3ddevice->SetSamplerState(3, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
	rw::d3d::d3ddevice->SetSamplerState(3, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
	rw::d3d::d3ddevice->SetSamplerState(3, D3DSAMP_MINFILTER, shadowFilter);
	rw::d3d::d3ddevice->SetSamplerState(3, D3DSAMP_MAGFILTER, shadowFilter);
	rw::d3d::d3ddevice->SetSamplerState(3, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	if(nearAtlas){
		rw::d3d::d3ddevice->SetTexture(4, nearAtlas);
		rw::d3d::d3ddevice->SetSamplerState(4, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
		rw::d3d::d3ddevice->SetSamplerState(4, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
		rw::d3d::d3ddevice->SetSamplerState(4, D3DSAMP_MINFILTER, shadowFilter);
		rw::d3d::d3ddevice->SetSamplerState(4, D3DSAMP_MAGFILTER, shadowFilter);
		rw::d3d::d3ddevice->SetSamplerState(4, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	}

	ms_pFarAtlas[0] = atlas;
	ms_pFarAtlasSurf[0] = atlasSurf;
	ms_pFarAtlas[1] = atlas2;
	ms_pFarAtlasSurf[1] = atlasSurf2;
	ms_farRead = 0;
	ms_farBuild = 1;
	ms_pNearAtlas[0] = nearAtlas;
	ms_pNearAtlasSurf[0] = nearSurf;
	ms_pNearAtlas[1] = nearAtlas2;
	ms_pNearAtlasSurf[1] = nearSurf2;
	ms_nearRead = 0;
	ms_nearBuild = 1;
	ms_pShadowTileTex = tileTex;
	ms_pShadowTileSurf = tileSurf;
	ms_pShadowTileDepth = tileDepth;
	ms_shadowRes = res;
	ms_shadowTileSize = tileSize;
	ms_shadowTile = 0;
	ms_nearRes = nres;
	ms_nearTileSize = nearTileSize;
	ms_nearTile = 0;
	ms_shadowReady = true;
	ms_shadowBoundFrame = CTimer::GetFrameCounter();
	Log("shadow: far %dx%d tiles=%d tile=%d near %dx%d tiles=%d tile=%d linear=%d",
		res, res, SHADOW_TILE_COUNT, tileSize, nres, nres, NEAR_TILE_COUNT, nearTileSize,
		ms_shadowLinear ? 1 : 0);
	return true;
}

void
BuildingLight3D::Init(void)
{
	if(ms_bReady || ms_bFailed || ms_bDisabled)
		return;
	if(rw::d3d::d3ddevice == nil)
		return;

	if(!ms_bCheckedCommandLine){
		ms_bCheckedCommandLine = true;
		const char *cl = GetCommandLineA();
		if(cl && strstr(cl, "-nobuildinglight")){
			ms_bDisabled = true;
			Log("disabled by -nobuildinglight");
			return;
		}
		const char *prelit = getenv("REVC_BUILDING_PRELIT_DAY");
		if(prelit != nil)
			ms_prelitDay = (float)atof(prelit);
		if(ms_prelitDay < 0.0f) ms_prelitDay = 0.0f;
		if(ms_prelitDay > 1.0f) ms_prelitDay = 1.0f;
		const char *sun = getenv("REVC_BUILDING_SUN");
		if(sun != nil)
			ms_sunScale = (float)atof(sun);
		if(ms_sunScale < 0.0f) ms_sunScale = 0.0f;
		const char *dbg = getenv("REVC_BUILDING_DEBUG");
		if(dbg != nil)
			ms_debugMode = (float)atof(dbg);
		// Sun shadows are shelved: the compiled default is off, and only an
		// explicit REVC_SHADOWS=1 re-enables the experimental cascades for
		// local comparison. The dynamic daylight lighting below stays active.
		ms_shadowsDisabled = true;
		const char *shadows = getenv("REVC_SHADOWS");
		if(shadows != nil && atoi(shadows) != 0)
			ms_shadowsDisabled = false;
		const char *nearCascade = getenv("REVC_SHADOW_NEAR");
		if(nearCascade != nil && atoi(nearCascade) == 0)
			ms_nearDisabled = true;
		if(cl && (strstr(cl, "-noshadows") || strstr(cl, "-nobuildingshadow")))
			ms_shadowsDisabled = true;
		const char *bias = getenv("REVC_SHADOW_BIAS");
		if(bias != nil){
			ms_shadowBias = (float)atof(bias);
			if(ms_shadowBias < 0.0f) ms_shadowBias = 0.0f;
		}
		const char *offset = getenv("REVC_SHADOW_OFFSET");
		if(offset != nil){
			ms_shadowNormalOffset = (float)atof(offset);
			if(ms_shadowNormalOffset < 0.0f) ms_shadowNormalOffset = 0.0f;
		}
		const char *strength = getenv("REVC_SHADOW_STRENGTH");
		if(strength != nil){
			ms_shadowStrength = (float)atof(strength);
			if(ms_shadowStrength < 0.0f) ms_shadowStrength = 0.0f;
			if(ms_shadowStrength > 1.0f) ms_shadowStrength = 1.0f;
		}
		const char *sunStep = getenv("REVC_SHADOW_SUN_STEP");
		if(sunStep != nil){
			ms_sunStepDeg = (float)atof(sunStep);
			if(ms_sunStepDeg < 0.02f) ms_sunStepDeg = 0.02f;
			if(ms_sunStepDeg > 15.0f) ms_sunStepDeg = 15.0f;
		}
		const char *nearSunStep = getenv("REVC_SHADOW_NEAR_SUN_STEP");
		if(nearSunStep != nil){
			ms_nearSunStepDeg = (float)atof(nearSunStep);
			if(ms_nearSunStepDeg < 0.02f) ms_nearSunStepDeg = 0.02f;
			if(ms_nearSunStepDeg > 30.0f) ms_nearSunStepDeg = 30.0f;
		}
		const char *nearStep = getenv("REVC_SHADOW_NEAR_STEP");
		if(nearStep != nil){
			ms_nearRecenter = (float)atof(nearStep);
			if(ms_nearRecenter < 0.0f) ms_nearRecenter = 0.0f;
			if(ms_nearRecenter > 1000.0f) ms_nearRecenter = 1000.0f;
		}
		const char *farStep = getenv("REVC_SHADOW_FAR_STEP");
		if(farStep != nil){
			ms_farRecenter = (float)atof(farStep);
			if(ms_farRecenter < 0.0f) ms_farRecenter = 0.0f;
			if(ms_farRecenter > 2000.0f) ms_farRecenter = 2000.0f;
		}
	}

	DWORD t0 = GetTickCount();
	ms_pVS = CompileShader(BUILDING_VS, "vs_2_0", false, true);
	ms_pTexPS = CompileShader(BUILDING_PS, "ps_3_0", true, false);
	ms_pPS = CompileShader(BUILDING_PS, "ps_3_0", false, false);
	if(!ms_shadowsDisabled){
		ms_pShadowVS = CompileShader(SHADOW_VS, "vs_2_0", false, true);
		ms_pShadowPS = CompileShader(SHADOW_PS, "ps_2_0", false, false);
		if(ms_pShadowVS == nil || ms_pShadowPS == nil){
			if(ms_pShadowVS) rw::d3d::destroyVertexShader(ms_pShadowVS);
			if(ms_pShadowPS) rw::d3d::destroyPixelShader(ms_pShadowPS);
			ms_pShadowVS = ms_pShadowPS = nil;
			ms_shadowsDisabled = true;
			Log("shadow: shader compile failed, sun shadows stay off");
		}
	}
	DWORD dt = GetTickCount() - t0;

	if(ms_pVS == nil || ms_pTexPS == nil || ms_pPS == nil){
		ms_bFailed = true;
		if(ms_pVS) rw::d3d::destroyVertexShader(ms_pVS);
		if(ms_pTexPS) rw::d3d::destroyPixelShader(ms_pTexPS);
		if(ms_pPS) rw::d3d::destroyPixelShader(ms_pPS);
		ms_pVS = ms_pTexPS = ms_pPS = nil;
		Log("init: shader compile failed, map keeps the baked lighting");
		return;
	}

	ms_bReady = true;
	Log("init: dynamic map daylight active (%u ms, prelitDay=%.2f sun=%.2f shadows=%d)",
		(unsigned)dt, ms_prelitDay, ms_sunScale, ms_shadowsDisabled ? 0 : 1);
}

void
BuildingLight3D::Shutdown(void)
{
	ReleaseShadowResources();
	if(ms_pShadowVS) rw::d3d::destroyVertexShader(ms_pShadowVS);
	if(ms_pShadowPS) rw::d3d::destroyPixelShader(ms_pShadowPS);
	ms_pShadowVS = ms_pShadowPS = nil;
	if(ms_pVS) rw::d3d::destroyVertexShader(ms_pVS);
	if(ms_pTexPS) rw::d3d::destroyPixelShader(ms_pTexPS);
	if(ms_pPS) rw::d3d::destroyPixelShader(ms_pPS);
	ms_pVS = ms_pTexPS = ms_pPS = nil;
	ms_bReady = false;
	ms_last.valid = false;
	if(ms_pLog){
		fclose(ms_pLog);
		ms_pLog = nil;
	}
}

bool
BuildingLight3D::IsActive(void)
{
	return ms_bReady;
}

static float
SmoothStep(float edge0, float edge1, float x)
{
	float t = (x - edge0) / (edge1 - edge0);
	if(t < 0.0f) t = 0.0f;
	if(t > 1.0f) t = 1.0f;
	return t*t*(3.0f - 2.0f*t);
}

// Keep the baked shading in full control at night and through most of
// sunrise/sunset; the sun term only takes over once it is well above the
// horizon. This is what keeps the night look unchanged.
static float
ComputeDayFactor(void)
{
	CVector sun = CTimeCycle::GetSunDirection();
	float len = sun.Magnitude();
	if(len > 1e-6f)
		sun /= len;
	return SmoothStep(0.0f, 0.30f, sun.z);
}

/*
 * Sun shadow map
 *
 * Two camera-centred orthographic cascades along the sun replace the old
 * whole-map atlas: a sharp 500 m near square and a 1400 m far square. Each is
 * rebuilt one tile at a time into a hidden atlas of a double buffer; when all
 * tiles are done the buffers swap, so the receiver always samples one complete
 * snapshot. Receivers use a 3x3 PCF kernel and fade the far layer out at its
 * border and both layers out near sunset.
 */

struct ShadowBounds
{
	float minX, maxX;
	float minY, maxY;
	float minZ, maxZ;
};

struct ShadowFrame
{
	CVector right;
	CVector up;
	CVector fwd;
	ShadowBounds full;
};

static void
BuildWorldMatrix(rw::RawMatrix *m, CEntity *e)
{
	const CMatrix &cm = e->GetMatrix();
	const CVector &r = cm.GetRight();
	const CVector &u = cm.GetUp();
	const CVector &f = cm.GetForward();
	const CVector &p = cm.GetPosition();
	m->right = rw::makeV3d(r.x, r.y, r.z);
	m->up = rw::makeV3d(u.x, u.y, u.z);
	m->at = rw::makeV3d(f.x, f.y, f.z);
	m->pos = rw::makeV3d(p.x, p.y, p.z);
	m->rightw = m->upw = m->atw = 0.0f;
	m->posw = 1.0f;
}

static bool
BuildShadowFrame(const CVector &sunIn, ShadowFrame &sf)
{
	CVector sun = sunIn;
	float len = sun.Magnitude();
	if(len < 1e-6f)
		return false;
	sun /= len;

	// The light camera looks from the sun toward the map. Its +z therefore
	// runs away from the sun, so a smaller depth is closer to the light and
	// the tile's 1.0 reset value means "nothing in front".
	sf.fwd = -sun;
	CVector worldUp(0.0f, 0.0f, 1.0f);
	if(fabs(DotProduct(sf.fwd, worldUp)) > 0.98f)
		worldUp = CVector(0.0f, 1.0f, 0.0f);
	sf.right = CrossProduct(sf.fwd, worldUp);
	sf.right.Normalise();
	sf.up = CrossProduct(sf.right, sf.fwd);
	sf.up.Normalise();

	const float wx0 = WORLD_MIN_X - 256.0f;
	const float wx1 = WORLD_MAX_X + 256.0f;
	const float wy0 = WORLD_MIN_Y - 256.0f;
	const float wy1 = WORLD_MAX_Y + 256.0f;
	const float wz0 = -150.0f;
	const float wz1 = 600.0f;

	sf.full.minX = sf.full.minY = sf.full.minZ = 1e30f;
	sf.full.maxX = sf.full.maxY = sf.full.maxZ = -1e30f;
	for(int i = 0; i < 8; i++){
		CVector p(i & 1 ? wx1 : wx0, i & 2 ? wy1 : wy0, i & 4 ? wz1 : wz0);
		float x = DotProduct(p, sf.right);
		float y = DotProduct(p, sf.up);
		float z = DotProduct(p, sf.fwd);
		if(x < sf.full.minX) sf.full.minX = x;
		if(x > sf.full.maxX) sf.full.maxX = x;
		if(y < sf.full.minY) sf.full.minY = y;
		if(y > sf.full.maxY) sf.full.maxY = y;
		if(z < sf.full.minZ) sf.full.minZ = z;
		if(z > sf.full.maxZ) sf.full.maxZ = z;
	}
	sf.full.minX -= 8.0f; sf.full.maxX += 8.0f;
	sf.full.minY -= 8.0f; sf.full.maxY += 8.0f;
	sf.full.minZ -= 8.0f; sf.full.maxZ += 8.0f;
	return true;
}

static void
BuildLightViewMatrix(rw::RawMatrix *m, const ShadowFrame &sf)
{
	m->right = rw::makeV3d(sf.right.x, sf.right.y, sf.right.z);
	m->up = rw::makeV3d(sf.up.x, sf.up.y, sf.up.z);
	m->at = rw::makeV3d(sf.fwd.x, sf.fwd.y, sf.fwd.z);
	m->pos = rw::makeV3d(0.0f, 0.0f, 0.0f);
	m->rightw = m->upw = m->atw = 0.0f;
	m->posw = 1.0f;
}

static void
BuildOrthoMatrix(rw::RawMatrix *m, const ShadowBounds &b)
{
	float w = b.maxX - b.minX;
	float h = b.maxY - b.minY;
	float d = b.maxZ - b.minZ;
	if(w < 1.0f) w = 1.0f;
	if(h < 1.0f) h = 1.0f;
	if(d < 1.0f) d = 1.0f;
	m->right = rw::makeV3d(2.0f/w, 0.0f, 0.0f);
	m->rightw = 0.0f;
	m->up = rw::makeV3d(0.0f, 2.0f/h, 0.0f);
	m->upw = 0.0f;
	m->at = rw::makeV3d(0.0f, 0.0f, 1.0f/d);
	m->atw = 0.0f;
	m->pos = rw::makeV3d(-(b.maxX + b.minX)/w, -(b.maxY + b.minY)/h, -b.minZ/d);
	m->posw = 1.0f;
}

static void
BuildViewProjection(rw::RawMatrix *out, const ShadowFrame &sf, const ShadowBounds &b)
{
	rw::RawMatrix view, proj;
	BuildLightViewMatrix(&view, sf);
	BuildOrthoMatrix(&proj, b);
	rw::RawMatrix::mult(out, &view, &proj);
}

static bool
SphereInShadowBounds(const CVector &c, float radius, const ShadowFrame &sf, const ShadowBounds &b)
{
	float x = DotProduct(c, sf.right);
	float y = DotProduct(c, sf.up);
	float z = DotProduct(c, sf.fwd);
	if(x + radius < b.minX || x - radius > b.maxX) return false;
	if(y + radius < b.minY || y - radius > b.maxY) return false;
	if(z + radius < b.minZ || z - radius > b.maxZ) return false;
	return true;
}

// Conservative world AABB of a light-space box. sf's basis is orthonormal and
// the light view sits at the origin, so world = right*x + up*y + fwd*z.
static void
WorldAabbOfShadowBounds(const ShadowFrame &sf, const ShadowBounds &b, CVector &mn, CVector &mx)
{
	const float *r = &sf.right.x;
	const float *u = &sf.up.x;
	const float *f = &sf.fwd.x;
	float lo[3], hi[3];
	for(int i = 0; i < 3; i++){
		float x0 = r[i] >= 0.0f ? b.minX : b.maxX;
		float x1 = r[i] >= 0.0f ? b.maxX : b.minX;
		float y0 = u[i] >= 0.0f ? b.minY : b.maxY;
		float y1 = u[i] >= 0.0f ? b.maxY : b.minY;
		float z0 = f[i] >= 0.0f ? b.minZ : b.maxZ;
		float z1 = f[i] >= 0.0f ? b.maxZ : b.minZ;
		lo[i] = r[i]*x0 + u[i]*y0 + f[i]*z0;
		hi[i] = r[i]*x1 + u[i]*y1 + f[i]*z1;
	}
	mn.x = lo[0]; mn.y = lo[1]; mn.z = lo[2];
	mx.x = hi[0]; mx.y = hi[1]; mx.z = hi[2];
}

static rw::Atomic *
ShadowAtomicFor(CSimpleModelInfo *mi, float dist)
{
	rw::Atomic *a = mi->GetAtomicFromDistance(dist);
	if(a == nil)
		for(int i = 0; i < mi->m_numAtomics; i++)
			if(mi->m_atomics[i]){
				a = mi->m_atomics[i];
				break;
			}
	return a;
}

static void
DrawShadowAtomic(rw::Atomic *a, const rw::RawMatrix &world, const rw::RawMatrix &tileVP)
{
	rw::Geometry *geo = a->geometry;
	if(geo == nil)
		return;
	if(geo->instData == nil)
		a->instance();
	rw::d3d9::InstanceDataHeader *header = (rw::d3d9::InstanceDataHeader*)geo->instData;
	if(header == nil || header->platform != rw::PLATFORM_D3D9)
		return;

	rw::RawMatrix w = world;
	rw::RawMatrix vp = tileVP;
	rw::RawMatrix combined;
	rw::RawMatrix::mult(&combined, &w, &vp);

	rw::d3d::setStreamSource(0, header->vertexStream[0].vertexBuffer, 0, header->vertexStream[0].stride);
	rw::d3d::setIndices(header->indexBuffer);
	rw::d3d::setVertexDeclaration(header->vertexDeclaration);
	rw::d3d::d3ddevice->SetVertexShaderConstantF(0, (float*)&combined, 4);

	// Depth only: the whole atomic can be drawn with one call. The instance
	// header merges every mesh into one index buffer and one vertex stream;
	// drawing per mesh costs ~8 draw calls per building.
	if(header->primType == D3DPT_TRIANGLELIST && header->totalNumIndex >= 3 &&
	   header->totalNumVertex > 0){
		rw::d3d::flushCache();
		rw::d3d::d3ddevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0,
			header->totalNumVertex, 0, header->totalNumIndex/3);
		ms_shadowDraws++;
	}else{
		rw::d3d9::InstanceData *inst = header->inst;
		for(rw::uint32 i = 0; i < header->numMeshes; i++){
			rw::d3d9::drawInst_simple(header, inst);
			ms_shadowDraws++;
			inst++;
		}
	}
}

static void
DrawShadowCaster(CEntity *e, const ShadowFrame &sf, const ShadowBounds &tile,
	const rw::RawMatrix &tileVP, const CVector &camPos)
{
	if(e == nil || !e->IsBuilding())
		return;
	if(e->m_level != LEVEL_GENERIC && e->m_level != CGame::currLevel)
		return;

	CBaseModelInfo *mi = CModelInfo::GetModelInfo(e->GetModelIndex());
	if(mi == nil || !mi->IsBuilding())
		return;
	CSimpleModelInfo *smi = (CSimpleModelInfo*)mi;
	if(smi->m_noShadows)
		return;

	CColModel *col = mi->GetColModel();
	if(col == nil || col->boundingSphere.radius < 0.1f)
		return;

	CVector center = e->GetMatrix() * col->boundingSphere.center;
	float radius = col->boundingSphere.radius;
	if(!SphereInShadowBounds(center, radius, sf, tile))
		return;

	if(ms_debugMode >= 20.0f && !ms_dbgTileLogged){
		ms_dbgTileLogged = true;
		float cx = tileVP.right.x*center.x + tileVP.up.x*center.y + tileVP.at.x*center.z + tileVP.pos.x;
		float cy = tileVP.right.y*center.x + tileVP.up.y*center.y + tileVP.at.y*center.z + tileVP.pos.y;
		float cz = tileVP.right.z*center.x + tileVP.up.z*center.y + tileVP.at.z*center.z + tileVP.pos.z;
		float cw = tileVP.rightw*center.x + tileVP.upw*center.y + tileVP.atw*center.z + tileVP.posw;
		Log("shadow dbg caster model=%d center=(%.1f %.1f %.1f) r=%.1f clip=(%.3f %.3f %.3f w=%.3f)",
			e->GetModelIndex(), center.x, center.y, center.z, radius, cx, cy, cz, cw);
	}

	rw::Atomic *a = ShadowAtomicFor(smi, (center - camPos).Magnitude());
	if(a == nil){
		ms_shadowMissAtomic++;
		return;
	}

	rw::RawMatrix world;
	BuildWorldMatrix(&world, e);
	DrawShadowAtomic(a, world, tileVP);
	ms_shadowCasters++;
}

static double
NowMs(void)
{
	LARGE_INTEGER freq, counter;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&counter);
	return (double)counter.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static void
RenderOneShadowTile(bool isNear)
{
	CVector sun = isNear ? ms_nearSunSnap : ms_farSunSnap;
	ShadowFrame sf;
	if(!BuildShadowFrame(sun, sf)){
		ms_shadowActive = false;
		ms_nearActive = false;
		return;
	}

	if(isNear && (ms_nearDisabled || ms_pNearAtlasSurf[0] == nil))
		return;

	double tileStartMs = NowMs();

	ShadowBounds bounds = sf.full;
	int res = isNear ? ms_nearRes : ms_shadowRes;
	int tilesPerSide = isNear ? NEAR_TILES : SHADOW_TILES;
	int tileCount = tilesPerSide*tilesPerSide;
	int tileSize = isNear ? ms_nearTileSize : ms_shadowTileSize;
	int tileIndex = isNear ? ms_nearTile : ms_shadowTile;
	IDirect3DSurface9 *atlasSurf = isNear ? ms_pNearAtlasSurf[ms_nearBuild]
	                                     : ms_pFarAtlasSurf[ms_farBuild];
	if(res <= 0 || tileSize <= 0 || atlasSurf == nil)
		return;

	// Both cascades are camera-centred light-space squares. The near one is
	// deliberately small so that 4096 texels are enough for crisp contact
	// shadows; the far one covers the surroundings at a coarser texel.
	CVector origin = isNear ? ms_nearBuildOrigin : ms_farBuildOrigin;
	float extent = isNear ? NEAR_SHADOW_EXTENT : FAR_SHADOW_EXTENT;
	float cx = DotProduct(origin, sf.right);
	float cy = DotProduct(origin, sf.up);
	// Snap the square to whole texels: otherwise every recenter shifts the
	// sampling grid and shadow edges visibly crawl while moving.
	float cascadeTexel = extent / res;
	cx = floorf(cx / cascadeTexel) * cascadeTexel;
	cy = floorf(cy / cascadeTexel) * cascadeTexel;
	float half = extent*0.5f;
	bounds.minX = cx - half;
	bounds.maxX = cx + half;
	bounds.minY = cy - half;
	bounds.maxY = cy + half;
	bounds.minZ = sf.full.minZ;
	bounds.maxZ = sf.full.maxZ;

	rw::RawMatrix fullVP;
	BuildViewProjection(&fullVP, sf, bounds);
	float fullW = bounds.maxX - bounds.minX;
	float fullH = bounds.maxY - bounds.minY;
	float fullD = bounds.maxZ - bounds.minZ;
	float worldTexel = (fullW > fullH ? fullW : fullH) / res;

	int tx = tileIndex % tilesPerSide;
	int ty = tileIndex / tilesPerSide;
	float spanX = fullW / tilesPerSide;
	float spanY = fullH / tilesPerSide;
	ShadowBounds tile;
	tile.minX = bounds.minX + spanX*tx;
	tile.maxX = bounds.minX + spanX*(tx+1);
	tile.maxY = bounds.maxY - spanY*ty;
	tile.minY = bounds.maxY - spanY*(ty+1);
	tile.minZ = bounds.minZ;
	tile.maxZ = bounds.maxZ;

	rw::RawMatrix tileVP;
	BuildViewProjection(&tileVP, sf, tile);

	if(ms_debugMode >= 20.0f){
		ms_dbgTileLogged = false;
		Log("shadow dbg tile near=%d idx=%d X=%.0f..%.0f Y=%.0f..%.0f Z=%.0f..%.0f sun=(%.3f %.3f %.3f)",
			isNear, tileIndex, tile.minX, tile.maxX, tile.minY, tile.maxY,
			tile.minZ, tile.maxZ, sun.x, sun.y, sun.z);
	}

	uint32 startCasters = ms_shadowCasters;
	uint32 startDraws = ms_shadowDraws;

	using namespace rw;
	using namespace rw::d3d;

	flushCache();
	IDirect3DSurface9 *oldRT = nil;
	IDirect3DSurface9 *oldDS = nil;
	d3ddevice->GetRenderTarget(0, &oldRT);
	d3ddevice->GetDepthStencilSurface(&oldDS);
	D3DVIEWPORT9 oldVP;
	d3ddevice->GetViewport(&oldVP);

	DWORD oldZEn, oldZWr, oldZFunc, oldBlend, oldAlphaTest, oldCull, oldColorWrite;
	d3ddevice->GetRenderState(D3DRS_ZENABLE, &oldZEn);
	d3ddevice->GetRenderState(D3DRS_ZWRITEENABLE, &oldZWr);
	d3ddevice->GetRenderState(D3DRS_ZFUNC, &oldZFunc);
	d3ddevice->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldBlend);
	d3ddevice->GetRenderState(D3DRS_ALPHATESTENABLE, &oldAlphaTest);
	d3ddevice->GetRenderState(D3DRS_CULLMODE, &oldCull);
	d3ddevice->GetRenderState(D3DRS_COLORWRITEENABLE, &oldColorWrite);

	d3ddevice->SetRenderTarget(0, ms_pShadowTileSurf);
	d3ddevice->SetDepthStencilSurface(ms_pShadowTileDepth);
	D3DVIEWPORT9 vp = { 0, 0, (DWORD)tileSize, (DWORD)tileSize, 0.0f, 1.0f };
	d3ddevice->SetViewport(&vp);

	d3ddevice->SetRenderState(D3DRS_ZENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_ALWAYS);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_COLORWRITEENABLE,
		D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
		D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);

	setVertexShader(ms_pShadowVS);
	setPixelShader(ms_pShadowPS);
	DrawShadowResetQuad();

	d3ddevice->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
	// Draw back faces: a closed wall then stores the depth of its far side,
	// which makes sun-facing walls immune to their own shadow.
	d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);

	CVector camPos = TheCamera.GetPosition();
	// Only sectors whose 50 m cells can hold something touching this tile.
	// Walking all 6400 sectors per tile was the bulk of the per-frame cost.
	CVector wmin, wmax;
	WorldAabbOfShadowBounds(sf, tile, wmin, wmax);
	int sx0 = CWorld::GetSectorIndexX(wmin.x) - 2;
	int sy0 = CWorld::GetSectorIndexY(wmin.y) - 2;
	int sx1 = CWorld::GetSectorIndexX(wmax.x) + 2;
	int sy1 = CWorld::GetSectorIndexY(wmax.y) + 2;
	if(sx0 < 0) sx0 = 0;
	if(sy0 < 0) sy0 = 0;
	if(sx1 >= NUMSECTORS_X) sx1 = NUMSECTORS_X - 1;
	if(sy1 >= NUMSECTORS_Y) sy1 = NUMSECTORS_Y - 1;

	for(int sy = sy0; sy <= sy1; sy++)
		for(int sx = sx0; sx <= sx1; sx++){
			CSector *sector = CWorld::GetSector(sx, sy);
			for(CPtrNode *node = sector->m_lists[ENTITYLIST_BUILDINGS].first; node; node = node->next)
				DrawShadowCaster((CEntity*)node->item, sf, tile, tileVP, camPos);
			for(CPtrNode *node = sector->m_lists[ENTITYLIST_BUILDINGS_OVERLAP].first; node; node = node->next)
				DrawShadowCaster((CEntity*)node->item, sf, tile, tileVP, camPos);
		}

	static const eLevelName levels[3] = { LEVEL_GENERIC, LEVEL_BEACH, LEVEL_MAINLAND };
	for(int l = 0; l < 3; l++)
		for(CPtrNode *node = CWorld::GetBigBuildingList(levels[l]).first; node; node = node->next)
			DrawShadowCaster((CEntity*)node->item, sf, tile, tileVP, camPos);

	d3ddevice->SetRenderTarget(0, atlasSurf);
	d3ddevice->SetDepthStencilSurface(nil);
	RECT src;
	src.left = src.top = 0;
	src.right = tileSize;
	src.bottom = tileSize;
	RECT dst;
	dst.left = tx*tileSize;
	dst.top = ty*tileSize;
	dst.right = (tx+1)*tileSize;
	dst.bottom = (ty+1)*tileSize;
	d3ddevice->StretchRect(ms_pShadowTileSurf, &src, atlasSurf, &dst, D3DTEXF_NONE);

	d3ddevice->SetRenderTarget(0, oldRT);
	d3ddevice->SetDepthStencilSurface(oldDS);
	d3ddevice->SetViewport(&oldVP);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, oldZEn);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, oldZWr);
	d3ddevice->SetRenderState(D3DRS_ZFUNC, oldZFunc);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, oldBlend);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, oldAlphaTest);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, oldCull);
	d3ddevice->SetRenderState(D3DRS_COLORWRITEENABLE, oldColorWrite);
	if(oldRT) oldRT->Release();
	if(oldDS) oldDS->Release();

	setVertexShader(nil);
	setPixelShader(nil);
	setVertexDeclaration(nil);

	if(isNear){
		ms_nearTile = (tileIndex + 1) % NEAR_TILE_COUNT;
		ms_nearCasters = ms_shadowCasters - startCasters;
		ms_nearDraws = ms_shadowDraws - startDraws;
		if(ms_nearTile == 0){
			// Complete atlas: swap the readable buffer and its matrices in one
			// step so the shader never sees a half-rebuilt cascade.
			memcpy(ms_nearVP, &fullVP, sizeof(ms_nearVP));
			ms_nearWorldTexel = worldTexel;
			ms_nearDepthRange = fullD;
			ms_nearOrigin = ms_nearBuildOrigin;
			ms_nearRead = ms_nearBuild;
			ms_nearActive = true;
			ms_shadowBoundFrame = 0;
			ms_nearCycleActive = false;
			ms_nearCycleValid = true;
		}
	}else{
		ms_shadowTile = (tileIndex + 1) % SHADOW_TILE_COUNT;
		if(ms_shadowTile == 0){
			// Same atomic swap for the far cascade. Until every tile is in, the
			// previous atlas and its matrix stay in use, which is what removes
			// the per-tile flicker a directly-overwritten atlas showed.
			memcpy(ms_shadowVP, &fullVP, sizeof(ms_shadowVP));
			ms_shadowWorldTexel = worldTexel;
			ms_shadowDepthRange = fullD;
			ms_farOrigin = ms_farBuildOrigin;
			ms_farRead = ms_farBuild;
			ms_shadowActive = true;
			ms_shadowBoundFrame = 0;
			ms_farCycleActive = false;
			ms_farCycleValid = true;
		}
	}

	static uint32 lastSecond;
	uint32 second = GetTickCount()/5000;
	if(second != lastSecond){
		lastSecond = second;
		Log("shadow stats casters=%u nearCasters=%u missingAtomic=%u meshDraws=%u nearDraws=%u farTile=%d nearTile=%d res=%d/%d dayK=%.2f fade=%.2f sun=(%.4f %.4f %.4f) farCycles=%u nearCycles=%u farMs=%.2f nearMs=%.2f ready=%d farAct=%d nearAct=%d farRead=%d nearRead=%d",
			ms_shadowCasters, ms_nearCasters, ms_shadowMissAtomic,
			ms_shadowDraws, ms_nearDraws, ms_shadowTile, ms_nearTile,
			ms_shadowRes, ms_nearRes, ComputeDayFactor(), ms_sunFade,
			ms_farSunSnap.x, ms_farSunSnap.y, ms_farSunSnap.z,
			ms_farCycleStarts, ms_nearCycleStarts, ms_farTileMs, ms_nearTileMs,
			ms_shadowReady ? 1 : 0, ms_shadowActive ? 1 : 0, ms_nearActive ? 1 : 0,
			ms_farRead, ms_nearRead);
	}
	if(isNear)
		ms_nearTileMs = (float)(NowMs() - tileStartMs);
	else
		ms_farTileMs = (float)(NowMs() - tileStartMs);
}

static bool
ShadowSunChanged(const CVector &a, const CVector &b, float stepDeg)
{
	float cosLimit = cosf(stepDeg * 3.14159265358979f / 180.0f);
	return DotProduct(a, b) < cosLimit;
}

void
BuildingLight3D::BeginFrame(void)
{
	Init();
	if(!ms_bReady || ms_shadowsDisabled || ms_shadowFailed)
		return;
	uint32 frame = CTimer::GetFrameCounter();
	if(frame == ms_lastShadowFrame)
		return;
	ms_lastShadowFrame = frame;

	CVector sun = DirectionalLightDirectionForFrame;
	float len = sun.Magnitude();
	if(len < 1e-6f)
		return;
	sun /= len;

	// Both the directional term and the usefulness of a shadow map go to zero
	// near the horizon; fading early also hides the degenerate projection of an
	// almost-horizontal sun before it can produce sliver shadows.
	ms_sunFade = SmoothStep(SUN_FADE0, SUN_FADE1, sun.z);

	// Below this the directional term is gone; keep the map intact but stop
	// spending time on it. UploadConstants also zeroes the shader strength.
	if(ComputeDayFactor() <= 0.02f || ms_sunFade <= 0.0f){
		ms_shadowActive = false;
		ms_nearActive = false;
		ms_farCycleActive = false;
		ms_nearCycleActive = false;
		ms_farCycleValid = false;
		ms_nearCycleValid = false;
		return;
	}
	if(!EnsureShadowResources())
		return;

	if(!ms_farCycleActive){
		CVector cam = TheCamera.GetPosition();
		bool moved = !ms_farCycleValid ||
			(cam - ms_farOrigin).Magnitude() > ms_farRecenter;
		if(moved || ShadowSunChanged(sun, ms_farSunSnap, ms_sunStepDeg)){
			ms_farSunSnap = sun;
			ms_farBuildOrigin = cam;
			ms_farBuild = 1 - ms_farRead;
			ms_shadowTile = 0;
			ms_farCycleActive = true;
			ms_farCycleValid = false;
			ms_farCycleStarts++;
		}
	}
	if(!ms_nearCycleActive && !ms_nearDisabled){
		CVector cam = TheCamera.GetPosition();
		bool moved = (cam - ms_nearOrigin).Magnitude() > ms_nearRecenter;
		if(!ms_nearCycleValid || moved || ShadowSunChanged(sun, ms_nearSunSnap, ms_nearSunStepDeg)){
			ms_nearSunSnap = sun;
			ms_nearBuildOrigin = cam;
			ms_nearBuild = 1 - ms_nearRead;
			ms_nearTile = 0;
			ms_nearCycleActive = true;
			ms_nearCycleValid = false;
			ms_nearCycleStarts++;
		}
	}

	// At most one tile per frame. The player-facing cascade gets priority;
	// the far map advances on every third frame while both are dirty.
	if(ms_nearCycleActive && (!ms_farCycleActive || (ms_shadowTick % 3) != 0))
		RenderOneShadowTile(true);
	else if(ms_farCycleActive)
		RenderOneShadowTile(false);
	ms_shadowTick++;
}

static bool
ConstantsChanged(const float *a, const float *b)
{
	return memcmp(a, b, 4*sizeof(float)) != 0;
}

static void
UploadConstants(void)
{
	float dayK = ComputeDayFactor();
	float prelitMix = 1.0f + (ms_prelitDay - 1.0f)*dayK;

	ShaderConstants c;
	const rw::RGBAf &amb = rw::d3d::d3dShaderState.ambient;
	c.ambient[0] = amb.red;
	c.ambient[1] = amb.green;
	c.ambient[2] = amb.blue;
	c.ambient[3] = prelitMix;

	c.dir[0] = DirectionalLightColourForFrame.red * ms_sunScale;
	c.dir[1] = DirectionalLightColourForFrame.green * ms_sunScale;
	c.dir[2] = DirectionalLightColourForFrame.blue * ms_sunScale;
	c.dir[3] = dayK;

	CVector sun = DirectionalLightDirectionForFrame;
	float len = sun.Magnitude();
	if(len > 1e-6f)
		sun /= len;
	else
		sun = CVector(0.0f, 0.0f, 1.0f);
	c.sun[0] = sun.x;
	c.sun[1] = sun.y;
	c.sun[2] = sun.z;
	c.sun[3] = 0.0f;

	// The render callback also runs for the mirrored water camera, so the
	// current librw camera is the only correct eye position here.
	CVector eye(0.0f, 0.0f, 0.0f);
	if(rw::engine && rw::engine->currentCamera && rw::engine->currentCamera->getFrame())
		eye = rw::engine->currentCamera->getFrame()->getLTM()->pos;
	c.cam[0] = eye.x;
	c.cam[1] = eye.y;
	c.cam[2] = eye.z;
	c.cam[3] = 0.0f;

	c.debug[0] = ms_debugMode;
	c.debug[1] = ms_shadowLinear ? 1.0f : 0.0f;
	c.debug[2] = c.debug[3] = 0.0f;

	memset(c.shadowMat, 0, sizeof(c.shadowMat));
	c.shadowMat[0] = c.shadowMat[5] = c.shadowMat[10] = c.shadowMat[15] = 1.0f;
	if(ms_shadowReady && ms_shadowActive)
		memcpy(c.shadowMat, ms_shadowVP, sizeof(c.shadowMat));
	int res = ms_shadowRes > 0 ? ms_shadowRes : 1;
	c.shadowParams[0] = 1.0f / res;
	c.shadowParams[1] = (float)res;
	float depthRange = ms_shadowDepthRange > 1.0f ? ms_shadowDepthRange : 1.0f;
	c.shadowParams[2] = (ms_shadowWorldTexel * ms_shadowBias) / depthRange;
	c.shadowParams[3] = (ms_shadowReady && ms_shadowActive)
		? ms_shadowStrength * ms_sunFade : 0.0f;
	c.shadowWorld[0] = ms_shadowWorldTexel * ms_shadowNormalOffset;
	c.shadowWorld[1] = depthRange;
	c.shadowWorld[2] = FAR_SHADOW_FADE0;
	c.shadowWorld[3] = FAR_SHADOW_FADE1;

	memset(c.nearMat, 0, sizeof(c.nearMat));
	c.nearMat[0] = c.nearMat[5] = c.nearMat[10] = c.nearMat[15] = 1.0f;
	if(ms_shadowReady && ms_nearActive && !ms_nearDisabled)
		memcpy(c.nearMat, ms_nearVP, sizeof(c.nearMat));
	int nres = ms_nearRes > 0 ? ms_nearRes : 1;
	c.nearParams[0] = 1.0f / nres;
	c.nearParams[1] = (float)nres;
	float ndepth = ms_nearDepthRange > 1.0f ? ms_nearDepthRange : 1.0f;
	c.nearParams[2] = (ms_nearWorldTexel * ms_shadowBias) / ndepth;
	bool nearOn = ms_shadowReady && ms_nearActive && !ms_nearDisabled;
	c.nearParams[3] = nearOn ? ms_shadowStrength * ms_sunFade : 0.0f;
	c.nearWorld[0] = ms_nearWorldTexel * ms_shadowNormalOffset;
	c.nearWorld[1] = ndepth;
	c.nearWorld[2] = NEAR_SHADOW_FADE0;
	c.nearWorld[3] = NEAR_SHADOW_FADE1;
	CVector mainCam = nearOn ? ms_nearOrigin : TheCamera.GetPosition();
	c.nearCenter[0] = mainCam.x;
	c.nearCenter[1] = mainCam.y;
	c.nearCenter[2] = mainCam.z;
	c.nearCenter[3] = nearOn ? 1.0f : 0.0f;

	CVector farOrigin = (ms_shadowReady && ms_shadowActive)
		? ms_farOrigin : TheCamera.GetPosition();
	c.farCenter[0] = farOrigin.x;
	c.farCenter[1] = farOrigin.y;
	c.farCenter[2] = farOrigin.z;
	c.farCenter[3] = 0.0f;

	// Stages 3 and 4 are unused by the map pipeline, but water/cloud passes can
	// rebind them mid-frame, so the atlases are re-bound before every atomic
	// instead of once per frame. Missing this made shadows vanish whenever the
	// sky changed state (e.g. at dusk).
	if(ms_shadowReady){
		rw::d3d::d3ddevice->SetTexture(3, ms_pFarAtlas[ms_farRead]);
		if(ms_pNearAtlas[ms_nearRead])
			rw::d3d::d3ddevice->SetTexture(4, ms_pNearAtlas[ms_nearRead]);
		// Other passes overwrite stage 3/4 sampler state; restore the filter
		// together with the textures so the PCF path selected in the shader
		// matches the sampler.
		D3DTEXTUREFILTERTYPE filt = ms_shadowLinear ? D3DTEXF_LINEAR : D3DTEXF_POINT;
		rw::d3d::d3ddevice->SetSamplerState(3, D3DSAMP_MINFILTER, filt);
		rw::d3d::d3ddevice->SetSamplerState(3, D3DSAMP_MAGFILTER, filt);
		rw::d3d::d3ddevice->SetSamplerState(4, D3DSAMP_MINFILTER, filt);
		rw::d3d::d3ddevice->SetSamplerState(4, D3DSAMP_MAGFILTER, filt);
		ms_shadowBoundFrame = CTimer::GetFrameCounter();
	}

	if(!ms_last.valid ||
	   ConstantsChanged(ms_last.ambient, c.ambient) ||
	   ConstantsChanged(ms_last.dir, c.dir) ||
	   ConstantsChanged(ms_last.sun, c.sun) ||
	   ConstantsChanged(ms_last.cam, c.cam) ||
	   ConstantsChanged(ms_last.debug, c.debug) ||
	   ConstantsChanged(ms_last.shadowParams, c.shadowParams) ||
	   ConstantsChanged(ms_last.shadowWorld, c.shadowWorld) ||
	   ConstantsChanged(ms_last.nearParams, c.nearParams) ||
	   ConstantsChanged(ms_last.nearWorld, c.nearWorld) ||
	   ConstantsChanged(ms_last.nearCenter, c.nearCenter) ||
	   ConstantsChanged(ms_last.farCenter, c.farCenter) ||
	   memcmp(ms_last.shadowMat, c.shadowMat, sizeof(c.shadowMat)) != 0 ||
	   memcmp(ms_last.nearMat, c.nearMat, sizeof(c.nearMat)) != 0){
		rw::d3d::d3ddevice->SetPixelShaderConstantF(64, c.ambient, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(65, c.dir, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(66, c.sun, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(67, c.cam, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(68, c.debug, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(69, c.shadowMat, 4);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(73, c.shadowParams, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(74, c.shadowWorld, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(75, c.nearMat, 4);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(79, c.nearParams, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(80, c.nearWorld, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(81, c.nearCenter, 1);
		rw::d3d::d3ddevice->SetPixelShaderConstantF(82, c.farCenter, 1);
		ms_last = c;
		ms_last.valid = true;
	}
}

bool
BuildingLight3D::Render(rw::Atomic *atomic, rw::d3d9::InstanceDataHeader *header, bool lightmapPassActive)
{
	static uint32 handled;
	static uint32 skippedFlags;
	static uint32 skippedDual;

	Init();
	if(!ms_bReady)
		return false;

	rw::Geometry *geo = atomic->geometry;
	if(geo == nil || geo->numVertices == 0 || header == nil)
		return false;

	uint32 flags = geo->flags;
	// Only the prelit map batch is handled. Geometry with real normals keeps
	// the original path (and its night-time moonlight) untouched.
	if((flags & rw::Geometry::PRELIT) == 0 ||
	   (flags & rw::Geometry::LIGHT) == 0 ||
	   (flags & rw::Geometry::NORMALS) != 0){
		skippedFlags++;
		return false;
	}

	// Dual-texture materials need the Neo lightmap pass; leave those atomics to
	// the original world callback, which knows how to bind the second texture.
	for(uint32 i = 0; i < header->numMeshes; i++)
		if(rw::MatFX::getEffects(header->inst[i].material) == rw::MatFX::DUAL){
			skippedDual++;
			return false;
		}

	handled++;
	static uint32 lastSecond;
	uint32 second = GetTickCount()/5000;
	if(second != lastSecond){
		lastSecond = second;
		float dayK = ComputeDayFactor();
		Log("stats handled=%u skipFlags=%u skipDual=%u dayK=%.2f prelitMix=%.2f",
			handled, skippedFlags, skippedDual, dayK,
			1.0f + (ms_prelitDay - 1.0f)*dayK);
	}

	using namespace rw;
	using namespace rw::d3d;
	using namespace rw::d3d9;

	setStreamSource(0, header->vertexStream[0].vertexBuffer, 0, header->vertexStream[0].stride);
	setIndices(header->indexBuffer);
	setVertexDeclaration(header->vertexDeclaration);

	lightingCB_Shader(atomic);
	uploadMatrices(atomic->getFrame()->getLTM());
	UploadConstants();

	setVertexShader(ms_pVS);

	InstanceData *inst = header->inst;
	for(uint32 i = 0; i < header->numMeshes; i++){
		Material *m = inst->material;

		SetRenderState(VERTEXALPHA, inst->vertexAlpha || m->color.alpha != 255);
		// The Neo lightmap pass ignores the material RGB, and multiplies the
		// material alpha a second time through its `lm.a` constant. Mirror both
		// so toggling the lightmap does not change the night look; with the
		// lightmap off the default pipeline's rules apply.
		if(lightmapPassActive){
			uint32 a = m->color.alpha;
			RGBA white = { 255, 255, 255, (uint8)((a*a)/255) };
			setMaterial(white, m->surfaceProps);
		}else
			setMaterial(flags, m->color, m->surfaceProps);

		if(m->texture){
			d3d::setTexture(0, m->texture);
			setPixelShader(ms_pTexPS);
		}else
			setPixelShader(ms_pPS);

		drawInst(header, inst);
		inst++;
	}
	return true;
}

#endif
