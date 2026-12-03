#include <csignal>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#define WITHWINDOWS
#include "common.h"
#if defined DETECT_JOYSTICK_MENU && defined XINPUT
#include <xinput.h>
#if !defined(PSAPI_VERSION) || (PSAPI_VERSION > 1)
#pragma comment( lib, "Xinput9_1_0.lib" )
#else
#pragma comment( lib, "Xinput.lib" )
#endif
#endif
#include "Renderer.h"
#include "Occlusion.h"
#include "Credits.h"
#include "Camera.h"
#include "Weather.h"
#include "Timecycle.h"
#include "Clock.h"
#include "World.h"
#include "Vehicle.h"
#include "ModelIndices.h"
#include "Streaming.h"
#include "Boat.h"
#include "Heli.h"
#include "Artillery.h"
#include "BlackHole.h"
#include "NuclearBomb.h"
#include "NuclearAirdrop.h"
#include "Drone.h"
#include "GuidedRocket.h"
#include "Wanted.h"
#include "Automobile.h"
#include "Bike.h"
#include "Plane.h"
#include "VehicleModelInfo.h"
#include "Console.h"
#include "Debug.h"
#include "Hud.h"
#include "SceneEdit.h"
#include "Pad.h"
#include "PlayerPed.h"
#include "Radar.h"
#include "debugmenu.h"
#include "Frontend.h"
#include "WaterLevel.h"
#include "main.h"
#include "ToonShade3D.h"
#include "Destruction3D.h"
#include "ToonChar3D.h"
#include "Script.h"
#include "MBlur.h"
#include "postfx.h"
#include "custompipes.h"
#include "MemoryHeap.h"
#include "FileMgr.h"
#include "Camera.h"
#include "MBlur.h"
#include "ControllerConfig.h"
//#include "../build/PoisonCircle.h"

#ifdef DETECT_JOYSTICK_MENU
#include "crossplatform.h"
#endif

#ifndef _WIN32
#include "assert.h"
#include <stdarg.h>
#endif

#include <list>

#ifdef RWLIBS
extern "C" int vsprintf(char* const _Buffer, char const* const _Format, va_list  _ArgList);
#endif


#ifdef USE_PS2_RAND
unsigned long long myrand_seed = 1;
#else
unsigned long int myrand_seed = 1;
#endif
bool exttimefast = 0;
int
myrand(void)
{
#ifdef USE_PS2_RAND
	// Use our own implementation of rand, stolen from PS2
	myrand_seed = 0x5851F42D4C957F2D * myrand_seed + 1;
	return ((myrand_seed >> 32) & 0x7FFFFFFF);
#else
	// or original codewarrior rand
	myrand_seed = myrand_seed * 1103515245 + 12345;
	return((myrand_seed >> 16) & 0x7FFF);
#endif
}

void
mysrand(unsigned int seed)
{
	myrand_seed = seed;
}

#ifdef CUSTOM_FRONTEND_OPTIONS
#include "frontendoption.h"

void
CustomFrontendOptionsPopulate(void)
{
	// Moved to an array in MenuScreensCustom.cpp, but APIs are still available. see frontendoption.h

	// These work only if we have neo folder, so they're dynamically added
#ifdef EXTENDED_PIPELINES
	const char *vehPipelineNames[] = { "FED_MFX", "FED_NEO" };
	const char *off_on[] = { "FEM_OFF", "FEM_ON" };
	int fd = CFileMgr::OpenFile("neo/neo.txd","r");
	if (fd) {
#ifdef GRAPHICS_MENU_OPTIONS
		FrontendOptionSetCursor(MENUPAGE_GRAPHICS_SETTINGS, -3, false);
		FrontendOptionAddSelect("FED_VPL", 0, 0, MENUALIGN_LEFT, vehPipelineNames, ARRAY_SIZE(vehPipelineNames), (int8*)&CustomPipes::VehiclePipeSwitch, false, nil, "Graphics", "VehiclePipeline");
		FrontendOptionAddSelect("FED_PRM", 0, 0, MENUALIGN_LEFT, off_on, 2, (int8*)&CustomPipes::RimlightEnable, false, nil, "Graphics", "NeoRimLight");
		FrontendOptionAddSelect("FED_WLM", 0, 0, MENUALIGN_LEFT, off_on, 2, (int8*)&CustomPipes::LightmapEnable, false, nil, "Graphics", "NeoLightMaps");
		FrontendOptionAddSelect("FED_RGL", 0, 0, MENUALIGN_LEFT, off_on, 2, (int8*)&CustomPipes::GlossEnable, false, nil, "Graphics", "NeoRoadGloss");
#else
		FrontendOptionSetCursor(MENUPAGE_DISPLAY_SETTINGS, -3, false);
		FrontendOptionAddSelect("FED_VPL", 0, 0, MENUALIGN_LEFT, vehPipelineNames, ARRAY_SIZE(vehPipelineNames), (int8*)&CustomPipes::VehiclePipeSwitch, false, nil, "Graphics", "VehiclePipeline");
		FrontendOptionAddSelect("FED_PRM", 0, 0, MENUALIGN_LEFT, off_on, 2, (int8*)&CustomPipes::RimlightEnable, false, nil, "Graphics", "NeoRimLight");
		FrontendOptionAddSelect("FED_WLM", 0, 0, MENUALIGN_LEFT, off_on, 2, (int8*)&CustomPipes::LightmapEnable, false, nil, "Graphics", "NeoLightMaps");
		FrontendOptionAddSelect("FED_RGL", 0, 0, MENUALIGN_LEFT, off_on, 2, (int8*)&CustomPipes::GlossEnable, false, nil, "Graphics", "NeoRoadGloss");
#endif
		CFileMgr::CloseFile(fd);
	}
#endif

}
#endif

#ifdef LOAD_INI_SETTINGS
#include "ini_parser.hpp"

linb::ini cfg;
bool ReadIniIfExists(const char *cat, const char *key, uint32 *out)
{
	std::string strval = cfg.get(cat, key, "\xBA");
	const char *value = strval.c_str();
	char *endPtr;
	if (value && value[0] != '\xBA') {
		*out = strtoul(value, &endPtr, 0);
		return true;
	}
	return false;
}

bool ReadIniIfExists(const char *cat, const char *key, bool *out)
{
	std::string strval = cfg.get(cat, key, "\xBA");
	const char *value = strval.c_str();
	char *endPtr;
	if (value && value[0] != '\xBA') {
		*out = strtoul(value, &endPtr, 0);
		return true;
	}
	return false;
}

bool ReadIniIfExists(const char *cat, const char *key, int32 *out)
{
	std::string strval = cfg.get(cat, key, "\xBA");
	const char *value = strval.c_str();
	char *endPtr;
	if (value && value[0] != '\xBA') {
		*out = strtol(value, &endPtr, 0);
		return true;
	}
	return false;
}

bool ReadIniIfExists(const char *cat, const char *key, int8 *out)
{
	std::string strval = cfg.get(cat, key, "\xBA");
	const char *value = strval.c_str();
	char *endPtr;
	if (value && value[0] != '\xBA') {
		*out = strtol(value, &endPtr, 0);
		return true;
	}
	return false;
}

bool ReadIniIfExists(const char *cat, const char *key, float *out)
{
	std::string strval = cfg.get(cat, key, "\xBA");
	const char *value = strval.c_str();
	if (value && value[0] != '\xBA') {
		*out = atof(value);
		return true;
	}
	return false;
}

bool ReadIniIfExists(const char *cat, const char *key, char *out, int size)
{
	std::string strval = cfg.get(cat, key, "\xBA");
	const char *value = strval.c_str();
	if (value && value[0] != '\xBA') {
		strncpy(out, value, size);
		return true;
	}
	return false;
}

void StoreIni(const char *cat, const char *key, uint32 val)
{
	char temp[10];
sprintf(temp, "%u", val);
	cfg.set(cat, key, temp);
}

void StoreIni(const char *cat, const char *key, uint8 val)
{
	char temp[10];
	sprintf(temp, "%u", (uint32)val);
	cfg.set(cat, key, temp);
}

void StoreIni(const char *cat, const char *key, int32 val)
{
	char temp[10];
	sprintf(temp, "%d", val);
	cfg.set(cat, key, temp);
}

void StoreIni(const char *cat, const char *key, int8 val)
{
	char temp[10];
	sprintf(temp, "%d", (int32)val);
	cfg.set(cat, key, temp);
}

void StoreIni(const char *cat, const char *key, float val)
{
	char temp[10];
	sprintf(temp, "%f", val);
	cfg.set(cat, key, temp);
}

void StoreIni(const char *cat, const char *key, char *val, int size)
{
	cfg.set(cat, key, val);
}

const char *iniControllerActions[] = { "PED_FIREWEAPON", "PED_CYCLE_WEAPON_RIGHT", "PED_CYCLE_WEAPON_LEFT", "GO_FORWARD", "GO_BACK", "GO_LEFT", "GO_RIGHT", "PED_SNIPER_ZOOM_IN",
	"PED_SNIPER_ZOOM_OUT", "VEHICLE_ENTER_EXIT", "CAMERA_CHANGE_VIEW_ALL_SITUATIONS", "PED_JUMPING", "PED_SPRINT", "PED_LOOKBEHIND", "PED_DUCK", "PED_ANSWER_PHONE", 
#ifdef BIND_VEHICLE_FIREWEAPON
	"VEHICLE_FIREWEAPON",
#endif
	"VEHICLE_ACCELERATE", "VEHICLE_BRAKE", "VEHICLE_CHANGE_RADIO_STATION", "VEHICLE_HORN", "TOGGLE_SUBMISSIONS", "VEHICLE_HANDBRAKE", "PED_1RST_PERSON_LOOK_LEFT",
	"PED_1RST_PERSON_LOOK_RIGHT", "VEHICLE_LOOKLEFT", "VEHICLE_LOOKRIGHT", "VEHICLE_LOOKBEHIND", "VEHICLE_TURRETLEFT", "VEHICLE_TURRETRIGHT", "VEHICLE_TURRETUP", "VEHICLE_TURRETDOWN",
	"PED_CYCLE_TARGET_LEFT", "PED_CYCLE_TARGET_RIGHT", "PED_CENTER_CAMERA_BEHIND_PLAYER", "PED_LOCK_TARGET", "NETWORK_TALK", "PED_1RST_PERSON_LOOK_UP", "PED_1RST_PERSON_LOOK_DOWN",
	"_CONTROLLERACTION_36", "TOGGLE_DPAD", "SWITCH_DEBUG_CAM_ON", "TAKE_SCREEN_SHOT", "SHOW_MOUSE_POINTER_TOGGLE", "UNKNOWN_ACTION" };

const char *iniControllerTypes[] = { "kbd:", "2ndKbd:", "mouse:", "joy:" };

const char *iniMouseButtons[] = {"LEFT","MIDDLE","RIGHT","WHLUP","WHLDOWN","X1","X2"};

const char *iniKeyboardButtons[] = {"ESC","F1","F2","F3","F4","F5","F6","F7","F8","F9","F10","F11","F12",
	"INS","DEL","HOME","END","PGUP","PGDN","UP","DOWN","LEFT","RIGHT","DIVIDE","TIMES","PLUS","MINUS","PADDEL",
	"PADEND","PADDOWN","PADPGDN","PADLEFT","PAD5","NUMLOCK","PADRIGHT","PADHOME","PADUP","PADPGUP","PADINS",
	"PADENTER", "SCROLL","PAUSE","BACKSP","TAB","CAPSLK","ENTER","LSHIFT","RSHIFT","SHIFT","LCTRL","RCTRL","LALT",
	"RALT", "LWIN", "RWIN", "APPS", "NULL"};

