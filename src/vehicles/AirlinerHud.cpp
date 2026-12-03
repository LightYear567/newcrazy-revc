#include "common.h"
#include "main.h"

#include "Lists.h"
#include "Font.h"
#include "Frontend.h"
#include "ModelIndices.h"
#include "PlayerInfo.h"
#include "Sprite2d.h"
#include "Streaming.h"
#include "Vehicle.h"
#include "Automobile.h"

#include "AirlinerHud.h"

// Holding S past idle spools into reverse, so the throttle scale starts below zero.
static const float THROTTLE_REVERSE_LIMIT = -0.35f;
static const float THROTTLE_FORWARD_LIMIT = 1.0f;

static const CRGBA HUD_PANEL_BG(4, 8, 12, 150);
static const CRGBA HUD_PANEL_EDGE(122, 160, 180, 190);
static const CRGBA HUD_TEXT(220, 232, 240, 255);
static const CRGBA HUD_DIM(150, 165, 175, 190);
static const CRGBA HUD_TRACK(24, 32, 40, 220);
static const CRGBA HUD_THROTTLE(80, 200, 255, 255);
static const CRGBA HUD_REVERSE(255, 156, 60, 255);
static const CRGBA HUD_TICK(175, 200, 210, 210);
static const CRGBA HUD_SKY(36, 102, 168, 240);
static const CRGBA HUD_GROUND(112, 82, 52, 240);
static const CRGBA HUD_HORIZON(238, 248, 252, 255);

static void
DrawHudText(const char *text, float x, float y, float scaleX, float scaleY, bool rightJustify,
            const CRGBA &col = HUD_TEXT)
{
	wchar wtext[48];
	AsciiToUnicode(text, wtext);
	CFont::SetPropOff();
	CFont::SetBackgroundOff();
	CFont::SetBackGroundOnlyTextOff();
	CFont::SetCentreOff();
	CFont::SetFontStyle(FONT_STANDARD);
	CFont::SetScale(SCREEN_SCALE_X(scaleX), SCREEN_SCALE_Y(scaleY));
	CFont::SetRightJustifyWrap(0.0f);
	if(rightJustify)
		CFont::SetRightJustifyOn();
	else
		CFont::SetRightJustifyOff();
	CFont::SetDropShadowPosition(1);
	CFont::SetDropColor(CRGBA(0, 0, 0, 255));
	CFont::SetColor(col);
	CFont::PrintString(x, y, wtext);
}

// A bar along `angle`, shifted by `offset` perpendicular to its own direction and clipped
// to the instrument square. Clipping keeps a rotating horizon inside the panel instead of
// letting sky and ground bars spill across the rest of the HUD.
static void
DrawClippedBar(float cx, float cy, float halfSize, float angle, float offset,
               float length, float halfThickness, const CRGBA &col)
{
	float dx = Cos(angle), dy = Sin(angle);
	float nx = -dy, ny = dx;
	float px = cx + nx * offset, py = cy + ny * offset;
	float t = length * 0.5f;
	if(Abs(dx) > 0.0001f)
		t = Min(t, (halfSize - Abs(px - cx)) / Abs(dx));
	if(Abs(dy) > 0.0001f)
		t = Min(t, (halfSize - Abs(py - cy)) / Abs(dy));
	if(t <= 0.01f)
		return;
	float ax = px - dx * t, ay = py - dy * t;
	float bx = px + dx * t, by = py + dy * t;
	float ex = nx * halfThickness, ey = ny * halfThickness;
	CSprite2d::DrawAnyRect(ax - ex, ay - ey, bx - ex, by - ey, bx + ex, by + ey, ax + ex, ay + ey,
	                       col, col, col, col);
}

