#include "common.h"
#include "main.h"

#include "General.h"
#include "Timer.h"
#include "Timecycle.h"
#include "Camera.h"
#include "World.h"
#include "Plane.h"
#include "PlaneFracture.h"
#include "Particle.h"

// Airframe break-up after the UE Chaos fracture model: fracture sites are scattered
// over the hull's skin, every site claims the skin nearest to it (a weighted Voronoi
// partition) and the sites then relax onto the area they claimed, so the pieces come
// out compact instead of as long slivers. Each piece is extruded along its boundary
// edges to give it a cut face with real thickness. Skin triangles keep the airliner's
// own livery texture and prelit shading; the cut faces and the voxel core at the blast
// are plain concrete. Culling is off, so both sides of a tumbling chunk are drawn. No
// RenderWare geometry is allocated: fragments are triangle lists drawn with Im3D, so a
// full break-up costs no entities, atomics or geometries.
enum {
	MAX_SOURCE_TRIS = 60000,
	MAX_ATOMICS = 16,
	MAX_HULL_TEX = 8,		// distinct hull material textures the debris carries
	SCRATCH_VERTS = 3072,
	FRAGMENT_LIFE = 15000,
	FRAGMENT_FADE = 1600,
	GROUND_CHECK_INTERVAL = 100,

	VOXEL_BUDGET_MAX = 40,

	MAX_CUT_QUADS = 12000,		// whole break-up budget for the extruded cut faces
	CUT_QUADS_PER_PIECE = 160,

	FRAGMENT_FX_NONE = 0,
	FRAGMENT_FX_FIRE = 1,
	FRAGMENT_FX_SMOKE = 2,
	FRAGMENT_FX_MAX = 24,		// pieces that may burn or smoke at once
	FRAGMENT_FX_FIRE_MS = 140,
	FRAGMENT_FX_SMOKE_MS = 240,

	MAX_TRI_POOLS = 64,		// one triangle pool per appended rain break-up
	LOW_POLY_SKIN_TRIS = 96,
	LOW_POLY_RIM_TRIS = 24
};

static const float VOXEL_SIZE = 0.6f;	// impact zone shatters into 0.6 m blocks
static const float VOXEL_RADIUS = 4.0f;	// only the hull this close to the blast is voxelised

// Performance governor. A few hundred pieces are affordable, but on a slow machine a
// full break-up can drag the frame rate down; when the average frame step stays below
// roughly 21 FPS the far pieces are dropped outright and the survivors are given a
// short life so the debris clears instead of compounding the slowdown.
static const float PERF_LOW_FRAME_STEP = 2.4f;	// ~21 FPS (step = 50/fps)
static const float PERF_OK_FRAME_STEP = 1.9f;	// ~26 FPS, hysteresis exit
static const uint32 PERF_LOW_ENTER_MS = 1500;
static const uint32 PERF_LOW_EXIT_MS = 4000;
static const float PERF_KEEP_RADIUS = 120.0f;	// pieces beyond this are destroyed
static const int32 PERF_KEEP_COUNT = 96;	// closest pieces kept near the camera
static const float PERF_FX_RADIUS = 40.0f;	// farther survivors stop burning/smoking
static const int32 PERF_MAX_NEW_FRAGMENTS = 96;
static const int32 PERF_MAX_FX = 6;
static const uint32 PERF_FRAGMENT_LIFE = 6000;
// Ground cannot be touched while a piece is this high above sea level, so the expensive
// ground query is skipped until it has fallen close to the terrain.
static const float GROUND_CHECK_CEILING = 300.0f;

// The hull's own length is stretched in the distance test, so a site claims a length of
// fuselage rather than a length of wing and the cut runs across the airframe. The sites
// then relax onto the skin they own and take slightly different weights, which is what
// keeps the pieces uneven like a real break-up instead of a regular lattice.
static const int32 VORONOI_RELAX_PASSES = 2;
static const float SITE_AXIAL_STRETCH = 1.45f;
static const float SITE_WEIGHT_MIN = 0.75f;
static const float SITE_WEIGHT_MAX = 1.30f;

struct SFractureSourceTri
{
	CVector p[3];
	float u[3], v[3];	// the hull's own texture coordinates, never re-projected
	CVector normal;		// world geometric normal of the hull triangle
	float area;
	uint8 shade[3];		// sun on the hull's own vertex normal, 0..255
	int8 texSlot;		// index into ms_aHullTex, or -1 when the mesh has no texture
};

// A fragment triangle in the fragment's own frame. Skin triangles keep the hull's
// prelit shade and the livery coordinates they were cut from; cut faces are flat
// concrete and are drawn without a texture.
struct SFractureTri
{
	CVector p[3];	// relative to the fragment centre
	float u[3], v[3];
	uint8 shade[3];
	int8 texSlot;
};

// One occupied voxel of the impact zone, in the airframe's own frame.
struct SVoxelCell
{
	int32 key;
	int32 ix, iy, iz;
};

// One boundary edge of a piece, in world space: a-b is the skin edge, the normal is the
// hull triangle's own, and the rim is extruded backwards along it.
struct SRimEdge
{
	CVector a, b, normal;
};

struct SEdgeEntry
{
	uint32 keyA, keyB;
	int32 tri, edge;
};

struct SFractureFragment
{
	SFractureTri *tris;
	int32 numTris;
	int32 numSkinTris;	// leading triangles drawn with the hull texture
	uint16 texFirst[MAX_HULL_TEX + 1];	// skin triangles grouped by material texture
	uint16 texCount[MAX_HULL_TEX + 1];
	float radius;		// bounding radius around pos, used to cull the piece
	CVector pos, vel;
	CVector ax, ay, az;	// world basis
	CVector spin;		// rad/tick about world axes
	float groundZ;
	float fxScale;
	uint32 dieTime;
	uint32 nextGroundCheck;
	uint32 nextFx;
	uint8 fxKind;		// FRAGMENT_FX_*: this piece burns, smokes or is just metal
	bool active;
	bool settled;		// resting on the ground: no more physics or ground queries
};

static SFractureFragment aFragments[CFragmentDebris::MAX_FRAGMENTS];
static int32 ms_numFragments;
static RwTexture *ms_aHullTex[MAX_HULL_TEX];
static int32 ms_numHullTex;
static SFractureTri *ms_apTriPools[MAX_TRI_POOLS];
static int32 ms_numTriPools;
static RpAtomic *ms_aAtomics[MAX_ATOMICS];
static int32 ms_numAtomics;
static RwIm3DVertex ms_aScratch[SCRATCH_VERTS];
static RwImVertexIndex ms_aScratchIndices[SCRATCH_VERTS];
static int32 ms_nScratch;

// Frame pacing, averaged over roughly one second so a single hitch or a loading stall
// does not trip the governor.
static bool ms_bLowPerformance;
static float ms_fAverageFrameStep = 50.0f / 30.0f;
static uint32 ms_nLowPerfSince;
static uint32 ms_nGoodPerfSince;

// How many pieces the hull gives way into: even a gentle ground loop throws well over a
// hundred chunks because the Voronoi cells are small, and a dive into a building almost
// dissolves the aircraft.
static int32
PlannedCellCount(float energy)
{
	energy = clamp(energy, 0.0f, 1.0f);
	int32 cells = clamp(int32(160.0f + 120.0f * energy), 120, 320);
	if(ms_bLowPerformance)
		cells = Min(cells, PERF_MAX_NEW_FRAGMENTS);
	return cells;
}

// Every piece lives exactly fifteen seconds; the last 1.6 s of that are spent fading out.
static uint32
FragmentDieTime(uint32 now)
{
	return now + (ms_bLowPerformance ? PERF_FRAGMENT_LIFE : FRAGMENT_LIFE);
}

