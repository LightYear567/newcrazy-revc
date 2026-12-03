#pragma once

// Bottom-right instrument panel shown while the player is at the controls of the
// airliner: a latching throttle bar (reverse included), the current altitude and an
// artificial horizon built from rotated, clipped bars.
class CAirlinerHud
{
public:
	static void Draw(void);
};

// Bottom-right launcher rack for the Hunter: the mouse wheel moves the highlight and
// Ctrl fires the weapon the panel names.
class CHunterHud
{
public:
	static void Draw(void);
};
