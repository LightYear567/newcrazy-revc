#include "common.h"

#include "main.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "Camera.h"
#include "ColStore.h"
#include "GuidedRocket.h"
#include "ModelIndices.h"
#include "Pad.h"
#include "Ped.h"
#include "PlayerInfo.h"
#include "PlayerPed.h"
#include "Projectile.h"
#include "ProjectileInfo.h"
#include "Streaming.h"
#include "Timer.h"
#include "Weapon.h"
#include "WeaponInfo.h"
#include "World.h"

// The engine's time step is normalised to 1/50 s (CTimer::GetTimeStepInSeconds
// divides by 50), so a speed written into m_vecMoveSpeed is metres per 1/50 s
// frame and anything given in m/s has to be divided by 50.
static const float FRAME_SECONDS = 1.0f / 50.0f;

// Slow enough to be steered, fast enough to read as a rocket: 45 m/s at the
// muzzle, 62 m/s once the motor has spun up.
static const float GUIDED_LAUNCH_SPEED = 45.0f;
static const float GUIDED_MAX_SPEED = 62.0f;
static const float GUIDED_ACCEL = 24.0f;	// m/s^2

// "Slight control": the mouse asks for a turn, the airframe delivers it at 55
// degrees per second and never past 80 degrees of pitch. Both caps are what
// keep it a guided rocket and not a helicopter.
static const float GUIDED_TURN_RATE = 55.0f;
static const float GUIDED_MAX_PITCH = 80.0f;

// A mouse flick is spread over this many seconds, so a fast sweep does not
// disappear into the per-frame turn cap and a slow one still feels direct.
static const float GUIDED_CMD_DECAY = 0.35f;

// Collision look-ahead for the streaming fix: keep the sector the missile is
// about to enter loaded as well as the one it is in.
static const float GUIDED_COL_LOOKAHEAD = 150.0f;

// After the missile is gone the camera holds a pulled-back shot of the impact
// for a moment, so the player sees the explosion they just steered into.
static const uint32 GUIDED_CAM_HOLD_MS = 1200;
static const float GUIDED_HOLD_BACK = 7.0f;
static const float GUIDED_HOLD_UP = 2.5f;

// The camera sits half a metre behind the missile's tail, so it needs a much
// closer near plane than the 0.9 m the normal camera uses.
static const float GUIDED_NEAR_CLIP = 0.2f;

float CGuidedRocket::ms_fCamGap = 0.5f;
float CGuidedRocket::ms_fCamUp = 0.3f;
bool CGuidedRocket::ms_bChaseCam = true;
float CGuidedRocket::ms_fYawSens = 0.06f;	// degrees of turn per mouse count
float CGuidedRocket::ms_fPitchSens = 0.05f;
bool CGuidedRocket::ms_bInvertPitch = false;	// true: mouse up = nose down

static int32 s_nTrackedSlot = -1;
static bool s_bFollowValid = false;
static bool s_bNearClipSet = false;
static uint32 s_nHoldEnd = 0;
static CVector s_vecLastPos;
static CVector s_vecLastFwd;
static CVector s_vecHoldCamPos;
static CVector s_vecHoldLookAt;

// Pending turn request in degrees, fed by the mouse and drained at the turn
// rate. Reset on every launch so a stale flick cannot pre-steer the next one.
static float s_fYawCmd = 0.0f;
static float s_fPitchCmd = 0.0f;
static CVector s_vecLaunchFwd;

// ---------------------------------------------------------------------------
// Automated smoke test
//
// -watertest REVC_GUIDED_AUTOTEST=1 hands the player the launcher, enters the
// rocket sight, holds it for a moment, fires one missile, asks for a turn a
// second into the flight and writes the whole flight to reVC-guided.log.
// Screenshots come from the normal -watertest schedule; a shot taken during the
// sight hold frames the scope, later ones frame the chase view and the impact.
// Off unless the variable is set.
// ---------------------------------------------------------------------------
static bool s_bAutoOn = false;
static int32 s_nAutoStep = 0;
static uint32 s_nAutoNext = 0;
static uint32 s_nAutoSteerAt = 0;
static uint32 s_nAutoLastLog = 0;
static FILE *s_pAutoLog = nil;
static bool s_bFarTest = false;	// REVC_GUIDED_FARTEST: measure streaming far from the player

