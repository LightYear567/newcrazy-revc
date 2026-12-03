// Custom water surface shading. CWaterLevel keeps deciding which sectors are
// visible and how they are blended; this module takes over the draw of those
// surface batches so the same geometry can get procedural ripples, a Fresnel
// reflection of the current frame and a sun/moon specular highlight.
//
// The reflection is a real planar reflection: the sky and the static world are
// rendered once more from a camera mirrored about the water plane, and the
// water samples that image. Every water pixel lies on the mirror plane, so it
// projects to the same screen position in both cameras; the sampler therefore
// needs nothing but the pixel's own screen UV. Unlike screen-space reflection
// this is not bounded by the main camera's frustum, so buildings that were
// culled for the real view still land in the reflection.

#if defined(_WIN32) && defined(RW_D3D9)
#include <windows.h>
#include <d3d9.h>
#endif

#include "common.h"

#include "Water3D.h"
#include "WaterLevel.h"
#include "Clouds3D.h"
#include "Renderer.h"
#include "Camera.h"
#include "Clock.h"
#include "Game.h"
#include "Timecycle.h"
#include "Timer.h"
#include "Weather.h"
#include "Lights.h"
#include "MapLights3D.h"
#include "main.h"
#include "crossplatform.h"
#include "RwHelper.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#ifdef RW_D3D9

using rw::d3d::d3ddevice;

#ifndef D3DFMT_INTZ
#define D3DFMT_INTZ ((D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'))
#endif

#define WATER3D_MAX_FLAT_VERTS	4356
#define WATER3D_MAX_FLAT_INDICES	32768
#define WATER3D_WAVY_VERTS	(17*17)
#define WATER3D_WAVY_INDICES	(512*3)
#define WATER3D_VERT_STRIDE	40

struct SWaterVertex
{
	float x, y, z;
	float nx, ny, nz;
	uint32 color;
	float u, v;
	// 1 for the near-field sector grid (vertex-shader swell), 0 for flat tiles
	float waveAmp;
};

static bool ms_bReady;
static bool ms_bFailed;
static bool ms_bDisabled;
static bool ms_bCheckedCommandLine;

static void *ms_pVS;
static void *ms_pPS;
static IDirect3DVertexDeclaration9 *ms_pDecl;
static IDirect3DVertexBuffer9 *ms_pFlatVB;
static IDirect3DIndexBuffer9 *ms_pFlatIB;
static IDirect3DVertexBuffer9 *ms_pWavyVB;
static IDirect3DIndexBuffer9 *ms_pWavyIB;
// Centre of the near-field geometric-wave band (square, 112 m half size) and
// the per-frame water colour written into the shared sector grid.
static float ms_wavyCenterX;
static float ms_wavyCenterY;
static uint32 ms_gridColor;
// Vertex-shader swell amplitude scale; REVC_WATER_WAVE_H overrides it.
static float ms_waveHeightScale = 0.62f;
// Broken-facet reflection strength; REVC_WATER_FACET overrides it (0 = mirror).
static float ms_facetScale = 1.0f;

// Planar reflection. The water is a horizontal mirror, so the world is
// rendered a second time from the camera reflected about the water plane.
// Unlike screen-space reflection this is not bounded by the main frame:
// buildings above the window, or outside it, still land in the reflection
// texture because they are submitted by the world renderer itself.
static rw::Camera *ms_pReflCam;
static IDirect3DTexture9 *ms_pReflColorTex;
static IDirect3DTexture9 *ms_pReflDepthTex;
static IDirect3DSurface9 *ms_pReflDepthSurf;
static IDirect3DSurface9 *ms_pReflOrigDepth;
static int ms_reflCamW;
static int ms_reflCamH;
static bool ms_bPlanarActive;

// Full-screen sky gradient for the mirror pass. The reflected sky is drawn
// into the reflection texture, so the water shader only ever samples one
// texture and never needs a depth comparison or a second sampling path.
static void *ms_pSkyVS;
static void *ms_pSkyPS;
static IDirect3DVertexDeclaration9 *ms_pSkyDecl;
static IDirect3DVertexBuffer9 *ms_pSkyVB;

// Cost of the mirror pass, logged next to the draw counts the water log
// already prints. RenderPlanarReflection is the only extra CPU work the
// planar reflection adds per frame.
static double ms_reflPassMs;
static double ms_reflPassMsMax;
static int32 ms_reflEntities;
static int32 ms_reflLights;

// Depth/scene capture for the UE-style water shading: the game's depth buffer
// is copied into a sampleable texture so the surface shader can measure the
// water column, refract the scene and put foam on the shoreline.
static IDirect3DTexture9 *ms_pDepthTex;
static IDirect3DSurface9 *ms_pDepthSurf;
static int ms_depthW;
static int ms_depthH;
static int ms_depthFmt;
static bool ms_bDepthReady;
static bool ms_bDepthChecked;
static bool ms_bDepthDisabled;
static bool ms_bDepthDebug;
static int ms_nDepthDebugMode;
static bool ms_bNoRefl;
static float ms_waterLevel;
// Prevailing onshore wind at Vice Beach: from the open sea (east/southeast)
// toward the island (west/northwest). The engine only exposes wind strength,
// so the direction is a design constant; REVC_WATER_WIND_DIR overrides it.
static float ms_windDir[2] = { -0.94f, 0.34f };
static void *ms_pOrigDepth;
static uint32 ms_nDepthFailLog;
static IDirect3DTexture9 *ms_pSceneTex;
static int ms_sceneW;
static int ms_sceneH;
static int ms_sceneFmt;
static bool ms_bSceneCaptured;
static uint32 ms_nSceneFrame;
static float ms_invViewProj[16];
static bool ms_bInvChecked;
static bool ms_bInvValid;

static uint32 ms_nFrame;
static float ms_camPos[3];
static float ms_time;
static bool ms_bUnderwater;
static float ms_sunDir[3];
static float ms_sunColor[3];
static float ms_specPower;
static float ms_wind;
static float ms_fogColor[3];
static float ms_fogData[4];
static float ms_skyColor[3];
static float ms_skyTop[3];
static float ms_skyBottom[3];
static float ms_dayFactor;

static int ms_nDrawCalls;
static uint32 ms_nNextLog;

static void UpdateConstants(void);
static void DrawPlanarSky(void);

static void
Water3DLog(const char *fmt, ...)
{
	FILE *f = fopen("reVC-water3d.log", "a");
	if(f == nil)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fputc('\n', f);
	fclose(f);
}

static double
NowSeconds(void)
{
	LARGE_INTEGER freq, count;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&count);
	return double(count.QuadPart)/double(freq.QuadPart);
}

static void *
CompileShader(const char *src, const char *profile, bool vertex)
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
	if(sCompile == nil)
		return nil;

	void *code = nil;
	void *errors = nil;
	// The loading screen compiles this shader once. A growing PS (extra
	// branches, extra samplers) shows up here first, so every compile is timed
	// and logged; anything above ~5 s makes the game look hung on load.
	double t0 = NowSeconds();
	long hr = sCompile(src, strlen(src), "water3d", nil, nil, "main", profile, 0, 0, &code, &errors);
	double dt = NowSeconds() - t0;
	if(hr < 0 || code == nil){
		Water3DLog("shader %s failed (%.2fs)", profile, dt);
		if(errors){
			void **vt = *(void***)errors;
			const char *msg = (const char*)((BufFn)vt[3])(errors);
			if(msg != nil && *msg)
				Water3DLog("shader %s failed: %s", profile, msg);
			((ReleaseFn)vt[2])(errors);
		}
		return nil;
	}
	void **vt = *(void***)code;
	void *bytes = ((BufFn)vt[3])(code);
	void *shader = vertex ? rw::d3d::createVertexShader(bytes)
	                      : rw::d3d::createPixelShader(bytes);
	((ReleaseFn)vt[2])(code);
	Water3DLog("shader %s compiled in %.2fs (%u bytes)", profile, dt, (unsigned)strlen(src));
	return shader;
}

// General 4x4 inverse for the combined view*proj. librw's Matrix::invert only
// handles affine matrices and silently drops the perspective row.
static bool
Invert4x4(float *out, const float *m)
{
	float inv[16];
	inv[0]  =  m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
	inv[4]  = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
	inv[8]  =  m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
	inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
	inv[1]  = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
	inv[5]  =  m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
	inv[9]  = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
	inv[13] =  m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
	inv[2]  =  m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
	inv[6]  = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
	inv[10] =  m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
	inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
	inv[3]  = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
	inv[7]  =  m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
	inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
	inv[15] =  m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];

	float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
	if(fabsf(det) < 1e-12f)
		return false;
	float d = 1.0f/det;
	for(int i = 0; i < 16; i++)
		out[i] = inv[i]*d;
	return true;
}

// The shader multiplies row-vector style: clip[i] = dot(M_row_i, v). This
// mirrors that convention so a layout mistake is caught in the log instead of
// showing up as garbage refraction.
static float
InverseError(const float *m, const float *inv)
{
	float err = 0.0f;
	for(int r = 0; r < 4; r++){
		for(int c = 0; c < 4; c++){
			float v = 0.0f;
			for(int k = 0; k < 4; k++)
				v += m[r*4+k]*inv[k*4+c];
			float want = r == c ? 1.0f : 0.0f;
			float e = fabsf(v - want);
			if(e > err)
				err = e;
		}
	}
	return err;
}


// Vertex shader: world position + sector offset, fog, and the screen position
// used to sample the planar reflection (a water point lies on the mirror
// plane, so its screen position is the same in the real and mirrored camera).
static const char WATER3D_VS[] =
	"float4x4 viewProj : register(c0);\n"
	"float4 worldOffset : register(c60);\n"
	"float4 fogData : register(c61);\n"
	"float4 camWorld : register(c62);\n"
	"float4 waveAnim : register(c63);\n"
	"struct VS_in {\n"
	"	float3 Pos : POSITION;\n"
	"	float3 Nrm : NORMAL;\n"
	"	float4 Col : COLOR0;\n"
	"	float2 UV  : TEXCOORD0;\n"
	"	float  WaveAmp : TEXCOORD1;\n"
	"};\n"
	"struct VS_out {\n"
	"	float4 Pos : POSITION;\n"
	"	float3 Nrm : TEXCOORD0;\n"
	"	float2 UV  : TEXCOORD1;\n"
	"	float4 Col : TEXCOORD2;\n"
	"	float3 World : TEXCOORD3;\n"
	"	float  Fog : TEXCOORD4;\n"
	"	float4 Screen : TEXCOORD6;\n"
	"};\n"
	"float hash21(float2 p)\n"
	"{\n"
	"	p = frac(p*float2(123.34, 456.21));\n"
	"	p += dot(p, p + 45.32);\n"
	"	return frac(p.x*p.y);\n"
	"}\n"
	"float valueNoise(float2 p)\n"
	"{\n"
	"	float2 i = floor(p);\n"
	"	float2 f = frac(p);\n"
	"	f = f*f*(3.0 - 2.0*f);\n"
	"	float a = hash21(i);\n"
	"	float b = hash21(i + float2(1.0, 0.0));\n"
	"	float c = hash21(i + float2(0.0, 1.0));\n"
	"	float d = hash21(i + float2(1.0, 1.0));\n"
	"	return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);\n"
	"}\n"
	"VS_out main(VS_in i)\n"
	"{\n"
	"	VS_out o;\n"
	"	float3 wp = i.Pos + worldOffset.xyz;\n"
	"	if(i.WaveAmp > 0.0){\n"
	"		float2 p = wp.xy;\n"
	"		float t = waveAnim.x;\n"
	"		float wind = waveAnim.y;\n"
	"		float2 wdir = normalize(waveAnim.zw);\n"
	"		float2 d1 = normalize(lerp(float2( 0.906, 0.423), wdir, 0.35));\n"
	"		float2 d2 = normalize(lerp(float2(-0.978, 0.208), wdir, 0.25));\n"
	"		float2 d3 = normalize(lerp(float2( 0.669, 0.743), wdir, 0.15));\n"
	"		float waveSpeed = 0.55 + 0.90*wind;\n"
	"		float jitter = (valueNoise(p*0.006 + float2(t*0.021, -t*0.0147)) - 0.5)*4.0;\n"
	"		float2 d4 = normalize(lerp(float2(-0.315, 0.949), wdir, 0.10));\n"
	// Phase speeds follow deep-water dispersion (c ~= 1.25*sqrt(wavelength)):
	// 66 m swell travels at ~9 m/s, the 22 m train at ~5 m/s. The previous
	// 2-3 m/s read as a static plane with a scrolling pattern.
	"		float h1 = sin(0.095*(dot(p, d1) + 8.6*t*waveSpeed) + jitter);\n"
	"		float h2 = sin(0.155*(dot(p, d2) + 6.4*t*waveSpeed) + jitter*1.4);\n"
	"		float h3 = sin(0.280*(dot(p, d3) + 4.4*t*waveSpeed) + jitter*0.7);\n"
	"		float h4 = sin(0.520*(dot(p, d4) + 3.1*t*waveSpeed) + jitter*1.1);\n"
	"		float height = h1*0.46 + h2*0.28 + h3*0.16 + h4*0.10;\n"
	"		float fade = 1.0 - smoothstep(64.0, 88.0,\n"
	"			max(abs(wp.x - camWorld.x), abs(wp.y - camWorld.y)));\n"
	"		wp.z += height*fade*worldOffset.w*i.WaveAmp;\n"
	"	}\n"
	"	float4 cp = mul(viewProj, float4(wp, 1.0));\n"
	"	o.Pos = cp;\n"
	"	o.Screen = cp;\n"
	"	o.Nrm = i.Nrm;\n"
	"	o.UV = i.UV;\n"
	"	o.Col = i.Col;\n"
	"	o.World = wp;\n"
	"	o.Fog = clamp((cp.w - fogData.y)*fogData.z, 0.0, 1.0);\n"
	"	return o;\n"
	"}\n"
