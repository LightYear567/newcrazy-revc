// Whole-map night light layer. See MapLights3D.h.
//
// The light data comes from the map itself: IDE files carry 2dfx light effects
// per model, and the IPL instance matrix places them in the world. Collecting
// them while CFileLoader creates the entities gives every street lamp, neon
// sign and window light on the map without loading a single extra texture.
//
// Rendering is one instanced additive pass. Per light the CPU only does a
// distance test, a frustum test and a 32-byte write, so the cost stays flat
// even when the camera at 1000 m sees the entire city.

#if defined(_WIN32) && defined(RW_D3D9)
#include <windows.h>
#include <d3d9.h>
#endif

#include "common.h"

#include "MapLights3D.h"
#include "main.h"
#include "General.h"
#include "Camera.h"
#include "Clock.h"
#include "Timer.h"
#include "Game.h"
#include "CutsceneMgr.h"
#include "Replay.h"
#include "Timecycle.h"
#include "ModelInfo.h"
#include "ModelIndices.h"
#include "2dEffect.h"
#include "RwHelper.h"
#include "WaterLevel.h"
#include "Zones.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <ctype.h>

#ifdef RW_D3D9

using rw::d3d::d3ddevice;

#define MAPLIGHTS_MAX			16384
#define MAPLIGHTS_MAX_INST		2048
#define MAPLIGHTS_INST_STRIDE	32		// center+size (16) + colour (4) + attenuation (4) + pad (8)
#define MAPLIGHTS_LOG_MS		5000

struct SMapLight
{
	float x, y, z;
	uint8 red, green, blue, alpha;
	uint8 lightType;
	uint8 size;		// quantized 2dfx size, 0..255
	uint8 isLamp;	// lamp post/traffic light: drawn brighter than signs
	uint8 style;
	uint8 fault;	// 0 stable, 1 broken, 2 flickering
	uint8 variation;	// per-lamp brightness/size/colour jitter
	uint8 phase;	// flicker phase
	uint8 fixedZ;	// z already points at the visible globe; skip the bridge lift
	float anchorZ;	// original 2dfx z, used by the corona suppression buckets
};

enum {
	STYLE_GENERIC,
	STYLE_BRIDGE,
	STYLE_EAST_BEACH,
	STYLE_EAST_CITY,
	STYLE_DOWNTOWN,
	STYLE_SLUM,
	STYLE_RICH,
	STYLE_INDUSTRIAL,
	STYLE_COUNT
};

struct SLightStyle
{
	float red, green, blue;	// lamp tint (0..1)
	float tint;		// how strongly the tint replaces the DFF colour
	float brightness;
	float size;		// halo/core size multiplier
	float halo;		// extra wide-glow weight in the pixel shader
	float range;		// view distance multiplier
	float brokenChance;
	float flickerChance;
};

// East island is warm coral/amber, downtown is cool white-blue, slums are a
// dim dirty sodium orange, bridges are the brightest warm amber points on the
// map. The differences are deliberately small per light but read clearly when
// a whole street is visible at once.
static const SLightStyle ms_aStyles[STYLE_COUNT] = {
	/* GENERIC    */ { 1.00f, 0.86f, 0.66f, 0.55f, 1.00f, 1.00f, 1.00f, 1.00f, 0.020f, 0.050f },
	/* BRIDGE     */ { 1.00f, 0.70f, 0.26f, 0.92f, 1.85f, 1.90f, 2.20f, 1.35f, 0.004f, 0.015f },
	/* EAST_BEACH */ { 1.00f, 0.78f, 0.58f, 0.75f, 1.18f, 1.14f, 1.16f, 1.05f, 0.018f, 0.045f },
	/* EAST_CITY  */ { 1.00f, 0.83f, 0.72f, 0.72f, 1.12f, 1.08f, 1.08f, 1.02f, 0.022f, 0.055f },
	/* DOWNTOWN   */ { 0.80f, 0.90f, 1.00f, 0.80f, 1.28f, 1.06f, 1.12f, 1.10f, 0.014f, 0.035f },
	/* SLUM       */ { 1.00f, 0.62f, 0.34f, 0.88f, 0.70f, 0.82f, 0.76f, 0.90f, 0.090f, 0.150f },
	/* RICH       */ { 1.00f, 0.92f, 0.80f, 0.70f, 1.16f, 1.10f, 1.10f, 1.05f, 0.008f, 0.020f },
	/* INDUSTRIAL */ { 0.78f, 0.92f, 0.88f, 0.72f, 0.86f, 0.96f, 0.94f, 1.00f, 0.050f, 0.100f },
};

// Broken and flickering lamps are few, but the engine still registers its own
// steady corona for them. They are kept in a coarse x bucket grid so the corona
// hook stays O(1) while the entity is being processed.
#define FAULT_BUCKETS		64
#define FAULT_BUCKET_SIZE	64.0f
#define FAULT_BUCKET_MIN	-2048.0f

struct SFaultLight
{
	float x, y, z;
};

