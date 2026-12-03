// Vertex-animation-texture bake for the beach crowd. See CrowdVat.h for why the
// crowd moved off billboards.
//
// The transform chain below is deliberately identical to librw's software side
// of uploadSkinMatrices (src/d3d/d3d9skin.cpp:246, the LOCALSPACEMATRICES
// branch): boneMatrix = skinToBone * hierarchyMatrix, then the bind vertex is
// transformed by that matrix with RwV3dTransformPoints, which is a row-vector
// multiply (p * M). Getting this order wrong shears the model, so do not
// "simplify" it.

#include "common.h"

#include "CrowdVat.h"
#include "Streaming.h"
#include "ModelInfo.h"
#include "AnimManager.h"
#include "AnimBlendAssociation.h"
#include "AnimBlendHierarchy.h"
#include "AnimBlendAssocGroup.h"
#include "RpAnimBlend.h"
#include "RwHelper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdarg.h>

int32 CrowdVat::ms_nModels;
SCrowdVatModel CrowdVat::ms_aModels[CROWDVAT_MAX_MODELS];

void
CrowdLog(const char *fmt, ...)
{
	FILE *f = fopen("reVC-beach-event.log", "a");
	if(f == nil)
		return;
	fprintf(f, "[crowd3d] ");
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fprintf(f, "\n");
	fclose(f);
}

// IEEE 754 binary32 -> binary16. Positions are in the -100..100 m range so the
// subnormal path almost never runs, but it is here so a stray 0 does not turn
// into garbage.
static uint16
FloatToHalf(float f)
{
	uint32 u;
	memcpy(&u, &f, 4);
	uint32 sign = (u >> 16) & 0x8000;
	int32 exp = int32((u >> 23) & 0xFF) - 127;
	uint32 mant = u & 0x7FFFFF;

	if(exp > 15)
		return uint16(sign | 0x7C00);		// overflow -> +-inf
	if(exp < -24)
		return uint16(sign);			// underflow -> +-0
	if(exp < -14){
		// subnormal: restore the implicit bit and shift into place
		mant |= 0x800000;
		int32 shift = -14 - exp;
		return uint16(sign | (mant >> (13 + shift)));
	}
	return uint16(sign | uint32(exp + 15) << 10 | (mant >> 13));
}

static void
PushHalf4(uint16 *dst, float x, float y, float z, float w)
{
	dst[0] = FloatToHalf(x);
	dst[1] = FloatToHalf(y);
	dst[2] = FloatToHalf(z);
	dst[3] = FloatToHalf(w);
}

void
CrowdVat::ReleaseModel(SCrowdVatModel &m)
{
	// The bake borrows these from the model's materials, but the crowd keeps
	// drawing after streaming may have unloaded that TXD, so the bake owns a
	// reference to each one. Dropping it here must happen before the model's
	// memory is wiped, or the pointers leak and the reference is kept forever.
	for(int32 i = 0; i < m.numMeshes && i < CROWDVAT_MAX_MESHES; i++)
		if(m.textures[i])
			((rw::Texture*)m.textures[i])->destroy();
	free(m.positions);
	free(m.normals);
	free(m.uvs);
	free(m.indices);
	free(m.frames);
	free(m.idleFrames);
	memset(&m, 0, sizeof(m));
}

