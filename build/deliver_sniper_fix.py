import hashlib
import os
import shutil

ROOT = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
BACKUP = r"D:\BaiduNetdiskDownload\GTAVC2\GTAVC"
OUT = os.path.join(ROOT, "build", "hunter-flight-test-20261102-41", "bin")


def md5(p):
    return hashlib.md5(open(p, "rb").read()).hexdigest().upper()


os.makedirs(OUT, exist_ok=True)
new_exe = os.path.join(ROOT, "reVC.exe")
new_pdb = os.path.join(ROOT, "reVC.pdb")
print("fresh build :", md5(new_exe), os.path.getsize(new_exe))

for src, dst in ((new_exe, os.path.join(OUT, "reVC.exe")),
                 (new_pdb, os.path.join(OUT, "reVC.pdb")),
                 (new_exe, os.path.join(ROOT, "reVC-HunterTest.exe")),
                 (new_pdb, os.path.join(ROOT, "reVC-HunterTest.pdb"))):
    shutil.copy2(src, dst)

shutil.copy2(os.path.join(BACKUP, "reVC.exe"), new_exe)
shutil.copy2(os.path.join(BACKUP, "reVC.pdb"), new_pdb)

print("delivered   :", md5(os.path.join(ROOT, "reVC-HunterTest.exe")),
      os.path.getsize(os.path.join(ROOT, "reVC-HunterTest.exe")))
print("restored exe:", md5(new_exe))
print("restored pdb:", md5(new_pdb))
