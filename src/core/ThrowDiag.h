#pragma once

// Throwable-weapon diagnostic harness. Inactive unless REVC_THROWTEST is set.
void ThrowDiagProcess(void);
bool ThrowDiagActive(void);
void ThrowDiagFire(int weaponType, float power, int state, int ammo, int clip, bool fired);
void ThrowDiagLos(int weaponType, const CVector &from, const CVector &to, bool clear);
void ThrowDiagPool(const char *tag);
void ThrowDiagPoolDump(const char *tag);
void ThrowDiagProjectile(const char *stage, int slot, const CVector &pos, const CVector &vel);
