#include "common.h"

#include "BlueBomb.h"
#include "Ped.h"
#include "Pools.h"
#include "Timer.h"
#include "WeaponType.h"

static const float BLUEBOMB_RADIUS_SPEED = 50.0f;	// metres per second, expand and shrink
static const float BLUEBOMB_MAX_RADIUS = 300.0f;
static const float BLUEBOMB_DAMAGE_PER_TICK = 25.0f;	// every 250 ms -> 100 HP/s
static const float BLUEBOMB_PLAYER_DAMAGE_SCALE = 0.33f;	// CPed::InflictDamage's player multiplier

CBlueBomb::Zone *CBlueBomb::ms_pZones = nil;
int32 CBlueBomb::ms_nNumZones = 0;
int32 CBlueBomb::ms_nCapacity = 0;

void
CBlueBomb::ReserveZones(int32 count)
{
	if (count <= ms_nCapacity)
		return;

	int32 newCapacity = ms_nCapacity > 0 ? ms_nCapacity : BLUEBOMB_INITIAL_CAPACITY;
	while (newCapacity < count)
		newCapacity *= 2;

	Zone *newZones = new Zone[newCapacity];
	for (int32 i = 0; i < ms_nNumZones; i++)
		newZones[i] = ms_pZones[i];
	for (int32 i = ms_nNumZones; i < newCapacity; i++) {
		newZones[i].m_bActive = false;
		newZones[i].m_bShrinking = false;
		newZones[i].m_vecCenter = CVector(0.0f, 0.0f, 0.0f);
		newZones[i].m_fRadius = 0.0f;
		newZones[i].m_nNextDamageTime = 0;
	}

	delete[] ms_pZones;
	ms_pZones = newZones;
	ms_nCapacity = newCapacity;
}

void
CBlueBomb::Initialise()
{
	ms_nNumZones = 0;
	ReserveZones(BLUEBOMB_INITIAL_CAPACITY);
}

void
CBlueBomb::Shutdown()
{
	delete[] ms_pZones;
	ms_pZones = nil;
	ms_nNumZones = 0;
	ms_nCapacity = 0;
}

void
CBlueBomb::Start(const CVector &center)
{
	Zone *slot = nil;
	for (int32 i = 0; i < ms_nNumZones; i++) {
		if (!ms_pZones[i].m_bActive) {
			slot = &ms_pZones[i];
			break;
		}
	}
	if (slot == nil) {
		ReserveZones(ms_nNumZones + 1);
		slot = &ms_pZones[ms_nNumZones++];
	}

	slot->m_bActive = true;
	slot->m_bShrinking = false;
	slot->m_vecCenter = center;
	slot->m_fRadius = 0.0f;
	slot->m_nNextDamageTime = CTimer::GetTimeInMilliseconds();
}

void
CBlueBomb::DamageZone(Zone &zone, uint32 now)
{
	if ((int32)(now - zone.m_nNextDamageTime) < 0)
		return;
	zone.m_nNextDamageTime = now + BLUEBOMB_DAMAGE_INTERVAL_MS;

	float radiusSqr = SQR(zone.m_fRadius);
	int32 poolSize = CPools::GetPedPool()->GetSize();
	for (int32 i = poolSize - 1; i >= 0; i--) {
		CPed *ped = CPools::GetPedPool()->GetSlot(i);
		// Mission characters only react to the player, so they ignore a zone
		// that deals damage without a perpetrator.
		if (ped == nil || ped->m_nPedState == PED_DEAD || ped->m_fHealth <= 0.0f)
			continue;
		if ((ped->GetPosition() - zone.m_vecCenter).MagnitudeSqr() > radiusSqr)
			continue;
		// InflictDamage scales the incoming value (0.33 for the player, the ped
		// stats weakness for NPCs); undo that so every target loses 100 HP/s.
		float damage = BLUEBOMB_DAMAGE_PER_TICK;
		if (ped->IsPlayer())
			damage /= BLUEBOMB_PLAYER_DAMAGE_SCALE;
		else if (ped->m_pedStats != nil && ped->m_pedStats->m_defendWeakness > 0.0f)
			damage /= ped->m_pedStats->m_defendWeakness;
		ped->InflictDamage(nil, WEAPONTYPE_BLUEBOMB, damage, PEDPIECE_TORSO, 0);
	}
}