static void
DrawAttitudeGyro(float cx, float cy, float halfSize, CVehicle *veh)
{
	CRect box(cx - halfSize, cy - halfSize, cx + halfSize, cy + halfSize);
	CSprite2d::DrawRect(box, CRGBA(10, 14, 18, 235));

	CVector up = veh->GetUp();
	CVector right = veh->GetRight();
	CVector forward = veh->GetForward();
	float bank = atan2f(-right.z, up.z);
	float pitch = asinf(clamp(forward.z, -1.0f, 1.0f));
	bool inverted = up.z < 0.0f;
	float angle = -bank;
	float horizon = clamp(pitch * halfSize / 0.90f, -halfSize * 0.92f, halfSize * 0.92f);

	// Sky and ground are drawn as bars parallel to the horizon. The bar grid reaches past
	// the square diagonal so the corners stay covered at every bank angle.
	float spacing = halfSize / 8.0f;
	for(int32 k = -12; k <= 12; k++){
		float offset = k * spacing;
		bool sky = offset < horizon;
		if(inverted)
			sky = !sky;
		DrawClippedBar(cx, cy, halfSize, angle, offset, halfSize * 2.9f, spacing * 0.62f,
		               sky ? HUD_SKY : HUD_GROUND);
	}

	// Pitch ladder, then the horizon itself.
	for(int32 k = -2; k <= 2; k++){
		if(k == 0)
			continue;
		float offset = horizon + k * halfSize * 0.28f;
		if(Abs(offset) < halfSize * 0.95f)
			DrawClippedBar(cx, cy, halfSize, angle, offset, halfSize * 0.7f, 0.7f, HUD_TICK);
	}
	DrawClippedBar(cx, cy, halfSize, angle, horizon, halfSize * 2.9f, 1.1f, HUD_HORIZON);

	// Fixed aircraft reference: wings and a centre dot, level with the panel.
	DrawClippedBar(cx, cy, halfSize, 0.0f, 0.0f, halfSize * 0.9f, 1.3f, HUD_HORIZON);
	CSprite2d::DrawRect(CRect(cx - 1.5f, cy - 1.5f, cx + 1.5f, cy + 1.5f), HUD_HORIZON);

	// Fixed bank marks along the top edge; the horizon rotates against them.
	for(int32 k = -2; k <= 2; k++){
		float x = cx + k * halfSize * 0.42f;
		CSprite2d::DrawRect(CRect(x - 0.75f, cy - halfSize + 2.0f, x + 0.75f, cy - halfSize + 7.0f),
		                    k == 0 ? HUD_HORIZON : HUD_TICK);
	}

	// Frame last, so no bar edge bleeds outside the instrument.
	float t = 1.2f;
	CSprite2d::DrawRect(CRect(box.left, box.top, box.right, box.top + t), HUD_PANEL_EDGE);
	CSprite2d::DrawRect(CRect(box.left, box.bottom - t, box.right, box.bottom), HUD_PANEL_EDGE);
	CSprite2d::DrawRect(CRect(box.left, box.top, box.left + t, box.bottom), HUD_PANEL_EDGE);
	CSprite2d::DrawRect(CRect(box.right - t, box.top, box.right, box.bottom), HUD_PANEL_EDGE);
}

void
CAirlinerHud::Draw(void)
{
	CVehicle *veh = FindPlayerVehicle();
	if(veh == nil || veh->GetModelIndex() != MI_AIRTRAIN || veh->GetStatus() == STATUS_WRECKED)
		return;
	if(!FrontEndMenuManager.m_PrefsShowHud)
		return;

	float panelW = SCREEN_SCALE_X(150.0f);
	float panelH = SCREEN_SCALE_Y(168.0f);
	float right = SCREEN_SCALE_FROM_RIGHT(24.0f);
	float bottom = SCREEN_SCALE_FROM_BOTTOM(24.0f);
	CRect panel(right - panelW, bottom - panelH, right, bottom);
	CSprite2d::DrawRect(panel, HUD_PANEL_BG);
	CSprite2d::DrawRect(CRect(panel.left, panel.top, panel.right, panel.top + 1.2f), HUD_PANEL_EDGE);
	CSprite2d::DrawRect(CRect(panel.left, panel.bottom - 1.2f, panel.right, panel.bottom), HUD_PANEL_EDGE);
	CSprite2d::DrawRect(CRect(panel.left, panel.top, panel.left + 1.2f, panel.bottom), HUD_PANEL_EDGE);
	CSprite2d::DrawRect(CRect(panel.right - 1.2f, panel.top, panel.right, panel.bottom), HUD_PANEL_EDGE);

	float left = panel.left + SCREEN_SCALE_X(8.0f);
	float textRight = panel.right - SCREEN_SCALE_X(8.0f);
	char text[32];

	DrawHudText("AIRLINER", left, panel.top + SCREEN_SCALE_Y(5.0f), 0.48f, 0.85f, false);

	float throttle = veh->m_fPlaneThrottle;
	int32 percent = int32(Abs(throttle) * 100.0f + 0.5f);
	if(throttle < 0.0f)
		sprintf(text, "REV %d%%", int(percent));
	else
		sprintf(text, "THR %d%%", int(percent));
	DrawHudText(text, textRight, panel.top + SCREEN_SCALE_Y(21.0f), 0.42f, 0.78f, true);

	float barTop = panel.top + SCREEN_SCALE_Y(35.0f);
	float barBottom = panel.top + SCREEN_SCALE_Y(44.0f);
	CSprite2d::DrawRect(CRect(left, barTop, textRight, barBottom), HUD_TRACK);
	float reverseFrac = (0.0f - THROTTLE_REVERSE_LIMIT) / (THROTTLE_FORWARD_LIMIT - THROTTLE_REVERSE_LIMIT);
	float zeroX = left + (textRight - left) * reverseFrac;
	float fillFrac = clamp((throttle - THROTTLE_REVERSE_LIMIT) / (THROTTLE_FORWARD_LIMIT - THROTTLE_REVERSE_LIMIT), 0.0f, 1.0f);
	float fillX = left + (textRight - left) * fillFrac;
	if(fillX > zeroX + 0.5f)
		CSprite2d::DrawRect(CRect(zeroX, barTop + 1.0f, fillX, barBottom - 1.0f), HUD_THROTTLE);
	else if(fillX < zeroX - 0.5f)
		CSprite2d::DrawRect(CRect(fillX, barTop + 1.0f, zeroX, barBottom - 1.0f), HUD_REVERSE);
	CSprite2d::DrawRect(CRect(zeroX - 0.5f, barTop - 1.0f, zeroX + 0.5f, barBottom + 1.0f), HUD_TICK);

	DrawHudText("ALT", left, panel.top + SCREEN_SCALE_Y(50.0f), 0.42f, 0.78f, false);
	sprintf(text, "%d m", int(veh->GetPosition().z));
	DrawHudText(text, textRight, panel.top + SCREEN_SCALE_Y(50.0f), 0.42f, 0.78f, true);

	float gyroTop = panel.top + SCREEN_SCALE_Y(66.0f);
	float gyroHalf = Min((textRight - left) * 0.5f, (panel.bottom - gyroTop - SCREEN_SCALE_Y(6.0f)) * 0.5f);
	DrawAttitudeGyro((panel.left + panel.right) * 0.5f, gyroTop + gyroHalf, gyroHalf, veh);
}

