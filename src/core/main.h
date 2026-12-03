#pragma once

struct GlobalScene
{
	RpWorld *world;
	RwCamera *camera;
};
extern GlobalScene Scene;

extern uint8 work_buff[55000];
extern char gString[256];
extern char gString2[512];
extern wchar gUString[256];
extern wchar gUString2[256];
extern bool gbPrintShite;
extern bool gbModelViewer;
extern bool gbWaterAutoTest;	// -watertest: load slot 1, fly, capture screenshots
extern bool gbToonAutoTest;	// -toontest: -watertest + place the toon gallery in front of the camera
extern bool gbCharAutoTest;	// -chartest: -watertest + place the toon character in front of the camera

void WaterAutoTestInit(void);
void WaterAutoTestLog(const char *fmt, ...);
void WaterAutoTestProcess(void);
void WaterAutoTestPrePresent(void);
void RainDiagSetPhase(const char *stage);
// The phase name only says which stage stopped moving; inside CWorld::Process that is
// hundreds of entities wide. This records the entity the loop is standing on, using
// plain stores so the watchdog can read it without touching the (possibly corrupt)
// entity itself. Deliberately does not bump the sequence counter.
void RainDiagSetEntity(const char *stage, void *entity, int modelIndex);
bool RwGrabScreen(RwCamera *camera, RwChar *filename);
#ifdef TIMEBARS
extern bool gbShowTimebars;
#else
#define gbShowTimebars false
#endif

#ifndef FINAL
extern bool gbPrintMemoryUsage;
#endif

class CSprite2d;

bool DoRWStuffStartOfFrame(int16 TopRed, int16 TopGreen, int16 TopBlue, int16 BottomRed, int16 BottomGreen, int16 BottomBlue, int16 Alpha);
bool DoRWStuffStartOfFrame_Horizon(int16 TopRed, int16 TopGreen, int16 TopBlue, int16 BottomRed, int16 BottomGreen, int16 BottomBlue, int16 Alpha);
void DoRWStuffEndOfFrame(void);
void PreAllocateRwObjects(void);
void InitialiseGame(void);
void LoadingScreen(const char *str1, const char *str2, const char *splashscreen);
void LoadingIslandScreen(const char *levelName);
CSprite2d *LoadSplash(const char *name);
void DestroySplashScreen(void);
Const char *GetLevelSplashScreen(int level);
Const char *GetRandomSplashScreen(void);
void LittleTest(void);
void ValidateVersion();
void ResetLoadingScreenBar(void);
#ifndef MASTER
void TheModelViewer(void);
#endif

#ifdef LOAD_INI_SETTINGS
bool LoadINISettings();
void SaveINISettings();
void LoadINIControllerSettings();
void SaveINIControllerSettings();
#endif

#ifdef NEW_RENDERER
extern bool gbNewRenderer;
bool FredIsInFirstPersonCam(void);
#endif
