// Stylised sky and 2D cloudscape, modelled on the "SoStylized" Unreal sky:
// a sky dome shaded with a multi-stop time-of-day gradient, sun and moon glow,
// a procedural star field, and several layers of scrolling, evolving cloud
// textures. The Unreal asset ships painted cloud textures; here the textures
// are baked procedurally at load time (soft alpha, baked top light and rim)
// so the same layered look works without shipping new art.
//
// Everything is drawn in one full-screen dome pass (same place the old
// CClouds sprite layer used), and the water mirror pass reuses it so the sea
// reflects the sky.

#if defined(_WIN32) && defined(RW_D3D9)
#include <windows.h>
#include <d3d9.h>
#endif

#include "common.h"

#include "Clouds3D.h"
#include "Camera.h"
#include "Clock.h"
#include "Coronas.h"
#include "Game.h"
#include "Renderer.h"
#include "Timecycle.h"
#include "Timer.h"
#include "Weather.h"
#include "main.h"
#include "RwHelper.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#ifdef RW_D3D9

using rw::d3d::d3ddevice;

// Baked cloud sheets. R = alpha, G = baked light/height, B = rim, A = detail.
static IDirect3DTexture9 *ms_pCloudTex;
static IDirect3DTexture9 *ms_pWispTex;
static int ms_texW = 768;
static int ms_texH = 384;

static bool ms_bReady;
static bool ms_bFailed;
static bool ms_bDisabled;
static bool ms_bCheckedCommandLine;

static void *ms_pVS;
static void *ms_pPS;
static IDirect3DVertexDeclaration9 *ms_pDecl;
static IDirect3DVertexBuffer9 *ms_pVB;

static uint32 ms_nFrame;
static float ms_time;
static double ms_elapsed;
static double ms_windTravel;
static double ms_motionLastTime;
static float ms_wind;
// Cross-wind by default so the deck does not drift along the sun's east-west
// path; per-layer rotations in the shader break the layers apart.
static float ms_windDir[2] = { 0.34f, 0.94f };
static float ms_sunDir[3];
static float ms_sunDirRaw[3];
static float ms_moonDir[3];
static float ms_sunColor[3];
static float ms_skyTop[3];
static float ms_skyMid[3];
static float ms_skyHorizon[3];
static float ms_cloudLit[3];
static float ms_cloudShadow[3];
static float ms_cloudRim[3];
static float ms_fog[3];
static float ms_coverage;
static float ms_cloudiness;
static float ms_rain;
static float ms_day;
static float ms_moonI;
static float ms_starI;
static float ms_sunGlow;
static float ms_rimStrength;
static float ms_debug;
static float ms_wispAlpha;
static float ms_layerNear;

static uint32 ms_nDraws;
static uint32 ms_nNextLog;
static double ms_drawMs;
static double ms_drawMsMax;

static void
Clouds3DLog(const char *fmt, ...)
{
	FILE *f = fopen("reVC-clouds.log", "a");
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
	double t0 = NowSeconds();
	long hr = sCompile(src, strlen(src), "clouds3d", nil, nil, "main", profile, 0, 0, &code, &errors);
	double dt = NowSeconds() - t0;
	if(hr < 0 || code == nil){
		Clouds3DLog("shader %s failed (%.2fs)", profile, dt);
		if(errors){
			void **vt = *(void***)errors;
			const char *msg = (const char*)((BufFn)vt[3])(errors);
			if(msg != nil && *msg)
				Clouds3DLog("shader %s failed: %s", profile, msg);
			((ReleaseFn)vt[2])(errors);
		}
		return nil;
	}
	void **vt = *(void***)code;
	void *bytes = ((BufFn)vt[3])(code);
	void *shader = vertex ? rw::d3d::createVertexShader(bytes)
	                      : rw::d3d::createPixelShader(bytes);
	((ReleaseFn)vt[2])(code);
	Clouds3DLog("shader %s compiled in %.2fs (%u bytes)", profile, dt, (unsigned)strlen(src));
	return shader;
}

// ---------------------------------------------------------------------------
// Texture bake. Painted cloud sheets in the Unreal asset are replaced by a
// periodic union of round puffs, so the alpha has soft painterly edges and the
// baked G channel already contains the top-lit height gradient.

static uint32
HashU(uint32 x)
{
	x ^= x >> 16;
	x *= 0x7feb352du;
	x ^= x >> 15;
	x *= 0x846ca68bu;
	x ^= x >> 16;
	return x;
}

static float
Hash01(int x, int y, uint32 seed)
{
	uint32 h = HashU(uint32(x)*374761393u + uint32(y)*668265263u + seed*0x9E3779B9u);
	return (h & 0xFFFFFF)/16777216.0f;
}

static int
WrapI(int v, int n)
{
	v %= n;
	return v < 0 ? v + n : v;
}

// Periodic union of puffs. cellsX/cellsY set the tiling period, so every
// frequency stays seamless across the texture border.
static float
PuffPeriodic(float u, float v, int cellsX, int cellsY, uint32 seed)
{
	float x = u*cellsX;
	float y = v*cellsY;
	int ix = (int)floorf(x);
	int iy = (int)floorf(y);
	float fx = x - ix;
	float fy = y - iy;
	float acc = 0.0f;
	for(int dy = -1; dy <= 1; dy++){
		for(int dx = -1; dx <= 1; dx++){
			int cx = WrapI(ix + dx, cellsX);
			int cy = WrapI(iy + dy, cellsY);
			float h1 = Hash01(cx, cy, seed + 11);
			float h2 = Hash01(cx, cy, seed + 29);
			float h3 = Hash01(cx, cy, seed + 47);
			float ox = dx + 0.20f + 0.60f*h1;
			float oy = dy + 0.20f + 0.60f*h2;
			float r = 0.32f + 0.38f*h3;
			float ddx = fx - ox;
			float ddy = fy - oy;
			float q = (ddx*ddx + ddy*ddy)/(r*r);
			if(q < 1.0f)
				acc += 1.0f - q;
		}
	}
	return acc;
}

static float
ValueNoisePeriodic(float u, float v, int cells, uint32 seed)
{
	float x = u*cells;
	float y = v*cells;
	int ix = (int)floorf(x);
	int iy = (int)floorf(y);
	float fx = x - ix;
	float fy = y - iy;
	fx = fx*fx*(3.0f - 2.0f*fx);
	fy = fy*fy*(3.0f - 2.0f*fy);
	float a = Hash01(WrapI(ix, cells), WrapI(iy, cells), seed);
	float b = Hash01(WrapI(ix+1, cells), WrapI(iy, cells), seed);
	float c = Hash01(WrapI(ix, cells), WrapI(iy+1, cells), seed);
	float d = Hash01(WrapI(ix+1, cells), WrapI(iy+1, cells), seed);
	float ab = a + (b - a)*fx;
	float cd = c + (d - c)*fx;
	return ab + (cd - ab)*fy;
}