// The game chdirs into its data directories while it runs, so a relative path
// opened per line lands in a different folder every time - or nowhere at all.
// Keep one handle opened while the working directory is still the game root,
// the same way WaterAutoTestLog does.
static void
GuidedAutoTestLog(const char *fmt, ...)
{
	if (s_pAutoLog == nil) {
		s_pAutoLog = fopen("reVC-guided.log", "a");
		if (s_pAutoLog == nil)
			return;
	}
	va_list args;
	va_start(args, fmt);
	vfprintf(s_pAutoLog, fmt, args);
	va_end(args);
	fputc('\n', s_pAutoLog);
	fflush(s_pAutoLog);
}


static CVector
RotateAroundAxis(const CVector &v, const CVector &axis, float angle)
{
	// Rodrigues' rotation formula.
	float c = Cos(angle);
	float s = Sin(angle);
	return v * c + CrossProduct(axis, v) * s + axis * (DotProduct(axis, v) * (1.0f - c));
}

static CProjectile*
TrackedProjectile()
{
	if (s_nTrackedSlot < 0 || s_nTrackedSlot >= NUM_PROJECTILES)
		return nil;
	CProjectileInfo &info = gaProjectileInfo[s_nTrackedSlot];
	if (!info.m_bInUse || info.m_eWeaponType != WEAPONTYPE_GUIDEDROCKET)
		return nil;
	// Compare pointers, do not follow m_pSource: plain rockets never register
	// that reference (only the Hunter rocket and the tank shell do), so it may
	// already be a freed ped if the player died while the missile was flying.
	// A respawned player is a different pointer, which ends the chase view.
	CPlayerPed *player = FindPlayerPed();
	if (player == nil || info.m_pSource != player)
		return nil;
	if (player->m_fHealth <= 0.0f)
		return nil;
	return CProjectileInfo::ms_apProjectile[s_nTrackedSlot];
}

static void
ApplyCamera(const CVector &camPos, CVector lookDir)
{
	if (lookDir.MagnitudeSqr() < 0.0001f)
		return;
	lookDir.Normalise();

	CVector right = CrossProduct(CVector(0.0f, 0.0f, 1.0f), lookDir);
	if (right.MagnitudeSqr() < 0.001f)
		right = CVector(1.0f, 0.0f, 0.0f);
	else
		right.Normalise();
	CVector up = CrossProduct(lookDir, right);
	up.Normalise();

	// CCamera::Process writes these same fields and then copies them into the
	// render camera, so mirror both steps here (same as CDrone's flight cam).
	CMatrix &mat = TheCamera.GetMatrix();
	mat.GetRight() = right;
	mat.GetUp() = up;
	mat.GetForward() = lookDir;
	mat.GetPosition() = camPos;
	TheCamera.CalculateDerivedValues();

	RwFrame *frame = RwCameraGetFrame(Scene.camera);
	if (frame != nil) {
		RwMatrix *m = RwFrameGetMatrix(frame);
		m->pos.x = camPos.x;
		m->pos.y = camPos.y;
		m->pos.z = camPos.z;
		m->at.x = lookDir.x;
		m->at.y = lookDir.y;
		m->at.z = lookDir.z;
		m->up.x = up.x;
		m->up.y = up.y;
		m->up.z = up.z;
		m->right.x = right.x;
		m->right.y = right.y;
		m->right.z = right.z;
		RwMatrixUpdate(m);
		RwFrameUpdateObjects(frame);
	}
}