static SFaultLight ms_aFaults[MAPLIGHTS_MAX];
static int32 ms_aFaultNext[MAPLIGHTS_MAX];
static int32 ms_aFaultHead[FAULT_BUCKETS];
static int32 ms_nFaults;

static SMapLight ms_aLights[MAPLIGHTS_MAX];
static int32 ms_nLights;
static uint8 ms_aInst[MAPLIGHTS_MAX_INST*MAPLIGHTS_INST_STRIDE];

static bool ms_bStylesReady;

static bool ms_bDistrictValid;
static uint32 ms_nDistrictTime;
static CVector ms_vDistrictPos;
static int32 ms_nDistrict;

static int32 ms_nVisible;
static int32 ms_nDrawCalls;
static float ms_fRenderMs;

static bool ms_bReady;
static bool ms_bShadersTried;
static bool ms_bDisabled;
static bool ms_bInitLogged;
static uint32 ms_nNextLog;

static IDirect3DVertexDeclaration9 *ms_pDecl;
static IDirect3DVertexBuffer9 *ms_pQuad;
static IDirect3DIndexBuffer9 *ms_pIndex;
static IDirect3DVertexBuffer9 *ms_pInst;
static void *ms_pVS;
static void *ms_pPS;

static const char MAPLIGHTS_VS[] =
	"float4x4 viewProj : register(c0);\n"
	// c62/c63 are outside every register librw owns (see VSLOC_afterLights).
	"float4 camRight : register(c62);\n"
	"float4 camUp : register(c63);\n"
	"struct VS_in {\n"
	"	float2 Corner : POSITION;\n"
	"	float2 UV : TEXCOORD0;\n"
	"	float4 Center : TEXCOORD1;\n"
	"	float4 Color : TEXCOORD2;\n"
	"	float  Att : TEXCOORD3;\n"
	"	float  Halo : TEXCOORD4;\n"
	"};\n"
	"struct VS_out {\n"
	"	float4 Pos : POSITION;\n"
	"	float2 UV : TEXCOORD0;\n"
	"	float4 Color : TEXCOORD1;\n"
	"	float  Att : TEXCOORD2;\n"
	"	float  Halo : TEXCOORD3;\n"
	"};\n"
	"VS_out main(VS_in i)\n"
	"{\n"
	"	VS_out o;\n"
	"	float3 wp = i.Center.xyz + camRight.xyz*(i.Corner.x*i.Center.w)\n"
	"	          + camUp.xyz*(i.Corner.y*i.Center.w);\n"
	"	o.Pos = mul(viewProj, float4(wp, 1.0));\n"
	"	o.UV = i.UV;\n"
	"	o.Color = i.Color;\n"
	"	o.Att = i.Att;\n"
	"	o.Halo = i.Halo;\n"
	"	return o;\n"
	"}\n";

static const char MAPLIGHTS_PS[] =
	"struct PS_in {\n"
	"	float2 UV : TEXCOORD0;\n"
	"	float4 Color : TEXCOORD1;\n"
	"	float Att : TEXCOORD2;\n"
	"	float Halo : TEXCOORD3;\n"
	"};\n"
	"float4 main(PS_in i) : COLOR\n"
	"{\n"
	"	float2 d = i.UV*2.0 - 1.0;\n"
	"	float r2 = dot(d, d);\n"
	"	if(r2 > 1.0) discard;\n"
	"	float q = 1.0 - r2;\n"
	// Wide halo plus a tight white-blue hot core. The core is what survives at
	// 1000 m; the halo keeps the street warm when the camera is at street level.
	// Halo scales the wide term only, so bridge lamps bloom without turning
	// their core into a bigger white disc.
	"	float halo = q*q*i.Halo;\n"
	"	float core = q*q*q*q*q*q*q*q;\n"
	"	float3 col = i.Color.rgb*(halo*0.45 + core*1.35)\n"
	"	          + float3(1.0, 0.93, 0.80)*core*0.85;\n"
	"	return float4(col*i.Color.a*i.Att, 1.0);\n"
	"}\n";