static float
Saturate(float v)
{
	return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static float
Mix(float a, float b, float t)
{
	return a + (b - a)*t;
}

static float
SmoothStep(float e0, float e1, float x)
{
	float t = Saturate((x - e0)/(e1 - e0));
	return t*t*(3.0f - 2.0f*t);
}

// One cloud sheet. Channels: R=alpha/density, G=highlight (edge + top light),
// B=flow/detail (used by the time-varying CloudFlow remap), A=low-frequency
// mask (cloud groups). This mirrors the SoStylized channel layout (BC /
// Highlight / Flow / Mask) without shipping its textures.
static void
BakeCloudSheet(uint8 *pixels, int w, int h, bool wisp)
{
	for(int y = 0; y < h; y++){
		float v = (y + 0.5f)/h;
		for(int x = 0; x < w; x++){
			float u = (x + 0.5f)/w;
			float cluster, big, sml, density, alpha, detail, mask, highlight, flow;

			if(wisp){
				// Long, thin veils: more cells across than down.
				big = PuffPeriodic(u, v, 8, 4, 211);
				sml = PuffPeriodic(u, v, 16, 7, 307);
				density = big*0.55f + sml*0.45f;
				density *= 0.55f + 0.75f*PuffPeriodic(u, v, 3, 1, 401);
				detail = ValueNoisePeriodic(u, v, 38, 911);
				density += (detail - 0.5f)*0.10f;
				alpha = SmoothStep(0.50f, 0.76f, density)*0.45f;
				mask = SmoothStep(0.25f, 0.80f, big*0.55f + sml*0.45f);
				highlight = SmoothStep(0.10f, 0.35f, alpha)*(1.0f - SmoothStep(0.35f, 0.80f, alpha));
				highlight = Saturate(highlight*0.85f + SmoothStep(0.45f, 0.70f, big)*0.35f);
				flow = Saturate(0.20f + 0.80f*detail);
			}else{
				cluster = PuffPeriodic(u, v, 2, 1, 101);
				big = PuffPeriodic(u, v, 3, 2, 131);
				sml = PuffPeriodic(u, v, 8, 4, 157);
				density = big*0.64f + sml*0.28f;
				density *= 0.65f + 0.45f*cluster;
				detail = ValueNoisePeriodic(u, v, 48, 733);
				density += (detail - 0.5f)*0.08f;
				alpha = SmoothStep(0.38f, 0.56f, density);
				// Soft feathering: erode only the low-alpha fringe.
				alpha *= 0.90f + 0.25f*detail;

				float height = big + sml*0.45f;
				mask = SmoothStep(0.20f, 0.78f, cluster*0.65f + big*0.35f);
				highlight = SmoothStep(0.10f, 0.28f, alpha)*(1.0f - SmoothStep(0.40f, 0.65f, alpha));
				highlight = Saturate(highlight*0.85f + SmoothStep(0.55f, 0.85f, height)*0.35f);
				flow = Saturate(0.20f + 0.80f*detail);
			}

			// D3DFMT_A8R8G8B8 stores bytes as B,G,R,A:
			// px[0]=B=flow, px[1]=G=highlight, px[2]=R=alpha, px[3]=A=mask.
			uint8 *px = pixels + (y*w + x)*4;
			px[0] = (uint8)(Saturate(flow)*255.0f + 0.5f);
			px[1] = (uint8)(Saturate(highlight)*255.0f + 0.5f);
			px[2] = (uint8)(Saturate(alpha)*255.0f + 0.5f);
			px[3] = (uint8)(Saturate(mask)*255.0f + 0.5f);
		}
	}
}

static IDirect3DTexture9 *
CreateCloudTexture(int w, int h, bool wisp)
{
	IDirect3DTexture9 *tex = nil;
	if(FAILED(d3ddevice->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nil))){
		Clouds3DLog("init: CreateTexture %dx%d failed", w, h);
		return nil;
	}
	D3DLOCKED_RECT lock;
	if(FAILED(tex->LockRect(0, &lock, nil, 0))){
		tex->Release();
		return nil;
	}
	uint8 *scratch = (uint8*)malloc(size_t(w)*h*4);
	if(scratch == nil){
		tex->UnlockRect(0);
		tex->Release();
		return nil;
	}
	BakeCloudSheet(scratch, w, h, wisp);
	if(getenv("REVC_CLOUD_DUMP")){
		FILE *dump = fopen(wisp ? "cloudtex_wisp.ppm" : "cloudtex_main.ppm", "wb");
		if(dump){
			fprintf(dump, "P6\n%d %d\n255\n", w, h);
			for(int y = 0; y < h; y++){
				for(int x = 0; x < w; x++){
					uint8 *p = scratch + (size_t(y)*w + x)*4;
					fputc(p[2], dump);	// alpha
					fputc(p[1], dump);	// shade
					fputc(p[3], dump);	// rim
				}
			}
			fclose(dump);
		}
	}
	for(int y = 0; y < h; y++)
		memcpy((uint8*)lock.pBits + y*lock.Pitch, scratch + size_t(y)*w*4, size_t(w)*4);
	free(scratch);
	tex->UnlockRect(0);
	return tex;
}

// ---------------------------------------------------------------------------
// Shaders

// Full-screen quad: clip-space position and the world ray through each corner.
static const char CLOUD3D_VS[] =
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