void
CHunterHud::Draw(void)
{
	CVehicle *veh = FindPlayerVehicle();
	if(veh == nil || veh->GetModelIndex() != MI_HUNTER || veh->GetStatus() == STATUS_WRECKED)
		return;
	if(!FrontEndMenuManager.m_PrefsShowHud)
		return;

	float rowH = SCREEN_SCALE_Y(15.0f);
	float panelW = SCREEN_SCALE_X(150.0f);
	float panelH = SCREEN_SCALE_Y(22.0f) + rowH * HUNTER_WEAPON_COUNT + SCREEN_SCALE_Y(19.0f);
	float right = SCREEN_SCALE_FROM_RIGHT(24.0f);
	float bottom = SCREEN_SCALE_FROM_BOTTOM(24.0f);
	CRect panel(right - panelW, bottom - panelH, right, bottom);
	CSprite2d::DrawRect(panel, HUD_PANEL_BG);
	CSprite2d::DrawRect(CRect(panel.left, panel.top, panel.right, panel.top + 1.2f), HUD_PANEL_EDGE);
	CSprite2d::DrawRect(CRect(panel.left, panel.bottom - 1.2f, panel.right, panel.bottom), HUD_PANEL_EDGE);
	CSprite2d::DrawRect(CRect(panel.left, panel.top, panel.left + 1.2f, panel.bottom), HUD_PANEL_EDGE);
	CSprite2d::DrawRect(CRect(panel.right - 1.2f, panel.top, panel.right, panel.bottom), HUD_PANEL_EDGE);

	float left = panel.left + SCREEN_SCALE_X(8.0f);
	float textRight = panel.right - SCREEN_SCALE_X(8.0f);
	char text[32];

	DrawHudText("HUNTER", left, panel.top + SCREEN_SCALE_Y(5.0f), 0.48f, 0.85f, false);
	sprintf(text, "UP/DN %d/%d", gHunterWeaponSlot + 1, int(HUNTER_WEAPON_COUNT));
	DrawHudText(text, textRight, panel.top + SCREEN_SCALE_Y(5.0f), 0.42f, 0.78f, true);

	float rowsTop = panel.top + SCREEN_SCALE_Y(22.0f);
	for(int32 i = 0; i < HUNTER_WEAPON_COUNT; i++){
		float y = rowsTop + i * rowH;
		bool selected = i == gHunterWeaponSlot;
		if(selected){
			CSprite2d::DrawRect(CRect(left, y, textRight, y + rowH - SCREEN_SCALE_Y(1.5f)), HUD_TRACK);
			CSprite2d::DrawRect(CRect(left, y, left + SCREEN_SCALE_X(2.0f), y + rowH - SCREEN_SCALE_Y(1.5f)), HUD_THROTTLE);
		}
		DrawHudText(GetHunterWeaponName(i), left + SCREEN_SCALE_X(6.0f), y + SCREEN_SCALE_Y(0.5f),
		            0.40f, 0.74f, false, selected ? HUD_HORIZON : HUD_DIM);
	}

	float footerY = rowsTop + rowH * HUNTER_WEAPON_COUNT + SCREEN_SCALE_Y(3.0f);
	DrawHudText("SPACE GUN", left, footerY, 0.36f, 0.70f, false, HUD_TICK);
	int32 model = GetHunterWeaponModel(gHunterWeaponSlot);
	const char *hint;
	if(model >= 0 && !CStreaming::HasModelLoaded(model))
		hint = "LOADING...";
	else
		hint = "NUM ENTER";
	DrawHudText(hint, textRight, footerY, 0.36f, 0.70f, true, HUD_HORIZON);
}