bool
CrowdVat::BakeOne(int32 slot, int32 modelId)
{
	SCrowdVatModel &out = ms_aModels[slot];
	memset(&out, 0, sizeof(out));
	out.modelId = modelId;

	if(!CStreaming::HasModelLoaded(modelId))
		return false;
	CBaseModelInfo *modelInfo = CModelInfo::GetModelInfo(modelId);
	if(modelInfo == nil){
		CrowdLog("vat: no model info for %d", modelId);
		return false;
	}

	// A private instance, exactly like the old atlas capture used: the clump the
	// game spawns peds from must not be posed by the bake.
	RpClump *clump = (RpClump*)modelInfo->CreateInstance();
	if(clump == nil){
		CrowdLog("vat: CreateInstance failed for %d", modelId);
		return false;
	}

	RpAnimBlendClumpInit(clump);
	CAnimBlendAssociation *walk = CAnimManager::BlendAnimation(clump, ASSOCGRP_STD,
		ANIM_STD_WALK, 8.0f);
	if(walk == nil){
		CrowdLog("vat: model %d has no WALK animation", modelId);
		RpAnimBlendClumpRemoveAllAssociations(clump);
		RpClumpDestroy(clump);
		return false;
	}
	walk->SetBlend(1.0f, 0.0f);

	RpAtomic *atomic = GetFirstAtomic(clump);
	RpGeometry *geo = atomic ? RpAtomicGetGeometry(atomic) : nil;
	RpSkin *skin = geo ? RpSkinGeometryGetSkin(geo) : nil;
	RpHAnimHierarchy *hier = GetAnimHierarchyFromSkinClump(clump);
	if(geo == nil || skin == nil || hier == nil){
		CrowdLog("vat: model %d geo=%d skin=%d hier=%d", modelId,
			geo ? 1 : 0, skin ? 1 : 0, hier ? 1 : 0);
		RpAnimBlendClumpRemoveAllAssociations(clump);
		RpClumpDestroy(clump);
		return false;
	}

	int32 numVerts = RpGeometryGetNumVertices(geo);
	int32 numBones = RpSkinGetNumBones(skin);
	// librw asserts numBones == hier->numNodes; clamp instead of trusting it so a
	// mismatched model degrades to a partial bake rather than reading past the
	// hierarchy's matrix array once asserts are compiled out.
	if(hier->numNodes < numBones)
		numBones = hier->numNodes;
	if(numVerts <= 0 || numBones <= 0){
		CrowdLog("vat: model %d verts=%d bones=%d", modelId, numVerts, numBones);
		RpAnimBlendClumpRemoveAllAssociations(clump);
		RpClumpDestroy(clump);
		return false;
	}

	// librw keeps the bind pose in morph target 0; there is no flat normals or
	// vertices array on Geometry itself.
	const RwV3d *bindPos = geo->morphTargets[0].vertices;
	const RwV3d *bindNrm = geo->morphTargets[0].normals;
	const RwTexCoords *bindUv = RpGeometryGetVertexTexCoords(geo, rwTEXTURECOORDINATEINDEX0);
	if(bindPos == nil || bindNrm == nil || bindUv == nil){
		CrowdLog("vat: model %d missing bind data pos=%d nrm=%d uv=%d", modelId,
			bindPos ? 1 : 0, bindNrm ? 1 : 0, bindUv ? 1 : 0);
		RpAnimBlendClumpRemoveAllAssociations(clump);
		RpClumpDestroy(clump);
		return false;
	}

	// Indices, normalised to triangle lists. A tri-strip mesh drawn as a list
	// keeps only one third of the faces and wires the remainder to the wrong
	// vertices, which reads exactly like "missing polygons plus wrong textures".
	rw::MeshHeader *meshHeader = geo->meshHeader;
	bool strip = meshHeader != nil && (meshHeader->flags & rw::MeshHeader::TRISTRIP) != 0;
	int32 numMeshes = 0;
	int32 maxIndices = 0;
	int32 numIndices = 0;
	if(meshHeader){
		rw::Mesh *meshes = meshHeader->getMeshes();
		for(int32 i = 0; i < meshHeader->numMeshes && numMeshes < CROWDVAT_MAX_MESHES; i++)
			maxIndices += strip ? int32(meshes[i].numIndices)*3 : int32(meshes[i].numIndices);
	}
	if(maxIndices <= 0){
		CrowdLog("vat: model %d has no indices (flags=%d meshes=%d)", modelId,
			meshHeader ? int32(meshHeader->flags) : -1,
			meshHeader ? int32(meshHeader->numMeshes) : -1);
		RpAnimBlendClumpRemoveAllAssociations(clump);
		RpClumpDestroy(clump);
		return false;
	}

	out.positions = (float*)malloc(numVerts*3*sizeof(float));
	out.normals = (float*)malloc(numVerts*3*sizeof(float));
	out.uvs = (float*)malloc(numVerts*2*sizeof(float));
	out.indices = (uint16*)malloc(maxIndices*sizeof(uint16));
	if(out.positions == nil || out.normals == nil || out.uvs == nil || out.indices == nil){
		ReleaseModel(out);
		RpAnimBlendClumpRemoveAllAssociations(clump);
		RpClumpDestroy(clump);
		return false;
	}

	float umin = 1e9f, umax = -1e9f, vmin = 1e9f, vmax = -1e9f;
	for(int32 v = 0; v < numVerts; v++){
		out.positions[v*3+0] = bindPos[v].x;
		out.positions[v*3+1] = bindPos[v].y;
		out.positions[v*3+2] = bindPos[v].z;
		out.normals[v*3+0] = bindNrm[v].x;
		out.normals[v*3+1] = bindNrm[v].y;
		out.normals[v*3+2] = bindNrm[v].z;
		out.uvs[v*2+0] = bindUv[v].u;
		out.uvs[v*2+1] = bindUv[v].v;
		if(bindUv[v].u < umin) umin = bindUv[v].u;
		if(bindUv[v].u > umax) umax = bindUv[v].u;
		if(bindUv[v].v < vmin) vmin = bindUv[v].v;
		if(bindUv[v].v > vmax) vmax = bindUv[v].v;
	}

	int32 writeIndex = 0;
	int32 rejected = 0;
	int32 missingTex = 0;
	out.alphaTest = false;
	if(meshHeader){
		rw::Mesh *meshes = meshHeader->getMeshes();
		for(int32 i = 0; i < meshHeader->numMeshes && numMeshes < CROWDVAT_MAX_MESHES; i++){
			SCrowdVatMesh &dst = out.meshes[numMeshes++];
			dst.firstIndex = writeIndex;
			dst.material = i;
			rw::Material *mat = meshes[i].material;
			rw::Texture *tex = mat ? mat->texture : nil;
			if(tex)
				tex->addRef();
			out.textures[numMeshes-1] = tex;
			// Count the mesh as soon as it owns a texture, so any later allocation
			// failure unwinds through ReleaseModel and drops the reference again.
			out.numMeshes = numMeshes;
			if(tex == nil)
				missingTex++;
			else
				out.alphaTest = true;

			const uint16 *src = meshes[i].indices;
			uint32 n = meshes[i].numIndices;
			if(strip){
				// Standard strip winding: every odd triangle swaps its last two
				// indices. A degenerate triple is a strip break, not a face.
				for(uint32 k = 0; k + 2 < n; k++){
					uint16 a = src[k], b = src[k+1], c = src[k+2];
					if(a == 0xFFFF || b == 0xFFFF || c == 0xFFFF) continue;
					if(a == b || b == c || a == c) continue;
					if(k & 1){ uint16 t = b; b = c; c = t; }
					if(a >= numVerts || b >= numVerts || c >= numVerts){ rejected++; continue; }
					out.indices[writeIndex++] = a;
					out.indices[writeIndex++] = b;
					out.indices[writeIndex++] = c;
				}
			}else{
				for(uint32 k = 0; k + 2 < n; k += 3){
					uint16 a = src[k], b = src[k+1], c = src[k+2];
					if(a >= numVerts || b >= numVerts || c >= numVerts){ rejected++; continue; }
					out.indices[writeIndex++] = a;
					out.indices[writeIndex++] = b;
					out.indices[writeIndex++] = c;
				}
			}
			dst.numIndices = writeIndex - dst.firstIndex;
		}
	}
	numIndices = writeIndex;

	// Frames: enough samples to cover one loop at CROWDVAT_FPS.
	float duration = walk->hierarchy ? walk->hierarchy->totalLength : 1.0f;
	if(duration <= 0.0f)
		duration = 1.0f;
	int32 numFrames = int32(duration*CROWDVAT_FPS + 0.5f);
	if(numFrames < CROWDVAT_MIN_FRAMES) numFrames = CROWDVAT_MIN_FRAMES;
	if(numFrames > CROWDVAT_MAX_FRAMES) numFrames = CROWDVAT_MAX_FRAMES;

	out.frames = (uint16*)malloc(size_t(numFrames)*numVerts*4*sizeof(uint16));
	if(out.frames == nil){
		ReleaseModel(out);
		RpAnimBlendClumpRemoveAllAssociations(clump);
		RpClumpDestroy(clump);
		return false;
	}

	const RwMatrix *invMats = RpSkinGetSkinToBoneMatrices(skin);
	// fakerew returns uint32* here, but the storage is four uint8 per vertex
	// (skin.cpp allocates numVertices*4 bytes), so read it as bytes.
	const uint8 *boneIdx = (const uint8*)RpSkinGetVertexBoneIndices(skin);
	const RwMatrixWeights *boneWgt = RpSkinGetVertexBoneWeights(skin);

	// Bounds of the bind pose and of frame 0, used by the self-check below.
	float bmin[3] = { 1e9f, 1e9f, 1e9f }, bmax[3] = { -1e9f, -1e9f, -1e9f };
	float fmin[3] = { 1e9f, 1e9f, 1e9f }, fmax[3] = { -1e9f, -1e9f, -1e9f };
	// Frame 0 kept aside so the half-cycle pose can be compared against it. If
	// the two are identical the animation never advanced and the crowd can only
	// slide, which is exactly what "fake walking" looks like.
	float *frame0Pos = (float*)malloc(size_t(numVerts)*3*sizeof(float));
	float *accBuf = (float*)malloc(size_t(numVerts)*3*sizeof(float));
	float maxMove = 0.0f;
	float frame0MinZ = 1e9f;
	int32 midFrame = numFrames/2;
	for(int32 v = 0; v < numVerts; v++){
		float *p = out.positions + v*3;
		for(int32 k = 0; k < 3; k++){
			if(p[k] < bmin[k]) bmin[k] = p[k];
			if(p[k] > bmax[k]) bmax[k] = p[k];
		}
	}

	RwMatrix *boneMats = (RwMatrix*)malloc(numBones*sizeof(RwMatrix));
	if(boneMats == nil){
		ReleaseModel(out);
		RpAnimBlendClumpRemoveAllAssociations(clump);
		RpClumpDestroy(clump);
		return false;
	}

	for(int32 f = 0; f < numFrames; f++){
		float t = duration * float(f) / float(numFrames);
		walk->SetBlend(1.0f, 0.0f);
		walk->SetCurrentTime(t);
		// Same two-pass call the atlas capture used: the first pass fills the
		// interpolated keyframes, the second turns them into bone matrices.
		RpAnimBlendClumpUpdateAnimations(clump, 0.0f, false);
		RpAnimBlendClumpUpdateAnimations(clump, 0.0f, true);
		RpHAnimHierarchyUpdateMatrices(hier);

		for(int32 b = 0; b < numBones; b++)
			rw::Matrix::mult(&boneMats[b], &invMats[b], &hier->matrices[b]);

		uint16 *dst = out.frames + size_t(f)*numVerts*4;
		for(int32 v = 0; v < numVerts; v++){
			const uint8 *bi = boneIdx + v*4;
			const RwMatrixWeights *w = &boneWgt[v];
			RwV3d acc = { 0.0f, 0.0f, 0.0f };
			float sumW = 0.0f;
			for(int32 j = 0; j < 4; j++){
				float wj = (&w->w0)[j];
				if(wj == 0.0f)
					continue;
				if(bi[j] >= numBones)
					continue;
				RwV3d tmp;
				RwV3dTransformPoints(&tmp, &bindPos[v], 1, &boneMats[bi[j]]);
				acc.x += tmp.x*wj;
				acc.y += tmp.y*wj;
				acc.z += tmp.z*wj;
				sumW += wj;
			}
			// Weights are normalised at load time, but a vertex with no usable
			// bone would collapse to the origin; keep it at bind pose instead.
			if(sumW <= 0.0001f){
				acc = bindPos[v];
			}else if(fabsf(sumW - 1.0f) > 0.001f){
				acc.x /= sumW;
				acc.y /= sumW;
				acc.z /= sumW;
			}
			if(accBuf){
				accBuf[v*3+0] = acc.x;
				accBuf[v*3+1] = acc.y;
				accBuf[v*3+2] = acc.z;
			}
		}

		// Strip the clip's own horizontal root drift. WALK is flagged
		// ASSOC_HAS_TRANSLATION: the root bone advances across the cycle, so a
		// VAT that keeps it makes the figure walk forward inside the loop and
		// snap back to the start when the clip wraps. rec.pos owns ground
		// travel, the animation must not. Z is untouched so the body still bobs.
		float cx = 0.0f, cy = 0.0f;
		if(accBuf){
			for(int32 v = 0; v < numVerts; v++){
				cx += accBuf[v*3+0];
				cy += accBuf[v*3+1];
			}
			cx /= float(numVerts);
			cy /= float(numVerts);
		}

		// Keep the lowest vertex on frame 0's floor plane. The walk cycle drops
		// the root a little on the contact frames; without this the feet sink
		// through the sand on those frames.
		float minZ = 1e9f;
		if(accBuf){
			for(int32 v = 0; v < numVerts; v++)
				if(accBuf[v*3+2] < minZ) minZ = accBuf[v*3+2];
		}
		if(f == 0)
			frame0MinZ = minZ;
		float lift = (accBuf && minZ < frame0MinZ) ? frame0MinZ - minZ : 0.0f;

		for(int32 v = 0; v < numVerts; v++){
			float x = accBuf ? accBuf[v*3+0] - cx : bindPos[v].x;
			float y = accBuf ? accBuf[v*3+1] - cy : bindPos[v].y;
			float z = (accBuf ? accBuf[v*3+2] : bindPos[v].z) + lift;
			PushHalf4(dst + v*4, x, y, z, 1.0f);
			if(f == 0){
				if(frame0Pos){
					frame0Pos[v*3+0] = x;
					frame0Pos[v*3+1] = y;
					frame0Pos[v*3+2] = z;
				}
				if(x < fmin[0]) fmin[0] = x;
				if(x > fmax[0]) fmax[0] = x;
				if(y < fmin[1]) fmin[1] = y;
				if(y > fmax[1]) fmax[1] = y;
				if(z < fmin[2]) fmin[2] = z;
				if(z > fmax[2]) fmax[2] = z;
			}else if(f == midFrame && frame0Pos){
				float dx = x - frame0Pos[v*3+0];
				float dy = y - frame0Pos[v*3+1];
				float dz = z - frame0Pos[v*3+2];
				float d = sqrtf(dx*dx + dy*dy + dz*dz);
				if(d > maxMove) maxMove = d;
			}
		}
	}

	// Standing clip for the ~70% of the crowd that should not be walking. Eight
	// samples is enough for an idle sway and keeps the extra texture tiny.
	out.idleFrames = nil;
	out.idleNumFrames = 0;
	out.idleDuration = 1.0f;
	if(accBuf){
		RpAnimBlendClumpRemoveAllAssociations(clump);
		CAnimBlendAssociation *idle = CAnimManager::BlendAnimation(clump, ASSOCGRP_STD,
			ANIM_STD_IDLE, 8.0f);
		if(idle && idle->hierarchy){
			idle->SetBlend(1.0f, 0.0f);
			float idleLen = idle->hierarchy->totalLength;
			if(idleLen <= 0.0f)
				idleLen = 4.0f;
			const int32 idleFrames = 8;
			uint16 *idleData = (uint16*)malloc(size_t(idleFrames)*numVerts*4*sizeof(uint16));
			if(idleData){
				for(int32 f = 0; f < idleFrames; f++){
					float t = idleLen * float(f) / float(idleFrames);
					idle->SetBlend(1.0f, 0.0f);
					idle->SetCurrentTime(t);
					RpAnimBlendClumpUpdateAnimations(clump, 0.0f, false);
					RpAnimBlendClumpUpdateAnimations(clump, 0.0f, true);
					RpHAnimHierarchyUpdateMatrices(hier);
					for(int32 b = 0; b < numBones; b++)
						rw::Matrix::mult(&boneMats[b], &invMats[b], &hier->matrices[b]);

					for(int32 v = 0; v < numVerts; v++){
						const uint8 *bi = boneIdx + v*4;
						const RwMatrixWeights *w = &boneWgt[v];
						RwV3d iv = { 0.0f, 0.0f, 0.0f };
						float sumW = 0.0f;
						for(int32 j = 0; j < 4; j++){
							float wj = (&w->w0)[j];
							if(wj == 0.0f)
								continue;
							if(bi[j] >= numBones)
								continue;
							RwV3d tmp;
							RwV3dTransformPoints(&tmp, &bindPos[v], 1, &boneMats[bi[j]]);
							iv.x += tmp.x*wj;
							iv.y += tmp.y*wj;
							iv.z += tmp.z*wj;
							sumW += wj;
						}
						if(sumW <= 0.0001f)
							iv = bindPos[v];
						else if(fabsf(sumW - 1.0f) > 0.001f){
							iv.x /= sumW;
							iv.y /= sumW;
							iv.z /= sumW;
						}
						accBuf[v*3+0] = iv.x;
						accBuf[v*3+1] = iv.y;
						accBuf[v*3+2] = iv.z;
					}
					float icx = 0.0f, icy = 0.0f;
					for(int32 v = 0; v < numVerts; v++){
						icx += accBuf[v*3+0];
						icy += accBuf[v*3+1];
					}
					icx /= float(numVerts);
					icy /= float(numVerts);
					// Share the walk clip's floor plane so switching clips never
					// pops a figure up or sinks it into the sand.
					float iminZ = 1e9f;
					for(int32 v = 0; v < numVerts; v++)
						if(accBuf[v*3+2] < iminZ) iminZ = accBuf[v*3+2];
					float ilift = frame0MinZ < 1e8f ? frame0MinZ - iminZ : 0.0f;
					uint16 *idst = idleData + size_t(f)*numVerts*4;
					for(int32 v = 0; v < numVerts; v++)
						PushHalf4(idst + v*4, accBuf[v*3+0]-icx, accBuf[v*3+1]-icy,
							accBuf[v*3+2]+ilift, 1.0f);
				}
				out.idleFrames = idleData;
				out.idleNumFrames = idleFrames;
				out.idleDuration = idleLen;
				CrowdLog("vat: model %d idle frames=%d dur=%.2f", modelId, idleFrames, idleLen);
			}
		}else{
			CrowdLog("vat: model %d has no IDLE clip", modelId);
		}
	}

	free(boneMats);
	free(accBuf);
	free(frame0Pos);

	// Self-check: a wrong matrix order, or reading the bone indices as uint32
	// instead of the four bytes librw actually stores, either blows the model up
	// to hundreds of metres or collapses it to a point. move proves the animation
	// actually advanced between frame 0 and the half cycle.
	CrowdLog("vat: model %d topo=%s flags=%d meshes=%d mats=%d verts=%d tris=%d rej=%d niltex=%d alpha=%d uv=[%.2f..%.2f,%.2f..%.2f] bind=[%.2f..%.2f,%.2f..%.2f,%.2f..%.2f] f0=[%.2f..%.2f,%.2f..%.2f,%.2f..%.2f] move=%.3f",
		modelId, strip ? "strip" : "list",
		meshHeader ? int32(meshHeader->flags) : -1,
		numMeshes, geo->matList.numMaterials, numVerts, numIndices/3, rejected,
		missingTex, out.alphaTest ? 1 : 0,
		umin, umax, vmin, vmax,
		bmin[0], bmax[0], bmin[1], bmax[1], bmin[2], bmax[2],
		fmin[0], fmax[0], fmin[1], fmax[1], fmin[2], fmax[2],
		maxMove);
	if(maxMove < 0.01f)
		CrowdLog("vat: model %d WARNING animation did not advance (move=%.4f)", modelId, maxMove);

	out.numVerts = numVerts;
	out.numFrames = numFrames;
	out.duration = duration;
	out.numIndices = numIndices;
	out.numMeshes = numMeshes;
	out.baked = true;
	CrowdLog("vat: model %d ok verts=%d frames=%d dur=%.2f tris=%d", modelId, numVerts,
		numFrames, duration, numIndices/3);

	RpAnimBlendClumpRemoveAllAssociations(clump);
	RpClumpDestroy(clump);
	return true;
}

