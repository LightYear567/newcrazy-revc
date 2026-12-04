import hashlib
import os
import shutil

ROOT = r"D:\BaiduNetdiskDownload\GTAVC2COPY\GTAVC"
SRC_BACKUP = r"D:\BaiduNetdiskDownload\GTAVC2\GTAVC"
OUT = os.path.join(ROOT, "build", "hunter-flight-test-20261102-40", "bin")


def md5(p):
    return hashlib.md5(open(p, "rb").read()).hexdigest().upper()


def size(p):
    return os.path.getsize(p)


os.makedirs(OUT, exist_ok=True)

new_exe = os.path.join(ROOT, "reVC.exe")
new_pdb = os.path.join(ROOT, "reVC.pdb")
print("fresh build:", md5(new_exe), size(new_exe))

# 1. keep the new build as the test delivery (exe name the players run)
shutil.copy2(new_exe, os.path.join(OUT, "reVC.exe"))
shutil.copy2(new_pdb, os.path.join(OUT, "reVC.pdb"))
shutil.copy2(new_exe, os.path.join(ROOT, "reVC-HunterTest.exe"))
shutil.copy2(new_pdb, os.path.join(ROOT, "reVC-HunterTest.pdb"))
print("delivered:", md5(os.path.join(ROOT, "reVC-HunterTest.exe")))

# 2. restore the untouched release binary + matching pdb
orig_exe = os.path.join(SRC_BACKUP, "reVC.exe")
orig_pdb = os.path.join(SRC_BACKUP, "reVC.pdb")
print("backup exe:", md5(orig_exe), size(orig_exe))
shutil.copy2(orig_exe, os.path.join(ROOT, "reVC.exe"))
if os.path.exists(orig_pdb):
    print("backup pdb:", md5(orig_pdb), size(orig_pdb))
    shutil.copy2(orig_pdb, os.path.join(ROOT, "reVC.pdb"))
else:
    print("backup pdb missing:", orig_pdb)

print("restored reVC.exe:", md5(os.path.join(ROOT, "reVC.exe")))
print("restored reVC.pdb:", md5(os.path.join(ROOT, "reVC.pdb")))