static void
MapLightsLog(const char *fmt, ...)
{
	FILE *f = fopen("reVC-beach-event.log", "a");
	if(f == nil)
		return;
	fprintf(f, "[maplights] ");
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fprintf(f, "\n");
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
	if(sCompile == nil)
		return nil;

	void *code = nil;
	void *errors = nil;
	if(sCompile(src, strlen(src), "maplights", nil, nil, "main", profile, 0, 0, &code, &errors) < 0 || code == nil){
		if(errors){
			void **vt = *(void***)errors;
			const char *msg = (const char*)((BufFn)vt[3])(errors);
			if(msg != nil && *msg)
				printf("[maplights] %s failed: %s\n", profile, msg);
			((ReleaseFn)vt[2])(errors);
		}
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
InitShaders(void)
{
	if(rw::d3d::d3ddevice == nil)
		return false;
	if(ms_bReady && ms_pVS && ms_pPS && ms_pDecl && ms_pQuad && ms_pIndex && ms_pInst)
		return true;
	ms_bReady = false;

	if(!ms_bShadersTried){
		ms_bShadersTried = true;
		ms_pVS = CompileShader(MAPLIGHTS_VS, "vs_3_0", true);
		ms_pPS = CompileShader(MAPLIGHTS_PS, "ps_3_0", false);
	}
	if(ms_pVS == nil || ms_pPS == nil){
		MapLightsLog("init: shader compile failed vs=%d ps=%d",
			ms_pVS ? 1 : 0, ms_pPS ? 1 : 0);
		return false;
	}

	if(ms_pDecl == nil){
		static const D3DVERTEXELEMENT9 decl[] = {
			{ 0, 0, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
			{ 0, 8, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
			{ 1, 0, D3DDECLTYPE_FLOAT4,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
			{ 1, 16, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 },
			{ 1, 20, D3DDECLTYPE_FLOAT1,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 },
			{ 1, 24, D3DDECLTYPE_FLOAT1,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4 },
			D3DDECL_END()
		};
		if(FAILED(d3ddevice->CreateVertexDeclaration(decl, &ms_pDecl))){
			MapLightsLog("init: vertex declaration rejected");
			return false;
		}
	}

	if(ms_pQuad == nil){
		if(FAILED(d3ddevice->CreateVertexBuffer(4*16, D3DUSAGE_WRITEONLY, 0,
				D3DPOOL_MANAGED, &ms_pQuad, nil)))
			return false;
		void *p = nil;
		if(FAILED(ms_pQuad->Lock(0, 0, &p, 0)))
			return false;
		float *v = (float*)p;
		const float corners[4][4] = {
			{-1.0f,-1.0f, 0.0f, 1.0f},
			{ 1.0f,-1.0f, 1.0f, 1.0f},
			{-1.0f, 1.0f, 0.0f, 0.0f},
			{ 1.0f, 1.0f, 1.0f, 0.0f},
		};
		memcpy(v, corners, sizeof(corners));
		ms_pQuad->Unlock();

		if(FAILED(d3ddevice->CreateIndexBuffer(6*sizeof(uint16), D3DUSAGE_WRITEONLY,
				D3DFMT_INDEX16, D3DPOOL_MANAGED, &ms_pIndex, nil)))
			return false;
		if(FAILED(ms_pIndex->Lock(0, 0, &p, 0)))
			return false;
		uint16 idx[6] = { 0, 1, 2, 2, 1, 3 };
		memcpy(p, idx, sizeof(idx));
		ms_pIndex->Unlock();
	}
	if(ms_pInst == nil){
		if(FAILED(d3ddevice->CreateVertexBuffer(MAPLIGHTS_MAX_INST*MAPLIGHTS_INST_STRIDE,
				D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &ms_pInst, nil)))
			return false;
	}

	ms_bReady = true;
	if(!ms_bInitLogged){
		ms_bInitLogged = true;
		MapLightsLog("init: instanced map lights active (vs_3_0 + ps_3_0)");
	}
	return true;
}

// The instanced pass writes render states straight to the device, which is
// invisible to librw's state cache. Restoring hard-coded "typical" values left
// the device on CULL_CCW while the cache still believed CULLBACK (librw maps
// rwCULLMODECULLBACK to D3DCULL_CW), so every front face was culled until some
// later pass happened to change the mode again. Capture the real device values
// after flushing the cache and put those exact values back.
struct SRawState
{
	DWORD alphaBlend, srcBlend, destBlend, alphaTest;
	DWORD zEnable, zWrite, cull;
	RwBool fog, vertexAlpha;
};

static void
CaptureState(SRawState *s)
{
	// A dirty state list belongs to passes that ran before this one. Flush it
	// now so the snapshot is what the device really has, not what librw owes it.
	rw::d3d::flushCache();

	d3ddevice->GetRenderState(D3DRS_ALPHABLENDENABLE, &s->alphaBlend);
	d3ddevice->GetRenderState(D3DRS_SRCBLEND, &s->srcBlend);
	d3ddevice->GetRenderState(D3DRS_DESTBLEND, &s->destBlend);
	d3ddevice->GetRenderState(D3DRS_ALPHATESTENABLE, &s->alphaTest);
	d3ddevice->GetRenderState(D3DRS_ZENABLE, &s->zEnable);
	d3ddevice->GetRenderState(D3DRS_ZWRITEENABLE, &s->zWrite);
	d3ddevice->GetRenderState(D3DRS_CULLMODE, &s->cull);
	RwRenderStateGet(rwRENDERSTATEFOGENABLE, &s->fog);
	RwRenderStateGet(rwRENDERSTATEVERTEXALPHAENABLE, &s->vertexAlpha);
}

static void
RestoreState(const SRawState *s)
{
	d3ddevice->SetStreamSourceFreq(0, 1);
	d3ddevice->SetStreamSourceFreq(1, 1);
	rw::d3d::setStreamSource(1, nil, 0, 0);
	rw::d3d::setStreamSource(0, nil, 0, 0);
	rw::d3d::setIndices(nil);
	rw::d3d::setVertexDeclaration(nil);
	rw::d3d::setVertexShader(nil);
	rw::d3d::setPixelShader(nil);
	rw::d3d::setTexture(0, nil);

	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, s->alphaBlend);
	d3ddevice->SetRenderState(D3DRS_SRCBLEND, s->srcBlend);
	d3ddevice->SetRenderState(D3DRS_DESTBLEND, s->destBlend);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, s->alphaTest);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, s->zEnable);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, s->zWrite);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, s->cull);

	// Fog and vertex alpha are librw-side flags, so they go back through the
	// cache; the raw states above already match what the cache believes.
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)(uintptr)s->fog);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)(uintptr)s->vertexAlpha);
}