int32
CrowdVat::Bake(const int32 *modelIds, int32 numModels)
{
	if(modelIds == nil || numModels <= 0)
		return 0;

	Shutdown();
	int32 baked = 0;
	for(int32 i = 0; i < numModels && i < CROWDVAT_MAX_MODELS; i++){
		if(BakeSlot(i, modelIds[i]))
			baked++;
	}
	LogSummary();
	return baked;
}

bool
CrowdVat::BakeSlot(int32 slot, int32 modelId)
{
	if(slot < 0 || slot >= CROWDVAT_MAX_MODELS)
		return false;
	if(ms_aModels[slot].baked)
		return true;
	if(!BakeOne(slot, modelId))
		return false;
	if(slot + 1 > ms_nModels)
		ms_nModels = slot + 1;
	return true;
}

void
CrowdVat::Shutdown(void)
{
	for(int32 i = 0; i < CROWDVAT_MAX_MODELS; i++)
		ReleaseModel(ms_aModels[i]);
	ms_nModels = 0;
}

SCrowdVatModel *
CrowdVat::GetModel(int32 slot)
{
	if(slot < 0 || slot >= CROWDVAT_MAX_MODELS)
		return nil;
	if(!ms_aModels[slot].baked)
		return nil;
	return &ms_aModels[slot];
}

