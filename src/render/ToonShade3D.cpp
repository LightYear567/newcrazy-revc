// Cartoon material row. See ToonShade3D.h.
//
// Eight spheres in one floating row: glass, cotton, four steels with increasing
// roughness, gold and copper. No pedestals, no base slab, no TXD/IMG assets and
// no entities. The only engine inputs are the sun direction/colour and the
// camera transform.
//
// D3D9 traps accounted for (from the existing custom passes):
//   * VS c0..c3 is the combined view*proj, c4..c7 the world matrix and
//     c17..c40 the librw light bank. The per-object world matrix lives in
//     c60..c63 and the outline width in c64, above everything librw owns.
//   * The pass writes render states directly, which librw cannot see. All
//     states are captured from the real device after flushCache() and put back
//     verbatim; RwRenderStateSet is never used mid-pass.
//   * Geometry is D3DPOOL_MANAGED so a device reset does not invalidate it.
//
// Draw order: outlines (opaque materials only) -> opaque fills (cloth/metal)
// -> glass fill with additive blending and z-write ON. Depth writing is what
// keeps the water pass that runs later from painting over the transparent
// sphere; additive blending keeps the scene visible through it, and the
// Fresnel term supplies the silhouette.

#if defined(_WIN32) && defined(RW_D3D9)
#include <windows.h>
#include <d3d9.h>
#endif

#include "common.h"

#include "ToonShade3D.h"
#include "main.h"
#include "crossplatform.h"
#include "Lists.h"
#include "Camera.h"
#include "PlayerInfo.h"
#include "PlayerPed.h"
#include "World.h"
#include "Timer.h"
#include "Game.h"
#include "Lights.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>

#ifdef RW_D3D9

using rw::d3d::d3ddevice;

#define TOON_LOG_MS		5000
#define TOON_MAX_BALLS		16

enum {
	TOONMAT_GLASS,
	TOONMAT_CLOTH,
	TOONMAT_METAL,
	TOONMAT_COMIC,
};

SToonTuning ToonTuning = {
	0,		// enabled (off by default; turn it on from Debug menu > Toon)
	3,		// bands (cloth ramp)
	0.18f,	// bandSoftness
	0.75f,	// shadowTint
	1.00f,	// specStrength
	96.0f,	// specPower
	0.45f,	// rimStrength
	2.6f,	// rimPower
	0.15f,	// ambient
	0.030f,	// outlineWidth
	1,		// outline
	1,		// trackSun
	45.0f,	// lightYaw
	55.0f,	// lightPitch
	0.45f,	// glassOpacity
	0.45f,	// clothWeave
	0.50f,	// metalRoughBias
	1.00f,	// envStrength
	2.00f,	// rowHeight
	2.20f,	// rowSpacing
	1.00f,	// ballScale
	5,
	0.02f,
};

// ---------------------------------------------------------------------------
// D3D9 shader constant blocks
//
// Constant registers are global device state and are NOT shadowed per shader:
// whatever the last SetPixelShaderConstantF wrote stays there for every later
// draw in the pass. librw owns VS c0..c40 and PS c0 (fog); BuildingLight3D
// owns PS c64..c82 (sun direction/colour, shadow matrices, near plane). The
// old layout here — VS c60/c64, PS c64..c74 — therefore overwrote the level's
// lighting constants on every sphere the handler drew, and because those
// constants are what BuildingLight3D hands to the building shader on the NEXT
// frame, the whole map came out as flat untextured white geometry.
//
// Current allocation, shared with the other custom shader modules:
//   librw                VS c0..c40,    PS c0
//   BuildingLight3D      PS c64..c82
//   ToonChar3D           PS c96..c108,  VS c112..c116
//   ToonShade3D (this)   PS c128..c138, VS c144..c148
// New modules must claim a fresh range above these; never reuse a lower one.
// The numbers in the shader source strings below must match this table.
// ---------------------------------------------------------------------------
enum
{
	TSPS_BASE    = 128,	// baseColor..matParams, 11 consecutive vectors
	TSPS_OUTLINE = 136,	// outlineColor, also bound by TOON_OUTLINE_PS
	TSVS_WORLD   = 144,	// float4x4, spans c144..c147
	TSVS_PARAMS  = 148	// vsParams
};

static const char TOON_VS[] =
	"float4x4 viewProj : register(c0);\n"	// VSLOC_combined
	"float4x4 world    : register(c144);\n"	// TSVS_WORLD: private block, see TOON_PS_BASE note
	"float4   vsParams : register(c148);\n"	// x: outline extrusion
	"struct VS_in { float3 Pos : POSITION; float3 Nrm : NORMAL; float2 UV : TEXCOORD0; };\n"
	"struct VS_out { float4 Pos : POSITION; float3 World : TEXCOORD0; float3 Nrm : TEXCOORD1; float2 UV : TEXCOORD2; };\n"
	"VS_out main(VS_in i)\n"
	"{\n"
	"	VS_out o;\n"
	"	float4 wp = mul(world, float4(i.Pos, 1.0));\n"
	"	float3 nw = normalize(mul((float3x3)world, i.Nrm));\n"
	"	wp.xyz += nw * vsParams.x;\n"
	"	o.Pos = mul(viewProj, wp);\n"
	"	o.World = wp.xyz;\n"
	"	o.Nrm = nw;\n"
	"	o.UV = i.UV;\n"
	"	return o;\n"
	"}\n";

