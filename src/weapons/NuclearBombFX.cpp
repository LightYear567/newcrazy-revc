#include "common.h"
#include "NuclearBombFX.h"
#include "main.h"
#include "Sprite.h"
#include "Timer.h"

#include <algorithm>

namespace
{
const float FX_RADIUS_METRES = 5000.0f;
const float FX_LIFETIME_SECONDS = 20.0f;
const uint32 FX_LIFETIME_MS = 20000;
const float FX_FLASH_SECONDS = 0.6f;
const int32 MAX_EFFECTS = 32;
// Fifteen airdropped warheads can be live at once; each cloud needs ~40 lobes.
const int32 MAX_LOBES = 1024;
const int32 MAX_RING_SEGMENTS = 96;
const int32 LOBES_PER_BATCH = 64;

struct Effect
{
	CVector pos;
	uint32 born;
	float phase;
	bool active;
};

struct View
{
	CVector pos, right, up, forward;
	float nearClip, farClip, windowX, windowY;
};

struct Lobe
{
	CVector pos;
	float width, height, roll, depth, alpha;
	CRGBA top, bottom;
	bool additive;
};

Effect effects[MAX_EFFECTS];
Lobe lobes[MAX_LOBES];
int32 numLobes;
uint32 spawnSerial;
RwTexture *cloudTexture;

float Saturate(float x)
{
	return Max(0.0f, Min(1.0f, x));
}

float Smooth(float lo, float hi, float x)
{
	x = Saturate((x - lo) / (hi - lo));
	return x * x * (3.0f - 2.0f * x);
}

float Fract(float x)
{
	return x - floorf(x);
}

uint8 Byte(float x)
{
	return (uint8)Max(0.0f, Min(255.0f, x));
}

CRGBA Mix(const CRGBA &a, const CRGBA &b, float t)
{
	t = Saturate(t);
	return CRGBA(Byte(a.r + (b.r - a.r) * t), Byte(a.g + (b.g - a.g) * t),
	             Byte(a.b + (b.b - a.b) * t), 255);
}

float Age(const Effect &effect)
{
	return (uint32)(CTimer::GetTimeInMilliseconds() - effect.born) * 0.001f;
}

bool IsLive(const Effect &effect)
{
	return effect.active && (uint32)(CTimer::GetTimeInMilliseconds() - effect.born) < FX_LIFETIME_MS;
}

float WaveRadius(float age)
{
	return FX_RADIUS_METRES * Saturate(age / 12.0f);
}

float Tail(float age)
{
	return 1.0f - Smooth(14.0f, FX_LIFETIME_SECONDS, age);
}

float NoiseCell(int32 x, int32 y)
{
	uint32 n = (uint32)x * 374761393u + (uint32)y * 668265263u;
	n = (n ^ (n >> 13)) * 1274126177u;
	return ((n ^ (n >> 16)) & 65535u) / 65535.0f;
}

float Noise(float x, float y)
{
	int32 ix = (int32)floorf(x), iy = (int32)floorf(y);
	float u = Smooth(0.0f, 1.0f, Fract(x));
	float v = Smooth(0.0f, 1.0f, Fract(y));
	float a = NoiseCell(ix, iy), b = NoiseCell(ix + 1, iy);
	float c = NoiseCell(ix, iy + 1), d = NoiseCell(ix + 1, iy + 1);
	return (a + (b - a) * u) * (1.0f - v) + (c + (d - c) * u) * v;
}

RwTexture *CreateCloudTexture()
{
	const int32 size = 128;
	RwImage *image = RwImageCreate(size, size, 32);
	if (image == nil)
		return nil;
	if (RwImageAllocatePixels(image) == nil || RwImageGetPixels(image) == nil) {
		RwImageDestroy(image);
		return nil;
	}

	uint8 *pixels = RwImageGetPixels(image);
	int32 stride = RwImageGetStride(image);
	for (int32 y = 0; y < size; y++) {
		for (int32 x = 0; x < size; x++) {
			float u = (x + 0.5f) * 2.0f / size - 1.0f;
			float v = (y + 0.5f) * 2.0f / size - 1.0f;
			float r = Sqrt(u * u + v * v);
			float n = 0.57f * Noise(u * 3.5f + 7.0f, v * 3.5f + 9.0f)
			        + 0.28f * Noise(u * 8.0f + 19.0f, v * 8.0f + 3.0f)
			        + 0.15f * Noise(u * 17.0f + 4.0f, v * 17.0f + 21.0f);
			float edge = Smooth(0.0f, 0.32f, 1.0f - r);
			float body = Smooth(0.0f, 0.6f, 1.0f - r + (n - 0.5f) * 0.3f);
			float light = Saturate(0.79f + 0.18f * n - 0.10f * u - 0.12f * v);
			uint8 *p = pixels + y * stride + x * 4;
			p[0] = p[1] = p[2] = Byte(255.0f * light);
			p[3] = Byte(255.0f * edge * body * (0.65f + 0.35f * n));
		}
	}

	RwInt32 width, height, depth, format;
	if (RwImageFindRasterFormat(image, rwRASTERTYPETEXTURE, &width, &height, &depth, &format) == nil) {
		RwImageDestroy(image);
		return nil;
	}
	RwRaster *raster = RwRasterCreate(width, height, depth, format);
	if (raster == nil) {
		RwImageDestroy(image);
		return nil;
	}
	if (RwRasterSetFromImage(raster, image) == nil) {
		RwRasterDestroy(raster);
		RwImageDestroy(image);
		return nil;
	}
	RwImageDestroy(image);
	RwTexture *texture = RwTextureCreate(raster);
	if (texture == nil) {
		RwRasterDestroy(raster);
		return nil;
	}
	RwTextureSetFilterMode(texture, rwFILTERLINEAR);
	RwTextureSetAddressing(texture, rwTEXTUREADDRESSCLAMP);
	return texture;
}

const RwRenderState savedStates[] = {
	rwRENDERSTATECULLMODE, rwRENDERSTATESHADEMODE,
	rwRENDERSTATEZTESTENABLE, rwRENDERSTATEZWRITEENABLE,
	rwRENDERSTATEVERTEXALPHAENABLE, rwRENDERSTATESRCBLEND, rwRENDERSTATEDESTBLEND,
	rwRENDERSTATEFOGENABLE, rwRENDERSTATETEXTURERASTER,
	rwRENDERSTATETEXTUREFILTER, rwRENDERSTATETEXTUREADDRESSU, rwRENDERSTATETEXTUREADDRESSV
};
const int32 NUM_SAVED_STATES = sizeof(savedStates) / sizeof(savedStates[0]);

struct RenderStateGuard
{
	void *values[NUM_SAVED_STATES];
#ifdef LIBRW
	uint32 alphaFunction;
#endif