// Roughly a fifth of the pieces burn and a fifth drag smoke behind them; rolled per
// piece so the cloud always carries a few burning chunks instead of one uniform sheet.
static uint8
FragmentFxKind(int32 roll, bool lightFire)
{
	// Rain hulls use a much smaller fire share: ten simultaneous break-ups put
	// dozens of burning chunks in the sky, which reads as stray fireballs.
	int32 fireCut = lightFire ? 4 : 20;
	int32 smokeCut = lightFire ? 14 : 40;
	if(roll < fireCut)
		return FRAGMENT_FX_FIRE;
	if(roll < smokeCut)
		return FRAGMENT_FX_SMOKE;
	return FRAGMENT_FX_NONE;
}

// Voxel grid coordinates of a point given in the airframe's frame.
static int32
VoxelCoord(float local, float size)
{
	return int32(floorf(local / size));
}

// Packs a voxel coordinate triple into one key; 10 bits per axis covers +-512 cells,
// far more than any vehicle needs.
static int32
VoxelKey(int32 ix, int32 iy, int32 iz)
{
	return ((ix + 512) & 1023) | (((iy + 512) & 1023) << 10) | (((iz + 512) & 1023) << 20);
}

static int32
VoxelBudget(int32 plannedCells)
{
	return clamp(plannedCells * 2 / 5, 12, int32(VOXEL_BUDGET_MAX));
}

// The debris keeps the hull's own materials. Each distinct texture gets a slot so the
// renderer can bind a livery sheet once for the whole cloud instead of per piece.
static int32
HullTextureSlot(RwTexture *tex)
{
	if(tex == nil)
		return -1;
	for(int32 i = 0; i < ms_numHullTex; i++)
		if(ms_aHullTex[i] == tex)
			return i;
	if(ms_numHullTex >= MAX_HULL_TEX)
		return -1;
	ms_aHullTex[ms_numHullTex] = RwTextureAddRef(tex);
	return ms_numHullTex++;
}

// Range table index: 0 is "no texture", texture slot s is s + 1.
static int32
HullSlotIndex(int8 slot)
{
	return slot < 0 ? 0 : int32(slot) + 1;
}