static const char TOON_FILL_PS[] =
	"float4 baseColor   : register(c128);\n"	// TSPS_BASE   rgb
	"float4 rampParams  : register(c129);\n"	// x bands, y softness, z spec strength, w spec power
	"float4 lookParams  : register(c130);\n"	// x rim strength, y rim power, z ambient, w env strength
	"float4 lightDir    : register(c131);\n"	// xyz surface -> light
	"float4 lightColor  : register(c132);\n"	// rgb
	"float4 shadowColor : register(c133);\n"	// rgb
	"float4 rimColor    : register(c134);\n"	// rgb
	"float4 camPos      : register(c135);\n"	// xyz
	"float4 outlineColor: register(c136);\n"	// TSPS_OUTLINE
	"float4 shadeParams : register(c137);\n"	// x shadow tint
	"float4 matParams   : register(c138);\n"	// x material, y roughness, z glass opacity, w weave
	// Stylized sky/horizon/ground probe. The horizon edge widens with
	// roughness, which is what makes the six metals read as different finishes
	// without a cubemap or a render target.
	"float3 EnvColor(float3 R, float rough)\n"
	"{\n"
	"	float h = R.z;\n"
	"	float w = 0.015 + 0.30*rough;\n"
	"	float3 ground = float3(0.16, 0.15, 0.13);\n"
	"	float3 horizon = float3(1.00, 0.90, 0.70);\n"
	"	float3 sky = float3(0.42, 0.64, 0.98);\n"
	"	float3 c = lerp(ground, horizon, smoothstep(-w, w, h));\n"
	"	c = lerp(c, sky, smoothstep(0.04, 0.50 + 0.40*rough, h));\n"
	"	c = lerp(c, (ground + horizon + sky)/3.0, saturate(pow(rough, 1.2)*1.25));\n"
	"	return c;\n"
	"}\n"
	"float4 main(float3 world : TEXCOORD0, float3 nrm : TEXCOORD1, float2 uv : TEXCOORD2) : COLOR\n"
	"{\n"
	"	float3 N = normalize(nrm);\n"
	"	float3 V = normalize(camPos.xyz - world);\n"
	"	float3 L = normalize(lightDir.xyz);\n"
	"	float3 H = normalize(L + V);\n"
	"	float ndl = dot(N, L);\n"
	"	float halfL = saturate(ndl*0.5 + 0.5);\n"
	"	float3 base = baseColor.rgb;\n"
	"	float specRaw = pow(saturate(dot(N, H)), max(rampParams.w, 1.0));\n"
	"	float spec = smoothstep(0.55, 0.72, specRaw) * rampParams.z;\n"
	"	float mt = matParams.x;\n"
	"	if(mt > 2.5){\n"
	"		float bands = max(matParams.y, 1.0);\n"
	"		float scaled = halfL * bands;\n"
	"		float soft = max(matParams.w * 0.49, 0.00001);\n"
	"		float stepv = smoothstep(0.5-soft, 0.5+soft, frac(scaled));\n"
	"		float lit = saturate((floor(scaled)+stepv)/bands);\n"
	"		float3 shade = base * lerp(float3(1,1,1), shadowColor.rgb*0.55, shadeParams.x);\n"
	"		float3 col = lerp(shade, base*lightColor.rgb, lit) + base*lookParams.z;\n"
	"		col += lightColor.rgb * spec;\n"
	"		float fres = pow(1.0-saturate(dot(N,V)), max(lookParams.y,0.25));\n"
	"		col += rimColor.rgb * fres * lookParams.x * saturate(0.3+0.7*halfL);\n"
	"		return float4(saturate(col),1.0);\n"
	"	}\n"
	// --- metal: environment reflection with a roughness-driven horizon ---
	"	if(mt > 1.5){\n"
	"		float rough = saturate(matParams.y);\n"
	"		float3 R = reflect(-V, N);\n"
	"		float3 env = EnvColor(R, rough);\n"
	"		float3 metal = base * (env * lookParams.w * 1.15 + 0.08);\n"
	"		metal += base * (0.12 * halfL);\n"
	"		float sun = pow(saturate(dot(R, L)), lerp(96.0, 4.0, rough))\n"
	"		          * lerp(1.8, 0.20, rough) * lookParams.w;\n"
	"		metal += lightColor.rgb * sun;\n"
	"		float specPow = lerp(320.0, 8.0, rough);\n"
	"		float specM = pow(saturate(dot(N, H)), specPow);\n"
	"		float edge = 0.58 - 0.28*rough;\n"
	"		specM = smoothstep(edge, edge + 0.12, specM) * lerp(1.2, 0.06, rough) * rampParams.z;\n"
	"		metal += lightColor.rgb * specM;\n"
	"		metal *= lerp(1.0, 0.78, rough);\n"
	"		return float4(saturate(metal), 1.0);\n"
	"	}\n"
	// --- glass: Fresnel body + environment rim, alpha blended ---
	"	if(mt < 0.5){\n"
	"		float fres = pow(1.0 - saturate(dot(N, V)), 2.2);\n"
	"		float3 refl = EnvColor(reflect(-V, N), 0.12);\n"
	"		float3 glass = base*(0.06 + 0.75*fres)\n"
	"		             + refl*(0.20 + 0.35*lookParams.w)\n"
	"		             + lightColor.rgb*(spec*1.5);\n"
	"		float a = saturate(matParams.z + (1.0 - matParams.z)*fres*0.70);\n"
	"		return float4(saturate(glass), a);\n"
	"	}\n"
	// --- cotton: soft banded ramp plus a procedural weave ---
	"	float3 cloth = base;\n"
	"	float weave = sin(uv.x*6.2831853*56.0)*sin(uv.y*6.2831853*56.0);\n"
	"	cloth *= 1.0 - matParams.w*0.12*(0.5 + 0.5*weave);\n"
	"	float bands = max(rampParams.x, 1.0);\n"
	"	float scaled = halfL * bands;\n"
	"	float edge = frac(scaled);\n"
	"	float soft = clamp(rampParams.y, 0.15, 0.49);\n"
	"	float stepv = smoothstep(0.5 - soft, 0.5 + soft, edge);\n"
	"	float lit = saturate((floor(scaled) + stepv) / bands);\n"
	"	float3 shadowMul = lerp(float3(1.0, 1.0, 1.0), shadowColor.rgb*0.55, shadeParams.x);\n"
	"	float3 shade = cloth * shadowMul;\n"
	"	float3 litCol = cloth * lightColor.rgb;\n"
	"	float3 col = lerp(shade, litCol, lit) + cloth*lookParams.z;\n"
	"	col += lightColor.rgb * (spec*0.06);\n"
	"	float fres = pow(1.0 - saturate(dot(N, V)), max(lookParams.y, 0.25));\n"
	"	col += rimColor.rgb * (fres * lookParams.x * 0.35);\n"
	"	return float4(saturate(col), 1.0);\n"
	"}\n";

