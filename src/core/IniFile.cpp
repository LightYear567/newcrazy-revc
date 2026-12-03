#include "common.h"

#include "IniFile.h"

#include "CarCtrl.h"
#include "FileMgr.h"
#include "main.h"
#include "Population.h"

float CIniFile::PedNumberMultiplier = 0.6f;
float CIniFile::CarNumberMultiplier = 0.6f;

void CIniFile::LoadIniFile()
{
	CFileMgr::SetDir("");
	int f = CFileMgr::OpenFile("gta3.ini", "r");
	if (f){
		CFileMgr::ReadLine(f, gString, 200);
		sscanf(gString, "%f", &PedNumberMultiplier);
		PedNumberMultiplier = Min(3.0f, Max(0.5f, PedNumberMultiplier));
		CFileMgr::ReadLine(f, gString, 200);
		sscanf(gString, "%f", &CarNumberMultiplier);
		CarNumberMultiplier = Min(3.0f, Max(0.5f, CarNumberMultiplier));
		CFileMgr::CloseFile(f);
	}
	// The caps are what actually bound ambient density: the zone density multipliers are
	// well above them. These bases carry a rush-hour street scene and scale with the
	// optional gta3.ini multipliers.
	CPopulation::MaxNumberOfPedsInUse = 140.0f * PedNumberMultiplier;
	CPopulation::MaxNumberOfPedsInUseInterior = 60.0f * PedNumberMultiplier;
	CCarCtrl::MaxNumberOfCarsInUse = 110.0f * CarNumberMultiplier;
}