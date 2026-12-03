// Instanced D3D9 renderer for the baked crowd. See Crowd3D.h.
//
// Things that are easy to get wrong here and are deliberate below:
//   * The VAT lives in vertex sampler 0, which on D3D9 is texture stage
//     D3DVERTEXTEXTURESAMPLER0 (256+1), not stage 0. Stage 0 is the material.
//   * SetStreamSourceFreq has no librw wrapper, so it is called on the raw
//     device and MUST be reset to 1 before returning, otherwise every later
//     librw draw inherits the instancing divisor.
//   * The per-instance matrix is three complete rows, M0=(right,px),
//     M1=(forward,py), M2=(up,pz). The VS expands p*M explicitly instead of
//     building a float4x4, because the constant packing made it far too easy
//     to put the translation in the w row and wreck the perspective divide.

#if defined(_WIN32) && defined(RW_D3D9)
#include <windows.h>
#include <d3d9.h>
#endif

#include "common.h"

#include "Crowd3D.h"
#include "CrowdVat.h"
#include "Lights.h"
#include "PointLights.h"
#include "RwHelper.h"
#include "Timecycle.h"
#include "main.h"

#include <stdio.h>
#include <string.h>

#ifdef RW_D3D9

// Only this one name is pulled in: the rest of the device entry points are
// qualified, and rw::d3d also exports names like Texture that would collide
// with the game's types if the whole namespace were opened up.
using rw::d3d::d3ddevice;
#define CROWD3D_MAX_INST	2048
#define CROWD3D_VERT_STRIDE	36		// pos3 + nrm3 + uv2 + vatIndex1
#define CROWD3D_INST_STRIDE	56		// matrix 3x4 + time + flags

static const char CROWD3D_VS_HLSL[] =
	"float4x4 viewProj : register(c0);\n"	// VSLOC_combined
	// c60 sits well above everything librw owns: VSLOC_lights is c17..c40, so
	// the old c20 landing spot overwrote a light constant and poisoned every
	// later draw of the frame. x = 1/texWidth (0 disables VAT for -crowdbindpose),
	// y = frame count, z = texture height, w = loop seconds.
	"float4 vatInfo : register(c60);\n"
	// x = fogPlane, y = farPlane, z = 1/(fogPlane - farPlane), w = 0. Same
	// constants and the same formula skin_VS/default_VS use, so the crowd fades
	// into the horizon exactly like the peds that are still CPU-animated.
	"float4 fogData : register(c61);\n"
	"sampler2D vatTex : register(s0);\n"
	"struct VS_in {\n"
	"	float3 Pos : POSITION;\n"
	"	float3 Nrm : NORMAL;\n"
	"	float2 UV  : TEXCOORD0;\n"
	"	float  VatIx : TEXCOORD6;\n"
	"	float4 M0 : TEXCOORD1;\n"
	"	float4 M1 : TEXCOORD2;\n"
	"	float4 M2 : TEXCOORD3;\n"
	"	float  Time : TEXCOORD4;\n"
	"	float  Flags : TEXCOORD5;\n"
	"};\n"
	"struct VS_out {\n"
	"	float4 Pos : POSITION;\n"
	"	float3 Nrm : TEXCOORD0;\n"
	"	float2 UV  : TEXCOORD1;\n"
	"	float  Fog : TEXCOORD2;\n"
	"	float3 World : TEXCOORD3;\n"
	"};\n"
	"VS_out main(VS_in i)\n"
	"{\n"
	"	VS_out o;\n"
	"	float3 p = i.Pos;\n"
	"	if(vatInfo.x > 0.0){\n"
	"		float fr = frac(i.Time / vatInfo.w) * vatInfo.y;\n"
	"		float f0 = floor(fr);\n"
	"		float f1 = fmod(f0 + 1.0, vatInfo.y);\n"
	"		float t  = fr - f0;\n"
	"		float u  = i.VatIx * vatInfo.x;\n"
	"		float4 pa = tex2Dlod(vatTex, float4(u, (f0 + 0.5) / vatInfo.z, 0.0, 0.0));\n"
	"		float4 pb = tex2Dlod(vatTex, float4(u, (f1 + 0.5) / vatInfo.z, 0.0, 0.0));\n"
	"		p = lerp(pa.xyz, pb.xyz, t);\n"
	// NaN and Inf fail the comparison chain, so the negation catches them too;
	// the old `d < eps || d > max` test let NaN straight through and every
	// triangle flew across the screen.
	"		float d = dot(p, p);\n"
	"		if(!(d > 1e-8 && d < 1e4)) p = i.Pos;\n"
	"	}\n"
	// Explicit row-vector expansion. The instance data holds three complete
	// rows: M0=(right,px), M1=(forward,py), M2=(up,pz). Building a float4x4 and
	// stuffing the translation into M[3] put px/py/pz into the w row, so the
	// perspective divide was fed world coordinates and the screen tore apart.
	// Spelling the multiply out removes the row/column packing ambiguity.
	"	float3 wp = p.x*i.M0.xyz + p.y*i.M1.xyz + p.z*i.M2.xyz\n"
	"	          + float3(i.M0.w, i.M1.w, i.M2.w);\n"
	"	float3 wn = i.Nrm.x*i.M0.xyz + i.Nrm.y*i.M1.xyz + i.Nrm.z*i.M2.xyz;\n"
	// librw uploads combined (view*proj) as rows too, and its own shaders undo
	// that with mul(combinedMat, pos). Same here: matrix first.
	"	o.Pos = mul(viewProj, float4(wp, 1.0));\n"
	"	o.Nrm = wn;\n"
	"	o.UV  = i.UV;\n"
	"	o.World = wp;\n"
	"	o.Fog = clamp((o.Pos.w - fogData.y)*fogData.z, fogData.w, 1.0);\n"
	"	return o;\n"
	"}\n";