void
CGuidedRocket::Initialise()
{
	s_nTrackedSlot = -1;
	s_bFollowValid = false;
	s_bNearClipSet = false;
	s_nHoldEnd = 0;

	s_nAutoStep = 0;
	s_nAutoNext = 0;
	s_nAutoSteerAt = 0;
	s_nAutoLastLog = 0;
	s_bAutoOn = false;
	s_bFarTest = getenv("REVC_GUIDED_FARTEST") != nil;
	const char *env = getenv("REVC_GUIDED_AUTOTEST");
	if (env != nil && env[0] != '0' && env[0] != '\0')
		s_bAutoOn = true;
	if (s_bAutoOn)
		GuidedAutoTestLog("[guided] init auto=1");
}

void
CGuidedRocket::Shutdown()
{
	Initialise();
}

float
CGuidedRocket::LaunchSpeed()
{
	return GUIDED_LAUNCH_SPEED * FRAME_SECONDS;
}

void
CGuidedRocket::TrackLaunch(int32 slot)
{
	s_nTrackedSlot = slot;
	s_bFollowValid = false;
	s_nHoldEnd = 0;
	// A flick of the mouse left over from the previous missile must not steer
	// this one: the player presses fire while still moving the mouse.
	s_fYawCmd = 0.0f;
	s_fPitchCmd = 0.0f;
	s_vecLaunchFwd = CVector(0.0f, 0.0f, 0.0f);
	if (slot >= 0 && slot < NUM_PROJECTILES && CProjectileInfo::ms_apProjectile[slot] != nil) {
		s_vecLaunchFwd = CProjectileInfo::ms_apProjectile[slot]->GetForward();
		if (s_vecLaunchFwd.MagnitudeSqr() > 0.0001f)
			s_vecLaunchFwd.Normalise();
	}
}

bool
CGuidedRocket::HasLiveMissile()
{
	return TrackedProjectile() != nil;
}

bool
CGuidedRocket::GetCollisionPoints(CVector &at, CVector &ahead)
{
	CProjectile *projectile = TrackedProjectile();
	if (projectile == nil)
		return false;
	at = projectile->GetPosition();
	CVector fwd = projectile->GetForward();
	if (fwd.MagnitudeSqr() < 0.0001f)
		fwd = CVector(0.0f, 0.0f, 1.0f);
	else
		fwd.Normalise();
	ahead = at + fwd * GUIDED_COL_LOOKAHEAD;
	return true;
}

void
CGuidedRocket::TestSteer(float yawDeg, float pitchDeg)
{
	s_fYawCmd += yawDeg;
	s_fPitchCmd += pitchDeg;
}

// CCamera::Process drops the weapon mode unless the target button is down, so
// an unattended run has to hold it there to keep the sight up. The write lands
// after CPad::UpdatePads (which rebuilds the state from the device every frame)
// and before TheCamera.Process, which is where the button is read.
static void
HoldAim(void)
{
	CPad::GetPad(0)->NewState.RightShoulder1 = 255;
}