static const char TOON_OUTLINE_PS[] =
	"float4 outlineColor : register(c136);\n"	// TSPS_OUTLINE
	"float4 main() : COLOR\n"
	"{\n"
	"	return float4(outlineColor.rgb, 1.0);\n"
	"}\n";

struct SToonVertex
{
	float x, y, z;
	float nx, ny, nz;
	float u, v;
};

struct SToonMesh
{
	IDirect3DVertexBuffer9 *vb;
	IDirect3DIndexBuffer9 *ib;
	uint32 numVerts;
	uint32 numTris;
};

struct SToonBall
{
	int32 mat;
	float rough;
	CVector pos;
	float scale;
	float color[3];
};

struct SToonMaterialDef
{
	int32 mat;
	float rough;
	float color[3];
};

// Roughness progression is the point of the row: glass, cotton, then steel
// mirror -> brushed -> satin -> rough, then gold and copper. Glass and cotton
// sit at the left end so the automated camera sees them against the sea.
static const SToonMaterialDef ms_aRow[] = {
	{ TOONMAT_GLASS, 0.00f, { 0.70f, 0.88f, 1.00f } },
	{ TOONMAT_CLOTH, 0.00f, { 0.93f, 0.90f, 0.84f } },
	{ TOONMAT_METAL, 0.05f, { 0.88f, 0.90f, 0.94f } },
	{ TOONMAT_METAL, 0.30f, { 0.88f, 0.90f, 0.94f } },
	{ TOONMAT_METAL, 0.55f, { 0.88f, 0.90f, 0.94f } },
	{ TOONMAT_METAL, 0.82f, { 0.88f, 0.90f, 0.94f } },
	{ TOONMAT_METAL, 0.15f, { 1.00f, 0.80f, 0.35f } },
	{ TOONMAT_METAL, 0.35f, { 1.00f, 0.55f, 0.35f } },
};

static const float ms_comicColors[][3] = {
	{ 0.90f, 0.12f, 0.12f },
	{ 0.98f, 0.82f, 0.10f },
	{ 0.10f, 0.38f, 0.92f },
	{ 0.10f, 0.70f, 0.25f },
	{ 0.85f, 0.15f, 0.75f },
};

static_assert(ARRAY_SIZE(ms_aRow) + ARRAY_SIZE(ms_comicColors) <= TOON_MAX_BALLS,
	"Material rows exceed the ball array");

static SToonMesh ms_sphere;
static SToonBall ms_aBalls[TOON_MAX_BALLS];
static int32 ms_nBalls;

static CVector ms_anchorCenter;
static CVector ms_anchorRight;
static float ms_anchorRefZ;
static float ms_usedRowHeight;
static float ms_usedRowSpacing;
static float ms_usedBallScale;

static IDirect3DVertexShader9 *ms_pVS;
static IDirect3DPixelShader9 *ms_pFillPS;
static IDirect3DPixelShader9 *ms_pOutlinePS;
static IDirect3DVertexDeclaration9 *ms_pDecl;
static bool ms_bReady;
static bool ms_bTried;
static bool ms_bPlaced;
static uint32 ms_nPlayingStart;
static uint32 ms_nLastLog;
static uint32 ms_nDrawCalls;
static bool ms_bLogOpened;

static float
ToonClampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static int32
ToonClampi(int32 v, int32 lo, int32 hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static void
ToonLog(const char *fmt, ...)
{
	FILE *f = fopen("reVC-toon.log", "a");
	if(f == nil)
		return;
	if(!ms_bLogOpened){
		ms_bLogOpened = true;
		fprintf(f, "==== reVC toon material row ====\n");
	}
	fprintf(f, "[toon] ");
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
		ToonLog("no d3dcompiler available");
		return nil;
	}

	void *code = nil;
	void *errors = nil;
	if(sCompile(src, strlen(src), "toon", nil, nil, "main", profile, 0, 0, &code, &errors) < 0 || code == nil){
		if(errors){
			void **vt = *(void***)errors;
			const char *msg = (const char*)((BufFn)vt[3])(errors);
			if(msg != nil && *msg)
				ToonLog("%s compile failed: %s", profile, msg);
			((ReleaseFn)vt[2])(errors);
		}else
			ToonLog("%s compile failed", profile);
		return nil;
	}
	void **vt = *(void***)code;
	void *bytes = ((BufFn)vt[3])(code);
	void *shader = vertex ? rw::d3d::createVertexShader(bytes)
	                      : rw::d3d::createPixelShader(bytes);
	((ReleaseFn)vt[2])(code);
	return shader;
}