	RenderStateGuard()
	{
		for (int32 i = 0; i < NUM_SAVED_STATES; i++) {
			values[i] = nil;
			RwRenderStateGet(savedStates[i], &values[i]);
		}
#ifdef LIBRW
		alphaFunction = rw::GetRenderState(rw::ALPHATESTFUNC);
#endif
		CSprite::FlushSpriteBuffer();
		RwRenderStateSet(rwRENDERSTATECULLMODE, (void *)rwCULLMODENACULLMODE);
		RwRenderStateSet(rwRENDERSTATESHADEMODE, (void *)rwSHADEMODEGOURAUD);
		RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void *)TRUE);
		RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void *)FALSE);
		RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void *)TRUE);
		RwRenderStateSet(rwRENDERSTATESRCBLEND, (void *)rwBLENDSRCALPHA);
		RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void *)rwBLENDINVSRCALPHA);
		RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void *)FALSE);
		RwRenderStateSet(rwRENDERSTATETEXTUREFILTER, (void *)rwFILTERLINEAR);
		RwRenderStateSet(rwRENDERSTATETEXTUREADDRESSU, (void *)rwTEXTUREADDRESSCLAMP);
		RwRenderStateSet(rwRENDERSTATETEXTUREADDRESSV, (void *)rwTEXTUREADDRESSCLAMP);