;

// Full-screen sky for the mirror camera. The four vertices carry the world
// ray through each screen corner at the far plane; interpolating them across
// the quad is exact, so the pixel shader gets the same ray the mirrored camera
// would trace and rebuilds the timecycle sky gradient without a texture.
static const char WATER3D_SKY_VS[] =
	"struct VS_in {\n"
	"	float4 Pos : POSITION;\n"
	"	float3 Ray : TEXCOORD0;\n"
	"};\n"
	"struct VS_out {\n"
	"	float4 Pos : POSITION;\n"
	"	float3 Ray : TEXCOORD0;\n"
	"};\n"
	"VS_out main(VS_in i)\n"
	"{\n"
	"	VS_out o;\n"
	"	o.Pos = i.Pos;\n"
	"	o.Ray = i.Ray;\n"
	"	return o;\n"
	"}\n";

static const char WATER3D_SKY_PS[] =
	"float4 skyTop : register(c0);\n"
	"float4 skyBottom : register(c1);\n"
	"struct PS_in {\n"
	"	float3 Ray : TEXCOORD0;\n"
	"};\n"
	"float4 main(PS_in i) : COLOR\n"
	"{\n"
	"	float3 r = normalize(i.Ray);\n"
	"	float up = saturate(r.z);\n"
	"	return float4(lerp(skyBottom.rgb, skyTop.rgb, pow(up, 0.55)), 1.0);\n"
	"}\n";