static bool
CreateMesh(SToonMesh *m, const SToonVertex *verts, uint32 numVerts, const uint16 *idx, uint32 numIndices)
{
	m->numVerts = numVerts;
	m->numTris = numIndices / 3;
	if(FAILED(d3ddevice->CreateVertexBuffer(numVerts*sizeof(SToonVertex), D3DUSAGE_WRITEONLY,
		0, D3DPOOL_MANAGED, &m->vb, nil))){
		ToonLog("CreateVertexBuffer failed");
		return false;
	}
	void *p = nil;
	if(FAILED(m->vb->Lock(0, 0, &p, 0))){
		ToonLog("vertex lock failed");
		return false;
	}
	memcpy(p, verts, numVerts*sizeof(SToonVertex));
	m->vb->Unlock();

	if(FAILED(d3ddevice->CreateIndexBuffer(numIndices*sizeof(uint16), D3DUSAGE_WRITEONLY,
		D3DFMT_INDEX16, D3DPOOL_MANAGED, &m->ib, nil))){
		ToonLog("CreateIndexBuffer failed");
		return false;
	}
	if(FAILED(m->ib->Lock(0, 0, &p, 0))){
		ToonLog("index lock failed");
		return false;
	}
	memcpy(p, idx, numIndices*sizeof(uint16));
	m->ib->Unlock();
	return true;
}

static bool
BuildSphere(SToonMesh *m)
{
	const int32 SEG = 32, RING = 16;
	static SToonVertex verts[(RING+1)*(SEG+1)];
	static uint16 idx[SEG*RING*6];
	uint32 nv = 0, ni = 0;
	for(int32 r = 0; r <= RING; r++){
		float v = float(r)/float(RING);
		float phi = v * PI;
		float y = cosf(phi);
		float rad = sinf(phi);
		for(int32 s = 0; s <= SEG; s++){
			float u = float(s)/float(SEG);
			float theta = u * 2.0f*PI;
			float x = rad*cosf(theta);
			float z = rad*sinf(theta);
			verts[nv].x = x; verts[nv].y = y; verts[nv].z = z;
			verts[nv].nx = x; verts[nv].ny = y; verts[nv].nz = z;
			verts[nv].u = u; verts[nv].v = v;
			nv++;
		}
	}
	for(int32 r = 0; r < RING; r++){
		for(int32 s = 0; s < SEG; s++){
			uint16 a = uint16(r*(SEG+1) + s);
			uint16 b = uint16(a + 1);
			uint16 c = uint16(a + SEG + 1);
			uint16 d = uint16(c + 1);
			idx[ni++] = a; idx[ni++] = b; idx[ni++] = c;
			idx[ni++] = b; idx[ni++] = d; idx[ni++] = c;
		}
	}
	return CreateMesh(m, verts, nv, idx, ni);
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

	ms_pVS = (IDirect3DVertexShader9*)CompileShader(TOON_VS, "vs_3_0", true);
	ms_pFillPS = (IDirect3DPixelShader9*)CompileShader(TOON_FILL_PS, "ps_3_0", false);
	ms_pOutlinePS = (IDirect3DPixelShader9*)CompileShader(TOON_OUTLINE_PS, "ps_3_0", false);
	if(ms_pVS == nil || ms_pFillPS == nil || ms_pOutlinePS == nil){
		ToonLog("init failed: vs=%d fill=%d outline=%d",
			ms_pVS ? 1 : 0, ms_pFillPS ? 1 : 0, ms_pOutlinePS ? 1 : 0);
		return false;
	}

	static const D3DVERTEXELEMENT9 decl[] = {
		{ 0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
		{ 0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0 },
		{ 0, 24, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
		D3DDECL_END()
	};
	if(FAILED(d3ddevice->CreateVertexDeclaration(decl, &ms_pDecl))){
		ToonLog("vertex declaration rejected");
		return false;
	}

	if(!BuildSphere(&ms_sphere))
		return false;

	ms_bReady = true;
	ToonLog("init ok: sphere=%d tris, vs_3_0+ps_3_0", int32(ms_sphere.numTris));
	return true;
}

struct SRawToonState
{
	DWORD alphaBlend, srcBlend, destBlend, blendOp, alphaTest, zEnable, zWrite, cull;
};

static void
CaptureState(SRawToonState *s)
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
}

static void
RestoreState(const SRawToonState *s)
{
	rw::d3d::setStreamSource(0, nil, 0, 0);
	rw::d3d::setIndices(nil);
	rw::d3d::setVertexDeclaration(nil);
	rw::d3d::setVertexShader(nil);
	rw::d3d::setPixelShader(nil);
	rw::d3d::setTexture(0, nil);

	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, s->alphaBlend);
	d3ddevice->SetRenderState(D3DRS_SRCBLEND, s->srcBlend);
	d3ddevice->SetRenderState(D3DRS_DESTBLEND, s->destBlend);
	d3ddevice->SetRenderState(D3DRS_BLENDOP, s->blendOp);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, s->alphaTest);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, s->zEnable);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, s->zWrite);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, s->cull);
}