#ifdef LIBRW
		// Inherited alpha tests would cut off the procedural cloud's soft edge.
		rw::SetRenderState(rw::ALPHATESTFUNC, rw::ALPHAALWAYS);
#endif
	}

	~RenderStateGuard()
	{
		CSprite::FlushSpriteBuffer();
		for (int32 i = 0; i < NUM_SAVED_STATES; i++)
			RwRenderStateSet(savedStates[i], values[i]);
#ifdef LIBRW
		rw::SetRenderState(rw::ALPHATESTFUNC, alphaFunction);
#endif
	}
};

void BindTexture(RwTexture *texture)
{
	CSprite::FlushSpriteBuffer();
	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, texture ? RwTextureGetRaster(texture) : nil);
}

bool GetView(View &view)
{
	if (Scene.camera == nil || RwCameraGetFrame(Scene.camera) == nil)
		return false;
	RwMatrix *matrix = RwFrameGetLTM(RwCameraGetFrame(Scene.camera));
	view.pos = *RwMatrixGetPos(matrix);
	view.right = *RwMatrixGetRight(matrix);
	view.up = *RwMatrixGetUp(matrix);
	view.forward = *RwMatrixGetAt(matrix);
	view.right.Normalise();
	view.up.Normalise();
	view.forward.Normalise();
	view.nearClip = Max(0.01f, RwCameraGetNearClipPlane(Scene.camera));
	view.farClip = RwCameraGetFarClipPlane(Scene.camera);
	const RwV2d *window = RwCameraGetViewWindow(Scene.camera);
	view.windowX = Max(0.01f, window->x);
	view.windowY = Max(0.01f, window->y);
	return view.farClip > view.nearClip;
}

void AddLobe(const View &view, const Effect &effect, const CVector &pos,
             float width, float height, float roll, const CRGBA &top, const CRGBA &bottom,
             float alpha, bool additive = false, float boundary = FX_RADIUS_METRES)
{
	if (numLobes >= MAX_LOBES || alpha < 0.5f || width <= 0.0f || height <= 0.0f)
		return;
	CVector delta = pos - view.pos;
	float depth = DotProduct(delta, view.forward);
	if (depth <= view.nearClip || depth >= view.farClip)
		return;

	// Bound the entire rotated quad, not just its centre, to the radial envelope.
	float available = boundary - (pos - effect.pos).Magnitude2D();
	float extent = Sqrt(width * width + height * height);
	if (available <= 0.0f)
		return;
	float scale = Min(1.0f, available / extent);
	width *= scale;
	height *= scale;
	extent *= scale;
	float projected = extent / (depth * Min(view.windowX, view.windowY));
	alpha *= 1.0f - Smooth(0.50f, 1.75f, projected);
	alpha *= Smooth(view.nearClip, view.nearClip + Max(10.0f, extent * 0.3f), depth);
	if (alpha < 0.5f)
		return;

	Lobe &lobe = lobes[numLobes++];
	lobe.pos = pos;
	lobe.width = width;
	lobe.height = height;
	lobe.roll = roll;
	lobe.depth = depth;
	lobe.alpha = alpha;
	lobe.top = top;
	lobe.bottom = bottom;
	lobe.additive = additive;
}