static const char CROWD3D_PS_HLSL[] =
	"struct PS_in {\n"
	"	float3 Nrm : TEXCOORD0;\n"
	"	float2 UV  : TEXCOORD1;\n"
	"	float  Fog : TEXCOORD2;\n"
	"	float3 World : TEXCOORD3;\n"
	"};\n"
	"sampler2D tex0 : register(s0);\n"
	// alphaCut: 0 leaves the surface opaque, 1 cuts hair and clothing edges out
	// of the transparent texels. Without the cut those polygons render as solid
	// slabs, which reads as missing body parts. c30 is far above PSLOC_fogColor
	// (c0) and anything else librw uploads per draw.
	"float alphaCut : register(c30);\n"
	// Scene lighting, uploaded once per Flush from the same time-of-day colours
	// and sun vector the real peds are shaded with. The old hardcoded light made
	// the crowd glow at midnight and wash out at noon.
	"float4 ambient  : register(c31);\n"
	"float4 dirColor : register(c32);\n"
	"float4 sunDir   : register(c33);\n"
	"float4 fogColor : register(c34);\n"
	// A real CPed calls CPointLights::GenerateLightsAffectingObject and gets up
	// to four extra directional lights from nearby lamps, headlights and fires.
	// The instanced crowd used to receive none of them, so a promoted ped lit up
	// as soon as it entered the 85 m ring while the VAT copy beside it stayed
	// dark. Same four lights are evaluated per pixel here with the engine's own
	// half-radius fade.
	"float4 plPos[4] : register(c35);\n"
	"float4 plCol[4] : register(c39);\n"
	"float4 plCount : register(c43);\n"
	"float4 main(PS_in i) : COLOR\n"
	"{\n"
	"	float4 c = tex2D(tex0, i.UV);\n"
	"	float3 n = normalize(i.Nrm);\n"
	"	float3 sd = sunDir.xyz;\n"
	"	float3 sn = sd*rsqrt(max(dot(sd, sd), 1e-8));\n"
	"	float3 lit = ambient.rgb + dirColor.rgb*saturate(dot(n, sn));\n"
	"	int npl = (int)plCount.x;\n"
	"	for(int k = 0; k < 4; k++){\n"
	"		if(k >= npl) break;\n"
	"		float3 toL = plPos[k].xyz - i.World;\n"
	"		float d = length(toL);\n"
	"		float t = d / max(plPos[k].w, 1e-3);\n"
	"		float atten = t < 0.5 ? 1.0 : max(0.0, 1.0 - (t - 0.5)*2.0);\n"
	"		if(atten > 0.0 && d > 1e-4)\n"
	"			lit += plCol[k].rgb * saturate(dot(n, toL/d)) * atten;\n"
	"	}\n"
	"	lit = clamp(lit, 0.0, 1.0);\n"
	"	c.rgb = lerp(fogColor.rgb, c.rgb*lit, i.Fog);\n"
	"	c.a = lerp(1.0, c.a, alphaCut);\n"
	"	clip(c.a - 0.5);\n"
	"	c.a = 1.0;\n"
	"	return c;\n"
	"}\n";