static const char CLOUD3D_PS[] =
	"struct PS_in {\n"
	"	float3 Ray : TEXCOORD0;\n"
	"};\n"
	"sampler2D cloudTex : register(s0);\n"
	"sampler2D wispTex  : register(s1);\n"
	"float4 camPosTime  : register(c20);\n"	// xyz camera, w time
	"float4 sunDirDay   : register(c21);\n"	// xyz light dir, w day factor
	"float4 skyTop      : register(c22);\n"
	"float4 skyMid      : register(c23);\n"
	"float4 skyHorizon  : register(c24);\n"
	"float4 cloudLit    : register(c25);\n"	// rgb lit, w coverage
	"float4 cloudShadow : register(c26);\n"	// rgb shadow, w rain
	"float4 cloudRim    : register(c27);\n"	// rgb rim, w rim strength
	"float4 sunColor    : register(c28);\n"	// rgb, w sun glow strength
	"float4 layerParams : register(c29);\n"	// three angular scales, flow speed
	"float4 miscParams  : register(c30);\n"	// three layer alphas, star intensity
	"float4 moonDir     : register(c31);\n"	// xyz, w moon intensity
	"float4 fogColor    : register(c32);\n"	// rgb, w haze strength
	"float4 windParams  : register(c33);\n"	// xy dir, z integrated travel, w time
	"float4 debugParams : register(c34);\n"
	"float4 extraParams : register(c35);\n"	// cloudiness, night, moon size, unused
	"float4 fillParams  : register(c36);\n"	// x: mirror pass, y: sea-body mix
	"float4 sunDirRaw   : register(c37);\n"	// xyz raw sun dir (unclamped), w sun glow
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
	"float3 skyGradient(float3 ray)\n"
	"{\n"
	"	float3 sky = lerp(skyHorizon.rgb, skyMid.rgb, smoothstep(0.0, 0.30, ray.z));\n"
	"	sky = lerp(sky, skyTop.rgb, smoothstep(0.24, 0.85, ray.z));\n"
	// Warm scattering around the sun, strongest at low elevation, plus a soft
	// horizon haze band.
	"	float sunFace = saturate(dot(ray, sunDirDay.xyz));\n"
	"	sky += sunColor.rgb*(pow(sunFace, 4.0)*0.12 + pow(sunFace, 32.0)*0.18)*(1.0 - 0.55*ray.z);\n"
	"	float haze = exp(-ray.z*18.0);\n"
	"	sky = lerp(sky, fogColor.rgb, haze*fogColor.w*0.40);\n"
	"	return sky;\n"
	"}\n"
	"float starField(float3 ray)\n"
	"{\n"
	"	float2 sp = ray.xy/(1.0 + ray.z);\n"
	"	float2 g = sp*170.0;\n"
	"	float2 id = floor(g);\n"
	"	float2 f = frac(g) - 0.5;\n"
	"	float h = hash21(id);\n"
	"	float2 off = (float2(hash21(id + float2(7.7, 1.3)), hash21(id + float2(13.1, 5.9))) - 0.5)*0.45;\n"
	"	float d = length(f - off);\n"
	"	float tw = 0.65 + 0.35*sin(windParams.w*2.7 + h*91.0);\n"
	"	float bright = step(0.982, h)*smoothstep(0.10, 0.0, d)*tw;\n"
	"	float2 g2 = sp*330.0;\n"
	"	float2 id2 = floor(g2);\n"
	"	float2 f2 = frac(g2) - 0.5;\n"
	"	float h2 = hash21(id2 + float2(3.3, 9.1));\n"
	"	float2 off2 = (float2(hash21(id2 + float2(2.1, 4.7)), hash21(id2 + float2(8.5, 6.3))) - 0.5)*0.40;\n"
	"	float bright2 = step(0.988, h2)*smoothstep(0.08, 0.0, length(f2 - off2))*0.55;\n"
	"	return bright + bright2;\n"
	"}\n"
	"float2 rot2(float2 p, float a)\n"
	"{\n"
	"	float c = cos(a), s = sin(a);\n"
	"	return float2(p.x*c - p.y*s, p.x*s + p.y*c);\n"
	"}\n"
	"static const float2 kLayerOffset[4] = { float2(0.13,-0.04), float2(-0.17,0.09), float2(0.23,-0.11), float2(-0.07,0.16) };\n"
	"static const float kLayerRot[4] = { 0.0, 0.35, -0.28, 0.55 };\n"
	"static const float kLayerSpeed[4] = { 0.55, 1.00, 1.45, 0.35 };\n"
	"static const float kLayerStretch[4] = { 0.60, 1.00, 1.00, 0.75 };\n"
	"static const float kLayerPhase[4] = { 0.0, 1.7, 3.1, 4.6 };\n"
	"static const float kLayerWisp[4] = { 1.0, 0.0, 0.0, 1.0 };\n"
	"static const float3 kLayerLit[4] = { float3(1.04,1.03,1.00), float3(1.00,1.00,1.00), float3(0.82,0.88,1.00), float3(0.90,0.95,1.05) };\n"
	"static const float3 kLayerShadow[4] = { float3(0.90,0.95,1.00), float3(1.00,1.00,1.00), float3(0.70,0.78,0.95), float3(0.75,0.82,1.00) };\n"
	"float4 cloudLayer(float3 ray, float2 dome, int layer, float scale, float alphaMul, float flowMul, float3 skyCol)\n"
	"{\n"
	"	float phase = kLayerPhase[layer];\n"
	"	float2 wdir = rot2(windParams.xy, kLayerRot[layer]);\n"
	"	float2 baseUV = dome*scale;\n"
	"	baseUV.y *= kLayerStretch[layer];\n"
	"	baseUV = rot2(baseUV, kLayerRot[layer]) + kLayerOffset[layer];\n"
	"	float t = windParams.w;\n"
	"	float2 drift = wdir*(windParams.z*kLayerSpeed[layer]*flowMul);\n"
	"	float wn = valueNoise((baseUV + drift)*2.7 + float2(t*0.014, -t*0.010) + phase*7.0) - 0.5;\n"
	"	float2 uv = baseUV + drift + float2(wn, wn*0.7)*0.028;\n"
	"	float2 uv2 = rot2(uv*1.13, 0.54) + float2(0.37, 0.71);\n"
	"	float4 a, b;\n"
	"	if(kLayerWisp[layer] > 0.5){\n"
	"		a = tex2D(wispTex, uv);\n"
	"		b = tex2D(wispTex, uv2);\n"
	"	}else{\n"
	"		a = tex2D(cloudTex, uv);\n"
	"		b = tex2D(cloudTex, uv2);\n"
	"	}\n"
	"	float density = max(a.r, b.r*0.72);\n"
	"	density = smoothstep(0.26, 0.46, density);\n"
	"	float mask = max(a.a, b.a*0.75);\n"
	"	density *= lerp(0.80, 1.0, smoothstep(0.10, 0.65, mask));\n"
	"	float flowVal = 0.45 + 0.55*(0.5 + 0.5*sin(t*0.075 + phase*6.283));\n"
	"	float detail = max(a.b, b.b*0.80);\n"
	"	float erode = saturate((detail - (1.0 - flowVal*1.1))/(flowVal*2.2 + 1e-4));\n"
	"	density *= lerp(0.70, 1.0, erode);\n"
	"	float2 lifeUV = dome*0.22 + wdir*(t*0.0035) + float2(phase*3.1, phase*5.7);\n"
	"	float life = valueNoise(lifeUV*1.2 + 11.3);\n"
	"	float born = smoothstep(0.22, 0.72, life);\n"
	"	float cluster = valueNoise(dome*0.42 + wdir*(t*0.0018) + phase*2.1);\n"
	"	float aggregate = smoothstep(0.28, 0.72, cluster);\n"
	"	float overcastK = smoothstep(0.25, 0.65, cloudShadow.w);\n"
	"	density *= lerp(0.60 + 0.40*born, 1.0, overcastK);\n"
	"	density *= lerp(0.70, 1.05, aggregate);\n"
	"	float localLife = valueNoise(dome*1.15 + wdir*(t*0.0020) + phase*3.7);\n"
	"	density *= lerp(0.80, 1.0, smoothstep(0.18, 0.70, localLife));\n"
	"	float cov = cloudLit.w;\n"
	"	float thresh = (0.36 - 0.40*cov) + (detail - 0.5)*0.16;\n"
	"	density = smoothstep(thresh, thresh + 0.20, density);\n"
	"	density *= smoothstep(0.03, 0.15, cov);\n"
	"	float litK = 0.88 + 0.12*smoothstep(0.15, 0.85, mask);\n"
	"	float3 col = lerp(cloudShadow.rgb*kLayerShadow[layer], cloudLit.rgb*kLayerLit[layer], litK);\n"
	"	col *= 0.95 + 0.05*smoothstep(0.10, 0.75, density);\n"
	"	float3 rimShadow = lerp(cloudShadow.rgb*kLayerShadow[layer], skyCol, 0.35)*0.90;\n"
	"	col = lerp(rimShadow, col, smoothstep(0.10, 0.32, density));\n"
	"	float edge = smoothstep(0.40, 0.58, density)*(1.0 - smoothstep(0.70, 0.90, density));\n"
	"	col = lerp(col, cloudLit.rgb*kLayerLit[layer], edge*0.35);\n"
	"	float highlightMask = max(a.g, b.g*0.75);\n"
	"	float viewLight = max(dot(ray, sunDirDay.xyz), dot(ray, moonDir.xyz)*moonDir.w);\n"
	"	float highlightAlpha = pow(saturate((viewLight - 0.55)/0.45), 3.0);\n"
	"	float silver = pow(saturate(dot(ray, sunDirDay.xyz)), 3.0);\n"
	"	float forward = pow(saturate(dot(ray, sunDirDay.xyz)), 8.0);\n"
	"	col += sunColor.rgb*(silver*edge*cloudRim.w*0.9 + highlightAlpha*highlightMask*1.6);\n"
	"	col += sunColor.rgb*forward*density*0.20;\n"
	"	float haze = 1.0 - smoothstep(0.0, 0.30, ray.z);\n"
	"	col = lerp(col, fogColor.rgb, haze*fogColor.w*0.10);\n"
	"	col = lerp(col, lerp(cloudShadow.rgb, cloudLit.rgb, 0.55), smoothstep(0.12, 0.55, cloudShadow.w)*0.65);\n"
	"	float outA = density*alphaMul*(1.0 - 0.04*haze);\n"
	// Non-sunny skies get a smoother, denser deck. Boost the alpha instead of
	// hard-thresholding: the baked sheet has fine holes that turn into
	// speckles when the silhouette is made fully opaque.
	"	float deckK = max(overcastK, smoothstep(0.45, 0.75, extraParams.x));\n"
	"	outA *= lerp(1.0, 1.45, deckK);\n"
	"	outA *= smoothstep(0.02, 0.20, density);\n"
	"	outA *= smoothstep(0.03, 0.15, cloudLit.w);\n"
	"	outA *= smoothstep(0.0, 0.12, ray.z);\n"
	"	return float4(col, saturate(outA));\n"
	"}\n"
	"float4 main(PS_in i) : COLOR\n"
	"{\n"
	"	float3 ray = normalize(i.Ray);\n"
	// Full-screen background. At z=0 the fill must match the sky's horizon,
	// including the cloud/overcast composite, otherwise a bright cloud deck
	// ends in a hard background-colour strip; below that it fades to the
	// far-sea colour. The mirror pass keeps the horizon colour, which is what
	// the water reflects at grazing angles.
	"	if(ray.z <= 0.0){\n"
	"		float2 hdir = ray.xy;\n"
	"		hdir /= max(length(hdir), 1e-4);\n"
	"		float3 rayH = float3(hdir, 0.0);\n"
	"		float2 domeH = rayH.xy;\n"
	"		float3 hz = skyGradient(rayH);\n"
	"		float3 horizonCol = hz;\n"
	"		float overcastH = smoothstep(0.25, 0.65, cloudShadow.w);\n"
	"		float veilH = 0.65 + 0.35*valueNoise(domeH*0.9 + windParams.xy*(windParams.w*0.001));\n"
	"		horizonCol = lerp(horizonCol, lerp(cloudShadow.rgb, cloudLit.rgb, 0.45), overcastH*veilH*0.85);\n"
	"		float3 seaFill = fillParams.yzw;\n"
	"		float k = smoothstep(0.0, 0.10, -ray.z);\n"
	"		float3 col = lerp(lerp(horizonCol, seaFill, k), horizonCol, fillParams.x);\n"
	"		return float4(col, 1.0);\n"
	"	}\n"
	"	float2 dome = ray.xy/(1.0 + ray.z);\n"

	"	float3 skyBase = skyGradient(ray);\n"
	"	float3 col = skyBase;\n"
	// Night sky: moon disk with craters, halo, and a star field.
	"	col += starField(ray)*miscParams.w*extraParams.y;\n"
	"	float md = saturate(dot(ray, moonDir.xyz));\n"
	"	float moonDisk = smoothstep(extraParams.z, extraParams.z + 0.00022, md);\n"
	"	float moonTex = 0.90 + 0.10*valueNoise(dome*520.0 + float2(3.1, 7.7));\n"
	"	float moonGlow = pow(md, 120.0)*0.35 + pow(md, 8.0)*0.035;\n"
	"	col += float3(0.72, 0.88, 1.00)*(moonDisk*moonTex*1.25 + moonGlow)*moonDir.w;\n"
	// Sun halo plus the stylised hard disk. The disk must be composited before
	// the cloud layers so cloud alpha can occlude it; CCoronas no longer draws
	// a sun while this pass is active.
	"	float sd = saturate(dot(ray, sunDirDay.xyz));\n"
	"	col += sunColor.rgb*(pow(sd, 10.0)*0.10 + pow(sd, 160.0)*0.45)*sunColor.w;\n"
	"	float sdRaw = saturate(dot(ray, sunDirRaw.xyz));\n"
	"	float sunDisk = smoothstep(0.99930, 0.99975, sdRaw);\n"
	"	float sunUp = smoothstep(-0.02, 0.02, sunDirRaw.z);\n"
	"	float3 sunBody = lerp(float3(1.00, 0.86, 0.58), float3(1.00, 1.00, 0.98), smoothstep(0.05, 0.55, sunDirRaw.z));\n"
	"	sunBody = lerp(sunBody, sunColor.rgb*1.25, 0.25);\n"
	"	col = lerp(col, sunBody, sunDisk*sunUp);\n"

	"	float frag = layerParams.w;\n"
	"	float4 c0 = cloudLayer(ray, dome, 0, layerParams.x*frag, miscParams.x, 0.55, skyBase);\n"
	"	float4 c1 = cloudLayer(ray, dome, 1, layerParams.y*frag, miscParams.y, 1.00, skyBase);\n"
	"	float4 c2 = cloudLayer(ray, dome, 2, layerParams.z*frag, miscParams.z, 1.65, skyBase);\n"
	"	col = lerp(col, c0.rgb, c0.a);\n"
	"	col = lerp(col, c1.rgb, c1.a);\n"
	"	col = lerp(col, c2.rgb, c2.a);\n"
	// Rain closes the remaining gaps with a soft overcast veil, so the whole
	// dome is covered even where the cloud texture has gaps.
	"	float overcast = smoothstep(0.25, 0.65, cloudShadow.w);\n"
	"	float veil = 0.65 + 0.35*valueNoise(dome*0.9 + windParams.xy*(windParams.w*0.001));\n"
	"	col = lerp(col, lerp(cloudShadow.rgb, cloudLit.rgb, 0.45), overcast*veil*0.85);\n"
	"	if(debugParams.x > 0.5){\n"
	"		if(debugParams.x > 7.5) return float4(1.0, 0.0, 0.0, 1.0);\n"
	"		if(debugParams.x > 4.5) return float4(cloudLit.r, cloudShadow.g, skyTop.b, 1.0);\n"
	"		if(debugParams.x < 1.5) return float4(c1.a, c1.a, c1.a, 1.0);\n"
	"		if(debugParams.x < 2.5) return float4(c1.rgb, 1.0);\n"
	"		if(debugParams.x < 3.5) return tex2D(cloudTex, dome*2.0 + 0.5);\n"
	"		return float4(c0.a, c1.a, c2.a, 1.0);\n"
	"	}\n"
	"	return float4(col, 1.0);\n"
	"}\n";