void BuildCloud(const Effect &effect, const View &view, int32 detail)
{
	float t = Age(effect);
	float fade = Tail(t);
	float growth = 1.0f - expf(-0.38f * t);
	float height = 140.0f + 2800.0f * Smooth(0.35f, 16.0f, t);
	float capRadius = 160.0f + 1150.0f * growth + 400.0f * Smooth(5.0f, 18.0f, t);
	float tube = 80.0f + 300.0f * growth;
	float smoke = Smooth(0.65f, 2.8f, t) * fade;
	float heat = 1.0f - Smooth(2.0f, 10.0f, t);
	float fire = (1.0f - Smooth(2.0f, 6.0f, t)) * fade;
	float fireSize = 40.0f + 620.0f * (1.0f - expf(-1.3f * t));
	CVector fireCentre = effect.pos + CVector(0.0f, 0.0f, 100.0f + height * 0.68f);
	int32 fireCount = detail == 0 ? 8 : 6;
	for (int32 i = 0; i < fireCount; i++) {
		float a = TWOPI * i / fireCount + effect.phase + t * 0.16f;
		float curl = Sin(i * 2.399963f + t * 0.7f);
		CVector p = fireCentre + CVector(Cos(a), Sin(a), curl * 0.75f) * (fireSize * 0.48f);
		float size = fireSize * (0.53f + 0.06f * curl);
		AddLobe(view, effect, p, size, size * 1.08f, a * 0.3f + t * 0.12f,
		        Mix(CRGBA(255, 210, 102, 255), CRGBA(146, 76, 35, 255), Smooth(0.7f, 6.0f, t)),
		        Mix(CRGBA(255, 102, 19, 255), CRGBA(58, 42, 37, 255), Smooth(0.7f, 6.0f, t)), 200.0f * fire);
	}
	AddLobe(view, effect, fireCentre, fireSize * 0.75f, fireSize * 0.80f, t * 0.1f,
	        CRGBA(255, 237, 179, 255), CRGBA(255, 132, 33, 255), 105.0f * fire, true);
	AddLobe(view, effect, fireCentre - view.forward * (fireSize * 0.2f),
	        fireSize * 0.37f, fireSize * 0.42f, -t * 0.15f,
	        CRGBA(255, 255, 232, 255), CRGBA(255, 216, 113, 255),
	        180.0f * (1.0f - Smooth(0.3f, 3.0f, t)), true);

	int32 stemCount = detail == 0 ? 10 : (detail == 1 ? 8 : 6);
	for (int32 i = 0; i < stemCount; i++) {
		float q = Fract((i + 0.5f) / stemCount + t * 0.055f);
		float a = effect.phase + i * 2.399963f + t * 0.46f;
		float width = (105.0f + 180.0f * growth) * (0.72f + 0.65f * q);
		float ends = Smooth(0.0f, 0.12f, q) * (1.0f - Smooth(0.84f, 1.0f, q));
		CVector p = effect.pos + CVector(Cos(a) * width * 0.33f, Sin(a) * width * 0.33f,
		                                70.0f + q * height);
		float warmth = heat * (1.0f - q);
		AddLobe(view, effect, p, width, width * 1.55f, Sin(a) * 0.24f,
		        Mix(CRGBA(155, 143, 126, 255), CRGBA(255, 166, 71, 255), warmth),
		        Mix(CRGBA(45, 42, 43, 255), CRGBA(164, 67, 25, 255), warmth),
		        130.0f * smoke * ends);
	}

	int32 crownCount = detail == 0 ? 16 : (detail == 1 ? 12 : 10);
	for (int32 i = 0; i < crownCount; i++) {
		float a = TWOPI * i / crownCount + effect.phase + t * 0.035f;
		float roll = t * 0.66f + i * 2.399963f;
		float radial = capRadius + tube * 0.44f * Cos(roll);
		CVector p = effect.pos + CVector(Cos(a) * radial, Sin(a) * radial,
		                                height + tube * 0.65f * Sin(roll));
		float lighting = 0.5f + 0.5f * Cos(a - 2.2f);
		CRGBA top = Mix(CRGBA(133, 122, 112, 255), CRGBA(226, 215, 187, 255), lighting);
		AddLobe(view, effect, p, tube * (1.65f + 0.13f * Cos(roll)),
		        tube * (1.05f + 0.16f * Sin(roll)), roll * 0.27f,
		        Mix(top, CRGBA(255, 176, 66, 255), heat * 0.7f),
		        Mix(CRGBA(48, 42, 40, 255), CRGBA(200, 78, 21, 255), heat), 165.0f * smoke);
	}

	int32 domeCount = detail == 0 ? 6 : (detail == 1 ? 4 : 3);
	for (int32 i = 0; i < domeCount; i++) {
		float a = TWOPI * i / domeCount + effect.phase - t * 0.04f;
		CVector p = effect.pos + CVector(Cos(a) * capRadius * 0.36f, Sin(a) * capRadius * 0.36f,
		                                height + tube * (0.42f + 0.10f * Sin(a + t * 0.4f)));
		AddLobe(view, effect, p, capRadius * 0.64f, tube * 1.2f, Sin(a) * 0.17f,
		        Mix(CRGBA(218, 209, 186, 255), CRGBA(255, 205, 116, 255), heat),
		        Mix(CRGBA(75, 63, 55, 255), CRGBA(236, 113, 29, 255), heat), 115.0f * smoke);
	}

	int32 emberCount = detail == 0 ? 8 : (detail == 1 ? 6 : 4);
	float emberFade = Smooth(0.1f, 0.8f, t) * (1.0f - Smooth(4.0f, 12.0f, t));
	for (int32 i = 0; i < emberCount; i++) {
		float a = effect.phase + i * 2.399963f + t * 0.10f;
		float distance = (90.0f + t * 93.0f) * (0.65f + 0.35f * Sin(i * 1.7f));
		CVector p = effect.pos + CVector(Cos(a) * distance, Sin(a) * distance,
		                                110.0f + t * (85.0f + i * 9.0f));
		float size = 14.0f + 10.0f * Sin(i + 1.2f) + 10.0f * growth;
		AddLobe(view, effect, p, size, size * 2.3f, -a * 0.1f,
		        CRGBA(255, 220, 113, 255), CRGBA(255, 66, 9, 255), 175.0f * emberFade, true);
	}

	float front = WaveRadius(t);
	int32 dustCount = detail == 0 ? 16 : (detail == 1 ? 12 : 8);
	for (int32 i = 0; i < dustCount; i++) {
		float a = TWOPI * i / dustCount + effect.phase;
		float curl = Sin(t * 0.6f + i * 2.399963f);
		float width = Min(front * 0.18f, 95.0f + 185.0f * growth);
		float h = width * (0.55f + 0.13f * curl);
		float radial = Max(0.0f, front - Sqrt(width * width + h * h) - 8.0f);
		CVector p = effect.pos + CVector(Cos(a) * radial, Sin(a) * radial, 8.0f + h * 0.7f);
		AddLobe(view, effect, p, width, h, curl * 0.24f,
		        CRGBA(169, 145, 114, 255), CRGBA(68, 56, 48, 255),
		        100.0f * Smooth(0.1f, 1.2f, t) * fade, false, front);
	}
}