// --- the fracture sites ------------------------------------------------------------
// Area-weighted site pick: a binary search into the hull's cumulative skin area.
static int32
PickSiteTriangle(const float *cumulative, int32 num, float roll)
{
	int32 lo = 0, hi = num - 1;
	while(lo < hi){
		int32 mid = (lo + hi) / 2;
		if(cumulative[mid] < roll)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

// Distance to a fracture site, with the airframe's long axis stretched so the partition
// cuts across the fuselage instead of running along it.
static float
VoronoiScore(const CVector &p, const CVector &site, float weight, int32 axialAxis, float axialStretch)
{
	CVector d = p - site;
	if(axialAxis == 0)
		d.x *= axialStretch;
	else if(axialAxis == 1)
		d.y *= axialStretch;
	else
		d.z *= axialStretch;
	return d.MagnitudeSqr() / Max(weight, 0.05f);
}

// Every hull triangle belongs to the site with the best weighted distance: a weighted
// Voronoi diagram of the skin.
static void
AssignVoronoiSites(const CVector *p, int32 num, const CVector *sites, const float *weights,
                   int32 numSites, int32 axialAxis, float axialStretch, int32 *cell)
{
	for(int32 i = 0; i < num; i++){
		int32 best = 0;
		float bestScore = 1.0e30f;
		for(int32 s = 0; s < numSites; s++){
			float score = VoronoiScore(p[i], sites[s], weights[s], axialAxis, axialStretch);
			if(score < bestScore){
				bestScore = score;
				best = s;
			}
		}
		cell[i] = best;
	}
}

// One Lloyd step: each site drops onto the area-weighted centre of the skin it claimed.
// This is what evens the pieces out and stops a stray site owning a long thin strip.
static void
RelaxVoronoiSites(const CVector *p, const float *areas, const int32 *cell, int32 num,
                  CVector *sites, int32 numSites)
{
	CVector sum[CFragmentDebris::MAX_FRAGMENTS];
	float weightSum[CFragmentDebris::MAX_FRAGMENTS];
	for(int32 s = 0; s < numSites; s++){
		sum[s] = CVector(0.0f, 0.0f, 0.0f);
		weightSum[s] = 0.0f;
	}
	for(int32 i = 0; i < num; i++){
		sum[cell[i]] += p[i] * areas[i];
		weightSum[cell[i]] += areas[i];
	}
	for(int32 s = 0; s < numSites; s++)
		if(weightSum[s] > 1.0e-6f)
			sites[s] = sum[s] * (1.0f / weightSum[s]);
}

// Chaos scatters its fracture sites through the volume; the hull is a shell, so the
// sites sit on the skin: an area-weighted random triangle, pushed inwards off its face,
// with a little jitter and a weight of its own so the pieces are never uniform.
static void
SeedVoronoiSites(const SFractureSourceTri *src, const CVector *local, const float *cumulative,
                 float totalArea, int32 numSource, int32 numSites, CVector *sites, float *weights)
{
	for(int32 s = 0; s < numSites; s++){
		float roll = CGeneral::GetRandomNumberInRange(0.0f, totalArea);
		int32 t = PickSiteTriangle(cumulative, numSource, roll);
		CVector site = local[t] - src[t].normal * CGeneral::GetRandomNumberInRange(0.05f, 0.30f);
		site += CVector(CGeneral::GetRandomNumberInRange(-0.25f, 0.25f),
		                CGeneral::GetRandomNumberInRange(-0.25f, 0.25f),
		                CGeneral::GetRandomNumberInRange(-0.25f, 0.25f));
		sites[s] = site;
		weights[s] = CGeneral::GetRandomNumberInRange(SITE_WEIGHT_MIN, SITE_WEIGHT_MAX);
	}
}

// Small pieces are lighter: the same blast impulse throws them further and spins
// them faster, which is what stops every chunk from moving in lockstep.
static float
FragmentMassFactor(float area, float avgArea)
{
	if(area < 1.0e-4f || avgArea < 1.0e-4f)
		return 1.0f;
	return clamp(Sqrt(avgArea / area), 0.4f, 2.5f);
}

// v = v_body + omega x r, then the blast impulse, then a little scatter.
static CVector
ComputeFragmentVelocity(CVector bodyVel, CVector bodySpin, CVector r, CVector centre,
                        CVector blastPos, float energy, float massFactor, CVector scatter)
{
	CVector v = bodyVel + CrossProduct(bodySpin, r);
	CVector radial = centre - blastPos;
	float dist = radial.Magnitude();
	if(dist > 0.01f)
		radial = radial * (1.0f / dist);
	else
		radial = CVector(0.0f, 0.0f, 1.0f);
	float burst = (0.12f + 0.30f * energy) * massFactor / (1.0f + dist / 16.0f);
	v += radial * burst;
	v.z += (0.04f + 0.12f * energy) * massFactor;
	return v + scatter;
}

static uint8
ComputeVertexShade(CVector normal, CVector sun, int32 prelitShade)
{
	float ndl = DotProduct(normal, sun);
	float lit = 0.35f + 0.65f * (ndl > 0.0f ? ndl : 0.0f);
	return clamp(int32(lit * float(prelitShade)), 0, 255);
}

static CVector
RotateVector(const CVector &v, const CVector &axis, float s, float c)
{
	return v * c + axis * (DotProduct(axis, v) * (1.0f - c)) + CrossProduct(axis, v) * s;
}

static CVector
TransformPoint(const rw::Matrix *m, const rw::V3d &v)
{
	return CVector(m->pos.x, m->pos.y, m->pos.z) +
	       CVector(m->right.x, m->right.y, m->right.z) * v.x +
	       CVector(m->up.x, m->up.y, m->up.z) * v.y +
	       CVector(m->at.x, m->at.y, m->at.z) * v.z;
}

static CVector
TransformDir(const rw::Matrix *m, const rw::V3d &v)
{
	return CVector(m->right.x, m->right.y, m->right.z) * v.x +
	       CVector(m->up.x, m->up.y, m->up.z) * v.y +
	       CVector(m->at.x, m->at.y, m->at.z) * v.z;
}

// Expresses a world point in the airframe's frame at break-up time.
static CVector
ToAirframe(const CVector &p, const CVector &origin, const CVector &bx, const CVector &by, const CVector &bz)
{
	CVector d = p - origin;
	return CVector(DotProduct(d, bx), DotProduct(d, by), DotProduct(d, bz));
}

// --- cut faces ---------------------------------------------------------------------
// Writes one quad (as two triangles) of concrete cut face. Cut faces are inside the
// hull, so they are drawn untextured and a little darker than the skin.
static void
AddCutQuad(SFractureTri *tris, int32 &w, const CVector &a, const CVector &b, const CVector &c,
           const CVector &d, float shade)
{
	CVector pts[4] = { a, b, c, d };
	SFractureTri &t0 = tris[w++];
	SFractureTri &t1 = tris[w++];
	t0.p[0] = pts[0]; t0.p[1] = pts[1]; t0.p[2] = pts[2];
	t1.p[0] = pts[0]; t1.p[1] = pts[2]; t1.p[2] = pts[3];
	uint8 grey = uint8(clamp(int32(150.0f * shade), 0, 255));
	for(int32 q = 0; q < 2; q++){
		SFractureTri &t = q ? t1 : t0;
		t.texSlot = -1;
		for(int32 v = 0; v < 3; v++){
			t.u[v] = 0.0f;
			t.v[v] = 0.0f;
			t.shade[v] = grey;
		}
	}
}

// Closes a voxel chunk with its six concrete faces: the block shows solid metal on every
// side instead of a hollow shell of skin.
static void
AddCutBox(SFractureTri *tris, int32 &w, float hx, float hy, float hz,
          const CVector &basisX, const CVector &basisY, const CVector &basisZ,
          const CVector &sun)
{
	CVector face[6] = {
		CVector( 1, 0, 0), CVector(-1, 0, 0), CVector(0, 1, 0),
		CVector(0,-1, 0), CVector(0, 0, 1), CVector(0, 0,-1)
	};
	CVector quad[6][4] = {
		{ CVector( hx,-hy,-hz), CVector( hx, hy,-hz), CVector( hx, hy, hz), CVector( hx,-hy, hz) },
		{ CVector(-hx,-hy,-hz), CVector(-hx,-hy, hz), CVector(-hx, hy, hz), CVector(-hx, hy,-hz) },
		{ CVector(-hx, hy,-hz), CVector(-hx, hy, hz), CVector( hx, hy, hz), CVector( hx, hy,-hz) },
		{ CVector(-hx,-hy,-hz), CVector( hx,-hy,-hz), CVector( hx,-hy, hz), CVector(-hx,-hy, hz) },
		{ CVector(-hx,-hy, hz), CVector( hx,-hy, hz), CVector( hx, hy, hz), CVector(-hx, hy, hz) },
		{ CVector(-hx,-hy,-hz), CVector(-hx, hy,-hz), CVector( hx, hy,-hz), CVector( hx,-hy,-hz) }
	};
	for(int32 f = 0; f < 6; f++){
		CVector worldNormal = basisX * face[f].x + basisY * face[f].y + basisZ * face[f].z;
		float shade = float(ComputeVertexShade(worldNormal, sun, 255)) / 255.0f;
		AddCutQuad(tris, w, quad[f][0], quad[f][1], quad[f][2], quad[f][3], shade);
	}
}

// Quantised vertex key at 5 cm, so duplicated vertices along a material seam still weld
// into one edge and the rim only runs along real cut seams and open silhouette edges.
static int32
WeldKey(const CVector &p)
{
	int32 x = int32(floorf(p.x * 20.0f + 0.5f) + 512.0f) & 1023;
	int32 y = int32(floorf(p.y * 20.0f + 0.5f) + 512.0f) & 1023;
	int32 z = int32(floorf(p.z * 20.0f + 0.5f) + 512.0f) & 1023;
	return x | (y << 10) | (z << 20);
}

static int
CompareEdgeEntries(const void *pa, const void *pb)
{
	const SEdgeEntry *a = (const SEdgeEntry *)pa;
	const SEdgeEntry *b = (const SEdgeEntry *)pb;
	if(a->keyA != b->keyA)
		return a->keyA < b->keyA ? -1 : 1;
	if(a->keyB != b->keyB)
		return a->keyB < b->keyB ? -1 : 1;
	return 0;
}

// Only atomics the vehicle actually draws are cut up; hidden parts (the gunship keeps
// a pair of dummy wheel atomics switched off) must not appear as debris.
static RpAtomic *
CollectRenderAtomic(RpAtomic *atomic, void *data)
{
	if((RpAtomicGetFlags(atomic) & rpATOMICRENDER) && ms_numAtomics < MAX_ATOMICS)
		ms_aAtomics[ms_numAtomics++] = atomic;
	return atomic;
}

static int32
CountGeometryTris(RpGeometry *geo)
{
	if(geo == nil || geo->meshHeader == nil)
		return 0;
	int32 n = 0;
	rw::Mesh *mesh = geo->meshHeader->getMeshes();
	for(uint32 i = 0; i < geo->meshHeader->numMeshes; i++, mesh++){
		if(mesh->numIndices < 3)
			continue;
		if(geo->meshHeader->flags == rw::MeshHeader::TRISTRIP)
			n += mesh->numIndices - 2;
		else
			n += mesh->numIndices / 3;
	}
	return n;
}

// Reads the hull triangles once, in world space, together with the coordinates of the
// livery they sample. The hull is a shell: its triangles are what a break-up can show,
// so keeping them whole and keeping their own UVs preserves both the charring
// continuity and the paint across a tear.
static int32
FillSourceTris(SFractureSourceTri *dst, int32 maxTris, CVector sun)
{
	int32 n = 0;
	for(int32 a = 0; a < ms_numAtomics; a++){
		RpGeometry *geo = RpAtomicGetGeometry(ms_aAtomics[a]);
		if(geo == nil || geo->meshHeader == nil)
			continue;
		rw::MorphTarget *morph = geo->morphTargets;
		if(morph == nil || morph->vertices == nil)
			continue;
		int32 numVerts = geo->numVertices;
		rw::RGBA *prelit = geo->colors;
		rw::TexCoords *uv = geo->texCoords[0];
		rw::Matrix *ltm = RwFrameGetLTM(RpAtomicGetFrame(ms_aAtomics[a]));
		rw::Mesh *mesh = geo->meshHeader->getMeshes();
		bool strip = geo->meshHeader->flags == rw::MeshHeader::TRISTRIP;

		for(uint32 m = 0; m < geo->meshHeader->numMeshes && n < maxTris; m++, mesh++){
			if(mesh->numIndices < 3)
				continue;
			// Every mesh keeps the material it had on the hull, so its pieces sample the
			// same sheet of livery. A mesh without UVs stays untextured rather than
			// sampling one corner of the texture.
			int8 texSlot = mesh->material ? int8(HullTextureSlot(RpMaterialGetTexture(mesh->material))) : -1;
			if(uv == nil)
				texSlot = -1;
			uint32 k = 0;
			while(k + 2 < mesh->numIndices && n < maxTris){
				uint16 idx[3];
				if(strip){
					idx[0] = mesh->indices[k];
					idx[1] = mesh->indices[k + 1 + (k & 1)];
					idx[2] = mesh->indices[k + 2 - (k & 1)];
					k++;
				}else{
					idx[0] = mesh->indices[k];
					idx[1] = mesh->indices[k+1];
					idx[2] = mesh->indices[k+2];
					k += 3;
				}
				if(idx[0] >= numVerts || idx[1] >= numVerts || idx[2] >= numVerts)
					continue;

				SFractureSourceTri &t = dst[n];
				t.texSlot = texSlot;
				for(int32 v = 0; v < 3; v++){
					t.p[v] = TransformPoint(ltm, morph->vertices[idx[v]]);
					CVector normal = morph->normals ?
						TransformDir(ltm, morph->normals[idx[v]]) : CVector(0.0f, 0.0f, 1.0f);
					float len = normal.Magnitude();
					if(len > 0.0001f)
						normal = normal * (1.0f / len);
					int32 prelitShade = prelit ? prelit[idx[v]].red : 255;
					t.shade[v] = ComputeVertexShade(normal, sun, prelitShade);
					if(texSlot >= 0){
						t.u[v] = uv[idx[v]].u;
						t.v[v] = uv[idx[v]].v;
					}else{
						t.u[v] = 0.0f;
						t.v[v] = 0.0f;
					}
				}
				CVector geoNormal = CrossProduct(t.p[1] - t.p[0], t.p[2] - t.p[0]);
				float geoLen = geoNormal.Magnitude();
				t.area = 0.5f * geoLen;
				t.normal = geoLen > 1.0e-6f ? geoNormal * (1.0f / geoLen) : CVector(0.0f, 0.0f, 1.0f);
				n++;
			}
		}
	}
	return n;
}

void
CFragmentDebris::Clear(void)
{
	for(int32 i = 0; i < ms_numFragments; i++){
		aFragments[i].tris = nil;
		aFragments[i].active = false;
	}
	ms_numFragments = 0;
	// Every fragment points into one of the per-break-up pools.
	for(int32 p = 0; p < ms_numTriPools; p++){
		delete[] ms_apTriPools[p];
		ms_apTriPools[p] = nil;
	}
	ms_numTriPools = 0;
	for(int32 i = 0; i < ms_numHullTex; i++){
		RwTextureDestroy(ms_aHullTex[i]);
		ms_aHullTex[i] = nil;
	}
	ms_numHullTex = 0;
}

void
CFragmentDebris::Shatter(CVehicle *veh, CVector blastPos, float energy, int32 requestedCells,
                        bool lightFire, bool append, bool lowPoly)
{
	if(!append)
		Clear();
	int32 fragStart = append ? ms_numFragments : 0;
	if(fragStart >= int32(CFragmentDebris::MAX_FRAGMENTS))
		return;
	if(veh == nil || veh->m_rwObject == nil)
		return;
	if(RwObjectGetType(veh->m_rwObject) != rpCLUMP)
		return;
	RpClump *clump = (RpClump*)veh->m_rwObject;

	// The frames' LTMs are what the renderer last used; refresh before reading them.
	RwFrameUpdateObjects(RpClumpGetFrame(clump));

	ms_numAtomics = 0;
	RpClumpForAllAtomics(clump, CollectRenderAtomic, nil);
	if(ms_numAtomics == 0)
		return;

	// The pieces keep the aircraft's own livery; FillSourceTris holds a reference to every
	// hull material texture the pieces sample until the debris is cleared.
	int32 numSource = 0;
	for(int32 a = 0; a < ms_numAtomics; a++)
		numSource += CountGeometryTris(RpAtomicGetGeometry(ms_aAtomics[a]));
	if(numSource < 8 || numSource > MAX_SOURCE_TRIS)
		return;

	CVector sun = CTimeCycle::GetSunDirection();
	float sunLen = sun.Magnitude();
	sun = sunLen > 0.0001f ? sun * (1.0f / sunLen) : CVector(0.0f, 0.0f, 1.0f);

	SFractureSourceTri *src = new SFractureSourceTri[numSource];
	numSource = FillSourceTris(src, numSource, sun);
	if(numSource < 8){
		delete[] src;
		if(!append) Clear();
		return;
	}

	CVector planePos = veh->GetPosition();
	CVector basisX = veh->GetRight();
	CVector basisY = veh->GetForward();
	CVector basisZ = veh->GetUp();

	CVector *centres = new CVector[numSource];
	CVector *local = new CVector[numSource];
	float *triArea = new float[numSource];
	float *cumulative = new float[numSource];
	int32 *cellOf = new int32[numSource];
	int32 *voxelOf = new int32[numSource];
	int32 i;
	float xMin = 1.0e9f, xMax = -1.0e9f, yMin = 1.0e9f, yMax = -1.0e9f, zMin = 1.0e9f, zMax = -1.0e9f;
	for(i = 0; i < numSource; i++){
		centres[i] = (src[i].p[0] + src[i].p[1] + src[i].p[2]) / 3.0f;
		local[i] = ToAirframe(centres[i], planePos, basisX, basisY, basisZ);
		triArea[i] = src[i].area;
		xMin = Min(xMin, local[i].x); xMax = Max(xMax, local[i].x);
		yMin = Min(yMin, local[i].y); yMax = Max(yMax, local[i].y);
		zMin = Min(zMin, local[i].z); zMax = Max(zMax, local[i].z);
	}

	// The blast core is voxelised: hull triangles within a few metres of the impact
	// are binned into 0.6 m blocks in the airframe's own frame, so those pieces fly
	// as solid blocks with concrete cut faces rather than hollow shell.
	// A caller can ask for a fixed piece count (the gunship's hundred); otherwise the
	// hit energy sizes the break-up.
	int32 plannedCells = requestedCells > 0 ? clamp(requestedCells, 8, int32(CFragmentDebris::MAX_FRAGMENTS))
	                                        : PlannedCellCount(energy);
	if(ms_bLowPerformance)
		plannedCells = Min(plannedCells, PERF_MAX_NEW_FRAGMENTS);
	int32 numVoxels = 0;
	int32 voxelBudget = lowPoly ? 0 : VoxelBudget(plannedCells);
	SVoxelCell cells[VOXEL_BUDGET_MAX];
	float radiusSqr = SQR(VOXEL_RADIUS);
	for(i = 0; i < numSource; i++){
		voxelOf[i] = -1;
		if((centres[i] - blastPos).MagnitudeSqr() > radiusSqr)
			continue;
		int32 ix = VoxelCoord(local[i].x, VOXEL_SIZE);
		int32 iy = VoxelCoord(local[i].y, VOXEL_SIZE);
		int32 iz = VoxelCoord(local[i].z, VOXEL_SIZE);
		int32 key = VoxelKey(ix, iy, iz);
		int32 cell = -1;
		for(int32 c = 0; c < numVoxels; c++)
			if(cells[c].key == key){
				cell = c;
				break;
			}
		if(cell < 0){
			if(numVoxels >= voxelBudget)
				continue;
			cell = numVoxels++;
			cells[cell].key = key;
			cells[cell].ix = ix;
			cells[cell].iy = iy;
			cells[cell].iz = iz;
		}
		voxelOf[i] = cell;
	}

	// Sites may only land on skin the voxel core does not already own, and the
	// cumulative area table keeps the pick proportional to the triangles' real area.
	float totalArea = 0.0f;
	for(i = 0; i < numSource; i++){
		if(voxelOf[i] < 0)
			totalArea += triArea[i];
		cumulative[i] = totalArea;
	}
	float *relaxAreas = new float[numSource];
	for(i = 0; i < numSource; i++)
		relaxAreas[i] = voxelOf[i] >= 0 ? 0.0f : triArea[i];

	CVector hullSize(xMax - xMin, yMax - yMin, zMax - zMin);
	int32 axialAxis = 0;
	if(hullSize.y > hullSize.x && hullSize.y >= hullSize.z)
		axialAxis = 1;
	else if(hullSize.z > hullSize.x)
		axialAxis = 2;

	int32 wantSites = lowPoly
		? clamp(plannedCells - numVoxels, 1, int32(CFragmentDebris::MAX_FRAGMENTS) - numVoxels)
		: clamp(plannedCells - numVoxels, 8, int32(CFragmentDebris::MAX_FRAGMENTS) - numVoxels);
	CVector sites[CFragmentDebris::MAX_FRAGMENTS];
	float weights[CFragmentDebris::MAX_FRAGMENTS];
	int32 *siteOf = new int32[numSource];
	SeedVoronoiSites(src, local, cumulative, totalArea, numSource, wantSites, sites, weights);
	for(int32 pass = 0; pass < VORONOI_RELAX_PASSES; pass++){
		AssignVoronoiSites(local, numSource, sites, weights, wantSites, axialAxis, SITE_AXIAL_STRETCH, siteOf);
		RelaxVoronoiSites(local, relaxAreas, siteOf, numSource, sites, wantSites);
	}
	AssignVoronoiSites(local, numSource, sites, weights, wantSites, axialAxis, SITE_AXIAL_STRETCH, siteOf);

	int32 *siteCount = new int32[wantSites];
	for(int32 s = 0; s < wantSites; s++)
		siteCount[s] = 0;
	for(i = 0; i < numSource; i++)
		if(voxelOf[i] < 0)
			siteCount[siteOf[i]]++;
	int32 usedSites = 0;
	int32 *siteIndex = new int32[wantSites];
	for(int32 s = 0; s < wantSites; s++)
		siteIndex[s] = siteCount[s] > 0 ? usedSites++ : -1;

	// wantSites was already capped at the free half of the pool, so the site pieces
	// can never overrun it even when every site owns skin.
	int32 numCells = numVoxels + usedSites;
	if(numCells == 0){
		delete[] src;
		delete[] centres;
		delete[] local;
		delete[] triArea;
		delete[] cumulative;
		delete[] relaxAreas;
		delete[] cellOf;
		delete[] voxelOf;
		delete[] siteOf;
		delete[] siteCount;
		delete[] siteIndex;
		if(!append) Clear();
		return;
	}
	for(i = 0; i < numSource; i++)
		cellOf[i] = voxelOf[i] >= 0 ? voxelOf[i] : numVoxels + siteIndex[siteOf[i]];

	// Boundary edges of every piece are gathered in one welded pass, then extruded
	// along the skin normal to close each piece with a visible cut face.
	int32 *rimCount = new int32[numCells];
	int32 *rimOffset = new int32[numCells + 1];
	int32 *rimFill = new int32[numCells];
	for(i = 0; i < numCells; i++)
		rimCount[i] = 0;

	int32 numEdges = 0;
	SEdgeEntry *edges = new SEdgeEntry[numSource * 3];
	for(i = 0; i < numSource; i++){
		if(src[i].area < 1.0e-7f)
			continue;
		CVector lv[3];
		for(int32 v = 0; v < 3; v++)
			lv[v] = ToAirframe(src[i].p[v], planePos, basisX, basisY, basisZ);
		for(int32 e = 0; e < 3; e++){
			int32 ka = WeldKey(lv[e]);
			int32 kb = WeldKey(lv[(e + 1) % 3]);
			SEdgeEntry &en = edges[numEdges++];
			if(ka <= kb){
				en.keyA = uint32(ka);
				en.keyB = uint32(kb);
			}else{
				en.keyA = uint32(kb);
				en.keyB = uint32(ka);
			}
			en.tri = i;
			en.edge = e;
		}
	}
	qsort(edges, numEdges, sizeof(SEdgeEntry), CompareEdgeEntries);

	uint8 *edgeBoundary = new uint8[numEdges];
	for(i = 0; i < numEdges; i++)
		edgeBoundary[i] = 0;
	int32 rimQuota = clamp(int32(MAX_CUT_QUADS) / Max(numCells, 1) * 2, 16, int32(CUT_QUADS_PER_PIECE));
	int32 rimTotal = 0;
	for(int32 e = 0; e < numEdges; ){
		int32 runEnd = e + 1;
		while(runEnd < numEdges && edges[runEnd].keyA == edges[e].keyA &&
		      edges[runEnd].keyB == edges[e].keyB)
			runEnd++;
		bool boundary = (runEnd - e) == 1;
		if(!boundary)
			for(int32 r = e + 1; r < runEnd && !boundary; r++)
				if(cellOf[edges[r].tri] != cellOf[edges[e].tri])
					boundary = true;
		if(boundary)
			for(int32 r = e; r < runEnd; r++){
				edgeBoundary[r] = 1;
				int32 c = cellOf[edges[r].tri];
				if(c < numVoxels)
					continue;
				if(rimCount[c] >= rimQuota || rimTotal >= int32(MAX_CUT_QUADS))
					continue;
				rimCount[c]++;
				rimTotal++;
			}
		e = runEnd;
	}

	int32 rimStart = 0;
	for(int32 c = 0; c < numCells; c++){
		rimOffset[c] = rimStart;
		rimFill[c] = rimStart;
		rimStart += rimCount[c];
	}
	rimOffset[numCells] = rimStart;
	SRimEdge *rims = new SRimEdge[Max(rimStart, 1)];
	for(int32 r = 0; r < numEdges; r++){
		if(!edgeBoundary[r])
			continue;
		int32 c = cellOf[edges[r].tri];
		if(c < numVoxels)
			continue;
		if(rimFill[c] >= rimOffset[c] + rimCount[c])
			continue;
		const SEdgeEntry &en = edges[r];
		const SFractureSourceTri &st = src[en.tri];
		SRimEdge &re = rims[rimFill[c]++];
		re.a = st.p[en.edge];
		re.b = st.p[(en.edge + 1) % 3];
		re.normal = st.normal;
	}
	delete[] edges;
	delete[] edgeBoundary;

	// One pool per break-up: appended rain debris keeps the pools it already
	// points into, so the pieces survive the next hull's break-up.
	int32 poolSize = lowPoly
		? Max(1, numCells) * (LOW_POLY_SKIN_TRIS + LOW_POLY_RIM_TRIS * 2 + 12)
		: numSource + rimTotal * 2 + numVoxels * 12;
	if(ms_numTriPools >= MAX_TRI_POOLS)
		return;
	SFractureTri *triPool = new SFractureTri[poolSize];
	ms_apTriPools[ms_numTriPools++] = triPool;
	int32 poolUsed = 0;

	// Triangles are grouped per piece: one contiguous patch of skin per site.
	int32 *counts = new int32[numCells];
	int32 *starts = new int32[numCells];
	int32 *cursor = new int32[numCells];
	int32 *order = new int32[numSource];
	for(i = 0; i < numCells; i++)
		counts[i] = 0;
	for(i = 0; i < numSource; i++)
		counts[cellOf[i]]++;
	if(lowPoly){
		// Only cap the rim here. counts[] must stay intact until order[] has
		// been filled: starts[] is derived from it, and capping it earlier used
		// to overflow order[] into neighbouring cells (heap corruption that
		// surfaced as random render stalls).
		for(i = 0; i < numCells; i++){
			if(rimCount[i] > LOW_POLY_RIM_TRIS)
				rimCount[i] = LOW_POLY_RIM_TRIS;
		}
	}
	int32 total = 0;
	for(i = 0; i < numCells; i++){
		starts[i] = total;
		total += counts[i];
	}
	for(i = 0; i < numCells; i++)
		cursor[i] = starts[i];
	for(i = 0; i < numSource; i++)
		order[cursor[cellOf[i]]++] = i;
	delete[] cursor;
	delete[] cellOf;
	delete[] voxelOf;
	delete[] siteOf;
	delete[] siteCount;
	delete[] siteIndex;
	delete[] cumulative;
	delete[] relaxAreas;
	delete[] triArea;
	delete[] local;

	float areas[CFragmentDebris::MAX_FRAGMENTS];
	float radiusOf[CFragmentDebris::MAX_FRAGMENTS];
	int32 used = fragStart;
	for(int32 c = 0; c < numCells && used < int32(CFragmentDebris::MAX_FRAGMENTS); c++){
		if(counts[c] == 0)
			continue;

		bool voxel = c < numVoxels;
		float area = 0.0f;
		CVector centre(0.0f, 0.0f, 0.0f);
		CVector originLocal(0.0f, 0.0f, 0.0f);
		CVector fx = basisX, fy = basisY, fz = basisZ;

		for(i = starts[c]; i < starts[c] + counts[c]; i++){
			const SFractureSourceTri &st = src[order[i]];
			area += st.area;
			centre += ((st.p[0] + st.p[1] + st.p[2]) / 3.0f) * st.area;
		}
		if(area < 1.0e-5f)
			continue;
		centre = centre * (1.0f / area);

		if(voxel){
			const SVoxelCell &vc = cells[c];
			originLocal = CVector((vc.ix + 0.5f) * VOXEL_SIZE, (vc.iy + 0.5f) * VOXEL_SIZE,
			                      (vc.iz + 0.5f) * VOXEL_SIZE);
			centre = planePos + fx * originLocal.x + fy * originLocal.y + fz * originLocal.z;
		}

		SFractureFragment &f = aFragments[used];
		// The cap is applied to the copied triangles only; counts[]/starts[] and
		// order[] stay consistent for the whole hull.
		int32 skinCount = lowPoly ? Min(counts[c], LOW_POLY_SKIN_TRIS) : counts[c];
		f.numTris = skinCount + rimCount[c] * 2 + (voxel ? 12 : 0);
		f.numSkinTris = skinCount;
		f.tris = triPool + poolUsed;
		poolUsed += f.numTris;

		float thickness = 0.05f + 0.10f * CGeneral::GetRandomNumberInRange(0.0f, 1.0f);

		int32 w = 0;
		float ex = 0.0f, ey = 0.0f, ez = 0.0f;
		for(i = starts[c]; i < starts[c] + skinCount; i++){
			const SFractureSourceTri &st = src[order[i]];
			SFractureTri &tt = f.tris[w++];
			tt.texSlot = st.texSlot;
			for(int32 v = 0; v < 3; v++){
				if(voxel){
					CVector lp = ToAirframe(st.p[v], planePos, fx, fy, fz) - originLocal;
					tt.p[v] = lp;
					ex = Max(ex, Abs(lp.x));
					ey = Max(ey, Abs(lp.y));
					ez = Max(ez, Abs(lp.z));
				}else
					tt.p[v] = st.p[v] - centre;
				tt.u[v] = st.u[v];
				tt.v[v] = st.v[v];
				tt.shade[v] = st.shade[v];
			}
		}

		// Group the piece's skin triangles by material, so one texture bind serves every
		// piece that samples it instead of one bind per piece.
		for(int32 t = 1; t < f.numSkinTris; t++){
			SFractureTri tmp = f.tris[t];
			int32 key = HullSlotIndex(tmp.texSlot);
			int32 j = t - 1;
			while(j >= 0 && HullSlotIndex(f.tris[j].texSlot) > key){
				f.tris[j + 1] = f.tris[j];
				j--;
			}
			f.tris[j + 1] = tmp;
		}
		for(int32 s = 0; s <= MAX_HULL_TEX; s++){
			f.texFirst[s] = 0;
			f.texCount[s] = 0;
		}
		for(int32 t = 0; t < f.numSkinTris; t++){
			int32 s = HullSlotIndex(f.tris[t].texSlot);
			if(f.texCount[s] == 0)
				f.texFirst[s] = uint16(t);
			f.texCount[s]++;
		}

		if(voxel){
			float edge = VOXEL_SIZE * 0.5f - 0.03f;
			AddCutBox(f.tris, w,
			          clamp(ex, 0.08f, edge), clamp(ey, 0.08f, edge), clamp(ez, 0.08f, edge),
			          fx, fy, fz, sun);
		}else{
			for(i = rimOffset[c]; i < rimOffset[c] + rimCount[c]; i++){
				const SRimEdge &re = rims[i];
				CVector a = re.a - centre;
				CVector b = re.b - centre;
				CVector a2 = a - re.normal * thickness;
				CVector b2 = b - re.normal * thickness;
				CVector wall = CrossProduct(b - a, a2 - a);
				float len = wall.Magnitude();
				wall = len > 1.0e-6f ? wall * (1.0f / len) : re.normal;
				float shade = float(ComputeVertexShade(wall, sun, 255)) / 255.0f;
				AddCutQuad(f.tris, w, a, b, b2, a2, shade);
			}
		}

		f.pos = centre;
		f.vel = CVector(0.0f, 0.0f, 0.0f);
		f.spin = CVector(0.0f, 0.0f, 0.0f);
		f.ax = fx;
		f.ay = fy;
		f.az = fz;
		f.groundZ = -10000.0f;
		f.nextGroundCheck = 0;
		f.fxKind = FRAGMENT_FX_NONE;
		f.dieTime = 0;
		f.active = true;
		f.settled = false;
		areas[used] = area;
		// How far the piece reaches from its own centre: a piece with a stray triangle
		// far away cannot tumble as fast without its corners outrunning the blast.
		float reach = 0.0f;
		for(int32 t = 0; t < w; t++)
			for(int32 v = 0; v < 3; v++)
				reach = Max(reach, f.tris[t].p[v].Magnitude());
		radiusOf[used] = reach;
		f.radius = reach;
		used++;
	}
	delete[] order;
	delete[] starts;
	delete[] counts;
	delete[] rimCount;
	delete[] rimOffset;
	delete[] rimFill;
	delete[] rims;
	delete[] src;
	delete[] centres;

	if(used == fragStart){
		delete[] triPool;
		ms_apTriPools[ms_numTriPools - 1] = nil;
		ms_numTriPools--;
		if(!append) Clear();
		return;
	}

	float areaTotal = 0.0f;
	for(i = fragStart; i < used; i++)
		areaTotal += areas[i];
	float avgArea = areaTotal / Max(used - fragStart, 1);

	uint32 now = CTimer::GetTimeInMilliseconds();
	CVector bodyVel = veh->GetMoveSpeed();
	CVector bodySpin = veh->GetTurnSpeed();
	float clampedEnergy = clamp(energy, 0.0f, 1.0f);

	int32 fxUsed = 0;
	for(i = fragStart; i < used; i++){
		SFractureFragment &f = aFragments[i];
		float massFactor = FragmentMassFactor(areas[i], avgArea);
		CVector r = f.pos - planePos;
		// A wider, uneven scatter on top of the radial blast so neighbouring pieces part
		// in visibly different directions instead of drifting off as one sheet.
		CVector scatter(CGeneral::GetRandomNumberInRange(-0.06f, 0.06f),
		                CGeneral::GetRandomNumberInRange(-0.06f, 0.06f),
		                CGeneral::GetRandomNumberInRange(-0.02f, 0.08f));
		f.vel = ComputeFragmentVelocity(bodyVel, bodySpin, r, f.pos, blastPos,
		                                clampedEnergy, massFactor, scatter);

		CVector axis(CGeneral::GetRandomNumberInRange(-1.0f, 1.0f),
		             CGeneral::GetRandomNumberInRange(-1.0f, 1.0f),
		             CGeneral::GetRandomNumberInRange(-1.0f, 1.0f));
		float axisLen = axis.Magnitude();
		axis = axisLen > 0.01f ? axis * (1.0f / axisLen) : CVector(0.0f, 0.0f, 1.0f);
		float rate = (0.04f + 0.14f * CGeneral::GetRandomNumberInRange(0.0f, 1.0f)) * massFactor;
		rate = Min(rate, 0.45f / Max(radiusOf[i], 0.5f));
		f.spin = axis * rate;

		// Fire and smoke are dealt out at random, capped so the particle pool survives.
		int32 fxCap = ms_bLowPerformance ? PERF_MAX_FX : int32(FRAGMENT_FX_MAX);
		uint8 kind = fxUsed < fxCap ? FragmentFxKind(CGeneral::GetRandomNumber() % 100, lightFire) : uint8(FRAGMENT_FX_NONE);
		if(kind != FRAGMENT_FX_NONE)
			fxUsed++;
		f.fxKind = kind;
		f.fxScale = CGeneral::GetRandomNumberInRange(0.6f, 1.4f);
		f.nextFx = now + uint32(CGeneral::GetRandomNumber() % 200);
		// Stagger the first ground probe too: a whole break-up querying the ground on the
		// same frame is a needless hitch right when the explosion is already expensive.
		f.nextGroundCheck = now + uint32(CGeneral::GetRandomNumber() % GROUND_CHECK_INTERVAL);

		f.dieTime = FragmentDieTime(now);
	}
	ms_numFragments = used;
}

// A burning or smoking piece throws a small particle from its own centre on a fixed
// cadence, so the trail rides along with the chunk instead of staying at the blast.
static void
EmitFragmentFx(SFractureFragment &f)
{
	uint32 now = CTimer::GetTimeInMilliseconds();
	if(f.fxKind == FRAGMENT_FX_NONE || now < f.nextFx)
		return;

	if(f.fxKind == FRAGMENT_FX_FIRE){
		CParticle::AddParticle(PARTICLE_CARFLAME, f.pos,
		                       CVector(CGeneral::GetRandomNumberInRange(-0.02f, 0.02f),
		                               CGeneral::GetRandomNumberInRange(-0.02f, 0.02f), 0.05f),
		                       nil, CGeneral::GetRandomNumberInRange(1.4f, 2.8f) * f.fxScale, 0, 0, 0, 550);
		f.nextFx = now + FRAGMENT_FX_FIRE_MS;
	}else{
		CParticle::AddParticle(PARTICLE_FIREBALL_SMOKE, f.pos, CVector(0.0f, 0.0f, 0.04f), nil,
		                       CGeneral::GetRandomNumberInRange(2.0f, 4.0f) * f.fxScale,
		                       CRGBA(70, 66, 62, 255), 0, 0, 0, 1500);
		f.nextFx = now + FRAGMENT_FX_SMOKE_MS;
	}
}

// Sustained low frame rate: throw away the pieces that are too far away to matter,
// shorten the life of the rest and stop the distant ones from spawning particles.
static void
EnterLowPerformance(uint32 now)
{
	ms_bLowPerformance = true;
	ms_nLowPerfSince = 0;
	ms_nGoodPerfSince = 0;

	// Below roughly 15 FPS the debris itself is the emergency: drop the whole cloud.
	if(ms_fAverageFrameStep > 3.3f){
		CFragmentDebris::Clear();
		return;
	}

	CVector cam = TheCamera.GetPosition();
	float keepSqr = SQR(PERF_KEEP_RADIUS);

	// Rank the pieces near the camera and keep only the closest PERF_KEEP_COUNT. A crash
	// right in front of the player otherwise leaves the whole cloud in view and the slow
	// frame rate would never recover.
	float aDist[CFragmentDebris::MAX_FRAGMENTS];
	int32 aIndex[CFragmentDebris::MAX_FRAGMENTS];
	int32 count = 0;
	for(int32 i = 0; i < ms_numFragments; i++){
		SFractureFragment &f = aFragments[i];
		if(!f.active)
			continue;
		float d = (f.pos - cam).MagnitudeSqr();
		if(d > keepSqr)
			continue;
		aDist[count] = d;
		aIndex[count] = i;
		count++;
	}
	float keepLimit = keepSqr;
	if(count > PERF_KEEP_COUNT){
		for(int32 a = 0; a < PERF_KEEP_COUNT; a++){
			int32 best = a;
			for(int32 b = a + 1; b < count; b++)
				if(aDist[b] < aDist[best])
					best = b;
			float td = aDist[a]; aDist[a] = aDist[best]; aDist[best] = td;
			int32 ti = aIndex[a]; aIndex[a] = aIndex[best]; aIndex[best] = ti;
		}
		keepLimit = aDist[PERF_KEEP_COUNT - 1];
	}

	float fxSqr = SQR(PERF_FX_RADIUS);
	for(int32 i = 0; i < ms_numFragments; i++){
		SFractureFragment &f = aFragments[i];
		if(!f.active)
			continue;
		float distSqr = (f.pos - cam).MagnitudeSqr();
		if(distSqr > keepSqr || distSqr > keepLimit){
			f.tris = nil;
			f.active = false;
			continue;
		}
		if(f.dieTime > now + 2500)
			f.dieTime = now + 2500;
		if(distSqr > fxSqr)
			f.fxKind = FRAGMENT_FX_NONE;
	}
}

static void
UpdatePerformanceGovernor(uint32 now)
{
	float step = CTimer::GetTimeStepNonClipped();
	if(step <= 0.0f || CTimer::GetIsPaused())
		return;

	// One-second time constant; alpha is the share of this frame's step that feeds in.
	float alpha = Min(1.0f, step * 20.0f / 1000.0f);
	ms_fAverageFrameStep += (step - ms_fAverageFrameStep) * alpha;

	if(!ms_bLowPerformance){
		if(ms_fAverageFrameStep > PERF_LOW_FRAME_STEP){
			if(ms_nLowPerfSince == 0)
				ms_nLowPerfSince = now;
			else if(now - ms_nLowPerfSince >= PERF_LOW_ENTER_MS)
				EnterLowPerformance(now);
		}else{
			ms_nLowPerfSince = 0;
		}
	}else{
		// Even the reduced cloud is too much for the machine: drop it outright.
		if(ms_fAverageFrameStep > 3.3f && ms_numFragments != 0){
			CFragmentDebris::Clear();
			return;
		}
		if(ms_fAverageFrameStep < PERF_OK_FRAME_STEP){
			if(ms_nGoodPerfSince == 0)
				ms_nGoodPerfSince = now;
			else if(now - ms_nGoodPerfSince >= PERF_LOW_EXIT_MS)
				ms_bLowPerformance = false;
		}else{
			ms_nGoodPerfSince = 0;
		}
	}
}

void
CFragmentDebris::Update(void)
{
	uint32 now = CTimer::GetTimeInMilliseconds();
	UpdatePerformanceGovernor(now);

	if(ms_numFragments == 0){
		if(ms_numTriPools > 0)
			Clear();
		return;
	}

	float dt = CTimer::GetTimeStep();
	if(dt <= 0.0f)
		return;
	float damping = Pow(0.998f, dt);
	int32 live = 0;
	for(int32 i = 0; i < ms_numFragments; i++){
		SFractureFragment &f = aFragments[i];
		if(!f.active){
			f.tris = nil;
			continue;
		}
		if(now >= f.dieTime){
			f.tris = nil;
			f.active = false;
			continue;
		}

		// A piece that has come to rest on the ground only keeps its fire/smoke going;
		// there is nothing left to integrate or query until it expires.
		if(f.settled){
			EmitFragmentFx(f);
			if(live != i)
				aFragments[live] = f;
			live++;
			continue;
		}

		f.vel.z -= GRAVITY * dt;
		f.vel *= damping;
		f.pos += f.vel * dt;
		EmitFragmentFx(f);

		float spinRate = f.spin.Magnitude();
		if(spinRate > 0.0001f){
			CVector axis = f.spin * (1.0f / spinRate);
			float s = Sin(spinRate * dt);
			float c = Cos(spinRate * dt);
			f.ax = RotateVector(f.ax, axis, s, c);
			f.ay = RotateVector(f.ay, axis, s, c);
			f.az = RotateVector(f.az, axis, s, c);
		}

		// Ground is checked on a stagger so a full break-up costs a few queries a frame.
		// High pieces skip the query entirely: there is no terrain up there to hit.
		if(now >= f.nextGroundCheck){
			f.nextGroundCheck = now + GROUND_CHECK_INTERVAL;
			if(f.pos.z < GROUND_CHECK_CEILING){
				bool found = false;
				float gz = CWorld::FindGroundZFor3DCoord(f.pos.x, f.pos.y, f.pos.z + 8.0f, &found);
				f.groundZ = found ? gz : -10000.0f;
			}else{
				f.groundZ = -10000.0f;
			}
		}
		if(f.pos.z < f.groundZ + 0.15f){
			f.pos.z = f.groundZ + 0.15f;
			f.vel.z = f.vel.z < -0.01f ? -f.vel.z * 0.25f : 0.0f;
			f.vel.x *= 0.7f;
			f.vel.y *= 0.7f;
			f.spin *= 0.7f;
			if(f.vel.MagnitudeSqr() < 0.0001f){
				f.vel = CVector(0.0f, 0.0f, 0.0f);
				f.spin = CVector(0.0f, 0.0f, 0.0f);
				f.settled = true;
			}
		}

		if(live != i)
			aFragments[live] = f;
		live++;
	}
	ms_numFragments = live;
	if(live == 0)
		Clear();
}

static void
FlushScratch(void)
{
	if(ms_nScratch == 0)
		return;
	// RwIm3DRenderPrimitive is not implemented in this build; the buffer is a plain
	// triangle list, so a linear index list draws it just as well.
	static bool bIndicesReady;
	if(!bIndicesReady){
		for(int32 i = 0; i < SCRATCH_VERTS; i++)
			ms_aScratchIndices[i] = (RwImVertexIndex)i;
		bIndicesReady = true;
	}
	if(RwIm3DTransform(ms_aScratch, ms_nScratch, nil, rwIM3D_VERTEXUV)){
		RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, ms_aScratchIndices, ms_nScratch);
		RwIm3DEnd();
	}
	ms_nScratch = 0;
}

// Submits one range of a piece's triangles. Skin triangles form the leading range and
// use the hull texture; the remaining cut faces are drawn in the untextured pass.
static void
DrawFragmentRange(SFractureFragment &f, int32 first, int32 last, uint8 alpha)
{
	for(int32 t = first; t < last; t++){
		SFractureTri &tri = f.tris[t];
		if(ms_nScratch + 3 > SCRATCH_VERTS)
			FlushScratch();
		for(int32 v = 0; v < 3; v++){
			CVector p = f.pos + f.ax * tri.p[v].x + f.ay * tri.p[v].y + f.az * tri.p[v].z;
			RwIm3DVertexSetPos(&ms_aScratch[ms_nScratch], p.x, p.y, p.z);
			RwIm3DVertexSetU(&ms_aScratch[ms_nScratch], tri.u[v]);
			RwIm3DVertexSetV(&ms_aScratch[ms_nScratch], tri.v[v]);
			// The pieces keep the airliner's own livery; the fire is drawn by the
			// particle trail, not by recolouring the metal.
			RwIm3DVertexSetRGBA(&ms_aScratch[ms_nScratch], tri.shade[v], tri.shade[v],
			                    tri.shade[v], alpha);
			ms_nScratch++;
		}
	}
}

static uint8
FragmentAlpha(SFractureFragment &f, uint32 now)
{
	// Debris fades out instead of popping away while it is drawn.
	uint32 left = f.dieTime > now ? f.dieTime - now : 0;
	float fade = Min(1.0f, float(left) / float(FRAGMENT_FADE));
	return uint8(clamp(int32(fade * 255.0f), 0, 255));
}

void
CFragmentDebris::Render(void)
{
	if(ms_numFragments == 0)
		return;

	uint32 now = CTimer::GetTimeInMilliseconds();
	static uint8 aVisible[CFragmentDebris::MAX_FRAGMENTS];

	// With a couple of hundred pieces most of the cloud is behind the camera after a
	// few seconds, so the pieces are culled once here and never re-tested per batch.
	for(int32 i = 0; i < ms_numFragments; i++){
		SFractureFragment &f = aFragments[i];
		aVisible[i] = f.active && f.tris != nil && TheCamera.IsSphereVisible(f.pos, f.radius + 0.5f);
	}

	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLNONE);

	// Skin: the pieces sample the livery they were cut from, so each hull texture is
	// bound once and every piece's matching range joins that batch.
	for(int32 s = 0; s < ms_numHullTex; s++){
		ms_nScratch = 0;
		RwRenderStateSet(rwRENDERSTATETEXTURERASTER, (void*)RwTextureGetRaster(ms_aHullTex[s]));
		for(int32 i = 0; i < ms_numFragments; i++)
			if(aVisible[i]){
				SFractureFragment &f = aFragments[i];
				int32 r = s + 1;
				if(f.texCount[r] != 0)
					DrawFragmentRange(f, f.texFirst[r], f.texFirst[r] + f.texCount[r], FragmentAlpha(f, now));
			}
		FlushScratch();
	}

	// Untextured batch: skin whose material had no texture, then the concrete cut faces
	// and voxel blocks.
	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nil);
	ms_nScratch = 0;
	for(int32 i = 0; i < ms_numFragments; i++)
		if(aVisible[i]){
			SFractureFragment &f = aFragments[i];
			if(f.texCount[0] != 0)
				DrawFragmentRange(f, f.texFirst[0], f.texFirst[0] + f.texCount[0], FragmentAlpha(f, now));
			DrawFragmentRange(f, f.numSkinTris, f.numTris, FragmentAlpha(f, now));
		}
	FlushScratch();

	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODECULLBACK);
}