// Row-major world matrix for row-vector-free HLSL (mul(world, float4)).
// Local X -> world X, local Y -> world Z (up), local Z -> world -Y. Uniform
// scale, so the shader can transform normals with the same 3x3.
static void
BuildObjectMatrix(const CVector &pos, float scale, float *rows)
{
	rows[0] = scale; rows[1] = 0.0f;  rows[2] = 0.0f;  rows[3] = 0.0f;
	rows[4] = 0.0f;  rows[5] = 0.0f;  rows[6] = scale; rows[7] = 0.0f;
	rows[8] = 0.0f;  rows[9] = -scale; rows[10] = 0.0f; rows[11] = 0.0f;
	rows[12] = pos.x; rows[13] = pos.y; rows[14] = pos.z; rows[15] = 1.0f;
}

static void
DrawBall(const SToonBall &b, bool fill)
{
	float rows[16];
	BuildObjectMatrix(b.pos, b.scale, rows);
	d3ddevice->SetVertexShaderConstantF(TSVS_WORLD, rows, 4);

	rw::d3d::setStreamSource(0, ms_sphere.vb, 0, sizeof(SToonVertex));
	rw::d3d::setIndices(ms_sphere.ib);

	if(fill){
		float col[4] = { b.color[0], b.color[1], b.color[2], 1.0f };
		d3ddevice->SetPixelShaderConstantF(TSPS_BASE, col, 1);

		float mat[4] = { float(b.mat), 0.0f, 1.0f, 0.0f };
		if(b.mat == TOONMAT_GLASS){
			mat[1] = 0.12f;
			mat[2] = ToonClampf(ToonTuning.glassOpacity, 0.02f, 0.98f);
		}else if(b.mat == TOONMAT_CLOTH){
			mat[3] = ToonClampf(ToonTuning.clothWeave, 0.0f, 1.0f);
		}else if(b.mat == TOONMAT_COMIC){
			mat[1] = float(ToonClampi(ToonTuning.comicBands, 1, 8));
			mat[3] = ToonClampf(ToonTuning.comicSoftness, 0.0f, 0.49f);
		}else{
			float bias = (ToonClampf(ToonTuning.metalRoughBias, 0.0f, 1.0f) - 0.5f)*0.6f;
			mat[1] = ToonClampf(b.rough + bias, 0.02f, 1.0f);
		}
		d3ddevice->SetPixelShaderConstantF(TSPS_BASE + 10, mat, 1);
	}

	d3ddevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, ms_sphere.numVerts, 0, ms_sphere.numTris);
	ms_nDrawCalls++;
}

static float
GroundBelow(float x, float y, float refZ)
{
	bool found = false;
	float z = CWorld::FindGroundZFor3DCoord(x, y, refZ + 4.0f, &found);
	if(!found)
		z = refZ;
	return z;
}

static void
BuildGallery(const CVector &center, const CVector &right, float refZ)
{
	const int32 count = int32(ARRAY_SIZE(ms_aRow));
	float spacing = Max(0.5f, ToonTuning.rowSpacing);

	// The row floats above the highest ground sample so no sphere is buried on
	// a slope and no stand is needed.
	float maxGz = -1e9f;
	for(int32 i = 0; i < count; i++){
		float offset = (float(i) - (count-1)*0.5f) * spacing;
		CVector p = center + right*offset;
		maxGz = Max(maxGz, GroundBelow(p.x, p.y, refZ));
	}
	float rowZ = maxGz + Max(0.6f, ToonTuning.rowHeight);

	ms_nBalls = 0;
	for(int32 i = 0; i < count; i++){
		float offset = (float(i) - (count-1)*0.5f) * spacing;
		CVector p = center + right*offset;
		SToonBall &b = ms_aBalls[ms_nBalls++];
		b.mat = ms_aRow[i].mat;
		b.rough = ms_aRow[i].rough;
		b.pos = CVector(p.x, p.y, rowZ);
		b.scale = Max(0.25f, ToonTuning.ballScale);
		b.color[0] = ms_aRow[i].color[0];
		b.color[1] = ms_aRow[i].color[1];
		b.color[2] = ms_aRow[i].color[2];
	}

	float radius = Max(0.25f, ToonTuning.ballScale);
	float rowGap = radius * 2.0f + 0.4f;
	for(int32 i = 0; i < ms_nBalls; i++)
		ms_aBalls[i].pos.z += rowGap;
	const int32 comicCount = int32(ARRAY_SIZE(ms_comicColors));
	for(int32 i = 0; i < comicCount; i++){
		CVector p = center + right*((float(i) - (comicCount-1)*0.5f)*spacing);
		SToonBall &b = ms_aBalls[ms_nBalls++];
		b.mat = TOONMAT_COMIC;
		b.rough = 0.0f;
		b.pos = CVector(p.x, p.y, rowZ);
		b.scale = radius;
		memcpy(b.color, ms_comicColors[i], sizeof(b.color));
	}

	ms_anchorCenter = center;
	ms_anchorRight = right;
	ms_anchorRefZ = refZ;
	ms_usedRowHeight = ToonTuning.rowHeight;
	ms_usedRowSpacing = ToonTuning.rowSpacing;
	ms_usedBallScale = ToonTuning.ballScale;
	ms_bPlaced = true;

	ToonLog("GALLERY n=%d rowZ=%.1f groundMax=%.1f spacing=%.2f height=%.2f scale=%.2f center=(%.1f %.1f)",
		int32(ms_nBalls), rowZ, maxGz, spacing, ToonTuning.rowHeight, ToonTuning.ballScale,
		center.x, center.y);}