void SetVertex(RwIm3DVertex &vertex, const CVector &pos, const CRGBA &colour, float alpha, float u, float v)
{
	RwIm3DVertexSetPos(&vertex, pos.x, pos.y, pos.z);
	RwIm3DVertexSetRGBA(&vertex, colour.r, colour.g, colour.b, Byte(alpha));
	RwIm3DVertexSetU(&vertex, u);
	RwIm3DVertexSetV(&vertex, v);
}

void Submit(RwIm3DVertex *vertices, int32 vertexCount, RwImVertexIndex *indices, int32 indexCount)
{
	if (indexCount > 0 && RwIm3DTransform(vertices, vertexCount, nil,
	    rwIM3D_VERTEXXYZ | rwIM3D_VERTEXRGBA | rwIM3D_VERTEXUV)) {
		RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, indices, indexCount);
		RwIm3DEnd();
	}
}

void QuadIndices(RwImVertexIndex *out, int32 a, int32 b, int32 c, int32 d)
{
	out[0] = (RwImVertexIndex)a;
	out[1] = (RwImVertexIndex)b;
	out[2] = (RwImVertexIndex)c;
	out[3] = (RwImVertexIndex)c;
	out[4] = (RwImVertexIndex)b;
	out[5] = (RwImVertexIndex)d;
}