// Pixel shader. No textures except the reflection: the wave normal is a sum
// of six travelling sine trains, so there is no tiling pattern at all, and
// the reflection is looked up through animated facet cells that break a
// distant skyline into moving shards (diffuse rough-water reflection) without
// adding a single triangle. The body/scatter colours are sampled from real
// beach references (turquoise at noon, nearly black at night). Far water is
// split into wind patches that are half mirror and half matte, reshuffled
// every minute.
static const char WATER3D_PS[] =
	"struct PS_in {\n"
	"	float3 Nrm : TEXCOORD0;\n"
	"	float2 UV  : TEXCOORD1;\n"
	"	float4 Col : TEXCOORD2;\n"
	"	float3 World : TEXCOORD3;\n"
	"	float  Fog : TEXCOORD4;\n"
	"	float4 Screen : TEXCOORD6;\n"
	"};\n"
	"sampler2D reflTex : register(s0);\n"
	"sampler2D sceneDepth : register(s1);\n"
	"sampler2D sceneColor : register(s2);\n"
	"float4 camPosTime : register(c30);\n"
	"float4 sunDirWind : register(c31);\n"
	"float4 sunColorSpec : register(c32);\n"
	"float4 reflParams : register(c33);\n"
	"float4 fogColor : register(c34);\n"
	"float4 waterParams : register(c35);\n"
	"float4 skyColor : register(c36);\n"
	"float4 waterDay : register(c37);\n"
	"float4 depthParams : register(c38);\n"
	"float4 waterLevel : register(c39);\n"
	"float4 rainParams : register(c40);\n"
	"float4x4 invViewProj : register(c44);\n"
	"float4 screenTexel : register(c48);\n"
	"float4 windParams : register(c49);\n"
	// Smooth value noise for the wind patches. The old version used a hard
	// step() on a 64 m grid, which made every cell a different shade at range.
	"float hash21(float2 p)\n"
	"{\n"
	"	p = frac(p*float2(123.34, 456.21));\n"
	"	p += dot(p, p + 45.32);\n"
	"	return frac(p.x*p.y);\n"
	"}\n"
	"float valueNoise(float2 p)\n"
	"{\n"
	"	float2 i = floor(p);\n"
	"	float2 f = frac(p);\n"
	"	f = f*f*(3.0 - 2.0*f);\n"
	"	float a = hash21(i);\n"
	"	float b = hash21(i + float2(1.0, 0.0));\n"
	"	float c = hash21(i + float2(0.0, 1.0));\n"
	"	float d = hash21(i + float2(1.0, 1.0));\n"
	"	return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);\n"
	"}\n"
	"float windPatches(float2 p, float2 wdir, float wind, float exposure, float t)\n"
	"{\n"
	"	float2 wperp = float2(-wdir.y, wdir.x);\n"
	"	float2 q = float2(dot(p, wdir), dot(p, wperp));\n"
	"	float windEff = wind*(0.55 + 0.45*exposure);\n"
	// One large, wind-elongated ellipse per cell. The ellipses are long enough
	// to merge with their along-wind neighbours into irregular connected
	// patches. The strong smooth domain warp below twists and stretches the
	// boundaries; its gradient stays below 1, so the field is not folded and
	// can never grow holes or detached slivers.
	"	float cellAlong = lerp(1700.0, 2100.0, windEff);\n"
	"	float cellAcross = lerp(1100.0, 900.0, windEff);\n"
	"	float rAlong = cellAlong*lerp(0.40, 0.46, windEff);\n"
	"	float rAcross = cellAcross*lerp(0.27, 0.32, windEff);\n"
	"	float2 cellSize = float2(cellAlong, cellAcross);\n"
	"	float2 wp = q*0.00067 + float2(t*0.0011, -t*0.0008) + 11.3;\n"
	"	float2 wp2 = q*0.00167 + float2(-t*0.0015, t*0.0011) + 27.1;\n"
	"	float2 warp = (float2(valueNoise(wp), valueNoise(wp + 17.3)) - 0.5)*480.0\n"
	"	            + (float2(valueNoise(wp2), valueNoise(wp2 + 29.7)) - 0.5)*90.0;\n"
	"	float2 qw = q + warp;\n"
	"	float2 g = qw/cellSize;\n"
	"	float2 base = floor(g);\n"
	"	float best = 1e6;\n"
	"	for(int j = -1; j <= 1; j++){\n"
	"		for(int i = -1; i <= 1; i++){\n"
	"			float2 c = base + float2(i, j);\n"
	"			float jx = hash21(c + 1.3);\n"
	"			float jy = hash21(c + 7.7);\n"
	"			float2 center = c + 0.5 + (float2(jx, jy) - 0.5)*0.55;\n"
	"			center += float2(sin(t*0.030 + jx*6.283), cos(t*0.025 + jy*6.283))*0.06;\n"
	"			float rs = 0.90 + 0.20*jx + 0.05*sin(t*0.040 + jy*6.283);\n"
	"			float2 dc = (g - center)*cellSize;\n"
	// Random 3rd/5th angular harmonics give each ellipse concave bays and
	// convex lobes. The contour stays star-shaped around the centre (radius
	// always positive), so it cannot self-intersect or create holes.
	"			float2 u = dc*rsqrt(max(dot(dc, dc), 1.0));\n"
	"			float c3 = u.x*(4.0*u.x*u.x - 3.0);\n"
	"			float s3 = u.y*(3.0 - 4.0*u.y*u.y);\n"
	"			float c5 = u.x*(16.0*u.x*u.x*u.x*u.x - 20.0*u.x*u.x + 5.0);\n"
	"			float s5 = u.y*(16.0*u.y*u.y*u.y*u.y - 20.0*u.y*u.y + 5.0);\n"
	"			float h1 = jx*2.0 - 1.0;\n"
	"			float h2 = jy*2.0 - 1.0;\n"
	"			float h3 = frac(jx*7.31 + jy*3.17)*2.0 - 1.0;\n"
	"			float h4 = frac(jx*1.93 + jy*5.41)*2.0 - 1.0;\n"
	"			float lobe = 1.0 + 0.11*(h1*c3 + h2*s3) + 0.06*(h3*c5 + h4*s5);\n"
	"			float2 nd = float2(dc.x/rAlong, dc.y/rAcross)/(rs*max(lobe, 0.55));\n"
	"			best = min(best, length(nd));\n"
	"		}\n"
	"	}\n"
	"	return 1.0 - smoothstep(0.82, 1.05, best);\n"
	"}\n"
	"float2 hash22(float2 p)\n"
	"{\n"
	"	return float2(hash21(p + 1.37), hash21(p + 9.71));\n"
	"}\n"
	// Broken-surface facets. A warped world-space grid assigns one slowly
	// tumbling tilt to every cell; the reflection is sampled through that tilt,
	// so neighbouring cells look at different points of the mirror image and a
	// reflected skyline tears into moving shards. Each distance band uses its
	// own cell size, which keeps a shard 10-30 pixels wide at every range
	// without any extra geometry. The warp keeps the cell borders organic.
	"float2 facetLayer(float2 p, float t, float2 wdir, float cell, float amp, float seed, float drift)\n"
	"{\n"
	"	float2 fp = (p - wdir*drift*t)/cell;\n"
	// Cheap bounded warp (gradient < 1 in cell units, so cells never fold).
	"	float2 warp = float2(sin(fp.y*2.1 + seed + t*0.06),\n"
	"	                     cos(fp.x*1.7 - seed*1.3 + t*0.05))*0.45;\n"
	"	fp += warp;\n"
	"	float2 id = floor(fp);\n"
	"	float2 h = hash22(id + seed*13.7);\n"
	"	float2 tilt = h*2.0 - 1.0;\n"
	"	float ph = h.x*6.2831853 + t*(0.35 + 0.45*h.y);\n"
	"	float cs = cos(ph);\n"
	"	float sn = sin(ph);\n"
	"	return float2(tilt.x*cs - tilt.y*sn, tilt.x*sn + tilt.y*cs)*amp;\n"
	"}\n"
	"float4 main(PS_in i) : COLOR\n"
	"{\n"
	"	float3 camPos = camPosTime.xyz;\n"
	"	float t = camPosTime.w;\n"
	"	float dist = length(camPos - i.World);\n"
	"	float2 p = i.World.xy;\n"
	"	float wind = sunDirWind.w;\n"
	"	float dayF = waterDay.x;\n"
	"	float rain = rainParams.x;\n"
	// Weather.cpp keeps Rain at 0.5-0.75 while raining, so remap it: by 0.35
	// the surface is fully diffuse.
	"	float rainF = smoothstep(0.05, 0.35, rain);\n"
	// Screen-space water depth. The camera z-buffer was replaced by a D24S8
	// texture, so the opaque scene behind each water pixel can be reconstructed
	// and measured; when depth is unavailable every term below is skipped.
	"	float2 screenUV = i.Screen.xy/max(i.Screen.w, 1e-5)*float2(0.5, -0.5) + 0.5;\n"
	"	float depthOn = depthParams.x;\n"
	"	float waterDepth = 1000.0;\n"
	"	if(depthOn > 0.5){\n"
	"		float sd = tex2D(sceneDepth, screenUV).r;\n"
	// The seabed is a coarse mesh; its triangle edges produce one-pixel shallow
	// spikes that read as a fixed wireframe in the absorption. Taking the
	// farthest of five taps follows the surrounding water surface instead.
	"		float2 dpx = screenTexel.xy*1.5;\n"
	"		sd = max(sd, tex2D(sceneDepth, screenUV + float2( dpx.x, 0.0)).r);\n"
	"		sd = max(sd, tex2D(sceneDepth, screenUV + float2(-dpx.x, 0.0)).r);\n"
	"		sd = max(sd, tex2D(sceneDepth, screenUV + float2(0.0,  dpx.y)).r);\n"
	"		sd = max(sd, tex2D(sceneDepth, screenUV + float2(0.0, -dpx.y)).r);\n"
	"		if(sd < 0.99999){\n"
	"			float4 sp = mul(invViewProj, float4(screenUV.x*2.0 - 1.0, -(screenUV.y*2.0 - 1.0), sd, 1.0));\n"
	"			float3 sceneWorld = sp.xyz/max(sp.w, 1e-6);\n"
	"			waterDepth = max(waterLevel.x - sceneWorld.z, 0.0);\n"
	"		}\n"
	"	}\n"
	"	if(depthOn > 1.5){\n"
	"		float4 d4 = tex2D(sceneDepth, screenUV);\n"
	"		float md = depthParams.y;\n"
	"		if(md < 1.5) return float4(d4.rrr, 1.0);\n"
	"		if(md < 2.5) return float4(d4.r, d4.g, d4.b, 1.0);\n"
	"		if(md < 3.5) return float4(tex2D(sceneColor, screenUV).rgb, 1.0);\n"
	"		if(md < 4.5) return float4(d4.g, d4.b, d4.a, 1.0);\n"
	"		if(md < 5.5) return float4(saturate(waterDepth*0.08), saturate(waterDepth*0.02), 0.0, 1.0);\n"
	"		if(md < 6.5) return float4(i.Col.a, i.Col.a, i.Col.a, 1.0);\n"
	"		if(md < 7.5) return float4(i.Col.g, i.Col.g, i.Col.g, 1.0);\n"
	"		if(md < 8.5) return float4(1.0, 0.0, 1.0, 1.0);\n"
	"		if(md < 9.5){\n"
	"			float2 wd = normalize(windParams.xy);\n"
	"			float ex = smoothstep(3.0, 30.0, waterDepth);\n"
	"			float m = windPatches(p, wd, wind, ex, t);\n"
	"			return float4(m, m, m, 1.0);\n"
	"		}\n"
	"		return float4(1.0, 0.0, 1.0, 1.0);\n"
	"	}\n"

	// Sampled from the reference shots: noon turquoise, night almost black.
	"	float3 dayBody = float3(0.055, 0.46, 0.37);\n"
	"	float3 nightBody = float3(0.018, 0.034, 0.046);\n"
	"	float3 bodyTint = lerp(nightBody, dayBody, dayF);\n"
	"	float3 dayScatter = float3(0.30, 0.66, 0.55);\n"
	"	float3 nightScatter = float3(0.022, 0.038, 0.050);\n"
	"	float3 scatterTint = lerp(nightScatter, dayScatter, dayF);\n"

	// Six overlapping wave trains, 3.7-66 m, with deep-water phase speeds
	// (c ~= 1.25*sqrt(wavelength)) so the surface actually travels: the 66 m
	// swell moves at ~9 m/s instead of the old 2-3 m/s crawl. Each train owns a
	// distance band and fades before its crests reach the pixel footprint, so
	// a 66 m sine never turns into parallel Fresnel bands at 2 km and the short
	// trains never alias. Two unrelated noise fields bend the phases, so the
	// trains interfere in irregular cells instead of a repeating texture.
	"	float jitter = (valueNoise(p*0.006 + float2(t*0.021, -t*0.0147)) - 0.5)*4.0;\n"
	"	float jitter2 = (valueNoise(p*0.031 + float2(t*0.13, -t*0.11)) - 0.5)*3.0;\n"
	"	float2 windDirW = normalize(windParams.xy);\n"
	"	float2 dir1 = normalize(lerp(float2( 0.906, 0.423), windDirW, 0.35));\n"
	"	float2 dir2 = normalize(lerp(float2(-0.978, 0.208), windDirW, 0.25));\n"
	"	float2 dir3 = normalize(lerp(float2( 0.669, 0.743), windDirW, 0.15));\n"
	"	float2 dir4 = normalize(lerp(float2(-0.315, 0.949), windDirW, 0.22));\n"
	"	float2 dir5 = normalize(lerp(float2( 0.997,-0.071), windDirW, 0.30));\n"
	"	float2 dir6 = normalize(lerp(float2(-0.620,-0.784), windDirW, 0.18));\n"
	"	float waveSpeed = 0.55 + 0.90*wind;\n"
	"	float w1 = 1.0 - smoothstep( 500.0, 1600.0, dist);\n"
	"	float w2 = 1.0 - smoothstep( 350.0, 1100.0, dist);\n"
	"	float w3 = 1.0 - smoothstep( 220.0,  700.0, dist);\n"
	"	float w4 = 1.0 - smoothstep( 120.0,  380.0, dist);\n"
	"	float w5 = 1.0 - smoothstep(  70.0,  210.0, dist);\n"
	"	float w6 = 1.0 - smoothstep(  40.0,  120.0, dist);\n"
	"	float c1 = cos(0.095*(dot(p, dir1) + 8.6*t*waveSpeed) + jitter);\n"
	"	float c2 = cos(0.155*(dot(p, dir2) + 6.4*t*waveSpeed) + jitter*1.4);\n"
	"	float c3 = cos(0.280*(dot(p, dir3) + 4.4*t*waveSpeed) + jitter*0.7);\n"
	"	float c4 = cos(0.520*(dot(p, dir4) + 3.1*t*waveSpeed) + jitter*1.1 + jitter2*0.6);\n"
	"	float c5 = cos(0.930*(dot(p, dir5) + 2.3*t*waveSpeed) + jitter2);\n"
	"	float c6 = cos(1.680*(dot(p, dir6) + 1.7*t*waveSpeed) + jitter2*1.3);\n"
	"	float2 slope =\n"
	"		  dir1*(c1*0.055*w1)\n"
	"		+ dir2*(c2*0.050*w2)\n"
	"		+ dir3*(c3*0.042*w3)\n"
	"		+ dir4*(c4*0.030*w4)\n"
	"		+ dir5*(c5*0.024*w5)\n"
	"		+ dir6*(c6*0.018*w6);\n"
	"	float crest = c1*0.44 + c2*0.28 + c3*0.16 + c4*0.12;\n"

	// Wind diffuse patches: large ellipses elongated along the wind, one per
	// ~1-2 km cell, with a warped boundary. The shade inside a patch is
	// modulated by slow noise, and the gloss/rough floors are raised so the
	// diffuse areas stay mottled teal instead of turning black.
	"	float2 wdir = normalize(windParams.xy);\n"
	"	float exposure = smoothstep(3.0, 30.0, waterDepth);\n"
	"	float matte = windPatches(p, wdir, wind, exposure, t);\n"
	"	float mottle = valueNoise(p*0.0045 + float2(t*0.0025, -t*0.0018) + 31.7);\n"
	"	float shade = matte*(0.55 + 0.45*mottle);\n"
	"	float mirrorPatch = 1.0 - shade;\n"
	"	float patchW = smoothstep(80.0, 250.0, dist);\n"
	"	float gloss = lerp(1.0, lerp(0.55, 1.0, mirrorPatch), patchW);\n"
	"	float rough = lerp(1.0, lerp(1.30, 0.85, mirrorPatch), patchW);\n"
	"	slope *= waterParams.x*(0.35 + 1.25*wind)*rough;\n"
	// Waves are damped as the water becomes shallow (UE's TargetWaveMaskDepth):
	// the normal and crest fade instead of jittering against the seabed.
	"	if(depthOn > 0.5){\n"
	"		float shoreAtten = 0.20 + 0.80*(1.0 - exp(-waterDepth*0.9));\n"
	"		slope *= shoreAtten;\n"
	"		crest *= shoreAtten;\n"
	"	}\n"
	// Beyond the resolved swell range, replace the periodicity with a smooth
	// ~600 m value-noise gradient: it still tilts the normal enough to break the
	// mirror into soft light/dark areas, but has no crests, so it can never line
	// up into parallel bands no matter how far the surface recedes.
	"	float farW = smoothstep(300.0, 1200.0, dist);\n"
	"	float2 farUV = p*0.0016 + float2(t*0.007, -t*0.00525);\n"
	"	float farN0 = valueNoise(farUV);\n"
	"	float2 farSlope = float2(valueNoise(farUV + float2(0.37, 0.11)) - farN0,\n"
	"	                         valueNoise(farUV + float2(0.11, 0.37)) - farN0);\n"
	"	slope += farSlope*0.09*farW;\n"

	"	float3 N = normalize(float3(slope, 1.0));\n"
	"	float3 V = normalize(camPos - i.World);\n"
	"	float ndv = saturate(dot(N, V));\n"
	// Physical Fresnel leaves only ~2% reflection at a steep view angle, so the
	// city disappears from the water the moment the camera looks down or rises.
	// Games keep the overview reflection visible by raising the base
	// reflectance a few metres above the surface, not just at aircraft height:
	// the canal camera looks down as soon as it climbs, and a 2% base there
	// turned the night surface into a black hole. Beach-level grazing views
	// are unchanged because the Fresnel edge dominates at that angle.
	"	float aboveWater = max(camPos.z - i.World.z, 0.0);\n"
	"	float altRefl = smoothstep(1.0, 6.0, aboveWater);\n"
	"	float fresBase = lerp(0.02, 0.35, altRefl);\n"
	"	float fres = (fresBase + (1.0 - fresBase)*pow(1.0 - ndv, 5.0))*waterParams.w;\n"
	"	fres *= (1.0 - smoothstep(400.0, 4000.0, dist)*0.22)*gloss;\n"
	// Rain is a pure diffuse scatterer: no Fresnel mirror, no skyline, no sun
	// glints. The mirror pass is skipped, and this removes the residual sky
	// ambient mix so the surface reads as wet, matte water.
	"	fres *= 1.0 - rainF;\n"


	"	float3 body = bodyTint*(0.9 + 0.2*i.Col.g)*(0.92 + 0.08*c1*w1);\n"
	// Beer-Lambert water column: the refracted scene fades into the water body
	// with depth, red absorbed fastest, so the shoreline stays clear and the
	// deep sea goes dark turquoise like the UE water material.
	"	if(depthOn > 0.5){\n"
	"		float path = waterDepth/max(abs(V.z), 0.12);\n"
	"		float3 trans = exp(-path*float3(0.30, 0.11, 0.085)*lerp(2.2, 1.0, dayF));\n"
	"		float refrMask = 1.0 - smoothstep(0.6, 6.0, waterDepth);\n"
	"		float2 ruv = saturate(screenUV + N.xy*depthParams.w*refrMask);\n"
	"		float3 refr = tex2D(sceneColor, ruv).rgb;\n"
	"		body = refr*trans + bodyTint*(1.0 - trans);\n"
	"	}\n"
	// Wind-roughened water scatters a little more light: lift the body colour
	// of the diffuse patches so their irregular outline reads without making
	// the sea darker.
	"	body = lerp(body, scatterTint*1.12, matte*patchW*(0.06 + 0.14*mottle));\n"
	// A ~1.5 km value-noise band gives the sea broad, slow colour gradients
	// instead of the small-scale ripple texture.
	"	float broadN = valueNoise(p*0.00065 + float2(t*0.0008, -t*0.0006) + 9.1);\n"
	"	float broadGrad = 0.70 + 0.60*broadN;\n"

	// Broken-surface facets: each cell of a warped grid sees the mirror image
	// through its own slowly tumbling tilt. This is what turns a distant
	// building reflection into moving fragments without a 100M-triangle mesh.
	// The facet offset only feeds the reflection lookup; Fresnel keeps the
	// smooth normal so grazing views do not sparkle.
	"	float roughMask = smoothstep(0.10, 0.80, matte);\n"
	"	float2 facet = float2(0.0, 0.0);\n"
	// Branches keep the ALU cost proportional to what is actually visible: a
	// pixel 3 km out runs the far band only, a dock-side pixel the near one.
	"	if(dist < 110.0)\n"
	"		facet += facetLayer(p, t, wdir,   3.0, 0.010,  3.1, 1.6)*(1.0 - smoothstep(50.0, 110.0, dist));\n"
	"	if(dist > 20.0 && dist < 700.0)\n"
	"		facet += facetLayer(p, t, wdir,  12.0, 0.018,  7.3, 1.9)*smoothstep(20.0, 55.0, dist)*(1.0 - smoothstep(320.0, 700.0, dist));\n"
	"	if(dist > 120.0 && dist < 2600.0)\n"
	"		facet += facetLayer(p, t, wdir,  45.0, 0.050, 11.9, 2.2)*smoothstep(120.0, 380.0, dist)*(1.0 - smoothstep(1400.0, 2600.0, dist));\n"
	"	if(dist > 500.0)\n"
	"		facet += facetLayer(p, t, wdir,  90.0, 0.055, 17.7, 3.0)*smoothstep(500.0, 1800.0, dist);\n"
	"	facet *= (0.60 + 0.40*waterParams.x)*(0.55 + 0.45*roughMask)*(0.70 + 0.30*wind)*windParams.z;\n"

	// Reflection. The mirror pass already drew the sky gradient and the static
	// world from the mirrored camera into reflTex. A water pixel lies on the
	// mirror plane, so its screen position is identical in both cameras and the
	// texture is sampled at this pixel's own screen UV; no reflection matrix,
	// depth test or sky replacement is involved, which keeps the shader on one
	// sampling path. The wave normal and the facet offset distort the lookup,
	// and six taps widen it into the diffuse, broken reflection of rough water.
	"	float3 refl = body;\n"
	"	float3 nightGlow = 0.0;\n"
	"	if(reflParams.y > 0.5){\n"
	"		float2 ruv = screenUV + N.xy*reflParams.z + facet;\n"
	"		float blurR = lerp(0.0012, 0.0125, smoothstep(120.0, 3500.0, dist));\n"
	"		float2 ruvC = clamp(ruv, 0.0, 1.0);\n"
	"		float2 offV = float2(blurR*0.25, blurR);\n"
	"		float2 offI = float2(blurR*0.10, blurR*0.35);\n"
	"		float2 offH = float2(blurR*0.85, blurR*0.20);\n"
	"		float3 reflSample = 0.0;\n"
	"		reflSample += tex2D(reflTex, saturate(ruvC + offV)).rgb*0.16;\n"
	"		reflSample += tex2D(reflTex, saturate(ruvC + offI)).rgb*0.22;\n"
	"		reflSample += tex2D(reflTex, saturate(ruvC - offI)).rgb*0.22;\n"
	"		reflSample += tex2D(reflTex, saturate(ruvC - offV)).rgb*0.16;\n"
	"		reflSample += tex2D(reflTex, saturate(ruvC + offH)).rgb*0.12;\n"
	"		reflSample += tex2D(reflTex, saturate(ruvC - offH)).rgb*0.12;\n"
	"		float nightMix = 1.0 - smoothstep(0.12, 0.55, dayF);\n"
	"		float farSoft = smoothstep(200.0, 2500.0, dist)*nightMix;\n"
	"		reflSample = lerp(reflSample, reflSample*0.60 + bodyTint*0.06, farSoft*0.60);\n"
	"		nightGlow = reflSample*nightMix*(0.28 + 0.22*(1.0 - smoothstep(150.0, 1800.0, dist)));\n"
	"		refl = reflSample;\n"
	"	}\n"
	// Never let a void/black frame turn the far water black; the timecycle sky
	// is the minimum ambient the surface can reflect.
	"	refl = max(refl, skyColor.rgb*0.22);\n"

	"	float3 col = lerp(body, refl, fres);\n"
	"	col *= broadGrad;\n"
	"	col += nightGlow;\n"

	// Whitecaps only within 200 m. A drifting noise gate combined with the
	// broad-wave crest makes short-lived patches that move and disappear; no
	// repeating texture and no white lines further out.
	"	float2 foamUV = p*0.16 + float2(t*0.25, -t*0.18);\n"
	"	float foamA = valueNoise(foamUV + float2(3.7, 9.1));\n"
	"	float foamB = valueNoise(foamUV*2.1 - float2(t*0.39, t*0.29) + float2(11.7, 5.3));\n"
	"	float foamField = foamA*0.62 + foamB*0.38;\n"
	"	float crestMask = smoothstep(0.40, 0.78, crest);\n"
	"	float foamGate = smoothstep(0.54, 0.68, foamField);\n"
	"	float foamDetail = smoothstep(0.32, 0.62, foamB);\n"
	"	float foamMask = crestMask*foamGate*(0.35 + 0.65*foamDetail)*0.55;\n"
	"	foamMask *= 0.40 + 0.60*(1.0 - mirrorPatch);\n"
	"	foamMask *= 1.0 - smoothstep(165.0, 195.0, dist);\n"
	"	foamMask = saturate(foamMask*(0.40 + 1.10*wind));\n"
	"	float3 foamCol = lerp(float3(0.07, 0.11, 0.12), float3(0.86, 0.93, 0.95), dayF);\n"
	"	col = lerp(col, foamCol, foamMask);\n"
	// The modern-water shoreline: a broken foam band where the water column is
	// only a few decimetres deep. It uses the same animated noise as the
	// whitecaps so the line moves instead of being a fixed contour.
	"	if(depthOn > 0.5){\n"
	"		float shoreFoam = 1.0 - smoothstep(0.05, 0.85, waterDepth);\n"
	"		shoreFoam *= smoothstep(0.28, 0.60, foamB);\n"
	"		shoreFoam *= 0.55 + 0.45*(1.0 - mirrorPatch);\n"
	"		shoreFoam *= 1.0 - smoothstep(140.0, 260.0, dist);\n"
	"		col = lerp(col, foamCol, saturate(shoreFoam*0.9));\n"
	"	}\n"

	// Sunny-day glitter on the far sea. The regular highlight lobe is gone.
	// Random micro-facets with a very sharp sun lobe give sparse, twinkling
	// points that follow the sun path without forming stripes.
	"	float3 L = normalize(sunDirWind.xyz);\n"
	"	float3 H = normalize(L + V);\n"
	"	if(dayF > 0.35 && L.z > 0.02 && rainF < 0.01){\n"
	// Cell-based glints: one random point per cell, with a random in-cell offset
	// and its own twinkle phase. Cell size grows with distance so the points
	// stay a couple of pixels wide and do not alias into a static pattern.
	"		float sparkleScale = lerp(0.40, 0.060, saturate((dist - 180.0)/2500.0));\n"
	"		float2 sp = p*sparkleScale;\n"
	"		float2 cell = floor(sp);\n"
	"		float2 jitter = float2(hash21(cell + 3.1), hash21(cell + 8.7)) - 0.5;\n"
	"		float2 f = frac(sp) - 0.5 - jitter*0.90;\n"
	"		float rnd = hash21(cell + 17.3);\n"
	"		float rnd2 = hash21(cell + 29.1);\n"
	"		float rnd3 = hash21(cell + 41.7);\n"
	"		float twinkle = 0.15 + 0.85*pow(0.5 + 0.5*sin(t*5.5 + rnd*6.28318), 4.0);\n"
	"		float dotShape = exp(-dot(f, f)*lerp(5.0, 10.0, rnd2));\n"
	// A slowly drifting patch field breaks the per-cell lattice: the glints
	// come and go in loose groups instead of covering the whole bay evenly.
	"		float glintPatch = valueNoise(p*0.012 + float2(t*0.020, -t*0.015) + 7.3);\n"
	"		float patchGate = smoothstep(0.52, 0.78, glintPatch);\n"
	"		float sparkle = dotShape*twinkle*step(0.935, rnd2)*patchGate*(0.35 + 0.65*rnd3);\n"
	"		float cluster = 0.20 + 0.80*smoothstep(0.35, 0.65, broadN);\n"
	"		float sunPath = 0.35 + 0.65*pow(saturate(dot(N, H)), 8.0);\n"
	"		sparkle *= smoothstep(180.0, 500.0, dist)*(1.0 - smoothstep(4500.0, 7500.0, dist));\n"
	"		sparkle *= smoothstep(0.02, 0.25, L.z)*dayF*cluster;\n"
	"		col += sunColorSpec.rgb*sparkle*sunPath*2.1;\n"
	"	}\n"

	// Shallow water: only when the eye is just above the surface (beach, boat).
	// The terrain under the plane then shows through and the body picks up a
	// milky turquoise scattering instead of turning into a mirror.
	"	float above = max(camPos.z - i.World.z, 0.0);\n"
	"	float shallow = (1.0 - smoothstep(3.0, 10.0, above))*(1.0 - smoothstep(4.0, 45.0, dist));\n"
	"	shallow *= waterParams.z;\n"
	"	if(depthOn > 0.5) shallow = 0.0;\n"
	"	col = lerp(col, scatterTint*1.2, shallow*0.45);\n"

	// Deep-water blue shift with distance: the turquoise surface scatter fades
	// into the blue of a deep column before the atmosphere takes over.
	"	float farBlue = 1.0 - exp(-max(dist - 250.0, 0.0)*0.00050);\n"
	"	float3 deepSea = lerp(float3(0.002, 0.006, 0.020), float3(0.012, 0.060, 0.220), dayF);\n"
	"	col = lerp(col, deepSea, farBlue*0.45);\n"
	// Exponential-squared aerial perspective. The timecycle fog colour carries
	// the hour tint, and a sun-facing in-scatter adds the warm horizon glow.
	"	float3 viewDir = normalize(i.World - camPos);\n"
	"	float3 sunL = normalize(sunDirWind.xyz);\n"
	"	float sunGlow = pow(saturate(dot(viewDir, sunL)), 4.0);\n"
	"	float3 atmoCol = fogColor.rgb + sunColorSpec.rgb*sunGlow*0.10;\n"
	"	atmoCol = max(atmoCol, skyColor.rgb*0.22);\n"
	"	float atmo = 1.0 - exp(-pow(dist*0.00011, 2.0));\n"
	"	atmo = max(atmo, 1.0 - i.Fog);\n"
	"	col = lerp(col, atmoCol, saturate(atmo));\n"

	// Night water is see-through close to the camera; far water stays opaque so
	// the skyline reflection is not diluted by whatever lies behind it.
	"	float nearW = 1.0 - smoothstep(40.0, 120.0, dist);\n"
	"	float a = i.Col.a*waterParams.y;\n"
	"	a *= lerp(1.0, lerp(0.55, 1.0, dayF), nearW);\n"
	"	a = lerp(a, a*0.5, shallow);\n"
	"	a = lerp(a, 1.0, saturate(fres*0.85));\n"
	// Opaque when depth shading is on: the refracted scene is already inside
	// col, and the background sea quad + tiles must overdraw each other without
	// double-alpha seams.
	"	if(depthOn > 0.5) a = 1.0;\n"
	"	return float4(col, a);\n"
	"}\n";

