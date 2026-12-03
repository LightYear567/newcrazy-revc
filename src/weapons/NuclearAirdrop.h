#pragma once

#include "common.h"

// Camera-designated nuclear airdrop. Aim with the drone scope, fire, and a
// fifteen-aircraft chevron (1+2+3+4+5) runs the mark at 1000 m on a random
// bearing. Every aircraft drops one nuclear bomb as it crosses the line
// through the mark; each bomb bursts 300 m above the ground with a small
// per-bomb timing offset so the fifteen mushroom clouds chain instead of
// covering the same frame.
class CNuclearAirdrop
{
public:
	static void Initialise();
	static void Shutdown();
	static void Update();

	// Weapon entry point: marks through the camera centre like CDrone, then
	// launches the formation. Returns false (no ammo spent) when nothing is
	// marked or the airliner model is still streaming.
	static bool Designate();

	// Debug/test entry: drop on a ground point ahead of the player, skipping
	// the camera ray.
	static bool DebugDropAhead();

	// Removes every hull and pending bomb of the current formation.
	static void Clear();

	static bool IsActive();

	// Seconds until the next burst; -1 when no formation is running.
	static float GetCountdownSeconds();

	// Screen-bottom countdown, drawn from CHud::Draw.
	static void DrawHud();
};