// ---------------------------------------------------------------------------
// Frame constants

static void
UpdateCloudMotion(void)
{
	double now = NowSeconds();
	double dt = ms_motionLastTime > 0.0 ? clamp(now - ms_motionLastTime, 0.0, 0.10) : 0.0;
	ms_motionLastTime = now;
	if(CTimer::GetIsPaused())
		return;
	ms_elapsed += dt;
	// Integrate velocity; multiplying the current wind by saved game time rewinds the UVs.
	ms_windTravel += dt*(0.0012 + 0.0048*clamp(CWeather::WindClipped, 0.0f, 1.0f));
	ms_time = float(ms_elapsed);
}

static void
UpdateFrameConstants(void)
{
	uint32 frame = CTimer::GetFrameCounter();
	if(frame == ms_nFrame)
		return;
	ms_nFrame = frame;

	UpdateCloudMotion();
	ms_wind = clamp(CWeather::WindClipped, 0.0f, 1.0f);
	ms_rain = clamp(CWeather::Rain, 0.0f, 1.0f);

	CVector sun = CTimeCycle::GetSunDirection();
	float rawSunZ = sun.z;
	if(sun.z < 0.05f){
		sun.z = 0.05f;
		sun.Normalise();
	}
	ms_sunDir[0] = sun.x;
	ms_sunDir[1] = sun.y;
	ms_sunDir[2] = sun.z;

	// Moon sits opposite the sun, lifted above the horizon so the night sky
	// always has a visible celestial body.
	CVector sunNow = CTimeCycle::GetSunDirection();
	ms_sunDirRaw[0] = sunNow.x;
	ms_sunDirRaw[1] = sunNow.y;
	ms_sunDirRaw[2] = sunNow.z;
	CVector moon;
	moon.x = -sunNow.x;
	moon.y = -sunNow.y;
	moon.z = -sunNow.z;
	moon.z = moon.z > 0.25f ? moon.z : 0.25f;
	moon.Normalise();
	ms_moonDir[0] = moon.x; ms_moonDir[1] = moon.y; ms_moonDir[2] = moon.z;

	float day = clamp(rawSunZ*2.6f + 0.35f, 0.0f, 1.0f);
	float night = clamp(1.0f - (rawSunZ + 0.06f)*2.4f, 0.0f, 1.0f);
	float lowSun = clamp(1.0f - rawSunZ/0.30f, 0.0f, 1.0f) *
	               clamp((rawSunZ + 0.22f)/0.50f, 0.0f, 1.0f);
	lowSun = clamp(lowSun*1.8f, 0.0f, 1.0f);
	ms_day = day;
	ms_moonI = night;
	ms_starI = night*(1.0f - clamp(CWeather::Rain, 0.0f, 1.0f)*0.85f)*
	           (1.0f - clamp(CWeather::Foggyness, 0.0f, 1.0f)*0.5f);
	ms_sunGlow = clamp(rawSunZ*3.0f + 0.25f, 0.0f, 1.0f);

	// Timecycle is the ground truth for the world lighting; the curated
	// palettes give the painted look and are mixed against it so the sky does
	// not drift away from the fog/lights of the scene.
	float tcTopR = CTimeCycle::GetSkyTopRed()/255.0f;
	float tcTopG = CTimeCycle::GetSkyTopGreen()/255.0f;
	float tcTopB = CTimeCycle::GetSkyTopBlue()/255.0f;
	float tcBotR = CTimeCycle::GetSkyBottomRed()/255.0f;
	float tcBotG = CTimeCycle::GetSkyBottomGreen()/255.0f;
	float tcBotB = CTimeCycle::GetSkyBottomBlue()/255.0f;

	float topR = 0.16f, topG = 0.44f, topB = 0.82f;
	float midR = 0.32f, midG = 0.63f, midB = 0.93f;
	float horR = 0.70f, horG = 0.86f, horB = 1.00f;

	// Sunset: deep indigo zenith, pink mids, peach horizon.
	topR = Mix(topR, 0.16f, lowSun); topG = Mix(topG, 0.18f, lowSun); topB = Mix(topB, 0.42f, lowSun);
	midR = Mix(midR, 0.55f, lowSun); midG = Mix(midG, 0.34f, lowSun); midB = Mix(midB, 0.48f, lowSun);
	horR = Mix(horR, 1.00f, lowSun); horG = Mix(horG, 0.60f, lowSun); horB = Mix(horB, 0.36f, lowSun);
	// Night: near-black blue with a lighter horizon.
	topR = Mix(topR, 0.015f, night); topG = Mix(topG, 0.030f, night); topB = Mix(topB, 0.100f, night);
	midR = Mix(midR, 0.030f, night); midG = Mix(midG, 0.100f, night); midB = Mix(midB, 0.260f, night);
	horR = Mix(horR, 0.080f, night); horG = Mix(horG, 0.180f, night); horB = Mix(horB, 0.360f, night);
	// Rainy/foggy weather pulls the sky toward timecycle.
	float grayMix = clamp(ms_rain*1.3f + CWeather::Foggyness*0.45f, 0.0f, 1.0f);
	topR = Mix(topR, tcTopR, grayMix*0.80f); topG = Mix(topG, tcTopG, grayMix*0.80f); topB = Mix(topB, tcTopB, grayMix*0.80f);
	midR = Mix(midR, (tcTopR + tcBotR)*0.5f, grayMix*0.80f);
	midG = Mix(midG, (tcTopG + tcBotG)*0.5f, grayMix*0.80f);
	midB = Mix(midB, (tcTopB + tcBotB)*0.5f, grayMix*0.80f);
	horR = Mix(horR, tcBotR, grayMix*0.80f); horG = Mix(horG, tcBotG, grayMix*0.80f); horB = Mix(horB, tcBotB, grayMix*0.80f);

	// Clouds: warm off-white lit side, cool blue-lavender shadow, bright rim.
	float litR = 1.00f, litG = 0.985f, litB = 0.95f;
	float shR = 0.40f, shG = 0.52f, shB = 0.74f;
	float rimR = 1.00f, rimG = 1.00f, rimB = 0.98f;
	// Sunset
	litR = Mix(litR, 1.00f, lowSun); litG = Mix(litG, 0.76f, lowSun); litB = Mix(litB, 0.56f, lowSun);
	shR = Mix(shR, 0.48f, lowSun); shG = Mix(shG, 0.40f, lowSun); shB = Mix(shB, 0.62f, lowSun);
	rimR = Mix(rimR, 1.00f, lowSun); rimG = Mix(rimG, 0.86f, lowSun); rimB = Mix(rimB, 0.62f, lowSun);
	// Night
	litR = Mix(litR, 0.20f, night); litG = Mix(litG, 0.26f, night); litB = Mix(litB, 0.40f, night);
	shR = Mix(shR, 0.04f, night); shG = Mix(shG, 0.06f, night); shB = Mix(shB, 0.12f, night);
	rimR = Mix(rimR, 0.55f, night); rimG = Mix(rimG, 0.68f, night); rimB = Mix(rimB, 0.88f, night);
	// Rain
	float rainMix = ms_rain*0.72f;
	litR = Mix(litR, 0.58f, rainMix); litG = Mix(litG, 0.60f, rainMix); litB = Mix(litB, 0.62f, rainMix);
	shR = Mix(shR, 0.36f, rainMix); shG = Mix(shG, 0.38f, rainMix); shB = Mix(shB, 0.42f, rainMix);
	rimR = Mix(rimR, 0.50f, rainMix); rimG = Mix(rimG, 0.52f, rainMix); rimB = Mix(rimB, 0.56f, rainMix);

	// Forced weather (test hooks) must win over the old hour's type; otherwise
	// a forced SUNNY right after EXTRA_SUNNY would keep the clear-sky palette.
	int w = CWeather::ForcedWeatherType >= 0 ? CWeather::ForcedWeatherType : CWeather::NewWeatherType;
	bool extraSunny = w == WEATHER_EXTRA_SUNNY;
	bool cloudyW = w == WEATHER_CLOUDY || w == WEATHER_FOGGY;
	bool rainyW = ms_rain > 0.05f || w == WEATHER_RAINY || w == WEATHER_HURRICANE;
	float cloudiness = clamp(CWeather::CloudCoverage, 0.0f, 1.0f);
	float coverage;
	if(extraSunny)
		coverage = 0.02f + 0.20f*cloudiness;
	else if(rainyW)
		coverage = 0.75f + 0.25f*ms_rain;
	else if(cloudyW)
		coverage = 0.80f + 0.20f*cloudiness;
	else
		coverage = 0.28f + 0.20f*cloudiness;	// sunny: big cumulus
	ms_coverage = clamp(coverage, 0.0f, 1.0f);
	ms_cloudiness = cloudiness;
	ms_wispAlpha = extraSunny ? 0.04f : (cloudyW ? 0.05f : (rainyW ? 0.05f : 0.06f));
	ms_layerNear = extraSunny ? 0.05f : (cloudyW ? 0.50f : (rainyW ? 0.60f : 0.20f));

	float sunR = CTimeCycle::GetSunCoreRed()/255.0f;
	float sunG = CTimeCycle::GetSunCoreGreen()/255.0f;
	float sunB = CTimeCycle::GetSunCoreBlue()/255.0f;
	float sunBoost = 0.55f + 0.65f*day;
	sunR *= sunBoost; sunG *= sunBoost; sunB *= sunBoost;
	if(night > 0.6f){ sunR = 0.55f; sunG = 0.68f; sunB = 0.90f; }

	ms_skyTop[0] = topR; ms_skyTop[1] = topG; ms_skyTop[2] = topB;
	ms_skyMid[0] = midR; ms_skyMid[1] = midG; ms_skyMid[2] = midB;
	ms_skyHorizon[0] = horR; ms_skyHorizon[1] = horG; ms_skyHorizon[2] = horB;
	ms_cloudLit[0] = litR; ms_cloudLit[1] = litG; ms_cloudLit[2] = litB;
	ms_cloudShadow[0] = shR; ms_cloudShadow[1] = shG; ms_cloudShadow[2] = shB;
	ms_cloudRim[0] = rimR; ms_cloudRim[1] = rimG; ms_cloudRim[2] = rimB;
	ms_sunColor[0] = sunR; ms_sunColor[1] = sunG; ms_sunColor[2] = sunB;
	ms_fog[0] = CTimeCycle::GetFogRed()/255.0f;
	ms_fog[1] = CTimeCycle::GetFogGreen()/255.0f;
	ms_fog[2] = CTimeCycle::GetFogBlue()/255.0f;
	ms_rimStrength = 0.12f + 0.10f*day;
}

