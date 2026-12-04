"""Patch set 2: sniper bullet audio NULL deref, sector-list item guards and
paper-doll animation range. Byte-level so file encodings stay untouched."""
import os
import shutil
import sys

SRC = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src"

PATCHES = [
    # ---- BulletInfo.cpp ----------------------------------------------------
    # pHitEntity was left uninitialised and CheckForShootingVehicleOccupant can
    # rewrite it; the sniper audio switch dereferenced it unconditionally.
    (r"weapons\BulletInfo.cpp",
     b"\t\tCEntity* pHitEntity;\n",
     b"\t\tCEntity* pHitEntity = nil;\n"),

    (r"weapons\BulletInfo.cpp",
     b"\t\t\tif (pBullet->m_eWeaponType == WEAPONTYPE_SNIPERRIFLE || pBullet->m_eWeaponType == WEAPONTYPE_LASERSCOPE) {\n"
     b"\t\t\t\tcAudioScriptObject* pAudio;\n",
     b"\t\t\tif ((pBullet->m_eWeaponType == WEAPONTYPE_SNIPERRIFLE || pBullet->m_eWeaponType == WEAPONTYPE_LASERSCOPE) &&\n"
     b"\t\t\t    pHitEntity != nil) {\n"
     b"\t\t\t\tcAudioScriptObject* pAudio;\n"),

    # cAudioScriptObject::operator new returns nil when the fixed pool is dry.
    # The old code only guarded Reset() and then wrote through the pointer.
    (r"weapons\BulletInfo.cpp",
     b"\t\t\t\t\t\tpAudio = new cAudioScriptObject();\n"
     b"\t\t\t\t\t\tif (pAudio)\n"
     b"\t\t\t\t\t\t\tpAudio->Reset();\n"
     b"\t\t\t\t\t\tpAudio->Posn = pHitEntity->GetPosition();\n"
     b"\t\t\t\t\t\tpAudio->AudioId = SCRIPT_SOUND_BULLET_HIT_GROUND_1;\n",
     b"\t\t\t\t\t\tpAudio = new cAudioScriptObject();\n"
     b"\t\t\t\t\t\tif (pAudio == nil)\n"
     b"\t\t\t\t\t\t\tbreak;\t// pool is dry; drop the sound instead of dereferencing nil\n"
     b"\t\t\t\t\t\tpAudio->Reset();\n"
     b"\t\t\t\t\t\tpAudio->Posn = pHitEntity->GetPosition();\n"
     b"\t\t\t\t\t\tpAudio->AudioId = SCRIPT_SOUND_BULLET_HIT_GROUND_1;\n"),

    (r"weapons\BulletInfo.cpp",
     b"\t\t\t\t\t\tpAudio = new cAudioScriptObject();\n"
     b"\t\t\t\t\t\tif (pAudio)\n"
     b"\t\t\t\t\t\t\tpAudio->Reset();\n"
     b"\t\t\t\t\t\tpAudio->Posn = pHitEntity->GetPosition();\n"
     b"\t\t\t\t\t\tpAudio->AudioId = SCRIPT_SOUND_BULLET_HIT_GROUND_2;\n",
     b"\t\t\t\t\t\tpAudio = new cAudioScriptObject();\n"
     b"\t\t\t\t\t\tif (pAudio == nil)\n"
     b"\t\t\t\t\t\t\tbreak;\t// pool is dry; drop the sound instead of dereferencing nil\n"
     b"\t\t\t\t\t\tpAudio->Reset();\n"
     b"\t\t\t\t\t\tpAudio->Posn = pHitEntity->GetPosition();\n"
     b"\t\t\t\t\t\tpAudio->AudioId = SCRIPT_SOUND_BULLET_HIT_GROUND_2;\n"),

    (r"weapons\BulletInfo.cpp",
     b"\t\t\t\t\t\tpAudio = new cAudioScriptObject();\n"
     b"\t\t\t\t\t\tif (pAudio)\n"
     b"\t\t\t\t\t\t\tpAudio->Reset();\n"
     b"\t\t\t\t\t\tpAudio->Posn = pHitEntity->GetPosition();\n"
     b"\t\t\t\t\t\tpAudio->AudioId = SCRIPT_SOUND_BULLET_HIT_GROUND_3;\n",
     b"\t\t\t\t\t\tpAudio = new cAudioScriptObject();\n"
     b"\t\t\t\t\t\tif (pAudio == nil)\n"
     b"\t\t\t\t\t\t\tbreak;\t// pool is dry; drop the sound instead of dereferencing nil\n"
     b"\t\t\t\t\t\tpAudio->Reset();\n"
     b"\t\t\t\t\t\tpAudio->Posn = pHitEntity->GetPosition();\n"
     b"\t\t\t\t\t\tpAudio->AudioId = SCRIPT_SOUND_BULLET_HIT_GROUND_3;\n"),

    # ---- World.cpp ---------------------------------------------------------
    # A sector list can outlive its head item; these three checks dereferenced
    # list.first->item without looking at it first (historic LOS crashes).
    (r"core\World.cpp",
     b"\tif(bIncludeCarTyres && list.first && ((CEntity*)list.first->item)->IsVehicle()",
     b"\tif(bIncludeCarTyres && list.first && list.first->item && ((CEntity*)list.first->item)->IsVehicle()"),

    (r"core\World.cpp",
     b"\tif(list.first && bIncludeDeadPeds && ((CEntity *)list.first->item)->IsPed()) deadPeds = true;\n"
     b"\tif(list.first && bIncludeBikers && ((CEntity *)list.first->item)->IsPed()) bikers = true;\n",
     b"\tif(list.first && list.first->item && bIncludeDeadPeds && ((CEntity *)list.first->item)->IsPed()) deadPeds = true;\n"
     b"\tif(list.first && list.first->item && bIncludeBikers && ((CEntity *)list.first->item)->IsPed()) bikers = true;\n"),

    # ---- BeachNightlife.cpp ------------------------------------------------
    (r"control\BeachNightlife.cpp",
     b"static const uint32 EVENT_CROWD_ANIM_FRAME_MS = 220;\t// standing flipbook base rate\r\n",
     b"static const uint32 EVENT_CROWD_ANIM_FRAME_MS = 220;\t// standing flipbook base rate\r\n"
     b"static const float EVENT_CROWD_ANIM_FRUSTUM_RADIUS = 10.0f; // was 2 m; dolls froze at the screen edge\r\n"
     b"static const float EVENT_CROWD_ANIM_ALWAYS_DIST = 120.0f;   // keep near dolls flipping outside the frustum\r\n"),

    (r"control\BeachNightlife.cpp",
     b"\t\tbool onScreen = true;\r\n"
     b"\t\tif(Scene.camera){\r\n"
     b"\t\t\tRwSphere sphere;\r\n"
     b"\t\t\tsphere.center = rec.pos;\r\n"
     b"\t\t\tsphere.center.z += 1.0f;\r\n"
     b"\t\t\tsphere.radius = 2.0f;\r\n"
     b"\t\t\tonScreen = Scene.camera->frustumTestSphere(&sphere) != 0;\r\n"
     b"\t\t}\r\n"
     b"\t\taction[f] = onScreen ? 2 : 0;\r\n"
     b"\t\tif(onScreen){\r\n"
     b"\t\t\tvisible++;\r\n"
     b"\t\t\twrites++;\r\n"
     b"\t\t}\r\n",
     b"\t\t// A 2 m test sphere failed as soon as its centre left the view, so a\n"
     b"\t\t// doll that was still visible at long range stopped flipping. Use a\r\n"
     b"\t\t// generous radius and always animate the near ones, where the player\r\n"
     b"\t\t// can actually see the frames change.\r\n"
     b"\t\tbool onScreen = false;\r\n"
     b"\t\tif(Scene.camera){\r\n"
     b"\t\t\tRwSphere sphere;\r\n"
     b"\t\t\tsphere.center = rec.pos;\r\n"
     b"\t\t\tsphere.center.z += 1.0f;\r\n"
     b"\t\t\tsphere.radius = EVENT_CROWD_ANIM_FRUSTUM_RADIUS;\r\n"
     b"\t\t\tonScreen = Scene.camera->frustumTestSphere(&sphere) != 0;\r\n"
     b"\t\t}\r\n"
     b"\t\tbool animate = onScreen || (rec.pos - camPos).Magnitude2D() <= EVENT_CROWD_ANIM_ALWAYS_DIST;\r\n"
     b"\t\taction[f] = animate ? 2 : 0;\r\n"
     b"\t\tif(animate){\r\n"
     b"\t\t\tif(onScreen)\r\n"
     b"\t\t\t\tvisible++;\r\n"
     b"\t\t\twrites++;\r\n"
     b"\t\t}\r\n"),
]


def main():
    check = "--check" in sys.argv
    contents = {}
    ok = True
    for rel, old, new in PATCHES:
        path = os.path.join(SRC, rel)
        if path not in contents:
            contents[path] = open(path, "rb").read()
        n = contents[path].count(old)
        print("%-28s x%d" % (rel, n))
        if n != 1:
            ok = False
            print("   !! anchor not unique")
            continue
        contents[path] = contents[path].replace(old, new)
    if check or not ok:
        print("\n" + ("CHECK ONLY (ok)" if ok and check else "FAILED / not written"))
        return
    for path, data in contents.items():
        bak = path + ".bak-crashfix2"
        if not os.path.exists(bak):
            shutil.copy2(path, bak)
        open(path, "wb").write(data)
        print("patched", path)


main()