struct Segment
{
	int32 index;
	float depth;
};

bool FarSegmentFirst(const Segment &a, const Segment &b)
{
	return a.depth > b.depth;
}

void RenderWave(const Effect &effect, const View &view, int32 segments, bool dust)
{
	float t = Age(effect);
	float radius = WaveRadius(t);
	float fade = Tail(t) * Smooth(0.0f, 0.25f, t);
	if (radius < 0.1f || fade <= 0.0f)
		return;
	float width = Min(radius * 0.35f, 65.0f + 250.0f * t / FX_LIFETIME_SECONDS);
	float height = 35.0f + 215.0f * Smooth(0.0f, 12.0f, t);
	int32 rows = dust ? 3 : 4;
	RwIm3DVertex vertices[(MAX_RING_SEGMENTS + 1) * 4];
	RwImVertexIndex indices[MAX_RING_SEGMENTS * 18];
	Segment order[MAX_RING_SEGMENTS];
	for (int32 s = 0; s <= segments; s++) {
		float a = TWOPI * (s % segments) / segments;
		float cs = Cos(a), sn = Sin(a);
		float swirl = 0.85f + 0.15f * Sin(a * 9.0f + effect.phase + t * 0.7f);
		for (int32 row = 0; row < rows; row++) {
			float r, z, alpha, v;
			CRGBA colour;
			if (dust) {
				const float inset[] = { 0.0f, 0.38f, 0.80f };
				const float lift[] = { 0.0f, 0.43f, 1.0f };
				r = radius - width * inset[row];
				z = 5.0f + height * lift[row] * swirl;
				alpha = row == 1 ? 95.0f * fade * swirl : 0.0f;
				v = row * 0.5f;
				colour = row == 0 ? CRGBA(90, 68, 47, 255) : CRGBA(168, 143, 111, 255);
			} else {
				const float inset[] = { 1.0f, 0.38f, 0.08f, 0.0f };
				const float opacity[] = { 0.0f, 36.0f, 215.0f, 0.0f };
				r = radius - width * inset[row];
				z = 8.0f;
				alpha = opacity[row] * fade;
				v = 0.5f;
				colour = row == 2 ? CRGBA(255, 228, 169, 255) : CRGBA(255, 125, 38, 255);
			}
			CVector p = effect.pos + CVector(cs * r, sn * r, z);
			alpha *= Smooth(12.0f, dust ? 180.0f : 70.0f, (p - view.pos).Magnitude());
			SetVertex(vertices[s * rows + row], p, colour, alpha, 0.5f, v);
		}
		if (s < segments) {
			float middle = TWOPI * (s + 0.5f) / segments;
			CVector p = effect.pos + CVector(Cos(middle) * radius, Sin(middle) * radius, height * 0.5f);
			order[s].index = s;
			order[s].depth = DotProduct(p - view.pos, view.forward);
		}
	}
	if (dust)
		std::sort(order, order + segments, FarSegmentFirst);
	int32 count = 0;
	for (int32 i = 0; i < segments; i++) {
		int32 s = order[i].index;
		for (int32 row = 0; row < rows - 1; row++) {
			int32 a = s * rows + row, b = (s + 1) * rows + row;
			QuadIndices(indices + count, a, a + 1, b, b + 1);
			count += 6;
		}
	}
	// Im3D clips the world-space strips at the actual scene near/far planes.
	Submit(vertices, (segments + 1) * rows, indices, count);
}

bool FarLobeFirst(const Lobe &a, const Lobe &b)
{
	return a.depth > b.depth;
}