static bool
EnsureReady(void)
{
	if(ms_bDisabled)
		return false;
	if(ms_bReady)
		return true;
	if(ms_bFailed)
		return false;
	if(d3ddevice == nil)
		return false;

	if(!ms_bCheckedCommandLine){
		ms_bCheckedCommandLine = true;
		const char *cl = GetCommandLineA();
		if(cl && strstr(cl, "-noclouds3d")){
			ms_bDisabled = true;
			Clouds3DLog("disabled by -noclouds3d");
			return false;
		}
		const char *wind = getenv("REVC_CLOUD_WIND_DIR");
		if(wind && *wind){
			float deg = (float)atof(wind)*3.14159265f/180.0f;
			ms_windDir[0] = cosf(deg);
			ms_windDir[1] = sinf(deg);
		}
		const char *dbg = getenv("REVC_CLOUD_DEBUG");
		if(dbg && *dbg)
			ms_debug = (float)atof(dbg);
	}

	if(ms_pVS == nil || ms_pPS == nil){
		ms_pVS = CompileShader(CLOUD3D_VS, "vs_3_0", true);
		ms_pPS = CompileShader(CLOUD3D_PS, "ps_3_0", false);
	}
	if(ms_pVS == nil || ms_pPS == nil){
		ms_bFailed = true;
		Clouds3DLog("init: shader compile failed vs=%d ps=%d", ms_pVS ? 1 : 0, ms_pPS ? 1 : 0);
		return false;
	}

	if(ms_pDecl == nil){
		static const D3DVERTEXELEMENT9 decl[] = {
			{ 0,  0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
			{ 0, 16, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
			D3DDECL_END()
		};
		if(FAILED(d3ddevice->CreateVertexDeclaration(decl, &ms_pDecl))){
			ms_bFailed = true;
			Clouds3DLog("init: vertex declaration rejected");
			return false;
		}
	}
	if(ms_pVB == nil){
		if(FAILED(d3ddevice->CreateVertexBuffer(4*28, D3DUSAGE_WRITEONLY, 0,
				D3DPOOL_MANAGED, &ms_pVB, nil))){
			ms_bFailed = true;
			Clouds3DLog("init: sky quad vertex buffer failed");
			return false;
		}
	}

	if(ms_pCloudTex == nil || ms_pWispTex == nil){
		double t0 = NowSeconds();
		ms_pCloudTex = CreateCloudTexture(ms_texW, ms_texH, false);
		ms_pWispTex = CreateCloudTexture(ms_texW/2, ms_texH/2, true);
		double dt = NowSeconds() - t0;
		Clouds3DLog("init: baked cloud sheets %dx%d + %dx%d in %.2fs",
			ms_texW, ms_texH, ms_texW/2, ms_texH/2, dt);
		if(ms_pCloudTex == nil || ms_pWispTex == nil){
			ms_bFailed = true;
			Clouds3DLog("init: cloud texture bake failed");
			return false;
		}
	}

	ms_bReady = true;
	Clouds3DLog("init: SoStylized-style layered sky active (dome pass, baked clouds)");
	return true;
}

// ---------------------------------------------------------------------------
// Draw

static bool
DrawCloudQuad(rw::Camera *cam)
{
	if(!EnsureReady() || cam == nil)
		return false;
	rw::Frame *frame = cam->getFrame();
	if(frame == nil)
		return false;
	const RwV2d *vw = RwCameraGetViewWindow(cam);
	if(vw == nil)
		return false;

	UpdateFrameConstants();

	// The camera frame can have a parent (the game attaches it under a world
	// frame); frame->matrix is then local and its basis/position are not world
	// space. Using it made the whole dome rotate with an extra transform. The
	// LTM is the composed world matrix.
	rw::Matrix *ltm = frame->getLTM();
	if(ltm == nil)
		return false;
	const rw::Matrix &m = *ltm;

	// The RW camera frame in this build does not carry a usable world basis for
	// the main camera (its up axis comes out as -Z and its position is local),
	// which made the sky rotate with an extra transform. Use the game camera's
	// world basis for the main pass; the mirror camera keeps its own frame.
	//
	// GTA stores the matrix "right" column as the left vector (Camera.cpp:547);
	// a clip-space quad's NDC -1 is screen left, so the ray basis needs the true
	// world right, i.e. CrossProduct(fwd, up), not the stored right.
	bool mainCam = (cam == Scene.camera);
	CVector camUp, camFwd, camPos;
	if(mainCam){
		camUp = TheCamera.GetUp();
		camFwd = TheCamera.GetForward();
		camPos = TheCamera.GetPosition();
	}else{
		camUp = CVector(m.up.x, m.up.y, m.up.z);
		camFwd = CVector(m.at.x, m.at.y, m.at.z);
		camPos = CVector(m.pos.x, m.pos.y, m.pos.z);
	}
	// The mirror camera is built by negating the z of up/at, so
	// CrossProduct(fwd, up) points to the mirrored left. A horizontal
	// reflection only flips y; the reflection must share the main image's
	// screen x, so reverse the cross order for the mirror pass.
	CVector camRight = mainCam ? CrossProduct(camFwd, camUp) : CrossProduct(camUp, camFwd);
	camRight.Normalise();
	struct SCloudVertex { float pos[4]; float ray[3]; };
	static const float ndc[4][2] = { {-1.0f, -1.0f}, {1.0f, -1.0f}, {-1.0f, 1.0f}, {1.0f, 1.0f} };
	SCloudVertex *v = nil;
	if(FAILED(ms_pVB->Lock(0, 4*sizeof(SCloudVertex), (void**)&v, 0)))
		return false;
	for(int i = 0; i < 4; i++){
		float x = ndc[i][0]*vw->x;
		float y = ndc[i][1]*vw->y;
		v[i].pos[0] = ndc[i][0];
		v[i].pos[1] = ndc[i][1];
		v[i].pos[2] = 1.0f;
		v[i].pos[3] = 1.0f;
		v[i].ray[0] = camRight.x*x + camUp.x*y + camFwd.x;
		v[i].ray[1] = camRight.y*x + camUp.y*y + camFwd.y;
		v[i].ray[2] = camRight.z*x + camUp.z*y + camFwd.z;
	}
	ms_pVB->Unlock();

	float cCam[4] = { camPos.x, camPos.y, camPos.z, ms_time };
	float cSun[4] = { ms_sunDir[0], ms_sunDir[1], ms_sunDir[2], ms_day };
	float cSkyTop[4] = { ms_skyTop[0], ms_skyTop[1], ms_skyTop[2], 1.0f };
	float cSkyMid[4] = { ms_skyMid[0], ms_skyMid[1], ms_skyMid[2], 1.0f };
	float cSkyHorizon[4] = { ms_skyHorizon[0], ms_skyHorizon[1], ms_skyHorizon[2], 1.0f };
	float cLit[4] = { ms_cloudLit[0], ms_cloudLit[1], ms_cloudLit[2], ms_coverage };
	float cShadow[4] = { ms_cloudShadow[0], ms_cloudShadow[1], ms_cloudShadow[2], ms_rain };
	float cRim[4] = { ms_cloudRim[0], ms_cloudRim[1], ms_cloudRim[2], ms_rimStrength };
	float cSunCol[4] = { ms_sunColor[0], ms_sunColor[1], ms_sunColor[2], ms_sunGlow };
	float cLayer[4] = { 0.95f, 1.65f, 2.25f, 0.95f };
	float cMisc[4] = { ms_wispAlpha, 1.0f, ms_layerNear, ms_starI };
	float cMoon[4] = { ms_moonDir[0], ms_moonDir[1], ms_moonDir[2], ms_moonI };
	float cFog[4] = { ms_fog[0], ms_fog[1], ms_fog[2], clamp(CWeather::Foggyness + ms_rain*0.5f, 0.0f, 1.0f) };
	float cWind[4] = { ms_windDir[0], ms_windDir[1], float(ms_windTravel), ms_time };
	float cDebug[4] = { ms_debug, 0.0f, 0.0f, 0.0f };
	float cExtra[4] = { ms_cloudiness, 1.0f, 0.99955f, 0.0f };
	float cFill[4];
	cFill[0] = mainCam ? 0.0f : 1.0f;
	{
		static const float deepNight[3] = { 0.002f, 0.006f, 0.020f };
		static const float deepDay[3] = { 0.012f, 0.060f, 0.220f };
		static const float bodyNight[3] = { 0.018f, 0.034f, 0.046f };
		static const float bodyDay[3] = { 0.055f, 0.460f, 0.370f };
		float day = clamp(ms_day, 0.0f, 1.0f);
		float rainK = clamp((ms_rain - 0.05f)/0.30f, 0.0f, 1.0f);
		float seaMix = (0.32f - 0.17f*day)*Mix(1.0f, 0.7f, rainK);
		for(int i = 0; i < 3; i++){
			float deep = Mix(deepNight[i], deepDay[i], day);
			float bodyTint = Mix(bodyNight[i], bodyDay[i], day);
			float body = Mix(deep, bodyTint, rainK);
			cFill[1 + i] = Mix(ms_fog[i], body, seaMix);
		}
		// Overcast water absorbs red first; without this the fill reads as a
		// bright strip against the green/grey far surface.
		float overcastK = Max(rainK, SmoothStep(0.45f, 0.95f, ms_coverage));
		if(overcastK > 0.0f){
			cFill[1] *= Mix(1.0f, 0.85f, overcastK);
			cFill[2] *= Mix(1.0f, 0.95f, overcastK);
		}
	}
	float cSunRaw[4] = { ms_sunDirRaw[0], ms_sunDirRaw[1], ms_sunDirRaw[2], 1.0f };


	// librw queues states; flush before the raw overrides so the saved device
	// values are real and the restore leaves cache and device in sync.
	rw::d3d::flushCache();

	DWORD oldZEn, oldZWr, oldCull, oldBlend, oldSrc, oldDest, oldAT;
	d3ddevice->GetRenderState(D3DRS_ZENABLE, &oldZEn);
	d3ddevice->GetRenderState(D3DRS_ZWRITEENABLE, &oldZWr);
	d3ddevice->GetRenderState(D3DRS_CULLMODE, &oldCull);
	d3ddevice->GetRenderState(D3DRS_ALPHABLENDENABLE, &oldBlend);
	d3ddevice->GetRenderState(D3DRS_SRCBLEND, &oldSrc);
	d3ddevice->GetRenderState(D3DRS_DESTBLEND, &oldDest);
	d3ddevice->GetRenderState(D3DRS_ALPHATESTENABLE, &oldAT);
	float oldConst[18][4];
	for(int i = 0; i < 18; i++)
		d3ddevice->GetPixelShaderConstantF(20 + i, oldConst[i], 1);

	IDirect3DBaseTexture9 *oldTex0 = nil, *oldTex1 = nil;
	d3ddevice->GetTexture(0, &oldTex0);
	d3ddevice->GetTexture(1, &oldTex1);
	DWORD osu0, osv0, omin0, omag0, omip0;
	DWORD osu1, osv1, omin1, omag1, omip1;
	d3ddevice->GetSamplerState(0, D3DSAMP_ADDRESSU, &osu0);
	d3ddevice->GetSamplerState(0, D3DSAMP_ADDRESSV, &osv0);
	d3ddevice->GetSamplerState(0, D3DSAMP_MINFILTER, &omin0);
	d3ddevice->GetSamplerState(0, D3DSAMP_MAGFILTER, &omag0);
	d3ddevice->GetSamplerState(0, D3DSAMP_MIPFILTER, &omip0);
	d3ddevice->GetSamplerState(1, D3DSAMP_ADDRESSU, &osu1);
	d3ddevice->GetSamplerState(1, D3DSAMP_ADDRESSV, &osv1);
	d3ddevice->GetSamplerState(1, D3DSAMP_MINFILTER, &omin1);
	d3ddevice->GetSamplerState(1, D3DSAMP_MAGFILTER, &omag1);
	d3ddevice->GetSamplerState(1, D3DSAMP_MIPFILTER, &omip1);

	d3ddevice->SetRenderState(D3DRS_ZENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
	d3ddevice->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
	d3ddevice->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);

	d3ddevice->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
	d3ddevice->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
	d3ddevice->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
	d3ddevice->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
	d3ddevice->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	d3ddevice->SetSamplerState(1, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
	d3ddevice->SetSamplerState(1, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
	d3ddevice->SetSamplerState(1, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
	d3ddevice->SetSamplerState(1, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
	d3ddevice->SetSamplerState(1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	d3ddevice->SetTexture(0, ms_pCloudTex);
	d3ddevice->SetTexture(1, ms_pWispTex);

	{
		static uint32 s_lastLogMain, s_lastLogMirror;
		uint32 &lastLog = mainCam ? s_lastLogMain : s_lastLogMirror;
		uint32 now = CTimer::GetTimeInMilliseconds();
		if(now - lastLog > 2000){
			lastLog = now;
			Clouds3DLog("cam main=%d at=(%.2f %.2f %.2f) up=(%.2f %.2f %.2f) pos=(%.2f %.2f %.2f) framePos=(%.2f %.2f %.2f)",
				mainCam ? 1 : 0,
				camFwd.x, camFwd.y, camFwd.z,
				camUp.x, camUp.y, camUp.z,
				camPos.x, camPos.y, camPos.z,
				m.pos.x, m.pos.y, m.pos.z);
		}
	}
	rw::d3d::setVertexShader(ms_pVS);
	rw::d3d::setPixelShader(ms_pPS);
	rw::d3d::setVertexDeclaration(ms_pDecl);
	d3ddevice->SetPixelShaderConstantF(20, cCam, 1);
	d3ddevice->SetPixelShaderConstantF(21, cSun, 1);
	d3ddevice->SetPixelShaderConstantF(22, cSkyTop, 1);
	d3ddevice->SetPixelShaderConstantF(23, cSkyMid, 1);
	d3ddevice->SetPixelShaderConstantF(24, cSkyHorizon, 1);
	d3ddevice->SetPixelShaderConstantF(25, cLit, 1);
	d3ddevice->SetPixelShaderConstantF(26, cShadow, 1);
	d3ddevice->SetPixelShaderConstantF(27, cRim, 1);
	d3ddevice->SetPixelShaderConstantF(28, cSunCol, 1);
	d3ddevice->SetPixelShaderConstantF(29, cLayer, 1);
	d3ddevice->SetPixelShaderConstantF(30, cMisc, 1);
	d3ddevice->SetPixelShaderConstantF(31, cMoon, 1);
	d3ddevice->SetPixelShaderConstantF(32, cFog, 1);
	d3ddevice->SetPixelShaderConstantF(33, cWind, 1);
	d3ddevice->SetPixelShaderConstantF(34, cDebug, 1);
	d3ddevice->SetPixelShaderConstantF(35, cExtra, 1);
	d3ddevice->SetPixelShaderConstantF(36, cFill, 1);
	d3ddevice->SetPixelShaderConstantF(37, cSunRaw, 1);
	rw::d3d::setStreamSource(0, ms_pVB, 0, sizeof(SCloudVertex));
	d3ddevice->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);

	rw::d3d::setVertexShader(nil);
	rw::d3d::setPixelShader(nil);
	rw::d3d::setVertexDeclaration(nil);
	d3ddevice->SetTexture(0, oldTex0);
	d3ddevice->SetTexture(1, oldTex1);
	if(oldTex0) oldTex0->Release();
	if(oldTex1) oldTex1->Release();
	d3ddevice->SetSamplerState(0, D3DSAMP_ADDRESSU, osu0);
	d3ddevice->SetSamplerState(0, D3DSAMP_ADDRESSV, osv0);
	d3ddevice->SetSamplerState(0, D3DSAMP_MINFILTER, omin0);
	d3ddevice->SetSamplerState(0, D3DSAMP_MAGFILTER, omag0);
	d3ddevice->SetSamplerState(0, D3DSAMP_MIPFILTER, omip0);
	d3ddevice->SetSamplerState(1, D3DSAMP_ADDRESSU, osu1);
	d3ddevice->SetSamplerState(1, D3DSAMP_ADDRESSV, osv1);
	d3ddevice->SetSamplerState(1, D3DSAMP_MINFILTER, omin1);
	d3ddevice->SetSamplerState(1, D3DSAMP_MAGFILTER, omag1);
	d3ddevice->SetSamplerState(1, D3DSAMP_MIPFILTER, omip1);
	for(int i = 0; i < 18; i++)
		d3ddevice->SetPixelShaderConstantF(20 + i, oldConst[i], 1);
	d3ddevice->SetRenderState(D3DRS_ZENABLE, oldZEn);
	d3ddevice->SetRenderState(D3DRS_ZWRITEENABLE, oldZWr);
	d3ddevice->SetRenderState(D3DRS_CULLMODE, oldCull);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, oldBlend);
	d3ddevice->SetRenderState(D3DRS_SRCBLEND, oldSrc);
	d3ddevice->SetRenderState(D3DRS_DESTBLEND, oldDest);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, oldAT);
	return true;
}

static bool
RenderTimed(rw::Camera *cam)
{
	double t0 = NowSeconds();
	if(!DrawCloudQuad(cam))
		return false;
	double dt = (NowSeconds() - t0)*1000.0;
	ms_drawMs = dt;
	if(dt > ms_drawMsMax)
		ms_drawMsMax = dt;
	ms_nDraws++;

	uint32 now = CTimer::GetTimeInMilliseconds();
	if(now >= ms_nNextLog){
		ms_nNextLog = now + 5000;
		Clouds3DLog("t=%02d:%02d draws=%u ms=%.2f max=%.2f cov=%.2f rain=%.2f day=%.2f night=%.2f anim=%.3f travel=%.6f wind=%.3f",
			CClock::GetHours(), CClock::GetMinutes(), ms_nDraws,
			ms_drawMs, ms_drawMsMax, ms_coverage, ms_rain, ms_day, ms_moonI,
			ms_elapsed, ms_windTravel, ms_wind);
		ms_nDraws = 0;
		ms_drawMsMax = 0.0;
	}
	return true;
}

void
Clouds3D::Init(void)
{
	EnsureReady();
}

bool
Clouds3D::IsActive(void)
{
	return ms_bReady;
}

bool
Clouds3D::IsDisabled(void)
{
	return ms_bDisabled;
}

bool
Clouds3D::RenderForCamera(rw::Camera *cam)
{
	return RenderTimed(cam);
}

bool
Clouds3D::Render(void)
{
	if(!RenderTimed(Scene.camera))
		return false;

	CVector sun = CTimeCycle::GetSunDirection();
	if((ms_coverage > 0.74f || ms_rain > 0.30f) && sun.z > -0.08f)
		CCoronas::SunBlockedByClouds = true;
	return true;
}

void
Clouds3D::Shutdown(void)
{
	if(ms_pVB){ ms_pVB->Release(); ms_pVB = nil; }
	if(ms_pDecl){ ms_pDecl->Release(); ms_pDecl = nil; }
	if(ms_pCloudTex){ ms_pCloudTex->Release(); ms_pCloudTex = nil; }
	if(ms_pWispTex){ ms_pWispTex->Release(); ms_pWispTex = nil; }
	if(ms_pVS){ rw::d3d::destroyVertexShader(ms_pVS); ms_pVS = nil; }
	if(ms_pPS){ rw::d3d::destroyPixelShader(ms_pPS); ms_pPS = nil; }
	ms_bReady = false;
	ms_bFailed = false;
	ms_bCheckedCommandLine = false;
	ms_nFrame = 0;
	ms_motionLastTime = 0.0;
	ms_elapsed = 0.0;
	ms_windTravel = 0.0;
	ms_time = 0.0f;
}

#endif
