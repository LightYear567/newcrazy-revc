import os

files = {
    "bulletin": r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\weapons\BulletInfo.cpp",
    "world": r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\core\World.cpp",
    "beach": r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC\src\control\BeachNightlife.cpp",
}
for k, p in files.items():
    d = open(p, "rb").read()
    print(k, "CRLF" if b"\r\n" in d else "LF", "size", len(d))

d = open(files["bulletin"], "rb").read()
i = d.find(b"CEntity* pHitEntity;")
print("\n-- pHitEntity decl --")
print(repr(d[i - 60:i + 90]))
j = d.find(b"WEAPONTYPE_SNIPERRIFLE || pBullet->m_eWeaponType == WEAPONTYPE_LASERSCOPE) {")
print("\n-- sniper audio branch --")
print(repr(d[j - 40:j + 260]))
k = d.find(b"pAudio = new cAudioScriptObject();")
print("\n-- first pAudio block --")
print(repr(d[k - 40:k + 320]))
print("\ncounts:",
      d.count(b"CEntity* pHitEntity;"),
      d.count(b"pAudio = new cAudioScriptObject();"),
      d.count(b"if (pAudio)\r\n\t\t\t\t\t\tpAudio->Reset();") if b"\r\n" in d else d.count(b"if (pAudio)\n\t\t\t\t\t\tpAudio->Reset();"))

w = open(files["world"], "rb").read()
print("\n-- world 351 --")
a = w.find(b"if(bIncludeCarTyres && list.first")
print(repr(w[a:a + 220]))
print("\n-- world 359 --")
b = w.find(b"if(list.first && bIncludeDeadPeds")
print(repr(w[b:b + 200]))
print("counts:", w.count(b"if(bIncludeCarTyres && list.first"), w.count(b"if(list.first && bIncludeDeadPeds"))

bch = open(files["beach"], "rb").read()
print("\n-- beach frustum --")
c = bch.find(b"bool onScreen = true;")
print(repr(bch[c - 80:c + 300]))
print("\ncounts:", bch.count(b"bool onScreen = true;"), bch.count(b"EVENT_CROWD_ANIM_FRAME_MS"))