void LoadINIControllerSettings()
{
#ifdef DETECT_JOYSTICK_MENU
#ifdef XINPUT
	int storedJoy1 = -1;
	if (ReadIniIfExists("Controller", "JoystickName", &storedJoy1)) {
		CPad::XInputJoy1 = -1;
		CPad::XInputJoy2 = -1;
		XINPUT_STATE xstate;
		memset(&xstate, 0, sizeof(XINPUT_STATE));

		// Firstly confirm & set joy 1
		if (XInputGetState(storedJoy1, &xstate) == ERROR_SUCCESS) {
			CPad::XInputJoy1 = storedJoy1;
		}

		for (int i = 0; i <= 3; i++) {
			if (XInputGetState(i, &xstate) == ERROR_SUCCESS) {
				if (CPad::XInputJoy1 == -1)
					CPad::XInputJoy1 = i;
				else if (CPad::XInputJoy2 == -1 && i != CPad::XInputJoy1)
					CPad::XInputJoy2 = i;
			}
		}

		// There is no plug event on XInput, so let's leave XInputJoy1/2 as 0/1 respectively, and hotplug will be possible.
		if (CPad::XInputJoy1 == -1) {
			CPad::XInputJoy1 = 0;
			CPad::XInputJoy2 = 1;
		} else if (CPad::XInputJoy2 == -1) {
			CPad::XInputJoy2 = (CPad::XInputJoy1 + 1) % 4;
		}
	}
#else
	ReadIniIfExists("Controller", "JoystickName", gSelectedJoystickName, 128);
#endif
#endif
	// force to default GTA behaviour (never overwrite bindings on joy change/initialization) if user init'ed/set bindings before we introduced that
	if (!ReadIniIfExists("Controller", "PadButtonsInited", &ControlsManager.ms_padButtonsInited)) {
		ControlsManager.ms_padButtonsInited = cfg.category_size("Bindings") != 0 ? 16 : 0;
	}

	for (int32 i = 0; i < MAX_CONTROLLERACTIONS; i++) {
		char value[128];
		if (ReadIniIfExists("Bindings", iniControllerActions[i], value, 128)) {
			for (int32 j = 0; j < MAX_CONTROLLERTYPES; j++){
				ControlsManager.ClearSettingsAssociatedWithAction((e_ControllerAction)i, (eControllerType)j);
			}

			for (char *binding = strtok(value,", "); binding != nil; binding = strtok(nil, ", ")) {
				int contType = -1;
				for (int32 k = 0; k < ARRAY_SIZE(iniControllerTypes); k++) {
					int len = strlen(iniControllerTypes[k]);
					if (strncmp(binding, iniControllerTypes[k], len) == 0) {
						contType = k;
						binding += len;
						break;
					}
				}
				if (contType == -1)
					continue;

				int contKey;
				if (contType == JOYSTICK) {
					char *temp;
					contKey = strtol(binding, &temp, 0);

				} else if (contType == KEYBOARD || contType == OPTIONAL_EXTRA) {
					if (strlen(binding) == 1) {
						contKey = binding[0];
					} else if(strcmp(binding, "SPC") == 0) {
						contKey = ' ';
					} else {
						for (int32 k = 0; k < ARRAY_SIZE(iniKeyboardButtons); k++) {
							if(strcmp(binding, iniKeyboardButtons[k]) == 0) {
								contKey = 1000 + k;
								break;
							}
						}
					}
				} else if (contType == MOUSE) {
					for (int32 k = 0; k < ARRAY_SIZE(iniMouseButtons); k++) {
						if(strcmp(binding, iniMouseButtons[k]) == 0) {
							contKey = 1 + k;
							break;
						}
					}
				}

				ControlsManager.SetControllerKeyAssociatedWithAction((e_ControllerAction)i, contKey, (eControllerType)contType);
			}
		}
	}
}

void SaveINIControllerSettings()
{
	for (int32 i = 0; i < MAX_CONTROLLERACTIONS; i++) {
		char value[128] = { '\0' };

		// upper limit should've been GetNumOfSettingsForAction(i), but sadly even R* doesn't use it's own system correctly, and there are gaps between orders.
		for (int32 j = SETORDER_1; j < MAX_SETORDERS; j++){

			// We respect the m_ContSetOrder, and join/implode/order the bindings according to that; using comma as seperator.
			for (int32 k = 0; k < MAX_CONTROLLERTYPES; k++){
				if (ControlsManager.m_aSettings[i][k].m_ContSetOrder == j) {
					char next[32];
					if (k == JOYSTICK) {
						snprintf(next, 32, "%s%d,", iniControllerTypes[k], ControlsManager.m_aSettings[i][k].m_Key);

					} else if (k == KEYBOARD || k == OPTIONAL_EXTRA) {
						if (ControlsManager.m_aSettings[i][k].m_Key == ' ')
							snprintf(next, 32, "%sSPC,", iniControllerTypes[k]);
						else if (ControlsManager.m_aSettings[i][k].m_Key < 256)
							snprintf(next, 32, "%s%c,", iniControllerTypes[k], ControlsManager.m_aSettings[i][k].m_Key);
						else
							snprintf(next, 32, "%s%s,", iniControllerTypes[k], iniKeyboardButtons[ControlsManager.m_aSettings[i][k].m_Key - 1000]);

					} else if (k == MOUSE) {
						snprintf(next, 32, "%s%s,", iniControllerTypes[k], iniMouseButtons[ControlsManager.m_aSettings[i][k].m_Key - 1]);
					}
					strcat(value, next);
					break;
				}
			}
		}
		int len = strlen(value);
		if (len > 0)
			value[len - 1] = '\0'; // to remove comma

		StoreIni("Bindings", iniControllerActions[i], value, 128);
	}

#ifdef DETECT_JOYSTICK_MENU
#ifdef XINPUT
	StoreIni("Controller", "JoystickName", CPad::XInputJoy1);
#else
	StoreIni("Controller", "JoystickName", gSelectedJoystickName, 128);
#endif
#endif
	StoreIni("Controller", "PadButtonsInited", ControlsManager.ms_padButtonsInited);
	cfg.write_file("reVC.ini");
}

bool LoadINISettings()
{
	if (!cfg.load_file("reVC.ini"))
		return false;

#ifdef IMPROVED_VIDEOMODE
	ReadIniIfExists("VideoMode", "Width", &FrontEndMenuManager.m_nPrefsWidth);
	ReadIniIfExists("VideoMode", "Height", &FrontEndMenuManager.m_nPrefsHeight);
	ReadIniIfExists("VideoMode", "Depth", &FrontEndMenuManager.m_nPrefsDepth);
	ReadIniIfExists("VideoMode", "Subsystem", &FrontEndMenuManager.m_nPrefsSubsystem);
	// Windowed mode is loaded below in CUSTOM_FRONTEND_OPTIONS section
#else
	ReadIniIfExists("Graphics", "VideoMode", &FrontEndMenuManager.m_nDisplayVideoMode);
#endif
	ReadIniIfExists("Controller", "HeadBob1stPerson", &TheCamera.m_bHeadBob);
	ReadIniIfExists("Controller", "HorizantalMouseSens", &TheCamera.m_fMouseAccelHorzntl);
	ReadIniIfExists("Controller", "InvertMouseVertically", &MousePointerStateHelper.bInvertVertically);
	ReadIniIfExists("Controller", "DisableMouseSteering", &CVehicle::m_bDisableMouseSteering);
	ReadIniIfExists("Controller", "Vibration", &FrontEndMenuManager.m_PrefsUseVibration);
	ReadIniIfExists("Audio", "SfxVolume", &FrontEndMenuManager.m_PrefsSfxVolume);
	ReadIniIfExists("Audio", "MusicVolume", &FrontEndMenuManager.m_PrefsMusicVolume);
	ReadIniIfExists("Audio", "MP3BoostVolume", &FrontEndMenuManager.m_PrefsMP3BoostVolume);
	ReadIniIfExists("Audio", "Radio", &FrontEndMenuManager.m_PrefsRadioStation);
	ReadIniIfExists("Audio", "SpeakerType", &FrontEndMenuManager.m_PrefsSpeakers);
	ReadIniIfExists("Audio", "Provider", &FrontEndMenuManager.m_nPrefsAudio3DProviderIndex);
	ReadIniIfExists("Audio", "DynamicAcoustics", &FrontEndMenuManager.m_PrefsDMA);
	ReadIniIfExists("Display", "Brightness", &FrontEndMenuManager.m_PrefsBrightness);
	ReadIniIfExists("Display", "DrawDistance", &FrontEndMenuManager.m_PrefsLOD);
	ReadIniIfExists("Display", "Subtitles", &FrontEndMenuManager.m_PrefsShowSubtitles);
	ReadIniIfExists("Graphics", "AspectRatio", &FrontEndMenuManager.m_PrefsUseWideScreen);
	ReadIniIfExists("Graphics", "FrameLimiter", &FrontEndMenuManager.m_PrefsFrameLimiter);
#ifdef LEGACY_MENU_OPTIONS
	ReadIniIfExists("Graphics", "VSync", &FrontEndMenuManager.m_PrefsVsyncDisp);
	ReadIniIfExists("Graphics", "Trails", &CMBlur::BlurOn);
#endif
	ReadIniIfExists("General", "SkinFile", FrontEndMenuManager.m_PrefsSkinFile, 256);
	ReadIniIfExists("Controller", "Method", &FrontEndMenuManager.m_ControlMethod);
	ReadIniIfExists("General", "Language", &FrontEndMenuManager.m_PrefsLanguage);
	ReadIniIfExists("Display", "ShowHud", &FrontEndMenuManager.m_PrefsShowHud);
	ReadIniIfExists("Display", "RadarMode", &FrontEndMenuManager.m_PrefsRadarMode);
	ReadIniIfExists("Display", "ShowLegends", &FrontEndMenuManager.m_PrefsShowLegends);

#ifdef EXTENDED_COLOURFILTER
	ReadIniIfExists("CustomPipesValues", "PostFXIntensity", &CPostFX::Intensity);
#endif
#ifdef EXTENDED_PIPELINES
	ReadIniIfExists("CustomPipesValues", "NeoVehicleShininess", &CustomPipes::VehicleShininess);
	ReadIniIfExists("CustomPipesValues", "NeoVehicleSpecularity", &CustomPipes::VehicleSpecularity);
	ReadIniIfExists("CustomPipesValues", "RimlightMult", &CustomPipes::RimlightMult);
	ReadIniIfExists("CustomPipesValues", "LightmapMult", &CustomPipes::LightmapMult);
	ReadIniIfExists("CustomPipesValues", "GlossMult", &CustomPipes::GlossMult);
#endif
	ReadIniIfExists("Rendering", "BackfaceCulling", &gBackfaceCulling);
#ifdef NEW_RENDERER
	ReadIniIfExists("Rendering", "NewRenderer", &gbNewRenderer);
#endif

#ifdef PROPER_SCALING
	ReadIniIfExists("Draw", "ProperScaling", &CDraw::ms_bProperScaling);	
#endif
#ifdef FIX_RADAR
	ReadIniIfExists("Draw", "FixRadar", &CDraw::ms_bFixRadar);	
#endif
#ifdef FIX_SPRITES
	ReadIniIfExists("Draw", "FixSprites", &CDraw::ms_bFixSprites);	
#endif
#ifdef DRAW_GAME_VERSION_TEXT
	extern bool gDrawVersionText;
	ReadIniIfExists("General", "DrawVersionText", &gDrawVersionText);
#endif

#ifdef CUSTOM_FRONTEND_OPTIONS
	bool migrate = cfg.category_size("FrontendOptions") != 0;
	for (int i = 0; i < MENUPAGES; i++) {
		for (int j = 0; j < NUM_MENUROWS; j++) {
			CMenuScreenCustom::CMenuEntry &option = aScreens[i].m_aEntries[j];
			if (option.m_Action == MENUACTION_NOTHING)
				break;
				
			// CFO check
			if (option.m_Action < MENUACTION_NOTHING && option.m_CFO->save) {
				// CFO only supports saving uint8 right now

				// Migrate from old .ini to new .ini
				if (migrate && ReadIniIfExists("FrontendOptions", option.m_CFO->save, option.m_CFO->value))
					cfg.remove("FrontendOptions", option.m_CFO->save);
				else
					ReadIniIfExists(option.m_CFO->saveCat, option.m_CFO->save, option.m_CFO->value);

				if (option.m_Action == MENUACTION_CFO_SELECT) {
					option.m_CFOSelect->lastSavedValue = option.m_CFOSelect->displayedValue = *option.m_CFO->value;
				}
			}
		}
	}
#endif

	return true;
}