uint32
CrowdVat::GetBytes(void)
{
	uint32 total = 0;
	for(int32 i = 0; i < CROWDVAT_MAX_MODELS; i++){
		SCrowdVatModel &m = ms_aModels[i];
		if(!m.baked)
			continue;
		total += uint32(m.numVerts*3*sizeof(float));
		total += uint32(m.numVerts*3*sizeof(float));
		total += uint32(m.numVerts*2*sizeof(float));
		total += uint32(m.numIndices*sizeof(uint16));
		total += uint32(m.numFrames)*uint32(m.numVerts)*4*sizeof(uint16);
	}
	return total;
}

void
CrowdVat::LogSummary(void)
{
	uint32 bytes = GetBytes();
	int32 totalVerts = 0, totalFrames = 0, models = 0;
	for(int32 i = 0; i < CROWDVAT_MAX_MODELS; i++){
		if(!ms_aModels[i].baked)
			continue;
		models++;
		totalVerts += ms_aModels[i].numVerts;
		totalFrames += ms_aModels[i].numFrames;
	}
	printf("[crowd3d] VAT bake: %d models, %d verts, %d frames total, %.2f MB\n",
		models, totalVerts, totalFrames, float(bytes)/(1024.0f*1024.0f));
	for(int32 i = 0; i < CROWDVAT_MAX_MODELS; i++){
		SCrowdVatModel &m = ms_aModels[i];
		if(!m.baked)
			continue;
		uint32 vatBytes = uint32(m.numFrames)*uint32(m.numVerts)*4*sizeof(uint16);
		printf("[crowd3d]   slot %d model %d: %d verts, %d frames (%.2fs), %d tris, VAT %.1f KB\n",
			i, m.modelId, m.numVerts, m.numFrames, m.duration,
			m.numIndices/3, float(vatBytes)/1024.0f);
	}
}