static bool
EnsureReady(void)
{
	if(ms_bDisabled)
		return false;
	if(ms_bReady)
		return true;
	if(ms_bFailed)
		return false;
	if(rw::d3d::d3ddevice == nil)
		return false;

	if(!ms_bCheckedCommandLine){
		ms_bCheckedCommandLine = true;
		const char *cl = GetCommandLineA();
		if(cl && strstr(cl, "-nowater3d")){
			ms_bDisabled = true;
			Water3DLog("disabled by -nowater3d");
			return false;
		}
	}

	if(ms_pVS == nil || ms_pPS == nil){
		ms_pVS = CompileShader(WATER3D_VS, "vs_3_0", true);
		ms_pPS = CompileShader(WATER3D_PS, "ps_3_0", false);
	}
	if(ms_pVS == nil || ms_pPS == nil){
		ms_bFailed = true;
		Water3DLog("init: shader compile failed vs=%d ps=%d", ms_pVS ? 1 : 0, ms_pPS ? 1 : 0);
		return false;
	}

	// The sky is optional: when its shaders fail the mirror camera keeps a
	// timecycle clear colour, which still reflects (flat) sky instead of
	// killing the water pass.
	if(ms_pSkyVS == nil || ms_pSkyPS == nil){
		ms_pSkyVS = CompileShader(WATER3D_SKY_VS, "vs_3_0", true);
		ms_pSkyPS = CompileShader(WATER3D_SKY_PS, "ps_3_0", false);
	}
	if(ms_pSkyVS && ms_pSkyPS && ms_pSkyDecl == nil){
		static const D3DVERTEXELEMENT9 skyDecl[] = {
			{ 0,  0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
			{ 0, 16, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
			D3DDECL_END()
		};
		if(FAILED(d3ddevice->CreateVertexDeclaration(skyDecl, &ms_pSkyDecl)) ||
		   FAILED(d3ddevice->CreateVertexBuffer(4*28, D3DUSAGE_WRITEONLY, 0,
				D3DPOOL_MANAGED, &ms_pSkyVB, nil))){
			if(ms_pSkyDecl){ ms_pSkyDecl->Release(); ms_pSkyDecl = nil; }
			if(ms_pSkyVB){ ms_pSkyVB->Release(); ms_pSkyVB = nil; }
			Water3DLog("init: sky quad pipeline failed");
		}
	}

	if(ms_pDecl == nil){
		static const D3DVERTEXELEMENT9 decl[] = {
			{ 0,  0, D3DDECLTYPE_FLOAT3,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
			{ 0, 12, D3DDECLTYPE_FLOAT3,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL,   0 },
			{ 0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,    0 },
			{ 0, 28, D3DDECLTYPE_FLOAT2,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
			{ 0, 36, D3DDECLTYPE_FLOAT1,   D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
			D3DDECL_END()
		};
		if(FAILED(d3ddevice->CreateVertexDeclaration(decl, &ms_pDecl))){
			ms_bFailed = true;
			Water3DLog("init: vertex declaration rejected");
			return false;
		}
	}

	if(ms_pFlatVB == nil){
		if(FAILED(d3ddevice->CreateVertexBuffer(WATER3D_MAX_FLAT_VERTS*WATER3D_VERT_STRIDE,
				D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &ms_pFlatVB, nil)) ||
		   FAILED(d3ddevice->CreateIndexBuffer(WATER3D_MAX_FLAT_INDICES*sizeof(uint16),
				D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ms_pFlatIB, nil))){
			ms_bFailed = true;
			Water3DLog("init: flat buffers failed");
			return false;
		}
	}

	if(ms_pWavyVB == nil){
		if(FAILED(d3ddevice->CreateVertexBuffer(WATER3D_WAVY_VERTS*WATER3D_VERT_STRIDE,
				D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &ms_pWavyVB, nil)) ||
		   FAILED(d3ddevice->CreateIndexBuffer(WATER3D_WAVY_INDICES*sizeof(uint16),
				D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ms_pWavyIB, nil))){
			ms_bFailed = true;
			Water3DLog("init: wavy buffers failed");
			return false;
		}
		void *idx = nil;
		if(FAILED(ms_pWavyIB->Lock(0, 0, &idx, 0))){
			ms_bFailed = true;
			return false;
		}
		uint16 *d = (uint16*)idx;
		int n = 0;
		for(int i = 0; i < 16; i++){
			for(int j = 0; j < 16; j++){
				int base = i*17 + j;
				d[n++] = base;      d[n++] = base + 1;  d[n++] = base + 18;
				d[n++] = base;      d[n++] = base + 18; d[n++] = base + 17;
			}
		}
		ms_pWavyIB->Unlock();

		// Static 32 m sector grid: local coordinates, the sector offset arrives
		// in c60 and the swell is evaluated in the vertex shader in world space,
		// so neighbouring sectors share their edge heights exactly.
		void *vb = nil;
		if(FAILED(ms_pWavyVB->Lock(0, 0, &vb, 0))){
			ms_bFailed = true;
			return false;
		}
		SWaterVertex *g = (SWaterVertex*)vb;
		for(int j = 0; j < 17; j++){
			for(int i = 0; i < 17; i++){
				SWaterVertex &v = g[j*17 + i];
				v.x = float(i)*2.0f;
				v.y = float(j)*2.0f;
				v.z = 0.0f;
				v.nx = 0.0f; v.ny = 0.0f; v.nz = 1.0f;
				v.color = 0xFFFFFFFF;
				v.u = 0.0f; v.v = 0.0f;
				v.waveAmp = 1.0f;
			}
		}
		ms_pWavyVB->Unlock();
	}

	ms_bReady = true;
	Water3DLog("init: procedural water active (vs_3_0 + ps_3_0, no normal texture)");
	return true;
}

static void
ReleaseDepthResources(void)
{
	if(ms_pDepthSurf){ ms_pDepthSurf->Release(); ms_pDepthSurf = nil; }
	if(ms_pDepthTex){ ms_pDepthTex->Release(); ms_pDepthTex = nil; }
	if(ms_pSceneTex){ ms_pSceneTex->Release(); ms_pSceneTex = nil; }
	ms_depthW = ms_depthH = 0;
	ms_depthFmt = 0;
	ms_sceneW = ms_sceneH = 0;
	ms_bDepthReady = false;
	ms_bSceneCaptured = false;
}

void
Water3D::PrepareDepth(void)
{
	if(!EnsureReady())
		return;
	if(!ms_bDepthChecked){
		ms_bDepthChecked = true;
		const char *cl = GetCommandLineA();
		if(cl && strstr(cl, "-nowaterdepth"))
			ms_bDepthDisabled = true;
		if(cl && strstr(cl, "-waterdepthdebug"))
			ms_bDepthDebug = true;
		if(getenv("REVC_WATERDEPTH_DEBUG")){
			ms_bDepthDebug = true;
			ms_nDepthDebugMode = atoi(getenv("REVC_WATERDEPTH_DEBUG"));
		}
		if(getenv("REVC_WATER_NOREFL"))
			ms_bNoRefl = true;
		if(getenv("REVC_WATER_WAVE_H"))
			ms_waveHeightScale = float(atof(getenv("REVC_WATER_WAVE_H")));
		if(getenv("REVC_WATER_FACET")){
			ms_facetScale = clamp(float(atof(getenv("REVC_WATER_FACET"))), 0.0f, 2.0f);
		}
		if(getenv("REVC_WATER_WIND_DIR")){
			float deg = (float)atof(getenv("REVC_WATER_WIND_DIR"));
			float rad = deg*(3.14159265f/180.0f);
			ms_windDir[0] = cosf(rad);
			ms_windDir[1] = sinf(rad);
		}
	}
	if(ms_bDepthDisabled)
		return;
	if(Scene.camera == nil || Scene.camera->zBuffer == nil){
		ms_bDepthReady = false;
		return;
	}
	RwRaster *zbuf = Scene.camera->zBuffer;
	if(zbuf->parent)
		zbuf = zbuf->parent;
	if(zbuf->type != RwRaster::ZBUFFER || zbuf->width < 16 || zbuf->height < 16){
		ms_bDepthReady = false;
		return;
	}
	HRESULT coop = d3ddevice->TestCooperativeLevel();
	if(coop == D3DERR_DEVICELOST || coop == D3DERR_DEVICENOTRESET){
		ReleaseDepthResources();
		return;
	}
	int w = zbuf->width;
	int h = zbuf->height;
	rw::d3d::D3dRaster *natras = GETD3DRASTEREXT(zbuf);
	if(ms_pDepthTex == nil || ms_depthW != w || ms_depthH != h){
		if(natras->texture == ms_pDepthSurf && ms_pOrigDepth)
			natras->texture = ms_pOrigDepth;
		ReleaseDepthResources();
		IDirect3DTexture9 *tex = nil;
		// INTZ is the D3D9 format that works both as a depth buffer and as a
		// sampleable texture. D24S8 depth textures are created successfully on
		// some drivers but silently receive no depth writes, so there is no
		// fallback: without INTZ the old water shading is used.
		D3DFORMAT fmt = D3DFMT_INTZ;
		HRESULT hr = d3ddevice->CreateTexture(w, h, 1, D3DUSAGE_DEPTHSTENCIL,
			fmt, D3DPOOL_DEFAULT, &tex, nil);
		if(FAILED(hr)){
			ms_bDepthReady = false;
			if(CTimer::GetTimeInMilliseconds() >= ms_nDepthFailLog){
				ms_nDepthFailLog = CTimer::GetTimeInMilliseconds() + 10000;
				Water3DLog("depth: INTZ CreateTexture %dx%d failed hr=0x%08X",
					w, h, (unsigned)hr);
			}
			return;
		}
		IDirect3DSurface9 *surf = nil;
		if(FAILED(tex->GetSurfaceLevel(0, &surf))){
			tex->Release();
			ms_bDepthReady = false;
			Water3DLog("depth: GetSurfaceLevel failed");
			return;
		}
		HRESULT bhr = d3ddevice->SetDepthStencilSurface(surf);
		if(FAILED(bhr)){
			surf->Release();
			tex->Release();
			ms_bDepthReady = false;
			Water3DLog("depth: INTZ bind failed hr=0x%08X", (unsigned)bhr);
			return;
		}
		ms_pDepthTex = tex;
		ms_pDepthSurf = surf;
		ms_depthW = w;
		ms_depthH = h;
		ms_depthFmt = fmt;
		Water3DLog("depth: INTZ %dx%d create=0x%08X bind=0x%08X",
			w, h, (unsigned)hr, (unsigned)bhr);
	}
	if(natras->texture != ms_pDepthSurf){
		if(ms_pOrigDepth == nil)
			ms_pOrigDepth = natras->texture;
		natras->texture = ms_pDepthSurf;
	}
	ms_bDepthReady = true;
}

static void
ReleasePlanarReflection(void)
{
	ms_bPlanarActive = false;
	ms_pReflColorTex = nil;
	if(ms_pReflCam && ms_pReflCam->zBuffer){
		RwRaster *zbuf = ms_pReflCam->zBuffer;
		if(zbuf->parent)
			zbuf = zbuf->parent;
		rw::d3d::D3dRaster *natras = GETD3DRASTEREXT(zbuf);
		if(natras->texture == ms_pReflDepthSurf)
			natras->texture = ms_pReflOrigDepth;
	}
	if(ms_pReflDepthSurf){ ms_pReflDepthSurf->Release(); ms_pReflDepthSurf = nil; }
	if(ms_pReflDepthTex){ ms_pReflDepthTex->Release(); ms_pReflDepthTex = nil; }
	ms_pReflOrigDepth = nil;
	if(ms_pReflCam){
		if(ms_pReflCam->frameBuffer){
			ms_pReflCam->frameBuffer->destroy();
			ms_pReflCam->frameBuffer = nil;
		}
		if(ms_pReflCam->zBuffer){
			ms_pReflCam->zBuffer->destroy();
			ms_pReflCam->zBuffer = nil;
		}
		rw::Frame *f = ms_pReflCam->getFrame();
		if(f){
			ms_pReflCam->setFrame(nil);
			f->destroy();
		}
		Scene.world->removeCamera(ms_pReflCam);
		ms_pReflCam->destroy();
		ms_pReflCam = nil;
	}
	ms_reflCamW = ms_reflCamH = 0;
}

static bool
EnsurePlanarReflection(void)
{
	if(Scene.camera == nil || Scene.camera->frameBuffer == nil || Scene.world == nil)
		return false;
	RwRaster *mainFb = Scene.camera->frameBuffer;
	if(mainFb->parent)
		mainFb = mainFb->parent;
	int w = mainFb->width/2;
	int h = mainFb->height/2;
	if(w < 320) w = 320;
	if(h < 180) h = 180;
	if(ms_pReflCam && ms_reflCamW == w && ms_reflCamH == h &&
	   ms_pReflColorTex && ms_pReflDepthTex)
		return true;

	ReleasePlanarReflection();

	rw::Raster *fbuf = rw::Raster::create(w, h, 0, rw::Raster::CAMERATEXTURE);
	if(fbuf == nil)
		return false;
	rw::Raster *zbuf = rw::Raster::create(w, h, 0, rw::Raster::ZBUFFER);
	if(zbuf == nil){
		fbuf->destroy();
		return false;
	}
	rw::Frame *frame = rw::Frame::create();
	rw::Camera *cam = rw::Camera::create();
	if(frame == nil || cam == nil){
		if(frame) frame->destroy();
		if(cam) cam->destroy();
		zbuf->destroy();
		fbuf->destroy();
		return false;
	}
	cam->frameBuffer = fbuf;
	cam->zBuffer = zbuf;
	cam->setFrame(frame);
	cam->setNearPlane(Scene.camera->nearPlane);
	cam->setFarPlane(Scene.camera->farPlane);
	cam->fogPlane = Scene.camera->fogPlane;
	const RwV2d *vw = RwCameraGetViewWindow(Scene.camera);
	if(vw)
		cam->setViewWindow(vw);
	Scene.world->addCamera(cam);
	ms_pReflCam = cam;
	ms_pReflColorTex = (IDirect3DTexture9*)GETD3DRASTEREXT(fbuf)->texture;

	IDirect3DTexture9 *depthTex = nil;
	HRESULT hr = d3ddevice->CreateTexture(w, h, 1, D3DUSAGE_DEPTHSTENCIL,
		D3DFMT_INTZ, D3DPOOL_DEFAULT, &depthTex, nil);
	if(FAILED(hr) || depthTex == nil){
		Water3DLog("planar: INTZ %dx%d failed hr=0x%08X", w, h, (unsigned)hr);
		ReleasePlanarReflection();
		return false;
	}
	if(FAILED(depthTex->GetSurfaceLevel(0, &ms_pReflDepthSurf))){
		depthTex->Release();
		ReleasePlanarReflection();
		return false;
	}
	ms_pReflDepthTex = depthTex;
	ms_pReflOrigDepth = (IDirect3DSurface9*)GETD3DRASTEREXT(zbuf)->texture;
	GETD3DRASTEREXT(zbuf)->texture = ms_pReflDepthSurf;
	ms_reflCamW = w;
	ms_reflCamH = h;
	Water3DLog("planar: camera %dx%d rt=%p depth=%p", w, h, ms_pReflColorTex, ms_pReflDepthTex);
	return true;
}

void
Water3D::RenderPlanarReflection(void)
{
	ms_bPlanarActive = false;
	ms_reflPassMs = 0.0;
	ms_reflEntities = 0;
	ms_reflLights = 0;
	if(!EnsureReady() || ms_bNoRefl || ms_bDisabled)
		return;
	// The frontend/loading screens use the same frame path with a world list
	// that is not steady yet; rendering it twice there only slows loading down.
	if(gGameState != GS_PLAYING_GAME || CTimer::GetIsCodePaused())
		return;
	if(!CGame::CanSeeWaterFromCurrArea())
		return;
	if(Scene.camera == nil || TheCamera.m_pRwCamera == nil)
		return;

	// The water pass runs later in the frame, so refresh the timecycle/water
	// state here as well: the mirror sky needs this frame's colours and the
	// underwater gate must not use last frame's value.
	uint32 frame = CTimer::GetFrameCounter();
	if(frame != ms_nFrame){
		ms_nFrame = frame;
		UpdateConstants();
	}
	if(ms_bUnderwater)
		return;

	// Rain turns the surface into a diffuse scatterer: a mirrored skyline would
	// be physically wrong, and skipping the mirror camera saves a whole world
	// pass. 0.05 catches the frame the rain starts; Rain stays >= 0.5 while the
	// weather is rainy.
	if(CWeather::Rain > 0.05f)
		return;

	CVector camPos = TheCamera.GetPosition();
	float level = 0.0f;
	bool hasLevel = CWaterLevel::GetWaterLevelNoWaves(camPos.x, camPos.y, camPos.z, &level);
	// The reflection plane is the water surface, not the water level table:
	// the renderer displaces the surface by this offset every frame.
	float planeZ = ms_waterLevel;
	if(planeZ == 0.0f && hasLevel)
		planeZ = level - (clamp(CWeather::WindClipped, 0.0f, 1.0f)*0.5f + 0.25f);
	if(hasLevel && camPos.z < level - 0.15f)
		return;

	if(!EnsurePlanarReflection())
		return;

	rw::Frame *srcFrame = Scene.camera->getFrame();
	rw::Frame *dstFrame = ms_pReflCam->getFrame();
	if(srcFrame == nil || dstFrame == nil)
		return;

	double t0 = NowSeconds();

	// Reflect the main camera about the horizontal water plane. Mirroring all
	// three basis vectors keeps the image upright but reverses triangle
	// winding, so the pass renders with culling disabled.
	rw::Matrix mir = srcFrame->matrix;
	mir.right.z = -mir.right.z;
	mir.up.z = -mir.up.z;
	mir.at.z = -mir.at.z;
	mir.pos.z = 2.0f*planeZ - mir.pos.z;
	mir.update();
	dstFrame->transform(&mir, rw::COMBINEREPLACE);

	ms_pReflCam->setNearPlane(Scene.camera->nearPlane);
	ms_pReflCam->setFarPlane(Scene.camera->farPlane);
	ms_pReflCam->fogPlane = Scene.camera->fogPlane;
	const RwV2d *vw = RwCameraGetViewWindow(Scene.camera);
	if(vw)
		ms_pReflCam->setViewWindow(vw);

	// Suspend the main camera update while the mirror camera draws into its own
	// target, then restore it; the backbuffer with the scene so far is untouched.
	RwCameraEndUpdate(Scene.camera);
	RwCameraBeginUpdate(ms_pReflCam);

	rw::RGBA clear;
	clear.red = (uint8)clamp(ms_skyBottom[0]*255.0f, 0.0f, 255.0f);
	clear.green = (uint8)clamp(ms_skyBottom[1]*255.0f, 0.0f, 255.0f);
	clear.blue = (uint8)clamp(ms_skyBottom[2]*255.0f, 0.0f, 255.0f);
	clear.alpha = 255;
	ms_pReflCam->clear(&clear, rwCAMERACLEARZ|rwCAMERACLEARIMAGE);

	DrawPlanarSky();
	// Same procedural cloud sheet as the main sky, traced through the mirrored
	// camera so the water reflects the clouds that are actually overhead.
	Clouds3D::RenderForCamera(ms_pReflCam);
	bool oldCull = gBackfaceCulling;
	gBackfaceCulling = false;
	// The world render list was culled for the real camera, so the mirror pass
	// re-tests the static world against the mirrored frustum itself.
	CMatrix mirrorCam;
	mirrorCam.GetRight() = mir.right;
	mirrorCam.GetForward() = mir.at;
	mirrorCam.GetUp() = mir.up;
	mirrorCam.GetPosition() = mir.pos;
	CMatrix mirrorView = Invert(mirrorCam);

	// Clip the mirrored world at the water plane. The entity filter in the
	// renderer uses collision bounds, and the outer-coast rocks carry boxes
	// that poke above the surface while their render geometry sits below it;
	// from the mirror camera that submerged bulk fills the reflection target
	// with a flat sheet. D3D9 evaluates user clip planes in clip space, so the
	// world-space plane is converted with the inverse of the mirror camera's
	// view*proj. The small offset keeps waterline geometry from vanishing.
	rw::RawMatrix vp;
	rw::RawMatrix::mult(&vp, &ms_pReflCam->devView, &ms_pReflCam->devProj);
	float invVP[16];
	float clipPlane[4];
	bool clipValid = Invert4x4(invVP, (const float*)&vp);
	DWORD oldClipEnable = FALSE;
	if(clipValid){
		const float worldPlane[4] = { 0.0f, 0.0f, 1.0f, -(planeZ - 0.05f) };
		for(int j = 0; j < 4; j++)
			clipPlane[j] = worldPlane[0]*invVP[j*4 + 0] + worldPlane[1]*invVP[j*4 + 1] +
			               worldPlane[2]*invVP[j*4 + 2] + worldPlane[3]*invVP[j*4 + 3];
		d3ddevice->GetRenderState(D3DRS_CLIPPLANEENABLE, &oldClipEnable);
		d3ddevice->SetClipPlane(0, clipPlane);
		d3ddevice->SetRenderState(D3DRS_CLIPPLANEENABLE, D3DCLIPPLANE0);
	}
	ms_reflEntities = CRenderer::RenderReflectionWorld(mirrorView, camPos, planeZ);
	if(clipValid)
		d3ddevice->SetRenderState(D3DRS_CLIPPLANEENABLE, oldClipEnable);

	// The distant night lights are their own additive instanced layer, so they
	// are not part of the building list. Draw them from the mirror camera as
	// well, otherwise the sea loses every street and bridge light at night.
	// The layer's view distance comes from the real camera height; the mirror
	// camera is below the water and would cull every light at altitude.
	MapLights3D::RenderFrom(mir.pos, mir.right, mir.up, mir.at, camPos.z);
	ms_reflLights = MapLights3D::GetVisibleLights();
	gBackfaceCulling = oldCull;
	RwCameraEndUpdate(ms_pReflCam);
	RwCameraBeginUpdate(Scene.camera);

	ms_reflPassMs = (NowSeconds() - t0)*1000.0;
	if(ms_reflPassMs > ms_reflPassMsMax)
		ms_reflPassMsMax = ms_reflPassMs;
	ms_bPlanarActive = true;
}

// Copy the world colour (without water) once per frame. Refraction samples it,
// so it has to be taken before the first water polygon of the frame.
static void
CaptureSceneColor(void)
{
	if(!ms_bDepthReady)
		return;
	IDirect3DSurface9 *bb = nil;
	if(FAILED(d3ddevice->GetRenderTarget(0, &bb)) || bb == nil)
		return;
	D3DSURFACE_DESC desc;
	if(FAILED(bb->GetDesc(&desc))){
		bb->Release();
		return;
	}
	if(ms_pSceneTex && (ms_sceneW != (int)desc.Width || ms_sceneH != (int)desc.Height ||
	                   ms_sceneFmt != (int)desc.Format)){
		ms_pSceneTex->Release();
		ms_pSceneTex = nil;
	}
	if(ms_pSceneTex == nil){
		if(FAILED(d3ddevice->CreateTexture(desc.Width, desc.Height, 1,
				D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT,
				&ms_pSceneTex, nil))){
			bb->Release();
			ms_bSceneCaptured = false;
			return;
		}
		ms_sceneW = desc.Width;
		ms_sceneH = desc.Height;
		ms_sceneFmt = desc.Format;
	}
	IDirect3DSurface9 *dst = nil;
	bool ok = false;
	if(SUCCEEDED(ms_pSceneTex->GetSurfaceLevel(0, &dst))){
		ok = SUCCEEDED(d3ddevice->StretchRect(bb, nil, dst, nil, D3DTEXF_NONE));
		dst->Release();
	}
	bb->Release();
	if(!ok){
		ms_pSceneTex->Release();
		ms_pSceneTex = nil;
		ms_bSceneCaptured = false;
	}else
		ms_bSceneCaptured = true;
}

// Full-screen timecycle sky for the mirror camera. The quad sits on the far
// plane, so its world-space rays can be interpolated linearly; each corner ray
// is built from the mirrored camera's own basis here on the CPU.
static void
DrawPlanarSky(void)
{
	if(ms_pSkyVS == nil || ms_pSkyPS == nil || ms_pSkyDecl == nil || ms_pSkyVB == nil)
		return;
	rw::Frame *frame = ms_pReflCam ? ms_pReflCam->getFrame() : nil;
	if(frame == nil)
		return;

	const rw::Matrix &m = frame->matrix;
	const RwV2d *vw = RwCameraGetViewWindow(ms_pReflCam);
	if(vw == nil)
		return;

	struct SSkyVertex { float pos[4]; float ray[3]; };
	static const float ndc[4][2] = { {-1.0f, -1.0f}, {1.0f, -1.0f}, {-1.0f, 1.0f}, {1.0f, 1.0f} };
	SSkyVertex *v = nil;
	if(FAILED(ms_pSkyVB->Lock(0, 4*sizeof(SSkyVertex), (void**)&v, 0)))
		return;
	for(int i = 0; i < 4; i++){
		float x = ndc[i][0]*vw->x;
		float y = ndc[i][1]*vw->y;
		v[i].pos[0] = ndc[i][0];
		v[i].pos[1] = ndc[i][1];
		v[i].pos[2] = 1.0f;
		v[i].pos[3] = 1.0f;
		v[i].ray[0] = m.right.x*x + m.up.x*y + m.at.x;
		v[i].ray[1] = m.right.y*x + m.up.y*y + m.at.y;
		v[i].ray[2] = m.right.z*x + m.up.z*y + m.at.z;
	}
	ms_pSkyVB->Unlock();

	float top[4] = { ms_skyTop[0], ms_skyTop[1], ms_skyTop[2], 1.0f };
	float bottom[4] = { ms_skyBottom[0], ms_skyBottom[1], ms_skyBottom[2], 1.0f };

	// Apply the states librw still has queued BEFORE touching the device
	// directly. Flushing after the raw overrides would write the cached
	// ZTEST/ZWRITE/ALPHABLEND back over them; the restore below would then
	// put the previous frame's raw values in place while librw still believes
	// its own values are current, and the whole main scene would render with
	// depth writes and blending off.
	rw::d3d::flushCache();

	DWORD oldZEn, oldZWr, oldCull, oldBlend;
	d3ddevice->GetRenderState(D3DRS_ZENABLE, &oldZEn);
	d3ddevice->GetRenderState(D3DRS_ZWRITEENABLE, &oldZWr);
	d3ddevice->GetRenderState(D3DRS_CULLMODE, &oldCull);
	d3ddevice->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldBlend);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);

	// c0 is librw's PSLOC_fogColor. The cache marks the fog constants clean
	// after the flush above, so writing the sky colours here would otherwise
	// leak into every world shader drawn after this pass until the timecycle
	// happens to change the colour again.
	float oldC0[4], oldC1[4];
	d3ddevice->GetPixelShaderConstantF(0, oldC0, 1);
	d3ddevice->GetPixelShaderConstantF(1, oldC1, 1);

	rw::d3d::setVertexShader(ms_pSkyVS);
	rw::d3d::setPixelShader(ms_pSkyPS);
	rw::d3d::setVertexDeclaration(ms_pSkyDecl);
	d3ddevice->SetPixelShaderConstantF(0, top, 1);
	d3ddevice->SetPixelShaderConstantF(1, bottom, 1);
	rw::d3d::setStreamSource(0, ms_pSkyVB, 0, sizeof(SSkyVertex));
	d3ddevice->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);

	rw::d3d::setVertexShader(nil);
	rw::d3d::setPixelShader(nil);
	rw::d3d::setVertexDeclaration(nil);
	d3ddevice->SetPixelShaderConstantF(0, oldC0, 1);
	d3ddevice->SetPixelShaderConstantF(1, oldC1, 1);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, oldZEn);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, oldZWr);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, oldCull);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, oldBlend);
}