struct SModelGpu
{
	IDirect3DVertexBuffer9 *vb;
	IDirect3DIndexBuffer9 *ib;
	IDirect3DVertexBuffer9 *inst;
	IDirect3DTexture9 *vat;
	int32 numVerts;
	int32 numIndices;
	int32 numFrames;
	int32 texW;			// power-of-two VAT dimensions; float formats demand POT
	int32 texH;
	float duration;
	// Standing clip. Most of the crowd is not walking; feeding them the walk
	// cycle made them shuffle in place, which is the other half of the report.
	IDirect3DTexture9 *vatIdle;
	int32 idleFrames;
	int32 idleTexH;
	float idleDuration;
	bool alphaTest;
	int32 numMeshes;
	int32 meshFirst[CROWDVAT_MAX_MESHES];
	int32 meshCount[CROWDVAT_MAX_MESHES];
};

static IDirect3DVertexDeclaration9 *ms_pDecl;
static void *ms_pVS;
static void *ms_pPS;
static bool ms_bReady;
static bool ms_bBindPose;		// -crowdbindpose: skip VAT, draw bind pose only
static int32 ms_nDrawCalls;
static SModelGpu ms_aGpu[CROWDVAT_MAX_MODELS];
// One bucket per animation, so the walkers and the standing crowd are drawn with
// their own VAT and never share a clock.
static uint8 ms_aInst[CROWDVAT_MAX_MODELS][2][CROWD3D_MAX_INST*CROWD3D_INST_STRIDE];
static int32 ms_aCount[CROWDVAT_MAX_MODELS][2];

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
	if(sCompile(src, strlen(src), "crowd3d", nil, nil, "main", profile, 0, 0, &code, &errors) < 0 || code == nil){
		if(errors){
			void **vt = *(void***)errors;
			const char *msg = (const char*)((BufFn)vt[3])(errors);
			if(msg != nil && *msg)
				printf("[crowd3d] %s failed: %s\n", profile, msg);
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

static void
ReleaseModel(SModelGpu &g)
{
	if(g.vb){ g.vb->Release(); g.vb = nil; }
	if(g.ib){ g.ib->Release(); g.ib = nil; }
	if(g.inst){ g.inst->Release(); g.inst = nil; }
	if(g.vat){ g.vat->Release(); g.vat = nil; }
	if(g.vatIdle){ g.vatIdle->Release(); g.vatIdle = nil; }
	g.numVerts = 0;
	g.texW = g.texH = 0;
	g.idleFrames = 0;
	g.idleTexH = 0;
}

static bool
EnsureModel(int32 slot)
{
	SModelGpu &g = ms_aGpu[slot];
	// All four are required. Checking only vb let a slot come back "ready" after
	// a device reset had already invalidated the default-pool instance buffer,
	// and the crowd silently vanished for the rest of the session.
	if(g.vb != nil && g.ib != nil && g.vat != nil && g.inst != nil)
		return true;
	if(g.vb != nil || g.ib != nil || g.vat != nil || g.inst != nil || g.vatIdle != nil)
		ReleaseModel(g);
	SCrowdVatModel *vat = CrowdVat::GetModel(slot);
	if(vat == nil || vat->numVerts <= 0 || vat->numVerts > 4096 || vat->numFrames <= 0){
		static bool warned[CROWDVAT_MAX_MODELS];
		if(!warned[slot]){
			warned[slot] = true;
			CrowdLog("gpu: slot %d has no usable VAT (vat=%d verts=%d frames=%d)", slot,
				vat ? 1 : 0, vat ? vat->numVerts : 0, vat ? vat->numFrames : 0);
		}
		return false;
	}

	g.numVerts = vat->numVerts;
	g.numIndices = vat->numIndices;
	g.numFrames = vat->numFrames;
	g.duration = vat->duration;
	g.alphaTest = vat->alphaTest;
	g.numMeshes = vat->numMeshes;
	// Float texture formats are the strictest case in D3D9: a lot of drivers
	// refuse them at non-power-of-two sizes, and 909 x 30 is exactly that. Round
	// up and leave the padding texels untouched.
	g.texW = 1;
	while(g.texW < g.numVerts) g.texW <<= 1;
	g.texH = 1;
	while(g.texH < g.numFrames) g.texH <<= 1;
	for(int32 m = 0; m < vat->numMeshes && m < CROWDVAT_MAX_MESHES; m++){
		g.meshFirst[m] = vat->meshes[m].firstIndex;
		g.meshCount[m] = vat->meshes[m].numIndices;
	}

	if(FAILED(d3ddevice->CreateVertexBuffer(g.numVerts*CROWD3D_VERT_STRIDE,
			D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &g.vb, nil)))
		return false;
	void *p = nil;
	if(FAILED(g.vb->Lock(0, 0, &p, 0))){
		ReleaseModel(g);
		return false;
	}
	for(int32 v = 0; v < g.numVerts; v++){
		float *d = (float*)((uint8*)p + v*CROWD3D_VERT_STRIDE);
		d[0] = vat->positions[v*3+0];
		d[1] = vat->positions[v*3+1];
		d[2] = vat->positions[v*3+2];
		d[3] = vat->normals[v*3+0];
		d[4] = vat->normals[v*3+1];
		d[5] = vat->normals[v*3+2];
		d[6] = vat->uvs[v*2+0];
		d[7] = vat->uvs[v*2+1];
		// The shader needs the row index to address the VAT, and D3D9 has no
		// vertex id, so it travels with the vertex.
		d[8] = float(v) + 0.5f;
	}
	g.vb->Unlock();

	if(FAILED(d3ddevice->CreateIndexBuffer(g.numIndices*sizeof(uint16),
			D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_MANAGED, &g.ib, nil))){
		ReleaseModel(g);
		return false;
	}
	if(FAILED(g.ib->Lock(0, 0, &p, 0))){
		ReleaseModel(g);
		return false;
	}
	memcpy(p, vat->indices, g.numIndices*sizeof(uint16));
	g.ib->Unlock();

	if(FAILED(d3ddevice->CreateTexture(g.texW, g.texH, 1, 0,
			D3DFMT_A16B16G16R16F, D3DPOOL_MANAGED, &g.vat, nil))){
		// Float formats are not always allowed in the managed pool; try the
		// default pool before giving up on this model.
		if(FAILED(d3ddevice->CreateTexture(g.texW, g.texH, 1, 0,
				D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &g.vat, nil))){
			printf("[crowd3d] slot %d: A16B16G16R16F rejected (%dx%d, %d verts x %d frames)\n",
				slot, g.texW, g.texH, g.numVerts, g.numFrames);
			ReleaseModel(g);
			return false;
		}
	}
	D3DLOCKED_RECT lr;
	if(SUCCEEDED(g.vat->LockRect(0, &lr, nil, 0))){
		// Zero the whole surface first. Rows past numFrames and columns past
		// numVerts are padding; leaving them undefined means a stray NaN texel
		// can be picked up by a filtered fetch and blow the mesh apart.
		memset(lr.pBits, 0, size_t(lr.Pitch)*size_t(g.texH));
		for(int32 f = 0; f < g.numFrames; f++)
			memcpy((uint8*)lr.pBits + f*lr.Pitch,
				vat->frames + size_t(f)*g.numVerts*4,
				size_t(g.numVerts)*4*sizeof(uint16));
		g.vat->UnlockRect(0);
	}

	// Idle VAT: same width and vertex layout, its own height and loop length.
	g.idleFrames = 0;
	if(vat->idleFrames != nil && vat->idleNumFrames > 0){
		g.idleTexH = 1;
		while(g.idleTexH < vat->idleNumFrames) g.idleTexH <<= 1;
		if(SUCCEEDED(d3ddevice->CreateTexture(g.texW, g.idleTexH, 1, 0,
				D3DFMT_A16B16G16R16F, D3DPOOL_MANAGED, &g.vatIdle, nil)) ||
		   SUCCEEDED(d3ddevice->CreateTexture(g.texW, g.idleTexH, 1, 0,
				D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &g.vatIdle, nil))){
			if(SUCCEEDED(g.vatIdle->LockRect(0, &lr, nil, 0))){
				memset(lr.pBits, 0, size_t(lr.Pitch)*size_t(g.idleTexH));
				for(int32 f = 0; f < vat->idleNumFrames; f++)
					memcpy((uint8*)lr.pBits + f*lr.Pitch,
						vat->idleFrames + size_t(f)*g.numVerts*4,
						size_t(g.numVerts)*4*sizeof(uint16));
				g.vatIdle->UnlockRect(0);
				g.idleFrames = vat->idleNumFrames;
				g.idleDuration = vat->idleDuration;
			}
		}else{
			CrowdLog("gpu: slot %d idle VAT rejected (%dx%d)", slot, g.texW, g.idleTexH);
		}
	}

	if(FAILED(d3ddevice->CreateVertexBuffer(CROWD3D_MAX_INST*CROWD3D_INST_STRIDE,
			D3DUSAGE_DYNAMIC|D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &g.inst, nil))){
		ReleaseModel(g);
		return false;
	}
	CrowdLog("gpu: slot %d ready verts=%d frames=%d tex=%dx%d dur=%.2f meshes=%d",
		slot, g.numVerts, g.numFrames, g.texW, g.texH, g.duration, g.numMeshes);
	return true;
}

bool
Crowd3D::Init(void)
{
	if(ms_bReady)
		return true;
	static bool bindPoseChecked;
	if(!bindPoseChecked){
		bindPoseChecked = true;
		const char *cl = GetCommandLineA();
		ms_bBindPose = cl != nil && strstr(cl, "-crowdbindpose") != nil;
		if(ms_bBindPose)
			CrowdLog("init: -crowdbindpose active, VAT sampling disabled");
	}
	if(rw::d3d::d3ddevice == nil){
		CrowdLog("init: no d3d device");
		return false;
	}

	// Init is retried periodically, so the shaders and the declaration must only
	// be built once; recompiling on every attempt would leak a shader each time.
	static bool shadersTried;
	if(!shadersTried){
		shadersTried = true;
		ms_pVS = CompileShader(CROWD3D_VS_HLSL, "vs_3_0", true);
		ms_pPS = CompileShader(CROWD3D_PS_HLSL, "ps_3_0", false);
	}
	if(ms_pVS == nil || ms_pPS == nil){
		CrowdLog("init: shader compile failed vs=%d ps=%d", ms_pVS ? 1 : 0, ms_pPS ? 1 : 0);
		printf("[crowd3d] vs_3_0 unavailable; keeping the billboard path\n");
		return false;
	}

	D3DCAPS9 caps;
	d3ddevice->GetDeviceCaps(&caps);
	CrowdLog("init: vs=%d.%d ps=%d.%d",
		D3DSHADER_VERSION_MAJOR(caps.VertexShaderVersion),
		D3DSHADER_VERSION_MINOR(caps.VertexShaderVersion),
		D3DSHADER_VERSION_MAJOR(caps.PixelShaderVersion),
		D3DSHADER_VERSION_MINOR(caps.PixelShaderVersion));

	// A texture sampler in the vertex shader is only usable if the driver says
	// so; without this the bake silently reads zeros and the whole crowd
	// collapses onto one point.
	D3DDEVICE_CREATION_PARAMETERS cp;
	IDirect3D9 *pD3D = nil;
	if(SUCCEEDED(d3ddevice->GetCreationParameters(&cp)) &&
	   SUCCEEDED(d3ddevice->GetDirect3D(&pD3D))){
		// The third argument of CheckDeviceFormat is the adapter's display format,
		// not the format being tested. Passing the test format here makes every
		// device return D3DERR_NOTAVAILABLE, which is exactly what happened.
		D3DDISPLAYMODE mode;
		if(SUCCEEDED(pD3D->GetAdapterDisplayMode(cp.AdapterOrdinal, &mode))){
			HRESULT hr = pD3D->CheckDeviceFormat(cp.AdapterOrdinal, cp.DeviceType,
				mode.Format, D3DUSAGE_QUERY_VERTEXTEXTURE,
				D3DRTYPE_TEXTURE, D3DFMT_A16B16G16R16F);
			if(FAILED(hr)){
				CrowdLog("init: no vertex texture fetch for A16B16G16R16F (hr=0x%08x)",
					hr & 0xFFFFFFFF);
				pD3D->Release();
				printf("[crowd3d] no vertex texture fetch for A16B16G16R16F; keeping billboards\n");
				return false;
			}
		}else{
			CrowdLog("init: could not read the adapter display mode, assuming VTF works");
		}
		pD3D->Release();
	}else{
		CrowdLog("init: could not query the d3d device, skipping the VTF check");
	}

	if(ms_pDecl == nil){
		static const D3DVERTEXELEMENT9 decl[] = {
			{ 0,  0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
			{ 0, 12, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL,   0 },
			{ 0, 24, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
			{ 0, 32, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 6 },
			{ 1,  0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 1 },
			{ 1, 16, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 2 },
			{ 1, 32, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 3 },
			{ 1, 48, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 4 },
			{ 1, 52, D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 5 },
			D3DDECL_END()
		};
		if(FAILED(d3ddevice->CreateVertexDeclaration(decl, &ms_pDecl))){
			CrowdLog("init: vertex declaration rejected");
			printf("[crowd3d] vertex declaration rejected\n");
			return false;
		}
	}

	ms_bReady = true;
	CrowdLog("init: instanced renderer active");
	printf("[crowd3d] instanced renderer active (vs_3_0 + vertex animation texture)\n");
	return true;
}

bool
Crowd3D::IsReady(void)
{
	return ms_bReady;
}

void
Crowd3D::Shutdown(void)
{
	for(int32 i = 0; i < CROWDVAT_MAX_MODELS; i++)
		ReleaseModel(ms_aGpu[i]);
	if(ms_pDecl){ ms_pDecl->Release(); ms_pDecl = nil; }
	ms_bReady = false;
}

void
Crowd3D::BeginFrame(void)
{
	for(int32 i = 0; i < CROWDVAT_MAX_MODELS; i++){
		ms_aCount[i][0] = 0;
		ms_aCount[i][1] = 0;
	}
	ms_nDrawCalls = 0;
}

void
Crowd3D::Add(int32 modelSlot, const CVector &pos, float heading, float scale, float time,
	int32 anim, float tilt)
{
	if(modelSlot < 0 || modelSlot >= CROWDVAT_MAX_MODELS)
		return;
	// anim 0 = walk, 1 = stand. Falls back to the walk clip when a model has no
	// idle bake, so a missing IDLE never blanks a figure out.
	int32 a = 0;
	if(anim == 1){
		SCrowdVatModel *vat = CrowdVat::GetModel(modelSlot);
		if(vat != nil && vat->idleFrames != nil && vat->idleNumFrames > 0)
			a = 1;
	}
	int32 n = ms_aCount[modelSlot][a];
	if(n >= CROWD3D_MAX_INST)
		return;
	float *m = (float*)(ms_aInst[modelSlot][a] + n*CROWD3D_INST_STRIDE);
	float s = Sin(heading);
	float c = Cos(heading);
	// Ped local axes: +X right (cos, sin, 0), +Y forward (-sin, cos, 0), +Z up.
	// Row-major 3x4 with translation in the last column; the shader does
	// mul(float4(p,1), M).
	float st = Sin(tilt), ct = Cos(tilt);
	m[0] = c*scale;      m[1] = s*scale;      m[2] = 0.0f;     m[3] = pos.x;
	m[4] = -s*ct*scale;  m[5] = c*ct*scale;   m[6] = st*scale; m[7] = pos.y;
	m[8] = s*st*scale;   m[9] = -c*st*scale;  m[10] = ct*scale; m[11] = pos.z;
	m[12] = time;
	m[13] = float(a);
	ms_aCount[modelSlot][a] = n + 1;
}

int32
Crowd3D::Flush(void)
{
	if(!ms_bReady)
		return 0;

	int32 total = 0;
	int32 drawnSlots = 0;
	for(int32 slot = 0; slot < CROWDVAT_MAX_MODELS; slot++){
		if(ms_aCount[slot][0] == 0 && ms_aCount[slot][1] == 0)
			continue;
		if(!EnsureModel(slot)){
			ms_aCount[slot][0] = 0;
			ms_aCount[slot][1] = 0;
			continue;
		}
		drawnSlots++;
	}
	if(drawnSlots == 0){
		static bool warnedEmpty;
		if(!warnedEmpty){
			warnedEmpty = true;
			CrowdLog("flush: nothing to draw (ready=%d vat=%d counts=%d,%d,%d,%d)",
				ms_bReady ? 1 : 0, CrowdVat::GetNumModels(),
				ms_aCount[0][0], ms_aCount[1][0], ms_aCount[2][0], ms_aCount[3][0]);
		}
		return 0;
	}

	// viewProj only: the per-instance world matrix arrives in the vertex stream.
	// The no-argument overload writes identity world/normal plus view*proj and
	// leaves VSLOC_world/normal at identity, which is what we want.
	rw::d3d::uploadMatrices();

	// Scene lighting: CTimeCycle::Update normalises the frame colours to 0..1
	// and librw passes them to the real ped shader untouched. Uploading the same
	// 0..1 values here keeps the instanced crowd on the same exposure curve as
	// the real peds it replaces at the 85 m LOD boundary.
	float amb[4] = { AmbientLightColourForFrame_PedsCarsAndObjects.red,
	                 AmbientLightColourForFrame_PedsCarsAndObjects.green,
	                 AmbientLightColourForFrame_PedsCarsAndObjects.blue, 1.0f };
	float dir[4] = { DirectionalLightColourForFrame.red,
	                 DirectionalLightColourForFrame.green,
	                 DirectionalLightColourForFrame.blue, 1.0f };
	CVector &sun = DirectionalLightDirectionForFrame;
	float sunDir[4] = { sun.x, sun.y, sun.z, 0.0f };
	// Same fog constants and formula the librw skin/standard shaders use.
	float fog[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	float fogCol[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	if(Scene.camera){
		float fogPlane = Scene.camera->fogPlane;
		float farPlane = Scene.camera->farPlane;
		fog[0] = fogPlane;
		fog[1] = farPlane;
		fog[2] = fogPlane != farPlane ? 1.0f/(fogPlane - farPlane) : 0.0f;
		fogCol[0] = CurrentFogColourForFrame.red/255.0f;
		fogCol[1] = CurrentFogColourForFrame.green/255.0f;
		fogCol[2] = CurrentFogColourForFrame.blue/255.0f;
	}
	// A real CPed gets up to four extra directionals from the point lights that
	// affect it (lamps, headlights, fires). CPointLights only stores lights
	// within 22 m of the camera, so this is a short list; take the four
	// strongest and let the pixel shader attenuate them by distance.
	float plPos[4][4] = {};
	float plCol[4][4] = {};
	int32 numPL = 0;
	{
		int32 best[4] = { -1, -1, -1, -1 };
		float bestStrength[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
		for(int32 i = 0; i < CPointLights::NumLights; i++){
			const CRegisteredPointLight &l = CPointLights::aLights[i];
			if(l.type != CPointLights::LIGHT_POINT && l.type != CPointLights::LIGHT_DIRECTIONAL)
				continue;
			if(l.radius <= 0.0f)
				continue;
			float strength = l.red;
			if(l.green > strength) strength = l.green;
			if(l.blue > strength) strength = l.blue;
			if(strength <= 0.0f)
				continue;
			int32 slot = -1;
			for(int32 k = 0; k < 4; k++)
				if(strength > bestStrength[k]){
					slot = k;
					break;
				}
			if(slot < 0)
				continue;
			for(int32 k = 3; k > slot; k--){
				bestStrength[k] = bestStrength[k-1];
				best[k] = best[k-1];
			}
			bestStrength[slot] = strength;
			best[slot] = i;
		}
		for(int32 k = 0; k < 4; k++){
			if(best[k] < 0)
				continue;
			const CRegisteredPointLight &l = CPointLights::aLights[best[k]];
			plPos[k][0] = l.coors.x;
			plPos[k][1] = l.coors.y;
			plPos[k][2] = l.coors.z;
			plPos[k][3] = l.radius;
			plCol[k][0] = l.red;
			plCol[k][1] = l.green;
			plCol[k][2] = l.blue;
			plCol[k][3] = 0.0f;
			numPL++;
		}
	}

	d3ddevice->SetPixelShaderConstantF(31, amb, 1);
	d3ddevice->SetPixelShaderConstantF(32, dir, 1);
	d3ddevice->SetPixelShaderConstantF(33, sunDir, 1);
	d3ddevice->SetPixelShaderConstantF(34, fogCol, 1);
	if(numPL > 0){
		d3ddevice->SetPixelShaderConstantF(35, (float*)plPos, numPL);
		d3ddevice->SetPixelShaderConstantF(39, (float*)plCol, numPL);
	}
	float plCount[4] = { float(numPL), 0.0f, 0.0f, 0.0f };
	d3ddevice->SetPixelShaderConstantF(43, plCount, 1);
	d3ddevice->SetVertexShaderConstantF(61, fog, 1);

	rw::d3d::setVertexShader(ms_pVS);
	rw::d3d::setPixelShader(ms_pPS);
	rw::d3d::setVertexDeclaration(ms_pDecl);
	// Render states go through librw's own setters so its cache stays truthful.
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);

	for(int32 slot = 0; slot < CROWDVAT_MAX_MODELS; slot++){
		SModelGpu &g = ms_aGpu[slot];
		SCrowdVatModel *vat = CrowdVat::GetModel(slot);
		if(vat == nil)
			continue;

	  // Two passes per model: walkers, then the standing crowd.
	  for(int32 a = 0; a < 2; a++){
		int32 count = ms_aCount[slot][a];
		if(count == 0)
			continue;
		IDirect3DTexture9 *clipTex = a == 1 ? g.vatIdle : g.vat;
		int32 clipFrames = a == 1 ? g.idleFrames : g.numFrames;
		int32 clipTexH = a == 1 ? g.idleTexH : g.texH;
		float clipDur = a == 1 ? g.idleDuration : g.duration;
		if(clipTex == nil || clipFrames <= 0)
			continue;

		void *dst = nil;
		if(FAILED(g.inst->Lock(0, count*CROWD3D_INST_STRIDE, &dst, D3DLOCK_DISCARD))){
			// A device reset invalidates the default-pool instance buffer while
			// leaving the pointer non-null. Drop every GPU resource for the slot
			// so EnsureModel rebuilds it on the next frame instead of the crowd
			// silently disappearing for the rest of the session.
			ReleaseModel(g);
			break;
		}
		memcpy(dst, ms_aInst[slot][a], size_t(count)*CROWD3D_INST_STRIDE);
		g.inst->Unlock();

		// x = 1/width (0 disables VAT for -crowdbindpose), y = frames,
		// z = texture height, w = loop seconds. c60 is clear of librw's
		// constant slots (highest is VSLOC_afterLights at c41).
		float info[4] = { ms_bBindPose ? 0.0f : 1.0f/float(g.texW),
		                  float(clipFrames), float(clipTexH), clipDur };
		d3ddevice->SetVertexShaderConstantF(60, info, 1);
		// Ped textures use alpha to punch out hair and clothing edges. Without
		// the cut those polygons turn into solid slabs across the face and torso,
		// which is what made the figures look like they had missing pieces.
		float cut = g.alphaTest ? 1.0f : 0.0f;
		d3ddevice->SetPixelShaderConstantF(30, &cut, 1);

		rw::d3d::setStreamSource(0, g.vb, 0, CROWD3D_VERT_STRIDE);
		// D3D9 encodes the instance count in the indexed stream's frequency; the
		// draw call itself stays a plain DrawIndexedPrimitive with no count.
		d3ddevice->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | count);
		rw::d3d::setStreamSource(1, g.inst, 0, CROWD3D_INST_STRIDE);
		d3ddevice->SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1);
		rw::d3d::setIndices(g.ib);
		// Vertex sampler 0 is stage 257 on D3D9; stage 0 stays the material.
		d3ddevice->SetTexture(D3DVERTEXTEXTURESAMPLER0, clipTex);

		for(int32 m = 0; m < g.numMeshes; m++){
			if(g.meshCount[m] <= 0 || vat->textures[m] == nil)
				continue;
			rw::d3d::setTexture(0, (rw::Texture*)vat->textures[m]);
			// Binding a texture with an alpha channel makes librw enable alpha
			// blending behind VERTEXALPHA's back (setRasterStage). The crowd does
			// its own cutout in the pixel shader, so leaving blending on made the
			// figures translucent and bright.
			d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
			d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
			d3ddevice->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, g.numVerts,
				g.meshFirst[m], g.meshCount[m]/3);
			ms_nDrawCalls++;
		}
		total += count;
	  }
	}

	// Reset the instancing divisor before anything else draws, and drop the
	// librw state cache so its next draw re-binds everything.
	d3ddevice->SetStreamSourceFreq(0, 1);
	d3ddevice->SetStreamSourceFreq(1, 1);
	d3ddevice->SetTexture(D3DVERTEXTEXTURESAMPLER0, nil);
	rw::d3d::setStreamSource(1, nil, 0, 0);
	rw::d3d::setStreamSource(0, nil, 0, 0);
	rw::d3d::setIndices(nil);
	rw::d3d::setVertexDeclaration(nil);
	rw::d3d::setVertexShader(nil);
	rw::d3d::setPixelShader(nil);
	// setTexture(nil) also clears rwStateCache.textureAlpha, which re-syncs the
	// alpha blend/test state librw thinks is active with the FALSE we forced for
	// the crowd draws.
	rw::d3d::setTexture(0, nil);
	d3ddevice->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
	d3ddevice->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);

	// Restore the standard 3D-scene state explicitly instead of reading it back.
	// RwRenderStateGet hands back librw's cached value, and restoring a stale
	// cache is what turned the rest of the frame bright and translucent.
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLBACK);

	static uint32 frameNo;
	frameNo++;
	if((frameNo % 300) == 1)
		CrowdLog("frame: instances=%d draws=%d bind=%d pl=%d amb=%.3f,%.3f,%.3f dir=%.3f,%.3f,%.3f",
			total, ms_nDrawCalls, ms_bBindPose ? 1 : 0, numPL,
			amb[0], amb[1], amb[2], dir[0], dir[1], dir[2]);

	return total;
}

int32
Crowd3D::GetDrawCalls(void)
{
	return ms_nDrawCalls;
}

#else

bool Crowd3D::Init(void) { return false; }
bool Crowd3D::IsReady(void) { return false; }
void Crowd3D::Shutdown(void) {}
void Crowd3D::BeginFrame(void) {}
void Crowd3D::Add(int32, const CVector &, float, float, float, int32, float) {}
int32 Crowd3D::Flush(void) { return 0; }
int32 Crowd3D::GetDrawCalls(void) { return 0; }

#endif // RW_D3D9