void RenderLobes(const View &view)
{
	std::sort(lobes, lobes + numLobes, FarLobeFirst);
	RwIm3DVertex vertices[LOBES_PER_BATCH * 4];
	RwImVertexIndex indices[LOBES_PER_BATCH * 6];
	int32 count = 0;
	bool additive = false;
	for (int32 i = 0; i < numLobes; i++) {
		const Lobe &lobe = lobes[i];
		if (count > 0 && (count == LOBES_PER_BATCH || additive != lobe.additive)) {
			Submit(vertices, count * 4, indices, count * 6);
			count = 0;
		}
		if (count == 0) {
			additive = lobe.additive;
			RwRenderStateSet(rwRENDERSTATEDESTBLEND, additive ? (void *)rwBLENDONE : (void *)rwBLENDINVSRCALPHA);
		}
		float cs = Cos(lobe.roll), sn = Sin(lobe.roll);
		CVector right = (view.right * cs + view.up * sn) * lobe.width;
		CVector up = (view.up * cs - view.right * sn) * lobe.height;
		int32 base = count * 4;
		SetVertex(vertices[base], lobe.pos - right + up, lobe.top, lobe.alpha, 0.0f, 0.0f);
		SetVertex(vertices[base + 1], lobe.pos - right - up, lobe.bottom, lobe.alpha, 0.0f, 1.0f);
		SetVertex(vertices[base + 2], lobe.pos + right + up, lobe.top, lobe.alpha, 1.0f, 0.0f);
		SetVertex(vertices[base + 3], lobe.pos + right - up, lobe.bottom, lobe.alpha, 1.0f, 1.0f);
		QuadIndices(indices + count * 6, base, base + 1, base + 2, base + 3);
		count++;
	}
	Submit(vertices, count * 4, indices, count * 6);
}
}

void CNuclearBombFX::Initialise()
{
	Shutdown();
	spawnSerial = 0;
	cloudTexture = CreateCloudTexture();
}

void CNuclearBombFX::Shutdown()
{
	for (int32 i = 0; i < MAX_EFFECTS; i++)
		effects[i].active = false;
	numLobes = 0;
	if (cloudTexture != nil) {
		CSprite::FlushSpriteBuffer();
		RwTextureDestroy(cloudTexture);
		cloudTexture = nil;
	}
}

RwTexture *CNuclearBombFX::GetSmokeTexture()
{
	if (cloudTexture == nil)
		cloudTexture = CreateCloudTexture();
	return cloudTexture;
}

void CNuclearBombFX::Spawn(const CVector &pos)
{
	Update();
	for (int32 i = 0; i < MAX_EFFECTS; i++) {
		if (!effects[i].active) {
			effects[i].pos = pos;
			effects[i].born = CTimer::GetTimeInMilliseconds();
			effects[i].phase = (spawnSerial++ % 1024u) * 2.399963f;
			effects[i].active = true;
			return;
		}
	}
	// Preserve existing twenty-second effects rather than recycling a live slot.
}

void CNuclearBombFX::Update()
{
	for (int32 i = 0; i < MAX_EFFECTS; i++)
		if (effects[i].active && !IsLive(effects[i]))
			effects[i].active = false;
}

int32 CNuclearBombFX::GetActiveCount()
{
	int32 count = 0;
	for (int32 i = 0; i < MAX_EFFECTS; i++)
		if (IsLive(effects[i]))
			count++;
	return count;
}

float CNuclearBombFX::GetBlastRadius(float ageSeconds)
{
	return WaveRadius(ageSeconds);
}

float CNuclearBombFX::GetMaxBlastRadius()
{
	return FX_RADIUS_METRES;
}

// Inverted WaveRadius: the same curve the ring is drawn with answers "when does
// the front get to this distance", so the player impulse and the visible
// shockwave can never drift apart.
float CNuclearBombFX::GetBlastAgeForRadius(float radius)
{
	if (radius <= 0.0f)
		return 0.0f;
	return 12.0f * Saturate(radius / FX_RADIUS_METRES);
}