static void
UpdateConstants(void)
{
	CVector cam = TheCamera.GetPosition();
	ms_camPos[0] = cam.x;
	ms_camPos[1] = cam.y;
	ms_camPos[2] = cam.z;
	// Wrap the clock: the shader only needs relative phase, and a small value
	// keeps the sine arguments precise over long sessions.
	ms_time = fmod(float(CTimer::GetTimeInMilliseconds())*0.001f, 3600.0f);
	ms_wind = clamp(CWeather::WindClipped, 0.0f, 1.0f);

	float wz;
	ms_bUnderwater = CWaterLevel::GetWaterLevelNoWaves(cam.x, cam.y, cam.z, &wz) &&
	                 cam.z < wz - 0.15f;

	// Sky fallback for reflected rays that leave the frame. The sky gradient
	// is not in the backbuffer when the camera looks down, but timecycle has
	// the colours, so a high downward view reflects blue sky, not the top row
	// of buildings.
	ms_skyColor[0] = (CTimeCycle::GetSkyTopRed()   + CTimeCycle::GetSkyBottomRed())/510.0f;
	ms_skyColor[1] = (CTimeCycle::GetSkyTopGreen() + CTimeCycle::GetSkyBottomGreen())/510.0f;
	ms_skyColor[2] = (CTimeCycle::GetSkyTopBlue()  + CTimeCycle::GetSkyBottomBlue())/510.0f;
	// The reflected sky is a hemisphere gradient, not the screen-space sky
	// sprite: keep the two timecycle ends so the sea reflects the same colours
	// over the whole surface.
	ms_skyTop[0] = CTimeCycle::GetSkyTopRed()/255.0f;
	ms_skyTop[1] = CTimeCycle::GetSkyTopGreen()/255.0f;
	ms_skyTop[2] = CTimeCycle::GetSkyTopBlue()/255.0f;
	ms_skyBottom[0] = CTimeCycle::GetSkyBottomRed()/255.0f;
	ms_skyBottom[1] = CTimeCycle::GetSkyBottomGreen()/255.0f;
	ms_skyBottom[2] = CTimeCycle::GetSkyBottomBlue()/255.0f;

	// Day/night blend for the body colour and the highlight size. The reference
	// shots show turquoise water at noon and almost black water at night, which
	// the timecycle water RGB (olive grey at midnight) does not provide. Clock
	// based, so dawn stays dark and reflects the warm sky instead.
	{
		float hour = float(CClock::GetHours()) + float(CClock::GetMinutes())/60.0f;
		float rise = clamp((hour - 6.0f)/2.5f, 0.0f, 1.0f);
		float set = clamp((hour - 17.5f)/2.5f, 0.0f, 1.0f);
		rise = rise*rise*(3.0f - 2.0f*rise);
		set = set*set*(3.0f - 2.0f*set);
		ms_dayFactor = rise*(1.0f - set);
	}

	CVector sun = DirectionalLightDirectionForFrame;
	ms_sunDir[0] = sun.x; ms_sunDir[1] = sun.y; ms_sunDir[2] = sun.z;
	ms_sunColor[0] = DirectionalLightColourForFrame.red;
	ms_sunColor[1] = DirectionalLightColourForFrame.green;
	ms_sunColor[2] = DirectionalLightColourForFrame.blue;
	// Moonlight gets a much tighter lobe than the sun. The shader keeps 40% of
	// this exponent at range, so the glitter path stays narrow.
	ms_specPower = 260.0f + (520.0f - 260.0f)*(1.0f - ms_dayFactor);

	ms_fogColor[0] = CurrentFogColourForFrame.red/255.0f;
	ms_fogColor[1] = CurrentFogColourForFrame.green/255.0f;
	ms_fogColor[2] = CurrentFogColourForFrame.blue/255.0f;

	float fogPlane = Scene.camera ? Scene.camera->fogPlane : 100.0f;
	float farPlane = Scene.camera ? Scene.camera->farPlane : 2000.0f;
	ms_fogData[0] = fogPlane;
	ms_fogData[1] = farPlane;
	ms_fogData[2] = fogPlane != farPlane ? 1.0f/(fogPlane - farPlane) : 0.0f;
	ms_fogData[3] = 0.0f;
}