static void
FlushBatch(int32 count)
{
	if(count <= 0)
		return;
	void *dst = nil;
	if(FAILED(ms_pInst->Lock(0, count*MAPLIGHTS_INST_STRIDE, &dst, D3DLOCK_DISCARD))){
		// Device reset invalidated the default-pool buffer. Drop it so
		// InitShaders rebuilds the resource on the next frame.
		ms_pInst->Release();
		ms_pInst = nil;
		ms_bReady = false;
		return;
	}
	memcpy(dst, ms_aInst, size_t(count)*MAPLIGHTS_INST_STRIDE);
	ms_pInst->Unlock();

	d3ddevice->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | count);
	rw::d3d::setStreamSource(1, ms_pInst, 0, MAPLIGHTS_INST_STRIDE);
	d3ddevice->SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1);
	d3ddevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
	ms_nDrawCalls++;
	ms_nVisible += count;
}

static float
NightFactor(void)
{
	float hour = float(CClock::GetHours()) + float(CClock::GetMinutes())/60.0f;
	if(hour >= 20.0f || hour < 5.0f)
		return 1.0f;
	if(hour >= 18.0f)
		return (hour - 18.0f)*0.5f;
	if(hour < 7.0f)
		return 1.0f - (hour - 5.0f)*0.5f;
	return 0.0f;
}

static uint32
HashPosition(float x, float y, float z)
{
	uint32 h = uint32(int32(x*8.0f))*0x9E3779B1u;
	h ^= uint32(int32(y*8.0f))*0x85EBCA77u;
	h ^= uint32(int32(z*8.0f))*0xC2B2AE3Du;
	h ^= h >> 15;
	h *= 0x2545F491u;
	return h ^ (h >> 13);
}

static int32
FaultBucket(float x)
{
	return clamp(int32((x - FAULT_BUCKET_MIN)/FAULT_BUCKET_SIZE), 0, FAULT_BUCKETS-1);
}

static void
AddFault(const SMapLight &l)
{
	if(ms_nFaults >= MAPLIGHTS_MAX)
		return;
	int32 i = ms_nFaults++;
	ms_aFaults[i].x = l.x;
	ms_aFaults[i].y = l.y;
	// Corona suppression must keep matching the engine's own light position at
	// the raw 2dfx anchor, even when the glow was lifted to the visible globe.
	ms_aFaults[i].z = l.anchorZ;
	int32 b = FaultBucket(l.x);
	ms_aFaultNext[i] = ms_aFaultHead[b];
	ms_aFaultHead[b] = i;
}

bool
MapLights3D::SuppressCorona(const CVector &pos)
{
	if(ms_nFaults == 0)
		return false;
	int32 b = FaultBucket(pos.x);
	int32 lo = Max(0, b-1);
	int32 hi = Min(FAULT_BUCKETS-1, b+1);
	for(int32 bb = lo; bb <= hi; bb++){
		for(int32 i = ms_aFaultHead[bb]; i >= 0; i = ms_aFaultNext[i]){
			const SFaultLight &f = ms_aFaults[i];
			if(Abs(f.x - pos.x) < 0.8f &&
			   Abs(f.y - pos.y) < 0.8f &&
			   Abs(f.z - pos.z) < 0.8f)
				return true;
		}
	}
	return false;
}

static bool
NameStarts(const char *name, const char *prefix)
{
	return _strnicmp(name, prefix, strlen(prefix)) == 0;
}