void
CBlueBomb::Update()
{
	uint32 now = CTimer::GetTimeInMilliseconds();
	float timeStep = CTimer::GetTimeStepInSeconds();

	for (int32 i = 0; i < ms_nNumZones; i++) {
		Zone &zone = ms_pZones[i];
		if (!zone.m_bActive)
			continue;

		if (!zone.m_bShrinking) {
			zone.m_fRadius += BLUEBOMB_RADIUS_SPEED * timeStep;
			// Reaching the cap starts the shrink immediately; the flag keeps
			// the two phases apart even if a frame overshoots the radius.
			if (zone.m_fRadius >= BLUEBOMB_MAX_RADIUS) {
				zone.m_fRadius = BLUEBOMB_MAX_RADIUS;
				zone.m_bShrinking = true;
			}
		} else {
			zone.m_fRadius -= BLUEBOMB_RADIUS_SPEED * timeStep;
			if (zone.m_fRadius <= 0.0f) {
				zone.m_bActive = false;
				continue;
			}
		}

		DamageZone(zone, now);
	}
}

void
CBlueBomb::Render()
{
	bool anyActive = false;
	for (int32 i = 0; i < ms_nNumZones; i++)
		if (ms_pZones[i].m_bActive && ms_pZones[i].m_fRadius > 0.5f)
			anyActive = true;
	if (!anyActive)
		return;

	RwRenderStateSet(rwRENDERSTATECULLMODE, (void*)rwCULLMODENACULLMODE);
	RwRenderStateSet(rwRENDERSTATESHADEMODE, (void*)rwSHADEMODEGOURAUD);
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, (void*)NULL);

	const int32 rings = 16;
	const int32 segments = 24;
	RwIm3DVertex vertices[rings * segments];

	for (int32 z = 0; z < ms_nNumZones; z++) {
		Zone &zone = ms_pZones[z];
		if (!zone.m_bActive || zone.m_fRadius <= 0.5f)
			continue;

		for (int32 r = 0; r < rings; r++) {
			float phi = PI * r / (rings - 1);
			float ringRadius = zone.m_fRadius * Sin(phi);
			float dz = zone.m_fRadius * Cos(phi);
			for (int32 s = 0; s < segments; s++) {
				float theta = TWOPI * s / segments;
				RwIm3DVertex *v = &vertices[r * segments + s];
				RwIm3DVertexSetPos(v,
					zone.m_vecCenter.x + ringRadius * Cos(theta),
					zone.m_vecCenter.y + ringRadius * Sin(theta),
					zone.m_vecCenter.z + dz);
				RwIm3DVertexSetRGBA(v, 40, 120, 255, 55);
			}
		}

		if (RwIm3DTransform(vertices, rings * segments, nil, rwIM3D_VERTEXRGBA)) {
			for (int32 r = 0; r < rings - 1; r++) {
				for (int32 s = 0; s < segments; s++) {
					int32 nextS = (s + 1) % segments;
					RwImVertexIndex indices[6] = {
						(RwImVertexIndex)(r * segments + s),
						(RwImVertexIndex)((r + 1) * segments + s),
						(RwImVertexIndex)(r * segments + nextS),
						(RwImVertexIndex)((r + 1) * segments + s),
						(RwImVertexIndex)((r + 1) * segments + nextS),
						(RwImVertexIndex)(r * segments + nextS),
					};
					RwIm3DRenderIndexedPrimitive(rwPRIMTYPETRILIST, indices, 6);
				}
			}
			RwIm3DEnd();
		}
	}

	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)TRUE);
}