void SaveINISettings()
{
#ifdef IMPROVED_VIDEOMODE
	StoreIni("VideoMode", "Width", FrontEndMenuManager.m_nPrefsWidth);
	StoreIni("VideoMode", "Height", FrontEndMenuManager.m_nPrefsHeight);
	StoreIni("VideoMode", "Depth", FrontEndMenuManager.m_nPrefsDepth);
	StoreIni("VideoMode", "Subsystem", FrontEndMenuManager.m_nPrefsSubsystem);
	// Windowed mode is loaded below in CUSTOM_FRONTEND_OPTIONS section
#else
	StoreIni("Graphics", "VideoMode", FrontEndMenuManager.m_nDisplayVideoMode);
#endif
	StoreIni("Controller", "HeadBob1stPerson", TheCamera.m_bHeadBob);
	StoreIni("Controller", "HorizantalMouseSens", TheCamera.m_fMouseAccelHorzntl);
	StoreIni("Controller", "InvertMouseVertically", MousePointerStateHelper.bInvertVertically);
	StoreIni("Controller", "DisableMouseSteering", CVehicle::m_bDisableMouseSteering);
	StoreIni("Controller", "Vibration", FrontEndMenuManager.m_PrefsUseVibration);
	StoreIni("Audio", "SfxVolume", FrontEndMenuManager.m_PrefsSfxVolume);
	StoreIni("Audio", "MusicVolume", FrontEndMenuManager.m_PrefsMusicVolume);
	StoreIni("Audio", "MP3BoostVolume", FrontEndMenuManager.m_PrefsMP3BoostVolume);
	StoreIni("Audio", "Radio", FrontEndMenuManager.m_PrefsRadioStation);
	StoreIni("Audio", "SpeakerType", FrontEndMenuManager.m_PrefsSpeakers);
	StoreIni("Audio", "Provider", FrontEndMenuManager.m_nPrefsAudio3DProviderIndex);
	StoreIni("Audio", "DynamicAcoustics", FrontEndMenuManager.m_PrefsDMA);
	StoreIni("Display", "Brightness", FrontEndMenuManager.m_PrefsBrightness);
	StoreIni("Display", "DrawDistance", FrontEndMenuManager.m_PrefsLOD);
	StoreIni("Display", "Subtitles", FrontEndMenuManager.m_PrefsShowSubtitles);
	StoreIni("Graphics", "AspectRatio", FrontEndMenuManager.m_PrefsUseWideScreen);
#ifdef LEGACY_MENU_OPTIONS
	StoreIni("Graphics", "VSync", FrontEndMenuManager.m_PrefsVsyncDisp);
	StoreIni("Graphics", "Trails", CMBlur::BlurOn);
#endif
	StoreIni("Graphics", "FrameLimiter", FrontEndMenuManager.m_PrefsFrameLimiter);
	StoreIni("General", "SkinFile", FrontEndMenuManager.m_PrefsSkinFile, 256);
	StoreIni("Controller", "Method", FrontEndMenuManager.m_ControlMethod);
	StoreIni("General", "Language", FrontEndMenuManager.m_PrefsLanguage);
	StoreIni("Display", "ShowHud", FrontEndMenuManager.m_PrefsShowHud);
	StoreIni("Display", "RadarMode", FrontEndMenuManager.m_PrefsRadarMode);
	StoreIni("Display", "ShowLegends", FrontEndMenuManager.m_PrefsShowLegends);

#ifdef EXTENDED_COLOURFILTER
	StoreIni("CustomPipesValues", "PostFXIntensity", CPostFX::Intensity);
#endif
#ifdef EXTENDED_PIPELINES
	StoreIni("CustomPipesValues", "NeoVehicleShininess", CustomPipes::VehicleShininess);
	StoreIni("CustomPipesValues", "NeoVehicleSpecularity", CustomPipes::VehicleSpecularity);
	StoreIni("CustomPipesValues", "RimlightMult", CustomPipes::RimlightMult);
	StoreIni("CustomPipesValues", "LightmapMult", CustomPipes::LightmapMult);
	StoreIni("CustomPipesValues", "GlossMult", CustomPipes::GlossMult);
#endif
	StoreIni("Rendering", "BackfaceCulling", gBackfaceCulling);
#ifdef NEW_RENDERER
	StoreIni("Rendering", "NewRenderer", gbNewRenderer);
#endif

#ifdef PROPER_SCALING	
	StoreIni("Draw", "ProperScaling", CDraw::ms_bProperScaling);	
#endif
#ifdef FIX_RADAR
	StoreIni("Draw", "FixRadar", CDraw::ms_bFixRadar);
#endif
#ifdef FIX_SPRITES
	StoreIni("Draw", "FixSprites", CDraw::ms_bFixSprites);	
#endif
#ifdef DRAW_GAME_VERSION_TEXT
	extern bool gDrawVersionText;
	StoreIni("General", "DrawVersionText", gDrawVersionText);
#endif
#ifdef CUSTOM_FRONTEND_OPTIONS
	for (int i = 0; i < MENUPAGES; i++) {
		for (int j = 0; j < NUM_MENUROWS; j++) {
			CMenuScreenCustom::CMenuEntry &option = aScreens[i].m_aEntries[j];
			if (option.m_Action == MENUACTION_NOTHING)
				break;
				
			if (option.m_Action < MENUACTION_NOTHING && option.m_CFO->save) {
				// Beware: CFO only supports saving uint8 right now
				StoreIni(option.m_CFO->saveCat, option.m_CFO->save, *option.m_CFO->value);
			}
		}
	}
#endif

	cfg.write_file("reVC.ini");
}

#endif

#ifdef DEBUGMENU
void WeaponCheat1();
void WeaponCheat2();
void WeaponCheat3();
void HealthCheat();
void VehicleCheat(int model);
void BlowUpCarsCheat();
void
pedcheat();
void
AddPedCheat();
void
ChangePlayerCheat();
void MayhemCheat();
void EverybodyAttacksPlayerCheat();
void WeaponsForAllCheat();
void FastTimeCheat();
void SlowTimeCheat();
void ExtremeTimeFast();
void MoneyCheat();
void ArmourCheat();
void WantedLevelUpCheat();
void WantedLevelDownCheat();
void SunnyWeatherCheat();
void CloudyWeatherCheat();
void RainyWeatherCheat();
void FoggyWeatherCheat();
void
FastWeatherCheat();
void
BattleRoyleOut();
void WaterLevelCheat();
void
OnlyRenderWheelsCheat();
	void ChittyChittyBangBangCheat();
void StrongGripCheat();
void SpecialCarCheats();
void PickUpChicksCheat();

DebugMenuEntry *carCol1;
DebugMenuEntry *carCol2;

void
SpawnCar(int id)
{
	CVector playerpos;
	CStreaming::RequestModel(id, 0);
	CStreaming::LoadAllRequestedModels(false);
	if(CStreaming::HasModelLoaded(id)){
		playerpos = FindPlayerCoors();
		int node;
		if(!CModelInfo::IsBoatModel(id)){
			node = ThePaths.FindNodeClosestToCoors(playerpos, 0, 100.0f, false, false);
			if(node < 0)
				return;
		}

		CVehicle *v;
		if(CModelInfo::IsBoatModel(id))
			v = new CBoat(id, MISSION_VEHICLE);
		else if(CModelInfo::IsBikeModel(id))
			v = new CBike(id, MISSION_VEHICLE);
		else
			v = new CAutomobile(id, MISSION_VEHICLE);

		if(!v) return;
		v->bHasBeenOwnedByPlayer = true;
		if(carCol1)
			DebugMenuEntrySetAddress(carCol1, &v->m_currentColour1);
		if(carCol2)
			DebugMenuEntrySetAddress(carCol2, &v->m_currentColour2);

		if(CModelInfo::IsBoatModel(id))
			v->SetPosition(TheCamera.GetPosition() + TheCamera.GetForward()*15.0f);
		else
			v->SetPosition(ThePaths.m_pathNodes[node].GetPosition());

		v->GetMatrix().GetPosition().z += 4.0f;
		v->SetOrientation(0.0f, 0.0f, 3.49f);
		v->SetStatus(STATUS_ABANDONED);
		v->m_nDoorLock = CARLOCK_UNLOCKED;
		CWorld::Add(v);
		((CAutomobile *)v)->PlaceOnRoadProperly();
	}
}

//void
//SpawnCar(int id)
//{
//	CVector playerpos;
//	CStreaming::RequestModel(id, 0);
//	CStreaming::LoadAllRequestedModels(false);
//
//	if(CStreaming::HasModelLoaded(id)) {
//		playerpos = FindPlayerCoors();
//		int node;
//		if(!CModelInfo::IsBoatModel(id)) {
//			node = ThePaths.FindNodeClosestToCoors(playerpos, 0, 100.0f, false, false);
//			if(node < 0) return;
//		}
//
//		CVehicle *v;
//		if(CModelInfo::IsBoatModel(id))
//			v = new CBoat(id, MISSION_VEHICLE);
//		else if(CModelInfo::IsBikeModel(id))
//			v = new CBike(id, MISSION_VEHICLE);
//		else
//			v = new CAutomobile(id, MISSION_VEHICLE);
//
//		if(!v) return;
//		v->bHasBeenOwnedByPlayer = true;
//
//		// // Car colours are driven by the debug menu entries
//		if(carCol1) DebugMenuEntrySetAddress(carCol1, &v->m_currentColour1);
//		if(carCol2) DebugMenuEntrySetAddress(carCol2, &v->m_currentColour2);
//
//		// // Spawn position
//		CVector spawnPos;
//		if(CModelInfo::IsBoatModel(id)) {
//			spawnPos = TheCamera.GetPosition() + TheCamera.GetForward() * 8.0f;
//		} else {
//			spawnPos = ThePaths.m_pathNodes[node].GetPosition();
//		}
//		spawnPos.z += 4.0f; // // lift the spawn point off the ground
//
//		// // Collision check: look for a safe spot
//		float radius = v->GetBoundRadius(); // // bounding radius of the car
//		CVector safePos = spawnPos;
//
//		// // Is the spawn point blocked?
//		if(CWorld::TestSphereAgainstWorld(spawnPos, radius, nullptr, true, true, true, true, true, false)) {
//			// // Blocked: search outwards ring by ring
//			bool foundSafePos = false;
//			for(int i = 1; i <= 100 && !foundSafePos; i++) { // // up to 100 rings
//				float searchRadius = i;         // ÿ// one metre per ring
//
//				// // Probe 16 directions around the ring
//				for(int dir = 0; dir < 16; dir++) {
//					CVector testPos = spawnPos;
//					testPos.x += searchRadius * sin(dir * PI / 8);
//					testPos.y += searchRadius * cos(dir * PI / 8);
//
//					if(!CWorld::TestSphereAgainstWorld(testPos, radius, nullptr, true, true, true, true, true, false)) {
//						safePos = testPos;
//						foundSafePos = true;
//						break;
//					}
//				}
//			}
//
//			if(!foundSafePos) {
//				delete v; // û// nowhere to place it, drop the car
//				return;
//			}
//		}
//
//		// // Apply the safe position and heading
//		v->SetPosition(safePos);
//		v->SetOrientation(0.0f, 0.0f, 3.49f);
//		v->SetStatus(STATUS_ABANDONED);
//		v->m_nDoorLock = CARLOCK_UNLOCKED;
//
//		// // Put the car in the world
//		CWorld::Add(v);
//
//		// // ...and snap it onto the road if it is a car or bike
//		if(!CModelInfo::IsBoatModel(id) && !CModelInfo::IsBikeModel(id)) { ((CAutomobile *)v)->PlaceOnRoadProperly(); }
//	}
//
//}

static void
FixCar(void)
{
	CVehicle *veh = FindPlayerVehicle();
	if(veh == nil)
		return;
	veh->m_fHealth = 1000.0f;
	if(veh->IsCar()){
		((CAutomobile*)veh)->Damage.SetEngineStatus(0);
		((CAutomobile*)veh)->Fix();
	}else if(veh->IsBike()){
		((CBike*)veh)->Fix();
	}
}

#ifdef MAP_ENHANCEMENTS
static void
TeleportToWaypoint(void)
{
	if (FindPlayerVehicle()) {
		if (CRadar::TargetMarkerId != -1)
			FindPlayerVehicle()->Teleport(CRadar::TargetMarkerPos + CVector(0.0f, 0.0f, FindPlayerVehicle()->GetColModel()->boundingSphere.center.z));
	} else
		if(CRadar::TargetMarkerId != -1)
			FindPlayerPed()->Teleport(CRadar::TargetMarkerPos + CVector(0.0f, 0.0f, FEET_OFFSET));
}
#endif

static void
SwitchCarCollision(void)
{
	if (FindPlayerVehicle() && FindPlayerVehicle()->IsCar())
		FindPlayerVehicle()->bUsesCollision = !FindPlayerVehicle()->bUsesCollision;
}

static void
ToggleComedy(void)
{
	CVehicle *veh = FindPlayerVehicle();
	if(veh == nil)
		return;
	veh->bComedyControls = !veh->bComedyControls;
}

static void
PlaceOnRoad(void)
{
	CVehicle *veh = FindPlayerVehicle();
	if(veh == nil)
		return;

	if(veh->IsCar())
		((CAutomobile*)veh)->PlaceOnRoadProperly();
}

static void
ResetCamStatics(void)
{
	TheCamera.Cams[TheCamera.ActiveCam].ResetStatics = true;
}

#ifdef MISSION_SWITCHER
int8 nextMissionToSwitch = 0;
static void
SwitchToMission(void)
{
	CTheScripts::SwitchToMission(nextMissionToSwitch);
}
#endif

static const char *carnames[] = {
	"landstal", "idaho", "stinger", "linerun", "peren", "sentinel", "rio", "firetruk", "trash", "stretch", "manana",
	"infernus", "voodoo", "pony", "mule", "cheetah", "ambulan", "fbicar", "moonbeam", "esperant", "taxi", "washing",
	"bobcat", "mrwhoop", "bfinject", "hunter", "police", "enforcer", "securica", "banshee", "predator", "bus",
	"rhino", "barracks", "cuban", "chopper", "angel", "coach", "cabbie", "stallion", "rumpo", "rcbandit", "romero",
	"packer", "sentxs", "admiral", "squalo", "seaspar", "pizzaboy", "gangbur", "airtrain", "deaddodo", "speeder",
	"reefer", "tropic", "flatbed", "yankee", "caddy", "zebra", "topfun", "skimmer", "pcj600", "faggio", "freeway",
	"rcbaron", "rcraider", "glendale", "oceanic", "sanchez", "sparrow", "patriot", "lovefist", "coastg", "dinghy",
	"hermes", "sabre", "sabretur", "pheonix", "walton", "regina", "comet", "deluxo", "burrito", "spand", "marquis",
	"baggage", "kaufman", "maverick", "vcnmav", "rancher", "fbiranch", "virgo", "greenwoo", "jetmax", "hotring",
	"sandking", "blistac", "polmav", "boxville", "benson", "mesa", "rcgoblin", "hotrina", "hotrinb",
	"bloodra", "bloodrb", "vicechee"
};