static void
GalleryBasis(CVector *forward, CVector *right)
{
	CVector f = TheCamera.GetForward();
	f.z = 0.0f;
	float len = sqrtf(f.x*f.x + f.y*f.y);
	if(len < 1e-4f){
		f = CVector(0.0f, 1.0f, 0.0f);
		len = 1.0f;
	}
	f.x /= len;
	f.y /= len;
	*forward = f;
	*right = CVector(f.y, -f.x, 0.0f);
}

static void
PlaceAhead(float dist, float shift)
{
	CVector f, r;
	GalleryBasis(&f, &r);
	CVector cam = TheCamera.GetPosition();
	CVector center = cam + f*dist + r*shift;
	ToonLog("PLACE cam=(%.1f %.1f %.1f) fwd=(%.2f %.2f %.2f) center=(%.1f %.1f %.1f) dist=%.1f shift=%.1f",
		cam.x, cam.y, cam.z, f.x, f.y, f.z, center.x, center.y, center.z, dist, shift);
	BuildGallery(center, r, cam.z - 1.0f);
}

void
CToonShade3D::PlaceGalleryInFrontOfCamera(float dist)
{
	PlaceAhead(dist, 0.0f);
}

void
CToonShade3D::PlaceGalleryAtPlayer(void)
{
	CPlayerPed *ped = FindPlayerPed();
	if(ped == nil)
		return;
	CVector f, r;
	GalleryBasis(&f, &r);
	BuildGallery(ped->GetPosition() + f*10.0f, r, ped->GetPosition().z);
}

void
CToonShade3D::RemoveGallery(void)
{
	ms_nBalls = 0;
	ms_bPlaced = true;
	ToonLog("gallery removed");
}

void
CToonShade3D::ResetTuning(void)
{
	ToonTuning.enabled = 0;
	ToonTuning.bands = 3;
	ToonTuning.bandSoftness = 0.18f;
	ToonTuning.shadowTint = 0.75f;
	ToonTuning.specStrength = 1.00f;
	ToonTuning.specPower = 96.0f;
	ToonTuning.rimStrength = 0.45f;
	ToonTuning.rimPower = 2.6f;
	ToonTuning.ambient = 0.15f;
	ToonTuning.outlineWidth = 0.030f;
	ToonTuning.outline = 1;
	ToonTuning.trackSun = 1;
	ToonTuning.lightYaw = 45.0f;
	ToonTuning.lightPitch = 55.0f;
	ToonTuning.glassOpacity = 0.45f;
	ToonTuning.clothWeave = 0.45f;
	ToonTuning.metalRoughBias = 0.50f;
	ToonTuning.envStrength = 1.00f;
	ToonTuning.rowHeight = 2.00f;
	ToonTuning.rowSpacing = 2.20f;
	ToonTuning.ballScale = 1.00f;
	ToonTuning.comicBands = 5;
	ToonTuning.comicSoftness = 0.02f;
	ToonLog("tuning reset");
}

bool CToonShade3D::HasGallery(void) { return ms_nBalls > 0; }
int32 CToonShade3D::GetObjectCount(void) { return ms_nBalls; }
int32 CToonShade3D::GetDrawCalls(void) { return ms_nDrawCalls; }

// Test-only: the automated driver cannot open the debug menu, so it seeds the
// same globals the menu edits. Everything still goes through ToonTuning, which
// is what Render uploads to the shaders every frame.
static void
ApplyAutoTestTuning(void)
{
	static bool applied;
	if(applied || !gbToonAutoTest)
		return;
	applied = true;

	const char *v;
	if((v = getenv("REVC_TOON_BANDS")) != nil) ToonTuning.bands = atoi(v);
	if((v = getenv("REVC_TOON_SOFT")) != nil) ToonTuning.bandSoftness = float(atof(v));
	if((v = getenv("REVC_TOON_SHADOW")) != nil) ToonTuning.shadowTint = float(atof(v));
	if((v = getenv("REVC_TOON_TRACKSUN")) != nil) ToonTuning.trackSun = atoi(v);
	if((v = getenv("REVC_TOON_LIGHTYAW")) != nil) ToonTuning.lightYaw = float(atof(v));
	if((v = getenv("REVC_TOON_LIGHTPITCH")) != nil) ToonTuning.lightPitch = float(atof(v));
	if((v = getenv("REVC_TOON_OUTLINE")) != nil) ToonTuning.outline = atoi(v);
	if((v = getenv("REVC_TOON_OUTLINEW")) != nil) ToonTuning.outlineWidth = float(atof(v));
	if((v = getenv("REVC_TOON_GLASS")) != nil) ToonTuning.glassOpacity = float(atof(v));
	if((v = getenv("REVC_TOON_WEAVE")) != nil) ToonTuning.clothWeave = float(atof(v));
	if((v = getenv("REVC_TOON_ROUGHBIAS")) != nil) ToonTuning.metalRoughBias = float(atof(v));
	if((v = getenv("REVC_TOON_ENV")) != nil) ToonTuning.envStrength = float(atof(v));
	if((v = getenv("REVC_TOON_ROWH")) != nil) ToonTuning.rowHeight = float(atof(v));
	if((v = getenv("REVC_TOON_ROWSP")) != nil) ToonTuning.rowSpacing = float(atof(v));
	if((v = getenv("REVC_TOON_BALLSCALE")) != nil) ToonTuning.ballScale = float(atof(v));

	ToonLog("TEST tuning bands=%d soft=%.2f shadow=%.2f trackSun=%d yaw=%.0f pitch=%.0f glass=%.2f weave=%.2f roughBias=%.2f env=%.2f rowH=%.2f rowSp=%.2f scale=%.2f",
		int32(ToonTuning.bands), ToonTuning.bandSoftness, ToonTuning.shadowTint,
		int32(ToonTuning.trackSun), ToonTuning.lightYaw, ToonTuning.lightPitch,
		ToonTuning.glassOpacity, ToonTuning.clothWeave, ToonTuning.metalRoughBias,
		ToonTuning.envStrength, ToonTuning.rowHeight, ToonTuning.rowSpacing, ToonTuning.ballScale);
}