static void
UploadConstants(void)
{
	float camTime[4] = { ms_camPos[0], ms_camPos[1], ms_camPos[2], ms_time };
	float sunWind[4] = { ms_sunDir[0], ms_sunDir[1], ms_sunDir[2], ms_wind };
	float sunSpec[4] = { ms_sunColor[0], ms_sunColor[1], ms_sunColor[2], ms_specPower };
	bool planarRefl = ms_bPlanarActive && ms_pReflColorTex && ms_pReflDepthTex &&
	                  !ms_bUnderwater && !ms_bNoRefl;
	float refl[4] = {
		planarRefl ? 1.0f : 0.0f,
		planarRefl ? 1.0f : 0.0f,
		0.180f,
		ms_bUnderwater ? 1.0f : 0.0f
	};
	float fogCol[4] = { ms_fogColor[0], ms_fogColor[1], ms_fogColor[2], 1.0f };
	float waterParams[4] = { 0.85f, 1.0f, 1.0f, 0.85f };
	float skyCol[4] = { ms_skyColor[0], ms_skyColor[1], ms_skyColor[2], 1.0f };
	float waterDay[4] = { ms_dayFactor, 0.0f, 0.0f, 0.0f };
	float waterLevel[4] = { ms_waterLevel, 0.0f, 0.0f, 0.0f };
	float rainParams[4] = { clamp(CWeather::Rain, 0.0f, 1.0f), 0.0f, 0.0f, 0.0f };
	bool depthActive = ms_bDepthReady && ms_bSceneCaptured && ms_bInvValid && !ms_bUnderwater;
	float depthParams[4] = {
		depthActive ? (ms_bDepthDebug ? 2.0f : 1.0f) : 0.0f,
		ms_bDepthDebug ? (float)ms_nDepthDebugMode : 0.32f,
		0.90f,	// shoreline foam width scale
		0.006f	// refraction distortion
	};

	d3ddevice->SetPixelShaderConstantF(30, camTime, 1);
	d3ddevice->SetPixelShaderConstantF(31, sunWind, 1);
	d3ddevice->SetPixelShaderConstantF(32, sunSpec, 1);
	d3ddevice->SetPixelShaderConstantF(33, refl, 1);
	d3ddevice->SetPixelShaderConstantF(34, fogCol, 1);
	d3ddevice->SetPixelShaderConstantF(35, waterParams, 1);
	d3ddevice->SetPixelShaderConstantF(36, skyCol, 1);
	d3ddevice->SetPixelShaderConstantF(37, waterDay, 1);
	d3ddevice->SetPixelShaderConstantF(38, depthParams, 1);
	d3ddevice->SetPixelShaderConstantF(39, waterLevel, 1);
	d3ddevice->SetPixelShaderConstantF(40, rainParams, 1);
	float screenTexel[4] = {
		ms_depthW > 0 ? 1.0f/ms_depthW : 1.0f/1920.0f,
		ms_depthH > 0 ? 1.0f/ms_depthH : 1.0f/1080.0f,
		0.0f, 0.0f
	};
	d3ddevice->SetPixelShaderConstantF(48, screenTexel, 1);
	float windParams[4] = { ms_windDir[0], ms_windDir[1], ms_facetScale, 0.0f };
	d3ddevice->SetPixelShaderConstantF(49, windParams, 1);
	d3ddevice->SetVertexShaderConstantF(61, ms_fogData, 1);
	float camWorld[4] = { ms_camPos[0], ms_camPos[1], ms_camPos[2], 0.0f };
	float waveAnim[4] = { ms_time, ms_wind, ms_windDir[0], ms_windDir[1] };
	d3ddevice->SetVertexShaderConstantF(62, camWorld, 1);
	d3ddevice->SetVertexShaderConstantF(63, waveAnim, 1);
}