// The zone names come straight from data/info.zon. The east island is warm
// coral, downtown is blue-white, Little Haiti/Havana are dirty sodium orange
// and the docks/airport belt is a cold mercury green.
static int32
DistrictFromZone(const CZone *zone, float x, float y)
{
	if(zone == nil)
		return MAPDISTRICT_URBAN;
	const char *name = zone->name;
	if(NameStarts(name, "ghetto") || NameStarts(name, "gang") ||
	   NameStarts(name, "printwk") || NameStarts(name, "kaufcab") ||
	   NameStarts(name, "constru"))
		return MAPDISTRICT_SLUM;
	if(NameStarts(name, "busines"))
		return MAPDISTRICT_DOWNTOWN;
	if(NameStarts(name, "docks") || NameStarts(name, "airport") ||
	   NameStarts(name, "armybas") || NameStarts(name, "terminl") ||
	   NameStarts(name, "baggag") || NameStarts(name, "boatyrd") ||
	   NameStarts(name, "caryrd") || NameStarts(name, "iccream"))
		return MAPDISTRICT_INDUSTRIAL;
	if(NameStarts(name, "rich") || NameStarts(name, "golf"))
		return MAPDISTRICT_RICH;
	if(NameStarts(name, "beach") || NameStarts(name, "oceand"))
		return MAPDISTRICT_BEACH;
	if(NameStarts(name, "street") || NameStarts(name, "shop") ||
	   NameStarts(name, "club") || NameStarts(name, "tour") ||
	   NameStarts(name, "bikarea") || NameStarts(name, "pornstu")){
		// Mainland streets are Downtown in the north and ghetto elsewhere;
		// the beach island gets warmer as it runs south towards Ocean Beach.
		if(x < 0.0f)
			return y > 780.0f ? MAPDISTRICT_DOWNTOWN : MAPDISTRICT_SLUM;
		return y < -600.0f ? MAPDISTRICT_BEACH : MAPDISTRICT_URBAN;
	}
	return MAPDISTRICT_URBAN;
}

static int32
StyleFromDistrict(int32 district)
{
	switch(district){
	case MAPDISTRICT_BEACH:      return STYLE_EAST_BEACH;
	case MAPDISTRICT_DOWNTOWN:   return STYLE_DOWNTOWN;
	case MAPDISTRICT_SLUM:       return STYLE_SLUM;
	case MAPDISTRICT_RICH:       return STYLE_RICH;
	case MAPDISTRICT_INDUSTRIAL: return STYLE_INDUSTRIAL;
	default:                     return STYLE_EAST_CITY;
	}
}

int32
MapLights3D::GetDistrictAt(const CVector &pos)
{
	uint32 now = CTimer::GetTimeInMilliseconds();
	if(ms_bDistrictValid && now - ms_nDistrictTime < 500 &&
	   Abs(pos.x - ms_vDistrictPos.x) + Abs(pos.y - ms_vDistrictPos.y) < 40.0f)
		return ms_nDistrict;

	CZone *zone = CTheZones::FindInformationZoneForPosition(&pos);
	ms_nDistrict = DistrictFromZone(zone, pos.x, pos.y);
	ms_vDistrictPos = pos;
	ms_nDistrictTime = now;
	ms_bDistrictValid = true;
	return ms_nDistrict;
}

// Classifying the whole map is a one-time cost on the first night frame: the
// water grid only exists after the level has finished loading.
static void
EnsureStyles(void)
{
	if(ms_bStylesReady)
		return;
	ms_bStylesReady = true;

	memset(ms_aFaultHead, 0xFF, sizeof(ms_aFaultHead));
	ms_nFaults = 0;

	int32 counts[STYLE_COUNT];
	int32 nBroken = 0;
	int32 nFlicker = 0;
	memset(counts, 0, sizeof(counts));

	for(int32 i = 0; i < ms_nLights; i++){
		SMapLight &l = ms_aLights[i];
		bool lamp = l.isLamp != 0;
		bool bridge = false;

		// A lamp hanging over the bay above deck height is a bridge lamp.
		if(lamp && l.z > 8.0f){
			float waterZ;
			if(CWaterLevel::GetWaterLevelNoWaves(l.x, l.y, l.z, &waterZ) &&
			   l.z - waterZ > 10.0f)
				bridge = true;
		}

		if(bridge)
			l.style = STYLE_BRIDGE;
		else{
			CZone *zone = CTheZones::FindInformationZoneForPosition(&CVector(l.x, l.y, l.z));
			l.style = zone ? StyleFromDistrict(DistrictFromZone(zone, l.x, l.y)) : STYLE_GENERIC;
		}
		counts[l.style]++;

		uint32 h = HashPosition(l.x, l.y, l.z);
		l.variation = uint8((h >> 8) & 255);
		l.phase = uint8(h & 255);

		l.fault = 0;
		if(lamp){
			const SLightStyle &st = ms_aStyles[l.style];
			uint32 roll = (h >> 16) & 1023;
			float broken = st.brokenChance*1023.0f;
			float flicker = (st.brokenChance + st.flickerChance)*1023.0f;
			if(float(roll) < broken){
				l.fault = 1;
				nBroken++;
			}else if(float(roll) < flicker){
				l.fault = 2;
				nFlicker++;
			}
		}
		if(l.fault)
			AddFault(l);
	}

	MapLightsLog("styles: bridge=%d beach=%d city=%d downtown=%d slum=%d rich=%d industrial=%d generic=%d broken=%d flicker=%d",
		counts[STYLE_BRIDGE], counts[STYLE_EAST_BEACH], counts[STYLE_EAST_CITY],
		counts[STYLE_DOWNTOWN], counts[STYLE_SLUM], counts[STYLE_RICH],
		counts[STYLE_INDUSTRIAL], counts[STYLE_GENERIC], nBroken, nFlicker);
}