static CTweakVar** TweakVarsList;
static int TweakVarsListSize = -1;
static bool bAddTweakVarsNow = false;
static const char *pTweakVarsDefaultPath = NULL;

void CTweakVars::Add(CTweakVar *var)
{
	if(TweakVarsListSize == -1) {
		TweakVarsList = (CTweakVar**)malloc(64 * sizeof(CTweakVar*));
		TweakVarsListSize = 0;
	}
	if(TweakVarsListSize > 63)
		TweakVarsList = (CTweakVar**) realloc(TweakVarsList, (TweakVarsListSize + 1) * sizeof(CTweakVar*));

	TweakVarsList[TweakVarsListSize++] = var;
//	TweakVarsList.push_back(var);
	
	if ( bAddTweakVarsNow )
		var->AddDBG(pTweakVarsDefaultPath);
}

void CTweakVars::AddDBG(const char *path)
{
	pTweakVarsDefaultPath = path;

	for(int i = 0; i < TweakVarsListSize; ++i)
		TweakVarsList[i]->AddDBG(pTweakVarsDefaultPath);
	
	bAddTweakVarsNow = true;
}

void CTweakSwitch::AddDBG(const char *path)
{		
	DebugMenuEntry *e = DebugMenuAddVar(m_pPath == NULL ? path : m_pPath, m_pVarName, (int32_t *)m_pIntVar, m_pFunc, 1, m_nMin, m_nMax, m_aStr);
	DebugMenuEntrySetWrap(e, true);
}
	
void CTweakFunc::AddDBG  (const char *path) { DebugMenuAddCmd     (m_pPath == NULL ? path : m_pPath, m_pVarName, m_pFunc); }
void CTweakBool::AddDBG  (const char *path) { DebugMenuAddVarBool8(m_pPath == NULL ? path : m_pPath, m_pVarName, (int8_t *)m_pBoolVar,  NULL); }
void CTweakInt8::AddDBG  (const char *path) { DebugMenuAddVar     (m_pPath == NULL ? path : m_pPath, m_pVarName, (int8_t *)m_pIntVar,   NULL, m_nStep, m_nLoawerBound, m_nUpperBound, NULL); }
void CTweakUInt8::AddDBG (const char *path) { DebugMenuAddVar     (m_pPath == NULL ? path : m_pPath, m_pVarName, (uint8_t *)m_pIntVar,  NULL, m_nStep, m_nLoawerBound, m_nUpperBound, NULL); }
void CTweakInt16::AddDBG (const char *path) { DebugMenuAddVar     (m_pPath == NULL ? path : m_pPath, m_pVarName, (int16_t *)m_pIntVar,  NULL, m_nStep, m_nLoawerBound, m_nUpperBound, NULL); }
void CTweakUInt16::AddDBG(const char *path) { DebugMenuAddVar     (m_pPath == NULL ? path : m_pPath, m_pVarName, (uint16_t *)m_pIntVar, NULL, m_nStep, m_nLoawerBound, m_nUpperBound, NULL); }
void CTweakInt32::AddDBG (const char *path) { DebugMenuAddVar     (m_pPath == NULL ? path : m_pPath, m_pVarName, (int32_t *)m_pIntVar,  NULL, m_nStep, m_nLoawerBound, m_nUpperBound, NULL); }
void CTweakUInt32::AddDBG(const char *path) { DebugMenuAddVar     (m_pPath == NULL ? path : m_pPath, m_pVarName, (uint32_t *)m_pIntVar, NULL, m_nStep, m_nLoawerBound, m_nUpperBound, NULL); }
void CTweakFloat::AddDBG (const char *path) { DebugMenuAddVar     (m_pPath == NULL ? path : m_pPath, m_pVarName, (float *)m_pIntVar,    NULL, m_nStep, m_nLoawerBound, m_nUpperBound); }

/*
static const char *wt[] = {
			"Sunny", "Cloudy", "Rainy", "Foggy"
		};

SETTWEAKPATH("TEST");		
TWEAKSWITCH(CWeather::NewWeatherType, 0, 3, wt, NULL);
*/

void
switchWeather(void)
{
	CWeather::StreamAfterRainTimer = 0;
}

void
SpawnAirlinerNearPlayer(void)
{
	if(FindPlayerPed() == nil)
		return;

	CStreaming::RequestModel(MI_AIRTRAIN, 0);
	CStreaming::LoadAllRequestedModels(false);
	if(!CStreaming::HasModelLoaded(MI_AIRTRAIN))
		return;

	// The airliner is a plane-class model: its DFF only has the two plane wheel
	// dummies, so a car-class CAutomobile crashes in the constructor. CPlane is
	// also what the audio and path code expect for this model index.
	CPlane *plane = new CPlane(MI_AIRTRAIN, MISSION_VEHICLE);
	if(plane == nil)
		return;

	CVector fwd = FindPlayerPed()->GetForward();
	CVector pos = FindPlayerCoors() + fwd*45.0f;
	float gearHeight = 3.0f;
	CColModel *colModel = plane->GetColModel();
	if(colModel)
		gearHeight = Max(-colModel->boundingBox.min.z, 0.5f);
	bool foundGround;
	float groundZ = CWorld::FindGroundZFor3DCoord(pos.x, pos.y, pos.z + 200.0f, &foundGround);
	pos.z = foundGround ? groundZ + gearHeight + 2.0f : pos.z + 40.0f;

	plane->SetPosition(pos);
	plane->SetOrientation(0.0f, 0.0f, fwd.Heading());
	plane->SetStatus(STATUS_ABANDONED);
	plane->bHasBeenOwnedByPlayer = true;
	plane->bIsLocked = false;
	plane->bUsesCollision = true;
	plane->bIsBIGBuilding = false;
	plane->m_nDoorLock = CARLOCK_UNLOCKED;
	plane->m_isFarAway = false;
	plane->m_nPlaneId = 0;
	plane->m_nCurPathNode = 0;
	plane->m_fSpeed = 0.0f;
	// Keep the debug airliner off the scripted flight path, otherwise stepping out
	// teleports it away onto the airliner route.
	plane->m_bFreeFlight = true;

	// The airliner has no ped_frontseat dummy, so the driver would sit at the model
	// origin; drop the seat (and the camera reference that uses it) by one metre.
	CVehicleModelInfo *vmi = (CVehicleModelInfo*)CModelInfo::GetModelInfo(MI_AIRTRAIN);
	if(vmi)
		vmi->m_positions[CAR_POS_FRONTSEAT] = CVector(0.0f, 0.0f, -1.0f);

	CWorld::Add(plane);

	if(!FindPlayerPed()->bInVehicle){
		FindPlayerPed()->SetObjective(OBJECTIVE_ENTER_CAR_AS_DRIVER, plane);
		FindPlayerPed()->WarpPedIntoCar(plane);
	}
}

// ---------------------------------------------------------------------------
// debugmenu.txt -- the whole debug menu as a text file
//
// DebugMenuPopulate() builds the menu below; this reads the same menu back from
// a text file, so a run can be set up by editing that file instead of clicking
// through the menu every launch. One setting per line:
//
//     # comment                       (also ';' and '//' at line start)
//     [Destruction]                   section = menu prefix for the lines below
//     Blast radius = 8.0              same as "Destruction|Blast radius = 8.0"
//     [Time & Weather]
//     Current Hour = 19
//     New Weather = Sunny             enums accept their menu label
//     [Toon]
//     Enabled = on                    on/off, true/false and yes/no work too
//     [Debug]
//     Reload debugmenu.txt = run      commands only accept "run"
//
// Every value is also written again 2 s into the level, because loading a save
// overwrites the clock, the weather and a few other globals -- the file should
// win over the save. Commands are only executed in that second pass: they need
// a live world (player ped, streaming) and firing them during start-up would
// dereference nil. Running the game with the file missing is a no-op.
// ---------------------------------------------------------------------------
#define DEBUGMENU_CONFIG_FILE "debugmenu.txt"
#define DEBUGMENU_CONFIG_LOG  "reVC-debugmenu.log"
#define DEBUGMENU_CONFIG_MAXLINES 320
#define DEBUGMENU_CONFIG_MAXLEN 160
#define DEBUGMENU_CONFIG_CMDDELAY 2000	// ms into the level before commands run

// 0 = empty slot, 1 = variable, 2 = command
enum { CFG_LINE_UNUSED = 0, CFG_LINE_VAR, CFG_LINE_CMD };

struct SDebugMenuConfigLine
{
	char text[DEBUGMENU_CONFIG_MAXLEN];	// "path|name=value", trimmed
	uint8 kind;
};

static struct
{
	bool read;		// the file was opened and parsed at least once
	bool replayed;		// the post-load pass already ran
	bool playStartSet;
	uint32 playStart;
	int numLines;
	char path[MAX_PATH];	// absolute, pinned by the first open ...
	char logPath[MAX_PATH];	// ... same for the log, so a later chdir cannot move it
	SDebugMenuConfigLine aLines[DEBUGMENU_CONFIG_MAXLINES];
} s_DebugMenuConfig;