static bool
LayoutChanged(void)
{
	return fabsf(ToonTuning.rowHeight - ms_usedRowHeight) > 0.001f ||
	       fabsf(ToonTuning.rowSpacing - ms_usedRowSpacing) > 0.001f ||
	       fabsf(ToonTuning.ballScale - ms_usedBallScale) > 0.001f;
}

void
CToonShade3D::Process(void)
{
	if(gGameState != GS_PLAYING_GAME){
		ms_nPlayingStart = 0;
		return;
	}
	ApplyAutoTestTuning();

	if(ms_nBalls > 0 && LayoutChanged())
		BuildGallery(ms_anchorCenter, ms_anchorRight, ms_anchorRefZ);

	uint32 now = CTimer::GetTimeInMilliseconds();
	if(ms_nPlayingStart == 0)
		ms_nPlayingStart = now;

	if(ms_bPlaced)
		return;

	// -chartest wants an unobstructed view of the character; the material row
	// would sit right across it.
	if(gbCharAutoTest && !gbToonAutoTest)
		return;

	// The sample row is a debug visual. With the feature off it must not be
	// dropped into the world at all, otherwise a row of giant coloured spheres
	// shows up in front of the player in every ordinary run.
	if(!ToonTuning.enabled && !gbToonAutoTest)
		return;

	// Wait for the camera/player to settle after the load, then put the row in
	// front of the view. -toontest waits longer because the watertest driver
	// teleports and turns the camera in its first frames.
	uint32 delay = gbToonAutoTest ? 2000 : 700;
	if(now - ms_nPlayingStart < delay)
		return;

	float dist = 13.0f;
	float shift = 0.0f;
	if(gbToonAutoTest){
		const char *env = getenv("REVC_TOON_DIST");
		if(env != nil){
			float v = float(atof(env));
			if(v >= 4.0f && v <= 80.0f)
				dist = v;
		}
		// Screenshot-only: move the row sideways so the player model (always
		// centred in the third-person camera) does not cover a sample.
		const char *shiftEnv = getenv("REVC_TOON_SHIFT");
		if(shiftEnv != nil){
			float v = float(atof(shiftEnv));
			if(v >= -12.0f && v <= 12.0f)
				shift = v;
		}
	}
	PlaceAhead(dist, shift);
}