void
MapLights3D::Reset(void)
{
	ms_nLights = 0;
	ms_nVisible = 0;
	ms_nDrawCalls = 0;
	ms_nFaults = 0;
	ms_bStylesReady = false;
	ms_bDistrictValid = false;
	memset(ms_aFaultHead, 0xFF, sizeof(ms_aFaultHead));
}

// lamppost2 (IDE id 417) on the long Roosbridge uses a twin-globe head. Its
// DFF carries three 2dfx lights: the two side globes anchored ~5.4 m up and a
// spurious centre one at ~3.9 m. The visible globes sit ~10.32 m above the
// instance origin, so the raw anchors render half-way down the pole. The
// instance at (-294.0, 45.6, 26.677) then lands exactly on world z=37.
#define ROOSBRIDGE_LAMP_MODEL	417
#define ROOSBRIDGE_GLOBE_Z	10.32315f

static bool
IsRoosbridgeLamp(int32 modelId, const RwMatrix &xform)
{
	return int32(modelId) == ROOSBRIDGE_LAMP_MODEL &&
		xform.pos.x > -730.0f && xform.pos.x < -90.0f &&
		xform.pos.y > 10.0f && xform.pos.y < 90.0f &&
		xform.pos.z > 15.0f && xform.pos.z < 30.0f;
}

void
MapLights3D::AddMapObject(int32 modelId, const RwMatrix &xform)
{
	CBaseModelInfo *mi = CModelInfo::GetModelInfo(modelId);
	if(mi == nil)
		return;
	// Sky copies of map objects sit 250-420 m up (the oceandn copy of the
	// airport approach lights is one) and would draw a stray runway in mid-air.
	// No street light is legitimately that high; the stadium interior copies
	// are never drawn either because Render skips interiors.
	if(xform.pos.z > 140.0f)
		return;

	bool roosbridgeLamp = IsRoosbridgeLamp(modelId, xform);
	int32 n = mi->GetNum2dEffects();
	for(int32 i = 0; i < n; i++){
		C2dEffect *fx = mi->Get2dEffect(i);
		if(fx == nil || fx->type != EFFECT_LIGHT)
			continue;
		// Fog-only effects have no visible source, and HIDE_OBJECT entries are
		// meant to toggle the model instead of drawing anything.
		if(fx->light.flags & (LIGHTFLAG_FOG_ALWAYS|LIGHTFLAG_HIDE_OBJECT))
			continue;
		if(fx->light.lightType > LIGHT_BRIDGE_FLASH2)
			continue;
		if(ms_nLights >= MAPLIGHTS_MAX)
			return;
		// The bridge head has two globes; the third effect in the model is a
		// centre point between them and has no visible lamp.
		if(roosbridgeLamp && fabsf(fx->pos.x) < 1.5f)
			continue;

		float px = xform.right.x*fx->pos.x + xform.up.x*fx->pos.y + xform.at.x*fx->pos.z + xform.pos.x;
		float py = xform.right.y*fx->pos.x + xform.up.y*fx->pos.y + xform.at.y*fx->pos.z + xform.pos.y;
		float pz = xform.right.z*fx->pos.x + xform.up.z*fx->pos.y + xform.at.z*fx->pos.z + xform.pos.z;
		float lightZ = pz;
		if(roosbridgeLamp){
			// Side globes keep their DFF x/y but move up to the visible glass.
			lightZ = xform.right.z*fx->pos.x + xform.up.z*fx->pos.y +
				xform.at.z*ROOSBRIDGE_GLOBE_Z + xform.pos.z;
		}

		SMapLight &l = ms_aLights[ms_nLights++];
		l.x = px;
		l.y = py;
		l.z = lightZ;
		l.anchorZ = pz;
		l.fixedZ = roosbridgeLamp ? 1 : 0;
		l.red = fx->col.r;
		l.green = fx->col.g;
		l.blue = fx->col.b;
		l.alpha = fx->col.a ? fx->col.a : 255;
		l.lightType = fx->light.lightType;
		l.size = uint8(clamp(fx->light.size*40.0f, 8.0f, 255.0f));
		l.isLamp = IsLampPost(int16(modelId)) ? 1 : 0;
		l.style = STYLE_GENERIC;
		l.fault = 0;
		l.variation = 128;
		l.phase = 0;
	}
}

void
MapLights3D::Render(void)
{
	CVector pos = TheCamera.GetPosition();
	RenderFrom(pos, TheCamera.GetRight(), TheCamera.GetUp(), TheCamera.GetForward(), pos.z);
}