struct SSamplerState
{
	uint32 addrU, addrV, minF, magF, mipF;
};

static void
SaveSampler(int stage, SSamplerState &s)
{
	rw::d3d::getSamplerState(stage, D3DSAMP_ADDRESSU, &s.addrU);
	rw::d3d::getSamplerState(stage, D3DSAMP_ADDRESSV, &s.addrV);
	rw::d3d::getSamplerState(stage, D3DSAMP_MINFILTER, &s.minF);
	rw::d3d::getSamplerState(stage, D3DSAMP_MAGFILTER, &s.magF);
	rw::d3d::getSamplerState(stage, D3DSAMP_MIPFILTER, &s.mipF);
}

static void
RestoreSampler(int stage, const SSamplerState &s)
{
	rw::d3d::setSamplerState(stage, D3DSAMP_ADDRESSU, s.addrU);
	rw::d3d::setSamplerState(stage, D3DSAMP_ADDRESSV, s.addrV);
	rw::d3d::setSamplerState(stage, D3DSAMP_MINFILTER, s.minF);
	rw::d3d::setSamplerState(stage, D3DSAMP_MAGFILTER, s.magF);
	rw::d3d::setSamplerState(stage, D3DSAMP_MIPFILTER, s.mipF);
}

static void
BindWaterPipeline(void)
{
	// Callers set the librw texture state before the batch; remember what the
	// texture unit really had so the next legacy water draw is not poisoned.
	rw::d3d::setVertexShader(ms_pVS);
	rw::d3d::setPixelShader(ms_pPS);
	rw::d3d::setVertexDeclaration(ms_pDecl);
	d3ddevice->SetStreamSourceFreq(0, 1);
	d3ddevice->SetStreamSourceFreq(1, 1);

	// Stage 0 is always the planar reflection target. When the mirror pass did
	// not run this frame reflParams.y is 0 and the shader skips the sample.
	IDirect3DTexture9 *tex0 = nil;
	if(ms_bPlanarActive && ms_pReflColorTex && !ms_bUnderwater && !ms_bNoRefl)
		tex0 = ms_pReflColorTex;
	d3ddevice->SetTexture(0, tex0);
}

