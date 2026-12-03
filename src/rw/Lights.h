#pragma once

extern RpLight *pAmbient;
extern RpLight *pDirect;
extern RpLight *pExtraDirectionals[4];
extern int LightStrengths[4];
extern int NumExtraDirLightsInWorld;

// Per-frame time-of-day colours. SetLightsWithTimeOfDayColour fills these; the
// crowd shader uses them so its shading matches the real peds standing next to
// it instead of a hardcoded light direction.
extern RwRGBAReal AmbientLightColourForFrame;
extern RwRGBAReal AmbientLightColourForFrame_PedsCarsAndObjects;
extern RwRGBAReal DirectionalLightColourForFrame;
// Direction the directional light actually shines from, after the night moon
// blend. Custom ped/traffic shaders must shade with this instead of the raw
// timecycle sun vector, otherwise the instanced LOD does not match real peds.
extern CVector DirectionalLightDirectionForFrame;

void SetLightsWithTimeOfDayColour(RpWorld *);
RpWorld *LightsCreate(RpWorld *world);
void LightsDestroy(RpWorld *world);
void WorldReplaceNormalLightsWithScorched(RpWorld *world, float l);
void WorldReplaceScorchedLightsWithNormal(RpWorld *world);
void AddAnExtraDirectionalLight(RpWorld *world, float dirx, float diry, float dirz, float red, float green, float blue);
void RemoveExtraDirectionalLights(RpWorld *world);
void SetAmbientAndDirectionalColours(float f);
void SetFlashyColours(float f);
void SetFlashyColours_Mild(float f);
void SetBrightMarkerColours(float f);
void ReSetAmbientAndDirectionalColours(void);
void DeActivateDirectional(void);
void ActivateDirectional(void);
void SetAmbientColours(void);
void SetAmbientColoursForPedsCarsAndObjects(void);
void SetAmbientColoursToIndicateRoadGroup(int i);
void SetAmbientColours(RwRGBAReal *color);
void SetFullAmbient(void);