static void
GuidedAutoTest(void)
{
	if (!s_bAutoOn || !gbWaterAutoTest || s_nAutoStep < 0)
		return;
	CPlayerPed *player = FindPlayerPed();
	if (player == nil)
		return;
	uint32 now = CTimer::GetTimeInMilliseconds();

	switch (s_nAutoStep) {
	case 0:
		// The save is loaded and the camera settles within the first seconds.
		// A load driven from the console can leave the user pause latched by
		// the last frontend frame, which freezes everything below the pause
		// guard in CGame::Process - release it or the test never fires.
		CTimer::EndUserPause();
		if (getenv("REVC_GUIDED_DUMPCOL") != nil) {
			for (int i = 1; i < COLSTORESIZE; i++) {
				if (CColStore::GetSlot(i) == nil)
					continue;
				CRect &r = CColStore::GetBoundingBox(i);
				GuidedAutoTestLog("[col] %2d %-12s x=[%.0f %.0f] y=[%.0f %.0f] loaded=%d",
					i, CColStore::GetColName(i), r.left, r.right, r.top, r.bottom,
					CColStore::GetSlot(i)->isLoaded ? 1 : 0);
			}
		}
		s_nAutoStep = 1;
		s_nAutoNext = now + 4500;
		break;
	case 1:
		if ((int32)(now - s_nAutoNext) < 0)
			break;
		// The HUD icon comes from the weapon model's TXD, not from the weapon
		// type, so model 287 has to be resident or the launcher shows an empty
		// slot with only the ammo count. In normal play the held weapon model
		// keeps it loaded; this run gives the weapon directly.
		CStreaming::RequestModel(MI_ROCKETLAUNCHER, STREAMFLAGS_DONT_REMOVE);
		CStreaming::LoadAllRequestedModels(false);
		CStreaming::SetModelIsDeletable(MI_ROCKETLAUNCHER);
		player->GiveWeapon(WEAPONTYPE_GUIDEDROCKET, 30, false);
		player->SetCurrentWeapon(WEAPONTYPE_GUIDEDROCKET);
		TheCamera.SetNewPlayerWeaponMode(CCam::MODE_ROCKETLAUNCHER, 0, 0);
		// Aim level while the sight is being held, so the capture shows the
		// street through the launcher sight rather than open sky.
		TheCamera.Cams[TheCamera.ActiveCam].Alpha = 0.05f;
		GuidedAutoTestLog("[guided] given game=%u", now);
		s_nAutoStep = 2;
		// Long enough for the aim pass to settle and for the screenshot run to
		// catch the rocket sight on screen before the shot leaves.
		s_nAutoNext = now + 1400;
		break;
	case 2:
		// Hold the aim before firing so the launcher sight (same one the plain
		// rocket launcher uses) is visible in the captures.
		if (player->GetWeapon()->m_eWeaponType != WEAPONTYPE_GUIDEDROCKET) {
			GuidedAutoTestLog("[guided] weapon lost, abort");
			s_nAutoStep = -1;
			break;
		}
		HoldAim();
		TheCamera.Cams[TheCamera.ActiveCam].Mode = CCam::MODE_ROCKETLAUNCHER;
		TheCamera.PlayerWeaponMode.Mode = CCam::MODE_ROCKETLAUNCHER;
		// Far test only: hold the sight south so the ped has turned by the time
		// the shot leaves, otherwise the muzzle sits inside his own body.
		if (s_bFarTest)
			TheCamera.Cams[TheCamera.ActiveCam].Beta = -HALFPI;
		if ((int32)(now - s_nAutoNext) < 0)
			break;
		GuidedAutoTestLog("[guided] aim held game=%u", now);
		s_nAutoStep = 3;
		break;
	case 3:
		// The sight only takes effect after a camera pass; the shot has to wait
		// for it, because the launcher refuses to fire outside the sight.
		if (player->GetWeapon()->m_eWeaponType != WEAPONTYPE_GUIDEDROCKET) {
			GuidedAutoTestLog("[guided] weapon lost, abort");
			s_nAutoStep = -1;
			break;
		}
		HoldAim();
		TheCamera.Cams[TheCamera.ActiveCam].Mode = CCam::MODE_ROCKETLAUNCHER;
		TheCamera.PlayerWeaponMode.Mode = CCam::MODE_ROCKETLAUNCHER;
		// Aim 30 degrees up over the street the save starts on: enough to clear
		// the rooftops, long enough to steer. Process_Rocket rewrites Front from
		// Beta/Alpha every frame, so set Front as well.
		{
			float alpha = DEGTORAD(s_bFarTest ? 20.0f : 30.0f);
			CVector front;
			if (s_bFarTest) {
				// Due south from Prawn Island: the flight crosses into the "golf"
				// collision sector, which is not resident while the player stands
				// on the island. That is the streaming case being measured.
				TheCamera.Cams[TheCamera.ActiveCam].Beta = -HALFPI;
				front = CVector(0.0f, -Cos(alpha), Sin(alpha));
			} else {
				front = player->GetForward();
				front.z = 0.0f;
				if (front.MagnitudeSqr() < 0.001f)
					front = CVector(0.0f, 1.0f, 0.0f);
				front.Normalise();
				front = front * Cos(alpha) + CVector(0.0f, 0.0f, 1.0f) * Sin(alpha);
			}
			TheCamera.Cams[TheCamera.ActiveCam].Alpha = alpha;
			TheCamera.Cams[TheCamera.ActiveCam].Front = front;
			TheCamera.Cams[TheCamera.ActiveCam].Up = CVector(0.0f, 0.0f, 1.0f);
		}
		if (!player->GetWeapon()->Fire(player, nil))
			break;
		GuidedAutoTestLog("[guided] fired game=%u", now);
		// REVC_GUIDED_FARTEST: the muzzle sits inside the ped's own bounding
		// cylinder, so a shot aimed across his body detonates on him in the first
		// frame. Move the missile clear and drop it 600 m south at 200 m altitude.
		// Nothing up there can be hit, so the flight only fails if collision is
		// missing - which is exactly what this run measures.
		if (s_bFarTest) {
			CProjectile *p = TrackedProjectile();
			if (p != nil) {
				CVector clear = p->GetMatrix().GetPosition();
				clear.y -= 600.0f;
				clear.z += 200.0f;
				CWorld::Remove(p);
				p->GetMatrix().GetPosition() = clear;
				CWorld::Add(p);
				// The collision test traces from the previous frame's position, so
				// a jump without this line reads as "flew through the whole city".
				gaProjectileInfo[s_nTrackedSlot].m_vecPos = clear;
			}
		}
		s_nAutoStep = 4;
		s_nAutoSteerAt = now + 900;
		break;
	case 4:
		// Keep the sight engaged, otherwise the camera drops the weapon mode and
		// the aim this test steers against stops being updated. The camera mode
		// has to be the active cam's, that is what Process_Rocket runs from.
		HoldAim();
		TheCamera.PlayerWeaponMode.Mode = CCam::MODE_ROCKETLAUNCHER;
		TheCamera.Cams[TheCamera.ActiveCam].Mode = CCam::MODE_ROCKETLAUNCHER;
		if (s_nAutoSteerAt != 0 && (int32)(now - s_nAutoSteerAt) >= 0) {
			s_nAutoSteerAt = 0;
			// Ask for a hard turn to one side and a dip of the nose: the log
			// records both angles moving and then settling, which is what the
			// clamped, rate-limited response is supposed to look like.
			CGuidedRocket::TestSteer(30.0f, -12.0f);
			GuidedAutoTestLog("[guided] steer request game=%u", now);
		}
		if (TrackedProjectile() == nil) {
			GuidedAutoTestLog("[guided] flight over game=%u", now);
			s_nAutoStep = -1;
		}
		break;
	}
}