static void
RestoreWaterPipeline(void)
{
	// The device changed behind librw's cache here, so put back the raster it
	// believes is bound. Otherwise its next SetTexture(gpWaterRaster) is a
	// no-op and the reflection texture leaks into the legacy water pass.
	IDirect3DTexture9 *waterTex = nil;
	if(gpWaterRaster)
		waterTex = (IDirect3DTexture9*)GETD3DRASTEREXT(gpWaterRaster)->texture;
	d3ddevice->SetTexture(0, waterTex);
}

static void
UploadViewProjToPS(void)
{
	rw::Camera *cam = rw::engine->currentCamera;
	if(cam == nil)
		return;
	rw::RawMatrix combined;
	rw::RawMatrix::mult(&combined, &cam->devView, &cam->devProj);

	// Inverse for reconstructing the world position of the opaque scene from
	// the depth texture (water column, absorption, refraction).
	ms_bInvValid = Invert4x4(ms_invViewProj, (const float*)&combined);
	if(ms_bInvValid){
		d3ddevice->SetPixelShaderConstantF(44, ms_invViewProj, 4);
		if(!ms_bInvChecked){
			ms_bInvChecked = true;
			float err = InverseError((const float*)&combined, ms_invViewProj);
			if(err > 2e-3f)
				Water3DLog("depth: inverse check error %.5f", err);
		}
	}else if(!ms_bInvChecked){
		ms_bInvChecked = true;
		Water3DLog("depth: viewProj inversion failed");
	}
}

static void
DrawVertices(int numVerts, int numIndices, bool wavy, float x, float y, float z)
{
	if(numVerts <= 0 || numIndices <= 0)
		return;
	if(!EnsureReady())
		return;

	// librw queues render states and only writes them in flushCache, which
	// runs inside its own draw calls. This raw draw must see the blend, z and
	// alpha-test state the water pass asked for, so flush first.
	rw::d3d::flushCache();

	SSamplerState s0;
	SaveSampler(0, s0);
	rw::d3d::setSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
	rw::d3d::setSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
	rw::d3d::setSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
	rw::d3d::setSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
	rw::d3d::setSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);

	// The depth texture is a copy of the game's own depth buffer, so the
	// hardware depth test stays active and nothing needs to be unbound.
	bool useDepth = ms_bDepthReady && ms_bSceneCaptured && ms_bInvValid && !ms_bUnderwater;
	IDirect3DBaseTexture9 *oldTex1 = nil;
	IDirect3DBaseTexture9 *oldTex2 = nil;
	SSamplerState s1, s2;
	if(useDepth){
		SaveSampler(1, s1);
		SaveSampler(2, s2);
		d3ddevice->GetTexture(1, &oldTex1);
		d3ddevice->GetTexture(2, &oldTex2);
		rw::d3d::setSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
		rw::d3d::setSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
		rw::d3d::setSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_POINT);
		rw::d3d::setSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
		rw::d3d::setSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
		rw::d3d::setSamplerState(2, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
		rw::d3d::setSamplerState(2, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
		rw::d3d::setSamplerState(2, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
		rw::d3d::setSamplerState(2, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
		rw::d3d::setSamplerState(2, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
		d3ddevice->SetTexture(1, ms_pDepthTex);
		d3ddevice->SetTexture(2, ms_pSceneTex);
	}

	// Planar reflection colour is bound on stage 0 by BindWaterPipeline; the
	// mirror depth buffer is only the reflection camera's z-buffer and is not
	// sampled here.
	BindWaterPipeline();
	// c0..c3 = view*proj, uploaded against the camera that is rendering now.
	rw::d3d::uploadMatrices();
	UploadViewProjToPS();
	// Wavy and flat batches now share the same alpha (the wavy material's 192
	// used to make a visible ring where the wavy sectors meet flat water).
	UploadConstants();

	// Raw device state: librw flushes its render-state cache lazily, so a
	// rw::d3d::setRenderState here would not reach this immediate draw.
	// The surface is transparent and must not write depth: the shader samples
	// the same INTZ buffer, so a water write would make every later tile read
	// the water plane as the seabed and collapse the water column to zero.
	DWORD oldBlend = FALSE;
	DWORD oldZWrite = TRUE;
	d3ddevice->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldBlend);
	d3ddevice->GetRenderState(D3DRS_ZWRITEENABLE, &oldZWrite);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);

	float offset[4] = { x, y, z, ms_waveHeightScale };
	d3ddevice->SetVertexShaderConstantF(60, offset, 1);
	rw::d3d::setStreamSource(0, wavy ? ms_pWavyVB : ms_pFlatVB, 0, WATER3D_VERT_STRIDE);
	rw::d3d::setIndices(wavy ? ms_pWavyIB : ms_pFlatIB);
	d3ddevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, numVerts, 0, numIndices/3);
	ms_nDrawCalls++;

	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, oldBlend);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, oldZWrite);
	if(useDepth){
		d3ddevice->SetTexture(1, oldTex1);
		d3ddevice->SetTexture(2, oldTex2);
		if(oldTex1) oldTex1->Release();
		if(oldTex2) oldTex2->Release();
		RestoreSampler(1, s1);
		RestoreSampler(2, s2);
	}
	RestoreWaterPipeline();
	RestoreSampler(0, s0);

	// Water draws happen between librw batches; put the fixed-function state
	// back so the next atomic/Im3D draw is not forced through this shader.
	rw::d3d::setVertexShader(nil);
	rw::d3d::setPixelShader(nil);
	rw::d3d::setVertexDeclaration(nil);
}

bool
Water3D::IsActive(void)
{
	return EnsureReady();
}

void
Water3D::SetWaterLevel(float z)
{
	ms_waterLevel = z;
}

void
Water3D::BeginFrame(void)
{
	if(!EnsureReady())
		return;

	uint32 frame = CTimer::GetFrameCounter();
	if(frame != ms_nFrame){
		ms_nFrame = frame;
		UpdateConstants();
	}
	CVector cam = TheCamera.GetPosition();
	ms_wavyCenterX = cam.x;
	ms_wavyCenterY = cam.y;
	if(frame != ms_nSceneFrame){
		ms_nSceneFrame = frame;
		if(!ms_bUnderwater){
			CaptureSceneColor();
		}else{
			ms_bDepthReady = false;
			ms_bSceneCaptured = false;
		}
	}

	uint32 now = CTimer::GetTimeInMilliseconds();
	if(now >= ms_nNextLog){
		ms_nNextLog = now + 5000;
		IDirect3DSurface9 *boundDepth = nil;
		d3ddevice->GetDepthStencilSurface(&boundDepth);
		DWORD zEn = 0, zWr = 0;
		d3ddevice->GetRenderState(D3DRS_ZENABLE, &zEn);
		d3ddevice->GetRenderState(D3DRS_ZWRITEENABLE, &zWr);
		Water3DLog("t=%02d:%02d planar=%d under=%d draws=%d depth=%d bound=%d reflMs=%.2f reflMax=%.2f ents=%d lights=%d z=%u/%u",
			CClock::GetHours(), CClock::GetMinutes(),
			ms_bPlanarActive ? 1 : 0,
			ms_bUnderwater ? 1 : 0, ms_nDrawCalls,
			ms_bDepthReady ? 1 : 0, boundDepth == ms_pDepthSurf ? 1 : 0,
			ms_reflPassMs, ms_reflPassMsMax, ms_reflEntities, ms_reflLights,
			(unsigned)zEn, (unsigned)zWr);
		if(boundDepth)
			boundDepth->Release();
		ms_nDrawCalls = 0;
		ms_reflPassMsMax = 0.0;
	}
}

bool
Water3D::IsInWavyBand(float x, float y)
{
	return Abs(x - ms_wavyCenterX) <= 112.0f && Abs(y - ms_wavyCenterY) <= 112.0f;
}

// All near sectors share the timecycle water colour, so the shared grid only
// needs one colour update per frame instead of one per sector draw.
void
Water3D::SetSectorGridColor(const RwRGBA &color)
{
	if(!EnsureReady() || ms_pWavyVB == nil)
		return;
	uint32 packed = (uint32(color.alpha) << 24) | (uint32(color.red) << 16) |
	                (uint32(color.green) << 8) | uint32(color.blue);
	if(packed == ms_gridColor)
		return;
	ms_gridColor = packed;
	void *dst = nil;
	if(FAILED(ms_pWavyVB->Lock(0, WATER3D_WAVY_VERTS*WATER3D_VERT_STRIDE, &dst, 0)))
		return;
	SWaterVertex *v = (SWaterVertex*)dst;
	for(int i = 0; i < WATER3D_WAVY_VERTS; i++)
		v[i].color = packed;
	ms_pWavyVB->Unlock();
}

void
Water3D::DrawSectorGrid(float x, float y, float z)
{
	DrawVertices(WATER3D_WAVY_VERTS, WATER3D_WAVY_INDICES, true, x, y, z);
}

void
Water3D::DrawWavy(float x, float y, float z)
{
	DrawSectorGrid(x, y, z);
}

void
Water3D::DrawFlat(const RwIm3DVertex *verts, int32 numVerts,
                  const uint16 *indices, int32 numIndices)
{
	if(!EnsureReady() || verts == nil || indices == nil)
		return;
	if(numVerts <= 0 || numVerts > WATER3D_MAX_FLAT_VERTS ||
	   numIndices <= 0 || numIndices > WATER3D_MAX_FLAT_INDICES)
		return;

	void *dst = nil;
	if(FAILED(ms_pFlatVB->Lock(0, 0, &dst, 0)))
		return;
	SWaterVertex *v = (SWaterVertex*)dst;
	for(int32 i = 0; i < numVerts; i++){
		v[i].x = verts[i].position.x;
		v[i].y = verts[i].position.y;
		v[i].z = verts[i].position.z;
		// The flat water batches never call RwIm3DVertexSetNormal, so the
		// normal field is uninitialised memory. These polys are horizontal.
		v[i].nx = 0.0f; v[i].ny = 0.0f; v[i].nz = 1.0f;
		// On D3D9 librw already stores this as a D3DCOLOR (AARRGGBB).
		v[i].color = verts[i].color;
		v[i].u = verts[i].u;
		v[i].v = verts[i].v;
		v[i].waveAmp = 0.0f;
	}
	ms_pFlatVB->Unlock();

	void *idx = nil;
	if(FAILED(ms_pFlatIB->Lock(0, numIndices*sizeof(uint16), &idx, 0)))
		return;
	memcpy(idx, indices, size_t(numIndices)*sizeof(uint16));
	ms_pFlatIB->Unlock();

	DrawVertices(numVerts, numIndices, false, 0.0f, 0.0f, 0.0f);
}

void
Water3D::Shutdown(void)
{
	if(Scene.camera && Scene.camera->zBuffer){
		RwRaster *zbuf = Scene.camera->zBuffer;
		if(zbuf->parent)
			zbuf = zbuf->parent;
		rw::d3d::D3dRaster *natras = GETD3DRASTEREXT(zbuf);
		if(natras->texture == ms_pDepthSurf && ms_pOrigDepth)
			natras->texture = ms_pOrigDepth;
	}
	ReleasePlanarReflection();
	ReleaseDepthResources();
	if(ms_pSkyVB){ ms_pSkyVB->Release(); ms_pSkyVB = nil; }
	if(ms_pSkyDecl){ ms_pSkyDecl->Release(); ms_pSkyDecl = nil; }
	if(ms_pSkyVS){ rw::d3d::destroyVertexShader(ms_pSkyVS); ms_pSkyVS = nil; }
	if(ms_pSkyPS){ rw::d3d::destroyPixelShader(ms_pSkyPS); ms_pSkyPS = nil; }
	if(ms_pFlatVB){ ms_pFlatVB->Release(); ms_pFlatVB = nil; }
	if(ms_pFlatIB){ ms_pFlatIB->Release(); ms_pFlatIB = nil; }
	if(ms_pWavyVB){ ms_pWavyVB->Release(); ms_pWavyVB = nil; }
	if(ms_pWavyIB){ ms_pWavyIB->Release(); ms_pWavyIB = nil; }
	ms_bReady = false;
}

#endif