void
CToonShade3D::Render(void)
{
	ms_nDrawCalls = 0;
	if(ms_nBalls == 0 || !ToonTuning.enabled)
		return;
	if(!EnsureInit())
		return;

	SRawToonState saved;
	CaptureState(&saved);

	rw::d3d::uploadMatrices();
	rw::d3d::setVertexShader(ms_pVS);
	rw::d3d::setVertexDeclaration(ms_pDecl);
	rw::d3d::setTexture(0, nil);

	d3ddevice->SetRenderState(D3DRS_ZENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);

	CVector cam = TheCamera.GetPosition();

	CVector light;
	if(ToonTuning.trackSun){
		light = DirectionalLightDirectionForFrame;
		float len = light.Magnitude();
		if(len > 1e-5f)
			light /= len;
		else
			light = CVector(0.3f, 0.3f, 0.9f);
	}else{
		float yaw = DEGTORAD(ToonTuning.lightYaw);
		float pitch = DEGTORAD(ToonTuning.lightPitch);
		light = CVector(cosf(pitch)*cosf(yaw), cosf(pitch)*sinf(yaw), sinf(pitch));
	}
	float lightCol[4] = {
		ToonClampf(DirectionalLightColourForFrame.red, 0.0f, 1.2f),
		ToonClampf(DirectionalLightColourForFrame.green, 0.0f, 1.2f),
		ToonClampf(DirectionalLightColourForFrame.blue, 0.0f, 1.2f),
		1.0f
	};
	float ramp[4] = {
		float(ToonClampi(ToonTuning.bands, 1, 8)), ToonClampf(ToonTuning.bandSoftness, 0.0f, 0.49f),
		ToonClampf(ToonTuning.specStrength, 0.0f, 3.0f), Max(1.0f, ToonTuning.specPower)
	};
	float look[4] = {
		ToonClampf(ToonTuning.rimStrength, 0.0f, 3.0f), Max(0.25f, ToonTuning.rimPower),
		ToonClampf(ToonTuning.ambient, 0.0f, 1.5f), ToonClampf(ToonTuning.envStrength, 0.0f, 2.5f)
	};
	float dir[4] = { light.x, light.y, light.z, 0.0f };
	float shadow[4] = { 0.42f, 0.50f, 0.74f, 0.0f };
	float rim[4] = { 1.00f, 0.90f, 0.70f, 0.0f };
	float camPos[4] = { cam.x, cam.y, cam.z, 0.0f };
	float shade[4] = { ToonClampf(ToonTuning.shadowTint, 0.0f, 1.0f), 0.0f, 0.0f, 0.0f };
	float outlineCol[4] = { 0.045f, 0.035f, 0.055f, 1.0f };
	float vsNoExtrude[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

	d3ddevice->SetPixelShaderConstantF(TSPS_BASE + 1, ramp, 1);
	d3ddevice->SetPixelShaderConstantF(TSPS_BASE + 2, look, 1);
	d3ddevice->SetPixelShaderConstantF(TSPS_BASE + 3, dir, 1);
	d3ddevice->SetPixelShaderConstantF(TSPS_BASE + 4, lightCol, 1);
	d3ddevice->SetPixelShaderConstantF(TSPS_BASE + 5, shadow, 1);
	d3ddevice->SetPixelShaderConstantF(TSPS_BASE + 6, rim, 1);
	d3ddevice->SetPixelShaderConstantF(TSPS_BASE + 7, camPos, 1);
	d3ddevice->SetPixelShaderConstantF(TSPS_OUTLINE, outlineCol, 1);
	d3ddevice->SetPixelShaderConstantF(TSPS_BASE + 9, shade, 1);

	// Outlines first: the hull is the surface pushed along its normal and only
	// back faces are kept. CULL_CCW keeps the clockwise (back) faces here; the
	// fill pass uses CULL_CW, which is what the engine's rwCULLMODECULLBACK maps
	// to for its own geometry. Glass is skipped: a solid black ring would read
	// as a hole, and its Fresnel rim already supplies the silhouette.
	if(ToonTuning.outline && ToonTuning.outlineWidth > 0.0001f){
		d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
		rw::d3d::setPixelShader(ms_pOutlinePS);
		float vs[4] = { ToonTuning.outlineWidth, 0.0f, 0.0f, 0.0f };
		d3ddevice->SetVertexShaderConstantF(TSVS_PARAMS, vs, 1);
		for(int32 i = 0; i < ms_nBalls; i++)
			if(ms_aBalls[i].mat != TOONMAT_GLASS)
				DrawBall(ms_aBalls[i], false);
	}

	// Opaque fills.
	d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
	rw::d3d::setPixelShader(ms_pFillPS);
	d3ddevice->SetVertexShaderConstantF(TSVS_PARAMS, vsNoExtrude, 1);
	for(int32 i = 0; i < ms_nBalls; i++)
		if(ms_aBalls[i].mat != TOONMAT_GLASS)
			DrawBall(ms_aBalls[i], true);

	// Glass fill: alpha blend, depth test on, depth write ON so the water pass
	// that runs later cannot paint over the transparent sphere. A single
	// convex front-face layer makes depth writing safe here.
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
	d3ddevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
	d3ddevice->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
	for(int32 i = 0; i < ms_nBalls; i++)
		if(ms_aBalls[i].mat == TOONMAT_GLASS)
			DrawBall(ms_aBalls[i], true);

	RestoreState(&saved);

	uint32 now = CTimer::GetTimeInMilliseconds();
	if(now >= ms_nLastLog){
		ms_nLastLog = now + TOON_LOG_MS;
		CVector fwd = TheCamera.GetForward();
		ToonLog("render objects=%d draws=%d glass=%.2f weave=%.2f roughBias=%.2f env=%.2f light=(%.2f %.2f %.2f) cam=(%.1f %.1f %.1f)",
			int32(ms_nBalls), int32(ms_nDrawCalls),
			ToonTuning.glassOpacity, ToonTuning.clothWeave, ToonTuning.metalRoughBias, ToonTuning.envStrength,
			light.x, light.y, light.z, cam.x, cam.y, cam.z);
	}
}

void
CToonShade3D::Shutdown(void)
{
	if(ms_pDecl){ ms_pDecl->Release(); ms_pDecl = nil; }
	if(ms_pVS){ ms_pVS->Release(); ms_pVS = nil; }
	if(ms_pFillPS){ ms_pFillPS->Release(); ms_pFillPS = nil; }
	if(ms_pOutlinePS){ ms_pOutlinePS->Release(); ms_pOutlinePS = nil; }
	if(ms_sphere.vb){ ms_sphere.vb->Release(); ms_sphere.vb = nil; }
	if(ms_sphere.ib){ ms_sphere.ib->Release(); ms_sphere.ib = nil; }
	ms_nBalls = 0;
	ms_bReady = false;
	ms_bTried = false;
}

#else // RW_D3D9

SToonTuning ToonTuning = { 0 };

void CToonShade3D::Process(void) {}
void CToonShade3D::Render(void) {}
void CToonShade3D::Shutdown(void) {}
void CToonShade3D::PlaceGalleryAtPlayer(void) {}
void CToonShade3D::PlaceGalleryInFrontOfCamera(float) {}
void CToonShade3D::RemoveGallery(void) {}
void CToonShade3D::ResetTuning(void) {}
bool CToonShade3D::HasGallery(void) { return false; }
int32 CToonShade3D::GetObjectCount(void) { return 0; }
int32 CToonShade3D::GetDrawCalls(void) { return 0; }

#endif