static char*
cfgTrim(char *s)
{
	char *p = s;
	while(*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
		p++;
	if(p != s)
		memmove(s, p, strlen(p) + 1);
	int n = strlen(s);
	while(n > 0 && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r' || s[n-1] == '\n'))
		s[--n] = '\0';
	return s;
}

// Relative to the working directory first (that is where reVC.ini and the logs
// live), then next to the executable, so a test build in build/nuclear-build
// still finds the file the runner put in the repo root.
static FILE*
cfgFopen(const char *mode)
{
	FILE *f = fopen(s_DebugMenuConfig.path[0] ? s_DebugMenuConfig.path : DEBUGMENU_CONFIG_FILE, mode);
	if(f)
		return f;
	if(s_DebugMenuConfig.path[0])
		return nil;

	char exe[MAX_PATH];
	if(GetModuleFileNameA(nil, exe, sizeof(exe)) == 0)
		return nil;
	char *slash = strrchr(exe, '\\');
	if(slash == nil)
		return nil;
	slash[1] = '\0';
	if(strlen(exe) + strlen(DEBUGMENU_CONFIG_FILE) >= sizeof(exe))
		return nil;
	strcat(exe, DEBUGMENU_CONFIG_FILE);
	f = fopen(exe, mode);
	if(f)
		snprintf(s_DebugMenuConfig.path, sizeof(s_DebugMenuConfig.path), "%s", exe);
	return f;
}

// One line -> output of the same shape, with the section prefix applied.
// Returns false for comments / blanks / malformed lines.
static bool
cfgParseLine(char *line, const char *section, char *out, int outlen)
{
	cfgTrim(line);
	if(line[0] == '\0' || line[0] == '#' || line[0] == ';')
		return false;
	if(line[0] == '/' && line[1] == '/')
		return false;

	char *eq = strchr(line, '=');
	if(eq == nil){
		*out = '\0';
		return true;	// report the malformed line, but store nothing usable
	}
	*eq = '\0';
	char *key = cfgTrim(line);
	char *value = cfgTrim(eq + 1);
	if(key[0] == '\0' || value[0] == '\0'){
		*out = '\0';
		return true;
	}
	if(strchr(key, '|'))
		snprintf(out, outlen, "%s=%s", key, value);
	else if(section[0])
		snprintf(out, outlen, "%s|%s=%s", section, key, value);
	else
		snprintf(out, outlen, "%s=%s", key, value);
	out[outlen-1] = '\0';
	return true;
}

static void
cfgLog(const char *mode, const char *fmt, ...)
{
	FILE *log = fopen(s_DebugMenuConfig.logPath[0] ? s_DebugMenuConfig.logPath : DEBUGMENU_CONFIG_LOG, mode);
	if(log == nil)
		return;
	if(s_DebugMenuConfig.logPath[0] == '\0')
		_fullpath(s_DebugMenuConfig.logPath, DEBUGMENU_CONFIG_LOG, sizeof(s_DebugMenuConfig.logPath));
	va_list va;
	va_start(va, fmt);
	vfprintf(log, fmt, va);
	va_end(va);
	fputc('\n', log);
	fclose(log);
}

// Split "path|name=value" (already normalised by cfgParseLine).
static bool
cfgSplit(const char *text, char *path, int pathlen, char *name, int namelen, const char **value)
{
	const char *bar = strchr(text, '|');
	const char *eq = strchr(text, '=');
	if(bar == nil || eq == nil || bar > eq)
		return false;
	int npath = bar - text;
	int nname = eq - bar - 1;
	if(npath <= 0 || npath >= pathlen || nname <= 0 || nname >= namelen)
		return false;
	memcpy(path, text, npath);
	path[npath] = '\0';
	memcpy(name, bar + 1, nname);
	name[nname] = '\0';
	*value = eq + 1;
	return true;
}

// Read the file and apply the variables. Command lines are only collected --
// see DebugMenuConfigProcess().
static void
DebugMenuConfigLoad(bool verbose)
{
	// A reload during the level must not re-arm the command pass: it runs once
	// per launch, 2 s into the level, and "reload" is documented as variables
	// only (firing "give nuclear bomb" again from a hotkey would be a trap).
	bool cmdsAlreadyRan = s_DebugMenuConfig.replayed;

	s_DebugMenuConfig.read = false;
	s_DebugMenuConfig.replayed = cmdsAlreadyRan;
	s_DebugMenuConfig.numLines = 0;

	if(verbose)
		cfgLog("w", "[debugmenu] config %s", s_DebugMenuConfig.path[0] ? s_DebugMenuConfig.path : DEBUGMENU_CONFIG_FILE);

	FILE *f = cfgFopen("r");
	if(f == nil){
		if(verbose)
			cfgLog("a", "[debugmenu] %s not found, menu left at its defaults", DEBUGMENU_CONFIG_FILE);
		return;
	}
	if(s_DebugMenuConfig.path[0] == '\0')
		_fullpath(s_DebugMenuConfig.path, DEBUGMENU_CONFIG_FILE, sizeof(s_DebugMenuConfig.path));
	if(verbose)
		cfgLog("a", "[debugmenu] reading %s", s_DebugMenuConfig.path);

	char section[96] = "";
	char line[512];
	int numLine = 0;
	int nBad = 0;
	int nCmdQueued = 0;
	while(fgets(line, sizeof(line), f)){
		numLine++;
		if(numLine == 1 && (uint8)line[0] == 0xEF && (uint8)line[1] == 0xBB && (uint8)line[2] == 0xBF)
			memmove(line, line + 3, strlen(line + 3) + 1);	// UTF-8 BOM
		cfgTrim(line);
		if(line[0] == '['){
			char *end = strchr(line, ']');
			if(end){
				*end = '\0';
				snprintf(section, sizeof(section), "%s", cfgTrim(line + 1));
			}
			continue;
		}
		char text[DEBUGMENU_CONFIG_MAXLEN];
		bool usable = cfgParseLine(line, section, text, sizeof(text));
		if(!usable)
			continue;
		if(text[0] == '\0'){
			nBad++;
			if(verbose)
				cfgLog("a", "[debugmenu]   ignored   line %d: %s", numLine, line);
			continue;
		}

		char path[96], name[96];
		const char *value;
		if(!cfgSplit(text, path, sizeof(path), name, sizeof(name), &value)){
			nBad++;
			if(verbose)
				cfgLog("a", "[debugmenu]   ignored   %s (no [Section] in front of it?)", text);
			continue;
		}

		// Classify first: a command is held back, everything else is written now.
		int r = DebugMenuApplyText(path, name, value, false);
		uint8 kind;
		if(r == -2){
			kind = CFG_LINE_CMD;
			nCmdQueued++;
			if(verbose)
				cfgLog("a", "[debugmenu]   %-9s %s", "queued", text);
		}else if(r > 0){
			kind = CFG_LINE_VAR;
			if(verbose)
				cfgLog("a", "[debugmenu]   %-9s %s", "set", text);
		}else{
			nBad++;
			if(verbose)
				cfgLog("a", "[debugmenu]   %-9s %s", r == -1 ? "rejected" : "no entry", text);
			continue;
		}

		if(s_DebugMenuConfig.numLines < DEBUGMENU_CONFIG_MAXLINES){
			SDebugMenuConfigLine *ln = &s_DebugMenuConfig.aLines[s_DebugMenuConfig.numLines++];
			snprintf(ln->text, sizeof(ln->text), "%s", text);
			ln->kind = kind;
		}else{
			nBad++;
			if(verbose)
				cfgLog("a", "[debugmenu]   overflow  %s", text);
		}
	}
	fclose(f);

	s_DebugMenuConfig.read = true;
	if(verbose)
		cfgLog("a", "[debugmenu] %d applied now, %d queued for the level, %d ignored",
			s_DebugMenuConfig.numLines - nCmdQueued, nCmdQueued, nBad);
}

// Called once per frame from CGame::Process. The save file has been loaded by
// now, so this is where the file gets the last word over the save.
void
DebugMenuConfigProcess(void)
{
	if(!s_DebugMenuConfig.read || s_DebugMenuConfig.replayed)
		return;
	if(gGameState != GS_PLAYING_GAME)
		return;
	if(!s_DebugMenuConfig.playStartSet){
		s_DebugMenuConfig.playStartSet = true;
		s_DebugMenuConfig.playStart = CTimer::GetTimeInMilliseconds();
		return;
	}
	if(CTimer::GetTimeInMilliseconds() - s_DebugMenuConfig.playStart < DEBUGMENU_CONFIG_CMDDELAY)
		return;

	s_DebugMenuConfig.replayed = true;
	int nVar = 0, nCmd = 0, nBad = 0, nMiss = 0;
	for(int i = 0; i < s_DebugMenuConfig.numLines; i++){
		SDebugMenuConfigLine *ln = &s_DebugMenuConfig.aLines[i];
		char path[96], name[96];
		const char *value;
		if(!cfgSplit(ln->text, path, sizeof(path), name, sizeof(name), &value))
			continue;
		int r = DebugMenuApplyText(path, name, value, true);
		if(r > 0){
			if(ln->kind == CFG_LINE_CMD)
				nCmd += r;
			else
				nVar += r;
		}else if(r == -1)
			nBad++;
		else if(r == 0)
			nMiss++;
	}
	cfgLog("a", "[debugmenu] 2s in: %d variables re-applied, %d commands run, %d rejected, %d gone",
		nVar, nCmd, nBad, nMiss);
}

void
DebugMenuPopulate(void)
{
	if(1){
		static const char *weathers[] = {
			"Sunny", "Cloudy", "Rainy", "Foggy", "Extrasunny", "Stormy"
		};
		static const char *extracols[] = {
			"1 - Malibu club",
			"2 - Strib club",
			"3 - Hotel",
			"4 - Bank",
			"5 - Police HQ",
			"6 - Mall",
			"7 - Rifle Range",
			"8 - Mansion",
			"9 - Dirt ring",
			"10 - Blood ring",
			"11 - Hot ring",
			"12 - Concert hall",
			"13 - Auntie Poulets",
			"14 - Intro at docks",
			"15 - Biker bar",
			"16 - Intro cafe",
			"17 - Studio",
			"18", "19", "20", "21", "22", "23", "24"
		};
	//	float *temp = (float *)CWaterLevel::waterlv;
		DebugMenuEntry *e;
		e = DebugMenuAddVar("Time & Weather", "Current Hour", &CClock::GetHoursRef(), nil, 1, 0, 23, nil);
		DebugMenuEntrySetWrap(e, true);
		e = DebugMenuAddVar("Time & Weather", "Current Minute", &CClock::GetMinutesRef(),
			[](){ CWeather::InterpolationValue = CClock::GetMinutes()/60.0f; }, 1, 0, 59, nil);
			DebugMenuEntrySetWrap(e, true);
		e = DebugMenuAddVar("Time & Weather", "Old Weather", (int16*)&CWeather::OldWeatherType, switchWeather, 1, 0, 5, weathers);
		DebugMenuEntrySetWrap(e, true);
		e = DebugMenuAddVar("Time & Weather", "New Weather", (int16*)&CWeather::NewWeatherType, switchWeather, 1, 0, 5, weathers);
		DebugMenuEntrySetWrap(e, true);
		DebugMenuAddVarBool32("Time & Weather", "Extracolours On", &CTimeCycle::m_bExtraColourOn, nil);
		DebugMenuAddVar("Time & Weather", "Extracolour", &CTimeCycle::m_ExtraColour, nil, 1, 0, 23, extracols);
		DebugMenuAddVar("Time & Weather", "Time scale", (float*)&CTimer::GetTimeScale(), nil, 0.1f, 0.0f, 10.0f);
		//DebugMenuAddVar("Time & Weather", "Time scale2", (float *)&CTimer::GetTimeScale(), ExtremeTimeFast, 0.1f, 10.0f, 50.0f);
	//	DebugMenuAddVar("Time & Weather", "waterlevel", (float *)CWaterLevel::waterlv, nil, 0.1f, 0.0f, 20.0f);
		//if(*temp != *CWaterLevel::waterlv) CWaterLevel::LowerWaterLevel();

		DebugMenuAddCmd("Cheats", "Weapon set 1", WeaponCheat1);
		DebugMenuAddCmd("Cheats", "Weapon set 2", WeaponCheat2);
		DebugMenuAddCmd("Cheats", "Weapon set 3", WeaponCheat3);
		DebugMenuAddCmd("Cheats", "pedadd", pedcheat);

		DebugMenuAddCmd("Cheats", "Money", MoneyCheat);
		DebugMenuAddCmd("Cheats", "Health", HealthCheat);
		DebugMenuAddCmd("Cheats", "Armour", ArmourCheat);
		DebugMenuAddCmd("Cheats", "Wanted level up", WantedLevelUpCheat);
		DebugMenuAddCmd("Cheats", "Wanted level down", WantedLevelDownCheat);
		//DebugMenuAddCmd("Cheats", "Tank", []() { VehicleCheat(MI_TAXI); });
		DebugMenuAddCmd("Cheats", "Blow up cars", BlowUpCarsCheat);
		DebugMenuAddCmd("Cheats", "Change player", ChangePlayerCheat);
		DebugMenuAddCmd("Cheats", "AddPed", AddPedCheat);

		//DebugMenuAddCmd("Cheats", "Mayhem", MayhemCheat);
		DebugMenuAddCmd("Cheats", "Everybody attacks player", EverybodyAttacksPlayerCheat);
		DebugMenuAddCmd("Cheats", "Weapons for all", WeaponsForAllCheat);
		DebugMenuAddCmd("Cheats", "Fast time", FastTimeCheat);
		DebugMenuAddCmd("Cheats", "Slow time", SlowTimeCheat);
		DebugMenuAddCmd("Cheats", "ExtremeFastTime", ExtremeTimeFast);
		DebugMenuAddCmd("Cheats", "Sunny weather", SunnyWeatherCheat);
		DebugMenuAddCmd("Cheats", "Cloudy weather", CloudyWeatherCheat);
		DebugMenuAddCmd("Cheats", "Rainy weather", RainyWeatherCheat);
		DebugMenuAddCmd("Cheats", "Foggy weather", FoggyWeatherCheat);
		DebugMenuAddCmd("Cheats", "Fast weather", FastWeatherCheat);
		//DebugMenuAddCmd("Cheats", "Only render wheels", OnlyRenderWheelsCheat);
		//DebugMenuAddCmd("Cheats", "Chitty chitty bang bang", ChittyChittyBangBangCheat);
		//DebugMenuAddCmd("Cheats", "Strong grip", StrongGripCheat);
		//DebugMenuAddCmd("Cheats", "Special car", SpecialCarCheats);
		//DebugMenuAddCmd("Cheats", "Pickup chicks", PickUpChicksCheat);
		DebugMenuAddCmd("Cheats", "BattleRoyleOut", BattleRoyleOut);

		static int spawnCarId = MI_LANDSTAL;
		e = DebugMenuAddVar("Spawn", "Spawn Car ID", &spawnCarId, nil, 1, MI_LANDSTAL, MI_VICECHEE, carnames);
		DebugMenuEntrySetWrap(e, true);
		DebugMenuAddCmd("Spawn", "Spawn Car", [](){
			if(spawnCarId == MI_CHOPPER ||
			   spawnCarId == MI_DEADDODO)
				return;
			SpawnCar(spawnCarId);
		});
		DebugMenuAddCmd("Spawn", "Spawn Airliner nearby", [](){ SpawnAirlinerNearPlayer(); });
		// Debug flight for the player on foot: WASD slides, space lifts, left shift sinks.
		{ extern uint8 gPlayerFlyMode; DebugMenuAddVarBool8("Player", "Fly mode (WASD + Space)", (int8_t*)&gPlayerFlyMode, nil); }
		{ extern uint8 gVehicleInvincible; DebugMenuAddVarBool8("Player", "Vehicle invincible", (int8_t*)&gVehicleInvincible, nil); }
		static uint8 dummy;
		carCol1 = DebugMenuAddVar("Spawn", "First colour", &dummy, nil, 1, 0, 255, nil);
		carCol2 = DebugMenuAddVar("Spawn", "Second colour", &dummy, nil, 1, 0, 255, nil);
		DebugMenuAddCmd("Spawn", "Spawn Stinger", [](){ SpawnCar(MI_STINGER); });
		DebugMenuAddCmd("Spawn", "Spawn Infernus", [](){ SpawnCar(MI_INFERNUS); });
		DebugMenuAddCmd("Spawn", "Spawn Cheetah", [](){ SpawnCar(MI_CHEETAH); });
		DebugMenuAddCmd("Spawn", "Spawn Phoenix", [](){ SpawnCar(MI_PHEONIX); });
		DebugMenuAddCmd("Spawn", "Spawn Banshee", [](){ SpawnCar(MI_BANSHEE); });
		DebugMenuAddCmd("Spawn", "Spawn Esperanto", [](){ SpawnCar(MI_ESPERANT); });
		DebugMenuAddCmd("Spawn", "Spawn Stallion", [](){ SpawnCar(MI_STALLION); });
		DebugMenuAddCmd("Spawn", "Spawn Admiral", [](){ SpawnCar(MI_ADMIRAL); });
		DebugMenuAddCmd("Spawn", "Spawn Washington", [](){ SpawnCar(MI_WASHING); });
		DebugMenuAddCmd("Spawn", "Spawn Taxi", [](){ SpawnCar(MI_TAXI); });
		/*DebugMenuAddCmd("Spawn", "Spawn Police", [](){ SpawnCar(MI_POLICE); });*/
		DebugMenuAddCmd("Spawn", "Spawn Enforcer", [](){ SpawnCar(MI_ENFORCER); });
		DebugMenuAddCmd("Spawn", "Spawn Cuban", [](){ SpawnCar(MI_CUBAN); });
		DebugMenuAddCmd("Spawn", "Spawn Voodoo", [](){ SpawnCar(MI_VOODOO); });
		DebugMenuAddCmd("Spawn", "Spawn BF injection", [](){ SpawnCar(MI_BFINJECT); });
		DebugMenuAddCmd("Spawn", "Spawn Maverick", [](){ SpawnCar(MI_MAVERICK); });
		DebugMenuAddCmd("Spawn", "Spawn VCN Maverick", [](){ SpawnCar(MI_VCNMAV); });
		DebugMenuAddCmd("Spawn", "Spawn Sparrow", [](){ SpawnCar(MI_SPARROW); });
		DebugMenuAddCmd("Spawn", "Spawn Sea Sparrow", [](){ SpawnCar(MI_SEASPAR); });
		DebugMenuAddCmd("Spawn", "Spawn Hunter", [](){ SpawnCar(MI_HUNTER); });
		DebugMenuAddCmd("Spawn", "Spawn Rhino", [](){ SpawnCar(MI_RHINO); });
		DebugMenuAddCmd("Spawn", "Spawn Firetruck", [](){ SpawnCar(MI_FIRETRUCK); });
		DebugMenuAddCmd("Spawn", "Spawn Predator", [](){ SpawnCar(MI_PREDATOR); });
		DebugMenuAddCmd("Spawn", "Spawn PCJ 600", [](){ SpawnCar(MI_PCJ600); });
		/*DebugMenuAddCmd("Spawn", "Spawn Faggio", [](){ SpawnCar(MI_FAGGIO); });
		DebugMenuAddCmd("Spawn", "Spawn Freeway", [](){ SpawnCar(MI_FREEWAY); });
		DebugMenuAddCmd("Spawn", "Spawn Squalo", [](){ SpawnCar(MI_SQUALO); });
		DebugMenuAddCmd("Spawn", "Spawn Skimmer", []() { SpawnCar(MI_COACH); });*/
		   DebugMenuAddCmd("Spawn", "Spawn RCplane", []() { SpawnCar(MI_RCRAIDER); });
		DebugMenuAddCmd("Spawn", "Spawn RCCar", []() { SpawnCar(MI_RCBARON); });
		DebugMenuAddCmd("Spawn", "Spawn RCfly", []() { SpawnCar(MI_RCBANDIT); });
		DebugMenuAddCmd("Spawn", "Spawn RCfly", []() { SpawnCar(MI_RCGOBLIN); });

		DebugMenuAddCmd("Weapons", "Give blue bomb", []() {
			CPlayerPed *p = FindPlayerPed();
			if (p) {
				// Stream the grenade model first: without it the weapon model
				// and the grenade animation block are missing, and the first
				// throw crashes in the animation lookup.
				CStreaming::RequestModel(MI_GRENADE, STREAMFLAGS_DONT_REMOVE);
				CStreaming::LoadAllRequestedModels(false);
				CStreaming::SetModelIsDeletable(MI_GRENADE);
				p->GiveWeapon(WEAPONTYPE_BLUEBOMB, 10, false);
				p->SetCurrentWeapon(WEAPONTYPE_BLUEBOMB);
			}
		});
		DebugMenuAddCmd("Weapons", "Give black hole", []() {
			CPlayerPed *p = FindPlayerPed();
			if (p) {
				// Same reason as the blue bomb: stream MI_GRENADE and the
				// grenade animation block before handing out the weapon.
				CStreaming::RequestModel(MI_GRENADE, STREAMFLAGS_DONT_REMOVE);
				CStreaming::LoadAllRequestedModels(false);
				CStreaming::SetModelIsDeletable(MI_GRENADE);
				p->GiveWeapon(WEAPONTYPE_BLACKHOLE, 9999, false);
				p->SetCurrentWeapon(WEAPONTYPE_BLACKHOLE);
			}
		});
		DebugMenuAddCmd("Black hole", "Spawn at crosshair", []() { CBlackHole::DebugSpawnAtCrosshair(); });
		DebugMenuAddCmd("Black hole", "Spawn cluster of 3", []() { CBlackHole::DebugSpawnCluster(3); });
		DebugMenuAddCmd("Black hole", "Spawn cluster of 6", []() { CBlackHole::DebugSpawnCluster(6); });
		DebugMenuAddCmd("Black hole", "Merge test (two holes)", []() { CBlackHole::DebugMergeTest(); });
		DebugMenuAddCmd("Black hole", "Clear all", []() { CBlackHole::DebugClearAll(); });
		DebugMenuAddCmd("Weapons", "Give nuclear bomb", []() {
			CPlayerPed *p = FindPlayerPed();
			if (p) {
				CStreaming::RequestModel(MI_GRENADE, STREAMFLAGS_DONT_REMOVE);
				CStreaming::LoadAllRequestedModels(false);
				CStreaming::SetModelIsDeletable(MI_GRENADE);
				p->GiveWeapon(WEAPONTYPE_NUCLEAR, 10, false);
				p->SetCurrentWeapon(WEAPONTYPE_NUCLEAR);
			}
		});
		DebugMenuAddCmd("Nuclear bomb", "Detonate ahead", []() { CNuclearBomb::DebugDetonate(); });
		DebugMenuAddCmd("Nuclear bomb", "Clear effects", []() { CNuclearBomb::DebugClear(); });
		DebugMenuAddCmd("Weapons", "Give nuclear airdrop", []() {
			CPlayerPed *p = FindPlayerPed();
			if (p) {
				// The fifteen hulls reuse the airliner model; stream it first so the
				// first designator shot is not swallowed by the loading check.
				CStreaming::RequestModel(MI_AIRTRAIN, STREAMFLAGS_DONT_REMOVE);
				CStreaming::LoadAllRequestedModels(false);
				CStreaming::SetModelIsDeletable(MI_AIRTRAIN);
				p->GiveWeapon(WEAPONTYPE_NUCLEAR_AIRDROP, 5, false);
				p->SetCurrentWeapon(WEAPONTYPE_NUCLEAR_AIRDROP);
			}
		});
		DebugMenuAddCmd("Nuclear airdrop", "Drop ahead", []() { CNuclearAirdrop::DebugDropAhead(); });
		DebugMenuAddCmd("Nuclear airdrop", "Clear formation", []() { CNuclearAirdrop::Clear(); });
		DebugMenuAddCmd("Weapons", "Give drone", []() {
			CPlayerPed *p = FindPlayerPed();
			if (p) {
				// The drone reuses the camera model and its TXD icon; stream it
				// before the weapon so the HUD icon and animation are present.
				CStreaming::RequestModel(MI_CAMERA, STREAMFLAGS_DONT_REMOVE);
				CStreaming::LoadAllRequestedModels(false);
				CStreaming::SetModelIsDeletable(MI_CAMERA);
				p->GiveWeapon(WEAPONTYPE_DRONE, 10, false);
				p->SetCurrentWeapon(WEAPONTYPE_DRONE);
			}
		});
		DebugMenuAddCmd("Weapons", "Give drone rain", []() {
			CPlayerPed *p = FindPlayerPed();
			if (p) {
				// Same model, icon and animation as the single-strike drone.
				CStreaming::RequestModel(MI_CAMERA, STREAMFLAGS_DONT_REMOVE);
				CStreaming::LoadAllRequestedModels(false);
				CStreaming::SetModelIsDeletable(MI_CAMERA);
				p->GiveWeapon(WEAPONTYPE_DRONE_RAIN, 10, false);
				p->SetCurrentWeapon(WEAPONTYPE_DRONE_RAIN);
			}
		});
		DebugMenuAddCmd("Weapons", "Give artillery", []() {
			CPlayerPed *p = FindPlayerPed();
			if (p) {
				// Camera-type designator: right-click scope, fire marks the barrage centre.
				CStreaming::RequestModel(MI_CAMERA, STREAMFLAGS_DONT_REMOVE);
				CStreaming::LoadAllRequestedModels(false);
				CStreaming::SetModelIsDeletable(MI_CAMERA);
				p->GiveWeapon(WEAPONTYPE_ARTILLERY, 10, false);
				p->SetCurrentWeapon(WEAPONTYPE_ARTILLERY);
			}
		});
		DebugMenuAddCmd("Weapons", "Give guided rocket", []() {
			CPlayerPed *p = FindPlayerPed();
			if (p) {
				// Reuses model 287 (the rocket launcher) for the HUD icon, the
				// in-hand model and the sight, so stream it and its TXD first.
				CStreaming::RequestModel(287, STREAMFLAGS_DONT_REMOVE);
				CStreaming::LoadAllRequestedModels(false);
				CStreaming::SetModelIsDeletable(287);
				p->GiveWeapon(WEAPONTYPE_GUIDEDROCKET, 30, false);
				p->SetCurrentWeapon(WEAPONTYPE_GUIDEDROCKET);
			}
		});
		DebugMenuAddVar("Weapons", "Guided cam gap", &CGuidedRocket::ms_fCamGap, nil, 0.1f, 0.0f, 5.0f);
		DebugMenuAddVar("Weapons", "Guided cam up", &CGuidedRocket::ms_fCamUp, nil, 0.1f, 0.0f, 3.0f);
		DebugMenuAddVarBool8("Weapons", "Guided chase cam", &CGuidedRocket::ms_bChaseCam, nil);
		DebugMenuAddVar("Weapons", "Guided yaw sens", &CGuidedRocket::ms_fYawSens, nil, 0.01f, 0.0f, 1.0f);
		DebugMenuAddVar("Weapons", "Guided pitch sens", &CGuidedRocket::ms_fPitchSens, nil, 0.01f, 0.0f, 1.0f);
		DebugMenuAddVarBool8("Weapons", "Guided invert pitch", &CGuidedRocket::ms_bInvertPitch, nil);
		DebugMenuAddCmd("Drone", "Strike at crosshair", []() { CDrone::DebugStrikeAtCrosshair(); });
		DebugMenuAddCmd("Drone", "Rain at crosshair", []() { CDrone::DesignateRain(); });
		DebugMenuAddCmd("Drone", "Cancel all strikes", []() { CDrone::DebugCancelAll(); });
		DebugMenuAddCmd("Drone", "Fire barrage now", []() { CArtillery::DebugFireNow(); });
		DebugMenuAddCmd("Drone", "Impact FX test (nearby)", []() { CArtillery::DebugImpactFX(); });
		DebugMenuAddVarBool8("Drone", "Test camera (plane)", &CDrone::ms_bTestCamEnabled, nil);
		DebugMenuAddCmd("Drone", "Set 6-star wanted", []() {
			CPlayerPed *p = FindPlayerPed();
			if (p && p->m_pWanted) p->m_pWanted->SetWantedLevel(6);
		});
		DebugMenuAddCmd("Destruction", "Blast ahead (7 m)", []() { CDestruction3D::DebugBlastAhead(); });
		DebugMenuAddCmd("Destruction", "Clear damage", []() { CDestruction3D::DebugClear(); });
		DebugMenuAddCmd("Destruction", "Toggle enabled", []() { CDestruction3D::DebugToggle(); });
		DebugMenuAddVar("Destruction", "Blast radius", &CDestruction3D::ms_fDebugRadius, nil, 0.5f, 1.5f, 20.0f);
		DebugMenuAddCmd("Destruction", "Status (log)", []() { CDestruction3D::DebugStatus(); });





		DebugMenuAddVarBool8("Render", "Draw hud", &CHud::m_Wants_To_Draw_Hud, nil);
#ifdef PROPER_SCALING	
		DebugMenuAddVarBool8("Render", "Proper Scaling", &CDraw::ms_bProperScaling, nil);
#endif
#ifdef FIX_RADAR
		DebugMenuAddVarBool8("Render", "Fix Radar", &CDraw::ms_bFixRadar, nil);
#endif
#ifdef FIX_SPRITES
		DebugMenuAddVarBool8("Render", "Fix Sprites", &CDraw::ms_bFixSprites, nil);
#endif
		DebugMenuAddVarBool8("Render", "Backface Culling", &gBackfaceCulling, nil);
		DebugMenuAddVarBool8("Render", "PS2 Alpha test Emu", &gPS2alphaTest, nil);
		DebugMenuAddVarBool8("Render", "Frame limiter", &FrontEndMenuManager.m_PrefsFrameLimiter, nil);
		DebugMenuAddVarBool8("Render", "VSynch", &FrontEndMenuManager.m_PrefsVsync, nil);
		DebugMenuAddVar("Render", "Max FPS", &RsGlobal.maxFPS, nil, 1, 1, 1000, nil);
#ifdef NEW_RENDERER
		DebugMenuAddVarBool8("Render", "New Renderer", &gbNewRenderer, nil);
extern bool gbRenderRoads;
extern bool gbRenderEverythingBarRoads;
extern bool gbRenderFadingInUnderwaterEntities;
extern bool gbRenderFadingInEntities;
extern bool gbRenderWater;
extern bool gbRenderBoats;
extern bool gbRenderVehicles;
extern bool gbRenderWorld0;
extern bool gbRenderWorld1;
extern bool gbRenderWorld2;
		DebugMenuAddVarBool8("Debug Render", "gbRenderRoads", &gbRenderRoads, nil);
		DebugMenuAddVarBool8("Debug Render", "gbRenderEverythingBarRoads", &gbRenderEverythingBarRoads, nil);
		DebugMenuAddVarBool8("Debug Render", "gbRenderFadingInUnderwaterEntities", &gbRenderFadingInUnderwaterEntities, nil);
		DebugMenuAddVarBool8("Debug Render", "gbRenderFadingInEntities", &gbRenderFadingInEntities, nil);
		DebugMenuAddVarBool8("Debug Render", "gbRenderWater", &gbRenderWater, nil);
		DebugMenuAddVarBool8("Debug Render", "gbRenderBoats", &gbRenderBoats, nil);
		DebugMenuAddVarBool8("Debug Render", "gbRenderVehicles", &gbRenderVehicles, nil);
		DebugMenuAddVarBool8("Debug Render", "gbRenderWorld0", &gbRenderWorld0, nil);
		DebugMenuAddVarBool8("Debug Render", "gbRenderWorld1", &gbRenderWorld1, nil);
		DebugMenuAddVarBool8("Debug Render", "gbRenderWorld2", &gbRenderWorld2, nil);
#endif

#ifdef EXTENDED_COLOURFILTER
		static const char *filternames[] = { "None", "Simple", "Normal", "Mobile" };
		e = DebugMenuAddVar("Render", "Colourfilter", &CPostFX::EffectSwitch, nil, 1, CPostFX::POSTFX_OFF, CPostFX::POSTFX_MOBILE, filternames);
		DebugMenuEntrySetWrap(e, true);
		DebugMenuAddVar("Render", "Intensity", &CPostFX::Intensity, nil, 0.05f, 0, 10.0f);
		DebugMenuAddVarBool8("Render", "Blur", &CPostFX::BlurOn, nil);
		DebugMenuAddVarBool8("Render", "Motion Blur", &CPostFX::MotionBlurOn, nil);
#endif
		DebugMenuAddVar("Render", "Drunkness", &CMBlur::Drunkness, nil, 0.05f, 0, 1.0f);
#ifndef MASTER
		DebugMenuAddVarBool8("Render", "Occlusion debug", &bDispayOccDebugStuff, nil);
#endif
#ifdef EXTENDED_PIPELINES
		static const char *vehpipenames[] = { "MatFX", "Neo" };
		e = DebugMenuAddVar("Render", "Vehicle Pipeline", &CustomPipes::VehiclePipeSwitch, nil,
			1, CustomPipes::VEHICLEPIPE_MATFX, CustomPipes::VEHICLEPIPE_NEO, vehpipenames);
		DebugMenuEntrySetWrap(e, true);
		DebugMenuAddVar("Render", "Neo Vehicle Shininess", &CustomPipes::VehicleShininess, nil, 0.1f, 0, 1.0f);
		DebugMenuAddVar("Render", "Neo Vehicle Specularity", &CustomPipes::VehicleSpecularity, nil, 0.1f, 0, 1.0f);
		DebugMenuAddVarBool8("Render", "Neo Ped Rim light enable", &CustomPipes::RimlightEnable, nil);
		DebugMenuAddVar("Render", "Mult", &CustomPipes::RimlightMult, nil, 0.1f, 0, 1.0f);
		DebugMenuAddVarBool8("Render", "Neo World Lightmaps enable", &CustomPipes::LightmapEnable, nil);
		DebugMenuAddVar("Render", "Mult", &CustomPipes::LightmapMult, nil, 0.1f, 0, 1.0f);
		DebugMenuAddVarBool8("Render", "Neo Road Gloss enable", &CustomPipes::GlossEnable, nil);
		DebugMenuAddVar("Render", "Mult", &CustomPipes::GlossMult, nil, 0.1f, 0, 1.0f);
#endif
		DebugMenuAddVarBool8("Debug Render", "Show Ped Paths", &gbShowPedPaths, nil);
		DebugMenuAddVarBool8("Debug Render", "Show Car Paths", &gbShowCarPaths, nil);
		DebugMenuAddVarBool8("Debug Render", "Show Car Path Links", &gbShowCarPathsLinks, nil);
		DebugMenuAddVarBool8("Debug Render", "Show Collision Lines", &gbShowCollisionLines, nil);
		DebugMenuAddVarBool8("Debug Render", "Show Collision Polys", &gbShowCollisionPolys, nil);
		DebugMenuAddVarBool8("Debug Render", "Don't render Buildings", &gbDontRenderBuildings, nil);
		DebugMenuAddVarBool8("Debug Render", "Don't render Big Buildings", &gbDontRenderBigBuildings, nil);
		DebugMenuAddVarBool8("Debug Render", "Don't render Peds", &gbDontRenderPeds, nil);
		DebugMenuAddVarBool8("Debug Render", "Don't render Vehicles", &gbDontRenderVehicles, nil);
		DebugMenuAddVarBool8("Debug Render", "Don't render Objects", &gbDontRenderObjects, nil);
		DebugMenuAddVarBool8("Debug Render", "Don't Render Water", &gbDontRenderWater, nil);

		{
			DebugMenuAddVarBool32("Toon", "Enabled", &ToonTuning.enabled, nil);
			DebugMenuAddCmd("Toon", "Place at player", CToonShade3D::PlaceGalleryAtPlayer);
			DebugMenuAddCmd("Toon", "Place ahead (camera)", []() { CToonShade3D::PlaceGalleryInFrontOfCamera(14.0f); });
			DebugMenuAddCmd("Toon", "Remove gallery", CToonShade3D::RemoveGallery);
			DebugMenuAddCmd("Toon", "Reset tuning", CToonShade3D::ResetTuning);
			DebugMenuAddVar("Toon", "Row height", &ToonTuning.rowHeight, nil, 0.1f, 0.6f, 6.0f);
			DebugMenuAddVar("Toon", "Row spacing", &ToonTuning.rowSpacing, nil, 0.05f, 1.5f, 4.0f);
			DebugMenuAddVar("Toon", "Ball scale", &ToonTuning.ballScale, nil, 0.02f, 0.5f, 1.6f);
			DebugMenuAddVar("Toon", "Glass opacity", &ToonTuning.glassOpacity, nil, 0.01f, 0.02f, 0.98f);
			DebugMenuAddVar("Toon", "Cloth weave", &ToonTuning.clothWeave, nil, 0.05f, 0.0f, 1.0f);
			DebugMenuAddVar("Toon", "Cloth bands", &ToonTuning.bands, nil, 1, 1, 8, nil);
			DebugMenuAddVar("Toon", "Cloth softness", &ToonTuning.bandSoftness, nil, 0.01f, 0.15f, 0.49f);
			DebugMenuAddVar("Toon", "Comic bands", &ToonTuning.comicBands, nil, 1, 1, 8, nil);
			DebugMenuAddVar("Toon", "Comic softness", &ToonTuning.comicSoftness, nil, 0.01f, 0.0f, 0.49f);
			DebugMenuAddVar("Toon", "Metal rough bias", &ToonTuning.metalRoughBias, nil, 0.02f, 0.0f, 1.0f);
			DebugMenuAddVar("Toon", "Metal env gain", &ToonTuning.envStrength, nil, 0.05f, 0.0f, 2.5f);
			DebugMenuAddVar("Toon", "Spec strength", &ToonTuning.specStrength, nil, 0.05f, 0.0f, 3.0f);
			DebugMenuAddVar("Toon", "Spec power", &ToonTuning.specPower, nil, 4.0f, 1.0f, 256.0f);
			DebugMenuAddVar("Toon", "Rim strength", &ToonTuning.rimStrength, nil, 0.05f, 0.0f, 3.0f);
			DebugMenuAddVar("Toon", "Rim power", &ToonTuning.rimPower, nil, 0.1f, 0.25f, 8.0f);
			DebugMenuAddVar("Toon", "Ambient", &ToonTuning.ambient, nil, 0.05f, 0.0f, 1.5f);
			DebugMenuAddVar("Toon", "Shadow tint", &ToonTuning.shadowTint, nil, 0.05f, 0.0f, 1.0f);
			DebugMenuAddVar("Toon", "Outline width", &ToonTuning.outlineWidth, nil, 0.005f, 0.0f, 0.2f);
			DebugMenuAddVarBool32("Toon", "Outline", &ToonTuning.outline, nil);
			DebugMenuAddVarBool32("Toon", "Track sun", &ToonTuning.trackSun, nil);
			DebugMenuEntry *toonYawEntry = DebugMenuAddVar("Toon", "Light yaw", &ToonTuning.lightYaw, nil, 5.0f, 0.0f, 360.0f);
			DebugMenuEntrySetWrap(toonYawEntry, true);
			DebugMenuAddVar("Toon", "Light pitch", &ToonTuning.lightPitch, nil, 5.0f, -10.0f, 90.0f);
		}

		{
			// The protagonist switch. Bound straight onto the engine's own flag so
			// the row shows the live state instead of the pair of fire-and-forget
			// commands this used to be - those left the ped muted when switched
			// off, and Tommy stayed invisible.
			static const char *protagonists[] = { "Tommy", "Toon character" };
			DebugMenuEntry *prot = DebugMenuAddVar("Toon Char", "Protagonist",
				CToonChar3D::ReplacePlayerFlag(), nil, 1, 0, 1, protagonists);
			DebugMenuEntrySetWrap(prot, true);
			DebugMenuAddVarBool32("Toon Char", "Enabled", &ToonCharTuning.enabled, nil);
			DebugMenuAddCmd("Toon Char", "Place at player", CToonChar3D::PlaceAtPlayer);
			DebugMenuAddCmd("Toon Char", "Place ahead (camera)", []() { CToonChar3D::PlaceInFrontOfCamera(4.6f); });
			DebugMenuAddCmd("Toon Char", "Reset tuning", CToonChar3D::ResetTuning);
			DebugMenuAddVarBool32("Toon Char", "Outline", &ToonCharTuning.outline, nil);
			DebugMenuAddVar("Toon Char", "Outline width", &ToonCharTuning.outlineWidth, nil, 0.0005f, 0.0f, 0.02f);
			DebugMenuAddVar("Toon Char", "Shadow bands", &ToonCharTuning.bands, nil, 1, 1, 8, nil);
			DebugMenuAddVar("Toon Char", "Ramp softness", &ToonCharTuning.shadowSoft, nil, 0.01f, 0.0f, 0.49f);
			DebugMenuAddVar("Toon Char", "Ambient", &ToonCharTuning.ambient, nil, 0.05f, 0.0f, 1.5f);
			DebugMenuAddVar("Toon Char", "Rim strength", &ToonCharTuning.rimStrength, nil, 0.05f, 0.0f, 3.0f);
			DebugMenuAddVar("Toon Char", "Rim power", &ToonCharTuning.rimPower, nil, 0.1f, 0.25f, 8.0f);
			DebugMenuAddVar("Toon Char", "Spec strength", &ToonCharTuning.specStrength, nil, 0.05f, 0.0f, 3.0f);
			DebugMenuAddVar("Toon Char", "Spec power", &ToonCharTuning.specPower, nil, 4.0f, 1.0f, 256.0f);
			DebugMenuAddVar("Toon Char", "Face shade", &ToonCharTuning.faceShade, nil, 0.02f, 0.0f, 1.0f);
			DebugMenuAddVar("Toon Char", "Face softness", &ToonCharTuning.faceSoft, nil, 0.005f, 0.001f, 0.30f);
			DebugMenuAddVar("Toon Char", "Face tint R", &ToonCharTuning.faceTintR, nil, 0.02f, 0.0f, 1.5f);
			DebugMenuAddVar("Toon Char", "Face tint G", &ToonCharTuning.faceTintG, nil, 0.02f, 0.0f, 1.5f);
			DebugMenuAddVar("Toon Char", "Face tint B", &ToonCharTuning.faceTintB, nil, 0.02f, 0.0f, 1.5f);
			DebugMenuAddVar("Toon Char", "Night limit", &ToonCharTuning.nightLimit, nil, 0.05f, 0.0f, 1.0f);
			DebugMenuAddVar("Toon Char", "Hair metal", &ToonCharTuning.hairMetal, nil, 0.05f, 0.0f, 2.0f);
			DebugMenuAddVar("Toon Char", "Hair metal pow", &ToonCharTuning.hairMetalPower, nil, 4.0f, 4.0f, 512.0f);
			DebugMenuAddVar("Toon Char", "Scale", &ToonCharTuning.scale, nil, 0.02f, 0.5f, 1.6f);
			DebugMenuAddVar("Toon Char", "Yaw offset", &ToonCharTuning.yaw, nil, 5.0f, -180.0f, 180.0f);
			DebugMenuAddVarBool32("Toon Char", "Track sun", &ToonCharTuning.trackSun, nil);
			DebugMenuAddVarBool32("Toon Char", "Blob shadow", &ToonCharTuning.blobShadow, nil);
			DebugMenuAddVar("Toon Char", "Blob opacity", &ToonCharTuning.blobOpacity, nil, 0.05f, 0.0f, 1.0f);
			DebugMenuAddVar("Toon Char", "Idle bob", &ToonCharTuning.idleBob, nil, 0.002f, 0.0f, 0.05f);
			DebugMenuAddVar("Toon Char", "Key gain", &ToonCharTuning.keyGain, nil, 0.05f, 0.2f, 1.6f);
			DebugMenuAddVar("Toon Char", "Hair tint R", &ToonCharTuning.hairTintR, nil, 0.05f, 0.0f, 1.5f);
			DebugMenuAddVar("Toon Char", "Hair tint G", &ToonCharTuning.hairTintG, nil, 0.05f, 0.0f, 1.5f);
			DebugMenuAddVar("Toon Char", "Hair tint B", &ToonCharTuning.hairTintB, nil, 0.05f, 0.0f, 1.5f);
		}

		
		
#ifdef DRAW_GAME_VERSION_TEXT
		extern bool gDrawVersionText;
		DebugMenuAddVarBool8("Debug", "Version Text", &gDrawVersionText, nil);
#endif
		DebugMenuAddVarBool8("Debug", "Show DebugStuffInRelease", &gbDebugStuffInRelease, nil);
#ifdef TIMEBARS
		DebugMenuAddVarBool8("Debug", "Show Timebars", &gbShowTimebars, nil);
#endif
#ifndef FINAL
		DebugMenuAddVarBool8("Debug", "Print Memory Usage", &gbPrintMemoryUsage, nil);
#ifdef USE_CUSTOM_ALLOCATOR
		DebugMenuAddCmd("Debug", "Parse Heap", ParseHeap);
#endif
#endif

		DebugMenuAddVarBool8("Debug", "pad 1 -> pad 2", &CPad::m_bMapPadOneToPadTwo, nil);
#ifdef GTA_SCENE_EDIT
		DebugMenuAddVarBool8("Debug", "Edit on", &CSceneEdit::m_bEditOn, nil);
#endif
		//DebugMenuAddCmd("Debug", "Start Credits", CCredits::Start);
		//DebugMenuAddCmd("Debug", "Stop Credits", CCredits::Stop);

#ifdef RELOADABLES
// maybe put it back if we have more to reload 
//		DebugMenuAddCmd("Reload", "HUD.TXD", CHud::ReloadTXD);
#endif

#ifdef MAP_ENHANCEMENTS
		DebugMenuAddCmd("Game", "Teleport to map waypoint", TeleportToWaypoint);
#endif
		DebugMenuAddCmd("Game", "Fix Car", FixCar);
		DebugMenuAddCmd("Game", "Place Car on Road", PlaceOnRoad);
		DebugMenuAddCmd("Game", "Switch car collision", SwitchCarCollision);
		DebugMenuAddCmd("Game", "Toggle Comedy Controls", ToggleComedy);


#ifdef MISSION_SWITCHER
		DebugMenuEntry *missionEntry;
		static const char* missions[] = {
			"Initial", "Intro", "An Old Friend", "The Party", "Back Alley Brawl", "Jury Fury", "Riot",
			"Treacherous Swine", "Mall Shootout", "Guardian Angels", "Sir, Yes Sir!", "All Hands On Deck!",
			"The Chase", "Phnom Penh '86", "The Fastest Boat", "Supply & Demand", "Rub Out", "Death Row",
			"Four Iron", "Demolition Man", "Two Bit Hit", "No Escape?", "The Shootist", "The Driver",
			"The Job", "Gun Runner", "Boomshine Saigon", "Recruitment Drive", "Dildo Dodo", "Martha's Mug Shot",
			"G-spotlight", "Shakedown", "Bar Brawl", "Cop Land", "Spilling the Beans", "Hit the Courier",
			"Printworks Buy", "Sunshine Autos", "Interglobal Films Buy", "Cherry Popper Icecreams Buy",
			"Kaufman Cabs Buy", "Malibu Club Buy", "The Boatyard Buy", "Pole Position Club Buy", "El Swanko Casa Buy",
			"Links View Apartment Buy", "Hyman Condo Buy", "Ocean Heighs Aprt. Buy", "1102 Washington Street Buy",
			"Vice Point Buy", "Skumole Shack Buy", "Cap the Collector", "Keep your Friends Close...",
			"Alloy Wheels of Steel", "Messing with the Man", "Hog Tied", "Stunt Boat Challenge", "Cannon Fodder",
			"Naval Engagement", "Trojan Voodoo", "Juju Scramble", "Bombs Away!", "Dirty Lickin's", "Love Juice",
			"Psycho Killer", "Publicity Tour", "Weapon Range", "Road Kill", "Waste the Wife", "Autocide",
			"Check Out at the Check In", "Loose Ends", "V.I.P.", "Friendly Rivalry", "Cabmaggedon", "TAXI DRIVER",
			"PARAMEDIC", "FIREFIGHTER", "VIGILANTE", "HOTRING", "BLOODRING", "DIRTRING", "Sunshine Autos Races",
			"Distribution", "Downtown Chopper Checkpoint", "Ocean Beach Chopper Checkpoint", "Vice Point Chopper Checkpoint",
			"Little Haiti Chopper Checkpoint", "Trial by Dirt", "Test Track", "PCJ Playground", "Cone Crazy",
			"PIZZA BOY", "RC Raider Pickup", "RC Bandit Race", "RC Baron Race", "Checkpoint Charlie"
		};

		missionEntry = DebugMenuAddVar("Game", "Select mission", &nextMissionToSwitch, nil, 1, 0, ARRAY_SIZE(missions) - 1, missions);
		DebugMenuEntrySetWrap(missionEntry, true);
		DebugMenuAddCmd("Game", "Start selected mission ", SwitchToMission);
#endif
		extern bool PrintDebugCode;
		extern int16 DebugCamMode;
		DebugMenuAddVarBool8("Cam", "Use mouse Cam", &CCamera::m_bUseMouse3rdPerson, nil);
#ifdef FREE_CAM
		DebugMenuAddVarBool8("Cam", "Free Cam", &CCamera::bFreeCam, nil);
#endif
		DebugMenuAddVarBool8("Cam", "Print Debug Code", &PrintDebugCode, nil);
		DebugMenuAddVar("Cam", "Cam Mode", &DebugCamMode, nil, 1, 0, CCam::MODE_EDITOR, nil);
		DebugMenuAddCmd("Cam", "Normal", []() { DebugCamMode = 0; });
		DebugMenuAddCmd("Cam", "Reset Statics", ResetCamStatics);
		// Upper bound on the near clip plane; DEFAULT_NEAR is 0.90, so this is
		// the knob that decides how close the camera can get before geometry
		// starts vanishing. 0.30 default, 0.90 restores stock behaviour.
		DebugMenuAddVar("Cam", "Near clip", &fCameraNearClipCeiling, nil, 0.01f, 0.02f, DEFAULT_NEAR);

		CTweakVars::AddDBG("Debug");

		// The menu is complete now, so debugmenu.txt has something to write into.
		DebugMenuAddCmd("Debug", "Reload debugmenu.txt", []() { DebugMenuConfigLoad(true); });
		DebugMenuConfigLoad(true);
	}
}
#endif

#ifndef __MWERKS__
#ifndef MASTER
const int   re3_buffsize = 1024;
static char re3_buff[re3_buffsize];
#endif

#ifndef MASTER
// An assert here is a modal box: the frame stops, the renderer stops, and an
// unattended test run just hangs until someone clicks it. Any assert that fires
// during a run is already a bug worth knowing about, so always leave a record on
// disk first -- reVC-assert.log is the only trace an automated run can read back.
static void
ReportAssertion(const char *expr, const char *filename, unsigned int lineno, const char *func)
{
	static int32 count;
	count++;
	FILE *log = fopen("reVC-assert.log", "a");
	if(log == nil)
		return;
	fprintf(log, "assert #%d: %s:%u %s `%s`\n", (int)count, filename, lineno, func, expr);
	fclose(log);
}

// REVC_ASSERT_CONTINUE=1 turns the box into a log line and carries on, so one stress
// run can collect every assert instead of stopping at the first. Only use it with the
// call sites that have been made robust to the condition they assert on.
static bool
AssertShouldContinue(void)
{
	static int32 mode = -1;
	if(mode < 0){
		const char *env = getenv("REVC_ASSERT_CONTINUE");
		mode = env && env[0] && env[0] != '0' ? 1 : 0;
	}
	return mode == 1;
}

void re3_assert(const char *expr, const char *filename, unsigned int lineno, const char *func)
{
#ifdef _WIN32
	int nCode;

	ReportAssertion(expr, filename, lineno, func);
	if(AssertShouldContinue())
		return;

	strcpy_s(re3_buff, re3_buffsize, "Assertion failed!" );
	strcat_s(re3_buff, re3_buffsize, "\n" );	
	
	strcat_s(re3_buff, re3_buffsize, "File: ");
	strcat_s(re3_buff, re3_buffsize, filename );
	strcat_s(re3_buff, re3_buffsize, "\n" );	

	strcat_s(re3_buff, re3_buffsize, "Line: " );
	_itoa_s( lineno, re3_buff + strlen(re3_buff), re3_buffsize - strlen(re3_buff), 10 );
	strcat_s(re3_buff, re3_buffsize, "\n");
	
	strcat_s(re3_buff, re3_buffsize, "Function: ");
	strcat_s(re3_buff, re3_buffsize, func );
	strcat_s(re3_buff, re3_buffsize, "\n" );	
	
	strcat_s(re3_buff, re3_buffsize, "Expression: ");
	strcat_s(re3_buff, re3_buffsize, expr);
	strcat_s(re3_buff, re3_buffsize, "\n");

	strcat_s(re3_buff, re3_buffsize, "\n" );
	strcat_s(re3_buff, re3_buffsize, "(Press Retry to debug the application)");


	nCode = ::MessageBoxA(nil, re3_buff, "RE3 Assertion Failed!",
		MB_ABORTRETRYIGNORE|MB_ICONHAND|MB_SETFOREGROUND|MB_TASKMODAL);

	if (nCode == IDABORT)
	{
		raise(SIGABRT);
		_exit(3);
	}

	if (nCode == IDRETRY)
	{
		__debugbreak();
		return;
	}

	if (nCode == IDIGNORE)
		return;

	abort();
#else
	// TODO
	printf("\nRE3 ASSERT FAILED\n\tFile: %s\n\tLine: %d\n\tFunction: %s\n\tExpression: %s\n",filename,lineno,func,expr);
	assert(false);
#endif
}
#endif

void re3_debug(const char *format, ...)
{
#ifndef MASTER
	va_list va;
	va_start(va, format);
#ifdef _WIN32
	vsprintf_s(re3_buff, re3_buffsize, format, va);
#else
	vsprintf(re3_buff, format, va);
#endif
	va_end(va);

	printf("%s", re3_buff);
	CDebug::DebugAddText(re3_buff);
#endif
}

#ifndef MASTER
void re3_trace(const char *filename, unsigned int lineno, const char *func, const char *format, ...)
{
	char buff[re3_buffsize *2];
	va_list va;
	va_start(va, format);
#ifdef _WIN32
	vsprintf_s(re3_buff, re3_buffsize, format, va);
	va_end(va);
	
	sprintf_s(buff, re3_buffsize * 2, "[%s.%s:%d]: %s", filename, func, lineno, re3_buff);
#else
	vsprintf(re3_buff, format, va);
	va_end(va);
	
	sprintf(buff, "[%s.%s:%d]: %s", filename, func, lineno, re3_buff);
#endif

	OutputDebugString(buff);
}

void re3_usererror(const char *format, ...)
{
	va_list va;
	va_start(va, format);
#ifdef _WIN32
	vsprintf_s(re3_buff, re3_buffsize, format, va);
	va_end(va);
	
	::MessageBoxA(nil, re3_buff, "RE3 Error!",
		MB_OK|MB_ICONHAND|MB_SETFOREGROUND|MB_TASKMODAL);

	raise(SIGABRT);
	_exit(3);
#else
	vsprintf(re3_buff, format, va);
	printf("\nRE3 Error!\n\t%s\n",re3_buff);
	assert(false);
#endif
}
#endif
#endif

#ifdef VALIDATE_SAVE_SIZE
int32 _saveBufCount;
#endif