// Explicit camera view, so the planar reflection can draw the same light
// layer from the mirrored camera. altitude is the real camera's height: the
// mirrored camera sits below the water, and using its z would collapse the
// aerial view distance to the ground value and cull every light.
void
MapLights3D::RenderFrom(const CVector &camPos, const CVector &camRight,
                        const CVector &camUp, const CVector &camFwd, float altitude)
{
	ms_fRenderMs = 0.0f;
	ms_nVisible = 0;
	ms_nDrawCalls = 0;

	if(ms_nLights == 0)
		return;

	static bool checked;
	if(!checked){
		checked = true;
		const char *cl = GetCommandLineA();
		if(cl && strstr(cl, "-nomaplights")){
			ms_bDisabled = true;
			MapLightsLog("disabled by -nomaplights");
		}
	}
	if(ms_bDisabled)
		return;

	if(CGame::IsInInterior() || CCutsceneMgr::IsRunning() || CReplay::IsPlayingBack())
		return;
	if(Scene.camera == nil)
		return;

	float night = NightFactor();
	if(night < 0.02f)
		return;
	if(!InitShaders())
		return;
	EnsureStyles();

	uint32 start = CTimer::GetCurrentTimeInCycles();

	// At altitude the fog plane would otherwise hide the far end of the map.
	// The same air factor as Traffic3D keeps both layers consistent.
	float air = clamp((altitude - 120.0f)/600.0f, 0.0f, 1.0f);
	float maxDist = 900.0f + 2300.0f*air;

	float fogPlane = Scene.camera->fogPlane;
	float farPlane = Scene.camera->farPlane;
	float fogSpan = Max(1.0f, farPlane - fogPlane);
	float fogAtt = 0.55f - 0.33f*air;

	RwV2d vw = *RwCameraGetViewWindow(Scene.camera);
	float tanX = (vw.x > 0.01f ? vw.x : 1.0f)*1.25f;
	float tanY = (vw.y > 0.01f ? vw.y : 0.75f)*1.25f;

	uint32 now = CTimer::GetTimeInMilliseconds();
	float flickPhase = float(now & 1023)*0.02f;

	// Instanced additive pass. The quad lives on stream 0, one 32-byte record
	// per light on stream 1. Everything below is explicitly bound: the previous
	// pass (traffic/crowd) leaves its own buffers in the device and drawing with
	// those still bound crashes inside d3d9.
	SRawState saved;
	CaptureState(&saved);
	rw::d3d::uploadMatrices();
	rw::d3d::setVertexShader(ms_pVS);
	rw::d3d::setPixelShader(ms_pPS);
	rw::d3d::setVertexDeclaration(ms_pDecl);
	rw::d3d::setStreamSource(0, ms_pQuad, 0, 16);
	rw::d3d::setIndices(ms_pIndex);
	rw::d3d::setTexture(0, nil);

	float camRight4[4] = { camRight.x, camRight.y, camRight.z, 0.0f };
	float camUp4[4] = { camUp.x, camUp.y, camUp.z, 0.0f };
	d3ddevice->SetVertexShaderConstantF(62, camRight4, 1);
	d3ddevice->SetVertexShaderConstantF(63, camUp4, 1);

	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
	d3ddevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);

	int32 n = 0;
	for(int32 i = 0; i < ms_nLights; i++){
		const SMapLight &l = ms_aLights[i];

		// LIGHT_ON is used by signs that stay on in daylight, everything else
		// is a night light. The whole layer is skipped in daytime anyway, so
		// the only per-light test is the type that must stay dark at night.
		if(l.lightType == LIGHT_SPECIAL)
			continue;

		const SLightStyle &st = ms_aStyles[l.style];
		bool lamp = l.isLamp != 0;
		float maxD = maxDist*(lamp ? st.range : 1.0f);

		// Bridge 2dfx anchors sit ~1 m below the visible lamp head, so the far
		// point lands under the model. Lift it only at draw time: the stored
		// position still drives corona suppression and the fault buckets.
		// Roosbridge globes already carry their final world z.
		float lightZ = l.z + (l.style == STYLE_BRIDGE && !l.fixedZ ? 1.0f : 0.0f);

		float dx = l.x - camPos.x;
		float dy = l.y - camPos.y;
		float dz = lightZ - camPos.z;
		float d2 = dx*dx + dy*dy + dz*dz;
		if(d2 > maxD*maxD)
			continue;

		float z = dx*camFwd.x + dy*camFwd.y + dz*camFwd.z;
		if(z < 1.0f)
			continue;
		float x = dx*camRight.x + dy*camRight.y + dz*camRight.z;
		if(Abs(x) > z*tanX)
			continue;
		float y = dx*camUp.x + dy*camUp.y + dz*camUp.z;
		if(Abs(y) > z*tanY)
			continue;

		float dist = Sqrt(d2);
		// Stay out of the way of the engine's textured coronas up close, but
		// fill the gap where their short drawDist has already culled them.
		float nearFade = air > 0.4f ? 1.0f : clamp((dist - 45.0f)/95.0f, 0.0f, 1.0f);
		if(nearFade <= 0.01f)
			continue;

		float fogF = clamp((dist - fogPlane)/fogSpan, 0.0f, 1.0f);
		float att = (1.0f - fogF*fogAtt)*nearFade;

		// The 1.3 keeps urban lamps at the brightness the layer had before
		// styles existed; slums sit at ~0.9 and bridges at 2.4.
		float var = 0.90f + float(l.variation)*(0.20f/255.0f);
		float a = (l.alpha/255.0f)*night*nearFade*var*(lamp ? st.brightness*1.3f : 1.0f);
		if(l.lightType == LIGHT_FLICKER || l.lightType == LIGHT_RANDOM_FLICKER){
			uint32 h = uint32(Abs(l.x)*13.1f) ^ uint32(Abs(l.y)*7.7f) ^ uint32(Abs(l.z)*3.3f);
			float ph = flickPhase + float(h & 255)*0.0245f;
			a *= 0.55f + 0.45f*(0.5f + 0.5f*Sin(ph));
		}
		if(l.fault){
			float t = float(now)*0.001f + float(l.phase)*0.37f;
			if(l.fault == 1){
				// Dead bulb: dark, with a rare dying sputter.
				a *= Sin(t*1.7f + Sin(t*0.37f)*2.0f) > 0.972f ? 0.45f : 0.0f;
			}else{
				// Loose contact: irregular drop-outs, never a steady strobe.
				float noise = Sin(t*11.0f) + Sin(t*26.0f + 1.7f);
				a *= (noise > -0.15f ? 1.0f : 0.06f)*
				     (0.55f + 0.45f*Sin(t*2.3f + float(l.phase)*0.02f));
			}
		}
		if(a <= 0.01f)
			continue;

		// Constant angular size: a lamp keeps roughly the same pixel footprint
		// from 45 m to 3000 m, so the city stays readable from 1000 m up.
		float sizeScale = 0.55f + float(l.size)*(2.2f/255.0f);
		float sizeMul = lamp ? st.size : 1.0f;
		float size = Max(0.55f*sizeScale*sizeMul, dist*0.0042f*sizeMul);
		if(size > 16.0f)
			size = 16.0f;

		// Only lamp posts get the district tint; neon signs keep their colour.
		float cr = float(l.red);
		float cg = float(l.green);
		float cb = float(l.blue);
		if(lamp){
			cr += (st.red*255.0f - cr)*st.tint;
			cg += (st.green*255.0f - cg)*st.tint;
			cb += (st.blue*255.0f - cb)*st.tint;
		}

		float *v = (float*)(ms_aInst + n*MAPLIGHTS_INST_STRIDE);
		v[0] = l.x; v[1] = l.y; v[2] = lightZ; v[3] = size;
		uint32 col = D3DCOLOR_ARGB(uint8(clamp(a, 0.0f, 1.0f)*255.0f),
			uint8(clamp(cr, 0.0f, 255.0f)),
			uint8(clamp(cg, 0.0f, 255.0f)),
			uint8(clamp(cb, 0.0f, 255.0f)));
		*(uint32*)(ms_aInst + n*MAPLIGHTS_INST_STRIDE + 16) = col;
		*(float*)(ms_aInst + n*MAPLIGHTS_INST_STRIDE + 20) = att;
		*(float*)(ms_aInst + n*MAPLIGHTS_INST_STRIDE + 24) = lamp ? st.halo : 1.0f;
		*(float*)(ms_aInst + n*MAPLIGHTS_INST_STRIDE + 28) = 0.0f;
		n++;

		if(n == MAPLIGHTS_MAX_INST){
			FlushBatch(n);
			n = 0;
			if(!ms_bReady)
				break;
		}
	}
	if(n > 0 && ms_bReady)
		FlushBatch(n);

	ms_fRenderMs = float(CTimer::GetCurrentTimeInCycles() - start) /
		float(Max(1u, CTimer::GetCyclesPerMillisecond()));

	if(now >= ms_nNextLog){
		ms_nNextLog = now + MAPLIGHTS_LOG_MS;
		MapLightsLog("t=%02d:%02d night=%.2f alt=%.0f total=%d visible=%d draws=%d rdr=%.2fms",
			CClock::GetHours(), CClock::GetMinutes(), night,
			altitude, ms_nLights, ms_nVisible, ms_nDrawCalls, ms_fRenderMs);
	}

	RestoreState(&saved);
}

void
MapLights3D::Shutdown(void)
{
	if(ms_pDecl){ ms_pDecl->Release(); ms_pDecl = nil; }
	if(ms_pQuad){ ms_pQuad->Release(); ms_pQuad = nil; }
	if(ms_pIndex){ ms_pIndex->Release(); ms_pIndex = nil; }
	if(ms_pInst){ ms_pInst->Release(); ms_pInst = nil; }
	ms_bReady = false;
}

int32 MapLights3D::GetTotalLights(void) { return ms_nLights; }
int32 MapLights3D::GetVisibleLights(void) { return ms_nVisible; }
int32 MapLights3D::GetDrawCalls(void) { return ms_nDrawCalls; }

#else // RW_D3D9

void MapLights3D::Reset(void) {}
void MapLights3D::AddMapObject(int32, const RwMatrix &) {}
void MapLights3D::Render(void) {}
void MapLights3D::Shutdown(void) {}
int32 MapLights3D::GetTotalLights(void) { return 0; }
int32 MapLights3D::GetVisibleLights(void) { return 0; }
int32 MapLights3D::GetDrawCalls(void) { return 0; }

#endif