bool
CFragmentDebris::IsActive(void)
{
	return ms_numFragments > 0;
}

int32
CFragmentDebris::GetNumFragments(void)
{
	return ms_numFragments;
}

// Half of the hull is jammed into the surface it hit; the other half keeps a
// short ballistic hop and bounces off the ground like ordinary debris. A handful
// of the pinned pieces burn for the same fifteen seconds as the impact fire field.
void
CFragmentDebris::EmbedAtTarget(const CVector &surfacePos, const CVector &surfaceNormal, float spread, int32 maxBurning)
{
	if(ms_numFragments == 0)
		return;

	uint32 now = CTimer::GetTimeInMilliseconds();
	CVector normal = surfaceNormal;
	if(normal.MagnitudeSqr() < 0.0001f)
		normal = CVector(0.0f, 0.0f, 1.0f);
	normal.Normalise();

	CVector tangent1 = CrossProduct(normal, CVector(0.0f, 0.0f, 1.0f));
	if(tangent1.MagnitudeSqr() < 0.0001f)
		tangent1 = CrossProduct(normal, CVector(1.0f, 0.0f, 0.0f));
	tangent1.Normalise();
	CVector tangent2 = CrossProduct(normal, tangent1);
	tangent2.Normalise();

	int32 embedCount = int32(float(ms_numFragments) * 0.5f);
	int32 burning = 0;

	for(int32 i = 0; i < ms_numFragments; i++){
		SFractureFragment &f = aFragments[i];
		if(!f.active)
			continue;

		if(i < embedCount){
			float radius = Sqrt(CGeneral::GetRandomNumberInRange(0.0f, 1.0f)) * spread;
			float angle = CGeneral::GetRandomNumberInRange(0.0f, TWOPI);
			f.pos = surfacePos + tangent1 * (Cos(angle) * radius) +
			        tangent2 * (Sin(angle) * radius) + normal * 0.06f;
			f.vel = CVector(0.0f, 0.0f, 0.0f);
			f.spin = CVector(0.0f, 0.0f, 0.0f);
			f.groundZ = -10000.0f;
			f.nextGroundCheck = now;
			f.settled = true;
			f.dieTime = now + FRAGMENT_LIFE;
			f.fxKind = FRAGMENT_FX_NONE;
			if(burning < maxBurning){
				f.fxKind = FRAGMENT_FX_FIRE;
				f.fxScale = CGeneral::GetRandomNumberInRange(0.7f, 1.3f);
				f.nextFx = now + uint32(CGeneral::GetRandomNumber() % 200);
				burning++;
			}
		}else{
			// The other half keeps a short ballistic hop instead of being pinned.
			// The break-up velocity is replaced by a controlled toss so the pieces
			// land around the impact and visibly bounce without raining from the sky.
			CVector dir = f.vel;
			dir.z = 0.0f;
			if(dir.MagnitudeSqr() < 0.0001f)
				dir = CVector(1.0f, 0.0f, 0.0f);
			else
				dir.Normalise();
			f.vel = dir * CGeneral::GetRandomNumberInRange(0.06f, 0.22f);
			f.vel.z = CGeneral::GetRandomNumberInRange(0.06f, 0.25f);
			f.spin *= 0.5f;
			f.settled = false;
			f.groundZ = -10000.0f;
			f.nextGroundCheck = now + uint32(CGeneral::GetRandomNumber() % GROUND_CHECK_INTERVAL);
		}
	}
}