float CNuclearBombFX::GetRemainingSeconds()
{
	float remaining = FX_LIFETIME_SECONDS;
	bool any = false;
	for (int32 i = 0; i < MAX_EFFECTS; i++) {
		if (IsLive(effects[i])) {
			remaining = Min(remaining, FX_LIFETIME_SECONDS - Age(effects[i]));
			any = true;
		}
	}
	return any ? Max(0.0f, remaining) : 0.0f;
}

void CNuclearBombFX::Render()
{
	int32 active = GetActiveCount();
	View view;
	if (active == 0 || !GetView(view))
		return;
	int32 detail = active <= 2 ? 0 : (active <= 4 ? 1 : 2);
	int32 segments = detail == 0 ? 96 : (detail == 1 ? 64 : 40);
	RenderStateGuard guard;
	BindTexture(nil);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void *)rwBLENDONE);
	for (int32 i = 0; i < MAX_EFFECTS; i++)
		if (IsLive(effects[i]))
			RenderWave(effects[i], view, segments, false);

	if (cloudTexture == nil)
		return;
	BindTexture(cloudTexture);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void *)rwBLENDINVSRCALPHA);
	Segment order[MAX_EFFECTS];
	int32 count = 0;
	for (int32 i = 0; i < MAX_EFFECTS; i++) {
		if (IsLive(effects[i])) {
			order[count].index = i;
			order[count++].depth = DotProduct(effects[i].pos - view.pos, view.forward);
		}
	}
	std::sort(order, order + count, FarSegmentFirst);
	numLobes = 0;
	for (int32 i = 0; i < count; i++) {
		const Effect &effect = effects[order[i].index];
		RenderWave(effect, view, segments, true);
		BuildCloud(effect, view, detail);
	}
	RenderLobes(view);
}

void CNuclearBombFX::DrawFlash()
{
	View view;
	if (GetActiveCount() == 0 || !GetView(view))
		return;
	float alpha = 0.0f;
	for (int32 i = 0; i < MAX_EFFECTS; i++) {
		if (!IsLive(effects[i]))
			continue;
		float age = Age(effects[i]);
		if (age >= FX_FLASH_SECONDS)
			continue;
		float distance = (effects[i].pos - view.pos).Magnitude();
		float attenuation = Saturate(1.0f - distance / FX_RADIUS_METRES);
		float flash = 168.0f * attenuation * attenuation * (1.0f - Smooth(0.02f, FX_FLASH_SECONDS, age));
		alpha = Max(alpha, flash);
	}
	if (alpha < 0.5f)
		return;
	RenderStateGuard guard;
	BindTexture(nil);
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void *)FALSE);
	RwIm2DVertex vertices[4];
	const float x[] = { 0.0f, SCREEN_WIDTH, SCREEN_WIDTH, 0.0f };
	const float y[] = { 0.0f, 0.0f, SCREEN_HEIGHT, SCREEN_HEIGHT };
	float recip = 1.0f / view.nearClip;
	for (int32 i = 0; i < 4; i++) {
		RwIm2DVertexSetScreenX(&vertices[i], x[i]);
		RwIm2DVertexSetScreenY(&vertices[i], y[i]);
		RwIm2DVertexSetScreenZ(&vertices[i], RwIm2DGetNearScreenZ());
		RwIm2DVertexSetCameraZ(&vertices[i], view.nearClip);
		RwIm2DVertexSetRecipCameraZ(&vertices[i], recip);
		RwIm2DVertexSetIntRGBA(&vertices[i], 255, 239, 211, Byte(alpha));
		RwIm2DVertexSetU(&vertices[i], 0.0f, recip);
		RwIm2DVertexSetV(&vertices[i], 0.0f, recip);
	}
	RwIm2DRenderPrimitive(rwPRIMTYPETRIFAN, vertices, 4);
}