void
CGuidedRocket::Update()
{
	static bool s_bFirstUpdate = false;
	if (!s_bFirstUpdate) {
		s_bFirstUpdate = true;
		GuidedAutoTestLog("[guided] first update auto=%d water=%d",
		                  s_bAutoOn ? 1 : 0, gbWaterAutoTest ? 1 : 0);
	}
	GuidedAutoTest();

	CProjectile *projectile = TrackedProjectile();
	if (projectile == nil)
		return;

	float dt = CTimer::GetTimeStep() * FRAME_SECONDS;
	if (dt <= 0.0f)
		return;

	CVector speed = projectile->m_vecMoveSpeed;
	float magnitude = speed.Magnitude();
	CVector fwd;
	if (magnitude > 0.001f)
		fwd = speed * (1.0f / magnitude);
	else {
		fwd = projectile->GetForward();
		if (fwd.MagnitudeSqr() < 0.0001f)
			return;
		fwd.Normalise();
	}

	// Mouse steers the missile from the moment it leaves the tube: no aim
	// button, no sight, no camera mode. A flick of the wrist would otherwise
	// snap the nose around in a single frame, so the request is queued and
	// bled off at the airframe's turn rate over the next few frames.
	CPad *pad = CPad::GetPad(0);
	float dx = pad->GetMouseX();
	float dy = pad->GetMouseY();
	if (dx != 0.0f || dy != 0.0f) {
		// Mouse right turns right (clockwise seen from above, i.e. negative
		// around +Z); pitch is the reverse of the stock sight's mapping, which
		// is what the sight had backwards for most players.
		s_fYawCmd -= dx * ms_fYawSens;
		s_fPitchCmd += (ms_bInvertPitch ? dy : -dy) * ms_fPitchSens;
	}
	float decay = 1.0f - Min(dt / GUIDED_CMD_DECAY, 1.0f);
	s_fYawCmd *= decay;
	s_fPitchCmd *= decay;

	float maxStep = GUIDED_TURN_RATE * dt;	// degrees this frame
	float yawStep = clamp(s_fYawCmd, -maxStep, maxStep);
	s_fYawCmd -= yawStep;
	float pitchStep = clamp(s_fPitchCmd, -maxStep, maxStep);

	// Keep the nose out of the vertical: past it the heading is ambiguous and
	// the missile would loop back over the player.
	float pitch = Asin(clamp(fwd.z, -1.0f, 1.0f)) * RADTODEG(1.0f);
	if (pitch + pitchStep > GUIDED_MAX_PITCH)
		pitchStep = GUIDED_MAX_PITCH - pitch;
	else if (pitch + pitchStep < -GUIDED_MAX_PITCH)
		pitchStep = -GUIDED_MAX_PITCH - pitch;
	s_fPitchCmd -= pitchStep;

	if (yawStep != 0.0f) {
		fwd = RotateAroundAxis(fwd, CVector(0.0f, 0.0f, 1.0f), DEGTORAD(yawStep));
		fwd.Normalise();
	}
	if (pitchStep != 0.0f) {
		CVector right = CrossProduct(fwd, CVector(0.0f, 0.0f, 1.0f));
		if (right.MagnitudeSqr() > 0.000001f) {
			right.Normalise();
			fwd = RotateAroundAxis(fwd, right, DEGTORAD(pitchStep));
			fwd.Normalise();
		}
	}

	// The stock rocket multiplies its speed every frame and is unstoppable
	// within a second; the guided one cruises at a capped speed instead.
	// GUIDED_ACCEL is m/s^2, magnitude is metres per frame: accel * dt seconds
	// gives the new speed in m/s, FRAME_SECONDS turns it back into per-frame.
	magnitude = Min(magnitude + GUIDED_ACCEL * dt * FRAME_SECONDS,
	                GUIDED_MAX_SPEED * FRAME_SECONDS);

	projectile->m_vecMoveSpeed = fwd * magnitude;
	CVector right = CrossProduct(CVector(0.0f, 0.0f, 1.0f), fwd);
	if (right.MagnitudeSqr() < 0.001f)
		right = CVector(1.0f, 0.0f, 0.0f);
	else
		right.Normalise();
	CVector up = CrossProduct(fwd, right);
	up.Normalise();
	projectile->GetMatrix().GetForward() = fwd;
	projectile->GetMatrix().GetRight() = right;
	projectile->GetMatrix().GetUp() = up;
}

void
CGuidedRocket::UpdateCamera()
{
	{
		static bool once = false;
		if (!once) { once = true; GuidedAutoTestLog("[guided] cam first call auto=%d", s_bAutoOn ? 1 : 0); }
	}
	uint32 now = CTimer::GetTimeInMilliseconds();
	CProjectile *projectile = ms_bChaseCam ? TrackedProjectile() : nil;

	if (projectile != nil) {
		CVector pos = projectile->GetPosition();
		CVector fwd = projectile->GetForward();
		if (fwd.MagnitudeSqr() < 0.0001f)
			return;
		fwd.Normalise();
		CVector up = projectile->GetMatrix().GetUp();
		// The missile model is built Z-down, so its own up vector points at the
		// ground and would put the camera under the missile. Derive the offset
		// from world up instead, the same way ApplyCamera builds the frame.
		if (up.MagnitudeSqr() < 0.0001f || DotProduct(up, CVector(0.0f, 0.0f, 1.0f)) < 0.0f) {
			up = CVector(0.0f, 0.0f, 1.0f) - fwd * fwd.z;
			if (up.MagnitudeSqr() < 0.001f)
				up = CVector(0.0f, 0.0f, 1.0f);
			else
				up.Normalise();
		}

		// Half a metre behind the tail: the bound radius is measured from the
		// missile's centre, so the gap is added on top of it.
		float back = ms_fCamGap + clamp(projectile->GetBoundRadius(), 0.25f, 1.5f);
		CVector camPos = pos - fwd * back + up * ms_fCamUp;

		s_vecLastPos = pos;
		s_vecLastFwd = fwd;
		s_bFollowValid = true;
		s_nHoldEnd = 0;

		ApplyCamera(camPos, fwd);
		RwCameraSetNearClipPlane(Scene.camera, GUIDED_NEAR_CLIP);
		s_bNearClipSet = true;

		if (s_bAutoOn && (int32)(now - s_nAutoLastLog) >= 100) {
			s_nAutoLastLog = now;
			CVector dir = projectile->m_vecMoveSpeed;
			float speed = dir.Magnitude() * (1.0f / FRAME_SECONDS);	// m/s
			// turn: how far the heading has moved since launch, pitch: nose
			// elevation. Together they show whether the mouse request landed.
			float turn = 0.0f;
			float pitch = Asin(clamp(fwd.z, -1.0f, 1.0f)) * RADTODEG(1.0f);
			if (s_vecLaunchFwd.MagnitudeSqr() > 0.5f)
				turn = Acos(clamp(DotProduct(fwd, s_vecLaunchFwd), -1.0f, 1.0f)) * RADTODEG(1.0f);
			// dist is the gap the request is about: 0.5 m plus the bound radius.
			// dpl/col prove the streaming fix: the missile is far from the
			// player and its collision sector still has to be resident.
			CVector ppos = FindPlayerCoors();
			int colSelf = CColStore::CollisionStateAt(CVector2D(pos.x, pos.y));
			int colPlayer = CColStore::CollisionStateAt(CVector2D(ppos.x, ppos.y));
			GuidedAutoTestLog("[guided] t=%u speed=%.1f dist=%.3f turn=%.1f pitch=%.1f dpl=%.0f col=%d/%d cam=(%.2f %.2f %.2f) mis=(%.2f %.2f %.2f)",
				now, speed, (camPos - pos).Magnitude(), turn, pitch,
				(pos - ppos).Magnitude(), colSelf, colPlayer,
				camPos.x, camPos.y, camPos.z, pos.x, pos.y, pos.z);
		}
		return;
	}

	// The missile is gone: keep the impact in frame for a moment instead of
	// cutting straight back to the launcher sight.
	if (s_bFollowValid) {
		s_bFollowValid = false;
		s_nTrackedSlot = -1;
		s_nHoldEnd = now + GUIDED_CAM_HOLD_MS;
		s_vecHoldCamPos = s_vecLastPos - s_vecLastFwd * GUIDED_HOLD_BACK + CVector(0.0f, 0.0f, GUIDED_HOLD_UP);
		s_vecHoldLookAt = s_vecLastPos;
	}
	if (s_nHoldEnd != 0) {
		if ((int32)(now - s_nHoldEnd) < 0) {
			ApplyCamera(s_vecHoldCamPos, s_vecHoldLookAt - s_vecHoldCamPos);
			RwCameraSetNearClipPlane(Scene.camera, DEFAULT_NEAR);
			s_bNearClipSet = true;
			return;
		}
		s_nHoldEnd = 0;
	}

	// Hand the near plane back once; CCamera::Process only ever lowers a near
	// clip that is above its ceiling, so it will not undo this for us.
	if (s_bNearClipSet) {
		RwCameraSetNearClipPlane(Scene.camera, DEFAULT_NEAR);
		s_bNearClipSet = false;
	}
}
